/*
 * gfx0_zones.h — zero-alloc, zero-eMMC, in-process gfx0 scanout zone
 * coordination service shared via tg_host->service_register("gfx0.zones", 1)
 * inside dji_glasses on ew_gui_thread.
 *
 * Allows flightdeck (Health Bar), lookup (top-edge glow + center reticle),
 * and snow (flakes/drifts) to coexist simultaneously on one gfx0 dmabuf with
 * zero pixel overlap, zero EW redraws, zero libm, and zero disk writes.
 *
 * Define TG_GFX0_ZONES_IMPL in exactly one translation unit per preload .so
 * (or host test driver). Copy identically across participating mods.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef TG_GFX0_ZONES_H
#define TG_GFX0_ZONES_H

#include <stdint.h>
#include <string.h>

#define TG_GFX0_ZONES_SERVICE "gfx0.zones"
#define TG_GFX0_ZONES_MAGIC   0x4758305Au /* "GX0Z" */
#define TG_GFX0_ZONES_VERSION 1
#define TG_GFX0_ZONE_SLOTS    4

enum {
    TG_GFX0_SLOT_HEALTH_BAR  = 0,
    TG_GFX0_SLOT_LOOKUP_GLOW = 1,
    TG_GFX0_SLOT_LOOKUP_RET  = 2,
    TG_GFX0_SLOT_SNOW        = 3
};

typedef struct tg_gfx0_rect {
    int16_t  x0, y0, x1, y1; /* half-open [x0, x1) x [y0, y1) */
    uint32_t active;         /* 0 or 1 */
} tg_gfx0_rect;

typedef void (*tg_gfx0_evict_fn)(void *ctx, int src_slot, const tg_gfx0_rect *rect);

typedef struct tg_gfx0_zones_api {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t reserved;
    void (*set_rect)(int slot, const tg_gfx0_rect *rect);
    int  (*get_rect)(int slot, tg_gfx0_rect *out);
    void (*set_evict)(int slot, tg_gfx0_evict_fn fn, void *ctx);
    uint32_t (*epoch)(void);
} tg_gfx0_zones_api;

static inline int tg_gfx0_rect_valid(const tg_gfx0_rect *r) {
    return r && r->active && r->x1 > r->x0 && r->y1 > r->y0;
}

static inline int tg_gfx0_rect_eq(const tg_gfx0_rect *a, const tg_gfx0_rect *b) {
    return a->active == b->active &&
           a->x0 == b->x0 && a->y0 == b->y0 &&
           a->x1 == b->x1 && a->y1 == b->y1;
}

static inline int tg_gfx0_rect_overlaps(const tg_gfx0_rect *a, const tg_gfx0_rect *b) {
    if (!tg_gfx0_rect_valid(a) || !tg_gfx0_rect_valid(b)) return 0;
    return a->x0 < b->x1 && a->x1 > b->x0 &&
           a->y0 < b->y1 && a->y1 > b->y0;
}

static inline int tg_gfx0_point_in_rect(const tg_gfx0_rect *r, int x, int y) {
    if (!tg_gfx0_rect_valid(r)) return 0;
    return x >= r->x0 && x < r->x1 && y >= r->y0 && y < r->y1;
}

static inline tg_gfx0_rect tg_gfx0_make_rect(int x0, int y0, int x1, int y1) {
    tg_gfx0_rect r = { 0, 0, 0, 0, 0u };
    if (x1 > x0 && y1 > y0) {
        if (x0 < -32768) x0 = -32768;
        if (y0 < -32768) y0 = -32768;
        if (x1 > 32767) x1 = 32767;
        if (y1 > 32767) y1 = 32767;
        r.x0 = (int16_t)x0;
        r.y0 = (int16_t)y0;
        r.x1 = (int16_t)x1;
        r.y1 = (int16_t)y1;
        r.active = 1u;
    }
    return r;
}

#ifdef TG_GFX0_ZONES_IMPL

/* Pack half-open rect into a single 64-bit word for lock-free atomic reads
 * between ew_gui_thread and worker threads (0..32767 per coordinate). */
static inline uint64_t tg_gfx0_pack_rect(const tg_gfx0_rect *r) {
    if (!tg_gfx0_rect_valid(r)) return 0ULL;
    uint64_t x0 = (uint64_t)((r->x0 < 0) ? 0 : r->x0);
    uint64_t y0 = (uint64_t)((r->y0 < 0) ? 0 : r->y0);
    uint64_t x1 = (uint64_t)((r->x1 < 0) ? 0 : r->x1);
    uint64_t y1 = (uint64_t)((r->y1 < 0) ? 0 : r->y1);
    if (x1 <= x0 || y1 <= y0) return 0ULL;
    return 1ULL | (x0 << 1) | (y0 << 16) | (x1 << 31) | (y1 << 46);
}

static inline tg_gfx0_rect tg_gfx0_unpack_rect(uint64_t w) {
    tg_gfx0_rect r = { 0, 0, 0, 0, 0u };
    if ((w & 1ULL) == 0ULL) return r;
    r.x0 = (int16_t)((w >> 1) & 0x7FFFu);
    r.y0 = (int16_t)((w >> 16) & 0x7FFFu);
    r.x1 = (int16_t)((w >> 31) & 0x7FFFu);
    r.y1 = (int16_t)((w >> 46) & 0x7FFFu);
    r.active = (r.x1 > r.x0 && r.y1 > r.y0) ? 1u : 0u;
    return r;
}

