/*
 * snow.c — falling snow overlay mod for DJI Goggles 3 (inside dji_glasses).
 *
 * Ultra-low-CPU direct front-buffer patch architecture:
 *  - Zero full-screen EW invalidation: never calls CoreGroup__InvalidateArea,
 *    never adds EW views to CoreRoot, 100% input passthrough by construction,
 *    and 0 writes to /data / eMMC.
 *  - Saves & restores ONLY the exact pixels touched by snowflakes and drifts
 *    (~1% of the 1920x1080 screen) directly on gfx0's scanout dmabuf on
 *    ew_gui_thread (20 fps via core.display->ui_post).
 *  - Before any EW UI redraw (CoreRoot__DoesNeedUpdate returning non-zero, and
 *    CoreRoot__BeginUpdate), restores every stamped pixel in reverse order so
 *    EW always draws onto a 100% clean framebuffer, then re-stamps right after
 *    CoreRoot__EndUpdate (or on the next 20 fps tick).
 *  - Shelf extraction (zero self-feedback, zero phantom empty-sky shelves):
 *      1) Clean read-only mmap of run/display/popup and run/display/overlay on
 *         the worker thread (seqlocked tg_popup_hdr, rescanned only when seq
 *         advances) with alpha + luminance top-edge detection.
 *      2) Bounded BFS over CoreRoot (~3 Hz on frame advance) emitting shelves
 *         ONLY for verified visible DJI menus/dialogs/toasts/cards and visible
 *         ViewsText descendants inside those panels (never transparent layout
 *         CoreGroups or empty OSD placeholders).
 *  - Control IPC: abstract-namespace AF_UNIX SOCK_DGRAM ("\0tg.snow.ctl") for
 *    live "Shake / Clear snow" action triggers (pure RAM).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "tg.h"
#include "tg_hub.h"
#include "tg_popup.h"

#define SNOW_HAS_CONTRACT 1
#include "snow_ctl_proto.h"
#include "snow_imu.h"
#include "snow_mask.h"
#include "snow_patch.h"
#include "snow_sim.h"

#define TG_GFX0_ZONES_IMPL
#include "gfx0_zones.h"

TG_MOD("snow");

typedef struct { int x1, y1, x2, y2; } XRect;
#define EW_VMT_ANCESTOR 0x10
#define FRAME_BYTES     ((size_t)TG_SCREEN_W * (size_t)TG_SCREEN_H * 4u)
#define MAX_FB          4

static const tg_host *H;
static const tg_display_api *g_disp;
static const tg_gfx0_zones_api *g_zones;
static volatile int g_active;
static void *volatile g_root;

/* Packed snow_cfg atomic word:
 * enabled:1 | density:2<<2 | wind:2<<4 | accum:2<<6 | theme:2<<8 | head_tracking:1<<10. */
static volatile uint32_t g_cfg_word;
static volatile uint32_t g_imu_word = ((uint32_t)(uint16_t)SNOW_IMU_PITCH_NEUTRAL) << 16;
static volatile int g_imu_connected;
static volatile uint32_t g_imu_samples;
static volatile int g_flight_hidden;
static volatile int g_shake_pending;
static volatile int g_ui_pending;

/* Worker-side last snow_mask_scan_bgra duration in microseconds (diagnostic). */
static volatile uint32_t g_last_mask_us;

static uint64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

/* Explicit visible DJI card/menu/dialog/toast classes (excludes transparent layout CoreGroups). */
static const char *const EW_PANEL_CLASSES[] = {
    "__vmt_DuThemedControlsMenu",
    "__vmt_DuThemedControlsMainMenu",
    "__vmt_DuThemedControlsMoreMenu",
    "__vmt_DuThemedControlsLevel2Menu",
    "__vmt_DuThemedControlsLevel3Menu",
    "__vmt_DuThemedControlsInPageMenu",
    "__vmt_DuThemedControlsInViewMenu",
    "__vmt_DuThemedControlsMessageBox",
    "__vmt_DuThemedControlsToast",
    "__vmt_DuThemedControlsCapsule",
    "__vmt_DuThemedControlsFloatWindow",
    "__vmt_DuCardCard",
    "__vmt_MxMessageBoxMessageBox",
    "__vmt_DuGlobalDialogsGlobalDialog",
    "__vmt_DuNotificationViewToast",
    "__vmt_DuNotificationViewCapsule",
    "__vmt_DuNotificationViewFloatWindow",
    "__vmt_DuNotificationViewHintWindowView",
};
#define EW_PANEL_CLASS_COUNT ((int)(sizeof EW_PANEL_CLASSES / sizeof EW_PANEL_CLASSES[0]))

static struct {
    int (*count_views)(void *);
    void *(*view_at)(void *, int);
    unsigned char (*get_visible)(void *);
    int (*get_opacity)(void *);
    unsigned char (*text_visible)(void *);
    int (*text_opacity)(void *);
    XRect (*get_bounds)(void *);
    void *vmt_group;
    void *vmt_text;
    void *vmt_bg;
    void *vmt_menu;
    void *vmt_dialog;
    void *vmt_menu_item;
    void *vmt_vlist;
    void *vmt_border;
    void *vmt_frame;
    void *vmt_panels[EW_PANEL_CLASS_COUNT];
    int npanels;
} U;
static int g_u_ok = -1;

/* UI-thread owned state (all accessed strictly on ew_gui_thread). */
static int g_ew_menu_open;
static int g_last_flight_hide;
static uint32_t *g_fbs[MAX_FB];
static int g_nfbs;
static uint32_t *g_front_fb;
static uint64_t g_pre_hash[MAX_FB];
static int g_fb_flip_pending;
static unsigned long g_last_fb_frames;
static int g_fb_logged;

static int g_sim_ready;
static snow_sim g_sim;
static snow_patch_state g_patch;
static uint32_t g_ui_zone_epoch;
static int g_ui_zones_synced;
static snow_shelf_rect g_ew_shelves[SNOW_MAX_SHELVES];
static int g_ew_nshelves;
static unsigned long g_last_ui_frames;
static uint32_t g_ui_ticks;

/* Lightweight UI-thread performance window (logged every ~5 s while active). */
static struct {
    uint64_t win_start_us;
    uint32_t frames;
    uint32_t ew_runs;
    uint32_t ew_redraws;
    uint64_t sum_ui_us;
    uint64_t sum_sim_us;
    uint64_t sum_ew_us;
    uint64_t sum_patch_us;
    uint64_t sum_px;
} g_perf;

/* Worker -> UI thread handoff for pixel-scanned popup/overlay shelves. */
static pthread_mutex_t g_ext_mu = PTHREAD_MUTEX_INITIALIZER;
static snow_shelf_rect g_ext_shelves[SNOW_MAX_SHELVES];
static int g_ext_nshelves;
static uint32_t g_ext_epoch;
static uint32_t g_ui_ext_epoch;

/* ---- Framebuffer discovery & selection (UI thread only) ------------------- */

static void sync_snow_exclusions(void) {
    if (!g_zones || !g_zones->epoch || !g_zones->get_rect) return;
    uint32_t ep = g_zones->epoch();
    if (g_ui_zones_synced && ep == g_ui_zone_epoch) return;
    g_ui_zones_synced = 1;
    g_ui_zone_epoch = ep;

    snow_excl_rect excl[SNOW_MAX_EXCL];
    int nexcl = 0;
    static const int slots[3] = {
        TG_GFX0_SLOT_HEALTH_BAR,
        TG_GFX0_SLOT_LOOKUP_GLOW,
        TG_GFX0_SLOT_LOOKUP_RET
    };
    for (int i = 0; i < 3 && nexcl < SNOW_MAX_EXCL; i++) {
        tg_gfx0_rect r;
        if (g_zones->get_rect(slots[i], &r)) {
            excl[nexcl].x0 = r.x0;
            excl[nexcl].y0 = r.y0;
            excl[nexcl].x1 = r.x1;
            excl[nexcl].y1 = r.y1;
            nexcl++;
        }
    }
    snow_patch_set_exclusions(&g_patch, excl, nexcl);
}

