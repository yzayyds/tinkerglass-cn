// SPDX-License-Identifier: AGPL-3.0-or-later
/* Two sums of the antennas made one per carrier (hook/ap_pair.h, view/ofdm_pair.h). On a 64-bit ARM machine:
 * cc -O2 -ffast-math -std=gnu11 -Iview -o pair_test test/pair_test.c view/ofdm_pair.c -lm && ./pair_test */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hook/ap_mrc4.h"
#include "../hook/ap_pair.h"
#include "../view/ofdm_pair.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); fails++; } } while (0)

#if defined(__aarch64__)
#define N    12672u
#define RING 24576u             /* records */
static uint32_t ring[RING * 2u];
static uint8_t  pay[N / 2u * 5u];

static double uni(void) { return (rand() + 1.0) / (RAND_MAX + 2.0); }
static double gauss(void) { return sqrt(-2.0 * log(uni())) * cos(2.0 * M_PI * uni()); }
static int finite16(const float16_t *x, int n) {        /* by the bits: -ffast-math knows no infinity */
    uint16_t v;
    for (int i = 0; i < n; i++) { memcpy(&v, x + i, 2); if ((v & 0x7c00u) == 0x7c00u) return 0; }
    return 1;
}

/* What the hook says its weights are is what it did: the sums from the packed samples against the antennas' own, for all
 * six choices of the pivots and over the end of the ring */
static void test_hook(void) {
    unsigned seen = 0;
    for (int t = 0; t < 60; t++) {
        double g[2][4][2], lev[4];
        for (int a = 0; a < 4; a++) lev[a] = (t % 6 < 1 || a == (t % 6) % 4 || a == (t / 6 + t) % 4) ? 1.0 : 0.05;
        for (int k = 0; k < 16; k++) g[k >> 3][(k >> 1) & 3][k & 1] = gauss() * lev[(k >> 1) & 3];
        for (uint32_t n = 0; n < RING; n++) {
            const double s[2][2] = { { gauss(), gauss() }, { gauss(), gauss() } };
            int8_t b[8];
            for (int a = 0; a < 4; a++)
                for (int c = 0; c < 2; c++) {
                    double v = 0.8 * gauss();
                    for (int i = 0; i < 2; i++) v += 10 * (g[i][a][0] * s[i][c] + (c ? g[i][a][1] : -g[i][a][1]) * s[i][c ^ 1]);
                    b[2 * a + c] = (int8_t)fmax(-127, fmin(127, rint(v)));
                }
            memcpy(&ring[2 * n], b, 8);
        }
        ap_pair_t p;
        ap_pair_reset(&p);
        const uint32_t rd = (RING - 5000u) * 8u;
        ap_pair_update(&p, ring, sizeof ring, rd, N);
        seen |= 1u << p.first;
        struct iqp_pair_prelude w;
        ap_pair_prelude(&p, &w);
        ap_pair_pack(&p.cr_a, p.first, ring, sizeof ring, rd, N, pay, 0);
        double err = 0, pow = 0, off[4] = { 0 };
        for (uint32_t n = 0; n < N; n++) {
            const uint8_t *q = pay + n / 2u * 5u;
            uint64_t v = 0;
            for (int k = 0; k < 5; k++) v |= (uint64_t)q[k] << (8 * k);
            v >>= 20u * (n & 1u);
            int8_t x[8];
            memcpy(x, &ring[(rd / 8u + n) % RING * 2u], 8);
            for (int i = 0; i < 2; i++)
                for (int c = 0; c < 2; c++) {
                    const int got = (int)((v >> (5 * (i + 2 * !c))) & 31u);     /* Q of a, Q of b, I of a, I of b */
                    double y = 0;
                    for (int a = 0; a < 4; a++) y += w.w[i][a][0] * x[2 * a + c] + (c ? w.w[i][a][1] : -w.w[i][a][1]) * x[2 * a + (c ^ 1)];
                    y /= 4096.0;
                    if (fabs(y) < 14) { const double e = (got ^ 16) - 16 + 0.5 - y; err += e * e; off[2 * i + c] += e; }
                    pow += y * y;
                }
        }
        for (int k = 0; k < 4; k++) err -= off[k] * off[k] / N;     /* (-q is had as ~q: a constant, gone with the mean) */
        CHECK(err / (4.0 * N) < 0.12);                              /* a step's own error is 1/12 */
        CHECK(pow / (4.0 * N) > 15 && pow / (4.0 * N) < 50);        /* 5.3 steps rms */
    }
    CHECK(seen == 63u);
}

