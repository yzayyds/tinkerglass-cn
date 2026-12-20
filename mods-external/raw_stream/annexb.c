/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Adapted from OpenG3 desktop/openg3-core/src/h264.rs.
 * Copyright (C) 2026 OpenG3 contributors
 */
#include "annexb.h"

#include <string.h>

struct nal_iterator {
    const uint8_t *data;
    size_t len, pos;
};

static size_t start_code(const uint8_t *p, size_t len, size_t from) {
    for (; from + 2 < len; from++) {
        if (!p[from] && !p[from + 1] && p[from + 2] == 1) return from;
    }
    return len;
}

static bool next_nal(struct nal_iterator *i, const uint8_t **nal, size_t *len) {
    const uint8_t *p = i->data;
    while (i->pos < i->len) {
        size_t first = start_code(p, i->len, i->pos);
        if (first == i->len) break;
        first += 3;
        size_t end = start_code(p, i->len, first);
        i->pos = end;
        while (end > first && !p[end - 1]) end--;
        if (end > first) {
            *nal = p + first;
            *len = end - first;
            return true;
        }
    }
    return false;
}

static size_t unescape(uint8_t *out, const uint8_t *p, size_t len) {
    size_t used = 0;
    unsigned zeros = 0;
    for (size_t i = 0; i < len; i++) {
        if (zeros >= 2 && p[i] == 3) {
            zeros = 0;
            continue;
        }
        out[used++] = p[i];
        zeros = p[i] == 0 ? zeros + 1 : 0;
    }
    return used;
}

struct bits {
    const uint8_t *data;
    size_t len, pos;
    bool invalid;
};

static unsigned read_bits(struct bits *b, unsigned n) {
    if (n > 32 || b->pos + n > b->len * 8) {
        b->invalid = true;
        return 0;
    }
    unsigned value = 0;
    while (n--) {
        value = (value << 1) | ((b->data[b->pos / 8] >> (7 - b->pos % 8)) & 1);
        b->pos++;
    }
    return value;
}

static unsigned ue(struct bits *b) {
    unsigned zero = 0;
    while (!read_bits(b, 1)) {
        if (b->invalid || ++zero == 31) {
            b->invalid = true;
            return 0;
        }
    }
    return (1u << zero) - 1 + read_bits(b, zero);
}

static void scaling_lists(struct bits *b, unsigned chroma) {
    for (unsigned list = 0; list < (chroma == 3 ? 12u : 8u); list++) {
        if (!read_bits(b, 1)) continue;
        unsigned last = 8, next = 8;
        for (unsigned j = 0; j < (list < 6 ? 16u : 64u); j++) {
            if (next) {
                unsigned u = ue(b);
                unsigned delta = u & 1 ? (u + 1) / 2 : 0u - u / 2;
                next = (last + delta) & 255;
            }
            if (next) last = next;
        }
    }
}

static uint64_t avc_area(struct bits b) {
    unsigned profile = read_bits(&b, 8), chroma = 1;
    bool separate = false;
    read_bits(&b, 16);
    ue(&b); /* sps id */
    if (profile != 66 && profile != 77 && profile != 88) {
        chroma = ue(&b);
        if (chroma > 3) return 0;
        separate = chroma == 3 && read_bits(&b, 1);
        ue(&b);
        ue(&b);
        read_bits(&b, 1);
        if (read_bits(&b, 1)) scaling_lists(&b, chroma);
    }
    if (separate) chroma = 0;
    ue(&b); /* frame_num bits */
    unsigned picture_order_type = ue(&b);
    if (!picture_order_type) ue(&b);
    if (picture_order_type == 1) {
        read_bits(&b, 1);
        ue(&b);
        ue(&b);
        unsigned count = ue(&b);
        if (count > 255) return 0;
        while (count--) ue(&b);
    }
    if (picture_order_type > 2) return 0;
    ue(&b);
    read_bits(&b, 1);
    uint64_t w = ((uint64_t)ue(&b) + 1) * 16;
    uint64_t h = ((uint64_t)ue(&b) + 1) * 16;
    unsigned frame_only = read_bits(&b, 1);
    if (!frame_only) read_bits(&b, 1);
    h *= 2 - frame_only;
    read_bits(&b, 1);
    if (read_bits(&b, 1)) {
        uint64_t left = ue(&b), right = ue(&b), top = ue(&b), bottom = ue(&b);
        uint64_t dx = (left + right) * (chroma == 1 || chroma == 2 ? 2 : 1);
        uint64_t dy = (top + bottom) * (chroma == 1 ? 2 : 1) * (2 - frame_only);
        if (dx >= w || dy >= h) return 0;
        w -= dx;
        h -= dy;
    }
    return !b.invalid && w <= 16384 && h <= 16384 ? w * h : 0;
}

