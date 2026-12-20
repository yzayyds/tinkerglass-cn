// SPDX-License-Identifier: AGPL-3.0-or-later
/* video.h: "No video signal" goes when a picture's lines arrive, and only then. The seconds are the real decoder's, on
 * signals made here: a picture from an ordinary transmitter and from one that deviates twice as far as usual (also with
 * a bright sky), plain noise, and a carrier with nothing on it. Not here: a weak picture, whose lines go with its
 * noise. */
#include "../view/fm_cvbs_demod.c"
#include "../view/video.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define FS 15360000.0
static const double US = FS / 1e6;
static fm_cvbs_demod_t d;
static video_t v;
static video_second_t last;
static long fed;
static uint16_t phase;                          /* of 65536 a turn */
static int fails, seconds, pal;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t rs = 88172645463325252ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static float gauss[1 << 16], sine[1 << 16];
static void tables(void) {
    for (int i = 0; i < 1 << 16; i++) {
        gauss[i] = (float)(sqrt(-2 * log(((double)(rnd() >> 11) + 0.5) / 9007199254740992.0)) * cos(2 * M_PI * (double)(rnd() >> 11) / 9007199254740992.0));
        sine[i] = (float)sin(2 * M_PI * i / 65536);
    }
}

/* The transmitter, its frequency in radians a sample: blanking, the sync pulse's depth under it and white's height over
 * it (our recordings: -0.65, 0.45, 1.1); `share` is how much of each line is white. A step over pi / 2 counts as noise. */
typedef struct { int carrier, video; double blank, sync, white, share, noise; } tx_t;
static double frequency(const tx_t *t) {
    if (!t->video) return 0.1;
    const double pl = FS / (pal ? 15625.0 : 15734.2657);
    const long halves = pal ? 625 : 525, h = (long)floor((double)fed / (pl / 2)), j = h % (2 * halves), f = j % halves;
    const double x = ((double)fed - (double)h * pl / 2) / US;
    const int start = j % 2 == 0, normal = f >= 18;
    if (((f < 6 || (f >= 12 && f < 18)) && x < 2.3) || (f >= 6 && f < 12 && x < 27.1) || (normal && start && x < 4.7)) return t->blank - t->sync;
    const double at = start ? x : x + pl / 2 / US;
    return normal && f >= 42 && at > 10.9 && at < 10.9 + 51 * t->share ? t->blank + t->white : t->blank;
}

/* A tenth of a second on the air stands for a second, taken in as view.c does; what the pilot is told after it */
static int second(const tx_t *t) {
    static uint8_t ph[2048];
    const uint32_t lines0 = d.line_ctr, syncs0 = d.hsync_count, on0 = d.hsync_on_time;
    uint32_t field0 = d.hsync_count;
    uint64_t jumps = 0, fj = 0, steps = 0, fs = 0;
    last = (video_second_t){ 0 };
    while (steps < (uint64_t)(FS / 10)) {
        for (int i = 0; i < 2048; i++, fed++) {
            phase = (uint16_t)(phase + lrint(frequency(t) * 32768 / M_PI));
            const uint64_t r = rnd();
            const float a = t->carrier ? 1 : 0, n = (float)t->noise;
            const float q = a * sine[phase] + n * gauss[r & 65535], in = a * sine[(uint16_t)(phase + 16384)] + n * gauss[r >> 48];
            ph[i] = (uint8_t)(lrintf(atan2f(q, in) * (float)(128 / M_PI)) & 255);
        }
        const unsigned k = noise_steps(ph, 2048);
        jumps += k; fj += k; steps += 2048; fs += 2048;
        if (fm_cvbs_process_phase8(&d, ph, 2048) > 0) {
            last.fields++;
            last.clear += d.hsync_count - field0 > 200 && fj * 100 < fs * NOISE_CLEAR;
            fj = fs = 0; field0 = d.hsync_count;
        }
    }
    last.noise = (unsigned)(jumps * 100 / steps);
    last.syncs = last.fields ? (d.hsync_count - syncs0) / last.fields : 0;
    last.on_time = (d.hsync_on_time - on0) * 100 / (d.line_ctr - lines0);
    return video_next(&v, &last, seconds++ < 1);
}
#define SAYS "noise %u %%, %u of %u fields clear, %u syncs a field, %u %% on time", last.noise, last.clear, last.fields, last.syncs, last.on_time

#define ON_AIR .carrier = 1, .video = 1
static const tx_t OFF = { .noise = 1 }, GOOD = { ON_AIR, .blank = -0.65, .sync = 0.45, .white = 1.1, .share = 0.5, .noise = 0.1 };
/* Twice the deviation: the sync pulses and white lie beyond pi / 2 off zero, a strong, sharp picture that once measured
 * as noisy (the report), and with a bright sky over the noise limit */
