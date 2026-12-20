/* GFX1 pane. Adapted from tinkerglass's PC Display bridge (mods/pcdisplay/bridge: dispout.c for the plane,
 * hwdec.c for the ARGB8 ION buffers, pcdisplay_bridge.c for dji_arhome), AGPL-3.0-or-later, tinkerglass
 * contributors. Only what a CPU-drawn pane needs: one VOP (VOP0 drives both eyes), no decoder.
 *
 * Touches: /dev/ion0 and /dev/dji_display through DJI's HAL, and the dji.arhome_service property (set back
 * on exit). Never writes /system, /vendor or a partition.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "pane.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include "log.h"

#define PLANE_GFX1 6
#define ACQUIRE_MODE 6              /* what test_disp passes for an explicit plane id */
#define BUFS 3

/* duss frame descriptor (hwdec.c, from test_vdec_allocate_buffer) */
#define FRM_DESC_SZ 0x330
#define FRM_MEM     0x20
#define FRM_FMT     0x28
#define FRM_PTS     0x30
#define FRM_W       0x38
#define FRM_H       0x3c
#define FRM_STRIDE  0x40
#define FRM_LUMA_H  0x4c
#define FRM_VALID_A 0x50
#define FRM_PLANES  0xb0
#define PIXFMT_ARGB8_I32 20015

#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(void **)((uint8_t *)(p) + (o)))

typedef struct { const char *name; void *attach, *detach, *rsv; } hal_dev_t;
typedef int (*pop_cb_t)(void *inst, int8_t plane, void *fb, void *user);

/* duss_hal_display_plane_blending_set config (dispout.c) */
typedef struct __attribute__((packed)) {
    uint8_t enable, glb_alpha_en, pre_blend, _pad0;
    uint32_t glb_alpha_val;
    uint8_t alg, order, _pad1[2];
    uint32_t pos;
    int32_t hoffset, voffset;
} disp_blend_t;

static struct {
    int (*initialize)(hal_dev_t *tbl);
    int (*device_open)(const char *name, void *cfg, void **h);
    int (*device_start)(void *h, void *cfg);
    int (*device_stop)(void *h, void *cfg);
    int (*device_close)(void *h);
    int (*mem_alloc)(void *ion, void **mem, uint32_t size, uint32_t align, uint32_t a5, uint32_t a6);
    int (*mem_map)(void *mem, void **va);
    int (*mem_sync)(void *mem, uint32_t dir);
    int (*mem_free)(void *mem);
    int (*display_open)(void *dev, void **disp, uint8_t vop);
    int (*display_close)(void *dev, void **disp);
    int (*aquire_plane)(void *disp, uint8_t mode, int8_t *plane);
    int (*release_plane)(void *disp, int8_t plane);
    int (*register_frame_cycle_callback)(void *disp, int8_t plane, pop_cb_t cb, void *user);
    int (*push_frame)(void *disp, int8_t plane, void *fb);
    int (*blending_set)(void *disp, int8_t plane, void *cfg);
} H;
static hal_dev_t g_devs[3];

struct pane {
    void *ion, *dev, *disp;
    int8_t plane;
    int w, h, stride_bytes;
    disp_blend_t blend;
    struct { void *desc; uint8_t *va; int busy; } buf[BUFS];
    pthread_mutex_t mu;
    unsigned pushed, rejected;
};

/* ---- dji_arhome (owns GFX1 for its AR markers) ------------------------- */

static int g_restore_arhome;

static int wait_arhome(const char *expected) {
    for (int i = 0; i < 50; i++) {
        char state[PROP_VALUE_MAX] = "";
        if (__system_property_get("init.svc.dji_arhome", state) > 0 && !strcmp(state, expected)) return 0;
        usleep(100000);
    }
    return -1;
}

/* Stops dji_arhome for GFX1, once: it stays stopped while the mod draws, and main.c restores it only after the cards
 * have been gone for a while (pane_restore_arhome). Restarting it at every card change (the lap card and the result card
 * are two panes) raced with init: the next open found it enabled but not running yet, skipped the stop, and drew while
 * dji_arhome came back up, which left DJI's own UI hidden at race starts and ends. */
static int stop_arhome(void) {
    char enabled[PROP_VALUE_MAX] = "", state[PROP_VALUE_MAX] = "";
    if (__system_property_get("dji.arhome_service", enabled) <= 0 ||
        __system_property_get("init.svc.dji_arhome", state) <= 0) {
        olog("pane: cannot read dji_arhome's state; not taking GFX1");
        return -1;
    }
    if (!strcmp(enabled, "0")) {                       /* ours, still stopped, or someone else's (PC Display) */
        if (!strcmp(state, "stopped") || wait_arhome("stopped") == 0) return 0;
        olog("pane: dji_arhome is '%s' although disabled; not taking GFX1", state);
        return -1;
    }
    if (strcmp(enabled, "1")) { olog("pane: dji.arhome_service is '%s'; not taking GFX1", enabled); return -1; }
    /* enabled, whatever its state (running, starting, restarting, even stopped for a moment): disable it first */
    if (__system_property_set("dji.arhome_service", "0") != 0) { olog("pane: cannot stop dji_arhome"); return -1; }
    g_restore_arhome = 1;
    if (wait_arhome("stopped") < 0) { olog("pane: dji_arhome did not stop"); pane_restore_arhome(); return -1; }
    olog("pane: stopped dji_arhome for GFX1 (was %s; restored once the cards are gone)", state);
    return 0;
}

