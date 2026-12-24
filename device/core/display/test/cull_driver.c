/* Host driver for cull.h: random cards and changes against the definition, pixel by pixel. What a
 * map says is hidden must be opaque everywhere; prints "ok <hidden> <bands>", how many questions it said yes to and how often a card had
 * opaque lines to copy.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>

#include "../cull.h"

static int rnd(int n) { return rand() % n; }

int main(void) {
    static uint32_t px[600 * 400];
    static cull_map m;
    int hidden = 0, bands = 0;
    for (int card = 0; card < 60; card++) {
        int w = 1 + rnd(600), h = 1 + rnd(400), cx = rnd(1300), cy = rnd(600);
        cull_reset(&m, w, h);
        if (cull_hides(&m, cx, cy, cx, cy, cx + 1, cy + 1)) { puts("a card not yet scanned hides something"); return 1; }
        for (int i = 0; i < w * h; i++) px[i] = 0xff000000u | (uint32_t)rnd(1 << 24);
        cull_scan(&m, px, 0, 0, w, h);
        for (int change = 0; change < 40; change++) {
            int x0 = rnd(w), y0 = rnd(h), x1 = x0 + 1 + rnd(w - x0), y1 = y0 + 1 + rnd(h - y0);
            if (change % 2) { x1 = x0 + 1; y1 = y0 + 1; }
            uint32_t c = rnd(3) ? 0xff102030u : (uint32_t)rnd(255) << 24;   /* opaque again, or not */
            for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) px[y * w + x] = c;
            cull_scan(&m, px, x0, y0, x1, y1);
            /* the longest run of 16-line rows without a translucent pixel */
            int longest = 0, run = 0, b0 = -1, b1 = -1;
            for (int r = 0; r * 16 < h; r++) {
                int clear = 1, end = r * 16 + 16 < h ? r * 16 + 16 : h;
                for (int i = r * 16 * w; clear && i < end * w; i++) clear = px[i] >> 24 == 255;
                run = clear ? run + 1 : 0;
                if (run > longest) longest = run;
            }
            int band = cull_band(&m, &b0, &b1);
            if (band != (longest > 0) || (band && (b0 % 16 || (b1 - b0 + 15) / 16 != longest || b1 > h))) { printf("card %d: band %d..%d, %d rows expected\n", card, b0, b1, longest); return 1; }
            for (int i = b0 * w; band && i < b1 * w; i++) if (px[i] >> 24 != 255) { printf("card %d: a translucent pixel in the band\n", card); return 1; }
            bands += band;
            for (int q = 0; q < 40; q++) {
                int qx = rnd(w + 40) - 20, qy = rnd(h + 40) - 20, qw = rnd(90), qh = rnd(60), all = qw > 0 && qh > 0, tiles = all;
                for (int y = qy; y < qy + qh; y++)
                    for (int x = qx; x < qx + qw; x++)
                        if (x < 0 || y < 0 || x >= w || y >= h || px[y * w + x] >> 24 != 255) all = 0;
                /* exact up to the tiles' size: with every tile it touches opaque, it must say yes */
                if (qx < 0 || qy < 0 || qx + qw > w || qy + qh > h) tiles = 0;
                for (int y = qy & ~15; tiles && y < ((qy + qh + 15) & ~15) && y < h; y++)
                    for (int x = qx & ~15; x < ((qx + qw + 15) & ~15) && x < w; x++)
                        if (px[y * w + x] >> 24 != 255) tiles = 0;
                int says = cull_hides(&m, cx, cy, cx + qx, cy + qy, cx + qx + qw, cy + qy + qh);
                if (says && !all) { printf("card %d: says hidden, but a pixel shows through\n", card); return 1; }
                if (!says && tiles) { printf("card %d: opaque tiles only, but says visible\n", card); return 1; }
                hidden += says;
            }
        }
    }
    cull_reset(&m, 0, 0);
    if (cull_hides(&m, 0, 0, 0, 0, 1, 1)) { puts("no card hides something"); return 1; }
    printf("ok %d %d\n", hidden, bands);
    return 0;
}
