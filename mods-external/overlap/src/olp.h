/* OLP1: the OverLap laps protocol (PROTOCOL.md). Pure C, host-testable.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OLP_H
#define OLP_H

#include <stddef.h>
#include <stdint.h>

#define OLP_PORT 47810
#define OLP_MAX 512

typedef enum { OLP_NONE, OLP_HELLO, OLP_STATE, OLP_BYE, OLP_LOOK } olp_kind;

typedef enum {
    OLP_IDLE, OLP_PLACING, OLP_READY, OLP_COUNTDOWN, OLP_ARMED, OLP_RACING, OLP_PAUSED,
    OLP_RESULT                   /* the race was saved: its result card, until the next start */
} olp_phase;

#define OLP_MAX_LAPS 30          /* the result's lap list: the phone sends the last 30 */

typedef struct {
    uint32_t sid, seq;
    olp_phase phase;
    int countdown, laps, target;
    int32_t lap_ms, last_ms, best_ms, delta_ms;
    int has_delta, newbest, land;
    int32_t holeshot_ms;         /* racing, no lap yet: Go to the first crossing, 0 = not crossed */
    int32_t gap_ms;              /* last lap minus the lap before it (the split card) */
    int has_gap;
    int series_n;
    int goal_n;                  /* result: the track's goal, N laps in a row; 0 or 1 = the best lap */
    int32_t series_last_ms, series_best_ms;
    char pack[16];
    /* result: every lap (ms, oldest first), and the best lap against the pilot's PB before this race */
    int32_t lap_times[OLP_MAX_LAPS];
    int n_laps;
    int new_pb, has_pb_delta;
    int32_t pb_delta_ms;
} olp_state;

/* The card's layout, set in the app (Settings › Goggles) and kept by the goggles. */
typedef enum { OLP_SIZE_STANDARD, OLP_SIZE_COMPACT } olp_size;
enum { OLP_SHOW_LAST = 1, OLP_SHOW_DELTA = 2, OLP_SHOW_PACK = 4, OLP_SHOW_LAND = 8, OLP_SHOW_ALL = 15 };
#define OLP_ANCHORS 8            /* the edges and corners of a 3x3 grid, no centre: 0 top_left … 7 bottom_right */
#define OLP_OPACITY_MIN 40

typedef struct {
    uint32_t ver;                /* the phone's layout version, echoed in acks */
    int anchor;
    olp_size size;
    unsigned show;               /* OLP_SHOW_* bits */
    int opacity;                 /* card background, percent: OLP_OPACITY_MIN..100 */
} olp_look;

void olp_look_default(olp_look *lk);
/* "top_center" → 1; -1 when unknown */
int olp_anchor_from_name(const char *name);
const char *olp_anchor_name(int anchor);
/* The anchor's column and row in the 3x3 grid (0..2). */
void olp_anchor_cell(int anchor, int *col, int *row);

/* Parses one datagram: fills *st for OLP_STATE (zeroed first), *lk for OLP_LOOK (defaults first). NULL pointers
 * make that kind OLP_NONE. OLP_NONE: not OLP1 or not understood. */
olp_kind olp_parse(const char *buf, size_t len, olp_state *st, olp_look *lk);

/* The goggles' answers; return the length written (always < cap), or -1 if it does not fit. `look` is the version of
 * the layout in use (0: none from a phone). */
int olp_here(char *out, size_t cap, const char *version);
int olp_ack(char *out, size_t cap, uint32_t seq, int shown, uint32_t look);
/* A layout as an `OLP1 look` datagram (also how the goggles keep it on disk). */
int olp_look_format(char *out, size_t cap, const olp_look *lk);

/* A state newer than the last one accepted (same sid and larger seq, or another sid). */
int olp_is_newer(const olp_state *last, int have_last, const olp_state *next);

#endif
