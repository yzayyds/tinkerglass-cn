/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* osd_text.h against hud_text_rim(), which it replaces: every character, scale and cut, byte for byte.
 *   cc -O2 -Iview test/osd_text_test.c -o /tmp/osd_text_test && /tmp/osd_text_test */
#include <stdio.h>
#include <stdlib.h>
#include "osd_text.h"

#define W 80
#define H 64
#define STRIDE 96
int main(void) {
    static uint8_t a[H * STRIDE], b[H * STRIDE];
    static osd_text_t t;
    unsigned n = 0, bad = 0;
    for (int scale = 1; scale <= 8; scale++)
        for (int c = 1; c < 128; c++)
            for (int k = 0; k < 60; k++, n++) {
                const int x0 = rand() % (W + 20) - 10, y0 = rand() % (H + 60) - 50, h = 1 + rand() % H;
                for (int i = 0; i < H * STRIDE; i++) a[i] = b[i] = (uint8_t)rand();
                const char s[2] = { (char)c, 0 };
                hud_text_rim(a, W, h, STRIDE, x0, y0, scale, s, 235);
                osd_text_rim(&t, b, W, h, STRIDE, x0, y0, scale, (char)c, 235);
                bad += memcmp(a, b, sizeof a) != 0;
            }
    printf("%u characters, %u differ\n", n, bad);
    return bad != 0;
}
