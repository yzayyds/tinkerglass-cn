/*
 * snow_patch.c — zero-flicker two-layer direct BGRA stamper with incremental
 * in-place persistent drifts and exact reverse-order bit-for-bit restore.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "snow_patch.h"
#include "snow_sprites.h"

#include <string.h>

#define SNOW_DRIFT_HT_MASK (SNOW_DRIFT_HT_SIZE - 1u)

/* Division-free exact SWAR source-over for strictly premultiplied 0xAARRGGBB src
 * (where src_r, src_g, src_b <= src_a). Zero divisions, zero cross-lane carry. */
static inline uint32_t blend_over(uint32_t dst, uint32_t src) {
    uint32_t sa = src >> 24;
    if (sa == 0) return dst;
    if (sa == 255u) return src;
    uint32_t inv = 255u - sa;
    uint32_t rb = (dst & 0x00FF00FFu) * inv + 0x00800080u;
    rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    uint32_t ag = ((dst >> 8) & 0x00FF00FFu) * inv + 0x00800080u;
    ag = (ag + ((ag >> 8) & 0x00FF00FFu)) & 0xFF00FF00u;
    return src + (rb | ag);
}

static inline int fp_to_screen(int32_t fp, int scale) {
    int64_t v = (int64_t)fp * (int64_t)scale;
    if (v >= 0) return (int)(v >> SNOW_FP_SHIFT);
    return -(int)((-v + SNOW_FP_ONE - 1) >> SNOW_FP_SHIFT);
}

static inline uint32_t ht_hash(uint32_t off) {
    off ^= off >> 16;
    off *= 0x7FEB352Du;
    off ^= off >> 15;
    return off & SNOW_DRIFT_HT_MASK;
}

static inline uint32_t ht_find_bucket(const snow_patch_state *st, uint32_t off) {
    uint32_t b = ht_hash(off);
    while (st->drift_ht[b] != 0u) {
        uint32_t idx = st->drift_ht[b] - 1u;
        if (st->drift[idx].offset == off) return b;
        b = (b + 1u) & SNOW_DRIFT_HT_MASK;
    }
    return b;
}

/* Knuth Algorithm R backward-shift deletion: zero tombstones, constant O(1) probes. */
static void ht_remove(snow_patch_state *st, uint32_t off) {
    uint32_t b = ht_find_bucket(st, off);
    if (st->drift_ht[b] == 0u) return;
    uint32_t hole = b;
    uint32_t cur = (hole + 1u) & SNOW_DRIFT_HT_MASK;
    while (st->drift_ht[cur] != 0u) {
        uint32_t idx = st->drift_ht[cur] - 1u;
        uint32_t ideal = ht_hash(st->drift[idx].offset);
        uint32_t dist_cur = (cur - ideal) & SNOW_DRIFT_HT_MASK;
        uint32_t dist_hole = (hole - ideal) & SNOW_DRIFT_HT_MASK;
        if (dist_hole < dist_cur) {
            st->drift_ht[hole] = st->drift_ht[cur];
            hole = cur;
        }
        cur = (cur + 1u) & SNOW_DRIFT_HT_MASK;
    }
    st->drift_ht[hole] = 0u;
}

static void ht_update_index(snow_patch_state *st, uint32_t off, uint32_t new_idx) {
    uint32_t b = ht_find_bucket(st, off);
    if (st->drift_ht[b] != 0u) {
        st->drift_ht[b] = new_idx + 1u;
    }
}

static inline void drift_set_px(snow_patch_state *st, uint32_t off, uint32_t src, uint32_t gen) {
    uint32_t b = ht_find_bucket(st, off);
    uint32_t entry = st->drift_ht[b];
    if (entry != 0u) {
        snow_drift_px *dp = &st->drift[entry - 1u];
        dp->gen = gen;
        uint32_t want = blend_over(dp->orig, src);
        if (dp->cur != want) {
            st->fb[off] = want;
            dp->cur = want;
        }
        return;
    }
    if (st->drift_count >= SNOW_DRIFT_MAX_PX) return;
    uint32_t orig = st->fb[off];
    uint32_t cur = blend_over(orig, src);
    uint32_t idx = st->drift_count++;
    st->drift[idx].offset = off;
    st->drift[idx].orig = orig;
    st->drift[idx].cur = cur;
    st->drift[idx].gen = gen;
    st->drift_ht[b] = idx + 1u;
    st->fb[off] = cur;
}

