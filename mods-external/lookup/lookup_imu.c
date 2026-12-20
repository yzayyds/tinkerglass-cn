/*
 * lookup_imu.c — pure-C quaternion pitch/roll tracking, neutral calibration,
 * dwell + hysteresis state machine, and core.hub retry backoff (zero libm).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "lookup_imu.h"

#include <string.h>

#define LOOKUP_PI         3.14159265358979323846f
#define LOOKUP_RAD_TO_DEG (180.0f / LOOKUP_PI)
#define LOOKUP_DEG_TO_RAD (LOOKUP_PI / 180.0f)
#define LOOKUP_TAN_PI_8   0.41421356237309504880f

static int is_finite_f(float v) {
    return (v == v) && (v > -1e6f) && (v < 1e6f);
}

static float abs_f(float v) {
    return v < 0.0f ? -v : v;
}

static float clamp_f(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float wrap_deg_180(float deg) {
    if (!is_finite_f(deg)) return 0.0f;
    if (deg > 180.0f) deg -= 360.0f;
    if (deg < -180.0f) deg += 360.0f;
    if (deg > 180.0f) deg -= 360.0f;
    if (deg < -180.0f) deg += 360.0f;
    return deg;
}

static int16_t round_to_i16_clamped(float v, int32_t lo, int32_t hi) {
    int32_t iv = (v >= 0.0f) ? (int32_t)(v + 0.5f) : (int32_t)(v - 0.5f);
    if (iv < lo) iv = lo;
    if (iv > hi) iv = hi;
    return (int16_t)iv;
}

static float fast_sqrtf(float v) {
    if (v <= 0.0f) return 0.0f;
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof bits);
    bits = (bits >> 1) + 0x1FC00000u;
    float r = 0.0f;
    memcpy(&r, &bits, sizeof r);
    for (int i = 0; i < 4; i++) {
        r = 0.5f * (r + v / r);
    }
    return r;
}

/* Compute atan(u) in degrees for u in [0, 1]. Max error < 0.00005 deg. */
static float fast_atan_pos_deg(float u) {
    float base = 0.0f;
    if (u > LOOKUP_TAN_PI_8) {
        u = (u - 1.0f) / (u + 1.0f);
        base = 45.0f;
    }
    float u2 = u * u;
    float poly = u * (1.0f + u2 * (-1.0f / 3.0f + u2 * (1.0f / 5.0f +
                      u2 * (-1.0f / 7.0f + u2 * (1.0f / 9.0f - u2 / 11.0f)))));
    return base + poly * LOOKUP_RAD_TO_DEG;
}

static float fast_atan2_deg(float y, float x) {
    float ax = abs_f(x);
    float ay = abs_f(y);
    if (ax == 0.0f && ay == 0.0f) return 0.0f;
    float ang = (ax >= ay) ? fast_atan_pos_deg(ay / ax)
                           : (90.0f - fast_atan_pos_deg(ax / ay));
    if (x < 0.0f) ang = 180.0f - ang;
    if (y < 0.0f) ang = -ang;
    return ang;
}

static float fast_asin_deg(float sp) {
    sp = clamp_f(sp, -1.0f, 1.0f);
    float c2 = 1.0f - sp * sp;
    if (c2 < 0.0f) c2 = 0.0f;
    return fast_atan2_deg(sp, fast_sqrtf(c2));
}

void lookup_fast_cos_sin_deg(float deg, float *c_out, float *s_out) {
    if (!is_finite_f(deg)) {
        if (c_out) *c_out = 1.0f;
        if (s_out) *s_out = 0.0f;
        return;
    }
    deg = clamp_f(deg, -180.0f, 180.0f);
    float sign_c = 1.0f;
    float sign_s = 1.0f;
    if (deg < 0.0f) {
        deg = -deg;
        sign_s = -1.0f;
    }
    if (deg > 90.0f) {
        deg = 180.0f - deg;
        sign_c = -1.0f;
    }
    int swap = 0;
    if (deg > 45.0f) {
        deg = 90.0f - deg;
        swap = 1;
    }
    float r = deg * LOOKUP_DEG_TO_RAD;
    float r2 = r * r;
    float c = 1.0f + r2 * (-0.5f + r2 * (1.0f / 24.0f - r2 / 720.0f));
    float s = r * (1.0f + r2 * (-1.0f / 6.0f + r2 * (1.0f / 120.0f - r2 / 5040.0f)));
    if (swap) {
        float tmp = c;
        c = s;
        s = tmp;
    }
    if (c_out) *c_out = c * sign_c;
    if (s_out) *s_out = s * sign_s;
}

