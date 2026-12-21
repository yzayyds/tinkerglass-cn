/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The 2D unit (view/c2d.c) and the picture in strips (view/picstream.h) with a library of our own in DJI's place: the same
 * picture as the processor's, with OSD; one that fails, does not answer, or is not there, at any strip: the processor goes on.
 *   cc -O2 -std=gnu11 -Iview -Igen -o t test/c2d_test.c view/ofdm_blocks.c view/ofdm_tables.c view/upscale.c view/ofdm_conceal.c -lm -lpthread */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "upscale.h"
#include "c2d.h"

#define U(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define P(p, o) (*(void **)((uint8_t *)(p) + (o)))
typedef struct { uint8_t *va; } mem_t;

static int g_calls, g_fail_at, g_hang_at, g_hang_us, g_err, g_missing, g_no_instance, g_freed, g_bad;
static char g_dev, g_inst;

static int f_open(void *z, void **d) { g_bad += z == NULL; *d = &g_dev; return 0; }
static int f_close(void *d) { g_bad += d != &g_dev; return 0; }
static int f_create(void *d, const uint8_t *cfg, void **i) { g_bad += d != &g_dev || cfg[0] != 0; *i = &g_inst; return g_no_instance ? -1001 : 0; }
static int f_destroy(void *i) { g_bad += i != &g_inst; return 0; }
static int f_alloc(void *ion, void **m, uint32_t n, uint32_t a, uint32_t b, uint32_t c) {
    (void)ion; (void)a; (void)b; (void)c;
    mem_t *x = calloc(1, sizeof *x); x->va = calloc(1, n); *m = x; return 0;
}
static int f_map(void *m, void **va) { *va = ((mem_t *)m)->va; return 0; }
static int f_free(void *m) { free(((mem_t *)m)->va); free(m); g_freed++; return 0; }
/* The nearest line and column, as upscale.c: then both ways have to give the same */
static int f_draw(void *inst, c2d_param_t *q) {
    const int at = g_calls++;
    if (at == g_hang_at) { usleep((useconds_t)g_hang_us); return 0; }
    if (at == g_fail_at) { if (g_err) { q->result = 5; return 0; } return -1001; }
    const uint8_t *s = q->plane[0].frame;
    uint8_t *o = q->out;
    const int whole = !(q->plane[0].cap & C2D_CROP);
    const c2d_rect_t c = whole ? (c2d_rect_t){ 0, 0, U(s, 0x38), U(s, 0x3c) } : q->plane[0].crop, d = q->dst_win;
    g_bad += inst != &g_inst || q->blending || q->software || !q->enable[0] || q->enable[1] || !(q->plane[0].cap & C2D_SCALE) ||
             q->cap != C2D_DST_WIN || q->fmt != 2 || (q->one & 255) != 1 || q->bl || q->rotate || U(s, 0x28) != 2 || U(s, 0xb0) != 2 ||
             (c.x | c.w | d.x | d.w) % 16 || (c.y | c.h | d.y | d.h) % 2 || d.y + d.h > U(o, 0x3c) || c.y + c.h > U(s, 0x3c);
    const uint8_t *sm = ((mem_t *)P(s, 0x20))->va;
    uint8_t *om = ((mem_t *)P(o, 0x20))->va;
    nv12_upscale(sm + c.y * U(s, 0x40), sm + U(s, 0x60) + c.y / 2 * U(s, 0x5c), (int)U(s, 0x40), (int)c.w, (int)c.h,
                 om + d.y * U(o, 0x40), om + U(o, 0x60) + d.y / 2 * U(o, 0x5c), (int)U(o, 0x40), (int)d.w, (int)d.h);
    return 0;
}
static void *f_dlsym(void *h, const char *n) {
    static const struct { const char *n; void *f; } T[] = {
        { "duss_hal_2d_device_open", f_open }, { "duss_hal_2d_device_close", f_close }, { "duss_hal_2d_create_instance", f_create },
        { "duss_hal_2d_destroy_instance", f_destroy }, { "duss_hal_2d_draw", f_draw }, { "duss_hal_mem_alloc", f_alloc },
        { "duss_hal_mem_map", f_map }, { "duss_hal_mem_free", f_free } };
    (void)h;
    if (g_missing && !strcmp(n, "duss_hal_2d_draw")) return NULL;
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) if (!strcmp(T[i].n, n)) return T[i].f;
    return NULL;
}
#include <dlfcn.h>
#define dlopen(a, b) ((void *)1)
#define dlsym f_dlsym
#include "../view/c2d.c"
#undef U32
#undef PTR
#include "picstream.h"

static int fails;
static void check(int ok, const char *what) { if (!ok) { fails++; printf("FAIL %s\n", what); } }

static void over_row(uint8_t *y, int stride, int top, int n) { for (int l = 0; l < n; l++) if ((top + l) % 5) memset(y + l * stride + 300 + top % 64, 200, 700); }
static int g_osd;
static int over(void *ctx, uint8_t *y, int stride, int top, int n) {
    (void)ctx;
    const int there = g_osd == 2 || (g_osd && (top / n) % 11 == 3);
    if (there && y) over_row(y, stride, top, n);
    return there;
}
static int g_next_row, g_order;
static void row_done(void *ctx, int r) { (void)ctx; g_order += r != g_next_row; g_next_row = r + 1; }

static mem_t g_out;
static uint8_t g_frame[0x330] __attribute__((aligned(16)));
static int run(void *ctx, int w, int from, int to, int dw, int d0, int d1) { (void)ctx; return c2d_strip(g_frame, w, from, to, dw, d0, d1, 100000); }

