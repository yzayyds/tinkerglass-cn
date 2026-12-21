// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * ap_mrc4.h — Sparrow2 AP/CP 4-antenna coherent Maximal-Ratio Combining (MRC4)
 *
 * Reads RXDFE 4-antenna 8-bit I/Q records ({ I0, Q0, I1, Q1, I2, Q2, I3, Q3 } as int8,
 * 8 bytes per 30.72 MS/s sample when all 4 antennas are armed with pk_cal_align()) and writes
 * combined 16-bit I/Q ([Q:i16 | I:i16], 4 bytes per sample, full 16-bit sum scale) to linear
 * LK SRAM for CP offload.
 *
 * Pure integer + Thumb-2 SIMD: zero floating point, zero libc, bit-identical host fallback.
 */
#ifndef TG_OPEN_OFDM_AP_MRC4_H
#define TG_OPEN_OFDM_AP_MRC4_H

#ifndef IQP_NO_STDINT
#include <stdint.h>
#endif
#include "../view/iq_pack.h"

#define AP_MRC4_LINES 16u     /* cache lines of 4 records a block: every record of a line costs one miss together */
#define AP_MRC4_RECS  (AP_MRC4_LINES * 4u)
#define AP_MRC4_NORM  89       /* |w| in Q7: 8 parts of it add up to at most sqrt(8) * 89 = 252, so no sum passes int16 */

typedef struct {
    /* First 6 words loaded via ldmia in ap_mrc4_combine_w_span — keep order & alignment! */
    uint32_t wr01, wr23;      /* packed int16 [wr1 | wr0], [wr3 | wr2] */
    uint32_t wi01, wi23;      /* packed int16 [wi1 | wi0], [wi3 | wi2] */
    uint32_t nwi01, nwi23;    /* packed int16 [-wi1 | -wi0], [-wi3 | -wi2] */
    int16_t  wr[4], wi[4];    /* Q7 complex weights, conj(v), of constant length AP_MRC4_NORM */
    int32_t  vr[4], vi[4];    /* the same in Q14: the next block's power iteration starts from it */
    uint32_t have;
    uint32_t ref;             /* strongest antenna: for the display only, the output's phase does not hang on it */
    uint32_t rf_peak;         /* max(|I|, |Q|) across all 4 chains on 12-bit (int8 << 4) scale */
    uint32_t peak1;           /* with fast: the last block's alone, rf_peak being that of the last two */
    uint32_t fast;            /* weights every frame (ap_mrc4_frame): half the lines and one turn a block */
    uint32_t out;             /* antennas left out because they clip, a bit each */
    uint32_t out_pow;         /* mean I^2 (= Q^2) of the combined 16-bit output */
} ap_mrc4_t;

static inline void ap_mrc4_pack_weights(ap_mrc4_t *m)
{
    m->wr01  = ((uint32_t)(uint16_t)m->wr[0]) | ((uint32_t)(uint16_t)m->wr[1] << 16);
    m->wr23  = ((uint32_t)(uint16_t)m->wr[2]) | ((uint32_t)(uint16_t)m->wr[3] << 16);
    m->wi01  = ((uint32_t)(uint16_t)m->wi[0]) | ((uint32_t)(uint16_t)m->wi[1] << 16);
    m->wi23  = ((uint32_t)(uint16_t)m->wi[2]) | ((uint32_t)(uint16_t)m->wi[3] << 16);
    m->nwi01 = ((uint32_t)(uint16_t)(-m->wi[0])) | ((uint32_t)(uint16_t)(-m->wi[1]) << 16);
    m->nwi23 = ((uint32_t)(uint16_t)(-m->wi[2])) | ((uint32_t)(uint16_t)(-m->wi[3]) << 16);
}

static inline void ap_mrc4_reset(ap_mrc4_t *m)
{
    for (uint32_t a = 0u; a < 4u; a++) {
        m->wr[a] = (a == 2u) ? AP_MRC4_NORM : 0;
        m->wi[a] = 0;
        m->vr[a] = (a == 2u) ? 16384 : 0;
        m->vi[a] = 0;
    }
    m->have    = 0u;
    m->ref     = 2u;
    m->rf_peak = 0u;
    m->peak1   = 0u;
    m->fast    = 0u;
    m->out     = 0u;
    m->out_pow = 0u;
    ap_mrc4_pack_weights(m);
}

