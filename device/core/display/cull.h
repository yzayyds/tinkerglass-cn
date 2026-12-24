/*
 * cull.h — which of the UI's views an open popup's card hides completely, so core.display can skip
 * drawing them. The UI paints in software and paints what is under the card too: DJI's status icons
 * there cost ~100 ms per repaint of the card (each is unpacked again), the card itself ~10 ms.
 *
 * What hides is read from the pixels, not assumed: a tile counts only when every pixel of it is
 * opaque, so round corners and translucent themes hide nothing.
 *
 * Header-only so a host test can drive it. SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef CULL_H
#define CULL_H

#include <stdint.h>
#include <string.h>

#define CULL_TILE 16
#define CULL_COLS ((1920 + CULL_TILE - 1) / CULL_TILE)
#define CULL_ROWS ((1080 + CULL_TILE - 1) / CULL_TILE)

typedef struct {
    int w, h;                                    /* the card; 0: hides nothing */
    unsigned char opaque[CULL_ROWS][CULL_COLS];
} cull_map;

static inline void cull_reset(cull_map *m, int w, int h) {
    memset(m, 0, sizeof *m);
    if (w <= CULL_COLS * CULL_TILE && h <= CULL_ROWS * CULL_TILE) { m->w = w; m->h = h; }
}

/* The card's pixels changed in x0..x1, y0..y1 (exclusive); px is the whole card, w pixels per line. */
static inline void cull_scan(cull_map *m, const uint32_t *px, int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > m->w) x1 = m->w;
    if (y1 > m->h) y1 = m->h;
    if (x0 >= x1 || y0 >= y1) return;
    for (int r = y0 / CULL_TILE; r <= (y1 - 1) / CULL_TILE; r++) {
        int c0 = x0 / CULL_TILE, c1 = (x1 - 1) / CULL_TILE;
        int ye = (r + 1) * CULL_TILE < m->h ? (r + 1) * CULL_TILE : m->h;
        for (int c = c0; c <= c1; c++) m->opaque[r][c] = 1;
        for (int y = r * CULL_TILE; y < ye; y++) {
            const uint32_t *row = px + (size_t)y * m->w;
            for (int c = c0; c <= c1; c++) {
                int xe = (c + 1) * CULL_TILE < m->w ? (c + 1) * CULL_TILE : m->w;
                uint32_t all = 0xffffffffu;
                for (int x = c * CULL_TILE; x < xe; x++) all &= row[x];
                if (all >> 24 != 255) m->opaque[r][c] = 0;
            }
        }
    }
}

/* Whether the card, its top left at (cx, cy), hides all of x0..x1, y0..y1 (same coordinates). */
static inline int cull_hides(const cull_map *m, int cx, int cy, int x0, int y0, int x1, int y1) {
    x0 -= cx; x1 -= cx; y0 -= cy; y1 -= cy;
    if (x0 >= x1 || y0 >= y1 || x0 < 0 || y0 < 0 || x1 > m->w || y1 > m->h) return 0;
    for (int r = y0 / CULL_TILE; r <= (y1 - 1) / CULL_TILE; r++)
        for (int c = x0 / CULL_TILE; c <= (x1 - 1) / CULL_TILE; c++)
            if (!m->opaque[r][c]) return 0;
    return 1;
}

/* The longest run of the card's lines with no translucent pixel, y0..y1 of the card: these can be copied to the
 * screen, which costs a third of blending them. 0: there is none. */
static inline int cull_band(const cull_map *m, int *y0, int *y1) {
    int best = 0, run = 0, cols = (m->w + CULL_TILE - 1) / CULL_TILE;
    for (int r = 0; r * CULL_TILE < m->h; r++) {
        int c = 0;
        while (c < cols && m->opaque[r][c]) c++;
        run = c == cols ? run + 1 : 0;
        if (run <= best) continue;
        best = run;
        *y0 = (r + 1 - run) * CULL_TILE;
        *y1 = (r + 1) * CULL_TILE < m->h ? (r + 1) * CULL_TILE : m->h;
    }
    return best > 0;
}

#endif
