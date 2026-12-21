/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host test for movtime.c, after the Analog mod's: a MOV laid out as DJI's recorder writes one (ftyp, mdat, then moov
 * with one video track), its times rewritten in place; writes that fail; and, named as an argument, a copy of a real one.
 */
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fail_at = -1, g_fail_n;      /* the write that fails first, and how many do */
static ssize_t test_pwrite(int fd, const void *b, size_t n, off_t at)
{
    if (g_fail_at >= 0 && g_fail_at-- == 0 && g_fail_n-- > 0) {
        if (g_fail_n > 0) g_fail_at = 0;
        return n > 4 ? pwrite(fd, b, n / 2, at) : -1;                   /* a long one is cut short */
    }
    return pwrite(fd, b, n, at);
}
#define MOVTIME_PWRITE test_pwrite
#include "../movtime.c"

static int fails;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); fails++; } } while (0)

typedef struct { uint8_t b[1 << 16]; size_t n; } buf_t;
static void u32(buf_t *o, uint32_t v) { put32(o->b + o->n, v); o->n += 4; }
static void raw(buf_t *o, const void *p, size_t n) { memcpy(o->b + o->n, p, n); o->n += n; }
static size_t open_box(buf_t *o, const char *type) { size_t at = o->n; u32(o, 0); raw(o, type, 4); return at; }
static void close_box(buf_t *o, size_t at) { put32(o->b + at, (uint32_t)(o->n - at)); }
static void zeros(buf_t *o, size_t n) { memset(o->b + o->n, 0, n); o->n += n; }

typedef struct { int tracks, mdhd_version; const char *handler; uint32_t scale; } shape_t;

static void trak(buf_t *o, const shape_t *s, const uint32_t *counts, const uint32_t *deltas, int entries, uint32_t total)
{
    size_t t = open_box(o, "trak");
    size_t k = open_box(o, "tkhd"); u32(o, 0); u32(o, 0); u32(o, 0); u32(o, 1); u32(o, 0); u32(o, total); zeros(o, 60); close_box(o, k);
    size_t e = open_box(o, "edts"), l = open_box(o, "elst"); u32(o, 0); u32(o, 1); u32(o, total); u32(o, 0); u32(o, 0x10000);
    close_box(o, l); close_box(o, e);
    size_t m = open_box(o, "mdia");
    size_t h = open_box(o, "mdhd");
    if (s->mdhd_version) { u32(o, 1u << 24); zeros(o, 16); u32(o, s->scale); u32(o, 0); u32(o, total); u32(o, 0); }
    else { u32(o, 0); u32(o, 0); u32(o, 0); u32(o, s->scale); u32(o, total); u32(o, 0); }
    close_box(o, h);
    size_t r = open_box(o, "hdlr"); u32(o, 0); u32(o, 0); raw(o, s->handler, 4); zeros(o, 13); close_box(o, r);
    size_t i = open_box(o, "minf"), b = open_box(o, "stbl");
    size_t d = open_box(o, "stsd"); u32(o, 0); u32(o, 0); close_box(o, d);
    size_t st = open_box(o, "stts"); u32(o, 0); u32(o, (uint32_t)entries);
    uint32_t frames = 0;
    for (int j = 0; j < entries; j++) { u32(o, counts[j]); u32(o, deltas[j]); frames += counts[j]; }
    close_box(o, st);
    size_t z = open_box(o, "stsz"); u32(o, 0); u32(o, 1000); u32(o, frames); close_box(o, z);
    close_box(o, b); close_box(o, i); close_box(o, m); close_box(o, t);
}

static int make(const char *path, const shape_t *s, const uint32_t *counts, const uint32_t *deltas, int entries)
{
    static buf_t o;
    uint64_t ticks = 0;
    for (int j = 0; j < entries; j++) ticks += (uint64_t)counts[j] * deltas[j];
    o.n = 0;
    size_t f = open_box(&o, "ftyp"); raw(&o, "qt  ", 4); u32(&o, 0); close_box(&o, f);
    size_t d = open_box(&o, "mdat"); zeros(&o, 4000); close_box(&o, d);
    size_t m = open_box(&o, "moov");
    size_t v = open_box(&o, "mvhd"); u32(&o, 0); u32(&o, 0); u32(&o, 0); u32(&o, s->scale); u32(&o, (uint32_t)ticks); zeros(&o, 80); close_box(&o, v);
    for (int t = 0; t < s->tracks; t++) trak(&o, s, counts, deltas, entries, (uint32_t)ticks);
    size_t u = open_box(&o, "udta"); zeros(&o, 64); close_box(&o, u);
    close_box(&o, m);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, o.b, o.n) != (ssize_t)o.n) return -1;
    return fd;
}

