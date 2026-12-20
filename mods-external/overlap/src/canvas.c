/* Canvas drawing. The glyph lookup, UTF-8 reader and blend follow tinkerglass's device/lib/ui/draw.c
 * (AGPL-3.0-or-later, tinkerglass contributors), adapted to a canvas of any size and a baseline.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "canvas.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- fonts ------------------------------------------------------------- */

static int tgf_adopt(tgf_font *f, uint8_t *b, size_t n) {
    if (n < 16 || memcmp(b, "TGF1", 4)) return -1;
    int count = b[10] | b[11] << 8;
    if ((size_t)count > (n - 16) / 20) return -1;
    f->blob = b;
    f->size = n;
    f->line_h = b[6] | b[7] << 8;
    f->ascent = b[8] | b[9] << 8;
    f->count = count;
    f->table = b + 16;
    f->data = f->table + (size_t)count * 20;
    return 0;
}

int tgf_load(tgf_font *f, const char *path) {
    memset(f, 0, sizeof *f);
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    rewind(fp);
    if (n < 16 || n > (4 << 20)) { fclose(fp); return -1; }
    uint8_t *b = malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, fp) != (size_t)n) { fclose(fp); free(b); return -1; }
    fclose(fp);
    if (tgf_adopt(f, b, (size_t)n) < 0) { free(b); return -1; }
    return 0;
}

int tgf_from_memory(tgf_font *f, const uint8_t *bytes, size_t n) {
    memset(f, 0, sizeof *f);
    uint8_t *b = malloc(n);
    if (!b) return -1;
    memcpy(b, bytes, n);
    if (tgf_adopt(f, b, n) < 0) { free(b); return -1; }
    return 0;
}

void tgf_free(tgf_font *f) { free(f->blob); memset(f, 0, sizeof *f); }

typedef struct { uint16_t w, h; int16_t xo, yo; uint16_t adv; uint32_t off; } glyph_t;

static int glyph(const tgf_font *f, uint32_t cp, glyph_t *g) {
    if (!f->blob) return -1;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < f->count; i++) {
            const uint8_t *e = f->table + (size_t)i * 20;
            uint32_t c = e[0] | e[1] << 8 | e[2] << 16 | (uint32_t)e[3] << 24;
            if (c != cp) continue;
            g->w = (uint16_t)(e[4] | e[5] << 8);
            g->h = (uint16_t)(e[6] | e[7] << 8);
            g->xo = (int16_t)(e[8] | e[9] << 8);
            g->yo = (int16_t)(e[10] | e[11] << 8);
            g->adv = (uint16_t)(e[12] | e[13] << 8);
            g->off = e[16] | e[17] << 8 | e[18] << 16 | (uint32_t)e[19] << 24;
            size_t size = f->size - (size_t)(f->data - f->blob);
            if (g->off > size || (size_t)g->w * g->h > size - g->off) return -1;
            return 0;
        }
        cp = '?';
    }
    return -1;
}

static uint32_t utf8_next(const char **s) {
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t c = *p++;
    int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (c >= 0x80 && !more) { *s = (const char *)p; return '?'; }
    if (more) c &= 0x3f >> more;
    while (more--) {
        if ((*p & 0xc0) != 0x80) { *s = (const char *)p; return '?'; }
        c = c << 6 | (*p++ & 0x3f);
    }
    *s = (const char *)p;
    return c;
}

/* ---- pixels ------------------------------------------------------------ */

/* source over destination, both straight alpha */
static inline void blend(uint32_t *d, uint32_t argb, unsigned cov) {
    unsigned a = ((argb >> 24) * cov + 127) / 255;
    if (!a) return;
    if (a == 255) { *d = argb | 0xff000000u; return; }
    uint32_t s = *d;
    unsigned da = s >> 24;
    unsigned dw = da * (255 - a) / 255;
    unsigned oa = a + dw;
    unsigned r = (((argb >> 16) & 255) * a + ((s >> 16) & 255) * dw + oa / 2) / oa;
    unsigned g = (((argb >> 8) & 255) * a + ((s >> 8) & 255) * dw + oa / 2) / oa;
    unsigned b = ((argb & 255) * a + (s & 255) * dw + oa / 2) / oa;
    *d = oa << 24 | r << 16 | g << 8 | b;
}

