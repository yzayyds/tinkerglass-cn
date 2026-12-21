/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test for the lossless recorder: what goes in comes out, in every mode, with a card that stands still, one that
 * fails, and files that were cut off. cc -O2 -D_GNU_SOURCE -Iview -o t test/cells_test.c view/ofdm_blocks.c view/ofdm_tables.c view/ofdm_conceal.c
 * view/ofdm_tables.c -lm && ./t EMPTY_FOLDER */
#include <errno.h>
#include <unistd.h>
static int g_stall_us, g_fail_after = -1;
static ssize_t card_write(int fd, const void *p, size_t n) {
    if (g_stall_us) { usleep((useconds_t)g_stall_us); g_stall_us = 0; }
    if (g_fail_after >= 0 && g_fail_after-- == 0) { errno = EIO; return -1; }
    return write(fd, p, n > 100000 ? 100000 : n);           /* short writes */
}
#define write card_write
#include "../view/cells_rec.c"
#undef write
#define main cells_main
#include "../tools/cells.c"
#undef main

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint32_t rnd(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 16; }
static size_t picture(const ofdm_mode_t *m, uint32_t k, uint8_t *c) {
    uint32_t s = k * 7919u + 1u;
    size_t n = ofdm_mode_stream(m);
    for (size_t i = 0; i < n; i++) c[i] = (uint8_t)(rnd(&s) & 15u);
    if (k % 3 == 1) for (int i = 0; i < 40; i++) c[(rnd(&s) << 8 ^ rnd(&s)) % n] |= OFDM_DOUBT_SIGN;
    if (k % 5 == 2) n -= 1001;                                /* the end never came */
    return n;
}
static ofdm_osd_t *screen(uint32_t k) {
    static ofdm_osd_t o;
    o.cols = k % 4 ? 50 : 0; o.rows = 18;
    for (int r = 0; r < 18; r++) for (int c = 0; c < 50; c++) o.cell[r][c] = (uint16_t)(k + (uint32_t)(r * 50 + c));
    return &o;
}
static uint8_t in[OFDM_MAX_STREAM + 64], back[OFDM_MAX_STREAM + 64];

static void begin(const char *dir) {
    cells_rec_stats_t s;
    CHECK(cells_rec_begin(dir, 1) == 0);
    for (int i = 0; i < 1000; i++) { cells_rec_stats(&s); if (s.on) break; usleep(1000); }
    CHECK(s.on);
}
/* reads a file; the pictures in it are as given and in order. Returns how many */
static unsigned look(const char *dir, const char *name, const ofdm_mode_t *m, uint32_t first) {
    char p[300], *one = p;
    snprintf(p, sizeof p, "%s/%s", dir, name);
    I.files = &one; I.n_files = 1; I.at = 0; I.skipped = 0;
    unsigned n = 0;
    uint32_t last = 0;
    for (const cells_rec_t *h; (h = next()); n++) {
        CHECK(mode_of(h) == m);
        CHECK(!n || h->seq > last);
        last = h->seq;
        const uint32_t k = h->seq - first;
        const size_t len = picture(m, k, in);
        CHECK(h->n_cells == len);
        cells_back(h, m, back, 1);
        CHECK(memcmp(in, back, len) == 0);
        const ofdm_osd_t *o = screen(k);
        CHECK(h->osd_cols == (o->cols ? 50 : 0));
        if (h->osd_cols) for (int r = 0; r < 18; r++) CHECK(!memcmp((const uint8_t *)h + h->osd_at + r * 100, o->cell[r], 100));
    }
    return n;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *dir = argv[1];
    char name[64], path[300];
    if (!(I.rec = malloc(REC_MAX))) return 1;
    cells_rec_stats_t s;
    int file = 0;
    for (int i = 0; i < OFDM_NUM_MODES; i++) {                /* past the buffer's end several times */
        const ofdm_mode_t *m = OFDM_MODES[i];
        const uint32_t first = C.seq;
        begin(dir);
        for (uint32_t k = 0; k < 150; k++) { const size_t n = picture(m, k, in); cells_rec_picture(in, n, m, screen(k)); usleep(6000); }
        cells_rec_stop();
        cells_rec_stats(&s);
        CHECK(s.pictures == 150 && s.lost == 0);
        snprintf(name, sizeof name, "OFDM_%04d.cells", ++file);
        CHECK(look(dir, name, m, first) == 150 && I.skipped == 0);
    }
    const ofdm_mode_t *m = OFDM_MODES[0];
    uint32_t first = C.seq;
    begin(dir);                                               /* the card stands still for 2.5 s: lost pictures, nothing else */
    g_stall_us = 2500000;
    uint64_t worst = 0;
    for (uint32_t k = 0; k < 150; k++) {
        const size_t n = picture(m, k, in);
        const uint64_t t = clock_us(CLOCK_MONOTONIC);
        cells_rec_picture(in, n, m, screen(k));
        const uint64_t d = clock_us(CLOCK_MONOTONIC) - t;
        if (d > worst) worst = d;
        usleep(16667);
    }
    cells_rec_stop();
    cells_rec_stats(&s);
    snprintf(name, sizeof name, "OFDM_%04d.cells", ++file);
    CHECK(s.lost > 0 && s.lost < 140 && s.pictures + s.lost == 150);
    CHECK(look(dir, name, m, first) == s.pictures);
    printf("card still for 2.5 s: %u of 150 lost, the decoder never waited over %.1f ms\n", s.lost, worst * 1e-3);

    first = C.seq;                                            /* it fails: the wish goes, what was written stays */
    snprintf(path, sizeof path, "%s/" CELLS_WISH, dir);
    snprintf(C.wish, sizeof C.wish, "%s", path);
    close(open(path, O_CREAT | O_WRONLY, 0644));
    begin(dir);
    g_fail_after = 10;
    for (uint32_t k = 0; k < 60; k++) { const size_t n = picture(m, k, in); cells_rec_picture(in, n, m, screen(k)); usleep(16667); }
    cells_rec_stats(&s);
    CHECK(!s.on && access(path, F_OK) != 0);
    g_fail_after = -1;
    cells_rec_stop();
    snprintf(name, sizeof name, "OFDM_%04d.cells", ++file);
    const unsigned kept = look(dir, name, m, first);
    CHECK(kept > 0 && kept < 60);

    snprintf(path, sizeof path, "%s/OFDM_0001.cells", dir);    /* cut off in a picture, and a hole in another */
    const int fd = open(path, O_RDWR);
    static const uint8_t zero[8192];
    off_t to = 0, hole = 0;
    cells_rec_t h;
    for (int k = 0; k < 100 && pread(fd, &h, sizeof h, to) == sizeof h; k++, to += h.size) if (k == 10) hole = to;
    CHECK(ftruncate(fd, to + 50000) == 0 && pwrite(fd, zero, sizeof zero, hole) == sizeof zero);
    close(fd);
    const unsigned left = look(dir, "OFDM_0001.cells", OFDM_MODES[0], 0);
    CHECK(left == 99);

    grid_t g = { .T = 16667.0 };                              /* jitter of 4 ms either way, 100 ppm, 7 pictures missing */
    uint32_t r = 5;
    long long at = 0;
    for (int k = 0; k < 20000; k++) {
        if (k >= 5000 && k <= 5006) continue;
        at = place(&g, 1e9 + k * 16667.0 * 1.0001 + (double)(rnd(&r) % 8000u) - 4000.0);
        CHECK(at == k);
    }
    printf(fails ? "%d FAILED\n" : "ok\n", fails);
    return fails != 0;
}
