/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* "Extra reception log": what the DSP engine's firmware says about itself in the spare word of every packet
 * (ant4/hook/s2/s2_rxlog.h), as a log line every two seconds, and a short line for every burst of bad symbols with the
 * state before and after it. The firmware says it only in the image made for that; from another one there is nothing
 * in that word, rl_chunk() returns 0 and no line is ever written. One thread. Test: test/rxlog_test.c. */
#ifndef OFDM_RXLOG_H
#define OFDM_RXLOG_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../ant4/hook/s2/s2_usb_proto.h"
#include "../ant4/hook/s2/s2_rxlog.h"

#define RL_ROW     8            /* bad symbols in a row that make a burst */
#define RL_LONG    25568u       /* symbols (1 s): a burst is told by then, and once only */
#define RL_A_MIN   20           /* bursts told a minute, at most */
#define RL_LOST    4096u        /* a larger step of the symbol's number is a new count, no loss */
#define RL_SYM_S   (1056.0 / 27e6)

typedef struct { struct s2_rxlog b; uint64_t at; } rl_block_t;      /* at: rl_t's count of symbols at its first one */

typedef struct {
    rl_block_t hist[3];         /* the newest first */
    int        have;            /* how many of them */
    int        other;           /* the version of a block that is not known here; 0: none seen */
    uint64_t   at;              /* symbols so far, the lost ones too */
    uint32_t   next;            /* the sym_idx due */
    int        started;

    /* since the last line */
    struct s2_rxlog was;
    uint32_t   n, bursts, untold, longest;
    int        g_lo, g_hi, cfo_lo, cfo_hi;
    uint32_t   coh_lo, age, build_max, proc_max, clip;
    uint64_t   rms[4], share[4], coh, ages;
    uint32_t   no_follow;

    /* the burst that runs */
    int        row, good;       /* bad ones in a row now, good ones since the last bad one */
    int        open, told;      /* a first bad symbol has come; told already as it lasts so long */
    int        worst_row;
    uint64_t   first, last;
    uint32_t   bad, lost;
    double     worst;
    rl_block_t before;
    int        have_before, stepped;
    uint64_t   step_at;         /* the first gain step since `before` */

    uint64_t   when[RL_A_MIN];  /* `at` of the last lines told */
    unsigned   when_i;
    char       out[1500];       /* lines not written yet */
} rl_t;

static inline void rl_say(rl_t *t, const char *line) {
    const size_t at = strlen(t->out), n = strlen(line);
    if (at + n < sizeof t->out) memcpy(t->out + at, line, n + 1);
}

static inline double rl_db(double err) { return err > 0.0 ? 10.0 * log10(err) : -99.0; }

/* The burst that is over, or lasts too long: `b` is the state after it */
static inline void rl_tell(rl_t *t, const rl_block_t *b, int lasts) {
    const uint32_t len = (uint32_t)(t->last - t->first + 1u);
    t->bursts++;
    if (len > t->longest) t->longest = len;
    const uint64_t minute = (uint64_t)(60.0 / RL_SYM_S), old = t->when[t->when_i];
    if (old && t->at - old < minute) { t->untold++; return; }
    t->when[t->when_i] = t->at ? t->at : 1u;
    t->when_i = (t->when_i + 1u) % RL_A_MIN;

    const struct s2_rxlog *n = &b->b, *w = t->have_before ? &t->before.b : n;
    char gain[64], move[64], line[480];
    snprintf(gain, sizeof gain, t->have_before ? "no" : "?");
    snprintf(move, sizeof move, t->have_before ? "no" : "?");
    if (n->gain_steps != w->gain_steps)
        snprintf(gain, sizeof gain, "yes/%u@%+lld", n->gain_steps - w->gain_steps, (long long)(t->step_at - t->first));
    if (n->time_steps != w->time_steps)
        snprintf(move, sizeof move, "yes/%u@%+lld(%+d)", n->time_steps - w->time_steps,
                 (long long)(b->at + (uint64_t)(int64_t)(int32_t)(n->time_sym - n->sym) - t->first), (int)(n->time_sum - w->time_sum));
    snprintf(line, sizeof line,
             "open_ofdm (s2): burst t=%.2fs len=%u%s bad=%u lost=%u worst=%.1fdB gain=%s time=%s db=%+d>%+d coh=%u>%u "
             "rms=%u/%u/%u/%u>%u/%u/%u/%u share=%u/%u/%u/%u>%u/%u/%u/%u age=%u>%u cfo=%+d>%+dHz clip=%x>%x lna=%+d ovr=%+d restarts=%+d follow=%d>%d\n",
             (double)t->first * RL_SYM_S, len, lasts ? "+" : "", t->bad, t->lost, rl_db(t->worst), gain, move,
             w->gain_db[0], n->gain_db[0], w->coh_q10, n->coh_q10,
             w->rms[0], w->rms[1], w->rms[2], w->rms[3], n->rms[0], n->rms[1], n->rms[2], n->rms[3],
             w->share[0], w->share[1], w->share[2], w->share[3], n->share[0], n->share[1], n->share[2], n->share[3],
             w->age_max, n->age_max, w->cfo_hz, n->cfo_hz, w->clip_mask, n->clip_mask, (int)(n->lna_steps - w->lna_steps),
             (int)(n->overruns - w->overruns), (int)(int16_t)(n->restarts - w->restarts),
             !!(w->flags & S2_RXLOG_FOLLOW), !!(n->flags & S2_RXLOG_FOLLOW));
    rl_say(t, line);
}