static inline int px_excluded(const snow_patch_state *st, int x, int y) {
    for (uint8_t i = 0; i < st->excl_count; i++) {
        const snow_excl_rect *r = &st->excl[i];
        if (x >= r->x0 && x < r->x1 && y >= r->y0 && y < r->y1) return 1;
    }
    return 0;
}

static inline void dyn_stamp_px(snow_patch_state *st, int x, int y, uint32_t src) {
    if (x < 0 || y < 0 || x >= st->w || y >= st->h) return;
    if (px_excluded(st, x, y)) return;
    if (st->dyn_count >= SNOW_DYN_MAX_PX) return;
    uint32_t off = (uint32_t)y * (uint32_t)st->stride + (uint32_t)x;
    uint32_t orig = st->fb[off];
    st->dyn[st->dyn_count].offset = off;
    st->dyn[st->dyn_count].orig = orig;
    st->dyn_count++;
    st->fb[off] = blend_over(orig, src);
}

void snow_patch_init(snow_patch_state *st) {
    if (!st) return;
    memset(st, 0, sizeof *st);
}

static uint32_t hash_exclusions(const snow_excl_rect *rects, uint8_t count) {
    uint32_t h = 2166136261u;
    h = (h ^ count) * 16777619u;
    for (uint8_t i = 0; i < count; i++) {
        h = (h ^ (uint16_t)rects[i].x0) * 16777619u;
        h = (h ^ (uint16_t)rects[i].y0) * 16777619u;
        h = (h ^ (uint16_t)rects[i].x1) * 16777619u;
        h = (h ^ (uint16_t)rects[i].y1) * 16777619u;
    }
    return h ? h : 1u;
}

void snow_patch_set_exclusions(snow_patch_state *st, const snow_excl_rect *rects, int count) {
    if (!st) return;
    uint8_t n = 0;
    if (rects && count > 0) {
        for (int i = 0; i < count && n < SNOW_MAX_EXCL; i++) {
            if (rects[i].x1 > rects[i].x0 && rects[i].y1 > rects[i].y0) {
                st->excl[n++] = rects[i];
            }
        }
    }
    st->excl_count = n;
    st->excl_hash = (n == 0u) ? 0u : hash_exclusions(st->excl, n);
}

static void restore_dyn_only(snow_patch_state *st) {
    if (!st->fb || st->dyn_count == 0) {
        st->dyn_count = 0;
        return;
    }
    uint32_t *fb = st->fb;
    const snow_saved_px *dyn = st->dyn;
    for (uint32_t i = st->dyn_count; i > 0; i--) {
        const snow_saved_px *p = &dyn[i - 1u];
        fb[p->offset] = p->orig;
    }
    st->dyn_count = 0;
}

void snow_patch_restore(snow_patch_state *st) {
    if (!st) return;
    if (!st->fb) {
        st->dyn_count = 0;
        st->drift_count = 0;
        st->last_drift_epoch = 0;
        return;
    }
    restore_dyn_only(st);
    uint32_t *fb = st->fb;
    const snow_drift_px *drift = st->drift;
    for (uint32_t i = st->drift_count; i > 0; i--) {
        const snow_drift_px *p = &drift[i - 1u];
        fb[p->offset] = p->orig;
    }
    if (st->drift_count > 0) {
        memset(st->drift_ht, 0, sizeof st->drift_ht);
        st->drift_count = 0;
    }
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#endif
    st->fb = NULL;
    st->last_drift_epoch = 0;
}

/* Incremental row-major persistent drift sync: unchanged pixels do ZERO dmabuf I/O,
 * newly grown/re-tinted pixels update in-place, and melted/removed pixels restore cleanly. */
