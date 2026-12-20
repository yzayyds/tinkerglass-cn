/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RAW_ANNEXB_H
#define RAW_ANNEXB_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum codec { UNKNOWN, AVC, HEVC };
#define PS_CAP 2048
#define PS_COUNT 3

struct param_set {
    unsigned len;
    uint8_t data[PS_CAP];
};

struct video {
    enum codec codec;
    uint64_t area;
    struct param_set sets[PS_COUNT];
    unsigned poc;
    unsigned poc_bits, address_bits, extra_bits;
    bool separate_planes, dependent, output_flag, pps_valid;
};

struct picture {
    bool vcl, key, recovery, changed, incompatible;
    unsigned present_sets;
};

struct picture video_scan(struct video *v, const uint8_t *data, size_t len, bool repair_hevc);
bool video_ready(const struct video *v);
size_t video_prefix(const struct video *v, unsigned present, uint8_t out[PS_CAP * PS_COUNT]);
size_t video_hevc_fix(struct video *v, const uint8_t *data, size_t len,
                      uint8_t *out, size_t cap, uint8_t *scratch);
#endif
