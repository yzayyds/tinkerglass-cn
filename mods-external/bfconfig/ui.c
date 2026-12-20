/*
 * ui.c — Native tg_ui Betaflight Configurator renderer and 5-way joystick controller.
 *
 * Draws strictly inside the centered 1240x940 popup card (340, 70, 1240, 940) so the UI
 * looks identical in core.display popup mode and full-screen fallback, with exact font-metric
 * placement and optional bounding-box auditing for zero-overlap host tests.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef TG_I18N_ZH
#define TG_TR_FMT(en, zh) zh
#else
#define TG_TR_FMT(en, zh) en
#endif

/* ---- Palette (aligned with tinkerglass dark teal/cyan visual language) --- */

#define C_CARD        0xff0b1315u
#define C_CARD_EDGE   0xff1e3f3du
#define C_SURFACE     0xff0f1a1du
#define C_TILE        0xff122226u
#define C_TILE_SEL    0xff193338u
#define C_TILE_EDIT   0xff123a35u
#define C_CHIP        0xff1c2d30u
#define C_LINE        0x30ffffffu
#define C_TEXT        0xffe8f1f1u
#define C_MUTED       0xff9db0b2u
#define C_ACCENT      0xff5fd4c4u
#define C_ACCENT_DEEP 0xff123a35u
#define C_ACCENT_INK  0xff062320u
#define C_OK_GREEN    0xff3ec46du
#define C_AMBER       0xffffb020u
#define C_AMBER_BG    0xff2a2210u
#define C_DANGER      0xffff6b6bu
#define C_DANGER_BG   0xff311417u
#define C_BLUE        0xff5ab4f0u
#define C_BAR_TRACK   0xff253538u
#define C_SCRIM       0xc8000000u

#define PAD_X 32
#define IX    (BF_CARD_X + PAD_X)
#define IW    (BF_CARD_W - 2 * PAD_X) /* 1176 px */

typedef struct {
    int x, y, w, h;
} rect_t;

static const char *const TAB_LABELS[BF_TAB_COUNT] = {
    "Status", "VTX", "Rates", "PID", "Battery", "Actions",
};

static const char *const AXIS_SHORT[MSP_AXIS_COUNT] = { "ROLL", "PITCH", "YAW" };
static const uint32_t AXIS_COLOR[MSP_AXIS_COUNT] = { C_ACCENT, C_BLUE, C_AMBER };

static const char *const RATE_PARAM_NAMES[3] = { "RC Rate", "Super Rate", "Expo" };
static const char *const PID_PARAM_NAMES[3]  = { "P (Proportional)", "I (Integral)", "D (Derivative)" };

static int tab_row_count(int tab) {
    switch (tab) {
    case BF_TAB_STATUS:  return BF_STATUS_ROWS;
    case BF_TAB_VTX:     return BF_VTX_ROWS;
    case BF_TAB_RATES:   return BF_RATES_ROWS;
    case BF_TAB_PID:     return BF_PID_ROWS;
    case BF_TAB_BATTERY: return BF_BATTERY_ROWS;
    case BF_TAB_ACTIONS: return BF_ACTIONS_ROWS;
    default:             return 1;
    }
}

/* ---- State lifecycle & MSP orchestration --------------------------------- */

void bf_app_init(bf_app *app) {
    if (!app) return;
    memset(app, 0, sizeof *app);
    msp_conn_init(&app->msp);
    app->tab = BF_TAB_STATUS;
    app->auto_refresh = 1; /* On by default; persists for the session */
}

void bf_app_shutdown(bf_app *app) {
    if (!app) return;
    msp_conn_close(&app->msp);
    app->connected = 0;
    app->msp_write_busy = 0;
}

int bf_app_auto_refresh_active(const bf_app *app) {
    if (!app || !app->connected || !msp_conn_is_open(&app->msp)) return 0;
    if (!app->auto_refresh) return 0;
    if (app->tab != BF_TAB_STATUS) return 0;
    if (app->popup_hidden) return 0;
    if (app->msp_write_busy || app->acc_calib_pending) return 0;
    if (app->name_editing || app->editing || app->confirm_kind != BF_CONFIRM_NONE) return 0;
    return 1;
}

void bf_app_set_notice(bf_app *app, const char *msg, int failed, int64_t now_ms) {
    if (!app) return;
    snprintf(app->notice, sizeof app->notice, "%s", msg ? msg : "");
    app->notice_failed = failed ? 1 : 0;
    app->notice_session = app->session_id;
    app->notice_until_ms = now_ms > 0 ? now_ms + BF_NOTICE_TTL_MS : 0;
}

void bf_app_mark_disconnected(bf_app *app, const char *reason, int64_t now_ms) {
    if (!app) return;
    msp_conn_close(&app->msp);
    app->connected = 0;
    app->editing = 0;
    app->name_editing = 0;
    app->name_cursor = 0;
    app->name_valid = 0;
    app->name_dirty = 0;
    app->name_live[0] = 0;
    app->name_edit[0] = 0;
    app->name_buf[0] = 0;
    app->confirm_kind = BF_CONFIRM_NONE;
    app->acc_calib_pending = 0;
    app->msp_write_busy = 0;
    app->profile_edit_idx = 0;
    app->fc.valid = 0;
    app->status.valid = 0;
    app->analog.valid = 0;
    app->vtx_live.valid = 0;
    app->vtx_edit.valid = 0;
    app->vtx_dirty = 0;
    app->rc_live.valid = 0;
    app->rc_edit.valid = 0;
    app->rc_dirty = 0;
    app->pid_live.valid = 0;
    app->pid_edit.valid = 0;
    app->pid_dirty = 0;
    app->bat_live.valid = 0;
    app->bat_edit.valid = 0;
    app->bat_dirty = 0;
    if (reason && *reason) {
        app->session_id = 0;
        bf_app_set_notice(app, reason, 1, now_ms);
    }
}

static int handle_msp_error(bf_app *app, int rc, int64_t now_ms) {
    if (rc == MSP_ERR_DISCONNECTED || !msp_conn_is_open(&app->msp) ||
        app->msp.consec_timeouts >= BF_MAX_CONSEC_TIMEOUTS) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }
    bf_app_set_notice(app, msp_err_str(rc), 1, now_ms);
    return 1;
}

int bf_app_sync_all(bf_app *app, int64_t now_ms) {
    if (!app || !msp_conn_is_open(&app->msp)) return 0;

    msp_fc_info fc;
    int rc = msp_get_fc_info(&app->msp, &fc);
    if (rc != MSP_OK) {
        handle_msp_error(app, rc, now_ms);
        return 1;
    }
    msp_status_info st;
    rc = msp_get_status(&app->msp, &st);
    if (rc != MSP_OK) {
        handle_msp_error(app, rc, now_ms);
        return 1;
    }

    app->fc = fc;
    app->status = st;

    msp_analog_info analog;
    if (msp_get_analog(&app->msp, &analog) == MSP_OK) app->analog = analog;

    char fc_name[MSP_NAME_MAX_LEN + 1];
    if (msp_get_name(&app->msp, fc_name, sizeof fc_name) == MSP_OK) {
        snprintf(app->name_live, sizeof app->name_live, "%s", fc_name);
        snprintf(app->name_edit, sizeof app->name_edit, "%s", fc_name);
        app->name_valid = 1;
        app->name_dirty = 0;
    } else if (!msp_conn_is_open(&app->msp)) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }

    msp_vtx_config vtx;
    if (msp_get_vtx_config(&app->msp, &vtx) == MSP_OK) {
        uint8_t max_p = msp_vtx_max_power(&vtx);
        if (vtx.band < 1 || vtx.band > MSP_VTX_BAND_COUNT) vtx.band = 5;
        if (vtx.channel < 1 || vtx.channel > MSP_VTX_CHAN_COUNT) vtx.channel = 1;
        if (vtx.power < 1) vtx.power = 1;
        if (vtx.power > max_p) vtx.power = max_p;
        app->vtx_live = vtx;
        app->vtx_edit = vtx;
        app->vtx_dirty = 0;
    } else if (!msp_conn_is_open(&app->msp)) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }

    msp_rc_tuning rct;
    if (msp_get_rc_tuning(&app->msp, &rct) == MSP_OK) {
        app->rc_live = rct;
        app->rc_edit = rct;
        app->rc_dirty = 0;
    } else if (!msp_conn_is_open(&app->msp)) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }

    msp_pid_config pid;
    if (msp_get_pid(&app->msp, &pid) == MSP_OK) {
        app->pid_live = pid;
        app->pid_edit = pid;
        app->pid_dirty = 0;
    } else if (!msp_conn_is_open(&app->msp)) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }

    msp_battery_config bat;
    if (msp_get_battery_config(&app->msp, &bat) == MSP_OK) {
        app->bat_live = bat;
        app->bat_edit = bat;
        app->bat_dirty = 0;
    } else if (!msp_conn_is_open(&app->msp)) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }

    app->connected = 1;
    app->session_id = app->msp.session_id;
    app->last_poll_ms = now_ms;
    /* Clear stale disconnect or prior-session notices on fresh connect. */
    if (app->notice_session != app->session_id) {
        app->notice[0] = 0;
        app->notice_failed = 0;
    }
    return 1;
}

int bf_app_try_connect(bf_app *app, int64_t now_ms) {
    if (!app || app->connected) return 0;
    app->last_reconnect_ms = now_ms;
    char saved_notice[sizeof app->notice];
    int saved_failed = app->notice_failed;
    uint32_t saved_session = app->notice_session;
    int64_t saved_until = app->notice_until_ms;
    memcpy(saved_notice, app->notice, sizeof saved_notice);

    for (size_t i = 0; ; i++) {
        const char *port = msp_port_candidate(i);
        if (!port) break;
        if (msp_conn_open(&app->msp, port) != MSP_OK) continue;
        if (bf_app_sync_all(app, now_ms) && app->connected) {
            bf_app_set_notice(app, "Connected to Betaflight FC", 0, now_ms);
            return 1;
        }
        /* Port opened but did not answer MSP handshake; restore prior notice and try next port. */
        msp_conn_close(&app->msp);
        memcpy(app->notice, saved_notice, sizeof app->notice);
        app->notice_failed = saved_failed;
        app->notice_session = saved_session;
        app->notice_until_ms = saved_until;
    }
    return 0;
}

int bf_app_run_pending(bf_app *app, int64_t now_ms) {
    if (!app || !app->acc_calib_pending) return 0;
    app->acc_calib_pending = 0;
    if (!app->connected) {
        bf_app_set_notice(app, "No USB FC connected", 1, now_ms);
        return 1;
    }
    app->msp_write_busy = 1;
    int rc = msp_acc_calibration(&app->msp);
    if (rc != MSP_OK) {
        app->msp_write_busy = 0;
        return handle_msp_error(app, rc, now_ms);
    }

    msp_status_info st;
    if (msp_get_status(&app->msp, &st) == MSP_OK) {
        app->status = st;
    } else if (!msp_conn_is_open(&app->msp)) {
        app->msp_write_busy = 0;
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }
    app->msp_write_busy = 0;
    bf_app_set_notice(app, "Accelerometer calibration: Done", 0, now_ms);
    return 1;
}

int bf_app_poll(bf_app *app, int64_t now_ms) {
    if (!app) return 0;
    int changed = 0;

    if (app->acc_calib_pending) {
        if (bf_app_run_pending(app, now_ms)) changed = 1;
    }

    if (app->notice[0] && app->notice_until_ms > 0 && now_ms >= app->notice_until_ms) {
        app->notice[0] = 0;
        app->notice_failed = 0;
        app->notice_until_ms = 0;
        changed = 1;
    }

    if (!app->connected) {
        if (!app->popup_hidden &&
            (app->last_reconnect_ms == 0 || now_ms - app->last_reconnect_ms >= BF_RECONNECT_MS)) {
            if (bf_app_try_connect(app, now_ms)) changed = 1;
        }
        return changed;
    }

    /* Zero-traffic disconnect check works on every tab even when auto-refresh is paused. */
    if (!app->msp_write_busy && !msp_conn_check_alive(&app->msp)) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }

    /* Live telemetry auto-refresh runs only on Status tab when enabled, visible, and idle. */
    if (!bf_app_auto_refresh_active(app)) return changed;
    if (app->last_poll_ms != 0 && now_ms - app->last_poll_ms < BF_POLL_INTERVAL_MS) return changed;
    app->last_poll_ms = now_ms;

    int saved_tmo = app->msp.timeout_ms;
    app->msp.timeout_ms = BF_TELEM_TIMEOUT_MS;

    msp_status_info st;
    int rc = msp_get_status(&app->msp, &st);
    if (rc != MSP_OK) {
        app->msp.timeout_ms = saved_tmo;
        if (rc == MSP_ERR_DISCONNECTED || !msp_conn_is_open(&app->msp) ||
            app->msp.consec_timeouts >= BF_MAX_CONSEC_TIMEOUTS) {
            bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
            return 1;
        }
        return changed;
    }
    if (memcmp(&st, &app->status, sizeof st) != 0) {
        app->status = st;
        changed = 1;
    }

    msp_analog_info an;
    rc = msp_get_analog(&app->msp, &an);
    app->msp.timeout_ms = saved_tmo;
    if (rc == MSP_OK) {
        if (memcmp(&an, &app->analog, sizeof an) != 0) {
            app->analog = an;
            changed = 1;
        }
    } else if (rc == MSP_ERR_DISCONNECTED || !msp_conn_is_open(&app->msp) ||
               app->msp.consec_timeouts >= BF_MAX_CONSEC_TIMEOUTS) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }
    return changed;
}

/* ---- Value editors & actions --------------------------------------------- */