/* z = [Q:i16 | I:i16]: re and im of a * conj(b), added to acc; and the larger of each unsigned byte */
#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
static inline int32_t ap_mrc4_re(uint32_t a, uint32_t b, int32_t acc)
{
    __asm__("smlad %0, %1, %2, %0" : "+r"(acc) : "r"(a), "r"(b));
    return acc;
}
static inline int32_t ap_mrc4_im(uint32_t a, uint32_t b, int32_t acc)
{
    __asm__("smlsdx %0, %2, %1, %0" : "+r"(acc) : "r"(a), "r"(b));
    return acc;
}
static inline uint32_t ap_mrc4_max8(uint32_t a, uint32_t b)
{
    uint32_t d;
    __asm__("uqsub8 %0, %1, %2" : "=r"(d) : "r"(b), "r"(a));
    return a + d;   /* a byte never passes 255: no carry */
}
#else
static inline int32_t ap_mrc4_re(uint32_t a, uint32_t b, int32_t acc)
{
    return acc + (int32_t)(int16_t)a * (int16_t)b + (int32_t)(int16_t)(a >> 16) * (int16_t)(b >> 16);
}
static inline int32_t ap_mrc4_im(uint32_t a, uint32_t b, int32_t acc)
{
    return acc + (int32_t)(int16_t)(a >> 16) * (int16_t)b - (int32_t)(int16_t)a * (int16_t)(b >> 16);
}
static inline uint32_t ap_mrc4_max8(uint32_t a, uint32_t b)
{
    uint32_t r = 0u;
    for (uint32_t s = 0u; s < 32u; s += 8u) {
        const uint32_t x = (a >> s) & 0xffu, y = (b >> s) & 0xffu;
        r |= (x > y ? x : y) << s;
    }
    return r;
}
#endif

