/*
 * lookup.c — ultra-lightweight head-pitch & roll posture reminder mod for
 * DJI Goggles 3 (runs inside dji_glasses).
 *
 * Architecture:
 *  - Zero Embedded Wizard redraws: never calls CoreGroup__InvalidateArea,
 *    never adds EW widgets, 100% input passthrough, 0 eMMC flash writes.
 *  - Subscribes to core.hub TG_HUB_TOPIC_IMU (100 Hz) while enabled & GUI visible,
 *    with 1 s -> 8 s exponential backoff and one-shot outage logging.
 *  - Directly patches gfx0 scanout dmabuf on ew_gui_thread (20 Hz max, skipped
 *    when visuals are steady) via lookup_patch_stamp() and restores clean pixels
 *    bit-for-bit in reverse order before every EW update or menu/GUI hide.
 *  - RAM-only abstract-namespace AF_UNIX sockets for Set neutral (\0tg.lookup.ctl)
 *    and optional soft piezo reminder (\0tg.lookup.beep.sock).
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
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "tg.h"
#include "tg_hub.h"

#include "lookup_beep.h"
#include "lookup_ctl_proto.h"
#include "lookup_imu.h"
#include "lookup_patch.h"

TG_MOD("lookup");

#define FRAME_BYTES ((size_t)TG_SCREEN_W * (size_t)TG_SCREEN_H * 4u)
#define MAX_FB      4

static const tg_host *H;
static const tg_display_api *g_disp;
static volatile int g_active;
static void *volatile g_root;

static volatile uint32_t g_cfg_word;
static volatile uint64_t g_vis_word;
static volatile int g_ew_menu_open;
static volatile int g_popup_open;
static volatile int g_menu_hidden;
static volatile int g_ui_pending;

static volatile int g_imu_connected;
static volatile uint32_t g_imu_samples;
static volatile uint32_t g_imu_alerts;

static uint64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

/* ---- O(1) DJI menu / dialog / drawer detection (UI thread only) ----------- */

static struct {
    int (*count_views)(void *);
    void *(*view_at)(void *, int);
    unsigned char (*get_visible)(void *);
    void *vmt_osd;
    void *vmt_dialogs;
    void *vmt_drawer;
    void *vmt_gripper;
} U;
static int g_u_ok = -1;
static void *g_ul_root;
static void *g_ul_osd;
static void *g_ul_dialogs;
static void *g_ul_drawer;

static void *vmt_of(void *obj) {
    return obj ? *(void **)obj : NULL;
}

static int ew_ui_load(void) {
    if (g_u_ok >= 0) return g_u_ok;
#define S(f, n) (*(void **)&U.f = dlsym(RTLD_DEFAULT, n))
    g_u_ok = S(count_views, "CoreGroup_CountViews") &&
             S(view_at, "CoreGroup_GetViewAtIndex") &&
             S(get_visible, "CoreGroup_OnGetVisible") &&
             S(vmt_osd, "__vmt_DuOSDOALayer") &&
             S(vmt_dialogs, "__vmt_DuGlobalDialogsGlobalDialogLayer") &&
             S(vmt_drawer, "__vmt_DuDrawerContainer") &&
             S(vmt_gripper, "__vmt_DuThemedControlsDrawerGripper");
#undef S
    if (!g_u_ok) {
        TG_LOG(H, TG_INFO, "EW layer symbols unavailable; Hide in menu uses popup.lock only");
    }
    return g_u_ok;
}

static void ew_find_layers(void *root) {
    g_ul_root = root;
    g_ul_osd = NULL;
    g_ul_dialogs = NULL;
    g_ul_drawer = NULL;
    int n = U.count_views(root);
    if (n <= 0 || n > 256) return;
    for (int i = 0; i < n; i++) {
        void *v = U.view_at(root, i);
        void *vmt = vmt_of(v);
        if (vmt == U.vmt_osd) g_ul_osd = v;
        else if (vmt == U.vmt_dialogs) g_ul_dialogs = v;
        else if (vmt == U.vmt_drawer) g_ul_drawer = v;
    }
}