static int clamp_int(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static void recompute_vtx_dirty(bf_app *app) {
    app->vtx_dirty = app->vtx_live.valid && app->vtx_edit.valid && (
        app->vtx_edit.band != app->vtx_live.band ||
        app->vtx_edit.channel != app->vtx_live.channel ||
        app->vtx_edit.power != app->vtx_live.power ||
        app->vtx_edit.pit_mode != app->vtx_live.pit_mode);
}

static void recompute_rc_dirty(bf_app *app) {
    int dirty = 0;
    if (app->rc_live.valid && app->rc_edit.valid) {
        for (int a = 0; a < MSP_AXIS_COUNT; a++) {
            if (app->rc_edit.rc_rate[a] != app->rc_live.rc_rate[a] ||
                app->rc_edit.super_rate[a] != app->rc_live.super_rate[a] ||
                app->rc_edit.expo[a] != app->rc_live.expo[a])
                dirty = 1;
        }
        if (app->rc_live.has_throttle_limit && app->rc_edit.has_throttle_limit) {
            if (app->rc_edit.throttle_limit_type != app->rc_live.throttle_limit_type ||
                app->rc_edit.throttle_limit_percent != app->rc_live.throttle_limit_percent)
                dirty = 1;
        }
    }
    app->rc_dirty = dirty;
}

static void recompute_pid_dirty(bf_app *app) {
    int dirty = 0;
    if (app->pid_live.valid && app->pid_edit.valid) {
        for (int a = 0; a < MSP_AXIS_COUNT; a++) {
            if (app->pid_edit.p[a] != app->pid_live.p[a] ||
                app->pid_edit.i[a] != app->pid_live.i[a] ||
                app->pid_edit.d[a] != app->pid_live.d[a])
                dirty = 1;
        }
    }
    app->pid_dirty = dirty;
}

static void recompute_bat_dirty(bf_app *app) {
    app->bat_dirty = app->bat_live.valid && app->bat_edit.valid && (
        app->bat_edit.vbat_min_cell_cv != app->bat_live.vbat_min_cell_cv ||
        app->bat_edit.vbat_warn_cell_cv != app->bat_live.vbat_warn_cell_cv ||
        app->bat_edit.vbat_max_cell_cv != app->bat_live.vbat_max_cell_cv ||
        app->bat_edit.capacity_mah != app->bat_live.capacity_mah);
}

static uint8_t *rate_field_ptr(msp_rc_tuning *rc, int row, int *lo, int *hi) {
    int axis = row / 3;
    int col = row % 3;
    if (axis < 0 || axis >= MSP_AXIS_COUNT) return NULL;
    if (col == 0) { *lo = 1; *hi = 255; return &rc->rc_rate[axis]; }
    if (col == 1) { *lo = 0; *hi = 100; return &rc->super_rate[axis]; }
    *lo = 0; *hi = 100; return &rc->expo[axis];
}

static uint8_t *pid_field_ptr(msp_pid_config *pid, int row, int *lo, int *hi) {
    int axis = row / 3;
    int col = row % 3;
    if (axis < 0 || axis >= MSP_AXIS_COUNT) return NULL;
    *lo = 0; *hi = 250;
    if (col == 0) return &pid->p[axis];
    if (col == 1) return &pid->i[axis];
    return &pid->d[axis];
}

static int apply_name_impl(bf_app *app, int save_eeprom, int64_t now_ms) {
    if (!app->connected) { bf_app_set_notice(app, "No USB FC connected", 1, now_ms); return 1; }
    if (!app->name_valid) { bf_app_set_notice(app, "Pilot name not available on FC", 1, now_ms); return 1; }
    if (!save_eeprom || app->name_dirty) {
        int rc = msp_set_name(&app->msp, app->name_edit);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        char fresh[MSP_NAME_MAX_LEN + 1];
        if (msp_get_name(&app->msp, fresh, sizeof fresh) == MSP_OK) {
            snprintf(app->name_live, sizeof app->name_live, "%s", fresh);
            snprintf(app->name_edit, sizeof app->name_edit, "%s", fresh);
        } else {
            snprintf(app->name_live, sizeof app->name_live, "%s", app->name_edit);
        }
        app->name_dirty = 0;
    }
    if (save_eeprom) {
        int rc = msp_eeprom_write(&app->msp);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        bf_app_set_notice(app, "Pilot name saved to EEPROM", 0, now_ms);
    } else {
        bf_app_set_notice(app, "Pilot name applied (RAM) — Save for EEPROM", 0, now_ms);
    }
    return 1;
}

static int apply_name(bf_app *app, int save_eeprom, int64_t now_ms) {
    app->msp_write_busy = 1;
    int r = apply_name_impl(app, save_eeprom, now_ms);
    app->msp_write_busy = 0;
    return r;
}

static void name_editor_open(bf_app *app) {
    memset(app->name_buf, ' ', MSP_NAME_MAX_LEN);
    app->name_buf[MSP_NAME_MAX_LEN] = 0;
    size_t len = strlen(app->name_edit);
    if (len > MSP_NAME_MAX_LEN) len = MSP_NAME_MAX_LEN;
    memcpy(app->name_buf, app->name_edit, len);
    app->name_cursor = 0;
    app->name_editing = 1;
}

static void name_editor_trimmed(const char buf[MSP_NAME_MAX_LEN + 1], char out[MSP_NAME_MAX_LEN + 1]) {
    memcpy(out, buf, MSP_NAME_MAX_LEN);
    out[MSP_NAME_MAX_LEN] = 0;
    size_t end = MSP_NAME_MAX_LEN;
    while (end > 0 && out[end - 1] == ' ') out[--end] = 0;
}

static int apply_vtx_impl(bf_app *app, int save_eeprom, int64_t now_ms) {
    if (!app->connected) { bf_app_set_notice(app, "No USB FC connected", 1, now_ms); return 1; }
    if (!app->vtx_edit.valid) { bf_app_set_notice(app, "VTX not available on FC", 1, now_ms); return 1; }
    if (!save_eeprom || app->vtx_dirty) {
        int rc = msp_set_vtx_config(&app->msp, &app->vtx_edit);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        msp_vtx_config fresh;
        if (msp_get_vtx_config(&app->msp, &fresh) == MSP_OK) {
            app->vtx_live = fresh;
            app->vtx_edit = fresh;
        } else {
            app->vtx_live = app->vtx_edit;
        }
        app->vtx_dirty = 0;
    }
    if (save_eeprom) {
        int rc = msp_eeprom_write(&app->msp);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        bf_app_set_notice(app, "VTX saved to EEPROM", 0, now_ms);
    } else {
        bf_app_set_notice(app, "VTX applied (RAM) — Save for EEPROM", 0, now_ms);
    }
    return 1;
}

static int apply_vtx(bf_app *app, int save_eeprom, int64_t now_ms) {
    app->msp_write_busy = 1;
    int r = apply_vtx_impl(app, save_eeprom, now_ms);
    app->msp_write_busy = 0;
    return r;
}

static int apply_rates_impl(bf_app *app, int save_eeprom, int64_t now_ms) {
    if (!app->connected) { bf_app_set_notice(app, "No USB FC connected", 1, now_ms); return 1; }
    if (!app->rc_edit.valid) { bf_app_set_notice(app, "Rates not loaded", 1, now_ms); return 1; }
    if (!save_eeprom || app->rc_dirty) {
        int rc = msp_set_rc_tuning(&app->msp, &app->rc_edit);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        msp_rc_tuning fresh;
        if (msp_get_rc_tuning(&app->msp, &fresh) == MSP_OK) {
            app->rc_live = fresh;
            app->rc_edit = fresh;
        } else {
            app->rc_live = app->rc_edit;
        }
        app->rc_dirty = 0;
    }
    if (save_eeprom) {
        int rc = msp_eeprom_write(&app->msp);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        bf_app_set_notice(app, "Rates saved to EEPROM", 0, now_ms);
    } else {
        bf_app_set_notice(app, "Rates applied (RAM) — Save for EEPROM", 0, now_ms);
    }
    return 1;
}

static int apply_rates(bf_app *app, int save_eeprom, int64_t now_ms) {
    app->msp_write_busy = 1;
    int r = apply_rates_impl(app, save_eeprom, now_ms);
    app->msp_write_busy = 0;
    return r;
}

static int apply_pid_impl(bf_app *app, int save_eeprom, int64_t now_ms) {
    if (!app->connected) { bf_app_set_notice(app, "No USB FC connected", 1, now_ms); return 1; }
    if (!app->pid_edit.valid) { bf_app_set_notice(app, "PID not loaded", 1, now_ms); return 1; }
    if (!save_eeprom || app->pid_dirty) {
        int rc = msp_set_pid(&app->msp, &app->pid_edit);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        msp_pid_config fresh;
        if (msp_get_pid(&app->msp, &fresh) == MSP_OK) {
            app->pid_live = fresh;
            app->pid_edit = fresh;
        } else {
            app->pid_live = app->pid_edit;
        }
        app->pid_dirty = 0;
    }
    if (save_eeprom) {
        int rc = msp_eeprom_write(&app->msp);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        bf_app_set_notice(app, "PID saved to EEPROM", 0, now_ms);
    } else {
        bf_app_set_notice(app, "PID applied (RAM) — Save for EEPROM", 0, now_ms);
    }
    return 1;
}

static int apply_pid(bf_app *app, int save_eeprom, int64_t now_ms) {
    app->msp_write_busy = 1;
    int r = apply_pid_impl(app, save_eeprom, now_ms);
    app->msp_write_busy = 0;
    return r;
}

static int apply_battery_impl(bf_app *app, int save_eeprom, int64_t now_ms) {
    if (!app->connected) { bf_app_set_notice(app, "No USB FC connected", 1, now_ms); return 1; }
    if (!app->bat_edit.valid) { bf_app_set_notice(app, "Battery config not loaded", 1, now_ms); return 1; }
    if (!save_eeprom || app->bat_dirty) {
        int rc = msp_set_battery_config(&app->msp, &app->bat_edit);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        msp_battery_config fresh;
        if (msp_get_battery_config(&app->msp, &fresh) == MSP_OK) {
            app->bat_live = fresh;
            app->bat_edit = fresh;
        } else if (!msp_conn_is_open(&app->msp)) {
            bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
            return 1;
        } else {
            app->bat_live = app->bat_edit;
        }
        app->bat_dirty = 0;
    }
    if (save_eeprom) {
        int rc = msp_eeprom_write(&app->msp);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        bf_app_set_notice(app, "Battery config saved to EEPROM", 0, now_ms);
    } else {
        bf_app_set_notice(app, "Battery applied (RAM) — Save for EEPROM", 0, now_ms);
    }
    return 1;
}

static int apply_battery(bf_app *app, int save_eeprom, int64_t now_ms) {
    app->msp_write_busy = 1;
    int r = apply_battery_impl(app, save_eeprom, now_ms);
    app->msp_write_busy = 0;
    return r;
}

static int switch_profile_impl(bf_app *app, int is_rate, uint8_t target_idx, int64_t now_ms) {
    if (!app->connected) { bf_app_set_notice(app, "No USB FC connected", 1, now_ms); return 1; }
    int rc = is_rate ? msp_select_rate_profile(&app->msp, target_idx)
                     : msp_select_pid_profile(&app->msp, target_idx);
    if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);

    msp_status_info st;
    rc = msp_get_status(&app->msp, &st);
    if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
    app->status = st;

    msp_pid_config pid;
    if (msp_get_pid(&app->msp, &pid) == MSP_OK) {
        if (!is_rate || !app->pid_dirty) {
            app->pid_live = pid;
            app->pid_edit = pid;
            app->pid_dirty = 0;
        }
    } else if (!msp_conn_is_open(&app->msp)) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }

    msp_rc_tuning rct;
    if (msp_get_rc_tuning(&app->msp, &rct) == MSP_OK) {
        if (is_rate || !app->rc_dirty) {
            app->rc_live = rct;
            app->rc_edit = rct;
            app->rc_dirty = 0;
        }
    } else if (!msp_conn_is_open(&app->msp)) {
        bf_app_mark_disconnected(app, "USB FC disconnected", now_ms);
        return 1;
    }

    char msg[96];
    uint8_t active = is_rate ? st.rate_profile : st.pid_profile;
    snprintf(msg, sizeof msg, TG_TR_FMT("Switched to %s Profile #%u", "已切换到 %s 配置档 #%u"),
             is_rate ? TG_TR_FMT("Rate", "速率") : "PID", (unsigned)active + 1u);
    bf_app_set_notice(app, msg, 0, now_ms);
    return 1;
}

static int switch_profile(bf_app *app, int is_rate, uint8_t target_idx, int64_t now_ms) {
    app->msp_write_busy = 1;
    int r = switch_profile_impl(app, is_rate, target_idx, now_ms);
    app->msp_write_busy = 0;
    return r;
}

static int execute_confirmed_action_impl(bf_app *app, int kind, int64_t now_ms) {
    if (!app->connected) {
        bf_app_set_notice(app, "No USB FC connected", 1, now_ms);
        return 1;
    }
    if (kind == BF_CONFIRM_EEPROM) {
        int rc = msp_eeprom_write(&app->msp);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        bf_app_set_notice(app, "Configuration saved to EEPROM", 0, now_ms);
        return 1;
    }
    if (kind == BF_CONFIRM_ACC_CALIB) {
        app->acc_calib_pending = 1;
        bf_app_set_notice(app, "Calibrating accelerometer — keep quad level…", 0, now_ms);
        return 1;
    }
    if (kind == BF_CONFIRM_REBOOT || kind == BF_CONFIRM_DFU) {
        uint8_t mode = kind == BF_CONFIRM_DFU ? MSP_REBOOT_BOOTLOADER_ROM : MSP_REBOOT_FIRMWARE;
        int rc = msp_reboot(&app->msp, mode);
        if (rc != MSP_OK) return handle_msp_error(app, rc, now_ms);
        bf_app_mark_disconnected(app,
            kind == BF_CONFIRM_DFU ? "FC entering DFU bootloader" : "FC rebooting — waiting for USB…",
            now_ms);
        app->notice_failed = 0;
        return 1;
    }
    return 0;
}

static int execute_confirmed_action(bf_app *app, int kind, int64_t now_ms) {
    app->msp_write_busy = 1;
    int r = execute_confirmed_action_impl(app, kind, now_ms);
    app->msp_write_busy = 0;
    return r;
}

