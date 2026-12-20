/* Host tests: the protocol, the card's text and its drawing (previews in test/out/, PPM, over a grey
 * checkerboard standing in for the video). Run test/run.sh.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <unistd.h>

#include "../src/layout.h"
#include "../src/look.h"
#include "../src/olp.h"
#include "../src/widget.h"

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c); failures++; } } while (0)
#define CHECK_STR(a, b) do { if (strcmp((a), (b))) { fprintf(stderr, "%s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); failures++; } } while (0)

/* The vectors the iOS side checks too (ios/FPVTimerTests/GoggleLink/GoggleLinkWireTests.swift). */
static const char *const STATE_RACING =
    "OLP1 state\nsid=7\nseq=42\nphase=racing\nlaps=3\ntarget=5\nlap_ms=4210\nlast_ms=12340\nbest_ms=11980\n"
    "delta_ms=-210\nhas_delta=1\ngap_ms=-210\nland=1\npack=#9\n";

static void test_parse(void) {
    olp_state st;
    CHECK(olp_parse(STATE_RACING, strlen(STATE_RACING), &st, NULL) == OLP_STATE);
    CHECK(st.sid == 7 && st.seq == 42 && st.phase == OLP_RACING);
    CHECK(st.laps == 3 && st.target == 5 && st.lap_ms == 4210);
    CHECK(st.last_ms == 12340 && st.best_ms == 11980 && st.delta_ms == -210 && st.has_delta);
    CHECK(st.land == 1 && st.newbest == 0);
    CHECK_STR(st.pack, "#9");

    CHECK(olp_parse("OLP1 hello\napp=overlap\n", 23, NULL, NULL) == OLP_HELLO);
    CHECK(olp_parse("OLP1 bye", 8, NULL, NULL) == OLP_BYE);
    CHECK(olp_parse("OLP2 state\n", 11, &st, NULL) == OLP_NONE);
    CHECK(olp_parse("hello", 5, &st, NULL) == OLP_NONE);
    const char crlf[] = "OLP1 state\r\nphase=paused\r\nlaps=-4\r\nunknown=1\r\n=x\r\npack=a-very-long-pack-label\r\n";
    CHECK(olp_parse(crlf, strlen(crlf), &st, NULL) == OLP_STATE);
    CHECK(st.phase == OLP_PAUSED && st.laps == 0);
    CHECK(strlen(st.pack) == 15);
    const char nul[] = "OLP1 state\nphase=racing\0x";
    CHECK(olp_parse(nul, sizeof nul - 1, &st, NULL) == OLP_NONE);

    char out[OLP_MAX];
    CHECK(olp_here(out, sizeof out, "0.1.0") > 0);
    CHECK_STR(out, "OLP1 here\nmod=overlap\nversion=0.1.0\nproto=1\n");
    CHECK(olp_ack(out, sizeof out, 42, 1, 3) > 0);
    CHECK_STR(out, "OLP1 ack\nseq=42\nshown=1\nlook=3\n");
    CHECK(olp_ack(out, 4, 42, 1, 3) == -1);

    olp_state a = { .sid = 1, .seq = 10 }, b = { .sid = 1, .seq = 11 }, c = { .sid = 2, .seq = 1 };
    CHECK(olp_is_newer(&a, 0, &a));
    CHECK(olp_is_newer(&a, 1, &b) && !olp_is_newer(&b, 1, &a) && !olp_is_newer(&a, 1, &a));
    CHECK(olp_is_newer(&b, 1, &c));
    olp_state wrap = { .sid = 1, .seq = 0xffffffffu }, after = { .sid = 1, .seq = 2 };
    CHECK(olp_is_newer(&wrap, 1, &after));
}

/* Also in ios/FPVTimerTests/GoggleLink/GoggleLookTests.swift: keep them identical. */
static const char *const LOOK_VECTOR =
    "OLP1 look\nver=5\nanchor=bottom_right\nsize=compact\nshow=last,delta,land\nopacity=70\n";

