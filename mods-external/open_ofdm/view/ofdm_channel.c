/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Comb pilot channel estimation & interpolation (ported from fpvDROID native/dsp/hdz/channel.cpp). */
#include "ofdm_channel.h"
#include "ofdm_tables.h"
#include <math.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

typedef struct { float r, i; } turn_t;

/* The channel between and on the comb carriers: each carrier from the 8 comb carriers around it, the channel's mean
 * delay taken out of them, by the least squares fit to a channel whose echoes lie within FIT_DELAY of that mean (in
 * turn a comb carrier: 0.85 is 17 samples, the prefix has 32) and whose estimates carry noise of FIT_NOISE of its power.
 * Interpolating angle and size apart from one comb carrier to the next, as before, followed every carrier's own noise
 * and cut the corner where an echo turns the channel through a notch. */
#define FIT_DELAY 0.85
#define FIT_NOISE 0.02
#define FIT_MID   3             /* the comb carrier of the 8 a carrier lies behind, but at the band's ends */
#define HOLE_COMB 55            /* k = -4: the transmitter sends nothing there */
#if defined(__aarch64__)
#define OFDM_FP16 __attribute__((target("fullfp16")))
static float16_t g_fit[8][8][8];        /* [place of the carrier's comb among the 8][comb][carrier behind it] */
#else
static float g_fit[8][8][8];
#endif

/* ---- The scattered pilots' signs ----
 * Measured 2026-12-20 on a recorded Air65: every one of 9210 comb cycles carried the same 112 signs, and they are every
 * 8th bit of the sequence s[n] = s[n-2] ^ s[n-11], n the carrier from -444 on (1: -1). The 24 continual pilots, known from
 * other transmitters, are 24 of 24 bits of that same sequence, so it belongs to the system and not to the one transmitter.
 * With the signs known the pilots are averaged as they are: no squares, whose noise grows as the signal falls, and no
 * roots, whose sign a notch or a fast turn of the channel got wrong for whole runs of carriers (half the sign errors of a
 * picture in fast fading). */
#define COMB_SEQ_START 0x2b1u   /* s[0] .. s[10], from the top bit down */
static float g_signs[112];
#define KNOWN_FOLLOW (1.0f / 64.0f)

static void known_init(void) {
    uint8_t s[896];
    for (int n = 0; n < 11; n++) s[n] = (COMB_SEQ_START >> (10 - n)) & 1u;
    for (int n = 11; n < 896; n++) s[n] = s[n - 2] ^ s[n - 11];
    for (int n = 0; n < 112; n++) g_signs[n] = s[8 * n] ? -1.0f : 1.0f;
}

static double fit_corr(double d) { d *= FIT_DELAY; return fabs(d) < 1e-9 ? 1.0 : sin(d) / d; }

void ofdm_channel_init(void) {
    static int ready;
    if (ready) return;
    for (int o = 0; o < 8; o++) for (int p = 0; p < 8; p++) {
        double a[8][9], sum = 0.0;
        for (int i = 0; i < 8; i++) {
            for (int j = 0; j < 8; j++) a[i][j] = fit_corr(i - j) + (i == j ? FIT_NOISE : 0.0);
            a[i][8] = fit_corr(i - (o + p / 8.0));
        }
        for (int i = 0; i < 8; i++) {           /* (positive definite: no pivoting) */
            for (int j = 8; j >= i; j--) a[i][j] /= a[i][i];
            for (int r = 0; r < 8; r++) {
                if (r == i) continue;
                for (int j = 8; j >= i; j--) a[r][j] -= a[r][i] * a[i][j];
            }
        }
        for (int i = 0; i < 8; i++) sum += a[i][8];
        for (int i = 0; i < 8; i++) g_fit[o][i][p] = (float)(a[i][8] / sum);
    }
    known_init();
    ready = 1;
}

static int dc_comb(float dc) {
    int n = (int)lroundf((dc + 444.0f) / 8.0f);
    return (n > 0 && n < 111 && fabsf((float)(-444 + 8 * n) - dc) <= 1.5f) ? n : -1;
}

static turn_t mean_turn(const float *ur, const float *ui) {
    float sr = 0.0f, si = 0.0f;
    for (int n = 16; n < 95; n++) {
        float ar = ur[n + 1] * ur[n] + ui[n + 1] * ui[n];
        float ai = ui[n + 1] * ur[n] - ur[n + 1] * ui[n];
        sr += ar * ar - ai * ai;
        si += 2.0f * ar * ai;
    }
    float m = sqrtf(sr * sr + si * si);
    float c = m > 0.0f ? sr / m : 1.0f;
    float p = (1.0f + c) * 0.5f, q = (1.0f - c) * 0.5f;
    turn_t t = { sqrtf(p > 0.0f ? p : 0.0f), copysignf(sqrtf(q > 0.0f ? q : 0.0f), si) };
    return t;
}