static void adjust_editing_value(bf_app *app, int delta) {
    int row = app->sel[app->tab];
    if (app->tab == BF_TAB_VTX && app->vtx_edit.valid) {
        if (row == 0) {
            int b = (int)app->vtx_edit.band - 1 + delta;
            b = ((b % MSP_VTX_BAND_COUNT) + MSP_VTX_BAND_COUNT) % MSP_VTX_BAND_COUNT;
            app->vtx_edit.band = (uint8_t)(b + 1);
            app->vtx_edit.freq_mhz = msp_vtx_freq_mhz(app->vtx_edit.band, app->vtx_edit.channel);
        } else if (row == 1) {
            int ch = (int)app->vtx_edit.channel - 1 + delta;
            ch = ((ch % MSP_VTX_CHAN_COUNT) + MSP_VTX_CHAN_COUNT) % MSP_VTX_CHAN_COUNT;
            app->vtx_edit.channel = (uint8_t)(ch + 1);
            app->vtx_edit.freq_mhz = msp_vtx_freq_mhz(app->vtx_edit.band, app->vtx_edit.channel);
        } else if (row == 2) {
            int max_p = msp_vtx_max_power(&app->vtx_edit);
            app->vtx_edit.power = (uint8_t)clamp_int((int)app->vtx_edit.power + delta, 1, max_p);
        } else if (row == 3) {
            app->vtx_edit.pit_mode = app->vtx_edit.pit_mode ? 0 : 1;
        }
        recompute_vtx_dirty(app);
    } else if (app->tab == BF_TAB_RATES) {
        if (row == BF_RATES_ROW_PROFILE) {
            int p = (int)app->profile_edit_idx + delta;
            p = ((p % MSP_RATE_PROFILE_COUNT) + MSP_RATE_PROFILE_COUNT) % MSP_RATE_PROFILE_COUNT;
            app->profile_edit_idx = (uint8_t)p;
        } else if (app->rc_edit.valid && row >= 1 && row <= 9) {
            int lo = 0, hi = 100;
            uint8_t *vp = rate_field_ptr(&app->rc_edit, row - 1, &lo, &hi);
            if (vp) {
                *vp = (uint8_t)clamp_int((int)*vp + delta, lo, hi);
                recompute_rc_dirty(app);
            }
        } else if (app->rc_edit.valid && row == BF_RATES_ROW_THR_TYPE && app->rc_edit.has_throttle_limit) {
            int t = (int)app->rc_edit.throttle_limit_type + delta;
            t = ((t % MSP_THR_LIMIT_COUNT) + MSP_THR_LIMIT_COUNT) % MSP_THR_LIMIT_COUNT;
            app->rc_edit.throttle_limit_type = (uint8_t)t;
            recompute_rc_dirty(app);
        } else if (app->rc_edit.valid && row == BF_RATES_ROW_THR_PCT && app->rc_edit.has_throttle_limit &&
                   app->rc_edit.throttle_limit_type != MSP_THR_LIMIT_OFF) {
            app->rc_edit.throttle_limit_percent = (uint8_t)clamp_int(
                (int)app->rc_edit.throttle_limit_percent + delta,
                MSP_THR_LIMIT_MIN_PCT, MSP_THR_LIMIT_MAX_PCT);
            recompute_rc_dirty(app);
        }
    } else if (app->tab == BF_TAB_PID) {
        if (row == BF_PID_ROW_PROFILE) {
            int p = (int)app->profile_edit_idx + delta;
            p = ((p % MSP_PID_PROFILE_COUNT) + MSP_PID_PROFILE_COUNT) % MSP_PID_PROFILE_COUNT;
            app->profile_edit_idx = (uint8_t)p;
        } else if (app->pid_edit.valid && row >= 1 && row <= 9) {
            int lo = 0, hi = 250;
            uint8_t *vp = pid_field_ptr(&app->pid_edit, row - 1, &lo, &hi);
            if (vp) {
                *vp = (uint8_t)clamp_int((int)*vp + delta, lo, hi);
                recompute_pid_dirty(app);
            }
        }
    } else if (app->tab == BF_TAB_BATTERY && app->bat_edit.valid) {
        if (row == BF_BAT_ROW_MIN_CELL) {
            app->bat_edit.vbat_min_cell_cv = (uint16_t)clamp_int(
                (int)app->bat_edit.vbat_min_cell_cv + delta, MSP_BAT_CELL_MIN_CV, MSP_BAT_CELL_MAX_CV);
        } else if (row == BF_BAT_ROW_WARN_CELL) {
            app->bat_edit.vbat_warn_cell_cv = (uint16_t)clamp_int(
                (int)app->bat_edit.vbat_warn_cell_cv + delta, MSP_BAT_CELL_MIN_CV, MSP_BAT_CELL_MAX_CV);
        } else if (row == BF_BAT_ROW_MAX_CELL) {
            app->bat_edit.vbat_max_cell_cv = (uint16_t)clamp_int(
                (int)app->bat_edit.vbat_max_cell_cv + delta, MSP_BAT_CELL_MIN_CV, MSP_BAT_CELL_MAX_CV);
        } else if (row == BF_BAT_ROW_CAPACITY) {
            app->bat_edit.capacity_mah = (uint16_t)clamp_int(
                (int)app->bat_edit.capacity_mah + delta, 0, MSP_BAT_CAP_MAX_MAH);
        }
        recompute_bat_dirty(app);
    }
}

static void revert_editing_value(bf_app *app) {
    int row = app->sel[app->tab];
    if (app->tab == BF_TAB_VTX && app->vtx_edit.valid) {
        if (row == 0) app->vtx_edit.band = (uint8_t)app->edit_orig;
        else if (row == 1) app->vtx_edit.channel = (uint8_t)app->edit_orig;
        else if (row == 2) app->vtx_edit.power = (uint8_t)app->edit_orig;
        else if (row == 3) app->vtx_edit.pit_mode = (uint8_t)app->edit_orig;
        app->vtx_edit.freq_mhz = msp_vtx_freq_mhz(app->vtx_edit.band, app->vtx_edit.channel);
        recompute_vtx_dirty(app);
    } else if (app->tab == BF_TAB_RATES) {
        if (row == BF_RATES_ROW_PROFILE) {
            app->profile_edit_idx = (uint8_t)app->edit_orig;
        } else if (app->rc_edit.valid) {
            if (row >= 1 && row <= 9) {
                int lo = 0, hi = 100;
                uint8_t *vp = rate_field_ptr(&app->rc_edit, row - 1, &lo, &hi);
                if (vp) *vp = (uint8_t)app->edit_orig;
            } else if (row == BF_RATES_ROW_THR_TYPE) {
                app->rc_edit.throttle_limit_type = (uint8_t)app->edit_orig;
            } else if (row == BF_RATES_ROW_THR_PCT) {
                app->rc_edit.throttle_limit_percent = (uint8_t)app->edit_orig;
            }
            recompute_rc_dirty(app);
        }
    } else if (app->tab == BF_TAB_PID) {
        if (row == BF_PID_ROW_PROFILE) {
            app->profile_edit_idx = (uint8_t)app->edit_orig;
        } else if (app->pid_edit.valid && row >= 1 && row <= 9) {
            int lo = 0, hi = 250;
            uint8_t *vp = pid_field_ptr(&app->pid_edit, row - 1, &lo, &hi);
            if (vp) *vp = (uint8_t)app->edit_orig;
            recompute_pid_dirty(app);
        }
    } else if (app->tab == BF_TAB_BATTERY && app->bat_edit.valid) {
        if (row == BF_BAT_ROW_MIN_CELL) app->bat_edit.vbat_min_cell_cv = (uint16_t)app->edit_orig;
        else if (row == BF_BAT_ROW_WARN_CELL) app->bat_edit.vbat_warn_cell_cv = (uint16_t)app->edit_orig;
        else if (row == BF_BAT_ROW_MAX_CELL) app->bat_edit.vbat_max_cell_cv = (uint16_t)app->edit_orig;
        else if (row == BF_BAT_ROW_CAPACITY) app->bat_edit.capacity_mah = (uint16_t)app->edit_orig;
        recompute_bat_dirty(app);
    }
}

int bf_ui_handle_key(bf_app *app, int key, int64_t now_ms) {
    if (!app || key == TG_UI_NONE) return 0;
    if (key == TG_UI_EXIT) {
        app->quit = 1;
        return 1;
    }

    /* Name editor modal takes exclusive input. */
    if (app->name_editing) {
        if (key == TG_UI_LEFT) {
            if (app->name_cursor > 0) { app->name_cursor--; return 1; }
            return 0;
        }
        if (key == TG_UI_RIGHT) {
            if (app->name_cursor < MSP_NAME_MAX_LEN - 1) { app->name_cursor++; return 1; }
            return 0;
        }
        if (key == TG_UI_UP || key == TG_UI_DOWN) {
            int pos = clamp_int(app->name_cursor, 0, MSP_NAME_MAX_LEN - 1);
            app->name_buf[pos] = msp_name_step_char(app->name_buf[pos], key == TG_UI_UP ? 1 : -1);
            return 1;
        }
        if (key == TG_UI_OK) {
            name_editor_trimmed(app->name_buf, app->name_edit);
            app->name_dirty = strcmp(app->name_edit, app->name_live) != 0;
            app->name_editing = 0;
            if (app->name_dirty) bf_app_set_notice(app, "Pilot name edited — press Save Name", 0, now_ms);
            return 1;
        }
        if (key == TG_UI_BACK) {
            app->name_editing = 0;
            bf_app_set_notice(app, "Name edit cancelled", 0, now_ms);
            return 1;
        }
        return 0;
    }

    /* Confirmation screen takes exclusive input. */
    if (app->confirm_kind != BF_CONFIRM_NONE) {
        if (key == TG_UI_LEFT) { app->confirm_focus = 0; return 1; }
        if (key == TG_UI_RIGHT) { app->confirm_focus = 1; return 1; }
        if (key == TG_UI_BACK) {
            app->confirm_kind = BF_CONFIRM_NONE;
            bf_app_set_notice(app, "Action cancelled", 0, now_ms);
            return 1;
        }
        if (key == TG_UI_OK) {
            int kind = app->confirm_kind;
            int confirmed = app->confirm_focus == 0;
            app->confirm_kind = BF_CONFIRM_NONE;
            if (!confirmed) {
                bf_app_set_notice(app, "Action cancelled", 0, now_ms);
                return 1;
            }
            return execute_confirmed_action(app, kind, now_ms);
        }
        return 0;
    }

    /* Value editing mode on VTX / Rates / PID / Battery rows. */
    if (app->editing) {
        int row = app->sel[app->tab];
        int is_profile_row = (app->tab == BF_TAB_RATES && row == BF_RATES_ROW_PROFILE) ||
                             (app->tab == BF_TAB_PID && row == BF_PID_ROW_PROFILE);
        if (key == TG_UI_LEFT || key == TG_UI_RIGHT) {
            int sign = key == TG_UI_RIGHT ? 1 : -1;
            int step = 1;
            if (app->tab == BF_TAB_BATTERY) {
                if (row == BF_BAT_ROW_CAPACITY) step = 10;
                else if (!app->bat_edit.has_16bit_voltage) step = 10;
            }
            adjust_editing_value(app, sign * step);
            return 1;
        }
        if (key == TG_UI_UP || key == TG_UI_DOWN) {
            int sign = key == TG_UI_UP ? 1 : -1;
            if (is_profile_row || app->tab == BF_TAB_VTX ||
                (app->tab == BF_TAB_RATES && row == BF_RATES_ROW_THR_TYPE)) {
                return 0;
            }
            if (app->tab == BF_TAB_RATES && row == BF_RATES_ROW_THR_PCT) {
                adjust_editing_value(app, sign * 5);
                return 1;
            }
            if (app->tab == BF_TAB_BATTERY) {
                int step = (row == BF_BAT_ROW_CAPACITY) ? 100 : 10;
                adjust_editing_value(app, sign * step);
                return 1;
            }
            adjust_editing_value(app, sign * 10);
            return 1;
        }
        if (key == TG_UI_OK) {
            app->editing = 0;
            if (is_profile_row) {
                if (app->profile_edit_idx != (uint8_t)app->edit_orig) {
                    return switch_profile(app, app->tab == BF_TAB_RATES, app->profile_edit_idx, now_ms);
                }
            }
            return 1;
        }
        if (key == TG_UI_BACK) {
            revert_editing_value(app);
            app->editing = 0;
            return 1;
        }
        return 0;
    }

    /* Normal navigation mode: LEFT/RIGHT switch tabs, UP/DOWN select row, OK edits/applies, BACK exits. */
    if (key == TG_UI_BACK) {
        app->quit = 1;
        return 1;
    }
    if (key == TG_UI_LEFT) {
        if (app->tab > 0) {
            app->tab--;
            if (app->tab == BF_TAB_STATUS && app->auto_refresh) app->last_poll_ms = 0;
            return 1;
        }
        return 0;
    }
    if (key == TG_UI_RIGHT) {
        if (app->tab < BF_TAB_COUNT - 1) { app->tab++; return 1; }
        return 0;
    }
    if (key == TG_UI_UP || key == TG_UI_DOWN) {
        int rows = tab_row_count(app->tab);
        if (rows <= 1) return 0;
        int dir = key == TG_UI_DOWN ? 1 : -1;
        app->sel[app->tab] = (app->sel[app->tab] + dir + rows) % rows;
        return 1;
    }

    if (key == TG_UI_OK) {
        int row = app->sel[app->tab];
        switch (app->tab) {
        case BF_TAB_STATUS:
            if (row == BF_STATUS_ROW_NAME) {
                if (!app->connected) { bf_app_set_notice(app, "Connect FC over USB first", 1, now_ms); return 1; }
                if (!app->name_valid) { bf_app_set_notice(app, "Pilot name not supported by FC", 1, now_ms); return 1; }
                name_editor_open(app);
                return 1;
            }
            if (row == BF_STATUS_ROW_SAVE) {
                return apply_name(app, 1, now_ms);
            }
            if (row == BF_STATUS_ROW_AUTO_REFRESH) {
                app->auto_refresh = app->auto_refresh ? 0 : 1;
                if (app->auto_refresh) {
                    app->last_poll_ms = 0;
                    bf_app_set_notice(app, "Status auto-refresh: On", 0, now_ms);
                } else {
                    bf_app_set_notice(app, "Status auto-refresh: Off", 0, now_ms);
                }
                return 1;
            }
            if (app->connected) {
                bf_app_sync_all(app, now_ms);
                if (app->connected) bf_app_set_notice(app, "Telemetry refreshed", 0, now_ms);
            } else {
                if (!bf_app_try_connect(app, now_ms))
                    bf_app_set_notice(app, "Waiting for USB FC…", 0, now_ms);
            }
            return 1;

        case BF_TAB_VTX:
            if (!app->connected) { bf_app_set_notice(app, "Connect FC over USB first", 1, now_ms); return 1; }
            if (!app->vtx_edit.valid) { bf_app_set_notice(app, "VTX not available on FC", 1, now_ms); return 1; }
            if (row == 4) return apply_vtx(app, 0, now_ms);
            if (row == 5) return apply_vtx(app, 1, now_ms);
            if (row == 3) {
                app->vtx_edit.pit_mode = app->vtx_edit.pit_mode ? 0 : 1;
                recompute_vtx_dirty(app);
                return 1;
            }
            if (row == 0) app->edit_orig = app->vtx_edit.band;
            else if (row == 1) app->edit_orig = app->vtx_edit.channel;
            else if (row == 2) app->edit_orig = app->vtx_edit.power;
            app->editing = 1;
            return 1;

        case BF_TAB_RATES:
            if (!app->connected) { bf_app_set_notice(app, "Connect FC over USB first", 1, now_ms); return 1; }
            if (row == BF_RATES_ROW_PROFILE) {
                if (app->status.armed) { bf_app_set_notice(app, "Blocked: FC is ARMED", 1, now_ms); return 1; }
                app->profile_edit_idx = (uint8_t)(app->status.rate_profile % MSP_RATE_PROFILE_COUNT);
                app->edit_orig = app->profile_edit_idx;
                app->editing = 1;
                return 1;
            }
            if (!app->rc_edit.valid) { bf_app_set_notice(app, "Rates not loaded", 1, now_ms); return 1; }
            if (row == BF_RATES_ROW_APPLY) return apply_rates(app, 0, now_ms);
            if (row == BF_RATES_ROW_SAVE) return apply_rates(app, 1, now_ms);
            if (row == BF_RATES_ROW_THR_TYPE) {
                if (!app->rc_edit.has_throttle_limit) {
                    bf_app_set_notice(app, "Throttle limit requires BF API >= 1.42", 1, now_ms);
                    return 1;
                }
                app->edit_orig = app->rc_edit.throttle_limit_type;
                app->editing = 1;
                return 1;
            }
            if (row == BF_RATES_ROW_THR_PCT) {
                if (!app->rc_edit.has_throttle_limit) {
                    bf_app_set_notice(app, "Throttle limit requires BF API >= 1.42", 1, now_ms);
                    return 1;
                }
                if (app->rc_edit.throttle_limit_type == MSP_THR_LIMIT_OFF) {
                    bf_app_set_notice(app, "Set Throttle Limit to Scale or Clip first", 0, now_ms);
                    return 1;
                }
                app->edit_orig = app->rc_edit.throttle_limit_percent;
                app->editing = 1;
                return 1;
            }
            if (row >= 1 && row <= 9) {
                int lo = 0, hi = 100;
                uint8_t *vp = rate_field_ptr(&app->rc_edit, row - 1, &lo, &hi);
                if (vp) { app->edit_orig = *vp; app->editing = 1; }
            }
            return 1;

        case BF_TAB_PID:
            if (!app->connected) { bf_app_set_notice(app, "Connect FC over USB first", 1, now_ms); return 1; }
            if (row == BF_PID_ROW_PROFILE) {
                if (app->status.armed) { bf_app_set_notice(app, "Blocked: FC is ARMED", 1, now_ms); return 1; }
                app->profile_edit_idx = (uint8_t)(app->status.pid_profile % MSP_PID_PROFILE_COUNT);
                app->edit_orig = app->profile_edit_idx;
                app->editing = 1;
                return 1;
            }
            if (!app->pid_edit.valid) { bf_app_set_notice(app, "PID not loaded", 1, now_ms); return 1; }
            if (row == BF_PID_ROW_APPLY) return apply_pid(app, 0, now_ms);
            if (row == BF_PID_ROW_SAVE) return apply_pid(app, 1, now_ms);
            if (row >= 1 && row <= 9) {
                int lo = 0, hi = 250;
                uint8_t *vp = pid_field_ptr(&app->pid_edit, row - 1, &lo, &hi);
                if (vp) { app->edit_orig = *vp; app->editing = 1; }
            }
            return 1;

        case BF_TAB_BATTERY:
            if (!app->connected) { bf_app_set_notice(app, "Connect FC over USB first", 1, now_ms); return 1; }
            if (!app->bat_edit.valid) { bf_app_set_notice(app, "Battery config not loaded", 1, now_ms); return 1; }
            if (row == BF_BAT_ROW_APPLY) return apply_battery(app, 0, now_ms);
            if (row == BF_BAT_ROW_SAVE) return apply_battery(app, 1, now_ms);
            if (row == BF_BAT_ROW_MIN_CELL) app->edit_orig = app->bat_edit.vbat_min_cell_cv;
            else if (row == BF_BAT_ROW_WARN_CELL) app->edit_orig = app->bat_edit.vbat_warn_cell_cv;
            else if (row == BF_BAT_ROW_MAX_CELL) app->edit_orig = app->bat_edit.vbat_max_cell_cv;
            else if (row == BF_BAT_ROW_CAPACITY) app->edit_orig = app->bat_edit.capacity_mah;
            app->editing = 1;
            return 1;

        case BF_TAB_ACTIONS:
            if (!app->connected) { bf_app_set_notice(app, "Connect FC over USB first", 1, now_ms); return 1; }
            if (app->status.armed) { bf_app_set_notice(app, "Blocked: FC is ARMED", 1, now_ms); return 1; }
            if (row == BF_ACTIONS_ROW_EEPROM) { app->confirm_kind = BF_CONFIRM_EEPROM; app->confirm_focus = 0; }
            else if (row == BF_ACTIONS_ROW_ACC_CALIB) { app->confirm_kind = BF_CONFIRM_ACC_CALIB; app->confirm_focus = 1; }
            else if (row == BF_ACTIONS_ROW_REBOOT) { app->confirm_kind = BF_CONFIRM_REBOOT; app->confirm_focus = 1; }
            else if (row == BF_ACTIONS_ROW_DFU) { app->confirm_kind = BF_CONFIRM_DFU; app->confirm_focus = 1; }
            return 1;

        default:
            return 0;
        }
    }
    return 0;
}

