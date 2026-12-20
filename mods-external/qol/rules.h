/*
 * rules.h — pure decision logic for the qol mod (host-testable, no DJI/Android deps).
 *
 * Keeps every notification filter, safety allowlist, OSD widget classifier,
 * diopter-popup matcher, and armed double-tap gate in pure C so the host tests
 * verify them directly.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef TG_QOL_RULES_H
#define TG_QOL_RULES_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Config bitmask (matches mod.json keys 1:1) */
enum {
    QOL_HIDE_CAL_ERROR    = 1u << 0,
    QOL_HIDE_GEO_WARNINGS = 1u << 1,
    QOL_HIDE_SD_WARNINGS  = 1u << 2,
    QOL_HIDE_LOW_POWER    = 1u << 3,
    QOL_HIDE_DIOPTER      = 1u << 4,
    QOL_BLOCK_TAP_ARMED   = 1u << 5,
    QOL_STAY_AWAKE        = 1u << 6,
    QOL_OSD_GOGGLES_BAT   = 1u << 7,
    QOL_OSD_SD            = 1u << 8,
    QOL_OSD_REC           = 1u << 9,
    QOL_OSD_LINK          = 1u << 10,
    QOL_OSD_AIRCRAFT      = 1u << 11,
    QOL_OSD_GUIDES        = 1u << 12,
    QOL_LOG_DEBUG         = 1u << 13,
};

/* Stock DJI notification IDs owned by the analog mod (stock_ui.c) — never touch them here */
#define QOL_NOTE_ANALOG_CONNECTING_KIND  6
#define QOL_NOTE_ANALOG_CONNECTING_CODE  16
#define QOL_NOTE_ANALOG_FAILED_KIND      8
#define QOL_NOTE_ANALOG_FAILED_CODE      12

/* High-severity MxNotificationNotification level (+0x78): never suppress critical alerts */
#define QOL_NOTE_LEVEL_CRITICAL 3

/* Post-disarm grace period before re-enabling double-tap Real View */
#define QOL_DISARM_GRACE_MS 5000

/* Config table: key name, bitmask, default value */
typedef struct {
    const char *key;
    unsigned bit;
    int def;
} qol_cfg_spec;

static const qol_cfg_spec QOL_CFG_SPECS[] = {
    { "hide_cal_error",      QOL_HIDE_CAL_ERROR,    0 },
    { "hide_geo_warnings",   QOL_HIDE_GEO_WARNINGS, 0 },
    { "hide_sd_warnings",    QOL_HIDE_SD_WARNINGS,  0 },
    { "hide_low_power",      QOL_HIDE_LOW_POWER,    0 },
    { "hide_diopter_popup",  QOL_HIDE_DIOPTER,      0 },
    { "block_tap_armed",     QOL_BLOCK_TAP_ARMED,   1 },
    { "stay_awake",          QOL_STAY_AWAKE,        0 },
    { "hide_osd_goggles_bat",QOL_OSD_GOGGLES_BAT,   0 },
    { "hide_osd_sd",         QOL_OSD_SD,            0 },
    { "hide_osd_rec",        QOL_OSD_REC,           0 },
    { "hide_osd_link",       QOL_OSD_LINK,          0 },
    { "hide_osd_aircraft",   QOL_OSD_AIRCRAFT,      0 },
    { "hide_osd_guides",     QOL_OSD_GUIDES,        0 },
    { "log_debug",           QOL_LOG_DEBUG,         0 },
};
#define QOL_NCFG ((int)(sizeof QOL_CFG_SPECS / sizeof QOL_CFG_SPECS[0]))

static inline unsigned qol_defaults(void)
{
    unsigned mask = 0u;
    for (int i = 0; i < QOL_NCFG; i++)
        if (QOL_CFG_SPECS[i].def) mask |= QOL_CFG_SPECS[i].bit;
    return mask;
}

/* Optional language-independent exact (source, kind, code) match table.
 * Populated as verified firmware 01.00.1600 IDs are collected via log_debug=1. */
typedef struct {
    int source;
    int kind;
    int code;
    unsigned flag;
} qol_note_id;

static inline char qol_tolower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

/* Case-insensitive substring search on NUL-terminated ASCII strings */
static inline int qol_contains_ci(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return 0;
    const size_t nlen = strlen(needle);
    for (size_t i = 0; hay[i]; i++) {
        size_t j = 0;
        while (j < nlen && hay[i + j] && qol_tolower(hay[i + j]) == qol_tolower(needle[j])) j++;
        if (j == nlen) return 1;
    }
    return 0;
}

/* Safely decode an Embedded Wizard UTF-16LE XString into lowercase printable ASCII.
 * Returns number of characters written (excluding NUL). Non-ASCII code points become '?'. */
