// SPDX-License-Identifier: AGPL-3.0-or-later
/* The buffers are a fixed pool, but which of them the chip cycles through is its business: the ones known to be
 * used are read every round, the rest of the pool a few at a time, and one that gets a frame joins the first. */
#include <stdlib.h>
#include <string.h>

#include "ring.h"

#define PEEK_WORDS 8            /* header, category, OUI and the four random bytes */
#define FRAME_WORDS (RING_FRAME / 4)

static void candidates(ring_t *r) {
    static const char *const banks[] = TG_BACKPACK_RING_BANKS, *const extra[] = TG_BACKPACK_RING_EXTRA_BUFFERS,
                      *const first[] = TG_BACKPACK_RING_FIRST_BUFFERS;
    int n = 0;
    for (int b = 0; b < TG_BACKPACK_RING_BANKS_COUNT; b++) {
        const uint32_t base = (uint32_t)strtoul(banks[b], NULL, 16) + TG_BACKPACK_RING_BANK_FIRST;
        for (int k = 0; k < TG_BACKPACK_RING_BANK_BUFFERS; k++)
            r->slot[n++].addr = base + (uint32_t)k * TG_BACKPACK_RING_BUFFER_SIZE + TG_BACKPACK_RING_FRAME_OFFSET;
    }
    for (int i = 0; i < TG_BACKPACK_RING_EXTRA_BUFFERS_COUNT; i++)
        r->slot[n++].addr = (uint32_t)strtoul(extra[i], NULL, 16) + TG_BACKPACK_RING_FRAME_OFFSET;
    for (int i = 0; i < TG_BACKPACK_RING_FIRST_BUFFERS_COUNT; i++) {
        const uint32_t a = (uint32_t)strtoul(first[i], NULL, 16) + TG_BACKPACK_RING_FRAME_OFFSET;
        for (int k = 0; k < RING_SLOTS; k++)
            if (r->slot[k].addr == a) r->slot[k].hot = 1;
    }
}

/* An ESP-NOW frame's identity, its sequence number and random bytes; 0 when these are not the start of one from uid.
 * A retried frame (0x08) is the same frame */
static uint64_t key_of(const uint8_t *f, const uint8_t uid[6]) {
    static const uint8_t vendor[] = { 0x7f, 0x18, 0xfe, 0x34 };
    if (f[0] != 0xd0 || (f[1] & ~0x08) || memcmp(f + 10, uid, 6) || memcmp(f + 24, vendor, sizeof vendor)) return 0;
    uint64_t k = 1;
    for (int i = 22; i < 24; i++) k = k << 8 | f[i];
    for (int i = 28; i < 32; i++) k = k << 8 | f[i];
    return k;
}

static int seen_lately(const ring_t *r, uint64_t key) {
    for (int i = 0; i < RING_RECENT; i++)
        if (r->recent[i] == key) return 1;
    return 0;
}

static int look(ring_t *r, int s) {
    uint8_t peek[PEEK_WORDS * 4];
    if (r->read(r->ctx, r->slot[s].addr, peek, PEEK_WORDS)) return -1;
    const uint64_t key = key_of(peek, r->uid);
    if (!key || key == r->slot[s].last) return 0;
    r->slot[s].hot = 1;
    if (seen_lately(r, key)) { r->slot[s].last = key; return 0; }
    if (r->queued == RING_QUEUE) return 0;          /* read again the next round */
    /* a second read, whole: the first may have caught the frame half written */
    uint8_t *f = r->queue[r->queued];
    if (r->read(r->ctx, r->slot[s].addr, f, FRAME_WORDS)) return -1;
    if (key_of(f, r->uid) != key) return 0;
    r->slot[s].last = key;
    r->recent[r->at_recent] = key;
    r->at_recent = (r->at_recent + 1) % RING_RECENT;
    r->queued++;
    return 0;
}

/* 802.11's sequence number: 12 bits that wrap */
static int sent_before(const uint8_t *a, const uint8_t *b) {
    const int d = ((a[22] | a[23] << 8) >> 4) - ((b[22] | b[23] << 8) >> 4);
    return (d & 0xfff) > 0x800;
}

/* The buffers are read in their own order; a clear must not come after the text that follows it */
static void in_order(ring_t *r) {
    for (int i = 1; i < r->queued; i++) {
        uint8_t f[RING_FRAME];
        int k = i;
        if (!sent_before(r->queue[i], r->queue[i - 1])) continue;
        memcpy(f, r->queue[i], RING_FRAME);
        for (; k && sent_before(f, r->queue[k - 1]); k--) memcpy(r->queue[k], r->queue[k - 1], RING_FRAME);
        memcpy(r->queue[k], f, RING_FRAME);
    }
}

int ring_open(ring_t *r, const uint8_t uid[6], ring_read_t read, void *ctx) {
    memset(r, 0, sizeof *r);
    r->read = read;
    r->ctx = ctx;
    memcpy(r->uid, uid, 6);
    candidates(r);
    for (int s = 0; s < RING_SLOTS; s++) {
        uint8_t peek[PEEK_WORDS * 4];
        if (read(ctx, r->slot[s].addr, peek, PEEK_WORDS)) return -1;
        r->slot[s].last = key_of(peek, uid);
    }
    return 0;
}

int ring_next(ring_t *r, uint8_t *frame) {
    if (r->taken == r->queued) {
        r->taken = r->queued = 0;
        for (int s = 0; s < RING_SLOTS; s++)
            if (r->slot[s].hot && look(r, s)) return -1;
        for (int done = 0, tried = 0; done < TG_BACKPACK_RING_SWEEP && tried < RING_SLOTS; tried++) {
            const int s = r->cold;
            r->cold = (r->cold + 1) % RING_SLOTS;
            if (r->slot[s].hot) continue;
            if (look(r, s)) return -1;
            done++;
        }
        in_order(r);
    }
    if (r->taken == r->queued) return 0;
    memcpy(frame, r->queue[r->taken++], RING_FRAME);
    return RING_FRAME;
}