/* ---- Font-metric drawing & layout audit helpers -------------------------- */

static void audit_record(bf_ui_audit *audit, int layer, int font, int x, int y, int w, int h,
                         rect_t clip, const char *text, int truncated) {
    if (!audit) return;
    if (audit->count >= BF_UI_MAX_BOXES) {
        audit->overflow = 1;
        return;
    }
    bf_ui_box *b = &audit->boxes[audit->count++];
    b->x = x; b->y = y; b->w = w; b->h = h;
    b->clip_x = clip.x; b->clip_y = clip.y; b->clip_w = clip.w; b->clip_h = clip.h;
    b->font = font;
    b->layer = layer;
    b->truncated = truncated;
    snprintf(b->text, sizeof b->text, "%s", text ? text : "");
}

/* Fit text cleanly inside max_w using real tg_ui_text_width metrics; never spills outside max_w. */
static int fit_string(tg_ui *ui, int font, const char *s, int max_w, char *out, size_t cap, int *truncated) {
    *truncated = 0;
    if (!s || !*s || max_w <= 0 || cap == 0) {
        if (cap) out[0] = 0;
        return 0;
    }
    int full_w = tg_ui_text_width(ui, font, s);
    if (full_w <= max_w) {
        snprintf(out, cap, "%s", s);
        return full_w;
    }
    *truncated = 1;
    const char *ell = "...";
    int ew = tg_ui_text_width(ui, font, ell);
    if (ew > max_w) {
        out[0] = 0;
        return 0;
    }
    size_t len = strlen(s);
    if (len > cap - 4) len = cap - 4;
    while (len > 0) {
        while (len > 0 && (((unsigned char)s[len] & 0xc0) == 0x80)) len--;
        memcpy(out, s, len);
        memcpy(out + len, ell, 4);
        int w = tg_ui_text_width(ui, font, out);
        if (w <= max_w) return w;
        if (len == 0) break;
        len--;
    }
    snprintf(out, cap, "%s", ell);
    return ew;
}

static int draw_text_left(tg_ui *ui, bf_ui_audit *audit, int layer, int font,
                          int x, int y, int max_w, rect_t clip, const char *s, uint32_t color) {
    char buf[160];
    int trunc = 0;
    int w = fit_string(ui, font, s, max_w, buf, sizeof buf, &trunc);
    int h = tg_ui_line_height(ui, font);
    if (buf[0]) {
        tg_ui_text(ui, font, x, y, buf, color);
        audit_record(audit, layer, font, x, y, w, h, clip, buf, trunc);
    }
    return w;
}

static int draw_text_right(tg_ui *ui, bf_ui_audit *audit, int layer, int font,
                           int x_right, int y, int max_w, rect_t clip, const char *s, uint32_t color) {
    char buf[160];
    int trunc = 0;
    int w = fit_string(ui, font, s, max_w, buf, sizeof buf, &trunc);
    int h = tg_ui_line_height(ui, font);
    int x = x_right - w;
    if (buf[0]) {
        tg_ui_text(ui, font, x, y, buf, color);
        audit_record(audit, layer, font, x, y, w, h, clip, buf, trunc);
    }
    return w;
}

static int draw_text_center(tg_ui *ui, bf_ui_audit *audit, int layer, int font,
                            rect_t box, const char *s, uint32_t color) {
    char buf[160];
    int trunc = 0;
    int pad = 12;
    int max_w = box.w > 2 * pad ? box.w - 2 * pad : box.w;
    int w = fit_string(ui, font, s, max_w, buf, sizeof buf, &trunc);
    int h = tg_ui_line_height(ui, font);
    int x = box.x + (box.w - w) / 2;
    int y = box.y + (box.h - h) / 2;
    if (buf[0]) {
        tg_ui_text(ui, font, x, y, buf, color);
        audit_record(audit, layer, font, x, y, w, h, box, buf, trunc);
    }
    return w;
}

static void draw_row_shell(tg_ui *ui, rect_t r, int selected, int editing, int danger) {
    uint32_t bg = editing ? C_TILE_EDIT : selected ? C_TILE_SEL : C_TILE;
    tg_ui_rect(ui, r.x, r.y, r.w, r.h, 14, bg);
    if (selected) {
        uint32_t edge = danger ? C_DANGER : C_ACCENT;
        tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, editing ? 3 : 2, edge);
        tg_ui_rect(ui, r.x + 2, r.y + 8, 5, r.h - 16, 3, edge);
    } else if (danger) {
        tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 1, 0x55ff6b6bu);
    } else {
        tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 1, 0x16ffffffu);
    }
}

/* ---- Screen sections ----------------------------------------------------- */

static void render_header(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    rect_t hdr = { IX, BF_CARD_Y + 22, IW, 56 };
    int sh = tg_ui_line_height(ui, TG_FONT_STRONG);
    int smh = tg_ui_line_height(ui, TG_FONT_SMALL);
    int mh = tg_ui_line_height(ui, TG_FONT_MONO);

    /* Right-side status pills drawn right-to-left with dynamic widths. */
    int rx = hdr.x + hdr.w;
    int ph = 42;
    int py = hdr.y + (hdr.h - ph) / 2;

    /* 1. Connection pill */
    const char *conn_txt = app->connected ? "Connected" : "Waiting for USB FC…";
    uint32_t conn_dot = app->connected ? C_OK_GREEN : C_AMBER;
    uint32_t conn_bg  = app->connected ? C_ACCENT_DEEP : C_AMBER_BG;
    uint32_t conn_fg  = app->connected ? C_ACCENT : C_AMBER;
    int cw = tg_ui_text_width(ui, TG_FONT_SMALL, conn_txt) + 48;
    rect_t cpill = { rx - cw, py, cw, ph };
    tg_ui_rect(ui, cpill.x, cpill.y, cpill.w, cpill.h, ph / 2, conn_bg);
    tg_ui_outline(ui, cpill.x, cpill.y, cpill.w, cpill.h, ph / 2, 1, conn_fg);
    tg_ui_rect(ui, cpill.x + 14, cpill.y + (ph - 12) / 2, 12, 12, 6, conn_dot);
    draw_text_left(ui, audit, 0, TG_FONT_SMALL, cpill.x + 34, cpill.y + (ph - smh) / 2,
                   cpill.w - 44, cpill, conn_txt, conn_fg);
    rx = cpill.x - 12;

    /* 2. Armed safety pill (when connected) */
    if (app->connected && app->status.valid) {
        const char *arm_txt = app->status.armed ? "ARMED · LOCKED" : "DISARMED";
        uint32_t arm_bg = app->status.armed ? C_DANGER_BG : C_SURFACE;
        uint32_t arm_fg = app->status.armed ? C_DANGER : C_OK_GREEN;
        int aw = tg_ui_text_width(ui, TG_FONT_SMALL, arm_txt) + 28;
        rect_t apill = { rx - aw, py, aw, ph };
        tg_ui_rect(ui, apill.x, apill.y, apill.w, apill.h, ph / 2, arm_bg);
        tg_ui_outline(ui, apill.x, apill.y, apill.w, apill.h, ph / 2, 1, arm_fg);
        draw_text_center(ui, audit, 0, TG_FONT_SMALL, apill, arm_txt, arm_fg);
        rx = apill.x - 12;
    }

    /* 3. Battery voltage pill (when connected) */
    if (app->connected && app->analog.valid) {
        char vbat[24];
        snprintf(vbat, sizeof vbat, "%u.%02u V",
                 (unsigned)(app->analog.vbat_cv / 100u),
                 (unsigned)(app->analog.vbat_cv % 100u));
        int bw = tg_ui_text_width(ui, TG_FONT_MONO, vbat) + 28;
        rect_t bpill = { rx - bw, py, bw, ph };
        tg_ui_rect(ui, bpill.x, bpill.y, bpill.w, bpill.h, ph / 2, C_CHIP);
        draw_text_left(ui, audit, 0, TG_FONT_MONO, bpill.x + 14, bpill.y + (ph - mh) / 2,
                       bpill.w - 28, bpill, vbat, C_TEXT);
        rx = bpill.x - 16;
    }

    /* Title on left bounded strictly to rx - hdr.x */
    draw_text_left(ui, audit, 0, TG_FONT_STRONG, hdr.x, hdr.y + (hdr.h - sh) / 2,
                   rx - hdr.x, hdr, "BF Configurator", C_TEXT);
}

static void render_tabs(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    int y = BF_CARD_Y + 88;
    int h = 54;
    int gap = 12;
    int tw = (IW - (BF_TAB_COUNT - 1) * gap) / BF_TAB_COUNT;
    for (int i = 0; i < BF_TAB_COUNT; i++) {
        rect_t r = { IX + i * (tw + gap), y, tw, h };
        int active = (i == app->tab);
        uint32_t bg = active ? (app->editing ? C_ACCENT_DEEP : C_ACCENT) : C_TILE;
        uint32_t fg = active ? (app->editing ? C_ACCENT : C_ACCENT_INK) : C_MUTED;
        tg_ui_rect(ui, r.x, r.y, r.w, r.h, 14, bg);
        if (active) tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 2, C_ACCENT);
        else tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 1, 0x18ffffffu);

        int dirty = (i == BF_TAB_STATUS && app->name_dirty) ||
                    (i == BF_TAB_VTX && app->vtx_dirty) ||
                    (i == BF_TAB_RATES && app->rc_dirty) ||
                    (i == BF_TAB_PID && app->pid_dirty) ||
                    (i == BF_TAB_BATTERY && app->bat_dirty);
        if (dirty) tg_ui_rect(ui, r.x + r.w - 15, r.y + (r.h - 8) / 2, 8, 8, 4,
                              (active && !app->editing) ? C_ACCENT_INK : C_AMBER);
        draw_text_center(ui, audit, 0, TG_FONT_STRONG, r, TAB_LABELS[i], fg);
    }
    tg_ui_rect(ui, IX, y + h + 10, IW, 1, 0, C_LINE);
}