int lookup_quat_to_pr_deg(float w, float x, float y, float z,
                          float *pitch_deg, float *roll_deg) {
    if (!is_finite_f(w) || !is_finite_f(x) || !is_finite_f(y) || !is_finite_f(z)) {
        return -1;
    }
    float n2 = w * w + x * x + y * y + z * z;
    if (n2 < 0.5f || n2 > 1.5f) return -1;

    float inv_n2 = 1.0f / n2;
    float sp = clamp_f(2.0f * (w * y - z * x) * inv_n2, -1.0f, 1.0f);
    float sinr_cosp = 2.0f * (w * x + y * z) * inv_n2;
    float cosr_cosp = 1.0f - 2.0f * (x * x + y * y) * inv_n2;

    if (pitch_deg) *pitch_deg = fast_asin_deg(sp);
    if (roll_deg) *roll_deg = fast_atan2_deg(sinr_cosp, cosr_cosp);
    return 0;
}

static void update_rel(lookup_imu_state *st) {
    st->rel_pitch_deg = st->filt_pitch_deg - st->neutral_pitch_deg;
    st->rel_roll_deg = wrap_deg_180(st->filt_roll_deg - st->neutral_roll_deg);
}

void lookup_imu_init(lookup_imu_state *st) {
    if (!st) return;
    memset(st, 0, sizeof *st);
}

void lookup_imu_reset_stream(lookup_imu_state *st) {
    if (!st) return;
    st->has_prev = 0;
    st->stream_live = 0;
    st->dwell_us = 0ULL;
    st->alert_active = 0;
}

void lookup_imu_set_neutral_now(lookup_imu_state *st) {
    if (!st) return;
    if (st->has_sample) {
        st->neutral_pitch_deg = clamp_f(st->filt_pitch_deg, -45.0f, 45.0f);
        st->neutral_roll_deg = clamp_f(st->filt_roll_deg, -45.0f, 45.0f);
        st->pending_neutral = 0;
        update_rel(st);
    } else {
        st->pending_neutral = 1;
    }
    st->dwell_us = 0ULL;
    st->alert_active = 0;
}

int lookup_imu_set_neutral_deg(lookup_imu_state *st, float pitch_deg, float roll_deg) {
    if (!st || !is_finite_f(pitch_deg) || !is_finite_f(roll_deg)) return -1;
    st->neutral_pitch_deg = clamp_f(pitch_deg, -45.0f, 45.0f);
    st->neutral_roll_deg = clamp_f(roll_deg, -45.0f, 45.0f);
    st->pending_neutral = 0;
    st->dwell_us = 0ULL;
    st->alert_active = 0;
    if (st->has_sample) update_rel(st);
    return 0;
}

void lookup_imu_reset_neutral(lookup_imu_state *st) {
    if (!st) return;
    st->neutral_pitch_deg = 0.0f;
    st->neutral_roll_deg = 0.0f;
    st->pending_neutral = 0;
    st->dwell_us = 0ULL;
    st->alert_active = 0;
    if (st->has_sample) update_rel(st);
}

int lookup_imu_sample(lookup_imu_state *st, const lookup_cfg *cfg, int suppressed,
                      float w, float x, float y, float z, uint64_t t_us) {
    if (!st || !cfg) return 0;

    float raw_p = 0.0f, raw_r = 0.0f;
    if (lookup_quat_to_pr_deg(w, x, y, z, &raw_p, &raw_r) < 0) return 0;

    /* Canonicalize quaternion double cover (-q == q) before storing prev_q. */
    if (st->has_prev) {
        float dot = st->prev_w * w + st->prev_x * x + st->prev_y * y + st->prev_z * z;
        if (dot < 0.0f) {
            w = -w; x = -x; y = -y; z = -z;
        }
    }

    int gap = !st->has_prev || t_us <= st->prev_t_us || (t_us - st->prev_t_us) > LOOKUP_IMU_GAP_US;
    uint64_t dt_us = gap ? 0ULL : (t_us - st->prev_t_us);

    st->prev_w = w; st->prev_x = x; st->prev_y = y; st->prev_z = z;
    st->prev_t_us = t_us;
    st->has_prev = 1;
    st->raw_pitch_deg = raw_p;
    st->raw_roll_deg = raw_r;
    st->stream_live = 1;
    st->sample_count++;

    if (!st->has_sample || gap) {
        st->filt_pitch_deg = raw_p;
        st->filt_roll_deg = raw_r;
        st->has_sample = 1;
        if (gap) st->dwell_us = 0ULL;
    } else {
        float dt_s = (float)dt_us * 1e-6f;
        float alpha = dt_s / (0.045f + dt_s);
        alpha = clamp_f(alpha, 0.05f, 0.60f);
        st->filt_pitch_deg += (raw_p - st->filt_pitch_deg) * alpha;
        float dr = wrap_deg_180(raw_r - st->filt_roll_deg);
        st->filt_roll_deg = wrap_deg_180(st->filt_roll_deg + dr * alpha);
    }

    if (st->pending_neutral) {
        st->pending_neutral = 0;
        st->neutral_pitch_deg = clamp_f(st->filt_pitch_deg, -45.0f, 45.0f);
        st->neutral_roll_deg = clamp_f(st->filt_roll_deg, -45.0f, 45.0f);
        st->dwell_us = 0ULL;
        st->alert_active = 0;
    }

    update_rel(st);

    if (suppressed || !cfg->enabled) {
        st->dwell_us = 0ULL;
        st->alert_active = 0;
        return 0;
    }

    float thresh = (float)(cfg->pitch_thresh_deg > 0 ? cfg->pitch_thresh_deg : 15);
    float hyst = (float)TG_LOOKUP_HYST_DEG;
    if (hyst >= thresh) hyst = thresh * 0.5f;
    float trig_level = -thresh;
    float clear_level = -(thresh - hyst);
    uint64_t delay_us = (uint64_t)cfg->delay_ms * 1000ULL;

    int was_alert = st->alert_active;
    if (!st->alert_active) {
        if (st->rel_pitch_deg <= trig_level) {
            st->dwell_us += dt_us;
            if (st->dwell_us >= delay_us) {
                st->alert_active = 1;
                st->alert_count++;
            }
        } else if (st->rel_pitch_deg > clear_level) {
            st->dwell_us = 0ULL;
        }
    } else {
        if (st->rel_pitch_deg > clear_level) {
            st->alert_active = 0;
            st->dwell_us = 0ULL;
        }
    }

    if (cfg->beep_alert && st->alert_active) {
        uint64_t min_gap = was_alert ? LOOKUP_BEEP_REPEAT_US : LOOKUP_BEEP_COOLDOWN_US;
        if (st->last_beep_us == 0ULL ||
            (t_us >= st->last_beep_us && (t_us - st->last_beep_us) >= min_gap)) {
            st->last_beep_us = t_us;
            return 1;
        }
    }
    return 0;
}