static void hevc_sps(struct video *v, struct bits b) {
    read_bits(&b, 4);
    unsigned layers = read_bits(&b, 3);
    read_bits(&b, 1);
    read_bits(&b, 32);
    read_bits(&b, 32);
    read_bits(&b, 32);
    unsigned flags[7];
    for (unsigned i = 0; i < layers; i++) flags[i] = read_bits(&b, 2);
    if (layers) read_bits(&b, (8 - layers) * 2);
    for (unsigned i = 0; i < layers; i++) {
        if (flags[i] & 2) {
            read_bits(&b, 32);
            read_bits(&b, 32);
            read_bits(&b, 24);
        }
        if (flags[i] & 1) read_bits(&b, 8);
    }
    ue(&b); /* sps id */
    unsigned chroma = ue(&b);
    bool planes = chroma == 3 && read_bits(&b, 1);
    unsigned w = ue(&b), h = ue(&b);
    if (chroma > 3 || !w || !h || w > 16384 || h > 16384) return;
    unsigned visible_w = w, visible_h = h;
    if (read_bits(&b, 1)) {
        uint64_t left = ue(&b), right = ue(&b), top = ue(&b), bottom = ue(&b);
        uint64_t dx = (left + right) * (chroma == 1 || chroma == 2 ? 2 : 1);
        uint64_t dy = (top + bottom) * (chroma == 1 ? 2 : 1);
        if (dx >= w || dy >= h) return;
        visible_w -= (unsigned)dx;
        visible_h -= (unsigned)dy;
    }
    if (b.invalid) return;
    v->area = (uint64_t)visible_w * visible_h;

    ue(&b);
    ue(&b);
    unsigned poc = ue(&b);
    bool ordering_all = read_bits(&b, 1);
    for (unsigned i = ordering_all ? 0 : layers; i <= layers; i++) {
        ue(&b);
        ue(&b);
        ue(&b);
    }
    unsigned min_cb = ue(&b), cb_delta = ue(&b);
    if (b.invalid || poc > 12 || min_cb > 3 || cb_delta > 3 || min_cb + cb_delta > 3) return;
    unsigned ctb = 1u << (min_cb + cb_delta + 3);
    unsigned last = ((w + ctb - 1) / ctb) * ((h + ctb - 1) / ctb) - 1;
    unsigned address = 0;
    for (; last; last >>= 1) address++;
    v->poc_bits = poc + 4;
    v->address_bits = address;
    v->separate_planes = planes;
}

/* Observed on the ZV902 01.00.1600 native decoder input. DJI changes
 * only timing in these two 1080p headers shortly after its initial IDR.
 * Use the identical final sequence timing from the start to preserve
 * reference state in conventional HEVC decoders. Match the whole NAL. */
