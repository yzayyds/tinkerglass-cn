// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * ap_pair.h - two sums of the four antennas instead of one, for the goggles to combine carrier by carrier (ofdm_pair.h)
 *
 * One sum takes one set of weights for all 23.4 MHz. Behind an obstacle each antenna has its notches at other carriers,
 * and no one set fits them all. Two sums that span the two strongest directions of the 4 x 4 covariance keep nearly all
 * that the four antennas have, and which mix of the two is best the receiver finds per carrier.
 *
 * Which two sums they are does not matter, only what they span. So each has an antenna of its own (a pivot, a real
 * weight) and the two others' share: 12 products a sample instead of 16, against 8 for the one sum. They are then not
 * orthogonal, but the weights go along in each frame and the receiver allows for it. Which two are the pivots is chosen:
 * with two antennas in the shade it has to be the other two.
 *
 * The samples go out as they are in the ring (30.72 MS/s, 5 bits a part, 5 bytes for two): the receiver resamples, which
 * takes more of this core than the second sum does.
 */
#ifndef TG_OPEN_OFDM_AP_PAIR_H
#define TG_OPEN_OFDM_AP_PAIR_H

#include "ap_mrc4.h"
#include "cp_ofdm27.h"

#define AP_PAIR_SHIFT  12u     /* what is taken off the products: fixed, the weights carry the level */
#define AP_PAIR_RMS_Q4 85      /* 5.3 steps: where 5 bits hold a Gaussian with the least error */

typedef struct {
    /* loaded by the loop as they lie: keep the order. Pairs of int16, the lower antenna in the low half */
    uint32_t cr_a, ci_a;       /* the two other antennas' weights in sum a */
    uint32_t cr_b, ci_b;       /* and in sum b */
    uint32_t k;                /* the pivots' weights: a's in the low half */
    uint32_t first;            /* which are the pivots: a line of AP_PAIR_ANT */
    int32_t  vr[2][4], vi[2][4];   /* the two directions, orthonormal, Q14: the next one's start */
    uint32_t have, rf_peak, ref;
} ap_pair_t;

static inline void ap_pair_reset(ap_pair_t *m)
{
    for (uint32_t i = 0u; i < 2u; i++)
        for (uint32_t a = 0u; a < 4u; a++) { m->vr[i][a] = a == 2u * i ? 16384 : 0; m->vi[i][a] = 0; }
    m->cr_a = m->ci_a = m->cr_b = m->ci_b = 0u;
    m->k = 512u | 512u << 16;
    m->first = m->have = m->rf_peak = m->ref = 0u;
}

/* The pivot of sum a, of sum b, and the two others as the loop has them */
static const uint8_t AP_PAIR_ANT[6][4] = { { 0, 1, 2, 3 }, { 2, 3, 0, 1 }, { 0, 2, 1, 3 }, { 1, 3, 0, 2 }, { 0, 3, 2, 1 }, { 2, 1, 0, 3 } };
static const uint8_t AP_PAIR_AT[4][4] = { { 0, 0, 1, 2 }, { 0, 0, 3, 4 }, { 1, 3, 0, 5 }, { 2, 4, 5, 0 } };   /* of the covariance's six */

/* u = R v, scaled to 14 bits a part at most; R hermitian, its upper half in c */
static __attribute__((noinline)) void ap_pair_mul(const ap_mrc4_cov_t *c, const int32_t *vr, const int32_t *vi, int32_t *ur, int32_t *ui)
{
    uint32_t top = 1u;
    for (uint32_t a = 0u; a < 4u; a++) {
        int32_t r = c->p[a] * vr[a], i = c->p[a] * vi[a];
        for (uint32_t b = 0u; b < 4u; b++) {
            if (b == a) continue;
            const int32_t re = c->re[AP_PAIR_AT[a][b]], im = a < b ? c->im[AP_PAIR_AT[a][b]] : -c->im[AP_PAIR_AT[a][b]];
            r += re * vr[b] - im * vi[b];
            i += re * vi[b] + im * vr[b];
        }
        ur[a] = r; ui[a] = i;
        top |= (uint32_t)(r < 0 ? -r : r) | (uint32_t)(i < 0 ? -i : i);
    }
    const uint32_t tb = 32u - (uint32_t)__builtin_clz(top), s = tb > 14u ? tb - 14u : 0u;
    for (uint32_t a = 0u; a < 4u; a++) { ur[a] >>= s; ui[a] >>= s; }
}

