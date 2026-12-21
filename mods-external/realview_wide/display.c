/*
 * realview_wide — the display half: crop the Real View plane inside dji_media_server.
 *
 * Real View is drawn by dji::DisplaySink (libOmxLiveDispSink.so,
 * OMX.dji.iv_renderer.yuv.liveview), which hands every frame to
 * duss_hal_display_push_frame(handle, plane, frame). The display layer can crop
 * a plane in hardware - duss_hal_display_plane_crop_set(handle, plane,
 * &{u8 en; u32 x, y, w, h}) - and shows the crop pixel for pixel
 * (it cannot scale: the kernel answers "scale is not supported").
 *
 * The wide sensor mode delivers a frame whose right part is padding the ISP
 * fills from its own line memory, which flickers. Cropping the plane to the
 * real image hides the padding. This file GOT-hooks
 * push_frame in the sink, learns (handle, plane) of each eye from the frames
 * and applies the crop from a file the program writes:
 *
 *   crop = x,y,w,h      source rectangle (both eyes), in a frame of the size `of` gives
 *   crop = off          crop disabled
 *   of = WxH            the frame size the rectangle is for (default: the frame's own)
 *   log = <path>
 *
 * The rectangle is scaled to each plane's frame: PiP Real View pushes 1280 x 720 frames,
 * the full-screen one (virtual liveview, the type without a drone) 1920 x 1080.
 *
 * Reopening Real View resets the plane's crop, so it is applied again whenever a
 * plane's frames resume after a pause, and whenever the file changes.
 *
 * Position: the sink centres each frame by its full size
 * (DisplaySink::UpdateLcdcBlendingParam: x = (out_w - frame_w) / 2, same for y,
 * sent with duss_hal_display_plane_blending_set). A crop shows less than the frame,
 * so the picture would sit at the frame's left edge. The sink's blending call is
 * hooked too: its struct is kept per plane and passed on with x/y moved by half of
 * what the crop takes away, and sent again whenever the crop changes.
 *
 * Nothing here runs by itself: only rvw_display_arm() starts it, called by the
 * injector in dji_media_server.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "tg_realview_wide_contract.h"
#include "tg_status.h"
#include "view_state.h"

#define SINK_LIB "libOmxLiveDispSink.so"
#define PUSH_SYM "duss_hal_display_push_frame"
#define BLEND_SYM "duss_hal_display_plane_blending_set"

/* the sink's blending struct (this+0x25c): en +1, alpha +4, alg +8, order +9, x +0x10, y +0x14 */
struct blend_arg {
    uint8_t b[0x10];
    int32_t x, y;
    uint8_t tail[8];
};

struct crop_arg {
    uint8_t en, pad[3];
    uint32_t x, y, w, h;
};

typedef int (*push_fn)(void *h, uint8_t plane, void *frame);
typedef int (*crop_fn)(void *h, uint8_t plane, struct crop_arg *c);
typedef int (*blend_fn)(void *h, uint8_t plane, struct blend_arg *b);

static push_fn real_push;
static crop_fn real_crop;
static blend_fn real_blend;
static char g_conf[256], g_log[256], g_view_path[280];
static struct crop_arg g_want;          /* what the file asks for */
static enum rvw_view g_view;
static uint32_t g_of_w, g_of_h;         /* the frame size g_want is for; 0: as is */
static int g_gen;                       /* bumped when it changes */
static struct {
    void *h;
    uint8_t plane;
    int gen;
    long long last_ms;
    long long retry_ms;           /* a rejected crop is tried again from then on */
    uint32_t fw, fh;              /* the frame size, from the frames */
    int have_blend;
    struct crop_arg applied;
    struct blend_arg blend;       /* the sink's last blending struct, unshifted */
} g_planes[4];
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_armed, g_hooked;
static int hook_cb(struct dl_phdr_info *info, size_t size, void *data);

