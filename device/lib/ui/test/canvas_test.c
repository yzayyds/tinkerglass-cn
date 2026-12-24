// SPDX-License-Identifier: AGPL-3.0-or-later
/* tg_ui_open_canvas on the host: prints what it found, one line, for canvas.test.ts. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "tg_ui.h"

static size_t drawn(const uint32_t *px) {
    size_t n = 0;
    for (size_t i = 0; i < (size_t)TG_UI_W * TG_UI_H; i++) n += px[i] != 0;
    return n;
}

/* A pixel's coverage by a rounded rect, computed for every pixel: what tg_ui_outline's runs must equal. */
static int cover(int px, int py, int x, int y, int w, int h, int r) {
    if (px < x || py < y || px >= x + w || py >= y + h) return 0;
    float cx = px + 0.5f, cy = py + 0.5f;
    float ox = cx < x + r ? x + r - cx : cx > x + w - r ? cx - (x + w - r) : 0;
    float oy = cy < y + r ? y + r - cy : cy > y + h - r ? cy - (y + h - r) : 0;
    if (ox <= 0 || oy <= 0) return 255;
    float c = r + 0.5f - sqrtf(ox * ox + oy * oy);
    return c <= 0 ? 0 : c >= 1 ? 255 : (int)(c * 255);
}

static int outline_diffs(tg_ui *ui) {
    /* x, y, w, h, r, t: a card, a pill, square, thicker than its radius, tiny, off each edge */
    static const int box[][6] = { { 340, 70, 1240, 940, 40, 2 }, { 50, 50, 92, 48, 24, 3 }, { 50, 50, 81, 47, 23, 1 }, { 9, 9, 200, 90, 0, 2 },
                                  { 9, 9, 60, 60, 2, 5 }, { 9, 9, 4, 4, 2, 3 }, { -20, -10, 200, 90, 18, 2 }, { 1800, 1040, 200, 90, 18, 2 } };
    uint32_t *px = tg_ui_pixels(ui);
    int bad = 0;
    for (size_t k = 0; k < sizeof box / sizeof box[0]; k++) {
        const int *b = box[k], ir = b[4] > b[5] ? b[4] - b[5] : 0;
        memset(px, 0, (size_t)TG_UI_W * TG_UI_H * 4);
        tg_ui_outline(ui, b[0], b[1], b[2], b[3], b[4], b[5], 0xffffffffu);
        for (int y = 0; y < TG_UI_H; y++)
            for (int x = 0; x < TG_UI_W; x++) {
                int c = cover(x, y, b[0], b[1], b[2], b[3], b[4]) -
                        cover(x, y, b[0] + b[5], b[1] + b[5], b[2] - 2 * b[5], b[3] - 2 * b[5], ir);
                bad += (int)(px[(size_t)y * TG_UI_W + x] >> 24) != (c > 0 ? c : 0);
            }
    }
    return bad;
}

/* core.display's check of a lock file, at the two worst moments of an app taking it: just before the app
 * locks it (nobody holds the file: removed) and during the app's attempt (the check holds the lock). */
static char g_lock[512];
static int g_remove, g_refuse;
int flock(int fd, int op) {
    if (op & LOCK_EX) {
        if (g_remove) { g_remove--; unlink(g_lock); }
        else if (g_refuse) { g_refuse--; errno = EWOULDBLOCK; return -1; }
    }
    return (int)syscall(SYS_flock, fd, op);
}

/* what core.display sees after a popup opened against it: held, free or gone */
static const char *lock_after(int remove, int refuse) {
    g_remove = remove;
    g_refuse = refuse;
    tg_ui *ui = tg_ui_open_popup_at("race", 0, 0, 8, 8);
    if (!ui) return "refused";
    int fd = open(g_lock, O_RDONLY);
    const char *r = fd < 0 ? "gone" : syscall(SYS_flock, fd, LOCK_SH | LOCK_NB) ? "held" : "free";
    if (fd >= 0) close(fd);
    tg_ui_close(ui);
    return r;
}

static int lock_race(void) {
    snprintf(g_lock, sizeof g_lock, "%s/display/popup.lock", getenv("TG_RUN_ROOT"));
    printf("quiet=%s", lock_after(0, 0));
    printf(" removed=%s", lock_after(1, 0));
    printf(" checked=%s", lock_after(0, 1));
    tg_ui *other = tg_ui_open_popup_at("other", 0, 0, 8, 8);
    printf(" taken=%s\n", lock_after(0, 0));
    tg_ui_close(other);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "race")) return lock_race();
    tg_ui *ui = tg_ui_open_canvas("canvas-test");
    if (!ui) { puts("open failed"); return 1; }
    const uint32_t orig_accent = tg_ui_color(ui, TG_PAL_ACCENT);
    const int orig_corner = tg_ui_corner(ui, 40);
    const int orig_styled = tg_ui_style(ui) != NULL;
    tg_palette pal = { .color = { [TG_PAL_ACCENT] = 0xff112233u, [TG_PAL_TEXT] = 0xff445566u } };
    tg_style sty = { .square = 50 };
    tg_ui_set_palette(ui, &pal);
    tg_ui_set_style(ui, &sty);
    printf("palette=%06x/%06x corner=%d/%d styled=%d/%d invalid=%u\n", orig_accent & 0xffffffu, tg_ui_color(ui, TG_PAL_ACCENT) & 0xffffffu,
           orig_corner, tg_ui_corner(ui, 40), orig_styled, tg_ui_style(ui) != NULL, tg_ui_color(ui, -1));
    tg_ui_set_palette(ui, NULL);
    tg_ui_set_style(ui, NULL);
    size_t blank = drawn(tg_ui_pixels(ui));
    int w = tg_ui_text(ui, TG_FONT_MONO, 10, 10, "LINK 90 %", 0xffffffffu);
    tg_ui_rect(ui, 10, 100, 40, 20, 4, 0x80ff0000u);
    const uint32_t half = tg_ui_pixels(ui)[110 * TG_UI_W + 30];
    printf("blank=%zu text_w=%d drawn=%d half_alpha=%u present=%d key=%d\n", blank, w > 0, drawn(tg_ui_pixels(ui)) > 0,
           half >> 24, tg_ui_present(ui), tg_ui_key(ui, -1) == TG_UI_EXIT);
    printf("outline_diffs=%d\n", outline_diffs(ui));
    tg_ui_close(ui);
    return 0;
}
