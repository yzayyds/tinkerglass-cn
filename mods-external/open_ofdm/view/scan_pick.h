/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * scan_pick — which of the scan's hits is the transmitter's own channel.
 *
 * Channels lie as close as 6 MHz (F4 5800, R5 5806) and one transmitter is 23 MHz wide, so it shows on its neighbours
 * just as strong: a 3.5" quad on R5 read -40 dBm on both (on the goggles, 2026-12-18). But tuned beside it, one end of the
 * spectrum is empty. scan_side() measures that, scan_pick() takes the strongest and, among its neighbours, the one whose
 * ends are alike.
 */
#ifndef OFDM_SCAN_PICK_H
#define OFDM_SCAN_PICK_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#define SCAN_NEAR_MHZ  12       /* channels that can be the same transmitter's */
#define SCAN_ALIKE_DB  6        /* as strong as the strongest */
#define SCAN_OWN_MHZ   30       /* a hit farther off is somebody else */
#define SCAN_NO_SIDE   99.0

typedef struct { int freq, dbm, hit; double side; } scan_hit_t;     /* side: dB, SCAN_NO_SIDE: not measured */

/* Power from 6.5 to 9 MHz above the middle over that below, dB: near 0 on the transmitter's own channel */
static inline double scan_side(const int16_t *iq, size_t pairs, double fs_mhz) {
    enum { N = 256, F = 6 };
    if (pairs < N) return SCAN_NO_SIDE;
    double p[2] = { 0, 0 };
    for (int f = 0; f < 2 * F; f++) {
        const double w = (f < F ? 1.0 : -1.0) * (6.5 + 0.5 * (f % F)) * 2.0 * M_PI / fs_mhz;
        float c[N], s[N];
        for (int i = 0; i < N; i++) {
            const double hann = 0.5 - 0.5 * cos(2.0 * M_PI * (i + 0.5) / N);
            c[i] = (float)(hann * cos(w * i)); s[i] = (float)(hann * sin(w * i));
        }
        for (size_t b = 0; b + N <= pairs; b += 2 * N) {
            float re = 0, im = 0;
            for (int i = 0; i < N; i++) {
                const float x = iq[2 * (b + (size_t)i)], y = iq[2 * (b + (size_t)i) + 1];
                re += x * c[i] + y * s[i]; im += y * c[i] - x * s[i];
            }
            p[f >= F] += (double)re * re + (double)im * im;
        }
    }
    return 10.0 * log10((p[0] + 1.0) / (p[1] + 1.0));
}

/* The index of the channel to watch, -1: none. *sole: nobody else is on the air, so it can be opened without asking */
static inline int scan_pick(const scan_hit_t *h, int n, int *sole) {
    int top = -1, best;
    *sole = 0;
    for (int i = 0; i < n; i++) if (h[i].hit && (top < 0 || h[i].dbm > h[top].dbm)) top = i;
    if (top < 0) return -1;
    best = top;
    for (int i = 0; i < n; i++)
        if (h[i].hit && h[i].dbm >= h[top].dbm - SCAN_ALIKE_DB && abs(h[i].freq - h[top].freq) <= SCAN_NEAR_MHZ &&
            h[i].side != SCAN_NO_SIDE && h[best].side != SCAN_NO_SIDE && fabs(h[i].side) < fabs(h[best].side)) best = i;
    *sole = 1;
    for (int i = 0; i < n; i++) if (h[i].hit && abs(h[i].freq - h[best].freq) > SCAN_OWN_MHZ) *sole = 0;
    return best;
}
#endif /* OFDM_SCAN_PICK_H */