static void logf_(const char *fmt, ...) {
    if (!g_log[0]) return;
    char line[400];
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    int n = snprintf(line, sizeof line, "[%ld.%03ld] display: ", (long)t.tv_sec, t.tv_nsec / 1000000L);
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    int fd = open(g_log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return;
    (void)!write(fd, line, (size_t)n);
    close(fd);
}

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void read_conf(void) {
    char buf[1024];
    int fd = open(g_conf, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    struct crop_arg c = g_want;
    uint32_t of_w = 0, of_h = 0;
    for (char *line = buf; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *eq = strchr(line, '=');
        if (eq) {
            char *v = eq + 1;
            while (*v == ' ' || *v == '\t') v++;
            *eq = 0;
            for (char *e = eq; e > line && (e[-1] == ' ' || e[-1] == '\t'); e--) e[-1] = 0;
            unsigned x, y, w, h;
            if (!strcmp(line, "crop")) {
                if (!strncmp(v, "off", 3)) memset(&c, 0, sizeof c);
                else if (sscanf(v, "%u,%u,%u,%u", &x, &y, &w, &h) == 4 && w && h) {
                    memset(&c, 0, sizeof c);
                    c.en = 1; c.x = x; c.y = y; c.w = w; c.h = h;
                }
            } else if (!strcmp(line, "of")) {
                if (sscanf(v, "%ux%u", &w, &h) != 2) w = h = 0;
                of_w = w;
                of_h = h;
            } else if (!strcmp(line, "log")) {
                snprintf(g_log, sizeof g_log, "%.*s", (int)strcspn(v, " \t\r"), v);
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    if (memcmp(&c, &g_want, sizeof c) || of_w != g_of_w || of_h != g_of_h) {
        pthread_mutex_lock(&g_mu);
        g_want = c;
        g_of_w = of_w;
        g_of_h = of_h;
        g_gen++;
        pthread_mutex_unlock(&g_mu);
        if (c.en) logf_("crop %u,%u %ux%u of %ux%u", c.x, c.y, c.w, c.h, of_w, of_h);
        else logf_("crop off");
    }
}

static void read_view(void) {
    enum rvw_view view = RVW_OFF;
    char text[160];
    if (tg_status_read(g_view_path, text, sizeof text) == 0) {
        tg_status owner;
        tg_status_parse(text, &owner);
        if (owner.pid > 1 && tg_status_writer_alive(&owner)) {
            if (!strcmp(owner.value, "pip")) view = RVW_PIP;
            else if (!strcmp(owner.value, "full")) view = RVW_FULL;
        }
    }
    pthread_mutex_lock(&g_mu);
    if (view != g_view) {
        g_view = view;
        g_gen++;
    }
    pthread_mutex_unlock(&g_mu);
}

/* Whether the next events of `in` (waited for up to `ms`, -1: no limit) name the file `base`;
 * -1 when the watch is gone. Every file the program and the halves write in the run folder
 * (the log too) wakes this, but only display.conf, renamed into place, is read. */
static int conf_event(int in, const char *base, int ms) {
    struct pollfd p = {in, POLLIN, 0};
    if (poll(&p, 1, ms) <= 0) return 0;
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t n = read(in, buf, sizeof buf);
    if (n <= 0) return n < 0 && errno == EINTR ? 0 : -1;
    int hit = 0;
    for (char *q = buf; q < buf + n;) {
        const struct inotify_event *e = (const struct inotify_event *)q;
        if (e->mask & IN_IGNORED) return -1;            /* the folder is gone */
        if ((e->mask & IN_Q_OVERFLOW) ||
            (e->len && (!strcmp(e->name, base) || !strcmp(e->name, TG_REALVIEW_WIDE_VIEW_STATE_FILE)))) hit = 1;
        q += sizeof *e + e->len;
    }
    return hit;
}

/* The file is re-read when it is replaced (inotify on its folder): no wakeups while nothing
 * changes. The sink is normally loaded from the start; if not, it is looked for once a second
 * until it is hooked. Without inotify (refused by policy), the file is read once a second. */
static void *conf_watch(void *arg) {
    (void)arg;
    char dir[256];
    snprintf(dir, sizeof dir, "%s", g_conf);
    char *slash = strrchr(dir, '/');
    const char *base = slash ? slash + 1 : g_conf;
    if (slash) *slash = 0;
    int in = inotify_init1(IN_CLOEXEC);
    if (in >= 0 && inotify_add_watch(in, slash ? dir : ".", IN_MOVED_TO | IN_CLOSE_WRITE | IN_CREATE) < 0) {
        close(in);
        in = -1;
    }
    if (in < 0) logf_("no inotify (%s): reading %s once a second", strerror(errno), base);
    for (int changed = 1;;) {
        if (changed) {
            read_conf();
            read_view();
        }
        if (!g_hooked) dl_iterate_phdr(hook_cb, &g_hooked);
        if (in < 0) {
            sleep(1);
            continue;
        }
        changed = conf_event(in, base, g_hooked ? -1 : 1000);
        if (changed < 0) {
            logf_("the watch on %s ended: reading %s once a second", dir, base);
            close(in);
            in = -1;
        }
    }
    return NULL;
}

/* The slot of (h, plane), a new one if there is room; -1 if not. Call with g_mu held. */
static int slot_of(void *h, uint8_t plane) {
    int i;
    for (i = 0; i < 4; i++)
        if (g_planes[i].h == h && g_planes[i].plane == plane) return i;
    for (i = 0; i < 4 && g_planes[i].h; i++) {}
    if (i == 4) return -1;
    memset(&g_planes[i], 0, sizeof g_planes[i]);
    g_planes[i].h = h;
    g_planes[i].plane = plane;
    g_planes[i].gen = -1;
    return i;
}

/* The wanted crop for plane i's frames. Call with g_mu held. */
static struct crop_arg crop_for(int i) {
    uint32_t fw = g_planes[i].fw, fh = g_planes[i].fh;
    if (!g_planes[i].have_blend || !rvw_matches_view(g_view, fw, fh))
        return (struct crop_arg){0};
    struct crop_arg c = g_want;
    if (c.en && g_of_w && g_of_h && fw && fh && (fw != g_of_w || fh != g_of_h)) {
        c.x = (uint32_t)((uint64_t)c.x * fw / g_of_w);
        c.w = (uint32_t)((uint64_t)c.w * fw / g_of_w);
        c.y = (uint32_t)((uint64_t)c.y * fh / g_of_h);
        c.h = (uint32_t)((uint64_t)c.h * fh / g_of_h);
    }
    return c;
}

/* The sink's centring, moved by half of what the crop takes away. Call with g_mu held. */
static struct blend_arg shifted(int i, const struct crop_arg *c) {
    struct blend_arg b = g_planes[i].blend;
    if (c->en && g_planes[i].fw >= c->w && g_planes[i].fh >= c->h) {
        b.x += (int32_t)(g_planes[i].fw - c->w) / 2;
        b.y += (int32_t)(g_planes[i].fh - c->h) / 2;
    }
    return b;
}

static int hook_blend(void *h, uint8_t plane, struct blend_arg *arg) {
    if (!arg) return real_blend(h, plane, arg);
    pthread_mutex_lock(&g_mu);
    int i = slot_of(h, plane);
    struct blend_arg b = *arg;
    if (i >= 0) {
        if (!g_planes[i].have_blend) g_planes[i].gen = -1;
        g_planes[i].blend = *arg;
        g_planes[i].have_blend = 1;
        b = shifted(i, &g_planes[i].applied);
    }
    pthread_mutex_unlock(&g_mu);
    return real_blend(h, plane, &b);
}

static int hook_push(void *h, uint8_t plane, void *frame) {
    long long t = now_ms();
    pthread_mutex_lock(&g_mu);
    int gen = g_gen;
    struct crop_arg c = {0};
    int i = slot_of(h, plane);
    int apply = 0, resumed = 0;
    struct blend_arg b, base;
    if (i >= 0) {
        if (frame) {                              /* duss_frame_buffer: width +0x38, height +0x3c */
            g_planes[i].fw = *(const uint32_t *)((const uint8_t *)frame + 0x38);
            g_planes[i].fh = *(const uint32_t *)((const uint8_t *)frame + 0x3c);
        }
        /* a pause in frames re-applies the crop; a new frame size (PiP or full screen)
         * changes crop_for(), which the comparison with `applied` catches */
        resumed = g_planes[i].last_ms && t - g_planes[i].last_ms > 150;
        c = crop_for(i);
        if (memcmp(&c, &g_planes[i].applied, sizeof c) || resumed || g_planes[i].gen != gen) {
            apply = g_planes[i].have_blend && (c.en || g_planes[i].applied.en) &&
                    (t >= g_planes[i].retry_ms || !c.en);
        }
        g_planes[i].last_ms = t;
        base = g_planes[i].blend;
        b = shifted(i, &c);
    }
    pthread_mutex_unlock(&g_mu);
    /* Nothing to undo on a plane we never cropped. */
    if (apply && real_crop && real_blend) {
        int r = real_crop(h, plane, &c);
        logf_("plane %u%s: crop_set en %u %u,%u %ux%u -> %d", plane, resumed ? " (resumed)" : "", c.en, c.x, c.y,
              c.w, c.h, r);
        bool crop_set = r == 0;
        if (crop_set) {
            r = real_blend(h, plane, &b);
            logf_("plane %u: position %d,%d -> %d", plane, b.x, b.y, r);
            if (r != 0 && c.en) {
                struct crop_arg off = {0};
                if (real_crop(h, plane, &off) == 0) c = off;
                (void)real_blend(h, plane, &base);
            }
        }
        pthread_mutex_lock(&g_mu);
        if (crop_set) g_planes[i].applied = c;
        g_planes[i].gen = r == 0 ? gen : -1;
        g_planes[i].retry_ms = r == 0 ? 0 : t + 1000;
        pthread_mutex_unlock(&g_mu);
    }
    return real_push(h, plane, frame);
}

/* Point the sink's GOT slot for push_frame at hook_push. */
static int hook_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    int *done = data;
    const char *name = info->dlpi_name;
    size_t n = name ? strlen(name) : 0, want = strlen(SINK_LIB);
    if (n < want || strcmp(name + n - want, SINK_LIB)) return 0;
    const ElfW(Dyn) *dyn = NULL;
    for (unsigned i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC)
            dyn = (const ElfW(Dyn) *)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
    if (!dyn) return 1;
    const ElfW(Sym) *symtab = NULL;
    const char *strtab = NULL;
    const ElfW(Rela) *jmprel = NULL;
    size_t pltrelsz = 0;
    for (const ElfW(Dyn) *d = dyn; d->d_tag != DT_NULL; d++) {
        uintptr_t v = (uintptr_t)d->d_un.d_ptr;
        if (v && v < info->dlpi_addr) v += (uintptr_t)info->dlpi_addr;
        if (d->d_tag == DT_SYMTAB) symtab = (const ElfW(Sym) *)v;
        else if (d->d_tag == DT_STRTAB) strtab = (const char *)v;
        else if (d->d_tag == DT_JMPREL) jmprel = (const ElfW(Rela) *)v;
        else if (d->d_tag == DT_PLTRELSZ) pltrelsz = d->d_un.d_val;
    }
    if (!symtab || !strtab || !jmprel) return 1;
    /* the HAL itself, not the slots: an earlier copy of this hook may sit there */
    void *hal = dlopen("libduml_hal.so", RTLD_NOW | RTLD_NOLOAD);
    real_blend = hal ? (blend_fn)dlsym(hal, BLEND_SYM) : NULL;
    void *orig_push = hal ? dlsym(hal, PUSH_SYM) : NULL;
    long pg = sysconf(_SC_PAGESIZE);
    int hooked = 0;
    for (size_t o = 0; o < pltrelsz / sizeof *jmprel; o++) {
        const ElfW(Rela) *r = &jmprel[o];
        const char *sym = strtab + symtab[ELF64_R_SYM(r->r_info)].st_name;
        void *hook;
        if (!strcmp(sym, PUSH_SYM)) hook = (void *)hook_push;
        else if (!strcmp(sym, BLEND_SYM) && real_blend) hook = (void *)hook_blend;
        else continue;
        void **slot = (void **)(info->dlpi_addr + r->r_offset);
        uintptr_t page = (uintptr_t)slot & ~(uintptr_t)(pg - 1);
        if (mprotect((void *)page, (size_t)pg, PROT_READ | PROT_WRITE)) {
            logf_("mprotect: %s", strerror(errno));
            continue;
        }
        if (hook == (void *)hook_push) real_push = (push_fn)(orig_push ? orig_push : *slot);
        __atomic_store_n(slot, hook, __ATOMIC_SEQ_CST);
        mprotect((void *)page, (size_t)pg, PROT_READ);   /* RELRO: read-only again */
        logf_("%s: %s hooked", name, sym);
        hooked |= hook == (void *)hook_push;
    }
    if (!hooked) logf_("%s does not import %s", name, PUSH_SYM);
    *done = hooked ? 1 : -1;                         /* either way: do not look again */
    return 1;
}

/* Called once by the injector; a second call (a new mode) only re-reads the file. */
__attribute__((visibility("default"))) int rvw_display_arm(const char *conf);
__attribute__((visibility("default"))) int rvw_display_arm(const char *conf) {
    if (!conf || !*conf) return -2;
    if (g_armed) {
        read_conf();
        return 0;
    }
    snprintf(g_conf, sizeof g_conf, "%s", conf);
    const char *base = strrchr(g_conf, '/');
    if (!base || snprintf(g_view_path, sizeof g_view_path, "%.*s/" TG_REALVIEW_WIDE_VIEW_STATE_FILE,
                          (int)(base - g_conf), g_conf) >= (int)sizeof g_view_path)
        return -2;
    read_conf();
    read_view();
    void *hal = dlopen("libduml_hal.so", RTLD_NOW | RTLD_NOLOAD);
    real_crop = hal ? (crop_fn)dlsym(hal, "duss_hal_display_plane_crop_set") : NULL;
    if (!real_crop) {
        logf_("no duss_hal_display_plane_crop_set here: not arming");
        return -3;
    }
    if (!g_hooked) dl_iterate_phdr(hook_cb, &g_hooked);
    if (!g_hooked) logf_("%s is not loaded yet: hooking it when it is", SINK_LIB);
    /* without the watcher no later setting would reach the hook: not armed, try again */
    pthread_t t;
    int rc = pthread_create(&t, NULL, conf_watch, NULL);
    if (rc != 0) {
        logf_("cannot start the config watcher: %s", strerror(rc));
        return -4;
    }
    pthread_detach(t);
    g_armed = 1;
    logf_("armed (pid %d, %s)", (int)getpid(), g_conf);
    return 0;
}
