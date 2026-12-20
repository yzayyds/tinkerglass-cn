/* The lap card. Layout and colours from GoggleOSD's LapWidgetRenderer (drawCard, drawCompact; panel pixels).
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "widget.h"

#include <stdio.h>
#include <string.h>

#define M 16                                   /* clear margin around the card */
#define CARD_W 608
#define CARD_H 144
#define COMPACT_W 368
#define COMPACT_H 48
#define RESULT_W 608
#define RESULT_H 304

#define C_CARD      0x000a0c10u                /* rgb(10,12,16); alpha from the layout's opacity */
#define C_CARD_MINT 0x0071f3c1u                /* rgb(113,243,193), at least 92 % */
#define C_WHITE     0xfff4f7f8u
#define C_DIM       0xffa9b6bau
#define C_MINT      0xff71f3c1u
#define C_RED       0xffff6b6bu
#define C_AMBER     0xffffc04du
#define C_INK       0xff062320u                /* text on the mint card */
#define C_INK_SOFT  0xcc062320u
/* The split card: solid blocks deep enough for white digits (contrast ≥ 4.5:1), and a light grey for its labels. */
#define C_FASTER    0xff168a45u
#define C_SLOWER    0xffd32f2fu
#define C_NEUTRAL   0xff3a3d44u
#define C_LABEL     0xffc9d1d4u
#define SPLIT_L     264                        /* the gap block's width (standard): "+99.99" at 72 px, so every gap keeps one size */
#define SPLIT_LC    150                        /* compact */

static const char *const FILES[FONT_COUNT] = { "kicker.tgf", "chip.tgf", "line.tgf", "delta.tgf", "main.tgf", "compact.tgf",
                                               "big.tgf", "stat.tgf", "tiny.tgf", "gap.tgf" };

int widget_fonts_load(widget_fonts *w, const char *dir) {
    memset(w, 0, sizeof *w);
    for (int i = 0; i < FONT_COUNT; i++) {
        char p[512];
        snprintf(p, sizeof p, "%s/%s", dir, FILES[i]);
        if (tgf_load(&w->f[i], p) < 0) { widget_fonts_free(w); return -1; }
    }
    return 0;
}

void widget_fonts_free(widget_fonts *w) {
    for (int i = 0; i < FONT_COUNT; i++) tgf_free(&w->f[i]);
}

void widget_size(olp_size size, int result, int *w, int *h) {
    if (result) { *w = RESULT_W + 2 * M; *h = RESULT_H + 2 * M; }
    else if (size == OLP_SIZE_COMPACT) { *w = COMPACT_W + 2 * M; *h = COMPACT_H + 2 * M; }
    else { *w = CARD_W + 2 * M; *h = CARD_H + 2 * M; }
}

void widget_place(const olp_look *lk, int result, int *x, int *y) {
    int w, h;
    widget_size(lk->size, result, &w, &h);
    int ax, ay;
    olp_anchor_cell(lk->anchor, &ax, &ay);
    int px = SAFE_MARGIN + ax * (PANEL_W - 2 * SAFE_MARGIN - w) / 2;
    int py = SAFE_MARGIN + ay * (PANEL_H - 2 * SAFE_MARGIN - h) / 2;
    *x = px & ~1;
    *y = py & ~1;
}

static uint32_t ink(look_ink k, int on_mint) {
    if (on_mint) return k == INK_DIM ? C_INK_SOFT : C_INK;
    switch (k) {
    case INK_DIM: return C_DIM;
    case INK_MINT: return C_MINT;
    case INK_RED: return C_RED;
    case INK_AMBER: return C_AMBER;
    default: return C_WHITE;
    }
}

static uint32_t card_fill(int mint, int opacity) {
    if (mint && opacity < 92) opacity = 92;
    uint32_t a = (uint32_t)(opacity * 255 + 50) / 100;
    return (mint ? C_CARD_MINT : C_CARD) | a << 24;
}

/* A small rounded tag with its text; returns its width. */
static int tag(canvas_t *c, const tgf_font *f, int x, int top, const char *text, uint32_t fill, uint32_t color) {
    int w = canvas_text_width(f, text) + 18;
    canvas_rect(c, x, top, w, 24, 6, fill);
    canvas_text(c, f, x + 9, top + 18, text, color);
    return w;
}

static uint32_t chip_fill(uint32_t col) { return (col & 0x00ffffffu) | 0x2e000000u; }   /* the chip's colour at 18 % */

