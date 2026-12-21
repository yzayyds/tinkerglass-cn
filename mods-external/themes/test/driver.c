/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *fake_dlsym(void *, const char *);
static int fake_dladdr(const void *, Dl_info *);
#define dlsym fake_dlsym
#define dladdr fake_dladdr
#include "../themes.c"
#undef dlsym
/* tg_sym keeps what it found: a symbol a case takes away must be looked up again. */
static void forget_symbols(void) { tg_sym_state.count = 0; }
#undef dladdr

static const char *choice = "Original";
static const char *dark_mode = "1";
static const char *missing;
static int library, other, errors, warnings, args[4], loads, load_ok = 1;
static bitmap stock = { .format = 1, .w = 3, .h = 2 };
static uintptr_t resource_offset;
static uint32_t fill_colors[4];
static int pending_tasks, cleans, invalidations, cached;
static uint32_t cached_pixels[2];

static int update(void *root) {
    assert(root == &library);
    return invalidations != 0;
}

static int flush(void *target) {
    assert(!target);
    if (!pending_tasks) return 0;
    pending_tasks--;
    return 1;
}

static int clean(void) {
    assert(!pending_tasks);
    cleans++;
    cached = 0;
    return 2;
}

static void invalidate(void *root, ew_rect r) {
    assert(root == &library && !pending_tasks);
    assert(r.x1 == 0 && r.y1 == 0 && r.x2 == TG_SCREEN_W && r.y2 == TG_SCREEN_H);
    invalidations++;
}

static uint32_t pack(int r, int g, int b, int a) {
    args[0] = r; args[1] = g; args[2] = b; args[3] = a;
    return 0x12345678;
}

static void fill(void *target, int index, ew_rect clip, ew_rect area,
                 uint32_t tl, uint32_t tr, uint32_t br, uint32_t bl, int blend) {
    assert(target == &library && index == 2 && blend == 1);
    assert(clip.x1 == -3 && clip.y1 == 4 && clip.x2 == 200 && clip.y2 == 300);
    assert(area.x1 == 1 && area.y1 == 2 && area.x2 == 100 && area.y2 == 150);
    fill_colors[0] = tl; fill_colors[1] = tr; fill_colors[2] = br; fill_colors[3] = bl;
}

static int frame(const bitmap *res, int index, surface *dst) {
    assert(res && dst && index == 0);
    loads++;
    return load_ok;
}

static int clut(const bitmap *res, surface *dst) {
    assert(res && dst);
    loads++;
    return load_ok;
}

/* tg_sym.h looks functions we don't wrap up with RTLD_DEFAULT, the wrapped ones with RTLD_NEXT;
 * on a miss it asks each loaded library, which has none of the UI's functions here. */
static void *fake_dlsym(void *handle, const char *name) {
    if (handle != RTLD_NEXT && handle != RTLD_DEFAULT) return NULL;
    if (missing && !strcmp(missing, name)) return NULL;
    if (!strcmp(name, "EwPackColor")) return (void *)pack;
    if (!strcmp(name, "EwFillRectangle")) return (void *)fill;
    if (!strcmp(name, "EwBmpLoadFrame")) return (void *)frame;
    if (!strcmp(name, "EwBmpLoadClut")) return (void *)clut;
    if (!strcmp(name, "CoreRoot__DoesNeedUpdate")) return (void *)update;
    if (!strcmp(name, "EwFlushTasks")) return (void *)flush;
    if (!strcmp(name, "EwCleanSurfaceCache")) return (void *)clean;
    if (!strcmp(name, "CoreGroup__InvalidateArea")) return (void *)invalidate;
    if (!strcmp(name, "DuThemeTheme_GetColor")) return &library;
    assert(0);
    return NULL;
}

static int fake_dladdr(const void *p, Dl_info *info) {
    info->dli_fbase = p == &library || p == &stock
        ? (void *)((uintptr_t)&stock - resource_offset) : &other;
    return 1;
}

static int host_path(int kind, const char *mod, char *out, int n) {
    const char *dir = getenv("TG_TEST_RUN_DIR");
    if (!dir) return -1;
    if (kind == TG_PATH_KIND_RUN) {
        int r = snprintf(out, (size_t)n, "%s/run/%s", dir, mod ? mod : "themes");
        return r >= 0 && r < n ? r : -1;
    }
    if (kind == TG_PATH_KIND_DATA) {
        int r = snprintf(out, (size_t)n, "%s/data/%s", dir, mod ? mod : "themes");
        return r >= 0 && r < n ? r : -1;
    }
    return -1;
}