static void on_zone_evict(void *ctx, int src_slot, const tg_gfx0_rect *rect) {
    (void)ctx;
    (void)src_slot;
    /* Restore clean fb BEFORE flightdeck or lookup snapshots its orig[] pixels. */
    if (rect && rect->active) {
        snow_patch_restore(&g_patch);
    }
    g_ui_zones_synced = 0;
}

static uint64_t fb_sample_hash(const uint32_t *fb) {
    /* Fast 64-point 8x8 grid hash across 1920x1080 (<4 us).
     * y in {96..1020}: avoids Health Bar [8,42), shifted Lookup glow [44,72), and reticle [936,984). */
    uint64_t h = 0xCBF29CE484222325ULL;
    for (int gy = 0; gy < 8; gy++) {
        size_t y = (size_t)(96 + gy * 132);
        for (int gx = 0; gx < 8; gx++) {
            size_t x = (size_t)(120 + gx * 240);
            h ^= (uint64_t)fb[y * TG_SCREEN_W + x];
            h *= 0x100000001B3ULL;
        }
    }
    return h;
}

/* Verify on the clean front framebuffer that an EW panel shelf actually has a
 * visible color/luma boundary (filters out invisible transparent DJI containers
 * like empty DuNotificationViewFloatWindow floating in open sky). */
static int shelf_has_visible_edge(const uint32_t *fb, const snow_shelf_rect *sh) {
    if (!fb || !sh) return 1;
    int sx0 = (int)sh->x0 * SNOW_GRID_SCALE;
    int sx1 = (int)sh->x1 * SNOW_GRID_SCALE;
    int sy = (int)sh->y * SNOW_GRID_SCALE;
    if (sx1 - sx0 < 32 || sy < 6 || sy >= TG_SCREEN_H - 6) return 0;

    int hits = 0;
    const int samples = 8;
    int span = (sx1 - sx0) - 24;
    for (int k = 0; k < samples; k++) {
        int x = sx0 + 12 + (span * k) / (samples - 1);
        uint32_t above = fb[(size_t)(sy - 4) * TG_SCREEN_W + (size_t)x];
        uint32_t inside = fb[(size_t)(sy + 4) * TG_SCREEN_W + (size_t)x];
        int dr = (int)((inside >> 16) & 255u) - (int)((above >> 16) & 255u);
        int dg = (int)((inside >> 8) & 255u) - (int)((above >> 8) & 255u);
        int db = (int)(inside & 255u) - (int)(above & 255u);
        if (dr < 0) dr = -dr;
        if (dg < 0) dg = -dg;
        if (db < 0) db = -db;
        if (dr + dg + db >= 36) hits++;
    }
    return hits >= (sh->kind == SNOW_SHELF_TEXT ? 2 : 4);
}

static int fb_is_blank(const uint32_t *fb) {
    for (int y = 60; y < TG_SCREEN_H; y += 180) {
        for (int x = 120; x < TG_SCREEN_W; x += 320) {
            if (fb[(size_t)y * TG_SCREEN_W + (size_t)x] != 0u) return 0;
        }
    }
    return 1;
}

static int discover_fbs(void) {
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f) return 0;
    char line[512];
    int n = 0;
    while (n < MAX_FB && fgets(line, sizeof line, f)) {
        if (!strstr(line, "dmabuf")) continue;
        unsigned long start = 0, end = 0;
        char perms[8] = "";
        if (sscanf(line, "%lx-%lx %7s", &start, &end, perms) == 3 &&
            perms[0] == 'r' && perms[1] == 'w' &&
            (size_t)(end - start) == FRAME_BYTES) {
            g_fbs[n++] = (uint32_t *)start;
        }
    }
    fclose(f);
    g_nfbs = n;
    return n;
}

static uint32_t *pick_front_fb(void) {
    if (g_nfbs == 0 && discover_fbs() == 0) return NULL;
    if (g_front_fb) {
        for (int i = 0; i < g_nfbs; i++) {
            if (g_fbs[i] == g_front_fb) return g_front_fb;
        }
    }
    for (int i = 0; i < g_nfbs; i++) {
        if (!fb_is_blank(g_fbs[i])) {
            g_front_fb = g_fbs[i];
            if (!g_fb_logged++) {
                TG_LOG(H, TG_INFO, "direct scanout fb ready (idx=%d/%d, %p, fps=%d)",
                       i, g_nfbs, (void *)g_front_fb, TG_SNOW_FPS);
            }
            return g_front_fb;
        }
    }
    return NULL;
}

static void refresh_front_fb(unsigned long cur_frames) {
    if (g_nfbs == 0 && discover_fbs() == 0) return;
    if (!g_fb_flip_pending && cur_frames == g_last_fb_frames && g_front_fb) return;

    /* Ensure our own snow isn't skewing the hash check. */
    snow_patch_restore(&g_patch);

    int matched = -1;
    if (g_fb_flip_pending) {
        for (int i = 0; i < g_nfbs; i++) {
            if (fb_sample_hash(g_fbs[i]) != g_pre_hash[i]) {
                matched = i;
                break;
            }
        }
    }
    if (matched >= 0) {
        g_front_fb = g_fbs[matched];
    } else if (g_nfbs == 2 && g_front_fb && cur_frames > g_last_fb_frames &&
               ((cur_frames - g_last_fb_frames) & 1UL) != 0UL) {
        /* Fallback for tiny dirty rects that missed our 64-point hash:
         * gfx0 alternates between its 2 dmabufs on odd frame-count deltas. */
        uint32_t *other = (g_front_fb == g_fbs[0]) ? g_fbs[1] : g_fbs[0];
        if (!fb_is_blank(other)) g_front_fb = other;
    }

    g_fb_flip_pending = 0;
    g_last_fb_frames = cur_frames;
}

/* ---- Live configuration helpers ------------------------------------------- */

static uint32_t pack_cfg(const snow_cfg *c) {
    return ((uint32_t)(c->enabled & 1u)) |
           (((uint32_t)(c->density & 3u)) << 2) |
           (((uint32_t)(c->wind & 3u)) << 4) |
           (((uint32_t)(c->accumulation & 3u)) << 6) |
           (((uint32_t)(c->theme & 3u)) << 8) |
           (((uint32_t)(c->head_tracking & 1u)) << 10) |
           (((uint32_t)(c->hide_in_flight & 1u)) << 11);
}

static snow_cfg unpack_cfg(uint32_t w) {
    snow_cfg c;
    memset(&c, 0, sizeof c);
    c.enabled = (uint8_t)(w & 1u);
    c.density = (uint8_t)((w >> 2) & 3u);
    c.wind = (uint8_t)((w >> 4) & 3u);
    c.accumulation = (uint8_t)((w >> 6) & 3u);
    c.theme = (uint8_t)((w >> 8) & 3u);
    c.head_tracking = (uint8_t)((w >> 10) & 1u);
    c.hide_in_flight = (uint8_t)((w >> 11) & 1u);
    return c;
}

