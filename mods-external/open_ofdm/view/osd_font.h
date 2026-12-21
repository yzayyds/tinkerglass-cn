/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * osd_font — the flight controller's OSD with Betaflight's own characters (osd_font_bf.h), its symbols with them: battery,
 * arrows, link quality, horizon, cross hairs. Each fills its cell, as symbols made of several cells need it.
 *
 * A character is smoothed to the cell's size once, when it is first used, then kept as "what stays of the picture" and
 * "what is added" for every dot, so drawing is one multiplication and one addition a dot.
 */
#ifndef OFDM_OSD_FONT_H
#define OFDM_OSD_FONT_H
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include "osd_font_bf.h"

enum { OSD_FONT_NONE, OSD_FONT_SYMBOLS, OSD_FONT_ALL };   /* the setting; symbols: what the plain letters do not have */

#define OSD_FONT_W 40                   /* the largest cell: 1920x1080 in 50x18 is 38x60 */
#define OSD_FONT_H 60

typedef struct {
    int w, h;                           /* the cell these are for */
    uint8_t made[256];
    uint8_t stay[256][OSD_FONT_H][OSD_FONT_W], add[256][OSD_FONT_H][OSD_FONT_W];
} osd_font_t;

static inline int osd_font_dot(int c, int x, int y) {       /* 0 black, 2 white, 1 and 3 clear */
    return OSD_FONT_BF[c][(y * 12 + x) >> 2] >> (6 - 2 * (x & 3)) & 3;
}

/* Is there anything to see? */
static inline int osd_font_shows(uint16_t v) {
    const uint8_t *g = OSD_FONT_BF[v & 255];
    for (int i = 0; i < 54; i++) if ((~g[i] & 0x55) != 0) return 1;
    return 0;
}

static inline float osd_font_edge(float v, float k) {
    v = (v - 0.5f) * k + 0.5f;
    return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
}

static inline void osd_font_make(osd_font_t *f, int c) {
    const float sx = 12.0f / (float)f->w, sy = 18.0f / (float)f->h;
    const float k = sx < 1.0f ? 0.7f / sx : 1.0f;           /* an edge about 1.4 dots wide */
    for (int y = 0; y < f->h; y++) {
        const float v = ((float)y + 0.5f) * sy + 0.5f;      /* (1 more than the dot's middle: never negative) */
        const int y1 = (int)v, y0 = y1 - 1;
        const float fy = v - (float)y1;
        for (int x = 0; x < f->w; x++) {
            const float u = ((float)x + 0.5f) * sx + 0.5f;
            const int x1 = (int)u, x0 = x1 - 1;
            const float fx = u - (float)x1;
            float white = 0.0f, ink = 0.0f;
            for (int i = 0; i < 4; i++) {
                int px = i & 1 ? x1 : x0, py = i & 2 ? y1 : y0;
                px = px < 0 ? 0 : px > 11 ? 11 : px;        /* the cell's rim goes on: the next cell's character joins */
                py = py < 0 ? 0 : py > 17 ? 17 : py;
                const float part = (i & 1 ? fx : 1.0f - fx) * (i & 2 ? fy : 1.0f - fy);
                const int d = osd_font_dot(c, px, py);
                if (d == 2) white += part;
                if (d == 2 || d == 0) ink += part;
            }
            white = osd_font_edge(white, k);
            ink = osd_font_edge(ink, k);
            if (ink < white) ink = white;
            f->stay[c][y][x] = (uint8_t)(255.0f * (1.0f - ink) + 0.5f);
            f->add[c][y][x] = (uint8_t)(235.0f * white + 16.0f * (ink - white) + 0.5f);
        }
    }
}

/* Character v into the cell at x0, y0 (which may begin above the rows y[0..n) ) of a picture w wide. Any thread; all of
 * them draw cells of one size at a time. */
static inline void osd_font_draw(osd_font_t *f, pthread_mutex_t *mu, uint8_t *y, int w, int n, int stride, int x0, int y0, int cw, int ch, uint16_t v) {
    const int c = v & 255;
    if (cw > OSD_FONT_W) { x0 += (cw - OSD_FONT_W) / 2; cw = OSD_FONT_W; }
    if (ch > OSD_FONT_H) { y0 += (ch - OSD_FONT_H) / 2; ch = OSD_FONT_H; }
    if (cw < 1 || ch < 1 || x0 < 0 || x0 + cw > w) return;
    if (__atomic_load_n(&f->w, __ATOMIC_ACQUIRE) != cw || __atomic_load_n(&f->h, __ATOMIC_ACQUIRE) != ch ||
        !__atomic_load_n(&f->made[c], __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(mu);
        if (f->w != cw || f->h != ch) {
            memset(f->made, 0, sizeof f->made);
            __atomic_store_n(&f->w, cw, __ATOMIC_RELEASE);
            __atomic_store_n(&f->h, ch, __ATOMIC_RELEASE);
        }
        if (!f->made[c]) { osd_font_make(f, c); __atomic_store_n(&f->made[c], 1, __ATOMIC_RELEASE); }
        pthread_mutex_unlock(mu);
    }
    for (int r = y0 < 0 ? -y0 : 0; r < ch && y0 + r < n; r++) {
        uint8_t *restrict d = y + (long)(y0 + r) * stride + x0;
        const uint8_t *restrict s = f->stay[c][r], *restrict a = f->add[c][r];
        for (int x = 0; x < cw; x++) d[x] = (uint8_t)(((uint16_t)(d[x] * s[x]) + 255u) >> 8) + a[x];
    }
}
#endif /* OFDM_OSD_FONT_H */
