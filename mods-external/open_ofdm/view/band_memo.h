/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* RF Band "Auto": wide (27 MS/s) or narrow (17 MS/s), from the cyclic prefix and from what gave a picture before.
 *
 * On a weak signal the prefix test is noise: in flight (2026-12, 5658 MHz, 720p60) it said narrow with 0.28 against 0.18
 * and 0.19 against 0.08, and the uncertain tests after it (0.07 against 0.08) kept narrow, where a wide signal can never
 * lock. A transmitter does not change its bandwidth in flight, so a band that gave a picture on this channel is taken
 * again without a test. Every BAND_RETRY-th try in a row tests all the same: the VTX may have been set to the other. */
#ifndef OFDM_BAND_MEMO_H
#define OFDM_BAND_MEMO_H
#include "ofdm_mode.h"

#define BAND_CP_MIN  0.18       /* a score from here on counts as a prefix */
#define BAND_RETRY   5          /* tries of 3 s each */
#define BAND_FRAMES  10         /* whole pictures that make a band known */

typedef struct { int known, freq, tries; ofdm_band_t band; } band_memo_t;     /* all zero: nothing known */

static inline void band_memo_seen(band_memo_t *m, int freq, ofdm_band_t band) {
    m->known = 1; m->freq = freq; m->band = band; m->tries = 0;
}

/* Before a tune: 1 and the band when no test is needed */
static inline int band_memo_take(band_memo_t *m, int freq, ofdm_band_t *band) {
    if (!m->known || m->freq != freq || ++m->tries % BAND_RETRY == 0) return 0;
    *band = m->band;
    return 1;
}

/* What an uncertain test falls back to: never the last guess */
static inline ofdm_band_t band_memo_fallback(const band_memo_t *m, int freq) {
    return m->known && m->freq == freq ? m->band : OFDM_BAND_WIDE;
}

/* 0 none, 1 narrow, 2 wide: the stronger of the two, as the picker's scan file has it */
static inline int band_of_cp(double cp17, double cp27) {
    if (cp27 >= BAND_CP_MIN && cp27 >= cp17) return 2;
    return cp17 >= BAND_CP_MIN ? 1 : 0;
}

/* From the medians of BAND_PARTS such scores, each of BAND_PAIRS samples. Without a signal they are 0.07 to 0.08, both
 * alike; a signal strong enough for a picture has 0.5 and more in its own band. Narrow has to be as clear as fpvDROID asks
 * (dsp/hdz/band.h, measured there on a narrow transmitter), which none of the five wrong tests was; wide is what is
 * taken without a test too, so it only has to lead. */
#define BAND_PARTS  8
#define BAND_PAIRS  65536u
static inline int band_of_many(double cp17, double cp27) {
    if (cp17 >= 0.24 && cp17 >= cp27 + 0.14) return 1;
    return cp27 >= 0.12 && cp27 >= cp17 + 0.04 ? 2 : 0;
}
static inline double band_median(double *x, int n) {
    for (int i = 1; i < n; i++) {
        const double v = x[i]; int j = i;
        for (; j > 0 && x[j - 1] > v; j--) x[j] = x[j - 1];
        x[j] = v;
    }
    return n ? 0.5 * (x[(n - 1) / 2] + x[n / 2]) : 0.0;
}
#endif
