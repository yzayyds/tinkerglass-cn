/*
 * snow_sim.c — fixed-point (Q8.8) snow particle physics, smooth drift
 * heightfields, and window-close avalanche shedding.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "snow_sim.h"
#include "snow_sprites.h"

#include <string.h>

#define SNOW_AMBIENT_LIGHT     70
#define SNOW_AMBIENT_NORMAL    130
#define SNOW_AMBIENT_BLIZZARD  220
#define SNOW_AMBIENT_CAP       SNOW_AMBIENT_BLIZZARD

/* Max height difference (quarter-cells) between adjacent columns (~26 deg slope). */
#define SNOW_MAX_SLOPE_Q       2
/* Edge taper caps (quarter-cells) at shelf ends so drifts round off cleanly. */
#define SNOW_EDGE_CAP0_Q       8
#define SNOW_EDGE_CAP1_Q       16
/* Shelf matching tolerances (grid cells). */
#define SNOW_MATCH_DY_MAX             2
#define SNOW_MATCH_DX_MAX             16
#define SNOW_SCROLL_DY_MAX            110  /* up to 220 px menu scroll / focus shift */
#define SNOW_SCROLL_DX_MAX            28
#define SNOW_SCROLL_DW_MAX            28
#define SNOW_SCROLL_REVERSAL_TICKS    22u  /* ~0.73 s at 30 fps */
#define SNOW_SCROLL_SHAKE_ENERGY      120
#define SNOW_SCROLL_COOLDOWN_TICKS    45u  /* 1.5 s cooldown between scroll shakes */
#define SNOW_MELT_INTERVAL_TICKS      18u  /* ~0.6 s at 30 fps */
#define SNOW_MELT_COL_STRIDE          12u  /* ~7.2 s per quarter-cell (~14 s per px) */
#define SNOW_MAX_SPARKS               80   /* cap landing dust / splash / bounce sparks */

/* Quarter-wave sine table: round(256 * sin(i * pi / 128)) for i = 0..64. */
static const int16_t g_sin_q[65] = {
      0,   6,  13,  19,  25,  31,  38,  44,
     50,  56,  62,  68,  74,  80,  86,  92,
     98, 104, 109, 115, 121, 126, 132, 137,
    142, 147, 152, 157, 162, 167, 172, 177,
    181, 185, 190, 194, 198, 202, 206, 209,
    213, 216, 220, 223, 226, 229, 231, 234,
    237, 239, 241, 243, 245, 247, 248, 250,
    251, 252, 253, 254, 255, 255, 256, 256,
    256
};

static int16_t sin256(uint8_t a) {
    uint8_t q = a >> 6;
    uint8_t i = a & 63u;
    switch (q) {
        case 0: return g_sin_q[i];
        case 1: return g_sin_q[64u - i];
        case 2: return (int16_t)-g_sin_q[i];
        default: return (int16_t)-g_sin_q[64u - i];
    }
}

static uint32_t rng_next(snow_sim *sim) {
    uint32_t x = sim->rng;
    if (x == 0) x = 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    sim->rng = x;
    return x;
}

static int32_t rng_range(snow_sim *sim, int32_t lo, int32_t hi) {
    if (hi <= lo) return lo;
    uint32_t span = (uint32_t)(hi - lo + 1);
    return lo + (int32_t)(rng_next(sim) % span);
}

static int ambient_target(uint8_t density) {
    switch (density) {
        case SNOW_DENSITY_LIGHT:    return SNOW_AMBIENT_LIGHT;
        case SNOW_DENSITY_BLIZZARD: return SNOW_AMBIENT_BLIZZARD;
        default:                    return SNOW_AMBIENT_NORMAL;
    }
}

uint8_t snow_sim_max_height_q(uint8_t accumulation, uint8_t shelf_kind) {
    if (accumulation == SNOW_ACCUM_OFF) return 0;
    if (accumulation == SNOW_ACCUM_LOW) {
        return shelf_kind == SNOW_SHELF_TEXT ? 12u : 24u;
    }
    return shelf_kind == SNOW_SHELF_TEXT ? 24u : 56u;
}

static uint8_t col_cap_q(const snow_shelf *s, int x, uint8_t base_max) {
    if (base_max == 0) return 0;
    int dist_l = x - s->x0;
    int dist_r = (s->x1 - 1) - x;
    int edge = dist_l < dist_r ? dist_l : dist_r;
    uint8_t cap = base_max;
    if (edge <= 0 && cap > SNOW_EDGE_CAP0_Q) cap = SNOW_EDGE_CAP0_Q;
    else if (edge == 1 && cap > SNOW_EDGE_CAP1_Q) cap = SNOW_EDGE_CAP1_Q;
    return cap;
}

int snow_theme_accumulates(uint8_t theme) {
    return theme == SNOW_THEME_SNOW || theme == SNOW_THEME_XMAS;
}

int snow_should_hide_in_flight(uint8_t hide_in_flight, int bg_visible, int menu_open) {
    return hide_in_flight && !bg_visible && !menu_open;
}

static void configure_ambient_for_theme(snow_sim *sim, snow_flake *f, uint32_t r) {
    uint8_t layer = f->layer;
    uint8_t theme = sim->cfg.theme;

    if (theme == SNOW_THEME_RAIN) {
        if (layer == 0) f->vy = (int16_t)rng_range(sim, 460, 660);
        else if (layer == 1) f->vy = (int16_t)rng_range(sim, 680, 940);
        else f->vy = (int16_t)rng_range(sim, 940, 1280);
        f->phase_step = 0;
        f->mass_q = 0;
        f->sprite = SNOW_SPRITE_NONE;
    } else if (theme == SNOW_THEME_CONFETTI) {
        if (layer == 0) f->vy = (int16_t)rng_range(sim, 170, 260);
        else if (layer == 1) f->vy = (int16_t)rng_range(sim, 250, 380);
        else f->vy = (int16_t)rng_range(sim, 340, 490);
        f->phase_step = (uint8_t)rng_range(sim, 4, 9);
        f->mass_q = 0;
        f->sprite = (uint8_t)(1u + ((r >> 16) % SNOW_CONFETTI_COLORS));
    } else {
        /* Snow / Xmas: velocities tuned for silky-smooth motion at 30 fps. */
        if (layer == 0) {
            f->vy = (int16_t)rng_range(sim, 140, 230);   /* 0.55 .. 0.90 cells/tick */
            f->mass_q = 14;
        } else if (layer == 1) {
            f->vy = (int16_t)rng_range(sim, 230, 365);   /* 0.90 .. 1.43 cells/tick */
            f->mass_q = 22;
        } else {
            f->vy = (int16_t)rng_range(sim, 350, 520);   /* 1.37 .. 2.03 cells/tick */
            f->mass_q = 32;
        }
        f->phase_step = (uint8_t)rng_range(sim, 1, 3);
        if (theme == SNOW_THEME_XMAS && layer >= 1u && ((r >> 16) % 100u) < 20u) {
            f->sprite = (uint8_t)(1u + ((r >> 24) % SNOW_SPRITE_COUNT));
        } else {
            f->sprite = SNOW_SPRITE_NONE;
        }
    }
}

