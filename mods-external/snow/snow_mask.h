/*
 * snow_mask.h — extracts horizontal landing shelves (window tops, cards, and
 * text lines) from clean UI BGRA buffers and/or Embedded Wizard view bounds.
 *
 * Pure integer C11: zero dynamic allocation, zero I/O.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef SNOW_MASK_H
#define SNOW_MASK_H

#include <stdint.h>

#include "snow_sim.h"

/* Scan a BGRA/ARGB (0xAARRGGBB in little-endian uint32_t) UI buffer for
 * window/card top edges (alpha step) and internal text/header top edges
 * (luminance contrast step).
 *
 * offset_x, offset_y: top-left placement of `bgra` on the 1920x1080 screen.
 * stride: pixels per row of `bgra` (>= img_w).
 * premultiplied: 1 if R,G,B are premultiplied by A (tg_popup), 0 if straight.
 *
 * Returns number of shelves written to `out` (<= max_out). */
int snow_mask_scan_bgra(const uint32_t *bgra, int img_w, int img_h, int stride,
                        int offset_x, int offset_y, int premultiplied,
                        snow_shelf_rect *out, int max_out);

/* Append and deduplicate `src[0..nsrc)` into `dst[0..*ndst)` (capacity `max_dst`).
 * Shelves with overlapping X and |dy| <= 3 grid cells are merged/deduplicated. */
void snow_mask_merge(snow_shelf_rect *dst, int *ndst, int max_dst,
                     const snow_shelf_rect *src, int nsrc);

#endif /* SNOW_MASK_H */
