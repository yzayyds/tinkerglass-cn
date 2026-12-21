/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The gain control as flown on 2026-12-19, for the receiver "Flown" (ofdm_rx.h): one frame's peak each 1.5 s with a
 * lock and each 150 ms without, or 100 ms after the last look when it clips. agc.h says what is wrong with it. */
#ifndef OFDM_AGC_FLOWN_H
#define OFDM_AGC_FLOWN_H
#include <stdint.h>

/* Is the frontend's state wanted now? (it costs a look, so not every frame) */
static inline int agc_flown_asks(uint32_t peak, uint64_t since) {
    return (peak >= 1850u && since >= 100000u) || since >= 150000u;
}
/* Judged now? */
static inline int agc_flown_due(uint32_t peak, uint64_t since, int locked) {
    return (peak >= 1850u && since >= 100000u) || since >= (locked ? 1500000u : 150000u);
}
static inline int agc_flown_gain(uint32_t peak, int locked, int g, int min, int max) {
    int ng = g;
    if (peak >= 1850u && g > min) ng = g - 9;
    else if (peak > (locked ? 1550u : 1200u) && g > min) ng = g - 6;
    else if (peak < (locked ? 250u : 200u) && g < max) ng = g + 6;
    return ng < min ? min : ng > max ? max : ng;
}
#endif