static void spawn_ambient(snow_sim *sim, snow_flake *f, int anywhere_y) {
    uint32_t r = rng_next(sim);
    /* Layer distribution: 35% far (0), 40% mid (1), 25% near (2). */
    uint32_t lp = r % 20u;
    uint8_t layer = lp < 7u ? 0u : (lp < 15u ? 1u : 2u);

    int32_t gx = rng_range(sim, 0, SNOW_GRID_W - 1);
    int32_t gy = anywhere_y ? rng_range(sim, 0, SNOW_GRID_H - 1)
                            : rng_range(sim, -20, -1);

    f->x = gx * SNOW_FP_ONE;
    f->y = gy * SNOW_FP_ONE;
    f->vx = 0;
    f->origin_y = -100;
    f->kind = SNOW_FLAKE_AMBIENT;
    f->layer = layer;
    f->phase = (uint8_t)(r >> 8);
    f->age = 0;
    configure_ambient_for_theme(sim, f, r);
}

static int alloc_spark_slot(snow_sim *sim) {
    int sparks = 0;
    int first_free = -1;
    for (int i = SNOW_AMBIENT_CAP; i < SNOW_MAX_FLAKES; i++) {
        uint8_t k = sim->flakes[i].kind;
        if (k == SNOW_FLAKE_SPARK) {
            if (++sparks >= SNOW_MAX_SPARKS) return -1;
        } else if (k == SNOW_FLAKE_INACTIVE && first_free < 0) {
            first_free = i;
        }
    }
    return first_free;
}

static void spawn_spark(snow_sim *sim, int32_t gx, int32_t gy, int16_t vx, int16_t vy,
                        uint8_t layer, uint8_t sprite, uint8_t ttl) {
    int slot = alloc_spark_slot(sim);
    if (slot < 0) return;
    snow_flake *s = &sim->flakes[slot];
    s->x = gx * SNOW_FP_ONE + rng_range(sim, -64, 64);
    s->y = gy * SNOW_FP_ONE;
    s->vx = vx;
    s->vy = vy;
    s->origin_y = (int16_t)gy;
    s->kind = SNOW_FLAKE_SPARK;
    s->layer = layer;
    s->phase = (uint8_t)rng_next(sim);
    s->phase_step = 7;
    s->mass_q = ttl; /* stores spark lifetime in ticks */
    s->age = 0;
    s->sprite = sprite;
}

static void spawn_landing_fx(snow_sim *sim, const snow_flake *f, int32_t gx, int32_t surf_y) {
    uint8_t theme = sim->cfg.theme;
    if (theme == SNOW_THEME_RAIN) {
        /* Two crisp water splash droplets popping off the ledge. */
        int16_t vx1 = (int16_t)(-rng_range(sim, 160, 340) + sim->wind_fp / 3);
        int16_t vx2 = (int16_t)(rng_range(sim, 160, 340) + sim->wind_fp / 3);
        int16_t vy1 = (int16_t)-rng_range(sim, 220, 400);
        int16_t vy2 = (int16_t)-rng_range(sim, 190, 360);
        spawn_spark(sim, gx, surf_y - 1, vx1, vy1, f->layer, 0, (uint8_t)rng_range(sim, 7, 11));
        spawn_spark(sim, gx, surf_y - 1, vx2, vy2, f->layer, 0, (uint8_t)rng_range(sim, 7, 11));
    } else if (theme == SNOW_THEME_CONFETTI) {
        /* Soft micro-bounce keeping the confetti piece's vibrant color. */
        int16_t vx = (int16_t)(rng_range(sim, -240, 240) + (sim->wind_fp + sim->imu_wind_fp) / 2);
        int16_t vy = (int16_t)-rng_range(sim, 170, 280);
        spawn_spark(sim, gx, surf_y - 1, vx, vy, f->layer, f->sprite, (uint8_t)rng_range(sim, 10, 14));
    } else if (theme == SNOW_THEME_XMAS && f->sprite >= 1u && f->sprite <= SNOW_SPRITE_COUNT) {
        /* Playful short micro-bounce for festive Xmas sprites! */
        int16_t vx = (int16_t)(rng_range(sim, -260, 260) + sim->wind_fp / 2);
        int16_t vy = (int16_t)-rng_range(sim, 250, 370);
        spawn_spark(sim, gx, surf_y - 2, vx, vy, 2u, f->sprite, (uint8_t)rng_range(sim, 12, 16));
    } else {
        /* Subtle 1-2 powdery snow-dust sparks on landing. */
        int n = (rng_next(sim) & 1u) ? 2 : 1;
        for (int k = 0; k < n; k++) {
            int16_t dir = (k == 0) ? -1 : 1;
            int16_t vx = (int16_t)(dir * rng_range(sim, 110, 250) + sim->wind_fp / 3);
            int16_t vy = (int16_t)-rng_range(sim, 160, 290);
            spawn_spark(sim, gx, surf_y - 1, vx, vy, 1u, 0, (uint8_t)rng_range(sim, 7, 11));
        }
    }
}

static int alloc_shed_slot(snow_sim *sim) {
    /* Prefer dedicated shed pool [SNOW_AMBIENT_CAP .. SNOW_MAX_FLAKES). */
    for (int i = SNOW_AMBIENT_CAP; i < SNOW_MAX_FLAKES; i++) {
        if (sim->flakes[i].kind == SNOW_FLAKE_INACTIVE) return i;
    }
    /* Next use any inactive slot in the ambient pool. */
    for (int i = 0; i < SNOW_AMBIENT_CAP; i++) {
        if (sim->flakes[i].kind == SNOW_FLAKE_INACTIVE) return i;
    }
    /* Pool saturated: recycle the oldest shed flake in the dedicated pool. */
    int best = -1;
    uint8_t best_age = 0;
    for (int i = SNOW_AMBIENT_CAP; i < SNOW_MAX_FLAKES; i++) {
        if (sim->flakes[i].kind == SNOW_FLAKE_SHED &&
            (best < 0 || sim->flakes[i].age >= best_age)) {
            best = i;
            best_age = sim->flakes[i].age;
        }
    }
    return best;
}