/* mean_turn knows the turn but for half a turn, 64 samples of delay: the continual pilots an odd number of comb
 * carriers apart tell which, averaged over some 80 symbols (a notch between two of them turns their sign too). */
static turn_t whole_turn(turn_t t, const float *pr, const float *pi, float *sure) {
    float s = 0.0f, pw = 1e-30f;
    for (int i = 0; i < 24; i++) pw += pr[i] * pr[i] + pi[i] * pi[i];
    for (int i = 0; i < 23; i++) {
        const int gap = OFDM_PILOTS[i + 1] - OFDM_PILOTS[i];
        if (gap % 16 != 8 || gap > 40) continue;
        float r = t.r, q = t.i;
        for (int k = 8; k < gap; k += 8) { const float x = r * t.r - q * t.i; q = r * t.i + q * t.r; r = x; }
        s += (pr[i + 1] * pr[i] + pi[i + 1] * pi[i]) * r + (pi[i + 1] * pr[i] - pr[i + 1] * pi[i]) * q;
    }
    *sure += (s / pw - *sure) * 0.1f;
    if (*sure < 0.0f) { t.r = -t.r; t.i = -t.i; }
    return t;
}

static void fill_from_neighbours(int n, turn_t t, float *amp, float *ur, float *ui) {
    int a = n - 1, b = n + 1;
    float tr = t.r, ti = t.i;
    float t2r = tr * tr - ti * ti, t2i = 2.0f * tr * ti;
    float dot = ur[b] * (ur[a] * t2r - ui[a] * t2i) + ui[b] * (ur[a] * t2i + ui[a] * t2r);
    float s = dot < 0.0f ? -1.0f : 1.0f;
    float rr = ur[a] * tr - ui[a] * ti + s * (ur[b] * tr + ui[b] * ti);
    float ri = ur[a] * ti + ui[a] * tr + s * (ui[b] * tr - ur[b] * ti);
    float m = sqrtf(rr * rr + ri * ri);
    if (m > 0.0f) { ur[n] = rr / m; ui[n] = ri / m; }
    amp[n] = (amp[a] + amp[b]) * 0.5f;
}

#define PIL_NEIGHBOUR 2.0f   /* what a strong neighbour's agreement counts against a pilot's */
/* The roots' signs over the whole comb by the most likely path (two states a carrier): a comb carrier agrees with the
 * one before it turned on by t, as far as both are strong, and with the continual pilots next to it, whose signs are
 * known and whose mean over the window is coherent. In a notch of the channel, where the phase turns by half a turn
 * and noise picks the root, the neighbours say little and the pilots beyond it say which: before, every carrier from a
 * wrong root to the end of its half of the band was turned by 180 degrees. */
static void unwrap_pilots(const float *amp, float *ur, float *ui, turn_t t, const float *pil_r, const float *pil_i) {
    float ev[112], mean = 0.0f;
    memset(ev, 0, sizeof ev);
    for (int n = 0; n < 112; n++) mean += amp[n];
    mean = mean * (1.0f / 112.0f) + 1e-30f;
    const float inv = 1.0f / mean, inv2 = inv * inv;
    for (int i = 0; i < 24; i++) {
        const int at = OFDM_PILOTS[i] + 444, n = at >> 3;      /* 0 or 4 of the 8 carriers on from comb n */
        ev[n] += (ur[n] * pil_r[i] + ui[n] * pil_i[i]) * amp[n] * inv2;
        if (at & 7) {
            ev[n + 1] += (ur[n + 1] * pil_r[i] + ui[n + 1] * pil_i[i]) * amp[n + 1] * inv2;
        }
    }
    uint8_t from[112];          /* bit 0: where + came from (1: from -), bit 1: where - came from */
    float p = ev[0], m = -ev[0];
    for (int n = 1; n < 112; n++) {
        const float w = amp[n] < amp[n - 1] ? amp[n] : amp[n - 1];
        const float d = PIL_NEIGHBOUR * w * inv * ((ur[n] * ur[n - 1] + ui[n] * ui[n - 1]) * t.r + (ui[n] * ur[n - 1] - ur[n] * ui[n - 1]) * t.i);
        const float pp = p + d, pm = m - d, mp = p - d, mm = m + d;
        from[n] = (uint8_t)((pm > pp) | ((mm > mp) << 1));
        p = (pm > pp ? pm : pp) + ev[n];
        m = (mm > mp ? mm : mp) - ev[n];
    }
    int neg = m > p;
    for (int n = 111; n >= 0; n--) {
        if (neg) { ur[n] = -ur[n]; ui[n] = -ui[n]; }
        if (n) neg = (from[n] >> neg) & 1;
    }
}

