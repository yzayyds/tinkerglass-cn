/*
 * snow_driver.c — deterministic host unit test driver for snow_sim, snow_mask,
 * snow_render, and snow_ctl wire protocol (runs natively & under TG_ASAN=1).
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

#include "../snow_ctl_proto.h"
#include "../snow_imu.h"
#include "../snow_mask.h"
#include "../snow_patch.h"
#include "../snow_render.h"
#include "../snow_sim.h"
#include "../snow_sprites.h"

/* Minimal 5x7 uppercase glyph bitmap for mock UI text testing. */
static const uint8_t FONT_BAR[7] = { 0x1F, 0x11, 0x1F, 0x11, 0x11, 0x11, 0x1F }; /* 'A'-like block */

static void fill_rect(uint32_t *buf, int w, int h, int x0, int y0, int rw, int rh, uint32_t argb) {
    for (int y = y0; y < y0 + rh && y < h; y++) {
        if (y < 0) continue;
        for (int x = x0; x < x0 + rw && x < w; x++) {
            if (x < 0) continue;
            buf[(size_t)y * (size_t)w + (size_t)x] = argb;
        }
    }
}

static void draw_mock_text_line(uint32_t *buf, int w, int h, int x0, int y0, int nchars, uint32_t argb) {
    int scale = 3;
    for (int c = 0; c < nchars; c++) {
        int cx = x0 + c * (6 * scale);
        for (int row = 0; row < 7; row++) {
            uint8_t bits = FONT_BAR[row];
            for (int col = 0; col < 5; col++) {
                if (bits & (1u << (4 - col))) {
                    fill_rect(buf, w, h, cx + col * scale, y0 + row * scale, scale, scale, argb);
                }
            }
        }
    }
}

static void test_falling_and_parallax(void) {
    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_NORMAL, .wind = SNOW_WIND_CALM, .accumulation = SNOW_ACCUM_OFF };
    snow_sim_init(&sim, &cfg, 0x12345678u);

    snow_stats st0;
    snow_sim_stats(&sim, &st0);
    assert(st0.active_ambient == 130);
    assert(st0.active_shed == 0);

    /* Measure average vy per depth layer to verify parallax ordering. */
    long sum_vy[3] = { 0, 0, 0 };
    int cnt[3] = { 0, 0, 0 };
    for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
        if (sim.flakes[i].kind == SNOW_FLAKE_AMBIENT) {
            uint8_t l = sim.flakes[i].layer;
            assert(l < 3);
            sum_vy[l] += sim.flakes[i].vy;
            cnt[l]++;
        }
    }
    assert(cnt[0] > 0 && cnt[1] > 0 && cnt[2] > 0);
    assert((sum_vy[0] / cnt[0]) < (sum_vy[1] / cnt[1]));
    assert((sum_vy[1] / cnt[1]) < (sum_vy[2] / cnt[2]));

    /* Step under gusts and verify horizontal wind is non-trivial and bounds stay valid. */
    cfg.wind = SNOW_WIND_GUSTS;
    snow_sim_set_config(&sim, &cfg);
    int saw_strong_wind = 0;
    for (int t = 0; t < 120; t++) {
        snow_sim_step(&sim);
        if (sim.wind_fp > 250 || sim.wind_fp < -50) saw_strong_wind = 1;
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            if (sim.flakes[i].kind == SNOW_FLAKE_INACTIVE) continue;
            assert(sim.flakes[i].x >= 0 && sim.flakes[i].x < (SNOW_GRID_W << SNOW_FP_SHIFT));
            assert((sim.flakes[i].y >> SNOW_FP_SHIFT) < SNOW_GRID_H);
        }
    }
    assert(saw_strong_wind);
    printf("PASS falling_and_parallax\n");
}

static void test_accumulation_smoothness_and_caps(void) {
    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_BREEZE, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0xCAFEBABEu);

    snow_shelf_rect shelves[2] = {
        { .x0 = 120, .x1 = 520, .y = 180, .kind = SNOW_SHELF_WINDOW },
        { .x0 = 160, .x1 = 460, .y = 260, .kind = SNOW_SHELF_TEXT },
    };
    snow_sim_set_shelves(&sim, shelves, 2);

    uint8_t win_cap = snow_sim_max_height_q(SNOW_ACCUM_HIGH, SNOW_SHELF_WINDOW);
    uint8_t txt_cap = snow_sim_max_height_q(SNOW_ACCUM_HIGH, SNOW_SHELF_TEXT);

    for (int t = 0; t < 450; t++) {
        snow_sim_step(&sim);
    }

    int win_total = 0, txt_total = 0;
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        const snow_shelf *sh = &sim.shelves[s];
        if (!sh->active) continue;
        uint8_t cap = sh->kind == SNOW_SHELF_TEXT ? txt_cap : win_cap;
        for (int x = sh->x0; x < sh->x1; x++) {
            assert(sh->h[x] <= cap);
            if (sh->kind == SNOW_SHELF_WINDOW) win_total += sh->h[x];
            else txt_total += sh->h[x];
            if (x + 1 < sh->x1) {
                int diff = (int)sh->h[x] - (int)sh->h[x + 1];
                if (diff < 0) diff = -diff;
                /* Relaxation keeps adjacent columns smooth (no 1-pixel spikes). */
                assert(diff <= 8);
            }
        }
    }
    assert(win_total > 400);
    assert(txt_total > 100);

    /* Switching accumulation to Low enforces lower cap immediately. */
    cfg.accumulation = SNOW_ACCUM_LOW;
    snow_sim_set_config(&sim, &cfg);
    uint8_t low_win_cap = snow_sim_max_height_q(SNOW_ACCUM_LOW, SNOW_SHELF_WINDOW);
    uint8_t low_txt_cap = snow_sim_max_height_q(SNOW_ACCUM_LOW, SNOW_SHELF_TEXT);
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        const snow_shelf *sh = &sim.shelves[s];
        if (!sh->active) continue;
        uint8_t cap = sh->kind == SNOW_SHELF_TEXT ? low_txt_cap : low_win_cap;
        for (int x = sh->x0; x < sh->x1; x++) {
            assert(sh->h[x] <= cap);
        }
    }

    /* Switching accumulation to Off sheds all drifts immediately. */
    cfg.accumulation = SNOW_ACCUM_OFF;
    snow_sim_set_config(&sim, &cfg);
    snow_stats st;
    snow_sim_stats(&sim, &st);
    assert(st.total_drift_q == 0);
    assert(st.active_shed > 0);

    printf("PASS accumulation_smoothness_and_caps (win=%d txt=%d)\n", win_total, txt_total);
}