static bool normalize_hevc_timing(const uint8_t **n, size_t *len) {
    static const uint8_t vps_old[] =
        "\x40\x01\x0c\x01\xff\xff\x21\x60\x00\x00\x03\x00\x00\x03\x00\x00\x03\x00\x00\x03"
        "\x00\x96\xac\x0c\x00\x00\x03\x00\x04\x00\x00\x03\x00\xc9\x40";
    static const uint8_t vps_new[] =
        "\x40\x01\x0c\x01\xff\xff\x21\x60\x00\x00\x03\x00\x00\x03\x00\x00\x03\x00\x00\x03"
        "\x00\x96\xac\x0c\x00\x00\x03\x00\x04\x00\x00\x03\x00\xf1\x40";
    static const uint8_t sps_old[] =
        "\x42\x01\x01\x21\x60\x00\x00\x03\x00\x00\x03\x00\x00\x03\x00\x00\x03\x00\x96\xa0"
        "\x03\xc0\x80\x10\xe7\xf9\x6b\xbb\x72\x6b\xb1\x35\x01\x01\x01\x00\x80";
    static const uint8_t sps_new[] =
        "\x42\x01\x01\x21\x60\x00\x00\x03\x00\x00\x03\x00\x00\x03\x00\x00\x03\x00\x96\xa0"
        "\x03\xc0\x80\x10\xe7\xf9\x6b\xbb\x72\x6b\xb1\x35\x01\x01\x01\x04\x00\x00\x03\x00\x04\x00\x00\x03\x00\xf0\x20";
    if (*len == sizeof vps_old - 1 && !memcmp(*n, vps_old, *len)) {
        *n = vps_new;
        *len = sizeof vps_new - 1;
        return true;
    }
    if (*len == sizeof sps_old - 1 && !memcmp(*n, sps_old, *len)) {
        *n = sps_new;
        *len = sizeof sps_new - 1;
        return true;
    }
    return false;
}

static void store_set(struct video *v, unsigned index, const uint8_t *n,
                      size_t len, struct picture *result, bool repair_hevc) {
    struct param_set *ps = &v->sets[index];
    if (repair_hevc && v->codec == HEVC && index < 2)
        normalize_hevc_timing(&n, &len);
    if (len + 4 > sizeof(ps->data)) return;
    result->present_sets |= 1u << index;
    if (ps->len == len + 4 && !memcmp(ps->data + 4, n, len)) return;
    /* Changing AVC level alone preserves the picture syntax. */
    bool level_only = v->codec == AVC && index == 1 && len >= 4 &&
        ps->len == len + 4 && !memcmp(ps->data + 4, n, 3) &&
        !memcmp(ps->data + 8, n + 4, len - 4);
    /* DJI changes the chroma QP offsets in its PPS in-band. The decoder
     * needs that update with the next picture, without a TCP reconnect. */
    bool pps_update = repair_hevc && v->codec == HEVC && index == 2 && ps->len;
    result->incompatible |= !level_only && !pps_update;
    memcpy(ps->data, "\x00\x00\x00\x01", 4);
    memcpy(ps->data + 4, n, len);
    ps->len = (unsigned)len + 4;
    result->changed = true;

    uint8_t rbsp[PS_CAP];
    if (v->codec == AVC && index == 1) {
        struct bits b = {rbsp, unescape(rbsp, n + 1, len - 1), 0, false};
        v->area = avc_area(b);
    } else if (v->codec == HEVC && index == 1) {
        struct bits b = {rbsp, unescape(rbsp, n + 2, len - 2), 0, false};
        v->poc_bits = 0;
        v->area = 0;
        hevc_sps(v, b);
    } else if (v->codec == HEVC && index == 2) {
        struct bits b = {rbsp, unescape(rbsp, n + 2, len - 2), 0, false};
        ue(&b);
        ue(&b);
        v->dependent = read_bits(&b, 1);
        v->output_flag = read_bits(&b, 1);
        v->extra_bits = read_bits(&b, 3);
        v->pps_valid = !b.invalid;
        if (!v->pps_valid) result->incompatible = true;
    }
}