#if defined(__aarch64__)
static inline float32x4_t neon_rcp1(float32x4_t x) {
    float32x4_t r = vrecpeq_f32(x);
    return vmulq_f32(r, vrecpsq_f32(x, r));
}
static inline float32x4_t neon_div1(float32x4_t a, float32x4_t b) {
    return vmulq_f32(a, neon_rcp1(b));
}
static inline float32x4_t neon_sqrt1(float32x4_t x) {
    const uint32x4_t nz = vcgtq_f32(x, vdupq_n_f32(0.0f));
    float32x4_t r = vrsqrteq_f32(x);
    r = vmulq_f32(r, vrsqrtsq_f32(vmulq_f32(x, r), r));
    return vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(vmulq_f32(x, r)), nz));
}
#endif

/* All carriers of the channel from those on the comb (hcr + i hci), whose mean turn from one comb carrier to the next is
 * `turn` */
#if defined(__aarch64__)
OFDM_FP16
#endif
static float fit_carriers(const float *hcr, const float *hci, const float *amp, turn_t turn, float noise_pw,
                          ofdm_carriers_t *c, float *a2) {
    float sum_a = 0.0f;
    for (int n = 16; n < 96; n++) sum_a += amp[n];
    const float inv_mean = 80.0f / (sum_a + 0.08f);      /* (1000 at most: the gains are half precision) */
    /* The cells are decided point by point, so with a clean signal the carriers are only divided by the channel: the mean
     * square error's denominator pulls a weak carrier's outer points over the line. In noise it keeps the notches from
     * spoiling what the symbols are told apart by. */
    float reg = 0.5f * noise_pw * inv_mean * inv_mean;
    reg = reg < 1e-3f ? 1e-3f : reg > 0.0225f ? 0.0225f : reg;

    c->inv_size = inv_mean;
    c->reg = reg;

    /* the channel on the comb, its mean delay taken out, at a mean size of 1 */
    const float late = atan2f(turn.i, turn.r);
    float tr[113], ti[113], fr[8], fi[8];
    tr[0] = 1.0f; ti[0] = 0.0f;
    for (int n = 0; n < 112; n++) {
        tr[n + 1] = tr[n] * turn.r - ti[n] * turn.i;
        ti[n + 1] = tr[n] * turn.i + ti[n] * turn.r;
    }
    const float cs = cosf(late * 0.125f), sn = sinf(late * 0.125f);
    fr[0] = 1.0f; fi[0] = 0.0f;
    for (int p = 0; p < 7; p++) { fr[p + 1] = fr[p] * cs - fi[p] * sn; fi[p + 1] = fr[p] * sn + fi[p] * cs; }
    OFDM_GAIN_T hr[112], hi[112];
#if defined(__aarch64__)
    const float32x4_t im4 = vdupq_n_f32(inv_mean);
    for (int n = 0; n < 112; n += 4) {
        const float32x4_t r = vld1q_f32(hcr + n), q = vld1q_f32(hci + n), c = vld1q_f32(tr + n), d = vld1q_f32(ti + n);
        vst1_f16(hr + n, vcvt_f16_f32(vmulq_f32(im4, vfmaq_f32(vmulq_f32(r, c), q, d))));
        vst1_f16(hi + n, vcvt_f16_f32(vmulq_f32(im4, vfmsq_f32(vmulq_f32(q, c), r, d))));
    }
#else
    for (int n = 0; n < 112; n++) {
        hr[n] = inv_mean * (hcr[n] * tr[n] + hci[n] * ti[n]);
        hi[n] = inv_mean * (hci[n] * tr[n] - hcr[n] * ti[n]);
    }
#endif
    {
        const int n = HOLE_COMB;
        hr[n] = ((hr[n - 1] + hr[n + 1]) * 4.0f - hr[n - 2] - hr[n + 2]) * (1.0f / 6.0f);
        hi[n] = ((hi[n - 1] + hi[n + 1]) * 4.0f - hi[n - 2] - hi[n + 2]) * (1.0f / 6.0f);
    }

#if defined(__aarch64__)
    const float16x8_t frv = vcombine_f16(vcvt_f16_f32(vld1q_f32(fr)), vcvt_f16_f32(vld1q_f32(fr + 4)));
    const float16x8_t fiv = vcombine_f16(vcvt_f16_f32(vld1q_f32(fi)), vcvt_f16_f32(vld1q_f32(fi + 4)));
    const float32x4_t size2 = vdupq_n_f32(1.0f / (inv_mean * inv_mean));
    for (int n = 0; n < 112; n++) {
        const int at = n < FIT_MID ? 0 : n > 104 + FIT_MID ? 104 : n - FIT_MID;
        const float16_t (*const f)[8] = g_fit[n - at];
        const float16x8_t vr = vld1q_f16(hr + at), vi = vld1q_f16(hi + at);
        const float16x8_t f0 = vld1q_f16(f[0]), f1 = vld1q_f16(f[1]), f2 = vld1q_f16(f[2]), f3 = vld1q_f16(f[3]);
        const float16x8_t f4 = vld1q_f16(f[4]), f5 = vld1q_f16(f[5]), f6 = vld1q_f16(f[6]), f7 = vld1q_f16(f[7]);
        float16x8_t r0 = vmulq_laneq_f16(f0, vr, 0), i0 = vmulq_laneq_f16(f0, vi, 0);
        float16x8_t r1 = vmulq_laneq_f16(f1, vr, 1), i1 = vmulq_laneq_f16(f1, vi, 1);
        r0 = vfmaq_laneq_f16(r0, f2, vr, 2); i0 = vfmaq_laneq_f16(i0, f2, vi, 2);
        r1 = vfmaq_laneq_f16(r1, f3, vr, 3); i1 = vfmaq_laneq_f16(i1, f3, vi, 3);
        r0 = vfmaq_laneq_f16(r0, f4, vr, 4); i0 = vfmaq_laneq_f16(i0, f4, vi, 4);
        r1 = vfmaq_laneq_f16(r1, f5, vr, 5); i1 = vfmaq_laneq_f16(i1, f5, vi, 5);
        r0 = vfmaq_laneq_f16(r0, f6, vr, 6); i0 = vfmaq_laneq_f16(i0, f6, vi, 6);
        r1 = vfmaq_laneq_f16(r1, f7, vr, 7); i1 = vfmaq_laneq_f16(i1, f7, vi, 7);
        const float16x8_t r = vaddq_f16(r0, r1), q = vaddq_f16(i0, i1);
        const float16_t cn = (float16_t)tr[n], sn16 = (float16_t)ti[n];
        const float16x8_t wr = vfmsq_n_f16(vmulq_n_f16(frv, cn), fiv, sn16), wi = vfmaq_n_f16(vmulq_n_f16(frv, sn16), fiv, cn);
        vst1q_f16(&c->re[8 * n], vfmsq_f16(vmulq_f16(r, wr), q, wi));
        vst1q_f16(&c->im[8 * n], vfmaq_f16(vmulq_f16(r, wi), q, wr));
        if (a2) {
            const float16x8_t m2 = vfmaq_f16(vmulq_f16(r, r), q, q);
            vst1q_f32(&a2[8 * n],     vmulq_f32(vcvt_f32_f16(vget_low_f16(m2)), size2));
            vst1q_f32(&a2[8 * n + 4], vmulq_f32(vcvt_f32_f16(vget_high_f16(m2)), size2));
        }
    }
#else
    const float size2 = 1.0f / (inv_mean * inv_mean);
    for (int n = 0; n < 112; n++) {
        const int at = n < FIT_MID ? 0 : n > 104 + FIT_MID ? 104 : n - FIT_MID;
        for (int p = 0; p < 8; p++) {
            float r = 0.0f, q = 0.0f;
            for (int i = 0; i < 8; i++) { r += g_fit[n - at][i][p] * hr[at + i]; q += g_fit[n - at][i][p] * hi[at + i]; }
            const float wr = fr[p] * tr[n] - fi[p] * ti[n], wi = fr[p] * ti[n] + fi[p] * tr[n];
            c->re[8 * n + p] = r * wr - q * wi;
            c->im[8 * n + p] = r * wi + q * wr;
            if (a2) a2[8 * n + p] = (r * r + q * q) * size2;
        }
    }
#endif
    return late * (float)(-OFDM_N / (8.0 * 2.0 * 3.14159265358979323846));
}

