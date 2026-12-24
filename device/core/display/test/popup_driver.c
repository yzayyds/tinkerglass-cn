/* Host driver for tg_popup.h: one writer (an app's canvas) and one reader (what core.display
 * keeps in its bitmap), in one process. stdin, one command per line; each answer ends with "--":
 *   fill X0 Y0 X1 Y1 ARGB   paint a canvas rectangle (x1/y1 exclusive), ARGB in hex; no answer
 *   write                   publish the card: "published SEQ DX0 DY0 DX1 DY1" or "unchanged SEQ"
 *   premul                  as write, from the card's own pixels taken as premultiplied (tg_popup_write_card)
 *   area X0 Y0 X1 Y1        as write, told that only this part of the card can differ
 *   read                    the reader takes the newest frame: "read SEQ X0 Y0 X1 Y1 ok|torn|none"
 *   tear                    as read, but the writer publishes a frame while the reader copies
 *   same                    "same" when the reader's copy equals the writer's card, else "differs"
 *   pixel X Y               the card pixel at X Y (card coordinates), hex
 * The canvas is 16 x 8, the card 10 x 5 at 2,1. SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tg_popup.h"

#define CW 16
#define CH 8
#define PW 10
#define PH 5

static uint32_t canvas[CW * CH];
static union { tg_popup_hdr h; unsigned char b[sizeof(tg_popup_hdr) + PW * PH * 4]; } file;
static uint32_t mine[PW * PH];
static uint32_t have;

static void reader(int tear) {
    tg_popup_hdr *h = &file.h;
    uint32_t seq = tg_popup_begin(h);
    if (!seq) { printf("read 0 0 0 0 0 none\n"); return; }
    tg_popup_rect a = tg_popup_area(h, seq, have);
    const uint32_t *src = tg_popup_pixels(h);
    for (int y = a.y0; y < a.y1; y++)
        memcpy(mine + y * PW + a.x0, src + y * PW + a.x0, (size_t)(a.x1 - a.x0) * 4);
    if (tear) {
        canvas[0 + 3 * CW + 5] ^= 0x00ffffff;
        tg_popup_write(h, canvas, CW);
    }
    int ok = tg_popup_end(h, seq);
    have = ok ? seq : 0;
    printf("read %u %d %d %d %d %s\n", seq, a.x0, a.y0, a.x1, a.y1, ok ? "ok" : "torn");
}

int main(void) {
    file.h = (tg_popup_hdr){ .magic = TG_POPUP_MAGIC, .x = 2, .y = 1, .w = PW, .h = PH };
    for (int i = 0; i < CW * CH; i++) canvas[i] = 0xff000000u;
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        int x0, y0, x1, y1, x, y;
        unsigned c;
        if (sscanf(line, "fill %d %d %d %d %x", &x0, &y0, &x1, &y1, &c) == 5) {
            for (y = y0; y < y1; y++)
                for (x = x0; x < x1; x++) canvas[y * CW + x] = c;
            continue;   /* no answer */
        } else if (!strncmp(line, "write", 5)) {
            tg_popup_hdr *h = &file.h;
            if (tg_popup_write(h, canvas, CW)) printf("published %u %d %d %d %d\n", h->seq, h->dx0, h->dy0, h->dx1, h->dy1);
            else printf("unchanged %u\n", h->seq);
        } else if (!strncmp(line, "premul", 6)) {
            tg_popup_hdr *h = &file.h;
            if (tg_popup_write_card(h, canvas + h->y * CW + h->x, CW, 1))
                printf("published %u %d %d %d %d\n", h->seq, h->dx0, h->dy0, h->dx1, h->dy1);
            else printf("unchanged %u\n", h->seq);
        } else if (sscanf(line, "area %d %d %d %d", &x0, &y0, &x1, &y1) == 4) {
            tg_popup_hdr *h = &file.h;
            const tg_popup_rect a = { x0, y0, x1, y1 };
            if (tg_popup_write_areas(h, canvas + h->y * CW + h->x, CW, 0, &a, 1))
                printf("published %u %d %d %d %d\n", h->seq, h->dx0, h->dy0, h->dx1, h->dy1);
            else printf("unchanged %u\n", h->seq);
        } else if (!strncmp(line, "read", 4)) {
            reader(0);
        } else if (!strncmp(line, "tear", 4)) {
            reader(1);
        } else if (!strncmp(line, "same", 4)) {
            printf("%s\n", memcmp(mine, tg_popup_pixels(&file.h), sizeof mine) ? "differs" : "same");
        } else if (sscanf(line, "pixel %d %d", &x, &y) == 2) {
            printf("%08x\n", tg_popup_pixels(&file.h)[y * PW + x]);
        } else {
            continue;
        }
        printf("--\n");
        fflush(stdout);
    }
    return 0;
}
