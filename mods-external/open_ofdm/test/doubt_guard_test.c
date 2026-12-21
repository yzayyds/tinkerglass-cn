// SPDX-License-Identifier: AGPL-3.0-or-later
/* The fall back of v4's graded doubts while the equalizer cannot keep up (view/doubt_guard.h), with the figures of the
 * flights of 2026-12-20/21: cc -Wall -Wextra -Iview -o t test/doubt_guard_test.c && ./t */
#include <stdio.h>
#include "../view/doubt_guard.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint64_t t, eq, syms;
static uint32_t drops;
/* a window of 0.6 s: so many blocks dropped in 2 s, the equalizer so many us a symbol of 39 */
static int win(doubt_guard_t *g, double drops_2s, double us) {
    const double n = 0.6e6 / 39.0;
    t += 600000u; drops += (uint32_t)(drops_2s * 0.3 + 0.5); syms += (uint64_t)n; eq += (uint64_t)(n * us);
    return dg_step(g, t, drops, eq, syms);
}

int main(void) {
    doubt_guard_t g;
    dg_init(&g);
    t = 1000000u;
    CHECK(dg_step(&g, t, drops, eq, syms) == 0);
    /* Show, good stretch (plan2 18984-18999): 47-126 dropped, 37.2-38.8 us: graded stays */
    const double good[][2] = { { 92, 38.7 }, { 62, 38.0 }, { 112, 38.8 }, { 47, 37.2 }, { 114, 38.6 }, { 126, 38.6 } };
    for (int i = 0; i < 6; i++) CHECK(win(&g, good[i][0], good[i][1]) == 0);
    CHECK(!g.low);
    /* Hide (plan2 20655): 378 dropped, 39.0 us: down at once */
    CHECK(win(&g, 378, 39.0) == 1);
    CHECK(g.low);
    /* a fade with its own drops, or the edge: it stays down */
    for (int i = 0; i < 20; i++) CHECK(win(&g, i % 3 ? 60 : 200, 38.6) == 0);
    CHECK(g.low);
    /* calm for 6 s: up again, and not before */
    for (int i = 0; i < 9; i++) CHECK(win(&g, 30, 36.5) == 0);
    CHECK(win(&g, 30, 36.5) == -1);
    CHECK(!g.low);
    /* down again: the calm needed now is twice as long */
    CHECK(win(&g, 250, 39.1) == 1);
    for (int i = 0; i < 19; i++) CHECK(win(&g, 30, 36.5) == 0);
    CHECK(win(&g, 30, 36.5) == -1);
    /* hot but not dropping much: 70 in 2 s at 39.1 us is not enough; 130 at 39.0 is */
    CHECK(win(&g, 70, 39.1) == 0);
    CHECK(win(&g, 130, 39.0) == 1);
    /* the longest wait stays bounded */
    for (int k = 0; k < 6; k++) { while (win(&g, 0, 30.0) != -1) {} CHECK(win(&g, 400, 39.1) == 1); }
    CHECK(g.need == DG_CALM_MOST);
    if (fails) { printf("FAILED %d\n", fails); return 1; }
    printf("doubt_guard_test: all passed\n");
    return 0;
}