/* Convert all snow in h[sx0..sx1) at shelf_y into tumbling avalanche clumps,
 * distributed proportionally across the entire span so wide windows shed evenly. */
static void shed_span(snow_sim *sim, uint8_t *h, int sx0, int sx1, int shelf_y, int shake_boost) {
    if (sx0 < 0) sx0 = 0;
    if (sx1 > SNOW_GRID_W) sx1 = SNOW_GRID_W;
    if (sx0 >= sx1) return;

    uint32_t total_q = 0;
    for (int x = sx0; x < sx1; x++) total_q += h[x];
    if (total_q == 0) return;

    sim->shed_events++;

    /* Decide clump count proportional to snow volume, capped for pool sharing. */
    uint32_t want = (total_q + 5u) / 6u;
    if (want < 6u) want = total_q < 6u ? total_q : 6u;
    if (want > 140u) want = 140u;

    uint32_t mass_per = (total_q + want / 2u) / want;
    if (mass_per < 6u) mass_per = 6u;
    if (mass_per > 48u) mass_per = 48u;

    uint32_t acc = total_q / 2u;
    uint32_t spawned = 0;
    for (int x = sx0; x < sx1; x++) {
        uint8_t hx = h[x];
        h[x] = 0;
        if (hx == 0) continue;
        acc += (uint32_t)hx * want;
        while (acc >= total_q && spawned < want) {
            acc -= total_q;
            int slot = alloc_shed_slot(sim);
            if (slot < 0) {
                spawned = want;
                break;
            }
            snow_flake *f = &sim->flakes[slot];
            int h_cells = (int)(hx >> SNOW_H_SHIFT);
            int y_off = h_cells > 0 ? rng_range(sim, 0, h_cells) : 0;
            int32_t gy = shelf_y - y_off;
            if (gy < 0) gy = 0;

            int32_t vx_spread = shake_boost ? 240 : 120;
            f->x = x * SNOW_FP_ONE + rng_range(sim, -96, 96);
            f->y = gy * SNOW_FP_ONE + rng_range(sim, 0, 192);
            f->vx = (int16_t)(sim->wind_fp / 2 + rng_range(sim, -vx_spread, vx_spread));
            f->vy = (int16_t)rng_range(sim, shake_boost ? 160 : 85, shake_boost ? 340 : 240);
            f->origin_y = (int16_t)shelf_y;
            f->kind = SNOW_FLAKE_SHED;
            f->layer = (uint8_t)(hx >= 16u ? 2u : 1u);
            f->phase = (uint8_t)rng_next(sim);
            f->phase_step = (uint8_t)rng_range(sim, 3, 6);
            f->mass_q = (uint8_t)mass_per;
            f->age = 0;
            f->sprite = SNOW_SPRITE_NONE;
            spawned++;
        }
    }
}

static void refresh_shelf_max(snow_shelf *s) {
    uint8_t m = 0;
    for (int x = s->x0; x < s->x1; x++) {
        if (s->h[x] > m) m = s->h[x];
    }
    s->max_h_q = m;
}

static void deposit_mass(snow_sim *sim, snow_shelf *s, int gx, uint8_t mass_q) {
    uint8_t base_max = snow_sim_max_height_q(sim->cfg.accumulation, s->kind);
    if (base_max == 0 || gx < s->x0 || gx >= s->x1) return;

    /* Spread mass softly across a 5-column rounded puff [gx-2..gx+2] to form
     * natural pillowy snow mounds instead of 1-pixel spikes. */
    static const int offsets[5] = { 0, -1, 1, -2, 2 };
    int rem = (int)mass_q;

    int w0 = (rem * 3 + 4) / 9;
    int w1 = (rem * 2 + 4) / 9;
    int w2 = (rem - w0 - w1 * 2) / 2;
    int plan[5] = { w0, w1, w1, w2, rem - w0 - w1 * 2 - w2 };
    int leftover = 0;

    for (int k = 0; k < 5; k++) {
        int tx = gx + offsets[k];
        int add = plan[k];
        if (add <= 0) continue;
        if (tx < s->x0 || tx >= s->x1) {
            leftover += add;
            continue;
        }
        uint8_t cap = col_cap_q(s, tx, base_max);
        int space = (int)cap - (int)s->h[tx];
        if (space <= 0) {
            leftover += add;
        } else if (add <= space) {
            s->h[tx] = (uint8_t)(s->h[tx] + add);
        } else {
            s->h[tx] = cap;
            leftover += add - space;
        }
    }

    /* Roll any remaining mass to lower nearby columns within +-2 cells. */
    for (int k = 0; k < 5 && leftover > 0; k++) {
        int tx = gx + offsets[k];
        if (tx < s->x0 || tx >= s->x1) continue;
        uint8_t cap = col_cap_q(s, tx, base_max);
        int space = (int)cap - (int)s->h[tx];
        if (space <= 0) continue;
        int put = leftover < space ? leftover : space;
        s->h[tx] = (uint8_t)(s->h[tx] + put);
        leftover -= put;
    }

    /* Update tracked peak height. */
    for (int k = 0; k < 5; k++) {
        int tx = gx + offsets[k];
        if (tx >= s->x0 && tx < s->x1 && s->h[tx] > s->max_h_q) {
            s->max_h_q = s->h[tx];
        }
    }
    s->dirty = 1;
    sim->drift_epoch++;
}

