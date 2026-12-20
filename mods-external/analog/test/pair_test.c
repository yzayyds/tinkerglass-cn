// SPDX-License-Identifier: AGPL-3.0-or-later
/* pair_phase (two antennas' phase bytes, combined on the goggles) against one antenna's phase byte (as PHASE8): an FM
 * signal at 15.36 MSPS on two receivers with their own phase, level, DC and noise. Fails if two equal antennas gain less
 * than 2.5 dB up to 18 dB CNR (2 dB above), or a weak or missing second antenna costs more than 0.5 dB. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../view/iq_pack.h"
#include "../view/pair.h"

#define FS 15.36e6
#define N  120000
#define FR 8182
static double gauss(void) { double u = (rand() + 1.0) / (RAND_MAX + 2.0), v = (rand() + 1.0) / (RAND_MAX + 2.0); return sqrt(-2 * log(u)) * cos(2 * M_PI * v); }
static uint32_t word(double i, double q) { int a = (int)lrint(i), b = (int)lrint(q); a = a > 32767 ? 32767 : a < -32768 ? -32768 : a; b = b > 32767 ? 32767 : b < -32768 ? -32768 : b; return ((uint32_t)a & 0xffffu) | ((uint32_t)b << 16); }
static double snr(const int *got, const double *want, int n)
{
    double sg = 0, se = 0; int clicks = 0;
    for (int k = 3; k < n; k++) {
        double g = (got[k] + got[k - 1] + got[k - 2]) / 3.0, w = (want[k] + want[k - 1] + want[k - 2]) / 3.0;
        sg += w * w; se += (g - w) * (g - w); if (fabs(got[k] - want[k]) > 64) clicks++;
    }
    (void)clicks; return 10 * log10(sg / se);
}
/* cnr: dB of each antenna; gb: b's level against a's (dB, -99 = off); returns {single, pair} SNR in dB */
static void run(double cnr, double gb, double *one, double *two)
{
    static uint32_t A[N], Bw[N]; static double want[N], ph_at[N]; static int g1[N], g2[N];
    static uint8_t lut[IQP_LUT_SIZE], buf[IQP_PH8X2_PRELUDE + 2 * FR], out[FR]; static int built;
    if (!built) { iqp_build_phase_lut(lut); built = 1; }
    const double amp = 600, sigma = amp / sqrt(2 * pow(10, cnr / 10)), ab = gb < -90 ? 0 : amp * pow(10, gb / 20), rot = 1.3;
    double ph = 0;
    for (int n = 0; n < N; n++) {
        const double t = n / FS, video = 0.5 + 0.4 * sin(2 * M_PI * 15734 * t) * sin(2 * M_PI * 0.9e6 * t);
        const double f = 3.0e6 * (video - 0.5);
        ph += 2 * M_PI * f / FS; ph_at[n] = ph;
        A[n] = word(amp * cos(ph) + sigma * gauss() + 40, amp * sin(ph) + sigma * gauss() - 25);
        Bw[n] = word(ab * cos(ph + rot) + sigma * gauss() - 30, ab * sin(ph + rot) + sigma * gauss() + 15);
    }
    for (int n = 1; n < N; n++) want[n] = (ph_at[n] - ph_at[n - 1]) * 256 / (2 * M_PI);
    for (int mode = 0; mode < 2; mode++) {
        pair_t p; pair_reset(&p);
        int *got = mode ? g2 : g1; int prev = 0;
        for (int f0 = 0; f0 + FR <= N; f0 += FR) {
            uint32_t pa = 0, pb = 0; for (int k = 0; k < FR; k += 16) { IQP_PEAK_UPDATE(pa, A[f0 + k]); IQP_PEAK_UPDATE(pb, Bw[f0 + k]); }
            const uint32_t sa = iqp_pick_shift(IQP_FMT_PHASE8, pa, 99), sb = iqp_pick_shift(IQP_FMT_PHASE8, pb, 99);
            buf[0] = 1; buf[1] = (uint8_t)sb; buf[2] = mode ? IQP_PH8X2_PAIR : 0; buf[3] = 0;
            for (int k = 0; k < FR; k++) {
                buf[IQP_PH8X2_PRELUDE + 2 * k] = (uint8_t)iqp_phase_byte(A[f0 + k], sa, lut);
                buf[IQP_PH8X2_PRELUDE + 2 * k + 1] = mode ? (uint8_t)iqp_phase_byte(Bw[f0 + k], sb, lut) : 0;
            }
            pair_phase(&p, buf, FR, 0, lut, out);
            for (int k = 0; k < FR; k++) { int d = (int8_t)(uint8_t)(out[k] - prev); prev = out[k]; got[f0 + k] = d; }
        }
    }
    const int n = N / FR * FR;
    *one = snr(g1 + FR, want + FR, n - FR); *two = snr(g2 + FR, want + FR, n - FR);
}
int main(void)
{
    int fails = 0; double a, b;
    printf("CNR    b level     one: SNR dB   two: SNR dB   gain\n");
    const double C[] = { 10, 14, 18, 24, 30 };
    for (int i = 0; i < 5; i++) { run(C[i], 0, &a, &b); printf("%4.0f dB  equal        %6.1f        %6.1f     %+5.1f\n", C[i], a, b, b - a); if (b - a < (C[i] <= 18 ? 2.5 : 2.0)) fails++;    /* above 18 dB the phase table's cells set the floor */ }
    run(12, -20, &a, &b); printf("  12 dB  b -20 dB     %6.1f        %6.1f     %+5.1f\n", a, b, b - a); if (b - a < -0.5) fails++;
    run(12, -99, &a, &b); printf("  12 dB  b off        %6.1f        %6.1f     %+5.1f\n", a, b, b - a); if (b - a < -0.5) fails++;
    printf(fails ? "FAILED %d\n" : "pair: ok\n", fails);
    return fails ? 1 : 0;
}