static void render_banner(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    rect_t bar = { IX, BF_CARD_Y + 164, IW, 44 };
    int smh = tg_ui_line_height(ui, TG_FONT_SMALL);
    int ty = bar.y + (bar.h - smh) / 2;

    if (app->connected && app->status.valid && app->status.armed) {
        tg_ui_rect(ui, bar.x, bar.y, bar.w, bar.h, 10, C_DANGER_BG);
        tg_ui_outline(ui, bar.x, bar.y, bar.w, bar.h, 10, 2, C_DANGER);
        draw_text_left(ui, audit, 0, TG_FONT_SMALL, bar.x + 16, ty, bar.w - 32, bar,
                       "ARMED — Write, Profile, Calibrate, Save, Reboot and DFU are blocked", C_DANGER);
        return;
    }
    if (app->notice[0]) {
        uint32_t bg = app->notice_failed ? C_DANGER_BG : C_ACCENT_DEEP;
        uint32_t fg = app->notice_failed ? C_DANGER : C_ACCENT;
        tg_ui_rect(ui, bar.x, bar.y, bar.w, bar.h, 10, bg);
        tg_ui_outline(ui, bar.x, bar.y, bar.w, bar.h, 10, 1, fg);
        draw_text_left(ui, audit, 0, TG_FONT_SMALL, bar.x + 16, ty, bar.w - 32, bar,
                       app->notice, fg);
        return;
    }
    tg_ui_rect(ui, bar.x, bar.y, bar.w, bar.h, 10, C_SURFACE);
    int any_dirty = app->name_dirty || app->vtx_dirty || app->rc_dirty || app->pid_dirty || app->bat_dirty;
    const char *msg = !app->connected
        ? "Plug FC into USB — auto-probing /dev/ttyACM0..3 and /dev/ttyUSB0..3 (115200 8N1)"
        : any_dirty
            ? "Modified values pending — Apply to RAM or Save to EEPROM"
            : "MSP v1 link ready — disarmed safety check runs before every write";
    draw_text_left(ui, audit, 0, TG_FONT_SMALL, bar.x + 16, ty, bar.w - 32, bar,
                   msg, any_dirty ? C_AMBER : C_MUTED);
}

static void render_status_tab(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    int top = BF_CARD_Y + 218;
    int gap = 16;
    int hw = (IW - gap) / 2;
    int hh = 148;
    int smh = tg_ui_line_height(ui, TG_FONT_SMALL);
    int sh = tg_ui_line_height(ui, TG_FONT_STRONG);
    int mh = tg_ui_line_height(ui, TG_FONT_MONO);

    /* Hero 1: Serial Port */
    rect_t h1 = { IX, top, hw, hh };
    tg_ui_rect(ui, h1.x, h1.y, h1.w, h1.h, 16, C_TILE);
    tg_ui_outline(ui, h1.x, h1.y, h1.w, h1.h, 16, 1, app->connected ? C_CARD_EDGE : C_AMBER);
    draw_text_left(ui, audit, 0, TG_FONT_SMALL, h1.x + 22, h1.y + 10, h1.w - 44, h1, "SERIAL PORT", C_MUTED);
    draw_text_left(ui, audit, 0, TG_FONT_STRONG, h1.x + 22, h1.y + 50, h1.w - 44, h1,
                   app->connected ? "Connected" : "Waiting for USB FC…",
                   app->connected ? C_OK_GREEN : C_AMBER);
    char port_detail[160];
    if (app->connected) snprintf(port_detail, sizeof port_detail, "%s · 115200 8N1", app->msp.port);
    else snprintf(port_detail, sizeof port_detail, "ttyACM0..3 / ttyUSB0..3 · 115200");
    draw_text_left(ui, audit, 0, TG_FONT_MONO, h1.x + 22, h1.y + 102, h1.w - 44, h1, port_detail, C_MUTED);

    /* Hero 2: Battery */
    rect_t h2 = { IX + hw + gap, top, hw, hh };
    tg_ui_rect(ui, h2.x, h2.y, h2.w, h2.h, 16, C_TILE);
    tg_ui_outline(ui, h2.x, h2.y, h2.w, h2.h, 16, 1, C_CARD_EDGE);
    draw_text_left(ui, audit, 0, TG_FONT_SMALL, h2.x + 22, h2.y + 10, h2.w - 44, h2, "BATTERY (MSP_ANALOG)", C_MUTED);
    char bat_val[32], bat_det[96];
    if (app->connected && app->analog.valid) {
        snprintf(bat_val, sizeof bat_val, "%u.%02u V",
                 (unsigned)(app->analog.vbat_cv / 100u),
                 (unsigned)(app->analog.vbat_cv % 100u));
        int abs_a = app->analog.amperage_ca < 0 ? -app->analog.amperage_ca : app->analog.amperage_ca;
        uint32_t rssi_clamped = app->analog.rssi > 1023u ? 1023u : (uint32_t)app->analog.rssi;
        int rssi_pct = (int)((rssi_clamped * 100u + 511u) / 1023u);
        snprintf(bat_det, sizeof bat_det, "%s%d.%02d A · %u mAh · RSSI %d%%",
                 app->analog.amperage_ca < 0 ? "-" : "", abs_a / 100, abs_a % 100,
                 (unsigned)app->analog.mah_drawn, rssi_pct);
    } else {
        snprintf(bat_val, sizeof bat_val, "--.-- V");
        snprintf(bat_det, sizeof bat_det, "No telemetry");
    }
    draw_text_left(ui, audit, 0, TG_FONT_STRONG, h2.x + 22, h2.y + 50, h2.w - 44, h2, bat_val, C_TEXT);
    draw_text_left(ui, audit, 0, TG_FONT_MONO, h2.x + 22, h2.y + 102, h2.w - 44, h2, bat_det, C_MUTED);

    /* 5 Telemetry Info Rows */
    char fw_val[64], board_val[96], arm_val[48], flags_val[128], sys_val[96];
    if (app->connected && app->fc.valid) {
        snprintf(fw_val, sizeof fw_val, "%s %u.%u.%u (MSP API %u.%u)",
                 app->fc.variant[0] ? app->fc.variant : "FC",
                 app->fc.fc_major, app->fc.fc_minor, app->fc.fc_patch,
                 app->fc.api_major, app->fc.api_minor);
        if (app->fc.target_name[0])
            snprintf(board_val, sizeof board_val, "%s · %s", app->fc.board_id, app->fc.target_name);
        else
        snprintf(board_val, sizeof board_val, TG_TR_FMT("%s (rev %u)", "%s（修订 %u）"), app->fc.board_id, (unsigned)app->fc.hw_rev);
    } else {
        snprintf(fw_val, sizeof fw_val, "Not connected");
        snprintf(board_val, sizeof board_val, "-");
    }
    if (app->connected && app->status.valid) {
        snprintf(arm_val, sizeof arm_val, "%s",
                 app->status.armed ? "ARMED (Writes Blocked)" : "DISARMED (Writes Allowed)");
        msp_format_arming_flags(app->status.arming_disable_flags, flags_val, sizeof flags_val);
        snprintf(sys_val, sizeof sys_val, TG_TR_FMT("CPU %u%% · PID #%u · Rate #%u · Cycle %u us", "CPU %u%% · PID #%u · 速率 #%u · 周期 %u us"),
                 (unsigned)app->status.cpu_load,
                 (unsigned)app->status.pid_profile + 1u,
                 (unsigned)app->status.rate_profile + 1u,
                 (unsigned)app->status.cycle_time_us);
    } else {
        snprintf(arm_val, sizeof arm_val, "Unknown");
        snprintf(flags_val, sizeof flags_val, "-");
        snprintf(sys_val, sizeof sys_val, "-");
    }

    const struct { const char *k; const char *v; uint32_t col; } info_rows[5] = {
        { "Betaflight Firmware",  fw_val,    C_TEXT },
        { "Board / Target",       board_val, C_TEXT },
        { "Arming Interlock",     arm_val,   (app->connected && app->status.valid) ? (app->status.armed ? C_DANGER : C_OK_GREEN) : C_MUTED },
        { "Arming Disable Flags", flags_val, (app->connected && app->status.arming_disable_flags) ? C_AMBER : C_TEXT },
        { "System & Profiles",    sys_val,   C_MUTED },
    };

    int ry = top + hh + 10;
    int rh = 54;
    int rg = 6;
    for (int i = 0; i < 5; i++) {
        rect_t r = { IX, ry + i * (rh + rg), IW, rh };
        tg_ui_rect(ui, r.x, r.y, r.w, r.h, 12, C_SURFACE);
        tg_ui_outline(ui, r.x, r.y, r.w, r.h, 12, 1, 0x14ffffffu);
        draw_text_left(ui, audit, 0, TG_FONT_SMALL, r.x + 20, r.y + (r.h - smh) / 2, 330, r, info_rows[i].k, C_MUTED);
        draw_text_right(ui, audit, 0, TG_FONT_MONO, r.x + r.w - 20, r.y + (r.h - mh) / 2, r.w - 380, r, info_rows[i].v, info_rows[i].col);
    }

    /* Row 0: Pilot / Craft Name (MSP_NAME / MSP_SET_NAME) */
    int ny = ry + 5 * (rh + rg) + 8;
    {
        rect_t r = { IX, ny, IW, 66 };
        int sel = (app->sel[BF_TAB_STATUS] == BF_STATUS_ROW_NAME);
        draw_row_shell(ui, r, sel, 0, 0);
        if (app->name_dirty && !sel) tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 2, C_AMBER);

        char nval[40];
        if (!app->connected) snprintf(nval, sizeof nval, "-");
        else if (!app->name_valid) snprintf(nval, sizeof nval, "N/A");
        else if (app->name_edit[0]) snprintf(nval, sizeof nval, "%s", app->name_edit);
        else snprintf(nval, sizeof nval, "(empty)");

        const char *etag = app->name_dirty ? "MODIFIED" : "EDIT";
        uint32_t ecol = app->name_dirty ? C_AMBER : (sel && app->connected) ? C_ACCENT : C_MUTED;
        int ew = tg_ui_text_width(ui, TG_FONT_SMALL, etag) + 24;
        rect_t ep = { r.x + r.w - 20 - ew, r.y + (r.h - 40) / 2, ew, 40 };
        tg_ui_rect(ui, ep.x, ep.y, ep.w, ep.h, 10, C_CHIP);
        draw_text_center(ui, audit, 0, TG_FONT_SMALL, ep, etag, ecol);

        int nw = tg_ui_text_width(ui, TG_FONT_MONO, nval) + 32;
        if (nw < 140) nw = 140;
        if (nw > 420) nw = 420;
        rect_t np = { ep.x - 14 - nw, r.y + (r.h - 44) / 2, nw, 44 };
        tg_ui_rect(ui, np.x, np.y, np.w, np.h, 10, C_SURFACE);
        tg_ui_outline(ui, np.x, np.y, np.w, np.h, 10, 1, app->name_dirty ? C_AMBER : C_CARD_EDGE);
        uint32_t ncol = !app->connected ? C_MUTED : app->name_dirty ? C_AMBER : app->name_edit[0] ? C_TEXT : C_MUTED;
        draw_text_center(ui, audit, 0, TG_FONT_MONO, np, nval, ncol);

        draw_text_left(ui, audit, 0, sel ? TG_FONT_STRONG : TG_FONT_BODY,
                       r.x + 24, r.y + (r.h - sh) / 2, np.x - r.x - 40, r, "Pilot / Craft Name", C_TEXT);
    }

    /* Rows 1, 2 & 3: Side-by-side Save Name, Auto-refresh toggle & manual Refresh buttons */
    int ay = ny + 76;
    int bgap = 14;
    int bw_act = (IW - 2 * bgap) / 3;
    const struct { int idx; const char *label; const char *tag; int kind; } sacts[3] = {
        { BF_STATUS_ROW_SAVE,         "Save Name",                                     "SAVE", 1 },
        { BF_STATUS_ROW_AUTO_REFRESH, "Auto-refresh",                                  app->auto_refresh ? "ON" : "OFF", 2 },
        { BF_STATUS_ROW_REFRESH,      app->connected ? "Refresh" : "Probe USB FC",     "OK",   0 },
    };
    for (int j = 0; j < 3; j++) {
        int bx = IX + j * (bw_act + bgap);
        int bw = (j == 2) ? (IX + IW - bx) : bw_act;
        rect_t r = { bx, ay, bw, 60 };
        int sel = (app->sel[BF_TAB_STATUS] == sacts[j].idx);
        draw_row_shell(ui, r, sel, 0, 0);
        if (j == 0 && app->name_dirty && !sel) tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 2, C_AMBER);
        int enabled = (sacts[j].kind != 1) || (app->connected && app->name_valid && !app->status.armed);
        uint32_t fg = enabled ? C_TEXT : C_MUTED;
        uint32_t tc;
        if (sacts[j].kind == 2) {
            tc = app->auto_refresh ? C_OK_GREEN : C_MUTED;
        } else {
            tc = enabled ? (sel ? C_ACCENT : C_MUTED) : C_MUTED;
        }
        draw_text_left(ui, audit, 0, sel ? TG_FONT_STRONG : TG_FONT_BODY,
                       r.x + 20, r.y + (r.h - sh) / 2, r.w - 116, r, sacts[j].label, fg);
        draw_text_right(ui, audit, 0, TG_FONT_STRONG, r.x + r.w - 20, r.y + (r.h - sh) / 2,
                        88, r, sacts[j].tag, tc);
    }
}

