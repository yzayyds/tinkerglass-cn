/*
 * snow_imu.h — lightweight head-tracking filter for core.hub TG_HUB_TOPIC_IMU.
 *
 * Converts unit-quaternion attitude streams (100 Hz) directly into:
 *  - damped lateral snow drift impulse from yaw velocity (zero gimbal lock,
 *    zero +/-180 deg wrap seam, zero libm calls),
 *  - gentle fall-speed modulation from pitch,
 *  - direction-reversal head-shake detector with cooldown (1.8 s) to trigger
 *    snowdrift avalanches.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef SNOW_IMU_H
#define SNOW_IMU_H

#include <stdint.h>

#define SNOW_IMU_COOLDOWN_US     1600000ULL /* 1.6 s between shake avalanches */
#define SNOW_IMU_REVERSAL_WIN_US  550000ULL /* 550 ms window for left<->right snap */
#define SNOW_IMU_PITCH_NEUTRAL   256        /* Q8.8 1.0x fall speed */
#define SNOW_IMU_PITCH_MIN       128        /* 0.50x looking down */
#define SNOW_IMU_PITCH_MAX       448        /* 1.75x looking up */
#define SNOW_IMU_WIND_MAX        3600       /* +/-14.0 grid cells/tick max head sway */

typedef struct snow_imu_state {
    int has_prev;
    float prev_w, prev_x, prev_y, prev_z;
    uint64_t prev_t_us;

    float filt_yaw_rate;     /* EMA-smoothed yaw angular rate (rad/s) */
    float yaw_wind_f;        /* smooth damped yaw lateral impulse (Q8.8 float) */
    float roll_wind_f;       /* steady head-tilt gravity drift (Q8.8 float) */
    float pitch_scale_f;     /* smooth pitch fall-speed factor (Q8.8 float) */

    int8_t peak_dir;         /* +1 or -1 direction of first shake snap */
    uint64_t peak_t_us;
    uint64_t last_shake_us;
    uint32_t shake_count;
    uint32_t sample_count;

    int32_t wind_fp;         /* Q8.8 combined lateral drift impulse */
    int32_t pitch_scale_fp;  /* Q8.8 vertical speed factor [128..448] */
} snow_imu_state;

void snow_imu_init(snow_imu_state *st);

/* Clear motion continuity (e.g. after hub disconnect or TG_HUB_EVENT gap)
 * while preserving shake cooldown so reconnects never spuriously re-trigger. */
void snow_imu_reset_stream(snow_imu_state *st);

/* Feed one unit quaternion sample from TG_HUB_TOPIC_IMU (t_us monotonic µs).
 * Returns 1 if a vigorous head-shake reversal triggered an avalanche, 0 else. */
int snow_imu_sample(snow_imu_state *st, float w, float x, float y, float z, uint64_t t_us);

/* Decay lateral drift impulse smoothly (and relax pitch if stream is idle).
 * Call once per simulation tick (20 Hz). */
void snow_imu_tick_decay(snow_imu_state *st, uint64_t now_us);

/* Pack (wind_fp, pitch_scale_fp) into a single atomic 32-bit word. */
static inline uint32_t snow_imu_pack(int16_t wind_fp, int16_t pitch_scale_fp) {
    return ((uint32_t)(uint16_t)wind_fp) | (((uint32_t)(uint16_t)pitch_scale_fp) << 16);
}

static inline int16_t snow_imu_unpack_wind(uint32_t packed) {
    return (int16_t)(uint16_t)(packed & 0xFFFFu);
}

static inline int16_t snow_imu_unpack_pitch(uint32_t packed) {
    int16_t p = (int16_t)(uint16_t)(packed >> 16);
    if (p < SNOW_IMU_PITCH_MIN || p > SNOW_IMU_PITCH_MAX) return SNOW_IMU_PITCH_NEUTRAL;
    return p;
}

#endif /* SNOW_IMU_H */
