// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../view/fm_cvbs_demod.c"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static fm_cvbs_demod_t d;
static int16_t line[CVBS_LINE_MAX];

static void signal_line(int pal, float span) {
    const double w = 2 * M_PI * (pal ? 4433618.75 : 3579545.45) / 15360000.;
    const int b = d.burst_s0[pal], n = d.burst_n[pal];
    for (int i = 0; i < CVBS_LINE_MAX; ++i) {
        double v = 0;
        if ((i >= b && i < b + n) || i >= d.geo_i0[pal]) v = span * BURST_NOM[pal] * cos(i * w);
        line[i] = (int16_t)lround(v * Q13_F);
    }
    d.detected_std = pal ? CVBS_STD_PAL : CVBS_STD_NTSC;
    d.sync_h_ema = span / SPAN_PER_SYNC[pal];
    d.cur_line = 30;
    d.burst_vote = BURST_VOTE_MAX;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

int main(int argc, char **argv) {
    fm_cvbs_init(&d, 15360000, 1);
    for (int pal = 0; pal <= 1; pal++) for (int level = 0; level < 5; level++) {
        const float span = .04f * (1 << level);
        signal_line(pal, span);
        d.burst_amp_ema = 0;
        decode_scanline(&d, line, CVBS_LINE_MAX, 0);
        const double expected = hypot((double)d.burst_prev_c, (double)d.burst_prev_s);
        if (!d.color_locked || expected <= 0 || fabs(d.burst_amp_ema - expected) > expected * 2e-6) {
            fprintf(stderr, "%s span %.4f: amplitude %.8f, reference %.8f\n", pal ? "PAL" : "NTSC", span, d.burst_amp_ema, expected);
            if (argc == 1) return 1;
        }
    }
    if (argc == 2 && strcmp(argv[1], "--bench") == 0) {
        signal_line(0, 1.0f);
        for (int rep = 0; rep < 5; rep++) {
            double start = now();
            for (int j = 0; j < 30000; j++) {
                d.cur_line = 20 + j % 240;
                d.line_ctr++;
                decode_scanline(&d, line, CVBS_LINE_MAX, (j & 7) / 8.f);
            }
            printf("NTSC color line %.3f us, pixel %08x\n", (now() - start) * 1e6 / 30000, d.fb[127]);
        }
    }
    return 0;
}