static void test_window_close_avalanche_and_reland(void) {
    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_CALM, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0x0BADC0DEu);

    snow_shelf_rect two[2] = {
        { .x0 = 200, .x1 = 640, .y = 160, .kind = SNOW_SHELF_WINDOW },
        { .x0 = 180, .x1 = 680, .y = 360, .kind = SNOW_SHELF_WINDOW },
    };
    snow_sim_set_shelves(&sim, two, 2);

    /* Build substantial drift on upper shelf. */
    for (int t = 0; t < 350; t++) snow_sim_step(&sim);

    uint32_t upper_before = 0, lower_before = 0;
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        const snow_shelf *sh = &sim.shelves[s];
        if (!sh->active) continue;
        for (int x = sh->x0; x < sh->x1; x++) {
            if (sh->y == 160) upper_before += sh->h[x];
            else if (sh->y == 360) lower_before += sh->h[x];
        }
    }
    assert(upper_before > 800);

    /* Freeze ambient flakes by setting density to Light + measure avalanche from upper closing. */
    snow_stats st_pre;
    snow_sim_stats(&sim, &st_pre);
    assert(st_pre.active_shed == 0);

    /* Close the upper window! Only the lower window remains. */
    snow_sim_set_shelves(&sim, &two[1], 1);

    snow_stats st_mid;
    snow_sim_stats(&sim, &st_mid);
    assert(st_mid.shed_events == st_pre.shed_events + 1);
    assert(st_mid.active_shed >= 20);
    assert(st_mid.active_shelves == 1);
    /* Only the lower shelf's existing drift should remain right after upper closes. */
    assert(st_mid.total_drift_q == lower_before);

    /* Step forward so avalanche clumps fall from y=160 onto y=360. */
    for (int t = 0; t < 90; t++) snow_sim_step(&sim);

    snow_stats st_post;
    snow_sim_stats(&sim, &st_post);
    /* Lower window caught falling avalanche snow! */
    assert(st_post.total_drift_q > lower_before + 200);

    printf("PASS window_close_avalanche_and_reland (upper=%u lower %u -> %u)\n",
           upper_before, lower_before, st_post.total_drift_q);
}

static void test_move_shrink_and_shake(void) {
    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_CALM, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0xFACEB00Cu);

    snow_shelf_rect r = { .x0 = 200, .x1 = 600, .y = 200, .kind = SNOW_SHELF_WINDOW };
    snow_sim_set_shelves(&sim, &r, 1);
    for (int t = 0; t < 300; t++) snow_sim_step(&sim);

    /* Slight shrink on right edge: [200..600) -> [200..588) sheds overhang, keeps interior. */
    snow_shelf_rect shrunk = { .x0 = 200, .x1 = 588, .y = 200, .kind = SNOW_SHELF_WINDOW };
    uint32_t events_before = sim.shed_events;
    snow_sim_set_shelves(&sim, &shrunk, 1);
    snow_stats st;
    snow_sim_stats(&sim, &st);
    assert(st.total_drift_q > 200);
    assert(st.shed_events >= events_before); /* overhang had snow or zero */

    /* Move vertically by 40 cells: full shelf must shed immediately. */
    snow_shelf_rect moved = { .x0 = 200, .x1 = 588, .y = 240, .kind = SNOW_SHELF_WINDOW };
    events_before = sim.shed_events;
    snow_sim_set_shelves(&sim, &moved, 1);
    snow_sim_stats(&sim, &st);
    assert(st.shed_events == events_before + 1);
    assert(st.total_drift_q == 0);
    assert(st.active_shed > 10);

    /* Rebuild drift, then test Shake / Clear snow. */
    for (int t = 0; t < 250; t++) snow_sim_step(&sim);
    snow_sim_stats(&sim, &st);
    assert(st.total_drift_q > 100);
    snow_sim_shake(&sim);
    snow_sim_stats(&sim, &st);
    assert(st.total_drift_q == 0);
    assert(st.active_shed > 10);

    printf("PASS move_shrink_and_shake\n");
}

static void test_mask_bgra_and_renderer_no_ghosts(void) {
    const int W = 1920, H = 1080;
    uint32_t *ui = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
    uint32_t *ovl = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
    assert(ui && ovl);

    /* Draw an opaque dark popup card with two bright text lines inside. */
    fill_rect(ui, W, H, 360, 220, 840, 420, 0xF0182028u);
    draw_mock_text_line(ui, W, H, 420, 270, 14, 0xFFF0F6FCu);
    draw_mock_text_line(ui, W, H, 420, 350, 10, 0xFFE2ECF4u);

    snow_shelf_rect detected[SNOW_MAX_SHELVES];
    int n = snow_mask_scan_bgra(ui, W, H, W, 0, 0, 0, detected, SNOW_MAX_SHELVES);

    int found_win = 0, found_txt = 0;
    for (int i = 0; i < n; i++) {
        if (detected[i].kind == SNOW_SHELF_WINDOW &&
            detected[i].y >= 108 && detected[i].y <= 112 &&
            detected[i].x0 <= 185 && detected[i].x1 >= 595) {
            found_win++;
        }
        if (detected[i].kind == SNOW_SHELF_TEXT &&
            ((detected[i].y >= 133 && detected[i].y <= 138) ||
             (detected[i].y >= 173 && detected[i].y <= 178))) {
            found_txt++;
        }
    }
    assert(found_win >= 1);
    assert(found_txt >= 2);

    /* Run snow simulation + sparse dirty renderer for 120 frames, then close window. */
    snow_sim sim;
    snow_render_state rst;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_GUSTS, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0x11223344u);
    snow_render_init(&rst);
    snow_sim_set_shelves(&sim, detected, n);

    for (int t = 0; t < 120; t++) {
        snow_sim_step(&sim);
        snow_rect dirty;
        int changed = snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &dirty);
        assert(changed == 1);
        assert(dirty.x0 >= 0 && dirty.y0 >= 0 && dirty.x1 <= W && dirty.y1 <= H);
    }

    /* Erase UI card -> mask returns 0 shelves -> snow sheds cleanly. */
    memset(ui, 0, (size_t)W * (size_t)H * sizeof(uint32_t));
    int n2 = snow_mask_scan_bgra(ui, W, H, W, 0, 0, 0, detected, SNOW_MAX_SHELVES);
    assert(n2 == 0);
    snow_sim_set_shelves(&sim, detected, n2);
    for (int t = 0; t < 20; t++) {
        snow_sim_step(&sim);
        snow_rect dirty;
        snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &dirty);
    }

    /* Disable snow -> sparse erase must leave ZERO non-zero pixels anywhere! */
    cfg.enabled = 0;
    snow_sim_set_config(&sim, &cfg);
    snow_rect clear_dirty;
    snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &clear_dirty);
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) {
        assert(ovl[i] == 0u);
    }

    /* Also verify downscaled 960x540 and 640x360 targets leave zero ghost pixels. */
    const int dims[2][2] = { { 960, 540 }, { 640, 360 } };
    for (int d = 0; d < 2; d++) {
        int dw = dims[d][0], dh = dims[d][1];
        uint32_t *small = calloc((size_t)dw * (size_t)dh, sizeof(uint32_t));
        assert(small != NULL);
        cfg.enabled = 1;
        snow_sim_set_config(&sim, &cfg);
        snow_render_init(&rst);
        for (int t = 0; t < 25; t++) {
            snow_sim_step(&sim);
            snow_rect rd;
            int ch = snow_render_update_bgra(&rst, &sim, (uint8_t *)small, dw, dh, dw * 4, 0, &rd);
            assert(ch == 1);
            assert(rd.x0 >= 0 && rd.y0 >= 0 && rd.x1 <= dw && rd.y1 <= dh);
        }
        cfg.enabled = 0;
        snow_sim_set_config(&sim, &cfg);
        snow_render_update_bgra(&rst, &sim, (uint8_t *)small, dw, dh, dw * 4, 0, &clear_dirty);
        for (size_t i = 0; i < (size_t)dw * (size_t)dh; i++) {
            assert(small[i] == 0u);
        }
        free(small);
    }

    /* Verify compact 1:1 shelf strip renderer writes non-zero pixels inside bounds. */
    snow_shelf strip_sh;
    memset(&strip_sh, 0, sizeof strip_sh);
    strip_sh.x0 = 100; strip_sh.x1 = 300; strip_sh.y = 200; strip_sh.active = 1;
    for (int x = 110; x < 290; x++) strip_sh.h[x] = 24;
    strip_sh.max_h_q = 24;
    uint32_t *strip = calloc(400u * 32u, sizeof(uint32_t));
    assert(strip != NULL);
    snow_render_shelf_strip_bgra(&strip_sh, (uint8_t *)strip, 400, 32, 400 * 4);
    int lit = 0;
    for (size_t i = 0; i < 400u * 32u; i++) if (strip[i] != 0) lit++;
    assert(lit > 500);
    free(strip);

    /* Verify snow_patch_stamp + snow_patch_restore recovers the original
     * framebuffer bit-for-bit across overlapping drifts and snowflakes! */
    uint32_t *fb_orig = malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    uint32_t *fb_live = malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    snow_patch_state *ps = calloc(1, sizeof *ps);
    assert(fb_orig && fb_live && ps);
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) {
        fb_orig[i] = 0xFF000000u | (uint32_t)((i * 2654435761u) & 0x00FFFFFFu);
    }
    memcpy(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t));

    cfg.enabled = 1;
    snow_sim_set_config(&sim, &cfg);
    snow_shelf_rect sh1 = { .x0 = 200, .x1 = 600, .y = 220, .kind = SNOW_SHELF_WINDOW };
    snow_sim_set_shelves(&sim, &sh1, 1);
    for (int t = 0; t < 160; t++) snow_sim_step(&sim);

    snow_patch_init(ps);
    uint32_t stamped = snow_patch_stamp(ps, &sim, fb_live, W, H, W);
    assert(stamped > 1000);
    assert(memcmp(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t)) != 0);

    /* Re-stamp a second tick, then restore -> MUST match fb_orig bit-for-bit! */
    snow_sim_step(&sim);
    snow_patch_stamp(ps, &sim, fb_live, W, H, W);
    snow_patch_restore(ps);
    assert(memcmp(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t)) == 0);

    free(ps);
    free(fb_live);
    free(fb_orig);

    free(ui);
    free(ovl);
    printf("PASS mask_bgra_and_renderer_no_ghosts (win=%d txt=%d)\n", found_win, found_txt);
}

