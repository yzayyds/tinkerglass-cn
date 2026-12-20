/*
 * Host-test draw logger for channels.test.ts.
 *
 * Linked with -Wl,--wrap=tg_ui_pane -Wl,--wrap=tg_ui_present
 *             -Wl,--wrap=tg_ui_rect -Wl,--wrap=tg_ui_text.
 * When TG_TEST_DRAW_LOG is set, captures every rect/text call emitted by
 * channels.c between tg_ui_pane() and tg_ui_present() (using the real .tgf
 * advance widths returned by tg_ui_text()) and writes the latest frame
 * atomically to $TG_TEST_DRAW_LOG.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tg_ui.h"

extern void __real_tg_ui_pane(tg_ui *ui, const tg_ui_screen *s);
extern int __real_tg_ui_present(tg_ui *ui);
extern void __real_tg_ui_rect(tg_ui *ui, int x, int y, int w, int h, int radius, uint32_t argb);
extern int __real_tg_ui_text(tg_ui *ui, int font, int x, int y, const char *s, uint32_t argb);

static char g_buf[65536];
static size_t g_len;
static int g_capture;
static unsigned g_seq;

static void log_append(const char *line)
{
    size_t n = strlen(line);
    if (g_len + n < sizeof g_buf) {
        memcpy(g_buf + g_len, line, n);
        g_len += n;
        g_buf[g_len] = 0;
    }
}

void __wrap_tg_ui_pane(tg_ui *ui, const tg_ui_screen *s)
{
    g_capture = 0;
    __real_tg_ui_pane(ui, s);
    const char *path = getenv("TG_TEST_DRAW_LOG");
    if (path && *path) {
        g_len = 0;
        g_buf[0] = 0;
        g_capture = 1;
    }
}

void __wrap_tg_ui_rect(tg_ui *ui, int x, int y, int w, int h, int radius, uint32_t argb)
{
    if (g_capture) {
        char line[128];
        snprintf(line, sizeof line, "rect\t%d\t%d\t%d\t%d\t%08x\n", x, y, w, h, argb);
        log_append(line);
    }
    __real_tg_ui_rect(ui, x, y, w, h, radius, argb);
}

int __wrap_tg_ui_text(tg_ui *ui, int font, int x, int y, const char *s, uint32_t argb)
{
    int w = __real_tg_ui_text(ui, font, x, y, s, argb);
    if (g_capture && s) {
        char line[256];
        snprintf(line, sizeof line, "text\t%d\t%d\t%d\t%d\t%s\n", font, x, y, w, s);
        log_append(line);
    }
    return w;
}

int __wrap_tg_ui_present(tg_ui *ui)
{
    const char *path = getenv("TG_TEST_DRAW_LOG");
    if (g_capture && path && *path) {
        g_capture = 0;
        g_seq++;
        char tmp[512];
        int n = snprintf(tmp, sizeof tmp, "%s.tmp", path);
        if (n > 0 && (size_t)n < sizeof tmp) {
            FILE *f = fopen(tmp, "wb");
            if (f) {
                fprintf(f, "frame\t%u\n", g_seq);
                fwrite(g_buf, 1, g_len, f);
                fclose(f);
                rename(tmp, path);
            }
        }
    }
    return __real_tg_ui_present(ui);
}
