/* OLP1 parsing and answers (PROTOCOL.md).
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "olp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const PHASES[] = { "idle", "placing", "ready", "countdown", "armed", "racing", "paused", "result" };
static const char *const ANCHORS[OLP_ANCHORS] = { "top_left", "top_center", "top_right", "middle_left",
                                                  "middle_right", "bottom_left", "bottom_center", "bottom_right" };
static const unsigned char CELLS[OLP_ANCHORS][2] = { { 0, 0 }, { 1, 0 }, { 2, 0 }, { 0, 1 }, { 2, 1 }, { 0, 2 }, { 1, 2 }, { 2, 2 } };
static const char *const SHOWS[] = { "last", "delta", "pack", "land" };

static int32_t to_i32(const char *v) {
    long long n = strtoll(v, NULL, 10);
    if (n > 2147483647LL) n = 2147483647LL;
    if (n < -2147483647LL) n = -2147483647LL;
    return (int32_t)n;
}

static uint32_t to_u32(const char *v) { return (uint32_t)strtoull(v, NULL, 10); }

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void olp_look_default(olp_look *lk) {
    memset(lk, 0, sizeof *lk);
    lk->anchor = 1;
    lk->size = OLP_SIZE_STANDARD;
    lk->show = OLP_SHOW_ALL;
    lk->opacity = 82;
}

int olp_anchor_from_name(const char *name) {
    for (int i = 0; i < OLP_ANCHORS; i++) if (name && !strcmp(name, ANCHORS[i])) return i;
    return -1;
}

const char *olp_anchor_name(int anchor) { return anchor >= 0 && anchor < OLP_ANCHORS ? ANCHORS[anchor] : ANCHORS[1]; }

void olp_anchor_cell(int anchor, int *col, int *row) {
    if (anchor < 0 || anchor >= OLP_ANCHORS) anchor = 1;
    *col = CELLS[anchor][0];
    *row = CELLS[anchor][1];
}

static void apply_state(olp_state *st, const char *k, const char *v) {
    if (!strcmp(k, "sid")) st->sid = to_u32(v);
    else if (!strcmp(k, "seq")) st->seq = to_u32(v);
    else if (!strcmp(k, "phase")) {
        for (int i = 0; i < (int)(sizeof PHASES / sizeof *PHASES); i++)
            if (!strcmp(v, PHASES[i])) st->phase = (olp_phase)i;
    }
    else if (!strcmp(k, "countdown")) st->countdown = to_i32(v);
    else if (!strcmp(k, "laps")) st->laps = to_i32(v);
    else if (!strcmp(k, "target")) st->target = to_i32(v);
    else if (!strcmp(k, "lap_ms")) st->lap_ms = to_i32(v);
    else if (!strcmp(k, "last_ms")) st->last_ms = to_i32(v);
    else if (!strcmp(k, "best_ms")) st->best_ms = to_i32(v);
    else if (!strcmp(k, "delta_ms")) st->delta_ms = to_i32(v);
    else if (!strcmp(k, "has_delta")) st->has_delta = to_i32(v) != 0;
    else if (!strcmp(k, "goal_n")) st->goal_n = to_i32(v);
    else if (!strcmp(k, "holeshot_ms")) st->holeshot_ms = to_i32(v);
    else if (!strcmp(k, "gap_ms")) { st->gap_ms = to_i32(v); st->has_gap = 1; }
    else if (!strcmp(k, "newbest")) st->newbest = to_i32(v) != 0;
    else if (!strcmp(k, "land")) st->land = to_i32(v) != 0;
    else if (!strcmp(k, "series_n")) st->series_n = to_i32(v);
    else if (!strcmp(k, "series_last_ms")) st->series_last_ms = to_i32(v);
    else if (!strcmp(k, "series_best_ms")) st->series_best_ms = to_i32(v);
    else if (!strcmp(k, "pack")) snprintf(st->pack, sizeof st->pack, "%s", v);
    else if (!strcmp(k, "new_pb")) st->new_pb = to_i32(v) != 0;
    else if (!strcmp(k, "pb_delta_ms")) { st->pb_delta_ms = to_i32(v); st->has_pb_delta = 1; }
    else if (!strcmp(k, "lap_times")) {
        st->n_laps = 0;
        const char *p = v;
        while (*p && st->n_laps < OLP_MAX_LAPS) {
            char *end;
            long ms = strtol(p, &end, 10);
            if (end == p) break;
            if (ms > 0 && ms < 3600000) st->lap_times[st->n_laps++] = (int32_t)ms;
            p = *end == ',' ? end + 1 : end;
            if (*end != ',') break;
        }
    }
}

static void apply_look(olp_look *lk, const char *k, const char *v) {
    if (!strcmp(k, "ver")) lk->ver = to_u32(v);
    else if (!strcmp(k, "anchor")) { int a = olp_anchor_from_name(v); if (a >= 0) lk->anchor = a; }
    else if (!strcmp(k, "size")) lk->size = !strcmp(v, "compact") ? OLP_SIZE_COMPACT : OLP_SIZE_STANDARD;
    else if (!strcmp(k, "opacity")) lk->opacity = clamp(to_i32(v), OLP_OPACITY_MIN, 100);
    else if (!strcmp(k, "show")) {
        lk->show = 0;
        char b[64];
        snprintf(b, sizeof b, "%s", v);
        for (char *t = strtok(b, ","); t; t = strtok(NULL, ","))
            for (int i = 0; i < 4; i++) if (!strcmp(t, SHOWS[i])) lk->show |= 1u << i;
    }
}

olp_kind olp_parse(const char *buf, size_t len, olp_state *st, olp_look *lk) {
    if (!buf || len < 5 || len > OLP_MAX) return OLP_NONE;
    char b[OLP_MAX + 1];
    memcpy(b, buf, len);
    b[len] = 0;
    if (memchr(b, 0, len)) return OLP_NONE;          /* embedded NUL: not text */
    char *line = b, *nl = strchr(line, '\n');
    if (nl) *nl = 0;
    size_t ll = strlen(line);
    if (ll && line[ll - 1] == '\r') line[--ll] = 0;
    olp_kind kind;
    if (!strcmp(line, "OLP1 hello")) kind = OLP_HELLO;
    else if (!strcmp(line, "OLP1 state")) kind = OLP_STATE;
    else if (!strcmp(line, "OLP1 bye")) kind = OLP_BYE;
    else if (!strcmp(line, "OLP1 look")) kind = OLP_LOOK;
    else return OLP_NONE;
    if (kind == OLP_HELLO || kind == OLP_BYE) return kind;
    if ((kind == OLP_STATE && !st) || (kind == OLP_LOOK && !lk)) return OLP_NONE;
    if (kind == OLP_STATE) memset(st, 0, sizeof *st);
    else olp_look_default(lk);
    while (nl) {
        line = nl + 1;
        nl = strchr(line, '\n');
        if (nl) *nl = 0;
        ll = strlen(line);
        if (ll && line[ll - 1] == '\r') line[--ll] = 0;
        char *eq = strchr(line, '=');
        if (!eq || eq == line) continue;
        *eq = 0;
        if (kind == OLP_STATE) apply_state(st, line, eq + 1);
        else apply_look(lk, line, eq + 1);
    }
    if (kind == OLP_STATE) {
        if (st->countdown < 0) st->countdown = 0;
        if (st->laps < 0) st->laps = 0;
        if (st->target < 0) st->target = 0;
        if (st->lap_ms < 0) st->lap_ms = 0;
        if (st->holeshot_ms < 0) st->holeshot_ms = 0;
    }
    return kind;
}

