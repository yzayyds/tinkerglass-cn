/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Two sums of the radio's four antennas (hook/ap_pair.h, IQP_FMT_PAIR55) made one signal, carrier by carrier.
 *
 * After the FFT the two sums' carriers have a 2 x 2 covariance, taken over a few symbols and neighbours; it needs no
 * known symbols and does not mind the tracker's turns and moves, which both sums get alike. Its strongest direction
 * against the sums' own noise (known from the radio's weights) is the best mix for that carrier. Mixed, the symbols go
 * the way one antenna's do: the equalizer sees a channel with shallower notches. */
#ifndef OFDM_PAIR_H
#define OFDM_PAIR_H

#include "ofdm_resample.h"
#include "iq_pack.h"

/* May this frame go through ofdm_pair_resample()? Its own format counts, not the first frame's: a stream that the radio
 * starts again can come back in another one, with more samples in the same bytes. room: what fits into each sum */
static inline int ofdm_pair_takes(unsigned fmt, size_t n, size_t room) {
    return (fmt & IQP_FMT_MASK) == IQP_FMT_PAIR55 && n <= room && iqp_payload_bytes(fmt, (uint32_t)n) <= 32768u - sizeof(struct iqp_frame_hdr);
}

#if defined(__aarch64__)
#define OFDM_PAIR_RATE  30720000u
#define OFDM_PAIR_UP    225
#define OFDM_PAIR_DOWN  256
#define OFDM_PAIR_TAPS  4
#define OFDM_PAIR_N     1024
#define OFDM_PAIR_HIST  16          /* samples kept before a block */
#define OFDM_PAIR_BLOCK 2048        /* samples resampled at once */
#define OFDM_PAIR_WAIT  16          /* changes of weights on their way to the tracker */

typedef struct { float w[2][4][2]; uint64_t at; } ofdm_pair_w_t;

typedef struct {            /* the resampler: where the samples come in */
    float16_t h[OFDM_PAIR_UP][OFDM_PAIR_TAPS];
    float16_t x[OFDM_PAIR_HIST + OFDM_PAIR_BLOCK][4];       /* I, Q, I, Q of a sample */
    int       fill;
    uint32_t  ph;
} ofdm_pair_rs_t;

typedef struct {            /* the combiner: where the symbols are taken; carriers in the FFT's order */
    float16_t sum[4][OFDM_PAIR_N / 2], cov[4][OFDM_PAIR_N / 2];     /* of every two: |a|^2, |b|^2, re and im of b conj(a): new, and over time */
    float16_t e[4][OFDM_PAIR_N / 2];                        /* the best mix, for every second carrier: a's re and im, b's */
    float16_t v[4][OFDM_PAIR_N];                            /* and for all of them */
    float     whole[4];                                     /* the best mix for all carriers together */
    unsigned  n_sum, since;
    float     ni[3][2];                                     /* the noise's inverse: aa, bb, ab */
    ofdm_pair_w_t now, wait[OFDM_PAIR_WAIT];
    unsigned  w_in, w_out;
    int       have;
} ofdm_pair_t;

void   ofdm_pair_rs_init(ofdm_pair_rs_t *r);
/* A frame's n samples (even) behind its prelude, at 30.72 MS/s, less their mean, into both sums' 27 MS/s
 * (OFDM_RING_F16_SCALE). Returns how many; less than n. */
size_t ofdm_pair_resample(ofdm_pair_rs_t *r, const uint8_t *src, size_t n, ofdm_cf16_t *a, ofdm_cf16_t *b);
void   ofdm_pair_init(ofdm_pair_t *p);
/* From the next symbol on nothing of before counts */
void   ofdm_pair_restart(ofdm_pair_t *p);
/* The samples from `at` on have these weights */
void   ofdm_pair_weights(ofdm_pair_t *p, const struct iqp_pair_prelude *w, uint64_t at);
/* One symbol's carriers of both sums, taken from sample `at` on, mixed into the first's place */
void   ofdm_pair_mix(ofdm_pair_t *p, uint64_t at, float16_t *ar, float16_t *ai, const float16_t *br, const float16_t *bi);
#endif

#endif /* OFDM_PAIR_H */