/* to a length of 2^14; 0 when there is nothing to it */
static __attribute__((noinline)) uint32_t ap_pair_norm(int32_t *ur, int32_t *ui, int32_t *vr, int32_t *vi)
{
    uint32_t nn = 0u;
    for (uint32_t a = 0u; a < 4u; a++) nn += (uint32_t)(ur[a] * ur[a]) + (uint32_t)(ui[a] * ui[a]);
    const int32_t len = (int32_t)ap_mrc4_isqrt(nn);
    if (len < 64) return 0u;
    for (uint32_t a = 0u; a < 4u; a++) { vr[a] = ur[a] * 16384 / len; vi[a] = ui[a] * 16384 / len; }
    return 1u;
}

/* The weights for the block at rd_bytes from that block itself */
static __attribute__((noinline, unused)) void ap_pair_update(ap_pair_t *m, const uint32_t *ring_base, uint32_t ring_len,
                                                             uint32_t rd_bytes, uint32_t n_in)
{
    if (ring_len == 0u || n_in < 5u * AP_MRC4_LINES) return;
    ap_mrc4_cov_t c;
    ap_mrc4_cov(ring_base, ring_len, rd_bytes, n_in, 0u, &c);
    m->rf_peak = c.peak8 << 4;
    for (uint32_t a = 0u; a < 4u; a++) if (c.p[a] > c.p[m->ref] + (c.p[m->ref] >> 1)) m->ref = a;
    const uint32_t big = (uint32_t)(c.p[0] | c.p[1] | c.p[2] | c.p[3]);
    if (big == 0u) return;
    const uint32_t bits = 32u - (uint32_t)__builtin_clz(big), sh = bits > 12u ? bits - 12u : 0u;
    for (uint32_t a = 0u; a < 4u; a++) c.p[a] >>= sh;
    for (uint32_t k = 0u; k < 6u; k++) { c.re[k] >>= sh; c.im[k] >>= sh; }

    /* the two strongest directions, by orthogonal iteration from the last block's */
    for (uint32_t turns = m->have ? 2u : 8u; turns; turns--) {
        int32_t ur[4], ui[4];
        ap_pair_mul(&c, m->vr[0], m->vi[0], ur, ui);
        if (!ap_pair_norm(ur, ui, m->vr[0], m->vi[0])) return;
        ap_pair_mul(&c, m->vr[1], m->vi[1], ur, ui);
        int32_t dr = 0, di = 0;                                 /* v0^H u */
        for (uint32_t a = 0u; a < 4u; a++) {
            dr += (m->vr[0][a] * (ur[a] >> 1) + m->vi[0][a] * (ui[a] >> 1)) >> 2;
            di += (m->vr[0][a] * (ui[a] >> 1) - m->vi[0][a] * (ur[a] >> 1)) >> 2;
        }
        dr = (dr + 1024) >> 11; di = (di + 1024) >> 11;
        for (uint32_t a = 0u; a < 4u; a++) {
            ur[a] -= (dr * m->vr[0][a] - di * m->vi[0][a]) >> 14;
            ui[a] -= (dr * m->vi[0][a] + di * m->vr[0][a]) >> 14;
        }
        ap_pair_norm(ur, ui, m->vr[1], m->vi[1]);               /* (all in one direction: the old second one does) */
    }

    /* pivots: the two antennas that tell the directions apart best; changed only for a clear gain */
    int32_t det_r = 0, det_i = 0, d2 = -1, most_d = 0;
    const uint32_t last = m->first;
    for (uint32_t s = 0u; s < 6u; s++) {
        const uint32_t p = AP_PAIR_ANT[s][0], q = AP_PAIR_ANT[s][1];
        const int32_t r = (m->vr[0][p] * m->vr[1][q] - m->vi[0][p] * m->vi[1][q] - m->vr[0][q] * m->vr[1][p] + m->vi[0][q] * m->vi[1][p]) >> 14;
        const int32_t i = (m->vr[0][p] * m->vi[1][q] + m->vi[0][p] * m->vr[1][q] - m->vr[0][q] * m->vi[1][p] - m->vi[0][q] * m->vr[1][p]) >> 14;
        int32_t d = (r * r + i * i) >> 10;                      /* Q18; the six add up to 1 */
        const int32_t dd = d;
        if (m->have && s == last) d *= 2;
        else if (s < 2u) d += d >> 2;                           /* (the others' loops take two cycles more) */
        if (d > d2) { d2 = d; det_r = r; det_i = i; m->first = s; most_d = dd; }
    }
    const uint8_t *const ant = AP_PAIR_ANT[m->first];
    const int32_t dr = det_r, di = det_i;
    d2 = most_d > 1024 ? most_d : 1024;

    /* conj(W_o inv(W_p)): a and b with the weights 1 and 0, 0 and 1 for the pivots. Q10, then the level */
    int32_t cr[2][2], ci[2][2];
    for (uint32_t j = 0u; j < 2u; j++) {
        const uint32_t a = ant[2u + j];
        for (uint32_t i = 0u; i < 2u; i++) {
            const uint32_t e = ant[i ^ 1u];                    /* row of the adjugate */
            const int32_t sg = i ? -1 : 1;
            int32_t nr = (m->vr[0][a] * m->vr[1][e] - m->vi[0][a] * m->vi[1][e] - m->vr[1][a] * m->vr[0][e] + m->vi[1][a] * m->vi[0][e]) >> 14;
            int32_t ni = (m->vr[0][a] * m->vi[1][e] + m->vi[0][a] * m->vr[1][e] - m->vr[1][a] * m->vi[0][e] - m->vi[1][a] * m->vr[0][e]) >> 14;
            nr *= sg; ni *= sg;
            cr[i][j] = (nr * dr + ni * di) / d2;                /* Q28 / Q18 */
            ci[i][j] = -((ni * dr - nr * di) / d2);
        }
    }
    int32_t k[2];
    for (uint32_t i = 0u; i < 2u; i++) {
        /* the sum's power, with R x for the weights x = conj(w) */
        int32_t xr[4], xi[4];
        uint32_t top = 1u;
        for (uint32_t j = 0u; j < 2u; j++) {
            xr[ant[j]] = i == j ? 1024 : 0; xi[ant[j]] = 0;
            xr[ant[2u + j]] = cr[i][j]; xi[ant[2u + j]] = -ci[i][j];
        }
        for (uint32_t a = 0u; a < 4u; a++) top |= (uint32_t)(xr[a] < 0 ? -xr[a] : xr[a]) | (uint32_t)(xi[a] < 0 ? -xi[a] : xi[a]);
        const uint32_t xb = 32u - (uint32_t)__builtin_clz(top), xs = xb > 10u ? xb - 10u : 0u;
        for (uint32_t a = 0u; a < 4u; a++) { xr[a] >>= xs; xi[a] >>= xs; }      /* 10 bits: R x < 2^25 */
        int32_t pw = 0;
        for (uint32_t a = 0u; a < 4u; a++) {
            int32_t r = c.p[a] * xr[a], q = c.p[a] * xi[a];
            for (uint32_t b = 0u; b < 4u; b++) {
                if (b == a) continue;
                const int32_t re = c.re[AP_PAIR_AT[a][b]], im = a < b ? c.im[AP_PAIR_AT[a][b]] : -c.im[AP_PAIR_AT[a][b]];
                r += re * xr[b] - im * xi[b];
                q += re * xi[b] + im * xr[b];
            }
            pw += (r >> 10) * xr[a] + (q >> 10) * xi[a];        /* 2^16 * 2^10 at most, eight of them */
        }
        if (pw < 1) pw = 1;
        /* a part's power is pw 2^(2 xs + sh - 17) for a pivot weight of 1 (64 records, two parts, weights in Q10), so
         * K = rms wanted 2^12 / its root = 85 / 16 2^12 2^8.5 / (root 2^(xs + sh / 2)) */
        const uint32_t up = sh & 1u, root = ap_mrc4_isqrt((uint32_t)pw << up), lf = xs + ((sh - up) >> 1);
        k[i] = (int32_t)(((uint32_t)AP_PAIR_RMS_Q4 * 92682u / root) >> (lf < 31u ? lf : 31u));
        int32_t most = 1024;
        for (uint32_t j = 0u; j < 2u; j++) {
            const int32_t x = cr[i][j] < 0 ? -cr[i][j] : cr[i][j], y = ci[i][j] < 0 ? -ci[i][j] : ci[i][j];
            if (x > most) most = x;
            if (y > most) most = y;
        }
        if (k[i] > 32000) k[i] = 32000;
        while ((most >> 10) * k[i] + (((most & 1023) * k[i]) >> 10) > 32000) k[i] -= (k[i] >> 3) + 1;
        if (k[i] < 1) k[i] = 1;
        for (uint32_t j = 0u; j < 2u; j++) {
            const int32_t x = cr[i][j], y = ci[i][j];
            cr[i][j] = (x >> 10) * k[i] + (((x & 1023) * k[i] + 512) >> 10);
            ci[i][j] = (y >> 10) * k[i] + (((y & 1023) * k[i] + 512) >> 10);
        }
    }
#define AP_PAIR_2(x) (((uint32_t)(x)[0] & 0xffffu) | (uint32_t)(x)[1] << 16)
    m->cr_a = AP_PAIR_2(cr[0]); m->ci_a = AP_PAIR_2(ci[0]);
    m->cr_b = AP_PAIR_2(cr[1]); m->ci_b = AP_PAIR_2(ci[1]);
    m->k    = AP_PAIR_2(k);
#undef AP_PAIR_2
    m->have = 1u;
}

