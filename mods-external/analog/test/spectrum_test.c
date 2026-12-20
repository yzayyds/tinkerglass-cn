// SPDX-License-Identifier: AGPL-3.0-or-later
/* Unit tests for spectrum.h & bands.h: frequency sorting, Sparrow2 tunable filter,
 * neighbor-aware cleanest picker with smoothing + hysteresis, cluster midpoint, and RAM-only socket IPC. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../spectrum.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
    /* 1. Common bands (A B E F R): 39 unique tunable frequencies, strictly ascending */
    analog_spec_t s;
    spec_build_table(&s, 1);
    CHECK(s.common == 1 && s.count == 39);
    CHECK(s.freq[0] == 5645 && s.freq[s.count - 1] == 5945);
    int found_5880 = 0;
    for (int i = 0; i < s.count; i++) {
        CHECK(s.freq[i] >= ANALOG_SCAN_MIN && s.freq[i] <= ANALOG_SCAN_MAX);
        if (i > 0) CHECK(s.freq[i] > s.freq[i - 1]);
        if (s.freq[i] == 5880) {
            /* Raceband R7 wins over F8 on shared 5880 MHz */
            CHECK(ANALOG_BAND_LETTER[s.band[i]] == 'R' && s.ch[i] == 6);
            found_5880 = 1;
        }
    }
    CHECK(found_5880);

    /* 2. All tunable channels (5472..5967 MHz): 63 unique frequencies, skips untunable L1-L4 / D1-D3 / U1-U7 / H8 / X */
    spec_build_table(&s, 0);
    CHECK(s.common == 0 && s.count == 63);
    CHECK(s.freq[0] == 5473 && s.freq[s.count - 1] == 5953);
    for (int i = 0; i < s.count; i++) {
        CHECK(s.freq[i] >= ANALOG_SCAN_MIN && s.freq[i] <= ANALOG_SCAN_MAX);
        if (i > 0) CHECK(s.freq[i] > s.freq[i - 1]);
        if (ANALOG_BAND_LETTER[s.band[i]] == 'L') CHECK(s.ch[i] >= 4); /* L1-L4 excluded */
    }

    /* 3. Neighbor-aware cleanest selection (±20 MHz) */
    spec_build_table(&s, 1);
    CHECK(spec_cleanest(&s, -1) == -1);
    int idx_r6 = -1, idx_b6 = -1, idx_e1 = -1, idx_f6 = -1, idx_a2 = -1, idx_b7 = -1;
    for (int i = 0; i < s.count; i++) {
        spec_update_slot(&s, i, -88);
        if (s.freq[i] == 5843) idx_r6 = i;
        if (s.freq[i] == 5828) idx_b6 = i; /* 15 MHz from R6 */
        if (s.freq[i] == 5705) idx_e1 = i; /* clear channel far from R6 */
        if (s.freq[i] == 5840) idx_f6 = i;
        if (s.freq[i] == 5845) idx_a2 = i;
        if (s.freq[i] == 5847) idx_b7 = i;
    }
    CHECK(idx_r6 >= 0 && idx_b6 >= 0 && idx_e1 >= 0);
    /* Strong VTX on R6; B6 (15 MHz away) reads lowest (-92), E1 far away reads -90
     * with ±20 MHz neighbors at -89. B6 must be penalized by R6 within ±20 MHz, so E1 wins. */
    s.valid[idx_r6] = 0; spec_update_slot(&s, idx_r6, -30);
    s.valid[idx_b6] = 0; spec_update_slot(&s, idx_b6, -92);
    for (int i = 0; i < s.count; i++) {
        if (abs((int)s.freq[i] - 5705) <= 20) {
            s.valid[i] = 0;
            spec_update_slot(&s, i, i == idx_e1 ? -90 : -89);
        }
    }
    const int c1 = spec_cleanest(&s, -1);
    CHECK(c1 == idx_e1);

    /* 4. Multi-sweep EMA smoothing + 3 dB hysteresis prevents hopping on small fluctuations */
    spec_build_table(&s, 1);
    for (int i = 0; i < s.count; i++) spec_update_slot(&s, i, -88);
    const int base_best = spec_cleanest(&s, -1);
    CHECK(base_best >= 0);
    const int other = (base_best < 10) ? s.count - 1 : 0;
    /* Drop `other` and its ±20 MHz neighborhood by 2 dB -> within 3 dB hysteresis, must stay on base_best */
    for (int i = 0; i < s.count; i++)
        if (abs((int)s.freq[i] - (int)s.freq[other]) <= 20) {
            s.valid[i] = 0;
            spec_update_slot(&s, i, -90);
        }
    CHECK(spec_cleanest(&s, base_best) == base_best);

    /* Single-sweep -95 dB dip on `other` neighborhood is smoothed by EMA (-90 -> -91.7, 3.7 dB vs -88;
     * start from -88 so 1 sweep at -95 gives avg -90.3 -> only 2.3 dB better -> stays on base_best;
     * 2nd sweep at -95 gives avg -91.9 -> 3.9 dB better -> switches to other). */
    for (int i = 0; i < s.count; i++)
        if (abs((int)s.freq[i] - (int)s.freq[other]) <= 20) {
            s.valid[i] = 0;
            spec_update_slot(&s, i, -88);
        }
    for (int i = 0; i < s.count; i++)
        if (abs((int)s.freq[i] - (int)s.freq[other]) <= 20)
            spec_update_slot(&s, i, -95);
    CHECK(spec_cleanest(&s, base_best) == base_best);
    for (int i = 0; i < s.count; i++)
        if (abs((int)s.freq[i] - (int)s.freq[other]) <= 20)
            spec_update_slot(&s, i, -95);
    CHECK(spec_cleanest(&s, base_best) != base_best);

    /* 5. Strongest RF cluster midpoint & verified video-hit preference */
    spec_build_table(&s, 1);
    for (int i = 0; i < s.count; i++) spec_update_slot(&s, i, -88);
    CHECK(spec_strongest_cluster(&s) == -1); /* empty band */
    s.valid[idx_f6] = 0; spec_update_slot(&s, idx_f6, -32);
    s.valid[idx_r6] = 0; spec_update_slot(&s, idx_r6, -30);
    s.valid[idx_a2] = 0; spec_update_slot(&s, idx_a2, -30);
    s.valid[idx_b7] = 0; spec_update_slot(&s, idx_b7, -32);
    /* Midpoint of 5840..5847 is 5843.5 -> R6 (5843) is nearest */
    CHECK(spec_strongest_cluster(&s) == idx_r6);
    /* If video hit is explicitly set on A2, verified hit wins */
    s.hit[idx_a2] = 1;
    CHECK(spec_strongest_cluster(&s) == idx_a2);

    /* 6. Per-slot invalidation excludes failed readings from cleanest while keeping peak-hold */
    spec_build_table(&s, 1);
    for (int i = 0; i < s.count; i++) spec_update_slot(&s, i, i == idx_e1 ? -95 : -82);
    CHECK(spec_cleanest(&s, -1) == idx_e1);
    spec_invalidate_slot(&s, idx_e1);
    CHECK(s.valid[idx_e1] == 0 && s.peak[idx_e1] == -95);
    CHECK(spec_cleanest(&s, idx_e1) != idx_e1);
    spec_update_slot(&s, idx_e1, -98);
    CHECK(s.valid[idx_e1] == 1 && s.peak[idx_e1] == -95); /* preserved higher peak */

    /* 7. Authoritative scope extraction from status path */
    char dirbuf[64];
    analog_spec_scope_from_file("/data/tinkerglass/data/analog/analog.status", dirbuf, sizeof dirbuf);
    CHECK(strcmp(dirbuf, "/data/tinkerglass/data/analog") == 0);

    /* 8. RAM-only abstract AF_UNIX SOCK_DGRAM IPC: bind, drain latest, slot validation, disconnect detection */
    char scope[64];
    snprintf(scope, sizeof scope, "spec-unit-%ld", (long)getpid());
    analog_spec_tx_t tx;
    analog_spec_rx_t rx;
    CHECK(analog_spec_tx_open(&tx, scope, 0x1111ull) < 0); /* no receiver bound */
    CHECK(analog_spec_rx_open(&rx, scope, 0x1111ull) == 0);
    CHECK(analog_spec_tx_open(&tx, scope, 0x1111ull) == 0);

    spec_build_table(&s, 1);
    s.req_id = 0x1111ull;
    s.sweeps = 1; s.cursor = 2; spec_update_slot(&s, 2, -70);
    CHECK(analog_spec_tx_send(&tx, &s) == 1);
    s.sweeps = 2; s.cursor = 7; spec_update_slot(&s, 7, -64);
    CHECK(analog_spec_tx_send(&tx, &s) == 1);

    /* Malformed datagrams (out-of-range band / ch / mismatched freq) must be rejected */
    analog_spec_t bad = s;
    bad.band[0] = ANALOG_BANDS;
    CHECK(analog_spec_tx_send(&tx, &bad) == 1);
    bad = s;
    bad.ch[0] = 8;
    CHECK(analog_spec_tx_send(&tx, &bad) == 1);
    bad = s;
    bad.freq[0] = 5999;
    CHECK(analog_spec_tx_send(&tx, &bad) == 1);

    analog_spec_t out = { 0 };
    CHECK(analog_spec_rx_read(&rx, &out) == 1);
    CHECK(out.common == 1 && out.count == 39 && out.sweeps == 2 && out.cursor == 7 && out.req_id == 0x1111ull);
    CHECK(out.seq == 2 && out.valid[7] == 1 && out.dbm[7] == -64 && out.peak[7] == -64);
    CHECK(analog_spec_rx_read(&rx, &out) == 0); /* queue drained */

    /* Closing receiver makes subsequent send detect disconnect (-1) */
    analog_spec_rx_close(&rx);
    CHECK(analog_spec_tx_send(&tx, &s) < 0);
    analog_spec_tx_close(&tx);

    if (fails) printf("%d failure(s)\n", fails);
    return fails != 0;
}