static bool avc_recovery_point(const uint8_t *n, size_t len) {
    uint8_t rbsp[PS_CAP];
    if (len <= 1 || len - 1 > sizeof rbsp) return false;
    size_t end = unescape(rbsp, n + 1, len - 1);
    for (size_t pos = 0; pos + 1 < end; ) {
        unsigned type = 0, size = 0;
        while (pos < end && rbsp[pos] == 255) { type += 255; pos++; }
        if (pos == end) return false;
        type += rbsp[pos++];
        while (pos < end && rbsp[pos] == 255) { size += 255; pos++; }
        if (pos == end) return false;
        size += rbsp[pos++];
        if (size > end - pos) return false;
        if (type == 6 && size) {
            struct bits b = {rbsp + pos, size, 0, false};
            ue(&b);
            read_bits(&b, 4);
            if (!b.invalid) return true;
        }
        pos += size;
    }
    return false;
}

struct picture video_scan(struct video *v, const uint8_t *data, size_t len, bool repair_hevc) {
    struct picture result = {0};
    struct nal_iterator it = {data, len, 0};
    const uint8_t *n;
    size_t extent;
    while (next_nal(&it, &n, &extent)) {
        unsigned avc = n[0] & 31, hevc = n[0] >> 1;
        bool base_hevc = extent > 2 && !(n[0] & 0x81) && n[1] >= 1 && n[1] <= 7;
        enum codec detected = UNKNOWN;
        if (base_hevc && n[1] == 1 && (hevc == 32 || hevc == 33)) detected = HEVC;
        else if (extent > 3 && (n[0] & 0x9f) == 7 && n[1] >= 44) detected = AVC;
        if (detected != UNKNOWN && detected != v->codec) {
            memset(v, 0, sizeof(*v));
            v->codec = detected;
            result.changed = true;
            result.incompatible = true;
            result.present_sets = 0;
        }
        if (v->codec == AVC) {
            if (avc == 7 || avc == 8) store_set(v, avc - 6, n, extent, &result, false);
            if (!result.vcl && avc == 6 && avc_recovery_point(n, extent)) result.recovery = true;
            if (!result.vcl && avc >= 1 && avc <= 5) {
                result.vcl = true;
                result.key = avc == 5;
            }
        } else if (v->codec == HEVC && base_hevc) {
            if (hevc >= 32 && hevc <= 34) store_set(v, hevc - 32, n, extent, &result, repair_hevc);
            if (!result.vcl && hevc <= 31) {
                result.vcl = true;
                result.key = hevc >= 16 && hevc <= 21;
            }
        }
    }
    return result;
}

bool video_ready(const struct video *v) {
    return v->codec != UNKNOWN && v->sets[1].len && v->sets[2].len &&
           (v->codec == AVC || v->sets[0].len);
}

size_t video_prefix(const struct video *v, unsigned present, uint8_t out[PS_CAP * PS_COUNT]) {
    size_t used = 0;
    for (unsigned i = 0; i < PS_COUNT; i++) {
        if (present & (1u << i)) continue;
        memcpy(out + used, v->sets[i].data, v->sets[i].len);
        used += v->sets[i].len;
    }
    return used;
}

/* A native callback can contain a complete picture, its AUD, then a
 * second copy of the last slices of that same picture. Standard readers
 * see the second group as a new picture with its first slice missing.
 * Discard a trailing group only when every VCL NAL matches a slice
 * already present in the preceding complete picture byte for byte. */