static void sync_drifts(snow_patch_state *st, const snow_sim *sim) {
    static const uint32_t col_crest = SNOW_PREMUL(246, 255, 255, 255);
    static const uint32_t col_body  = SNOW_PREMUL(232, 238, 248, 255);
    static const uint32_t col_base  = SNOW_PREMUL(214, 198, 220, 242);
    static const uint32_t col_soft  = SNOW_PREMUL(140, 238, 248, 255);

    uint32_t gen = ++st->drift_gen;
    if (gen == 0u) gen = ++st->drift_gen;

    uint32_t stride = (uint32_t)st->stride;

    if (snow_theme_accumulates(sim->cfg.theme)) {
        for (int s_idx = 0; s_idx < SNOW_MAX_SHELVES; s_idx++) {
            const snow_shelf *s = &sim->shelves[s_idx];
            if (!s->active || s->max_h_q == 0) continue;

            int base_py = (int)s->y * SNOW_GRID_SCALE;
            int max_h_px = ((int)s->max_h_q * SNOW_GRID_SCALE + 2) >> SNOW_H_SHIFT;
            if (max_h_px < 1) max_h_px = 1;

            int y_lo = base_py - max_h_px - 1;
            int y_hi = base_py + 1;
            if (y_lo < 0) y_lo = 0;
            if (y_hi > st->h) y_hi = st->h;
            if (y_lo >= y_hi) continue;

            int gx_lo = s->x0;
            int gx_hi = s->x1;
            if (gx_lo < 0) gx_lo = 0;
            if (gx_hi * SNOW_GRID_SCALE > st->w) gx_hi = st->w / SNOW_GRID_SCALE;
            if (gx_lo >= gx_hi) continue;

            for (int py = y_lo; py < y_hi; py++) {
                uint32_t row_off = (uint32_t)py * stride;
                for (int gx = gx_lo; gx < gx_hi; gx++) {
                    uint8_t hq = s->h[gx];
                    if (hq == 0) continue;
                    int h_px = ((int)hq * SNOW_GRID_SCALE + 2) >> SNOW_H_SHIFT;
                    if (h_px < 1) h_px = 1;
                    int top_py = base_py - h_px;
                    if (py < top_py - 1) continue;

                    uint32_t c;
                    if (py == top_py - 1) c = col_soft;
                    else if (py - top_py < 2) c = col_crest;
                    else if (base_py - py < 2 && h_px >= 4) c = col_base;
                    else c = col_body;

                    int px0 = gx * SNOW_GRID_SCALE;
                    uint32_t off0 = row_off + (uint32_t)px0;
                    if (!px_excluded(st, px0, py)) drift_set_px(st, off0, c, gen);
                    if (!px_excluded(st, px0 + 1, py)) drift_set_px(st, off0 + 1u, c, gen);
                }
            }
        }
    }

    /* Restore and compact any melted or removed drift pixels in-place. */
    uint32_t *fb = st->fb;
    uint32_t i = 0;
    while (i < st->drift_count) {
        if (st->drift[i].gen == gen) {
            i++;
            continue;
        }
        uint32_t off = st->drift[i].offset;
        fb[off] = st->drift[i].orig;
        ht_remove(st, off);
        uint32_t last = st->drift_count - 1u;
        if (i != last) {
            st->drift[i] = st->drift[last];
            ht_update_index(st, st->drift[i].offset, i);
        }
        st->drift_count = last;
    }
}

static void stamp_sprite(snow_patch_state *st, uint8_t sprite, int cx, int cy) {
    int x0 = cx - SNOW_SPRITE_W;
    int y0 = cy - SNOW_SPRITE_H;
    int w = st->w;
    int h = st->h;
    if (x0 + SNOW_SPRITE_W * 2 <= 0 || y0 + SNOW_SPRITE_H * 2 <= 0 || x0 >= w || y0 >= h) return;

    const uint8_t (*bmp)[SNOW_SPRITE_W] = SNOW_SPRITES[sprite - 1u];
    uint32_t *fb = st->fb;
    snow_saved_px *dyn = st->dyn;
    uint32_t count = st->dyn_count;
    uint32_t stride = (uint32_t)st->stride;

    for (int sy = 0; sy < SNOW_SPRITE_H; sy++) {
        for (int rep = 0; rep < 2; rep++) {
            int py = y0 + sy * 2 + rep;
            if (py < 0 || py >= h) continue;
            uint32_t row_off = (uint32_t)py * stride;
            for (int sx = 0; sx < SNOW_SPRITE_W; sx++) {
                uint8_t idx = bmp[sy][sx];
                if (idx == 0) continue;
                uint32_t c = SNOW_SPRITE_PAL[idx];
                int px = x0 + sx * 2;
                if (px >= 0 && px < w && !px_excluded(st, px, py)) {
                    if (count >= SNOW_DYN_MAX_PX) { st->dyn_count = count; return; }
                    uint32_t off = row_off + (uint32_t)px;
                    uint32_t orig = fb[off];
                    dyn[count].offset = off;
                    dyn[count].orig = orig;
                    count++;
                    fb[off] = blend_over(orig, c);
                }
                if (px + 1 >= 0 && px + 1 < w && !px_excluded(st, px + 1, py)) {
                    if (count >= SNOW_DYN_MAX_PX) { st->dyn_count = count; return; }
                    uint32_t off = row_off + (uint32_t)(px + 1);
                    uint32_t orig = fb[off];
                    dyn[count].offset = off;
                    dyn[count].orig = orig;
                    count++;
                    fb[off] = blend_over(orig, c);
                }
            }
        }
    }
    st->dyn_count = count;
}

