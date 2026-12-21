/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cc -Wall -Wextra -Iview -o t test/band_memo_test.c && ./t */
#include <math.h>
#include <stdio.h>
#include "../view/band_memo.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static ofdm_band_t tune(band_memo_t *m, int freq, double c17, double c27, int *tested) {
    ofdm_band_t b = OFDM_BAND_WIDE;
    *tested = !band_memo_take(m, freq, &b);
    if (*tested) {
        const int hit = band_of_cp(c17, c27);
        b = hit == 2 ? OFDM_BAND_WIDE : hit == 1 ? OFDM_BAND_NARROW : band_memo_fallback(m, freq);
    }
    return b;
}
int main(void) {
    int t;
    /* the five tests that went wrong in flight, after a wide picture: at most one try in BAND_RETRY is narrow */
    static const double bad[5][2] = { {.28,.18}, {.15,.13}, {.14,.10}, {.07,.08}, {.19,.08} };
    band_memo_t m = { 0 };
    band_memo_seen(&m, 5658, OFDM_BAND_WIDE);
    int narrow = 0, tests = 0;
    for (int i = 0; i < 100; i++) { narrow += tune(&m, 5658, bad[i % 5][0], bad[i % 5][1], &t) == OFDM_BAND_NARROW; tests += t; }
    CHECK(tests == 100 / BAND_RETRY); CHECK(narrow <= tests);
    /* nothing known: an uncertain test after a wrong one is wide again */
    m = (band_memo_t){ 0 };
    CHECK(tune(&m, 5658, .28, .18, &t) == OFDM_BAND_NARROW && t);
    CHECK(tune(&m, 5658, .07, .08, &t) == OFDM_BAND_WIDE && t);
    /* a narrow transmitter stays narrow; another channel is tested; set to wide it is found within BAND_RETRY tries */
    band_memo_seen(&m, 5658, OFDM_BAND_NARROW);
    CHECK(tune(&m, 5658, .05, .05, &t) == OFDM_BAND_NARROW && !t);
    CHECK(tune(&m, 5806, .05, .62, &t) == OFDM_BAND_WIDE && t);
    int n = 0;
    do n++; while (tune(&m, 5658, .06, .62, &t) != OFDM_BAND_WIDE && n < 99);
    CHECK(n <= BAND_RETRY);
    CHECK(band_of_cp(.2, .6) == 2 && band_of_cp(.6, .2) == 1 && band_of_cp(.1, .1) == 0);
    /* all five were wrong, and none would be narrow now; the weakest right ones of the log still are what they were */
    for (int i = 0; i < 5; i++) CHECK(band_of_many(bad[i][0], bad[i][1]) == 0);
    CHECK(band_of_many(.08, .27) == 2 && band_of_many(.06, .62) == 2 && band_of_many(.34, .07) == 1 && band_of_many(.07, .07) == 0);
    double x[5] = { .5, .1, .3, .2, .4 }, y[4] = { .4, .1, .2, .3 };
    CHECK(band_median(x, 5) == .3 && fabs(band_median(y, 4) - .25) < 1e-12 && band_median(x, 0) == 0.0);
    printf("band_memo: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
