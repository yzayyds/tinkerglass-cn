/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tg.h"
#include "tg_sym.h"
#include "palette.h"

TG_MOD("themes");

typedef uint32_t (*pack_fn)(int r, int g, int b, int a);
typedef struct { int x1, y1, x2, y2; } ew_rect;
typedef void (*fill_fn)(void *, int, ew_rect, ew_rect, uint32_t, uint32_t, uint32_t, uint32_t, int);
typedef struct { uint32_t magic; int format, w, h; } bitmap;
typedef struct {
    unsigned char *pixels;
    int pitch_x, pitch_y;
    void *reserved[2];
    uint32_t *clut;
} surface;
typedef int (*frame_fn)(const bitmap *, int, surface *);
typedef int (*clut_fn)(const bitmap *, surface *);
typedef int (*update_fn)(void *);
typedef int (*flush_fn)(void *);
typedef int (*clean_fn)(void);
typedef void (*invalidate_fn)(void *, ew_rect);

static pack_fn g_pack;
static fill_fn g_fill;
static frame_fn g_frame;
static clut_fn g_clut;
static const tg_palette *g_palette;
static void *g_ui_base;
static const tg_host *H;
static update_fn g_update;
static flush_fn g_flush;
static clean_fn g_clean;
static invalidate_fn g_invalidate;
static int g_ready, g_applied;
typedef struct { int index, dark; tg_palette custom; } theme_choice;
static pthread_mutex_t g_choice_lock = PTHREAD_MUTEX_INITIALIZER;
static theme_choice g_wanted;
static tg_palette g_custom;
static int g_pub_valid;
static tg_palette g_pub_pal;
static tg_style g_pub_style;

static const struct { uintptr_t offset; int role; unsigned opacity; } BACKGROUNDS[] = {
    { TG_THEME_STOCK_MENU_BACKGROUND_OFFSET, TG_PAL_CARD, TG_THEME_STOCK_MENU_BACKGROUND_FILL >> 24 },
    { TG_THEME_STOCK_SELECTION_BACKGROUND_OFFSET, TG_PAL_SELECTION, TG_THEME_STOCK_SELECTION_BACKGROUND_OPACITY },
};

/* The definition after ours. tg_sym_next also finds the Goggles N3's UI library, which dji_glasses
 * loads RTLD_LOCAL. Its anchor must lie in this library: the address of one of our exported hooks
 * is the first definition loaded (core.display's or analog's), and the next one after that leads
 * back to us, an endless loop (seen on the N3). */
#define NEXT(name) tg_sym_next(name, (const void *)&g_ready)

static void *required_symbol(const char *name) {
    void *fn = NEXT(name);
    if (!fn) {
        fprintf(stderr, "themes: %s unavailable\n", name);
        abort();
    }
    return fn;
}

static int stock_bitmap(const bitmap *res) {
    Dl_info info;
    return g_ui_base && dladdr(res, &info) && info.dli_fbase == g_ui_base;
}

/* A palette without shapes goes out as a version 1 file, which every console that has palettes reads. */
static void publish_palette(const tg_host *host, const tg_palette *p, const tg_style *style) {
    static const tg_style none;
    if (!host || !host->path) return;
    char dir[512], path[544], tmp[576];
    if (host->path(TG_PATH_KIND_RUN, "ui", dir, sizeof dir) < 0) return;
    snprintf(path, sizeof path, "%s/palette", dir);
    if (!p) {
        unlink(path);
        g_pub_valid = 0;
        return;
    }
    if (!style) style = &none;
    int styled = memcmp(style, &none, sizeof none) != 0;
    if (g_pub_valid && memcmp(&g_pub_pal, p, sizeof *p) == 0 &&
        memcmp(&g_pub_style, style, sizeof *style) == 0) return;
    if (mkdir(dir, 0755) < 0 && errno != EEXIST) {
        TG_LOG(host, TG_ERROR, "cannot create %s: %s", dir, strerror(errno));
        return;
    }
    tg_style_file f = { .head = { .magic = TG_PALETTE_MAGIC, .palette = *p,
                                  .version = styled ? TG_PALETTE_VERSION_STYLED : TG_PALETTE_VERSION },
                        .style = *style };
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        TG_LOG(host, TG_ERROR, "cannot write %s: %s", path, strerror(errno));
        return;
    }
    const unsigned char *buf = (const unsigned char *)&f;
    size_t left = styled ? sizeof f : sizeof f.head;
    while (left) {
        ssize_t w = write(fd, buf, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd); unlink(tmp);
            TG_LOG(host, TG_ERROR, "cannot write %s: %s", path, strerror(errno));
            return;
        }
        buf += w;
        left -= (size_t)w;
    }
    if (fsync(fd) < 0 || close(fd) < 0 || rename(tmp, path) < 0) {
        unlink(tmp);
        TG_LOG(host, TG_ERROR, "cannot install %s: %s", path, strerror(errno));
        return;
    }
    g_pub_pal = *p;
    g_pub_style = *style;
    g_pub_valid = 1;
}

