/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* A rimmed character of the 5x7 font as hud_text_rim() draws it, byte for byte, but a line at a time from a table instead
 * of some 70 small fills. A row of cells with OSD took twice as long as one without, longer than a row takes to arrive:
 * the picture thread fell behind in the OSD's lines, and the panel has to stay behind the latest row. */
#ifndef OFDM_OSD_TEXT_H
#define OFDM_OSD_TEXT_H
#include <stdint.h>
#include <string.h>
#include "ofdm_hud.h"

#define OSD_TEXT_MAX 6                  /* the largest scale it has room for */
#define OSD_TEXT_W   (5 * OSD_TEXT_MAX + 2)

/* Per five dots of a glyph's row, over the character's width and its rim's: the dots, and the dots and their sides */
typedef struct { int scale; uint8_t dot[32][OSD_TEXT_W], wide[32][OSD_TEXT_W]; } osd_text_t;

static inline void osd_text_table(osd_text_t *t, int scale) {
    memset(t, 0, sizeof *t);
    for (int g = 1; g < 32; g++)
        for (int x = 0; x < 5 * scale; x++)
            if (g & (1 << (4 - x / scale))) {
                t->dot[g][x + 1] = 0xff;
                t->wide[g][x] = t->wide[g][x + 2] = 0xff;
            }
    t->scale = scale;
}

static inline void osd_text_rim(osd_text_t *t, uint8_t *y, int w, int h, int stride, int x0, int y0, int scale, char c, uint8_t luma) {
    if (scale < 1 || scale > OSD_TEXT_MAX || x0 < 1 || x0 - 1 + OSD_TEXT_W > w) {
        const char s[2] = { c, 0 };
        hud_text_rim(y, w, h, stride, x0, y0, scale, s, luma);
        return;
    }
    if (t->scale != scale) osd_text_table(t, scale);
    uint8_t g[7];
    hud_glyph(c, g);
    const int n = 7 * scale;
    for (int r = y0 < 1 ? -y0 : -1; r <= n && y0 + r < h; r++) {
        const unsigned here = r >= 0 && r < n ? g[r / scale] & 31u : 0u;
        const uint8_t *up = t->dot[r >= 1 ? g[(r - 1) / scale] & 31u : 0u], *down = t->dot[r + 1 < n ? g[(r + 1) / scale] & 31u : 0u];
        const uint8_t *on = t->dot[here], *side = t->wide[here];
        uint8_t *d = y + (long)(y0 + r) * stride + x0 - 1;
        for (int x = 0; x < OSD_TEXT_W; x++) {
            const uint8_t rim = up[x] | down[x] | side[x], v = (uint8_t)((d[x] & ~rim) | (16 & rim));
            d[x] = (uint8_t)((v & ~on[x]) | (luma & on[x]));
        }
    }
}
#endif /* OFDM_OSD_TEXT_H */