/* What goes before the samples in a frame: each antenna's weight in each sum */
static inline void ap_pair_prelude(const ap_pair_t *m, struct iqp_pair_prelude *p)
{
    const uint8_t *const ant = AP_PAIR_ANT[m->first];
    const uint32_t c[2][2] = { { m->cr_a, m->ci_a }, { m->cr_b, m->ci_b } };
    for (uint32_t i = 0u; i < 2u; i++) {
        p->w[i][ant[i]][0]      = (int16_t)(m->k >> (16u * i));
        p->w[i][ant[i]][1]      = 0;
        p->w[i][ant[i ^ 1u]][0] = p->w[i][ant[i ^ 1u]][1] = 0;
        for (uint32_t k = 0u; k < 2u; k++) {
            p->w[i][ant[2]][k] = (int16_t)c[i][k];
            p->w[i][ant[3]][k] = (int16_t)(c[i][k] >> 16);
        }
    }
}

#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
/* One sample. In: r2 the pivots' word, r3 the others', r9 = sxtb16(r3 ror 8); r4..r7 cr_a ci_a cr_b ci_b, r8 k.
 * Out: r10 the sample's 20 bits (but for I of b, still in r12), r2 r3 r9 the next one's, from PO and OO of r0.
 * The products come two sums at a time, so that each waits for nothing and the rest goes beside them. */
