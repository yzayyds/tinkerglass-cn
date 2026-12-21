/*
 * aircraft_list — hide aircraft from the goggles' Select Aircraft list (view.h).
 *
 * The list (libew_gls.so, DuStatusMenu) reads a table of product types in the global
 * UavSwitchDataSource: its menu data source answers Size and At(row) from that table, and the
 * radio group skips a row whose At is NULL (mods/analog/RE-aircraft-switch.md, "Tiles"). This
 * preload wraps only At, exported and bound by symbol in the class vtable, and returns NULL for a
 * hidden row. Size, the table and the radio mark (OnGet/OnSetToSetUavType) are not wrapped, so an
 * aircraft that pairs or is switched to from the remote controller is still accepted, and rows
 * another mod adds stay visible. The row the radio mark is on stays listed even when hidden; while
 * analog is on the mark is on ANALOG, so a hidden aircraft is then hidden too, but the list never
 * drops to no aircraft at all (view.h).
 *
 * Checked on the goggles: the radio group gives each tile the index it asked At for, skipped rows
 * counted, so the radio mark's getter and setter keep seeing table indices and nothing needs
 * translating.
 *
 * Layout of UavSwitchDataSource on the Goggles 3 01.00.1600 (Ghidra, DuStatusMenu.c's bounds checks):
 * the selected table index at +0x230, the table int[13] at +0x238, its length at +0x26c; the same
 * offsets in the Goggles N3's 01.00.0900 (OnGet, At and Size read them). The N3 loads the UI library
 * RTLD_LOCAL, out of dlsym's reach: every lookup goes through tg_sym.
 * Settings are live: they apply the next time the list opens.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <dlfcn.h>
#include <stdio.h>

#include "tg.h"
#include "tg_sym.h"
#include "view.h"

TG_MOD("aircraft_list");

#define DS_SELECTED 0x230
#define DS_TABLE 0x238
#define DS_LENGTH 0x26c

typedef void *(*at_fn)(void *self, int row);
typedef void *(*auto_fn)(void *ref, void *vmt);
typedef int (*get_fn)(void *self);

static const tg_host *H;
static int g_active;                 /* tg_mod_init found DJI's data source */
static unsigned g_hide;              /* view.h: bit i hides AL_TYPES[i] */
static auto_fn g_auto;               /* EwGetAutoObject */
static void *g_ds_ref, *g_ds_vmt;    /* DuStatusMenu::gUavSwitchDataSource */
static at_fn g_at;
static get_fn g_get;                 /* OnGetToSetUavType, first definition */

/* The exported wrapper is preloaded into dji_glasses' children too, where tg_mod_init never ran:
 * resolve the real function lazily. The anchor must lie in this library: the address of an exported
 * wrapper is the first definition loaded, which may be another module's. */
#define REAL(var, name) (var ? var : (var = (__typeof__(var))tg_sym_next(name, (const void *)&g_active)))

static int active(void) { return __atomic_load_n(&g_active, __ATOMIC_ACQUIRE); }

/* The row the radio mark is on, not +0x230: analog's OnGet wrapper puts the mark on ANALOG, and
 * keeping DJI's selection then lists a hidden aircraft without its mark. OnGet is a plain getter
 * (analog's answers from state Size set), so calling it from At neither recurses nor blocks. */
static int marked_row(const char *ds) {
    if (!g_get) g_get = (get_fn)tg_sym("DuStatusMenuUavSwitchDataSource_OnGetToSetUavType");
    return g_get ? g_get((void *)ds) : *(const int *)(ds + DS_SELECTED);
}

static int row_hidden(int row) {
    const char *p = g_auto(g_ds_ref, g_ds_vmt);
    return p && al_row_hidden((const int *)(p + DS_TABLE), *(const int *)(p + DS_LENGTH),
                              marked_row(p), *(const int *)(p + DS_SELECTED),
                              __atomic_load_n(&g_hide, __ATOMIC_RELAXED), row);
}

__attribute__((visibility("default")))
void *DuStatusMenuUavSwitchItemMenuDataSource_At(void *self, int row) {
    if (!REAL(g_at, "DuStatusMenuUavSwitchItemMenuDataSource_At")) return NULL;
    if (active() && row_hidden(row)) return NULL;   /* the radio group skips it */
    return g_at(self, row);
}

static unsigned read_hide(void) {
    unsigned hide = 0;
    for (int i = 0; i < AL_NTYPES; i++) {
        char key[16], v[8] = "";
        snprintf(key, sizeof key, "show_%d", AL_TYPES[i]);
        H->cfg_get(NULL, key, v, sizeof v);
        if (v[0] == '0') hide |= 1u << i;
    }
    return hide;
}

static void log_hide(unsigned hide) {
    int n = 0;
    for (int i = 0; i < AL_NTYPES; i++) n += hide >> i & 1u;
    TG_LOG(H, TG_INFO, "%d of %d aircraft hidden", n, AL_NTYPES);
}

__attribute__((visibility("default"))) void tg_mod_changed(int what) {
    if (!(what & TG_CHANGED_CONFIG) || !active()) return;
    unsigned hide = read_hide();
    if (hide == __atomic_load_n(&g_hide, __ATOMIC_RELAXED)) return;
    __atomic_store_n(&g_hide, hide, __ATOMIC_RELAXED);
    log_hide(hide);
}

__attribute__((visibility("default")))
int tg_mod_init(const tg_host *host) {
    H = host;
    g_auto = (auto_fn)tg_sym("EwGetAutoObject");
    g_ds_ref = tg_sym("DuStatusMenugUavSwitchDataSource");
    g_ds_vmt = tg_sym("__vmt_DuStatusMenuUavSwitchDataSource");
    if (!g_auto || !g_ds_ref || !g_ds_vmt) {
        TG_LOG(H, TG_WARN, "DJI's aircraft list not found; it stays complete");
        return 0;   /* harmless: the stock list, not a failed start */
    }
    __atomic_store_n(&g_hide, read_hide(), __ATOMIC_RELAXED);
    __atomic_store_n(&g_active, 1, __ATOMIC_RELEASE);
    log_hide(g_hide);
    return 0;
}
