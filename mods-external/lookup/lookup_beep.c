/*
 * lookup_beep.c — detached piezo reminder worker inside dji_glasses.
 *
 * Listens on abstract-namespace AF_UNIX SOCK_DGRAM ("\0tg.lookup.beep.sock")
 * with 0 eMMC writes and 0% idle CPU, driving DJI's BuzzerManager::playBack
 * safely off the UI and IMU threads.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "tg.h"
#include "lookup_beep.h"

typedef void *(*buzzer_inst_fn)(void);
typedef int (*buzzer_play_back_fn)(void *, int, int, int);

static const tg_host *H;
static buzzer_inst_fn g_inst;
static buzzer_play_back_fn g_play_back;
static int g_fd = -1;

static int open_beep_sock(const char *name) {
    struct sockaddr_un addr;
    socklen_t alen = lookup_beep_addr(&addr, name);
    if (alen == 0) return -1;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    if (bind(fd, (const struct sockaddr *)&addr, alen) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void play_chime(void *mgr) {
    struct timespec gap = { 0, 18 * 1000 * 1000L };
    g_play_back(mgr, 2200, 6, 24);
    nanosleep(&gap, NULL);
    g_play_back(mgr, 2730, 7, 32);
}

static void *beep_worker(void *arg) {
    (void)arg;
    uint32_t last_req_id = 0u;
    int errs = 0;

    for (;;) {
        struct pollfd p = { .fd = g_fd, .events = POLLIN, .revents = 0 };
        int r = poll(&p, 1, -1);
        if (r < 0) {
            if (errno == EINTR) continue;
            if (++errs >= 8) break;
            continue;
        }
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            if (++errs >= 8) break;
            continue;
        }
        if (!(p.revents & POLLIN)) continue;

        lookup_beep_pkt latest;
        memset(&latest, 0, sizeof latest);
        int have = 0;

        for (int i = 0; i < 16; i++) {
            lookup_beep_pkt pkt;
            ssize_t n = recv(g_fd, &pkt, sizeof pkt, 0);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    errs = 0;
                    break;
                }
                if (errno == EINTR) continue;
                errs++;
                break;
            }
            errs = 0;
            if (n == (ssize_t)sizeof pkt && pkt.magic == TG_LOOKUP_BEEP_MAGIC &&
                pkt.req_id != 0u && pkt.req_id != last_req_id) {
                last_req_id = pkt.req_id;
                latest = pkt;
                have = 1;
            }
        }
        if (errs >= 8) break;
        if (!have) continue;

        void *mgr = g_inst ? g_inst() : NULL;
        if (!mgr || !g_play_back) continue;

        if (latest.kind == LOOKUP_BEEP_CHIME) {
            play_chime(mgr);
        } else {
            int hz = latest.hz < 1500u ? 1500 : latest.hz > 5000u ? 5000 : (int)latest.hz;
            int duty = latest.duty < 1u ? 1 : latest.duty > 20u ? 20 : (int)latest.duty;
            int ms = latest.ms < 10u ? 10 : latest.ms > 120u ? 120 : (int)latest.ms;
            g_play_back(mgr, hz, duty, ms);
        }
    }

    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
    TG_LOG(H, TG_WARN, "beep worker stopped after repeated socket errors");
    return NULL;
}

int lookup_beep_start(const tg_host *host) {
    H = host;
    g_inst = (buzzer_inst_fn)dlsym(RTLD_DEFAULT, "_ZN13BuzzerManager11getInstanceEv");
    g_play_back = (buzzer_play_back_fn)dlsym(RTLD_DEFAULT, "_ZN13BuzzerManager8playBackEiii");
    if (!g_inst || !g_play_back) {
        TG_LOG(H, TG_INFO, "beep: BuzzerManager symbols unavailable; audio disabled");
        return 0;
    }

    g_fd = open_beep_sock(TG_LOOKUP_BEEP_SOCKET);
    if (g_fd < 0) {
        TG_LOG(H, TG_WARN, "beep: cannot bind abstract socket %s: %s",
               TG_LOOKUP_BEEP_SOCKET, strerror(errno));
        return 0;
    }

    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&th, &attr, beep_worker, NULL);
    pthread_attr_destroy(&attr);
    if (r != 0) {
        close(g_fd);
        g_fd = -1;
        TG_LOG(H, TG_WARN, "beep: cannot start worker thread; audio disabled");
        return 0;
    }

    TG_LOG(H, TG_INFO, "beep: listening on \\0%s", TG_LOOKUP_BEEP_SOCKET);
    return 0;
}
