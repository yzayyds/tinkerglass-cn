/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RAW_CAPTURE_H
#define RAW_CAPTURE_H

#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

#define RAW_FRAMES 16u
#define RAW_MAX_AU (8u << 20)
#define RAW_FD_ENV "TG_RAW_STREAM_FD"
#define RAW_RING_MAGIC 0x32574152u
#define RAW_DROP_SLOTS 16u

struct raw_drops {
    _Atomic uintptr_t decoder;
    _Atomic unsigned count;
};

struct raw_frame {
    uint64_t time_us;
    uintptr_t decoder;
    unsigned len, dropped;
    uint8_t data[RAW_MAX_AU];
};

struct raw_ring {
    uint32_t magic;
    _Atomic unsigned read_at, write_at;
    struct raw_drops drops[RAW_DROP_SLOTS];
    _Atomic unsigned untracked_drops;
    struct raw_frame frames[RAW_FRAMES];
};

static inline uint64_t raw_time_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

#endif