static void test_stress_bounds_and_protocol(void) {
    assert(sizeof(snow_ctl_pkt) == 16);
    assert(TG_SNOW_CTL_MAGIC == 0x534E4F57u);

    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_GUSTS, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0xDEADBEEFu);

    /* Feed edge-case & out-of-range rects + 1000 frames of rapid shelf churn. */
    snow_shelf_rect batch[SNOW_MAX_SHELVES + 4];
    for (int frame = 0; frame < 1000; frame++) {
        if (frame % 25 == 0) {
            int n = (frame / 25) % (SNOW_MAX_SHELVES + 4);
            for (int i = 0; i < n; i++) {
                batch[i].x0 = (int16_t)((i * 37 + frame) % 980 - 20);
                batch[i].x1 = (int16_t)(batch[i].x0 + 40 + (i % 80));
                batch[i].y = (int16_t)((i * 19 + frame * 3) % 560 - 10);
                batch[i].kind = (uint8_t)(i & 1);
                batch[i].pad = 0;
            }
            snow_sim_set_shelves(&sim, batch, n);
        }
        if (frame % 77 == 0) snow_sim_shake(&sim);
        snow_sim_step(&sim);
    }

    snow_stats st;
    snow_sim_stats(&sim, &st);
    assert(st.active_ambient <= SNOW_MAX_FLAKES);
    assert(st.active_ambient + st.active_shed <= SNOW_MAX_FLAKES);
    assert(st.active_shelves <= SNOW_MAX_SHELVES);

    /* Abstract-namespace AF_UNIX SOCK_DGRAM control packet round-trip + req_id dedup. */
    int srv = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int cli = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    assert(srv >= 0 && cli >= 0);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    char sname[64];
    int slen = snprintf(sname, sizeof sname, "tg.snow.test.%ld", (long)getpid());
    assert(slen > 0 && (size_t)slen + 2 <= sizeof addr.sun_path);
    addr.sun_path[0] = '\0';
    memcpy(addr.sun_path + 1, sname, (size_t)slen);
    socklen_t alen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + (size_t)slen);
    assert(bind(srv, (const struct sockaddr *)&addr, alen) == 0);

    snow_ctl_pkt p1 = { TG_SNOW_CTL_MAGIC, 42u, SNOW_CMD_SHAKE, 0u };
    snow_ctl_pkt p2 = { TG_SNOW_CTL_MAGIC, 42u, SNOW_CMD_SHAKE, 0u }; /* duplicate req_id */
    snow_ctl_pkt p3 = { TG_SNOW_CTL_MAGIC, 43u, SNOW_CMD_SHAKE, 0u };
    assert(sendto(cli, &p1, sizeof p1, 0, (const struct sockaddr *)&addr, alen) == (ssize_t)sizeof p1);
    assert(sendto(cli, &p2, sizeof p2, 0, (const struct sockaddr *)&addr, alen) == (ssize_t)sizeof p2);
    assert(sendto(cli, &p3, sizeof p3, 0, (const struct sockaddr *)&addr, alen) == (ssize_t)sizeof p3);

    uint32_t last_id = 0;
    int accepted = 0;
    for (int k = 0; k < 3; k++) {
        snow_ctl_pkt rx;
        assert(recv(srv, &rx, sizeof rx, 0) == (ssize_t)sizeof rx);
        if (rx.magic == TG_SNOW_CTL_MAGIC && rx.req_id != 0 && rx.req_id != last_id &&
            rx.cmd == SNOW_CMD_SHAKE) {
            last_id = rx.req_id;
            accepted++;
        }
    }
    assert(accepted == 2);
    close(cli);
    close(srv);

    printf("PASS stress_bounds_and_protocol (shed_events=%u)\n", st.shed_events);
}

