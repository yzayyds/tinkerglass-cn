// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * spectrum.h — Frequency-sorted tunable 5.8 GHz channel table, neighbor-aware
 * cleanest-channel scoring, and RAM-only live sweep IPC between
 * `analog_view scan ... live` (sender) and `channels` Search tab (receiver).
 *
 * Transport: Linux abstract-namespace AF_UNIX SOCK_DGRAM socket bound by
 * `channels` before requesting the sweep. Datagrams stay entirely in kernel
 * RAM (zero files, zero inode/mtime updates, zero flash writes on /data).
 */
#ifndef ANALOG_SPECTRUM_H
#define ANALOG_SPECTRUM_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "bands.h"
#include "tg_contract.h"

#define SPEC_MAGIC                  0x43455053u /* "SPEC" */
#define SPEC_VERSION                4u

#define SPEC_MAX                    64          /* 39 unique common (A B E F R), 63 unique all tunable */
#define SPEC_DBM_NONE               (-127)
#define SPEC_NEIGHBOR_MHZ           20          /* match SAME_MHZ in view/scan.c */
#define SPEC_HYST_X10               30          /* 3.0 dB hysteresis before moving cleanest highlight */
#define SPEC_CLUSTER_MHZ            12          /* max gap between adjacent bars of one 10 MHz cluster */
#define SPEC_CLUSTER_MIN_OVER_NOISE 12          /* dB above noise floor to mark an active RF cluster */
#define SPEC_CLUSTER_DROP           6           /* dB below peak still belonging to the same cluster */

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t seq;               /* monotonic publish counter */
    uint32_t sweeps;            /* completed full sweeps */
    uint64_t req_id;            /* request token binding snapshot to active Search session */
    int64_t  ts_ms;             /* CLOCK_MONOTONIC ms of last update */
    int32_t  common;            /* 1 = common bands (A B E F R), 0 = all tunable */
    int32_t  count;             /* number of frequency-sorted slots in [0..SPEC_MAX] */
    int32_t  cursor;            /* slot index currently being measured, or -1 */
    uint16_t freq[SPEC_MAX];    /* strictly ascending frequency in MHz */
    uint8_t  band[SPEC_MAX];    /* band index 0..10 in ANALOG_BAND_LETTER */
    uint8_t  ch[SPEC_MAX];      /* 0-based channel index 0..7 */
    int16_t  dbm[SPEC_MAX];     /* latest est_dbm, or SPEC_DBM_NONE */
    int16_t  avg_x10[SPEC_MAX]; /* multi-sweep EMA in 0.1 dB units, or SPEC_DBM_NONE * 10 */
    int16_t  peak[SPEC_MAX];    /* peak-hold est_dbm, or SPEC_DBM_NONE */
    uint8_t  valid[SPEC_MAX];   /* 1 once measured at least once */
    uint8_t  hit[SPEC_MAX];     /* 1: verified analog video hit from sweep check */
} analog_spec_t;

/* Populate a strictly frequency-sorted table of unique tunable channels
 * (ANALOG_SCAN_MIN..ANALOG_SCAN_MAX, skipping untunable L1-L4 / D1-D3 / U1-U7 / H8 / X).
 * On shared frequencies (e.g. R7 == F8 == 5880 MHz), Raceband / common bands win. */
static inline void spec_build_table(analog_spec_t *s, int common)
{
    static const int ORDER[ANALOG_BANDS] = { 4, 3, 2, 1, 0, 5, 6, 7, 8, 9, 10 };
    memset(s, 0, sizeof *s);
    s->magic = SPEC_MAGIC;
    s->version = SPEC_VERSION;
    s->common = common ? 1 : 0;
    s->cursor = -1;

    int n = 0;
    for (int oi = 0; oi < ANALOG_BANDS; oi++) {
        const int b = ORDER[oi];
        if (common && b >= ANALOG_COMMON) continue;
        for (int c = 0; c < 8; c++) {
            const uint16_t f = ANALOG_MHZ[b][c];
            if (f < ANALOG_SCAN_MIN || f > ANALOG_SCAN_MAX) continue;
            int dup = 0;
            for (int i = 0; i < n; i++) {
                if (s->freq[i] == f) { dup = 1; break; }
            }
            if (dup || n >= SPEC_MAX) continue;
            int at = n;
            while (at > 0 && s->freq[at - 1] > f) {
                s->freq[at] = s->freq[at - 1];
                s->band[at] = s->band[at - 1];
                s->ch[at] = s->ch[at - 1];
                at--;
            }
            s->freq[at] = f;
            s->band[at] = (uint8_t)b;
            s->ch[at] = (uint8_t)c;
            n++;
        }
    }
    s->count = n;
    for (int i = 0; i < SPEC_MAX; i++) {
        s->dbm[i] = SPEC_DBM_NONE;
        s->avg_x10[i] = SPEC_DBM_NONE * 10;
        s->peak[i] = SPEC_DBM_NONE;
    }
}