#if defined(__aarch64__)
OFDM_FP16
#endif
float ofdm_channel_gain(const float *h2r, const float *h2i, const float *cnt,
                       const float *pil_r, const float *pil_i, int from_pilots, float *sure,
                       float dc, float noise_pw, float *amp, float *ur, float *ui,
                       ofdm_carriers_t *c_out, float *a2) {
    float was_r[112], was_i[112];
    memcpy(was_r, ur, sizeof was_r);
    memcpy(was_i, ui, sizeof was_i);
#if defined(__aarch64__)
    const float32x4_t zero = vdupq_n_f32(0.0f), one = vdupq_n_f32(1.0f), half = vdupq_n_f32(0.5f);
    const uint32x4_t sgn_mask = vdupq_n_u32(0x80000000u);
    for (int n = 0; n < 112; n += 4) {
        const float32x4_t cv = vld1q_f32(cnt + n);
        const uint32x4_t pos = vcgtq_f32(cv, zero);
        const float32x4_t inv_c = neon_rcp1(vbslq_f32(pos, cv, one));
        const float32x4_t hrv = vld1q_f32(h2r + n), hiv = vld1q_f32(h2i + n);
        const float32x4_t hr = vbslq_f32(pos, vmulq_f32(hrv, inv_c), one);
        const float32x4_t hi = vbslq_f32(pos, vmulq_f32(hiv, inv_c), zero);
        const float32x4_t m2 = vfmaq_f32(vmulq_f32(hr, hr), hi, hi);
        const float32x4_t m = neon_sqrt1(m2);
        const float32x4_t c = vbslq_f32(vcgtq_f32(m, zero), neon_div1(hr, m), one);
        vst1q_f32(amp + n, neon_sqrt1(m));
        const float32x4_t p = vmaxq_f32(vmulq_f32(vaddq_f32(one, c), half), zero);
        const float32x4_t q = vmaxq_f32(vmulq_f32(vsubq_f32(one, c), half), zero);
        vst1q_f32(ur + n, neon_sqrt1(p));
        const uint32x4_t qsqrt = vreinterpretq_u32_f32(neon_sqrt1(q));
        vst1q_f32(ui + n, vreinterpretq_f32_u32(vorrq_u32(vbicq_u32(qsqrt, sgn_mask),
                                                          vandq_u32(vreinterpretq_u32_f32(hi), sgn_mask))));
    }
#else
    for (int n = 0; n < 112; n++) {
        float hr = cnt[n] > 0.0f ? h2r[n] / cnt[n] : 1.0f;
        float hi = cnt[n] > 0.0f ? h2i[n] / cnt[n] : 0.0f;
        float m = sqrtf(hr * hr + hi * hi);
        float c = m > 0.0f ? hr / m : 1.0f;
        amp[n] = sqrtf(m);
        float p = (1.0f + c) * 0.5f, q = (1.0f - c) * 0.5f;
        ur[n] = sqrtf(p > 0.0f ? p : 0.0f);
        ui[n] = copysignf(sqrtf(q > 0.0f ? q : 0.0f), hi);
    }
#endif

    const int fill = dc_comb(dc);
    const turn_t turn = whole_turn(mean_turn(ur, ui), pil_r, pil_i, sure);
    if (fill >= 0) fill_from_neighbours(fill, turn, amp, ur, ui);
    amp[112] = amp[111];
    if (from_pilots) {
        unwrap_pilots(amp, ur, ui, turn, pil_r, pil_i);
    } else {        /* the channel has turned by far less than a quarter since the last gains: the roots next to those */
        for (int n = 0; n < 112; n++) {
            const float s = copysignf(1.0f, ur[n] * was_r[n] + ui[n] * was_i[n]);
            ur[n] *= s; ui[n] *= s;
        }
    }

    float hcr[112], hci[112];
    for (int n = 0; n < 112; n++) { hcr[n] = amp[n] * ur[n]; hci[n] = amp[n] * ui[n]; }
    return fit_carriers(hcr, hci, amp, turn, noise_pw, c_out, a2);
}

