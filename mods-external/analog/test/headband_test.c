// SPDX-License-Identifier: AGPL-3.0-or-later
/* The choice between a fold-out antenna and the headband's (view/headband.h): what a look measures, when it leads to a
 * change, and that the request and the frames carry the numbers across. */
#include "../view/headband.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECKF(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define CHECK(c) CHECKF(c, "no")

static uint64_t rs = 88172645463325252ull;
static double urand(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (double)(rs >> 11) / 9007199254740992.0; }
static double grand(void) { return sqrt(-2 * log(urand() + 1e-12)) * cos(6.283185307179586 * urand()); }
static int8_t c8(double v) { return (int8_t)lrint(v > 127 ? 127 : v < -127 ? -127 : v); }

/* A look's samples: the transmitter at `amp` in each receiver, each with a phase and noise of its own */
static void samples(hb_sum_t *s, const double amp[4], const double noise[4], int ref) {
    memset(s, 0, sizeof *s);
    double ph = urand() * 6;
    for (unsigned k = 0; k < HB_TAKE; k += HB_STEP) {
        int8_t b[8];
        ph += 0.9 + grand() * 0.3;
        for (int a = 0; a < 4; a++) {
            b[2 * a] = c8(amp[a] * cos(ph + a) + noise[a] * grand());
            b[2 * a + 1] = c8(amp[a] * sin(ph + a) + noise[a] * grand());
        }
        uint32_t w[2];
        memcpy(w, b, 8);
        hb_sample(s, w[0], w[1], ref);
    }
}
/* hb_gain in dB of the whole: what the other antenna would bring */
static double look(int side, double rest0, double rest1, double rest2, double now, double other, double noise, double other_noise) {
    double a[4], n[4] = { noise, noise, noise, noise };
    const double rest[3] = { rest0, rest1, rest2 };
    for (int i = 0, k = 0; i < 4; i++) if (i != HB_LANE(side)) a[i] = rest[k++];
    hb_sum_t x, y;
    uint32_t p[4];
    a[HB_LANE(side)] = now;
    for (int i = 0; i < 4; i++) p[i] = (uint32_t)(a[i] * a[i] + 1);
    const int ref = hb_ref(p, side);
    samples(&x, a, n, ref);
    a[HB_LANE(side)] = other; n[HB_LANE(side)] = other_noise;
    samples(&y, a, n, ref);
    return hb_gain(&x, &y, side, ref) / (double)HB_ONE;
}

static void measuring(void) {
    for (int side = 0; side < 2; side++) {
        /* four equal: nothing to win; twice the amplitude: 7 parts instead of 4; as much lost the other way round */
        CHECK(fabs(look(side, 40, 40, 40, 40, 40, 2, 2)) < 0.03);
        const double up = look(side, 40, 40, 40, 40, 80, 2, 2), down = look(side, 40, 40, 40, 80, 40, 2, 2);
        CHECKF(fabs(up - 3 / 7.0) < 0.03 && fabs(down + up) < 0.03, "%.3f %.3f", up, down);
        /* weak beside a strong one: the same factor hardly counts */
        CHECK(look(side, 100, 20, 20, 10, 20, 2, 2) < 0.04);
        /* power that is not the transmitter's does not count */
        const double loud = look(side, 40, 40, 40, 30, 10, 2, 40);
        CHECKF(loud < -0.05, "%.3f", loud);
        /* full scale, and one step of the samples */
        CHECK(fabs(look(side, 127, 127, 127, 0, 127, 0, 0) - 0.25) < 0.02);
        CHECK(look(side, 3, 3, 3, 1, 4, 1, 1) > 0.1);
        /* no transmitter: no verdict and no change, also when one antenna is much noisier */
        static const double OTHER[] = { 10, 60, 2 };
        for (int o = 0; o < 3; o++) {
            hb_t h = { { 0 }, { 0 }, { 0 } };
            int some = 0, changes = 0;
            for (int k = 0; k < 2000; k++) {
                const double g = look(side, 0, 0, 0, 0, 0, 10, OTHER[o]);
                some += g != 0;
                changes += hb_look(&h, side, (int32_t)(g * HB_ONE));
            }
            CHECKF(some < 200 && changes <= 2, "%d verdicts, %d changes", some, changes);
        }
    }
    const hb_sum_t zero = { { 0 }, { 0 }, { 0 } };
    CHECK(hb_gain(&zero, &zero, 0, 0) == 0);
}