int pane_holds_arhome(void) { return g_restore_arhome; }

void pane_restore_arhome(void) {
    if (!g_restore_arhome) return;
    g_restore_arhome = 0;
    if (__system_property_set("dji.arhome_service", "1") != 0) olog("pane: cannot restore dji_arhome: setprop dji.arhome_service 1");
    else olog("pane: restored dji_arhome");
}

/* ---- HAL ----------------------------------------------------------------- */

static int load_hal(void) {
    static int done;
    if (done) return done > 0 ? 0 : -1;
    done = -1;
    void *hh = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL);
    if (!hh) { olog("pane: dlopen: %s", dlerror()); return -1; }
#define L(f, n) do { *(void **)&H.f = dlsym(hh, n); if (!H.f) { olog("pane: missing %s", n); return -1; } } while (0)
    L(initialize, "duss_hal_initialize");
    L(device_open, "duss_hal_device_open");
    L(device_start, "duss_hal_device_start");
    L(device_stop, "duss_hal_device_stop");
    L(device_close, "duss_hal_device_close");
    L(mem_alloc, "duss_hal_mem_alloc");
    L(mem_map, "duss_hal_mem_map");
    L(mem_sync, "duss_hal_mem_sync");
    L(mem_free, "duss_hal_mem_free");
    L(display_open, "duss_hal_display_open");
    L(display_close, "duss_hal_display_close");
    L(aquire_plane, "duss_hal_display_aquire_plane");
    L(release_plane, "duss_hal_display_release_plane");
    L(register_frame_cycle_callback, "duss_hal_display_register_frame_cycle_callback");
    L(push_frame, "duss_hal_display_push_frame");
    L(blending_set, "duss_hal_display_plane_blending_set");
#undef L
    void *ai = dlsym(hh, "duss_hal_attach_ion_mem"), *di = dlsym(hh, "duss_hal_detach_ion_mem");
    void *ad = dlsym(hh, "duss_hal_attach_disp"), *dd = dlsym(hh, "duss_hal_detach_disp");
    if (!ai || !di || !ad || !dd) { olog("pane: attach/detach symbols missing"); return -1; }
    g_devs[0] = (hal_dev_t){ "/dev/ion0", ai, di, NULL };
    g_devs[1] = (hal_dev_t){ "/dev/dji_display", ad, dd, NULL };
    g_devs[2] = (hal_dev_t){ NULL, NULL, NULL, NULL };
    int r = H.initialize(g_devs);
    if (r != 0) { olog("pane: duss_hal_initialize: %d", r); return -1; }
    done = 1;
    return 0;
}

/* The display hands a frame back once it scanned out a newer one. */
static int on_pop(void *inst, int8_t plane, void *fb, void *user) {
    (void)inst; (void)plane;
    pane_t *p = user;
    if (!fb) return 0;
    pthread_mutex_lock(&p->mu);
    for (int i = 0; i < BUFS; i++) if (p->buf[i].desc == fb) p->buf[i].busy = 0;
    pthread_mutex_unlock(&p->mu);
    return 0;
}

static void free_buffers(pane_t *p) {
    for (int i = 0; i < BUFS; i++) {
        if (!p->buf[i].desc) continue;
        if (PTR(p->buf[i].desc, FRM_MEM)) H.mem_free(PTR(p->buf[i].desc, FRM_MEM));
        free(p->buf[i].desc);
        p->buf[i].desc = NULL;
    }
}

