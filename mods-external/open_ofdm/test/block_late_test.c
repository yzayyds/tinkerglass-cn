// SPDX-License-Identifier: AGPL-3.0-or-later
/* The log's blk figure: cc -Wall -Wextra -Iview -o t test/block_late_test.c && ./t */
#include <stdio.h>
#include <string.h>
#include "../view/block_late.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void) {
    block_late_t b;
    memset(&b, 0, sizeof b);
    double mean, most;
    bl_take(&b, &mean, &most);
    CHECK(mean == 0.0 && most == 0.0);                          /* nothing came */
    for (int round = 0; round < 2; round++) {
        double t = 1e9 + round * 5e6;                           /* a pause between two log lines does not count */
        for (int i = 0; i < 2000; i++) {
            const uint32_t lost = i == 700 ? 5000 : 0;          /* samples that the radio counts as lost are time too */
            t += (21152 + lost) / 27.0;
            bl_block(&b, (uint64_t)(t + (i % 4 == 1 ? 800 : 0) + 200), 21152, lost, 27.0);   /* one in four 0.8 ms late */
        }
        bl_take(&b, &mean, &most);
        CHECK(mean > 198.0 && mean < 203.0);
        CHECK(most > 798.0 && most < 803.0);
    }
    /* the first block is a late one: the others come before it */
    for (int i = 0; i < 100; i++) bl_block(&b, (uint64_t)(2e9 + i * (21152 / 27.0) + (i == 0 ? 500 : 0)), 21152, 0, 27.0);
    bl_take(&b, &mean, &most);
    CHECK(most > 498.0 && most < 502.0 && mean < 10.0);
    printf(fails ? "FAIL %d\n" : "ok\n", fails);
    return fails != 0;
}
