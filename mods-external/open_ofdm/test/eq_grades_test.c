// SPDX-License-Identifier: AGPL-3.0-or-later
/* The graded doubts of receiver v4 (ofdm_frontend_set_doubt 3, wanted by "Broken blocks: Hide") are made in the same walk
 * over the carriers as the decisions, and come out as they did in a walk of their own (eq_grades_f16). A second walk cost
 * the equalizer's thread, which has no time to spare, some 13 % of the frontend. An aarch64 host:
 *   cc -O2 -ffast-math -std=gnu11 -D_GNU_SOURCE -Iview -Igen -o t test/eq_grades_test.c view/ofdm_fft.c view/ofdm_tables.c view/ofdm_channel.c view/ofdm_datalink.c view/ofdm_blocks.c view/ofdm_pair.c view/ofdm_resample.c view/ofdm_iq.c -lm -lpthread */
#include <stdio.h>
#include <stdlib.h>
static long g_walk;
#define EQ_WALK(n) (g_walk += (n))
#include "../view/ofdm_frontend.c"

#if defined(__aarch64__)
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static unsigned long long rs = 88172645463325252ull;
static float rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (float)((rs >> 11) * (1.0 / 9007199254740992.0)); }

int main(void) {
    static float16_t r[OFDM_N], i[OFDM_N], worse[OFDM_EQ_NB + 16];
    static uint16_t m[OFDM_EQ_NB + 16];
    static uint8_t want[OFDM_N], got[OFDM_N];
    int differ = 0, cases = 0;
    for (int t = 0; t < 400; t++) {
        const float k = (0.4f + 2.0f * rnd()) * (rnd() < 0.5f ? -1.0f : 1.0f), doubt = t % 7 ? 0.02f + 0.5f * rnd() : 0.0f;
        for (int j = 0; j < OFDM_N; j++) { r[j] = (float16_t)((rnd() - 0.5f) * 3.0f / k); i[j] = (float16_t)((rnd() - 0.5f) * 3.0f / k); }
        for (int j = 0; j < OFDM_EQ_NB + 16; j++) { worse[j] = (float16_t)(t % 5 ? 0.2f + 30.0f * rnd() * rnd() : 1000.0f); m[j] = rnd() < 0.9f ? 0xffffu : 0u; }
        const int calc = t & 1, half = (t >> 1) & 1, cut = (t >> 2) % 5;
        const int j0 = half ? MID_BIN : B0, j1 = (half ? END_BIN : MID_BIN) - cut;      /* ends that are no multiple of 8 */
        float wi = 0.0f, wa = 0.0f, we = 0.0f, gi = 0.0f, ga = 0.0f, ge = 0.0f;
        memset(want, 0, sizeof want); memset(got, 0, sizeof got);
        eq_pass2_f16(r, i, m, j0, j1, k, calc, want, worse, 0.0f, 1, 0.0f, &wi, &wa, &we);      /* as it was: two walks */
        if (doubt > 0.0f) eq_grades_f16(r, i, j0, j1, k, want, worse, doubt);
        g_walk = 0;
        eq_decide_f16(r, i, m, j0, j1, k, calc, got, worse, doubt, 3, &gi, &ga, &ge);
        if (memcmp(want, got, sizeof want) || wi != gi || wa != ga || we != ge) differ++;
        /* the carriers gone through: the decisions' once, and the grades no more than a remainder of under 8 */
        if (doubt > 0.0f) { CHECK(g_walk <= (j1 - j0) + 7); cases++; }
        for (int mode = 0; mode <= 2; mode++) {                   /* the other kinds of doubt stay as they are */
            float a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
            memset(want, 0, sizeof want); memset(got, 0, sizeof got);
            eq_pass2_f16(r, i, m, j0, j1, k, calc, want, worse, mode ? doubt : 0.0f, mode != 2, 0.0f, &a, &b, &c);
            eq_decide_f16(r, i, m, j0, j1, k, calc, got, worse, mode ? doubt : 0.0f, mode, &d, &e, &f);
            if (memcmp(want, got, sizeof want) || a != d || b != e || c != f) differ++;
        }
    }
    CHECK(differ == 0);
    printf("eq_grades: %d cases graded, %d differ, the last walk %ld carriers\n", cases, differ, g_walk);
    if (fails) { printf("FAILED %d\n", fails); return 1; }
    printf("eq_grades_test: all passed\n");
    return 0;
}
#else
int main(void) { printf("eq_grades_test: needs aarch64, skipped\n"); return 0; }
#endif