/* Natural angle-of-repose relaxation so steep snow columns slump smoothly. */
static void relax_shelf(snow_sim *sim, snow_shelf *s) {
    if (!s->active || s->max_h_q == 0 || s->x1 - s->x0 < 2) return;
    uint8_t base_max = snow_sim_max_height_q(sim->cfg.accumulation, s->kind);
    if (base_max == 0) return;

    int rev = (int)(sim->tick & 1u);
    int start = rev ? (s->x1 - 2) : s->x0;
    int end = rev ? (s->x0 - 1) : (s->x1 - 1);
    int step = rev ? -1 : 1;

    uint8_t new_max = 0;
    int changed = 0;
    for (int x = start; x != end; x += step) {
        int a = s->h[x];
        int b = s->h[x + 1];
        if (a > b + SNOW_MAX_SLOPE_Q) {
            int d = (a - b - SNOW_MAX_SLOPE_Q + 1) >> 1;
            int cap_b = col_cap_q(s, x + 1, base_max);
            if (b + d > cap_b) d = cap_b - b;
            if (d > 0) {
                s->h[x] = (uint8_t)(a - d);
                s->h[x + 1] = (uint8_t)(b + d);
                changed = 1;
            }
        } else if (b > a + SNOW_MAX_SLOPE_Q) {
            int d = (b - a - SNOW_MAX_SLOPE_Q + 1) >> 1;
            int cap_a = col_cap_q(s, x, base_max);
            if (a + d > cap_a) d = cap_a - a;
            if (d > 0) {
                s->h[x + 1] = (uint8_t)(b - d);
                s->h[x] = (uint8_t)(a + d);
                changed = 1;
            }
        }
    }

    /* Enforce edge caps and recompute max_h_q. */
    for (int x = s->x0; x < s->x1; x++) {
        uint8_t cap = col_cap_q(s, x, base_max);
        if (s->h[x] > cap) {
            s->h[x] = cap;
            changed = 1;
        }
        if (s->h[x] > new_max) new_max = s->h[x];
    }
    s->max_h_q = new_max;
    if (changed) {
        s->dirty = 1;
        sim->drift_epoch++;
    }
}

/* Slow, organic drift settling / melting on static shelves (no abrupt resets). */
static void melt_shelf(snow_sim *sim, snow_shelf *s) {
    if (!s->active || s->max_h_q == 0) return;
    uint32_t phase = (sim->tick / SNOW_MELT_INTERVAL_TICKS) % SNOW_MELT_COL_STRIDE;
    int changed = 0;
    for (int x = s->x0; x < s->x1; x++) {
        if (((uint32_t)x + phase) % SNOW_MELT_COL_STRIDE != 0u) continue;
        if (s->h[x] > 0u) {
            s->h[x]--;
            changed = 1;
        }
    }
    if (changed) {
        refresh_shelf_max(s);
        s->dirty = 1;
        sim->drift_epoch++;
    }
}

static int16_t compute_wind_fp(uint8_t wind_mode, uint32_t tick) {
    uint8_t a1 = (uint8_t)((tick * 2u) & 255u);
    uint8_t a2 = (uint8_t)((tick * 5u + 47u) & 255u);
    int32_t s1 = sin256(a1);
    int32_t s2 = sin256(a2);
    switch (wind_mode) {
        case SNOW_WIND_CALM:
            return (int16_t)(s1 / 16);                         /* ~+-0.06 cells/tick */
        case SNOW_WIND_GUSTS:
            return (int16_t)(130 + s1 + s2 / 3);               /* ~-0.8 .. +1.8 cells/tick */
        default: /* SNOW_WIND_BREEZE */
            return (int16_t)(75 + s1 / 4 + s2 / 10);           /* ~-0.05 .. +0.65 cells/tick */
    }
}

void snow_sim_init(snow_sim *sim, const snow_cfg *cfg, uint32_t seed) {
    memset(sim, 0, sizeof *sim);
    sim->rng = seed ? seed : 0x534E4F57u;
    sim->drift_epoch = 1u;
    sim->imu_wind_fp = 0;
    sim->imu_pitch_fp = SNOW_FP_ONE;
    if (cfg) {
        sim->cfg = *cfg;
    } else {
        sim->cfg.enabled = 1;
        sim->cfg.density = SNOW_DENSITY_NORMAL;
        sim->cfg.wind = SNOW_WIND_BREEZE;
        sim->cfg.accumulation = SNOW_ACCUM_HIGH;
        sim->cfg.theme = SNOW_THEME_SNOW;
        sim->cfg.head_tracking = 0;
        sim->cfg.hide_in_flight = 0;
    }

    int target = ambient_target(sim->cfg.density);
    for (int i = 0; i < target; i++) {
        spawn_ambient(sim, &sim->flakes[i], 1);
    }
    sim->wind_fp = compute_wind_fp(sim->cfg.wind, 0);
}

void snow_sim_set_imu(snow_sim *sim, int16_t wind_fp, int16_t pitch_scale_fp) {
    if (!sim) return;
    if (wind_fp > 3600) wind_fp = 3600;
    else if (wind_fp < -3600) wind_fp = -3600;
    if (pitch_scale_fp < 128 || pitch_scale_fp > 448) pitch_scale_fp = SNOW_FP_ONE;
    sim->imu_wind_fp = wind_fp;
    sim->imu_pitch_fp = pitch_scale_fp;
}

