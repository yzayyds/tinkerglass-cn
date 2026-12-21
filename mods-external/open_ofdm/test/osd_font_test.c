/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cc -O1 -Wall -Wextra -Iview -o t test/osd_font_test.c -lm -pthread && ./t : Betaflight's characters in the OSD */
#include <stdio.h>
#include <stdlib.h>
#include "../view/osd_font.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define W 1920
#define H 1080
static uint8_t a[H][W], b[H][W];
static osd_font_t f;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;

static void *race(void *arg) {                  /* four threads, a band of 12 lines each in turn, as picstream.h has them */
    const long me = (long)arg;
    for (int top = (int)me * 12; top < H; top += 48)
        for (int r = top / 54; r <= (top + 11) / 54; r++)
            for (int c = 0; c < 53; c++) osd_font_draw(&f, &mu, b[top], W, 12, W, c * 36, r * 54 - top, 36, 54, (uint16_t)((r * 53 + c) & 511));
    return NULL;
}

int main(void) {
    CHECK(!osd_font_shows(' ') && !osd_font_shows(256 + ' '));
    static const uint8_t must[] = { 'A', 'z', '0', 0x01, 0x04, 0x06, 0x07, 0x0C, 0x0E, 0x60, 0x68, 0x6C, 0x70, 0x72, 0x73, 0x74, 0x7A, 0x7B, 0x80, 0x88, 0x90, 0x96, 0x97, 0x9A, 0x9B, 0x9C };
    for (size_t i = 0; i < sizeof must; i++) CHECK(osd_font_shows(must[i]));

    /* exactly three times the font's size (53x20 cells): the middle of every dot is what the font says; clear stays */
    memset(a, 100, sizeof a);
    for (int c = 0; c < 256; c++) osd_font_draw(&f, &mu, a[0], W, H, W, (c % 53) * 36, (c / 53) * 54, 36, 54, (uint16_t)c);
    int wrong = 0;
    for (int c = 0; c < 256; c++) for (int y = 0; y < 18; y++) for (int x = 0; x < 12; x++) {
        const int d = osd_font_dot(c, x, y), is = a[(c / 53) * 54 + y * 3 + 1][(c % 53) * 36 + x * 3 + 1];
        wrong += d == 2 ? is < 225 : d == 0 ? is > 26 : is != 100;
    }
    CHECK(wrong == 0);
    for (int y = 5 * 54; y < H; y++) for (int x = 0; x < W; x++) wrong += a[y][x] != 100;        /* nothing beside the cells */
    CHECK(wrong == 0);

    /* in bands, from four threads that all need new characters: the same picture */
    memset(a, 60, sizeof a); memset(b, 60, sizeof b);
    for (int r = 0; r < 20; r++) for (int c = 0; c < 53; c++) osd_font_draw(&f, &mu, a[0], W, H, W, c * 36, r * 54, 36, 54, (uint16_t)((r * 53 + c) & 511));
    memset(&f, 0, sizeof f);
    pthread_t th[4];
    for (long i = 0; i < 4; i++) pthread_create(&th[i], NULL, race, (void *)i);
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    CHECK(!memcmp(a, b, sizeof a));

    /* the sizes there are, and wild ones: never outside the picture */
    static const int size[][4] = { {1920,1080,50,18}, {1920,1080,53,20}, {960,720,50,18}, {720,536,50,18}, {1440,1080,53,20}, {40,40,50,18}, {1920,1080,10,5} };
    for (size_t i = 0; i < sizeof size / sizeof size[0]; i++) {
        const int w = size[i][0], h = size[i][1], cw = w / size[i][2], ch = h / size[i][3];
        uint8_t *m = malloc((size_t)w * (size_t)h);                                             /* (for the address sanitizer) */
        memset(m, 77, (size_t)w * (size_t)h);
        for (int r = 0; r < size[i][3]; r++) for (int c = 0; c < size[i][2]; c++)
            for (int top = 0; top < h; top += 8) osd_font_draw(&f, &mu, m + top * w, w, h - top < 8 ? h - top : 8, w, c * cw, r * ch - top, cw, ch, (uint16_t)(r * 31 + c));
        free(m);
    }
    printf("osd_font: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