#define LEAP      2.0f      /* times the usual */
#define LEAP_MIN  0.02f
#define USUAL_MAX 0.25f     /* 100 km/h: 0.2 */
#define KNOWN_BACK 24        /* the gains are asked for this many symbols after the window's first (fe_equalize_symbol) */
void ofdm_known_reset(ofdm_known_t *k) {
    memset(k, 0, sizeof *k);
    k->agree = 1.0f;
    k->usual = USUAL_MAX;
    k->turn2 = 0.02f;
    k->rough = 0.05f;
    for (int i = 0; i < 4; i++) k->g_turn[i] = -1.0f;
}

#define AT(t) ((unsigned)(t) % OFDM_KNOWN_WIN)
static float comb_apart(const float a[2][28], const float b[2][28]) {
    float d = 0.0f;
    for (int c = 0; c < 2; c++) for (int i = 0; i < 28; i++) { const float e = a[c][i] - b[c][i]; d += e * e; }
    return d;
}

/* The channel leaps where samples were lost, where the antennas' weights are set anew and where the sender changes its
 * power, and a burst of another sender breaks a few symbols that the channel goes on after: a symbol that is further from
 * the last one of its carriers than noise and the usual turn explain is left out, and two such in a row that are like each
 * other begin a new piece. No estimate mixes pieces: before, a leap spoilt the 16 symbols on either side of it. */