static const tx_t WIDE = { ON_AIR, .blank = -0.8, .sync = 0.95, .white = 2.5, .share = 0.08, .noise = 0.05 };
static const tx_t WIDE_SKY = { ON_AIR, .blank = -0.8, .sync = 0.95, .white = 2.5, .share = 0.5, .noise = 0.05 };
static const tx_t CARRIER = { .carrier = 1, .noise = 0.05 }, CARRIER_WEAK = { .carrier = 1, .noise = 0.65 };

static void begin(int flywheel, int std_pal) {
    memset(&d, 0, sizeof d);
    fm_cvbs_init(&d, (uint32_t)FS, 1);
    d.flywheel = flywheel; d.despike = 2;
    v = (video_t)VIDEO_INIT;
    fed = 0; phase = 0; seconds = 0; pal = std_pal;
}
static int seconds_of(const tx_t *t, int n) { int r = 0; while (n--) r = second(t); return r; }

static void on_the_air(int flywheel, int std_pal) {
    begin(flywheel, std_pal);
    CHECK(!seconds_of(&OFF, 3), "transmitter off: " SAYS);
    CHECK(last.on_time <= 10 && !video_link(&last, 0), "lines in noise: " SAYS);

    /* the report: the transmitter comes up after the goggles; the noise is measured around the steps' mean, so its
     * picture is clear, also when it is bright */
    const int r = seconds_of(&WIDE, 3);
    CHECK(last.noise < NOISE_CLEAR && last.clear * 2 > last.fields, "the reported transmitter measures as noisy: " SAYS);
    CHECK(r, "the reported transmitter: " SAYS);
    CHECK(last.on_time >= 90 && video_link(&last, 0), "its lines: " SAYS);
    seconds_of(&WIDE_SKY, 3);
    CHECK(last.noise < NOISE_CLEAR && last.clear * 2 > last.fields, "a bright sky measures as noisy: " SAYS);
    CHECK(v.video, "the same camera turned to the sky: " SAYS);

    CHECK(!seconds_of(&OFF, 3), "transmitter off again: " SAYS);
    for (int i = 0; i < 3; i++) CHECK(!second(&CARRIER), "a carrier without video: " SAYS);
    for (int i = 0; i < 3; i++) CHECK(!second(&CARRIER_WEAK), "a weak carrier without video: " SAYS);
    CHECK(last.noise >= NOISE_CLEAR && last.noise < NOISE_ONLY, "not between the limits: " SAYS);
    CHECK(last.on_time <= 10 && !video_link(&last, 0), "lines on a carrier: " SAYS);
    for (int i = 0; i < 5; i++) CHECK(!second(&OFF), "noise alone: " SAYS);
    CHECK(seconds_of(&GOOD, 2), "an ordinary picture: " SAYS);
    CHECK(!seconds_of(&OFF, 3), "transmitter off after a picture: " SAYS);
}

/* At the edge of range good and bad seconds alternate: what is on the screen stays, either way */
static void edge_of_range(void) {
    const video_second_t good = { .fields = 60, .noise = 15, .syncs = 200, .on_time = 70 }, bad = { .fields = 60, .noise = 19, .syncs = 40, .on_time = 20 };
    for (int from = 0; from < 2; from++) {
        v = (video_t){ .video = from };
        for (int i = 0; i < 20; i++) CHECK(video_next(&v, i & 1 ? &bad : &good, 0) == from, "turned %s in second %d", from ? "off" : "on", i);
    }
    CHECK(!video_next(&v, &bad, 0) && !video_next(&v, &bad, 0), "two bad seconds");
    CHECK(!video_next(&v, &good, 0) && video_next(&v, &good, 0), "two good seconds");
}

/* The first second comes in quarters: its lines alone decide nothing, its clear fields do */
static void first_second(void) {
    const video_second_t lines = { .fields = 15, .noise = 12, .syncs = 200, .on_time = 95 }, clear = { .fields = 15, .clear = 15, .syncs = 240, .on_time = 95 };
    CHECK(!video_link(&lines, 1) && video_link(&lines, 0), "a link by a quarter second's lines");
    CHECK(video_link(&clear, 1), "no link with clear fields");
    v = (video_t){ .video = 0 };
    for (int i = 0; i < 4; i++) CHECK(!video_next(&v, &lines, 1), "on in quarter %d", i);
    CHECK(!video_next(&v, &lines, 0) && video_next(&v, &lines, 0), "two seconds after the first");
}

int main(void) {
    tables();
    on_the_air(1, 0);
    on_the_air(0, 1);       /* PAL without the flywheel: with it, after noise, the lines can stay on NTSC's period, a fault of its own */
    edge_of_range();
    first_second();
    if (fails) return 1;
    puts("video: ok");
    return 0;
}
