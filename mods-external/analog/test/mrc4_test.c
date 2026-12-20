// SPDX-License-Identifier: AGPL-3.0-or-later
/* mrc4_phase (four antennas' 8-bit I/Q, combined on the goggles) against one antenna's phase byte from its 16-bit samples
 * (as PHASE8 today): an FM signal at 15.36 MSPS on four receivers with their own phase, level, DC and noise, quantized
 * as the dump engine does (16-bit >> 4) with the strongest at our gain's aim. Fails if four equal antennas gain less
 * than 5 dB up to 18 dB CNR (4 dB above), two equal and two off less than 2.5 dB, or one strong and three weak or off
 * costs more than 0.5 dB. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../view/iq_pack.h"
#include "../view/mrc4.h"

#define FS 15.36e6
#define N  122800
#define FR 4094
static double gauss(void) { double u = (rand() + 1.0) / (RAND_MAX + 2.0), v = (rand() + 1.0) / (RAND_MAX + 2.0); return sqrt(-2 * log(u)) * cos(2 * M_PI * v); }
static int16_t sat16(double v) { long a = lrint(v); return (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a); }
static int8_t q8(int16_t v) { int a = v >> 4; return (int8_t)(a > 127 ? 127 : a < -128 ? -128 : a); }
static uint32_t g_sum;          /* of every combined phase byte: the same on any build, NEON or not */
static double snr(const int *got, const double *want, int n)
{
    double sg = 0, se = 0;
    for (int k = 3; k < n; k++) {
        double g = (got[k] + got[k - 1] + got[k - 2]) / 3.0, w = (want[k] + want[k - 1] + want[k - 2]) / 3.0;
        sg += w * w; se += (g - w) * (g - w);
    }
    return 10 * log10(sg / se);
}
/* cnr of the strongest; lv: each antenna's level against it in dB (-99 off) */
static void run(double cnr, const double lv[4], double *one, double *four)
{
    static int16_t X[N][8]; static double want[N], ph_at[N]; static int g1[N], g4[N];
    static int8_t buf[8 * FR]; static uint8_t lut[IQP_LUT_SIZE], out[FR]; static int built;
    if (!built) { iqp_build_phase_lut(lut); built = 1; }
    const double amp = 1500, sigma = amp / sqrt(2 * pow(10, cnr / 10));
    const double rot[4] = { 0, 1.3, -2.1, 0.7 }, dc[4][2] = { { 40, -25 }, { -30, 15 }, { 20, 35 }, { -10, -40 } };
    double ph = 0;
    for (int n = 0; n < N; n++) {
        const double t = n / FS, video = 0.5 + 0.4 * sin(2 * M_PI * 15734 * t) * sin(2 * M_PI * 0.9e6 * t);
        ph += 2 * M_PI * 3.0e6 * (video - 0.5) / FS; ph_at[n] = ph;
        for (int a = 0; a < 4; a++) {
            const double A = lv[a] < -90 ? 0 : amp * pow(10, lv[a] / 20);
            X[n][2 * a] = sat16(A * cos(ph + rot[a]) + sigma * gauss() + dc[a][0]);
            X[n][2 * a + 1] = sat16(A * sin(ph + rot[a]) + sigma * gauss() + dc[a][1]);
        }
    }
    for (int n = 1; n < N; n++) want[n] = (ph_at[n] - ph_at[n - 1]) * 256 / (2 * M_PI);
    int prev = 0; mrc4_t m; mrc4_reset(&m);
    for (int f0 = 0; f0 + FR <= N; f0 += FR) {
        uint32_t pk = 0;
        for (int k = 0; k < FR; k += 16) IQP_PEAK_UPDATE(pk, ((uint32_t)(uint16_t)X[f0 + k][0]) | ((uint32_t)(uint16_t)X[f0 + k][1] << 16));
        const uint32_t sh = iqp_pick_shift(IQP_FMT_PHASE8, pk, 99);
        for (int k = 0; k < FR; k++) {
            const uint8_t o = (uint8_t)iqp_phase_byte(((uint32_t)(uint16_t)X[f0 + k][0]) | ((uint32_t)(uint16_t)X[f0 + k][1] << 16), sh, lut);
            g1[f0 + k] = (int8_t)(uint8_t)(o - prev); prev = o;
        }
    }
    prev = 0;
    for (int f0 = 0; f0 + FR <= N; f0 += FR) {
        for (int k = 0; k < FR; k++) for (int j = 0; j < 8; j++) buf[8 * k + j] = q8(X[f0 + k][j]);
        mrc4_phase(&m, buf, FR, lut, out);
        for (int k = 0; k < FR; k++) g_sum = g_sum * 31u + out[k];
        for (int k = 0; k < FR; k++) { g4[f0 + k] = (int8_t)(uint8_t)(out[k] - prev); prev = out[k]; }
    }
    const int n = N / FR * FR;
    *one = snr(g1 + FR, want + FR, n - FR); *four = snr(g4 + FR, want + FR, n - FR);
}
int main(void)
{
    int fails = 0; double a, b;
    static const struct { const char *name; double lv[4]; double cnr, min; } T[] = {
        { "4 equal", { 0, 0, 0, 0 }, 10, 5.0 }, { "4 equal", { 0, 0, 0, 0 }, 14, 5.0 }, { "4 equal", { 0, 0, 0, 0 }, 18, 5.0 },
        { "4 equal", { 0, 0, 0, 0 }, 24, 4.0 }, { "2 equal, 2 off", { 0, -99, 0, -99 }, 14, 2.5 },
        { "0 -3 -6 -10 dB", { 0, -3, -6, -10 }, 14, 2.0 }, { "1, 3 at -20 dB", { 0, -20, -20, -20 }, 12, -0.5 },
        { "1, 3 off", { 0, -99, -99, -99 }, 12, -0.5 },
    };
    printf("antennas          CNR   one: SNR dB  four: SNR dB   gain\n");
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; i++) {
        run(T[i].cnr, T[i].lv, &a, &b);
        printf("%-16s %4.0f      %6.1f       %6.1f     %+5.1f\n", T[i].name, T[i].cnr, a, b, b - a);
        if (b - a < T[i].min) fails++;
    }
    printf("checksum %08x\n", g_sum);
    printf(fails ? "FAILED %d\n" : "mrc4: ok\n", fails);
    return fails ? 1 : 0;
}