static int drawer_open(void *drawer) {
    static struct { void *vmt; int content; } seen[16];
    static int nseen;
    int n = U.count_views(drawer);
    if (n <= 0 || n > 128) return 0;
    for (int i = 0; i < n; i++) {
        void *vmt = vmt_of(U.view_at(drawer, i));
        if (!vmt || vmt == U.vmt_gripper) continue;
        int k = 0;
        while (k < nseen && seen[k].vmt != vmt) k++;
        if (k == nseen) {
            Dl_info di;
            int content = dladdr(vmt, &di) && di.dli_sname &&
                          strncmp(di.dli_sname, "__vmt_Du", 8) == 0;
            if (nseen < 16) {
                seen[nseen].vmt = vmt;
                seen[nseen].content = content;
                nseen++;
            }
            if (content) return 1;
            continue;
        }
        if (seen[k].content) return 1;
    }
    return 0;
}

static int ew_menu_is_open(void *root) {
    if (!root || ew_ui_load() <= 0) return 0;
    if (root != g_ul_root) ew_find_layers(root);
    return (g_ul_osd && !U.get_visible(g_ul_osd)) ||
           (g_ul_dialogs && U.get_visible(g_ul_dialogs)) ||
           (g_ul_drawer && drawer_open(g_ul_drawer));
}

/* ---- Direct scanout framebuffer tracking (UI thread only) ----------------- */

static uint32_t *g_fbs[MAX_FB];
static int g_nfbs;
static uint32_t *g_front_fb;
static uint64_t g_pre_hash[MAX_FB];
static int g_fb_flip_pending;
static unsigned long g_last_fb_frames;
static int g_fb_logged;

static lookup_patch_state g_patch;

static struct {
    uint64_t win_start_us;
    uint32_t ui_calls;
    uint32_t stamps;
    uint32_t ew_redraws;
    uint64_t sum_ui_us;
    uint64_t sum_patch_us;
    uint64_t sum_px;
} g_perf;

static uint64_t fb_sample_hash(const uint32_t *fb) {
    uint64_t h = 0xCBF29CE484222325ULL;
    for (int gy = 0; gy < 8; gy++) {
        size_t y = (size_t)(64 + gy * 136);
        for (int gx = 0; gx < 8; gx++) {
            size_t x = (size_t)(120 + gx * 240);
            h ^= (uint64_t)fb[y * TG_SCREEN_W + x];
            h *= 0x100000001B3ULL;
        }
    }
    return h;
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

static uint32_t *pick_front_fb(unsigned long cur_frames) {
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
                       i, g_nfbs, (void *)g_front_fb, TG_LOOKUP_FPS);
            }
            return g_front_fb;
        }
    }
    /* Transparent gfx0 over live FPV video (all pixels 0 once GUI pushed >= 1 frame). */
    if (cur_frames > 0 && g_nfbs > 0) {
        g_front_fb = g_fbs[0];
        if (!g_fb_logged++) {
            TG_LOG(H, TG_INFO, "direct scanout transparent fpv fb ready (idx=0/%d, %p)",
                   g_nfbs, (void *)g_front_fb);
        }
        return g_front_fb;
    }
    return NULL;
}

static void refresh_front_fb(unsigned long cur_frames) {
    if (g_nfbs == 0 && discover_fbs() == 0) return;
    if (!g_fb_flip_pending && cur_frames == g_last_fb_frames && g_front_fb) return;

    lookup_patch_restore(&g_patch);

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
        uint32_t *other = (g_front_fb == g_fbs[0]) ? g_fbs[1] : g_fbs[0];
        if (!fb_is_blank(other) || cur_frames > 0) g_front_fb = other;
    }

    g_fb_flip_pending = 0;
    g_last_fb_frames = cur_frames;
}

/* ---- Live configuration helpers ------------------------------------------- */

static uint32_t pack_cfg(const lookup_cfg *c) {
    return ((uint32_t)(c->enabled & 1u)) |
           (((uint32_t)(c->top_glow & 1u)) << 1) |
           (((uint32_t)(c->center_reticle & 1u)) << 2) |
           (((uint32_t)(c->beep_alert & 1u)) << 3) |
           (((uint32_t)(c->hide_in_menu & 1u)) << 4) |
           (((uint32_t)c->pitch_thresh_deg) << 8) |
           (((uint32_t)c->delay_ms) << 16);
}