static uint8_t parse_bool_on(const char *s, uint8_t fallback) {
    if (!s || !*s) return fallback;
    if (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "Off") || !strcmp(s, "off")) return 0;
    return 1;
}

static uint8_t parse_density(const char *s) {
    if (!s) return SNOW_DENSITY_NORMAL;
    if (!strcmp(s, "Light")) return SNOW_DENSITY_LIGHT;
    if (!strcmp(s, "Blizzard")) return SNOW_DENSITY_BLIZZARD;
    return SNOW_DENSITY_NORMAL;
}

static uint8_t parse_wind(const char *s) {
    if (!s) return SNOW_WIND_BREEZE;
    if (!strcmp(s, "Calm")) return SNOW_WIND_CALM;
    if (!strcmp(s, "Gusts")) return SNOW_WIND_GUSTS;
    return SNOW_WIND_BREEZE;
}

static uint8_t parse_accum(const char *s) {
    if (!s) return SNOW_ACCUM_HIGH;
    if (!strcmp(s, "Off")) return SNOW_ACCUM_OFF;
    if (!strcmp(s, "Low")) return SNOW_ACCUM_LOW;
    return SNOW_ACCUM_HIGH;
}

static uint8_t parse_theme(const char *s) {
    if (!s) return SNOW_THEME_SNOW;
    if (!strcmp(s, "Xmas")) return SNOW_THEME_XMAS;
    if (!strcmp(s, "Rain")) return SNOW_THEME_RAIN;
    if (!strcmp(s, "Confetti")) return SNOW_THEME_CONFETTI;
    return SNOW_THEME_SNOW;
}

static void load_config(void) {
    static const char *const keys[7] = {
        "enabled", "density", "wind", "accumulation", "theme", "head_tracking", "hide_in_flight"
    };
    char v0[32] = "1", v1[32] = "Normal", v2[32] = "Breeze",
         v3[32] = "High", v4[32] = "Snow", v5[32] = "0", v6[32] = "0";
    char *outs[7] = { v0, v1, v2, v3, v4, v5, v6 };

    for (int i = 0; i < 7; i++) {
        H->cfg_get(NULL, keys[i], outs[i], (int)sizeof v0);
    }

    snow_cfg c;
    memset(&c, 0, sizeof c);
    c.enabled = parse_bool_on(v0, 1);
    c.density = parse_density(v1);
    c.wind = parse_wind(v2);
    c.accumulation = parse_accum(v3);
    c.theme = parse_theme(v4);
    c.head_tracking = parse_bool_on(v5, 0);
    c.hide_in_flight = parse_bool_on(v6, 0);
    __atomic_store_n(&g_cfg_word, pack_cfg(&c), __ATOMIC_RELEASE);
}

__attribute__((visibility("default"))) void tg_mod_changed(int what) {
    if (!(what & TG_CHANGED_CONFIG) || !H) return;
    load_config();
}

/* ---- Interpose CoreRoot update lifecycle (ew_gui_thread only) ------------- */

typedef int (*needs_update_fn)(void *root);
__attribute__((visibility("default"))) int CoreRoot__DoesNeedUpdate(void *root) {
    static needs_update_fn real;
    if (!real) real = (needs_update_fn)dlsym(RTLD_NEXT, "CoreRoot__DoesNeedUpdate");
    int active = __atomic_load_n(&g_active, __ATOMIC_ACQUIRE);
    if (active) __atomic_store_n(&g_root, root, __ATOMIC_RELEASE);
    int need = real ? real(root) : 0;
    if (active && need) {
        /* Restore clean framebuffer BEFORE EW renders any dirty UI region. */
        snow_patch_restore(&g_patch);
        if (g_nfbs == 0) discover_fbs();
        for (int i = 0; i < g_nfbs; i++) g_pre_hash[i] = fb_sample_hash(g_fbs[i]);
        g_fb_flip_pending = 1;
        g_perf.ew_redraws++;
    } else if (active && !need && g_fb_flip_pending && g_sim_ready) {
        /* EW just finished updating and flipped gfx0: re-stamp immediately so
         * UI scrolling/updates never produce a blank blink between snow ticks. */
        snow_cfg cfg = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
        int hidden = g_disp && g_disp->gui_hidden && g_disp->gui_hidden();
        unsigned long cur_frames = g_disp && g_disp->frames ? g_disp->frames() : 0;
        refresh_front_fb(cur_frames);
        if (cfg.enabled && !hidden && !__atomic_load_n(&g_flight_hidden, __ATOMIC_ACQUIRE)) {
            uint32_t *fb = pick_front_fb();
            if (fb) {
                sync_snow_exclusions();
                snow_patch_stamp(&g_patch, &g_sim, fb, TG_SCREEN_W, TG_SCREEN_H, TG_SCREEN_W);
            }
        }
    }
    return need;
}

typedef void *(*begin_update_fn)(void *root);
__attribute__((visibility("default"))) void *CoreRoot__BeginUpdate(void *root) {
    static begin_update_fn real;
    if (!real) real = (begin_update_fn)dlsym(RTLD_NEXT, "CoreRoot__BeginUpdate");
    if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) {
        snow_patch_restore(&g_patch);
        for (int i = 0; i < g_nfbs; i++) g_pre_hash[i] = fb_sample_hash(g_fbs[i]);
    }
    return real ? real(root) : NULL;
}

typedef void (*end_update_fn)(void *root);
__attribute__((visibility("default"))) void CoreRoot__EndUpdate(void *root) {
    static end_update_fn real;
    if (!real) real = (end_update_fn)dlsym(RTLD_NEXT, "CoreRoot__EndUpdate");
    if (real) real(root);
    if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE) && g_sim_ready) {
        snow_cfg cfg = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
        int hidden = g_disp && g_disp->gui_hidden && g_disp->gui_hidden();
        if (cfg.enabled && !hidden) {
            /* Only stamp immediately when we unambiguously identified the buffer EW
             * just drew into; otherwise let DoesNeedUpdate(!need) / ui_step handle
             * flip parity without polluting g_pre_hash for sibling mods. */
            int matched = -1;
            for (int i = 0; i < g_nfbs; i++) {
                if (fb_sample_hash(g_fbs[i]) != g_pre_hash[i]) {
                    matched = i;
                    g_front_fb = g_fbs[i];
                    break;
                }
            }
            if (matched >= 0) {
                uint32_t *fb = pick_front_fb();
                if (fb) {
                    sync_snow_exclusions();
                    snow_patch_stamp(&g_patch, &g_sim, fb, TG_SCREEN_W, TG_SCREEN_H, TG_SCREEN_W);
                }
            }
        }
    }
}

/* ---- Read-only tg_popup / overlay shelf scanner (worker thread) ----------- */

typedef struct {
    char data_path[256];
    char lock_path[256];
    tg_popup_hdr *map;
    size_t len;
    int fd;
    ino_t ino;
    uint32_t last_seq;
    uint64_t last_scan_us;
    snow_shelf_rect shelves[SNOW_MAX_SHELVES];
    int nshelves;
} pop_reader;

static int lock_is_held(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    int held = flock(fd, LOCK_SH | LOCK_NB) != 0;
    if (!held) flock(fd, LOCK_UN);
    close(fd);
    return held;
}

static void pop_reader_close(pop_reader *r) {
    if (r->map) {
        munmap(r->map, r->len);
        r->map = NULL;
    }
    if (r->fd >= 0) {
        close(r->fd);
        r->fd = -1;
    }
    r->len = 0;
    r->ino = 0;
    r->last_seq = 0;
    r->last_scan_us = 0;
    r->nshelves = 0;
}