lookup_visual lookup_imu_tick_visual(lookup_imu_state *st, const lookup_cfg *cfg,
                                     int suppressed, uint64_t now_us) {
    lookup_visual v;
    memset(&v, 0, sizeof v);
    if (!st) return v;

    if (st->stream_live && now_us > st->prev_t_us &&
        (now_us - st->prev_t_us) > LOOKUP_IMU_STALE_US) {
        st->stream_live = 0;
        st->alert_active = 0;
        st->dwell_us = 0ULL;
    }

    int enabled = (cfg && cfg->enabled && !suppressed && st->stream_live);
    int32_t target_glow = 0;
    if (enabled && cfg->top_glow && st->alert_active) {
        float thresh = (float)(cfg->pitch_thresh_deg > 0 ? cfg->pitch_thresh_deg : 15);
        float excess = -st->rel_pitch_deg - thresh;
        excess = clamp_f(excess, 0.0f, 12.0f);
        int32_t raw = 192 + (int32_t)((excess / 12.0f) * 63.0f + 0.5f);
        if (raw > 255) raw = 255;
        target_glow = (raw >= 252) ? 255 : ((raw + 4) & ~7);
        if (target_glow < 192) target_glow = 192;
    }

    if (st->glow_level < target_glow) {
        st->glow_level += 44;
        if (st->glow_level > target_glow) st->glow_level = target_glow;
    } else if (st->glow_level > target_glow) {
        st->glow_level -= 52;
        if (st->glow_level < target_glow) st->glow_level = target_glow;
    }

    v.glow_level = (uint8_t)st->glow_level;
    v.reticle_en = (enabled && cfg->center_reticle) ? 1u : 0u;
    v.alert_active = (enabled && st->alert_active) ? 1u : 0u;
    v.visible = (v.glow_level > 0u || v.reticle_en != 0u) ? 1u : 0u;
    if (st->has_sample) {
        v.pitch_d10 = round_to_i16_clamped(st->rel_pitch_deg * 10.0f, -900, 900);
        v.roll_d10 = round_to_i16_clamped(st->rel_roll_deg * 10.0f, -1800, 1800);
    }
    return v;
}

void lookup_backoff_init(lookup_backoff *b) {
    if (!b) return;
    b->next_try_us = 0ULL;
    b->backoff_us = LOOKUP_BACKOFF_MIN_US;
    b->err_logged = 0;
}

int lookup_backoff_can_try(const lookup_backoff *b, uint64_t now_us) {
    if (!b) return 0;
    return now_us >= b->next_try_us;
}

int lookup_backoff_on_fail(lookup_backoff *b, uint64_t now_us) {
    if (!b) return 0;
    uint64_t step = b->backoff_us;
    if (step < LOOKUP_BACKOFF_MIN_US) step = LOOKUP_BACKOFF_MIN_US;
    if (step > LOOKUP_BACKOFF_MAX_US) step = LOOKUP_BACKOFF_MAX_US;
    b->next_try_us = now_us + step;
    if (b->backoff_us < LOOKUP_BACKOFF_MAX_US) {
        b->backoff_us *= 2ULL;
        if (b->backoff_us > LOOKUP_BACKOFF_MAX_US) b->backoff_us = LOOKUP_BACKOFF_MAX_US;
    }
    if (!b->err_logged) {
        b->err_logged = 1;
        return 1;
    }
    return 0;
}

void lookup_backoff_on_ok(lookup_backoff *b) {
    if (!b) return;
    b->next_try_us = 0ULL;
    b->backoff_us = LOOKUP_BACKOFF_MIN_US;
    b->err_logged = 0;
}
