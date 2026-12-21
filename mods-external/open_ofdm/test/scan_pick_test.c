/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cc -O1 -Wall -Wextra -Iview -o t test/scan_pick_test.c -lm && ./t : the scan's choice of channel */
#include <stdio.h>
#include "../view/scan_pick.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* Noise of `wide` MHz around `off` MHz, at 20.48 MS/s: what a channel sees of a transmitter `off` MHz away */
static void heard(int16_t *iq, int n, double off, double wide) {
    static double ph[400], w[400];
    const int k = 400;
    unsigned long long r = 88172645463325252ull;
    for (int i = 0; i < k; i++) { r ^= r << 13; r ^= r >> 7; r ^= r << 17; ph[i] = (double)(r >> 40); w[i] = off + wide * ((i + 0.5) / k - 0.5); }
    for (int j = 0; j < n; j++) {
        double re = 0, im = 0;
        for (int i = 0; i < k; i++) {
            if (fabs(w[i]) > 10.0) continue;    /* the radio's own filter */
            const double a = ph[i] + 2 * M_PI * w[i] / 20.48 * j;
            re += cos(a); im += sin(a);
        }
        r ^= r << 13; r ^= r >> 7; r ^= r << 17;
        iq[2 * j] = (int16_t)(60 * re + (double)(r & 127) - 64); iq[2 * j + 1] = (int16_t)(60 * im + (double)(r >> 20 & 127) - 64);
    }
}

int main(void) {
    static int16_t iq[2 * 8192];
    heard(iq, 8192, 0, 23.4); const double own = scan_side(iq, 8192, 20.48);
    heard(iq, 8192, 6, 23.4); const double below = scan_side(iq, 8192, 20.48);       /* F4 when the transmitter is on R5 */
    heard(iq, 8192, -10, 23.4); const double above = scan_side(iq, 8192, 20.48);
    heard(iq, 8192, 0, 14.7); const double narrow = scan_side(iq, 8192, 20.48);
    CHECK(fabs(own) < 2 && fabs(narrow) < 2); CHECK(below > 5 && above < -5);
    CHECK(scan_side(iq, 100, 20.48) == SCAN_NO_SIDE);

    int sole;
    /* as read on the goggles, a 3.5" quad on R5 (5806), after the 12 dB rule of the picker; the ends are assumed */
    scan_hit_t h[] = { { 5800, -40, 2, below }, { 5806, -40, 2, own }, { 5769, -56, 0, 0 }, { 5843, -57, 0, 0 } };
    CHECK(scan_pick(h, 4, &sole) == 1 && sole);
    h[0].dbm = -38; CHECK(scan_pick(h, 4, &sole) == 1 && sole);                         /* a little louder beside it */
    h[0].dbm = -30; CHECK(scan_pick(h, 4, &sole) == 0);                                 /* a lot: that is the one */
    h[0].dbm = -40; h[0].side = h[1].side = SCAN_NO_SIDE; CHECK(scan_pick(h, 4, &sole) == 0);      /* an old file: the first strongest, as before */
    h[0].side = below; h[1].side = own;
    h[3].hit = 2; h[3].dbm = -45; CHECK(scan_pick(h, 4, &sole) == 1 && !sole);          /* a second quad on R6 */
    for (int i = 0; i < 4; i++) h[i].hit = 0;
    CHECK(scan_pick(h, 4, &sole) == -1 && !sole);
    printf("scan_pick: %s (own %.1f, 6 MHz %.1f, -10 MHz %.1f, narrow %.1f dB)\n", fails ? "FAIL" : "ok", own, below, above, narrow);
    return fails != 0;
}