static void draw_standard(canvas_t *c, const widget_fonts *w, const look_t *l, int opacity) {
    int on_mint = l->mint;
    canvas_rect(c, M, M, CARD_W, CARD_H, 22, card_fill(on_mint, opacity));
    int x = M + 26;
    int tag_x = x + canvas_text(c, &w->f[FONT_KICKER], x, M + 38, l->kicker, ink(INK_DIM, on_mint)) + 10;
    if (l->badge[0])
        tag_x += tag(c, &w->f[FONT_CHIP], tag_x, M + 20, l->badge, on_mint ? C_INK : C_MINT, on_mint ? C_MINT : C_INK) + 10;
    if (l->chip[0]) {
        uint32_t col = ink(l->chip_ink, 0);
        tag(c, &w->f[FONT_CHIP], tag_x, M + 20, l->chip, on_mint ? C_INK : chip_fill(col), on_mint ? C_MINT : col);
    }
    if (l->line2[0]) canvas_text(c, &w->f[FONT_LINE], x, M + 74, l->line2, ink(INK_DIM, on_mint));
    if (l->delta[0]) canvas_text(c, &w->f[FONT_DELTA], x, M + 110, l->delta, ink(l->delta_ink, on_mint));
    const tgf_font *mf = &w->f[FONT_MAIN];
    canvas_text(c, mf, M + 582 - canvas_text_width(mf, l->main), M + 100, l->main, ink(l->main_ink, on_mint));
}

/* One line: kicker, the big number, then the delta (or a chip) at the right. */
static void draw_compact(canvas_t *c, const widget_fonts *w, const look_t *l, int opacity) {
    int on_mint = l->mint;
    canvas_rect(c, M, M, COMPACT_W, COMPACT_H, 14, card_fill(on_mint, opacity));
    int x = M + 18;
    x += canvas_text(c, &w->f[FONT_KICKER], x, M + 30, l->kicker, ink(INK_DIM, on_mint)) + 14;
    canvas_text(c, &w->f[FONT_COMPACT], x, M + 38, l->main, ink(l->main_ink, on_mint));
    if (l->chip[0]) {
        const tgf_font *f = &w->f[FONT_CHIP];
        uint32_t col = ink(l->chip_ink, 0);
        tag(c, f, M + COMPACT_W - 12 - canvas_text_width(f, l->chip) - 18, M + 12, l->chip,
            on_mint ? C_INK : chip_fill(col), on_mint ? C_MINT : col);
    } else if (l->delta[0]) {
        const tgf_font *f = &w->f[FONT_LINE];
        canvas_text(c, f, M + COMPACT_W - 18 - canvas_text_width(f, l->delta), M + 33, l->delta, ink(l->delta_ink, on_mint));
    }
}

static uint32_t gap_fill(look_ink k) { return k == INK_FASTER ? C_FASTER : k == INK_SLOWER ? C_SLOWER : C_NEUTRAL; }

/* A block with only its left corners rounded: the gap's, flush against the dark part. */
static void left_block(canvas_t *c, int x, int y, int w, int h, int r, uint32_t argb) {
    canvas_rect(c, x, y, w, h, r, argb);
    canvas_rect(c, x + w - r, y, r, h, 0, argb);
}

/* Text centred in [x, x+w), in `f` or, when it does not fit, in `small`. */
static void centred(canvas_t *c, const tgf_font *f, const tgf_font *small, int x, int w, int baseline, int small_baseline,
                    const char *s, uint32_t argb) {
    int tw = canvas_text_width(f, s);
    if (tw > w - 16) { f = small; tw = canvas_text_width(f, s); baseline = small_baseline; }   /* 100 s and more only */
    canvas_text(c, f, x + (w - tw) / 2, baseline, s, argb);
}

