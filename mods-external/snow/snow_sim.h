/*
 * snow_sim.h — fixed-point (Q8.8) falling snow, smooth drift accumulation,
 * and window-close avalanche shedding for DJI Goggles 3.
 *
 * Pure integer C11: zero floating-point, zero dynamic allocation, zero I/O.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef SNOW_SIM_H
#define SNOW_SIM_H

#include <stddef.h>
#include <stdint.h>

#define SNOW_GRID_W       960
#define SNOW_GRID_H       540
#define SNOW_GRID_SCALE   2

#define SNOW_FP_SHIFT     8
#define SNOW_FP_ONE       (1 << SNOW_FP_SHIFT)

#define SNOW_MAX_FLAKES   640
#define SNOW_MAX_SHELVES  64

/* Drift height is stored in quarter-grid-cells (4 units = 1 grid cell = 2 screen px). */
#define SNOW_H_SHIFT      2
#define SNOW_H_UNIT       (1 << SNOW_H_SHIFT)

enum snow_density {
    SNOW_DENSITY_LIGHT = 0,
    SNOW_DENSITY_NORMAL = 1,
    SNOW_DENSITY_BLIZZARD = 2,
};

enum snow_wind {
    SNOW_WIND_CALM = 0,
    SNOW_WIND_BREEZE = 1,
    SNOW_WIND_GUSTS = 2,
};

enum snow_accum {
    SNOW_ACCUM_OFF = 0,
    SNOW_ACCUM_LOW = 1,
    SNOW_ACCUM_HIGH = 2,
};

enum snow_theme {
    SNOW_THEME_SNOW = 0,
    SNOW_THEME_XMAS = 1,
    SNOW_THEME_RAIN = 2,
    SNOW_THEME_CONFETTI = 3,
};

enum snow_shelf_kind {
    SNOW_SHELF_WINDOW = 0,
    SNOW_SHELF_TEXT = 1,
};

enum snow_flake_kind {
    SNOW_FLAKE_INACTIVE = 0,
    SNOW_FLAKE_AMBIENT = 1,
    SNOW_FLAKE_SHED = 2,
    SNOW_FLAKE_SPARK = 3, /* landing snow-dust, rain splash, or micro-bounce */
};

typedef struct snow_cfg {
    uint8_t enabled;
    uint8_t density;        /* enum snow_density */
    uint8_t wind;           /* enum snow_wind */
    uint8_t accumulation;   /* enum snow_accum */
    uint8_t theme;          /* enum snow_theme */
    uint8_t head_tracking;  /* 0 = Off, 1 = On */
    uint8_t hide_in_flight; /* 0 = Off, 1 = hide during live FPV video when no menu is open */
} snow_cfg;

typedef struct snow_shelf_rect {
    int16_t x0;           /* inclusive, [0 .. SNOW_GRID_W-1] */
    int16_t x1;           /* exclusive, [x0+1 .. SNOW_GRID_W] */
    int16_t y;            /* top landing row, [0 .. SNOW_GRID_H-1] */
    uint8_t kind;         /* enum snow_shelf_kind */
    uint8_t pad;
} snow_shelf_rect;

typedef struct snow_flake {
    int32_t x;            /* Q8.8 grid X */
    int32_t y;            /* Q8.8 grid Y */
    int16_t vx;           /* Q8.8 horizontal velocity */
    int16_t vy;           /* Q8.8 vertical velocity */
    int16_t origin_y;     /* grid Y where a shed flake broke loose */
    uint8_t kind;         /* enum snow_flake_kind */
    uint8_t layer;        /* parallax depth: 0=far, 1=mid, 2=near */
    uint8_t phase;        /* sway oscillator phase (0..255) */
    uint8_t phase_step;   /* oscillator speed per tick */
    uint8_t mass_q;       /* snow mass in quarter-cells deposited on landing */
    uint8_t age;          /* ticks since spawn (saturated at 255) */
    uint8_t sprite;       /* enum snow_sprite_id (0 = snowflake, 1..4 = Xmas sprite) */
} snow_flake;

typedef struct snow_shelf {
    int16_t x0;
    int16_t x1;
    int16_t y;
    uint8_t kind;         /* enum snow_shelf_kind */
    uint8_t active;
    uint8_t max_h_q;      /* current max drift height in quarter-cells on this shelf */
    uint8_t dirty;        /* 1 if height profile or geometry changed since last render */
    uint8_t h[SNOW_GRID_W]; /* height profile in quarter-cells; non-zero only in [x0, x1) */
} snow_shelf;

typedef struct snow_stats {
    uint32_t active_ambient;
    uint32_t active_shed;
    uint32_t active_sparks;
    uint32_t active_shelves;
    uint32_t total_drift_q;
    uint32_t max_drift_q;
    uint32_t shed_events;
} snow_stats;

typedef struct snow_sim {
    snow_cfg cfg;
    uint32_t rng;
    uint32_t tick;
    uint32_t shed_events;
    uint32_t drift_epoch; /* increments whenever any shelf drift/geometry changes */
    int16_t wind_fp;      /* current global wind in Q8.8 */
    int16_t imu_wind_fp;  /* head-tracking lateral drift impulse in Q8.8 */
    int16_t imu_pitch_fp; /* head-tracking fall-speed factor in Q8.8 (256 = 1.0x) */
    int16_t shelf_count;
    int32_t scroll_energy;          /* vertical menu scroll shake accumulator */
    uint32_t scroll_last_tick;      /* tick of last menu shelf vertical shift */
    uint32_t scroll_cooldown_until; /* tick until next scroll-shake is allowed */
    int8_t scroll_last_dir;         /* -1 = up, +1 = down, 0 = none */
    uint8_t scroll_reversals;       /* rapid up<->down reversal count */
    snow_flake flakes[SNOW_MAX_FLAKES];
    snow_shelf shelves[SNOW_MAX_SHELVES];
} snow_sim;

/* Initialize simulation with default or given config and deterministic seed. */
void snow_sim_init(snow_sim *sim, const snow_cfg *cfg, uint32_t seed);

/* Update live settings. Turning accumulation Off immediately sheds existing drifts. */
void snow_sim_set_config(snow_sim *sim, const snow_cfg *cfg);

/* Apply head-tracking wind impulse and pitch fall-speed factor (Q8.8). */
void snow_sim_set_imu(snow_sim *sim, int16_t wind_fp, int16_t pitch_scale_fp);

/* Replace active shelf geometry. Disappeared, moved, or trimmed shelf segments
 * immediately shed their accumulated snow into falling avalanche flakes. */
void snow_sim_set_shelves(snow_sim *sim, const snow_shelf_rect *rects, int count);

/* Immediately dislodge all accumulated snow on all shelves into falling clumps. */
void snow_sim_shake(snow_sim *sim);

/* Advance simulation by one fixed tick (1/25 s). */
void snow_sim_step(snow_sim *sim);

/* Maximum drift height in quarter-cells for a given accumulation mode and shelf kind. */
uint8_t snow_sim_max_height_q(uint8_t accumulation, uint8_t shelf_kind);

/* Returns 1 if the given theme accumulates white snowdrifts (Snow / Xmas). */
int snow_theme_accumulates(uint8_t theme);

/* Returns 1 when overlay should hide to keep live FPV video unobstructed. */
int snow_should_hide_in_flight(uint8_t hide_in_flight, int bg_visible, int menu_open);

/* Collect summary metrics for diagnostics and unit tests. */
void snow_sim_stats(const snow_sim *sim, snow_stats *out);

#endif /* SNOW_SIM_H */
