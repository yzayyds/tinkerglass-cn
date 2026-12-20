/*
 * lookup_patch.h — zero-flicker two-layer direct gfx0 scanout BGRA stamper.
 *
 * Layer 1 (glow): Top-edge soft amber glow bar (saved once into glow_orig[],
 *   updated only when glow_level changes; steady state does 0 dmabuf writes).
 * Layer 2 (reticle): Center-point neutral horizon dot + roll wings (saved in
 *   ret[] and restored in exact reverse order).
 *
 * Calling lookup_patch_restore() restores Layer 2 then Layer 1 in reverse order
 * so the clean framebuffer matches bit-for-bit before any EW redraw or hide.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef LOOKUP_PATCH_H
#define LOOKUP_PATCH_H

#include <stdint.h>

#include "lookup_imu.h"

#define LOOKUP_GLOW_MAX_PX  54000  /* >= 1800 x 28 top-edge amber glow */
#define LOOKUP_RET_MAX_PX    4096  /* center anchor + moving dot & wings */

typedef struct lookup_saved_px {
    uint32_t offset; /* y * stride + x */
    uint32_t orig;   /* exact BGRA pixel prior to blend */
} lookup_saved_px;

typedef struct lookup_patch_state {
    uint32_t *fb;    /* framebuffer currently patched (NULL if clean) */
    int w;
    int h;
    int stride;

    int glow_active;
    int glow_x0;
    int glow_x1;
    int glow_h;
    uint32_t glow_count;
    uint8_t last_glow_level;

    uint32_t ret_count;
    uint32_t last_ret_key;

    uint32_t glow_orig[LOOKUP_GLOW_MAX_PX];
    lookup_saved_px ret[LOOKUP_RET_MAX_PX];
} lookup_patch_state;

void lookup_patch_init(lookup_patch_state *st);

/* Restore reticle then top-edge glow in reverse order so `fb` matches the
 * clean framebuffer bit-for-bit. */
void lookup_patch_restore(lookup_patch_state *st);

/* Stamp/update visible Look Up layers onto `fb`. Returns active patched pixels. */
uint32_t lookup_patch_stamp(lookup_patch_state *st, const lookup_visual *vis,
                            uint32_t *fb, int w, int h, int stride);

#endif /* LOOKUP_PATCH_H */
