/*
 * lookup_driver.c — deterministic host unit test driver for lookup_imu,
 * lookup_patch, backoff/no-spam, and RAM-only IPC wire protocols.
 * Runs natively & under TG_ASAN=1.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "../lookup_beep.h"
#include "../lookup_ctl_proto.h"
#include "../lookup_imu.h"
#include "../lookup_patch.h"

static void quat_from_ypr_deg(float yaw_d, float pitch_d, float roll_d,
                              float *w, float *x, float *y, float *z) {
    const float d2r = 3.14159265358979323846f / 180.0f;
    float yaw = yaw_d * d2r * 0.5f;
    float pitch = pitch_d * d2r * 0.5f;
    float roll = roll_d * d2r * 0.5f;
    float cy = cosf(yaw), sy = sinf(yaw);
    float cp = cosf(pitch), sp = sinf(pitch);
    float cr = cosf(roll), sr = sinf(roll);
    *w = cr * cp * cy + sr * sp * sy;
    *x = sr * cp * cy - cr * sp * sy;
    *y = cr * sp * cy + sr * cp * sy;
    *z = cr * cp * sy - sr * sp * cy;
}

static float angle_diff_deg(float a, float b) {
    float d = a - b;
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    return fabsf(d);
}

static void test_quat_pitch_roll_accuracy_and_double_cover(void) {
    static const float yaws[] = { -150.0f, -40.0f, 0.0f, 35.0f, 170.0f };
    static const float pitches[] = { -60.0f, -25.0f, -15.0f, 0.0f, 15.0f, 45.0f };
    static const float rolls[] = { -45.0f, -15.0f, 0.0f, 15.0f, 45.0f, 120.0f };
    static const float scales[] = { 1.0f, 1.05f, 0.95f };

    float max_err = 0.0f;
    for (size_t iy = 0; iy < sizeof yaws / sizeof yaws[0]; iy++) {
        for (size_t ip = 0; ip < sizeof pitches / sizeof pitches[0]; ip++) {
            for (size_t ir = 0; ir < sizeof rolls / sizeof rolls[0]; ir++) {
                float w, x, y, z;
                quat_from_ypr_deg(yaws[iy], pitches[ip], rolls[ir], &w, &x, &y, &z);
                for (size_t is = 0; is < sizeof scales / sizeof scales[0]; is++) {
                    float sc = scales[is];
                    float p = 0.0f, r = 0.0f;
                    assert(lookup_quat_to_pr_deg(w * sc, x * sc, y * sc, z * sc, &p, &r) == 0);
                    float ep = fabsf(p - pitches[ip]);
                    float er = angle_diff_deg(r, rolls[ir]);
                    if (ep > max_err) max_err = ep;
                    if (er > max_err) max_err = er;
                    assert(ep < 0.05f);
                    assert(er < 0.05f);
                }
            }
        }
    }

    /* Verify fast cos/sin helper vs libm across [-180, 180]. */
    for (int d = -180; d <= 180; d += 5) {
        float fc = 0.0f, fs = 0.0f;
        lookup_fast_cos_sin_deg((float)d, &fc, &fs);
        float rad = (float)d * (3.14159265358979323846f / 180.0f);
        assert(fabsf(fc - cosf(rad)) < 1e-4f);
        assert(fabsf(fs - sinf(rad)) < 1e-4f);
    }

    /* Double-cover (-q) invariance, NaN/Inf/bad-norm rejection, and >500ms gap. */
    lookup_imu_state imu;
    lookup_imu_init(&imu);
    lookup_cfg cfg = {
        .enabled = 1, .pitch_thresh_deg = 15, .delay_ms = 2000,
        .top_glow = 1, .center_reticle = 1, .beep_alert = 0, .hide_in_menu = 1
    };

    uint64_t t = 1000000ULL;
    float w, x, y, z;
    quat_from_ypr_deg(25.0f, -8.0f, 5.0f, &w, &x, &y, &z);
    for (int i = 0; i < 40; i++) {
        float sgn = (i & 1) ? -1.0f : 1.0f;
        assert(lookup_imu_sample(&imu, &cfg, 0, w * sgn, x * sgn, y * sgn, z * sgn, t) == 0);
        assert(fabsf(imu.filt_pitch_deg - (-8.0f)) < 0.05f);
        assert(fabsf(imu.filt_roll_deg - 5.0f) < 0.05f);
        t += 10000ULL;
    }
    uint32_t ok_samples = imu.sample_count;
    assert(lookup_imu_sample(&imu, &cfg, 0, NAN, 0.0f, 0.0f, 0.0f, t) == 0);
    assert(lookup_imu_sample(&imu, &cfg, 0, INFINITY, 0.0f, 0.0f, 0.0f, t + 10000ULL) == 0);
    assert(lookup_imu_sample(&imu, &cfg, 0, 0.0f, 0.0f, 0.0f, 0.0f, t + 20000ULL) == 0);
    assert(lookup_imu_sample(&imu, &cfg, 0, 2.0f, 0.0f, 0.0f, 0.0f, t + 30000ULL) == 0);
    assert(imu.sample_count == ok_samples);

    /* Timestamp gap > 500 ms snaps cleanly and resets dwell. */
    imu.dwell_us = 123456ULL;
    t += 700000ULL;
    quat_from_ypr_deg(25.0f, -10.0f, -3.0f, &w, &x, &y, &z);
    assert(lookup_imu_sample(&imu, &cfg, 0, w, x, y, z, t) == 0);
    assert(imu.dwell_us == 0ULL);
    assert(fabsf(imu.filt_pitch_deg - (-10.0f)) < 0.05f);
    assert(fabsf(imu.filt_roll_deg - (-3.0f)) < 0.05f);

    printf("PASS quat_pitch_roll_accuracy_and_double_cover (max_err=%.5f deg)\n", (double)max_err);
}