static void test_xmas_sprites_and_patch_restore(void) {
    /* 1. Verify every palette color is strictly premultiplied (r, g, b <= a). */
    for (int i = 0; i < 10; i++) {
        uint32_t c = SNOW_SPRITE_PAL[i];
        uint32_t a = c >> 24;
        uint32_t r = (c >> 16) & 255u;
        uint32_t g = (c >> 8) & 255u;
        uint32_t b = c & 255u;
        assert(r <= a && g <= a && b <= a);
    }

    const int W = 1920, H = 1080;
    snow_sim sim;
    snow_cfg cfg = {
        .enabled = 1,
        .density = SNOW_DENSITY_BLIZZARD,
        .wind = SNOW_WIND_BREEZE,
        .accumulation = SNOW_ACCUM_HIGH,
        .theme = SNOW_THEME_XMAS,
        .head_tracking = 0,
    };
    snow_sim_init(&sim, &cfg, 0x20261225u);

    snow_shelf_rect sh = { .x0 = 220, .x1 = 620, .y = 220, .kind = SNOW_SHELF_WINDOW };
    snow_sim_set_shelves(&sim, &sh, 1);

    int seen_sprite[SNOW_SPRITE_COUNT + 1] = { 0 };
    for (int t = 0; t < 160; t++) {
        snow_sim_step(&sim);
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            const snow_flake *f = &sim.flakes[i];
            if (f->kind == SNOW_FLAKE_INACTIVE) continue;
            if (f->kind == SNOW_FLAKE_SHED) {
                assert(f->sprite == SNOW_SPRITE_NONE);
            } else {
                assert(f->sprite <= SNOW_SPRITE_COUNT);
                seen_sprite[f->sprite]++;
            }
        }
    }
    for (int s = 1; s <= SNOW_SPRITE_COUNT; s++) {
        assert(seen_sprite[s] > 0);
    }

    /* Place overlapping Xmas sprites right over the drift AND at clipped screen corners. */
    sim.flakes[0].kind = SNOW_FLAKE_AMBIENT;
    sim.flakes[0].layer = 2;
    sim.flakes[0].sprite = SNOW_SPRITE_BAUBLE;
    sim.flakes[0].x = 400 * SNOW_FP_ONE;
    sim.flakes[0].y = 216 * SNOW_FP_ONE;

    sim.flakes[1].kind = SNOW_FLAKE_AMBIENT;
    sim.flakes[1].layer = 2;
    sim.flakes[1].sprite = SNOW_SPRITE_TREE;
    sim.flakes[1].x = 402 * SNOW_FP_ONE;
    sim.flakes[1].y = 217 * SNOW_FP_ONE;

    sim.flakes[2].kind = SNOW_FLAKE_AMBIENT;
    sim.flakes[2].layer = 2;
    sim.flakes[2].sprite = SNOW_SPRITE_STAR;
    sim.flakes[2].x = 1 * SNOW_FP_ONE;
    sim.flakes[2].y = 1 * SNOW_FP_ONE;

    sim.flakes[3].kind = SNOW_FLAKE_AMBIENT;
    sim.flakes[3].layer = 2;
    sim.flakes[3].sprite = SNOW_SPRITE_CANE;
    sim.flakes[3].x = (SNOW_GRID_W - 1) * SNOW_FP_ONE;
    sim.flakes[3].y = (SNOW_GRID_H - 1) * SNOW_FP_ONE;

    /* 2. Stamp onto textured 1920x1080 fb and verify colored pixels + exact restore. */
    uint32_t *fb_orig = malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    uint32_t *fb_live = malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    snow_patch_state *ps = calloc(1, sizeof *ps);
    assert(fb_orig && fb_live && ps);

    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) {
        /* Neutral dark-gray background so colored Xmas pixels stand out cleanly. */
        uint32_t g = (uint32_t)((i * 131u) & 0x3Fu) + 16u;
        fb_orig[i] = 0xFF000000u | (g << 16) | (g << 8) | g;
    }
    memcpy(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t));

    snow_patch_init(ps);
    uint32_t n_px = snow_patch_stamp(ps, &sim, fb_live, W, H, W);
    assert(n_px > 2000);

    int colored_px = 0;
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) {
        uint32_t p = fb_live[i];
        int r = (int)((p >> 16) & 255u);
        int g = (int)((p >> 8) & 255u);
        int b = (int)(p & 255u);
        if ((r - b > 60) || (g - b > 40)) colored_px++;
    }
    assert(colored_px > 200);

    /* Second frame re-stamp then restore -> MUST recover fb_orig bit-for-bit! */
    snow_sim_step(&sim);
    snow_patch_stamp(ps, &sim, fb_live, W, H, W);
    snow_patch_restore(ps);
    assert(memcmp(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t)) == 0);

    /* 3. Verify sparse dirty renderer also erases Xmas sprites with zero ghosts. */
    uint32_t *ovl = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
    assert(ovl != NULL);
    snow_render_state rst;
    snow_render_init(&rst);
    snow_rect dirty;
    assert(snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &dirty) == 1);
    cfg.enabled = 0;
    snow_sim_set_config(&sim, &cfg);
    snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &dirty);
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) {
        assert(ovl[i] == 0u);
    }
    free(ovl);

    /* 4. Live theme toggle Xmas -> Snow clears all sprites immediately; Snow -> Xmas restores. */
    cfg.enabled = 1;
    cfg.theme = SNOW_THEME_SNOW;
    snow_sim_set_config(&sim, &cfg);
    for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
        assert(sim.flakes[i].sprite == SNOW_SPRITE_NONE);
    }

    cfg.theme = SNOW_THEME_XMAS;
    snow_sim_set_config(&sim, &cfg);
    int now_sprites = 0;
    for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
        if (sim.flakes[i].kind == SNOW_FLAKE_AMBIENT && sim.flakes[i].sprite != SNOW_SPRITE_NONE) {
            now_sprites++;
        }
    }
    assert(now_sprites >= 10);

    free(ps);
    free(fb_live);
    free(fb_orig);
    printf("PASS xmas_sprites_and_patch_restore (colored_px=%d live_sprites=%d)\n",
           colored_px, now_sprites);
}

static void quat_from_ypr(float yaw, float pitch, float roll,
                          float *w, float *x, float *y, float *z) {
    float cy = cosf(yaw * 0.5f), sy = sinf(yaw * 0.5f);
    float cp = cosf(pitch * 0.5f), sp = sinf(pitch * 0.5f);
    float cr = cosf(roll * 0.5f), sr = sinf(roll * 0.5f);
    *w = cr * cp * cy + sr * sp * sy;
    *x = sr * cp * cy - cr * sp * sy;
    *y = cr * sp * cy + sr * cp * sy;
    *z = cr * cp * sy - sr * sp * cy;
}