static lookup_cfg unpack_cfg(uint32_t w) {
    lookup_cfg c;
    c.enabled = (uint8_t)(w & 1u);
    c.top_glow = (uint8_t)((w >> 1) & 1u);
    c.center_reticle = (uint8_t)((w >> 2) & 1u);
    c.beep_alert = (uint8_t)((w >> 3) & 1u);
    c.hide_in_menu = (uint8_t)((w >> 4) & 1u);
    c.pitch_thresh_deg = (uint8_t)((w >> 8) & 0xFFu);
    c.delay_ms = (uint16_t)((w >> 16) & 0xFFFFu);
    if (c.pitch_thresh_deg < 10u || c.pitch_thresh_deg > 25u) c.pitch_thresh_deg = 15u;
    if (c.delay_ms < 1000u || c.delay_ms > 5000u) c.delay_ms = 2000u;
    return c;
}

static uint8_t parse_bool_on(const char *s, uint8_t fallback) {
    if (!s || !*s) return fallback;
    if (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "Off") || !strcmp(s, "off")) return 0;
    return 1;
}

static uint8_t parse_pitch_thresh(const char *s) {
    int v = (s && *s) ? atoi(s) : 15;
    if (v < 10) v = 10;
    if (v > 25) v = 25;
    return (uint8_t)v;
}

static uint16_t parse_delay_ms(const char *s) {
    if (!s || !*s) return 2000u;
    int sec = atoi(s);
    if (sec <= 1) return 1000u;
    if (sec == 2) return 2000u;
    if (sec == 3) return 3000u;
    if (sec >= 5) return 5000u;
    return (uint16_t)(sec * 1000);
}

static void load_config(void) {
    static const char *const keys[7] = {
        "enabled", "pitch_threshold", "delay", "top_glow",
        "center_reticle", "beep_alert", "hide_in_menu"
    };
    char v0[32] = "1", v1[32] = "15", v2[32] = "2 s", v3[32] = "1",
         v4[32] = "1", v5[32] = "0", v6[32] = "1";
    char *outs[7] = { v0, v1, v2, v3, v4, v5, v6 };

    for (int i = 0; i < 7; i++) {
        H->cfg_get(NULL, keys[i], outs[i], (int)sizeof v0);
    }

    lookup_cfg c;
    memset(&c, 0, sizeof c);
    c.enabled = parse_bool_on(v0, 1);
    c.pitch_thresh_deg = parse_pitch_thresh(v1);
    c.delay_ms = parse_delay_ms(v2);
    c.top_glow = parse_bool_on(v3, 1);
    c.center_reticle = parse_bool_on(v4, 1);
    c.beep_alert = parse_bool_on(v5, 0);
    c.hide_in_menu = parse_bool_on(v6, 1);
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
        lookup_patch_restore(&g_patch);
        if (g_nfbs == 0) discover_fbs();
        for (int i = 0; i < g_nfbs; i++) g_pre_hash[i] = fb_sample_hash(g_fbs[i]);
        g_fb_flip_pending = 1;
        g_perf.ew_redraws++;
    } else if (active && !need && g_fb_flip_pending) {
        lookup_cfg cfg = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
        int ew_menu = ew_menu_is_open(root);
        __atomic_store_n(&g_ew_menu_open, ew_menu, __ATOMIC_RELEASE);
        int menu_hidden = cfg.hide_in_menu &&
                          (ew_menu || __atomic_load_n(&g_popup_open, __ATOMIC_ACQUIRE));
        __atomic_store_n(&g_menu_hidden, menu_hidden, __ATOMIC_RELEASE);

        int hidden = g_disp && g_disp->gui_hidden && g_disp->gui_hidden();
        unsigned long cur_frames = g_disp && g_disp->frames ? g_disp->frames() : 0;
        refresh_front_fb(cur_frames);
        lookup_visual vis = lookup_vis_unpack(__atomic_load_n(&g_vis_word, __ATOMIC_ACQUIRE));
        if (cfg.enabled && !hidden && !menu_hidden && vis.visible) {
            uint32_t *fb = pick_front_fb(cur_frames);
            if (fb) lookup_patch_stamp(&g_patch, &vis, fb, TG_SCREEN_W, TG_SCREEN_H, TG_SCREEN_W);
        }
    }
    return need;
}

