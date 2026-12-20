/*
 * qol — Quality of Life tweaks for DJI Goggles 3 (fw 01.00.1600).
 *
 * Preload mod in dji_glasses with independent live toggles (mod.json, rules.h):
 *   - Notification filter: wraps DuNotificationViewCapsule_UpdateCaption and
 *     DuNotificationViewToast_PopUpWithNotification via RTLD_NEXT to hide selected
 *     non-critical banners/toasts (camera/vision/gimbal calibration notices, advisory
 *     warning zones, SD card nags, low-power mode). High-severity alerts (level >= 3),
 *     safety/flight/airspace-enforcement notices, and the analog mod's own notifications
 *     are never suppressed. Notification filters default to off.
 *   - Selective stock DJI OSD & phantom diopter hider: walks DuOSDView, DuOSDOALayer,
 *     DuOSDRecordAndCapture, DuOSDRecordIndicators, root, and GlobalDialogLayer on the
 *     UI thread (4 Hz), classifies each unique vmt once via dladdr(), and suppresses
 *     selected views via opacity only (bgsupp.h) so DJI's focus/visibility state is
 *     never disturbed and turning a switch off restores the exact stock opacity.
 *   - Double-tap Real View gate while armed: chains onto libapp_util.so's GOT slots
 *     for VstManager/VirtualLvManager toggles (doubletap.h) using DuOSDgCommonStatus's
 *     armed state plus a 5 s post-disarm grace period. Closing Real View always passes.
 *   - Keep goggles awake: holds MxPowerManagementIdleManager busy while enabled and
 *     releases it cleanly when disabled (matching the analog mod's stock_ui.c).
 *
 * Every subsystem resolves its symbols independently and degrades gracefully if any
 * symbol is absent. Every exported wrapper checks active() so child processes that
 * inherit LD_PRELOAD pass straight through to RTLD_NEXT.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "tg.h"
#include "bgsupp.h"
#include "doubletap.h"
#include "rules.h"

TG_MOD("qol");

#define EXPORT __attribute__((visibility("default")))
#define REAL(ret, name, ...) \
    static ret (*real)(__VA_ARGS__); \
    if (!real) real = (ret (*)(__VA_ARGS__))dlsym(RTLD_NEXT, name)

/* Verified MxNotificationNotification & Embedded Wizard layout on G3 fw 01.00.1600 */
#define LINE_CAPTION  0x48
#define NOTE_CAPTION  0x58
#define NOTE_LEVEL    0x78
#define NOTE_SOURCE   0x7c      /* distinguishes goggles vs HMS notification tables */
#define NOTE_KIND     0x80
#define NOTE_CODE     0x84
#define ANCESTOR      0x10
#define IMAGE_OPACITY 0x8c

static const tg_host *H;
static const tg_display_api *g_display;
static int g_active;
static unsigned g_cfg;
static int g_armed;
static int g_cfg_dirty;
static void *volatile g_root;

static inline int active(void) { return __atomic_load_n(&g_active, __ATOMIC_ACQUIRE); }
static inline unsigned cfg_now(void) { return __atomic_load_n(&g_cfg, __ATOMIC_RELAXED); }

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- deduplicated debug logger (UI thread, bounded to avoid flash spam) --- */
#define SEEN_LOG_MAX 32
static uint32_t g_seen_log[SEEN_LOG_MAX];
static int g_seen_log_n;

