// SPDX-License-Identifier: AGPL-3.0-or-later
/* fastgain.h in a loop as in the hook: a change reaches the frames looked at `delay` frames later */
#include "../view/fastgain.h"
#include "../view/antenna.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* four antennas, and one or two: samples a frame, components looked at (every 32nd sample's I and Q), and what is in the ring
 * when a change is made with the frame it falls in */
static unsigned N = 3966, LOOKED = 992, delay = 5;
#define MS (15360.0 / N)                /* frames a millisecond */
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)

#define FULL 2032                       /* +127 in the 8-bit samples */
typedef struct { fastgain_t g; double limit; int wait, at; long changes, clipped, frames, under; double worst; } loop_t;
static void begin(loop_t *l) { *l = (loop_t){ 0 }; fastgain_init(&l->g, -8, 31); }

/* x: the signal's amplitude in dB over the 16-bit samples' full scale at the first gain; noise: the receiver's, likewise */
static void frame(loop_t *l, double x, double noise)
{
    const double up = pow(10, -FG_STEP_DB * l->at / 20.0), n = 2048 * up * pow(10, noise / 20);
    double a = 2048 * up * pow(10, x / 20);
    if (l->limit && a > l->limit) a = l->limit;         /* limited in the radio chip, before the converter */
    const double top = a + 3.3 * n * (0.9 + 0.2 * rand() / RAND_MAX);
    uint32_t peak = top > 2048 ? 2048u : (uint32_t)(top / 16) * 16u;
    /* of a circle's I and Q, the part at FG_TOP or more */
    const double full = a > FG_TOP ? acos(FG_TOP / a) * 2 / M_PI : 0;
    l->frames++;
    if (peak >= FULL || (l->limit && a >= l->limit)) l->clipped++;
    if (a < 150 && l->at > l->g.min) l->under++;
    if (l->wait) { if (--l->wait == 0) l->at = l->g.d; return; }
    if (fastgain_frame(&l->g, N, peak, (uint32_t)(full * LOOKED), LOOKED)) { l->changes++; l->wait = (int)delay; }
}
static void run(loop_t *l, double x, double noise, double ms) { for (long i = 0; i < (long)(ms * MS); i++) frame(l, x, noise); }

/* frame by frame, what each rule does */
static void rules(void)
{
    fastgain_t g;
    const unsigned high = (FG_HIGH_N + N - 1) / N, wait = (FG_WAIT_N + FG_UP_N + N - 1) / N, up = (FG_UP_N + N - 1) / N;
#define START fastgain_init(&g, -8, 31)
#define F(peak, full) fastgain_frame(&g, N, peak, full, LOOKED)
    START; CHECK(F(FG_TOP, 1) == 3, "6 dB at once at FG_TOP");
    CHECK(F(2048, LOOKED / FG_HARD) == 3, "a quarter of them there: still 6 dB");
    CHECK(F(2048, LOOKED / FG_HARD + 1) == 6 && g.d == 12, "more: 12 dB");
    START; for (unsigned i = 1; i < high; i++) CHECK(F(FG_TOP - 1, 0) == 0, "frame %u", i);
    CHECK(F(FG_HIGH, 0) == 1, "a step after FG_HIGH_N samples");
    for (unsigned i = 1; i < high; i++) CHECK(F(FG_HIGH, 0) == 0, "counted anew, frame %u", i);
    CHECK(F(FG_HIGH - 1, 0) == 0 && F(FG_HIGH, 0) == 0, "only in a row");
    START; for (unsigned i = 1; i < wait; i++) CHECK(F(FG_LOW - 1, 0) == 0, "frame %u", i);
    CHECK(F(FG_LOW - 1, 0) == -1, "up after the wait");
    for (unsigned i = 1; i < up; i++) CHECK(F(FG_VERY_LOW - 1, 0) == 0, "frame %u", i);
    CHECK(F(FG_VERY_LOW - 1, 0) == -2, "then every FG_UP_N samples, two steps when very low");
    F(FG_LOW, 0);
    for (unsigned i = 1; i < wait; i++) CHECK(F(100, 0) == 0, "the wait begins anew, frame %u", i);
    /* measured: far too strong a signal peaks no lower than 1600; a step up from FG_LOW stays under FG_HIGH */
    CHECK(FG_TOP < 1600 && FG_LOW * 1.26 < FG_HIGH && FG_HIGH < FG_TOP, "the limits");
}

