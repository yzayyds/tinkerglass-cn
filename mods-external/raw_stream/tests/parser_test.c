/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "annexb.h"
#include "mpegts.h"

#include <assert.h>
#include <string.h>

#define TS_PACKET_BYTES 188u
#define CLOCK_MASK ((UINT64_C(1) << 33) - 1)

static void check_annexb(void) {
    const uint8_t avc[] = {
        0, 0, 1, 0x67, 0x42, 0, 0x1e, 0xf4, 0xf2,
        0, 0, 0, 1, 0x68, 0xce, 0x3c, 0x80,
        0, 0, 1, 0x65, 0x88,
    };
    const uint8_t hevc[] = {0, 0, 0, 1, 0x40, 1, 0x80};
    const uint8_t incomplete[] = {0, 0, 0, 1, 0, 0, 1};
    const uint8_t truncated_sei[] = {0, 0, 1, 6, 6, 8, 0xff};
    const uint8_t prefix_expected[] = {
        0, 0, 0, 1, 0x67, 0x42, 0, 0x1e, 0xf4, 0xf2,
        0, 0, 0, 1, 0x68, 0xce, 0x3c, 0x80,
    };
    uint8_t prefix[PS_CAP * PS_COUNT];
    struct video video = {0};
    struct picture result = video_scan(&video, incomplete, sizeof incomplete, false);
    assert(!result.vcl && !result.changed && !video_ready(&video));

    result = video_scan(&video, avc, sizeof avc, false);
    assert(result.changed && result.vcl && result.key && video.codec == AVC);
    assert(video_ready(&video));
    assert(video_prefix(&video, 0, prefix) == sizeof prefix_expected);
    assert(memcmp(prefix, prefix_expected, sizeof prefix_expected) == 0);
    result = video_scan(&video, avc, sizeof avc, false);
    assert(!result.changed && result.key);
    result = video_scan(&video, truncated_sei, sizeof truncated_sei, false);
    assert(!result.vcl && !result.recovery && !result.changed);

    uint8_t oversized[PS_CAP + 1];
    memset(oversized, 0xff, sizeof oversized);
    memcpy(oversized, avc, 5);
    result = video_scan(&video, oversized, sizeof oversized, false);
    assert(!result.changed && video_ready(&video));
    assert(video_prefix(&video, 0, prefix) == sizeof prefix_expected);
    assert(memcmp(prefix, prefix_expected, sizeof prefix_expected) == 0);

    result = video_scan(&video, hevc, sizeof hevc, false);
    assert(result.changed && video.codec == HEVC && !video_ready(&video));
    assert(video_prefix(&video, 0, prefix) == sizeof hevc);
    assert(memcmp(prefix, hevc, sizeof hevc) == 0);
}

static void check_hevc_rewrite(void) {
    const uint8_t p_slice[] = {0, 0, 0, 1, 0x02, 1, 0xd5, 0x40};
    const uint8_t expected[] = {0, 0, 0, 1, 0x02, 1, 0xd0, 0xc0};
    const uint8_t b_slice[] = {0, 0, 0, 1, 0x02, 1, 0xe1, 0x80};
    const uint8_t enhancement[] = {0, 0, 0, 1, 0x02, 2, 0xd5, 0x40};
    struct video video = {.codec = HEVC, .poc_bits = 4, .pps_valid = true};
    uint8_t output[16], scratch[sizeof p_slice];

    assert(video_hevc_fix(&video, p_slice, sizeof p_slice, output, 7, scratch) == 0);
    assert(video.poc == 0);
    assert(video_hevc_fix(&video, p_slice, sizeof p_slice, output, sizeof output, scratch) == sizeof expected);
    assert(video.poc == 1 && memcmp(output, expected, sizeof expected) == 0);
    assert(video_hevc_fix(&video, b_slice, sizeof b_slice, output, sizeof output, scratch) == 0);
    assert(video_hevc_fix(&video, enhancement, sizeof enhancement, output, sizeof output, scratch) == 0);
    assert(video.poc == 1);
}

static void check_duplicate_hevc_slice_group(void) {
    uint8_t input[] = {
        0,0,1, 0x02,1,0x80,0xaa,
        0,0,1, 0x02,1,0x01,0xbb,
        0,0,1, 0x46,1,0x30,
        0,0,1, 0x02,1,0x01,0xbb,
        0,0,1, 0x46,1,0x30,
    };
    const uint8_t expected[] = {
        0,0,0,1, 0x02,1,0x80,0xaa,
        0,0,0,1, 0x02,1,0x01,0xbb,
        0,0,0,1, 0x46,1,0x30,
    };
    struct video v = {.codec = HEVC};
    uint8_t out[128];
    assert(video_hevc_fix(&v, input, sizeof input, out, sizeof out, NULL) == sizeof expected);
    assert(!memcmp(out, expected, sizeof expected));
    /* A genuinely different partial picture must not be discarded. */
    input[26] ^= 1;
    assert(video_hevc_fix(&v, input, sizeof input, out, sizeof out, NULL) == 0);
}