static uint32_t fnv1a(const void *data, size_t n, uint32_t h)
{
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static int log_once(uint32_t hash)
{
    for (int i = 0; i < g_seen_log_n; i++)
        if (g_seen_log[i] == hash) return 0;
    if (g_seen_log_n < SEEN_LOG_MAX) g_seen_log[g_seen_log_n++] = hash;
    else g_seen_log[hash % SEEN_LOG_MAX] = hash;
    return 1;
}

/* ---- DJI UI symbols (resolved in late_init once libew_gls.so is loaded) --- */
static struct {
    int (*count)(void *);
    void *(*at)(void *, int);
    int (*get_opacity)(void *);
    void (*set_opacity)(void *, int);
    void (*set_visible)(void *, unsigned char);
    void (*image_opacity)(void *, int);
    void *(*auto_obj)(void *, void *);
    void (*capsule_event)(void *, void *);
    void (*toast_event)(void *, void *);
    void *vmt_group, *vmt_image;
    void *vmt_osd, *vmt_oa, *vmt_record, *vmt_indicators;
    void *vmt_notes, *vmt_capsule, *vmt_toast, *vmt_dialogs;
    /* armed status */
    void *status, *status_class;
    int (*connected)(void *);
    int (*motors)(void *);
    /* idle manager (stay awake) */
    void *idle, *idle_class;
    int (*idle_state)(void *);
    int (*has_reason)(void *);
    void (*become_busy)(void *);
    void (*leave_busy)(void *);
    int ready;
} U;

/* ---- Notification filter (Capsule banner + Toast popup) ------------------- */

static int filter_note(void *note, const char *where)
{
    if (!note) return 0;
    const unsigned cfg = cfg_now();
    const int level  = *(const int32_t *)((const char *)note + NOTE_LEVEL);
    const int source = *(const int32_t *)((const char *)note + NOTE_SOURCE);
    const int kind   = *(const int32_t *)((const char *)note + NOTE_KIND);
    const int code   = *(const int32_t *)((const char *)note + NOTE_CODE);
    const uint16_t *wline  = *(const uint16_t *const *)((const char *)note + LINE_CAPTION);
    const uint16_t *wtoast = *(const uint16_t *const *)((const char *)note + NOTE_CAPTION);
    char line[192], toast[192];
    qol_utf16_ascii_lower(wline, line, sizeof line);
    qol_utf16_ascii_lower(wtoast, toast, sizeof toast);

    const int hide = qol_note_hidden(cfg, source, kind, code, level, line, toast);
    if ((cfg & QOL_LOG_DEBUG) && H) {
        uint32_t h = fnv1a(where, strlen(where), 2166136261u);
        h = fnv1a(&source, sizeof source, h);
        h = fnv1a(&kind, sizeof kind, h);
        h = fnv1a(&code, sizeof code, h);
        h = fnv1a(&level, sizeof level, h);
        h = fnv1a(line, strlen(line), h);
        h = fnv1a(toast, strlen(toast), h);
        if (log_once(h)) {
            TG_LOG(H, TG_INFO, "note[%s] src=%d kind=%d code=%d level=%d %s | line=\"%s\" toast=\"%s\"",
                   where, source, kind, code, level, hide ? "HIDDEN" : "shown", line, toast);
        }
    }
    return hide;
}

EXPORT void DuNotificationViewCapsule_UpdateCaption(void *self, void *note)
{
    REAL(void, "DuNotificationViewCapsule_UpdateCaption", void *, void *);
    if (active() && note && U.set_visible && filter_note(note, "capsule")) {
        U.set_visible(self, 0);
        return;
    }
    if (real) real(self, note);
}

EXPORT void DuNotificationViewToast_PopUpWithNotification(void *self, void *note)
{
    REAL(void, "DuNotificationViewToast_PopUpWithNotification", void *, void *);
    if (active() && note && filter_note(note, "toast")) note = NULL;
    if (real) real(self, note);
}

/* ---- VMT cache + opacity-only OSD / diopter suppression (UI thread) ------- */

static void *vmt_of(void *o) { return o ? *(void **)o : NULL; }

static int is_a(void *o, void *cls)
{
    if (!cls) return 0;
    for (void *v = vmt_of(o); v; v = *(void **)((char *)v + ANCESTOR))
        if (v == cls) return 1;
    return 0;
}

static int image_get_opacity(void *v) { return *(int32_t *)((char *)v + IMAGE_OPACITY); }

static void *child_vmt(void *group, void *vmt)
{
    if (!group || !vmt || !U.count || !U.at) return NULL;
    for (int i = 0, n = U.count(group); i < n; i++) {
        void *v = U.at(group, i);
        if (vmt_of(v) == vmt) return v;
    }
    return NULL;
}

#define VMT_CACHE_MAX 96
static struct {
    void *vmt;
    const char *sym;        /* static .dynstr pointer from dladdr() */
    unsigned osd_bit;
    unsigned oa_bit;
    int diopter;
    int logged;
} g_vmt_cache[VMT_CACHE_MAX];
static int g_vmt_cache_n;

static int vmt_classify(void *vmt, int in_oa, unsigned cfg, unsigned *osd_bit, int *is_diopter)
{
    if (!vmt) return 0;
    for (int i = 0; i < g_vmt_cache_n; i++) {
        if (g_vmt_cache[i].vmt == vmt) {
            if ((cfg & QOL_LOG_DEBUG) && !g_vmt_cache[i].logged && H && g_vmt_cache[i].sym[0]) {
                g_vmt_cache[i].logged = 1;
                TG_LOG(H, TG_INFO, "ui view class: %s (osd=0x%x oa=0x%x diopter=%d)",
                       g_vmt_cache[i].sym, g_vmt_cache[i].osd_bit, g_vmt_cache[i].oa_bit, g_vmt_cache[i].diopter);
            }
            *osd_bit = in_oa ? g_vmt_cache[i].oa_bit : g_vmt_cache[i].osd_bit;
            *is_diopter = g_vmt_cache[i].diopter;
            return 1;
        }
    }
    Dl_info di = { 0 };
    const char *sym = (dladdr(vmt, &di) && di.dli_sname) ? di.dli_sname : "";
    const unsigned b0 = qol_osd_class_bit(sym, 0);
    const unsigned b1 = qol_osd_class_bit(sym, 1);
    const int diop = qol_is_diopter_vmt(sym);
    int logged = 0;
    if ((cfg & QOL_LOG_DEBUG) && H && sym[0]) {
        logged = 1;
        TG_LOG(H, TG_INFO, "ui view class: %s (osd=0x%x oa=0x%x diopter=%d)", sym, b0, b1, diop);
    }
    if (g_vmt_cache_n < VMT_CACHE_MAX) {
        g_vmt_cache[g_vmt_cache_n++] = (typeof(g_vmt_cache[0])){ vmt, sym, b0, b1, diop, logged };
    }
    *osd_bit = in_oa ? b1 : b0;
    *is_diopter = diop;
    return 1;
}

#define SUPP_MAX 96
static struct { void *view; int image; bg_supp s; } g_supp[SUPP_MAX];
static int g_nsupp;

static void supp_view(void *v, int want, int seen[SUPP_MAX])
{
    if (!v) return;
    const int image = is_a(v, U.vmt_image);
    if (image ? !U.image_opacity : !is_a(v, U.vmt_group)) return;
    int i = 0;
    while (i < g_nsupp && g_supp[i].view != v) i++;
    if (i == g_nsupp) {
        if (!want || i == SUPP_MAX) return;
        g_supp[g_nsupp++] = (typeof(g_supp[0])){ v, image, { 0, 0 } };
    } else if (g_supp[i].image != image) {
        g_supp[i] = (typeof(g_supp[0])){ v, image, { 0, 0 } };
    }
    seen[i] = 1;
    if (image) bgsupp_tick(&g_supp[i].s, want, v, image_get_opacity, U.image_opacity);
    else bgsupp_tick(&g_supp[i].s, want, v, U.get_opacity, U.set_opacity);
}

static void walk_osd_children(void *container, int in_oa, unsigned cfg, int seen[SUPP_MAX])
{
    if (!container) return;
    for (int i = 0, n = U.count(container); i < n; i++) {
        void *v = U.at(container, i);
        unsigned bit = 0;
        int diop = 0;
        vmt_classify(vmt_of(v), in_oa, cfg, &bit, &diop);
        supp_view(v, (bit && (cfg & bit) != 0u) ? 1 : 0, seen);
    }
}

static void walk_osd(void *root, unsigned cfg, int seen[SUPP_MAX])
{
    void *osd = child_vmt(root, U.vmt_osd);
    if (!osd) return;
    walk_osd_children(osd, 0, cfg, seen);

    /* Walk DuOSDRecordAndCapture and DuOSDRecordIndicators children so hide_osd_rec
     * (RecStateGroupWithTime / CaptureIndicator / PanoIndicator) and hide_osd_sd
     * (DuOSDSDStateGroup) remain completely independent. */
    void *rec = child_vmt(osd, U.vmt_record);
    walk_osd_children(rec, 0, cfg, seen);
    void *ind = child_vmt(rec, U.vmt_indicators);
    walk_osd_children(ind, 0, cfg, seen);

    /* Obstacle avoidance layer: DuOSDAuxiliaryLineView follows hide_osd_guides,
     * while obstacle widgets follow hide_osd_aircraft. */
    void *oa = child_vmt(root, U.vmt_oa);
    walk_osd_children(oa, 1, cfg, seen);
}

static void walk_diopter(void *root, unsigned cfg, int seen[SUPP_MAX])
{
    const int want_diop = (cfg & QOL_HIDE_DIOPTER) != 0u;
    if (!want_diop && !g_nsupp && !(cfg & QOL_LOG_DEBUG)) return;
    void *containers[2] = { root, child_vmt(root, U.vmt_dialogs) };
    for (int c = 0; c < 2; c++) {
        if (!containers[c]) continue;
        for (int i = 0, n = U.count(containers[c]); i < n; i++) {
            void *v = U.at(containers[c], i);
            unsigned bit = 0;
            int diop = 0;
            vmt_classify(vmt_of(v), 0, cfg, &bit, &diop);
            if (diop) supp_view(v, want_diop, seen);
        }
    }
}

/* ---- Stay awake (UI thread, mirrors the analog mod's stock_ui.c) --------------- */
enum { IDLE_ACTIVE = 0, IDLE_SCREENSAVER = 1, IDLE_BUSY = 3, IDLE_AWAY = 4 };
static int g_awake_held;

static void tick_stay_awake(int want)
{
    if ((!want && !g_awake_held) || !U.become_busy || !U.auto_obj) return;
    void *idle = U.auto_obj(U.idle, U.idle_class);
    if (!idle) return;
    const int st = U.idle_state(idle);
    if (want && (st == IDLE_ACTIVE || st == IDLE_SCREENSAVER || st == IDLE_AWAY)) {
        U.become_busy(idle);
    } else if (!want && g_awake_held && st == IDLE_BUSY && !(U.has_reason(idle) & 0xff)) {
        U.leave_busy(idle);
    }
    g_awake_held = want;
}

static void tick_armed(void *root, int64_t now)
{
    static int64_t grace_until;
    int conn = 0, mot = 0;
    if (U.motors && U.auto_obj && root && child_vmt(root, U.vmt_osd)) {
        void *s = U.auto_obj(U.status, U.status_class);
        if (s) {
            conn = U.connected(s) & 0xff;
            mot  = U.motors(s) & 0xff;
        }
    }
    /* Always step grace_until so a vanished OSD or status object expires cleanly */
    const int armed = qol_armed_step(conn, mot, now, &grace_until);
    __atomic_store_n(&g_armed, armed, __ATOMIC_RELAXED);
}

static void refresh_notifications(void *root)
{
    if (!root || !U.vmt_notes) return;
    void *notes = child_vmt(root, U.vmt_notes);
    if (!notes) return;
    void *c = child_vmt(notes, U.vmt_capsule);
    void *t = child_vmt(notes, U.vmt_toast);
    if (c && U.capsule_event) U.capsule_event(c, c);
    if (t && U.toast_event) U.toast_event(t, t);
}

static void ui_tick(void *root, int force)
{
    static int64_t next_ms;
    if (!root || !U.ready) return;
    const int64_t now = mono_ms();
    if (!force && now < next_ms) return;
    next_ms = now + 250;

    const unsigned cfg = cfg_now();
    tick_armed(root, now);
    tick_stay_awake((cfg & QOL_STAY_AWAKE) != 0u);

    const unsigned osd_mask = QOL_OSD_GOGGLES_BAT | QOL_OSD_SD | QOL_OSD_REC |
                              QOL_OSD_LINK | QOL_OSD_AIRCRAFT | QOL_OSD_GUIDES | QOL_HIDE_DIOPTER;
    if ((cfg & osd_mask) || g_nsupp || (cfg & QOL_LOG_DEBUG)) {
        int seen[SUPP_MAX] = { 0 };
        if (U.vmt_group) {
            walk_osd(root, cfg, seen);
            walk_diopter(root, cfg, seen);
        }
        /* Prune views that the UI has removed so we never touch freed objects */
        for (int i = 0; i < g_nsupp;) {
            if (seen[i]) i++;
            else { g_supp[i] = g_supp[--g_nsupp]; seen[i] = seen[g_nsupp]; }
        }
    }

    if (force) refresh_notifications(root);
}

static void ui_apply_cb(void *arg)
{
    (void)arg;
    void *root = __atomic_load_n(&g_root, __ATOMIC_RELAXED);
    if (root) ui_tick(root, 1);
}

EXPORT int CoreRoot__DoesNeedUpdate(void *root)
{
    REAL(int, "CoreRoot__DoesNeedUpdate", void *);
    if (active()) {
        __atomic_store_n(&g_root, root, __ATOMIC_RELAXED);
        const int force = __atomic_exchange_n(&g_cfg_dirty, 0, __ATOMIC_ACQ_REL);
        ui_tick(root, force);
    }
    return real ? real(root) : 0;
}

/* ---- Double-tap Real View gate while armed (libapp_util.so GOT hook) ------ */

typedef void *(*vst_inst_fn)(void);
typedef int (*vst_state_fn)(void *);
typedef long (*tap_fn)(void *);

static vst_inst_fn g_vst_inst;
static vst_state_fn g_vst_state;
static tap_fn g_real_vst_tap;
static tap_fn g_real_vlv_tap;
static int g_tap_patched;

static int realview_is_open(void)
{
    if (!g_vst_inst || !g_vst_state) return 0;
    void *mgr = g_vst_inst();
    return mgr ? (g_vst_state(mgr) != 0) : 0;
}

static long hook_vst_tap(void *self)
{
    if (active() && !qol_tap_allowed(cfg_now(), __atomic_load_n(&g_armed, __ATOMIC_RELAXED), realview_is_open())) {
        if (H) TG_LOG(H, TG_INFO, "double-tap Real View blocked while armed");
        return 0;
    }
    return g_real_vst_tap ? g_real_vst_tap(self) : 0;
}

static long hook_vlv_tap(void *self)
{
    if (active() && !qol_tap_allowed(cfg_now(), __atomic_load_n(&g_armed, __ATOMIC_RELAXED), realview_is_open())) {
        if (H) TG_LOG(H, TG_INFO, "double-tap virtual Real View blocked while armed");
        return 0;
    }
    return g_real_vlv_tap ? g_real_vlv_tap(self) : 0;
}

static void patch_double_tap(void)
{
    if (g_tap_patched == 2) return;
    if (!g_vst_inst)  g_vst_inst  = (vst_inst_fn)dlsym(RTLD_DEFAULT, DT_SYM_VST_INSTANCE);
    if (!g_vst_state) g_vst_state = (vst_state_fn)dlsym(RTLD_DEFAULT, DT_SYM_VST_STATE);
    if (!g_vst_inst || !g_vst_state) {
        TG_LOG(H, TG_WARN, "VstManager state API not found; block_tap_armed inactive");
        return;
    }
    dt_slot slots[2];
    int n = 0;
    if (!g_real_vst_tap) slots[n++] = (dt_slot){ DT_SYM_VST_TOGGLE, (void *)hook_vst_tap, (void **)&g_real_vst_tap };
    if (!g_real_vlv_tap) slots[n++] = (dt_slot){ DT_SYM_VLV_TOGGLE, (void *)hook_vlv_tap, (void **)&g_real_vlv_tap };
    if (n == 0) { g_tap_patched = 2; return; }
    dt_patch p = { DT_APP_UTIL, slots, n, 0 };
    dl_iterate_phdr(dt_patch_cb, &p);
    g_tap_patched = (g_real_vst_tap != NULL) + (g_real_vlv_tap != NULL);
    TG_LOG(H, TG_INFO, "double-tap armed gate: patched %d/2 slots in %s", g_tap_patched, DT_APP_UTIL);
}

/* ---- Config & Lifecycle --------------------------------------------------- */

/* One config-file revision for all keys; `fallback` is kept if it cannot be read. */
static unsigned read_cfg(unsigned fallback)
{
    const char *keys[QOL_NCFG];
    char vals[QOL_NCFG][16];
    char *out[QOL_NCFG];
    for (int i = 0; i < QOL_NCFG; i++) {
        keys[i] = QOL_CFG_SPECS[i].key;
        out[i] = vals[i];
    }
    if (H->cfg_get_many(NULL, QOL_NCFG, keys, out, sizeof vals[0]) < 0) return fallback;
    unsigned mask = 0u;
    for (int i = 0; i < QOL_NCFG; i++)
        if (vals[i][0] != '0') mask |= QOL_CFG_SPECS[i].bit;
    return mask;
}

static void resolve_ui_symbols(void)
{
    int ok = 1;
#define S(f, n) (ok &= (*(void **)&(f) = dlsym(RTLD_DEFAULT, n)) != NULL)
    S(U.count, "CoreGroup_CountViews");
    S(U.at, "CoreGroup_GetViewAtIndex");
    S(U.get_opacity, "CoreGroup_OnGetOpacity");
    S(U.set_opacity, "CoreGroup__OnSetOpacity");
    S(U.set_visible, "CoreGroup__OnSetVisible");
    S(U.vmt_group, "__vmt_CoreGroup");
    S(U.vmt_osd, "__vmt_DuOSDView");
#undef S
    U.vmt_image      = dlsym(RTLD_DEFAULT, "__vmt_ViewsImage");
    if (U.vmt_image) *(void **)&U.image_opacity = dlsym(RTLD_DEFAULT, "ViewsImage_OnSetOpacity");
    U.vmt_oa         = dlsym(RTLD_DEFAULT, "__vmt_DuOSDOALayer");
    U.vmt_record     = dlsym(RTLD_DEFAULT, "__vmt_DuOSDRecordAndCapture");
    U.vmt_indicators = dlsym(RTLD_DEFAULT, "__vmt_DuOSDRecordIndicators");
    U.vmt_notes      = dlsym(RTLD_DEFAULT, "__vmt_DuNotificationViewView");
    U.vmt_capsule    = dlsym(RTLD_DEFAULT, "__vmt_DuNotificationViewCapsule");
    U.vmt_toast      = dlsym(RTLD_DEFAULT, "__vmt_DuNotificationViewToast");
    U.vmt_dialogs    = dlsym(RTLD_DEFAULT, "__vmt_DuGlobalDialogsGlobalDialogLayer");
    *(void **)&U.capsule_event = dlsym(RTLD_DEFAULT, "DuNotificationViewCapsule_onEvent");
    *(void **)&U.toast_event   = dlsym(RTLD_DEFAULT, "DuNotificationViewToast_onEvent");
    *(void **)&U.auto_obj      = dlsym(RTLD_DEFAULT, "EwGetAutoObject");

    U.status = dlsym(RTLD_DEFAULT, "DuOSDgCommonStatus");
    U.status_class = dlsym(RTLD_DEFAULT, "__vmt_DuOSDCommonStatus");
    *(void **)&U.connected = dlsym(RTLD_DEFAULT, "DuOSDCommonStatus_OnGetIsUavConnectedProp");
    if (U.status && U.status_class && U.connected)
        *(void **)&U.motors = dlsym(RTLD_DEFAULT, "DuOSDCommonStatus_OnGetIsMotorUpProp");

    U.idle = dlsym(RTLD_DEFAULT, "DuPowerManagementgIdleManager");
    U.idle_class = dlsym(RTLD_DEFAULT, "__vmt_DuPowerManagementIdleManager");
    *(void **)&U.idle_state  = dlsym(RTLD_DEFAULT, "MxPowerManagementIdleManager_OnGetState");
    *(void **)&U.has_reason  = dlsym(RTLD_DEFAULT, "MxPowerManagementIdleManager_Busy");
    *(void **)&U.leave_busy  = dlsym(RTLD_DEFAULT, "MxPowerManagementIdleManager_onLeaveBusy");
    if (U.idle && U.idle_class && U.idle_state && U.has_reason && U.leave_busy)
        *(void **)&U.become_busy = dlsym(RTLD_DEFAULT, "MxPowerManagementIdleManager_onBecomeBusy");

    U.ready = ok;
    if (!ok) TG_LOG(H, TG_WARN, "libew_gls UI symbols missing; OSD/notification helpers inactive");
}

/* Wait briefly in a background thread for libew_gls.so & libapp_util.so to finish loading */
static void *late_init(void *arg)
{
    (void)arg;
    for (int i = 0; i < 100; i++) {
        if (dlsym(RTLD_DEFAULT, "CoreGroup_CountViews") && dlsym(RTLD_DEFAULT, DT_SYM_VST_INSTANCE)) break;
        struct timespec ts = { 0, 100000000 }; /* 100 ms */
        nanosleep(&ts, NULL);
    }
    resolve_ui_symbols();
    if (g_tap_patched < 2) patch_double_tap();
    g_display = H->service_get(TG_SERVICE_DISPLAY, 2);
    __atomic_store_n(&g_cfg_dirty, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_active, 1, __ATOMIC_RELEASE);
    TG_LOG(H, TG_INFO, "qol active (cfg=0x%x, ui=%d, tap=%d/2, armed_api=%d, idle_api=%d)",
           cfg_now(), U.ready, g_tap_patched, U.motors != NULL, U.become_busy != NULL);
    if (g_display) g_display->ui_post(ui_apply_cb, NULL);
    return NULL;
}

EXPORT void tg_mod_changed(int what)
{
    if (!(what & TG_CHANGED_CONFIG) || !H) return;
    const unsigned next = read_cfg(cfg_now());
    const unsigned prev = __atomic_exchange_n(&g_cfg, next, __ATOMIC_RELAXED);
    if (next == prev) return;
    TG_LOG(H, TG_INFO, "qol config updated: 0x%x -> 0x%x", prev, next);
    __atomic_store_n(&g_cfg_dirty, 1, __ATOMIC_RELEASE);
    if (active() && g_display) g_display->ui_post(ui_apply_cb, NULL);
}

EXPORT int tg_mod_init(const tg_host *host)
{
    H = host;
    __atomic_store_n(&g_cfg, read_cfg(qol_defaults()), __ATOMIC_RELAXED);
    if (dlsym(RTLD_DEFAULT, DT_SYM_VST_INSTANCE)) patch_double_tap();
    pthread_t th;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &a, late_init, NULL) != 0)
        TG_LOG(H, TG_ERROR, "qol: failed to start init thread");
    pthread_attr_destroy(&a);
    return 0;
}
