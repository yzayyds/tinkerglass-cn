/* SPDX-License-Identifier: GPL-2.0-or-later */
/* How well the symbols of the pictures came in, counted alike by every receiver (ofdm_status_t evm), so that a log line of
 * one can be held against one of another. One count for every fourth symbol, or for the mean of four: the mean square
 * distance from the nearest point, by the mean power, in steps of 0.5 dB. It saturates: pure noise reads about -8 dB. */
#ifndef OFDM_LINK_STATS_H
#define OFDM_LINK_STATS_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LS_BINS 64
typedef struct { uint32_t n[LS_BINS]; } link_evm_t;     /* bin i: -i / 2 dB down to -(i + 1) / 2 dB; since the start */

/* one thread counts, another reads */
static inline void ls_evm(link_evm_t *h, double err) {
    const double db2 = err > 0.0 ? -20.0 * log10(err) : LS_BINS;
    const int i = db2 < 0.0 ? 0 : db2 >= LS_BINS ? LS_BINS - 1 : (int)db2;
    __atomic_store_n(&h->n[i], h->n[i] + 1u, __ATOMIC_RELAXED);
}
static inline void ls_read(const link_evm_t *h, link_evm_t *out) {
    for (int i = 0; i < LS_BINS; i++) out->n[i] = __atomic_load_n(&h->n[i], __ATOMIC_RELAXED);
}

/* " q=mean/p90/max bad=a/b% n=.." of what came since `was`: the mean of the error (not of its dB), what 90 % of the symbols
 * were better than, the worst; how many were worse than -16 and -13 dB; how many were counted (about 103 a picture of 720p60). */
static inline void ls_line(const link_evm_t *now, link_evm_t *was, char *out, size_t size) {
    uint32_t n = 0, over = 0, b16 = 0, b13 = 0;
    double sum = 0.0;
    int worst = -1, p90 = -1;
    for (int i = 0; i < LS_BINS; i++) n += now->n[i] - was->n[i];
    for (int i = 0; i < LS_BINS; i++) {
        const uint32_t c = now->n[i] - was->n[i];
        if (!c) continue;
        if (worst < 0) worst = i;
        over += c;
        if (p90 < 0 && 10u * over >= n) p90 = i;
        if (i < 32) b16 += c;
        if (i < 26) b13 += c;
        sum += c * pow(10.0, -(i + 0.5) / 20.0);
    }
    *was = *now;
    if (!n) { snprintf(out, size, " q=- bad=- n=0"); return; }
    snprintf(out, size, " q=%.1f/%.1f/%.1fdB bad=%.1f/%.1f%% n=%u", 10.0 * log10(sum / n), -0.5 * p90 - 0.25, -0.5 * worst - 0.25,
             100.0 * b16 / n, 100.0 * b13 / n, n);
}
#endif
