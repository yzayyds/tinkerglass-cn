// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ofdm_pair.h"

#if defined(__aarch64__)
#include <math.h>
#include <string.h>

#define FP16 __attribute__((target("fullfp16")))

#define COV_KEEP  0.6f     /* of the covariance from one update to the next */
#define COV_SYMS  6u        /* symbols between updates */
#define COV_EVERY 2u        /* one symbol of so many goes into it */
#define COV_SCALE (1.0f / 64.0f)    /* carriers' parts are tens, hundreds at most, with the ring's scale: the squares fit half precision */
#define PULL      2.5f      /* towards the phase of the mix that is best for all carriers together */
/* A step is 2^12 of the antennas' samples times w, and 1/4 in the ring; the one sum of hook/ap_mrc4.h, of length 89, is
 * 2^15 / OFDM_RING_F16_SCALE: so the mix has the same level as that one */
#define W_UNIT    (2048.0f / (89.0f * 16384.0f))
#define HALF      (OFDM_PAIR_N / 2)     /* the covariance and the mix are for every two carriers, the covariance over five such */

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double bessel(double x) {
    double s = 1.0, t = 1.0;
    for (int k = 1; k < 40; k++) { t *= (x / (2.0 * k)) * (x / (2.0 * k)); s += t; }
    return s;
}

static void mix_plain(ofdm_pair_t *p) {
    memset(p->v, 0, sizeof p->v);
    memset(p->e, 0, sizeof p->e);
    for (int i = 0; i < OFDM_PAIR_N; i++) p->v[0][i] = 1.0f;
    for (int i = 0; i < HALF; i++) p->e[0][i] = 1.0f;
    p->whole[0] = 1.0f;
    p->whole[1] = p->whole[2] = p->whole[3] = 0.0f;
}

void ofdm_pair_rs_init(ofdm_pair_rs_t *p) {
    memset(p, 0, sizeof *p);
    /* the filter of ofdm_resample.c, of OFDM_PAIR_TAPS taps */
    const int up = OFDM_PAIR_UP, len = up * OFDM_PAIR_TAPS;
    const double fc = 12.9e6 / ((double)OFDM_PAIR_RATE * up), mid = (len - 1) * 0.5, beta = 2.5;
    double sum = 0.0;
    for (int pass = 0; pass < 2; pass++)
        for (int j = 0; j < len; j++) {
            const double t = j - mid, r = t / mid, arg = 1.0 - r * r;
            const double y = (t == 0.0 ? 2.0 * fc : sin(2.0 * M_PI * fc * t) / (M_PI * t)) * bessel(beta * sqrt(arg > 0.0 ? arg : 0.0));
            if (!pass) sum += y;
            else p->h[j % up][OFDM_PAIR_TAPS - 1 - j / up] = (float16_t)(y * up / sum);
        }
    p->fill = OFDM_PAIR_TAPS - 1;
}

void ofdm_pair_init(ofdm_pair_t *p) {
    memset(p, 0, sizeof *p);
    p->now.w[0][0][0] = p->now.w[1][1][0] = 1.0f;
    p->ni[0][0] = p->ni[1][0] = 1.0f;
    ofdm_pair_restart(p);
}

void ofdm_pair_restart(ofdm_pair_t *p) {
    memset(p->sum, 0, sizeof p->sum);
    memset(p->cov, 0, sizeof p->cov);
    p->n_sum = p->since = 0;
    mix_plain(p);
}

/* ---- Samples ---- */

/* Two samples' 5 bytes: each part's two bytes to a lane (I a, Q a, I b, Q b and the next one's) and its 5 bits to the top */
#define PARTS_AT  { 1, 2, 0, 1, 1, 2, 0, 1,  3, 4, 2, 3, 4, 255, 3, 4 }
#define PARTS_UP  { 11 - 2, 11 - 0, 11 - 7, 11 - 5,  11 - 6, 11 - 4, 11 - 3, 11 - 1 }

static inline int16x8_t parts(const uint8_t *src, uint8x16_t at, int16x8_t up) {
    return vshlq_s16(vreinterpretq_s16_u8(vqtbl1q_u8(vld1q_u8(src), at)), up);     /* (the bits below the 5 are others') */
}

