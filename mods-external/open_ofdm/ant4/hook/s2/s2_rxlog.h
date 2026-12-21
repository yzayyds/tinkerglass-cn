/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * s2_rxlog.h: the receiver's state in the stream itself ("Extra reception log").
 *
 * Every symbol packet has a word that nothing uses (s2_ofdm_sym_pkt.reserved, 0). The 32 of a chunk together carry this
 * block: word i in packet i. The host knows it by its id and its sum; an image without it sends zeros. The block is
 * filled when the chunk's first bank is worked on, so it tells what was set when the chunk's symbols came in.
 * Counters run on from the start of the stream: a chunk that gets lost takes nothing with it but its maxima.
 *
 * The layout is for both sides, the rest for the AP image built with -DS2_RXLOG=1 (build_ap_ofdm.py --target ap-log).
 * Without it every S2_RXLOG_* is nothing and the image is the same byte for byte.
 */
#ifndef S2_RXLOG_H
#define S2_RXLOG_H

#include <stdint.h>

#define S2_RXLOG_WORDS    32u
#define S2_RXLOG_MAGIC    0x584cu       /* "XL" */
#define S2_RXLOG_VERSION  1u            /* another one: words have changed their meaning; a spare word put to use is none */
#define S2_RXLOG_ID       ((S2_RXLOG_MAGIC << 16) | (S2_RXLOG_VERSION << 8) | S2_RXLOG_WORDS)

#define S2_RXLOG_FOLLOW_ASKED (1u << 0) /* the stream was started with weights that follow */
#define S2_RXLOG_FOLLOW       (1u << 1) /* and they do: the guard has not taken them back */
#define S2_RXLOG_GUARD        (1u << 2) /* the guard's last window was bad: one more and it acts */
#define S2_RXLOG_WEIGHTS      (1u << 3) /* there are weights */
#define S2_RXLOG_LOCKED       (1u << 4)
#define S2_RXLOG_CP           (1u << 5) /* the CP makes the weights */
#define S2_RXLOG_TRACK_SHIFT  8u        /* 4 bits: S2_DEMOD_TRACK_* now */

struct s2_rxlog {
    uint32_t id;                /*  0 */
    uint32_t chunk;             /*  1 */
    uint32_t sym;               /*  2: sym_idx of the chunk's first symbol */
    int8_t   gain_db[4];        /*  3: per antenna, as the next three */
    uint16_t rms[4];            /*  4 */
    uint16_t peak[4];           /*  6 */
    uint8_t  share[4];          /*  8: of the combination, 255 = all */
    uint16_t coh_q10;           /*  9: coherence of the cyclic prefix, 0..1024; measured every 4th chunk */
    uint8_t  clip_mask;
    uint8_t  fe_state;          /*     1 acquiring, 2 tracking */
    uint32_t gain_steps;        /* 10 */
    uint32_t lna_steps;         /* 11: of all antennas together */
    uint32_t time_steps;        /* 12: the window moved */
    int32_t  time_sum;          /* 13: by so many samples in all */
    uint32_t time_sym;          /* 14: sym_idx from which the last move counts */
    int32_t  nco_hz;            /* 15: carrier offset, as followed */
    int16_t  cfo_hz;            /* 16: what was left of it */
    uint16_t age_max;           /*     the oldest the weights got since the last chunk, symbols since they were taken */
    uint32_t builds;            /* 17: weights taken from the CP */
    uint32_t build_us;          /* 18: the time they took the CP, all together */
    uint16_t build_max_us;      /* 19: the longest since the last chunk */
    uint16_t bad_streak;
    uint32_t overruns;          /* 20 */
    uint16_t restarts;          /* 21 */
    uint16_t skips;
    uint32_t flags;             /* 22: S2_RXLOG_* */
    uint32_t proc_us;           /* 23: time spent on chunks, all together: whole, AP, DSP */
    uint32_t ap_us;             /* 24 */
    uint32_t dsp_us;            /* 25 */
    uint32_t spare[5];          /* 26: 0 */
    uint32_t sum;               /* 31: s2_rxlog_sum() */
};
_Static_assert(sizeof(struct s2_rxlog) == 4u * S2_RXLOG_WORDS, "s2_rxlog size");

/* Over the order as well: packets of two chunks must not pass for one block */
static inline uint32_t s2_rxlog_sum(const uint32_t w[S2_RXLOG_WORDS])
{
    uint32_t s = 0u;
    for (uint32_t i = 0u; i < S2_RXLOG_WORDS - 1u; i++) s = s * 31u + w[i];
    return s;
}

#ifdef S2_RXLOG
/* ---- AP only; included after the state it tells about ---- */
static union { struct s2_rxlog b; uint32_t w[S2_RXLOG_WORDS]; } g_rxlog;
/* What the packets carry: a copy made when the block is complete. Weight builds and window moves count on in g_rxlog
 * while the chunk's banks are sent; written from g_rxlog itself, the words no longer matched their sum. */
static uint32_t g_rxlog_out[S2_RXLOG_WORDS];
static uint32_t g_rxlog_w_sym;          /* sym_in when the weights were taken */
static uint32_t g_rxlog_age, g_rxlog_build_max;

static inline void s2_rxlog_reset(void)
{
    for (uint32_t i = 0u; i < S2_RXLOG_WORDS; i++) g_rxlog.w[i] = g_rxlog_out[i] = 0u;
    g_rxlog_w_sym = g_rxlog_age = g_rxlog_build_max = 0u;
}

/* sym_in starts again at 0 with every restart */
static inline void s2_rxlog_aged(uint32_t sym_in)
{
    if (sym_in < g_rxlog_w_sym) g_rxlog_w_sym = 0u;
    const uint32_t age = sym_in - g_rxlog_w_sym;
    if (age > g_rxlog_age) g_rxlog_age = age;
}