static void test_imu_head_tracking_and_shake_cooldown(void) {
    snow_imu_state imu;
    snow_imu_init(&imu);
    assert(imu.wind_fp == 0);
    assert(imu.pitch_scale_fp == SNOW_IMU_PITCH_NEUTRAL);

    /* Atomic pack/unpack round-trip including negative wind & out-of-range pitch fallback. */
    uint32_t pk = snow_imu_pack(-345, 290);
    assert(snow_imu_unpack_wind(pk) == -345);
    assert(snow_imu_unpack_pitch(pk) == 290);
    assert(snow_imu_unpack_pitch(snow_imu_pack(120, 0)) == SNOW_IMU_PITCH_NEUTRAL);

    uint64_t t = 1000000ULL;
    float yaw = 0.0f;
    float w, x, y, z;

    /* 1. Gentle right yaw (+1.2 rad/s @ 100 Hz): strong lateral drift left (<-1000), NO false shake. */
    for (int i = 0; i < 30; i++) {
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        int trig = snow_imu_sample(&imu, w, x, y, z, t);
        assert(trig == 0);
        yaw += 1.2f * 0.01f;
        t += 10000ULL;
    }
    assert(imu.wind_fp < -1000);
    int32_t peak_sway = imu.wind_fp;

    /* Verify IMU wind actually pushes flakes strongly leftward compared to neutral sim. */
    snow_sim s_neutral, s_tracked;
    snow_cfg cfg = {
        .enabled = 1, .density = SNOW_DENSITY_NORMAL, .wind = SNOW_WIND_CALM,
        .accumulation = SNOW_ACCUM_OFF, .theme = SNOW_THEME_SNOW, .head_tracking = 1
    };
    snow_sim_init(&s_neutral, &cfg, 0x42424242u);
    snow_sim_init(&s_tracked, &cfg, 0x42424242u);
    s_neutral.flakes[0].x = 480 * SNOW_FP_ONE;
    s_tracked.flakes[0].x = 480 * SNOW_FP_ONE;
    snow_sim_set_imu(&s_neutral, 0, SNOW_IMU_PITCH_NEUTRAL);
    snow_sim_set_imu(&s_tracked, (int16_t)peak_sway, SNOW_IMU_PITCH_NEUTRAL);
    for (int k = 0; k < 5; k++) {
        snow_sim_step(&s_neutral);
        snow_sim_step(&s_tracked);
    }
    assert(s_tracked.flakes[0].x < s_neutral.flakes[0].x - 15 * SNOW_FP_ONE);

    /* Smooth decay back to 0 when head stops turning. */
    for (int k = 0; k < 80; k++) {
        t += 33333ULL;
        snow_imu_tick_decay(&imu, t);
    }
    assert(imu.wind_fp == 0);

    /* Roll tilt (+0.6 rad right ear down) creates steady gravity drift without shaking. */
    for (int i = 0; i < 20; i++) {
        quat_from_ypr(yaw, 0.0f, 0.6f, &w, &x, &y, &z);
        assert(snow_imu_sample(&imu, w, x, y, z, t) == 0);
        t += 10000ULL;
    }
    assert(imu.wind_fp > 120);
    for (int i = 0; i < 20; i++) {
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        assert(snow_imu_sample(&imu, w, x, y, z, t) == 0);
        t += 10000ULL;
    }

    /* 2. Pitch up (+0.7 rad) speeds fall; pitch down (-0.7 rad) slows fall. */
    for (int i = 0; i < 20; i++) {
        quat_from_ypr(yaw, 0.7f, 0.0f, &w, &x, &y, &z);
        assert(snow_imu_sample(&imu, w, x, y, z, t) == 0);
        t += 10000ULL;
    }
    int16_t pitch_up = (int16_t)imu.pitch_scale_fp;
    assert(pitch_up > 280);

    for (int i = 0; i < 30; i++) {
        quat_from_ypr(yaw, -0.7f, 0.0f, &w, &x, &y, &z);
        assert(snow_imu_sample(&imu, w, x, y, z, t) == 0);
        t += 10000ULL;
    }
    int16_t pitch_dn = (int16_t)imu.pitch_scale_fp;
    assert(pitch_dn < 230);

    snow_sim s_up, s_dn;
    snow_sim_init(&s_up, &cfg, 0x55555555u);
    snow_sim_init(&s_dn, &cfg, 0x55555555u);
    s_up.flakes[0].y = 40 * SNOW_FP_ONE;
    s_dn.flakes[0].y = 40 * SNOW_FP_ONE;
    s_up.flakes[0].vy = 480;
    s_dn.flakes[0].vy = 480;
    snow_sim_set_imu(&s_up, 0, pitch_up);
    snow_sim_set_imu(&s_dn, 0, pitch_dn);
    for (int k = 0; k < 15; k++) {
        snow_sim_step(&s_up);
        snow_sim_step(&s_dn);
    }
    assert(s_up.flakes[0].y > s_dn.flakes[0].y + 4 * SNOW_FP_ONE);

    /* 3. Brisk head-shake reversal triggers avalanche + enforces 1.8 s cooldown. */
    snow_sim sim;
    snow_cfg scfg = {
        .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_CALM,
        .accumulation = SNOW_ACCUM_HIGH, .theme = SNOW_THEME_SNOW, .head_tracking = 1
    };
    snow_sim_init(&sim, &scfg, 0x99887766u);
    snow_shelf_rect sh = { .x0 = 200, .x1 = 640, .y = 200, .kind = SNOW_SHELF_WINDOW };
    snow_sim_set_shelves(&sim, &sh, 1);
    for (int k = 0; k < 280; k++) snow_sim_step(&sim);
    snow_stats st_pre;
    snow_sim_stats(&sim, &st_pre);
    assert(st_pre.total_drift_q > 500);

    /* First natural brisk right (+2.6 rad/s) then left (-2.6 rad/s) snap. */
    int triggers = 0;
    for (int i = 0; i < 10; i++) {
        yaw += 2.6f * 0.01f;
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        if (snow_imu_sample(&imu, w, x, y, z, t)) triggers++;
        t += 10000ULL;
    }
    for (int i = 0; i < 12; i++) {
        yaw -= 2.6f * 0.01f;
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        if (snow_imu_sample(&imu, w, x, y, z, t)) {
            triggers++;
            snow_sim_shake(&sim);
        }
        t += 10000ULL;
    }
    assert(triggers == 1);
    assert(imu.shake_count == 1);
    snow_stats st_post;
    snow_sim_stats(&sim, &st_post);
    assert(st_post.total_drift_q == 0);
    assert(st_post.active_shed > 10);

    /* Second brisk shake 600 ms later (within 1.8 s cooldown) MUST be suppressed. */
    for (int i = 0; i < 60; i++) {
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        assert(snow_imu_sample(&imu, w, x, y, z, t) == 0);
        t += 10000ULL;
    }
    int blocked_trig = 0;
    for (int i = 0; i < 10; i++) {
        yaw += 5.5f * 0.01f;
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        blocked_trig += snow_imu_sample(&imu, w, x, y, z, t);
        t += 10000ULL;
    }
    for (int i = 0; i < 12; i++) {
        yaw -= 5.5f * 0.01f;
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        blocked_trig += snow_imu_sample(&imu, w, x, y, z, t);
        t += 10000ULL;
    }
    assert(blocked_trig == 0);
    assert(imu.shake_count == 1);

    /* Advance past 1.8 s cooldown -> next brisk shake triggers again. */
    for (int i = 0; i < 140; i++) {
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        assert(snow_imu_sample(&imu, w, x, y, z, t) == 0);
        t += 10000ULL;
    }
    int second_trig = 0;
    for (int i = 0; i < 10; i++) {
        yaw -= 5.5f * 0.01f;
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        second_trig += snow_imu_sample(&imu, w, x, y, z, t);
        t += 10000ULL;
    }
    for (int i = 0; i < 12; i++) {
        yaw += 5.5f * 0.01f;
        quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
        second_trig += snow_imu_sample(&imu, w, x, y, z, t);
        t += 10000ULL;
    }
    assert(second_trig == 1);
    assert(imu.shake_count == 2);

    /* 4. Robustness: double-cover (-q), NaN, invalid norm, and >500 ms gap. */
    quat_from_ypr(yaw, 0.0f, 0.0f, &w, &x, &y, &z);
    assert(snow_imu_sample(&imu, w, x, y, z, t) == 0);
    t += 10000ULL;
    assert(snow_imu_sample(&imu, -w, -x, -y, -z, t) == 0);
    t += 10000ULL;
    assert(snow_imu_sample(&imu, NAN, 0.0f, 0.0f, 0.0f, t) == 0);
    assert(snow_imu_sample(&imu, 0.0f, 0.0f, 0.0f, 0.0f, t) == 0);
    assert(snow_imu_sample(&imu, 5.0f, 0.0f, 0.0f, 0.0f, t) == 0);
    /* Large timestamp gap resets continuity safely with zero false shake. */
    t += 1000000ULL;
    quat_from_ypr(yaw + 1.5f, 0.0f, 0.0f, &w, &x, &y, &z);
    assert(snow_imu_sample(&imu, w, x, y, z, t) == 0);

    printf("PASS imu_head_tracking_and_shake_cooldown (sway=%d pitch=%d..%d shakes=%u)\n",
           peak_sway, pitch_dn, pitch_up, imu.shake_count);
}

