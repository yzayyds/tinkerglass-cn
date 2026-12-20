/* A straight-alpha BGRA canvas (0xAARRGGBB in a uint32_t, little-endian: B G R A in memory, the GFX1
 * ARGB8 pane format) with anti-aliased rounded rectangles and text from .tgf glyph atlases (tinkerglass's
 * format, see tools/gen_fonts.py). Pure C, host-testable.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef CANVAS_H
#define CANVAS_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *blob;
    size_t size;
    int line_h, ascent, count;
    const uint8_t *table, *data;
} tgf_font;

typedef struct {
    int w, h, stride;     /* stride in pixels */
    uint32_t *px;
} canvas_t;

int  tgf_load(tgf_font *f, const char *path);
int  tgf_from_memory(tgf_font *f, const uint8_t *bytes, size_t n);   /* copies the bytes */
void tgf_free(tgf_font *f);

void canvas_clear(canvas_t *c);
void canvas_rect(canvas_t *c, int x, int y, int w, int h, int radius, uint32_t argb);
void canvas_outline(canvas_t *c, int x, int y, int w, int h, int radius, int width, uint32_t argb);
/* Draws s (UTF-8) with its baseline at y. Returns the advance. */
int  canvas_text(canvas_t *c, const tgf_font *f, int x, int baseline, const char *s, uint32_t argb);
int  canvas_text_width(const tgf_font *f, const char *s);

#endif
