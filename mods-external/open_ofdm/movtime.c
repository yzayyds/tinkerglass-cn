/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * movtime — the frame times of a finished MOV, rewritten in place.
 *
 * From the Analog mod (mods/analog/movtime.c, MacieGx and others). Only the times are written: the deltas in `stts`,
 * sample counts kept, and the durations in mdhd, tkhd, elst and mvhd. No box changes its size and nothing moves, the
 * pictures are never touched. New here: the long gaps of a file can be kept, and a write that fails is taken back.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "movtime.h"

#define STTS_MAX (1u << 22)             /* entries: more than a day at 30 fps */

typedef struct { uint64_t at, end; } box_t;   /* at: the payload, after the header */

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static int rd(int fd, uint64_t at, void *b, size_t n) { return pread(fd, b, n, (off_t)at) == (ssize_t)n ? 0 : -1; }
#ifndef MOVTIME_PWRITE
#define MOVTIME_PWRITE pwrite           /* the test's fails */
#endif
static int wr(int fd, uint64_t at, const void *b, size_t n) { return MOVTIME_PWRITE(fd, b, n, (off_t)at) == (ssize_t)n ? 0 : -1; }

/* The boxes `type` among [at, end): the first in `out`, how many there are returned; -1 for a broken level */
static int find(int fd, uint64_t at, uint64_t end, const char *type, box_t *out)
{
    int n = 0;
    while (at + 8 <= end) {
        uint8_t h[16];
        if (rd(fd, at, h, 8)) return -1;
        uint64_t size = be32(h), hdr = 8;
        if (size == 1) {
            if (rd(fd, at + 8, h + 8, 8)) return -1;
            size = (uint64_t)be32(h + 8) << 32 | be32(h + 12); hdr = 16;
        } else if (size == 0) size = end - at;
        if (size < hdr || size > end - at) return -1;
        if (!memcmp(h + 4, type, 4) && n++ == 0) *out = (box_t){ at + hdr, at + size };
        at += size;
    }
    return n;
}

static int one(int fd, box_t in, const char *type, box_t *out) { return find(fd, in.at, in.end, type, out) == 1 ? 0 : -1; }

typedef struct {
    uint64_t mvhd, tkhd, elst, mdhd, stts;      /* payloads */
    uint32_t movie_scale, scale, entries, frames, created;
    double seconds, holes;
} mov_t;

/* Ticks a frame of `d` lasts beyond its slot if it is a hole, else 0 */
static double g_slot = MOVTIME_SLOT;
void movtime_slot(double s) { g_slot = s; }
static double hole(uint32_t d, uint32_t scale) { return d > MOVTIME_HOLE * g_slot * scale ? d - g_slot * scale : 0; }

/* Version 0 everywhere (32-bit durations), one video track, one edit: what DJI writes */
static int parse(int fd, mov_t *m)
{
    off_t size = lseek(fd, 0, SEEK_END);
    box_t file = { 0, size > 0 ? (uint64_t)size : 0 }, moov, mvhd, trak, tkhd, edts, elst, mdia, mdhd, hdlr, minf, stbl, stts, stsz;
    uint8_t b[24];
    if (one(fd, file, "moov", &moov) || one(fd, moov, "mvhd", &mvhd) || one(fd, moov, "trak", &trak) ||
        one(fd, trak, "tkhd", &tkhd) || one(fd, trak, "edts", &edts) || one(fd, edts, "elst", &elst) ||
        one(fd, trak, "mdia", &mdia) || one(fd, mdia, "mdhd", &mdhd) || one(fd, mdia, "hdlr", &hdlr) ||
        one(fd, mdia, "minf", &minf) || one(fd, minf, "stbl", &stbl) || one(fd, stbl, "stts", &stts) ||
        one(fd, stbl, "stsz", &stsz)) return -1;
    if (mvhd.end - mvhd.at < 20 || rd(fd, mvhd.at, b, 20) || b[0]) return -1;
    m->created = be32(b + 4);
    m->movie_scale = be32(b + 12);
    if (tkhd.end - tkhd.at < 24 || rd(fd, tkhd.at, b, 1) || b[0]) return -1;
    if (elst.end - elst.at < 20 || rd(fd, elst.at, b, 8) || b[0] || be32(b + 4) != 1) return -1;
    if (mdhd.end - mdhd.at < 20 || rd(fd, mdhd.at, b, 20) || b[0]) return -1;
    m->scale = be32(b + 12);
    if (hdlr.end - hdlr.at < 12 || rd(fd, hdlr.at, b, 12) || memcmp(b + 8, "vide", 4)) return -1;
    if (stsz.end - stsz.at < 12 || rd(fd, stsz.at, b, 12)) return -1;
    const uint32_t samples = be32(b + 8);
    if (stts.end - stts.at < 8 || rd(fd, stts.at, b, 8) || b[0]) return -1;
    m->entries = be32(b + 4);
    if (!m->scale || !m->movie_scale || !m->entries || m->entries > STTS_MAX || stts.end - stts.at < 8 + 8ull * m->entries) return -1;
    m->mvhd = mvhd.at; m->tkhd = tkhd.at; m->elst = elst.at; m->mdhd = mdhd.at; m->stts = stts.at;
    uint8_t *e = malloc(8ull * m->entries);
    if (!e || rd(fd, stts.at + 8, e, 8ull * m->entries)) { free(e); return -1; }
    uint64_t frames = 0, ticks = 0;
    double holes = 0;
    for (uint32_t i = 0; i < m->entries; i++) {
        const uint32_t c = be32(e + 8 * i), d = be32(e + 8 * i + 4);
        frames += c; ticks += (uint64_t)c * d; holes += c * hole(d, m->scale);
    }
    free(e);
    if (frames != samples || frames > UINT32_MAX) return -1;
    m->frames = (uint32_t)frames;
    m->seconds = (double)ticks / m->scale;
    m->holes = holes / m->scale;
    return 0;
}

