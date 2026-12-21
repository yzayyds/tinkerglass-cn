/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * testplan.h — a development aid: a series of tests in a file on the goggles, stepped through from the mod's page
 * ("Next test", "Restart tests", run by channels.c). Pure C, no I/O, so a host test drives it (test/testplan_test.c).
 *
 * The file (data/open_ofdm/testplan.txt):
 *     # a comment (also ";")
 *     [1] E3T Flown              a block: its name follows the brackets (empty: what is in them)
 *     engine=E3T                 settings as in the mod's config file: key=value, values as the menu shows them
 *     rx=Flown
 *     [2] DSP 4 Faster
 *     engine=DSP 4 antennas
 *     weights=Faster
 * Settings a block does not name stay as they are. The blocks run in the file's order, the number in the brackets is
 * only a label. Blank lines, spaces around keys and values, and CRLF are fine. A line that is neither is a broken
 * file: nothing is applied. A key the mod does not have, or a value it has not, is skipped with a warning (tp_split).
 *
 * The position (data/open_ofdm/testplan.pos): how many blocks are done, and the plan's signature. Another plan (another
 * signature) starts at its first block.
 */
#ifndef OFDM_TESTPLAN_H
#define OFDM_TESTPLAN_H

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TP_MAX_BLOCKS 64
#define TP_MAX_KV     32
#define TP_KEY        40
#define TP_VAL        96
#define TP_NAME       64
#define TP_LINE       256

typedef struct { char key[TP_KEY], val[TP_VAL]; } tp_kv;
typedef struct { char name[TP_NAME]; int line, nkv; tp_kv kv[TP_MAX_KV]; } tp_block;
typedef struct { int n; uint32_t sig; tp_block b[TP_MAX_BLOCKS]; } tp_plan;

enum { TP_OK = 0, TP_UNKNOWN = 1, TP_BAD_VALUE = 2 };

static inline uint32_t tp_sig(const char *text) {
    uint32_t h = 2166136261u;
    for (const unsigned char *s = (const unsigned char *)text; *s; s++) h = (h ^ *s) * 16777619u;
    return h;
}

/* s[0..len) without spaces at both ends into out; 0 if it did not fit */
static inline int tp_trim(const char *s, size_t len, char *out, size_t n) {
    while (len && isspace((unsigned char)*s)) { s++; len--; }
    while (len && isspace((unsigned char)s[len - 1])) len--;
    if (len >= n) return 0;
    memcpy(out, s, len);
    out[len] = 0;
    return 1;
}

static inline int tp_flag(const char *v) {
    if (!strcmp(v, "1") || !strcmp(v, "on") || !strcmp(v, "true")) return 1;
    if (!strcmp(v, "0") || !strcmp(v, "off") || !strcmp(v, "false")) return 0;
    return -1;
}

/* 0, or -1 with err naming the line */
static inline int tp_parse(const char *text, tp_plan *p, char *err, size_t errn) {
    memset(p, 0, sizeof *p);
    p->sig = tp_sig(text);
    if (errn) err[0] = 0;
    int ln = 0;
    for (const char *l = text; *l;) {
        const char *e = strchr(l, '\n');
        size_t len = e ? (size_t)(e - l) : strlen(l);
        ln++;
        char line[TP_LINE];
        if (!tp_trim(l, len, line, sizeof line)) { snprintf(err, errn, "line %d: too long", ln); return -1; }
        l = e ? e + 1 : l + len;
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            char *close = strchr(line, ']');
            if (!close) { snprintf(err, errn, "line %d: no ] in the header", ln); return -1; }
            if (p->n >= TP_MAX_BLOCKS) { snprintf(err, errn, "line %d: more than %d tests", ln, TP_MAX_BLOCKS); return -1; }
            tp_block *b = &p->b[p->n++];
            b->line = ln;
            if (!tp_trim(close + 1, strlen(close + 1), b->name, sizeof b->name) ||
                (!b->name[0] && !tp_trim(line + 1, (size_t)(close - line - 1), b->name, sizeof b->name))) {
                snprintf(err, errn, "line %d: name too long", ln);
                return -1;
            }
            if (!b->name[0]) snprintf(b->name, sizeof b->name, "Test %d", p->n);
            continue;
        }
        char *eq = strchr(line, '=');
        char key[TP_KEY], val[TP_VAL];
        if (!eq) { snprintf(err, errn, "line %d: neither [header] nor key=value", ln); return -1; }
        if (!tp_trim(line, (size_t)(eq - line), key, sizeof key) || !key[0]) {
            snprintf(err, errn, "line %d: bad key", ln);
            return -1;
        }
        if (!tp_trim(eq + 1, strlen(eq + 1), val, sizeof val)) { snprintf(err, errn, "line %d: value too long", ln); return -1; }
        if (!p->n) {
            snprintf(err, errn, "line %d: %s before the first [test]", ln, key);
            return -1;
        }
        tp_block *b = &p->b[p->n - 1];
        int k = 0;
        while (k < b->nkv && strcmp(b->kv[k].key, key)) k++;     /* a key named twice: the last one */
        if (k == b->nkv) {
            if (b->nkv >= TP_MAX_KV) { snprintf(err, errn, "line %d: more than %d settings in one test", ln, TP_MAX_KV); return -1; }
            b->nkv++;
        }
        snprintf(b->kv[k].key, sizeof b->kv[k].key, "%s", key);
        snprintf(b->kv[k].val, sizeof b->kv[k].val, "%s", val);
    }
    if (!p->n) { snprintf(err, errn, "no [test] in the file"); return -1; }
    return 0;
}

