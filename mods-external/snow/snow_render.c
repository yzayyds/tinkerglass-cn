/*
 * snow_render.c — premultiplied BGRA snow renderer with sparse dirty erase.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "snow_render.h"
#include "snow_sprites.h"

#include <string.h>

static inline int fp_to_px_dim(int32_t fp, int dst_dim, int grid_dim) {
    int64_t num = (int64_t)fp * (int64_t)dst_dim;
    int64_t den = (int64_t)grid_dim << SNOW_FP_SHIFT;
    if (num >= 0) return (int)(num / den);
    return -(int)((-num + den - 1) / den);
}

static inline int grid_to_px(int g, int dst_dim, int grid_dim) {
    if (dst_dim == grid_dim) return g;
    if (dst_dim == grid_dim * 2) return g * 2;
    return (g * dst_dim) / grid_dim;
}

/* Premultiplied 0xAARRGGBB helper: r,g,b are already scaled by a/255. */
static inline uint32_t premul_argb(uint32_t a, uint32_t r, uint32_t g, uint32_t b) {
    uint32_t pr = (r * a + 127u) / 255u;
    uint32_t pg = (g * a + 127u) / 255u;
    uint32_t pb = (b * a + 127u) / 255u;
    return (a << 24) | (pr << 16) | (pg << 8) | pb;
}

/* Porter-Duff source-over for premultiplied 0xAARRGGBB pixels. */
static inline uint32_t blend_premul(uint32_t dst, uint32_t src) {
    uint32_t sa = src >> 24;
    if (sa == 0) return dst;
    if (sa == 255u || dst == 0) return src;
    uint32_t inv = 255u - sa;
    uint32_t da = dst >> 24;
    uint32_t dr = (dst >> 16) & 255u;
    uint32_t dg = (dst >> 8) & 255u;
    uint32_t db = dst & 255u;

    uint32_t oa = sa + ((da * inv + 127u) / 255u);
    uint32_t or_ = ((src >> 16) & 255u) + ((dr * inv + 127u) / 255u);
    uint32_t og = ((src >> 8) & 255u) + ((dg * inv + 127u) / 255u);
    uint32_t ob = (src & 255u) + ((db * inv + 127u) / 255u);
    if (oa > 255u) oa = 255u;
    if (or_ > oa) or_ = oa;
    if (og > oa) og = oa;
    if (ob > oa) ob = oa;
    return (oa << 24) | (or_ << 16) | (og << 8) | ob;
}

static inline void dirty_add(snow_rect *d, int x0, int y0, int x1, int y1, int w, int h) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    if (x0 >= x1 || y0 >= y1) return;
    if (d->x1 <= d->x0) {
        d->x0 = x0; d->y0 = y0; d->x1 = x1; d->y1 = y1;
    } else {
        if (x0 < d->x0) d->x0 = x0;
        if (y0 < d->y0) d->y0 = y0;
        if (x1 > d->x1) d->x1 = x1;
        if (y1 > d->y1) d->y1 = y1;
    }
}

static inline void zero_span(uint8_t *dst_bgra, int dst_w, int dst_h, int pitch_bytes,
                             const snow_span *sp, snow_rect *dirty) {
    int x0 = sp->x0 < 0 ? 0 : sp->x0;
    int y0 = sp->y0 < 0 ? 0 : sp->y0;
    int x1 = sp->x1 > dst_w ? dst_w : sp->x1;
    int y1 = sp->y1 > dst_h ? dst_h : sp->y1;
    if (x0 >= x1 || y0 >= y1) return;
    size_t row_bytes = (size_t)(x1 - x0) * 4u;
    for (int y = y0; y < y1; y++) {
        memset(dst_bgra + (size_t)y * (size_t)pitch_bytes + (size_t)x0 * 4u, 0, row_bytes);
    }
    dirty_add(dirty, x0, y0, x1, y1, dst_w, dst_h);
}

