/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * amt_trim.h: the goggles' factory gain trims of the four antennas, for "DSP 4 antennas (upstream)" only.
 *
 * Taken unchanged from earlynerd's view/s2_radio.c, commit 1d34efe (s2_load_factory_band4_trims), apart from reading
 * the file: here it gets the bytes, so that a test can give it some. /cali/sdr/nvram/amt.bin is only read, never written.
 *   - a header of 0x50 bytes that begins with "SDRH", then the payload:
 *     +0x7c..+0x7f: step in MHz of the Band 4 table per antenna (0: 20 MHz)
 *     +0x608 + ant*30: 15 pairs of int8 { LNA on, LNA bypassed }, from 5725 MHz up. The first of each pair is used.
 */
#ifndef AMT_TRIM_H
#define AMT_TRIM_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define AMT_TRIM_FILE_MIN (0x50 + 0x608 + 4 * 30)

/* 1: trim[0..3] in steps of the gain table, clamped to -12..12; 0: not such a file, all four 0 */
static inline int amt_trim_parse(const uint8_t *buf, size_t got, int freq_mhz, int8_t trim[4]) {
    trim[0] = trim[1] = trim[2] = trim[3] = 0;
    if (!buf || got < AMT_TRIM_FILE_MIN || memcmp(buf, "SDRH", 4) != 0) return 0;
    const uint8_t *p = buf + 0x50;
    int df = freq_mhz - 5725;
    if (df < 0) df = 0;
    for (int a = 0; a < 4; a++) {
        uint8_t step = p[0x5c + 4 * 8 + a];
        if (step == 0u) step = 20u;
        int idx = (step == 10u) ? (df / 10) : ((df / (int)step) * ((int)step / 10) + 1);
        if (idx < 0)  idx = 0;
        if (idx > 14) idx = 14;
        int8_t t = (int8_t)p[0x608 + a * 30 + idx * 2 + 0];
        if (t < -12) t = -12;
        if (t >  12) t =  12;
        trim[a] = t;
    }
    return 1;
}

static inline uint32_t amt_trim_pack(const int8_t trim[4]) {
    return ((uint32_t)(uint8_t)trim[0] << 0) | ((uint32_t)(uint8_t)trim[1] << 8) |
           ((uint32_t)(uint8_t)trim[2] << 16) | ((uint32_t)(uint8_t)trim[3] << 24);
}

#endif /* AMT_TRIM_H */