#define AP_PAIR_S1(PO, OO, MIX, WITH)                                        \
        "smuad   r10, r9, r4\n\t"     /* Q a: q cr + i ci + q k */       \
        "sxtb16  r3, r3\n\t"                                            \
        "smuad   r11, r9, r6\n\t"     /* Q b */                         \
        "sxtb16  lr, r2, ror #8\n\t"                                    \
        "smlad   r10, r3, r5, r10\n\t"                                  \
        "mvn     r9, r9\n\t"                                            \
        "smlad   r11, r3, r7, r11\n\t"                                  \
        "sxtb16  r2, r2\n\t"                                            \
        "smlabb  r10, lr, r8, r10\n\t"                                  \
        WITH                                                            \
        "smlatt  r11, lr, r8, r11\n\t"                                  \
        "smuad   lr, r3, r4\n\t"      /* I a: i cr - q ci + i k */       \
        "smuad   r12, r3, r6\n\t"     /* I b */                         \
        "ssat    r10, #5, r10, asr #12\n\t"                             \
        "smlad   lr, r9, r5, lr\n\t"                                    \
        "ssat    r11, #5, r11, asr #12\n\t"                             \
        "smlad   r12, r9, r7, r12\n\t"                                  \
        "ldr     r3, [r0, #" OO "]\n\t"                                 \
        "smlabb  lr, r2, r8, lr\n\t"                                    \
        "smlatt  r12, r2, r8, r12\n\t"                                  \
        "bfi     r10, r11, #5, #5\n\t"                                  \
        "ldr     r2, [r0, #" PO "]\n\t"                                 \
        MIX                                                             \
        "ssat    lr, #5, lr, asr #12\n\t"                               \
        "sxtb16  r9, r3, ror #8\n\t"                                    \
        "ssat    r12, #5, r12, asr #12\n\t"                             \
        "bfi     r10, lr, #10, #5\n\t"