static int pop_reader_open(pop_reader *r) {
    int fd = open(r->data_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || (size_t)st.st_size < sizeof(tg_popup_hdr)) {
        close(fd);
        return -1;
    }
    size_t sz = (size_t)st.st_size;
    tg_popup_hdr *m = mmap(NULL, sz, PROT_READ, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) {
        close(fd);
        return -1;
    }
    tg_popup_hdr h = *m;
    if (h.magic != TG_POPUP_MAGIC || h.w <= 0 || h.h <= 0 || h.x < 0 || h.y < 0 ||
        h.x > TG_SCREEN_W - h.w || h.y > TG_SCREEN_H - h.h ||
        sizeof h + (size_t)h.w * (size_t)h.h * 4u > sz) {
        munmap(m, sz);
        close(fd);
        return -1;
    }
    r->map = m;
    r->len = sz;
    r->fd = fd;
    r->ino = st.st_ino;
    r->last_seq = 0;
    r->nshelves = 0;
    return 0;
}

static int pop_reader_poll(pop_reader *r, uint64_t now_us) {
    int held = lock_is_held(r->lock_path);
    if (!held) {
        int had = r->map != NULL || r->nshelves > 0;
        if (had) pop_reader_close(r);
        return had;
    }

    struct stat st;
    if (r->map && (stat(r->data_path, &st) < 0 || st.st_ino != r->ino)) {
        pop_reader_close(r);
    }
    if (!r->map && pop_reader_open(r) < 0) return 0;

    /* Debounce repeated popup scans while scrolling a menu (100 ms), while
     * keeping initial open (last_seq == 0) and close (above) instant (0 ms). */
    if (r->last_seq != 0 && (now_us - r->last_scan_us) < 100000ULL) return 0;

    uint32_t seq = tg_popup_begin(r->map);
    if (!seq || seq == r->last_seq) return 0;

    snow_shelf_rect tmp[SNOW_MAX_SHELVES];
    for (int attempt = 0; attempt < 3; attempt++) {
        seq = tg_popup_begin(r->map);
        if (!seq) return 0;
        const tg_popup_hdr *hd = r->map;
        if (hd->w <= 0 || hd->h <= 0 || hd->x < 0 || hd->y < 0 ||
            hd->x > TG_SCREEN_W - hd->w || hd->y > TG_SCREEN_H - hd->h ||
            sizeof(*hd) + (size_t)hd->w * (size_t)hd->h * 4u > r->len) {
            return 0;
        }
        uint64_t t0 = mono_us();
        int n = snow_mask_scan_bgra(tg_popup_pixels((tg_popup_hdr *)hd),
                                    hd->w, hd->h, hd->w, hd->x, hd->y, 1,
                                    tmp, SNOW_MAX_SHELVES);
        uint64_t dt = mono_us() - t0;
        if (tg_popup_end(hd, seq)) {
            __atomic_store_n(&g_last_mask_us, (uint32_t)dt, __ATOMIC_RELAXED);
            r->last_seq = seq;
            r->last_scan_us = now_us;
            r->nshelves = n;
            if (n > 0) memcpy(r->shelves, tmp, (size_t)n * sizeof tmp[0]);
            return 1;
        }
    }
    return 0;
}

/* ---- Abstract-namespace AF_UNIX control socket (worker thread) ------------ */

