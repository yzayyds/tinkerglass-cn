/* The lap card's text from the phone's state.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "look.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void look_lap(int32_t ms, char *out, int cap) {
    if (ms <= 0) { snprintf(out, (size_t)cap, "\xe2\x80\x94"); return; }   /* — */
    int cs = (ms + 5) / 10;
    int m = cs / 6000, s = cs / 100 % 60, f = cs % 100;
    if (m > 0) snprintf(out, (size_t)cap, "%d:%02d.%02d", m, s, f);
    else snprintf(out, (size_t)cap, "%d.%02d", s, f);
}

void look_running(int32_t ms, char *out, int cap) {
    int ds = ms > 0 ? ms / 100 : 0;
    int m = ds / 600, s = ds / 10 % 60, f = ds % 10;
    if (m > 0) snprintf(out, (size_t)cap, "%d:%02d.%d", m, s, f);
    else snprintf(out, (size_t)cap, "%d.%d", s, f);
}

void look_delta(int32_t ms, char *out, int cap) {
    int cs = (abs(ms) + 5) / 10;
    snprintf(out, (size_t)cap, "%s%d.%02d", ms < 0 ? "\xe2\x88\x92" : "+", cs / 100, cs % 100);   /* − or + */
}

static void chip(look_t *o, const char *text, look_ink ink) {
    if (o->chip[0]) return;               /* the first one wins: NO LINK before LAND */
    snprintf(o->chip, sizeof o->chip, "%s", text);
    o->chip_ink = ink;
}

static void stat(look_stat *s, const char *key, const char *value) {
    snprintf(s->key, sizeof s->key, "%s", key);
    snprintf(s->value, sizeof s->value, "%s", value);
}

static void build_result(const olp_state *st, look_result *r) {
    int n = st->n_laps;
    snprintf(r->kicker, sizeof r->kicker, "RACE DONE \xc2\xb7 %d LAP%s", n, n == 1 ? "" : "S");
    int64_t total = 0;
    int32_t best = 0;
    for (int i = 0; i < n; i++) {
        total += st->lap_times[i];
        if (!best || st->lap_times[i] < best) best = st->lap_times[i];
    }
    if (!best) best = st->best_ms;
    /* The goal: the best lap, or the best N laps in a row (when N laps were flown). */
    int g = st->goal_n > 1 && n >= st->goal_n ? st->goal_n : 1, gstart = -1;
    if (g > 1) {
        int64_t gbest = 0;
        for (int i = 0; i + g <= n; i++) {
            int64_t sum = 0;
            for (int j = i; j < i + g; j++) sum += st->lap_times[j];
            if (!gbest || sum < gbest) { gbest = sum; gstart = i; }
        }
        look_lap((int32_t)(gbest > 3600000 ? 3600000 : gbest), r->best, sizeof r->best);
        snprintf(r->goal, sizeof r->goal, "BEST %d IN A ROW", g);
    } else {
        look_lap(best, r->best, sizeof r->best);
        snprintf(r->goal, sizeof r->goal, "BEST LAP");
    }
    r->new_pb = st->new_pb;
    if (st->has_pb_delta) {
        char d[16];
        look_delta(st->pb_delta_ms, d, sizeof d);
        snprintf(r->versus, sizeof r->versus, "%s %s", d, st->pb_delta_ms < 0 ? "on the old PB" : "to the PB");
        r->versus_ink = st->pb_delta_ms < 0 ? INK_MINT : INK_DIM;
    }
    char t[16];
    look_lap(n ? (int32_t)(total > 3600000 ? 3600000 : total) : 0, t, sizeof t);
    stat(&r->stats[0], "TOTAL", t);
    look_lap(n ? (int32_t)(total / n) : 0, t, sizeof t);
    stat(&r->stats[1], "AVG", t);
    /* The third stat is whatever the big number is not: the best lap when the goal is N in a row, else the slowest lap. */
    char key[12];
    int32_t slowest = 0;
    for (int i = 0; i < n; i++) if (st->lap_times[i] > slowest) slowest = st->lap_times[i];
    if (g > 1) { look_lap(best, t, sizeof t); snprintf(key, sizeof key, "BEST LAP"); }
    else { look_lap(slowest, t, sizeof t); snprintf(key, sizeof key, "SLOWEST"); }
    stat(&r->stats[2], key, t);
    if (n > 1) {
        double avg = (double)total / n, var = 0;
        for (int i = 0; i < n; i++) var += (st->lap_times[i] - avg) * (st->lap_times[i] - avg);
        int cs = (int)(sqrt(var / n) / 10 + 0.5);
        snprintf(t, sizeof t, "\xc2\xb1%d.%02d", cs / 100, cs % 100);   /* ± */
    } else snprintf(t, sizeof t, "\xe2\x80\x94");
    stat(&r->stats[3], "SPREAD", t);

    int first = n > RESULT_BARS ? n - RESULT_BARS : 0;   /* the last laps */
    int32_t lo = 0, hi = 0;
    for (int i = first; i < n; i++) {
        if (!lo || st->lap_times[i] < lo) lo = st->lap_times[i];
        if (st->lap_times[i] > hi) hi = st->lap_times[i];
    }
    r->n_bars = n - first;
    r->labels = r->n_bars <= 8;
    for (int i = first; i < n; i++) {
        look_bar *b = &r->bars[i - first];
        int32_t l = st->lap_times[i];
        b->height = 270 + (hi > lo ? (int)(730LL * (l - lo) / (hi - lo)) : 0);
        b->best = g > 1 ? (i >= gstart && i < gstart + g) : l == best;
        look_lap(l, b->label, sizeof b->label);
    }
}