static inline void put_px(uint8_t *dst_bgra, int dst_w, int dst_h, int pitch_bytes,
                          int x, int y, uint32_t premul) {
    if (x < 0 || y < 0 || x >= dst_w || y >= dst_h) return;
    uint32_t *p = (uint32_t *)(void *)(dst_bgra + (size_t)y * (size_t)pitch_bytes) + x;
    *p = blend_premul(*p, premul);
}

static void draw_sprite_px(uint8_t *dst_bgra, int dst_w, int dst_h, int pitch_bytes,
                           int cx, int cy, uint8_t sprite, int scale, snow_span *box_out) {
    int px_scale = scale > 1 ? 2 : 1;
    int half_w = (SNOW_SPRITE_W * px_scale) / 2;
    int half_h = (SNOW_SPRITE_H * px_scale) / 2;
    int x0 = cx - half_w;
    int y0 = cy - half_h;
    const uint8_t (*bmp)[SNOW_SPRITE_W] = SNOW_SPRITES[sprite - 1u];

    for (int sy = 0; sy < SNOW_SPRITE_H; sy++) {
        for (int sx = 0; sx < SNOW_SPRITE_W; sx++) {
            uint8_t idx = bmp[sy][sx];
            if (idx == 0) continue;
            uint32_t c = SNOW_SPRITE_PAL[idx];
            for (int ry = 0; ry < px_scale; ry++) {
                for (int rx = 0; rx < px_scale; rx++) {
                    put_px(dst_bgra, dst_w, dst_h, pitch_bytes,
                           x0 + sx * px_scale + rx, y0 + sy * px_scale + ry, c);
                }
            }
        }
    }

    if (box_out) {
        int bx0 = x0 < 0 ? 0 : x0;
        int by0 = y0 < 0 ? 0 : y0;
        int bx1 = x0 + SNOW_SPRITE_W * px_scale;
        int by1 = y0 + SNOW_SPRITE_H * px_scale;
        if (bx1 > dst_w) bx1 = dst_w;
        if (by1 > dst_h) by1 = dst_h;
        if (bx0 < bx1 && by0 < by1) {
            box_out->x0 = (int16_t)bx0;
            box_out->y0 = (int16_t)by0;
            box_out->x1 = (int16_t)bx1;
            box_out->y1 = (int16_t)by1;
        } else {
            box_out->x0 = box_out->y0 = box_out->x1 = box_out->y1 = 0;
        }
    }
}

static void set_box_clamped(snow_span *box_out, int x0, int y0, int x1, int y1, int dst_w, int dst_h) {
    if (!box_out) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > dst_w) x1 = dst_w;
    if (y1 > dst_h) y1 = dst_h;
    if (x0 < x1 && y0 < y1) {
        box_out->x0 = (int16_t)x0;
        box_out->y0 = (int16_t)y0;
        box_out->x1 = (int16_t)x1;
        box_out->y1 = (int16_t)y1;
    } else {
        box_out->x0 = box_out->y0 = box_out->x1 = box_out->y1 = 0;
    }
}