static void test_set_neutral_calibration_and_reset(void) {
    lookup_imu_state imu;
    lookup_imu_init(&imu);
    lookup_cfg cfg = {
        .enabled = 1, .pitch_thresh_deg = 15, .delay_ms = 2000,
        .top_glow = 1, .center_reticle = 1, .beep_alert = 0, .hide_in_menu = 1
    };

    /* Set neutral BEFORE first sample -> pending_neutral arms and latches first sample. */
    lookup_imu_set_neutral_now(&imu);
    assert(imu.pending_neutral == 1);

    uint64_t t = 1000000ULL;
    float w, x, y, z;
    quat_from_ypr_deg(0.0f, -12.0f, 6.0f, &w, &x, &y, &z);
    lookup_imu_sample(&imu, &cfg, 0, w, x, y, z, t);
    assert(imu.pending_neutral == 0);
    assert(fabsf(imu.neutral_pitch_deg - (-12.0f)) < 0.05f);
    assert(fabsf(imu.neutral_roll_deg - 6.0f) < 0.05f);
    assert(fabsf(imu.rel_pitch_deg) < 0.05f);
    assert(fabsf(imu.rel_roll_deg) < 0.05f);

    /* Pitch 15.5 deg below -12 deg neutral (-27.5 deg) for 2.0 s -> triggers! */
    quat_from_ypr_deg(0.0f, -27.5f, 6.0f, &w, &x, &y, &z);
    for (int i = 0; i < 230; i++) {
        t += 10000ULL;
        lookup_imu_sample(&imu, &cfg, 0, w, x, y, z, t);
    }
    assert(imu.alert_active == 1);

    /* Live Set neutral clears alert & dwell and zeros relative pitch/roll. */
    lookup_imu_set_neutral_now(&imu);
    assert(imu.alert_active == 0);
    assert(imu.dwell_us == 0ULL);
    assert(fabsf(imu.rel_pitch_deg) < 0.05f);
    assert(fabsf(imu.neutral_pitch_deg - (-27.5f)) < 0.2f);

    /* Explicit offset rejects NaN and clamps +/-60 to +/-45. */
    assert(lookup_imu_set_neutral_deg(&imu, NAN, 0.0f) == -1);
    assert(lookup_imu_set_neutral_deg(&imu, -60.0f, 55.0f) == 0);
    assert(imu.neutral_pitch_deg == -45.0f);
    assert(imu.neutral_roll_deg == 45.0f);

    lookup_imu_reset_neutral(&imu);
    assert(imu.neutral_pitch_deg == 0.0f && imu.neutral_roll_deg == 0.0f);

    printf("PASS set_neutral_calibration_and_reset\n");
}

static void feed_pose(lookup_imu_state *imu, const lookup_cfg *cfg, int suppressed,
                      float pitch_d, float roll_d, int ticks_100hz, uint64_t *t, int *beeps) {
    float w, x, y, z;
    quat_from_ypr_deg(15.0f, pitch_d, roll_d, &w, &x, &y, &z);
    for (int i = 0; i < ticks_100hz; i++) {
        *t += 10000ULL;
        if (lookup_imu_sample(imu, cfg, suppressed, w, x, y, z, *t)) {
            if (beeps) (*beeps)++;
        }
    }
}

