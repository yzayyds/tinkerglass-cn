/*
 * lookup_patch.c — zero-flicker two-layer direct scanout BGRA stamper
 * with exact reverse-order bit-for-bit pixel restoration (zero libm).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "lookup_patch.h"

#include <string.h>

static inline uint32_t premul_bgra(uint32_t a, uint32_t r, uint32_t g, uint32_t b) {
    if (a > 255u) a = 255u;
    uint32_t pr = (r * a + 127u) / 255u;
    uint32_t pg = (g * a + 127u) / 255u;
    uint32_t pb = (b * a + 127u) / 255u;
    return (a << 24) | (pr << 16) | (pg << 8) | pb;
}

/* Division-free exact SWAR source-over for strictly premultiplied 0xAARRGGBB src. */
static inline uint32_t blend_over(uint32_t dst, uint32_t src) {
    uint32_t sa = src >> 24;
    if (sa == 0u) return dst;
    if (sa == 255u) return src;
    uint32_t inv = 255u - sa;
    uint32_t rb = (dst & 0x00FF00FFu) * inv + 0x00800080u;
    rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    uint32_t ag = ((dst >> 8) & 0x00FF00FFu) * inv + 0x00800080u;
    ag = (ag + ((ag >> 8) & 0x00FF00FFu)) & 0xFF00FF00u;
    return src + (rb | ag);
}

static inline int round_f_to_i(float v) {
    return (v >= 0.0f) ? (int)(v + 0.5f) : (int)(v - 0.5f);
}

static inline void dsb_st_barrier(void) {
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#endif
}

static void restore_reticle(lookup_patch_state *st) {
    if (!st->fb || st->ret_count == 0u) {
        st->ret_count = 0u;
        st->last_ret_key = 0u;
        return;
    }
    uint32_t *fb = st->fb;
    const lookup_saved_px *ret = st->ret;
    for (uint32_t i = st->ret_count; i > 0u; i--) {
        const lookup_saved_px *p = &ret[i - 1u];
        fb[p->offset] = p->orig;
    }
    st->ret_count = 0u;
    st->last_ret_key = 0u;
}

static void restore_glow(lookup_patch_state *st) {
    if (!st->fb || !st->glow_active || st->glow_count == 0u) {
        st->glow_active = 0;
        st->glow_count = 0u;
        st->last_glow_level = 0u;
        return;
    }
    uint32_t *fb = st->fb;
    int x0 = st->glow_x0;
    int x1 = st->glow_x1;
    int gh = st->glow_h;
    int gw = x1 - x0;
    uint32_t stride = (uint32_t)st->stride;
    for (int y = gh - 1; y >= 0; y--) {
        uint32_t row_off = (uint32_t)y * stride + (uint32_t)x0;
        const uint32_t *src_row = &st->glow_orig[(uint32_t)y * (uint32_t)gw];
        for (int dx = gw - 1; dx >= 0; dx--) {
            fb[row_off + (uint32_t)dx] = src_row[dx];
        }
    }
    st->glow_active = 0;
    st->glow_count = 0u;
    st->last_glow_level = 0u;
}

void lookup_patch_init(lookup_patch_state *st) {
    if (!st) return;
    memset(st, 0, sizeof *st);
}

void lookup_patch_restore(lookup_patch_state *st) {
    if (!st) return;
    if (!st->fb) {
        st->ret_count = 0u;
        st->last_ret_key = 0u;
        st->glow_active = 0;
        st->glow_count = 0u;
        st->last_glow_level = 0u;
        return;
    }
    restore_reticle(st);
    restore_glow(st);
    dsb_st_barrier();
    st->fb = NULL;
}

static void compute_glow_rect(int w, int h, int *x0_out, int *x1_out, int *gh_out) {
    int x0, x1;
    if (w >= 1920) {
        x0 = (w - 1800) / 2;
        x1 = x0 + 1800;
    } else {
        int margin = w / 32;
        if (margin < 2 && w > 8) margin = 2;
        x0 = margin;
        x1 = w - margin;
    }
    if (x1 <= x0) {
        x0 = 0;
        x1 = w;
    }

    int gh = (h * 28 + 540) / 1080;
    if (gh < 6) gh = 6;
    if (gh > 28) gh = 28;
    if (gh > h / 2) gh = h > 1 ? h / 2 : 1;

    int gw = x1 - x0;
    while (gw > 0 && (uint32_t)gw * (uint32_t)gh > LOOKUP_GLOW_MAX_PX) {
        gh--;
    }
    if (gh < 1) gh = 1;

    *x0_out = x0;
    *x1_out = x1;
    *gh_out = gh;
}