static void choosing(void) {
    hb_t h = { { 0 }, { 0 }, { 0 } };
    /* clearly better: not at the first look, but soon; the other side is not touched */
    int n = 0;
    while (!hb_look(&h, 0, 1200) && n < 100) n++;
    CHECKF(n == 3 && h.on[0] == 1 && h.on[1] == 0, "%d", n);
    /* the same two antennas, seen from the other: it stays */
    for (n = 0; n < 1000; n++) CHECK(!hb_look(&h, 0, -1200));
    /* and back when that has turned */
    for (n = 0; n < 100 && !hb_look(&h, 0, 1200); n++) { }
    CHECKF(h.on[0] == 0 && n >= 3 && n < 16, "%d", n);
    /* a difference of no account changes nothing */
    for (n = 0; n < 1000; n++) CHECK(!hb_look(&h, 1, HB_CHANGE - 1));
    /* one deep fade in a steady signal neither */
    h = (hb_t){ { 0 }, { 0 }, { 0 } };
    for (n = 0; n < 50; n++) hb_look(&h, 1, -300);
    CHECK(!hb_look(&h, 1, 1800) && !hb_look(&h, 1, -300));
    /* equal antennas under fast fading: calm, some changes a minute and not one a second */
    int changes = 0;
    for (n = 0; n < 30 * 60; n++) changes += hb_look(&h, 0, (int32_t)(grand() * 500));
    CHECKF(changes < 60, "%d", changes);
    /* found elsewhere: from the beginning */
    hb_found(&h, 1, 1);
    CHECK(h.on[1] == 1 && h.n[1] == 0 && h.avg[1] == 0);
}

static void timing(void) {
    uint32_t room;
    const uint32_t starts[] = { 5000000u, 0xfffe0000u };        /* also across the end of the count */
    for (int s = 0; s < 2; s++) for (int pal = 0; pal < 2; pal++) {
        const uint32_t len = pal ? 307200u : 256256u, at = starts[s];
        const uint32_t a0 = hb_a0(64, len / 16), a1 = hb_a1(15, at);
        CHECK((a0 & 0xffff) == 64 && (a1 & 0xff) == 15);
        for (uint32_t k = 0, now = at - 3000; k < 8 * len; k += 1000, now += 1000) {
            const uint32_t there = hb_at(a1, now), w = hb_wait(now, there, a0 >> 16, &room);
            CHECK(at - there < 16u);
            CHECKF(w < len, "%u", w);
            const uint32_t in = (uint32_t)(now + w - at) % len;
            CHECKF(in + 20 >= HB_OPEN && in <= HB_CLOSE && room <= HB_CLOSE - HB_OPEN && in + room <= HB_CLOSE + 20, "%u %u", in, room);
        }
        CHECK(hb_wait(at + 40 * len, at, len / 16, &room) == HB_NEVER);
    }
    CHECK(hb_wait(123, 5, HB_NONE, &room) == HB_NEVER && hb_wait(123, 5, HB_HOME, &room) == HB_NEVER);
    /* over a field the cycle counter is well within the marks' slack, at any clock near 624 MHz; nothing overflows */
    for (uint32_t ms = 610000; ms < 640000; ms += 7) for (uint32_t n = 256256; n < 1500000; n += 400000) {
        const double off = hb_cycles(n, ms) / (ms / 15360.0) - n;
        if (fabs(off) > HB_SLACK / 4.0) { CHECKF(0, "%u cycles, %u samples: off by %.0f", ms, n, off); return; }
    }
    CHECK(hb_wait(123, 5, HB_FREE, &room) == 0 && room > 0);
    /* with a look and the new weights' first block, all is over before the first line drawn */
    CHECK(HB_CLOSE + HB_LASTS + 4096 < 19 * HB_LINE);
}