static void publish_choice(const tg_host *host, const theme_choice *c) {
    const tg_style *style = NULL;
    const tg_palette *p = !strcmp(THEME_NAMES[c->index], "Custom") ? &c->custom
                          : theme_console(THEME_NAMES[c->index], c->dark, &style);
    publish_palette(host, p, style);
}

static int read_custom_file(const tg_host *host, char buf[TG_THEME_ROLES_COUNT][32], const char *colors[TG_THEME_ROLES_COUNT]) {
    for (int i = 0; i < TG_THEME_ROLES_COUNT; i++) {
        snprintf(buf[i], 32, "#%06x", THEME_PALETTES[0].color[i] & 0xffffffu);
        colors[i] = buf[i];
    }
    if (!host->path) return 0;
    char dir[512], path[544], text[4096];
    if (host->path(TG_PATH_KIND_DATA, NULL, dir, sizeof dir) < 0) return 0;
    snprintf(path, sizeof path, "%s/custom.conf", dir);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    size_t got = 0;
    while (got + 1 < sizeof text) {
        ssize_t r = read(fd, text + got, sizeof text - 1 - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    char extra;
    ssize_t more = read(fd, &extra, 1);
    close(fd);
    if (more > 0) return -1;
    text[got] = 0;

    char *p = text;
    while (*p) {
        char *eol = strchr(p, '\n');
        if (eol) *eol++ = 0;
        else eol = p + strlen(p);
        size_t len = strlen(p);
        if (len && p[len - 1] == '\r') p[--len] = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (*p && *p != '#') {
            char *eq = strchr(p, '=');
            if (!eq) return -1;
            *eq++ = 0;
            for (int i = 0; i < TG_THEME_ROLES_COUNT; i++) {
                if (!strcmp(p, THEME_ROLES[i])) {
                    snprintf(buf[i], 32, "%s", eq);
                    break;
                }
            }
        }
        p = eol;
    }
    return 0;
}

static int read_choice(const tg_host *host, theme_choice *choice, int fallback_invalid) {
    char name[96] = "", dark[8] = "";
    if (!host->cfg_get || host->cfg_get(NULL, "palette", name, sizeof name) < 0 ||
        host->cfg_get(NULL, "dark", dark, sizeof dark) < 0) {
        TG_LOG(host, TG_ERROR, "theme settings unavailable");
        return -1;
    }
    choice->dark = dark[0] != '0';
    for (int i = 0; i < TG_THEME_NAMES_COUNT; i++) {
        if (strcmp(name, THEME_NAMES[i])) continue;
        if (!strcmp(name, "Custom")) {
            char buf[TG_THEME_ROLES_COUNT][32];
            const char *colors[TG_THEME_ROLES_COUNT];
            const char *bad = read_custom_file(host, buf, colors) < 0 ? "custom.conf"
                              : theme_custom_palette(&choice->custom, colors);
            if (bad) {
                TG_LOG(host, fallback_invalid ? TG_WARN : TG_ERROR,
                       "invalid custom color %s (expected #RRGGBB)", bad);
                if (!fallback_invalid) return -1;
                choice->index = 0;
                choice->custom = THEME_PALETTES[0];
                return 0;
            }
        }
        choice->index = i;
        return 0;
    }
    TG_LOG(host, TG_ERROR, "unknown palette %s", name);
    return -1;
}

__attribute__((visibility("default")))
void tg_mod_changed(int what) {
    if (!(what & (TG_CHANGED_CONFIG | TG_CHANGED_DATA)) || !__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE)) return;
    theme_choice choice = {0};
    if (read_choice(H, &choice, 0) < 0) return;
    pthread_mutex_lock(&g_choice_lock);
    g_wanted = choice;
    pthread_mutex_unlock(&g_choice_lock);
    publish_choice(H, &choice);
}

/* This root callback runs on the UI thread, before drawing. Let the engine drop
 * decoded resources, not raw pointers: their next draw decodes the original art. */
__attribute__((visibility("default")))
int CoreRoot__DoesNeedUpdate(void *root) {
    update_fn fn = __atomic_load_n(&g_update, __ATOMIC_ACQUIRE);
    if (!fn) fn = (update_fn)required_symbol("CoreRoot__DoesNeedUpdate");
    if (root && __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&g_choice_lock);
        theme_choice choice = g_wanted;
        pthread_mutex_unlock(&g_choice_lock);
        int custom = !strcmp(THEME_NAMES[choice.index], "Custom");
        if (choice.index != g_applied || (custom && memcmp(&choice.custom, &g_custom, sizeof g_custom))) {
            while (g_flush(NULL)) {}
            /* Only this UI thread mutates active colors, with old graphics tasks drained. */
            if (custom) g_custom = choice.custom;
            __atomic_store_n(&g_palette, custom ? &g_custom : theme_palette(THEME_NAMES[choice.index]), __ATOMIC_RELEASE);
            int discarded = g_clean();
            g_invalidate(root, (ew_rect){ 0, 0, TG_SCREEN_W, TG_SCREEN_H });
            g_applied = choice.index;
            TG_LOG(H, TG_INFO, "palette %s applied live (%d cached surfaces discarded)", THEME_NAMES[choice.index], discarded);
        }
    }
    return fn(root);
}