static void stamp_rain(snow_patch_state *st, const snow_flake *f, int cx, int cy) {
    int len = f->layer == 0 ? 7 : (f->layer == 1 ? 11 : 15);
    int vy = f->vy > 128 ? (int)f->vy : 128;
    int slant = ((int)f->vx * len) / vy;
    if (slant > 14) slant = 14;
    if (slant < -14) slant = -14;

    uint32_t col_tail, col_tip;
    if (f->layer == 0) {
        col_tail = SNOW_PREMUL(105, 165, 208, 255);
        col_tip  = SNOW_PREMUL(160, 195, 232, 255);
    } else if (f->layer == 1) {
        col_tail = SNOW_PREMUL(150, 185, 224, 255);
        col_tip  = SNOW_PREMUL(215, 220, 244, 255);
    } else {
        col_tail = SNOW_PREMUL(185, 200, 234, 255);
        col_tip  = SNOW_PREMUL(242, 238, 250, 255);
    }

    int thick = f->layer == 2 ? 2 : 1;
    for (int k = 0; k < len; k++) {
        int px = cx - (slant * k) / len;
        int py = cy - k;
        uint32_t c = (k < 3) ? col_tip : col_tail;
        dyn_stamp_px(st, px, py, c);
        if (thick == 2 && k < len - 2) {
            dyn_stamp_px(st, px + 1, py, col_tail);
        }
    }
}

static void stamp_confetti(snow_patch_state *st, const snow_flake *f, int cx, int cy, int small) {
    uint32_t col = SNOW_CONFETTI_PAL[(f->sprite > 0u ? (f->sprite - 1u) : 0u) % SNOW_CONFETTI_COLORS];
    uint32_t rot = (f->phase >> 5) & 3u;
    int rw, rh;
    if (small) {
        rw = (rot & 1u) ? 4 : 3;
        rh = (rot & 1u) ? 3 : 4;
    } else if (f->layer == 0) {
        rw = (rot == 0u) ? 5 : (rot == 2u ? 2 : 4);
        rh = (rot == 0u) ? 2 : (rot == 2u ? 5 : 3);
    } else if (f->layer == 1) {
        rw = (rot == 0u) ? 7 : (rot == 2u ? 3 : 5);
        rh = (rot == 0u) ? 3 : (rot == 2u ? 7 : 4);
    } else {
        rw = (rot == 0u) ? 9 : (rot == 2u ? 4 : 6);
        rh = (rot == 0u) ? 4 : (rot == 2u ? 9 : 5);
    }

    int x0 = cx - rw / 2;
    int y0 = cy - rh / 2;
    for (int dy = 0; dy < rh; dy++) {
        for (int dx = 0; dx < rw; dx++) {
            dyn_stamp_px(st, x0 + dx, y0 + dy, col);
        }
    }
}

static void stamp_spark(snow_patch_state *st, const snow_flake *f, uint8_t theme, int cx, int cy) {
    if (theme == SNOW_THEME_XMAS && f->sprite >= 1u && f->sprite <= SNOW_SPRITE_COUNT) {
        stamp_sprite(st, f->sprite, cx, cy);
        return;
    }
    if (theme == SNOW_THEME_CONFETTI && f->sprite >= 1u) {
        stamp_confetti(st, f, cx, cy, 1);
        return;
    }
    uint32_t c = (theme == SNOW_THEME_RAIN)
        ? SNOW_PREMUL(195, 198, 236, 255)
        : SNOW_PREMUL(190, 240, 248, 255);
    dyn_stamp_px(st, cx, cy, c);
    dyn_stamp_px(st, cx + 1, cy, c);
    dyn_stamp_px(st, cx, cy + 1, c);
}