static void render_vtx_tab(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    int top = BF_CARD_Y + 218;
    int smh = tg_ui_line_height(ui, TG_FONT_SMALL);
    int sh  = tg_ui_line_height(ui, TG_FONT_STRONG);
    int mh  = tg_ui_line_height(ui, TG_FONT_MONO);

    /* Summary bar */
    rect_t sum = { IX, top, IW, 62 };
    tg_ui_rect(ui, sum.x, sum.y, sum.w, sum.h, 14, C_SURFACE);
    tg_ui_outline(ui, sum.x, sum.y, sum.w, sum.h, 14, 1, C_CARD_EDGE);
    char sum_txt[128];
    if (app->connected && app->vtx_edit.valid) {
        uint16_t mhz = msp_vtx_freq_mhz(app->vtx_edit.band, app->vtx_edit.channel);
        if (!mhz) mhz = app->vtx_edit.freq_mhz;
        snprintf(sum_txt, sizeof sum_txt, TG_TR_FMT("VTX: %s · %c%u (%u MHz) · Power %u/%u · Pit %s", "VTX：%s · %c%u（%u MHz）· 功率 %u/%u · Pit %s"),
                 msp_vtx_type_name(app->vtx_edit.vtx_type),
                 msp_vtx_band_letter(app->vtx_edit.band),
                 (unsigned)app->vtx_edit.channel, (unsigned)mhz,
                 (unsigned)app->vtx_edit.power, (unsigned)msp_vtx_max_power(&app->vtx_edit),
                 app->vtx_edit.pit_mode ? "ON" : "OFF");
    } else if (app->connected) {
        snprintf(sum_txt, sizeof sum_txt, "VTX configuration unavailable on this flight controller");
    } else {
        snprintf(sum_txt, sizeof sum_txt, "Connect FC over USB to read and edit VTX settings");
    }
    const char *badge = !app->connected ? "OFFLINE" : app->vtx_dirty ? "MODIFIED" : "SYNCED";
    uint32_t bcol = !app->connected ? C_MUTED : app->vtx_dirty ? C_AMBER : C_OK_GREEN;
    int bw = tg_ui_text_width(ui, TG_FONT_SMALL, badge) + 28;
    rect_t bp = { sum.x + sum.w - 16 - bw, sum.y + (sum.h - 38) / 2, bw, 38 };
    tg_ui_rect(ui, bp.x, bp.y, bp.w, bp.h, 19, C_CHIP);
    draw_text_center(ui, audit, 0, TG_FONT_SMALL, bp, badge, bcol);
    draw_text_left(ui, audit, 0, TG_FONT_MONO, sum.x + 20, sum.y + (sum.h - mh) / 2,
                   bp.x - sum.x - 36, sum, sum_txt, C_TEXT);

    /* 6 selectable rows */
    char v_band[48], v_chan[48], v_pwr[48], v_pit[32];
    if (app->connected && app->vtx_edit.valid) {
        uint16_t mhz = msp_vtx_freq_mhz(app->vtx_edit.band, app->vtx_edit.channel);
        snprintf(v_band, sizeof v_band, "‹ %c (%s) ›",
                 msp_vtx_band_letter(app->vtx_edit.band),
                 msp_vtx_band_name(app->vtx_edit.band));
        snprintf(v_chan, sizeof v_chan, TG_TR_FMT("‹ CH %u · %u MHz ›", "‹ 频道 %u · %u MHz ›"), (unsigned)app->vtx_edit.channel, (unsigned)mhz);
        snprintf(v_pwr, sizeof v_pwr, TG_TR_FMT("‹ Level %u / %u ›", "‹ 等级 %u / %u ›"),
                 (unsigned)app->vtx_edit.power, (unsigned)msp_vtx_max_power(&app->vtx_edit));
        snprintf(v_pit, sizeof v_pit, "%s", app->vtx_edit.pit_mode ? "ON (Low Power)" : "OFF");
    } else {
        snprintf(v_band, sizeof v_band, "-");
        snprintf(v_chan, sizeof v_chan, "-");
        snprintf(v_pwr, sizeof v_pwr, "-");
        snprintf(v_pit, sizeof v_pit, "-");
    }

    const char *labels[BF_VTX_ROWS] = {
        "Band (A / B / E / F / R)",
        "Channel (1 - 8)",
        "Power Level",
        "Pit Mode",
        "Apply VTX (MSP_SET_VTX_CONFIG)",
        "Save to EEPROM (MSP_EEPROM_WRITE)",
    };
    const char *vals[BF_VTX_ROWS] = { v_band, v_chan, v_pwr, v_pit, "OK", "SAVE" };

    int ry = top + 76;
    int rh = 78;
    int rg = 10;
    for (int i = 0; i < BF_VTX_ROWS; i++) {
        rect_t r = { IX, ry + i * (rh + rg), IW, rh };
        int sel = (app->sel[BF_TAB_VTX] == i);
        int ed  = sel && app->editing;
        int is_save = (i == 5);
        draw_row_shell(ui, r, sel, ed, 0);
        if (is_save && app->vtx_dirty && !sel)
            tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 2, C_AMBER);

        uint32_t vcol = ed ? C_ACCENT : sel ? C_ACCENT : C_TEXT;
        if (i == 3 && app->connected && app->vtx_edit.valid)
            vcol = app->vtx_edit.pit_mode ? C_AMBER : C_OK_GREEN;
        if (i >= 4 && (!app->connected || app->status.armed)) vcol = C_MUTED;

        int vw = tg_ui_text_width(ui, TG_FONT_STRONG, vals[i]);
        int val_max = 460;
        if (vw > val_max) vw = val_max;
        if (i < 4) {
            rect_t pill = { r.x + r.w - 22 - (vw + 36), r.y + (r.h - 52) / 2, vw + 36, 52 };
            tg_ui_rect(ui, pill.x, pill.y, pill.w, pill.h, 12, ed ? C_ACCENT : C_CHIP);
            if (ed) tg_ui_outline(ui, pill.x, pill.y, pill.w, pill.h, 12, 2, C_TEXT);
            draw_text_center(ui, audit, 0, TG_FONT_STRONG, pill, vals[i], ed ? C_ACCENT_INK : vcol);
            draw_text_left(ui, audit, 0, sel ? TG_FONT_STRONG : TG_FONT_BODY,
                           r.x + 24, r.y + (r.h - sh) / 2, pill.x - r.x - 40, r, labels[i], C_TEXT);
        } else {
            draw_text_right(ui, audit, 0, TG_FONT_STRONG, r.x + r.w - 24, r.y + (r.h - sh) / 2,
                            180, r, vals[i], vcol);
            draw_text_left(ui, audit, 0, sel ? TG_FONT_STRONG : TG_FONT_BODY,
                           r.x + 24, r.y + (r.h - sh) / 2, r.w - 220, r, labels[i],
                           (app->connected && !app->status.armed) ? C_TEXT : C_MUTED);
        }
    }
    (void)smh;
}

static void render_param_grid_tab(tg_ui *ui, const bf_app *app, bf_ui_audit *audit, int is_pid) {
    int tab = is_pid ? BF_TAB_PID : BF_TAB_RATES;
    int top = BF_CARD_Y + 218;
    int smh = tg_ui_line_height(ui, TG_FONT_SMALL);
    int sh  = tg_ui_line_height(ui, TG_FONT_STRONG);
    int mh  = tg_ui_line_height(ui, TG_FONT_MONO);
    int loaded = is_pid ? (app->connected && app->pid_edit.valid) : (app->connected && app->rc_edit.valid);
    int dirty  = is_pid ? app->pid_dirty : app->rc_dirty;

    /* Row 0: Interactive Active Profile selector (MSP_SELECT_SETTING, Profiles 1..3) + status badge */
    {
        rect_t r = { IX, top, IW, 46 };
        int sel = (app->sel[tab] == 0);
        int ed  = sel && app->editing;
        draw_row_shell(ui, r, sel, ed, 0);

        rect_t pchip = { r.x + 16, r.y + (r.h - 38) / 2, 108, 38 };
        tg_ui_rect(ui, pchip.x, pchip.y, pchip.w, pchip.h, 8, C_CHIP);
        draw_text_center(ui, audit, 0, TG_FONT_SMALL, pchip, "PROF",
                         (app->connected && !app->status.armed) ? C_ACCENT : C_MUTED);

        const char *badge = !app->connected ? "OFFLINE" : dirty ? "MODIFIED" : "SYNCED";
        uint32_t bcol = !app->connected ? C_MUTED : dirty ? C_AMBER : C_OK_GREEN;
        int bw = tg_ui_text_width(ui, TG_FONT_SMALL, badge) + 24;
        rect_t bp = { r.x + r.w - 16 - bw, r.y + (r.h - 38) / 2, bw, 38 };
        tg_ui_rect(ui, bp.x, bp.y, bp.w, bp.h, 10, C_CHIP);
        draw_text_center(ui, audit, 0, TG_FONT_SMALL, bp, badge, bcol);

        /* 3 profile pills [1] [2] [3] */
        int pcnt = is_pid ? MSP_PID_PROFILE_COUNT : MSP_RATE_PROFILE_COUNT;
        int pw = 46, ph = 38, pgap = 8;
        int total_pw = pcnt * pw + (pcnt - 1) * pgap;
        int px0 = bp.x - 16 - total_pw;
        int py0 = r.y + (r.h - ph) / 2;
        uint8_t active_idx = is_pid ? app->status.pid_profile : app->status.rate_profile;
        uint8_t shown_idx  = ed ? app->profile_edit_idx : active_idx;
        for (int k = 0; k < pcnt; k++) {
            rect_t pill = { px0 + k * (pw + pgap), py0, pw, ph };
            int is_on = app->connected && app->status.valid && ((uint8_t)k == shown_idx);
            uint32_t pbg = is_on ? (ed ? C_ACCENT : C_ACCENT_DEEP) : C_SURFACE;
            uint32_t pfg = is_on ? (ed ? C_ACCENT_INK : C_ACCENT) : C_MUTED;
            tg_ui_rect(ui, pill.x, pill.y, pill.w, pill.h, 10, pbg);
            if (is_on) tg_ui_outline(ui, pill.x, pill.y, pill.w, pill.h, 10, ed ? 2 : 1, ed ? C_TEXT : C_ACCENT);
            else tg_ui_outline(ui, pill.x, pill.y, pill.w, pill.h, 10, 1, 0x18ffffffu);
            char num[8];
            snprintf(num, sizeof num, "%d", k + 1);
            draw_text_center(ui, audit, 0, TG_FONT_SMALL, pill, num, pfg);
        }

        char htxt[128];
        if (!app->connected) {
            snprintf(htxt, sizeof htxt, TG_TR_FMT("%s · Connect FC over USB", "%s · 请通过 USB 连接飞控"),
                     tg_ui_tr(is_pid ? "PID Profile" : "Rate Profile"));
        } else if (is_pid) {
            snprintf(htxt, sizeof htxt, TG_TR_FMT("PID Profile · Roll / Pitch / Yaw (0..250)", "PID 配置档 · 横滚／俯仰／偏航（0..250）"));
        } else {
            snprintf(htxt, sizeof htxt, TG_TR_FMT("Rate Profile · %s rates", "速率配置档 · %s 速率"),
                     tg_ui_tr(msp_rates_type_name(app->rc_edit.rates_type)));
        }
        int lx = pchip.x + pchip.w + 18;
        draw_text_left(ui, audit, 0, TG_FONT_SMALL, lx, r.y + (r.h - smh) / 2,
                       px0 - lx - 16, r, htxt, sel ? C_TEXT : C_MUTED);
    }

    /* 9 parameter rows (rows 1..9: 3 axes x 3 params) */
    int ry = is_pid ? top + 56 : top + 52;
    int rh = is_pid ? 49 : 42;
    int rg = is_pid ? 5 : 3;
    for (int i = 0; i < 9; i++) {
        int axis = i / 3;
        int col  = i % 3;
        rect_t r = { IX, ry + i * (rh + rg), IW, rh };
        int sel = (app->sel[tab] == i + 1);
        int ed  = sel && app->editing;
        draw_row_shell(ui, r, sel, ed, 0);

        /* Axis chip */
        rect_t achip = { r.x + 16, r.y + (r.h - 38) / 2, 108, 38 };
        tg_ui_rect(ui, achip.x, achip.y, achip.w, achip.h, 8, C_CHIP);
        draw_text_center(ui, audit, 0, TG_FONT_SMALL, achip, AXIS_SHORT[axis], AXIS_COLOR[axis]);

        /* Parameter name */
        const char *pname = is_pid ? PID_PARAM_NAMES[col] : RATE_PARAM_NAMES[col];
        draw_text_left(ui, audit, 0, TG_FONT_SMALL, achip.x + achip.w + 18, r.y + (r.h - smh) / 2,
                       320, r, pname, sel ? C_TEXT : C_MUTED);

        /* Value + proportional bar */
        int val = 0, vmax = 250;
        char vbuf[32];
        if (loaded) {
            if (is_pid) {
                const uint8_t *p = col == 0 ? &app->pid_edit.p[axis]
                                 : col == 1 ? &app->pid_edit.i[axis] : &app->pid_edit.d[axis];
                val = *p;
                vmax = 250;
                snprintf(vbuf, sizeof vbuf, ed ? "‹ %3d ›" : "%3d", val);
            } else {
                const uint8_t *p = col == 0 ? &app->rc_edit.rc_rate[axis]
                                 : col == 1 ? &app->rc_edit.super_rate[axis] : &app->rc_edit.expo[axis];
                val = *p;
                vmax = col == 0 ? 255 : 100;
                snprintf(vbuf, sizeof vbuf, ed ? "‹ %d.%02d ›" : "%d.%02d", val / 100, val % 100);
            }
        } else {
            snprintf(vbuf, sizeof vbuf, "---");
        }

        int bar_w = 280;
        int bar_h = 10;
        int val_area = 180;
        int bar_x = r.x + r.w - 20 - val_area - 20 - bar_w;
        int bar_y = r.y + (r.h - bar_h) / 2;
        tg_ui_rect(ui, bar_x, bar_y, bar_w, bar_h, 5, C_BAR_TRACK);
        if (loaded && vmax > 0) {
            int fill = (val * bar_w) / vmax;
            if (fill > bar_w) fill = bar_w;
            if (fill > 0) tg_ui_rect(ui, bar_x, bar_y, fill, bar_h, 5, ed ? C_ACCENT : AXIS_COLOR[axis]);
        }

        draw_text_right(ui, audit, 0, TG_FONT_MONO, r.x + r.w - 20, r.y + (r.h - mh) / 2,
                        val_area, r, vbuf, ed ? C_ACCENT : sel ? C_TEXT : C_MUTED);
    }

    if (is_pid) {
        /* Rows 10 & 11: Side-by-side Apply PID and Save to EEPROM buttons */
        int ay = ry + 9 * (rh + rg) + 12;
        int bw_act = (IW - 16) / 2;
        const struct { int idx; const char *label; const char *tag; } pacts[2] = {
            { BF_PID_ROW_APPLY, "Apply PID",      "OK"   },
            { BF_PID_ROW_SAVE,  "Save to EEPROM", "SAVE" },
        };
        for (int j = 0; j < 2; j++) {
            rect_t r = { IX + j * (bw_act + 16), ay, bw_act, 62 };
            int sel = (app->sel[tab] == pacts[j].idx);
            draw_row_shell(ui, r, sel, 0, 0);
            if (j == 1 && dirty && !sel) tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 2, C_AMBER);
            uint32_t fg = (app->connected && !app->status.armed) ? C_TEXT : C_MUTED;
            uint32_t tc = (app->connected && !app->status.armed) ? (sel ? C_ACCENT : C_MUTED) : C_MUTED;
            draw_text_left(ui, audit, 0, sel ? TG_FONT_STRONG : TG_FONT_BODY,
                           r.x + 24, r.y + (r.h - sh) / 2, r.w - 150, r, pacts[j].label, fg);
            draw_text_right(ui, audit, 0, TG_FONT_STRONG, r.x + r.w - 24, r.y + (r.h - sh) / 2,
                            110, r, pacts[j].tag, tc);
        }
        return;
    }

    /* Rates tab: Throttle Limit block (rows 10 & 11) below Roll/Pitch/Yaw */
    int sep_y = ry + 9 * (rh + rg) + 3;
    tg_ui_rect(ui, IX, sep_y, IW, 1, 0, C_LINE);

    int ty = sep_y + 7;
    int trh = 44;
    int trg = 4;
    int has_tl = loaded && app->rc_edit.has_throttle_limit;
    int tl_active = has_tl && app->rc_edit.throttle_limit_type != MSP_THR_LIMIT_OFF;

    /* Row 10: Throttle Limit type (Off / Scale / Clip) */
    {
        rect_t r = { IX, ty, IW, trh };
        int sel = (app->sel[BF_TAB_RATES] == BF_RATES_ROW_THR_TYPE);
        int ed  = sel && app->editing;
        draw_row_shell(ui, r, sel, ed, 0);

        rect_t tchip = { r.x + 16, r.y + (r.h - 38) / 2, 108, 38 };
        tg_ui_rect(ui, tchip.x, tchip.y, tchip.w, tchip.h, 8, C_CHIP);
        draw_text_center(ui, audit, 0, TG_FONT_SMALL, tchip, "THR", tl_active ? C_OK_GREEN : C_MUTED);
        draw_text_left(ui, audit, 0, TG_FONT_SMALL, tchip.x + tchip.w + 18, r.y + (r.h - smh) / 2,
                       360, r, "Throttle Limit", sel ? C_TEXT : C_MUTED);

        char vbuf[32];
        if (has_tl) {
            const char *tname = msp_throttle_limit_name(app->rc_edit.throttle_limit_type);
            snprintf(vbuf, sizeof vbuf, ed ? "‹ %s ›" : "%s", tname);
        } else if (loaded) {
            snprintf(vbuf, sizeof vbuf, "N/A");
        } else {
            snprintf(vbuf, sizeof vbuf, "---");
        }
        uint32_t vcol = ed ? C_ACCENT : tl_active ? C_OK_GREEN : sel ? C_TEXT : C_MUTED;
        draw_text_right(ui, audit, 0, TG_FONT_MONO, r.x + r.w - 20, r.y + (r.h - mh) / 2,
                        240, r, vbuf, vcol);
    }

    /* Row 11: Limit Percent (1..100%, dimmed & inactive when Throttle Limit is Off) */
    {
        rect_t r = { IX, ty + trh + trg, IW, trh };
        int sel = (app->sel[BF_TAB_RATES] == BF_RATES_ROW_THR_PCT);
        int ed  = sel && app->editing;
        if (tl_active) {
            draw_row_shell(ui, r, sel, ed, 0);
        } else {
            tg_ui_rect(ui, r.x, r.y, r.w, r.h, 14, C_SURFACE);
            if (sel) {
                tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 2, C_MUTED);
                tg_ui_rect(ui, r.x + 2, r.y + 8, 5, r.h - 16, 3, C_MUTED);
            } else {
                tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 1, 0x10ffffffu);
            }
        }

        rect_t tchip = { r.x + 16, r.y + (r.h - 38) / 2, 108, 38 };
        tg_ui_rect(ui, tchip.x, tchip.y, tchip.w, tchip.h, 8, tl_active ? C_CHIP : C_CARD);
        draw_text_center(ui, audit, 0, TG_FONT_SMALL, tchip, "THR", tl_active ? C_OK_GREEN : C_MUTED);
        draw_text_left(ui, audit, 0, TG_FONT_SMALL, tchip.x + tchip.w + 18, r.y + (r.h - smh) / 2,
                       360, r, "Limit Percent", (tl_active && sel) ? C_TEXT : C_MUTED);

        int pct = has_tl ? (int)app->rc_edit.throttle_limit_percent : 0;
        char vbuf[32];
        if (has_tl) {
            snprintf(vbuf, sizeof vbuf, ed ? "‹ %3d%% ›" : "%3d%%", pct);
        } else if (loaded) {
            snprintf(vbuf, sizeof vbuf, "N/A");
        } else {
            snprintf(vbuf, sizeof vbuf, "---");
        }

        int bar_w = 280;
        int bar_h = 10;
        int val_area = 180;
        int bar_x = r.x + r.w - 20 - val_area - 20 - bar_w;
        int bar_y = r.y + (r.h - bar_h) / 2;
        tg_ui_rect(ui, bar_x, bar_y, bar_w, bar_h, 5, C_BAR_TRACK);
        if (has_tl) {
            int fill = (pct * bar_w) / MSP_THR_LIMIT_MAX_PCT;
            if (fill > bar_w) fill = bar_w;
            if (fill > 0) tg_ui_rect(ui, bar_x, bar_y, fill, bar_h, 5,
                                     ed ? C_ACCENT : tl_active ? C_OK_GREEN : C_CHIP);
        }
        uint32_t vcol = ed ? C_ACCENT : (tl_active && sel) ? C_TEXT : tl_active ? C_OK_GREEN : C_MUTED;
        draw_text_right(ui, audit, 0, TG_FONT_MONO, r.x + r.w - 20, r.y + (r.h - mh) / 2,
                        val_area, r, vbuf, vcol);
    }

    /* Rows 12 & 13: Side-by-side Apply Rates and Save to EEPROM buttons (zero scroll) */
    int ay = ty + 2 * trh + trg + 12;
    int bw_act = (IW - 16) / 2;
    const struct { int idx; const char *label; const char *tag; } racts[2] = {
        { BF_RATES_ROW_APPLY, "Apply Rates",    "OK"   },
        { BF_RATES_ROW_SAVE,  "Save to EEPROM", "SAVE" },
    };
    for (int j = 0; j < 2; j++) {
        rect_t r = { IX + j * (bw_act + 16), ay, bw_act, 58 };
        int sel = (app->sel[BF_TAB_RATES] == racts[j].idx);
        draw_row_shell(ui, r, sel, 0, 0);
        if (j == 1 && dirty && !sel) tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 2, C_AMBER);
        uint32_t fg = (app->connected && !app->status.armed) ? C_TEXT : C_MUTED;
        uint32_t tc = (app->connected && !app->status.armed) ? (sel ? C_ACCENT : C_MUTED) : C_MUTED;
        draw_text_left(ui, audit, 0, sel ? TG_FONT_STRONG : TG_FONT_BODY,
                       r.x + 24, r.y + (r.h - sh) / 2, r.w - 150, r, racts[j].label, fg);
        draw_text_right(ui, audit, 0, TG_FONT_STRONG, r.x + r.w - 24, r.y + (r.h - sh) / 2,
                        110, r, racts[j].tag, tc);
    }
}

