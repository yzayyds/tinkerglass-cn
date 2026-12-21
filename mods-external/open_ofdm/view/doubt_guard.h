/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Engine E3T, receiver v4: graded doubts (ofdm_frontend_set_doubt 3, for "Broken blocks: Hide") cost the equalizer's
 * thread, which has no time to spare, some 9 % more. When that thread falls behind and samples are dropped, the doubts go
 * down to the sign only (2, about a third of the cost): blocks are hidden a little worse, but no pictures are lost. They go
 * back up after a calm while, which is twice as long after each fall (flights of 2026-12-20/21: graded, 260-550 dropped
 * blocks in 2 s and 10-30 pictures; without doubts 50-130 and some 110 pictures; the equalizer took 38.6-39.1 us of a
 * 39 us symbol in both, so its time alone does not tell). */
#ifndef OFDM_DOUBT_GUARD_H
#define OFDM_DOUBT_GUARD_H
#include <stdint.h>

#define DG_WINDOW_US   600000u  /* looked at so often */
#define DG_FALL_DROPS  100.0    /* blocks dropped a second, from which on it falls */
#define DG_HOT_DROPS   60.0     /* or from this many, with the equalizer at its limit */
#define DG_HOT_US      38.9     /* us a symbol */
#define DG_CALM_DROPS  40.0     /* calm: fewer than this, */
#define DG_CALM_US     38.0     /* and the equalizer under this */
#define DG_CALM_FIRST  10       /* windows calm in a row before it goes up again: 6 s, then 12, 24, at most 48 */
#define DG_CALM_MOST   80

typedef struct {
    int      low;               /* 1: the doubts are down to the sign */
    int      calm, need;        /* windows calm in a row; needed */
    unsigned falls;
    uint64_t t0, eq0, syms0;
    uint32_t drops0;
    int      started;
} doubt_guard_t;

static inline void dg_init(doubt_guard_t *g) { *g = (doubt_guard_t){ .need = DG_CALM_FIRST }; }

/* now: us; drops: blocks dropped since the start; eq_us: the equalizer's busy time, syms: symbols, both since the start.
 * Returns +1 when it has just gone down, -1 when back up, else 0. */
static inline int dg_step(doubt_guard_t *g, uint64_t now, uint32_t drops, uint64_t eq_us, uint64_t syms) {
    if (!g->started) { g->started = 1; g->t0 = now; g->drops0 = drops; g->eq0 = eq_us; g->syms0 = syms; return 0; }
    if (now - g->t0 < DG_WINDOW_US) return 0;
    const double s = (double)(now - g->t0) * 1e-6, per_s = (double)(uint32_t)(drops - g->drops0) / s;
    const double us = syms > g->syms0 ? (double)(eq_us - g->eq0) / (double)(syms - g->syms0) : 0.0;
    g->t0 = now; g->drops0 = drops; g->eq0 = eq_us; g->syms0 = syms;
    if (!g->low) {
        if (per_s < DG_FALL_DROPS && !(per_s >= DG_HOT_DROPS && us > DG_HOT_US)) return 0;
        g->low = 1; g->calm = 0; g->falls++;
        if (g->falls > 1 && g->need < DG_CALM_MOST) g->need *= 2;
        return 1;
    }
    g->calm = per_s < DG_CALM_DROPS && us < DG_CALM_US ? g->calm + 1 : 0;
    if (g->calm < g->need) return 0;
    g->low = 0; g->calm = 0;
    return -1;
}
#endif