static int picture(pic_job_t *j, const ofdm_mode_t *m, const uint8_t *cells, const pic_hw_t *hw, uint8_t *y, int fill, int cut) {
    static pic_slot_t s;
    const size_t n = ofdm_mode_stream(m) - (size_t)cut;
    memset(&s, 0, sizeof s);
    s.cells = (uint8_t *)(uintptr_t)cells; s.mode = m; s.n_cells = n;
    s.word = (uint32_t)(cut ? m->rows - 3 : m->rows) | PS_DONE;
    const int h = band_lines(m) * m->rows;
    memset(g_frame, 0, sizeof g_frame);
    g_out.va = y;
    P(g_frame, 0x20) = &g_out; U(g_frame, 0x28) = 2; U(g_frame, 0x38) = (uint32_t)fill; U(g_frame, 0x3c) = (uint32_t)h;
    U(g_frame, 0x40) = U(g_frame, 0x5c) = 2048; U(g_frame, 0x60) = 2048u * (uint32_t)h; U(g_frame, 0xb0) = 2;
    memset(y, 9, 2048 * 1090 * 3 / 2);
    j->hw = hw;
    g_next_row = 0;
    const int ok = pic_job_run(j, &s, y, y + 2048 * (size_t)h, 2048, fill);
    check(ok && g_next_row == m->rows, "every row is told of once");
    return ok;
}

int main(void) {
    static uint8_t cells[OFDM_MAX_STREAM], a[2048 * 1090 * 3 / 2], b[sizeof a];
    static char ion;
    ofdm_blocks_init();
    srand(3);
    for (size_t i = 0; i < sizeof cells; i++) cells[i] = (uint8_t)(rand() & 15);
    pic_job_t j;
    pic_job_start(&j, 0);
    j.over = over; j.row_done = row_done;
    pic_hw_t hw = { .run = run };
    g_fail_at = g_hang_at = -1;

    check(c2d_open(&ion, OFDM_MAX_W, OFDM_MAX_H) == 0 && c2d_open(&ion, OFDM_MAX_W, OFDM_MAX_H) == 0 && c2d_ok(), "opens, twice is once");
    hw.y = c2d_source(&hw.uv, &hw.stride);
    int same = 0, all = 0;
    for (int i = 0; i < OFDM_NUM_MODES; i++) for (int n = 4; n <= 15; n += n == 4 ? 5 : 6) for (g_osd = 0; g_osd < 3; g_osd++) for (int k = 0; k < 4; k++) {
        const ofdm_mode_t *m = OFDM_MODES[i];
        const int fill = k & 1 ? 1440 : 1920, cut = k & 2 ? (int)(3 * ofdm_mode_row_cells(m)) - 7 : 0;
        if (m->w >= fill) continue;
        hw.strips = n;
        picture(&j, m, cells, NULL, a, fill, cut);
        picture(&j, m, cells, &hw, b, fill, cut);
        all++; same += !memcmp(a, b, sizeof a);
    }
    check(all > 50 && same == all && !g_bad && c2d_ok(), "the same picture as the processor's");
    c2d_stats_t st;
    c2d_stats(&st);
    check(st.strips == (uint32_t)g_calls && !st.failed && st.us_sum, "counts");
    c2d_close();
    check(g_freed == 1 && !c2d_ok(), "closes");
    printf("%d pictures, %d strips, %d the same\n", all, g_calls, same);

    /* fails at strip f: by its return value, by the kernel's code in the structure, by no answer */
    const ofdm_mode_t *m = OFDM_MODES[0];
    g_osd = 1; hw.strips = 4;
    for (int way = 0; way < 3; way++) for (int f = 0; f < 4; f++) {
        memset(&D, 0, sizeof D); pthread_mutex_init(&D.mu, NULL);
        g_calls = 0; g_err = way == 1; g_fail_at = way < 2 ? f : -1; g_hang_at = way == 2 ? f : -1; g_hang_us = 300000;
        check(c2d_open(&ion, OFDM_MAX_W, OFDM_MAX_H) == 0, "opens again");
        hw.y = c2d_source(&hw.uv, &hw.stride);
        picture(&j, m, cells, NULL, a, 1920, 0);
        const uint64_t t0 = us_now();
        picture(&j, m, cells, &hw, b, 1920, 0);
        check(us_now() - t0 < 250000, "does not wait for ever");
        check(!memcmp(a, b, sizeof a), "a whole picture although it failed");
        check(!c2d_ok() && c2d_strip(g_frame, 960, 0, 8, 1920, 0, 12, 1000) == -1 && g_calls == f + 1, "not asked again");
        c2d_close();
        check(c2d_stuck() == (way == 2) && c2d_open(&ion, OFDM_MAX_W, OFDM_MAX_H) == -1, "left alone from then on");
        if (way == 2) usleep(350000);
    }
    for (int way = 0; way < 2; way++) {
        memset(&D, 0, sizeof D); pthread_mutex_init(&D.mu, NULL);
        g_missing = way == 0; g_no_instance = way == 1;
        check(c2d_open(&ion, 960, 720) == -1 && !c2d_ok(), "not there: says so");
    }
    check(!g_bad && !g_order, "what the library was given, and the rows' order");
    pic_job_stop(&j);
    printf(fails ? "%d failed\n" : "c2d: all good\n", fails);
    return fails != 0;
}