pane_t *pane_open(int w, int h, int x, int y) {
    if (w <= 0 || h <= 0 || w > 1920 || h > 1080 || load_hal() < 0) return NULL;
    if (stop_arhome() < 0) return NULL;
    pane_t *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    pthread_mutex_init(&p->mu, NULL);
    p->w = w; p->h = h;
    p->stride_bytes = (w * 4 + 255) & ~255;
    uint32_t zero = 0;
    int r = H.device_open("/dev/ion0", &zero, &p->ion);
    if (r == 0) r = H.device_start(p->ion, &zero);
    if (r != 0) { olog("pane: ion0 open/start: %d", r); goto fail; }
    uint32_t size = (uint32_t)(p->stride_bytes * h);
    for (int i = 0; i < BUFS; i++) {
        void *f = calloc(1, FRM_DESC_SZ);
        if (!f) goto fail;
        p->buf[i].desc = f;
        if ((r = H.mem_alloc(p->ion, (void **)((uint8_t *)f + FRM_MEM), size, 0x80, 0, 0)) != 0) {
            olog("pane: buffer %d allocation: %d", i, r); goto fail;
        }
        if ((r = H.mem_map(PTR(f, FRM_MEM), (void **)&p->buf[i].va)) != 0 || !p->buf[i].va) {
            olog("pane: buffer %d map: %d", i, r); goto fail;
        }
        U32(f, FRM_FMT) = PIXFMT_ARGB8_I32;
        U32(f, FRM_W) = (uint32_t)w;
        U32(f, FRM_H) = (uint32_t)h;
        U32(f, FRM_STRIDE) = (uint32_t)p->stride_bytes;
        U32(f, FRM_LUMA_H) = (uint32_t)h;
        U32(f, FRM_VALID_A) = size;
        U32(f, FRM_PLANES) = 1;
    }
    if ((r = H.device_open("/dev/dji_display", &zero, &p->dev)) != 0) { olog("pane: open display: %d", r); goto fail; }
    if ((r = H.display_open(p->dev, &p->disp, 0)) != 0) { olog("pane: display_open(vop 0): %d", r); goto fail; }
    p->plane = PLANE_GFX1;
    if ((r = H.aquire_plane(p->disp, ACQUIRE_MODE, &p->plane)) != 0 || p->plane != PLANE_GFX1) {
        olog("pane: GFX1 not available (%d, plane %d): PC Display or dji_arhome may hold it", r, p->plane);
        if (r == 0) H.release_plane(p->disp, p->plane);
        p->plane = -1;
        goto fail;
    }
    /* per-pixel alpha (no global alpha), order 1: over VIDEO0, under DJI's GUI on GFX0 */
    p->blend = (disp_blend_t){ .enable = 1, .glb_alpha_en = 0, .glb_alpha_val = 255, .alg = 0, .order = 1,
                               .pos = 0, .hoffset = x & ~1, .voffset = y & ~1 };
    if ((r = H.blending_set(p->disp, p->plane, &p->blend)) != 0) { olog("pane: blending_set: %d", r); goto fail; }
    if ((r = H.register_frame_cycle_callback(p->disp, p->plane, on_pop, p)) != 0) {
        olog("pane: frame-cycle callback: %d", r); goto fail;
    }
    olog("pane: GFX1 %dx%d at +%d+%d", w, h, p->blend.hoffset, p->blend.voffset);
    return p;
fail:
    pane_close(p);
    return NULL;
}

int pane_show(pane_t *p, const uint32_t *px, int stride) {
    if (!p) return -1;
    int slot = -1;
    pthread_mutex_lock(&p->mu);
    for (int i = 0; i < BUFS; i++) if (!p->buf[i].busy) { p->buf[i].busy = 1; slot = i; break; }
    if (slot < 0) {   /* the display drops frames without handing them back: reclaim the oldest two */
        for (int i = 0; i < BUFS; i++) p->buf[i].busy = 0;
        p->buf[0].busy = 1; slot = 0;
    }
    pthread_mutex_unlock(&p->mu);
    void *f = p->buf[slot].desc;
    for (int y = 0; y < p->h; y++) memcpy(p->buf[slot].va + (size_t)y * p->stride_bytes, px + (size_t)y * stride, (size_t)p->w * 4);
    if (H.mem_sync(PTR(f, FRM_MEM), 1) != 0) { olog("pane: cache sync failed"); goto drop; }
    U64(f, FRM_PTS) = 0;
    int r = H.push_frame(p->disp, p->plane, f);
    if (r != 0) {
        if (p->rejected++ < 20) olog("pane: push_frame: %d", r);
        goto drop;
    }
    if (p->pushed++ == 0) olog("pane: first frame on screen");
    return 0;
drop:
    pthread_mutex_lock(&p->mu);
    p->buf[slot].busy = 0;
    pthread_mutex_unlock(&p->mu);
    return -1;
}

int pane_move(pane_t *p, int x, int y) {
    if (!p) return -1;
    disp_blend_t b = p->blend;
    b.hoffset = x & ~1; b.voffset = y & ~1;
    int r = H.blending_set(p->disp, p->plane, &b);
    if (r == 0) p->blend = b;
    return r;
}

void pane_close(pane_t *p) {
    if (p) {
        if (p->disp && p->plane == PLANE_GFX1) {
            int r = H.release_plane(p->disp, p->plane);
            if (r != 0) olog("pane: release GFX1: %d", r);
        }
        if (p->disp) H.display_close(p->dev, &p->disp);
        if (p->dev) H.device_close(p->dev);
        free_buffers(p);
        if (p->ion) { uint32_t zero = 0; H.device_stop(p->ion, &zero); H.device_close(p->ion); }
        olog("pane: closed (pushed %u, rejected %u)", p->pushed, p->rejected);
        pthread_mutex_destroy(&p->mu);
        free(p);
    }
}