static void draw_flake_px(uint8_t *dst_bgra, int dst_w, int dst_h, int pitch_bytes,
                          int cx, int cy, const snow_flake *f, uint8_t theme,
                          int scale, snow_span *box_out) {
    uint8_t kind = f->kind;
    uint8_t layer = f->layer;
    uint8_t sprite = f->sprite;

    if (kind == SNOW_FLAKE_SPARK) {
        if (theme == SNOW_THEME_XMAS && sprite >= 1u && sprite <= SNOW_SPRITE_COUNT) {
            draw_sprite_px(dst_bgra, dst_w, dst_h, pitch_bytes, cx, cy, sprite, scale, box_out);
            return;
        }
        uint32_t c = (theme == SNOW_THEME_CONFETTI && sprite >= 1u)
            ? SNOW_CONFETTI_PAL[(sprite - 1u) % SNOW_CONFETTI_COLORS]
            : (theme == SNOW_THEME_RAIN ? SNOW_PREMUL(195, 198, 236, 255) : SNOW_PREMUL(190, 240, 248, 255));
        int sz = scale > 1 ? 2 : 1;
        for (int dy = 0; dy < sz; dy++)
            for (int dx = 0; dx < sz; dx++)
                put_px(dst_bgra, dst_w, dst_h, pitch_bytes, cx + dx, cy + dy, c);
        set_box_clamped(box_out, cx, cy, cx + sz, cy + sz, dst_w, dst_h);
        return;
    }

    if (theme == SNOW_THEME_RAIN && kind == SNOW_FLAKE_AMBIENT) {
        int len = (layer == 0 ? 4 : (layer == 1 ? 6 : 8)) * (scale > 1 ? 2 : 1);
        int vy = f->vy > 128 ? (int)f->vy : 128;
        int slant = ((int)f->vx * len) / vy;
        if (slant > 14) slant = 14;
        if (slant < -14) slant = -14;
        uint32_t col = SNOW_PREMUL(195, 205, 238, 255);
        int min_x = cx, max_x = cx, min_y = cy, max_y = cy;
        for (int k = 0; k < len; k++) {
            int px = cx - (slant * k) / len;
            int py = cy - k;
            put_px(dst_bgra, dst_w, dst_h, pitch_bytes, px, py, col);
            if (px < min_x) min_x = px;
            if (px > max_x) max_x = px;
            if (py < min_y) min_y = py;
            if (py > max_y) max_y = py;
        }
        set_box_clamped(box_out, min_x, min_y, max_x + 1, max_y + 1, dst_w, dst_h);
        return;
    }

    if (theme == SNOW_THEME_CONFETTI && kind == SNOW_FLAKE_AMBIENT) {
        uint32_t col = SNOW_CONFETTI_PAL[(sprite > 0u ? (sprite - 1u) : 0u) % SNOW_CONFETTI_COLORS];
        int rw = ((layer + 2) * (scale > 1 ? 2 : 1));
        int rh = ((layer + 1) * (scale > 1 ? 1 : 1)) + 1;
        int x0 = cx - rw / 2, y0 = cy - rh / 2;
        for (int dy = 0; dy < rh; dy++)
            for (int dx = 0; dx < rw; dx++)
                put_px(dst_bgra, dst_w, dst_h, pitch_bytes, x0 + dx, y0 + dy, col);
        set_box_clamped(box_out, x0, y0, x0 + rw, y0 + rh, dst_w, dst_h);
        return;
    }

    if (theme == SNOW_THEME_XMAS && sprite >= 1u && sprite <= SNOW_SPRITE_COUNT) {
        draw_sprite_px(dst_bgra, dst_w, dst_h, pitch_bytes, cx, cy, sprite, scale, box_out);
        return;
    }
    int rad;
    uint32_t core, halo;

    if (kind == SNOW_FLAKE_SHED) {
        /* Avalanche clumps: dense icy-white snow pellets. */
        rad = (layer >= 2 ? 2 : 1) * scale;
        core = premul_argb(245, 255, 255, 255);
        halo = premul_argb(150, 224, 240, 255);
    } else if (layer == 0) {
        /* Far layer: small soft translucent flake. */
        rad = scale > 1 ? 1 : 0;
        core = premul_argb(145, 232, 244, 255);
        halo = premul_argb(72, 216, 234, 255);
    } else if (layer == 1) {
        /* Mid layer: crisp rounded flake. */
        rad = scale > 1 ? 2 : 1;
        core = premul_argb(215, 248, 252, 255);
        halo = premul_argb(105, 224, 240, 255);
    } else {
        /* Near layer: bright foreground snowflake with soft halo. */
        rad = scale > 1 ? 3 : 2;
        core = premul_argb(248, 255, 255, 255);
        halo = premul_argb(128, 230, 244, 255);
    }

    int r2 = rad * rad;
    int core_r2 = (rad > 1) ? ((rad - 1) * (rad - 1)) : 0;

    for (int dy = -rad; dy <= rad; dy++) {
        for (int dx = -rad; dx <= rad; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 > r2 + (rad > 1 ? 1 : 0)) continue;
            uint32_t c = (d2 <= core_r2) ? core : halo;
            put_px(dst_bgra, dst_w, dst_h, pitch_bytes, cx + dx, cy + dy, c);
        }
    }

    if (box_out) {
        int x0 = cx - rad;
        int y0 = cy - rad;
        int x1 = cx + rad + 1;
        int y1 = cy + rad + 1;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > dst_w) x1 = dst_w;
        if (y1 > dst_h) y1 = dst_h;
        box_out->x0 = (int16_t)x0;
        box_out->y0 = (int16_t)y0;
        box_out->x1 = (int16_t)x1;
        box_out->y1 = (int16_t)y1;
    }
}