/* A frame's mean, in steps times 2^11: two samples of every eight do, 35 dB below the signal. That a truncated part
 * stands for the middle of its step is in it too. */
static int16x8_t frame_mean(const uint8_t *src, size_t n, uint8x16_t at, int16x8_t up) {
    int16x8_t s = vdupq_n_s16(0);
    size_t k = 0;
    if (n > 2048u * 8u) n = 2048u * 8u;         /* (16 bits hold 2047 of the parts) */
    for (; (k + 1) * 8 <= n && k < 2047u; k++) s = vsraq_n_s16(s, parts(src + 20 * k, at, up), 11);
    if (!k) return s;
    const int32x4_t t = vaddl_s16(vget_low_s16(s), vget_high_s16(s));
    const int16x4_t m = vmovn_s32(vcvtnq_s32_f32(vmulq_n_f32(vcvtq_f32_s32(t), 1024.0f / (float)k)));
    return vcombine_s16(m, m);
}

#define UNIT 13             /* a step, 2^11 here, is then 1/4 in the ring: a level like one antenna's */
static size_t resample_block(ofdm_pair_rs_t *p, const uint8_t *src, size_t n, int last, int16x8_t mean, ofdm_cf16_t *a, ofdm_cf16_t *b);

FP16 size_t ofdm_pair_resample(ofdm_pair_rs_t *p, const uint8_t *src, size_t n, ofdm_cf16_t *a, ofdm_cf16_t *b) {
    static const uint8_t AT[16] = PARTS_AT;
    static const int16_t UP[8] = PARTS_UP;
    n &= ~(size_t)1;
    const int16x8_t mean = frame_mean(src, n, vld1q_u8(AT), vld1q_s16(UP));
    size_t out = 0;
    while (n > 0) {
        const size_t m = n < OFDM_PAIR_BLOCK ? n : OFDM_PAIR_BLOCK;
        out += resample_block(p, src, m, m == n, mean, a + out, b + out);
        src += m / 2 * 5;
        n -= m;
    }
    return out;
}