static void stamp_particle(snow_patch_state *st, const snow_flake *f, uint8_t theme) {
    int cx = fp_to_screen(f->x, SNOW_GRID_SCALE);
    int cy = fp_to_screen(f->y, SNOW_GRID_SCALE);

    if (f->kind == SNOW_FLAKE_SPARK) {
        if (cx < -16 || cy < -16 || cx >= st->w + 16 || cy >= st->h + 16) return;
        stamp_spark(st, f, theme, cx, cy);
        return;
    }
    if (theme == SNOW_THEME_RAIN && f->kind == SNOW_FLAKE_AMBIENT) {
        if (cx < -20 || cy < -20 || cx >= st->w + 20 || cy >= st->h + 20) return;
        stamp_rain(st, f, cx, cy);
        return;
    }
    if (theme == SNOW_THEME_CONFETTI && f->kind == SNOW_FLAKE_AMBIENT) {
        if (cx < -12 || cy < -12 || cx >= st->w + 12 || cy >= st->h + 12) return;
        stamp_confetti(st, f, cx, cy, 0);
        return;
    }
    if (theme == SNOW_THEME_XMAS && f->sprite >= 1u && f->sprite <= SNOW_SPRITE_COUNT) {
        stamp_sprite(st, f->sprite, cx, cy);
        return;
    }

    int w = st->w;
    int h = st->h;
    if (cx < -4 || cy < -4 || cx >= w + 4 || cy >= h + 4) return;

    int rad;
    uint32_t core, halo;
    if (f->kind == SNOW_FLAKE_SHED) {
        rad = f->layer >= 2 ? 3 : 2;
        core = SNOW_PREMUL(245, 255, 255, 255);
        halo = SNOW_PREMUL(150, 224, 240, 255);
    } else if (f->layer == 0) {
        rad = 1;
        core = SNOW_PREMUL(150, 232, 244, 255);
        halo = SNOW_PREMUL(72, 216, 234, 255);
    } else if (f->layer == 1) {
        rad = 2;
        core = SNOW_PREMUL(218, 248, 252, 255);
        halo = SNOW_PREMUL(105, 224, 240, 255);
    } else {
        rad = 3;
        core = SNOW_PREMUL(248, 255, 255, 255);
        halo = SNOW_PREMUL(128, 230, 244, 255);
    }

    int r2 = rad * rad + (rad > 1 ? 1 : 0);
    int core_r2 = rad > 1 ? (rad - 1) * (rad - 1) : 0;
    uint32_t *fb = st->fb;
    snow_saved_px *dyn = st->dyn;
    uint32_t count = st->dyn_count;
    uint32_t stride = (uint32_t)st->stride;

    for (int dy = -rad; dy <= rad; dy++) {
        int py = cy + dy;
        if (py < 0 || py >= h) continue;
        uint32_t row_off = (uint32_t)py * stride;
        int dy2 = dy * dy;
        for (int dx = -rad; dx <= rad; dx++) {
            int d2 = dx * dx + dy2;
            if (d2 > r2) continue;
            int px = cx + dx;
            if (px < 0 || px >= w || px_excluded(st, px, py)) continue;
            if (count >= SNOW_DYN_MAX_PX) { st->dyn_count = count; return; }
            uint32_t off = row_off + (uint32_t)px;
            uint32_t orig = fb[off];
            dyn[count].offset = off;
            dyn[count].orig = orig;
            count++;
            fb[off] = blend_over(orig, d2 <= core_r2 ? core : halo);
        }
    }
    st->dyn_count = count;
}

uint32_t snow_patch_stamp(snow_patch_state *st, const snow_sim *sim,
                          uint32_t *fb, int w, int h, int stride) {
    if (!st) return 0;
    if (!sim || !sim->cfg.enabled || !fb || w <= 0 || h <= 0 || stride < w) {
        snow_patch_restore(st);
        return 0;
    }

    int need_drift_sync = 0;
    if (st->fb != fb || st->w != w || st->h != h || st->stride != stride) {
        snow_patch_restore(st);
        st->fb = fb;
        st->w = w;
        st->h = h;
        st->stride = stride;
        need_drift_sync = 1;
    } else {
        /* Same front buffer: ONLY restore dynamic moving particles!
         * Persistent drifts stay untouched on fb (zero scanout flicker!). */
        restore_dyn_only(st);
        if (st->last_drift_epoch != sim->drift_epoch || st->last_excl_hash != st->excl_hash) {
            need_drift_sync = 1;
        }
    }

    if (need_drift_sync) {
        sync_drifts(st, sim);
        st->last_drift_epoch = sim->drift_epoch;
        st->last_excl_hash = st->excl_hash;
    }

    uint8_t theme = sim->cfg.theme;
    for (uint8_t pass = 0; pass < 3; pass++) {
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            const snow_flake *f = &sim->flakes[i];
            if (f->kind == SNOW_FLAKE_INACTIVE || f->layer != pass) continue;
            stamp_particle(st, f, theme);
        }
    }

#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#endif
    return st->drift_count + st->dyn_count;
}