/* Embedded Wizard 11's primitives pack their drawing colors through this PLT call,
 * even where the UI inlines constants. Bitmap pixels do not pass through it.
 * Keep white modulation unchanged: recoloring it would tint full-color pictures. */
__attribute__((visibility("default")))
uint32_t EwPackColor(int r, int g, int b, int a) {
    pack_fn fn = __atomic_load_n(&g_pack, __ATOMIC_ACQUIRE);
    if (!fn) fn = (pack_fn)required_symbol("EwPackColor");
    const tg_palette *p = __atomic_load_n(&g_palette, __ATOMIC_ACQUIRE);
    if (p) {
        uint32_t rgb = theme_stock_rgb(p, (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b);
        r = (rgb >> 16) & 255;
        g = (rgb >> 8) & 255;
        b = rgb & 255;
    }
    return fn(r, g, b, a);
}

/* Unfocused menu rows use a translucent black rectangle instead of the bitmap.
 * Match its opaque selection surface without recoloring black text or pictures. */
__attribute__((visibility("default")))
void EwFillRectangle(void *target, int frame, ew_rect clip, ew_rect area,
                     uint32_t tl, uint32_t tr, uint32_t br, uint32_t bl, int blend) {
    fill_fn fn = __atomic_load_n(&g_fill, __ATOMIC_ACQUIRE);
    if (!fn) fn = (fill_fn)required_symbol("EwFillRectangle");
    const tg_palette *p = __atomic_load_n(&g_palette, __ATOMIC_ACQUIRE);
    if (p && tl == TG_THEME_STOCK_SELECTION_FILL && tr == tl && br == tl && bl == tl) {
        uint32_t c = p->color[TG_PAL_SELECTION];
        tl = tr = br = bl = (c & 0xff00ff00u) | (c >> 16 & 255) | (c & 255) << 16;
    }
    fn(target, frame, clip, area, tl, tr, br, bl, blend);
}

/* Built-in art uses the engine's premultiplied BGRA surfaces after decode.
 * Only resources residing in the stock UI library qualify: external JPEGs,
 * video, our popups and other mods' generated atlases never enter this path. */
__attribute__((visibility("default")))
int EwBmpLoadFrame(const bitmap *res, int frame, surface *dst) {
    frame_fn fn = __atomic_load_n(&g_frame, __ATOMIC_ACQUIRE);
    if (!fn) fn = (frame_fn)required_symbol("EwBmpLoadFrame");
    int ok = fn(res, frame, dst);
    const tg_palette *p = __atomic_load_n(&g_palette, __ATOMIC_ACQUIRE);
    if (!ok || !p || !stock_bitmap(res) || res->format != 1) return ok;
    if (!dst->pixels || dst->pitch_x != 4 || res->w <= 0 || res->h <= 0 ||
        dst->pitch_y < (int64_t)res->w * 4) {
        TG_LOG(H, TG_ERROR, "unsupported stock bitmap surface");
        return 0;
    }
    int role = -1;
    unsigned opacity = 0;
    uintptr_t offset = (uintptr_t)res - (uintptr_t)g_ui_base;
    for (size_t i = 0; i < sizeof BACKGROUNDS / sizeof BACKGROUNDS[0]; i++)
        if (offset == BACKGROUNDS[i].offset) {
            role = BACKGROUNDS[i].role;
            opacity = BACKGROUNDS[i].opacity;
            break;
        }
    for (int y = 0; y < res->h; y++) {
        uint32_t *row = (uint32_t *)(dst->pixels + (size_t)y * dst->pitch_y);
        for (int x = 0; x < res->w; x++)
            row[x] = role >= 0 ? theme_background_pixel(p, row[x], role, opacity)
                               : theme_stock_pixel(p, row[x]);
    }
    return ok;
}

__attribute__((visibility("default")))
int EwBmpLoadClut(const bitmap *res, surface *dst) {
    clut_fn fn = __atomic_load_n(&g_clut, __ATOMIC_ACQUIRE);
    if (!fn) fn = (clut_fn)required_symbol("EwBmpLoadClut");
    int ok = fn(res, dst);
    const tg_palette *p = __atomic_load_n(&g_palette, __ATOMIC_ACQUIRE);
    if (!ok || !p || !stock_bitmap(res)) return ok;
    if (!dst->clut) {
        TG_LOG(H, TG_ERROR, "missing stock bitmap palette");
        return 0;
    }
    for (int i = 0; i < TG_THEME_STOCK_CLUT_ENTRIES; i++)
        dst->clut[i] = theme_stock_pixel(p, dst->clut[i]);
    return ok;
}

__attribute__((visibility("default")))
int tg_mod_init(const tg_host *host) {
    pack_fn fn = (pack_fn)NEXT("EwPackColor");
    fill_fn fill_rect = (fill_fn)NEXT("EwFillRectangle");
    frame_fn load_frame = (frame_fn)NEXT("EwBmpLoadFrame");
    clut_fn load_clut = (clut_fn)NEXT("EwBmpLoadClut");
    update_fn update = (update_fn)NEXT("CoreRoot__DoesNeedUpdate");
    flush_fn flush = (flush_fn)tg_sym("EwFlushTasks");
    clean_fn clean = (clean_fn)tg_sym("EwCleanSurfaceCache");
    invalidate_fn invalidate = (invalidate_fn)tg_sym("CoreGroup__InvalidateArea");
    Dl_info info;
    void *theme = tg_sym("DuThemeTheme_GetColor");
    if (!fn || !fill_rect || !load_frame || !load_clut || !update || !flush || !clean ||
        !invalidate || !theme || !dladdr(theme, &info)) {
        TG_LOG(host, TG_ERROR, "stock renderer symbols unavailable");
        return -1;
    }
    theme_choice choice = {0};
    if (read_choice(host, &choice, 1) < 0) return -1;
    __atomic_store_n(&g_pack, fn, __ATOMIC_RELEASE);
    __atomic_store_n(&g_fill, fill_rect, __ATOMIC_RELEASE);
    __atomic_store_n(&g_frame, load_frame, __ATOMIC_RELEASE);
    __atomic_store_n(&g_clut, load_clut, __ATOMIC_RELEASE);
    __atomic_store_n(&g_update, update, __ATOMIC_RELEASE);
    g_flush = flush;
    g_clean = clean;
    g_invalidate = invalidate;
    H = host;
    g_ui_base = info.dli_fbase;
    g_applied = choice.index;
    pthread_mutex_lock(&g_choice_lock);
    g_wanted = choice;
    pthread_mutex_unlock(&g_choice_lock);
    g_custom = choice.custom;
    const tg_palette *initial = !strcmp(THEME_NAMES[choice.index], "Custom") ? &g_custom
                                : theme_palette(THEME_NAMES[choice.index]);
    __atomic_store_n(&g_palette, initial, __ATOMIC_RELEASE);
    publish_choice(host, &choice);
    __atomic_store_n(&g_ready, 1, __ATOMIC_RELEASE);
    TG_LOG(host, TG_INFO, "palette %s%s", THEME_NAMES[choice.index], choice.dark ? "" : " (light console)");
    return 0;
}