static void draw_shelf_drift(uint8_t *dst_bgra, int dst_w, int dst_h, int pitch_bytes,
                             const snow_shelf *s, int scale, snow_span *box_out) {
    const uint32_t col_crest = premul_argb(246, 255, 255, 255);
    const uint32_t col_body  = premul_argb(232, 238, 248, 255);
    const uint32_t col_base  = premul_argb(214, 198, 220, 242);
    const uint32_t col_soft  = premul_argb(140, 238, 248, 255);

    int min_x = dst_w, min_y = dst_h, max_x = 0, max_y = 0;
    int eff_scale = scale > 0 ? scale : 1;
    int base_py = grid_to_px((int)s->y, dst_h, SNOW_GRID_H);

    for (int gx = s->x0; gx < s->x1; gx++) {
        uint8_t hq = s->h[gx];
        if (hq == 0) continue;

        int h_px = ((int)hq * dst_h + (SNOW_GRID_H * 2)) / (SNOW_GRID_H << SNOW_H_SHIFT);
        if (h_px < 1) h_px = 1;

        int px0 = grid_to_px(gx, dst_w, SNOW_GRID_W);
        int px1 = grid_to_px(gx + 1, dst_w, SNOW_GRID_W);
        if (px1 <= px0) px1 = px0 + 1;
        int top_py = base_py - h_px;
        int bot_py = base_py + (eff_scale > 1 ? 1 : 0);

        if (px0 < min_x) min_x = px0;
        if (px1 > max_x) max_x = px1;
        if (top_py - 1 < min_y) min_y = top_py - 1;
        if (bot_py > max_y) max_y = bot_py;

        /* Soft 1px anti-aliased fringe above crest. */
        for (int px = px0; px < px1; px++) {
            put_px(dst_bgra, dst_w, dst_h, pitch_bytes, px, top_py - 1, col_soft);
        }

        for (int py = top_py; py < bot_py; py++) {
            uint32_t c;
            int from_top = py - top_py;
            int from_bot = bot_py - 1 - py;
            if (from_top < eff_scale) c = col_crest;
            else if (from_bot < eff_scale && h_px >= eff_scale * 2) c = col_base;
            else c = col_body;
            for (int px = px0; px < px1; px++) {
                put_px(dst_bgra, dst_w, dst_h, pitch_bytes, px, py, c);
            }
        }
    }

    if (box_out) {
        if (min_x < max_x && min_y < max_y) {
            if (min_x < 0) min_x = 0;
            if (min_y < 0) min_y = 0;
            if (max_x > dst_w) max_x = dst_w;
            if (max_y > dst_h) max_y = dst_h;
            box_out->x0 = (int16_t)min_x;
            box_out->y0 = (int16_t)min_y;
            box_out->x1 = (int16_t)max_x;
            box_out->y1 = (int16_t)max_y;
        } else {
            box_out->x0 = box_out->y0 = box_out->x1 = box_out->y1 = 0;
        }
    }
}

void snow_render_init(snow_render_state *st) {
    if (!st) return;
    memset(st, 0, sizeof *st);
}

