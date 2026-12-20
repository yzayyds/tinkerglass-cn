/* What the lap card shows, from the phone's last state and the goggles' clock. Pure C, host-testable.
 * The wording follows GoggleOSD's LapOSDState (spike-goggles-display/GoggleOSD): not localized, dots in times,
 * next to Betaflight's own OSD.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef LOOK_H
#define LOOK_H

#include <stdint.h>
#include "olp.h"

typedef enum { INK_WHITE, INK_DIM, INK_MINT, INK_RED, INK_AMBER, INK_FASTER, INK_SLOWER, INK_NEUTRAL } look_ink;

#define RESULT_BARS 12   /* the result's lap bars: the last 12 laps */

typedef struct { char key[12]; char value[16]; } look_stat;
typedef struct { int height; int best; char label[12]; } look_bar;   /* height in ‰ of the bar area */

/* The result card after a saved race (GoggleOSD's summary). */
typedef struct {
    char kicker[32];      /* "RACE DONE · 8 LAPS" */
    int new_pb;           /* the NEW PB chip */
    char goal[24];        /* what the big number is: "BEST LAP" or "BEST 3 IN A ROW" */
    char best[16];        /* the track's goal, big: the best lap, or the best N laps in a row */
    char versus[40];      /* "−0.21 on the old PB" / "+0.30 to the PB", empty without a PB */
    look_ink versus_ink;
    look_stat stats[4];   /* TOTAL, AVG, BEST n, SPREAD */
    int n_bars, labels;   /* labels: each bar's time under it (8 bars or fewer) */
    look_bar bars[RESULT_BARS];
} look_result;

typedef struct {
    int visible;          /* 0: no pane at all */
    int result;           /* 1: draw `r`, the result card, instead of the lap card */
    int split;            /* racing: the split card, `gap` in a coloured block beside the lap (kicker) and its time (main) */
    char gap[16];         /* "−0.21" / "+0.58", empty: no gap shown (first lap, or Gap off) */
    look_ink gap_ink;     /* INK_FASTER, INK_SLOWER or INK_NEUTRAL */
    int gap_block;        /* the coloured block is drawn (Gap on in the layout) */
    int lost;             /* the link is lost (NO LINK): the card stays up whatever the hold */
    look_result r;
    int mint;             /* new best: the mint card */
    char kicker[24];      /* top left, mono ("LAP 4/10") */
    char badge[12];       /* chip after the kicker ("BEST"), empty for none */
    char chip[12];        /* second chip ("LAND", "NO LINK"), empty for none */
    look_ink chip_ink;
    char line2[32];       /* under the kicker ("LAST 12.34") */
    char delta[16];       /* third line ("−0.21"), empty for none */
    look_ink delta_ink;
    char main[16];        /* the big number, right aligned */
    look_ink main_ink;
} look_t;

/* Milliseconds since the state arrived (goggles' monotonic clock), whether the link is lost (no state for 3 s), and
 * the lines the layout shows (OLP_SHOW_* bits). */
void look_build(const olp_state *st, int64_t age_ms, int link_lost, unsigned show, look_t *out);

/* Same strings as GoggleOSD's OSDTime: lap "12.34" / "1:05.20", running clock "12.3" / "1:05.2",
 * delta "−0.21" / "+0.40" (U+2212 for minus). */
void look_lap(int32_t ms, char *out, int cap);
void look_running(int32_t ms, char *out, int cap);
void look_delta(int32_t ms, char *out, int cap);

int look_equal(const look_t *a, const look_t *b);

/* The racing card shows for this long after each event (a crossing, the race starting, the Land call), then the
 * goggles show the bare video until the next one. The other cards (setup, countdown, the end, the result) stay. */
#define LOOK_HOLD_MS 4000

/* 1 when the card should be hidden for now: a racing card `since_event_ms` after its last event, with the link up. */
int look_held_back(const look_t *l, int64_t since_event_ms);

/* The result card shows for LOOK_RESULT_MS after it first arrives, or until a new race starts (countdown, armed,
 * racing), whatever the phone sends meanwhile: it keeps up through the save, the ready screen and the phone leaving
 * the race screen. After that it stays hidden while the phone keeps sending the same result. */
#define LOOK_RESULT_MS 10000

typedef struct {
    int on;               /* showing `st` */
    int done;             /* shown its time: hidden until the next race or another session */
    int64_t at;           /* when it first showed */
    olp_state st;         /* the latest result state */
} look_latch;

/* Every newer state from the phone, at `now_ms`. */
void look_latch_feed(look_latch *l, const olp_state *st, int64_t now_ms);

/* The result state to show at `now_ms`, or NULL. */
const olp_state *look_latch_result(look_latch *l, int64_t now_ms);

#endif