static void test_delay_hysteresis_menu_and_beep_cooldown(void) {
    lookup_imu_state imu;
    lookup_imu_init(&imu);
    lookup_cfg cfg = {
        .enabled = 1, .pitch_thresh_deg = 15, .delay_ms = 2000,
        .top_glow = 1, .center_reticle = 1, .beep_alert = 1, .hide_in_menu = 1
    };

    uint64_t t = 1000000ULL;
    int beeps = 0;
    feed_pose(&imu, &cfg, 0, 0.0f, 0.0f, 20, &t, &beeps);
    assert(beeps == 0 && imu.alert_active == 0);

    /* 1. Brief glance down (-22 deg for 1.5 s < 2.0 s) then back up -> NO trigger. */
    feed_pose(&imu, &cfg, 0, -22.0f, 0.0f, 150, &t, &beeps);
    assert(imu.alert_active == 0);
    assert(imu.dwell_us > 1000000ULL && imu.dwell_us < 2000000ULL);
    feed_pose(&imu, &cfg, 0, -5.0f, 0.0f, 30, &t, &beeps);
    assert(imu.dwell_us == 0ULL);
    assert(imu.alert_active == 0);
    assert(beeps == 0);

    /* 2. Sustained look down (-18 deg): triggers after 2.0 s delay and emits 1 beep. */
    feed_pose(&imu, &cfg, 0, -18.0f, 0.0f, 180, &t, &beeps);
    assert(imu.alert_active == 0);
    feed_pose(&imu, &cfg, 0, -18.0f, 0.0f, 40, &t, &beeps);
    assert(imu.alert_active == 1);
    assert(imu.alert_count == 1);
    assert(beeps == 1);

    /* 3. Hysteresis deadband (-13.5 deg, between -15 and -12): alert MUST stay latched! */
    feed_pose(&imu, &cfg, 0, -13.5f, 0.0f, 60, &t, &beeps);
    assert(imu.alert_active == 1);

    /* 4. Lift above -(15 - 3) = -12 deg (-10.5 deg): alert clears cleanly. */
    feed_pose(&imu, &cfg, 0, -10.5f, 0.0f, 40, &t, &beeps);
    assert(imu.alert_active == 0);
    assert(imu.dwell_us == 0ULL);

    /* 5. Re-trigger within 4 s cooldown -> alert fires visually, beep suppressed! */
    feed_pose(&imu, &cfg, 0, -19.0f, 0.0f, 220, &t, &beeps);
    assert(imu.alert_active == 1);
    assert(imu.alert_count == 2);
    assert(beeps == 1);

    /* Continue holding past 8 s repeat window -> soft repeat beep fires! */
    feed_pose(&imu, &cfg, 0, -19.0f, 0.0f, 820, &t, &beeps);
    assert(beeps == 2);

    /* 6. Disable beep_alert -> triggers alert visually with zero beeps. */
    feed_pose(&imu, &cfg, 0, 0.0f, 0.0f, 40, &t, &beeps);
    cfg.beep_alert = 0;
    feed_pose(&imu, &cfg, 0, -19.0f, 0.0f, 230, &t, &beeps);
    assert(imu.alert_active == 1);
    assert(beeps == 2);

    /* 7. Suppressed (Hide in menu): clears alert/dwell & hides visual, yet keeps
     *    live filt_pitch_deg / filt_roll_deg fresh for Set neutral inside menu! */
    feed_pose(&imu, &cfg, 1, -20.0f, 8.0f, 50, &t, &beeps);
    assert(imu.alert_active == 0);
    assert(imu.dwell_us == 0ULL);
    assert(fabsf(imu.filt_pitch_deg - (-20.0f)) < 0.2f);
    assert(fabsf(imu.filt_roll_deg - 8.0f) < 0.2f);
    lookup_visual v_sup = lookup_imu_tick_visual(&imu, &cfg, 1, t);
    assert(v_sup.glow_level == 0 && v_sup.reticle_en == 0);

    /* Unsuppress and verify glow + stale 1 s timeout fade-out. */
    feed_pose(&imu, &cfg, 0, -22.0f, 0.0f, 230, &t, &beeps);
    assert(imu.alert_active == 1);
    lookup_visual v_on = { 0 };
    for (int f = 0; f < 10; f++) {
        t += 50000ULL;
        if (f < 2) {
            float w, x, y, z;
            quat_from_ypr_deg(15.0f, -22.0f, 0.0f, &w, &x, &y, &z);
            lookup_imu_sample(&imu, &cfg, 0, w, x, y, z, t);
        }
        v_on = lookup_imu_tick_visual(&imu, &cfg, 0, t);
    }
    assert(v_on.visible == 1 && v_on.glow_level >= 192 && v_on.alert_active == 1);

    /* Advance > 1.0 s without IMU samples -> stream_live drops & glow fades to 0. */
    lookup_visual v_stale = v_on;
    for (int f = 0; f < 30; f++) {
        t += 50000ULL;
        v_stale = lookup_imu_tick_visual(&imu, &cfg, 0, t);
    }
    assert(imu.stream_live == 0);
    assert(v_stale.visible == 0 && v_stale.glow_level == 0 && v_stale.reticle_en == 0);

    printf("PASS delay_hysteresis_menu_and_beep_cooldown (alerts=%u beeps=%d)\n",
           imu.alert_count, beeps);
}