typedef void *(*begin_update_fn)(void *root);
__attribute__((visibility("default"))) void *CoreRoot__BeginUpdate(void *root) {
    static begin_update_fn real;
    if (!real) real = (begin_update_fn)dlsym(RTLD_NEXT, "CoreRoot__BeginUpdate");
    if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) {
        lookup_patch_restore(&g_patch);
        for (int i = 0; i < g_nfbs; i++) g_pre_hash[i] = fb_sample_hash(g_fbs[i]);
    }
    return real ? real(root) : NULL;
}

typedef void (*end_update_fn)(void *root);
__attribute__((visibility("default"))) void CoreRoot__EndUpdate(void *root) {
    static end_update_fn real;
    if (!real) real = (end_update_fn)dlsym(RTLD_NEXT, "CoreRoot__EndUpdate");
    if (real) real(root);
    if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) {
        lookup_cfg cfg = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
        int ew_menu = ew_menu_is_open(root);
        __atomic_store_n(&g_ew_menu_open, ew_menu, __ATOMIC_RELEASE);
        int menu_hidden = cfg.hide_in_menu &&
                          (ew_menu || __atomic_load_n(&g_popup_open, __ATOMIC_ACQUIRE));
        __atomic_store_n(&g_menu_hidden, menu_hidden, __ATOMIC_RELEASE);

        int hidden = g_disp && g_disp->gui_hidden && g_disp->gui_hidden();
        if (cfg.enabled && !hidden && !menu_hidden) {
            for (int i = 0; i < g_nfbs; i++) {
                if (fb_sample_hash(g_fbs[i]) != g_pre_hash[i]) {
                    g_front_fb = g_fbs[i];
                    break;
                }
            }
            lookup_visual vis = lookup_vis_unpack(__atomic_load_n(&g_vis_word, __ATOMIC_ACQUIRE));
            if (vis.visible) {
                unsigned long cur_frames = g_disp && g_disp->frames ? g_disp->frames() : 0;
                uint32_t *fb = pick_front_fb(cur_frames);
                if (fb) lookup_patch_stamp(&g_patch, &vis, fb, TG_SCREEN_W, TG_SCREEN_H, TG_SCREEN_W);
            }
        }
    }
}

/* ---- UI-thread step (ZERO EW invalidation!) ------------------------------ */

static void ui_step(void *arg) {
    (void)arg;
    uint64_t t_start = mono_us();
    lookup_cfg cfg = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
    void *root = __atomic_load_n(&g_root, __ATOMIC_ACQUIRE);
    int hidden = g_disp && g_disp->gui_hidden && g_disp->gui_hidden();

    int ew_menu = root ? ew_menu_is_open(root) : 0;
    __atomic_store_n(&g_ew_menu_open, ew_menu, __ATOMIC_RELEASE);
    int menu_hidden = cfg.hide_in_menu &&
                      (ew_menu || __atomic_load_n(&g_popup_open, __ATOMIC_ACQUIRE));
    __atomic_store_n(&g_menu_hidden, menu_hidden, __ATOMIC_RELEASE);

    lookup_visual vis = lookup_vis_unpack(__atomic_load_n(&g_vis_word, __ATOMIC_ACQUIRE));
    if (!cfg.enabled || hidden || !root || menu_hidden || !vis.visible) {
        lookup_patch_restore(&g_patch);
        __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
        return;
    }

    unsigned long cur_frames = g_disp && g_disp->frames ? g_disp->frames() : 0;
    refresh_front_fb(cur_frames);
    uint32_t *fb = pick_front_fb(cur_frames);
    if (!fb) {
        __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
        return;
    }

    uint64_t tp0 = mono_us();
    uint32_t px_n = lookup_patch_stamp(&g_patch, &vis, fb, TG_SCREEN_W, TG_SCREEN_H, TG_SCREEN_W);
    uint64_t patch_us = mono_us() - tp0;
    uint64_t t_end = mono_us();

    if (g_perf.win_start_us == 0) g_perf.win_start_us = t_start;
    g_perf.ui_calls++;
    g_perf.stamps++;
    g_perf.sum_ui_us += (t_end - t_start);
    g_perf.sum_patch_us += patch_us;
    g_perf.sum_px += px_n;

    if (t_end - g_perf.win_start_us >= 10000000ULL && g_perf.ui_calls > 0) {
        uint32_t f = g_perf.ui_calls;
        TG_LOG(H, TG_INFO,
               "perf ui_us=%u patch_us=%u px=%u ew_redraws=%u imu=%d(pkt=%u alerts=%u) p=%.1f r=%.1f glow=%u",
               (uint32_t)(g_perf.sum_ui_us / f),
               (uint32_t)(g_perf.sum_patch_us / f),
               (uint32_t)(g_perf.sum_px / f),
               g_perf.ew_redraws,
               __atomic_load_n(&g_imu_connected, __ATOMIC_RELAXED),
               __atomic_load_n(&g_imu_samples, __ATOMIC_RELAXED),
               __atomic_load_n(&g_imu_alerts, __ATOMIC_RELAXED),
               (double)vis.pitch_d10 * 0.1,
               (double)vis.roll_d10 * 0.1,
               (unsigned)vis.glow_level);
        memset(&g_perf, 0, sizeof g_perf);
        g_perf.win_start_us = t_end;
    }

    __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
}