static void sync_glow(lookup_patch_state *st, uint8_t glow_level) {
    if (glow_level == 0u) {
        restore_glow(st);
        return;
    }

    int x0 = 0, x1 = 0, gh = 0;
    compute_glow_rect(st->w, st->h, &x0, &x1, &gh);
    int gw = x1 - x0;
    if (gw <= 0 || gh <= 0 || (uint32_t)gw * (uint32_t)gh > LOOKUP_GLOW_MAX_PX) {
        restore_glow(st);
        return;
    }

    uint32_t *fb = st->fb;
    uint32_t stride = (uint32_t)st->stride;

    if (!st->glow_active || st->glow_x0 != x0 || st->glow_x1 != x1 || st->glow_h != gh) {
        restore_glow(st);
        st->glow_x0 = x0;
        st->glow_x1 = x1;
        st->glow_h = gh;
        st->glow_count = (uint32_t)gw * (uint32_t)gh;
        for (int y = 0; y < gh; y++) {
            uint32_t row_off = (uint32_t)y * stride + (uint32_t)x0;
            uint32_t *dst_orig = &st->glow_orig[(uint32_t)y * (uint32_t)gw];
            memcpy(dst_orig, &fb[row_off], (size_t)gw * sizeof(uint32_t));
        }
        st->glow_active = 1;
    }

    int fade = (gw * 15) / 100;
    if (fade < 1) fade = 1;

    for (int y = 0; y < gh; y++) {
        /* Map y in [0..gh-1] onto canonical [0..27] vertical curve. */
        int y_canon = (gh > 1) ? (y * 27) / (gh - 1) : 0;
        uint32_t a_y, cr, cg, cb;
        if (y_canon < 4) {
            a_y = 225u - (uint32_t)y_canon * 8u;
            cr = 255u;
            cg = 198u;
            cb = 48u;
        } else {
            float t = 1.0f - (float)(y_canon - 3) / 25.0f;
            if (t < 0.0f) t = 0.0f;
            a_y = (uint32_t)(195.0f * (t * t) + 0.5f);
            cr = 255u;
            cg = 162u;
            cb = 16u;
        }

        uint32_t base_a = (a_y * (uint32_t)glow_level + 127u) / 255u;
        uint32_t row_off = (uint32_t)y * stride + (uint32_t)x0;
        const uint32_t *orig_row = &st->glow_orig[(uint32_t)y * (uint32_t)gw];

        for (int dx = 0; dx < gw; dx++) {
            int edge_d = dx < (gw - 1 - dx) ? dx : (gw - 1 - dx);
            uint32_t eff_a = base_a;
            if (edge_d < fade) {
                float s = (float)(edge_d + 1) / (float)fade;
                float smooth = s * s * (3.0f - 2.0f * s);
                eff_a = (uint32_t)((float)base_a * smooth + 0.5f);
            }
            if (eff_a == 0u) {
                fb[row_off + (uint32_t)dx] = orig_row[dx];
            } else {
                uint32_t src = premul_bgra(eff_a, cr, cg, cb);
                fb[row_off + (uint32_t)dx] = blend_over(orig_row[dx], src);
            }
        }
    }

    st->last_glow_level = glow_level;
}

static inline void ret_stamp_px(lookup_patch_state *st, int x, int y, uint32_t src) {
    if (x < 0 || y < 0 || x >= st->w || y >= st->h) return;
    if (st->ret_count >= LOOKUP_RET_MAX_PX) return;
    uint32_t off = (uint32_t)y * (uint32_t)st->stride + (uint32_t)x;
    uint32_t orig = st->fb[off];
    st->ret[st->ret_count].offset = off;
    st->ret[st->ret_count].orig = orig;
    st->ret_count++;
    st->fb[off] = blend_over(orig, src);
}

static void stamp_reticle_anchor(lookup_patch_state *st, int cx, int cy,
                                 uint32_t col, uint32_t shadow) {
    /* 4 subtle 3 px ticks at radius 8..10 around exact screen center. */
    static const int8_t dirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    for (int d = 0; d < 4; d++) {
        int sx = dirs[d][0];
        int sy = dirs[d][1];
        for (int r = 8; r <= 10; r++) {
            int px = cx + sx * r;
            int py = cy + sy * r;
            ret_stamp_px(st, px + (sy != 0 ? 1 : 0), py + (sx != 0 ? 1 : 0), shadow);
        }
    }
    for (int d = 0; d < 4; d++) {
        int sx = dirs[d][0];
        int sy = dirs[d][1];
        for (int r = 8; r <= 10; r++) {
            ret_stamp_px(st, cx + sx * r, cy + sy * r, col);
        }
    }
}

