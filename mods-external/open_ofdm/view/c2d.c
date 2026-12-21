// SPDX-License-Identifier: AGPL-3.0-or-later
#include "c2d.h"
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

_Static_assert(sizeof(void *) != 8 || (sizeof(c2d_param_t) == 0xd8 && offsetof(c2d_param_t, plane[0].frame) == 0x38 &&
    offsetof(c2d_param_t, plane[1]) == 0x40 && offsetof(c2d_param_t, cap) == 0x78 && offsetof(c2d_param_t, dst_win) == 0x7c &&
    offsetof(c2d_param_t, fmt) == 0x8c && offsetof(c2d_param_t, bl) == 0x9c && offsetof(c2d_param_t, one) == 0xb8 &&
    offsetof(c2d_param_t, out) == 0xc0 && offsetof(c2d_param_t, result) == 0xc8), "as duss_hal_2d_draw() reads it");

/* duss_frame_buffer, as screen.c has it */
#define FRM_SIZE 0x330
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(void **)((uint8_t *)(p) + (o)))
#define NV12 2u

static struct {
    int (*device_open)(void *, void **);
    int (*device_close)(void *);
    int (*create)(void *, const uint8_t *, void **);
    int (*destroy)(void *);
    int (*draw)(void *, c2d_param_t *);
    int (*mem_alloc)(void *, void **, uint32_t, uint32_t, uint32_t, uint32_t);
    int (*mem_map)(void *, void **);
    int (*mem_free)(void *);
} C;

/* The call blocks, and nothing is known of how long at worst: a thread of its own makes it, so that it can be left behind */
static struct {
    pthread_mutex_t mu;
    pthread_cond_t  go, done;
    pthread_t       th;
    void           *dev, *inst, *mem;
    uint8_t         frame[FRM_SIZE] __attribute__((aligned(16)));
    uint8_t        *y, *uv;
    int             stride;
    int             open, dead, stop, stuck, r;     /* dead: not used any more */
    unsigned        asked, ready;
    c2d_param_t     p;
    c2d_stats_t     st;
} D = { .mu = PTHREAD_MUTEX_INITIALIZER };

static uint64_t us_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static void *draw_fn(void *arg) {
    (void)arg;
    pthread_mutex_lock(&D.mu);
    for (;;) {
        while (D.asked == D.ready && !D.stop) pthread_cond_wait(&D.go, &D.mu);
        if (D.stop) break;
        pthread_mutex_unlock(&D.mu);
        int r = C.draw(D.inst, &D.p);
        if (!r && D.p.result) r = (int)D.p.result;
        pthread_mutex_lock(&D.mu);
        D.r = r;
        D.ready = D.asked;
        pthread_cond_signal(&D.done);
    }
    pthread_mutex_unlock(&D.mu);
    return NULL;
}

static int load(void) {
    void *h = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h) return -1;
#define L(f, n) if (!(*(void **)&C.f = dlsym(h, n))) { fprintf(stderr, "c2d: no %s\n", n); return -1; }
    L(device_open, "duss_hal_2d_device_open")
    L(device_close, "duss_hal_2d_device_close")
    L(create, "duss_hal_2d_create_instance")
    L(destroy, "duss_hal_2d_destroy_instance")
    L(draw, "duss_hal_2d_draw")
    L(mem_alloc, "duss_hal_mem_alloc")
    L(mem_map, "duss_hal_mem_map")
    L(mem_free, "duss_hal_mem_free")
#undef L
    return 0;
}

int c2d_open(void *ion, int w, int h) {
    if (D.open) return D.dead ? -1 : 0;
    if (D.dead || !ion || w % 16 || h % 2 || load() < 0) return -1;
    static uint32_t zero;
    const uint32_t stride = (uint32_t)(w + 255) & ~255u;
    const uint8_t cfg[3] = { 0, 1, 1 };             /* DJI's compositor's: the first 0 is for calls that wait until it is done */
    void *va = NULL;
    const char *what = "device";
    int r = C.device_open(&zero, &D.dev);
    if (!r) { what = "instance"; r = C.create(D.dev, cfg, &D.inst); }
    if (!r) { what = "memory"; r = C.mem_alloc(ion, &D.mem, (stride * (uint32_t)h * 3 / 2 + 4095) & ~4095u, 0x80, 0, 0); }
    if (!r) r = C.mem_map(D.mem, &va);
    if (!r && !va) r = -1;
    if (!r) {
        memset(D.frame, 0, sizeof D.frame);
        PTR(D.frame, 0x20) = D.mem;
        U32(D.frame, 0x28) = NV12;
        U32(D.frame, 0x38) = (uint32_t)w; U32(D.frame, 0x3c) = (uint32_t)h;
        U32(D.frame, 0x40) = stride; U32(D.frame, 0x4c) = (uint32_t)h; U32(D.frame, 0x50) = stride * (uint32_t)h;
        U32(D.frame, 0x5c) = stride; U32(D.frame, 0x60) = stride * (uint32_t)h;
        U32(D.frame, 0x68) = (uint32_t)h / 2; U32(D.frame, 0x6c) = stride * (uint32_t)h / 2;
        U32(D.frame, 0xb0) = 2;
        D.y = (uint8_t *)va; D.uv = D.y + (size_t)stride * (size_t)h; D.stride = (int)stride;
        D.stop = 0; D.asked = D.ready = 0;
        memset(&D.st, 0, sizeof D.st);
        pthread_condattr_t a;
        pthread_condattr_init(&a);
#if defined(__linux__)
        pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
#endif
        pthread_cond_init(&D.go, NULL);
        pthread_cond_init(&D.done, &a);
        pthread_condattr_destroy(&a);
        what = "thread";
        r = pthread_create(&D.th, NULL, draw_fn, NULL);     /* (with the priority of who calls: the picture's thread) */
    }
    if (r) {
        fprintf(stderr, "c2d: %s: %d, the processor stretches\n", what, r);
        if (D.mem) C.mem_free(D.mem);
        if (D.inst) C.destroy(D.inst);
        if (D.dev) C.device_close(D.dev);
        D.mem = D.inst = D.dev = NULL;
        D.dead = 1;
        return -1;
    }
    D.open = 1;
    fprintf(stderr, "c2d: open\n");
    return 0;
}