void snow_sim_set_config(snow_sim *sim, const snow_cfg *cfg) {
    if (!sim || !cfg) return;
    uint8_t old_acc = sim->cfg.accumulation;
    uint8_t old_theme = sim->cfg.theme;
    sim->cfg = *cfg;

    if (!cfg->head_tracking) {
        sim->imu_wind_fp = 0;
        sim->imu_pitch_fp = SNOW_FP_ONE;
    }

    if (cfg->theme != old_theme) {
        /* Clear transient sparks on theme switch and update all active flakes live. */
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            snow_flake *f = &sim->flakes[i];
            if (f->kind == SNOW_FLAKE_SPARK) {
                f->kind = SNOW_FLAKE_INACTIVE;
            } else if (f->kind == SNOW_FLAKE_AMBIENT) {
                configure_ambient_for_theme(sim, f, rng_next(sim));
            } else if (f->kind == SNOW_FLAKE_SHED) {
                f->sprite = SNOW_SPRITE_NONE;
            }
        }
        /* Non-accumulating themes (Rain / Confetti) clear white snowdrifts cleanly. */
        if (!snow_theme_accumulates(cfg->theme)) {
            int had_drift = 0;
            for (int i = 0; i < SNOW_MAX_SHELVES; i++) {
                snow_shelf *s = &sim->shelves[i];
                if (!s->active || s->max_h_q == 0) continue;
                memset(&s->h[s->x0], 0, (size_t)(s->x1 - s->x0));
                s->max_h_q = 0;
                s->dirty = 1;
                had_drift = 1;
            }
            if (had_drift) sim->drift_epoch++;
        }
    }

    if (cfg->accumulation == SNOW_ACCUM_OFF && old_acc != SNOW_ACCUM_OFF) {
        snow_sim_shake(sim);
    } else if (cfg->accumulation < old_acc) {
        /* Trim any columns exceeding the new lower cap by shedding excess gently. */
        for (int i = 0; i < SNOW_MAX_SHELVES; i++) {
            snow_shelf *s = &sim->shelves[i];
            if (!s->active || s->max_h_q == 0) continue;
            uint8_t base_max = snow_sim_max_height_q(cfg->accumulation, s->kind);
            uint8_t excess[SNOW_GRID_W];
            int any = 0;
            memset(excess, 0, sizeof excess);
            for (int x = s->x0; x < s->x1; x++) {
                uint8_t cap = col_cap_q(s, x, base_max);
                if (s->h[x] > cap) {
                    excess[x] = (uint8_t)(s->h[x] - cap);
                    s->h[x] = cap;
                    any = 1;
                }
            }
            if (any) {
                shed_span(sim, excess, s->x0, s->x1, s->y, 0);
                refresh_shelf_max(s);
                s->dirty = 1;
                sim->drift_epoch++;
            }
        }
    }

    int target = ambient_target(sim->cfg.density);
    for (int i = 0; i < target; i++) {
        if (sim->flakes[i].kind == SNOW_FLAKE_INACTIVE) {
            spawn_ambient(sim, &sim->flakes[i], 1);
        }
    }
}