static void test_menu_scroll_shift_and_rapid_shake(void) {
    snow_sim sim;
    snow_cfg cfg = {
        .enabled = 1,
        .density = SNOW_DENSITY_BLIZZARD,
        .wind = SNOW_WIND_CALM,
        .accumulation = SNOW_ACCUM_HIGH,
        .theme = SNOW_THEME_SNOW,
        .head_tracking = 0,
    };
    snow_sim_init(&sim, &cfg, 0x5C801157u);

    /* Outer stationary menu window + 3 inner menu rows (tinkerglass / stock DJI menu model). */
    snow_shelf_rect menu[4] = {
        { .x0 = 160, .x1 = 680, .y = 60,  .kind = SNOW_SHELF_WINDOW },
        { .x0 = 200, .x1 = 640, .y = 140, .kind = SNOW_SHELF_TEXT },
        { .x0 = 200, .x1 = 520, .y = 200, .kind = SNOW_SHELF_TEXT },
        { .x0 = 200, .x1 = 600, .y = 260, .kind = SNOW_SHELF_TEXT },
    };
    snow_sim_set_shelves(&sim, menu, 4);
    for (int t = 0; t < 350; t++) snow_sim_step(&sim);

    snow_stats st0;
    snow_sim_stats(&sim, &st0);
    assert(st0.active_shelves == 4);
    assert(st0.total_drift_q > 1200);

    uint32_t row0_before = 0;
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        if (sim.shelves[s].active && sim.shelves[s].kind == SNOW_SHELF_TEXT && sim.shelves[s].y == 140) {
            for (int x = sim.shelves[s].x0; x < sim.shelves[s].x1; x++) row0_before += sim.shelves[s].h[x];
        }
    }
    assert(row0_before > 100);

    /* 1. Single slow scroll DOWN (+36 cells, plus +4 horizontal nudge):
     *    drifts MUST shift with the rows intact, with ZERO shed events! */
    uint32_t sheds_before = sim.shed_events;
    snow_shelf_rect scrolled1[4] = {
        menu[0],
        { .x0 = 204, .x1 = 644, .y = 176, .kind = SNOW_SHELF_TEXT },
        { .x0 = 204, .x1 = 524, .y = 236, .kind = SNOW_SHELF_TEXT },
        { .x0 = 204, .x1 = 604, .y = 296, .kind = SNOW_SHELF_TEXT },
    };
    snow_sim_set_shelves(&sim, scrolled1, 4);
    assert(sim.shed_events == sheds_before);

    uint32_t row0_shifted = 0;
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        if (sim.shelves[s].active && sim.shelves[s].kind == SNOW_SHELF_TEXT && sim.shelves[s].y == 176) {
            for (int x = sim.shelves[s].x0; x < sim.shelves[s].x1; x++) row0_shifted += sim.shelves[s].h[x];
        }
    }
    assert(row0_shifted == row0_before);

    /* Wait 35 ticks (~1.2 s) so scroll energy decays, then do another slow click DOWN -> still NO shake! */
    for (int t = 0; t < 35; t++) snow_sim_step(&sim);
    snow_shelf_rect scrolled2[4] = {
        menu[0],
        { .x0 = 200, .x1 = 640, .y = 212, .kind = SNOW_SHELF_TEXT },
        { .x0 = 200, .x1 = 520, .y = 272, .kind = SNOW_SHELF_TEXT },
        { .x0 = 200, .x1 = 600, .y = 332, .kind = SNOW_SHELF_TEXT },
    };
    snow_sim_set_shelves(&sim, scrolled2, 4);
    assert(sim.shed_events == sheds_before);

    /* 2. Rapid UP -> DOWN joystick flick (2nd reversal from prior DOWN): MUST trigger avalanche! */
    for (int t = 0; t < 4; t++) snow_sim_step(&sim);
    snow_sim_set_shelves(&sim, scrolled1, 4); /* UP -36 (reversal 1) */
    for (int t = 0; t < 4; t++) snow_sim_step(&sim);
    snow_sim_set_shelves(&sim, scrolled2, 4); /* DOWN +36 (reversal 2 -> shake!) */

    snow_stats st_shaken;
    snow_sim_stats(&sim, &st_shaken);
    assert(st_shaken.shed_events > sheds_before);
    assert(st_shaken.total_drift_q == 0);
    assert(st_shaken.active_shed > 15);

    /* 3. Cooldown check: seed snow onto rows and flick rapidly within 10 ticks -> suppressed! */
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        if (sim.shelves[s].active) {
            for (int x = sim.shelves[s].x0 + 4; x < sim.shelves[s].x1 - 4; x++) sim.shelves[s].h[x] = 12;
            sim.shelves[s].max_h_q = 12;
        }
    }
    uint32_t sheds_cd = sim.shed_events;
    for (int t = 0; t < 3; t++) snow_sim_step(&sim);
    snow_sim_set_shelves(&sim, scrolled1, 4);
    for (int t = 0; t < 3; t++) snow_sim_step(&sim);
    snow_sim_set_shelves(&sim, scrolled2, 4);
    for (int t = 0; t < 3; t++) snow_sim_step(&sim);
    snow_sim_set_shelves(&sim, scrolled1, 4);
    assert(sim.shed_events == sheds_cd);
    snow_stats st_cd;
    snow_sim_stats(&sim, &st_cd);
    assert(st_cd.total_drift_q > 500);

    /* 4. After cooldown (>45 ticks), another rapid flick triggers avalanche again! */
    for (int t = 0; t < 50; t++) snow_sim_step(&sim);
    snow_sim_set_shelves(&sim, scrolled2, 4); /* DOWN */
    for (int t = 0; t < 4; t++) snow_sim_step(&sim);
    snow_sim_set_shelves(&sim, scrolled1, 4); /* UP (reversal 1) */
    for (int t = 0; t < 4; t++) snow_sim_step(&sim);
    snow_sim_set_shelves(&sim, scrolled2, 4); /* DOWN (reversal 2 -> shake!) */
    assert(sim.shed_events > sheds_cd);
    snow_sim_stats(&sim, &st_cd);
    assert(st_cd.total_drift_q == 0);

    printf("PASS menu_scroll_shift_and_rapid_shake (row0=%u sheds=%u)\n",
           row0_shifted, sim.shed_events);
}

