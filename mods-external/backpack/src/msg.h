// SPDX-License-Identifier: AGPL-3.0-or-later
/* What an ExpressLRS TX backpack sends its receivers: MSP v2 packets, one in each ESP-NOW frame. */
#ifndef BACKPACK_MSG_H
#define BACKPACK_MSG_H
#include <stddef.h>
#include <stdint.h>

/* MSP functions of the ExpressLRS backpack */
#define MSP_SET_VTX_CONFIG 0x0059
#define MSP_SET_CHANNEL_INDEX 0x0301
#define MSP_RECORDING_STATE 0x0305
#define MSP_ELRS_REQU_VTX_PKT 0x000b    /* to the radio: send again what you keep (VTx, head tracking) */
#define MSP_ELRS_SET_HEAD_TRACKING 0x030d
#define MSP_ELRS_SET_PTR 0x0383          /* to the radio: pan, roll, tilt */
#define MSP_ELRS_SET_OSD 0x00b6         /* MSP DisplayPort's subcommands */
#define MSP_OSD_CLEAR 2
#define MSP_OSD_WRITE 3                 /* row, column, attribute, text */
#define MSP_OSD_DRAW 4
#define MSG_TEXT_MAX 50                 /* a row of the OSD */

typedef enum { MSG_NONE = 0, MSG_CHANNEL, MSG_RECORD, MSG_OSD, MSG_HEAD_TRACKING, MSG_OTHER } msg_kind_t;

typedef struct {
    msg_kind_t kind;
    uint16_t function;
    char band;          /* MSG_CHANNEL: 'A' 'B' 'E' 'F' 'R' 'L', or 0 when the radio sent a frequency of no band */
    int channel;        /* 0..7 */
    int mhz;
    int record;         /* MSG_RECORD: 1 start, 0 stop */
    int delay_s;        /* MSG_RECORD: this much later */
    int enabled;        /* MSG_HEAD_TRACKING: the radio's HT switch */
    int op, row, col;   /* MSG_OSD: MSP_OSD_*, and where MSP_OSD_WRITE writes */
    char text[MSG_TEXT_MAX + 1];
} msg_t_;

#define MSG_PAYLOAD_MAX 256     /* an ESP-NOW packet holds no more */
typedef struct { uint8_t buf[9 + MSG_PAYLOAD_MAX]; size_t n; } msg_stream_t;

/* One byte of the stream. 1: a whole packet, in *out. */
int msg_feed(msg_stream_t *s, uint8_t byte, msg_t_ *out);

/* An MSP v2 command for the radio into out (9 + n bytes): its length */
size_t msg_command(uint8_t *out, uint16_t function, const uint8_t *payload, size_t n);

/* The radio says each thing three times, half a second apart */
int msg_same(const msg_t_ *a, const msg_t_ *b);

/* The band letter and channel whose frequency this is, 0 when none */
char msg_band_of(int mhz, int *channel);
#endif