/* Option C: the gap in a green, red or grey block; the lap and its time white on near-black beside it. */
static void draw_split(canvas_t *c, const widget_fonts *w, const look_t *l, int opacity, int compact) {
    int cw = compact ? COMPACT_W : CARD_W, ch = compact ? COMPACT_H : CARD_H, r = compact ? 14 : 22;
    int lw = l->gap_block ? (compact ? SPLIT_LC : SPLIT_L) : 0;
    canvas_rect(c, M, M, cw, ch, r, card_fill(0, opacity < 90 ? 90 : opacity));
    const char *gap = l->gap[0] ? l->gap : "\xe2\x80\x94";
    if (lw) {
        left_block(c, M, M, lw, ch, r, gap_fill(l->gap_ink));
        if (compact) centred(c, &w->f[FONT_COMPACT], &w->f[FONT_LINE], M, lw, M + 38, M + 33, gap, C_WHITE);
        else centred(c, &w->f[FONT_GAP], &w->f[FONT_COMPACT], M, lw, M + 98, M + 86, gap, C_WHITE);
    }
    int x = M + lw + (compact ? 16 : 26);
    if (compact) {
        /* One line has room for one label: a chip (NO LINK, LAND, BEST) takes the lap number's place. */
        const char *chip = l->chip[0] ? l->chip : l->badge[0] ? l->badge : NULL;
        if (chip) {
            uint32_t col = l->chip[0] ? ink(l->chip_ink, 0) : C_MINT;
            x += tag(c, &w->f[FONT_CHIP], x, M + 12, chip, l->chip[0] ? chip_fill(col) : C_MINT, l->chip[0] ? col : C_INK) + 12;
        } else x += canvas_text(c, &w->f[FONT_KICKER], x, M + 30, l->kicker, C_LABEL) + 12;
        canvas_text(c, &w->f[FONT_COMPACT], x, M + 38, l->main, C_WHITE);
        return;
    }
    int tag_x = x + canvas_text(c, &w->f[FONT_KICKER], x, M + 38, l->kicker, C_LABEL) + 10;
    if (l->badge[0]) tag_x += tag(c, &w->f[FONT_CHIP], tag_x, M + 20, l->badge, C_MINT, C_INK) + 10;
    if (l->chip[0]) {
        uint32_t col = ink(l->chip_ink, 0);
        tag(c, &w->f[FONT_CHIP], tag_x, M + 20, l->chip, chip_fill(col), col);
    }
    canvas_text(c, &w->f[FONT_GAP], x, M + 118, l->main, C_WHITE);
}

/* The result: kicker and NEW PB, the best lap big with the PB line, four stats, a bar per lap (the best in mint). */
static void draw_result(canvas_t *c, const widget_fonts *w, const look_result *r, int opacity) {
    int x = M + 26;
    canvas_rect(c, M, M, RESULT_W, RESULT_H, 24, card_fill(0, opacity + 7 > 92 ? 92 : opacity + 7));
    int kw = canvas_text(c, &w->f[FONT_KICKER], x, M + 40, r->kicker, C_DIM);
    if (r->new_pb) tag(c, &w->f[FONT_CHIP], x + kw + 10, M + 22, "NEW PB", C_MINT, C_INK);
    canvas_text(c, &w->f[FONT_CHIP], x, M + 82, r->goal, C_DIM);
    canvas_text(c, &w->f[FONT_BIG], x - 2, M + 150, r->best, C_MINT);
    if (r->versus[0]) canvas_text(c, &w->f[FONT_LINE], x, M + 180, r->versus, ink(r->versus_ink, 0));
    for (int i = 0; i < 4; i++) {
        int sx = M + 352 + (i % 2) * 130, sy = M + 82 + (i / 2) * 58;
        canvas_text(c, &w->f[FONT_TINY], sx, sy, r->stats[i].key, C_DIM);
        canvas_text(c, &w->f[FONT_STAT], sx, sy + 28, r->stats[i].value, C_WHITE);
    }
    if (r->n_bars <= 0) return;
    int gap = 10, area = 556, bottom = M + 262;
    int bw = (area - gap * (r->n_bars - 1)) / r->n_bars;
    for (int i = 0; i < r->n_bars; i++) {
        const look_bar *b = &r->bars[i];
        int bx = x + i * (bw + gap), bh = 52 * b->height / 1000;
        canvas_rect(c, bx, bottom - bh, bw, bh, 4, b->best ? C_MINT : 0x80ffffffu);
        if (!r->labels) continue;
        const tgf_font *f = &w->f[FONT_TINY];
        canvas_text(c, f, bx + (bw - canvas_text_width(f, b->label)) / 2, bottom + 18, b->label, b->best ? C_MINT : C_DIM);
    }
}

void widget_draw(canvas_t *c, const widget_fonts *w, const look_t *l, const olp_look *lk) {
    canvas_clear(c);
    if (!l->visible) return;
    if (l->result) draw_result(c, w, &l->r, lk->opacity);
    else if (l->split) draw_split(c, w, l, lk->opacity, lk->size == OLP_SIZE_COMPACT);
    else if (lk->size == OLP_SIZE_COMPACT) draw_compact(c, w, l, lk->opacity);
    else draw_standard(c, w, l, lk->opacity);
}
