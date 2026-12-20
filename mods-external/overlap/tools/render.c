/* Renders what the goggles would show: the lap card for an OLP1 state, drawn by the mod's own code and placed for a
 * layout, over a 1920x1080 background frame (binary PPM, e.g. a DVR frame through ffmpeg).
 *   build/render STATE_FILE LAYOUT BACKGROUND.ppm OUT.ppm [AGE_MS] [LOST]
 * LAYOUT is a file holding an `OLP1 look`, or just an anchor name (top_center…) for the default layout there.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/look.h"
#include "../src/olp.h"
#include "../src/widget.h"

#define PW 1920
#define PH 1080

static unsigned char *read_ppm(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    int w, h, max;
    if (fscanf(f, "P6 %d %d %d", &w, &h, &max) != 3 || w != PW || h != PH || max != 255) { fclose(f); return NULL; }
    fgetc(f);
    unsigned char *px = malloc((size_t)PW * PH * 3);
    if (px && fread(px, 1, (size_t)PW * PH * 3, f) != (size_t)PW * PH * 3) { free(px); px = NULL; }
    fclose(f);
    return px;
}

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage: render STATE_FILE LAYOUT BACKGROUND.ppm OUT.ppm [AGE_MS] [LOST]\n"); return 2; }
    char buf[OLP_MAX + 1];
    FILE *sf = fopen(argv[1], "rb");
    size_t n = sf ? fread(buf, 1, OLP_MAX, sf) : 0;
    if (sf) fclose(sf);
    olp_state st;
    if (olp_parse(buf, n, &st, NULL) != OLP_STATE) { fprintf(stderr, "%s: not an OLP1 state\n", argv[1]); return 1; }
    unsigned char *bg = read_ppm(argv[3]);
    if (!bg) { fprintf(stderr, "%s: need a 1920x1080 binary PPM\n", argv[3]); return 1; }
    widget_fonts fonts;
    if (widget_fonts_load(&fonts, "assets") < 0) { fprintf(stderr, "fonts missing in assets/\n"); return 1; }
    static uint32_t card[WIDGET_W * WIDGET_H];
    canvas_t c = { WIDGET_W, WIDGET_H, WIDGET_W, card };
    olp_look lk;
    olp_look_default(&lk);
    int a = olp_anchor_from_name(argv[2]);
    if (a >= 0) lk.anchor = a;
    else {
        FILE *lf = fopen(argv[2], "rb");
        size_t ln = lf ? fread(buf, 1, OLP_MAX, lf) : 0;
        if (lf) fclose(lf);
        if (olp_parse(buf, ln, NULL, &lk) != OLP_LOOK) { fprintf(stderr, "%s: not an anchor or an OLP1 look\n", argv[2]); return 1; }
    }
    look_t l;
    look_build(&st, argc > 5 ? atoll(argv[5]) : 0, argc > 6 && atoi(argv[6]), lk.show, &l);
    widget_draw(&c, &fonts, &l, &lk);
    int x0, y0, pw, ph;
    widget_place(&lk, l.result, &x0, &y0);
    widget_size(lk.size, l.result, &pw, &ph);
    for (int y = 0; y < ph; y++)
        for (int x = 0; x < pw; x++) {
            uint32_t p = card[y * WIDGET_W + x];
            unsigned a = p >> 24;
            unsigned char *d = bg + ((size_t)(y0 + y) * PW + (size_t)(x0 + x)) * 3;
            for (int i = 0; i < 3; i++) d[i] = (unsigned char)((((p >> (16 - 8 * i)) & 255) * a + d[i] * (255 - a) + 127) / 255);
        }
    FILE *o = fopen(argv[4], "wb");
    if (!o) return 1;
    fprintf(o, "P6\n%d %d\n255\n", PW, PH);
    fwrite(bg, 1, (size_t)PW * PH * 3, o);
    fclose(o);
    widget_fonts_free(&fonts);
    return 0;
}
