/* WAV header and levels. SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef DVRAUDIO_WAV_H
#define DVRAUDIO_WAV_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WAV_HEADER 44

static inline void wav_le(uint8_t *p, uint32_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static inline void wav_header(uint8_t h[WAV_HEADER], uint32_t rate, int channels, int bytes, uint32_t data) {
    memcpy(h, "RIFF", 4);       wav_le(h + 4, 36 + data, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    wav_le(h + 16, 16, 4);      wav_le(h + 20, 1, 2);
    wav_le(h + 22, (uint32_t)channels, 2);
    wav_le(h + 24, rate, 4);    wav_le(h + 28, rate * (uint32_t)(channels * bytes), 4);
    wav_le(h + 32, (uint32_t)(channels * bytes), 2);
    wav_le(h + 34, (uint32_t)(bytes * 8), 2);
    memcpy(h + 36, "data", 4);  wav_le(h + 40, data, 4);
}

/* One little-endian sample of 2 or 3 bytes, as -1..1 */
static inline double wav_sample(const uint8_t *p, int bytes) {
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint32_t)p[i] << (8 * (4 - bytes + i));
    return (int32_t)v / 2147483648.0;
}

static inline double wav_peak(const uint8_t *p, size_t samples, int bytes) {
    double peak = 0;
    for (size_t i = 0; i < samples; i++) {
        double a = fabs(wav_sample(p + i * (size_t)bytes, bytes));
        if (a > peak) peak = a;
    }
    return peak;
}

static inline double wav_db(double level) { return level > 0 ? 20 * log10(level) : -144; }

/* The loudest sample in words: 0 dB is the most a file can hold, not silence */
static inline const char *wav_level(char *out, size_t n, double peak) {
    const double db = wav_db(peak);
    if (peak <= 0) snprintf(out, n, "silent");
    else if (db > -0.5) snprintf(out, n, "loudest at maximum");
    else snprintf(out, n, "loudest %.0f dB below maximum", -db);
    return out;
}
#endif
