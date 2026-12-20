/*
 * snow_imu.c — quaternion-delta head tracking & shake-avalanche filter.
 *
 * Pure arithmetic (no trig / libm dependency): uses relative quaternion
 * dq = conj(q_prev) * q_curr for seam-free yaw rate and 2*(w*y - z*x) for pitch.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "snow_imu.h"

#include <string.h>

#define SHAKE_RATE_THRESH_RAD_S 1.85f /* ~106 deg/s natural brisk head shake */
#define YAW_SWAY_GAIN           1500.0f /* Q8.8 cells/tick per rad/s (~15-35 px/frame) */
#define ROLL_GRAVITY_GAIN       420.0f  /* Q8.8 cells/tick at 90 deg head tilt */
#define PITCH_SPEED_GAIN        220.0f  /* Q8.8 speed modulation vs sin(pitch) */
#define IMU_GAP_US              500000ULL
#define IMU_IDLE_RELAX_US       300000ULL

static int is_finite_f(float v) {
    return (v == v) && (v > -1e6f) && (v < 1e6f);
}

static void publish_outputs(snow_imu_state *st) {
    float total_w = st->yaw_wind_f + st->roll_wind_f;
    if (total_w > (float)SNOW_IMU_WIND_MAX) total_w = (float)SNOW_IMU_WIND_MAX;
    if (total_w < -(float)SNOW_IMU_WIND_MAX) total_w = -(float)SNOW_IMU_WIND_MAX;
    int32_t wf = (int32_t)total_w;
    if (wf > -4 && wf < 4) wf = 0;
    st->wind_fp = wf;

    int32_t pf = (int32_t)(st->pitch_scale_f + 0.5f);
    if (pf < SNOW_IMU_PITCH_MIN) pf = SNOW_IMU_PITCH_MIN;
    if (pf > SNOW_IMU_PITCH_MAX) pf = SNOW_IMU_PITCH_MAX;
    st->pitch_scale_fp = pf;
}

void snow_imu_init(snow_imu_state *st) {
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->pitch_scale_f = (float)SNOW_IMU_PITCH_NEUTRAL;
    st->pitch_scale_fp = SNOW_IMU_PITCH_NEUTRAL;
}

void snow_imu_reset_stream(snow_imu_state *st) {
    if (!st) return;
    st->has_prev = 0;
    st->filt_yaw_rate = 0.0f;
    st->peak_dir = 0;
    st->peak_t_us = 0;
}