static void test_look_wire(void) {
    olp_look lk;
    CHECK(olp_parse(LOOK_VECTOR, strlen(LOOK_VECTOR), NULL, &lk) == OLP_LOOK);
    CHECK(lk.ver == 5 && lk.anchor == 7);
    CHECK(lk.size == OLP_SIZE_COMPACT && lk.opacity == 70);
    CHECK(lk.show == (OLP_SHOW_LAST | OLP_SHOW_DELTA | OLP_SHOW_LAND));
    char out[OLP_MAX];
    CHECK(olp_look_format(out, sizeof out, &lk) > 0);
    CHECK_STR(out, LOOK_VECTOR);
    const char wild[] = "OLP1 look\nanchor=center\nnudge_x=999\nopacity=5\nshow=\n";   /* no centre, nudges gone */
    CHECK(olp_parse(wild, strlen(wild), NULL, &lk) == OLP_LOOK);
    CHECK(lk.anchor == 1 && lk.opacity == 40 && lk.show == 0);
    CHECK(olp_anchor_from_name("center") == -1);
    olp_look_default(&lk);
    CHECK(lk.anchor == 1 && lk.size == OLP_SIZE_STANDARD && lk.show == OLP_SHOW_ALL && lk.opacity == 82);
    CHECK(olp_parse(LOOK_VECTOR, strlen(LOOK_VECTOR), NULL, NULL) == OLP_NONE);
}

/* Pane origins per anchor and size: the app's preview (GoggleLook.swift) checks the same numbers. */
static void test_place(void) {
    static const int standard[OLP_ANCHORS][2] = {
        { 24, 24 }, { 640, 24 }, { 1256, 24 }, { 24, 452 }, { 1256, 452 }, { 24, 880 }, { 640, 880 }, { 1256, 880 } };
    static const int compact[OLP_ANCHORS][2] = {
        { 24, 24 }, { 760, 24 }, { 1496, 24 }, { 24, 500 }, { 1496, 500 }, { 24, 976 }, { 760, 976 }, { 1496, 976 } };
    olp_look lk;
    olp_look_default(&lk);
    for (int a = 0; a < OLP_ANCHORS; a++) {
        int x, y;
        lk.anchor = a; lk.size = OLP_SIZE_STANDARD;
        widget_place(&lk, 0, &x, &y);
        CHECK(x == standard[a][0] && y == standard[a][1]);
        lk.size = OLP_SIZE_COMPACT;
        widget_place(&lk, 0, &x, &y);
        CHECK(x == compact[a][0] && y == compact[a][1]);
    }
    int x, y;                                                     /* the result card is taller: 640x336 */
    lk.anchor = 7;
    widget_place(&lk, 1, &x, &y);
    CHECK(x == 1256 && y == 720);
}

/* The phone's layout and the goggles' own setting: the newer file wins. */
static void test_layout_files(void) {
    char dir[] = "/tmp/olp-layout-XXXXXX";
    if (!mkdtemp(dir)) { failures++; return; }
    layout_files lf;
    memset(&lf, 0, sizeof lf);
    snprintf(lf.saved, sizeof lf.saved, "%s/layout.olp", dir);
    snprintf(lf.config, sizeof lf.config, "%s/overlap.conf", dir);
    olp_look lk;
    CHECK(layout_load(&lf, &lk) == 1 && lk.anchor == 1);          /* nothing on disk: the default */
    CHECK(layout_load(&lf, &lk) == 0);

    olp_look phone;
    olp_parse(LOOK_VECTOR, strlen(LOOK_VECTOR), NULL, &phone);
    CHECK(layout_save(&lf, &phone) == 0);
    CHECK(layout_load(&lf, &lk) == 0);                            /* our own write is no news */
    layout_files fresh = lf; fresh.loaded = 0;
    CHECK(layout_load(&fresh, &lk) == 1 && lk.anchor == 7 && lk.size == OLP_SIZE_COMPACT);

    FILE *f = fopen(lf.config, "w");                              /* then the goggles' setting changes */
    fputs("position=top_left\n", f);
    fclose(f);
    struct stat st;
    stat(lf.saved, &st);
    struct timespec later[2] = { { st.st_mtime + 2, 0 }, { st.st_mtime + 2, 0 } };
    utimensat(AT_FDCWD, lf.config, later, 0);
    CHECK(layout_load(&lf, &lk) == 1);
    CHECK(lk.anchor == 0 && lk.size == OLP_SIZE_COMPACT && lk.opacity == 70);   /* only the anchor */

    phone.ver = 6; phone.anchor = 3;                              /* and the phone again */
    CHECK(layout_save(&lf, &phone) == 0);
    struct timespec latest[2] = { { st.st_mtime + 4, 0 }, { st.st_mtime + 4, 0 } };
    utimensat(AT_FDCWD, lf.saved, latest, 0);
    CHECK(layout_load(&lf, &lk) == 1 && lk.anchor == 3 && lk.ver == 6);
    unlink(lf.saved); unlink(lf.config); rmdir(dir);
}

/* Also in ios/FPVTimerTests/GoggleLink/GoggleLinkWireTests.swift (`result`): keep them identical. */
static const char *const STATE_RESULT =
    "OLP1 state\nsid=7\nseq=50\nphase=result\nlaps=5\nbest_ms=11720\n"
    "pack=#9\nlap_times=12400,12000,11720,12740,12340\nnew_pb=1\npb_delta_ms=-260\n";

