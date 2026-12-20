/*
 * lookup_imu.h — zero-libm quaternion pitch/roll extraction, neutral calibration,
 * dwell/hysteresis trigger state machine, and core.hub retry backoff.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef LOOKUP_IMU_H
#define LOOKUP_IMU_H

#include <stdint.h>

#include "lookup_contract.h"

#define LOOKUP_IMU_GAP_US           500000ULL
#define LOOKUP_IMU_STALE_US         1000000ULL
#define LOOKUP_BEEP_COOLDOWN_US     ((uint64_t)TG_LOOKUP_BEEP_COOLDOWN_MS * 1000ULL)
#define LOOKUP_BEEP_REPEAT_US       ((uint64_t)TG_LOOKUP_BEEP_REPEAT_MS * 1000ULL)
#define LOOKUP_BACKOFF_MIN_US       1000000ULL
#define LOOKUP_BACKOFF_MAX_US       8000000ULL

typedef struct lookup_cfg {
    uint8_t enabled;
    uint8_t pitch_thresh_deg; /* 10..25 deg downward below neutral */
    uint16_t delay_ms;        /* 1000..5000 ms */
    uint8_t top_glow;
    uint8_t center_reticle;
    uint8_t beep_alert;
    uint8_t hide_in_menu;
} lookup_cfg;

typedef struct lookup_imu_state {
    int has_prev;
    float prev_w, prev_x, prev_y, prev_z;
    uint64_t prev_t_us;

    int has_sample;
    int stream_live;
    int pending_neutral;

    float raw_pitch_deg;
    float raw_roll_deg;
    float filt_pitch_deg;
    float filt_roll_deg;

    float neutral_pitch_deg;
    float neutral_roll_deg;

    float rel_pitch_deg;
    float rel_roll_deg;

    uint64_t dwell_us;
    uint64_t last_beep_us;
    int alert_active;
    uint32_t alert_count;
    uint32_t sample_count;

    int32_t glow_level; /* smoothed 0..255 */
} lookup_imu_state;

typedef struct lookup_visual {
    uint8_t visible;
    uint8_t glow_level;   /* 0..255 */
    uint8_t reticle_en;
    uint8_t alert_active;
    int16_t pitch_d10;    /* relative pitch in tenths of a degree */
    int16_t roll_d10;     /* relative roll in tenths of a degree */
} lookup_visual;

typedef struct lookup_backoff {
    uint64_t next_try_us;
    uint64_t backoff_us;
    int err_logged;
} lookup_backoff;

/* Convert unit quaternion to pitch and roll in degrees without libm.
 * Convention matches tg_hub.h: +pitch = looking up, +roll = right ear down.
 * Returns 0 on success, -1 on NaN/Inf/bad norm. */
int lookup_quat_to_pr_deg(float w, float x, float y, float z,
                          float *pitch_deg, float *roll_deg);

/* Zero-libm cos/sin for angles in degrees (used by reticle rotation). */
void lookup_fast_cos_sin_deg(float deg, float *c_out, float *s_out);

void lookup_imu_init(lookup_imu_state *st);

/* Clear stream continuity on reconnect/TG_HUB_EVENT while preserving
 * neutral calibration and beep cooldown. */
void lookup_imu_reset_stream(lookup_imu_state *st);

/* Capture current filtered pitch & roll as neutral (or arm pending_neutral if
 * no sample has arrived yet). */
void lookup_imu_set_neutral_now(lookup_imu_state *st);

/* Set explicit neutral offset in degrees (clamped to +/-45 deg; rejects NaN). */
int lookup_imu_set_neutral_deg(lookup_imu_state *st, float pitch_deg, float roll_deg);

/* Reset neutral calibration to 0, 0. */
void lookup_imu_reset_neutral(lookup_imu_state *st);

/* Feed one IMU quaternion sample at monotonic timestamp t_us.
 * Returns 1 if a soft reminder beep should play now, 0 otherwise. */
int lookup_imu_sample(lookup_imu_state *st, const lookup_cfg *cfg, int suppressed,
                      float w, float x, float y, float z, uint64_t t_us);

/* Advance 20 Hz visual fade & stale-stream check and produce compact snapshot. */
lookup_visual lookup_imu_tick_visual(lookup_imu_state *st, const lookup_cfg *cfg,
                                     int suppressed, uint64_t now_us);

static inline uint64_t lookup_vis_pack(const lookup_visual *v) {
    uint64_t flags = (uint64_t)((v->visible & 1u) |
                                ((v->reticle_en & 1u) << 1) |
                                ((v->alert_active & 1u) << 2));
    return flags |
           (((uint64_t)v->glow_level) << 8) |
           (((uint64_t)(uint16_t)v->pitch_d10) << 16) |
           (((uint64_t)(uint16_t)v->roll_d10) << 32);
}

static inline lookup_visual lookup_vis_unpack(uint64_t word) {
    lookup_visual v;
    v.visible = (uint8_t)(word & 1u);
    v.reticle_en = (uint8_t)((word >> 1) & 1u);
    v.alert_active = (uint8_t)((word >> 2) & 1u);
    v.glow_level = (uint8_t)((word >> 8) & 0xFFu);
    v.pitch_d10 = (int16_t)(uint16_t)((word >> 16) & 0xFFFFu);
    v.roll_d10 = (int16_t)(uint16_t)((word >> 32) & 0xFFFFu);
    return v;
}

/* Exponential backoff (1s -> 2s -> 4s -> 8s) with one-shot outage logging. */
void lookup_backoff_init(lookup_backoff *b);
int lookup_backoff_can_try(const lookup_backoff *b, uint64_t now_us);
/* Returns 1 on the first failure of an outage (caller should log once), 0 while silent. */
int lookup_backoff_on_fail(lookup_backoff *b, uint64_t now_us);
void lookup_backoff_on_ok(lookup_backoff *b);

#endif /* LOOKUP_IMU_H */