static unsigned packet_pid(const uint8_t *packet) {
    return ((packet[1] & 0x1f) << 8) | packet[2];
}

static uint64_t pes_time(const uint8_t *field) {
    assert((field[0] & field[2] & field[4] & 1) == 1);
    return ((uint64_t)(field[0] & 14) << 29) | ((uint64_t)field[1] << 22) |
           ((uint64_t)(field[2] & 0xfe) << 14) | ((uint64_t)field[3] << 7) | (field[4] >> 1);
}

static uint64_t pcr_base(const uint8_t *field) {
    assert((field[4] & 0x7f) == 0x7e && field[5] == 0);
    return ((uint64_t)field[0] << 25) | ((uint64_t)field[1] << 17) |
           ((uint64_t)field[2] << 9) | ((uint64_t)field[3] << 1) | (field[4] >> 7);
}

static void check_tables(void) {
    uint8_t tables[2 * TS_PACKET_BYTES];
    struct mpegts mux = {.pat_cc = 15, .pmt_cc = 15};
    assert(ts_tables(&mux, AVC, tables) == sizeof tables);
    const uint8_t *pmt = tables + TS_PACKET_BYTES;
    assert(tables[0] == 0x47 && packet_pid(tables) == 0);
    assert(pmt[0] == 0x47 && packet_pid(pmt) == 0x1000);
    assert((tables[3] & 15) == 15 && (pmt[3] & 15) == 15);
    assert(tables[4] == 0 && tables[5] == 0 && pmt[4] == 0 && pmt[5] == 2);
    assert(pmt[17] == 0x1b);
    assert(ts_tables(&mux, HEVC, tables) == sizeof tables);
    assert((tables[3] & 15) == 0 && (pmt[3] & 15) == 0);
    assert(pmt[17] == 0x24);
}

static void check_picture(size_t len, size_t prefix_len, bool key) {
    const uint8_t prefix[] = {0, 0, 0, 1, 0x65};
    uint8_t picture[342];
    for (size_t i = 0; i < len; i++) picture[i] = (uint8_t)i;
    const uint64_t pts = (UINT64_C(1) << 33) + 123;
    uint8_t output[TS_CAPACITY(sizeof picture + sizeof prefix)];
    uint8_t payload[sizeof picture + sizeof prefix + 19];
    struct mpegts mux = {.video_cc = 15};
    size_t size = ts_picture(&mux, pts, key, prefix, prefix_len, picture, len, output);
    assert(size && size <= sizeof output && size % TS_PACKET_BYTES == 0);

    size_t used = 0;
    for (size_t pos = 0; pos < size; pos += TS_PACKET_BYTES) {
        const uint8_t *packet = output + pos;
        assert(packet[0] == 0x47 && packet_pid(packet) == 0x100);
        assert((packet[3] & 15) == ((15 + pos / TS_PACKET_BYTES) & 15));
        assert(((packet[1] & 0x40) != 0) == (pos == 0));
        unsigned mode = (packet[3] >> 4) & 3;
        assert(mode == 1 || mode == 3);
        size_t offset = mode == 3 ? 5u + packet[4] : 4u;
        assert(offset < TS_PACKET_BYTES);
        if (!pos) {
            assert(offset >= 12 && (packet[5] & 0x10));
            assert(((packet[5] & 0x40) != 0) == key);
            assert(pcr_base(packet + 6) == ((pts - 3600) & CLOCK_MASK));
        }
        size_t count = TS_PACKET_BYTES - offset;
        assert(count <= sizeof payload - used);
        memcpy(payload + used, packet + offset, count);
        used += count;
    }

    assert(used == 19 + prefix_len + len);
    assert(memcmp(payload, "\x00\x00\x01\xe0", 4) == 0);
    assert((payload[9] >> 4) == 3 && (payload[14] >> 4) == 1);
    assert(pes_time(payload + 9) == (pts & CLOCK_MASK));
    assert(pes_time(payload + 14) == (pts & CLOCK_MASK));
    assert(memcmp(payload + 19, prefix, prefix_len) == 0);
    assert(memcmp(payload + 19 + prefix_len, picture, len) == 0);
}

int main(void) {
    check_annexb();
    check_hevc_rewrite();
    check_duplicate_hevc_slice_group();
    check_tables();
    /* One byte short of, exactly at, and one byte over the first two packet boundaries. */
    const size_t sizes[] = {0, 156, 157, 158, 340, 341, 342};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) check_picture(sizes[i], 0, false);
    check_picture(153, 5, true);
}