FP16 static size_t resample_block(ofdm_pair_rs_t *p, const uint8_t *src, size_t n, int last, int16x8_t mean, ofdm_cf16_t *a, ofdm_cf16_t *b) {
    static const uint8_t AT[16] = PARTS_AT;
    static const int16_t UP[8] = PARTS_UP;
    const uint8x16_t tab = vld1q_u8(AT);
    const int16x8_t up = vld1q_s16(UP), top = vdupq_n_s16((int16_t)0xf800);
    float16_t *d = p->x[p->fill];
    size_t i = 0;
    const size_t safe = last ? (n > 8 ? n - 8 : 0) : n;        /* 16 bytes are read for 5 */
#define UNPACK(K) vcvtq_n_f16_s16(vqsubq_s16(vandq_s16(parts(src + 5 * K, tab, up), top), mean), UNIT)
    for (; i + 8 <= safe; i += 8, d += 32, src += 20) {
        const float16x8_t x0 = UNPACK(0), x1 = UNPACK(1), x2 = UNPACK(2), x3 = UNPACK(3);
        vst1q_f16(d, x0); vst1q_f16(d + 8, x1); vst1q_f16(d + 16, x2); vst1q_f16(d + 24, x3);
    }
    for (; i + 2 <= n; i += 2, d += 8, src += 5) {
        uint8_t t[16] = { 0 };
        memcpy(t, src, 5);
        vst1q_f16(d, vcvtq_n_f16_s16(vqsubq_s16(vandq_s16(parts(t, tab, up), top), mean), UNIT));
    }
#undef UNPACK
    const int fill = p->fill + (int)n;

    int at = 0;                     /* the oldest of the next output's samples */
    uint32_t ph = p->ph;
    size_t out = 0;
#define TAPS(Y) const float16_t *const s##Y = p->x[at]; const float16x4_t h##Y = vld1_f16(p->h[ph]); \
        ph += OFDM_PAIR_DOWN - OFDM_PAIR_UP; at++; if (ph >= OFDM_PAIR_UP) { ph -= OFDM_PAIR_UP; at++; } \
        float16x4_t y##Y = vmul_lane_f16(vld1_f16(s##Y), h##Y, 0)
#define TAP(Y, K) y##Y = vfma_lane_f16(y##Y, vld1_f16(s##Y + 4 * K), h##Y, K)
#define PUT(Y) vst1_lane_u32((uint32_t *)(void *)(a + out + Y), vreinterpret_u32_f16(y##Y), 0); \
               vst1_lane_u32((uint32_t *)(void *)(b + out + Y), vreinterpret_u32_f16(y##Y), 1)
    while (at + 2 * 4 + OFDM_PAIR_TAPS <= fill) {       /* four at once: the sums' chains side by side */
        TAPS(0); TAPS(1); TAPS(2); TAPS(3);
        TAP(0, 1); TAP(1, 1); TAP(2, 1); TAP(3, 1);
        TAP(0, 2); TAP(1, 2); TAP(2, 2); TAP(3, 2);
        TAP(0, 3); TAP(1, 3); TAP(2, 3); TAP(3, 3);
        PUT(0); PUT(1); PUT(2); PUT(3);
        out += 4;
    }
    while (at + OFDM_PAIR_TAPS <= fill) {
        TAPS(0);
        TAP(0, 1); TAP(0, 2); TAP(0, 3);
        PUT(0);
        out++;
    }
#undef TAPS
#undef TAP
#undef PUT
    if (at > fill) at = fill;       /* (cannot be: the last output left at most one sample too few) */
    p->ph = ph;
    p->fill = fill - at;
    memmove(p->x, p->x[at], (size_t)p->fill * sizeof p->x[0]);
    return out;
}

/* ---- Weights ---- */

typedef struct { float r, i; } cx_t;
static inline cx_t mul(cx_t a, cx_t b) { return (cx_t){ a.r * b.r - a.i * b.i, a.r * b.i + a.i * b.r }; }

/* A B^H of two 2 x 4 */
static void gram(const float a[2][4][2], const float b[2][4][2], cx_t g[2][2]) {
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++) {
            cx_t s = { 0, 0 };
            for (int k = 0; k < 4; k++) {
                const cx_t q = mul((cx_t){ a[i][k][0], a[i][k][1] }, (cx_t){ b[j][k][0], -b[j][k][1] });
                s.r += q.r; s.i += q.i;
            }
            g[i][j] = s;
        }
}

static int inverse(const cx_t m[2][2], cx_t o[2][2]) {     /* of a hermitian one */
    const float det = m[0][0].r * m[1][1].r - (m[0][1].r * m[0][1].r + m[0][1].i * m[0][1].i);
    if (!(det > 1e-3f * m[0][0].r * m[1][1].r)) return 0;
    const float k = 1.0f / det;
    o[0][0] = (cx_t){ m[1][1].r * k, 0 };
    o[1][1] = (cx_t){ m[0][0].r * k, 0 };
    o[0][1] = (cx_t){ -m[0][1].r * k, -m[0][1].i * k };
    o[1][0] = (cx_t){ -m[1][0].r * k, -m[1][0].i * k };
    return 1;
}

void ofdm_pair_weights(ofdm_pair_t *p, const struct iqp_pair_prelude *w, uint64_t at) {
    ofdm_pair_w_t *q = &p->wait[p->w_in % OFDM_PAIR_WAIT];
    if (p->w_in - p->w_out == OFDM_PAIR_WAIT) p->w_out++;
    for (int i = 0; i < 2; i++)
        for (int a = 0; a < 4; a++) { q->w[i][a][0] = w->w[i][a][0] * W_UNIT; q->w[i][a][1] = w->w[i][a][1] * W_UNIT; }
    q->at = at;
    p->w_in++;
}

/* Four real rows of n, a multiple of 8, times a 4 x 4 */
FP16 static void turn4(float16_t *restrict r, const float16_t k[4][4], int n) {
    const float16x4_t k0 = vld1_f16(k[0]), k1 = vld1_f16(k[1]), k2 = vld1_f16(k[2]), k3 = vld1_f16(k[3]);
    for (int i = 0; i < n; i += 8) {
        const float16x8_t a = vld1q_f16(r + i), b = vld1q_f16(r + n + i), c = vld1q_f16(r + 2 * n + i), d = vld1q_f16(r + 3 * n + i);
#define ROW(K) vfmaq_lane_f16(vfmaq_lane_f16(vfmaq_lane_f16(vmulq_lane_f16(a, K, 0), b, K, 1), c, K, 2), d, K, 3)
        const float16x8_t e = ROW(k0), f = ROW(k1), g = ROW(k2), h = ROW(k3);
#undef ROW
        vst1q_f16(r + i, e); vst1q_f16(r + n + i, f); vst1q_f16(r + 2 * n + i, g); vst1q_f16(r + 3 * n + i, h);
    }
}

/* The covariance and the mix as they are with the new weights: what the two old sums knew of the antennas the new ones
 * are told; what lies in none of the old is new and comes with the symbols. */
FP16 static void change(ofdm_pair_t *p, const ofdm_pair_w_t *to) {
    if (!memcmp(p->now.w, to->w, sizeof to->w)) return;
    cx_t no[2][2], oo[2][2], oi[2][2], nn[2][2], inv[2][2], t[2][2], u[2][2];
    gram(to->w, p->now.w, no);
    gram(p->now.w, p->now.w, oo);
    gram(to->w, to->w, nn);
    /* no two sums, or a mix of them above 64 a part, which no antennas' samples of 8 bits ask for: not the radio's weights.
     * Those of before go on */
    if (!inverse(nn, inv) || inv[0][0].r + inv[1][1].r > 64.0f * 64.0f) return;
    p->ni[0][0] = inv[0][0].r; p->ni[1][0] = inv[1][1].r; p->ni[2][0] = inv[0][1].r; p->ni[2][1] = inv[0][1].i;
    const int ok = p->have && inverse(oo, oi);
    p->now = *to;
    p->have = 1;
    if (!ok) { ofdm_pair_restart(p); return; }
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++) {
            const cx_t a = mul(no[i][0], oi[0][j]), b = mul(no[i][1], oi[1][j]);        /* T = N O^H (O O^H)^-1 */
            const cx_t c = mul(inv[i][0], no[0][j]), d = mul(inv[i][1], no[1][j]);      /* U = (N N^H)^-1 N O^H */
            t[i][j] = (cx_t){ a.r + b.r, a.i + b.i };
            u[i][j] = (cx_t){ c.r + d.r, c.i + d.i };
        }
    for (int c = 0; c < 4; c++)     /* what came since the last update goes the same way: one to turn */
        for (int n = 0; n < HALF; n++) { p->cov[c][n] += p->sum[c][n]; p->sum[c][n] = 0; }
    /* T R T^H, R = [aa, conj x; x, bb], written out for its three parts. Only its shape matters: after a fall of the
     * level T is large, and the old part would leave half precision */
    {
        float16_t k[4][4];          /* of aa, bb, re x, im x in each */
        float big = 1.0f;
        for (int i = 0; i < 4; i++) big += t[i >> 1][i & 1].r * t[i >> 1][i & 1].r + t[i >> 1][i & 1].i * t[i >> 1][i & 1].i;
        const float less = big > 8.0f ? sqrtf(8.0f / big) : 1.0f;
        for (int i = 0; i < 4; i++) { t[i >> 1][i & 1].r *= less; t[i >> 1][i & 1].i *= less; }
        for (int i = 0; i < 2; i++) {
            const cx_t l = t[i][0], m = t[i][1], e = mul(m, (cx_t){ l.r, -l.i });
            k[i][0] = (float16_t)(l.r * l.r + l.i * l.i);
            k[i][1] = (float16_t)(m.r * m.r + m.i * m.i);
            k[i][2] = (float16_t)(2.0f * e.r);
            k[i][3] = (float16_t)(-2.0f * e.i);
        }
        const cx_t e = mul(t[1][0], (cx_t){ t[0][0].r, -t[0][0].i }), f = mul(t[1][1], (cx_t){ t[0][1].r, -t[0][1].i });
        const cx_t g = mul(t[1][1], (cx_t){ t[0][0].r, -t[0][0].i }), h = mul(t[1][0], (cx_t){ t[0][1].r, -t[0][1].i });
        k[2][0] = (float16_t)e.r; k[2][1] = (float16_t)f.r; k[2][2] = (float16_t)(g.r + h.r); k[2][3] = (float16_t)(h.i - g.i);
        k[3][0] = (float16_t)e.i; k[3][1] = (float16_t)f.i; k[3][2] = (float16_t)(g.i + h.i); k[3][3] = (float16_t)(g.r - h.r);
        turn4(p->cov[0], k, HALF);
    }
    {
        const cx_t a = { p->whole[0], p->whole[1] }, b = { p->whole[2], p->whole[3] };
        float16_t k[4][4];
        for (int i = 0; i < 2; i++) {
            const cx_t e = mul(u[i][0], a), f = mul(u[i][1], b);
            p->whole[2 * i] = e.r + f.r;
            p->whole[2 * i + 1] = e.i + f.i;
            k[2 * i][0] = k[2 * i + 1][1] = (float16_t)u[i][0].r;
            k[2 * i][1] = (float16_t)-u[i][0].i; k[2 * i + 1][0] = (float16_t)u[i][0].i;
            k[2 * i][2] = k[2 * i + 1][3] = (float16_t)u[i][1].r;
            k[2 * i][3] = (float16_t)-u[i][1].i; k[2 * i + 1][2] = (float16_t)u[i][1].i;
        }
        turn4(p->e[0], k, HALF);
        turn4(p->v[0], k, OFDM_PAIR_N);
    }
}