/* Two antennas' directions that differ over the carriers: the mix is nearly as good as the best one of each */
static void test_mix(void) {
    static ofdm_pair_t p;
    ofdm_pair_init(&p);
    struct iqp_pair_prelude w = { { { { 400, 0 }, { 0, 0 }, { 120, 90 }, { -60, 30 } }, { { 0, 0 }, { 400, 0 }, { 10, -80 }, { 200, 100 } } } };
    ofdm_pair_weights(&p, &w, 0);
    double good = 0, best = 0;
    for (int s = 0; s < 400; s++) {
        if (s == 200) {         /* other weights half way: nothing is to be learned again */
            for (int a = 0; a < 4; a++) for (int c = 0; c < 2; c++) { const int16_t t = w.w[0][a][c]; w.w[0][a][c] = (int16_t)(t / 2); w.w[1][a][c] = (int16_t)(w.w[1][a][c] + t / 4); }
            ofdm_pair_weights(&p, &w, (uint64_t)s * 1056u);
        }
        static float16_t r[4][OFDM_PAIR_N];
        static double h[OFDM_PAIR_N][2][2];
        for (int n = 0; n < OFDM_PAIR_N; n++) {
            const double x[2] = { gauss(), gauss() };
            double an[4][2], y[2][2] = { { 0 } };
            for (int a = 0; a < 4; a++) {
                const double ph = 2 * M_PI * n * (a * 3 + 1) / 1024.0, m = 8 * (1 + 0.9 * cos(2 * M_PI * n * (a + 1) / 400.0));
                an[a][0] = m * cos(ph); an[a][1] = m * sin(ph);
            }
            double z[4][2];
            for (int a = 0; a < 4; a++) { z[a][0] = an[a][0] * x[0] - an[a][1] * x[1] + gauss(); z[a][1] = an[a][0] * x[1] + an[a][1] * x[0] + gauss(); }
            for (int i = 0; i < 2; i++) {
                h[n][i][0] = h[n][i][1] = 0;
                for (int a = 0; a < 4; a++) {
                    const double wr = w.w[i][a][0] / 400.0, wi = w.w[i][a][1] / 400.0;
                    y[i][0] += wr * z[a][0] - wi * z[a][1]; y[i][1] += wr * z[a][1] + wi * z[a][0];
                    h[n][i][0] += wr * an[a][0] - wi * an[a][1]; h[n][i][1] += wr * an[a][1] + wi * an[a][0];
                }
                r[2 * i][n] = (float16_t)y[i][0]; r[2 * i + 1][n] = (float16_t)y[i][1];
            }
        }
        ofdm_pair_mix(&p, (uint64_t)s * 1056u, r[0], r[1], r[2], r[3]);
        CHECK(finite16(r[0], OFDM_PAIR_N) && finite16(r[1], OFDM_PAIR_N));
        if (s < 20) continue;
        /* the SNR the mix has against the most the two sums hold: h^H N^-1 h */
        double nn[3] = { 0 }, ni = 0;                               /* W W^H: aa, bb, re and im of ab */
        for (int a = 0; a < 4; a++) {
            const double ar = w.w[0][a][0] / 400.0, ai = w.w[0][a][1] / 400.0, br = w.w[1][a][0] / 400.0, bi = w.w[1][a][1] / 400.0;
            nn[0] += ar * ar + ai * ai; nn[1] += br * br + bi * bi; nn[2] += ar * br + ai * bi; ni += ai * br - ar * bi;
        }
        const double det = nn[0] * nn[1] - nn[2] * nn[2] - ni * ni;
        for (int n = 0; n < OFDM_PAIR_N; n++) {
            const double *a = h[n][0], *b = h[n][1];
            const double vr = (double)p.v[0][n], vi = (double)p.v[1][n], ur = (double)p.v[2][n], ui = (double)p.v[3][n];
            const double sr = vr * a[0] + vi * a[1] + ur * b[0] + ui * b[1], si = vr * a[1] - vi * a[0] + ur * b[1] - ui * b[0];
            const double no = (vr * vr + vi * vi) * nn[0] + (ur * ur + ui * ui) * nn[1] + 2 * ((vr * ur + vi * ui) * nn[2] + (vi * ur - vr * ui) * -ni);
            const double cr = a[0] * b[0] + a[1] * b[1], ci = a[1] * b[0] - a[0] * b[1];        /* a conj(b) */
            const double top = (nn[1] * (a[0] * a[0] + a[1] * a[1]) + nn[0] * (b[0] * b[0] + b[1] * b[1]) - 2 * (cr * nn[2] + ci * ni)) / det;
            good += log10(1 + (sr * sr + si * si) / no);
            best += log10(1 + top);
        }
    }
    const double db = 10 * (best - good) / (380.0 * OFDM_PAIR_N);
    printf("mix: %.2f dB under the best of every carrier\n", db);
    CHECK(db < 0.6 && db > -0.05);
}