int snow_render_clear_bgra(snow_render_state *st, uint8_t *dst_bgra,
                           int dst_w, int dst_h, int pitch_bytes,
                           snow_rect *dirty_out) {
    snow_rect dirty = { 0, 0, 0, 0 };
    if (!st || !dst_bgra || dst_w <= 0 || dst_h <= 0 || pitch_bytes < dst_w * 4) {
        if (dirty_out) *dirty_out = dirty;
        return 0;
    }

    for (int i = 0; i < st->n_drifts; i++) {
        zero_span(dst_bgra, dst_w, dst_h, pitch_bytes, &st->prev_drifts[i], &dirty);
    }
    for (int i = 0; i < st->n_flakes; i++) {
        zero_span(dst_bgra, dst_w, dst_h, pitch_bytes, &st->prev_flakes[i], &dirty);
    }
    st->n_drifts = 0;
    st->n_flakes = 0;

    if (dirty_out) *dirty_out = dirty;
    return dirty.x1 > dirty.x0 && dirty.y1 > dirty.y0;
}

int snow_render_update_bgra(snow_render_state *st, const snow_sim *sim,
                            uint8_t *dst_bgra, int dst_w, int dst_h,
                            int pitch_bytes, int scale, snow_rect *dirty_out) {
    snow_rect dirty = { 0, 0, 0, 0 };
    if (!st || !sim || !dst_bgra || dst_w <= 0 || dst_h <= 0 ||
        pitch_bytes < dst_w * 4 || scale < 0 || scale > 2) {
        if (dirty_out) *dirty_out = dirty;
        return 0;
    }

    int eff_scale = scale > 0 ? scale : (dst_w >= SNOW_GRID_W * 2 ? 2 : 1);

    /* 1. Sparse erase previous frame's drifts and snowflakes. */
    snow_render_clear_bgra(st, dst_bgra, dst_w, dst_h, pitch_bytes, &dirty);

    if (!sim->cfg.enabled) {
        if (dirty_out) *dirty_out = dirty;
        return dirty.x1 > dirty.x0 && dirty.y1 > dirty.y0;
    }

    /* 2. Draw accumulated snowdrifts on active shelves. */
    for (int i = 0; i < SNOW_MAX_SHELVES; i++) {
        const snow_shelf *s = &sim->shelves[i];
        if (!s->active || s->max_h_q == 0) continue;
        snow_span box = { 0, 0, 0, 0 };
        draw_shelf_drift(dst_bgra, dst_w, dst_h, pitch_bytes, s, eff_scale, &box);
        if (box.x1 > box.x0 && box.y1 > box.y0 && st->n_drifts < SNOW_MAX_SHELVES) {
            st->prev_drifts[st->n_drifts++] = box;
            dirty_add(&dirty, box.x0, box.y0, box.x1, box.y1, dst_w, dst_h);
        }
    }

    /* 3. Draw falling and avalanche snowflakes (back-to-front by layer). */
    for (uint8_t pass = 0; pass < 3; pass++) {
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            const snow_flake *f = &sim->flakes[i];
            if (f->kind == SNOW_FLAKE_INACTIVE || f->layer != pass) continue;
            int cx = fp_to_px_dim(f->x, dst_w, SNOW_GRID_W);
            int cy = fp_to_px_dim(f->y, dst_h, SNOW_GRID_H);
            if (cx < -20 || cy < -20 || cx >= dst_w + 20 || cy >= dst_h + 20) continue;
            snow_span box = { 0, 0, 0, 0 };
            draw_flake_px(dst_bgra, dst_w, dst_h, pitch_bytes, cx, cy,
                          f, sim->cfg.theme, eff_scale, &box);
            if (box.x1 > box.x0 && box.y1 > box.y0 && st->n_flakes < SNOW_MAX_FLAKES) {
                st->prev_flakes[st->n_flakes++] = box;
                dirty_add(&dirty, box.x0, box.y0, box.x1, box.y1, dst_w, dst_h);
            }
        }
    }

    if (dirty_out) *dirty_out = dirty;
    return dirty.x1 > dirty.x0 && dirty.y1 > dirty.y0;
}

