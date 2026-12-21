/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The panel first, then the pictures and the recorder (setting match_first).
 *
 * Giving the panel the camera's rate (genlock.h) makes it black for a moment, and while DJI's recorder runs it has no
 * effect: in flight (2026-12-20) the panel was set 14 s into a recording, went on at its 100 Hz, and the file kept its 47
 * frames a second; with the panel at 60 Hz it would have got 29. So the panel is set before a recording begins:
 *  - the camera's rate is remembered for each mode, so the panel can be set 2 s after the first picture, not 20;
 *  - while the craft's OSD says DISARMED, those 2 s go by behind the status page, and nothing is seen to go black;
 *  - a recording that is asked for meanwhile begins right after that, at the latest after REC_HOLD rounds;
 *  - one that runs already is interrupted for it, on the ground only (DISARMED), and goes on in a new file.
 * In flight none of this happens: the panel stays at its 100 Hz and the recorder records.
 *
 * The viewer and the goggles' UI, where the recorder is, tell each other by one digit in a file of the run directory. */
#ifndef OFDM_PANEL_FIRST_H
#define OFDM_PANEL_FIRST_H
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PANEL_FILE    "panel"           /* the viewer's */
#define RECORDER_FILE "recorder"        /* the UI's */
enum { PANEL_FREE, PANEL_SOON, PANEL_PAUSE, PANEL_SLOW };       /* do as you like; about to be set: wait; stop for a moment;
                                                                 * as FREE, and the panel has the camera's rate */
enum { REC_OFF, REC_RUNS, REC_WAITS, REC_CELLS };   /* CELLS: only the lossless one (cells_rec.h): DJI's is off, as with OFF */

static inline int word_read(const char *path) {
    char c = '0';
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    if (read(fd, &c, 1) != 1) c = '0';
    close(fd);
    return c >= '0' && c <= '3' ? c - '0' : 0;
}
static inline int word_write(const char *path, int v) {
    const char c = (char)('0' + v);
    const int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    const int ok = write(fd, &c, 1) == 1;
    close(fd);
    return ok ? 0 : -1;
}

/* ---- the UI's side: every 250 ms, one thread at a time ---- */
#define REC_HOLD   24                   /* rounds, 6 s: then it records whatever the panel does */
#define REC_AGAIN  40                   /* so many more a start is tried again */
typedef struct { int pending, rounds, asked; } rec_gate_t;

/* 1: start now, 0: stop, it goes on later; -1: nothing. ours: the recording is one that was begun here */
static inline int rec_gate_step(rec_gate_t *g, int panel, int runs, int idle, int ours) {
    if (panel != PANEL_PAUSE) g->asked = 0;
    if (g->pending) {
        g->rounds++;
        /* (PAUSE: the viewer asked for the stop and is not done. One that ends leaves it so: nothing is begun for it) */
        return idle && (panel == PANEL_FREE || (g->rounds >= REC_HOLD && panel != PANEL_PAUSE)) ? 1 : -1;
    }
    if (panel != PANEL_PAUSE || !runs || !ours || g->asked) return -1;
    g->asked = g->pending = 1; g->rounds = 0;
    return 0;
}

/* ---- the viewer's side ---- */
#define PF_HIDE    3500000u             /* us: the first pictures are kept back for no longer */
#define PF_UNSURE  250000u              /* the same while the craft's OSD was not read yet */
#define PF_SOON    5000000u
#define PF_ASK     5000000u             /* the recorder does not stop: then not */
#define PF_AGAIN   3000000u             /* the panel did not take the timing: not at once again */
#define PF_REFUSED 3
typedef struct { int refused, failed; uint64_t t_ask, t_ref; } panel_first_t;

static inline void pf_refused(panel_first_t *p, uint64_t now) { p->refused++; p->t_ref = now; }

/* on: the setting; due: genlock.h wants the panel set; soon: it will within PF_SOON; ground: 1 DISARMED, 0 not, -1 not
 * known. 1: set it now. *say: to the UI */
static inline int pf_step(panel_first_t *p, int on, int due, int soon, int rec, int ground, uint64_t now, int *say) {
    const int may = !p->refused || (ground == 1 && p->refused < PF_REFUSED && now - p->t_ref > PF_AGAIN);
    *say = PANEL_FREE;
    if (rec == REC_RUNS) {                                      /* it would have no effect */
        if (!on || !due || !may || ground != 1 || p->failed) { p->t_ask = 0; return 0; }
        if (!p->t_ask) p->t_ask = now;
        if (now - p->t_ask > PF_ASK) { p->failed = 1; return 0; }
        *say = PANEL_PAUSE;
        return 0;
    }
    p->t_ask = 0;
    if (rec == REC_OFF) p->failed = 0;
    if (!may) return 0;
    if (due || (on && soon)) *say = PANEL_SOON;
    return due;
}

/* Keep the pictures back until the panel is set? Never from a pilot in flight: only while DISARMED is read, or for the
 * moment until it can be. first: when the first picture came */
static inline int pf_hide(const panel_first_t *p, int soon, int ground, uint64_t first, uint64_t now) {
    return soon && !p->refused && first && now - first < (ground == 1 ? PF_HIDE : ground < 0 ? PF_UNSURE : 0u);
}

/* ---- the cameras' rates, one a mode: lines "<its nominal picture, ns> <ppm>" ---- */
#define RATES 8
#define RATE_MAX 150.0                  /* ppm; no two crystals differ by more */
typedef struct { long key[RATES]; double ppm[RATES]; int n; } rates_t;

static inline long rate_key(double T0) { return (long)(T0 * 1e3 + 0.5); }
static inline int rate_get(const rates_t *r, double T0, double *ppm) {
    for (int i = 0; i < r->n; i++) if (r->key[i] == rate_key(T0)) { *ppm = r->ppm[i]; return 1; }
    return 0;
}
static inline void rate_put(rates_t *r, double T0, double ppm) {
    if (!(ppm > -RATE_MAX && ppm < RATE_MAX)) return;
    int i = 0;
    while (i < r->n && r->key[i] != rate_key(T0)) i++;
    if (i == RATES) { memmove(r->key, r->key + 1, (RATES - 1) * sizeof *r->key); memmove(r->ppm, r->ppm + 1, (RATES - 1) * sizeof *r->ppm); i--; }
    else if (i == r->n) r->n++;
    r->key[i] = rate_key(T0); r->ppm[i] = ppm;
}
static inline void rates_read(rates_t *r, const char *path) {
    char line[80];
    r->n = 0;
    FILE *f = fopen(path, "re");
    while (f && fgets(line, sizeof line, f)) {
        char *e, *e2;
        const long key = strtol(line, &e, 10);
        const double ppm = strtod(e, &e2);
        if (key >= 10000000 && key <= 25000000 && e2 != e && strspn(e, " +-.0123456789") == (size_t)(e2 - e) && (*e2 == '\n' || !*e2)) rate_put(r, key * 1e-3, ppm);
    }
    if (f) fclose(f);
}
static inline void rates_text(const rates_t *r, char *out, size_t n) {
    size_t at = 0;
    *out = 0;
    for (int i = 0; i < r->n && at < n; i++) at += (size_t)snprintf(out + at, n - at, "%ld %.1f\n", r->key[i], r->ppm[i]);
}
#endif