static inline void rl_count(rl_t *t, const struct s2_rxlog *b) {
    if (!t->n++) {
        t->g_lo = 127; t->g_hi = -128; t->cfo_lo = 1 << 20; t->cfo_hi = -(1 << 20); t->coh_lo = ~0u;
    }
    for (int a = 0; a < 4; a++) {
        if (b->gain_db[a] < t->g_lo) t->g_lo = b->gain_db[a];
        if (b->gain_db[a] > t->g_hi) t->g_hi = b->gain_db[a];
        t->rms[a] += b->rms[a];
        t->share[a] += b->share[a];
    }
    if (b->cfo_hz < t->cfo_lo) t->cfo_lo = b->cfo_hz;
    if (b->cfo_hz > t->cfo_hi) t->cfo_hi = b->cfo_hz;
    t->coh += b->coh_q10;
    if (b->coh_q10 < t->coh_lo) t->coh_lo = b->coh_q10;
    t->ages += b->age_max;
    if (b->age_max > t->age) t->age = b->age_max;
    if (b->build_max_us > t->build_max) t->build_max = b->build_max_us;
    if (t->have && b->chunk == t->hist[0].b.chunk + 1u && b->proc_us - t->hist[0].b.proc_us > t->proc_max)
        t->proc_max = b->proc_us - t->hist[0].b.proc_us;
    t->clip |= b->clip_mask;
    t->no_follow += (b->flags & S2_RXLOG_FOLLOW_ASKED) && !(b->flags & S2_RXLOG_FOLLOW);
}

/* A chunk as it came, before its symbols go to rl_symbol(). 1: it carries a block, 0: it does not (an image without),
 * -1: one of a version that is not known here */
static inline int rl_chunk(rl_t *t, const struct s2_ofdm_sym_pkt *p, size_t n) {
    uint32_t w[S2_RXLOG_WORDS];
    if (n != S2_RXLOG_WORDS || p[0].reserved >> 16 != S2_RXLOG_MAGIC) return 0;
    if (p[0].reserved != S2_RXLOG_ID) { t->other = (int)(p[0].reserved >> 8 & 0xffu); return -1; }
    for (size_t i = 0; i < n; i++) w[i] = p[i].reserved;
    if (w[S2_RXLOG_WORDS - 1u] != s2_rxlog_sum(w)) return 0;      /* packets that were not written anew */
    rl_block_t b = { .at = t->at };
    memcpy(&b.b, w, sizeof w);
    if (t->started && !(p[0].flags & S2_OFDM_SYM_FLAG_LOCK_RESET) && p[0].sym_idx - t->next < RL_LOST) b.at += p[0].sym_idx - t->next;
    if (!t->have) t->was = b.b;
    rl_count(t, &b.b);
    if (t->open && !t->stepped && t->have_before && b.b.gain_steps != t->before.b.gain_steps) { t->stepped = 1; t->step_at = b.at; }
    t->hist[2] = t->hist[1];
    t->hist[1] = t->hist[0];
    t->hist[0] = b;
    if (t->have < 3) t->have++;
    if (t->open && t->good >= RL_ROW) {                         /* over, and this is the state after it */
        if (t->worst_row >= RL_ROW && !t->told) rl_tell(t, &b, 0);
        t->open = 0;
    }
    return 1;
}

