/*
 * snow_render.h — fast premultiplied-BGRA snow + drift renderer with sparse
 * dirty-region clearing for DJI Goggles 3 (1920x1080) and host previews.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef SNOW_RENDER_H
#define SNOW_RENDER_H

#include <stdint.h>

#include "snow_sim.h"

typedef struct snow_rect {
    int x0;
    int y0;
    int x1;
    int y1;
} snow_rect;

typedef struct snow_span {
    int16_t x0;
    int16_t y0;
    int16_t x1;
    int16_t y1;
} snow_span;

typedef struct snow_render_state {
    int n_flakes;
    int n_drifts;
    snow_span prev_flakes[SNOW_MAX_FLAKES];
    snow_span prev_drifts[SNOW_MAX_SHELVES];
} snow_render_state;

void snow_render_init(snow_render_state *st);

/* Clear previously drawn snow footprints from `dst_bgra` without touching the
 * rest of the 1920x1080 buffer. Returns 1 if anything was cleared. */
int snow_render_clear_bgra(snow_render_state *st, uint8_t *dst_bgra,
                           int dst_w, int dst_h, int pitch_bytes,
                           snow_rect *dirty_out);

/* Sparse-erase previous snow, draw current drifts and snowflakes (premultiplied
 * 0xAARRGGBB), and report the bitmap-space dirty bounding box.
 * Supports 1920x1080 (scale=2), 960x540 (scale=1), and arbitrary scaled targets
 * such as 640x360 (scale=0 auto-fits SNOW_GRID_W x SNOW_GRID_H into dst_w x dst_h).
 * Returns 1 if dirty_out is non-empty. */
int snow_render_update_bgra(snow_render_state *st, const snow_sim *sim,
                            uint8_t *dst_bgra, int dst_w, int dst_h,
                            int pitch_bytes, int scale, snow_rect *dirty_out);

/* Render a single shelf's snowdrift 1:1 (scale=2 screen px) into a compact
 * horizontal strip buffer (width >= (s->x1 - s->x0) * 2, height == strip_h,
 * baseline at row strip_h - 2). Clears only the active strip width. */
void snow_render_shelf_strip_bgra(const snow_shelf *s, uint8_t *dst_bgra,
                                  int strip_w, int strip_h, int pitch_bytes);

/* Alpha-composite snow directly over an existing straight/opaque 0xAARRGGBB
 * canvas (used for host visual previews without allocating an overlay buffer). */
void snow_render_composite_argb(const snow_sim *sim, uint32_t *canvas,
                                int w, int h, int stride, int scale);

#endif /* SNOW_RENDER_H */