static void check_strict_premul(const uint32_t *buf, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t c = buf[i];
        uint32_t a = c >> 24;
        uint32_t r = (c >> 16) & 255u;
        uint32_t g = (c >> 8) & 255u;
        uint32_t b = c & 255u;
        assert(r <= a && g <= a && b <= a);
    }
}

static void test_patch_glow_reticle_bit_for_bit_restore(void) {
    const int W = 1920, H = 1080;
    size_t npx = (size_t)W * (size_t)H;
    uint32_t *fb_orig = malloc(npx * sizeof(uint32_t));
    uint32_t *fb_live = malloc(npx * sizeof(uint32_t));
    lookup_patch_state *ps = calloc(1, sizeof *ps);
    assert(fb_orig && fb_live && ps);

    for (size_t i = 0; i < npx; i++) {
        fb_orig[i] = 0xFF000000u | (uint32_t)((i * 2654435761u) & 0x00FFFFFFu);
    }
    memcpy(fb_live, fb_orig, npx * sizeof(uint32_t));
    lookup_patch_init(ps);

    /* 1. Level reticle only: center changed, top glow area untouched. */
    lookup_visual v_lvl = {
        .visible = 1, .glow_level = 0, .reticle_en = 1, .alert_active = 0,
        .pitch_d10 = 0, .roll_d10 = 0
    };
    uint32_t n_ret = lookup_patch_stamp(ps, &v_lvl, fb_live, W, H, W);
    assert(n_ret > 80 && n_ret < LOOKUP_RET_MAX_PX);
    assert(memcmp(fb_live, fb_orig, (size_t)W * 28u * sizeof(uint32_t)) == 0);

    /* Steady-state stamp is a clean no-op with identical pixel count. */
    assert(lookup_patch_stamp(ps, &v_lvl, fb_live, W, H, W) == n_ret);

    /* 2. Alert triggered: amber glow + pitched/rolled amber reticle. */
    lookup_visual v_trig = {
        .visible = 1, .glow_level = 224, .reticle_en = 1, .alert_active = 1,
        .pitch_d10 = -180, .roll_d10 = 150
    };
    uint32_t n_trig = lookup_patch_stamp(ps, &v_trig, fb_live, W, H, W);
    assert(n_trig > 40000);

    /* Verify warm amber pixels at top center (y=1, x=960). */
    uint32_t top_px = fb_live[1u * (size_t)W + 960u];
    uint32_t top_orig = fb_orig[1u * (size_t)W + 960u];
    assert(top_px != top_orig);

    /* Turning glow off while keeping reticle restores top edge bit-for-bit. */
    v_trig.glow_level = 0;
    lookup_patch_stamp(ps, &v_trig, fb_live, W, H, W);
    assert(memcmp(fb_live, fb_orig, (size_t)W * 28u * sizeof(uint32_t)) == 0);

    /* Full restore recovers entire 1920x1080 framebuffer bit-for-bit! */
    lookup_patch_restore(ps);
    assert(memcmp(fb_live, fb_orig, npx * sizeof(uint32_t)) == 0);

    /* 3. Transparent FPV buffer (all 0x00000000): verify strict premul BGRA! */
    memset(fb_live, 0, npx * sizeof(uint32_t));
    v_trig.glow_level = 255;
    lookup_patch_stamp(ps, &v_trig, fb_live, W, H, W);
    uint32_t fpv_top = fb_live[0u * (size_t)W + 960u];
    assert((fpv_top >> 24) >= 180u);
    assert(((fpv_top >> 16) & 255u) > (fpv_top & 255u)); /* amber: R > B */
    check_strict_premul(fb_live, npx);
    lookup_patch_restore(ps);
    for (size_t i = 0; i < npx; i++) assert(fb_live[i] == 0u);

    free(ps);
    free(fb_live);
    free(fb_orig);

    /* 4. Small 128x64 buffer where reticle deliberately overlaps top-edge glow! */
    const int SW = 128, SH = 64;
    uint32_t *s_orig = malloc((size_t)SW * (size_t)SH * sizeof(uint32_t));
    uint32_t *s_live = malloc((size_t)SW * (size_t)SH * sizeof(uint32_t));
    lookup_patch_state *sps = calloc(1, sizeof *sps);
    assert(s_orig && s_live && sps);
    for (int i = 0; i < SW * SH; i++) s_orig[i] = 0xFF102030u ^ (uint32_t)(i * 977u);
    memcpy(s_live, s_orig, (size_t)SW * (size_t)SH * sizeof(uint32_t));

    lookup_patch_init(sps);
    lookup_visual v_ov = {
        .visible = 1, .glow_level = 200, .reticle_en = 1, .alert_active = 1,
        .pitch_d10 = -450, .roll_d10 = 220
    };
    lookup_patch_stamp(sps, &v_ov, s_live, SW, SH, SW);
    v_ov.glow_level = 240;
    v_ov.pitch_d10 = -200;
    v_ov.roll_d10 = -100;
    lookup_patch_stamp(sps, &v_ov, s_live, SW, SH, SW);
    lookup_patch_restore(sps);
    assert(memcmp(s_live, s_orig, (size_t)SW * (size_t)SH * sizeof(uint32_t)) == 0);

    free(sps);
    free(s_live);
    free(s_orig);

    printf("PASS patch_glow_reticle_bit_for_bit_restore (ret_px=%u trig_px=%u)\n", n_ret, n_trig);
}