static int leapt(const ofdm_known_t *k, float d, float pw, float noise, int age) {
    const float far = (float)age * 0.25f, usual = k->usual * pw > noise ? k->usual * pw : noise;
    const float most = LEAP * (usual + k->turn2 * (far * far - 1.0f) * pw) + LEAP_MIN * pw, all = LEAP * noise + 0.6f * pw;
    return d > (most < all ? most : all);
}

void ofdm_known_push(ofdm_known_t *k, const float x[2][28], int ph, float noise) {
    const int64_t n = k->n++;
    const unsigned at = AT(n);
    float pw = 0.0f;
    for (int c = 0; c < 2; c++) for (int i = 0; i < 28; i++) {
        const float a = x[c][i] * g_signs[ph + 4 * i];
        k->v[at][c][i] = a;
        pw += a * a;
    }
    k->ph[at] = (uint8_t)ph;
    k->seg[at] = 0;
    noise *= 2.0f * 28.0f;                  /* of a difference */
    if (n < 4) return;
    const float d4 = comb_apart(k->v[at], k->v[AT(n - 4)]), share = d4 < USUAL_MAX * pw ? d4 / pw : USUAL_MAX;
    const int like = !leapt(k, d4, pw, noise, 4);       /* (before this one counts) */
    k->usual += (share - k->usual) * (1.0f / 16.0f);
    for (int age = 4; age < OFDM_KNOWN_WIN && age <= n; age += 4) {
        const unsigned was = AT(n - age);
        if (k->ph[was] != ph) break;        /* (the pilots' place was corrected) */
        if (k->seg[was] != k->cur || !k->cur) continue;
        const float d = age == 4 ? d4 : comb_apart(k->v[at], k->v[was]);
        if (age == 4 ? !like : leapt(k, d, pw, noise, age) || (like && 4.0f * d4 < d)) break;
        k->seg[at] = k->cur;
        const unsigned was8 = AT(n - 8);
        if (age == 4 && n >= 8 && k->seg[was8] == k->cur && k->ph[was8] == ph) {
            const float f = k->pw > 0.0f ? KNOWN_FOLLOW : 1.0f;
            k->pw += (pw - k->pw) * f;
            k->d4 += (d - k->d4) * f;
            k->d8 += (comb_apart(k->v[at], k->v[was8]) - k->d8) * f;
            /* the noise is alike in both differences, what the turn adds goes with its square */
            const float clean = k->pw - 0.5f * k->d4;
            float t2 = clean > 0.1f * k->pw ? (k->d8 - k->d4) / (3.0f * clean) : 0.0f;
            t2 = t2 < 1e-4f ? 1e-4f : t2 > 1.0f ? 1.0f : t2;
            const float rough = 0.5f * k->d4 / (k->pw + 1e-30f) - 0.5f * t2;
            k->turn2 = t2;
            k->rough = rough < 0.003f ? 0.003f : rough > 1.0f ? 1.0f : rough;
        }
        return;
    }
    const unsigned was = AT(n - 4);
    if (k->seg[was] || k->ph[was] != ph || !like || pw < noise) return;       /* (nor does noise alone begin one) */
    /* the four sets of carriers find the same leap one after the other */
    const int64_t behind = n - 4 - k->start[k->cur & 7u];
    int joins = k->cur && behind >= 0 && behind < 8;
    for (int64_t o = n - 5; joins && o >= k->start[k->cur & 7u]; o--) joins = k->seg[AT(o)] != k->cur || k->ph[AT(o)] != ph;
    if (!joins) {
        k->cur = k->cur + 1u ? k->cur + 1u : 1u;
        k->start[k->cur & 7u] = n - 4;
    }
    k->seg[at] = k->seg[was] = k->cur;
}