/* Record a newly measured reading in slot i, updating peak-hold and a ~3-sweep
 * exponential moving average (alpha = 1/3 in 0.1 dB units). */
static inline void spec_update_slot(analog_spec_t *s, int i, int dbm)
{
    if (i < 0 || i >= s->count || i >= SPEC_MAX) return;
    const int x10 = dbm * 10;
    if (!s->valid[i] || s->avg_x10[i] <= SPEC_DBM_NONE * 10) {
        s->avg_x10[i] = (int16_t)x10;
        if (s->peak[i] <= SPEC_DBM_NONE || dbm > s->peak[i]) s->peak[i] = (int16_t)dbm;
    } else {
        const int sum = (int)s->avg_x10[i] * 2 + x10;
        s->avg_x10[i] = (int16_t)((sum >= 0 ? sum + 1 : sum - 1) / 3);
        if (dbm > s->peak[i]) s->peak[i] = (int16_t)dbm;
    }
    s->dbm[i] = (int16_t)dbm;
    s->valid[i] = 1;
}

/* Mark slot i unmeasured after a failed RF read so cleanest selection stops
 * recommending a stale value, while preserving peak-hold history. */
static inline void spec_invalidate_slot(analog_spec_t *s, int i)
{
    if (i < 0 || i >= s->count || i >= SPEC_MAX) return;
    s->valid[i] = 0;
    s->dbm[i] = SPEC_DBM_NONE;
    s->avg_x10[i] = SPEC_DBM_NONE * 10;
}

static inline int spec_slot_avg_x10(const analog_spec_t *s, int i)
{
    if (s->avg_x10[i] > SPEC_DBM_NONE * 10) return s->avg_x10[i];
    return (int)s->dbm[i] * 10;
}

static inline int spec_slot_avg_dbm(const analog_spec_t *s, int i)
{
    const int x10 = spec_slot_avg_x10(s, i);
    return (x10 >= 0 ? x10 + 5 : x10 - 5) / 10;
}

/* Strongest smoothed reading within ±SPEC_NEIGHBOR_MHZ of slot i (in 0.1 dB). */
static inline int spec_neighbor_score_x10(const analog_spec_t *s, int i)
{
    const int n = s->count < SPEC_MAX ? s->count : SPEC_MAX;
    const int fi = (int)s->freq[i];
    int worst = spec_slot_avg_x10(s, i);
    for (int j = 0; j < n; j++) {
        if (!s->valid[j]) continue;
        const int df = (int)s->freq[j] - fi;
        if (df >= -SPEC_NEIGHBOR_MHZ && df <= SPEC_NEIGHBOR_MHZ) {
            const int v = spec_slot_avg_x10(s, j);
            if (v > worst) worst = v;
        }
    }
    return worst;
}

/* Index [0..count-1] of the cleanest measured channel, or -1.
 * Each channel is scored by the strongest smoothed reading within ±20 MHz so
 * channels sitting beside a strong VTX are avoided. When prev_best is valid,
 * the highlight only moves if another channel improves the score by >= 3.0 dB. */
static inline int spec_cleanest(const analog_spec_t *s, int prev_best)
{
    const int n = s->count < SPEC_MAX ? s->count : SPEC_MAX;
    int best = -1, best_score = 0, best_own = 0;
    for (int i = 0; i < n; i++) {
        if (!s->valid[i]) continue;
        const int sc = spec_neighbor_score_x10(s, i);
        const int own = spec_slot_avg_x10(s, i);
        if (best < 0 || sc < best_score ||
            (sc == best_score && (own < best_own || (own == best_own && s->peak[i] < s->peak[best])))) {
            best = i;
            best_score = sc;
            best_own = own;
        }
    }
    if (best < 0) return -1;
    if (prev_best >= 0 && prev_best < n && s->valid[prev_best] && prev_best != best) {
        const int prev_score = spec_neighbor_score_x10(s, prev_best);
        if (best_score > prev_score - SPEC_HYST_X10) return prev_best;
    }
    return best;
}

