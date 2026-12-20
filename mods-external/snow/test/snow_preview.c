/*
 * snow_preview.c — renders a 3-phase host preview sequence (PPM frames) showing:
 *   Phase 1: Snow falls and accumulates on an upper tg_ui popup window, its
 *            internal text lines, and a lower OSD status card.
 *   Phase 2: Upper popup closes -> snowdrifts on the window and its text lines
 *            instantaneously shear off into a tumbling avalanche.
 *   Phase 3: Falling avalanche clumps re-land and swell the lower OSD card
 *            while the rest drifts off-screen.
 *
 * Uses the REAL snow_mask_scan_bgra + snow_sim + snow_render_composite_argb
 * pipeline on a 1920x1080 UI canvas downsampled cleanly to 960x540 PPM output.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../snow_mask.h"
#include "../snow_render.h"
#include "../snow_sim.h"

#define UI_W 1920
#define UI_H 1080
#define OUT_W 960
#define OUT_H 540

/* Compact 5x7 uppercase + digit + punctuation font for mock goggles UI. */
typedef struct { char ch; uint8_t r[7]; } glyph5x7;
static const glyph5x7 FONT[] = {
    { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
    { 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'D', { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C } },
    { 'E', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F } },
    { 'F', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 } },
    { 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F } },
    { 'H', { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'I', { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { 'K', { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 } },
    { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
    { 'M', { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 } },
    { 'N', { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 } },
    { 'O', { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
    { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
    { 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } },
    { 'T', { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
    { 'U', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'V', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 } },
    { 'W', { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 } },
    { 'Y', { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 } },
    { 'Z', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } },
    { '0', { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E } },
    { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { '2', { 0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F } },
    { '3', { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E } },
    { '4', { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 } },
    { '5', { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
    { '6', { 0x0E, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x0E } },
    { '8', { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E } },
    { ':', { 0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00 } },
    { '.', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C } },
    { '-', { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 } },
    { '/', { 0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10 } },
    { ' ', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
};

static const uint8_t *find_glyph(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    for (size_t i = 0; i < sizeof FONT / sizeof FONT[0]; i++) {
        if (FONT[i].ch == c) return FONT[i].r;
    }
    return FONT[sizeof FONT / sizeof FONT[0] - 1].r;
}

static void draw_rounded_box(uint32_t *buf, int w, int h, int x0, int y0, int rw, int rh,
                             int r, uint32_t fill, uint32_t border) {
    for (int y = 0; y < rh; y++) {
        int py = y0 + y;
        if (py < 0 || py >= h) continue;
        for (int x = 0; x < rw; x++) {
            int px = x0 + x;
            if (px < 0 || px >= w) continue;
            int dx = 0, dy = 0;
            if (x < r && y < r) { dx = r - x; dy = r - y; }
            else if (x >= rw - r && y < r) { dx = x - (rw - 1 - r); dy = r - y; }
            else if (x < r && y >= rh - r) { dx = r - x; dy = y - (rh - 1 - r); }
            else if (x >= rw - r && y >= rh - r) { dx = x - (rw - 1 - r); dy = y - (rh - 1 - r); }
            int d2 = dx * dx + dy * dy;
            if (d2 > r * r) continue;
            int is_border = (x < 3 || y < 3 || x >= rw - 3 || y >= rh - 3 || d2 >= (r - 3) * (r - 3));
            buf[(size_t)py * (size_t)w + (size_t)px] = is_border ? border : fill;
        }
    }
}

static void draw_text(uint32_t *buf, int w, int h, int x0, int y0, int scale,
                      const char *s, uint32_t color) {
    int cx = x0;
    for (; *s; s++) {
        const uint8_t *g = find_glyph(*s);
        for (int row = 0; row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if (!(g[row] & (1u << (4 - col)))) continue;
                for (int sy = 0; sy < scale; sy++) {
                    int py = y0 + row * scale + sy;
                    if (py < 0 || py >= h) continue;
                    for (int sx = 0; sx < scale; sx++) {
                        int px = cx + col * scale + sx;
                        if (px < 0 || px >= w) continue;
                        buf[(size_t)py * (size_t)w + (size_t)px] = color;
                    }
                }
            }
        }
        cx += 6 * scale;
    }
}

static void render_backdrop(uint32_t *dst, int w, int h) {
    /* Deep twilight winter sky gradient with subtle horizon ridge. */
    for (int y = 0; y < h; y++) {
        uint32_t r = (uint32_t)(10 + (y * 14) / h);
        uint32_t g = (uint32_t)(16 + (y * 26) / h);
        uint32_t b = (uint32_t)(30 + (y * 38) / h);
        for (int x = 0; x < w; x++) {
            int ridge = (h * 78) / 100 + ((x * 3) % 7 - 3) / 3 +
                        ((x - w / 2) * (x - w / 2)) / (w * 9);
            if (y > ridge) {
                dst[(size_t)y * (size_t)w + (size_t)x] = 0xFF0B111Au;
            } else {
                dst[(size_t)y * (size_t)w + (size_t)x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    }
}

static void render_mock_ui(uint32_t *ui, int show_upper_popup) {
    memset(ui, 0, (size_t)UI_W * (size_t)UI_H * sizeof(uint32_t));

    if (show_upper_popup) {
        /* Upper tg_ui Settings Popup Card */
        draw_rounded_box(ui, UI_W, UI_H, 340, 170, 1240, 460, 28, 0xEA141C26u, 0xF0384B62u);
        draw_text(ui, UI_W, UI_H, 410, 224, 6, "SNOW OVERLAY", 0xFFF2F7FCu);
        draw_text(ui, UI_W, UI_H, 410, 324, 5, "DENSITY : BLIZZARD", 0xFFDCE8F4u);
        draw_text(ui, UI_W, UI_H, 410, 414, 5, "WIND : BREEZE", 0xFFDCE8F4u);
        draw_text(ui, UI_W, UI_H, 410, 504, 5, "ACCUMULATION : HIGH", 0xFFDCE8F4u);
    }

    /* Lower DJI/tinkerglass OSD Status Card (always visible to catch falling avalanche!) */
    draw_rounded_box(ui, UI_W, UI_H, 280, 770, 1360, 180, 24, 0xE6121A24u, 0xEE35485Eu);
    draw_text(ui, UI_W, UI_H, 340, 838, 5, "GOGGLES 3  01.00.1600  25 FPS", 0xFFE6F0FAu);
}

static void composite_ui_over_bg(uint32_t *out, const uint32_t *bg, const uint32_t *ui) {
    /* Downsample 1920x1080 UI over 960x540 backdrop cleanly (2x2 box). */
    for (int y = 0; y < OUT_H; y++) {
        for (int x = 0; x < OUT_W; x++) {
            uint32_t b = bg[(size_t)y * OUT_W + (size_t)x];
            uint32_t u = ui[(size_t)(y * 2) * UI_W + (size_t)(x * 2)];
            uint32_t a = u >> 24;
            if (a == 0) {
                out[(size_t)y * OUT_W + (size_t)x] = b;
                continue;
            }
            uint32_t inv = 255u - a;
            uint32_t r = (((u >> 16) & 255u) * a + ((b >> 16) & 255u) * inv + 127u) / 255u;
            uint32_t g = (((u >> 8) & 255u) * a + ((b >> 8) & 255u) * inv + 127u) / 255u;
            uint32_t bl = ((u & 255u) * a + (b & 255u) * inv + 127u) / 255u;
            out[(size_t)y * OUT_W + (size_t)x] = 0xFF000000u | (r << 16) | (g << 8) | bl;
        }
    }
}

static int write_ppm(const char *path, const uint32_t *frame, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    uint8_t *row = malloc((size_t)w * 3u);
    if (!row) { fclose(f); return -1; }
    for (int y = 0; y < h; y++) {
        const uint32_t *src = frame + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            uint32_t p = src[x];
            row[x * 3 + 0] = (uint8_t)((p >> 16) & 255u);
            row[x * 3 + 1] = (uint8_t)((p >> 8) & 255u);
            row[x * 3 + 2] = (uint8_t)(p & 255u);
        }
        fwrite(row, 1, (size_t)w * 3u, f);
    }
    free(row);
    fclose(f);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: snow_preview <output_dir>\n");
        return 2;
    }
    const char *outdir = argv[1];

    uint32_t *bg = malloc((size_t)OUT_W * OUT_H * sizeof(uint32_t));
    uint32_t *ui = malloc((size_t)UI_W * UI_H * sizeof(uint32_t));
    uint32_t *frame = malloc((size_t)OUT_W * OUT_H * sizeof(uint32_t));
    if (!bg || !ui || !frame) return 1;

    render_backdrop(bg, OUT_W, OUT_H);

    snow_sim sim;
    snow_cfg cfg = {
        .enabled = 1,
        .density = SNOW_DENSITY_BLIZZARD,
        .wind = SNOW_WIND_BREEZE,
        .accumulation = SNOW_ACCUM_HIGH,
    };
    snow_sim_init(&sim, &cfg, 0x20261217u);

    /* Phase 1: Upper popup open + lower OSD card. */
    render_mock_ui(ui, 1);
    snow_shelf_rect shelves[SNOW_MAX_SHELVES];
    int nshelves = snow_mask_scan_bgra(ui, UI_W, UI_H, UI_W, 0, 0, 0, shelves, SNOW_MAX_SHELVES);
    snow_sim_set_shelves(&sim, shelves, nshelves);
    printf("Phase 1 detected %d shelves from UI BGRA\n", nshelves);

    /* Pre-warm 220 ticks so the animation opens with active drifts building up nicely. */
    for (int w = 0; w < 220; w++) snow_sim_step(&sim);

    const int total_frames = 220;
    const int close_frame = 90;

    for (int f = 0; f < total_frames; f++) {
        if (f == close_frame) {
            /* Phase 2: Close the upper popup window! */
            render_mock_ui(ui, 0);
            nshelves = snow_mask_scan_bgra(ui, UI_W, UI_H, UI_W, 0, 0, 0, shelves, SNOW_MAX_SHELVES);
            snow_sim_set_shelves(&sim, shelves, nshelves);
            snow_stats st;
            snow_sim_stats(&sim, &st);
            printf("Frame %d: upper window closed -> %d shelves remain, %u shed clumps active!\n",
                   f, nshelves, st.active_shed);
        }

        snow_sim_step(&sim);
        composite_ui_over_bg(frame, bg, ui);
        snow_render_composite_argb(&sim, frame, OUT_W, OUT_H, OUT_W, 1);

        char path[512];
        snprintf(path, sizeof path, "%s/frame_%03d.ppm", outdir, f);
        if (write_ppm(path, frame, OUT_W, OUT_H) < 0) {
            fprintf(stderr, "failed writing %s\n", path);
            free(bg); free(ui); free(frame);
            return 1;
        }
    }

    snow_stats final_st;
    snow_sim_stats(&sim, &final_st);
    printf("Done: %d frames rendered (shed_events=%u final_lower_drift=%u)\n",
           total_frames, final_st.shed_events, final_st.total_drift_q);

    free(bg);
    free(ui);
    free(frame);
    return 0;
}