static void write_custom_conf(const char *body) {
    char dir[512], path[544];
    assert(host_path(TG_PATH_KIND_DATA, NULL, dir, sizeof dir) > 0);
    mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/custom.conf", dir);
    if (!body) {
        unlink(path);
        return;
    }
    FILE *fp = fopen(path, "w");
    assert(fp);
    fputs(body, fp);
    fclose(fp);
}

static int config(const char *mod, const char *key, char *out, int n) {
    if (!mod && !strcmp(key, "palette")) {
        if (!choice) return -1;
        return snprintf(out, (size_t)n, "%s", choice);
    }
    if (!mod && !strcmp(key, "dark")) return snprintf(out, (size_t)n, "%s", dark_mode);
    assert(0);
    return -1;
}

static void log_message(char level, const char *component, const char *fmt, ...) {
    assert(!strcmp(component, "themes"));
    if (level == TG_ERROR) errors++;
    if (level == TG_WARN) warnings++;
    (void)fmt;
}

static const tg_host host = {
    .mod_id = "themes", .cfg_get = config,
    .path = host_path, .log = log_message,
};

static uint32_t pixel(uint32_t rgb, unsigned a) {
    unsigned r = (rgb >> 16 & 255) * (a + 1) / 256;
    unsigned g = (rgb >> 8 & 255) * (a + 1) / 256;
    unsigned b = (rgb & 255) * (a + 1) / 256;
    return a << 24 | r << 16 | g << 8 | b;
}

static void packed(uint32_t rgb, int a, uint32_t expected) {
    assert(EwPackColor(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, a) == 0x12345678);
    assert(args[0] == (int)(expected >> 16 & 255));
    assert(args[1] == (int)(expected >> 8 & 255));
    assert(args[2] == (int)(expected & 255));
    assert(args[3] == a);
}

static void draw_cached_panel(void) {
    if (cached) return;
    cached_pixels[0] = TG_THEME_STOCK_MENU_BACKGROUND_FILL;
    cached_pixels[1] = TG_THEME_STOCK_MENU_BACKGROUND_BORDER;
    surface dst = { .pixels = (void *)cached_pixels, .pitch_x = 4, .pitch_y = 8 };
    assert(EwBmpLoadFrame(&stock, 0, &dst) == 1);
    cached = 1;
}

static void assert_palette_file(const tg_palette *want) {
    char p[512];
    if (host_path(TG_PATH_KIND_RUN, TG_PALETTE_FILE, p, sizeof p) < 0) return;
    FILE *fp = fopen(p, "rb");
    if (!want) {
        assert(!fp);
        return;
    }
    assert(fp);
    /* shapes make it a version 2 file; without them it stays the version 1 file */
    const tg_style *style = NULL;
    static const tg_style none;
    const tg_palette *console = theme_console(choice, dark_mode[0] != '0', &style);
    if (console && want == theme_palette(choice)) want = console;   /* Windows 7: the translucent one */
    tg_style_file f = { .style = none };
    size_t size = style ? sizeof f : sizeof f.head;
    assert(fread(&f, 1, sizeof f, fp) == size);
    fclose(fp);
    assert(f.head.magic == TG_PALETTE_MAGIC);
    assert(f.head.version == (style ? TG_PALETTE_VERSION_STYLED : TG_PALETTE_VERSION));
    assert(memcmp(&f.head.palette, want, sizeof *want) == 0);
    assert(memcmp(&f.style, style ? style : &none, sizeof none) == 0);
}

