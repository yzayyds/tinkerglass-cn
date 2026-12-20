// SPDX-License-Identifier: AGPL-3.0-or-later
/* gain.h against signals as a quad makes them: damaged time is what clips, what is too near the receiver's noise (by
 * gain.h's own measure, so that more gain counts only where it helps), and 100 ms for a change of the gain, with the
 * fields around it. Frames of 0.53 ms. */
#include "../view/gain.h"
#include <stdio.h>
#include <stdlib.h>

#define FRAMES 1879                     /* a second */
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)

typedef struct { int changes, gain; double damaged, clipped; } result_t;         /* ms a second; clipped: ms in all */

/* how much of a frame with this level (dB at the ADC) is damaged at this gain */
static double bad(double x, int gain) {
    if (x > GAIN_HIGH) return 1;
    const double noise = 10 * log10(2 * (GAIN_NOISE0 * GAIN_NOISE0 * pow(10, gain / 10.0) + GAIN_NOISE * GAIN_NOISE));
    const double w = (GAIN_FINE - (x - noise + 4.5)) / (GAIN_FINE - GAIN_BAD);
    return w < 0 ? 0 : w > 1 ? 1 : w;
}

/* what was there before: every 25 ms by itself */
static int old_frame(double *sum, int *n, int *seen, int *low, int *settle, int peak) {
    if (*settle > 0) { *settle -= 8176; *sum = 0; *n = *seen = 0; return 0; }
    *sum += peak; ++*n;
    if ((*seen += 8176) < GAIN_LOOK) return 0;
    const double level = *sum / *n;
    *sum = 0; *n = *seen = 0;
    *low = level < 110 ? *low + 1 : 0;
    if (level < 1200 && *low < 12) return 0;
    const int step = level > 1600 ? -20 : (int)lrint(20 * log10(450 / (level < 1 ? 1 : level)));
    *low = 0;
    if (step) *settle = GAIN_SETTLE;
    return step;
}

/* level_db(t): the signal at a gain of 0, 20 log10 of the peak */
static result_t run(double (*level_db)(double), double s, int old) {
    gain_t g;
    gain_init(&g);
    double sum = 0; int n = 0, seen = 0, low = 0, settle = GAIN_SETTLE;
    result_t r = { 0, 0, 0, 0 };
    int gap = 0;
    for (long i = 0; i < (long)(s * FRAMES); i++) {
        const double db = level_db((double)i / FRAMES) + r.gain, x = pow(10, db / 20);
        const int peak = x > 2047 ? 2047 : (int)x;
        if (x >= GAIN_FULL) r.clipped += 1000.0 / FRAMES;
        r.damaged += (gap > 0 ? 1 : bad(db, r.gain)) * 1000.0 / FRAMES / s;
        if (gap > 0) { gap--; continue; }
        int step = old ? old_frame(&sum, &n, &seen, &low, &settle, peak) : gain_frame(&g, 8176, peak, r.gain) - r.gain;
        if (r.gain + step > 40) step = 40 - r.gain;
        if (r.gain + step < -40) step = -40 - r.gain;
        if (step) { r.gain += step; r.changes++; gap = 51; r.damaged += 73.0 / s; }
    }
    return r;
}

/* Waved about in front of the goggles: the strength changes by 25 dB with the turns, and reflections fade it */
static double wave(double t) {
    const double turn = 12 * sin(2 * M_PI * 1.3 * t) + 8 * sin(2 * M_PI * 0.37 * t + 1);
    const double re = 1 + 0.55 * cos(2 * M_PI * 23 * t) + 0.35 * cos(2 * M_PI * 37.3 * t + 2), im = 0.55 * sin(2 * M_PI * 23 * t) + 0.35 * sin(2 * M_PI * 37.3 * t + 2);
    return 56 + turn + 10 * log10(re * re + im * im + 1e-4);
}
static double still(double t) { (void)t; return 52; }
static double near_at_5(double t) { return t < 5 ? 45 : 85; }           /* switched on right next to the goggles */
static double away(double t) { return 60 - 2.0 * t; }                   /* flies away, 2 dB a second: twice as far every 3 s */
static double back(double t) { return t < 20 ? 25 : 80; }                /* from two rooms away back to the goggles */
static double wall(double t) { return fmod(t, 4) < 2.5 ? 56 : 30; }     /* in and out from behind a wall */
static double approach(double t) { return t < 3 ? 20 : t < 3.5 ? 20 + 80 * (t - 3) : 60; }     /* from far to 2 m in half a second */

int main(void) {
    result_t a = run(wave, 60, 1), b = run(wave, 60, 0);
    printf("waved about: before %d changes, %.0f ms a second damaged; now %d, %.0f\n", a.changes, a.damaged, b.changes, b.damaged);
    CHECK(b.changes <= 4 && b.damaged < a.damaged * 0.5, "%d changes, %.0f ms a second against %.0f", b.changes, b.damaged, a.damaged);
    b = run(still, 60, 0);
    CHECK(b.changes == 0, "a steady signal: %d changes", b.changes);
    b = run(near_at_5, 6.0, 0);
    /* changes cost no picture (gapless): a few quick ones are fine, as long as it stops clipping (this harness still
     * counts a change's old gap, 27 ms, as clipped too) */
    CHECK(b.changes >= 1 && b.changes <= 4 && 85 + b.gain <= GAIN_HIGH && b.clipped < 100, "a strong one is turned down at once: gain %d, %d changes, %.0f ms clipped", b.gain, b.changes, b.clipped);
    a = run(approach, 5, 1); b = run(approach, 5, 0);
    printf("coming close: clipped %.0f ms, %d changes\n", b.clipped, b.changes);
    CHECK(b.clipped < 30 && 60 + b.gain <= GAIN_HIGH, "coming close: %.0f ms clipped, gain %d", b.clipped, b.gain);
    b = run(back, 20.6, 0);
    CHECK(80 + b.gain <= GAIN_HIGH, "back in the room: still clipping after 0.6 s, gain %d", b.gain);
    a = run(away, 35, 1); b = run(away, 35, 0);
    printf("flying away: before %d changes, %.0f ms; now %d, %.0f\n", a.changes, a.damaged, b.changes, b.damaged);
    /* up to where the receiver's own noise is the larger part, not further: that would cost changes and buy nothing */
    CHECK(b.changes <= 4 && b.damaged <= a.damaged + 10 && b.gain >= 10, "%d changes, %.0f ms a second against %.0f, gain %d", b.changes, b.damaged, a.damaged, b.gain);
    a = run(wall, 40, 1); b = run(wall, 40, 0);
    printf("walls: before %d changes, %.0f ms; now %d, %.0f\n", a.changes, a.damaged, b.changes, b.damaged);
    CHECK(b.damaged <= a.damaged + 5, "%.0f ms a second against %.0f", b.damaged, a.damaged);
    return fails ? 1 : 0;
}
