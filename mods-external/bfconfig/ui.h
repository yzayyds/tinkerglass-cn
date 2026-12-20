/*
 * ui.h — Native tg_ui screens, 5-way joystick state machine, and font-metric layout audit.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef BFCONFIG_UI_H
#define BFCONFIG_UI_H

#include <stdint.h>

#include "msp.h"
#include "tg_ui.h"

/* Popup card geometry matching core.display's POP_X/Y/W/H (1240x940 centered on 1920x1080). */
#define BF_CARD_X 340
#define BF_CARD_Y 70
#define BF_CARD_W 1240
#define BF_CARD_H 940

#define BF_MAX_CONSEC_TIMEOUTS 3
#define BF_POLL_INTERVAL_MS    600
#define BF_TELEM_TIMEOUT_MS    150
#define BF_RECONNECT_MS        500
#define BF_NOTICE_TTL_MS       3500

enum bf_tab {
    BF_TAB_STATUS  = 0,
    BF_TAB_VTX     = 1,
    BF_TAB_RATES   = 2,
    BF_TAB_PID     = 3,
    BF_TAB_BATTERY = 4,
    BF_TAB_ACTIONS = 5,
    BF_TAB_COUNT   = 6,
};

enum bf_confirm_kind {
    BF_CONFIRM_NONE      = 0,
    BF_CONFIRM_EEPROM    = 1,
    BF_CONFIRM_ACC_CALIB = 2,
    BF_CONFIRM_REBOOT    = 3,
    BF_CONFIRM_DFU       = 4,
};

/* Row counts per tab. */
#define BF_STATUS_ROWS  4
#define BF_VTX_ROWS     6
#define BF_RATES_ROWS   14
#define BF_PID_ROWS     12
#define BF_BATTERY_ROWS 6
#define BF_ACTIONS_ROWS 4

/* Row indices on the Status tab. */
#define BF_STATUS_ROW_NAME         0
#define BF_STATUS_ROW_SAVE         1
#define BF_STATUS_ROW_AUTO_REFRESH 2
#define BF_STATUS_ROW_REFRESH      3

/* Row indices on the Rates tab (1..9 are Roll/Pitch/Yaw RC Rate, Super Rate, Expo). */
#define BF_RATES_ROW_PROFILE  0
#define BF_RATES_ROW_THR_TYPE 10
#define BF_RATES_ROW_THR_PCT  11
#define BF_RATES_ROW_APPLY    12
#define BF_RATES_ROW_SAVE     13

/* Row indices on the PID tab (1..9 are Roll/Pitch/Yaw P, I, D). */
#define BF_PID_ROW_PROFILE 0
#define BF_PID_ROW_APPLY   10
#define BF_PID_ROW_SAVE    11

/* Row indices on the Battery tab. */
#define BF_BAT_ROW_MIN_CELL  0
#define BF_BAT_ROW_WARN_CELL 1
#define BF_BAT_ROW_MAX_CELL  2
#define BF_BAT_ROW_CAPACITY  3
#define BF_BAT_ROW_APPLY     4
#define BF_BAT_ROW_SAVE      5

/* Row indices on the Actions tab. */
#define BF_ACTIONS_ROW_EEPROM    0
#define BF_ACTIONS_ROW_ACC_CALIB 1
#define BF_ACTIONS_ROW_REBOOT    2
#define BF_ACTIONS_ROW_DFU       3

typedef struct {
    msp_conn msp;
    int connected;
    uint32_t session_id;

    msp_fc_info fc;
    msp_status_info status;
    msp_analog_info analog;

    char name_live[MSP_NAME_MAX_LEN + 1];
    char name_edit[MSP_NAME_MAX_LEN + 1];
    int name_valid;
    int name_dirty;
    int name_editing;
    int name_cursor;
    char name_buf[MSP_NAME_MAX_LEN + 1]; /* fixed 16-slot scratch buffer while modal is open */

    msp_vtx_config vtx_live;
    msp_vtx_config vtx_edit;
    int vtx_dirty;

    msp_rc_tuning rc_live;
    msp_rc_tuning rc_edit;
    int rc_dirty;

    msp_pid_config pid_live;
    msp_pid_config pid_edit;
    int pid_dirty;

    msp_battery_config bat_live;
    msp_battery_config bat_edit;
    int bat_dirty;

    int tab;
    int sel[BF_TAB_COUNT];
    int editing;
    int edit_orig;
    uint8_t profile_edit_idx;

    int confirm_kind;
    int confirm_focus; /* 0 = Confirm, 1 = Cancel */
    int acc_calib_pending;

    char notice[128];
    int notice_failed;
    uint32_t notice_session;
    int64_t notice_until_ms;

    int auto_refresh;   /* 1 = On (default); persists for the session across reconnects */
    int popup_hidden;   /* 1 = popup hidden / not presented -> auto-refresh paused */
    int msp_write_busy; /* 1 = MSP write in progress -> auto-refresh paused */

    int64_t last_poll_ms;
    int64_t last_reconnect_ms;
    int quit;
} bf_app;

/* Font-metric bounding box audit for overlap/clipping verification in host tests. */
#define BF_UI_MAX_BOXES 128

typedef struct {
    int x, y, w, h;
    int clip_x, clip_y, clip_w, clip_h;
    int font;
    int layer;      /* 0 = base card, 1 = modal overlay */
    int truncated;
    char text[96];
} bf_ui_box;

typedef struct {
    bf_ui_box boxes[BF_UI_MAX_BOXES];
    int count;
    int overflow;
} bf_ui_audit;

void bf_app_init(bf_app *app);
void bf_app_shutdown(bf_app *app);
void bf_app_set_notice(bf_app *app, const char *msg, int failed, int64_t now_ms);
void bf_app_mark_disconnected(bf_app *app, const char *reason, int64_t now_ms);

/* Connection and telemetry sync. Returns 1 if UI state changed, 0 otherwise. */
int bf_app_auto_refresh_active(const bf_app *app);
int bf_app_try_connect(bf_app *app, int64_t now_ms);
int bf_app_sync_all(bf_app *app, int64_t now_ms);
int bf_app_run_pending(bf_app *app, int64_t now_ms);
int bf_app_poll(bf_app *app, int64_t now_ms);

/* Handle a 5-way joystick / Back / Exit key. Returns 1 if screen should redraw. */
int bf_ui_handle_key(bf_app *app, int key, int64_t now_ms);

/* Render the full BF Configurator popup card onto ui's canvas. Optional audit captures every text box. */
void bf_ui_render(tg_ui *ui, const bf_app *app, bf_ui_audit *audit);

#endif