/* Representative channel index of the strongest active RF cluster, or -1 when
 * the band is quiet. Prefers a verified video hit within ±20 MHz of the peak;
 * otherwise picks the channel nearest the midpoint of the high-bar cluster. */
static inline int spec_strongest_cluster(const analog_spec_t *s)
{
    const int n = s->count < SPEC_MAX ? s->count : SPEC_MAX;
    int vals[SPEC_MAX], nv = 0, p = -1, peak_x10 = 0;
    for (int i = 0; i < n; i++) {
        if (!s->valid[i]) continue;
        const int v = spec_slot_avg_x10(s, i);
        int at = nv;
        while (at > 0 && vals[at - 1] > v) { vals[at] = vals[at - 1]; at--; }
        vals[at] = v;
        nv++;
        if (p < 0 || v > peak_x10 || (v == peak_x10 && s->dbm[i] > s->dbm[p])) {
            p = i;
            peak_x10 = v;
        }
    }
    if (p < 0 || nv == 0) return -1;
    const int noise_x10 = vals[nv / 4];
    if (peak_x10 < noise_x10 + SPEC_CLUSTER_MIN_OVER_NOISE * 10) return -1;

    /* Prefer a verified video hit in the strongest cluster if one is present
     * (even if that slot's own RF read missed on this sweep). */
    int best_hit = -1;
    for (int i = 0; i < n; i++) {
        if (!s->hit[i]) continue;
        if (abs((int)s->freq[i] - (int)s->freq[p]) <= SPEC_NEIGHBOR_MHZ) {
            if (best_hit < 0 ||
                (s->valid[i] && (!s->valid[best_hit] || spec_slot_avg_x10(s, i) > spec_slot_avg_x10(s, best_hit))))
                best_hit = i;
        }
    }
    if (best_hit >= 0) return best_hit;

    const int thresh = peak_x10 - SPEC_CLUSTER_DROP * 10;
    int lo = p, hi = p;
    for (int i = p - 1; i >= 0; i--) {
        if (!s->valid[i]) continue;
        if ((int)s->freq[lo] - (int)s->freq[i] > SPEC_CLUSTER_MHZ) break;
        if (spec_slot_avg_x10(s, i) < thresh) break;
        lo = i;
    }
    for (int i = p + 1; i < n; i++) {
        if (!s->valid[i]) continue;
        if ((int)s->freq[i] - (int)s->freq[hi] > SPEC_CLUSTER_MHZ) break;
        if (spec_slot_avg_x10(s, i) < thresh) break;
        hi = i;
    }
    const int mid2 = (int)s->freq[lo] + (int)s->freq[hi];
    int center = p, best_d = 100000;
    for (int i = lo; i <= hi; i++) {
        if (!s->valid[i]) continue;
        const int d = abs(2 * (int)s->freq[i] - mid2);
        if (d < best_d || (d == best_d && spec_slot_avg_x10(s, i) > spec_slot_avg_x10(s, center))) {
            best_d = d;
            center = i;
        }
    }
    return center;
}

/* Find slot matching (band, ch), falling back to exact or nearest frequency. */
static inline int spec_find_slot(const analog_spec_t *s, int band, int ch, int freq)
{
    for (int i = 0; i < s->count && i < SPEC_MAX; i++)
        if (s->band[i] == band && s->ch[i] == ch) return i;
    int best = -1, best_d = 10000;
    for (int i = 0; i < s->count && i < SPEC_MAX; i++) {
        int d = abs((int)s->freq[i] - freq);
        if (d < best_d) { best_d = d; best = i; }
    }
    return best >= 0 ? best : 0;
}

/* ---- RAM-only abstract AF_UNIX SOCK_DGRAM IPC ---------------------------- */

/* Derive authoritative socket scope from a file inside analog_dir (e.g. analog.status)
 * so both `channels` and `analog_view` agree regardless of TG_RUN_ROOT / env stripping. */
static inline void analog_spec_scope_from_file(const char *file_path, char *out, size_t n)
{
    if (!out || n == 0) return;
    out[0] = '\0';
    if (!file_path || !*file_path) return;
    const char *slash = strrchr(file_path, '/');
    if (!slash) return;
    size_t len = (size_t)(slash - file_path);
    if (len == 0) len = 1; /* root "/" */
    if (len >= n) len = n - 1;
    memcpy(out, file_path, len);
    out[len] = '\0';
}