/* ---- Read-only popup.lock check & abstract control socket (worker) -------- */

static int lock_is_held(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    int held = flock(fd, LOCK_SH | LOCK_NB) != 0;
    if (!held) flock(fd, LOCK_UN);
    close(fd);
    return held;
}

static int ctl_open(void) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    const char *name = TG_LOOKUP_CTL_SOCKET;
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

static void ctl_drain(int *ctl_fd, uint32_t *last_req_id, int *ctl_errs,
                      lookup_imu_state *imu) {
    if (*ctl_fd < 0) return;
    for (int b = 0; b < 16; b++) {
        lookup_ctl_pkt pkt;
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
        if (r != (ssize_t)sizeof pkt || pkt.magic != TG_LOOKUP_CTL_MAGIC ||
            pkt.req_id == 0u || pkt.req_id == *last_req_id) {
            continue;
        }
        *last_req_id = pkt.req_id;
        if (pkt.cmd == LOOKUP_CMD_SET_NEUTRAL) {
            lookup_imu_set_neutral_now(imu);
            TG_LOG(H, TG_INFO, "neutral calibrated (p=%.1f r=%.1f pending=%d)",
                   (double)imu->neutral_pitch_deg, (double)imu->neutral_roll_deg,
                   imu->pending_neutral);
        } else if (pkt.cmd == LOOKUP_CMD_RESET_NEUTRAL) {
            lookup_imu_reset_neutral(imu);
            TG_LOG(H, TG_INFO, "neutral calibration reset to 0.0 / 0.0");
        } else if (pkt.cmd == LOOKUP_CMD_SET_NEUTRAL_DEG) {
            float p_deg = (float)pkt.pitch_d10 * 0.1f;
            float r_deg = (float)pkt.roll_d10 * 0.1f;
            if (lookup_imu_set_neutral_deg(imu, p_deg, r_deg) == 0) {
                TG_LOG(H, TG_INFO, "neutral offset set to p=%.1f r=%.1f",
                       (double)imu->neutral_pitch_deg, (double)imu->neutral_roll_deg);
            }
        }
    }
}

/* ---- core.hub IMU connection management (worker) -------------------------- */

static void hub_disconnect(int *hub_fd, lookup_imu_state *imu, lookup_backoff *bo,
                           uint64_t now_us) {
    if (*hub_fd >= 0) {
        tg_hub_close(*hub_fd);
        *hub_fd = -1;
    }
    __atomic_store_n(&g_imu_connected, 0, __ATOMIC_RELEASE);
    lookup_imu_reset_stream(imu);
    if (lookup_backoff_on_fail(bo, now_us)) {
        TG_LOG(H, TG_INFO, "core.hub IMU disconnected; retrying with backoff");
    }
}