static inline void rl_bad(rl_t *t, uint64_t at, uint32_t n, int lost, double err) {
    if (!t->open) {
        t->open = 1;
        t->told = t->row = t->worst_row = t->stepped = 0;
        t->bad = t->lost = 0;
        t->worst = 0.0;
        t->first = at;
        t->have_before = 0;
        for (int i = 0; i < t->have && !t->have_before; i++)    /* not the chunk's own: a step may be in it already */
            if (t->hist[i].at + S2_RXLOG_WORDS <= at) { t->before = t->hist[i]; t->have_before = 1; }
        for (int i = t->have - 1; i >= 0 && t->have_before; i--)
            if (!t->stepped && t->hist[i].at > t->before.at && t->hist[i].b.gain_steps != t->before.b.gain_steps) { t->stepped = 1; t->step_at = t->hist[i].at; }
    }
    t->good = 0;
    t->row += (int)n;
    if (t->row > t->worst_row) t->worst_row = t->row;
    t->last = at + n - 1u;
    t->bad += n;
    if (lost) t->lost += n;
    if (err > t->worst) t->worst = err;
    if (!t->told && t->worst_row >= RL_ROW && t->last - t->first >= RL_LONG && t->have) { t->told = 1; rl_tell(t, &t->hist[0], 1); }
}

/* verdict: 1 a bad symbol, 0 a good one, -1 none of the picture's; err: its error by its power */
static inline void rl_symbol(rl_t *t, uint32_t sym, int reset, int verdict, double err) {
    const uint32_t gap = t->started && !reset ? sym - t->next : 0u;
    if (gap >= RL_LOST && gap > (uint32_t)-RL_LOST) return;     /* had that one */
    if (gap && gap < RL_LOST) { rl_bad(t, t->at, gap, 1, 0.0); t->at += gap; }
    t->next = sym + 1u;
    t->started = 1;
    const uint64_t at = t->at++;
    if (verdict > 0) rl_bad(t, at, 1u, 0, err);
    else if (!verdict) { t->row = 0; if (t->open) t->good++; }
}

/* The line for what came since the last one; 0 if no block came */
static inline int rl_line(rl_t *t, char *out, size_t size) {
    if (!t->n) return 0;
    const struct s2_rxlog *b = &t->hist[0].b, *w = &t->was;
    const double n = t->n;
    const uint32_t builds = b->builds - w->builds, chunks = b->chunk - w->chunk;
    double all = 0.0;
    for (int a = 0; a < 4; a++) all += (double)t->share[a];
    if (all <= 0.0) all = 1.0;
    snprintf(out, size,
             "open_ofdm (s2): rxlog n=%u gain=%+d..%+ddB steps=%u lna=%u rms=%.0f/%.0f/%.0f/%.0f share=%.0f/%.0f/%.0f/%.0f%% "
             "coh=%.0f/%u time=%u(%+d) cfo=%+d..%+dHz nco=%+dHz age=%.0f/%u cp=%.0f/%uus builds=%u ovr=%u clip=%x "
             "follow=%d/%d nofollow=%.0f%% guard=%d track=%u restarts=%u skips=%u proc=%.0f/%uus ap=%.0fus dsp=%.0fus bursts=%u untold=%u longest=%u\n",
             t->n, t->g_lo, t->g_hi, b->gain_steps - w->gain_steps, b->lna_steps - w->lna_steps,
             t->rms[0] / n, t->rms[1] / n, t->rms[2] / n, t->rms[3] / n,
             100.0 * t->share[0] / all, 100.0 * t->share[1] / all, 100.0 * t->share[2] / all, 100.0 * t->share[3] / all,
             t->coh / n, t->coh_lo, b->time_steps - w->time_steps, (int)(b->time_sum - w->time_sum), t->cfo_lo, t->cfo_hi, b->nco_hz,
             t->ages / n, t->age, builds ? (double)(b->build_us - w->build_us) / builds : 0.0, t->build_max, builds,
             b->overruns - w->overruns, t->clip, !!(b->flags & S2_RXLOG_FOLLOW), !!(b->flags & S2_RXLOG_FOLLOW_ASKED),
             100.0 * t->no_follow / n, !!(b->flags & S2_RXLOG_GUARD), b->flags >> S2_RXLOG_TRACK_SHIFT & 15u,
             (unsigned)(uint16_t)(b->restarts - w->restarts), (unsigned)(uint16_t)(b->skips - w->skips),
             chunks ? (double)(b->proc_us - w->proc_us) / chunks : 0.0, t->proc_max,
             chunks ? (double)(b->ap_us - w->ap_us) / chunks : 0.0, chunks ? (double)(b->dsp_us - w->dsp_us) / chunks : 0.0,
             t->bursts, t->untold, t->longest);
    t->was = *b;
    t->n = t->bursts = t->untold = t->longest = t->no_follow = 0;
    t->age = t->build_max = t->proc_max = t->clip = 0;
    t->coh = t->ages = 0;
    memset(t->rms, 0, sizeof t->rms);
    memset(t->share, 0, sizeof t->share);
    return 1;
}
#endif
