/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The log says where the OSD writes, and nothing of what is written: cc -Iview test/osd_log_test.c && ./a.out */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../view/osd_log.h"

static void put(ofdm_osd_t *o, int r, int c, const char *s) { for (; *s; s++) o->cell[r][c++] = (uint16_t)*s; }

int main(void) {
    static ofdm_osd_t o, p;
    char t[1600], u[1600];
    o.cols = 53; o.rows = 20;
    assert(osd_layout(&o, t, sizeof t) > 0 && !strcmp(t, "osd 53x20, record switch -1:"));
    put(&o, 0, 0, "PILOT NAME"); put(&o, 3, 10, "&9"); put(&o, 18, 2, "12.3456789"); put(&o, 19, 52, "X");
    assert(osd_layout(&o, t, sizeof t) == (int)strlen(t));
    assert(!strcmp(t, "osd 53x20, record switch 1: [0] 0-4 6-9 [3] 10-11 [18] 2-11 [19] 52"));
    p = o;                                                  /* other text in the same cells: the same line */
    put(&p, 0, 0, "OTHER GUYS"); put(&p, 18, 2, "98.7654321"); p.cell[19][52] = 0x1ff;
    osd_layout(&p, u, sizeof u);
    assert(!strcmp(t, u));
    for (int r = 0; r < 20; r++) for (int c = 0; c < 53; c += 2) o.cell[r][c] = 'A';    /* as many pieces as there can be */
    for (size_t cap = 0; cap <= sizeof t; cap++) {
        memset(t, '#', sizeof t);
        const int n = osd_layout(&o, t, cap);
        assert(n == 0 ? 1 : (size_t)n < cap && t[n] == 0 && strlen(t) == (size_t)n);
        for (size_t i = cap; i < sizeof t; i++) assert(t[i] == '#');
    }
    o.cols = 9999; o.rows = 9999;                           /* a grid that cannot be */
    osd_layout(&o, t, sizeof t);
    puts("osd log ok");
    return 0;
}