static int hub_try_connect(lookup_imu_state *imu, lookup_backoff *bo, uint64_t now_us) {
    tg_hub_welcome w;
    int st = TG_HUB_OK;
    int fd = tg_hub_open("lookup", &w, &st);
    if (fd < 0) {
        if (lookup_backoff_on_fail(bo, now_us)) {
            TG_LOG(H, TG_INFO, "core.hub IMU unavailable (%s); retrying quietly",
                   tg_hub_strerror(st));
        }
        return -1;
    }
    if (!(w.topics & (1u << TG_HUB_TOPIC_IMU))) {
        tg_hub_close(fd);
        if (lookup_backoff_on_fail(bo, now_us)) {
            TG_LOG(H, TG_INFO, "core.hub has no IMU topic; retrying quietly");
        }
        return -1;
    }
    int sub_st = tg_hub_subscribe(fd, TG_HUB_TOPIC_IMU);
    if (sub_st != TG_HUB_OK) {
        tg_hub_close(fd);
        if (lookup_backoff_on_fail(bo, now_us)) {
            TG_LOG(H, TG_INFO, "core.hub IMU subscribe failed (%s); retrying quietly",
                   tg_hub_strerror(sub_st));
        }
        return -1;
    }
    lookup_backoff_on_ok(bo);
    lookup_imu_reset_stream(imu);
    __atomic_store_n(&g_imu_connected, 1, __ATOMIC_RELEASE);
    TG_LOG(H, TG_INFO, "connected to core.hub IMU (100 Hz)");
    return fd;
}

static uint32_t next_beep_req_id(void) {
    static uint32_t seq;
    if (++seq == 0u) seq = 1u;
    return seq;
}