void look_build(const olp_state *st, int64_t age_ms, int link_lost, unsigned show, look_t *o) {
    memset(o, 0, sizeof *o);
    o->main_ink = INK_WHITE;
    if (!st || st->phase == OLP_IDLE) return;
    o->visible = 1;
    o->lost = link_lost != 0;
    if (link_lost) chip(o, "NO LINK", INK_AMBER);
    if (st->land && (show & OLP_SHOW_LAND)) chip(o, "LAND", INK_AMBER);
    if (st->pack[0] && (show & OLP_SHOW_PACK)) snprintf(o->line2, sizeof o->line2, "PACK %s", st->pack);
    switch (st->phase) {
    case OLP_PLACING:
        snprintf(o->kicker, sizeof o->kicker, "OVERLAP");
        snprintf(o->main, sizeof o->main, "SETUP");
        o->main_ink = INK_DIM;
        break;
    case OLP_READY:
        snprintf(o->kicker, sizeof o->kicker, "OVERLAP");
        snprintf(o->main, sizeof o->main, "READY");
        break;
    case OLP_COUNTDOWN:
        snprintf(o->kicker, sizeof o->kicker, "GET READY");
        snprintf(o->main, sizeof o->main, "%d", st->countdown);
        o->main_ink = INK_MINT;
        break;
    case OLP_ARMED:
        snprintf(o->kicker, sizeof o->kicker, "ARMED");
        snprintf(o->main, sizeof o->main, "GO");
        o->main_ink = INK_MINT;
        snprintf(o->line2, sizeof o->line2, "CROSS THE GATE");
        break;
    case OLP_RACING: {
        /* The split card: the last lap and its gap to the lap before, held until the next crossing. No running
         * clock: the pilot wants the comparison, not the time. */
        (void)age_ms;
        o->split = 1;
        o->line2[0] = 0;                               /* no pack line while racing */
        int lap = st->laps > 0 ? st->laps : 1;
        /* The track's goal: with N laps in a row, the card shows the total of the last N laps (once they are flown),
         * and the gap is the phone's, against what the layout compares with (the lap before, the race's best, the PB). */
        int series = st->series_n > 1 && st->series_last_ms > 0 && st->laps >= st->series_n;
        if (st->target > 0) snprintf(o->kicker, sizeof o->kicker, "LAP %d/%d", lap, st->target);
        else snprintf(o->kicker, sizeof o->kicker, "LAP %d", lap);
        if (series) {
            size_t n = strlen(o->kicker);
            snprintf(o->kicker + n, sizeof o->kicker - n, " \xc2\xb7 LAST %d", st->series_n);
        }
        if (series && (show & OLP_SHOW_LAST)) look_lap(st->series_last_ms, o->main, sizeof o->main);
        else if (st->last_ms > 0 && (show & OLP_SHOW_LAST)) look_lap(st->last_ms, o->main, sizeof o->main);
        else if (st->laps == 0 && st->holeshot_ms > 0) {   /* the first crossing: the holeshot, until the first lap */
            snprintf(o->kicker, sizeof o->kicker, "HOLESHOT");
            if (show & OLP_SHOW_LAST) look_lap(st->holeshot_ms, o->main, sizeof o->main);
        } else if (st->laps == 0) snprintf(o->main, sizeof o->main, "GO");
        o->gap_block = (show & OLP_SHOW_DELTA) != 0;
        o->gap_ink = INK_NEUTRAL;
        if (o->gap_block && st->has_gap) {
            look_delta(st->gap_ms, o->gap, sizeof o->gap);
            o->gap_ink = st->gap_ms < 0 ? INK_FASTER : st->gap_ms > 0 ? INK_SLOWER : INK_NEUTRAL;
        }
        if (st->newbest && st->last_ms > 0) snprintf(o->badge, sizeof o->badge, "BEST");
        break;
    }
    case OLP_RESULT:
        o->result = 1;
        build_result(st, &o->r);
        break;
    case OLP_PAUSED:
        snprintf(o->kicker, sizeof o->kicker, "%d LAPS", st->laps);
        look_lap(st->best_ms, o->main, sizeof o->main);
        snprintf(o->line2, sizeof o->line2, "BEST LAP");
        if (st->series_n > 1 && st->series_best_ms > 0) {
            char t[16];
            look_lap(st->series_best_ms, t, sizeof t);
            snprintf(o->line2, sizeof o->line2, "BEST %d IN A ROW %s", st->series_n, t);
        }
        break;
    default:
        o->visible = 0;
        break;
    }
}

int look_equal(const look_t *a, const look_t *b) { return !memcmp(a, b, sizeof *a); }

int look_held_back(const look_t *l, int64_t since_event_ms) {
    return l->visible && l->split && !l->lost && since_event_ms > LOOK_HOLD_MS;
}

static int starts_race(olp_phase p) { return p == OLP_COUNTDOWN || p == OLP_ARMED || p == OLP_RACING; }

void look_latch_feed(look_latch *l, const olp_state *st, int64_t now_ms) {
    if ((l->on || l->done) && st->sid != l->st.sid) { l->on = 0; l->done = 0; }   /* another race screen */
    if (st->phase == OLP_RESULT) {
        if (!l->on && !l->done) { l->on = 1; l->at = now_ms; }
        l->st = *st;
    } else if (starts_race(st->phase)) {
        l->on = 0; l->done = 0;
    } else if (!l->on) {
        l->done = 0;
        l->st.sid = st->sid;
    }
}

const olp_state *look_latch_result(look_latch *l, int64_t now_ms) {
    if (l->on && now_ms - l->at >= LOOK_RESULT_MS) { l->on = 0; l->done = 1; }
    return l->on ? &l->st : NULL;
}