int movtime_read(int fd, movtime_t *out)
{
    mov_t m;
    if (parse(fd, &m)) return -1;
    *out = (movtime_t){ m.frames, m.created, m.seconds, m.holes };
    return 0;
}

#define OFF_MAX 0.25                    /* s a frame may lie off its place: only entries of thousands of frames get near it */

int movtime_retime(int fd, double period, int holes, movtime_t *out)
{
    mov_t m;
    if (parse(fd, &m) || !(period > 0) || period * m.scale < 1) return -1;
    const double per = period * m.scale, all = per * (m.frames + 1.0) + (holes ? m.holes * m.scale : 0);
    if (all > UINT32_MAX || all * m.movie_scale / m.scale > UINT32_MAX) return -1;
    const size_t n = 8ull * m.entries;
    uint8_t *was = malloc(2 * n), *is = was ? was + n : NULL;
    if (!was || rd(fd, m.stts + 8, was, n)) { free(was); return -1; }
    memcpy(is, was, n);
    /* An entry's samples share one delta: the one that ends them nearest to where they belong. What a long entry is off
     * by, the next ones make up for, none by more than a quarter of its frames' time */
    double end = 0;
    uint64_t t = 0;
    for (uint32_t i = 0; i < m.entries; i++) {
        const uint32_t c = be32(was + 8 * i);
        if (!c) continue;
        const double one = per + (holes ? hole(be32(was + 8 * i + 4), m.scale) : 0);
        end += c * one;
        const double want = fmin(fmax(((double)llround(end) - (double)t) / c, 0.75 * one), 1.25 * one);
        const uint32_t d = want < 1 ? 1 : (uint32_t)llround(want);
        put32(is + 8 * i + 4, d);
        t += (uint64_t)c * d;
        if (fabs((double)t - end) > OFF_MAX * m.scale || t > UINT32_MAX) { free(was); return -1; }
    }
    const uint32_t media = (uint32_t)t, movie = (uint32_t)llround((double)t * m.movie_scale / m.scale);
    const uint64_t at[4] = { m.mdhd + 16, m.tkhd + 20, m.elst + 8, m.mvhd + 16 };
    uint8_t old[4][4], new[4][4];
    for (int i = 0; i < 4; i++) {
        if (rd(fd, at[i], old[i], 4)) { free(was); return -1; }
        put32(new[i], i ? movie : media);
    }
    int bad = wr(fd, m.stts + 8, is, n);
    for (int i = 0; i < 4 && !bad; i++) bad = wr(fd, at[i], new[i], 4);
    if (!bad) bad = fsync(fd);
    if (bad) {
        int lost = wr(fd, m.stts + 8, was, n);
        for (int i = 0; i < 4; i++) lost |= wr(fd, at[i], old[i], 4);
        free(was);
        return lost | fsync(fd) ? -3 : -2;
    }
    free(was);
    if (out) *out = (movtime_t){ m.frames, m.created, (double)t / m.scale, holes ? m.holes : 0 };
    return 0;
}