/* n even and not 0; reads one record past them. P, O: where a record has the pivots' word and the others'; MIX: puts them
 * together where the pivots are one of each */
#define AP_PAIR_SPAN(NAME, P0, O0, P1, O1, MIX)                         \
__attribute__((noinline, naked, aligned(8)))                            \
static void NAME(const uint32_t *src __attribute__((unused)), uint8_t *dst __attribute__((unused)), \
                 uint8_t *end __attribute__((unused)), const uint32_t *w __attribute__((unused)))   \
{                                                                       \
    __asm__ volatile(                                                   \
        "push    {r4-r11, lr}\n\t"                                      \
        "sub     sp, sp, #12\n\t"                                       \
        "str     r2, [sp, #4]\n\t"                                      \
        "ldmia   r3, {r4, r5, r6, r7, r8}\n\t"                          \
        "ldr     r3, [r0, #" O0 "]\n\t"                                 \
        "ldr     r2, [r0, #" P0 "]\n\t"                                 \
        MIX                                                             \
        "sxtb16  r9, r3, ror #8\n\t"                                    \
        ".p2align 3\n\t"                                                \
        "1:\n\t"                                                        \
        AP_PAIR_S1(P1, O1, MIX, "pld     [r0, #168]\n\t")                    \
        "bfi     r10, r12, #15, #5\n\t"                                 \
        "add     r0, r0, #16\n\t"                                       \
        "ubfx    r10, r10, #0, #20\n\t"                                 \
        "str     r10, [sp]\n\t"                                         \
        AP_PAIR_S1(P0, O0, MIX, "")                                        \
        "bfi     r10, r12, #15, #5\n\t"                                 \
        "ldr     lr, [sp]\n\t"                                          \
        "ldr     r12, [sp, #4]\n\t"                                     \
        "lsr     r11, r10, #12\n\t"                                     \
        "orr     lr, lr, r10, lsl #20\n\t"                              \
        "strb    r11, [r1, #4]\n\t"                                     \
        "str     lr, [r1], #5\n\t"                                      \
        "cmp     r1, r12\n\t"                                           \
        "blo     1b\n\t"                                                \
        "add     sp, sp, #12\n\t"                                       \
        "pop     {r4-r11, pc}\n\t"                                      \
    );                                                                  \
}
AP_PAIR_SPAN(ap_pair_span01, "0", "4", "8", "12", "")
AP_PAIR_SPAN(ap_pair_span23, "4", "0", "12", "8", "")
#define AP_PAIR_MIX(P, O) P "\n\t" O "\n\tmov     r2, r11\n\t"
AP_PAIR_SPAN(ap_pair_span02, "0", "4", "8", "12", AP_PAIR_MIX("pkhbt   r11, r2, r3, lsl #16", "pkhtb   r3, r3, r2, asr #16"))
AP_PAIR_SPAN(ap_pair_span13, "0", "4", "8", "12", AP_PAIR_MIX("pkhtb   r11, r3, r2, asr #16", "pkhbt   r3, r2, r3, lsl #16"))
AP_PAIR_SPAN(ap_pair_span03, "0", "4", "8", "12", AP_PAIR_MIX("pkhbt   r11, r2, r3", "pkhbt   r3, r3, r2"))
AP_PAIR_SPAN(ap_pair_span21, "0", "4", "8", "12", AP_PAIR_MIX("pkhbt   r11, r3, r2", "pkhbt   r3, r2, r3"))
static inline void ap_pair_span(uint32_t first, const uint32_t *src, uint8_t *dst, uint8_t *end, const uint32_t *w)
{
    static void (*const SPAN[6])(const uint32_t *, uint8_t *, uint8_t *, const uint32_t *) =
        { ap_pair_span01, ap_pair_span23, ap_pair_span02, ap_pair_span13, ap_pair_span03, ap_pair_span21 };
    SPAN[first < 6u ? first : 0u](src, dst, end, w);
}
#else
/* -q is had as ~q, one less: a small constant, gone with the receiver's mean */
static inline uint32_t ap_pair_sample(const uint32_t w[5], uint32_t piv, uint32_t oth)
{
    const int32_t i0 = (int8_t)piv, q0 = (int8_t)(piv >> 8), i1 = (int8_t)(piv >> 16), q1 = (int8_t)(piv >> 24);
    const int32_t i2 = (int8_t)oth, q2 = (int8_t)(oth >> 8), i3 = (int8_t)(oth >> 16), q3 = (int8_t)(oth >> 24);
#define L(x) ((int32_t)(int16_t)(x))
#define H(x) ((int32_t)(x) >> 16)
    const int32_t ia = L(w[4]) * i0 + L(w[0]) * i2 + H(w[0]) * i3 + L(w[1]) * ~q2 + H(w[1]) * ~q3;
    const int32_t qa = L(w[4]) * q0 + L(w[0]) * q2 + H(w[0]) * q3 + L(w[1]) * i2 + H(w[1]) * i3;
    const int32_t ib = H(w[4]) * i1 + L(w[2]) * i2 + H(w[2]) * i3 + L(w[3]) * ~q2 + H(w[3]) * ~q3;
    const int32_t qb = H(w[4]) * q1 + L(w[2]) * q2 + H(w[2]) * q3 + L(w[3]) * i2 + H(w[3]) * i3;
#undef L
#undef H
#ifdef AP_PAIR_TAP
    AP_PAIR_TAP(ia, qa, ib, qb);
#endif
    const int32_t x[4] = { qa, qb, ia, ib };
    uint32_t v = 0u;
    for (uint32_t c = 0u; c < 4u; c++) {
        const int32_t y = x[c] >> AP_PAIR_SHIFT;
        v |= ((uint32_t)(y < -16 ? -16 : y > 15 ? 15 : y) & 31u) << (5u * c);
    }
    return v;
}
static inline uint32_t ap_pair_two(const uint32_t *rec, const uint8_t *ant)
{
    return ((rec[ant[0] >> 1] >> (16u * (ant[0] & 1u))) & 0xffffu) | ((rec[ant[1] >> 1] >> (16u * (ant[1] & 1u))) << 16);
}
static inline void ap_pair_span(uint32_t first, const uint32_t *src, uint8_t *dst, uint8_t *end, const uint32_t *w)
{
    const uint8_t *const ant = AP_PAIR_ANT[first];
    for (; dst < end; src += 4, dst += 5) {
        const uint32_t a = ap_pair_sample(w, ap_pair_two(src, ant), ap_pair_two(src, ant + 2));
        const uint32_t b = ap_pair_sample(w, ap_pair_two(src + 2, ant), ap_pair_two(src + 2, ant + 2));
        const uint32_t lo = a | b << 20;
        dst[0] = (uint8_t)lo; dst[1] = (uint8_t)(lo >> 8); dst[2] = (uint8_t)(lo >> 16); dst[3] = (uint8_t)(lo >> 24);
        dst[4] = (uint8_t)(b >> 12);
    }
}
#endif