static void render_battery_tab(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    int top = BF_CARD_Y + 218;
    int sh  = tg_ui_line_height(ui, TG_FONT_STRONG);
    int mh  = tg_ui_line_height(ui, TG_FONT_MONO);
    int loaded = app->connected && app->bat_edit.valid;

    /* Summary bar */
    rect_t sum = { IX, top, IW, 62 };
    tg_ui_rect(ui, sum.x, sum.y, sum.w, sum.h, 14, C_SURFACE);
    tg_ui_outline(ui, sum.x, sum.y, sum.w, sum.h, 14, 1, C_CARD_EDGE);
    char sum_txt[128];
    if (loaded) {
        snprintf(sum_txt, sizeof sum_txt, TG_TR_FMT("Cells: %u.%02u / %u.%02u / %u.%02u V · %u mAh · V:%s I:%s", "电芯：%u.%02u / %u.%02u / %u.%02u V · %u mAh · V:%s I:%s"),
                 (unsigned)(app->bat_edit.vbat_min_cell_cv / 100u),
                 (unsigned)(app->bat_edit.vbat_min_cell_cv % 100u),
                 (unsigned)(app->bat_edit.vbat_warn_cell_cv / 100u),
                 (unsigned)(app->bat_edit.vbat_warn_cell_cv % 100u),
                 (unsigned)(app->bat_edit.vbat_max_cell_cv / 100u),
                 (unsigned)(app->bat_edit.vbat_max_cell_cv % 100u),
                 (unsigned)app->bat_edit.capacity_mah,
                 msp_voltage_meter_source_name(app->bat_edit.voltage_meter_source),
                 msp_current_meter_source_name(app->bat_edit.current_meter_source));
    } else if (app->connected) {
        snprintf(sum_txt, sizeof sum_txt, "Battery configuration unavailable on this flight controller");
    } else {
        snprintf(sum_txt, sizeof sum_txt, "Connect FC over USB to read and edit Battery Config");
    }
    const char *badge = !app->connected ? "OFFLINE" : app->bat_dirty ? "MODIFIED" : "SYNCED";
    uint32_t bcol = !app->connected ? C_MUTED : app->bat_dirty ? C_AMBER : C_OK_GREEN;
    int bw = tg_ui_text_width(ui, TG_FONT_SMALL, badge) + 28;
    rect_t bp = { sum.x + sum.w - 16 - bw, sum.y + (sum.h - 38) / 2, bw, 38 };
    tg_ui_rect(ui, bp.x, bp.y, bp.w, bp.h, 19, C_CHIP);
    draw_text_center(ui, audit, 0, TG_FONT_SMALL, bp, badge, bcol);
    draw_text_left(ui, audit, 0, TG_FONT_MONO, sum.x + 20, sum.y + (sum.h - mh) / 2,
                   bp.x - sum.x - 36, sum, sum_txt, C_TEXT);

    char v_min[32], v_warn[32], v_max[32], v_cap[32];
    if (loaded) {
        snprintf(v_min, sizeof v_min, "‹ %u.%02u V ›",
                 (unsigned)(app->bat_edit.vbat_min_cell_cv / 100u),
                 (unsigned)(app->bat_edit.vbat_min_cell_cv % 100u));
        snprintf(v_warn, sizeof v_warn, "‹ %u.%02u V ›",
                 (unsigned)(app->bat_edit.vbat_warn_cell_cv / 100u),
                 (unsigned)(app->bat_edit.vbat_warn_cell_cv % 100u));
        snprintf(v_max, sizeof v_max, "‹ %u.%02u V ›",
                 (unsigned)(app->bat_edit.vbat_max_cell_cv / 100u),
                 (unsigned)(app->bat_edit.vbat_max_cell_cv % 100u));
        snprintf(v_cap, sizeof v_cap, "‹ %u mAh ›", (unsigned)app->bat_edit.capacity_mah);
    } else {
        snprintf(v_min, sizeof v_min, "-");
        snprintf(v_warn, sizeof v_warn, "-");
        snprintf(v_max, sizeof v_max, "-");
        snprintf(v_cap, sizeof v_cap, "-");
    }

    const char *labels[BF_BATTERY_ROWS] = {
        "Min Cell Voltage (Critical)",
        "Warning Cell Voltage",
        "Max Cell Voltage (Full)",
        "Battery Capacity (mAh)",
        "Apply Battery (MSP_SET_BATTERY_CONFIG)",
        "Save to EEPROM (MSP_EEPROM_WRITE)",
    };
    const char *vals[BF_BATTERY_ROWS] = { v_min, v_warn, v_max, v_cap, "OK", "SAVE" };

    int ry = top + 76;
    int rh = 78;
    int rg = 10;
    for (int i = 0; i < BF_BATTERY_ROWS; i++) {
        rect_t r = { IX, ry + i * (rh + rg), IW, rh };
        int sel = (app->sel[BF_TAB_BATTERY] == i);
        int ed  = sel && app->editing;
        int is_save = (i == BF_BAT_ROW_SAVE);
        draw_row_shell(ui, r, sel, ed, 0);
        if (is_save && app->bat_dirty && !sel)
            tg_ui_outline(ui, r.x, r.y, r.w, r.h, 14, 2, C_AMBER);

        uint32_t vcol = ed ? C_ACCENT : sel ? C_ACCENT : C_TEXT;
        if (i == BF_BAT_ROW_MIN_CELL && loaded && !ed) vcol = C_DANGER;
        else if (i == BF_BAT_ROW_WARN_CELL && loaded && !ed) vcol = C_AMBER;
        else if (i == BF_BAT_ROW_MAX_CELL && loaded && !ed) vcol = C_OK_GREEN;
        if (i >= BF_BAT_ROW_APPLY && (!app->connected || app->status.armed)) vcol = C_MUTED;

        int vw = tg_ui_text_width(ui, TG_FONT_STRONG, vals[i]);
        int val_max = 360;
        if (vw > val_max) vw = val_max;
        if (i < BF_BAT_ROW_APPLY) {
            rect_t pill = { r.x + r.w - 22 - (vw + 36), r.y + (r.h - 52) / 2, vw + 36, 52 };
            tg_ui_rect(ui, pill.x, pill.y, pill.w, pill.h, 12, ed ? C_ACCENT : C_CHIP);
            if (ed) tg_ui_outline(ui, pill.x, pill.y, pill.w, pill.h, 12, 2, C_TEXT);
            draw_text_center(ui, audit, 0, TG_FONT_STRONG, pill, vals[i], ed ? C_ACCENT_INK : vcol);
            draw_text_left(ui, audit, 0, sel ? TG_FONT_STRONG : TG_FONT_BODY,
                           r.x + 24, r.y + (r.h - sh) / 2, pill.x - r.x - 40, r, labels[i], C_TEXT);
        } else {
            draw_text_right(ui, audit, 0, TG_FONT_STRONG, r.x + r.w - 24, r.y + (r.h - sh) / 2,
                            180, r, vals[i], vcol);
            draw_text_left(ui, audit, 0, sel ? TG_FONT_STRONG : TG_FONT_BODY,
                           r.x + 24, r.y + (r.h - sh) / 2, r.w - 220, r, labels[i],
                           (app->connected && !app->status.armed) ? C_TEXT : C_MUTED);
        }
    }
}

static void render_actions_tab(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    int top = BF_CARD_Y + 218;
    int sh  = tg_ui_line_height(ui, TG_FONT_STRONG);
    int smh = tg_ui_line_height(ui, TG_FONT_SMALL);

    const struct {
        const char *title;
        const char *detail;
        const char *tag;
        int danger;
    } acts[BF_ACTIONS_ROWS] = {
        { "Save to EEPROM", "Persist active RAM configuration to FC flash (MSP_EEPROM_WRITE)", "CONFIRM", 0 },
        { "Calibrate Acc",  "Level accelerometer on a flat surface (MSP_ACC_CALIBRATION)",     "CALIB",   0 },
        { "Reboot FC",      "Restart Betaflight firmware cleanly (MSP_REBOOT)",                  "CONFIRM", 1 },
        { "Enter DFU",      "Reboot STM32 into ROM bootloader / DFU mode (MSP_REBOOT_ROM)",      "DFU",     1 },
    };

    int rh = 110;
    int rg = 12;
    for (int i = 0; i < BF_ACTIONS_ROWS; i++) {
        rect_t r = { IX, top + i * (rh + rg), IW, rh };
        int sel = (app->sel[BF_TAB_ACTIONS] == i);
        draw_row_shell(ui, r, sel, 0, acts[i].danger);
        uint32_t tcol = (!app->connected || app->status.armed)
            ? C_MUTED
            : (acts[i].danger ? C_DANGER : C_TEXT);
        uint32_t bcol = (!app->connected || app->status.armed)
            ? C_MUTED
            : (acts[i].danger ? C_DANGER : C_ACCENT);
        int tag_w = 180;
        draw_text_left(ui, audit, 0, TG_FONT_STRONG, r.x + 26, r.y + 12, r.w - tag_w - 52, r, acts[i].title, tcol);
        draw_text_left(ui, audit, 0, TG_FONT_SMALL,  r.x + 26, r.y + 62, r.w - tag_w - 52, r, acts[i].detail, C_MUTED);
        draw_text_right(ui, audit, 0, TG_FONT_STRONG, r.x + r.w - 26, r.y + (r.h - sh) / 2, tag_w, r, acts[i].tag, bcol);
    }

    /* Safety explanation panel */
    rect_t box = { IX, top + BF_ACTIONS_ROWS * (rh + rg) + 2, IW, 148 };
    tg_ui_rect(ui, box.x, box.y, box.w, box.h, 16, C_SURFACE);
    tg_ui_outline(ui, box.x, box.y, box.w, box.h, 16, 1, C_CARD_EDGE);
    draw_text_left(ui, audit, 0, TG_FONT_SMALL, box.x + 24, box.y + 16, box.w - 48, box,
                   "SAFETY INTERLOCK", C_ACCENT);
    draw_text_left(ui, audit, 0, TG_FONT_SMALL, box.x + 24, box.y + 56, box.w - 48, box,
                   "All SET_*, Profile, Calibrate, EEPROM, Reboot and DFU commands are blocked if ARMED.", C_TEXT);
    draw_text_left(ui, audit, 0, TG_FONT_SMALL, box.x + 24, box.y + 96, box.w - 48, box,
                   "Selecting any action opens a dedicated confirmation dialog before transmitting.", C_MUTED);
    (void)smh;
}

