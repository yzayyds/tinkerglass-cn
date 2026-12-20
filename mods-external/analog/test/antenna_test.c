// SPDX-License-Identifier: AGPL-3.0-or-later
/* antenna.h: takes the best antenna, does not flutter between equal ones, and leaves no step in the phase. */
#include "../view/antenna.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)
static double uniform(void) { return (rand() + 0.5) / ((double)RAND_MAX + 1); }

static uint32_t power(double amp) {             /* a millisecond's mean, carrier in noise of rms 7, as the meter: to 1 % */
    return (uint32_t)((amp * amp + 50) * (1 + 0.02 * (uniform() - 0.5)));
}

/* ms with these amplitudes: changes made; *on = milliseconds spent on antenna `want` */
static int run(antenna_t *s, double a, double b, double c, double d, int ms, unsigned want, int *on) {
    int changes = 0;
    *on = 0;
    for (int i = 0; i < ms; i++) {
        const uint32_t was = s->now, x[ANTENNAS] = { power(a), power(b), power(c), power(d) };
        const uint32_t now = antenna_pick(s, x);
        changes += now != was; *on += now == want;
    }
    return changes;
}

int main(void) {
    int on, n;
    antenna_t s = { .now = 2 };
    const uint32_t first[ANTENNAS] = { power(50), power(200), power(90), power(120) };
    CHECK(antenna_pick(&s, first) == 1, "does not start on the best");
    n = run(&s, 200, 200, 200, 200, 2000, 1, &on);
    CHECK(n == 0, "equal antennas: %d changes in 2 s", n);
    run(&s, 50, 100, 60, 160, 50, 3, &on);
    CHECK(s.now == 3 && on > 42, "4 dB better: %d of 50 ms", on);
    run(&s, 100, 60, 30, 10, 20, 0, &on);
    CHECK(s.now == 0 && on == 20, "a fade: %d of 20 ms on the good one", on);
    n = run(&s, 0, 0, 0, 0, 2000, 0, &on);
    CHECK(n == 0, "noise only: %d changes in 2 s", n);
    antenna_t quiet = { .now = 2 };
    const uint32_t off[ANTENNAS] = { 0 };
    CHECK(antenna_pick(&quiet, off) == 2 && antenna_pick(&quiet, first) == 1, "a start while the receivers pause");
    /* a receiver that is off is never taken, and left at once */
    const uint32_t two[ANTENNAS] = { 0, 0, power(80), power(100) }, none[ANTENNAS] = { 0 };
    CHECK(antenna_pick(&s, two) == 3, "stays on one that is off");
    n = (int)s.now; antenna_pick(&s, none);
    CHECK((int)s.now == n, "moves with nothing to go by");
    /* clipped: no overflow */
    const uint32_t full = 2u * 2048u * 2048u, x[ANTENNAS] = { full / 2, full, full / 4, full / 8 };
    for (int i = 0; i < 50; i++) antenna_pick(&s, x);
    CHECK(s.now == 1, "full scale: on %u", s.now);

    /* pieces of one FM signal, the second antenna's turned by 100 of 256 */
    static uint8_t ph[8000], want[8000];
    double p = 0;
    for (int i = 0; i < 8000; i++) { p += 20 + 8 * sin(i / 300.0); want[i] = (uint8_t)(int)fmod(p, 256); ph[i] = (uint8_t)(want[i] + ((i / 1000) & 1) * 100); }
    antenna_join_t j = { 0 };
    for (int i = 0; i < 8; i++) antenna_join(&j, ph + 1000 * i, 1000, i & 1, i > 0);
    int worst = 0;
    for (int i = 1; i < 8000; i++) { const int d = abs((int8_t)(uint8_t)((ph[i] - ph[i - 1]) - (want[i] - want[i - 1]))); worst = d > worst ? d : worst; }
    CHECK(worst <= 2, "a step of %d of 256 at a change", worst);
    printf(fails ? "%d FAILURE(S)\n" : "ok\n", fails);
    return fails != 0;
}