static void stamp_reticle_horizon(lookup_patch_state *st, int cx, int my,
                                  int roll_deg, uint32_t col, uint32_t shadow) {
    float c = 1.0f, s = 0.0f;
    lookup_fast_cos_sin_deg((float)(-roll_deg), &c, &s);

    /* Shadow pass: 5x5 rounded center halo + rotated 1 px shadow wings. */
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            if (dx * dx + dy * dy <= 5) {
                ret_stamp_px(st, cx + dx, my + dy, shadow);
            }
        }
    }
    for (int side = -1; side <= 1; side += 2) {
        for (int t = 7; t <= 19; t++) {
            float ft = (float)(side * t);
            int px = cx + round_f_to_i(ft * c);
            int py = my + round_f_to_i(ft * s);
            ret_stamp_px(st, px, py + 1, shadow);
            ret_stamp_px(st, px + 1, py + 1, shadow);
        }
    }

    /* Foreground pass: crisp 3x3 center dot + 2 px level wings. */
    for (int side = -1; side <= 1; side += 2) {
        for (int t = 7; t <= 19; t++) {
            float ft = (float)(side * t);
            int px = cx + round_f_to_i(ft * c);
            int py = my + round_f_to_i(ft * s);
            ret_stamp_px(st, px, py, col);
            if (c >= 0.7f || c <= -0.7f) {
                ret_stamp_px(st, px, py - 1, col);
            } else {
                ret_stamp_px(st, px + 1, py, col);
            }
        }
    }
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            ret_stamp_px(st, cx + dx, my + dy, col);
        }
    }
}

static uint32_t build_ret_key(uint8_t reticle_en, uint8_t mode, int dy_px, int roll_deg) {
    if (!reticle_en) return 0u;
    uint32_t k = (1u << 31) |
                 (((uint32_t)mode & 3u) << 28) |
                 (((uint32_t)(uint16_t)(int16_t)dy_px & 0x0FFFu) << 12) |
                 ((uint32_t)(uint16_t)(int16_t)roll_deg & 0x0FFFu);
    return k ? k : 1u;
}

uint32_t lookup_patch_stamp(lookup_patch_state *st, const lookup_visual *vis,
                            uint32_t *fb, int w, int h, int stride) {
    if (!st) return 0u;
    if (!vis || !vis->visible || !fb || w <= 0 || h <= 0 || stride < w) {
        lookup_patch_restore(st);
        return 0u;
    }

    int dy_px = 0;
    int roll_deg = 0;
    uint8_t mode = 0u;
    if (vis->reticle_en) {
        float pitch_deg = (float)vis->pitch_d10 * 0.1f;
        float scale = (float)h / 1080.0f;
        dy_px = round_f_to_i(pitch_deg * 3.2f * scale);
        int max_dy = (h / 3 < 96) ? (h / 3) : 96;
        if (dy_px > max_dy) dy_px = max_dy;
        if (dy_px < -max_dy) dy_px = -max_dy;

        roll_deg = (vis->roll_d10 >= 0) ? ((vis->roll_d10 + 5) / 10)
                                        : ((vis->roll_d10 - 5) / 10);
        if (roll_deg > 45) roll_deg = 45;
        if (roll_deg < -45) roll_deg = -45;

        if (vis->alert_active) mode = 2u;
        else if (vis->pitch_d10 >= -30 && vis->pitch_d10 <= 30 &&
                 vis->roll_d10 >= -30 && vis->roll_d10 <= 30) mode = 1u;
        else mode = 0u;
    }

    uint32_t want_ret_key = build_ret_key(vis->reticle_en, mode, dy_px, roll_deg);
    uint8_t want_glow = vis->glow_level;

    int same_fb = (st->fb == fb && st->w == w && st->h == h && st->stride == stride);
    if (same_fb && want_glow == st->last_glow_level && want_ret_key == st->last_ret_key) {
        return st->glow_count + st->ret_count;
    }

    if (!same_fb) {
        lookup_patch_restore(st);
        st->fb = fb;
        st->w = w;
        st->h = h;
        st->stride = stride;
    } else if (want_glow != st->last_glow_level) {
        /* Always clear reticle BEFORE modifying glow layer so glow_orig never
         * captures reticle pixels and reverse restore order stays exact. */
        restore_reticle(st);
    } else {
        restore_reticle(st);
    }

    if (!same_fb || want_glow != st->last_glow_level) {
        sync_glow(st, want_glow);
    }

    if (vis->reticle_en) {
        uint32_t col_anchor = premul_bgra(115u, 225u, 232u, 240u);
        uint32_t col_shadow = premul_bgra(145u, 8u, 12u, 18u);
        uint32_t col_anch_sh = premul_bgra(90u, 8u, 12u, 18u);
        uint32_t col_ret;
        if (mode == 2u) {
            col_ret = premul_bgra(235u, 255u, 194u, 48u);
        } else if (mode == 1u) {
            col_ret = premul_bgra(185u, 150u, 245u, 210u);
        } else {
            col_ret = premul_bgra(205u, 242u, 246u, 250u);
        }

        int cx = w / 2;
        int cy = h / 2;
        stamp_reticle_anchor(st, cx, cy, col_anchor, col_anch_sh);
        stamp_reticle_horizon(st, cx, cy + dy_px, roll_deg, col_ret, col_shadow);
        st->last_ret_key = want_ret_key;
    }

    dsb_st_barrier();
    return st->glow_count + st->ret_count;
}