static size_t hevc_unique_length(const uint8_t *data, size_t len) {
    enum { MAX_SLICES = 64 };
    const uint8_t *slices[MAX_SLICES];
    size_t sizes[MAX_SLICES];
    unsigned count = 0;
    bool complete = false, duplicate = false;
    size_t cut = 0;
    struct nal_iterator it = {data, len, 0};
    const uint8_t *n;
    size_t extent;
    unsigned last_type = 64;
    while (next_nal(&it, &n, &extent)) {
        unsigned type = n[0] >> 1;
        last_type = type;
        if (!cut) {
            if (type <= 31 && extent > 2) {
                if (n[2] & 0x80) {
                    if (complete) return len;
                    complete = true;
                }
                if (count == MAX_SLICES) return len;
                slices[count] = n;
                sizes[count++] = extent;
            } else if (type == 35 && complete) {
                cut = (size_t)(n - data) + extent;
            }
        } else if (type <= 31) {
            if (extent <= 2 || n[2] & 0x80) return len;
            unsigned i = 0;
            while (i < count && (sizes[i] != extent || memcmp(slices[i], n, extent))) i++;
            if (i == count) return len;
            duplicate = true;
        } else if (type != 35 && type != 39 && type != 40) {
            return len;
        }
    }
    return duplicate && last_type == 35 ? cut : len;
}

/* The OpenG3 correction is opt-in: DJI's low-delay HEVC references the
 * previous picture even when the incoming picture-order count skips. */
size_t video_hevc_fix(struct video *v, const uint8_t *data, size_t len,
                      uint8_t *out, size_t cap, uint8_t *scratch) {
    if (v->codec != HEVC) return 0;
    bool fix_poc = v->poc_bits && v->pps_valid;
    size_t unique = hevc_unique_length(data, len);
    bool changed = unique != len;
    len = unique;
    struct nal_iterator it = {data, len, 0};
    const uint8_t *n;
    size_t extent, used = 0;
    unsigned poc = v->poc;
    while (next_nal(&it, &n, &extent)) {
        unsigned type = n[0] >> 1;
        if (type == 32 || type == 33)
            changed |= normalize_hevc_timing(&n, &extent);
        size_t raw_len = 0;
        bool rewrite = false;
        if (fix_poc && extent > 3 && type <= 21 && !(n[0] & 1) && n[1] == 1) {
            raw_len = unescape(scratch, n + 2, extent - 2);
            struct bits b = {scratch, raw_len, 0, false};
            bool first = read_bits(&b, 1);
            if (type >= 16) read_bits(&b, 1);
            if (type == 19 || type == 20) {
                if (first) poc = 0;
            } else {
                ue(&b);
                bool dependent = !first && v->dependent && read_bits(&b, 1);
                if (!first) read_bits(&b, v->address_bits);
                if (!dependent) {
                    read_bits(&b, v->extra_bits);
                    unsigned slice_type = ue(&b);
                    if (v->output_flag) read_bits(&b, 1);
                    if (v->separate_planes) read_bits(&b, 2);
                    size_t pos = b.pos;
                    unsigned old_poc = read_bits(&b, v->poc_bits);
                    if (b.invalid || slice_type == 0) return 0;
                    if (first) poc = (poc + 1) & ((1u << v->poc_bits) - 1);
                    if (poc != old_poc) {
                        for (unsigned i = 0; i < v->poc_bits; i++, pos++) {
                            unsigned mask = 0x80u >> (pos % 8);
                            unsigned bit = (poc >> (v->poc_bits - 1 - i)) & 1;
                            scratch[pos / 8] = (uint8_t)((scratch[pos / 8] & ~mask) | (bit ? mask : 0));
                        }
                        rewrite = changed = true;
                    }
                }
            }
        }
        if (cap - used < 4) return 0;
        memcpy(out + used, "\x00\x00\x00\x01", 4);
        used += 4;
        if (!rewrite) {
            if (cap - used < extent) return 0;
            memcpy(out + used, n, extent);
            used += extent;
            continue;
        }
        if (cap - used < 2) return 0;
        out[used++] = n[0];
        out[used++] = n[1];
        unsigned zeros = 0;
        for (size_t i = 0; i < raw_len; i++) {
            if (cap - used < 2) return 0;
            uint8_t byte = scratch[i];
            if (zeros >= 2 && byte <= 3) {
                out[used++] = 3;
                zeros = 0;
            }
            out[used++] = byte;
            zeros = byte ? 0 : zeros + 1;
        }
    }
    v->poc = poc;
    return changed ? used : 0;
}
