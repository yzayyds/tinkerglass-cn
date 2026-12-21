/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The extra reception log: what the AP puts into the packets' spare word (ant4/hook/s2/s2_rxlog.h, its own code) is read
 * again (view/rxlog.h), a burst is told with the steps that came with it, and an image without it changes nothing.
 * cc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -o t test/rxlog_test.c -lm && ./t */
#include <stdio.h>
#include <string.h>
#define S2_RXLOG 1
#define cm7_dsb() ((void)0)
#include "../ant4/hook/s2/s2_ofdm_demod.h"
struct s2_agc_ch { int32_t gain_db; uint32_t lna_switches; };           /* of s2_auto_fe.h, which needs the chip */
struct s2_auto_fe {
    struct s2_agc_ch agc_a0, agc_a1, agc_a2, agc_a3;
    uint32_t agc_updates, cp_coh_q10, rms_a0, rms_a1, rms_a2, rms_a3, peak_a0, peak_a1, peak_a2, peak_a3, clip_mask, state;
    int32_t nco_hz, cfo_resid_hz;
};
#include "../view/rxlog.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static struct s2_ofdm_demod d;
static struct s2_auto_fe fe;
static struct s2_ofdm_sym_pkt p[32];
static rl_t t;
static uint32_t k, sym, ovr, proc;
static char all[200000];
static int mid;                                                         /* builds and moves while the chunk is sent */

static void chunk(int image, int bad_from, int bad_to) {                /* bad_from..bad_to: symbols of this chunk */
    if (image) {
        d.sym_in = sym;
        s2_rxlog_take(&d, &fe, k, 0u, 15u, 15u, 0u, 1u, 0x40404040u, ovr, 0u, 0u, proc, proc / 2u, proc / 2u);
    }
    k++;
    proc += 900u;
    for (int i = 0; i < 32; i++) {
        /* as the AP does: banks of 4 are put one by one, and between them weights are built and the window moves */
        if (image && mid && i && !(i & 3)) { s2_rxlog_built(sym, 150u * 416u); s2_rxlog_moved(2, sym); }
        p[i].magic = S2_OFDM_SYM_PKT_MAGIC;
        p[i].sym_idx = sym++;
        p[i].reserved = image ? g_rxlog_out[i] : 0u;
    }
    const int r = rl_chunk(&t, p, 32);
    CHECK(r == (image ? 1 : 0));
    for (int i = 0; i < 32; i++) {
        const int bad = i >= bad_from && i <= bad_to;
        rl_symbol(&t, p[i].sym_idx, 0, bad, bad ? 0.3 : 0.01);
    }
    strcat(all, t.out);
    t.out[0] = 0;
}
static void fresh(void) {
    memset(&t, 0, sizeof t); memset(&d, 0, sizeof d); memset(&fe, 0, sizeof fe);
    k = sym = ovr = proc = 0; all[0] = 0; mid = 0;
    s2_rxlog_reset();
    fe.agc_a0.gain_db = fe.agc_a1.gain_db = fe.agc_a2.gain_db = fe.agc_a3.gain_db = 14;
    fe.agc_updates = 5; fe.cp_coh_q10 = 900; fe.state = 2;
    fe.rms_a0 = 30; fe.rms_a1 = 28; fe.rms_a2 = 31; fe.rms_a3 = 29;
    d.weights_valid = 1; d.locked = 1;
}
static int lines(const char *s, const char *of) { int n = 0; for (; (s = strstr(s, of)); s++) n++; return n; }