static inline size_t qol_utf16_ascii_lower(const uint16_t *src, char *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0) return 0;
    dst[0] = '\0';
    if (!src || (uintptr_t)src < 0x10000u || ((uintptr_t)src & 1u) != 0u) return 0;
    size_t n = 0;
    for (; n + 1 < dst_cap; n++) {
        const uint16_t ch = src[n];
        if (ch == 0u) break;
        if (ch >= 0x20u && ch <= 0x7eu) dst[n] = qol_tolower((char)ch);
        else if (ch == '\n' || ch == '\r' || ch == '\t') dst[n] = ' ';
        else dst[n] = '?';
    }
    dst[n] = '\0';
    return n;
}

static inline int qol_any_ci(const char *s, const char *const *pats, int npats)
{
    if (!s || !s[0]) return 0;
    for (int i = 0; i < npats; i++)
        if (qol_contains_ci(s, pats[i])) return 1;
    return 0;
}

/* Safety allowlist: critical hardware, flight, airspace-enforcement, and user-initiated
 * calibration-progress notifications must NEVER be suppressed. */
static inline int qol_is_critical_safety(const char *line, const char *toast)
{
    static const char *const CRIT[] = {
        /* Thermal & power */
        "overheat", "high temp", "temperature", "too hot",
        "battery low", "low battery", "critically low", "goggles battery",
        "battery critically", "battery level low", "battery power low",
        /* Flight control & propulsion */
        "failsafe", "returning home", "return to home", "rth",
        "motor", "propeller", "esc error",
        /* Flight-critical sensors & user-started calibration feedback */
        "compass", "imu", "rc calibration", "calibrating",
        "calibration successful", "calibration complete", "calibration failed",
        /* Mandatory airspace actions / hard restrictions */
        "restricted zone", "altitude zone", "landing", "unable to take off",
        "cannot take off", "move away", "land promptly", "no-fly",
        /* German equivalents */
        "temperatur", "akku schwach", "akkustand", "kompass",
        "sperrzone", "landung", "start nicht",
    };
    const int n = (int)(sizeof CRIT / sizeof CRIT[0]);
    return qol_any_ci(line, CRIT, n) || qol_any_ci(toast, CRIT, n);
}

/* Exact (source, kind, code) matcher for language-independent filtering */
static inline int qol_note_id_match(const qol_note_id *tbl, int ntbl, unsigned cfg, int source, int kind, int code)
{
    for (int i = 0; i < ntbl; i++) {
        if (tbl[i].source == source && tbl[i].kind == kind && tbl[i].code == code)
            return (cfg & tbl[i].flag) != 0u;
    }
    return 0;
}

/* Returns non-zero if a DJI notification should be hidden under `cfg`.
 * `source` (+0x7c), `kind` (+0x80), `code` (+0x84), `level` (+0x78); `line` and `toast` are
 * decoded ASCII captions (either may be NULL/empty). */
static inline int qol_note_hidden_ex(unsigned cfg, int source, int kind, int code, int level,
                                     const char *line, const char *toast,
                                     const qol_note_id *id_tbl, int id_ntbl)
{
    /* Never interfere with the analog mod's own connection/no-signal hooks */
    if ((kind == QOL_NOTE_ANALOG_CONNECTING_KIND && code == QOL_NOTE_ANALOG_CONNECTING_CODE) ||
        (kind == QOL_NOTE_ANALOG_FAILED_KIND && code == QOL_NOTE_ANALOG_FAILED_CODE))
        return 0;

    /* Never hide highest-severity notifications regardless of language or text */
    if (level >= QOL_NOTE_LEVEL_CRITICAL) return 0;

    if (qol_is_critical_safety(line, toast)) return 0;

    if (id_tbl && id_ntbl > 0 && qol_note_id_match(id_tbl, id_ntbl, cfg, source, kind, code))
        return 1;

    if (cfg & QOL_HIDE_CAL_ERROR) {
        /* Narrowed strictly to camera/vision/gimbal calibration notices (never compass/IMU/RC) */
        static const char *const CAL[] = {
            "camera calibration", "calibrate camera",
            "vision sensor calibration", "vision calibration",
            "gimbal calibration", "kamera-kalibrier", "kamerakalibrier",
        };
        const int n = (int)(sizeof CAL / sizeof CAL[0]);
        if (qol_any_ci(line, CAL, n) || qol_any_ci(toast, CAL, n)) return 1;
    }

    if (cfg & QOL_HIDE_GEO_WARNINGS) {
        /* Advisory warning/authorization banners only; restricted/altitude/landing are allowlisted above */
        static const char *const GEO[] = {
            "warning zone", "enhanced warning", "authorization zone",
            "flysafe", "warnzone", "genehmigungszone",
        };
        const int n = (int)(sizeof GEO / sizeof GEO[0]);
        if (qol_any_ci(line, GEO, n) || qol_any_ci(toast, GEO, n)) return 1;
    }

    if (cfg & QOL_HIDE_SD_WARNINGS) {
        static const char *const SD[] = {
            "no sd card", "sd card", "microsd", "insert sd",
            "card slow", "storage full", "sd storage", "card full",
            "format sd", "keine sd", "sd-karte", "speicherkarte",
        };
        const int n = (int)(sizeof SD / sizeof SD[0]);
        if (qol_any_ci(line, SD, n) || qol_any_ci(toast, SD, n)) return 1;
    }

    if (cfg & QOL_HIDE_LOW_POWER) {
        static const char *const LP[] = {
            "low-power", "low power mode", "low power state",
            "energiesparmodus", "stromsparmodus",
        };
        const int n = (int)(sizeof LP / sizeof LP[0]);
        if (qol_any_ci(line, LP, n) || qol_any_ci(toast, LP, n)) return 1;
    }

    return 0;
}