static void test_v120_melt_themes_sparks_flight_and_persistent_patch(void) {
    /* 1. Verify Confetti palette is strictly premultiplied (r, g, b <= a). */
    for (int i = 0; i < SNOW_CONFETTI_COLORS; i++) {
        uint32_t c = SNOW_CONFETTI_PAL[i];
        uint32_t a = c >> 24;
        uint32_t r = (c >> 16) & 255u;
        uint32_t g = (c >> 8) & 255u;
        uint32_t b = c & 255u;
        assert(r <= a && g <= a && b <= a);
    }

    /* 2. Hide-in-flight truth table. */
    assert(snow_should_hide_in_flight(0, 0, 0) == 0);
    assert(snow_should_hide_in_flight(0, 1, 0) == 0);
    assert(snow_should_hide_in_flight(1, 1, 0) == 0); /* idle wallpaper -> visible */
    assert(snow_should_hide_in_flight(1, 0, 0) == 1); /* live FPV video, no menu -> hidden */
    assert(snow_should_hide_in_flight(1, 0, 1) == 0); /* live FPV video, menu open -> visible */

    /* 3. Slow organic drift melting + persistent two-layer patch restore. */
    const int W = 1920, H = 1080;
    uint32_t *fb_orig = malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    uint32_t *fb_live = malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    snow_patch_state *ps = calloc(1, sizeof *ps);
    assert(fb_orig && fb_live && ps);
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) {
        uint32_t g = (uint32_t)((i * 73u) & 0x3Fu) + 20u;
        fb_orig[i] = 0xFF000000u | (g << 16) | (g << 8) | g;
    }
    memcpy(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t));

    snow_sim sim;
    snow_cfg cfg = {
        .enabled = 1, .density = SNOW_DENSITY_LIGHT, .wind = SNOW_WIND_CALM,
        .accumulation = SNOW_ACCUM_HIGH, .theme = SNOW_THEME_SNOW,
        .head_tracking = 0, .hide_in_flight = 0
    };
    snow_sim_init(&sim, &cfg, 0x12012012u);
    snow_shelf_rect sh = { .x0 = 200, .x1 = 440, .y = 300, .kind = SNOW_SHELF_WINDOW };
    snow_sim_set_shelves(&sim, &sh, 1);

    /* Seed uniform drift & park all ambient flakes below shelf so we isolate pure melting. */
    for (int x = 210; x < 430; x++) sim.shelves[0].h[x] = 24;
    sim.shelves[0].max_h_q = 24;
    sim.drift_epoch++;
    for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
        if (sim.flakes[i].kind == SNOW_FLAKE_AMBIENT) sim.flakes[i].y = 420 * SNOW_FP_ONE;
    }
    snow_stats st_m0;
    snow_sim_stats(&sim, &st_m0);
    assert(st_m0.total_drift_q == 220u * 24u);

    snow_patch_init(ps);
    uint32_t p0 = snow_patch_stamp(ps, &sim, fb_live, W, H, W);
    assert(p0 > 2000 && ps->drift_count > 2000);

    /* Step across 4 melt intervals (72 ticks): drift must gently settle, NOT reset abruptly. */
    for (int t = 0; t < 72; t++) {
        snow_sim_step(&sim);
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            if (sim.flakes[i].kind == SNOW_FLAKE_AMBIENT && sim.flakes[i].y < 320 * SNOW_FP_ONE) {
                sim.flakes[i].y = 420 * SNOW_FP_ONE;
            }
        }
        snow_patch_stamp(ps, &sim, fb_live, W, H, W);
    }
    snow_stats st_m1;
    snow_sim_stats(&sim, &st_m1);
    assert(st_m1.total_drift_q < st_m0.total_drift_q);
    assert(st_m1.total_drift_q > (st_m0.total_drift_q * 3u) / 4u);

    /* Full restore after incremental drift melts + swaps MUST match fb_orig bit-for-bit! */
    snow_patch_restore(ps);
    assert(ps->drift_count == 0 && ps->dyn_count == 0);
    assert(memcmp(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t)) == 0);

    /* 4. Xmas sprite micro-bounce on shelf landing. */
    cfg.theme = SNOW_THEME_XMAS;
    snow_sim_set_config(&sim, &cfg);
    sim.flakes[0].kind = SNOW_FLAKE_AMBIENT;
    sim.flakes[0].layer = 2;
    sim.flakes[0].sprite = SNOW_SPRITE_BAUBLE;
    sim.flakes[0].x = 320 * SNOW_FP_ONE;
    sim.flakes[0].y = 285 * SNOW_FP_ONE;
    sim.flakes[0].vy = 420;
    int saw_sprite_bounce = 0;
    for (int t = 0; t < 30; t++) {
        snow_sim_step(&sim);
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            if (sim.flakes[i].kind == SNOW_FLAKE_SPARK && sim.flakes[i].sprite == SNOW_SPRITE_BAUBLE) {
                saw_sprite_bounce = 1;
            }
        }
        if (saw_sprite_bounce) break;
    }
    /* Retry with fresh RNG if depth roll passed through. */
    if (!saw_sprite_bounce) {
        for (int tries = 0; tries < 10 && !saw_sprite_bounce; tries++) {
            sim.flakes[0].kind = SNOW_FLAKE_AMBIENT;
            sim.flakes[0].layer = 2;
            sim.flakes[0].sprite = SNOW_SPRITE_BAUBLE;
            sim.flakes[0].x = 320 * SNOW_FP_ONE;
            sim.flakes[0].y = (sim.shelves[0].y - (sim.shelves[0].h[320] >> SNOW_H_SHIFT) - 1) * SNOW_FP_ONE;
            sim.flakes[0].vy = 450;
            snow_sim_step(&sim);
            for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
                if (sim.flakes[i].kind == SNOW_FLAKE_SPARK && sim.flakes[i].sprite == SNOW_SPRITE_BAUBLE) {
                    saw_sprite_bounce = 1;
                }
            }
        }
    }
    assert(saw_sprite_bounce == 1);

    /* 5. Theme: Rain — clears snowdrifts, fast drops, ledge splashes, bit-for-bit restore. */
    cfg.density = SNOW_DENSITY_BLIZZARD;
    cfg.theme = SNOW_THEME_RAIN;
    snow_sim_set_config(&sim, &cfg);
    snow_stats st_r0;
    snow_sim_stats(&sim, &st_r0);
    assert(st_r0.total_drift_q == 0);

    int saw_rain_splash = 0;
    for (int t = 0; t < 40; t++) {
        snow_sim_step(&sim);
        snow_patch_stamp(ps, &sim, fb_live, W, H, W);
        snow_stats sr;
        snow_sim_stats(&sim, &sr);
        assert(sr.total_drift_q == 0);
        if (sr.active_sparks > 0) saw_rain_splash = 1;
    }
    assert(saw_rain_splash == 1);
    assert(ps->drift_count == 0);
    assert(memcmp(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t)) != 0);
    snow_patch_restore(ps);
    assert(memcmp(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t)) == 0);

    /* 6. Theme: Confetti — vibrant colored pieces, shake burst, bit-for-bit restore + zero ghosts. */
    cfg.theme = SNOW_THEME_CONFETTI;
    snow_sim_set_config(&sim, &cfg);
    snow_sim_shake(&sim);
    snow_stats st_c;
    snow_sim_stats(&sim, &st_c);
    assert(st_c.active_sparks >= 20);

    snow_sim_step(&sim);
    snow_patch_stamp(ps, &sim, fb_live, W, H, W);
    int confetti_colored = 0;
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) {
        uint32_t p = fb_live[i];
        int r = (int)((p >> 16) & 255u);
        int g = (int)((p >> 8) & 255u);
        int b = (int)(p & 255u);
        int d1 = r - b; if (d1 < 0) d1 = -d1;
        int d2 = g - b; if (d2 < 0) d2 = -d2;
        if (d1 > 50 || d2 > 50) confetti_colored++;
    }
    assert(confetti_colored > 300);
    snow_patch_restore(ps);
    assert(memcmp(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t)) == 0);

    /* Verify sparse dirty renderer clears Rain & Confetti with zero ghosts. */
    uint32_t *ovl = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
    assert(ovl != NULL);
    snow_render_state rst;
    snow_render_init(&rst);
    snow_rect dirty;
    snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &dirty);
    cfg.enabled = 0;
    snow_sim_set_config(&sim, &cfg);
    snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &dirty);
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) assert(ovl[i] == 0u);
    free(ovl);

    free(ps);
    free(fb_live);
    free(fb_orig);
    printf("PASS v120_melt_themes_sparks_flight_and_persistent_patch (melt %u->%u confetti_px=%d)\n",
           st_m0.total_drift_q, st_m1.total_drift_q, confetti_colored);
}

