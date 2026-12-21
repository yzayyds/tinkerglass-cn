/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Mending of broken blocks (view/ofdm_blocks.c), on an arm64 host:
 * cc -Wall -Wextra -O2 -ffast-math -Iview -o t test/mend_test.c view/ofdm_blocks.c view/ofdm_tables.c -lm && ./t */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../view/ofdm_blocks.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define W 960
#define H 720
#define CELLS (90 * 60 * 62)
typedef struct { uint8_t y[W * H], uv[W * H / 2]; } pic_t;
static const ofdm_mode_t *M;
static unsigned long long r = 88172645463325252ull;
static unsigned rnd(void) { r ^= r << 13; r ^= r >> 7; r ^= r << 17; return (unsigned)(r >> 20); }

static void put(uint8_t *b, int at, int n, int v) { for (int i = 0; i < n; i++) b[at + i] = (uint8_t)(v >> (n - 1 - i) & 1); }
/* a flat luma block of mean m (in steps of 2/3 level from 128), as small as it can be */
static void flat(uint8_t *cells, int m) {
    static const uint8_t CODE[9] = { 0, 7, 8, 10, 13, 17, 22, 32, 40 };     /* OFDM_LUMA_TAB: L = 0..8, w = 0 */
    uint8_t b[88] = { 0 };
    int L = 0, a = abs(m);
    while (a >> L) L++;
    put(b, 0, 6, CODE[L]);
    b[21] = m < 0;
    put(b, 25, L, a);
    for (int c = 0; c < 22; c++) cells[c] = (uint8_t)(b[2 * c] | b[2 * c + 1] << 1 | b[44 + 2 * c] << 2 | b[45 + 2 * c] << 3);
}
static void ramp(uint8_t *cells, int turn) {
    memset(cells, 0, CELLS);
    for (int q = 0; q < 90; q++) for (int u = 0; u < 60; u++) for (int j = 0; j < 2; j++)
        flat(cells + (q * 60 + u) * 62 + 22 * j, turn ? 2 * u + j - q : q + 2 * u + j - 100);
}
static void draw(const uint8_t *cells, ofdm_hide_t *h, pic_t *p) {
    if (h) ofdm_hide_mode(h, M);
    for (int q = 0; q < 90; q++) ofdm_decode_row_nv12_hide(M, cells + q * 3720, 3720, q, q, p->y, p->uv, W, h);
}
/* blocks more than `by` levels off somewhere */
static int off(const pic_t *a, const pic_t *b, int by) {
    int n = 0;
    for (int q = 0; q < 90 * 120; q++) {
        int bad = 0;
        for (int i = 0; i < 64; i++) {
            const int at = (q / 120 * 8 + i / 8) * W + q % 120 * 8 + i % 8;
            bad |= abs(a->y[at] - b->y[at]) > by;
        }
        n += bad;
    }
    return n;
}
static void fresh(ofdm_hide_t *h) { CHECK(ofdm_hide_init(h) == 0); h->soft = h->graded = 1; }

int main(void) {
#if defined(__aarch64__)
    static uint8_t a[CELLS + 96], b[CELLS + 96], c[CELLS + 96];
    static pic_t want, got, alone;
    ofdm_hide_t h, g;
    M = OFDM_MODES[0];
    ofdm_blocks_init();
    fresh(&h);
    /* nothing doubted: as without, whatever the cells */
    for (int i = 0; i < CELLS; i++) a[i] = rnd() & 15;
    draw(a, NULL, &want); draw(a, &h, &got);
    CHECK(!memcmp(&want, &got, sizeof got));
    /* wrong bits of headers and means that are in doubt are found: all but what is small, or reads as well the wrong way */
    ramp(a, 0);
    draw(a, NULL, &want);
    memcpy(b, a, sizeof b);
    for (int q = 1; q < 90; q += 2) for (int u = 1; u < 60; u += 12) {
        static const uint8_t BIT[6] = { 1, 3, 21, 26, 27, 5 };
        uint8_t *const cell = b + (q * 60 + u) * 62 + BIT[rnd() % 6] / 2;
        const int bit = rnd() & 1;
        *cell ^= (uint8_t)(1 << bit);
        *cell |= (uint8_t)(3 << (bit ? OFDM_GRADE_Q : OFDM_GRADE_I));
    }
    memcpy(c, b, sizeof c);
    for (int i = 0; i < CELLS; i++) c[i] &= 15;
    draw(c, NULL, &got);
    const int broken = off(&want, &got, 12), ruined = off(&want, &got, 24);
    CHECK(broken > 60 && ruined > 30);
    draw(b, &h, &got);
    CHECK(off(&want, &got, 12) * 5 < broken);
    CHECK(off(&want, &got, 24) * 15 < ruined);
    /* nothing old: a picture comes out the same after any other as with nothing before it, with time and without */
    for (int hurry = 0; hurry < 2; hurry++) {
        for (int i = 0; i < CELLS; i++) { c[i] = (uint8_t)rnd(); b[i] = (uint8_t)(b[i] ^ (rnd() % 9 ? 0 : rnd())); }
        fresh(&g);
        h.hurry = g.hurry = hurry;
        draw(b, &g, &alone);
        draw(c, &h, &got); ramp(a, 1); draw(a, &h, &got); draw(b, &h, &got);
        CHECK(!memcmp(&alone, &got, sizeof got));
        /* nor is a row whose upper neighbour did not come tied to what was there before */
        ofdm_hide_mode(&h, M); ofdm_hide_mode(&g, M);
        ofdm_decode_row_nv12_hide(M, b + 3720 * 5, 3720, 5, 0, got.y, got.uv, W, &h);
        draw(a, &g, &alone); ofdm_hide_mode(&g, M);
        ofdm_decode_row_nv12_hide(M, b + 3720 * 5, 3720, 5, 0, alone.y, alone.uv, W, &g);
        CHECK(!memcmp(got.y, alone.y, W * 8) && !memcmp(got.uv, alone.uv, W * 4));
        ofdm_hide_free(&g);
    }
    ofdm_hide_free(&h);
#else
    (void)rnd; (void)ramp; (void)draw; (void)off; (void)fresh;
#endif
    printf(fails ? "%d failed\n" : "ok\n", fails);
    return fails != 0;
}