int main(void) {
    char data_root[512];
    snprintf(data_root, sizeof data_root, "%s/data", getenv("TG_TEST_RUN_DIR"));
    mkdir(data_root, 0755);
    snprintf(data_root, sizeof data_root, "%s/run", getenv("TG_TEST_RUN_DIR"));
    mkdir(data_root, 0755);

    assert(CoreRoot__DoesNeedUpdate(&library) == 0);
    packed(TG_THEME_STOCK_ACCENT, 127, TG_THEME_STOCK_ACCENT);
    assert(!theme_palette("unknown"));
    assert(!theme_palette("Custom"));
    for (int i = 0; i < TG_THEME_NAMES_COUNT; i++) {
        choice = THEME_NAMES[i];
        assert(tg_mod_init(&host) == 0);
        const tg_palette *p = g_palette;
        assert_palette_file(p);
        if (!strcmp(choice, "Custom")) assert(!memcmp(p, &THEME_PALETTES[0], sizeof *p));
        uint32_t accent = p ? p->color[TG_PAL_ACCENT] : TG_THEME_STOCK_ACCENT;
        const ew_rect clip = { -3, 4, 200, 300 }, area = { 1, 2, 100, 150 };
        uint32_t black = TG_THEME_STOCK_SELECTION_FILL;
        EwFillRectangle(&library, 2, clip, area, black, black, black, black, 1);
        uint32_t selected = p ? p->color[TG_PAL_SELECTION] : black;
        selected = (selected & 0xff00ff00u) | (selected >> 16 & 255) | (selected & 255) << 16;
        for (int j = 0; j < 4; j++) assert(fill_colors[j] == selected);
        EwFillRectangle(&library, 2, clip, area, black, black, black, 0, 1);
        assert(fill_colors[0] == black && fill_colors[1] == black &&
               fill_colors[2] == black && fill_colors[3] == 0);
        const uint32_t protected[] = { 0x00ee8b, 0xe67e22, 0xf5222d, 0xffffff, 0, 0x345678 };
        for (unsigned a = 0; a < 256; a++) {
            packed(TG_THEME_STOCK_ACCENT, a, accent);
            assert(theme_stock_pixel(p, pixel(TG_THEME_STOCK_ACCENT, a)) == pixel(accent, a));
            for (size_t j = 0; j < sizeof protected / sizeof protected[0]; j++) {
                packed(protected[j], a, protected[j]);
                assert(theme_stock_pixel(p, pixel(protected[j], a)) == pixel(protected[j], a));
            }
        }

        uint32_t yellow = pixel(TG_THEME_STOCK_ACCENT, 200);
        uint32_t neutral = pixel(TG_THEME_STOCK_BACKGROUND, 255);
        uint32_t data[] = { yellow, 0xffe67e22, 0xffffffff, 0xdeadbeef,
                            neutral, 0, 0xff345678, 0xdeadbeef };
        surface dst = { .pixels = (void *)data, .pitch_x = 4, .pitch_y = 16 };
        int before = loads;
        assert(EwBmpLoadFrame(&stock, 0, &dst) == 1 && loads == before + 1);
        assert(data[0] == pixel(accent, 200));
        assert(data[1] == 0xffe67e22 && data[2] == 0xffffffff);
        assert(data[3] == 0xdeadbeef && data[7] == 0xdeadbeef);
        assert(data[4] == (p ? p->color[TG_PAL_CARD] : neutral));
        assert(data[5] == 0 && data[6] == 0xff345678);

        bitmap external = stock;
        data[0] = yellow;
        assert(EwBmpLoadFrame(&external, 0, &dst) == 1 && data[0] == yellow);
        stock.format = 12;
        assert(EwBmpLoadFrame(&stock, 0, &dst) == 1 && data[0] == yellow);
        stock.format = 1;
        load_ok = 0;
        assert(EwBmpLoadFrame(&stock, 0, &dst) == 0 && data[0] == yellow);
        load_ok = 1;

        uint32_t colors[TG_THEME_STOCK_CLUT_ENTRIES + 1];
        for (size_t j = 0; j < sizeof colors / sizeof colors[0]; j++) colors[j] = yellow;
        dst.clut = colors;
        stock.format = 11;
        assert(EwBmpLoadClut(&stock, &dst) == 1);
        for (int j = 0; j < TG_THEME_STOCK_CLUT_ENTRIES; j++) assert(colors[j] == pixel(accent, 200));
        assert(colors[TG_THEME_STOCK_CLUT_ENTRIES] == yellow);
        colors[0] = yellow;
        assert(EwBmpLoadClut(&external, &dst) == 1 && colors[0] == yellow);
        stock.format = 1;

        for (size_t j = 0; j < sizeof BACKGROUNDS / sizeof BACKGROUNDS[0]; j++) {
            resource_offset = BACKGROUNDS[j].offset;
            assert(tg_mod_init(&host) == 0);
            unsigned opacity = BACKGROUNDS[j].opacity;
            uint32_t base = j ? 0 : TG_THEME_STOCK_BACKGROUND;
            uint32_t original = pixel(base, opacity);
            uint32_t surface_color = p ? p->color[BACKGROUNDS[j].role] : original;
            uint32_t bg[] = { original, 0, pixel(base, opacity / 2), 0xdeadbeef,
                              original, original, original, 0xdeadbeef };
            surface background = { .pixels = (void *)bg, .pitch_x = 4, .pitch_y = 16 };
            assert(EwBmpLoadFrame(&stock, 0, &background) == 1);
            assert(bg[0] == surface_color && bg[4] == surface_color);
            assert(bg[1] == 0 && bg[3] == 0xdeadbeef && bg[7] == 0xdeadbeef);
            unsigned edge_alpha = ((opacity / 2) * 255 + opacity / 2) / opacity;
            assert(bg[2] == (p ? pixel(surface_color, edge_alpha) : pixel(base, opacity / 2)));
            bg[0] = original;
            assert(EwBmpLoadFrame(&external, 0, &background) == 1 && bg[0] == original);
            if (j == 0) {
                uint32_t edge = TG_THEME_STOCK_MENU_BACKGROUND_BORDER;
                uint32_t center = TG_THEME_STOCK_MENU_BACKGROUND_FILL, middle = 0, faded = 0;
                for (int sh = 0; sh < 32; sh += 8) {
                    middle |= (((edge >> sh & 255) + (center >> sh & 255)) / 2) << sh;
                    faded |= ((edge >> sh & 255) / 2) << sh;
                }
                uint32_t border[] = { edge, center, middle, 0xdeadbeef, faded, 0, center, 0xdeadbeef };
                surface edge_bg = { .pixels = (void *)border, .pitch_x = 4, .pitch_y = 16 };
                assert(EwBmpLoadFrame(&stock, 0, &edge_bg) == 1);
                assert(border[0] == (p ? p->color[TG_PAL_CARD_EDGE] : edge));
                assert(border[1] == (p ? p->color[TG_PAL_CARD] : center));
                assert(border[3] == 0xdeadbeef && border[5] == 0 && border[7] == 0xdeadbeef);
                if (p) {
                    assert(border[2] >> 24 == 255 && border[4] >> 24 == 128);
                    for (int sh = 0; sh < 24; sh += 8) {
                        int a = p->color[TG_PAL_CARD] >> sh & 255;
                        int b = p->color[TG_PAL_CARD_EDGE] >> sh & 255;
                        assert(abs((int)(border[2] >> sh & 255) - (a + b) / 2) <= 1);
                        assert(abs((int)(border[4] >> sh & 255) - b / 2) <= 1);
                    }
                } else assert(border[2] == middle && border[4] == faded);
            }
        }
        resource_offset = 0;
        assert(tg_mod_init(&host) == 0);
    }

    stock.w = 2;
    stock.h = 1;
    resource_offset = TG_THEME_STOCK_MENU_BACKGROUND_OFFSET;
    choice = "Original";
    assert(tg_mod_init(&host) == 0);
    assert_palette_file(NULL);
    draw_cached_panel();
    for (int i = 0; i < TG_THEME_NAMES_COUNT; i++) {
        choice = THEME_NAMES[i];
        const tg_palette *previous = g_palette;
        tg_mod_changed(TG_CHANGED_CONFIG);
        assert(g_palette == previous && cached);
        pending_tasks = 3;
        int before = cleans;
        const tg_palette *next = !strcmp(choice, "Custom") ? &g_custom : theme_palette(choice);
        assert_palette_file(!strcmp(choice, "Custom") ? &g_wanted.custom : next);
        assert(CoreRoot__DoesNeedUpdate(&library) >= 0);
        assert(cleans == before + (previous != next));
        if (previous != next) assert(!cached && !pending_tasks);
        else pending_tasks = 0;
        draw_cached_panel();
        assert(cached_pixels[0] == (next ? next->color[TG_PAL_CARD] : TG_THEME_STOCK_MENU_BACKGROUND_FILL));
        assert(cached_pixels[1] == (next ? next->color[TG_PAL_CARD_EDGE] : TG_THEME_STOCK_MENU_BACKGROUND_BORDER));
        assert(g_palette == next);
    }
    /* Dark mode off: the console gets the light variant, DJI's menus keep the dark palette. */
    choice = "Windows 98";
    tg_mod_changed(TG_CHANGED_CONFIG);
    CoreRoot__DoesNeedUpdate(&library);
    const tg_style *shapes = NULL;
    assert(theme_console(choice, 1, &shapes) == theme_palette(choice) && shapes);
    assert(shapes->flags == (TG_STYLE_BEVEL | TG_STYLE_CHECKBOX | TG_STYLE_TRACKBAR) && shapes->square == 100);
    assert_palette_file(theme_palette(choice));
    int light_cleans = cleans;
    dark_mode = "0";
    tg_mod_changed(TG_CHANGED_CONFIG);
    CoreRoot__DoesNeedUpdate(&library);
    assert(cleans == light_cleans && g_palette == theme_palette(choice));
    assert_palette_file(&THEME_LIGHT[THEME_WINDOWS_98]);
    assert(theme_console(choice, 0, &shapes) == &THEME_LIGHT[THEME_WINDOWS_98] && shapes->bevel_light == 0xffffffff);
    choice = "Ember";
    tg_mod_changed(TG_CHANGED_CONFIG);
    assert_palette_file(&THEME_LIGHT[THEME_EMBER]);
    assert(!theme_console("Original", 0, &shapes) && !shapes);
    assert(theme_console("Windows 7", 1, &shapes) == &THEME_GLASS_WINDOWS_7 && shapes->modal >> 24 == 0xff);
    assert(theme_palette("Windows 7")->color[TG_PAL_CARD] >> 24 == 0xff && THEME_GLASS_WINDOWS_7.color[TG_PAL_CARD] >> 24 < 0xff);
    dark_mode = "1";
    choice = "Custom";
    tg_mod_changed(TG_CHANGED_CONFIG);
    CoreRoot__DoesNeedUpdate(&library);
    /* Custom data file edits arrive via TG_CHANGED_DATA and keep role opacity. */
    write_custom_conf("card=#123aBC\nline=#010203\n");
    tg_mod_changed(TG_CHANGED_DATA);
    assert(g_palette->color[TG_PAL_CARD] == THEME_PALETTES[0].color[TG_PAL_CARD]);
    int custom_cleans = cleans;
    pending_tasks = 2;
    CoreRoot__DoesNeedUpdate(&library);
    draw_cached_panel();
    assert(cleans == custom_cleans + 1 && cached_pixels[0] == 0xff123abc);
    assert(g_palette->color[TG_PAL_LINE] == 0x30010203);
    assert_palette_file(&g_custom);
    const char *invalid[] = { "", "#12345", "#1234567", "123456", "#12gg00",
                              "#123456 trailing text" };
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        char line[128];
        snprintf(line, sizeof line, "card=%s\n", invalid[i]);
        write_custom_conf(line);
        int before_errors = errors;
        tg_mod_changed(TG_CHANGED_DATA);
        CoreRoot__DoesNeedUpdate(&library);
        assert(errors == before_errors + 1 && cleans == custom_cleans + 1);
        assert(g_palette->color[TG_PAL_CARD] == 0xff123abc);
    }
    errors = 0;
    write_custom_conf("card=#654321\n");
    tg_mod_changed(TG_CHANGED_DATA);
    write_custom_conf("card=#abcdef\n");
    tg_mod_changed(TG_CHANGED_DATA);
    CoreRoot__DoesNeedUpdate(&library);
    assert(g_palette->color[TG_PAL_CARD] == 0xffabcdef);
    assert(THEME_PALETTES[0].color[TG_PAL_CARD] == 0xff0b1315);
    choice = "Ember";
    tg_mod_changed(TG_CHANGED_CONFIG);
    choice = "Original";
    tg_mod_changed(TG_CHANGED_CONFIG);
    CoreRoot__DoesNeedUpdate(&library);
    draw_cached_panel();
    assert(!g_palette && cached_pixels[0] == TG_THEME_STOCK_MENU_BACKGROUND_FILL &&
           cached_pixels[1] == TG_THEME_STOCK_MENU_BACKGROUND_BORDER);
    assert_palette_file(NULL);
    int before = cleans;
    choice = NULL;
    tg_mod_changed(TG_CHANGED_CONFIG);
    CoreRoot__DoesNeedUpdate(&library);
    assert(errors == 1 && cleans == before && !g_palette);
    assert(tg_mod_init(&host) == -1);
    choice = "Custom";
    write_custom_conf("card=#123456789\n");
    int before_warnings = warnings;
    assert(tg_mod_init(&host) == 0 && !g_palette && g_applied == 0);
    assert(warnings == before_warnings + 1);
    write_custom_conf(NULL);
    choice = "Ember";
    forget_symbols();
    missing = "EwBmpLoadFrame";
    assert(tg_mod_init(&host) == -1);
    const char *live_symbols[] = { "CoreRoot__DoesNeedUpdate", "EwFlushTasks",
                                   "EwCleanSurfaceCache", "CoreGroup__InvalidateArea" };
    for (size_t i = 0; i < sizeof live_symbols / sizeof live_symbols[0]; i++) {
        forget_symbols();
        missing = live_symbols[i];
        assert(tg_mod_init(&host) == -1);
    }
    assert(errors == 7);
    puts("theme hooks passed");
    return 0;
}