static int ctl_open(void) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    const char *name = TG_SNOW_CTL_SOCKET;
    size_t nlen = strlen(name);
    if (nlen + 2 > sizeof addr.sun_path) {
        close(fd);
        return -1;
    }
    addr.sun_path[0] = '\0';
    memcpy(addr.sun_path + 1, name, nlen);
    socklen_t alen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + nlen);
    if (bind(fd, (const struct sockaddr *)&addr, alen) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* ---- Bounded BFS view-tree shelf walker (UI thread) ----------------------- */

static int ew_ui_load(void) {
    if (g_u_ok >= 0) return g_u_ok;
#define S(f, n) (*(void **)&U.f = dlsym(RTLD_DEFAULT, n))
    int base = S(count_views, "CoreGroup_CountViews") &&
               S(view_at, "CoreGroup_GetViewAtIndex") &&
               S(get_visible, "CoreGroup_OnGetVisible") &&
               S(vmt_group, "__vmt_CoreGroup");
    S(get_opacity, "CoreGroup_OnGetOpacity");
    S(text_visible, "ViewsText_OnGetVisible");
    S(text_opacity, "ViewsText_OnGetOpacity");
    S(vmt_bg, "__vmt_DuBackgroundBackgroundLayer");
    S(vmt_menu, "__vmt_DuThemedControlsMenu");
    S(vmt_dialog, "__vmt_DuGlobalDialogsGlobalDialog");
    S(vmt_text, "__vmt_ViewsText");
    S(vmt_menu_item, "__vmt_DuThemedControlsMenuItem");
    S(vmt_vlist, "__vmt_CoreVerticalList");
    S(vmt_border, "__vmt_ViewsBorder");
    S(vmt_frame, "__vmt_ViewsFrame");
    if (!S(get_bounds, "CoreRectView_OnGetBounds") &&
        !S(get_bounds, "CoreRectView__OnGetBounds") &&
        !S(get_bounds, "CoreView__GetExtent")) {
        S(get_bounds, "CoreView_GetExtent");
    }
#undef S
    U.npanels = 0;
    for (int i = 0; i < EW_PANEL_CLASS_COUNT; i++) {
        void *sym = dlsym(RTLD_DEFAULT, EW_PANEL_CLASSES[i]);
        if (sym) U.vmt_panels[U.npanels++] = sym;
    }
    g_u_ok = (base && U.get_bounds) ? 1 : 0;
    if (!g_u_ok) {
        TG_LOG(H, TG_INFO, "EW bounds getter unavailable; using popup/overlay pixel shelves only");
    } else {
        TG_LOG(H, TG_INFO, "EW shelf filter ready (%d DJI panel classes, MenuItem=%s, VList=%s, Border=%s)",
               U.npanels, U.vmt_menu_item ? "yes" : "no",
               U.vmt_vlist ? "yes" : "no", (U.vmt_border || U.vmt_frame) ? "yes" : "no");
    }
    return g_u_ok;
}

static void *vmt_of(void *obj) { return obj ? *(void **)obj : NULL; }

static int ew_is_a(void *obj, void *cls) {
    if (!cls) return 0;
    for (void *v = vmt_of(obj); v; v = *(void **)((char *)v + EW_VMT_ANCESTOR)) {
        if (v == cls) return 1;
    }
    return 0;
}

static int ew_is_dji_panel(void *obj) {
    for (void *v = vmt_of(obj); v; v = *(void **)((char *)v + EW_VMT_ANCESTOR)) {
        for (int i = 0; i < U.npanels; i++) {
            if (v == U.vmt_panels[i]) return 1;
        }
    }
    return 0;
}

/* Breadth-first CoreRoot scan. Emits shelves ONLY for verified visible DJI menus,
 * cards, dialogs, toasts, and float windows (checked against the clean framebuffer),
 * plus visible DuThemedControlsMenuItem rows and ViewsText leaves clipped inside
 * those verified panels. Transparent layout containers in open sky are excluded. */
static int ew_bg_is_visible(void *root) {
    if (!root || !U.vmt_bg || !U.count_views || !U.view_at || !U.get_visible) return 1;
    int n = U.count_views(root);
    if (n <= 0 || n > 256) return 1;
    for (int i = 0; i < n; i++) {
        void *v = U.view_at(root, i);
        if (v && vmt_of(v) == U.vmt_bg) {
            if (!U.get_visible(v)) return 0;
            if (U.get_opacity && U.get_opacity(v) < 16) return 0;
            return 1;
        }
    }
    return 1;
}

static void ew_walk_bfs(void *root, const uint32_t *fb, snow_shelf_rect *out, int *nout,
                        int *menu_open_out) {
    if (menu_open_out) *menu_open_out = 0;
    struct {
        void *grp;
        int ox, oy, depth;
        int px0, py0, px1, py1;
        uint8_t in_panel;
        uint8_t in_item;
        uint8_t in_vlist;
    } q[320];
    int head = 0, tail = 0, nodes = 0;
    q[tail++] = (typeof(q[0])){ root, 0, 0, 0, 0, 0, TG_SCREEN_W, TG_SCREEN_H, 0, 0, 0 };

    while (head < tail && nodes < 768 && *nout < SNOW_MAX_SHELVES) {
        void *group = q[head].grp;
        int ox = q[head].ox;
        int oy = q[head].oy;
        int depth = q[head].depth;
        int px0 = q[head].px0;
        int py0 = q[head].py0;
        int px1 = q[head].px1;
        int py1 = q[head].py1;
        uint8_t in_panel = q[head].in_panel;
        uint8_t in_item = q[head].in_item;
        uint8_t in_vlist = q[head].in_vlist;
        head++;

        int n = U.count_views(group);
        if (n <= 0 || n > 256) continue;

        for (int i = 0; i < n && nodes < 768 && *nout < SNOW_MAX_SHELVES; i++) {
            void *v = U.view_at(group, i);
            if (!v) continue;
            void *vmt = vmt_of(v);
            if (!vmt || (U.vmt_bg && vmt == U.vmt_bg)) continue;

            nodes++;
            int is_grp = ew_is_a(v, U.vmt_group);
            int is_txt = in_panel && !in_item && ew_is_a(v, U.vmt_text);
            int is_focus = in_panel && !is_grp && !is_txt &&
                           ((U.vmt_border && ew_is_a(v, U.vmt_border)) ||
                            (U.vmt_frame && ew_is_a(v, U.vmt_frame)));
            if (!is_grp && !is_txt && !is_focus) continue;

            if (is_grp) {
                if (!U.get_visible(v)) continue;
                if (U.get_opacity && U.get_opacity(v) < 24) continue;
            } else if (is_txt) {
                if (!U.text_visible || !U.text_visible(v)) continue;
                if (U.text_opacity && U.text_opacity(v) < 24) continue;
            }

            XRect r = U.get_bounds(v);
            int w = r.x2 - r.x1;
            int h = r.y2 - r.y1;
            if (w <= 0 || h <= 0 || w > TG_SCREEN_W * 2 || h > TG_SCREEN_H * 2) continue;

            int sx0 = ox + r.x1;
            int sy0 = oy + r.y1;
            int sx1 = ox + r.x2;
            int sy1 = oy + r.y2;
            if (sx1 <= 0 || sy1 <= 0 || sx0 >= TG_SCREEN_W || sy0 >= TG_SCREEN_H) continue;

            int is_panel_cand = is_grp && !(w >= 1780 && h >= 940) && w >= 64 && h >= 28 &&
                                sy0 >= 16 && sy0 < TG_SCREEN_H - 16 && ew_is_dji_panel(v);
            int is_vlist = in_panel && is_grp && U.vmt_vlist && ew_is_a(v, U.vmt_vlist);
            int is_menu_item = in_panel && !in_item && is_grp && !is_vlist &&
                               w >= 64 && w <= 1680 && h >= 28 && h <= 240 &&
                               (in_vlist || (U.vmt_menu_item && ew_is_a(v, U.vmt_menu_item)));
            int emit_focus = is_focus && w >= 64 && w <= 1680 && h >= 32 && h <= 240 &&
                             sy0 >= py0 + 10 && sy0 <= py1 - 24;
            int emit_text = is_txt && w >= 48 && w <= 1680 && h >= 18 && h <= 88 &&
                            sy0 >= py0 + 18 && sy0 <= py1 - 18;

            uint8_t child_in_panel = in_panel;
            uint8_t child_in_item = in_item;
            uint8_t child_in_vlist = is_vlist ? 1u : 0u;
            int cpx0 = px0, cpy0 = py0, cpx1 = px1, cpy1 = py1;

            if (is_panel_cand) {
                int cx0 = sx0 < 0 ? 0 : sx0;
                int cx1 = sx1 > TG_SCREEN_W ? TG_SCREEN_W : sx1;
                snow_shelf_rect cand;
                cand.x0 = (int16_t)(cx0 / SNOW_GRID_SCALE);
                cand.x1 = (int16_t)(cx1 / SNOW_GRID_SCALE);
                cand.y = (int16_t)(sy0 / SNOW_GRID_SCALE);
                cand.kind = SNOW_SHELF_WINDOW;
                cand.pad = 0;
                if (cand.x1 - cand.x0 >= 14 && shelf_has_visible_edge(fb, &cand)) {
                    snow_mask_merge(out, nout, SNOW_MAX_SHELVES, &cand, 1);
                    if (menu_open_out &&
                        ((U.vmt_menu && ew_is_a(v, U.vmt_menu)) ||
                         (U.vmt_dialog && ew_is_a(v, U.vmt_dialog)))) {
                        *menu_open_out = 1;
                    }
                    child_in_panel = 1;
                    child_in_item = 0;
                    child_in_vlist = 0;
                    cpx0 = cx0;
                    cpy0 = sy0;
                    cpx1 = cx1;
                    cpy1 = sy1 > TG_SCREEN_H ? TG_SCREEN_H : sy1;
                }
            } else if (is_menu_item) {
                if (sy0 >= py0 + 14 && sy0 <= py1 - 24) {
                    int cx0 = sx0 + 10;
                    int cx1 = sx1 - 10;
                    if (cx0 < px0 + 8) cx0 = px0 + 8;
                    if (cx1 > px1 - 8) cx1 = px1 - 8;
                    if (cx0 < 0) cx0 = 0;
                    if (cx1 > TG_SCREEN_W) cx1 = TG_SCREEN_W;
                    snow_shelf_rect cand;
                    cand.x0 = (int16_t)(cx0 / SNOW_GRID_SCALE);
                    cand.x1 = (int16_t)(cx1 / SNOW_GRID_SCALE);
                    cand.y = (int16_t)(sy0 / SNOW_GRID_SCALE);
                    cand.kind = SNOW_SHELF_TEXT;
                    cand.pad = 0;
                    if (cand.x1 - cand.x0 >= 16) {
                        snow_mask_merge(out, nout, SNOW_MAX_SHELVES, &cand, 1);
                    }
                }
                child_in_item = 1;
            } else if (emit_focus) {
                int cx0 = sx0 + 4;
                int cx1 = sx1 - 4;
                if (cx0 < px0 + 4) cx0 = px0 + 4;
                if (cx1 > px1 - 4) cx1 = px1 - 4;
                if (cx0 < 0) cx0 = 0;
                if (cx1 > TG_SCREEN_W) cx1 = TG_SCREEN_W;
                snow_shelf_rect cand;
                cand.x0 = (int16_t)(cx0 / SNOW_GRID_SCALE);
                cand.x1 = (int16_t)(cx1 / SNOW_GRID_SCALE);
                cand.y = (int16_t)(sy0 / SNOW_GRID_SCALE);
                cand.kind = SNOW_SHELF_TEXT;
                cand.pad = 0;
                if (cand.x1 - cand.x0 >= 16 && shelf_has_visible_edge(fb, &cand)) {
                    snow_mask_merge(out, nout, SNOW_MAX_SHELVES, &cand, 1);
                }
            } else if (emit_text) {
                int cx0 = sx0 < px0 ? px0 : sx0;
                int cx1 = sx1 > px1 ? px1 : sx1;
                if (cx0 < 0) cx0 = 0;
                if (cx1 > TG_SCREEN_W) cx1 = TG_SCREEN_W;
                snow_shelf_rect cand;
                cand.x0 = (int16_t)(cx0 / SNOW_GRID_SCALE);
                cand.x1 = (int16_t)(cx1 / SNOW_GRID_SCALE);
                cand.y = (int16_t)(sy0 / SNOW_GRID_SCALE);
                cand.kind = SNOW_SHELF_TEXT;
                cand.pad = 0;
                if (cand.x1 - cand.x0 >= 14 && shelf_has_visible_edge(fb, &cand)) {
                    snow_mask_merge(out, nout, SNOW_MAX_SHELVES, &cand, 1);
                }
            }

            if (is_grp && depth < 9 && tail < 320) {
                q[tail++] = (typeof(q[0])){
                    v, sx0, sy0, depth + 1, cpx0, cpy0, cpx1, cpy1,
                    child_in_panel, child_in_item, child_in_vlist
                };
            }
        }
    }
}

/* ---- UI thread 30 fps tick (ZERO EW invalidation!) ------------------------ */

static void ui_step(void *arg) {
    (void)arg;
    uint64_t t_start = mono_us();
    snow_cfg cfg = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
    void *root = __atomic_load_n(&g_root, __ATOMIC_ACQUIRE);
    int hidden = g_disp && g_disp->gui_hidden && g_disp->gui_hidden();

    if (!cfg.enabled || hidden || !root) {
        snow_patch_restore(&g_patch);
        __atomic_store_n(&g_flight_hidden, 0, __ATOMIC_RELEASE);
        g_last_flight_hide = 0;
        g_ui_ticks = 0;
        memset(&g_perf, 0, sizeof g_perf);
        __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
        return;
    }

    unsigned long cur_frames = g_disp && g_disp->frames ? g_disp->frames() : 0;
    refresh_front_fb(cur_frames);
    uint32_t *fb = pick_front_fb();
    if (!fb) {
        __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
        return;
    }

    if (!g_sim_ready) {
        uint32_t seed = 0x534E4F57u ^ (uint32_t)t_start ^ (uint32_t)(t_start >> 16);
        snow_sim_init(&g_sim, &cfg, seed);
        snow_patch_init(&g_patch);
        g_sim_ready = 1;
    } else if (memcmp(&g_sim.cfg, &cfg, sizeof cfg) != 0) {
        snow_sim_set_config(&g_sim, &cfg);
    }

    int ew_ready = ew_ui_load() > 0;
    g_ui_ticks++;
    int rescan_ew = (g_ui_ticks == 1u) || ((g_ui_ticks % 3u) == 0u && cur_frames != g_last_ui_frames);
    if (rescan_ew && ew_ready) {
        uint64_t te0 = mono_us();
        /* Verify candidate EW shelves against the clean (un-stamped) framebuffer. */
        snow_patch_restore(&g_patch);
        g_last_ui_frames = cur_frames;
        g_ew_nshelves = 0;
        ew_walk_bfs(root, fb, g_ew_shelves, &g_ew_nshelves, &g_ew_menu_open);
        g_perf.sum_ew_us += mono_us() - te0;
        g_perf.ew_runs++;
    }

    int ext_changed = 0;
    int ext_count = 0;
    snow_shelf_rect merged[SNOW_MAX_SHELVES];
    int nmerged = 0;

    pthread_mutex_lock(&g_ext_mu);
    ext_count = g_ext_nshelves;
    if (g_ext_epoch != g_ui_ext_epoch) {
        g_ui_ext_epoch = g_ext_epoch;
        ext_changed = 1;
    }
    if (ext_changed || rescan_ew) {
        snow_mask_merge(merged, &nmerged, SNOW_MAX_SHELVES, g_ext_shelves, g_ext_nshelves);
    }
    pthread_mutex_unlock(&g_ext_mu);

    if (ext_changed || rescan_ew) {
        snow_mask_merge(merged, &nmerged, SNOW_MAX_SHELVES, g_ew_shelves, g_ew_nshelves);
        snow_sim_set_shelves(&g_sim, merged, nmerged);
    }

    /* Hide in flight: keep live FPV video (DJI O4/O3 or Analog, where idle
     * DuBackgroundBackgroundLayer is hidden) 100% clear whenever no menu is open. */
    int bg_vis = ew_ready ? ew_bg_is_visible(root) : 1;
    int menu_open = (ext_count > 0) || (g_ew_menu_open > 0);
    int flight_hide = snow_should_hide_in_flight(cfg.hide_in_flight, bg_vis, menu_open);
    __atomic_store_n(&g_flight_hidden, flight_hide, __ATOMIC_RELEASE);
    if (flight_hide != g_last_flight_hide) {
        g_last_flight_hide = flight_hide;
        TG_LOG(H, TG_INFO, "hide in flight: %s",
               flight_hide ? "active (live FPV video)" : "resumed");
    }
    if (flight_hide) {
        snow_patch_restore(&g_patch);
        __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
        return;
    }

    if (__atomic_exchange_n(&g_shake_pending, 0, __ATOMIC_ACQ_REL)) {
        snow_sim_shake(&g_sim);
    }

    if (cfg.head_tracking) {
        uint32_t iw = __atomic_load_n(&g_imu_word, __ATOMIC_ACQUIRE);
        snow_sim_set_imu(&g_sim, snow_imu_unpack_wind(iw), snow_imu_unpack_pitch(iw));
    } else {
        snow_sim_set_imu(&g_sim, 0, SNOW_IMU_PITCH_NEUTRAL);
    }

    uint64_t ts0 = mono_us();
    snow_sim_step(&g_sim);
    uint64_t sim_us = mono_us() - ts0;

    uint64_t tp0 = mono_us();
    sync_snow_exclusions();
    uint32_t px_n = snow_patch_stamp(&g_patch, &g_sim, fb, TG_SCREEN_W, TG_SCREEN_H, TG_SCREEN_W);
    uint64_t patch_us = mono_us() - tp0;

    uint64_t t_end = mono_us();
    if (g_perf.win_start_us == 0) g_perf.win_start_us = t_start;
    g_perf.frames++;
    g_perf.sum_ui_us += (t_end - t_start);
    g_perf.sum_sim_us += sim_us;
    g_perf.sum_patch_us += patch_us;
    g_perf.sum_px += px_n;

    if (t_end - g_perf.win_start_us >= 5000000ULL && g_perf.frames > 0) {
        uint64_t span_ms = (t_end - g_perf.win_start_us) / 1000ULL;
        uint32_t fps_x10 = span_ms > 0 ? (uint32_t)((g_perf.frames * 10000ULL) / span_ms) : 0u;
        uint32_t f = g_perf.frames;
        uint32_t avg_ew = g_perf.ew_runs > 0 ? (uint32_t)(g_perf.sum_ew_us / g_perf.ew_runs) : 0u;
        uint32_t iw_log = __atomic_load_n(&g_imu_word, __ATOMIC_RELAXED);
        TG_LOG(H, TG_INFO,
               "perf fps=%u.%u ui_us=%u (sim=%u patch=%u ew=%u) px=%u ew_redraws=%u mask_us=%u shelves=%d(ew=%d ext=%d) theme=%u imu=%d(pkt=%u w=%d p=%d)",
               fps_x10 / 10u, fps_x10 % 10u,
               (uint32_t)(g_perf.sum_ui_us / f),
               (uint32_t)(g_perf.sum_sim_us / f),
               (uint32_t)(g_perf.sum_patch_us / f),
               avg_ew, (uint32_t)(g_perf.sum_px / f), g_perf.ew_redraws,
               __atomic_load_n(&g_last_mask_us, __ATOMIC_RELAXED),
               (int)g_sim.shelf_count, g_ew_nshelves, ext_count,
               (unsigned)cfg.theme, __atomic_load_n(&g_imu_connected, __ATOMIC_RELAXED),
               __atomic_load_n(&g_imu_samples, __ATOMIC_RELAXED),
               (int)snow_imu_unpack_wind(iw_log), (int)snow_imu_unpack_pitch(iw_log));
        memset(&g_perf, 0, sizeof g_perf);
        g_perf.win_start_us = t_end;
    }

    __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
}

/* ---- Pacing, IMU hub & control/mask worker thread (30 fps, 0 disk writes) -- */

static void ctl_drain(int *ctl_fd, uint32_t *last_req_id, int *ctl_errs) {
    if (*ctl_fd < 0) return;
    for (int b = 0; b < 16; b++) {
        snow_ctl_pkt pkt;
        ssize_t r = recv(*ctl_fd, &pkt, sizeof pkt, 0);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
            if (++(*ctl_errs) >= 8) {
                TG_LOG(H, TG_WARN, "ctl socket closed after errors: %s", strerror(errno));
                close(*ctl_fd);
                *ctl_fd = -1;
            }
            break;
        }
        *ctl_errs = 0;
        if (r == (ssize_t)sizeof pkt && pkt.magic == TG_SNOW_CTL_MAGIC &&
            pkt.req_id != 0 && pkt.req_id != *last_req_id &&
            pkt.cmd == SNOW_CMD_SHAKE) {
            *last_req_id = pkt.req_id;
            __atomic_store_n(&g_shake_pending, 1, __ATOMIC_RELEASE);
        }
    }
}