static void *worker(void *arg) {
    (void)arg;
    const uint64_t frame_us = 1000000ULL / (uint64_t)(TG_LOOKUP_FPS > 0 ? TG_LOOKUP_FPS : 20);
    const struct timespec ts_idle = { 0, 200 * 1000 * 1000L };

    int ctl_fd = ctl_open();
    if (ctl_fd < 0) {
        TG_LOG(H, TG_WARN, "ctl socket bind failed: %s", strerror(errno));
    }
    uint32_t last_req_id = 0u;
    int ctl_errs = 0;
    int beep_fd = -1;

    int hub_fd = -1;
    lookup_imu_state imu;
    lookup_imu_init(&imu);
    lookup_backoff bo;
    lookup_backoff_init(&bo);

    char pop_lock[256];
    const char *run_root = getenv("TG_RUN_ROOT");
    snprintf(pop_lock, sizeof pop_lock, "%s/%s",
             (run_root && *run_root) ? run_root : TG_PATH_RUN, TG_FILE_POPUP_LOCK);

    uint64_t next_tick_us = 0ULL;
    uint64_t next_pop_poll_us = 0ULL;
    int pop_open = 0;
    uint64_t last_posted_vis = 0ULL;
    unsigned long last_posted_frames = 0UL;
    int last_posted_active = 0;
    int post_errs = 0;

    for (;;) {
        lookup_cfg cfg = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
        int hidden = g_disp && g_disp->gui_hidden && g_disp->gui_hidden();
        int running = cfg.enabled && !hidden && __atomic_load_n(&g_root, __ATOMIC_ACQUIRE) != NULL;
        uint64_t now_us = mono_us();

        if (running) {
            if (hub_fd < 0 && lookup_backoff_can_try(&bo, now_us)) {
                hub_fd = hub_try_connect(&imu, &bo, now_us);
                now_us = mono_us();
            }

            if (next_tick_us == 0ULL) next_tick_us = now_us + frame_us;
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
                            ctl_drain(&ctl_fd, &last_req_id, &ctl_errs, &imu);
                        }
                        if (hub_idx >= 0 &&
                            (pfds[hub_idx].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
                            int ew_m = __atomic_load_n(&g_ew_menu_open, __ATOMIC_ACQUIRE);
                            int suppressed = cfg.hide_in_menu && (ew_m || pop_open);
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
                                    if (lookup_imu_sample(&imu, &cfg, suppressed,
                                                          m.u.imu.w, m.u.imu.x,
                                                          m.u.imu.y, m.u.imu.z,
                                                          m.u.imu.t_us)) {
                                        (void)lookup_beep_send(&beep_fd, next_beep_req_id(),
                                                               0u, 0u, 0u, LOOKUP_BEEP_CHIME);
                                    }
                                } else if (m.hdr.type == TG_HUB_EVENT) {
                                    lookup_imu_reset_stream(&imu);
                                }
                            }
                            if (disconnected ||
                                (!drained && (pfds[hub_idx].revents & (POLLHUP | POLLERR | POLLNVAL)))) {
                                hub_disconnect(&hub_fd, &imu, &bo, now_us);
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

            if (now_us >= next_pop_poll_us) {
                pop_open = cfg.hide_in_menu ? lock_is_held(pop_lock) : 0;
                __atomic_store_n(&g_popup_open, pop_open, __ATOMIC_RELEASE);
                next_pop_poll_us = now_us + 200000ULL; /* 5 Hz read-only check */
            }

            int ew_m = __atomic_load_n(&g_ew_menu_open, __ATOMIC_ACQUIRE);
            int menu_hidden = cfg.hide_in_menu && (ew_m || pop_open);
            __atomic_store_n(&g_menu_hidden, menu_hidden, __ATOMIC_RELEASE);

            lookup_visual vis = lookup_imu_tick_visual(&imu, &cfg, menu_hidden, now_us);
            uint64_t vis_word = lookup_vis_pack(&vis);
            __atomic_store_n(&g_vis_word, vis_word, __ATOMIC_RELEASE);
            __atomic_store_n(&g_imu_samples, imu.sample_count, __ATOMIC_RELAXED);
            __atomic_store_n(&g_imu_alerts, imu.alert_count, __ATOMIC_RELAXED);

            unsigned long cur_frames = g_disp && g_disp->frames ? g_disp->frames() : 0;
            int want_active = (!menu_hidden && vis.visible) ? 1 : 0;
            int need_ui = (vis_word != last_posted_vis) ||
                          (want_active != last_posted_active) ||
                          (want_active && cur_frames != last_posted_frames);

            if (need_ui && !__atomic_load_n(&g_ui_pending, __ATOMIC_ACQUIRE) &&
                g_disp && g_disp->ui_post) {
                __atomic_store_n(&g_ui_pending, 1, __ATOMIC_RELEASE);
                if (g_disp->ui_post(ui_step, NULL) < 0) {
                    __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
                    if (++post_errs == 10) TG_LOG(H, TG_WARN, "ui_post queue busy; backing off");
                    if (post_errs >= 10) nanosleep(&ts_idle, NULL);
                } else {
                    post_errs = 0;
                    last_posted_vis = vis_word;
                    last_posted_frames = cur_frames;
                    last_posted_active = want_active;
                }
            }
        } else {
            if (hub_fd >= 0) {
                tg_hub_close(hub_fd);
                hub_fd = -1;
                __atomic_store_n(&g_imu_connected, 0, __ATOMIC_RELEASE);
            }
            lookup_imu_reset_stream(&imu);
            lookup_backoff_init(&bo);
            next_tick_us = 0ULL;
            pop_open = 0;
            __atomic_store_n(&g_popup_open, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&g_menu_hidden, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&g_vis_word, 0ULL, __ATOMIC_RELEASE);
            __atomic_store_n(&g_imu_samples, 0u, __ATOMIC_RELAXED);

            if (last_posted_active && !__atomic_load_n(&g_ui_pending, __ATOMIC_ACQUIRE) &&
                g_disp && g_disp->ui_post) {
                __atomic_store_n(&g_ui_pending, 1, __ATOMIC_RELEASE);
                if (g_disp->ui_post(ui_step, NULL) < 0) {
                    __atomic_store_n(&g_ui_pending, 0, __ATOMIC_RELEASE);
                } else {
                    last_posted_active = 0;
                    last_posted_vis = 0ULL;
                }
            }

            if (ctl_fd >= 0) {
                struct pollfd p = { .fd = ctl_fd, .events = POLLIN, .revents = 0 };
                if (poll(&p, 1, 200) > 0 && (p.revents & POLLIN)) {
                    ctl_drain(&ctl_fd, &last_req_id, &ctl_errs, &imu);
                }
            } else {
                nanosleep(&ts_idle, NULL);
            }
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
    lookup_patch_init(&g_patch);
    (void)lookup_beep_start(host);
    __atomic_store_n(&g_active, 1, __ATOMIC_RELEASE);

    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&th, &attr, worker, NULL);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        TG_LOG(H, TG_ERROR, "cannot start lookup worker thread");
        __atomic_store_n(&g_active, 0, __ATOMIC_RELEASE);
        return -1;
    }

    lookup_cfg c = unpack_cfg(__atomic_load_n(&g_cfg_word, __ATOMIC_ACQUIRE));
    TG_LOG(H, TG_INFO, "ready (enabled=%u thresh=%u delay=%ums glow=%u reticle=%u beep=%u hide_menu=%u)",
           c.enabled, c.pitch_thresh_deg, c.delay_ms, c.top_glow,
           c.center_reticle, c.beep_alert, c.hide_in_menu);
    return 0;
}