int olp_here(char *out, size_t cap, const char *version) {
    int n = snprintf(out, cap, "OLP1 here\nmod=overlap\nversion=%s\nproto=1\n", version);
    return n < 0 || (size_t)n >= cap ? -1 : n;
}

int olp_ack(char *out, size_t cap, uint32_t seq, int shown, uint32_t look) {
    int n = snprintf(out, cap, "OLP1 ack\nseq=%u\nshown=%d\nlook=%u\n", seq, shown ? 1 : 0, look);
    return n < 0 || (size_t)n >= cap ? -1 : n;
}

int olp_look_format(char *out, size_t cap, const olp_look *lk) {
    char show[40] = "";
    for (int i = 0; i < 4; i++)
        if (lk->show & (1u << i)) { if (show[0]) strcat(show, ","); strcat(show, SHOWS[i]); }
    int n = snprintf(out, cap, "OLP1 look\nver=%u\nanchor=%s\nsize=%s\nshow=%s\nopacity=%d\n",
                     lk->ver, olp_anchor_name(lk->anchor),
                     lk->size == OLP_SIZE_COMPACT ? "compact" : "standard", show, lk->opacity);
    return n < 0 || (size_t)n >= cap ? -1 : n;
}

int olp_is_newer(const olp_state *last, int have_last, const olp_state *next) {
    if (!have_last || last->sid != next->sid) return 1;
    return (int32_t)(next->seq - last->seq) > 0;
}