static void render_footer(tg_ui *ui, const bf_app *app, bf_ui_audit *audit, int layer) {
    int y = BF_CARD_Y + BF_CARD_H - 64;
    tg_ui_rect(ui, IX, y, IW, 1, 0, C_LINE);
    rect_t bar = { IX, y + 10, IW, 42 };
    int smh = tg_ui_line_height(ui, TG_FONT_SMALL);
    int row = app->sel[app->tab];
    int is_profile_row = (app->tab == BF_TAB_RATES && row == BF_RATES_ROW_PROFILE) ||
                         (app->tab == BF_TAB_PID && row == BF_PID_ROW_PROFILE);
    const char *hint = app->name_editing
        ? "NAME EDITOR: LEFT/RIGHT Position   ·   UP/DOWN Character   ·   OK Done   ·   BACK Cancel"
        : app->confirm_kind != BF_CONFIRM_NONE
            ? "LEFT/RIGHT Choose   ·   OK Confirm   ·   BACK Cancel"
            : app->editing
                ? (is_profile_row
                    ? "PROFILE: LEFT/RIGHT Select 1 - 3   ·   OK Switch Profile   ·   BACK Cancel"
                    : app->tab == BF_TAB_VTX
                        ? "EDITING: LEFT/RIGHT Change value   ·   OK Done   ·   BACK Cancel"
                        : (app->tab == BF_TAB_RATES && row == BF_RATES_ROW_THR_TYPE)
                            ? "EDITING: LEFT/RIGHT Off / Scale / Clip   ·   OK Done   ·   BACK Cancel"
                            : (app->tab == BF_TAB_RATES && row == BF_RATES_ROW_THR_PCT)
                                ? "EDITING: LEFT/RIGHT +/-1%   ·   UP/DOWN +/-5%   ·   OK Done   ·   BACK Cancel"
                                : (app->tab == BF_TAB_BATTERY && row == BF_BAT_ROW_CAPACITY)
                                    ? "EDITING: LEFT/RIGHT +/-10 mAh   ·   UP/DOWN +/-100 mAh   ·   OK Done   ·   BACK Cancel"
                                    : app->tab == BF_TAB_BATTERY
                                        ? (app->bat_edit.has_16bit_voltage
                                            ? "EDITING: LEFT/RIGHT +/-0.01 V   ·   UP/DOWN +/-0.10 V   ·   OK Done   ·   BACK Cancel"
                                            : "EDITING: LEFT/RIGHT +/-0.10 V   ·   OK Done   ·   BACK Cancel")
                                        : "EDITING: LEFT/RIGHT +/-1   ·   UP/DOWN +/-10   ·   OK Done   ·   BACK Cancel")
                : "LEFT/RIGHT Tabs   ·   UP/DOWN Row   ·   OK Edit / Apply   ·   BACK Exit";
    int accent = app->editing || app->name_editing || app->confirm_kind != BF_CONFIRM_NONE;
    draw_text_left(ui, audit, layer, TG_FONT_SMALL, bar.x, bar.y + (bar.h - smh) / 2, bar.w, bar,
                   hint, accent ? C_ACCENT : C_MUTED);
}

static void render_name_modal(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    if (!app->name_editing) return;
    tg_ui_rect(ui, BF_CARD_X, BF_CARD_Y, BF_CARD_W, BF_CARD_H, 36, C_SCRIM);

    int mw = 960, mh = 420;
    rect_t m = { BF_CARD_X + (BF_CARD_W - mw) / 2, BF_CARD_Y + (BF_CARD_H - mh) / 2, mw, mh };
    tg_ui_rect(ui, m.x, m.y, m.w, m.h, 28, C_CARD);
    tg_ui_outline(ui, m.x, m.y, m.w, m.h, 28, 2, C_ACCENT);

    draw_text_left(ui, audit, 1, TG_FONT_STRONG, m.x + 36, m.y + 28, m.w - 72, m,
                   "Edit Pilot / Craft Name", C_TEXT);
    draw_text_left(ui, audit, 1, TG_FONT_SMALL, m.x + 36, m.y + 84, m.w - 72, m,
                   "Up to 16 ASCII characters (MSP_SET_NAME) · trailing spaces trimmed on OK", C_MUTED);

    /* 16 character slots */
    int cw = 52, ch = 64, cgap = 3;
    int total_w = MSP_NAME_MAX_LEN * cw + (MSP_NAME_MAX_LEN - 1) * cgap;
    int sx = m.x + (m.w - total_w) / 2;
    int cy = m.y + 152;
    int sh = tg_ui_line_height(ui, TG_FONT_STRONG);

    for (int i = 0; i < MSP_NAME_MAX_LEN; i++) {
        rect_t cell = { sx + i * (cw + cgap), cy, cw, ch };
        int cur = (i == app->name_cursor);
        tg_ui_rect(ui, cell.x, cell.y, cell.w, cell.h, 10, cur ? C_ACCENT : C_TILE);
        tg_ui_outline(ui, cell.x, cell.y, cell.w, cell.h, 10, cur ? 3 : 1, cur ? C_TEXT : C_CARD_EDGE);

        char chs[2] = { app->name_buf[i] ? app->name_buf[i] : ' ', 0 };
        if (chs[0] != ' ') {
            int gw = tg_ui_text_width(ui, TG_FONT_STRONG, chs);
            int gx = cell.x + (cell.w - gw) / 2;
            int gy = cell.y + (cell.h - sh) / 2;
            draw_text_left(ui, audit, 1, TG_FONT_STRONG, gx, gy, cell.w - 4, cell,
                           chs, cur ? C_ACCENT_INK : C_TEXT);
        } else if (cur) {
            /* Subtle underscore marker for active space slot */
            tg_ui_rect(ui, cell.x + 14, cell.y + cell.h - 14, cell.w - 28, 4, 2, C_ACCENT_INK);
        }

        if (cur) {
            /* Drawn up/down triangles above and below the active slot */
            int mid = cell.x + cell.w / 2;
            for (int k = 0; k < 7; k++) {
                tg_ui_rect(ui, mid - k, cell.y - 16 + k, 2 * k + 1, 2, 0, C_ACCENT);
                tg_ui_rect(ui, mid - k, cell.y + cell.h + 15 - k, 2 * k + 1, 2, 0, C_ACCENT);
            }
        }
    }

    char preview_raw[MSP_NAME_MAX_LEN + 1];
    name_editor_trimmed(app->name_buf, preview_raw);
    char preview[64], pos_txt[32];
    if (preview_raw[0]) snprintf(preview, sizeof preview, TG_TR_FMT("Preview: \"%s\"", "预览：“%s”"), preview_raw);
    else snprintf(preview, sizeof preview, TG_TR_FMT("Preview: (empty)", "预览：（空）"));
    snprintf(pos_txt, sizeof pos_txt, TG_TR_FMT("Pos %d / %d", "位置 %d / %d"), app->name_cursor + 1, MSP_NAME_MAX_LEN);

    int py = m.y + 264;
    draw_text_left(ui, audit, 1, TG_FONT_MONO, m.x + 36, py, m.w - 260, m, preview, C_TEXT);
    draw_text_right(ui, audit, 1, TG_FONT_MONO, m.x + m.w - 36, py, 200, m, pos_txt, C_ACCENT);

    tg_ui_rect(ui, m.x + 36, m.y + 322, m.w - 72, 1, 0, C_LINE);
    draw_text_left(ui, audit, 1, TG_FONT_SMALL, m.x + 36, m.y + 344, m.w - 72, m,
                   "Press OK to accept locally, then Save Name on Status to write EEPROM.", C_MUTED);
}

static void render_confirm_modal(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    if (app->confirm_kind == BF_CONFIRM_NONE) return;
    tg_ui_rect(ui, BF_CARD_X, BF_CARD_Y, BF_CARD_W, BF_CARD_H, 36, C_SCRIM);

    int mw = 840, mh = 380;
    rect_t m = { BF_CARD_X + (BF_CARD_W - mw) / 2, BF_CARD_Y + (BF_CARD_H - mh) / 2, mw, mh };
    int danger = app->confirm_kind == BF_CONFIRM_REBOOT || app->confirm_kind == BF_CONFIRM_DFU;
    tg_ui_rect(ui, m.x, m.y, m.w, m.h, 28, C_CARD);
    tg_ui_outline(ui, m.x, m.y, m.w, m.h, 28, 2, danger ? C_DANGER : C_ACCENT);

    const char *title = "Confirm Action";
    const char *line1 = "";
    const char *line2 = "";
    const char *ok_lbl = "Confirm";
    if (app->confirm_kind == BF_CONFIRM_EEPROM) {
        title  = "Save to EEPROM?";
        line1  = "Write current Betaflight RAM configuration to FC flash.";
        line2  = "Keep props off and ensure the aircraft remains disarmed.";
        ok_lbl = "Save EEPROM";
    } else if (app->confirm_kind == BF_CONFIRM_ACC_CALIB) {
        title  = "Calibrate Accelerometer?";
        line1  = "Place quad on a flat, level surface and keep it completely still.";
        line2  = "Sends MSP_ACC_CALIBRATION (205). Blocked if ARMED.";
        ok_lbl = "Calibrate";
    } else if (app->confirm_kind == BF_CONFIRM_REBOOT) {
        title  = "Reboot Flight Controller?";
        line1  = "Send MSP_REBOOT to restart Betaflight firmware now.";
        line2  = "USB connection will drop and reconnect automatically.";
        ok_lbl = "Reboot FC";
    } else if (app->confirm_kind == BF_CONFIRM_DFU) {
        title  = "Enter STM32 DFU Mode?";
        line1  = "Reboot FC into ROM bootloader (DFU) for flashing.";
        line2  = "Power-cycle FC to leave DFU if you do not flash.";
        ok_lbl = "Enter DFU";
    }

    draw_text_left(ui, audit, 1, TG_FONT_STRONG, m.x + 36, m.y + 32, m.w - 72, m, title, danger ? C_DANGER : C_TEXT);
    draw_text_left(ui, audit, 1, TG_FONT_SMALL,  m.x + 36, m.y + 104, m.w - 72, m, line1, C_TEXT);
    draw_text_left(ui, audit, 1, TG_FONT_SMALL,  m.x + 36, m.y + 150, m.w - 72, m, line2, C_MUTED);

    int bw = (m.w - 3 * 36) / 2;
    int bh = 78;
    int by = m.y + m.h - 36 - bh;
    rect_t b_ok  = { m.x + 36, by, bw, bh };
    rect_t b_can = { m.x + 36 + bw + 36, by, bw, bh };

    /* Left button: Confirm */
    int ok_sel = (app->confirm_focus == 0);
    uint32_t ok_edge = danger ? C_DANGER : C_ACCENT;
    if (ok_sel) tg_ui_rect(ui, b_ok.x, b_ok.y, b_ok.w, b_ok.h, bh / 2, ok_edge);
    tg_ui_outline(ui, b_ok.x, b_ok.y, b_ok.w, b_ok.h, bh / 2, ok_sel ? 3 : 2, ok_edge);
    draw_text_center(ui, audit, 1, TG_FONT_STRONG, b_ok, ok_lbl,
                     ok_sel ? (danger ? 0xffffffffu : C_ACCENT_INK) : ok_edge);

    /* Right button: Cancel */
    int can_sel = (app->confirm_focus == 1);
    if (can_sel) tg_ui_rect(ui, b_can.x, b_can.y, b_can.w, b_can.h, bh / 2, C_ACCENT_DEEP);
    tg_ui_outline(ui, b_can.x, b_can.y, b_can.w, b_can.h, bh / 2, can_sel ? 3 : 2, can_sel ? C_ACCENT : C_MUTED);
    draw_text_center(ui, audit, 1, TG_FONT_STRONG, b_can, "Cancel", can_sel ? C_ACCENT : C_TEXT);
}

void bf_ui_render(tg_ui *ui, const bf_app *app, bf_ui_audit *audit) {
    if (!ui || !app) return;
    if (audit) memset(audit, 0, sizeof *audit);

    uint32_t *px = tg_ui_pixels(ui);
    if (px) memset(px, 0, (size_t)TG_UI_W * (size_t)TG_UI_H * 4u);

    tg_ui_rect(ui, BF_CARD_X, BF_CARD_Y, BF_CARD_W, BF_CARD_H, 36, C_CARD);
    tg_ui_outline(ui, BF_CARD_X, BF_CARD_Y, BF_CARD_W, BF_CARD_H, 36, 2, C_CARD_EDGE);

    render_header(ui, app, audit);
    render_tabs(ui, app, audit);
    render_banner(ui, app, audit);

    switch (app->tab) {
    case BF_TAB_STATUS:  render_status_tab(ui, app, audit); break;
    case BF_TAB_VTX:     render_vtx_tab(ui, app, audit); break;
    case BF_TAB_RATES:   render_param_grid_tab(ui, app, audit, 0); break;
    case BF_TAB_PID:     render_param_grid_tab(ui, app, audit, 1); break;
    case BF_TAB_BATTERY: render_battery_tab(ui, app, audit); break;
    case BF_TAB_ACTIONS: render_actions_tab(ui, app, audit); break;
    default: break;
    }

    if (app->name_editing) {
        render_name_modal(ui, app, audit);
        render_footer(ui, app, audit, 1);
    } else if (app->confirm_kind != BF_CONFIRM_NONE) {
        render_confirm_modal(ui, app, audit);
        render_footer(ui, app, audit, 1);
    } else {
        render_footer(ui, app, audit, 0);
    }
}
