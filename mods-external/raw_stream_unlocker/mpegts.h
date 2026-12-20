/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RAW_MPEGTS_H
#define RAW_MPEGTS_H
#include "annexb.h"

struct mpegts {
    uint8_t pat_cc, pmt_cc, video_cc;
};

/* Enough for PSI and the larger of the first and final adaptation fields. */
#define TS_CAPACITY(bytes) ((((bytes) + 20 + 183) / 184 + 4) * 188)

size_t ts_tables(struct mpegts *mux, enum codec codec, uint8_t out[376]);
size_t ts_picture(struct mpegts *mux, uint64_t pts, bool key,
                  const uint8_t *prefix, size_t prefix_len, const uint8_t *picture,
                  size_t len, uint8_t *out);
#endif