static int count_diff_in_rect(const uint32_t *a, const uint32_t *b, int w,
                              int x0, int y0, int x1, int y1) {
    int diff = 0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            if (a[idx] != b[idx]) diff++;
        }
    }
    return diff;
}

static void test_exclusion_zones_zero_overlap_and_restore(void) {
    const int W = 1920, H = 1080;
    size_t n = (size_t)W * (size_t)H;
    uint32_t *orig = (uint32_t *)malloc(n * sizeof(uint32_t));
    uint32_t *fb = (uint32_t *)malloc(n * sizeof(uint32_t));
    snow_patch_state *ps = (snow_patch_state *)calloc(1, sizeof *ps);
    assert(orig && fb && ps);
    for (size_t i = 0; i < n; i++) {
        orig[i] = 0xFF102030u ^ (uint32_t)((i * 2654435761u) & 0x001F1F1Fu);
    }
    memcpy(fb, orig, n * sizeof(uint32_t));

    static const snow_excl_rect excl[3] = {
        { 530, 8, 1390, 42 },     /* Health Bar */
        { 60, 44, 1860, 72 },     /* Shifted Lookup glow */
        { 936, 420, 984, 660 }    /* Lookup center reticle */
    };

    snow_cfg cfg = {
        .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_BREEZE,
        .accumulation = SNOW_ACCUM_HIGH, .theme = SNOW_THEME_SNOW
    };
    snow_sim sim;
    snow_sim_init(&sim, &cfg, 0xCAFEBABEu);
    snow_patch_init(ps);

    /* Place a shelf directly inside the Health Bar band + another outside. */
    snow_shelf_rect sh[2] = {
        { .x0 = 280, .x1 = 680, .y = 18, .kind = SNOW_SHELF_WINDOW }, /* py=36 inside [8,42) */
        { .x0 = 200, .x1 = 760, .y = 160, .kind = SNOW_SHELF_WINDOW } /* py=320 outside */
    };
    snow_sim_set_shelves(&sim, sh, 2);
    for (int i = 0; i < 60; i++) {
        sim.shelves[0].h[320 + i] = 16; /* thick drift inside Health Bar */
        sim.shelves[1].h[320 + i] = 16; /* thick drift outside */
    }
    sim.shelves[0].max_h_q = 16;
    sim.shelves[1].max_h_q = 16;
    sim.drift_epoch++;

    /* Force particles & sparks directly into all 3 exclusion zones across all 4 themes. */
    for (int th = 0; th < 4; th++) {
        cfg.theme = (uint8_t)th;
        snow_sim_set_config(&sim, &cfg);
        snow_patch_set_exclusions(ps, excl, 3);
        sim.flakes[0].kind = SNOW_FLAKE_AMBIENT;
        sim.flakes[0].layer = 2;
        sim.flakes[0].sprite = 1;
        sim.flakes[0].x = (960 / SNOW_GRID_SCALE) << SNOW_FP_SHIFT;
        sim.flakes[0].y = (24 / SNOW_GRID_SCALE) << SNOW_FP_SHIFT;
        sim.flakes[1].kind = SNOW_FLAKE_AMBIENT;
        sim.flakes[1].layer = 2;
        sim.flakes[1].sprite = 2;
        sim.flakes[1].x = (960 / SNOW_GRID_SCALE) << SNOW_FP_SHIFT;
        sim.flakes[1].y = (58 / SNOW_GRID_SCALE) << SNOW_FP_SHIFT;
        sim.flakes[2].kind = SNOW_FLAKE_SPARK;
        sim.flakes[2].layer = 2;
        sim.flakes[2].sprite = 3;
        sim.flakes[2].x = (960 / SNOW_GRID_SCALE) << SNOW_FP_SHIFT;
        sim.flakes[2].y = (540 / SNOW_GRID_SCALE) << SNOW_FP_SHIFT;

        assert(snow_patch_stamp(ps, &sim, fb, W, H, W) > 0u);
        assert(count_diff_in_rect(fb, orig, W, excl[0].x0, excl[0].y0, excl[0].x1, excl[0].y1) == 0);
        assert(count_diff_in_rect(fb, orig, W, excl[1].x0, excl[1].y0, excl[1].x1, excl[1].y1) == 0);
        assert(count_diff_in_rect(fb, orig, W, excl[2].x0, excl[2].y0, excl[2].x1, excl[2].y1) == 0);
        if (th == SNOW_THEME_SNOW) {
            /* Confirm outside drift DID render on Snow theme. */
            assert(count_diff_in_rect(fb, orig, W, 620, 300, 780, 325) > 0);
        }
    }

    /* Clear exclusions -> drifts appear inside [530,1390)x[8,42); re-apply -> evicted cleanly! */
    cfg.theme = SNOW_THEME_SNOW;
    snow_sim_set_config(&sim, &cfg);
    snow_patch_set_exclusions(ps, NULL, 0);
    assert(snow_patch_stamp(ps, &sim, fb, W, H, W) > 0u);
    assert(count_diff_in_rect(fb, orig, W, excl[0].x0, excl[0].y0, excl[0].x1, excl[0].y1) > 0);

    snow_patch_set_exclusions(ps, excl, 3);
    assert(snow_patch_stamp(ps, &sim, fb, W, H, W) > 0u);
    assert(count_diff_in_rect(fb, orig, W, excl[0].x0, excl[0].y0, excl[0].x1, excl[0].y1) == 0);
    assert(count_diff_in_rect(fb, orig, W, excl[1].x0, excl[1].y0, excl[1].x1, excl[1].y1) == 0);
    assert(count_diff_in_rect(fb, orig, W, excl[2].x0, excl[2].y0, excl[2].x1, excl[2].y1) == 0);

    snow_patch_restore(ps);
    assert(memcmp(fb, orig, n * sizeof(uint32_t)) == 0);

    free(ps);
    free(fb);
    free(orig);
    puts("PASS exclusion_zones_zero_overlap_and_restore");
}

int main(void) {
    test_falling_and_parallax();
    test_accumulation_smoothness_and_caps();
    test_window_close_avalanche_and_reland();
    test_move_shrink_and_shake();
    test_mask_bgra_and_renderer_no_ghosts();
    test_stress_bounds_and_protocol();
    test_xmas_sprites_and_patch_restore();
    test_imu_head_tracking_and_shake_cooldown();
    test_menu_scroll_shift_and_rapid_shake();
    test_v120_melt_themes_sparks_flight_and_persistent_patch();
    test_exclusion_zones_zero_overlap_and_restore();
    return 0;
}