/* ---- Carriers ---- */

/* x with four more at either end, the circle closed */
static inline void around(const float16_t *restrict s, float16_t *restrict x) {
    memcpy(x, s + HALF - 4, 4 * sizeof *x);
    memcpy(x + 4, s, HALF * sizeof *x);
    memcpy(x + 4 + HALF, s, 4 * sizeof *x);
}

/* The same for the sum over all carriers, as the radio's own one sum would be */
static void update_whole(ofdm_pair_t *p) {
    float q[4];
    for (int c = 0; c < 4; c++) {
        float32x4_t t = vdupq_n_f32(0.0f), u = t;       /* a thousand of them would leave half precision */
        for (int i = 0; i < HALF; i += 16) {
            const float16x8_t x = vaddq_f16(vld1q_f16(p->cov[c] + i), vld1q_f16(p->cov[c] + i + 8));
            t = vaddq_f32(t, vcvt_f32_f16(vget_low_f16(x)));
            u = vaddq_f32(u, vcvt_high_f32_f16(x));
        }
        q[c] = vaddvq_f32(vaddq_f32(t, u));
        uint32_t bits;                  /* (no test for a number that is none lives through -ffast-math) */
        memcpy(&bits, &q[c], sizeof bits);
        if ((bits & 0x7f800000u) == 0x7f800000u) { ofdm_pair_restart(p); return; }      /* it would never leave again */
    }
    const cx_t a = { p->whole[0], p->whole[1] }, b = { p->whole[2], p->whole[3] };
    const cx_t e = mul((cx_t){ q[2], -q[3] }, b), f = mul((cx_t){ q[2], q[3] }, a);
    const cx_t ya = { q[0] * a.r + e.r, q[0] * a.i + e.i }, yb = { q[1] * b.r + f.r, q[1] * b.i + f.i };
    const cx_t g = { p->ni[2][0], p->ni[2][1] }, h = mul(g, yb), k = mul((cx_t){ g.r, -g.i }, ya);
    const cx_t za = { p->ni[0][0] * ya.r + h.r, p->ni[0][0] * ya.i + h.i }, zb = { p->ni[1][0] * yb.r + k.r, p->ni[1][0] * yb.i + k.i };
    /* v^H N v = v^H y for v = N^-1 y */
    const float l = za.r * ya.r + za.i * ya.i + zb.r * yb.r + zb.i * yb.i;
    if (!(l > 1e-20f)) return;
    const float s = 1.0f / sqrtf(l);
    p->whole[0] = za.r * s; p->whole[1] = za.i * s; p->whole[2] = zb.r * s; p->whole[3] = zb.i * s;
}