void snow_sim_set_shelves(snow_sim *sim, const snow_shelf_rect *rects, int count) {
    if (!sim) return;
    if (count < 0) count = 0;
    if (count > SNOW_MAX_SHELVES) count = SNOW_MAX_SHELVES;

    /* Sanitize incoming rects. */
    snow_shelf_rect clean[SNOW_MAX_SHELVES];
    int nclean = 0;
    for (int i = 0; i < count; i++) {
        int x0 = rects[i].x0;
        int x1 = rects[i].x1;
        int y = rects[i].y;
        if (x0 < 0) x0 = 0;
        if (x1 > SNOW_GRID_W) x1 = SNOW_GRID_W;
        if (x1 - x0 < 2 || y < 2 || y >= SNOW_GRID_H) continue;
        clean[nclean].x0 = (int16_t)x0;
        clean[nclean].x1 = (int16_t)x1;
        clean[nclean].y = (int16_t)y;
        clean[nclean].kind = rects[i].kind == SNOW_SHELF_TEXT ? SNOW_SHELF_TEXT : SNOW_SHELF_WINDOW;
        clean[nclean].pad = 0;
        nclean++;
    }

    int old_matched[SNOW_MAX_SHELVES];
    int new_matched[SNOW_MAX_SHELVES];
    for (int i = 0; i < SNOW_MAX_SHELVES; i++) {
        old_matched[i] = -1;
        new_matched[i] = -1;
    }

    /* Pass 1: Match stationary / slightly resized shelves (|dy| <= SNOW_MATCH_DY_MAX).
     * Requires similar width so a scrolled menu row never swallows a different-width item. */
    for (int o = 0; o < SNOW_MAX_SHELVES; o++) {
        const snow_shelf *os = &sim->shelves[o];
        if (!os->active) continue;
        int ow = (int)(os->x1 - os->x0);
        int best_j = -1;
        int best_ov = 0;
        for (int j = 0; j < nclean; j++) {
            if (new_matched[j] >= 0) continue;
            if (clean[j].kind != os->kind) continue;
            int dy = clean[j].y - os->y;
            if (dy < -SNOW_MATCH_DY_MAX || dy > SNOW_MATCH_DY_MAX) continue;
            int dx0 = clean[j].x0 - os->x0;
            int dx1 = clean[j].x1 - os->x1;
            if (dx0 < -SNOW_MATCH_DX_MAX || dx0 > SNOW_MATCH_DX_MAX ||
                dx1 < -SNOW_MATCH_DX_MAX || dx1 > SNOW_MATCH_DX_MAX) {
                continue;
            }
            int nw = (int)(clean[j].x1 - clean[j].x0);
            int dw = nw - ow;
            if (dw < 0) dw = -dw;
            int ov0 = os->x0 > clean[j].x0 ? os->x0 : clean[j].x0;
            int ov1 = os->x1 < clean[j].x1 ? os->x1 : clean[j].x1;
            int ov = ov1 - ov0;
            int max_w = ow > nw ? ow : nw;
            if (dw > 24 && ov * 5 < max_w * 3) continue;
            if (ov > best_ov) {
                best_ov = ov;
                best_j = j;
            }
        }
        if (best_j >= 0) {
            old_matched[o] = best_j;
            new_matched[best_j] = o;
        }
    }

    /* Pass 2: Match scrolled/shifted menu item shelves (SNOW_SHELF_TEXT) across Y so
     * snowdrifts stay attached and slide smoothly with menu rows instead of resetting. */
    for (int o = 0; o < SNOW_MAX_SHELVES; o++) {
        const snow_shelf *os = &sim->shelves[o];
        if (!os->active || old_matched[o] >= 0 || os->kind != SNOW_SHELF_TEXT) continue;
        int ow = (int)(os->x1 - os->x0);
        int best_j = -1;
        int best_cost = 0x7FFFFFFF;
        for (int j = 0; j < nclean; j++) {
            if (new_matched[j] >= 0 || clean[j].kind != SNOW_SHELF_TEXT) continue;
            int dy = clean[j].y - os->y;
            int ady = dy < 0 ? -dy : dy;
            if (ady > SNOW_SCROLL_DY_MAX) continue;
            int dx0 = clean[j].x0 - os->x0;
            int dx1 = clean[j].x1 - os->x1;
            int adx0 = dx0 < 0 ? -dx0 : dx0;
            int adx1 = dx1 < 0 ? -dx1 : dx1;
            if (adx0 > SNOW_SCROLL_DX_MAX || adx1 > SNOW_SCROLL_DX_MAX) continue;
            int nw = (int)(clean[j].x1 - clean[j].x0);
            int dw = nw - ow;
            int adw = dw < 0 ? -dw : dw;
            int ov0 = os->x0 > clean[j].x0 ? os->x0 : clean[j].x0;
            int ov1 = os->x1 < clean[j].x1 ? os->x1 : clean[j].x1;
            int ov = ov1 - ov0;
            int max_w = ow > nw ? ow : nw;
            if (ov <= 0) continue;
            if (adw > SNOW_SCROLL_DW_MAX && ov * 100 < max_w * 65) continue;
            int cost = ady * 4 + adx0 + adx1 + adw * 2;
            if (cost < best_cost) {
                best_cost = cost;
                best_j = j;
            }
        }
        if (best_j >= 0) {
            old_matched[o] = best_j;
            new_matched[best_j] = o;
        }
    }

    int scroll_n = 0;
    int32_t scroll_sum_dy = 0;
    int32_t scroll_max_ady = 0;

    /* Re-entrant, zero-heap in-place update:
     * Step 1: Shed every unmatched old shelf and deactivate it; shift matched drifts. */
    for (int o = 0; o < SNOW_MAX_SHELVES; o++) {
        snow_shelf *os = &sim->shelves[o];
        if (!os->active) continue;
        if (old_matched[o] < 0) {
            shed_span(sim, os->h, os->x0, os->x1, os->y, 0);
            os->active = 0;
            os->max_h_q = 0;
        } else {
            /* Matched: track vertical scroll shift and preserve/shift snowdrift profile. */
            const snow_shelf_rect *nr = &clean[old_matched[o]];
            int dy = (int)nr->y - (int)os->y;
            int ady = dy < 0 ? -dy : dy;
            if (os->kind == SNOW_SHELF_TEXT && ady >= 4) {
                scroll_n++;
                scroll_sum_dy += dy;
                if (ady > scroll_max_ady) scroll_max_ady = ady;
            }

            int dx0 = (int)nr->x0 - (int)os->x0;
            int dx1 = (int)nr->x1 - (int)os->x1;
            int diff_dx = dx0 - dx1;
            if (diff_dx < 0) diff_dx = -diff_dx;

            if (dx0 != 0 && ((dx0 > 0 && dx1 > 0) || (dx0 < 0 && dx1 < 0)) && diff_dx <= 4) {
                /* Shelf translated horizontally together with its menu item: shift h[] intact. */
                uint8_t shifted[SNOW_GRID_W];
                memset(shifted, 0, sizeof shifted);
                for (int x = os->x0; x < os->x1; x++) {
                    int nx = x + dx0;
                    if (nx >= nr->x0 && nx < nr->x1) shifted[nx] = os->h[x];
                }
                memset(&os->h[os->x0], 0, (size_t)(os->x1 - os->x0));
                memcpy(&os->h[nr->x0], &shifted[nr->x0], (size_t)(nr->x1 - nr->x0));
            } else {
                if (nr->x0 > os->x0) {
                    shed_span(sim, os->h, os->x0, nr->x0, os->y, 0);
                }
                if (nr->x1 < os->x1) {
                    shed_span(sim, os->h, nr->x1, os->x1, os->y, 0);
                }
                /* Zero any newly expanded columns. */
                if (nr->x0 < os->x0) {
                    memset(&os->h[nr->x0], 0, (size_t)(os->x0 - nr->x0));
                }
                if (nr->x1 > os->x1) {
                    memset(&os->h[os->x1], 0, (size_t)(nr->x1 - os->x1));
                }
            }
            os->x0 = nr->x0;
            os->x1 = nr->x1;
            os->y = nr->y;
            os->dirty = 1;
            refresh_shelf_max(os);
        }
    }

    /* Step 2: Insert newly appeared shelves into free slots. */
    for (int j = 0; j < nclean; j++) {
        if (new_matched[j] >= 0) continue;
        for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
            if (!sim->shelves[s].active) {
                snow_shelf *dst = &sim->shelves[s];
                dst->x0 = clean[j].x0;
                dst->x1 = clean[j].x1;
                dst->y = clean[j].y;
                dst->kind = clean[j].kind;
                dst->active = 1;
                dst->max_h_q = 0;
                memset(&dst->h[dst->x0], 0, (size_t)(dst->x1 - dst->x0));
                break;
            }
        }
    }

    int active_n = 0;
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        if (sim->shelves[s].active) active_n++;
    }
    sim->shelf_count = (int16_t)active_n;
    sim->drift_epoch++;

    /* Rapid up/down menu scroll shake detector (with cooldown so a single slow
     * navigation click keeps snowdrifts smoothly attached). */
    if (scroll_n > 0 && scroll_max_ady >= 6 && scroll_sum_dy != 0) {
        int8_t dir = scroll_sum_dy > 0 ? 1 : -1;
        uint32_t dt = sim->tick >= sim->scroll_last_tick ? (sim->tick - sim->scroll_last_tick) : 999u;
        int32_t add_e = scroll_max_ady;
        if (add_e < 10) add_e = 10;
        if (add_e > 65) add_e = 65;

        if (sim->scroll_last_dir != 0 && sim->scroll_last_dir != dir &&
            dt <= SNOW_SCROLL_REVERSAL_TICKS) {
            if (sim->scroll_reversals < 255u) sim->scroll_reversals++;
            add_e += 40;
        } else if (dt > SNOW_SCROLL_REVERSAL_TICKS) {
            sim->scroll_reversals = 0;
        }

        sim->scroll_energy += add_e;
        sim->scroll_last_dir = dir;
        sim->scroll_last_tick = sim->tick;

        if (sim->tick >= sim->scroll_cooldown_until &&
            (sim->scroll_reversals >= 2u || sim->scroll_energy >= SNOW_SCROLL_SHAKE_ENERGY)) {
            snow_sim_shake(sim);
            sim->scroll_cooldown_until = sim->tick + SNOW_SCROLL_COOLDOWN_TICKS;
            sim->scroll_energy = 0;
            sim->scroll_reversals = 0;
        }
    }
}