int c2d_stuck(void) { return D.stuck; }
int c2d_ok(void) { return D.open && !D.dead; }

uint8_t *c2d_source(uint8_t **uv, int *stride) { *uv = D.uv; *stride = D.stride; return D.y; }

static void clean(const uint8_t *p, int stride, int w, int rows) {
#if defined(__linux__) && defined(__aarch64__)
    for (int r = 0; r < rows; r++, p += stride) for (int x = 0; x < w; x += 64) __asm__ volatile("dc cvac, %0" :: "r"(p + x));
    __asm__ volatile("dsb sy");
#else
    (void)p; (void)stride; (void)w; (void)rows;
#endif
}

int c2d_strip(void *frame, int w, int from, int to, int dw, int d0, int d1, int wait_us) {
    if (!c2d_ok()) return -1;
    if (from < 0 || to <= from || to > (int)U32(D.frame, 0x3c) || w > (int)U32(D.frame, 0x38) || d0 < 0 || d1 <= d0 ||
        ((from | to | d0 | d1) & 1) || ((w | dw) & 15) || d1 > (int)U32(frame, 0x3c) || dw > (int)U32(frame, 0x38)) return -1;
    clean(D.y + (size_t)from * (size_t)D.stride, D.stride, w, to - from);
    clean(D.uv + (size_t)(from / 2) * (size_t)D.stride, D.stride, w, (to - from) / 2);
    const uint64_t t0 = us_now();
    pthread_mutex_lock(&D.mu);
    memset(&D.p, 0, sizeof D.p);
    D.p.enable[0] = 1;
    D.p.plane[0].cap = C2D_SCALE | (from || to < (int)U32(D.frame, 0x3c) ? C2D_CROP : 0u);  /* the whole: just as DJI does */
    D.p.plane[0].crop = (c2d_rect_t){ 0, (uint32_t)from, (uint32_t)w, (uint32_t)(to - from) };
    D.p.plane[0].frame = D.frame;
    D.p.cap = C2D_DST_WIN;
    D.p.dst_win = (c2d_rect_t){ 0, (uint32_t)d0, (uint32_t)dw, (uint32_t)(d1 - d0) };
    D.p.fmt = NV12;
    *(uint8_t *)&D.p.one = 1;
    D.p.out = frame;
    D.asked++;
    pthread_cond_signal(&D.go);
    struct timespec t;
#if defined(__linux__)
    clock_gettime(CLOCK_MONOTONIC, &t);
#else
    clock_gettime(CLOCK_REALTIME, &t);
#endif
    t.tv_nsec += (long)(wait_us % 1000000) * 1000L;
    t.tv_sec += wait_us / 1000000 + t.tv_nsec / 1000000000L;
    t.tv_nsec %= 1000000000L;
    int late = 0;
    while (D.ready != D.asked && !late) late = pthread_cond_timedwait(&D.done, &D.mu, &t) == ETIMEDOUT;
    const int in_time = D.ready == D.asked, r = in_time ? D.r : -1;
    const uint32_t us = (uint32_t)(us_now() - t0);
    D.st.strips++;
    D.st.us_sum += us;
    if (us > D.st.us_max) D.st.us_max = us;
    if (r) { D.dead = 1; D.st.failed++; }
    pthread_mutex_unlock(&D.mu);
    if (r) fprintf(stderr, "c2d: lines %d..%d: %s %d after %u us, the processor stretches from now on\n", from, to,
                   in_time ? "error" : "no answer", in_time ? r : 0, us);
    return r ? -1 : 0;
}

void c2d_stats(c2d_stats_t *s) {
    pthread_mutex_lock(&D.mu);
    *s = D.st;
    memset(&D.st, 0, sizeof D.st);
    pthread_mutex_unlock(&D.mu);
}

void c2d_close(void) {
    if (!D.open) return;
    pthread_mutex_lock(&D.mu);
    const int stuck = D.stuck = D.ready != D.asked;
    D.stop = 1;
    pthread_cond_signal(&D.go);
    pthread_mutex_unlock(&D.mu);
    D.open = 0;
    if (stuck) { D.dead = 1; pthread_detach(D.th); return; }       /* it may still read and write: nothing is taken from it */
    pthread_join(D.th, NULL);
    C.destroy(D.inst);
    C.mem_free(D.mem);
    C.device_close(D.dev);
    D.inst = D.mem = D.dev = NULL;
}