int snow_imu_sample(snow_imu_state *st, float w, float x, float y, float z, uint64_t t_us) {
    if (!st) return 0;
    if (!is_finite_f(w) || !is_finite_f(x) || !is_finite_f(y) || !is_finite_f(z)) return 0;

    float n2 = w * w + x * x + y * y + z * z;
    if (n2 < 0.5f || n2 > 1.5f) return 0;
    st->sample_count++;

    /* Pitch modulation: sin(pitch) = 2*(w*y - z*x). +pitch = looking up -> faster fall. */
    float sp = 2.0f * (w * y - z * x);
    if (sp > 1.0f) sp = 1.0f;
    if (sp < -1.0f) sp = -1.0f;
    float target_pitch = (float)SNOW_IMU_PITCH_NEUTRAL + sp * PITCH_SPEED_GAIN;
    if (target_pitch < (float)SNOW_IMU_PITCH_MIN) target_pitch = (float)SNOW_IMU_PITCH_MIN;
    if (target_pitch > (float)SNOW_IMU_PITCH_MAX) target_pitch = (float)SNOW_IMU_PITCH_MAX;
    st->pitch_scale_f += (target_pitch - st->pitch_scale_f) * 0.25f;

    /* Roll gravity tilt: sin(roll) ~= 2*(w*x + y*z). +roll = right ear down -> drift left/down. */
    float sr = 2.0f * (w * x + y * z);
    if (sr > 1.0f) sr = 1.0f;
    if (sr < -1.0f) sr = -1.0f;
    float target_roll_wind = sr * ROLL_GRAVITY_GAIN;
    st->roll_wind_f += (target_roll_wind - st->roll_wind_f) * 0.25f;

    if (!st->has_prev || t_us <= st->prev_t_us || (t_us - st->prev_t_us) > IMU_GAP_US) {
        st->prev_w = w; st->prev_x = x; st->prev_y = y; st->prev_z = z;
        st->prev_t_us = t_us;
        st->has_prev = 1;
        st->filt_yaw_rate = 0.0f;
        st->peak_dir = 0;
        publish_outputs(st);
        return 0;
    }

    /* Handle quaternion double cover (q and -q represent the same rotation). */
    float dot = st->prev_w * w + st->prev_x * x + st->prev_y * y + st->prev_z * z;
    float q1w = w, q1x = x, q1y = y, q1z = z;
    if (dot < 0.0f) {
        q1w = -q1w; q1x = -q1x; q1y = -q1y; q1z = -q1z;
    }

    /* Z component of dq = conj(q_prev) * q1 ~= 0.5 * dyaw (rad). +yaw = head turning right. */
    float dqz = st->prev_w * q1z - st->prev_x * q1y + st->prev_y * q1x - st->prev_z * q1w;
    float dyaw = 2.0f * dqz;

    float dt_s = (float)(t_us - st->prev_t_us) * 1e-6f;
    if (dt_s < 0.002f) dt_s = 0.002f;
    float yaw_rate = dyaw / dt_s;
    if (yaw_rate > 25.0f) yaw_rate = 25.0f;
    if (yaw_rate < -25.0f) yaw_rate = -25.0f;

    st->prev_w = w; st->prev_x = x; st->prev_y = y; st->prev_z = z;
    st->prev_t_us = t_us;

    /* Responsive EMA smoothing (~25 ms time constant at 100 Hz). */
    st->filt_yaw_rate = st->filt_yaw_rate * 0.50f + yaw_rate * 0.50f;

    /* Turning head right (+yaw) sweeps ambient snow briskly left (-wind_fp). */
    float target_yaw_wind = -st->filt_yaw_rate * YAW_SWAY_GAIN;
    if (target_yaw_wind > (float)SNOW_IMU_WIND_MAX) target_yaw_wind = (float)SNOW_IMU_WIND_MAX;
    if (target_yaw_wind < -(float)SNOW_IMU_WIND_MAX) target_yaw_wind = -(float)SNOW_IMU_WIND_MAX;
    st->yaw_wind_f += (target_yaw_wind - st->yaw_wind_f) * 0.45f;

    publish_outputs(st);

    /* Head-shake reversal detector with 1.6 s cooldown. */
    int triggered = 0;
    int8_t dir = 0;
    if (st->filt_yaw_rate >= SHAKE_RATE_THRESH_RAD_S) dir = 1;
    else if (st->filt_yaw_rate <= -SHAKE_RATE_THRESH_RAD_S) dir = -1;

    if (dir != 0) {
        if (st->peak_dir != 0 && st->peak_dir != dir &&
            t_us >= st->peak_t_us && (t_us - st->peak_t_us) <= SNOW_IMU_REVERSAL_WIN_US) {
            if (st->last_shake_us == 0 ||
                (t_us >= st->last_shake_us && (t_us - st->last_shake_us) >= SNOW_IMU_COOLDOWN_US)) {
                st->last_shake_us = t_us;
                st->shake_count++;
                st->peak_dir = 0;
                st->peak_t_us = 0;
                triggered = 1;
            }
        } else {
            st->peak_dir = dir;
            st->peak_t_us = t_us;
        }
    } else if (st->peak_dir != 0 && t_us >= st->peak_t_us &&
               (t_us - st->peak_t_us) > SNOW_IMU_REVERSAL_WIN_US) {
        st->peak_dir = 0;
        st->peak_t_us = 0;
    }

    return triggered;
}

void snow_imu_tick_decay(snow_imu_state *st, uint64_t now_us) {
    if (!st) return;
    /* Smooth exponential damping (~0.88 per 33 ms tick) for yaw swoosh tail. */
    st->yaw_wind_f *= 0.88f;
    if (st->yaw_wind_f > -2.0f && st->yaw_wind_f < 2.0f) st->yaw_wind_f = 0.0f;

    if (!st->has_prev || (now_us > st->prev_t_us && (now_us - st->prev_t_us) > IMU_IDLE_RELAX_US)) {
        st->roll_wind_f *= 0.85f;
        if (st->roll_wind_f > -2.0f && st->roll_wind_f < 2.0f) st->roll_wind_f = 0.0f;
        float diff = (float)SNOW_IMU_PITCH_NEUTRAL - st->pitch_scale_f;
        if (diff > -1.5f && diff < 1.5f) st->pitch_scale_f = (float)SNOW_IMU_PITCH_NEUTRAL;
        else st->pitch_scale_f += diff * 0.25f;
    }
    publish_outputs(st);
}