void snow_sim_shake(snow_sim *sim) {
    if (!sim) return;
    if (sim->cfg.theme == SNOW_THEME_CONFETTI) {
        /* Celebratory scatter burst on head shake or rapid menu scroll! */
        sim->shed_events++;
        for (int i = 0; i < SNOW_AMBIENT_CAP; i++) {
            snow_flake *f = &sim->flakes[i];
            if (f->kind != SNOW_FLAKE_AMBIENT) continue;
            f->vx = (int16_t)rng_range(sim, -680, 680);
            f->phase_step = (uint8_t)rng_range(sim, 8, 14);
        }
        for (int b = 0; b < 36; b++) {
            int32_t gx = rng_range(sim, 80, SNOW_GRID_W - 80);
            int32_t gy = rng_range(sim, 120, SNOW_GRID_H - 80);
            int16_t vx = (int16_t)rng_range(sim, -560, 560);
            int16_t vy = (int16_t)-rng_range(sim, 220, 480);
            uint8_t col = (uint8_t)(1u + (rng_next(sim) % SNOW_CONFETTI_COLORS));
            spawn_spark(sim, gx, gy, vx, vy, 2u, col, (uint8_t)rng_range(sim, 18, 28));
        }
        return;
    }
    if (sim->cfg.theme == SNOW_THEME_RAIN) {
        /* Splash burst along active ledges when shaking in Rain mode. */
        for (int i = 0; i < SNOW_MAX_SHELVES; i++) {
            const snow_shelf *s = &sim->shelves[i];
            if (!s->active) continue;
            for (int k = 0; k < 6; k++) {
                int32_t gx = rng_range(sim, s->x0, s->x1 - 1);
                spawn_spark(sim, gx, s->y - 1, (int16_t)rng_range(sim, -360, 360),
                            (int16_t)-rng_range(sim, 240, 420), 2u, 0,
                            (uint8_t)rng_range(sim, 8, 12));
            }
        }
        return;
    }

    int any = 0;
    for (int i = 0; i < SNOW_MAX_SHELVES; i++) {
        snow_shelf *s = &sim->shelves[i];
        if (!s->active || s->max_h_q == 0) continue;
        shed_span(sim, s->h, s->x0, s->x1, s->y, 1);
        s->max_h_q = 0;
        s->dirty = 1;
        any = 1;
    }
    if (any) sim->drift_epoch++;
}

