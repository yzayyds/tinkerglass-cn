/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The figures both engines' log lines end with (view/link_stats.h), and the blocks no encoder makes (ofdm_row_odd).
 * cc -Wall -Wextra -Iview -Igen -o t test/link_stats_test.c view/ofdm_tables.c -lm && ./t */
#include "../view/ofdm_blocks.c"
#include "../view/link_stats.h"

static int fails;
#define CHECK(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); fails++; } } while (0)
static double db(double v) { return pow(10.0, v / 10.0); }

/* block_bits()'s order: the two sign bits of all 22 cells, then their two level bits */
static void put(uint8_t *cells, int *at, uint32_t v, int bits) {
    for (; bits--; ++*at) if (v >> bits & 1) cells[*at % 44 / 2] |= (uint8_t)(1 << (*at / 44 * 2 + *at % 2));
}

int main(void) {
    link_evm_t h = { { 0 } }, now, was = { { 0 } };
    char s[128];
    double mean = 0, p90 = 0, worst = 0, b16 = 0, b13 = 0;
    unsigned n = 0;
    ls_read(&h, &now);
    ls_line(&now, &was, s, sizeof s);
    CHECK(strstr(s, "n=0"));
    for (int i = 0; i < 95; i++) ls_evm(&h, db(-20.2));
    for (int i = 0; i < 3; i++) ls_evm(&h, db(-14.2));
    for (int i = 0; i < 2; i++) ls_evm(&h, db(-8.2));
    ls_read(&h, &now);
    ls_line(&now, &was, s, sizeof s);
    CHECK(sscanf(s, " q=%lf/%lf/%lfdB bad=%lf/%lf%% n=%u", &mean, &p90, &worst, &b16, &b13, &n) == 6);
    CHECK(n == 100 && fabs(b16 - 5) < .01 && fabs(b13 - 2) < .01 && fabs(p90 + 20.2) < .3 && fabs(worst + 8.2) < .3);
    CHECK(fabs(mean - 10 * log10(.95 * db(-20.25) + .03 * db(-14.25) + .02 * db(-8.25))) < .06);
    ls_evm(&h, db(-30)); ls_evm(&h, 0.0); ls_evm(&h, 2.0);
    ls_read(&h, &now);
    ls_line(&now, &was, s, sizeof s);           /* only what came since */
    CHECK(strstr(s, "n=3"));

    /* a block: luma code, w4, c8, w12, w16, w24, then 4 signs, the mean, 3 ripples, and the groups with 4 signs each */
    const ofdm_mode_t *m = &OFDM_MODE_720P60;
    uint8_t row[60 * 62];
    ofdm_blocks_init();
    uint32_t code = 0;
    while (code < 63 && OFDM_LUMA_TAB[code].w != 2) code++;
    for (int v = 0; v < 3; v++) {               /* fine; ripples smaller than their size; the same with the group */
        int at = 0;
        memset(row, 0, sizeof row);
        put(row, &at, code, 6); put(row, &at, 3, 3); put(row, &at, 0, 12); put(row, &at, 5, 4);
        put(row, &at, 1, OFDM_LUMA_TAB[code].L); put(row, &at, 1, 2); put(row, &at, v == 1 ? 1 : 2, 2); put(row, &at, 0, 2);
        put(row, &at, 9, 4); put(row, &at, 3, 3); put(row, &at, v == 2 ? 3 : 4, 3); put(row, &at, 0, 6);
        CHECK(ofdm_row_odd(m, row, sizeof row) == (v ? 1u : 0u));
    }
    printf(fails ? "%d FAILED\n" : "link_stats: ok\n", fails);
    return fails != 0;
}
