/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Frames with an odd number of samples: the hook never sends one, a damaged header or a recording can. The resampler wrote
 * past its block then. For the overrun itself build it with ASan:
 *   cc -std=gnu11 -O2 -fsanitize=address -Iview -Igen test/resample_odd_test.c view/ofdm_resample.c -lm && ./a.out [whole.bin] */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../view/ofdm_resample.h"

#define TOTAL 400000u
static uint8_t src[TOTAL / 2 * 3 + 8];
static uint32_t seed = 1;
static unsigned rnd(unsigned n) { seed = seed * 1664525u + 1013904223u; return (unsigned)(((uint64_t)seed * n) >> 32); }

int main(int ac, char **av) {
    for (size_t i = 0; i < sizeof src; i++) src[i] = (uint8_t)rnd(256);
    for (int band = 0; band < 2; band++) {
        ofdm_resampler_t rs;
        assert(ofdm_resampler_init(&rs, 27000000, 0, band ? OFDM_BAND_WIDE : OFDM_BAND_NARROW) == 0);
        const size_t cap = ofdm_resampler_capacity(&rs, TOTAL);
        ofdm_cf_t *out = malloc(cap * sizeof *out);
        size_t in = 0, n = 0;
        while (in + 22000 < TOTAL) {                        /* whole frames: what has to stay bit for bit */
            const size_t m = 2u * (1000u + rnd(9000));
            n += ofdm_resampler_process_iq66(&rs, src + in / 2 * 3, m, 4, out + n);
            in += m;
            assert(n <= cap);
        }
        if (ac > 1) { FILE *f = fopen(av[1], band ? "ab" : "wb"); fwrite(out, sizeof *out, n, f); fclose(f); }
        const double ratio = (double)n / (double)in;
        for (int k = 0; k < 2000; k++) {                    /* and odd ones among them, of any length, after every kind of frame */
            const size_t m = rnd(3) ? 1u + rnd(21000) : 1u + rnd(5);
            const int f = (int)rnd(3);
            const size_t got = f == 0 ? ofdm_resampler_process_iq66(&rs, src, m, 4, out)
                             : f == 1 ? ofdm_resampler_process_iq44(&rs, src, m, 4, out)
                                      : ofdm_resampler_process_iq88(&rs, src, m, 4, out);
            assert(fabs((double)got - ratio * (double)m) < 64.0);
            for (size_t i = 0; i < got; i++) assert(isfinite(out[i].re) && isfinite(out[i].im));
        }
        free(out);
        ofdm_resampler_free(&rs);
    }
    puts("odd frames ok");
    return 0;
}