void snow_sim_step(snow_sim *sim) {
    if (!sim || !sim->cfg.enabled) return;

    sim->tick++;
    if (sim->scroll_energy > 0) {
        sim->scroll_energy -= 3;
        if (sim->scroll_energy < 0) sim->scroll_energy = 0;
    }
    if (sim->scroll_reversals > 0 && (sim->tick - sim->scroll_last_tick) > SNOW_SCROLL_REVERSAL_TICKS) {
        sim->scroll_reversals = 0;
        sim->scroll_last_dir = 0;
    }
    sim->wind_fp = compute_wind_fp(sim->cfg.wind, sim->tick);

    int32_t eff_wind = (int32_t)sim->wind_fp + (int32_t)sim->imu_wind_fp;
    int32_t pitch_fp = (sim->imu_pitch_fp >= 128 && sim->imu_pitch_fp <= 448)
        ? (int32_t)sim->imu_pitch_fp : SNOW_FP_ONE;

    uint8_t theme = sim->cfg.theme;
    int accum_theme = snow_theme_accumulates(theme);
    int target = ambient_target(sim->cfg.density);
    int can_collide = sim->shelf_count > 0 &&
                      (!accum_theme || sim->cfg.accumulation != SNOW_ACCUM_OFF);

    /* Compact active-shelf index table with Y bounds so flakes skip empty slots
     * and out-of-band heights in O(1) instead of scanning all 64 shelf slots. */
    int active_idx[SNOW_MAX_SHELVES];
    int active_min_y[SNOW_MAX_SHELVES];
    int n_active = 0;
    int global_min_y = SNOW_GRID_H;
    int global_max_y = -1;
    if (can_collide) {
        for (int s_idx = 0; s_idx < SNOW_MAX_SHELVES; s_idx++) {
            const snow_shelf *s = &sim->shelves[s_idx];
            if (!s->active) continue;
            int min_y = (int)s->y - (int)(s->max_h_q >> SNOW_H_SHIFT) - 2;
            if (min_y < 0) min_y = 0;
            active_idx[n_active] = s_idx;
            active_min_y[n_active] = min_y;
            n_active++;
            if (min_y < global_min_y) global_min_y = min_y;
            if ((int)s->y + 1 > global_max_y) global_max_y = (int)s->y + 1;
        }
    }

    const int32_t max_x = SNOW_GRID_W * SNOW_FP_ONE;

    for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
        snow_flake *f = &sim->flakes[i];
        if (f->kind == SNOW_FLAKE_INACTIVE) {
            if (i < target) spawn_ambient(sim, f, 0);
            continue;
        }

        if (f->age < 255u) f->age++;
        f->phase = (uint8_t)(f->phase + f->phase_step);

        int32_t old_gy = f->y >= 0 ? (f->y >> SNOW_FP_SHIFT) : -(((-f->y) + SNOW_FP_ONE - 1) >> SNOW_FP_SHIFT);
        int32_t sway = sin256(f->phase);

        if (f->kind == SNOW_FLAKE_SPARK) {
            if (f->age >= f->mass_q) {
                f->kind = SNOW_FLAKE_INACTIVE;
                continue;
            }
            int32_t grav = (theme == SNOW_THEME_RAIN) ? 64 : (theme == SNOW_THEME_CONFETTI ? 26 : 44);
            int32_t vy = (int32_t)f->vy + grav;
            if (vy > 6 * SNOW_FP_ONE) vy = 6 * SNOW_FP_ONE;
            f->vy = (int16_t)vy;
            f->vx = (int16_t)(((int32_t)f->vx * 240) / 256);
            f->x += f->vx;
            f->y += vy;
            if (f->x < 0 || f->x >= max_x || f->y >= (SNOW_GRID_H * SNOW_FP_ONE)) {
                f->kind = SNOW_FLAKE_INACTIVE;
            }
            continue;
        }

        if (f->kind == SNOW_FLAKE_AMBIENT) {
            int32_t layer_mul = (int32_t)f->layer + 2; /* 2, 3, 4 */
            int32_t dx;
            if (theme == SNOW_THEME_RAIN) {
                /* Crisp wind-slanted rain streaks with zero flutter. */
                dx = (eff_wind * layer_mul) / 2;
            } else if (theme == SNOW_THEME_CONFETTI) {
                /* Wide tumbling flutter + gentle burst velocity decay. */
                int32_t target_dx = (eff_wind * layer_mul) / 3 + (sway * (int32_t)(f->layer + 2)) / 3;
                dx = (int32_t)f->vx + (target_dx - (int32_t)f->vx) / 4;
            } else {
                /* Parallax wind (+ head-tracking sway) + sinusoidal flutter scaled by depth layer. */
                dx = (eff_wind * layer_mul) / 3 + (sway * (int32_t)(f->layer + 1)) / 5;
            }
            int32_t dy = (pitch_fp == SNOW_FP_ONE)
                ? (int32_t)f->vy
                : (((int32_t)f->vy * pitch_fp) >> SNOW_FP_SHIFT);
            if (dy < 64) dy = 64;
            f->vx = (int16_t)dx;
            f->x += dx;
            f->y += dy;

            /* Wrap horizontally smoothly so wind never leaves an empty edge. */
            while (f->x < 0) f->x += max_x;
            while (f->x >= max_x) f->x -= max_x;
        } else {
            /* SNOW_FLAKE_SHED: tumbling clump under gravity + air drag (30 fps tuned). */
            int32_t vy = (int32_t)f->vy + 52; /* ~0.20 cells/tick^2 gravity */
            if (vy > 6 * SNOW_FP_ONE) vy = 6 * SNOW_FP_ONE;
            f->vy = (int16_t)vy;

            /* Gentle drag pulling vx toward wind (+ head sway) + slight flutter. */
            int32_t vx = (int32_t)f->vx;
            int32_t target_vx = eff_wind + sway / 4;
            vx += (target_vx - vx) / 8;
            f->vx = (int16_t)vx;
            f->x += vx;
            f->y += vy;

            if (f->x < 0 || f->x >= max_x) {
                f->kind = SNOW_FLAKE_INACTIVE;
                continue;
            }
        }

        int32_t new_gx = f->x >= 0 ? (f->x >> SNOW_FP_SHIFT) : -(((-f->x) + SNOW_FP_ONE - 1) >> SNOW_FP_SHIFT);
        int32_t new_gy = f->y >= 0 ? (f->y >> SNOW_FP_SHIFT) : -(((-f->y) + SNOW_FP_ONE - 1) >> SNOW_FP_SHIFT);

        /* Off the bottom of the screen? */
        if (new_gy >= SNOW_GRID_H) {
            if (f->kind == SNOW_FLAKE_AMBIENT && i < target) {
                spawn_ambient(sim, f, 0);
            } else {
                f->kind = SNOW_FLAKE_INACTIVE;
            }
            continue;
        }

        /* Check landing on shelves when moving downward inside active shelf Y band. */
        if (n_active > 0 && new_gy > old_gy &&
            new_gy >= global_min_y && old_gy <= global_max_y &&
            new_gx >= 0 && new_gx < SNOW_GRID_W) {
            int landed = 0;
            for (int a = 0; a < n_active; a++) {
                if (new_gy < active_min_y[a]) continue;
                snow_shelf *s = &sim->shelves[active_idx[a]];
                if (old_gy > (int)s->y + 1) continue;
                if (new_gx < s->x0 || new_gx >= s->x1) continue;

                /* Shed clumps only re-land on strictly lower shelves. */
                if (f->kind == SNOW_FLAKE_SHED && s->y <= f->origin_y + 3) continue;

                int surf_y = (int)s->y - (int)(s->h[new_gx] >> SNOW_H_SHIFT);
                if (surf_y < 1) surf_y = 1;
                if (old_gy <= surf_y + 1 && new_gy >= surf_y) {
                    /* Multi-layer depth pass-through so upper shelves catch flakes/drops
                     * while letting plenty reach lower text rows and cards. */
                    if (f->kind == SNOW_FLAKE_AMBIENT) {
                        uint32_t roll = rng_next(sim) & 15u;
                        if (s->kind == SNOW_SHELF_TEXT) {
                            if (roll >= 8u) continue;
                        } else {
                            if (f->layer == 0 && roll >= 4u) continue;
                            if (f->layer > 0 && roll >= 10u) continue;
                        }
                    }

                    if (!accum_theme) {
                        /* Rain splashes / Confetti micro-bounce on ledge hit (no white drift). */
                        spawn_landing_fx(sim, f, new_gx, surf_y);
                        landed = 1;
                        break;
                    }

                    uint8_t base_max = snow_sim_max_height_q(sim->cfg.accumulation, s->kind);
                    uint8_t cap = col_cap_q(s, new_gx, base_max);
                    if (s->h[new_gx] < cap ||
                        (new_gx > s->x0 && s->h[new_gx - 1] < col_cap_q(s, new_gx - 1, base_max)) ||
                        (new_gx + 1 < s->x1 && s->h[new_gx + 1] < col_cap_q(s, new_gx + 1, base_max))) {
                        deposit_mass(sim, s, new_gx, f->mass_q);
                        if (f->kind == SNOW_FLAKE_AMBIENT) {
                            spawn_landing_fx(sim, f, new_gx, surf_y);
                        }
                        landed = 1;
                        break;
                    }
                    /* Column already at max height: flake slides off and keeps falling. */
                }
            }
            if (landed) {
                if (f->kind == SNOW_FLAKE_AMBIENT && i < target) {
                    spawn_ambient(sim, f, 0);
                } else {
                    f->kind = SNOW_FLAKE_INACTIVE;
                }
            }
        }
    }

    /* Natural slow drift settling / melting + angle-of-repose relaxation. */
    if (accum_theme && n_active > 0) {
        int do_melt = (sim->tick % SNOW_MELT_INTERVAL_TICKS) == 0u;
        for (int a = 0; a < n_active; a++) {
            snow_shelf *s = &sim->shelves[active_idx[a]];
            if (do_melt) melt_shelf(sim, s);
            relax_shelf(sim, s);
        }
    }
}

void snow_sim_stats(const snow_sim *sim, snow_stats *out) {
    memset(out, 0, sizeof *out);
    if (!sim) return;
    for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
        if (sim->flakes[i].kind == SNOW_FLAKE_AMBIENT) out->active_ambient++;
        else if (sim->flakes[i].kind == SNOW_FLAKE_SHED) out->active_shed++;
        else if (sim->flakes[i].kind == SNOW_FLAKE_SPARK) out->active_sparks++;
    }
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        const snow_shelf *sh = &sim->shelves[s];
        if (!sh->active) continue;
        out->active_shelves++;
        for (int x = sh->x0; x < sh->x1; x++) {
            out->total_drift_q += sh->h[x];
            if (sh->h[x] > out->max_drift_q) out->max_drift_q = sh->h[x];
        }
    }
    out->shed_events = sim->shed_events;
}