static inline int qol_note_hidden(unsigned cfg, int source, int kind, int code, int level,
                                  const char *line, const char *toast)
{
    return qol_note_hidden_ex(cfg, source, kind, code, level, line, toast, NULL, 0);
}

/* Classify a stock DJI OSD view by its exported __vmt_* symbol name on fw 01.00.1600.
 * Returns one of QOL_OSD_* bits (0 if the view is a container, warning, or unknown). */
static inline unsigned qol_osd_class_bit(const char *sym, int in_oa_layer)
{
    if (!sym || !sym[0]) return 0u;

    /* Never hide low-signal warning borders or containers that hold independent groups */
    if (strcmp(sym, "__vmt_DuOSDLowSignalBottomBorder") == 0 ||
        strncmp(sym, "__vmt_DuOSDLowSignal", 20) == 0 ||
        strcmp(sym, "__vmt_DuOSDRecordAndCapture") == 0 ||
        strcmp(sym, "__vmt_DuOSDRecordIndicators") == 0)
        return 0u;

    /* Plain ViewsImage in DuOSDView includes the red/orange low-signal arrows as well as the
     * centre crosshair, so leave it untouched until the crosshair bitmap symbol is matched. */
    if (strcmp(sym, "__vmt_ViewsImage") == 0) return 0u;

    if (strcmp(sym, "__vmt_DuOSDGlassBatteryIndicator") == 0) return QOL_OSD_GOGGLES_BAT;
    if (strcmp(sym, "__vmt_DuOSDSDStateGroup") == 0) return QOL_OSD_SD;
    if (strcmp(sym, "__vmt_DuOSDRecStateGroupWithTime") == 0 ||
        strcmp(sym, "__vmt_DuOSDCaptureIndicator") == 0 ||
        strcmp(sym, "__vmt_DuOSDPanoIndicator") == 0 ||
        strcmp(sym, "__vmt_DuOSDScreenRecordIcon") == 0)
        return QOL_OSD_REC;
    if (strcmp(sym, "__vmt_DuSafetyFrameSafetyFrameView") == 0 ||
        strcmp(sym, "__vmt_DuOSDAuxiliaryLineView") == 0)
        return QOL_OSD_GUIDES;

    /* Flight mode icon & HSI indicator on fw 01.00.1600 */
    if (strcmp(sym, "__vmt_MxBindableIndexedImage") == 0 ||
        strcmp(sym, "__vmt_DuHSIIndicatorView") == 0)
        return QOL_OSD_AIRCRAFT;

    if (in_oa_layer) return QOL_OSD_AIRCRAFT;

    /* Only classify DJI's own OSD classes (__vmt_DuOSD*); leave gestures/containers/other mods untouched */
    if (strncmp(sym, "__vmt_DuOSD", 11) != 0) return 0u;

    /* Link / video bitrate / signal indicators */
    static const char *const LINK[] = {
        "Signal", "Link", "Bitrate", "Transmission", "Video", "Sdr", "Ant", "Rc", "Channel",
    };
    for (int i = 0; i < (int)(sizeof LINK / sizeof LINK[0]); i++)
        if (qol_contains_ci(sym + 11, LINK[i])) return QOL_OSD_LINK;

    /* Remaining DuOSD* children: aircraft battery, height, distance, speeds, etc. */
    return QOL_OSD_AIRCRAFT;
}

/* Matches phantom diopter / IPD adjustment overlays under root or GlobalDialogLayer */
static inline int qol_is_diopter_vmt(const char *sym)
{
    if (!sym || strncmp(sym, "__vmt_Du", 8) != 0) return 0;
    return qol_contains_ci(sym, "diopter") || qol_contains_ci(sym, "interpupillary") || qol_contains_ci(sym, "ipd");
}

/* Track armed state with a post-disarm grace period (mirrors stock_ui_is_flying) */
static inline int qol_armed_step(int connected, int motors_up, int64_t now_ms, int64_t *grace_until)
{
    if (connected && motors_up) {
        *grace_until = now_ms + QOL_DISARM_GRACE_MS;
        return 1;
    }
    return *grace_until > 0 && now_ms < *grace_until;
}

/* Double-tap Real View gate: always allow closing Real View so nobody gets stuck */
static inline int qol_tap_allowed(unsigned cfg, int armed, int realview_open)
{
    if (realview_open) return 1;
    return !((cfg & QOL_BLOCK_TAP_ARMED) && armed);
}

#endif /* TG_QOL_RULES_H */