/* v = N^-1 R v, of length 1 against the noise, so that the mix's noise is the same on every carrier and a notch stays
 * one. Its phase is free, carrier by carrier, but must be smooth over them, as the equalizer knows the channel only
 * every eighth: so the last v is smoothed over its neighbours first (and where there is no signal, around carrier 0,
 * takes theirs on), and pulled towards the one mix for all carriers, whose channel has the antennas' own delays. Without
 * the pull the phases drift, and after a second the channel is too long to be followed. For every second
 * carrier; those between them get the mean. */
FP16 static void update(ofdm_pair_t *p) {
    float16_t r[4][HALF], o[4][HALF], x[HALF + 8];
    for (int c = 0; c < 4; c++)
        for (int i = 0; i < HALF; i += 8)
            vst1q_f16(p->cov[c] + i, vfmaq_n_f16(vld1q_f16(p->sum[c] + i), vld1q_f16(p->cov[c] + i), (float16_t)COV_KEEP));
    memset(p->sum, 0, sizeof p->sum);
    update_whole(p);
    for (int c = 0; c < 4; c++) {
        around(p->cov[c], x);
        for (int j = 0; j < HALF; j += 8) {
            const float16x8_t a = vaddq_f16(vld1q_f16(x + j + 2), vld1q_f16(x + j + 3)), b = vaddq_f16(vld1q_f16(x + j + 5), vld1q_f16(x + j + 6));
            vst1q_f16(r[c] + j, vaddq_f16(vaddq_f16(a, b), vld1q_f16(x + j + 4)));
        }
        around(p->e[c], x);
        const float16x8_t pull = vdupq_n_f16((float16_t)(2.0f * PULL * p->whole[c]));
        for (int j = 0; j < HALF; j += 8) {
            const float16x8_t side = vaddq_f16(vld1q_f16(x + j + 3), vld1q_f16(x + j + 5));
            vst1q_f16(o[c] + j, vfmaq_n_f16(vfmaq_n_f16(pull, vld1q_f16(x + j + 4), (float16_t)1.5f), side, (float16_t)0.25f));
        }
    }
    const float ga = p->ni[0][0], gb = p->ni[1][0], gr = p->ni[2][0], gi = p->ni[2][1];
    /* N = its inverse's: to have the noise's length of v */
    const float det = 1.0f / (ga * gb - gr * gr - gi * gi), na = gb * det, nb = ga * det, nr = -gr * det, ni = -gi * det;
    for (int i = 0; i + 4 <= HALF; i += 4) {
        const float32x4_t aa = vcvt_f32_f16(vld1_f16(r[0] + i)), bb = vcvt_f32_f16(vld1_f16(r[1] + i));
        const float32x4_t xr = vcvt_f32_f16(vld1_f16(r[2] + i)), xi = vcvt_f32_f16(vld1_f16(r[3] + i));
        const float32x4_t ar = vcvt_f32_f16(vld1_f16(o[0] + i)), ai = vcvt_f32_f16(vld1_f16(o[1] + i));
        const float32x4_t br = vcvt_f32_f16(vld1_f16(o[2] + i)), bi = vcvt_f32_f16(vld1_f16(o[3] + i));
        /* R v: R = [aa, conj x; x, bb] */
        const float32x4_t yar = vfmaq_f32(vfmaq_f32(vmulq_f32(aa, ar), xr, br), xi, bi);
        const float32x4_t yai = vfmsq_f32(vfmaq_f32(vmulq_f32(aa, ai), xr, bi), xi, br);
        const float32x4_t ybr = vfmsq_f32(vfmaq_f32(vmulq_f32(bb, br), xr, ar), xi, ai);
        const float32x4_t ybi = vfmaq_f32(vfmaq_f32(vmulq_f32(bb, bi), xr, ai), xi, ar);
        /* N^-1 of it: [ga, g; conj g, gb] */
        const float32x4_t zar = vfmsq_n_f32(vfmaq_n_f32(vmulq_n_f32(yar, ga), ybr, gr), ybi, gi);
        const float32x4_t zai = vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(yai, ga), ybi, gr), ybr, gi);
        const float32x4_t zbr = vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(ybr, gb), yar, gr), yai, gi);
        const float32x4_t zbi = vfmsq_n_f32(vfmaq_n_f32(vmulq_n_f32(ybi, gb), yai, gr), yar, gi);
        /* v^H N v */
        const float32x4_t pa = vfmaq_f32(vmulq_f32(zar, zar), zai, zai), pb = vfmaq_f32(vmulq_f32(zbr, zbr), zbi, zbi);
        const float32x4_t cr = vfmaq_f32(vmulq_f32(zar, zbr), zai, zbi), ci = vfmsq_f32(vmulq_f32(zai, zbr), zar, zbi);   /* za conj(zb) */
        float32x4_t l = vfmaq_n_f32(vmulq_n_f32(pa, na), pb, nb);
        l = vfmaq_n_f32(vfmaq_n_f32(l, cr, 2.0f * nr), ci, 2.0f * ni);
        l = vmaxq_f32(l, vdupq_n_f32(1e-20f));
        float32x4_t s = vrsqrteq_f32(l);
        s = vmulq_f32(s, vrsqrtsq_f32(vmulq_f32(l, s), s));
        vst1_f16(p->e[0] + i, vcvt_f16_f32(vmulq_f32(zar, s)));
        vst1_f16(p->e[1] + i, vcvt_f16_f32(vmulq_f32(zai, s)));
        vst1_f16(p->e[2] + i, vcvt_f16_f32(vmulq_f32(zbr, s)));
        vst1_f16(p->e[3] + i, vcvt_f16_f32(vmulq_f32(zbi, s)));
    }
    for (int c = 0; c < 4; c++) {
        around(p->e[c], x);
        for (int j = 0; j < HALF; j += 8) {
            const float16x8_t a = vld1q_f16(x + j + 4);
            vst2q_f16(p->v[c] + 2 * j, ((float16x8x2_t){ { a, vmulq_n_f16(vaddq_f16(a, vld1q_f16(x + j + 5)), (float16_t)0.5f) } }));
        }
    }
}