static void test_result(void) {
    olp_state st;
    CHECK(olp_parse(STATE_RESULT, strlen(STATE_RESULT), &st, NULL) == OLP_STATE);
    CHECK(st.phase == OLP_RESULT && st.n_laps == 5 && st.lap_times[2] == 11720 && st.lap_times[4] == 12340);
    CHECK(st.new_pb && st.has_pb_delta && st.pb_delta_ms == -260);
    look_t l;
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK(l.visible && l.result);
    CHECK(!look_held_back(&l, 60000));                /* the result stays */
    CHECK_STR(l.r.kicker, "RACE DONE \xc2\xb7 5 LAPS");
    CHECK_STR(l.r.best, "11.72");
    CHECK_STR(l.r.versus, "\xe2\x88\x92" "0.26 on the old PB");
    CHECK(l.r.new_pb && l.r.versus_ink == INK_MINT);
    CHECK_STR(l.r.stats[0].value, "1:01.20");                    /* 61.20 s */
    CHECK_STR(l.r.stats[1].value, "12.24");
    CHECK_STR(l.r.stats[2].key, "SLOWEST");                       /* a best-lap goal: no series anywhere */
    CHECK_STR(l.r.stats[2].value, "12.74");
    CHECK_STR(l.r.stats[3].value, "\xc2\xb1" "0.35");
    CHECK(l.r.n_bars == 5 && l.r.labels && l.r.bars[2].best && l.r.bars[2].height == 270 && l.r.bars[3].height == 1000);

    CHECK_STR(l.r.goal, "BEST LAP");
    const char row[] = "OLP1 state\nphase=result\ngoal_n=3\nlap_times=12400,12000,11720,12740,12340\nnew_pb=1\npb_delta_ms=-500\n";
    CHECK(olp_parse(row, strlen(row), &st, NULL) == OLP_STATE && st.goal_n == 3);
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);          /* the goal is 3 in a row: that total is the big number */
    CHECK_STR(l.r.goal, "BEST 3 IN A ROW");
    CHECK_STR(l.r.best, "36.12");
    CHECK_STR(l.r.stats[2].key, "BEST LAP");
    CHECK_STR(l.r.stats[2].value, "11.72");
    CHECK(l.r.bars[0].best && l.r.bars[1].best && l.r.bars[2].best && !l.r.bars[3].best && !l.r.bars[4].best);   /* its 3 laps */
    st.n_laps = 2;                                    /* fewer laps than the goal: the best lap */
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK_STR(l.r.goal, "BEST LAP");

    const char many[] = "OLP1 state\nphase=result\nlap_times=12000,12100,12200,12300,12400,12500,12600,12700,12800,12900,13000,13100,13200,11500\npb_delta_ms=300\n";
    CHECK(olp_parse(many, strlen(many), &st, NULL) == OLP_STATE);
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK(l.r.n_bars == RESULT_BARS && !l.r.labels && l.r.bars[RESULT_BARS - 1].best);   /* the last 12, no labels */
    CHECK_STR(l.r.versus, "+0.30 to the PB");
    CHECK(!l.r.new_pb);
    const char bad[] = "OLP1 state\nphase=result\nlap_times=12000,x,-5,13000\n";
    CHECK(olp_parse(bad, strlen(bad), &st, NULL) == OLP_STATE && st.n_laps == 1);
}

/* The result card: 10 s at most, through the save, the ready screen and a bye; a new race ends it. */
static void test_result_latch(void) {
    olp_state res, ready, racing, other;
    CHECK(olp_parse(STATE_RESULT, strlen(STATE_RESULT), &res, NULL) == OLP_STATE);
    ready = res; ready.phase = OLP_READY;
    racing = res; racing.phase = OLP_RACING;
    look_latch l;
    memset(&l, 0, sizeof l);
    CHECK(!look_latch_result(&l, 0));
    look_latch_feed(&l, &res, 1000);
    CHECK(look_latch_result(&l, 1000) && look_latch_result(&l, 10999));
    look_latch_feed(&l, &ready, 3000);                /* Race again, the phone back on its ready screen */
    look_latch_feed(&l, &res, 4000);                  /* the saved result, again: the same 10 s */
    CHECK(look_latch_result(&l, 10999) && look_latch_result(&l, 10999)->phase == OLP_RESULT);
    CHECK(!look_latch_result(&l, 11000));             /* 10 s: gone */
    look_latch_feed(&l, &res, 12000);                 /* the phone keeps sending it: still hidden */
    CHECK(!look_latch_result(&l, 12000));
    look_latch_feed(&l, &racing, 13000);              /* the next race */
    CHECK(!look_latch_result(&l, 13000));
    look_latch_feed(&l, &res, 20000);                 /* and its result */
    CHECK(look_latch_result(&l, 20000));
    look_latch_feed(&l, &racing, 21000);              /* a new start ends it at once */
    CHECK(!look_latch_result(&l, 21000));
    look_latch_feed(&l, &res, 30000);
    CHECK(!look_latch_result(&l, 41000));
    other = res; other.sid = 8;                       /* another race screen's result shows */
    look_latch_feed(&l, &other, 42000);
    CHECK(look_latch_result(&l, 42000));
}

