/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Adapted from OpenG3 goggles/mods/studio/tap.c.
 * Copyright (C) 2026 OpenG3 contributors
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tg.h"
#include "tg_raw_stream_unlocker_contract.h"
#include "capture.h"

TG_MOD("raw_stream_unlocker");

#define EXPORT __attribute__((visibility("default")))
typedef long (*dump_fn)(void *, const void *, unsigned);

static _Atomic(dump_fn) original;
static struct raw_ring *ring;
static atomic_bool initialized;
static atomic_flag producer = ATOMIC_FLAG_INIT;

EXPORT int tg_mod_init(const tg_host *host) {
    TG_LOG(host, TG_INFO, "Ready. Start the broadcast on the mod page.");
    return 0;
}

EXPORT long wl_codec_vdec_recv_dump(void *obj, const void *data, unsigned len);

static dump_fn resolve_original(void) {
    dump_fn fn = (dump_fn)dlsym(RTLD_NEXT, "wl_codec_vdec_recv_dump");
    if (fn && fn != wl_codec_vdec_recv_dump) return fn;

    void *lib = dlopen("libwl_codec.so", RTLD_NOW | RTLD_NOLOAD);
    if (!lib) return NULL;
    fn = (dump_fn)dlsym(lib, "wl_codec_vdec_recv_dump");
    dlclose(lib); /* RTLD_NOLOAD: DJI owns the existing reference */
    return fn != wl_codec_vdec_recv_dump ? fn : NULL;
}

static void find_ring(void) {
    const char *value = getenv(RAW_FD_ENV);
    if (!value) return;
    char exe[128];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe);
    if (n != sizeof(TG_RAW_STREAM_MEDIA) - 1 || memcmp(exe, TG_RAW_STREAM_MEDIA, (size_t)n)) return;

    char *end;
    long fd = strtol(value, &end, 10);
    struct stat st;
    if (end == value || *end || fd <= STDERR_FILENO || fd > INT_MAX) return;
    if (fstat((int)fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size != sizeof(*ring)) {
        close((int)fd);
        return;
    }
    struct raw_ring *mapped = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, (int)fd, 0);
    close((int)fd);
    if (mapped == MAP_FAILED) return;
    if (mapped->magic != RAW_RING_MAGIC) {
        munmap(mapped, sizeof(*ring));
        return;
    }
    ring = mapped;
}

/* Keep slots for the lifetime of the media process so concurrent producers
 * always use the same counter. The overflow counter affects only untracked sources. */
static _Atomic unsigned *drop_counter(uintptr_t decoder) {
    for (unsigned i = 0; i < RAW_DROP_SLOTS; i++) {
        struct raw_drops *slot = &ring->drops[i];
        uintptr_t owner = atomic_load_explicit(&slot->decoder, memory_order_relaxed);
        if (owner == decoder || (!owner &&
            (atomic_compare_exchange_strong_explicit(&slot->decoder, &owner, decoder,
                                                     memory_order_relaxed, memory_order_relaxed) ||
             owner == decoder))) return &slot->count;
    }
    return &ring->untracked_drops;
}

/* A contended or full queue drops the access unit. The DJI thread never
 * waits for another producer, the TCP worker, or a viewer. */
static void capture(void *obj, const void *data, unsigned len) {
    if (!atomic_load_explicit(&initialized, memory_order_acquire)) {
        if (atomic_flag_test_and_set_explicit(&producer, memory_order_acquire)) return;
        if (!atomic_load_explicit(&initialized, memory_order_relaxed)) {
            find_ring();
            atomic_store_explicit(&initialized, 1, memory_order_release);
        }
        atomic_flag_clear_explicit(&producer, memory_order_release);
    }
    if (!ring || !obj || !data || !len) return;
    _Atomic unsigned *dropped = drop_counter((uintptr_t)obj);
    if (len > RAW_MAX_AU || atomic_flag_test_and_set_explicit(&producer, memory_order_acquire)) {
        atomic_fetch_add_explicit(dropped, 1, memory_order_relaxed);
        return;
    }
    unsigned write_at = atomic_load_explicit(&ring->write_at, memory_order_relaxed);
    unsigned read_at = atomic_load_explicit(&ring->read_at, memory_order_acquire);
    if (write_at - read_at < RAW_FRAMES) {
        struct raw_frame *frame = &ring->frames[write_at % RAW_FRAMES];
        frame->time_us = raw_time_us();
        frame->decoder = (uintptr_t)obj;
        frame->len = len;
        frame->dropped = atomic_load_explicit(dropped, memory_order_relaxed);
        memcpy(frame->data, data, len);
        atomic_store_explicit(&ring->write_at, write_at + 1, memory_order_release);
    } else {
        atomic_fetch_add_explicit(dropped, 1, memory_order_relaxed);
    }
    atomic_flag_clear_explicit(&producer, memory_order_release);
}

EXPORT long wl_codec_vdec_recv_dump(void *obj, const void *data, unsigned len) {
    int saved = errno;
    dump_fn fn = atomic_load_explicit(&original, memory_order_acquire);
    if (!fn) {
        fn = resolve_original();
        if (fn) atomic_store_explicit(&original, fn, memory_order_release);
    }
    capture(obj, data, len);
    errno = saved;
    return fn ? fn(obj, data, len) : 0;
}