/* The position file's text: the blocks done, if it is of this plan; else 0 */
static inline int tp_pos_read(const char *text, uint32_t sig, int n) {
    unsigned long s = 0;
    int done = -1;
    const char *d = text ? strstr(text, "done=") : NULL, *g = text ? strstr(text, "sig=") : NULL;
    if (d) done = atoi(d + 5);
    if (g) s = strtoul(g + 4, NULL, 16);
    if (!d || !g || (uint32_t)s != sig || done < 0) return 0;
    return done > n ? n : done;
}

static inline int tp_pos_format(char *out, size_t n, int done, uint32_t sig) {
    return snprintf(out, n, "done=%d\nsig=%08x\n", done, (unsigned)sig);
}

/* What a press does: the block to apply (0-based), or -1 when all are done. restart: from the first one. */
static inline int tp_next(const tp_plan *p, int done, int restart) {
    if (restart) return 0;
    return done < p->n ? done : -1;
}

/* key and value as the mod takes them: TP_OK, TP_UNKNOWN or TP_BAD_VALUE */
typedef int (*tp_check_fn)(const char *key, const char *val, void *ctx);

/* appends to out[0..n) at *used, cut at the end */
static inline void tp_cat(char *out, size_t n, size_t *used, const char *fmt, ...) {
    if (*used + 1 >= n) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(out + *used, n - *used, fmt, ap);
    va_end(ap);
    if (w > 0) *used += (size_t)w < n - *used ? (size_t)w : n - *used - 1;
}

/* The block's settings the mod takes into keys/vals (pointers into b, at most TP_MAX_KV); the others named in
 * skipped ("key=value (unknown setting), ..."). Returns how many are taken. */
static inline int tp_split(const tp_block *b, tp_check_fn check, void *ctx, const char **keys, const char **vals,
                           char *skipped, size_t sn) {
    int n = 0;
    size_t used = 0;
    if (sn) skipped[0] = 0;
    for (int i = 0; i < b->nkv; i++) {
        const int r = check(b->kv[i].key, b->kv[i].val, ctx);
        if (r == TP_OK) { keys[n] = b->kv[i].key; vals[n] = b->kv[i].val; n++; continue; }
        tp_cat(skipped, sn, &used, "%s%s=%s (%s)", used ? ", " : "", b->kv[i].key, b->kv[i].val,
               r == TP_UNKNOWN ? "unknown setting" : "not a value of it");
    }
    return n;
}

/* The log's line for a test: open_ofdm: TEST 2/5 "DSP 4 Faster" engine=DSP 4 antennas weights=Faster */
static inline void tp_log_line(char *out, size_t n, int idx, const tp_plan *p, const char *const *keys,
                               const char *const *vals, int nk, const char *skipped) {
    size_t used = 0;
    if (n) out[0] = 0;
    tp_cat(out, n, &used, "open_ofdm: TEST %d/%d \"%s\"", idx + 1, p->n, p->b[idx].name);
    for (int i = 0; i < nk; i++) tp_cat(out, n, &used, " %s=%s", keys[i], vals[i]);
    if (skipped && *skipped) tp_cat(out, n, &used, " SKIPPED %s", skipped);
}

#endif