static inline void s2_rxlog_built(uint32_t sym_in, uint32_t cyc)
{
    const uint32_t us = cyc / 416u;
    s2_rxlog_aged(sym_in);
    g_rxlog_w_sym = sym_in;
    g_rxlog.b.builds++;
    g_rxlog.b.build_us += us;
    if (us > g_rxlog_build_max) g_rxlog_build_max = us;
}

static inline void s2_rxlog_moved(int32_t d, uint32_t sym)
{
    g_rxlog.b.time_steps++;
    g_rxlog.b.time_sum += d;
    g_rxlog.b.time_sym  = sym;
}

static __attribute__((noinline)) void s2_rxlog_take(const struct s2_ofdm_demod *d, const struct s2_auto_fe *fe, uint32_t k,
                                                    uint32_t idx_off, uint32_t asked, uint32_t track, uint32_t guard,
                                                    uint32_t cp_on, uint32_t share_q8, uint32_t overruns, uint32_t restarts,
                                                    uint32_t skips, uint32_t proc_us, uint32_t ap_us, uint32_t dsp_us)
{
    struct s2_rxlog *b = &g_rxlog.b;
    b->id    = S2_RXLOG_ID;
    b->chunk = k;
    b->sym   = d->sym_in + idx_off;
    if (fe) {
        const struct s2_agc_ch *ch[4] = { &fe->agc_a0, &fe->agc_a1, &fe->agc_a2, &fe->agc_a3 };
        const uint32_t rms[4] = { fe->rms_a0, fe->rms_a1, fe->rms_a2, fe->rms_a3 };
        const uint32_t pk[4]  = { fe->peak_a0, fe->peak_a1, fe->peak_a2, fe->peak_a3 };
        uint32_t lna = 0u;
        for (uint32_t a = 0u; a < 4u; a++) {
            b->gain_db[a] = (int8_t)ch[a]->gain_db;
            b->rms[a]     = (uint16_t)rms[a];
            b->peak[a]    = (uint16_t)pk[a];
            lna          += ch[a]->lna_switches;
        }
        b->coh_q10    = (uint16_t)fe->cp_coh_q10;
        b->clip_mask  = (uint8_t)fe->clip_mask;
        b->fe_state   = (uint8_t)fe->state;
        b->gain_steps = fe->agc_updates;
        b->lna_steps  = lna;
        b->nco_hz     = fe->nco_hz;
        b->cfo_hz     = (int16_t)fe->cfo_resid_hz;
    }
    g_rxlog.w[8] = share_q8;
    s2_rxlog_aged(d->sym_in);
    b->age_max      = (uint16_t)((g_rxlog_age > 65535u) ? 65535u : g_rxlog_age);
    b->build_max_us = (uint16_t)((g_rxlog_build_max > 65535u) ? 65535u : g_rxlog_build_max);
    g_rxlog_age = g_rxlog_build_max = 0u;
    b->bad_streak = (uint16_t)((d->bad_streak > 65535u) ? 65535u : d->bad_streak);
    b->overruns   = overruns;
    b->restarts   = (uint16_t)restarts;
    b->skips      = (uint16_t)skips;
    b->flags      = ((asked & S2_DEMOD_TRACK_FOLLOW) ? S2_RXLOG_FOLLOW_ASKED : 0u) |
                    ((track & S2_DEMOD_TRACK_FOLLOW) ? S2_RXLOG_FOLLOW : 0u) | (guard ? S2_RXLOG_GUARD : 0u) |
                    (d->weights_valid ? S2_RXLOG_WEIGHTS : 0u) | (d->locked ? S2_RXLOG_LOCKED : 0u) |
                    (cp_on ? S2_RXLOG_CP : 0u) | ((track & 15u) << S2_RXLOG_TRACK_SHIFT);
    b->proc_us = proc_us;
    b->ap_us   = ap_us;
    b->dsp_us  = dsp_us;
    b->sum     = s2_rxlog_sum(g_rxlog.w);
    for (uint32_t i = 0u; i < S2_RXLOG_WORDS; i++) g_rxlog_out[i] = g_rxlog.w[i];
}

/* The packets of a stream lie in buffers of 32, each on a 16 KiB boundary: the address tells the word */
static inline void s2_rxlog_put(const uint32_t *pkt_axi, uint32_t n)
{
    uint32_t i = (pkt_axi[0] & 0x3fffu) / (uint32_t)sizeof(struct s2_ofdm_sym_pkt);
    for (uint32_t f = 0u; f < n; f++, i++)
        ((struct s2_ofdm_sym_pkt *)(uintptr_t)pkt_axi[f])->reserved = g_rxlog_out[i & (S2_RXLOG_WORDS - 1u)];
}
#define S2_RXLOG_RESET()          s2_rxlog_reset()
#define S2_RXLOG_BUILT(sym, cyc)  s2_rxlog_built(sym, cyc)
#define S2_RXLOG_MOVED(d, sym)    s2_rxlog_moved(d, sym)
#define S2_RXLOG_TAKE(...)        s2_rxlog_take(__VA_ARGS__)
#define S2_RXLOG_PUT(axi, n)      s2_rxlog_put(axi, n)
#else
#define S2_RXLOG_RESET()          ((void)0)
#define S2_RXLOG_BUILT(sym, cyc)  ((void)0)
#define S2_RXLOG_MOVED(d, sym)    ((void)0)
#define S2_RXLOG_TAKE(...)        ((void)0)
#define S2_RXLOG_PUT(axi, n)      ((void)0)
#endif

#endif /* S2_RXLOG_H */