static void hub_schedule_retry(uint64_t now_us, uint64_t *next_try_us, uint64_t *backoff_us) {
    *next_try_us = now_us + *backoff_us;
    if (*backoff_us < 8000000ULL) {
        *backoff_us *= 2ULL;
        if (*backoff_us > 8000000ULL) *backoff_us = 8000000ULL;
    }
}

static void hub_disconnect(int *hub_fd, snow_imu_state *imu, uint64_t now_us,
                           uint64_t *next_try_us, uint64_t *backoff_us, int *err_logged) {
    if (*hub_fd >= 0) {
        tg_hub_close(*hub_fd);
        *hub_fd = -1;
    }
    __atomic_store_n(&g_imu_connected, 0, __ATOMIC_RELEASE);
    snow_imu_reset_stream(imu);
    if (!*err_logged) {
        *err_logged = 1;
        TG_LOG(H, TG_INFO, "head tracking paused: core.hub IMU disconnected; continuing silently");
    }
    hub_schedule_retry(now_us, next_try_us, backoff_us);
}

static int hub_try_connect(snow_imu_state *imu, uint64_t now_us,
                           uint64_t *next_try_us, uint64_t *backoff_us, int *err_logged) {
    tg_hub_welcome w;
    int st = TG_HUB_OK;
    int fd = tg_hub_open("snow", &w, &st);
    if (fd < 0) {
        if (!*err_logged) {
            *err_logged = 1;
            TG_LOG(H, TG_INFO, "head tracking unavailable (%s); continuing normally",
                   tg_hub_strerror(st));
        }
        hub_schedule_retry(now_us, next_try_us, backoff_us);
        return -1;
    }
    if (!(w.topics & (1u << TG_HUB_TOPIC_IMU))) {
        tg_hub_close(fd);
        if (!*err_logged) {
            *err_logged = 1;
            TG_LOG(H, TG_INFO, "head tracking unavailable (no IMU topic); continuing normally");
        }
        hub_schedule_retry(now_us, next_try_us, backoff_us);
        return -1;
    }
    int sub_st = tg_hub_subscribe(fd, TG_HUB_TOPIC_IMU);
    if (sub_st != TG_HUB_OK) {
        tg_hub_close(fd);
        if (!*err_logged) {
            *err_logged = 1;
            TG_LOG(H, TG_INFO, "head tracking subscribe failed (%s); continuing normally",
                   tg_hub_strerror(sub_st));
        }
        hub_schedule_retry(now_us, next_try_us, backoff_us);
        return -1;
    }
    *backoff_us = 1000000ULL;
    *err_logged = 0;
    snow_imu_reset_stream(imu);
    __atomic_store_n(&g_imu_connected, 1, __ATOMIC_RELEASE);
    TG_LOG(H, TG_INFO, "head tracking connected (core.hub IMU)");
    return fd;
}