/* n samples (even) of the ring from rd_bytes on, into dst; tile: 256 samples' 640 bytes of fast RAM, for a dst the core does
 * not cache, or 0. w: ap_pair_t's first five words; first: its pivots. The ring's length is a multiple of 16. */
static inline void ap_pair_pack(const uint32_t *w, uint32_t first, const uint32_t *ring_base, uint32_t ring_len,
                                uint32_t rd_bytes, uint32_t n, uint8_t *dst, uint32_t *tile)
{
    uint32_t off = rd_bytes;
    while (n > 0u) {
        uint32_t m = n > 256u ? 256u : n;
        const uint32_t to_end = (ring_len - off) >> 3;
        if (m > to_end) m = to_end;
        const uint32_t bytes = (m >> 1) * 5u;
        uint8_t *const d = tile ? (uint8_t *)tile : dst;
        ap_pair_span(first, ring_base + (off >> 2), d, d + bytes, w);
        if (tile) {
            uint32_t i = 0u;
#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
            if (((uintptr_t)dst & 3u) == 0u && bytes >= 16u) { cp_copy16_asm(tile, (uint32_t *)(void *)dst, bytes & ~15u); i = bytes & ~15u; }
#endif
            for (; i < bytes; i++) dst[i] = ((const uint8_t *)tile)[i];
        }
        dst += bytes;
        n -= m;
        off += m << 3;
        if (off >= ring_len) off = 0u;
    }
}

#endif /* TG_OPEN_OFDM_AP_PAIR_H */