int main(void) {
    char line[1500];
    /* an image without it: no line of any kind, whatever comes */
    fresh();
    for (int i = 0; i < 40; i++) chunk(0, i == 20 ? 0 : 99, 31);
    CHECK(!all[0] && !rl_line(&t, line, sizeof line));

    /* locked, the CP builds weights and the window moves while a chunk's banks go out: every block still counts,
     * and what came in the meantime is told with the next one */
    fresh();
    mid = 1;
    for (int i = 0; i < 6; i++) chunk(1, 99, 31);
    CHECK(t.n == 6u);
    CHECK(rl_line(&t, line, sizeof line) && strstr(line, "n=6 ") && strstr(line, "builds=35 ") && strstr(line, "time=35(+70)"));

    /* quiet: the figures come through */
    fresh();
    for (int i = 0; i < 10; i++) {
        if (i == 4) { s2_rxlog_built(sym - 12u, 160u * 416u); s2_rxlog_built(sym, 210u * 416u); }
        if (i == 6) { fe.cp_coh_q10 = 620; fe.cfo_resid_hz = -140; fe.clip_mask = 2; }
        if (i == 7) { s2_rxlog_moved(-2, sym + 4u); ovr = 3; }
        chunk(1, 99, 0);
    }
    CHECK(rl_line(&t, line, sizeof line) && !all[0]);
    printf("%s", line);
    CHECK(strstr(line, "n=10 gain=+14..+14dB steps=0 lna=0 rms=30/28/31/29 share=25/25/25/25%"));
    CHECK(strstr(line, "/620 time=1(-2) cfo=-140..+0Hz") && strstr(line, "cp=185/210us builds=2 ovr=3 clip=2 follow=1/1 nofollow=0%"));
    CHECK(strstr(line, "proc=900/900us ap=450us") && strstr(line, "bursts=0 untold=0 longest=0"));
    CHECK(!rl_line(&t, line, sizeof line));

    /* 28 bad symbols with a gain step that the second of the two chunks tells of; then 7 bad ones, which are none */
    fresh();
    for (int i = 0; i < 12; i++) {
        if (i == 6) { fe.agc_a0.gain_db = fe.agc_a1.gain_db = fe.agc_a2.gain_db = fe.agc_a3.gain_db = 8; fe.agc_updates++; fe.agc_a2.lna_switches++; }
        chunk(1, i == 5 ? 30 : i == 6 ? 0 : i == 10 ? 3 : 99, i == 6 ? 25 : i == 10 ? 9 : 31);
    }
    printf("%s", all);
    CHECK(lines(all, "burst") == 1 && strstr(all, "len=28 bad=28 lost=0 worst=-5.2dB gain=yes/1@+2 time=no db=+14>+8") && strstr(all, "lna=+1"));
    CHECK(rl_line(&t, line, sizeof line) && strstr(line, "gain=+8..+14dB steps=1 lna=1") && strstr(line, "bursts=1 untold=0 longest=28"));

    /* a step of the window just before; nothing of the gain */
    fresh();
    for (int i = 0; i < 8; i++) {
        if (i == 4) s2_rxlog_moved(2, sym + 4u);
        chunk(1, i == 4 ? 6 : 99, 20);
    }
    CHECK(lines(all, "burst") == 1 && strstr(all, "len=15 ") && strstr(all, "gain=no time=yes/1@-2(+2)"));

    /* lost symbols count; the number that starts again does not */
    fresh();
    for (int i = 0; i < 8; i++) { if (i == 4) sym += 64u; chunk(1, 99, 0); }
    CHECK(lines(all, "burst") == 1 && strstr(all, "len=64 bad=64 lost=64"));
    fresh();
    for (int i = 0; i < 8; i++) { if (i == 4) sym = 0u; p[0].flags = i == 4 ? S2_OFDM_SYM_FLAG_LOCK_RESET : 0; chunk(1, 99, 0); }
    CHECK(!all[0]);

    /* 20 a minute at most, the others are counted; a minute later there is room again */
    fresh();
    for (int i = 0; i < 200; i++) chunk(1, i % 4 == 3 ? 4 : 99, 13);
    CHECK(lines(all, "burst t=") == 20 && rl_line(&t, line, sizeof line) && strstr(line, "bursts=49 untold=29"));
    for (int i = 0; i < 48000; i++) chunk(1, 99, 0);
    chunk(1, 4, 13); chunk(1, 99, 0);
    CHECK(lines(all, "burst t=") == 21);

    /* no signal for 3 s: one line, at 1 s */
    fresh();
    for (int i = 0; i < 4; i++) chunk(1, 99, 0);
    for (int i = 0; i < 2400; i++) chunk(1, 0, 31);
    for (int i = 0; i < 4; i++) chunk(1, 99, 0);
    CHECK(lines(all, "burst t=") == 1 && strstr(all, "len=25569+ "));

    /* packets of two chunks, and a version that is to come */
    fresh();
    chunk(1, 99, 0);
    p[7].reserved ^= 1u;
    CHECK(rl_chunk(&t, p, 32) == 0);
    p[7].reserved ^= 1u;
    CHECK(rl_chunk(&t, p, 32) == 1);
    p[0].reserved += 1u << 8;
    CHECK(rl_chunk(&t, p, 32) == -1 && t.other == S2_RXLOG_VERSION + 1);
    printf(fails ? "%d FAILED\n" : "rxlog: ok\n", fails);
    return fails != 0;
}
