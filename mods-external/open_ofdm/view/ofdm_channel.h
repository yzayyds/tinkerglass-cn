/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Comb pilot channel estimation & interpolation (ported from fpvDROID native/dsp/hdz/channel.cpp). */
#ifndef OFDM_CHANNEL_H
#define OFDM_CHANNEL_H

#include "ofdm_mode.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#define OFDM_GAIN_T float16_t
#else
#define OFDM_GAIN_T float
#endif

void ofdm_channel_init(void);
/* The channel of the 896 carriers from -444 on at one place in time, at a mean size of 1 */
typedef struct {
    OFDM_GAIN_T re[896], im[896];
    float inv_size, reg;        /* 1 over its mean size; what the gains' denominator is kept above 0 by */
} ofdm_carriers_t;
/* The gains of the carriers at f of the way from a to b */
void ofdm_gains_between(const ofdm_carriers_t *a, const ofdm_carriers_t *b, float f, OFDM_GAIN_T *restrict g_re, OFDM_GAIN_T *restrict g_im);
/* The channel of the 896 carriers, and with a2 its power; amp, ur, ui: the channel on the comb, its
 * angles signed as last time unless from_pilots. sure: 0 at first, then kept between calls. Returns by how many samples
 * the channel's mean delay lies behind the place the symbols are taken from (-64 to 64). */
float ofdm_channel_gain(const float *h2r, const float *h2i, const float *cnt,
                       const float *pil_r, const float *pil_i, int from_pilots, float *sure,
                       float dc, float noise_pw, float *amp, float *ur, float *ui,
                       ofdm_carriers_t *c, float *a2);

/* The channel from the scattered pilots' known signs (ofdm_channel.c), without the roots' doubt */
#define OFDM_KNOWN_WIN 32       /* symbols it is taken from */
typedef struct {
    float    v[OFDM_KNOWN_WIN][2][28];  /* by symbol: the 28 comb carriers it carries, their signs off */
    uint8_t  ph[OFDM_KNOWN_WIN];        /* the first of them */
    uint32_t seg[OFDM_KNOWN_WIN];       /* the piece of time without a leap it belongs to; 0: to none, it came in broken */
    int64_t  n;                         /* symbols so far */
    uint32_t cur;                       /* the newest piece */
    int64_t  start[8];                  /* [piece & 7]: its first symbol */
    float    pw, d4, d8;                /* means: a symbol's power, its difference to 4 and to 8 symbols before */
    float    usual;                     /* mean difference of a symbol to 4 before, of its power 1, leaps too */
    float    turn2, rough;              /* from those: how far the channel turns in 4 symbols (mean square angle), and the noise, both of its power 1 */
    float    g[4][8], g_turn[4], g_rough[4];    /* [first symbol's place]: the last whole window's weights and what they were for */
    float    agree;                     /* how well the comb carriers agree with their neighbours: about 0.1 when the signs are not these */
    float    re[112], im[112];          /* the comb at the place asked for last */
} ofdm_known_t;
void ofdm_known_reset(ofdm_known_t *k);
/* The next symbol, x its 28 comb carriers from carrier ph on in steps of 4, noise a carrier's noise power */
void ofdm_known_push(ofdm_known_t *k, const float x[2][28], int ph, float noise);
/* The piece at symbol t or next to it, 0: none */
uint32_t ofdm_known_piece(const ofdm_known_t *k, int64_t t);
/* as ofdm_channel_gain, half a symbol before symbol t, from the symbols of one piece */
float ofdm_known_gain(ofdm_known_t *k, int64_t t, uint32_t piece, float dc, float noise_pw, float *amp, ofdm_carriers_t *c, float *a2);

#endif /* OFDM_CHANNEL_H */
