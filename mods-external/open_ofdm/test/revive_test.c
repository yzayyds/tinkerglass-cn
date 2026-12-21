/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The radio that stops: how soon radio.c says so, and what revive.h then does. On the host, against a radio that only
 * exists here:
 *   cc -std=gnu11 -Itest/host -Igen -I<tinkerglass>/device/sdk test/revive_test.c -lpthread && ./a.out */
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/usbdevice_fs.h>

enum { HANGS, GONE } how;
static int bulks, queued;

static int fake_ioctl(int fd, int req, ...) {
    (void)fd;
    if (req == USBDEVFS_BULK) { bulks++; errno = ETIMEDOUT; return -1; }
    if (how == GONE) { errno = ENODEV; return -1; }
    if (req == USBDEVFS_SUBMITURB) { queued++; return 0; }
    if (req == USBDEVFS_DISCARDURB) { if (queued) queued--; return 0; }
    errno = EAGAIN;                                     /* REAPURBNDELAY: nothing ever comes */
    return -1;
}
static int signals;
static int fake_poll(struct pollfd *p, unsigned n, int ms) {
    (void)p; (void)n;
    if (signals > 0) { signals--; errno = EINTR; return -1; }
    usleep((useconds_t)ms * 1000u);
    return 0;
}
#define ioctl fake_ioctl
#define poll(p, n, ms) fake_poll(p, n, ms)
#if defined(__APPLE__)
typedef int cpu_set_t;
#define CPU_ZERO(s) (void)(s)
#define CPU_SET(c, s) (void)(s)
#define sched_setaffinity(p, n, s) (void)(s)
#define pthread_condattr_setclock(a, c) (void)(a)
#endif
#include "../view/radio.c"

/* load.c's part, and radio_open's and radio_park's as revive.h sees them */
static int loads, parks, opens, load_ok_at, stop;
static int t_load(const char *h, const volatile int *s) { (void)h; (void)s; assert(R.fd < 0); return ++loads >= load_ok_at ? 0 : -1; }
static int t_park(int ms, const volatile int *s) { (void)ms; (void)s; parks++; return 0; }
static int t_open(void) { opens++; return 0; }
#define radio_load t_load
#define radio_park t_park
#define radio_open t_open
#include "../view/revive.h"

static double dies(int h) {
    how = h; queued = 0;
    R.fd = 99; R.ep_in = 0x81; R.ep_out = 1; R.gain_ok = 1; R.urb = RADIO_FRAME;
    R.buf = malloc((size_t)URBS * RADIO_FRAME_MAX); R.ring = malloc(RING * sizeof *R.ring);
    const uint64_t t0 = now_us();
    assert(radio_start(RADIO_ALL, RADIO_FLAGS_OFDM27_HW) == 0);
    radio_stats_t st;
    do { assert(!radio_next(100)); radio_stats(&st); } while (!st.failed && now_us() - t0 < 20000000u);
    assert(st.failed);
    return (double)(now_us() - t0) * 1e-6;
}

int main(void) {
    pthread_cond_init(&R.cv, NULL);
    const double a = dies(HANGS);
    revive_t rv = { 0, 0, 0 };
    bulks = 0;                                          /* the reader's own flushing is over */
    load_ok_at = 1;
    const uint64_t t0 = now_us();
    assert(radio_revive(&rv, "hook", &stop) == 0);
    assert(R.fd == -1 && !R.ring && !R.buf && bulks == 0 && now_us() - t0 < 100000u);   /* nobody asks a dead radio: 8 s */
    assert(loads == 1 && parks == 1 && opens == 1 && rv.n == 1);
    const double b = dies(GONE);
    printf("silent radio noticed after %.1f s, one that left USB after %.1f s\n", a, b);

    loads = 0; load_ok_at = 3;                          /* the start itself fails twice */
    assert(radio_revive(&rv, "hook", &stop) == 0 && loads == 3 && rv.n == 4);
    loads = 0; load_ok_at = 1;                          /* the fifth in a minute: given up */
    assert(radio_revive(&rv, "hook", &stop) == -1 && loads == 0);
    rv.last -= REVIVE_FORGET + 1u;                      /* it has run for a minute since: from the start again */
    assert(radio_revive(&rv, "hook", &stop) == 0 && rv.n == 1 && rv.all == 5);
    stop = 1; loads = 0;                                /* BACK */
    assert(radio_revive(&rv, "hook", &stop) == -1 && loads == 0);
    /* BACK while it is silent: whoever asked for the end kills after 3 s, so nothing more is asked of it */
    (void)dies(HANGS);
    bulks = 0;
    const uint64_t t1 = now_us();
    radio_close();
    assert(R.fd == -1 && !R.ring && bulks == 0 && now_us() - t1 < 100000u);

    R.fd = 99; R.queued = 1; how = HANGS; signals = 3;  /* a signal is not a broken stream: it goes on waiting */
    const uint64_t t2 = now_us();
    assert(!reap(50) && signals == 0 && now_us() - t2 >= 50000u);
    R.fd = -1; R.queued = 0;
    assert(a < 4.0 && b < 1.5);
    puts("revive ok");
    return 0;
}