static void test_times(void) {
    char t[16];
    look_lap(12340, t, sizeof t); CHECK_STR(t, "12.34");
    look_lap(65204, t, sizeof t); CHECK_STR(t, "1:05.20");
    look_lap(0, t, sizeof t); CHECK_STR(t, "\xe2\x80\x94");
    look_running(4290, t, sizeof t); CHECK_STR(t, "4.2");
    look_running(65290, t, sizeof t); CHECK_STR(t, "1:05.2");
    look_delta(-210, t, sizeof t); CHECK_STR(t, "\xe2\x88\x92" "0.21");
    look_delta(400, t, sizeof t); CHECK_STR(t, "+0.40");
}

static void test_look(void) {
    olp_state st;
    olp_parse(STATE_RACING, strlen(STATE_RACING), &st, NULL);
    look_t l;
    look_build(&st, 500, 0, OLP_SHOW_ALL, &l);        /* the split card: the last lap and its gap, no clock */
    CHECK(l.visible && l.split && !l.mint);
    CHECK_STR(l.kicker, "LAP 3/5");
    CHECK_STR(l.main, "12.34");
    CHECK_STR(l.gap, "\xe2\x88\x92" "0.21");
    CHECK(l.gap_block && l.gap_ink == INK_FASTER);
    CHECK_STR(l.line2, "");
    CHECK_STR(l.chip, "LAND");
    look_t later;
    look_build(&st, 9000, 0, OLP_SHOW_ALL, &later);   /* nothing moves between two crossings */
    CHECK(look_equal(&l, &later));

    CHECK(!look_held_back(&l, 3999) && look_held_back(&l, 4001));   /* 4 s after the crossing: the bare video */
    look_build(&st, 9000, 1, OLP_SHOW_ALL, &l);       /* link lost: NO LINK wins */
    CHECK(!look_held_back(&l, 60000));                /* NO LINK stays up */
    CHECK_STR(l.main, "12.34");
    CHECK_STR(l.chip, "NO LINK");

    st.gap_ms = 580;
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK_STR(l.gap, "+0.58");
    CHECK(l.gap_ink == INK_SLOWER);
    look_build(&st, 0, 0, OLP_SHOW_ALL & ~OLP_SHOW_DELTA, &l);   /* Gap off: no block */
    CHECK(!l.gap_block && !l.gap[0]);
    st.laps = 1; st.has_gap = 0;                      /* first lap: a neutral block, nothing to compare */
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK(l.gap_block && !l.gap[0] && l.gap_ink == INK_NEUTRAL);
    st.laps = 0; st.last_ms = 0;                      /* before the first crossing */
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK_STR(l.kicker, "LAP 1/5");
    CHECK_STR(l.main, "GO");
    st.holeshot_ms = 2480;                            /* the first crossing: the holeshot instead of a blank card */
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK_STR(l.kicker, "HOLESHOT");
    CHECK_STR(l.main, "2.48");
    st.holeshot_ms = 0;
    st.laps = 4; st.last_ms = 12340; st.series_n = 3; st.series_last_ms = 37020; st.has_gap = 1; st.gap_ms = -450;
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);          /* the goal is 3 in a row: their total, its gap to the reference */
    CHECK_STR(l.kicker, "LAP 4/5 \xc2\xb7 LAST 3");
    CHECK_STR(l.main, "37.02");
    CHECK_STR(l.gap, "\xe2\x88\x92" "0.45");
    st.laps = 2;                                      /* not 3 laps yet: the lap itself */
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK_STR(l.main, "12.34");

    st.phase = OLP_IDLE;
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK(!l.visible);

    memset(&st, 0, sizeof st);
    st.phase = OLP_COUNTDOWN; st.countdown = 3;
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK(!look_held_back(&l, 60000));                /* only the racing card goes away */
    memset(&st, 0, sizeof st);
    st.phase = OLP_PAUSED; st.laps = 6; st.best_ms = 11800; st.series_n = 3; st.series_best_ms = 36500;
    look_build(&st, 0, 0, OLP_SHOW_ALL, &l);
    CHECK_STR(l.kicker, "6 LAPS");
    CHECK_STR(l.main, "11.80");
    CHECK_STR(l.line2, "BEST 3 IN A ROW 36.50");

    look_t a, b;
    look_build(&st, 0, 0, OLP_SHOW_ALL, &a);
    look_build(&st, 0, 0, OLP_SHOW_ALL, &b);
    CHECK(look_equal(&a, &b));
}

