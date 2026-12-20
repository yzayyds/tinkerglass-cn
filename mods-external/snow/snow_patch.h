/*
 * snow_patch.h — zero-flicker two-layer direct front-buffer BGRA stamper.
 *
 * Layer 1 (drift): persistent in-place hash-indexed drift pixels; unchanged
 *   drift pixels are NEVER erased or rewritten between frames, completely
 *   eliminating scanout flicker on static screens and cutting dmabuf traffic
 *   by 6-10x on snow-covered UIs.
 * Layer 2 (dyn): moving flakes, Xmas sprites, rain streaks, confetti pieces,
 *   and landing sparks; restored cleanly in reverse order each tick.
 *
 * Before any EW redraw (or disable/hide), snow_patch_restore() restores dyn
 * then drift in reverse order to recover the exact clean framebuffer bit-for-bit.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef SNOW_PATCH_H
#define SNOW_PATCH_H

#include <stdint.h>

#include "snow_sim.h"

#define SNOW_DRIFT_MAX_PX  65536   /* 64K persistent drift pixels */
#define SNOW_DRIFT_HT_SIZE 131072  /* 128K open-addressing hash buckets (load <= 0.5) */
#define SNOW_DYN_MAX_PX    65536   /* 64K moving particle pixels */

typedef struct snow_drift_px {
    uint32_t offset; /* y * stride + x */
    uint32_t orig;   /* exact clean BGRA pixel prior to drift blend */
    uint32_t cur;    /* last blended BGRA pixel written to fb */
    uint32_t gen;    /* sweep generation for in-place melt/removal */
} snow_drift_px;

typedef struct snow_saved_px {
    uint32_t offset; /* y * stride + x */
    uint32_t orig;   /* exact pixel prior to dynamic particle blend */
} snow_saved_px;

typedef struct snow_patch_state {
    uint32_t *fb;    /* framebuffer currently patched (NULL if clean) */
    int w;
    int h;
    int stride;
    uint32_t drift_gen;
    uint32_t last_drift_epoch;
    uint32_t drift_count;
    uint32_t dyn_count;
    snow_drift_px drift[SNOW_DRIFT_MAX_PX];
    uint32_t drift_ht[SNOW_DRIFT_HT_SIZE]; /* 0 = empty, else (index + 1) */
    snow_saved_px dyn[SNOW_DYN_MAX_PX];
} snow_patch_state;

void snow_patch_init(snow_patch_state *st);

/* Restore all dynamic particles and persistent drifts in reverse order so the
 * framebuffer matches the exact original clean pixels bit-for-bit. */
void snow_patch_restore(snow_patch_state *st);

/* Incrementally sync persistent drifts (only touching changed/melted pixels)
 * and stamp current moving particles onto `fb`. Returns active patched pixels. */
uint32_t snow_patch_stamp(snow_patch_state *st, const snow_sim *sim,
                          uint32_t *fb, int w, int h, int stride);

#endif /* SNOW_PATCH_H */