static inline socklen_t analog_spec_addr(struct sockaddr_un *a, const char *scope, uint64_t req_id)
{
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    if (!scope || !*scope) scope = TG_PATH_ANALOG_DIR;
    size_t slen = strlen(scope);
    while (slen > 1 && scope[slen - 1] == '/') slen--;
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < slen; i++) {
        h ^= (unsigned char)scope[i];
        h *= 1099511628211ull;
    }
    a->sun_path[0] = '\0';
    int n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1,
                     "tg.analog.spec.%016llx.%016llx",
                     (unsigned long long)h, (unsigned long long)req_id);
    if (n < 0) n = 0;
    if ((size_t)n >= sizeof a->sun_path - 1) n = (int)(sizeof a->sun_path - 2);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)n);
}

typedef struct {
    int fd;
    uint64_t req_id;
} analog_spec_rx_t;

static inline int analog_spec_rx_open(analog_spec_rx_t *r, const char *scope, uint64_t req_id)
{
    if (!r) return -1;
    r->fd = -1;
    r->req_id = req_id;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int rcvbuf = 131072;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    struct sockaddr_un a;
    socklen_t alen = analog_spec_addr(&a, scope, req_id);
    if (bind(fd, (const struct sockaddr *)&a, alen) < 0) {
        close(fd);
        return -1;
    }
    r->fd = fd;
    return 0;
}

static inline void analog_spec_rx_close(analog_spec_rx_t *r)
{
    if (r && r->fd >= 0) {
        close(r->fd);
        r->fd = -1;
    }
}

/* Drain all queued datagrams and return the latest valid snapshot, or 0 if none. */
static inline int analog_spec_rx_read(analog_spec_rx_t *r, analog_spec_t *out)
{
    if (!r || r->fd < 0 || !out) return 0;
    int got = 0;
    for (int i = 0; i < 256; i++) {
        analog_spec_t snap;
        ssize_t n = recv(r->fd, &snap, sizeof snap, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n != (ssize_t)sizeof snap) continue;
        if (snap.magic != SPEC_MAGIC || snap.version != SPEC_VERSION) continue;
        if (snap.count < 0 || snap.count > SPEC_MAX) continue;
        if (snap.common != 0 && snap.common != 1) continue;
        if (snap.cursor < -1 || snap.cursor >= snap.count) continue;
        int bad = 0;
        for (int j = 0; j < snap.count; j++) {
            const uint8_t b = snap.band[j], ch = snap.ch[j];
            if (b >= ANALOG_BANDS || ch >= 8 ||
                snap.freq[j] != ANALOG_MHZ[b][ch] ||
                snap.freq[j] < ANALOG_SCAN_MIN || snap.freq[j] > ANALOG_SCAN_MAX ||
                (j > 0 && snap.freq[j] <= snap.freq[j - 1])) {
                bad = 1;
                break;
            }
        }
        if (bad) continue;
        *out = snap;
        got = 1;
    }
    return got;
}

typedef struct {
    int fd;
    uint32_t seq;
    uint64_t req_id;
} analog_spec_tx_t;

static inline int analog_spec_tx_open(analog_spec_tx_t *w, const char *scope, uint64_t req_id)
{
    if (!w) return -1;
    memset(w, 0, sizeof *w);
    w->fd = -1;
    w->req_id = req_id;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a;
    socklen_t alen = analog_spec_addr(&a, scope, req_id);
    if (connect(fd, (const struct sockaddr *)&a, alen) < 0) {
        close(fd);
        return -1;
    }
    w->fd = fd;
    return 0;
}

/* Send one snapshot datagram. Returns 1 on send, 0 on transient queue-full/EINTR,
 * -1 if the receiver closed its socket. */
static inline int analog_spec_tx_send(analog_spec_tx_t *w, analog_spec_t *in)
{
    if (!w || w->fd < 0 || !in) return -1;
    in->magic = SPEC_MAGIC;
    in->version = SPEC_VERSION;
    if (++w->seq == 0) w->seq = 1;
    in->seq = w->seq;
    ssize_t n = send(w->fd, in, sizeof *in, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n == (ssize_t)sizeof *in) return 1;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS || errno == EINTR))
        return 0;
    return -1;
}

static inline void analog_spec_tx_close(analog_spec_tx_t *w)
{
    if (w && w->fd >= 0) {
        close(w->fd);
        w->fd = -1;
    }
}

#endif /* ANALOG_SPECTRUM_H */