uint32_t ofdm_known_piece(const ofdm_known_t *k, int64_t t) {
    for (int far = 0; far < OFDM_KNOWN_WIN; far++) {
        const int64_t a = t + far, b = t - 1 - far;
        if (a < k->n && a >= k->n - OFDM_KNOWN_WIN && a >= 0 && k->seg[AT(a)]) return k->seg[AT(a)];
        if (b < k->n && b >= k->n - OFDM_KNOWN_WIN && b >= 0 && k->seg[AT(b)]) return k->seg[AT(b)];
    }
    return 0;
}

static float sinc_of(float x) { return fabsf(x) < 0.02f ? 1.0f - x * x * (1.0f / 6.0f) : sinf(x) / x; }

static void comb_weights(float *g, const int64_t *when, int m, int64_t t, const float *corr, float w, float rough) {
    float a[8][9], sum = 0.0f;
    for (int i = 0; i < m; i++) {
        for (int j = 0; j < i; j++) a[i][j] = a[j][i] = corr[(when[i] - when[j]) >> 2];
        a[i][i] = 1.0f + rough;
        a[i][m] = sinc_of(w * 0.25f * ((float)(when[i] - t) + 0.5f));
    }
    for (int i = 0; i < m; i++) {           /* (positive definite: no pivoting) */
        const float inv = 1.0f / a[i][i];
        for (int r = i + 1; r < m; r++) {
            const float f = a[r][i] * inv;
            for (int j = i + 1; j <= m; j++) a[r][j] -= f * a[i][j];
        }
    }
    for (int i = m - 1; i >= 0; i--) {
        float x = a[i][m];
        for (int j = i + 1; j < m; j++) x -= a[i][j] * g[j];
        g[i] = x / a[i][i];
        sum += g[i];
    }
    const float inv = sum > 0.25f ? 1.0f / sum : 4.0f;
    for (int i = 0; i < m; i++) g[i] *= inv;
}

/* The comb half a symbol before symbol t: each carrier from its up to 8 symbols in the window, by the mean square error's
 * best weights for a channel whose echoes turn by up to w in 4 symbols, all speeds up to that alike. (That alone would be
 * 3 for 7.5: the mean goes by the strong echoes, and it is the weak ones' turn that a notch shows.) */
static void known_comb(ofdm_known_t *k, int64_t t, uint32_t piece) {
    const float w = sqrtf(7.5f * k->turn2);
    float corr[8];
    for (int i = 0; i < 8; i++) corr[i] = sinc_of(w * (float)i);
    const int64_t from = k->n > OFDM_KNOWN_WIN ? k->n - OFDM_KNOWN_WIN : 0;
    for (int p = 0; p < 4; p++) {
        int64_t when[OFDM_KNOWN_WIN];
        int m = 0;
        for (int64_t s = from; s < k->n && m < 8; s++)
            if (k->ph[AT(s)] == p && k->seg[AT(s)] == piece && (m == 0 || ((s - when[0]) & 3) == 0)) when[m++] = s;
        if (!m) continue;                   /* (what was there stays) */
        /* a whole window at its usual place: the weights are the last ones', as long as the channel turns and the noise is
         * about as then */
        const int64_t at = when[0] - t + KNOWN_BACK;
        const int whole = m == 8 && when[7] - when[0] == 28 && at >= 0 && at < 4;
        float own[8], *const g = whole ? k->g[at] : own;
        if (!whole || fabsf(k->turn2 - k->g_turn[at]) > 0.1f * k->turn2 || fabsf(k->rough - k->g_rough[at]) > 0.2f * k->rough) {
            comb_weights(g, when, m, t, corr, w, k->rough);
            if (whole) { k->g_turn[at] = k->turn2; k->g_rough[at] = k->rough; }
        }
        float re[28], im[28];
        memset(re, 0, sizeof re);
        memset(im, 0, sizeof im);
        for (int i = 0; i < m; i++) {
            const float f = g[i], *const x = k->v[AT(when[i])][0], *const y = k->v[AT(when[i])][1];
            for (int c = 0; c < 28; c++) { re[c] += f * x[c]; im[c] += f * y[c]; }
        }
        for (int c = 0; c < 28; c++) { k->re[p + 4 * c] = re[c]; k->im[p + 4 * c] = im[c]; }
    }
}

static void comb_between(float *h, int n) { h[n] = ((h[n - 1] + h[n + 1]) * 4.0f - h[n - 2] - h[n + 2]) * (1.0f / 6.0f); }

