/* SPDX-License-Identifier: AGPL-3.0-or-later
 * MPEG-TS packetizer adapted from OpenG3 desktop/openg3-core/src/ts.rs.
 * Copyright (C) 2026 OpenG3 contributors
 */
#include "mpegts.h"

#include <string.h>

#define TS_PACKET 188
#define VIDEO_PID 0x100
#define TABLE_PID 0x1000
#define TS_MASK ((1ull << 33) - 1)

static void packet_header(uint8_t *pkt, unsigned pid, bool first, unsigned flags,
                          uint8_t cc) {
    pkt[0] = 0x47;
    pkt[1] = (uint8_t)((pid >> 8) | (first ? 0x40 : 0));
    pkt[2] = (uint8_t)pid;
    pkt[3] = (uint8_t)(flags | (cc & 15));
}

static void section(uint8_t *pkt, unsigned pid, uint8_t cc,
                    const uint8_t *data, size_t len) {
    memset(pkt, 0xff, TS_PACKET);
    packet_header(pkt, pid, true, 0x10, cc);
    pkt[4] = 0;
    memcpy(pkt + 5, data, len);
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i] << 24;
        for (unsigned bit = 0; bit < 8; bit++)
            crc = (crc << 1) ^ (crc & 0x80000000u ? 0x04c11db7u : 0);
    }
    for (unsigned i = 0; i < 4; i++) pkt[5 + len + i] = (uint8_t)(crc >> (24 - 8 * i));
}

size_t ts_tables(struct mpegts *mux, enum codec codec, uint8_t out[376]) {
    const uint8_t pat[] = {0, 0xb0, 13, 0, 1, 0xc1, 0, 0, 0, 1,
                           0xe0 | (TABLE_PID >> 8), (uint8_t)TABLE_PID};
    const uint8_t pmt[] = {2, 0xb0, 18, 0, 1, 0xc1, 0, 0,
                           0xe0 | (VIDEO_PID >> 8), (uint8_t)VIDEO_PID, 0xf0, 0,
                           codec == AVC ? 0x1b : 0x24,
                           0xe0 | (VIDEO_PID >> 8), (uint8_t)VIDEO_PID, 0xf0, 0};
    section(out, 0, mux->pat_cc++, pat, sizeof pat);
    section(out + TS_PACKET, TABLE_PID, mux->pmt_cc++, pmt, sizeof pmt);
    return 2 * TS_PACKET;
}

static void timestamp(uint8_t out[5], unsigned tag, uint64_t value) {
    out[0] = (uint8_t)(tag | ((value >> 29) & 14) | 1);
    out[1] = (uint8_t)(value >> 22);
    out[2] = (uint8_t)(((value >> 14) & 0xfe) | 1);
    out[3] = (uint8_t)(value >> 7);
    out[4] = (uint8_t)((value << 1) | 1);
}

size_t ts_picture(struct mpegts *mux, uint64_t pts, bool key,
                  const uint8_t *prefix, size_t prefix_len, const uint8_t *picture,
                  size_t len, uint8_t *out) {
    uint8_t pes[19] = {0, 0, 1, 0xe0, 0, 0, 0x80, 0xc0, 10};
    timestamp(pes + 9, 0x30, pts & TS_MASK);
    timestamp(pes + 14, 0x10, pts & TS_MASK);
    const uint8_t *sources[] = {pes, prefix, picture};
    size_t sizes[] = {sizeof pes, prefix_len, len};
    size_t sent = 0, rest = sizeof pes + prefix_len + len, offset = 0;
    unsigned src = 0;
    while (rest) {
        uint8_t *p = out + sent;
        bool first = sent == 0;
        unsigned room = first ? 176 : 184;
        size_t take = rest < room ? rest : room;
        size_t payload = TS_PACKET - take;
        packet_header(p, VIDEO_PID, first, payload > 4 ? 0x30 : 0x10, mux->video_cc++);
        if (payload > 4) {
            memset(p + 4, 0xff, payload - 4);
            p[4] = (uint8_t)(payload - 5);
            if (payload > 5) p[5] = first ? 0x10 | (key ? 0x40 : 0) : 0;
        }
        if (first) {
            uint64_t pcr = (pts - 3600) & TS_MASK;
            p[6] = (uint8_t)(pcr >> 25);
            p[7] = (uint8_t)(pcr >> 17);
            p[8] = (uint8_t)(pcr >> 9);
            p[9] = (uint8_t)(pcr >> 1);
            p[10] = (uint8_t)((pcr << 7) | 0x7e);
            p[11] = 0;
        }
        rest -= take;
        while (take) {
            if (sizes[src] == offset) {
                offset = 0;
                src++;
                continue;
            }
            size_t count = sizes[src] - offset;
            if (count > take) count = take;
            memcpy(p + payload, sources[src] + offset, count);
            payload += count;
            offset += count;
            take -= count;
        }
        sent += TS_PACKET;
    }
    return sent;
}
