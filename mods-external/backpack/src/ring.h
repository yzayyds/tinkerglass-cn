// SPDX-License-Identifier: AGPL-3.0-or-later
/* The ESP-NOW frames lying in the Wi-Fi chip's receive buffers. The chip receives them and keeps them, but its
 * firmware hands none to Linux, so they are read where they are. */
#ifndef BACKPACK_RING_H
#define BACKPACK_RING_H
#include <stddef.h>
#include <stdint.h>

#include "tg_backpack_contract.h"

#define RING_FRAME 320          /* the longest frame ESP-NOW makes is 289 bytes */
#define RING_SLOTS (TG_BACKPACK_RING_BANKS_COUNT * TG_BACKPACK_RING_BANK_BUFFERS + TG_BACKPACK_RING_EXTRA_BUFFERS_COUNT)
#define RING_RECENT 32
#define RING_QUEUE 16

/* words of the chip's memory at addr into out: 0, or -1 */
typedef int (*ring_read_t)(void *ctx, uint32_t addr, uint8_t *out, int words);

typedef struct {
    ring_read_t read;
    void *ctx;
    uint8_t uid[6];
    struct { uint32_t addr; uint64_t last; int hot; } slot[RING_SLOTS];     /* addr: where a frame's header lands */
    uint64_t recent[RING_RECENT];       /* a retried frame may land in another buffer */
    int at_recent, cold;
    uint8_t queue[RING_QUEUE][RING_FRAME];
    int queued, taken;
} ring_t;

/* Takes what already lies there as seen: it may be from long ago. 0, or -1 when the chip cannot be read */
int ring_open(ring_t *r, const uint8_t uid[6], ring_read_t read, void *ctx);

/* A new frame from uid into frame (RING_FRAME bytes): its length, 0 none this round, -1 the chip cannot be read.
 * Those found in the same round come in the order they were sent */
int ring_next(ring_t *r, uint8_t *frame);
#endif