/* The weights over frames of 8176 samples: a look somewhere, a change somewhere after it, also where the count wraps */
static void marking(void) {
    enum { N = 8176 };
    for (uint32_t start = 0; start < 2; start++) for (uint32_t at = 0; at < 2 * N; at += 37) for (int change = 0; change < 2; change++) {
        const uint32_t p0 = start ? 0u - 2 * N : 100 * N, look = p0 + N + at, end = look + HB_SETTLE + HB_TAKE + 64, over = look + HB_LASTS;
        hb_marks_t m = { look - HB_SLACK, end + HB_SLACK, over - HB_SLACK, (uint32_t)change };
        int fresh = 0, bad = 0;
        for (uint32_t f = 0; f < 6; f++) {
            const uint32_t pos = p0 + f * N, how = hb_how(&m, pos, N);
            const int has_look = (int32_t)(pos + N - look) > 0 && (int32_t)(end - pos) > 0;
            const int has_change = change && (int32_t)(pos + N - over) > 0 && (int32_t)(over - pos) >= 0;
            const int wholly_new = change && (int32_t)(pos - over) >= 0;
            bad += has_look && how == HB_SMOOTH;                /* a look never gets into the past */
            bad += has_change && how != HB_FRESH;
            fresh += how == HB_FRESH;
            bad += wholly_new && how == HB_SMOOTH && fresh < 2; /* smoothing goes on from a frame that has only the new antenna */
            bad += !has_look && !change && how == HB_KEEP && (int32_t)(pos - look) > 2 * N;
        }
        if (bad || fresh != 2 * change || m.fresh) { CHECKF(0, "look at %u, change %d: %d wrong, %d fresh", at, change, bad, fresh); return; }
    }
}

/* No look for longer than a position can tell ahead from behind (140 s): the next one is due at once, not in 140 s more */
static void waiting(void) {
    const uint32_t next = 5000000u;
    CHECK(hb_later(next, next - HB_FREE_N) == HB_FREE_N && hb_later(next, next) == 0 && hb_later(next, next + 1u) == 0);
    for (uint32_t k = 1; k < 64; k++) CHECK(hb_later(next, next + k * (1u << 26) - HB_FREE_N / 2u) == 0);
    CHECK(hb_later(1000u, 1000u - HB_FREE_N) == HB_FREE_N);         /* over the end of the count */
}

static void reporting(void) {
    const hb_t h = { { 0 }, { 0 }, { 1, 0 } };
    hb_report_t r = hb_report(hb_word1(&h, 1, 1, 0) | 0xabcdefu, hb_word2(-2048) | 0x123456u);
    CHECK(r.on[0] == 1 && r.on[1] == 0 && r.looked == 1 && r.side == 1 && !r.used && r.gain == -64);
    r = hb_report(hb_word1(&h, 1, 1, 1), 0);        /* the look that led back to the fold-out antenna */
    CHECK(!r.on[1] && r.looked && r.side == 1 && r.used);
    CHECK(hb_report(0, hb_word2(HB_ONE)).gain == 127 && hb_report(0, hb_word2(-HB_ONE)).gain == -127);
    r = hb_report(0x00ffffffu, 0x00ffffffu);
    CHECK(!r.on[0] && !r.on[1] && !r.looked && !r.used && r.gain == 0);
}

int main(void) {
    measuring();
    choosing();
    timing();
    marking();
    waiting();
    reporting();
    if (fails) return 1;
    puts("headband: ok");
    return 0;
}