void canvas_clear(canvas_t *c) {
    for (int y = 0; y < c->h; y++) memset(c->px + (size_t)y * c->stride, 0, (size_t)c->w * 4);
}

/* coverage of pixel (px, py) by a rounded rectangle, 0..255 (4x4 supersampling at the corners only) */
static unsigned corner_cov(int px, int py, int x, int y, int w, int h, int r) {
    int cx = px < x + r ? x + r : px >= x + w - r ? x + w - r : -1;
    int cy = py < y + r ? y + r : py >= y + h - r ? y + h - r : -1;
    if (cx < 0 || cy < 0 || r <= 0) return 255;
    unsigned in = 0;
    for (int sy = 0; sy < 4; sy++)
        for (int sx = 0; sx < 4; sx++) {
            float dx = px + (sx + 0.5f) / 4 - cx, dy = py + (sy + 0.5f) / 4 - cy;
            in += dx * dx + dy * dy <= (float)r * r;
        }
    return in * 255 / 16;
}

void canvas_rect(canvas_t *c, int x, int y, int w, int h, int r, uint32_t argb) {
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int py = y < 0 ? 0 : y; py < y + h && py < c->h; py++) {
        uint32_t *row = c->px + (size_t)py * c->stride;
        for (int px = x < 0 ? 0 : x; px < x + w && px < c->w; px++) {
            unsigned cov = corner_cov(px, py, x, y, w, h, r);
            if (cov) blend(&row[px], argb, cov);
        }
    }
}

void canvas_outline(canvas_t *c, int x, int y, int w, int h, int r, int t, uint32_t argb) {
    for (int py = y < 0 ? 0 : y; py < y + h && py < c->h; py++) {
        uint32_t *row = c->px + (size_t)py * c->stride;
        for (int px = x < 0 ? 0 : x; px < x + w && px < c->w; px++) {
            unsigned outer = corner_cov(px, py, x, y, w, h, r);
            int inner_r = r - t > 0 ? r - t : 0;
            unsigned inner = (px >= x + t && px < x + w - t && py >= y + t && py < y + h - t)
                ? corner_cov(px, py, x + t, y + t, w - 2 * t, h - 2 * t, inner_r) : 0;
            unsigned cov = outer > inner ? outer - inner : 0;
            if (cov) blend(&row[px], argb, cov);
        }
    }
}

int canvas_text_width(const tgf_font *f, const char *s) {
    if (!s) return 0;
    int w = 0;
    glyph_t g;
    while (*s) if (glyph(f, utf8_next(&s), &g) == 0) w += g.adv;
    return w;
}

int canvas_text(canvas_t *c, const tgf_font *f, int x, int baseline, const char *s, uint32_t argb) {
    if (!s || !f->blob) return 0;
    int top = baseline - f->ascent, pen = x;
    glyph_t g;
    while (*s) {
        if (glyph(f, utf8_next(&s), &g) < 0) continue;
        const uint8_t *a = f->data + g.off;
        for (int gy = 0; gy < g.h; gy++) {
            int py = top + g.yo + gy;
            if (py < 0 || py >= c->h) continue;
            uint32_t *row = c->px + (size_t)py * c->stride;
            for (int gx = 0; gx < g.w; gx++) {
                int px = pen + g.xo + gx;
                if (px < 0 || px >= c->w) continue;
                unsigned cov = a[gy * g.w + gx];
                if (cov) blend(&row[px], argb, cov);
            }
        }
        pen += g.adv;
    }
    return pen - x;
}