static void test_backoff_no_hub_no_spam_and_ipc_protocols(void) {
    assert(sizeof(lookup_ctl_pkt) == 24);
    assert(sizeof(lookup_beep_pkt) == 16);

    /* 1. Verify exact 1s -> 2s -> 4s -> 8s -> 8s backoff and single log per outage. */
    lookup_backoff bo;
    lookup_backoff_init(&bo);
    uint64_t t = 1000000ULL;
    int logs = 0;

    assert(lookup_backoff_can_try(&bo, t) == 1);
    logs += lookup_backoff_on_fail(&bo, t);
    assert(bo.next_try_us == t + 1000000ULL);
    assert(lookup_backoff_can_try(&bo, t + 999999ULL) == 0);
    t += 1000000ULL;
    assert(lookup_backoff_can_try(&bo, t) == 1);

    logs += lookup_backoff_on_fail(&bo, t);
    assert(bo.next_try_us == t + 2000000ULL);
    t += 2000000ULL;
    assert(lookup_backoff_can_try(&bo, t) == 1);

    logs += lookup_backoff_on_fail(&bo, t);
    assert(bo.next_try_us == t + 4000000ULL);
    t += 4000000ULL;

    logs += lookup_backoff_on_fail(&bo, t);
    assert(bo.next_try_us == t + 8000000ULL);
    t += 8000000ULL;

    for (int i = 0; i < 16; i++) {
        assert(lookup_backoff_can_try(&bo, t) == 1);
        logs += lookup_backoff_on_fail(&bo, t);
        assert(bo.next_try_us == t + 8000000ULL);
        t += 8000000ULL;
    }
    assert(logs == 1); /* Zero spam across 20 consecutive failures! */

    /* Successful reconnect resets backoff & re-arms one-shot outage log. */
    lookup_backoff_on_ok(&bo);
    assert(bo.backoff_us == LOOKUP_BACKOFF_MIN_US);
    assert(lookup_backoff_on_fail(&bo, t) == 1);
    assert(bo.next_try_us == t + 1000000ULL);

    /* 2. Verify lookup_vis_pack / unpack round-trip with negative angles. */
    lookup_visual v_in = {
        .visible = 1, .glow_level = 208, .reticle_en = 1, .alert_active = 1,
        .pitch_d10 = -245, .roll_d10 = 132
    };
    lookup_visual v_out = lookup_vis_unpack(lookup_vis_pack(&v_in));
    assert(memcmp(&v_in, &v_out, sizeof v_in) == 0);

    /* 3. Abstract-namespace AF_UNIX SOCK_DGRAM round-trip + req_id dedup for ctl & beep. */
    int srv_ctl = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int cli_ctl = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int srv_beep = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int beep_fd = -1;
    assert(srv_ctl >= 0 && cli_ctl >= 0 && srv_beep >= 0);

    char ctl_name[64], beep_name[64];
    snprintf(ctl_name, sizeof ctl_name, "tg.lookup.test.ctl.%ld", (long)getpid());
    snprintf(beep_name, sizeof beep_name, "tg.lookup.test.beep.%ld", (long)getpid());

    struct sockaddr_un a_ctl, a_beep;
    socklen_t al_ctl = lookup_beep_addr(&a_ctl, ctl_name);
    socklen_t al_beep = lookup_beep_addr(&a_beep, beep_name);
    assert(al_ctl > 0 && al_beep > 0);
    assert(bind(srv_ctl, (const struct sockaddr *)&a_ctl, al_ctl) == 0);
    assert(bind(srv_beep, (const struct sockaddr *)&a_beep, al_beep) == 0);

    lookup_ctl_pkt cp1 = { TG_LOOKUP_CTL_MAGIC, 101u, LOOKUP_CMD_SET_NEUTRAL, 0u, 0, 0 };
    lookup_ctl_pkt cp2 = { TG_LOOKUP_CTL_MAGIC, 101u, LOOKUP_CMD_SET_NEUTRAL, 0u, 0, 0 };
    lookup_ctl_pkt cp3 = { TG_LOOKUP_CTL_MAGIC, 102u, LOOKUP_CMD_SET_NEUTRAL_DEG, 0u, -125, 40 };
    assert(sendto(cli_ctl, &cp1, sizeof cp1, 0, (const struct sockaddr *)&a_ctl, al_ctl) == (ssize_t)sizeof cp1);
    assert(sendto(cli_ctl, &cp2, sizeof cp2, 0, (const struct sockaddr *)&a_ctl, al_ctl) == (ssize_t)sizeof cp2);
    assert(sendto(cli_ctl, &cp3, sizeof cp3, 0, (const struct sockaddr *)&a_ctl, al_ctl) == (ssize_t)sizeof cp3);

    uint32_t last_id = 0u;
    int ctl_acc = 0;
    for (int k = 0; k < 3; k++) {
        lookup_ctl_pkt rx;
        assert(recv(srv_ctl, &rx, sizeof rx, 0) == (ssize_t)sizeof rx);
        if (rx.magic == TG_LOOKUP_CTL_MAGIC && rx.req_id != 0u && rx.req_id != last_id) {
            last_id = rx.req_id;
            ctl_acc++;
        }
    }
    assert(ctl_acc == 2);

    assert(lookup_beep_send_to(&beep_fd, beep_name, 7u, 2200u, 6u, 24u, LOOKUP_BEEP_CHIME) == 0);
    assert(lookup_beep_send_to(&beep_fd, beep_name, 7u, 2200u, 6u, 24u, LOOKUP_BEEP_CHIME) == 0);
    assert(lookup_beep_send_to(&beep_fd, beep_name, 8u, 2730u, 7u, 32u, LOOKUP_BEEP_TONE) == 0);

    uint32_t last_beep = 0u;
    int beep_acc = 0;
    for (int k = 0; k < 3; k++) {
        lookup_beep_pkt rx;
        assert(recv(srv_beep, &rx, sizeof rx, 0) == (ssize_t)sizeof rx);
        if (rx.magic == TG_LOOKUP_BEEP_MAGIC && rx.req_id != 0u && rx.req_id != last_beep) {
            last_beep = rx.req_id;
            beep_acc++;
        }
    }
    assert(beep_acc == 2);

    if (beep_fd >= 0) close(beep_fd);
    close(srv_beep);
    close(cli_ctl);
    close(srv_ctl);

    printf("PASS backoff_no_hub_no_spam_and_ipc_protocols (logs=%d ctl=%d beep=%d)\n",
           logs, ctl_acc, beep_acc);
}

int main(void) {
    test_quat_pitch_roll_accuracy_and_double_cover();
    test_set_neutral_calibration_and_reset();
    test_delay_hysteresis_menu_and_beep_cooldown();
    test_patch_glow_reticle_bit_for_bit_restore();
    test_backoff_no_hub_no_spam_and_ipc_protocols();
    return 0;
}
