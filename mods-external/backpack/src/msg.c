// SPDX-License-Identifier: AGPL-3.0-or-later
/* MSP v2 packets: $ X < flags function:16 size:16 payload crc8. */
#include <string.h>

#include "msg.h"

/* ExpressLRS's VTx table: index = band * 8 + channel */
static const char BAND[] = "ABEFRL";
static const uint16_t MHZ[6][8] = {
    { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 },
    { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 },
    { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 },
    { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 },
    { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 },
    { 5333, 5373, 5413, 5453, 5493, 5533, 5573, 5613 },
};

char msg_band_of(int mhz, int *channel) {
    static const int order[] = { 4, 3, 0, 1, 2, 5 };       /* Raceband first: the same frequency is in two bands */
    for (int k = 0; k < 6; k++)
        for (int c = 0; c < 8; c++)
            if (MHZ[order[k]][c] == mhz) { if (channel) *channel = c; return BAND[order[k]]; }
    return 0;
}

static uint8_t crc8_d5(const uint8_t *p, size_t n) {
    uint8_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int b = 0; b < 8; b++) c = c & 0x80 ? (uint8_t)(c << 1) ^ 0xd5 : (uint8_t)(c << 1);
    }
    return c;
}

static msg_t_ decode(const uint8_t *p, size_t size) {
    msg_t_ m = { .kind = MSG_OTHER, .function = (uint16_t)(p[4] | p[5] << 8) };
    const uint8_t *d = p + 8;
    const int command = p[2] == '<';
    if (command && (m.function == MSP_SET_VTX_CONFIG || m.function == MSP_SET_CHANNEL_INDEX) && size >= 1) {
        const int v = m.function == MSP_SET_VTX_CONFIG && size >= 2 ? d[0] | d[1] << 8 : d[0];
        if (v < 48) {
            m.band = BAND[v / 8];
            m.channel = v % 8;
            m.mhz = MHZ[v / 8][v % 8];
        } else if (v >= 4900 && v <= 6100) {
            m.mhz = v;
            m.band = msg_band_of(v, &m.channel);
        } else return m;
        m.kind = MSG_CHANNEL;
    } else if (command && m.function == MSP_RECORDING_STATE && size >= 1) {
        m.kind = MSG_RECORD;
        m.record = d[0] != 0;
        m.delay_s = size >= 3 ? d[1] | d[2] << 8 : 0;
    } else if (command && m.function == MSP_ELRS_SET_HEAD_TRACKING && size >= 1) {
        m.kind = MSG_HEAD_TRACKING;
        m.enabled = d[0] != 0;
    } else if (command && m.function == MSP_ELRS_SET_OSD && size >= 1) {
        if (d[0] == MSP_OSD_WRITE && size >= 4) {
            m.row = d[1];
            m.col = d[2];
            const size_t len = size - 4;
            memcpy(m.text, d + 4, len < MSG_TEXT_MAX ? len : MSG_TEXT_MAX);
        } else if (d[0] != MSP_OSD_CLEAR && d[0] != MSP_OSD_DRAW) return m;
        m.kind = MSG_OSD;
        m.op = d[0];
    }
    return m;
}

int msg_feed(msg_stream_t *s, uint8_t byte, msg_t_ *out) {
    s->buf[s->n++] = byte;
    const uint8_t *p = s->buf;
    const int bad = (s->n == 1 && p[0] != '$') || (s->n == 2 && p[1] != 'X') || (s->n == 3 && p[2] != '<' && p[2] != '>') ||
                    (s->n == 8 && (size_t)(p[6] | p[7] << 8) > MSG_PAYLOAD_MAX);
    if (bad) {
        s->n = 0;
        if (byte == '$') s->buf[s->n++] = byte;      /* a packet may begin right where another broke off */
        return 0;
    }
    if (s->n < 9) return 0;
    const size_t size = (size_t)(p[6] | p[7] << 8);
    if (s->n < 9 + size) return 0;
    s->n = 0;
    if (crc8_d5(p + 3, 5 + size) != p[8 + size]) return 0;
    *out = decode(p, size);
    return 1;
}

size_t msg_command(uint8_t *out, uint16_t function, const uint8_t *payload, size_t n) {
    out[0] = '$';
    out[1] = 'X';
    out[2] = '<';
    out[3] = 0;
    out[4] = (uint8_t)function;
    out[5] = (uint8_t)(function >> 8);
    out[6] = (uint8_t)n;
    out[7] = (uint8_t)(n >> 8);
    memcpy(out + 8, payload, n);
    out[8 + n] = crc8_d5(out + 3, 5 + n);
    return 9 + n;
}

int msg_same(const msg_t_ *a, const msg_t_ *b) {
    return a->kind == b->kind && a->mhz == b->mhz && a->record == b->record && a->delay_s == b->delay_s &&
           a->enabled == b->enabled;
}