/* the card over a checkerboard, as an 8-bit PPM */
static void write_preview(const char *name, const uint32_t *px, int w, int h) {
    char path[256];
    snprintf(path, sizeof path, "test/out/%s.ppm", name);
    FILE *f = fopen(path, "wb");
    if (!f) { failures++; return; }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t p = px[y * w + x];
            unsigned a = p >> 24, bg = ((x / 16 + y / 16) & 1) ? 110 : 70;
            unsigned char rgb[3];
            for (int i = 0; i < 3; i++) {
                unsigned c = (p >> (16 - 8 * i)) & 255;
                rgb[i] = (unsigned char)((c * a + bg * (255 - a) + 127) / 255);
            }
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

static void test_draw(void) {
    widget_fonts fonts;
    if (widget_fonts_load(&fonts, "assets") < 0) { fprintf(stderr, "fonts missing: run tools/gen_fonts.py\n"); failures++; return; }
    static uint32_t px[WIDGET_W * WIDGET_H];
    canvas_t c = { WIDGET_W, WIDGET_H, WIDGET_W, px };

    struct { const char *name, *state; int64_t age; int lost; } cases[] = {
        { "racing", STATE_RACING, 500, 0 },
        { "newbest", "OLP1 state\nphase=racing\nlaps=4\nlap_ms=800\nlast_ms=11720\nbest_ms=11720\ndelta_ms=-260\nhas_delta=1\ngap_ms=-620\nnewbest=1\n", 0, 0 },
        { "slower", "OLP1 state\nphase=racing\nlaps=2\nlap_ms=6100\nlast_ms=12920\nbest_ms=12340\ndelta_ms=580\nhas_delta=1\ngap_ms=580\nland=1\n", 0, 0 },
        { "first", "OLP1 state\nphase=racing\nlaps=1\ntarget=10\nlast_ms=12400\n", 0, 0 },
        { "nolink", STATE_RACING, 0, 1 },
        { "ready", "OLP1 state\nphase=ready\npack=#12\n", 0, 0 },
        { "countdown", "OLP1 state\nphase=countdown\ncountdown=3\n", 0, 0 },
        { "paused", "OLP1 state\nphase=paused\nlaps=8\nbest_ms=11720\n", 0, 0 },
        { "result", STATE_RESULT, 0, 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        olp_state st;
        CHECK(olp_parse(cases[i].state, strlen(cases[i].state), &st, NULL) == OLP_STATE);
        look_t l;
        look_build(&st, cases[i].age, cases[i].lost, OLP_SHOW_ALL, &l);
        olp_look lk;
        olp_look_default(&lk);
        widget_draw(&c, &fonts, &l, &lk);
        int opaque = 0;
        for (int p = 0; p < WIDGET_W * WIDGET_H; p++) opaque += (px[p] >> 24) > 150;
        CHECK(opaque > 50000);                         /* the card is there */
        CHECK(px[0] == 0 && px[WIDGET_W * WIDGET_H - 1] == 0);   /* the margin stays clear */
        write_preview(cases[i].name, px, WIDGET_W, WIDGET_H);

        if (l.result) continue;                        /* always full size */
        lk.size = OLP_SIZE_COMPACT;                    /* the one-liner, in the 400x80 corner of the canvas */
        widget_draw(&c, &fonts, &l, &lk);
        static uint32_t small[400 * 80];
        int outside = 0;
        for (int y = 0; y < WIDGET_H; y++)
            for (int x = 0; x < WIDGET_W; x++) {
                if (x < 400 && y < 80) small[y * 400 + x] = px[y * WIDGET_W + x];
                else outside += px[y * WIDGET_W + x] != 0;
            }
        CHECK(outside == 0);
        char name[64];
        snprintf(name, sizeof name, "compact-%s", cases[i].name);
        write_preview(name, small, 400, 80);
    }
    widget_fonts_free(&fonts);
}

int main(void) {
    test_parse();
    test_look_wire();
    test_place();
    test_layout_files();
    test_result();
    test_result_latch();
    test_times();
    test_look();
    test_draw();
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("ok\n");
    return 0;
}