/* The symbol's part of the covariance */
FP16 static void learn(ofdm_pair_t *p, const float16_t *ar, const float16_t *ai, const float16_t *br, const float16_t *bi) {
    const float16_t sc = (float16_t)COV_SCALE;
    for (int i = 0; i < OFDM_PAIR_N; i += 16) {
        float16x8_t q[2][4];
        for (int k = 0; k < 2; k++) {
            const float16x8_t sr = vmulq_n_f16(vld1q_f16(ar + i + 8 * k), sc), si = vmulq_n_f16(vld1q_f16(ai + i + 8 * k), sc);
            const float16x8_t tr = vmulq_n_f16(vld1q_f16(br + i + 8 * k), sc), ti = vmulq_n_f16(vld1q_f16(bi + i + 8 * k), sc);
            q[k][0] = vfmaq_f16(vmulq_f16(sr, sr), si, si);
            q[k][1] = vfmaq_f16(vmulq_f16(tr, tr), ti, ti);
            q[k][2] = vfmaq_f16(vmulq_f16(tr, sr), ti, si);
            q[k][3] = vfmsq_f16(vmulq_f16(ti, sr), tr, si);
        }
        for (int c = 0; c < 4; c++) vst1q_f16(p->sum[c] + i / 2, vaddq_f16(vld1q_f16(p->sum[c] + i / 2), vpaddq_f16(q[0][c], q[1][c])));
    }
}