static uint64_t         g_tg_gfx0_packed[TG_GFX0_ZONE_SLOTS];
static tg_gfx0_evict_fn g_tg_gfx0_evict_fn[TG_GFX0_ZONE_SLOTS];
static void            *g_tg_gfx0_evict_ctx[TG_GFX0_ZONE_SLOTS];
static uint32_t         g_tg_gfx0_epoch;
static int              g_tg_gfx0_in_evict;

static void tg_gfx0_zones_set_rect_impl(int slot, const tg_gfx0_rect *rect) {
    if (slot < 0 || slot >= TG_GFX0_ZONE_SLOTS) return;
    uint64_t w = rect ? tg_gfx0_pack_rect(rect) : 0ULL;
    uint64_t prev = __atomic_load_n(&g_tg_gfx0_packed[slot], __ATOMIC_ACQUIRE);
    if (prev == w) return;

    __atomic_store_n(&g_tg_gfx0_packed[slot], w, __ATOMIC_RELEASE);
    (void)__atomic_add_fetch(&g_tg_gfx0_epoch, 1u, __ATOMIC_RELEASE);

    tg_gfx0_rect r = tg_gfx0_unpack_rect(w);
    if (!g_tg_gfx0_in_evict) {
        g_tg_gfx0_in_evict = 1;
        for (int other = 0; other < TG_GFX0_ZONE_SLOTS; other++) {
            if (other == slot) continue;
            tg_gfx0_evict_fn fn = g_tg_gfx0_evict_fn[other];
            if (fn) fn(g_tg_gfx0_evict_ctx[other], slot, &r);
        }
        g_tg_gfx0_in_evict = 0;
    }
}

static int tg_gfx0_zones_get_rect_impl(int slot, tg_gfx0_rect *out) {
    if (!out) return 0;
    if (slot < 0 || slot >= TG_GFX0_ZONE_SLOTS) {
        memset(out, 0, sizeof *out);
        return 0;
    }
    uint64_t w = __atomic_load_n(&g_tg_gfx0_packed[slot], __ATOMIC_ACQUIRE);
    *out = tg_gfx0_unpack_rect(w);
    return tg_gfx0_rect_valid(out);
}

static void tg_gfx0_zones_set_evict_impl(int slot, tg_gfx0_evict_fn fn, void *ctx) {
    if (slot < 0 || slot >= TG_GFX0_ZONE_SLOTS) return;
    g_tg_gfx0_evict_fn[slot] = fn;
    g_tg_gfx0_evict_ctx[slot] = ctx;
}

static uint32_t tg_gfx0_zones_epoch_impl(void) {
    return __atomic_load_n(&g_tg_gfx0_epoch, __ATOMIC_ACQUIRE);
}

static const tg_gfx0_zones_api g_tg_gfx0_api = {
    .magic       = TG_GFX0_ZONES_MAGIC,
    .version     = TG_GFX0_ZONES_VERSION,
    .struct_size = (uint32_t)sizeof(tg_gfx0_zones_api),
    .reserved    = 0u,
    .set_rect    = tg_gfx0_zones_set_rect_impl,
    .get_rect    = tg_gfx0_zones_get_rect_impl,
    .set_evict   = tg_gfx0_zones_set_evict_impl,
    .epoch       = tg_gfx0_zones_epoch_impl
};

static inline const tg_gfx0_zones_api *tg_gfx0_zones_local_api(void) {
    return &g_tg_gfx0_api;
}

static inline void tg_gfx0_zones_reset_local(void) {
    for (int i = 0; i < TG_GFX0_ZONE_SLOTS; i++) {
        __atomic_store_n(&g_tg_gfx0_packed[i], 0ULL, __ATOMIC_RELEASE);
        g_tg_gfx0_evict_fn[i] = NULL;
        g_tg_gfx0_evict_ctx[i] = NULL;
    }
    __atomic_store_n(&g_tg_gfx0_epoch, 0u, __ATOMIC_RELEASE);
    g_tg_gfx0_in_evict = 0;
}

#if defined(TG_HOST_H) || defined(TG_MOD) || defined(TG_GFX0_ZONES_HOST)
static inline const tg_gfx0_zones_api *tg_gfx0_zones_acquire(const tg_host *host) {
    if (!host) return &g_tg_gfx0_api;
    const tg_gfx0_zones_api *api = NULL;
    if (host->service_get) {
        api = (const tg_gfx0_zones_api *)host->service_get(TG_GFX0_ZONES_SERVICE,
                                                           TG_GFX0_ZONES_VERSION);
        if (api &&
            api->magic == TG_GFX0_ZONES_MAGIC &&
            api->version >= TG_GFX0_ZONES_VERSION &&
            api->struct_size >= (uint32_t)sizeof(tg_gfx0_zones_api) &&
            api->set_rect && api->get_rect && api->set_evict && api->epoch) {
            return api;
        }
    }
    if (host->service_register) {
        (void)host->service_register(TG_GFX0_ZONES_SERVICE,
                                     TG_GFX0_ZONES_VERSION,
                                     &g_tg_gfx0_api);
    }
    return &g_tg_gfx0_api;
}
#endif

#endif /* TG_GFX0_ZONES_IMPL */

#endif /* TG_GFX0_ZONES_H */