/* Whatever comes over USB, no number that is none may get out: the receiver behind does not stand it */
static void test_wild(void) {
    static ofdm_pair_t p;
    static ofdm_pair_rs_t rs;
    static ofdm_cf16_t a[N], b[N];
    static float16_t r[4][OFDM_PAIR_N];
    ofdm_pair_init(&p);
    ofdm_pair_rs_init(&rs);
    for (int t = 0; t < 300; t++) {
        struct iqp_pair_prelude w;
        const int kind = rand() % 5;
        for (int k = 0; k < 16; k++) {
            const int v = (int)(uni() * 65536) - 32768;
            w.w[k >> 3][(k >> 1) & 3][k & 1] = (int16_t)(kind == 0 ? v : kind == 1 ? v >> 12 : kind == 2 ? 0 : kind == 3 ? (k & 7 ? 0 : 32767) : v >> 6);
        }
        ofdm_pair_weights(&p, &w, (uint64_t)t * 1056u);
        for (size_t i = 0; i < sizeof pay; i++) pay[i] = (uint8_t)(kind == 4 ? 0xff * (rand() & 1) : rand() >> 7);
        const size_t n = 2u * (1u + (size_t)rand() % (N / 2u)), got = ofdm_pair_resample(&rs, pay, n, a, b);
        CHECK(got <= n);
        CHECK(finite16((const float16_t *)a, (int)got * 2) && finite16((const float16_t *)b, (int)got * 2));
        const double level = kind == 1 ? 30 : 5;            /* 5 bits hold no more: 11 a carrier, 362 all in one */
        for (int k = 0; k < 4 * OFDM_PAIR_N; k++) r[k / OFDM_PAIR_N][k % OFDM_PAIR_N] = (float16_t)(level * gauss());
        if (kind == 2) for (int c = 0; c < 4; c++) r[c][t % OFDM_PAIR_N] = 362.0f;
        ofdm_pair_mix(&p, (uint64_t)t * 1056u, r[0], r[1], r[2], r[3]);
        CHECK(finite16(r[0], 2 * OFDM_PAIR_N));
        CHECK(finite16(p.v[0], 4 * OFDM_PAIR_N));
        CHECK(finite16(p.cov[0], 2 * OFDM_PAIR_N));
        if (fails > 5) return;
    }
}

/* A stream that changes its format on the way: buffers of the sizes the viewer has (view.c, RADIO_FRAME_MAX), to the byte,
 * so that a build with -fsanitize=address tells. PAIR_TEST_UNCHECKED=1: without ofdm_pair_takes(), which has to end there */
static void test_mixed(void) {
    const size_t bytes = 32768u, hdr = sizeof(struct iqp_frame_hdr), room = (bytes + 4u) / 2u;
    const uint8_t F[] = { IQP_FMT_PAIR55, IQP_FMT_IQ66_27M, IQP_FMT_IQ44_27M, IQP_FMT_IQ88_27M, IQP_FMT_IQ44_30M, IQP_FMT_IQ8X4 };
    const int all = getenv("PAIR_TEST_UNCHECKED") != NULL;
    static ofdm_pair_rs_t rs;
    ofdm_pair_rs_init(&rs);
    uint8_t *f = malloc(bytes);
    ofdm_cf16_t *out = malloc(2u * room * sizeof *out);
    unsigned took = 0, left = 0;
    for (int t = 0; t < 3000; t++) {
        const uint8_t fmt = (uint8_t)(F[t < 40 ? 0 : rand() % 6] | (rand() & 3) << 4);
        uint32_t n = 65535u;                                    /* the most that this format has in a frame, or fewer */
        while (iqp_payload_bytes(fmt, n) > bytes - hdr) n--;
        if (rand() & 1) n = (uint32_t)rand() % (n + 1u);
        for (size_t i = 0; i < bytes; i += 7) f[i] = (uint8_t)rand();
        const int ok = ofdm_pair_takes(fmt, n, room);
        CHECK(ok == ((fmt & IQP_FMT_MASK) == IQP_FMT_PAIR55));
        if (!ok && !all) { left++; continue; }
        const size_t got = ofdm_pair_resample(&rs, f + hdr + sizeof(struct iqp_pair_prelude), n, out, out + room);
        CHECK(got <= room && got <= n + 1u);
        took++;
    }
    CHECK(took > 100 && (all || left > 100));
    CHECK(!ofdm_pair_takes(IQP_FMT_PAIR55, 4096u, 4095u) && !ofdm_pair_takes(IQP_FMT_PAIR55, 65535u, 1u << 20));
    free(f); free(out);
}

int main(void) {
    srand(7);
    test_hook();
    test_mix();
    test_mixed();
    for (unsigned s = 0; s < 20; s++) { srand(s); test_wild(); }
    puts(fails ? "pair: FAILED" : "pair: ok");
    return fails != 0;
}
#else
int main(void) { puts("pair: only for aarch64"); return 0; }
#endif