void snow_render_shelf_strip_bgra(const snow_shelf *s, uint8_t *dst_bgra,
                                  int strip_w, int strip_h, int pitch_bytes) {
    if (!s || !dst_bgra || strip_w <= 0 || strip_h < 4 || pitch_bytes < strip_w * 4) return;
    int sw = (int)(s->x1 - s->x0) * SNOW_GRID_SCALE;
    if (sw > strip_w) sw = strip_w;
    if (sw <= 0) return;

    for (int y = 0; y < strip_h; y++) {
        memset(dst_bgra + (size_t)y * (size_t)pitch_bytes, 0, (size_t)sw * 4u);
    }

    const uint32_t col_crest = premul_argb(246, 255, 255, 255);
    const uint32_t col_body  = premul_argb(232, 238, 248, 255);
    const uint32_t col_base  = premul_argb(214, 198, 220, 242);
    const uint32_t col_soft  = premul_argb(140, 238, 248, 255);

    int base_py = strip_h - 2;
    for (int gx = s->x0; gx < s->x1; gx++) {
        uint8_t hq = s->h[gx];
        if (hq == 0) continue;
        int px0 = (gx - s->x0) * SNOW_GRID_SCALE;
        if (px0 >= sw) break;
        int px1 = px0 + SNOW_GRID_SCALE;
        if (px1 > sw) px1 = sw;

        int h_px = ((int)hq * SNOW_GRID_SCALE + 2) >> SNOW_H_SHIFT;
        if (h_px < 1) h_px = 1;
        if (h_px > base_py - 1) h_px = base_py - 1;

        int top_py = base_py - h_px;
        int bot_py = base_py + 1;

        if (top_py - 1 >= 0) {
            uint32_t *r = (uint32_t *)(void *)(dst_bgra + (size_t)(top_py - 1) * (size_t)pitch_bytes);
            for (int px = px0; px < px1; px++) r[px] = col_soft;
        }
        for (int py = top_py; py < bot_py && py < strip_h; py++) {
            uint32_t c;
            int from_top = py - top_py;
            int from_bot = bot_py - 1 - py;
            if (from_top < 2) c = col_crest;
            else if (from_bot < 2 && h_px >= 4) c = col_base;
            else c = col_body;
            uint32_t *r = (uint32_t *)(void *)(dst_bgra + (size_t)py * (size_t)pitch_bytes);
            for (int px = px0; px < px1; px++) r[px] = c;
        }
    }
}

void snow_render_composite_argb(const snow_sim *sim, uint32_t *canvas,
                                int w, int h, int stride, int scale) {
    if (!sim || !canvas || w <= 0 || h <= 0 || stride < w || scale < 0 || scale > 2) return;
    int pitch_bytes = stride * 4;
    int eff_scale = scale > 0 ? scale : (w >= SNOW_GRID_W * 2 ? 2 : 1);
    uint8_t *dst = (uint8_t *)(void *)canvas;

    for (int i = 0; i < SNOW_MAX_SHELVES; i++) {
        const snow_shelf *s = &sim->shelves[i];
        if (!s->active || s->max_h_q == 0) continue;
        draw_shelf_drift(dst, w, h, pitch_bytes, s, eff_scale, NULL);
    }

    for (uint8_t pass = 0; pass < 3; pass++) {
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            const snow_flake *f = &sim->flakes[i];
            if (f->kind == SNOW_FLAKE_INACTIVE || f->layer != pass) continue;
            int cx = fp_to_px_dim(f->x, w, SNOW_GRID_W);
            int cy = fp_to_px_dim(f->y, h, SNOW_GRID_H);
            if (cx < -20 || cy < -20 || cx >= w + 20 || cy >= h + 20) continue;
            draw_flake_px(dst, w, h, pitch_bytes, cx, cy,
                          f, sim->cfg.theme, eff_scale, NULL);
        }
    }
}