static void *worker(void *arg) {
    (void)arg;
    const uint64_t frame_us = 1000000ULL / (uint64_t)(TG_SNOW_FPS > 0 ? TG_SNOW_FPS : 20);
    const struct timespec ts_idle = { 0, 200 * 1000 * 1000L };

    int ctl_fd = ctl_open();
    if (ctl_fd < 0) {
        TG_LOG(H, TG_WARN, "ctl socket bind failed: %s", strerror(errno));
    }
    uint32_t last_req_id = 0;
    int ctl_errs = 0;

    int hub_fd = -1;
    snow_imu_state imu;
    snow_imu_init(&imu);
    uint64_t next_hub_try_us = 0;
    uint64_t hub_backoff_us = 1000000ULL;
    int hub_err_logged = 0;

    pop_reader pop = { .fd = -1 };
    pop_reader ovl = { .fd = -1 };
    snprintf(pop.data_path, sizeof pop.data_path, "%s/%s", TG_PATH_RUN, TG_FILE_POPUP);
    snprintf(pop.lock_path, sizeof pop.lock_path, "%s/%s", TG_PATH_RUN, TG_FILE_POPUP_LOCK);
    snprintf(ovl.data_path, sizeof ovl.data_path, "%s/%s", TG_PATH_RUN, TG_FILE_OVERLAY);
    snprintf(ovl.lock_path, sizeof ovl.lock_path, "%s/%s", TG_PATH_RUN, TG_FILE_OVERLAY_LOCK);

    int post_errs = 0;
    int was_active = 0;
    uint64_t next_tick_us = 0;

    for (;;) {
        snow_cfg cfg = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
        int hidden = g_disp && g_disp->gui_hidden && g_disp->gui_hidden();
        int running = cfg.enabled && !hidden && __atomic_load_n(&g_root, __ATOMIC_ACQUIRE) != NULL;
        uint64_t now_us = mono_us();

        /* Manage optional core.hub IMU subscription (paused while hidden in flight). */
        int imu_want = running && cfg.head_tracking && !__atomic_load_n(&g_flight_hidden, __ATOMIC_ACQUIRE);
        if (imu_want) {
            if (hub_fd < 0 && now_us >= next_hub_try_us) {
                hub_fd = hub_try_connect(&imu, now_us, &next_hub_try_us,
                                         &hub_backoff_us, &hub_err_logged);
                now_us = mono_us();
            }
        } else {
            if (hub_fd >= 0) {
                tg_hub_close(hub_fd);
                hub_fd = -1;
                __atomic_store_n(&g_imu_connected, 0, __ATOMIC_RELEASE);
            }
            snow_imu_init(&imu);
            hub_backoff_us = 1000000ULL;
            hub_err_logged = 0;
            next_hub_try_us = 0;
            __atomic_store_n(&g_imu_word, snow_imu_pack(0, SNOW_IMU_PITCH_NEUTRAL), __ATOMIC_RELEASE);
        }

        if (running) {
            if (next_tick_us == 0) next_tick_us = now_us + frame_us;
            while (now_us < next_tick_us) {
                struct pollfd pfds[2];
                nfds_t npfds = 0;
                int ctl_idx = -1, hub_idx = -1;
                if (ctl_fd >= 0) {
                    ctl_idx = (int)npfds;
                    pfds[npfds].fd = ctl_fd;
                    pfds[npfds].events = POLLIN;
                    pfds[npfds].revents = 0;
                    npfds++;
                }
                if (hub_fd >= 0) {
                    hub_idx = (int)npfds;
                    pfds[npfds].fd = hub_fd;
                    pfds[npfds].events = POLLIN;
                    pfds[npfds].revents = 0;
                    npfds++;
                }
                uint64_t rem_us = next_tick_us - now_us;
                if (rem_us > frame_us) rem_us = frame_us;
                struct timespec wait_ts;
                wait_ts.tv_sec = (time_t)(rem_us / 1000000ULL);
                wait_ts.tv_nsec = (long)((rem_us % 1000000ULL) * 1000ULL);
                if (npfds > 0) {
                    int pr = ppoll(pfds, npfds, &wait_ts, NULL);
                    now_us = mono_us();
                    if (pr > 0) {
                        if (ctl_idx >= 0 && (pfds[ctl_idx].revents & POLLIN)) {
                            ctl_drain(&ctl_fd, &last_req_id, &ctl_errs);
                        }
                        if (hub_idx >= 0 && (pfds[hub_idx].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
                            int drained = 0;
                            int disconnected = 0;
                            for (int k = 0; k < 32; k++) {
                                tg_hub_msg m;
                                int r = tg_hub_recv(hub_fd, &m, 0);
                                if (r < 0) {
                                    disconnected = 1;
                                    break;
                                }
                                if (r == 0) break;
                                drained++;
                                if (m.hdr.type == TG_HUB_SAMPLE && m.hdr.topic == TG_HUB_TOPIC_IMU) {
                                    if (snow_imu_sample(&imu, m.u.imu.w, m.u.imu.x,
                                                        m.u.imu.y, m.u.imu.z, m.u.imu.t_us)) {
                                        __atomic_store_n(&g_shake_pending, 1, __ATOMIC_RELEASE);
                                        TG_LOG(H, TG_INFO, "head shake avalanche triggered (shakes=%u)", imu.shake_count);
                                    }
                                } else if (m.hdr.type == TG_HUB_EVENT) {
                                    snow_imu_reset_stream(&imu);
                                }
                            }
                            if (disconnected || (!drained && (pfds[hub_idx].revents & (POLLHUP | POLLERR | POLLNVAL)))) {
                                hub_disconnect(&hub_fd, &imu, now_us,
                                               &next_hub_try_us, &hub_backoff_us, &hub_err_logged);
                            }
                        }
                    } else if (pr < 0 && errno != EINTR) {
                        break;
                    }
                } else {
                    nanosleep(&wait_ts, NULL);
                    now_us = mono_us();
                }
            }
            next_tick_us += frame_us;
            if (next_tick_us + frame_us < now_us) next_tick_us = now_us + frame_us;

            if (cfg.head_tracking) {
                snow_imu_tick_decay(&imu, now_us);
                __atomic_store_n(&g_imu_samples, imu.sample_count, __ATOMIC_RELAXED);
                __atomic_store_n(&g_imu_word,
                                 snow_imu_pack((int16_t)imu.wind_fp, (int16_t)imu.pitch_scale_fp),
                                 __ATOMIC_RELEASE);
            }
        } else {
            next_tick_us = 0;
            __atomic_store_n(&g_imu_samples, 0u, __ATOMIC_RELAXED);
            if (ctl_fd >= 0) {
                struct pollfd p = { .fd = ctl_fd, .events = POLLIN, .revents = 0 };
                if (poll(&p, 1, 200) > 0 && (p.revents & POLLIN)) {
                    ctl_drain(&ctl_fd, &last_req_id, &ctl_errs);
                }
            } else {
                nanosleep(&ts_idle, NULL);
            }
        }

        if (!running && !was_active) continue;

        /* Post the 30 fps UI tick FIRST right on the deadline so popup mask scans
         * run in the inter-frame slack and NEVER introduce frame pacing jitter. */
        if (!__atomic_load_n(&g_ui_pending, __ATOMIC_ACQUIRE) && g_disp && g_disp->ui_post) {
            __atomic_store_n(&g_ui_pending, 1, __ATOMIC_RELEASE);
            if (g_disp->ui_post(ui_step, NULL) < 0) {
                __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
                if (++post_errs == 10) {
                    TG_LOG(H, TG_WARN, "ui_post queue busy; backing off");
                }
                if (post_errs >= 10) nanosleep(&ts_idle, NULL);
            } else {
                post_errs = 0;
                was_active = running;
            }
        }

        if (running) {
            uint64_t scan_now = mono_us();
            int p_chg = pop_reader_poll(&pop, scan_now);
            int o_chg = pop_reader_poll(&ovl, scan_now);
            if (p_chg || o_chg) {
                snow_shelf_rect combined[SNOW_MAX_SHELVES];
                int ncomb = 0;
                snow_mask_merge(combined, &ncomb, SNOW_MAX_SHELVES, pop.shelves, pop.nshelves);
                snow_mask_merge(combined, &ncomb, SNOW_MAX_SHELVES, ovl.shelves, ovl.nshelves);
                pthread_mutex_lock(&g_ext_mu);
                g_ext_nshelves = ncomb;
                if (ncomb > 0) memcpy(g_ext_shelves, combined, (size_t)ncomb * sizeof combined[0]);
                g_ext_epoch++;
                pthread_mutex_unlock(&g_ext_mu);
            }
        } else if (was_active) {
            pop_reader_close(&pop);
            pop_reader_close(&ovl);
            pthread_mutex_lock(&g_ext_mu);
            g_ext_nshelves = 0;
            g_ext_epoch++;
            pthread_mutex_unlock(&g_ext_mu);
        }
    }

    return NULL;
}

/* ---- Module entry point --------------------------------------------------- */

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    g_disp = (const tg_display_api *)H->service_get(TG_SERVICE_DISPLAY, TG_DISPLAY_VERSION);
    if (!g_disp || !g_disp->ui_post) {
        TG_LOG(H, TG_ERROR, "core.display service v%d unavailable", TG_DISPLAY_VERSION);
        return -1;
    }

    load_config();
    g_zones = tg_gfx0_zones_acquire(host);
    if (g_zones && g_zones->set_evict) {
        g_zones->set_evict(TG_GFX0_SLOT_SNOW, on_zone_evict, NULL);
    }
    __atomic_store_n(&g_active, 1, __ATOMIC_RELEASE);

    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&t, &attr, worker, NULL);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        TG_LOG(H, TG_ERROR, "cannot start snow worker thread");
        __atomic_store_n(&g_active, 0, __ATOMIC_RELEASE);
        return -1;
    }

    snow_cfg c = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
    TG_LOG(H, TG_INFO, "ready (enabled=%u density=%u wind=%u accum=%u theme=%u head_tracking=%u hide_in_flight=%u)",
           c.enabled, c.density, c.wind, c.accumulation, c.theme, c.head_tracking, c.hide_in_flight);
    return 0;
}