static inline uint32_t ap_mrc4_isqrt(uint32_t x)
{
    uint32_t r = 0u, b = 1u << 30;
    while (b > x) b >>= 2;
    while (b) {
        if (x >= r + b) { x -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return r;
}

typedef struct {
    int32_t  p[4];              /* sum |x_a|^2 */
    int32_t  re[6], im[6];      /* sum x_a conj(x_b), (a, b) = 01 02 03 12 13 23 */
    uint32_t clip[4];           /* records with a part of 118 or more */
    uint32_t peak8;
} ap_mrc4_cov_t;

/* The 4 x 4 covariance over AP_MRC4_RECS records (half of them with fast) spread evenly over the block, whole cache lines at a time (neighbours'
 * noise is as good as independent). 2 * 64 * 2 * 128^2 < 2^22. */
static inline void ap_mrc4_cov(const uint32_t *ring_base, uint32_t ring_len, uint32_t rd_bytes, uint32_t n_in,
                               uint32_t fast, ap_mrc4_cov_t *c)
{
    const uint32_t step = (((n_in - 8u) / (AP_MRC4_LINES >> fast)) & ~3u) * 8u;
    int32_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
    uint32_t pk0 = 0u, pk1 = 0u, cl01 = 0u, cl23 = 0u;
    for (uint32_t k = 0u; k < 6u; k++) c->re[k] = c->im[k] = 0;
    uint32_t off = (rd_bytes & ~31u) + 32u;
    for (int32_t left = (int32_t)(AP_MRC4_LINES >> fast); left > 0; left--, off += step) {
        while (off >= ring_len) off -= ring_len;
        const uint32_t *s = ring_base + (off >> 2);
        for (uint32_t r = 0u; r < 4u; r++, s += 2) {
            const uint32_t w0 = s[0], w1 = s[1];
            const uint32_t z0 = ((uint32_t)(int32_t)(int8_t)w0 & 0xffffu)         | ((uint32_t)(int32_t)(int8_t)(w0 >> 8) << 16);
            const uint32_t z1 = ((uint32_t)(int32_t)(int8_t)(w0 >> 16) & 0xffffu) | ((uint32_t)((int32_t)w0 >> 24) << 16);
            const uint32_t z2 = ((uint32_t)(int32_t)(int8_t)w1 & 0xffffu)         | ((uint32_t)(int32_t)(int8_t)(w1 >> 8) << 16);
            const uint32_t z3 = ((uint32_t)(int32_t)(int8_t)(w1 >> 16) & 0xffffu) | ((uint32_t)((int32_t)w1 >> 24) << 16);
            p0 = ap_mrc4_re(z0, z0, p0);
            p1 = ap_mrc4_re(z1, z1, p1);
            p2 = ap_mrc4_re(z2, z2, p2);
            p3 = ap_mrc4_re(z3, z3, p3);
            c->re[0] = ap_mrc4_re(z0, z1, c->re[0]); c->im[0] = ap_mrc4_im(z0, z1, c->im[0]);
            c->re[1] = ap_mrc4_re(z0, z2, c->re[1]); c->im[1] = ap_mrc4_im(z0, z2, c->im[1]);
            c->re[2] = ap_mrc4_re(z0, z3, c->re[2]); c->im[2] = ap_mrc4_im(z0, z3, c->im[2]);
            c->re[3] = ap_mrc4_re(z1, z2, c->re[3]); c->im[3] = ap_mrc4_im(z1, z2, c->im[3]);
            c->re[4] = ap_mrc4_re(z1, z3, c->re[4]); c->im[4] = ap_mrc4_im(z1, z3, c->im[4]);
            c->re[5] = ap_mrc4_re(z2, z3, c->re[5]); c->im[5] = ap_mrc4_im(z2, z3, c->im[5]);
            /* |x| of each byte (of a negative one |x| - 1) */
            const uint32_t a0 = w0 ^ (((w0 >> 7) & 0x01010101u) * 0xffu), a1 = w1 ^ (((w1 >> 7) & 0x01010101u) * 0xffu);
            pk0 = ap_mrc4_max8(pk0, a0);
            pk1 = ap_mrc4_max8(pk1, a1);
            const uint32_t t0 = (a0 + 0x0a0a0a0au) & 0x80808080u, t1 = (a1 + 0x0a0a0a0au) & 0x80808080u;
            cl01 += ((t0 | (t0 >> 8)) >> 7) & 0x00010001u;
            cl23 += ((t1 | (t1 >> 8)) >> 7) & 0x00010001u;
        }
    }
    c->p[0] = p0; c->p[1] = p1; c->p[2] = p2; c->p[3] = p3;
    c->clip[0] = cl01 & 0xffffu; c->clip[1] = cl01 >> 16;
    c->clip[2] = cl23 & 0xffffu; c->clip[3] = cl23 >> 16;
    pk0 = ap_mrc4_max8(pk0, pk1);
    pk0 = ap_mrc4_max8(pk0, pk0 >> 16);
    pk0 = ap_mrc4_max8(pk0, pk0 >> 8);
    c->peak8 = pk0 & 0xffu;
}

/* The weights for the block at rd_bytes from that block itself, every block and without a memory: the channel of a moving
 * quad is another one after a millisecond or two.
 * w is the covariance's strongest eigenvector, by power iteration from the last block's. Noise of one power on all four
 * adds a multiple of 1 to the covariance and leaves it where it is, no antenna is a reference (nor is there one to
 * change), and as v_new = R v_old has v_old^H v_new > 0 the output's phase goes on over the block's boundary. Its length
 * is constant, so the output's level is the channel's own and does not jump with the weights' angles. */
static __attribute__((noinline, unused)) void ap_mrc4_update(ap_mrc4_t *m, const uint32_t *ring_base, uint32_t ring_len,
                                  uint32_t rd_bytes, uint32_t n_in)
{
    if (ring_len == 0u || n_in < 5u * AP_MRC4_LINES) return;    /* a stub before a pause: the last block's weights do */

    const uint32_t fast = m->fast, recs = AP_MRC4_RECS >> fast;
    ap_mrc4_cov_t c;
    ap_mrc4_cov(ring_base, ring_len, rd_bytes, n_in, fast, &c);
    m->rf_peak = c.peak8 << 4;
    if (fast) {                 /* over two blocks: the gain control's levels are for the peak of 64 records */
        const uint32_t peak = m->rf_peak;
        if (m->peak1 > peak) m->rf_peak = m->peak1;
        m->peak1 = peak;
    }

    /* An antenna is left out only when half of its records clip and another has 1/64 of its power, until less than a
     * quarter do: clipping that is rarer costs less than the antenna, and one that goes in and out costs most. */
    uint32_t best = 0u;
    int32_t clean = 0;
    for (uint32_t a = 0u; a < 4u; a++) {
        const uint32_t lim = (m->out >> a) & 1u ? recs / 4u : recs / 2u;
        if (c.clip[a] >= lim) m->out |= 1u << a;
        else                  m->out &= ~(1u << a);
        if (!((m->out >> a) & 1u) && c.p[a] > clean) clean = c.p[a];
    }
    for (uint32_t a = 0u; a < 4u; a++) {
        if (!((m->out >> a) & 1u) || clean < c.p[a] / 64) continue;
        static const uint8_t pair[4][3] = { { 0, 1, 2 }, { 0, 3, 4 }, { 1, 3, 5 }, { 2, 4, 5 } };
        c.p[a] = 0;
        for (uint32_t k = 0u; k < 3u; k++) c.re[pair[a][k]] = c.im[pair[a][k]] = 0;
    }
    for (uint32_t a = 1u; a < 4u; a++) if (c.p[a] > c.p[best]) best = a;
    if (c.p[best] == 0) return;                                 /* no samples at all */
    if (best != m->ref && (c.p[best] >> 1) > c.p[m->ref]) m->ref = best;

    const uint32_t bits = 32u - (uint32_t)__builtin_clz((uint32_t)c.p[best]);
    const uint32_t sh = bits > 12u ? bits - 12u : 0u;           /* |R| < 2^12, v Q14, four complex terms: < 2^30 */
    for (uint32_t a = 0u; a < 4u; a++) c.p[a] >>= sh;
    for (uint32_t k = 0u; k < 6u; k++) { c.re[k] >>= sh; c.im[k] >>= sh; }

    int32_t *const vr = m->vr, *const vi = m->vi;
    uint32_t lambda = 0u, turns = 2u - fast;                    /* one a frame will do: each starts from the last one's */
    if (!m->have) {
        for (uint32_t a = 0u; a < 4u; a++) { vr[a] = (a == best) ? 16384 : 0; vi[a] = 0; }
        turns = 8u;
        m->ref = best;
    }
    while (turns--) {
        const int32_t *const p = c.p, *const re = c.re, *const im = c.im;
        int32_t ur[4], ui[4];
        ur[0] = p[0] * vr[0] + re[0] * vr[1] - im[0] * vi[1] + re[1] * vr[2] - im[1] * vi[2] + re[2] * vr[3] - im[2] * vi[3];
        ui[0] = p[0] * vi[0] + re[0] * vi[1] + im[0] * vr[1] + re[1] * vi[2] + im[1] * vr[2] + re[2] * vi[3] + im[2] * vr[3];
        ur[1] = p[1] * vr[1] + re[0] * vr[0] + im[0] * vi[0] + re[3] * vr[2] - im[3] * vi[2] + re[4] * vr[3] - im[4] * vi[3];
        ui[1] = p[1] * vi[1] + re[0] * vi[0] - im[0] * vr[0] + re[3] * vi[2] + im[3] * vr[2] + re[4] * vi[3] + im[4] * vr[3];
        ur[2] = p[2] * vr[2] + re[1] * vr[0] + im[1] * vi[0] + re[3] * vr[1] + im[3] * vi[1] + re[5] * vr[3] - im[5] * vi[3];
        ui[2] = p[2] * vi[2] + re[1] * vi[0] - im[1] * vr[0] + re[3] * vi[1] - im[3] * vr[1] + re[5] * vi[3] + im[5] * vr[3];
        ur[3] = p[3] * vr[3] + re[2] * vr[0] + im[2] * vi[0] + re[4] * vr[1] + im[4] * vi[1] + re[5] * vr[2] + im[5] * vi[2];
        ui[3] = p[3] * vi[3] + re[2] * vi[0] - im[2] * vr[0] + re[4] * vi[1] - im[4] * vr[1] + re[5] * vi[2] - im[5] * vr[2];
        uint32_t top = 0u;
        for (uint32_t a = 0u; a < 4u; a++) {
            const uint32_t x = (uint32_t)(ur[a] < 0 ? -ur[a] : ur[a]), y = (uint32_t)(ui[a] < 0 ? -ui[a] : ui[a]);
            if (x > top) top = x;
            if (y > top) top = y;
        }
        const uint32_t tb = top ? 32u - (uint32_t)__builtin_clz(top) : 0u;
        if (tb < 12u) {                                         /* what v stood on is gone: from the strongest again */
            for (uint32_t a = 0u; a < 4u; a++) { vr[a] = (a == best) ? 16384 : 0; vi[a] = 0; }
            if (turns < 2u) turns = 2u;
            continue;
        }
        const uint32_t us = tb > 14u ? tb - 14u : 0u;
        uint32_t nn = 0u;
        for (uint32_t a = 0u; a < 4u; a++) {
            ur[a] >>= us; ui[a] >>= us;
            nn += (uint32_t)(ur[a] * ur[a] + ui[a] * ui[a]);
        }
        const int32_t len = (int32_t)ap_mrc4_isqrt(nn);
        for (uint32_t a = 0u; a < 4u; a++) {
            vr[a] = ur[a] * 16384 / len;
            vi[a] = ui[a] * 16384 / len;
        }
        /* |R v| / |v|, v being 2^14 long */
        const uint32_t up = us + sh;
        lambda = up >= 14u ? (uint32_t)len << (up - 14u) : (uint32_t)len >> (14u - up);
    }
    /* lambda <= 4 * 64 * 2 * 128^2 = 2^23; 8 lambda / (2 * 64) * 89^2 < 2^32 (and with half the records half of both) */
    m->out_pow = ((lambda << 3) >> (7u - fast)) * (uint32_t)(AP_MRC4_NORM * AP_MRC4_NORM) >> 3;
    for (uint32_t a = 0u; a < 4u; a++) {
        m->wr[a] = (int16_t)((vr[a] * AP_MRC4_NORM + 8192) >> 14);
        m->wi[a] = (int16_t)((-vi[a] * AP_MRC4_NORM + 8192) >> 14);
    }
    m->have = 1u;
    ap_mrc4_pack_weights(m);
}

/* The halves of packed int16 pairs' sums */
static inline uint32_t ap_mrc4_shadd16(uint32_t a, uint32_t b)
{
#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
    uint32_t r;
    __asm__("shadd16 %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
#else
    const int32_t lo = ((int32_t)(int16_t)a + (int16_t)b) >> 1, hi = ((int32_t)(int16_t)(a >> 16) + (int16_t)(b >> 16)) >> 1;
    return ((uint32_t)lo & 0xffffu) | ((uint32_t)hi << 16);
#endif
}
/* [-hi | -lo] of packed int16 above -32768 */
static inline uint32_t ap_mrc4_neg16(uint32_t a)
{
    return (a ^ 0xffffffffu) + 0x00010001u - ((a & 0xffffu) ? 0u : 0x00010000u);
}

/* With fast, every frame: two sets of weights for what the two cores combine anyway: m's own, from the frame's second half, are the
 * CP's for that half, and w_ap, half way there from the frame before's, the AP's for the first half. Neither is older
 * than its samples, and the step the receiver's equaliser sees is half as high. joined: the frame goes on where the last
 * one ended. Weights that stay what they are give w_ap = m's, bit for bit. */
static inline void ap_mrc4_frame(ap_mrc4_t *m, const uint32_t *ring_base, uint32_t ring_len, uint32_t rd_bytes,
                                 uint32_t adv, uint32_t joined, uint32_t w_ap[6])
{
    const uint32_t half = adv >> 1;
    if (!m->have) joined = 0u;
    if (!joined) m->peak1 = 0u;                                 /* a pause is how the gain changes: not the level before it */
    const uint32_t o[4] = { m->wr01, m->wr23, m->wi01, m->wi23 };
    ap_mrc4_update(m, ring_base, ring_len, (rd_bytes + half * 8u) % ring_len, adv - half + 3u);
    const uint32_t w[4] = { m->wr01, m->wr23, m->wi01, m->wi23 };
    for (uint32_t i = 0u; i < 4u; i++) w_ap[i] = joined ? ap_mrc4_shadd16(o[i], w[i]) : w[i];
    w_ap[4] = ap_mrc4_neg16(w_ap[2]);
    w_ap[5] = ap_mrc4_neg16(w_ap[3]);
}

/* The frame's shift (2..6, the packer takes shift + 4 of the 16-bit sum) by the output's power rather than by its largest
 * of a few samples: 6 bits hold an rms of 6.5 to 14 steps with the least noise of rounding and clipping together. Keeps
 * cur while it is in that range. */
static inline uint32_t ap_mrc4_pick_shift(const ap_mrc4_t *m, uint32_t cur)
{
    const uint32_t p = m->out_pow >> 8;                         /* in steps of the packer's shift 4, squared */
    if (cur >= 2u && cur <= 6u) {
        const uint32_t q = p >> (2u * cur);
        if (q <= 196u && q >= 42u) return cur;
    }
    uint32_t s = 2u;
    while (s < 6u && (p >> (2u * s)) > 184u) s++;
    return s;
}

#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
/* aligned: 4 bytes off an 8-byte boundary this loop takes 0.7 cycles a sample more, and the AP then loses samples
 * (measured 2026-12-19: 19.3 against 18.6) */
__attribute__((noinline, naked, aligned(8)))
static void ap_mrc4_combine_w_span(const uint32_t *src __attribute__((unused)),
                                   uint32_t *dst __attribute__((unused)),
                                   uint32_t n __attribute__((unused)),
                                   const uint32_t *w __attribute__((unused)))
{
    __asm__ volatile(
        "push    {r4-r11, lr}\n\t"
        "bic     r12, r2, #1\n\t"
        "add     r12, r1, r12, lsl #2\n\t"
        "push    {r2, r12}\n\t"
        "ldmia   r3, {r4, r5, r6, r7, r8, r9}\n\t"
        "cmp     r1, r12\n\t"
        "bhs     2f\n\t"
        "1:\n\t"
        "pld     [r0, #160]\n\t"
        "ldrd    r3, r10, [r0], #8\n\t"
        "sxtb16  r11, r3\n\t"
        "sxtb16  r12, r3, ror #8\n\t"
        "smuad   r3, r11, r4\n\t"
        "smuad   lr, r12, r4\n\t"
        "smlad   lr, r11, r6, lr\n\t"
        "sxtb16  r11, r10\n\t"
        "smlad   r3, r12, r8, r3\n\t"
        "sxtb16  r12, r10, ror #8\n\t"
        "smlad   r3, r11, r5, r3\n\t"
        "smlad   lr, r12, r5, lr\n\t"
        "smlad   lr, r11, r7, lr\n\t"
        "smlad   r3, r12, r9, r3\n\t"
        "pkhbt   r2, r3, lr, lsl #16\n\t"
        "ldrd    r3, r10, [r0], #8\n\t"
        "sxtb16  r11, r3\n\t"
        "sxtb16  r12, r3, ror #8\n\t"
        "smuad   r3, r11, r4\n\t"
        "smuad   lr, r12, r4\n\t"
        "smlad   lr, r11, r6, lr\n\t"
        "sxtb16  r11, r10\n\t"
        "smlad   r3, r12, r8, r3\n\t"
        "sxtb16  r12, r10, ror #8\n\t"
        "smlad   r3, r11, r5, r3\n\t"
        "smlad   lr, r12, r5, lr\n\t"
        "smlad   lr, r11, r7, lr\n\t"
        "smlad   r3, r12, r9, r3\n\t"
        "pkhbt   r3, r3, lr, lsl #16\n\t"
        "ldr     r10, [sp, #4]\n\t"
        "strd    r2, r3, [r1], #8\n\t"
        "cmp     r1, r10\n\t"
        "blo     1b\n\t"
        "2:\n\t"
        "ldr     r2, [sp, #0]\n\t"
        "tst     r2, #1\n\t"
        "beq     3f\n\t"
        "ldrd    r3, r10, [r0], #8\n\t"
        "sxtb16  r11, r3\n\t"
        "sxtb16  r12, r3, ror #8\n\t"
        "smuad   r3, r11, r4\n\t"
        "smuad   lr, r12, r4\n\t"
        "smlad   lr, r11, r6, lr\n\t"
        "sxtb16  r11, r10\n\t"
        "smlad   r3, r12, r8, r3\n\t"
        "sxtb16  r12, r10, ror #8\n\t"
        "smlad   r3, r11, r5, r3\n\t"
        "smlad   lr, r12, r5, lr\n\t"
        "smlad   lr, r11, r7, lr\n\t"
        "smlad   r3, r12, r9, r3\n\t"
        "pkhbt   r3, r3, lr, lsl #16\n\t"
        "str     r3, [r1], #4\n\t"
        "3:\n\t"
        "add     sp, sp, #8\n\t"
        "pop     {r4-r11, pc}\n\t"
    );
}
#else
static inline void ap_mrc4_combine_w_span(const uint32_t *src, uint32_t *dst, uint32_t n, const uint32_t w[6])
{
    const int32_t wr0 = (int16_t)(w[0] & 0xffffu), wr1 = (int16_t)(w[0] >> 16);
    const int32_t wr2 = (int16_t)(w[1] & 0xffffu), wr3 = (int16_t)(w[1] >> 16);
    const int32_t wi0 = (int16_t)(w[2] & 0xffffu), wi1 = (int16_t)(w[2] >> 16);
    const int32_t wi2 = (int16_t)(w[3] & 0xffffu), wi3 = (int16_t)(w[3] >> 16);
    for (uint32_t k = 0u; k < n; k++) {
        const uint32_t w0 = src[2u * k];
        const uint32_t w1 = src[2u * k + 1u];
        const int32_t i0 = (int8_t)(w0 & 0xffu),        q0 = (int8_t)((w0 >> 8) & 0xffu);
        const int32_t i1 = (int8_t)((w0 >> 16) & 0xffu), q1 = (int8_t)(w0 >> 24);
        const int32_t i2 = (int8_t)(w1 & 0xffu),        q2 = (int8_t)((w1 >> 8) & 0xffu);
        const int32_t i3 = (int8_t)((w1 >> 16) & 0xffu), q3 = (int8_t)(w1 >> 24);
        const int32_t oi = wr0 * i0 + wr1 * i1 + wr2 * i2 + wr3 * i3 - wi0 * q0 - wi1 * q1 - wi2 * q2 - wi3 * q3;
        const int32_t oq = wr0 * q0 + wr1 * q1 + wr2 * q2 + wr3 * q3 + wi0 * i0 + wi1 * i1 + wi2 * i2 + wi3 * i3;
        dst[k] = ((uint32_t)(uint16_t)(int16_t)oi) | ((uint32_t)(uint16_t)(int16_t)oq << 16);
    }
}
#endif

static inline void ap_mrc4_combine_span_ring(const uint32_t *w, const uint32_t *ring_base, uint32_t ring_len,
                                             uint32_t rd_bytes, uint32_t n_in, uint32_t *dst_linear)
{
    uint32_t off = rd_bytes;
    uint32_t rem = n_in;
    uint32_t *dst = dst_linear;
    while (rem > 0u) {
        uint32_t span = (ring_len - off) >> 3;
        if (span == 0u) { off = 0u; continue; }
        if (span > rem) span = rem;
        ap_mrc4_combine_w_span(ring_base + (off >> 2), dst, span, w);
        dst += span;
        rem -= span;
        off += span << 3;
        if (off >= ring_len) off = 0u;
    }
}

static inline uint32_t ap_mrc4_combine_packed(const uint32_t *w, const uint32_t *ring_base, uint32_t ring_len,
                                                uint32_t rd_bytes, uint32_t n_in, uint32_t *dst_linear)
{
    ap_mrc4_combine_span_ring(w, ring_base, ring_len, rd_bytes, n_in, dst_linear);
    uint32_t pk = 0u;
    for (uint32_t i = 0u; i < n_in; i += 64u) {
        const uint32_t x = dst_linear[i];
        IQP_PEAK_UPDATE(pk, x);
    }
    return pk >> 4;
}

static inline uint32_t ap_mrc4_combine(const ap_mrc4_t *m, const uint32_t *ring_base, uint32_t ring_len,
                                         uint32_t rd_bytes, uint32_t n_in, uint32_t *dst_linear)
{
    return ap_mrc4_combine_packed(&m->wr01, ring_base, ring_len, rd_bytes, n_in, dst_linear);
}

#endif /* TG_OPEN_OFDM_AP_MRC4_H */