float ofdm_known_gain(ofdm_known_t *k, int64_t t, uint32_t piece, float dc, float noise_pw, float *amp, ofdm_carriers_t *c, float *a2) {
    known_comb(k, t, piece);
    const int fill = dc_comb(dc);
    comb_between(k->re, HOLE_COMB); comb_between(k->im, HOLE_COMB);
    if (fill >= 2 && fill < 110) { comb_between(k->re, fill); comb_between(k->im, fill); }
    float sr = 0.0f, si = 0.0f, pw = 1e-30f;
    for (int n = 0; n < 111; n++) {
        sr += k->re[n + 1] * k->re[n] + k->im[n + 1] * k->im[n];
        si += k->im[n + 1] * k->re[n] - k->re[n + 1] * k->im[n];
        pw += k->re[n] * k->re[n] + k->im[n] * k->im[n];
    }
    const float m = sqrtf(sr * sr + si * si);
    const turn_t turn = { m > 0.0f ? sr / m : 1.0f, m > 0.0f ? si / m : 0.0f };
    k->agree = m / pw;
    for (int n = 0; n < 112; n++) amp[n] = sqrtf(k->re[n] * k->re[n] + k->im[n] * k->im[n]);
    amp[112] = amp[111];
    return fit_carriers(k->re, k->im, amp, turn, noise_pw, c, a2);
}

/* It is the channel that goes in a line from one place to the next, not its inverse: close to a notch the inverse makes a
 * leap, and between the inverses before and after it there is nothing like it (with an echo turning 300 times a second,
 * 2.5 times the wrong points). */
#if defined(__aarch64__)
OFDM_FP16
#endif
void ofdm_gains_between(const ofdm_carriers_t *a, const ofdm_carriers_t *b, float f, OFDM_GAIN_T *restrict g_re, OFDM_GAIN_T *restrict g_im) {
    float same = b->inv_size / a->inv_size;     /* (each at its own mean size of 1) */
    if (!(same < 16.0f)) same = 16.0f;
    const float wa = same * (1.0f - f), k = b->inv_size, reg = b->reg;
#if defined(__aarch64__)
    const float16x8_t va = vdupq_n_f16((float16_t)wa), vb = vdupq_n_f16((float16_t)f), vk = vdupq_n_f16((float16_t)k), flo = vdupq_n_f16((float16_t)reg);
    for (int j = 0; j < 896; j += 16) {     /* (two at a time: one alone waits for its own results) */
        float16x8_t r0 = vmulq_f16(vld1q_f16(&a->re[j]), va), r1 = vmulq_f16(vld1q_f16(&a->re[j + 8]), va);
        float16x8_t q0 = vmulq_f16(vld1q_f16(&a->im[j]), va), q1 = vmulq_f16(vld1q_f16(&a->im[j + 8]), va);
        r0 = vfmaq_f16(r0, vld1q_f16(&b->re[j]), vb); r1 = vfmaq_f16(r1, vld1q_f16(&b->re[j + 8]), vb);
        q0 = vfmaq_f16(q0, vld1q_f16(&b->im[j]), vb); q1 = vfmaq_f16(q1, vld1q_f16(&b->im[j + 8]), vb);
        float16x8_t d0 = vfmaq_f16(flo, r0, r0), d1 = vfmaq_f16(flo, r1, r1);
        d0 = vfmaq_f16(d0, q0, q0); d1 = vfmaq_f16(d1, q1, q1);
        float16x8_t i0 = vrecpeq_f16(d0), i1 = vrecpeq_f16(d1);
        const float16x8_t s0 = vrecpsq_f16(d0, i0), s1 = vrecpsq_f16(d1, i1);
        i0 = vmulq_f16(i0, vk); i1 = vmulq_f16(i1, vk);
        i0 = vmulq_f16(i0, s0); i1 = vmulq_f16(i1, s1);
        vst1q_f16(&g_re[j], vmulq_f16(i0, r0)); vst1q_f16(&g_re[j + 8], vmulq_f16(i1, r1));
        vst1q_f16(&g_im[j], vnegq_f16(vmulq_f16(i0, q0))); vst1q_f16(&g_im[j + 8], vnegq_f16(vmulq_f16(i1, q1)));
    }
#else
    for (int j = 0; j < 896; j++) {
        const float r = a->re[j] * wa + b->re[j] * f, q = a->im[j] * wa + b->im[j] * f, iv = k / (r * r + q * q + reg);
        g_re[j] = iv * r;
        g_im[j] = -iv * q;
    }
#endif
}
