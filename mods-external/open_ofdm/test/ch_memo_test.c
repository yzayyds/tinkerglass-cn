/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cc -Wall -Wextra -Iview -o t test/ch_memo_test.c && ./t */
#include <stdio.h>
#include <string.h>
#include "../view/ofdm_channels.h"
#include "../view/ch_memo.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)


static const char *lbl(int i) { return OFDM_CH[i].label; }
static int at(const char *l) { for (int i = 0; i < OFDM_NUM_CH; i++) if (!strcmp(OFDM_CH[i].label, l)) return i; return -1; }

int main(void) {
    /* UP/DOWN stays in the band, in order, round at its ends */
    CHECK(!strcmp(lbl(ofdm_ch_step(at("R1"), -1)), "R8"));
    CHECK(!strcmp(lbl(ofdm_ch_step(at("R1"), +1)), "R2"));
    CHECK(!strcmp(lbl(ofdm_ch_step(at("R8"), +1)), "R1"));
    CHECK(!strcmp(lbl(ofdm_ch_step(at("R4"), +3)), "R7"));
    CHECK(!strcmp(lbl(ofdm_ch_step(at("R2"), -10)), "R8"));
    CHECK(!strcmp(lbl(ofdm_ch_step(at("F4"), +1)), "E1"));
    CHECK(!strcmp(lbl(ofdm_ch_step(at("E1"), -1)), "F4"));
    CHECK(!strcmp(lbl(ofdm_ch_step(at("L4"), -1)), "L8"));
    CHECK(!strcmp(lbl(ofdm_ch_step(at("L8"), +1)), "L4"));
    for (int i = 0; i < OFDM_NUM_CH; i++)
        for (int d = -9; d <= 9; d++) CHECK(!strcmp(OFDM_CH[ofdm_ch_step(i, d)].band, OFDM_CH[i].band));
    for (int i = 0; i < OFDM_NUM_CH; i++) {               /* every step goes up the list by one, inside the band */
        int j = i, n = 0;
        do { j = ofdm_ch_step(j, 1); n++; } while (j != i && n < 20);
        CHECK(n == (!strcmp(OFDM_CH[i].band, "Raceband") ? 8 : !strcmp(OFDM_CH[i].band, "Extra") ? 4 : 5));
    }

    /* SRD marks: R3 at the edge, R4..R6 and the F channels inside, R1 R2 R7 R8 E1 and Lowband outside */
    CHECK(ofdm_ch_srd(5732) == 1);
    CHECK(ofdm_ch_srd(5769) == 0 && ofdm_ch_srd(5806) == 0 && ofdm_ch_srd(5843) == 0);
    CHECK(ofdm_ch_srd(5740) == 0 && ofdm_ch_srd(5760) == 0 && ofdm_ch_srd(5800) == 0);
    CHECK(ofdm_ch_srd(5658) == 2 && ofdm_ch_srd(5695) == 2 && ofdm_ch_srd(5880) == 2 && ofdm_ch_srd(5917) == 2);
    CHECK(ofdm_ch_srd(5705) == 2 && ofdm_ch_srd(5473) == 2 && ofdm_ch_srd(5621) == 2);

    /* the file: other keys stay, the band belongs to its channel */
    char out[256];
    int f, b;
    CHECK(ch_conf_merge(out, sizeof out, NULL, "R1", 5658, 0) > 0 && !strcmp(out, "channel=R1\nfreq_mhz=5658\n"));
    CHECK(ch_conf_merge(out, sizeof out, "channel=R1\nfreq_mhz=5658\nx=1\n", "R5", 5806, 2) > 0 &&
          !strcmp(out, "channel=R5\nfreq_mhz=5806\nband=wide\nx=1\n"));
    ch_conf_get(out, &f, &b);
    CHECK(f == 5806 && b == 2);
    CHECK(ch_conf_merge(out, sizeof out, "channel=R5\nfreq_mhz=5806\nband=narrow\nkeep=yes", "R5", 5806, 0) > 0 &&
          !strcmp(out, "channel=R5\nfreq_mhz=5806\nband=narrow\nkeep=yes\n"));
    CHECK(ch_conf_merge(out, sizeof out, "channel=R5\nfreq_mhz=5806\nband=narrow\n", "R2", 5695, 0) > 0 &&
          !strcmp(out, "channel=R2\nfreq_mhz=5695\n"));
    CHECK(ch_conf_merge(out, 20, NULL, "R1", 5658, 2) < 0);
    ch_conf_get("", &f, &b);
    CHECK(f == 0 && b == 0);
    ch_conf_get("channel=L4\nfreq_mhz=5473\n", &f, &b);
    CHECK(f == 5473 && b == 0);

    /* when the viewer writes: 3 s of lock with pictures, once, and only something new */
    ch_save_t s = CH_SAVE_INIT;
    const int r5 = at("R5"), r1 = at("R1");
    uint64_t t = 1000000, pics = 0;
    int writes = 0;
    for (int k = 0; k < 40; k++, t += 200000, pics += 12) writes += ch_save_step(&s, t, r5, 2, 1, pics, r1, 2);
    CHECK(writes == 1);
    s = CH_SAVE_INIT; t = 0; pics = 0;
    int first = -1;
    for (int k = 0; k < 40 && first < 0; k++, t += 200000, pics += 12) if (ch_save_step(&s, t, r5, 2, 1, pics, r1, 2)) first = k;
    CHECK(first == 15);                                     /* 3.0 s after the first locked sample */
    s = CH_SAVE_INIT; writes = 0;                           /* the stored channel and band: nothing to write */
    for (int k = 0; k < 40; k++) writes += ch_save_step(&s, k * 200000u, r5, 2, 1, k * 12u, r5, 2);
    CHECK(writes == 0);
    s = CH_SAVE_INIT; writes = 0;                           /* same channel, now narrow: written */
    for (int k = 0; k < 40; k++) writes += ch_save_step(&s, k * 200000u, r5, 1, 1, k * 12u, r5, 2);
    CHECK(writes == 1);
    s = CH_SAVE_INIT; writes = 0;                           /* no signal: never */
    for (int k = 0; k < 40; k++) writes += ch_save_step(&s, k * 200000u, r5, 2, 0, 0, r1, 2);
    CHECK(writes == 0);
    s = CH_SAVE_INIT; writes = 0;                           /* lock without pictures: never */
    for (int k = 0; k < 40; k++) writes += ch_save_step(&s, k * 200000u, r5, 2, 1, 3, r1, 2);
    CHECK(writes == 0);
    s = CH_SAVE_INIT; writes = 0;                           /* lock breaks every 2.8 s: never */
    for (int k = 0; k < 60; k++) writes += ch_save_step(&s, k * 200000u, r5, 2, k % 14 != 0, k * 12u, r1, 2);
    CHECK(writes == 0);
    s = CH_SAVE_INIT; writes = 0;                           /* UP/DOWN through channels, 1 s on each: never */
    for (int k = 0; k < 60; k++) writes += ch_save_step(&s, k * 200000u, ofdm_ch_step(r1, k / 5), 2, 1, (k % 5) * 12u, r1, 2);
    CHECK(writes == 0);
    s = CH_SAVE_INIT; writes = 0;                           /* a retune to another one and back: each new lock once */
    for (int k = 0; k < 40; k++) writes += ch_save_step(&s, k * 200000u, r5, 2, 1, k * 12u, r1, 2);
    for (int k = 40; k < 80; k++) writes += ch_save_step(&s, k * 200000u, r1, 2, 1, (k - 40) * 12u, r5, 2);
    CHECK(writes == 2);

    ch_notice_text(out, sizeof out, "R5", 5806, " \xC2\xB7 ");
    CHECK(!strcmp(out, "R5 \xC2\xB7 5806 MHz"));
    ch_notice_text(out, sizeof out, "R5", 5806, " - ");
    CHECK(!strcmp(out, "R5 - 5806 MHz"));

    printf("%s (%d failed)\n", fails ? "ch_memo FAIL" : "ch_memo ok", fails);
    return fails != 0;
}
