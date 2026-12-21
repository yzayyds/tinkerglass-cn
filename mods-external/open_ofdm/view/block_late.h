/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* How late the radio's blocks come, for the log (engine E3T): the samples are an even clock, so a block that arrives later
 * after its last sample than the earliest one of the same two seconds was held up in the radio or on USB. */
#ifndef OFDM_BLOCK_LATE_H
#define OFDM_BLOCK_LATE_H
#include <stdint.h>

typedef struct { uint64_t t0; double at, least, most, sum; uint32_t n; } block_late_t;

/* A block of n samples came at t (us), after `lost` ones that did not; rate in samples a us */
static inline void bl_block(block_late_t *b, uint64_t t, uint32_t n, uint32_t lost, double rate) {
    if (!b->n) { b->t0 = t; b->at = b->sum = b->least = b->most = 0.0; b->n = 1; return; }
    b->at += ((double)n + lost) / rate;
    const double late = (double)(int64_t)(t - b->t0) - b->at;
    if (late < b->least) b->least = late;
    if (late > b->most) b->most = late;
    b->sum += late;
    b->n++;
}

/* Mean and longest since the last call, us */
static inline void bl_take(block_late_t *b, double *mean, double *most) {
    *mean = b->n ? b->sum / b->n - b->least : 0.0;
    *most = b->most - b->least;
    b->n = 0; b->least = b->most = 0.0;
}
#endif
