/* The lap card: GoggleOSD's "standard" widget (608x144 card) or its "compact" one-liner (368x48), each with a 16 px
 * clear margin, drawn on the goggles and placed on one of 8 anchors (edges and corners, no centre).
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OVERLAP_WIDGET_H
#define OVERLAP_WIDGET_H

#include "canvas.h"
#include "look.h"
#include "olp.h"

#define WIDGET_W 640             /* the largest pane: the result card */
#define WIDGET_H 336
#define PANEL_W 1920
#define PANEL_H 1080
#define SAFE_MARGIN 24           /* anchors keep the card this far from the panel's edges: close to the video's */

typedef enum { FONT_KICKER, FONT_CHIP, FONT_LINE, FONT_DELTA, FONT_MAIN, FONT_COMPACT, FONT_BIG, FONT_STAT, FONT_TINY,
               FONT_GAP, FONT_COUNT } widget_font;

typedef struct { tgf_font f[FONT_COUNT]; } widget_fonts;

/* Loads the .tgf atlases (kicker, chip, line, delta, main, compact, big, stat, tiny, gap) from dir. */
int  widget_fonts_load(widget_fonts *w, const char *dir);
void widget_fonts_free(widget_fonts *w);

/* The pane, margin included: the result card's (640x336) when `result`, else the size's. */
void widget_size(olp_size size, int result, int *w, int *h);

/* Where the pane sits on the 1920x1080 panel: its anchor inside the safe margin, even (the display's offsets are). The app's preview does the same sums (GoggleLook.swift): keep them in step. */
void widget_place(const olp_look *lk, int result, int *x, int *y);

/* Clears the canvas (at least the size's pane) and draws the card. */
void widget_draw(canvas_t *c, const widget_fonts *w, const look_t *look, const olp_look *lk);

#endif