/* a duration, or the delta of stts entry `field` */
static uint32_t at32(int fd, const char *type, int field)
{
    mov_t m;
    uint8_t b[4];
    if (parse(fd, &m)) return 0;
    uint64_t base = !strcmp(type, "mvhd") ? m.mvhd + 16 : !strcmp(type, "tkhd") ? m.tkhd + 20 : !strcmp(type, "elst") ? m.elst + 8 : m.mdhd + 16;
    if (!strcmp(type, "stts")) base = m.stts + 8 + 8 * (uint64_t)field + 4;
    return rd(fd, base, b, 4) ? 0 : be32(b);
}

int main(int argc, char **argv)
{
    char path[] = "/tmp/movtime-XXXXXX";
    int tmp = mkstemp(path);
    close(tmp);
    const shape_t dji = { 1, 0, "vide", 50000 };

    /* ---- DJI's pattern: 20 and 40 ms on a grid of 50000, two refreshes of 59.94 Hz a frame really ---- */
    enum { E = 600 };
    uint32_t counts[E], deltas[E], frames = 0;
    for (int j = 0; j < E; j++) { counts[j] = 1 + (uint32_t)(j * 7 % 5); deltas[j] = j % 3 ? 2000 : 1000; frames += counts[j]; }
    int fd = make(path, &dji, counts, deltas, E);
    CHECK(fd >= 0, "the file is written");
    struct stat st0, st1;
    fstat(fd, &st0);
    movtime_t m, after;
    CHECK(movtime_read(fd, &m) == 0 && m.frames == frames, "read: the frames");
    const double period = 2 * 1001 / 60000.0;
    CHECK(movtime_retime(fd, period, 0, &after) == 0, "retime");
    CHECK(after.frames == frames && fabs(after.seconds - frames * period) < 1 / 50000.0, "the file lasts frames x period");
    fstat(fd, &st1);
    CHECK(st0.st_size == st1.st_size, "no byte more or less");
    const uint32_t total = (uint32_t)llround(frames * period * 50000);
    CHECK(at32(fd, "mdhd", 0) == total && at32(fd, "mvhd", 0) == total && at32(fd, "tkhd", 0) == total && at32(fd, "elst", 0) == total,
          "the durations in mdhd, mvhd, tkhd and elst");
    /* every frame where it belongs, within an entry's rounding */
    {
        uint64_t t = 0, k = 0;
        double worst = 0;
        for (int j = 0; j < E; j++) {
            const uint32_t d = at32(fd, "stts", j);
            CHECK(d == 1668 || d == 1669 || d == 1667, "a delta near 33.37 ms");
            t += (uint64_t)counts[j] * d; k += counts[j];
            worst = fmax(worst, fabs((double)t / 50000 - k * period));
        }
        CHECK(worst < 0.001, "no frame more than a ms off");
    }
    CHECK(movtime_retime(fd, period, 0, &after) == 0 && at32(fd, "mdhd", 0) == total, "twice: the same");
    close(fd);

    /* ---- long entries: exact where the grid fits, refused where an entry cannot land within half a frame ---- */
    {
        static uint8_t before[1 << 16], now[1 << 16];
        const shape_t g60 = { 1, 0, "vide", 60000 };
        uint32_t c2[3] = { 9000, 1, 40 }, d2[3] = { 2002, 3003, 1001 };
        fd = make(path, &g60, c2, d2, 3);
        CHECK(movtime_retime(fd, 2 * 1001 / 60000.0, 0, &after) == 0 && after.frames == 9041 && at32(fd, "stts", 0) == 2002 &&
              at32(fd, "stts", 1) == 2002 && at32(fd, "stts", 2) == 2002 && at32(fd, "mdhd", 0) == 9041u * 2002,
              "the grid of 59.94: every delta two fields");
        close(fd);
        /* 20.5004 ms is 1025.02 ticks: an entry of 30000 ends 12 ms off, the next ones make up for it */
        uint32_t c3[3] = { 30000, 50, 1 }, d3[3] = { 1000, 1000, 2000 };
        fd = make(path, &dji, c3, d3, 3);
        CHECK(movtime_retime(fd, 0.0205004, 0, &after) == 0 && at32(fd, "stts", 0) == 1025 && at32(fd, "stts", 1) == 1037 &&
              fabs(after.seconds - 30051 * 0.0205004) < 0.001, "a long entry's rounding is made up for");
        close(fd);
        uint32_t c4[2] = { 60000, 1 }, d4[2] = { 1000, 1000 };
        fd = make(path, &dji, c4, d4, 2);
        const ssize_t n = pread(fd, before, sizeof before, 0);
        CHECK(movtime_retime(fd, 0.020508, 0, NULL) == -1, "an entry that would end half a second off: refused");
        CHECK(pread(fd, now, sizeof now, 0) == n && !memcmp(before, now, (size_t)n), "refused: nothing written");
        close(fd);
    }

    /* ---- holes: gaps of three slots and more last what they last beyond one slot, two slots are jitter ---- */
    {
        uint32_t c[5] = { 10, 1, 10, 1, 5 }, d[5] = { 1000, 2000, 1000, 8000, 1000 };
        fd = make(path, &dji, c, d, 5);
        CHECK(movtime_read(fd, &m) == 0 && fabs(m.holes - 0.14) < 1e-9, "the holes");
        CHECK(movtime_retime(fd, 0.0205, 1, &after) == 0 && fabs(after.seconds - (27 * 0.0205 + 0.14)) < 1e-4, "kept on top of the period");
        CHECK(at32(fd, "stts", 1) == 1025 && at32(fd, "stts", 3) == 8025, "only the long gap is one");
        CHECK(movtime_retime(fd, 0.0205, 0, &after) == 0 && fabs(after.seconds - 27 * 0.0205) < 1e-4 && at32(fd, "stts", 3) == 1025, "or not");
        close(fd);
    }

    /* ---- a write that fails: what is written already is taken back ---- */
    for (int at = 0; at < 5; at++) {
        static uint8_t before[1 << 16], now[1 << 16];
        fd = make(path, &dji, counts, deltas, E);
        const ssize_t n = pread(fd, before, sizeof before, 0);
        g_fail_at = at; g_fail_n = 1;
        CHECK(movtime_retime(fd, period, 0, NULL) == -2, "one failed write is told");
        CHECK(pread(fd, now, sizeof now, 0) == n && !memcmp(before, now, (size_t)n), "and the file is as it was");
        g_fail_at = at; g_fail_n = 99;                                   /* the card is gone for good */
        CHECK(movtime_retime(fd, period, 0, NULL) == -3, "a file that cannot be put back is told");
        g_fail_at = -1;
        fstat(fd, &st1);
        CHECK(st1.st_size == n && movtime_read(fd, &m) == 0 && m.frames == frames, "it still has its size and its frames");
        CHECK(pread(fd, now, 4008, 0) == 4008 && !memcmp(before, now, 4008), "and its pictures");
        close(fd);
    }
    fd = open(path, O_RDONLY);
    CHECK(movtime_retime(fd, period, 0, NULL) == -3 && movtime_read(fd, &m) == 0, "read only: nothing can be written");
    close(fd);

    /* ---- what is not DJI's layout is left alone ---- */
    const shape_t two = { 2, 0, "vide", 50000 }, v1 = { 1, 1, "vide", 50000 }, audio = { 1, 0, "soun", 48000 };
    const shape_t *refused[] = { &two, &v1, &audio };
    const char *why[] = { "two tracks", "mdhd version 1", "not video" };
    for (int i = 0; i < 3; i++) {
        static uint8_t before[1 << 16], now[1 << 16];
        fd = make(path, refused[i], counts, deltas, E);
        const ssize_t n = pread(fd, before, sizeof before, 0);
        CHECK(movtime_retime(fd, period, 0, NULL) == -1, why[i]);
        CHECK(pread(fd, now, sizeof now, 0) == n && !memcmp(before, now, (size_t)n), why[i]);
        close(fd);
    }
    fd = open(path, O_RDWR | O_TRUNC);
    CHECK(write(fd, "\0\0\0\x10mdat0123456789", 16) == 16 && movtime_read(fd, &m) == -1, "no moov (still being written)");
    CHECK(movtime_retime(fd, period, 0, NULL) == -1, "no moov: refused");
    close(fd);
    fd = make(path, &dji, counts, deltas, E);
    CHECK(movtime_retime(fd, 0, 0, NULL) == -1 && movtime_retime(fd, 1e9, 0, NULL) == -1, "a period of nothing, or too long for 32 bits");
    close(fd);
    unlink(path);

    /* ---- a copy of a real recording: period in ms, holes kept; prints what it was and is ---- */
    if (argc > 2) {
        fd = open(argv[1], O_RDWR);
        movtime_t was;
        fstat(fd, &st0);
        const double p = atof(argv[2]) / 1e3;
        CHECK(movtime_read(fd, &was) == 0 && movtime_retime(fd, p, 1, &after) == 0, argv[1]);
        fstat(fd, &st1);
        CHECK(st0.st_size == st1.st_size && after.frames == was.frames, "the same size and frames");
        CHECK(fabs(after.seconds - (was.frames * p + was.holes)) < 0.001, "it lasts frames x period and its holes");
        printf("%s: %u frames, %.2f s with %.2f s of holes, now %.2f s\n", argv[1], was.frames, was.seconds, was.holes, after.seconds);
        close(fd);
    }
    if (!fails) printf("movtime: all passed\n");
    return fails != 0;
}