FP16 void ofdm_pair_mix(ofdm_pair_t *p, uint64_t at, float16_t *ar, float16_t *ai, const float16_t *br, const float16_t *bi) {
    while (p->w_in != p->w_out && p->wait[p->w_out % OFDM_PAIR_WAIT].at <= at + OFDM_PAIR_N / 2)
        change(p, &p->wait[p->w_out++ % OFDM_PAIR_WAIT]);
    const unsigned syms = p->since < 8u ? 1u : COV_SYMS;
    if (p->n_sum % COV_EVERY == 0u) learn(p, ar, ai, br, bi);
    if (++p->n_sum >= syms) {
        update(p);
        p->n_sum = 0;
        p->since++;
    }
    for (int i = 0; i < OFDM_PAIR_N; i += 8) {
        const float16x8_t xr = vld1q_f16(ar + i), xi = vld1q_f16(ai + i), yr = vld1q_f16(br + i), yi = vld1q_f16(bi + i);
        const float16x8_t cr = vld1q_f16(p->v[0] + i), ci = vld1q_f16(p->v[1] + i);
        const float16x8_t dr = vld1q_f16(p->v[2] + i), di = vld1q_f16(p->v[3] + i);
        vst1q_f16(ar + i, vfmaq_f16(vfmaq_f16(vfmaq_f16(vmulq_f16(cr, xr), ci, xi), dr, yr), di, yi));
        vst1q_f16(ai + i, vfmsq_f16(vfmaq_f16(vfmsq_f16(vmulq_f16(cr, xi), ci, xr), dr, yi), di, yr));
    }
}
#endif