static void signals(void)
{
    loop_t l;
    /* any steady level settles, and then nothing changes */
    for (double x = -70; x <= 50; x += 0.7) {
        begin(&l); run(&l, x, -62, 1000);
        const long was = l.changes; l.clipped = 0;
        run(&l, x, -62, 10000);
        CHECK(l.changes == was, "%ld changes at a steady %.1f dB", l.changes - was, x);
        CHECK(l.clipped == 0 || x > 58, "clips at a steady %.1f dB", x);
    }
    /* nor with a ripple of 1.7 dB on it */
    for (double x = -40; x <= 40; x += 0.3) {
        begin(&l); for (int k = 0; k < 11000; k++) { if (k == 1000) l.changes = 0; run(&l, x + 1.7 * (k / 25 % 2), -80, 1.01); }
        CHECK(l.changes <= 1, "%ld changes in 10 s of ripple at %.1f dB", l.changes, x);
    }
    /* nothing but noise: up to the highest gain, not beyond */
    begin(&l); run(&l, -90, -40, 2000);
    CHECK(l.at == l.g.min, "at %d", l.at);
    /* switched on right here, from the highest gain: 40 dB over full scale are gone within 15 ms */
    run(&l, 24, -40, 500); CHECK(l.clipped * 1.0 / MS < 15, "clipped for %.1f ms", l.clipped / MS);
    printf("40 dB too strong: clipped for %.1f ms, %ld changes\n", l.clipped / MS, l.changes);
    /* the same, limited in the radio chip below full scale */
    begin(&l); l.limit = 1650; run(&l, 40, -40, 500); CHECK(l.clipped / MS < 25, "limited for %.1f ms", l.clipped / MS);
    printf("40 dB too strong, limited at 1650: for %.1f ms\n", l.clipped / MS);
    /* a quad coming close, 40 dB in 100 ms */
    begin(&l); run(&l, -30, -60, 1000); l.clipped = 0; l.changes = 0;
    for (int i = 0; i < (int)(100 * MS); i++) frame(&l, -30 + 40.0 * i / (100 * MS), -60);
    CHECK(l.clipped / MS < 1, "clipped for %.1f ms", l.clipped / MS);
    printf("40 dB in 100 ms: clipped for %.2f ms, %ld changes\n", l.clipped / MS, l.changes);
    /* fades of 5 ms, 20 dB deep, 20 a second: the gain stays, or the end of each would clip */
    begin(&l); run(&l, -12, -60, 1000); l.changes = 0; l.clipped = 0;
    for (int k = 0; k < 100; k++) { run(&l, -32, -60, 5); run(&l, -12, -60, 45); }
    CHECK(l.changes == 0 && l.clipped == 0, "%ld changes, clipped %.1f ms", l.changes, l.clipped / MS);
    /* gone for good, 40 dB down: followed within 0.1 s */
    begin(&l); run(&l, 20, -60, 1000); l.under = 0; run(&l, -22, -60, 1000);
    CHECK(l.under / MS < 100, "low for %.0f ms", l.under / MS);
    printf("42 dB weaker: low for %.0f ms\n", l.under / MS);
    /* never outside its limits */
    begin(&l); for (int i = 0; i < 200000; i++) { frame(&l, -80 + 160.0 * rand() / RAND_MAX, -60); if (l.g.d < l.g.min || l.g.d > l.g.max) { CHECK(0, "at %d", l.g.d); break; } }
}

/* One antenna of four received, the others seen by their power meters (hook.c). Two take turns in fading, as when a quad
 * turns near the goggles: the strong one is back within 2 ms, far over full scale at the gain the weak one had */
static void antennas(void)
{
    antenna_t a = { .hi = 1650 * 1650 / 4, .lo = 1650 * 1650 / 8 };
    fastgain_t g; fastgain_init(&g, -8, 31);
    int at = 0, wait = 0, weak = 0, loud = 0, ms = 0;
    unsigned ant = 2;
    for (; ms < 6000; ms++) {
        const int turn = ms / 500 % 2, in = ms % 500;
        uint32_t x[ANTENNAS]; double peak[ANTENNAS];
        for (unsigned i = 0; i < ANTENNAS; i++) {
            const double db = i == 1 ? (turn ? 0 : -35) : i == 3 ? -15 : -38;
            peak[i] = fmin(2047, 2047 * pow(10, (db + 6 - FG_STEP_DB * at) / 20));
            x[i] = (uint32_t)(peak[i] * peak[i] / 4) + 1;
        }
        ant = antenna_pick(&a, x);
        const int over = a.over[0] | a.over[1] | a.over[2] | a.over[3];
        for (int k = 0; k < 2; k++) {
            if (wait) { if (--wait == 0) at = g.d; continue; }
            if (fastgain_frame(&g, N, fastgain_peak((uint32_t)peak[ant], over), 0, LOOKED)) wait = (int)delay;
        }
        if (in >= 100) { weak += ant != (turn ? 1u : 3u); loud += peak[ant] >= FG_TOP; }
    }
    CHECK(weak == 0 && loud == 0, "%d ms on a weaker antenna, %d ms too loud", weak, loud);
}

int main(void)
{
    rules(); signals();
    N = 8176; LOOKED = 512; delay = 3;
    rules(); signals(); antennas();
    if (!fails) puts("ok");
    return fails != 0;
}
