/*
 * bfconfig_test_driver.c — Host C test suite for bfconfig:
 *   1. MSP v1 framing, bounds, corrupted packets, resync, timeout & stale frame handling
 *   2. Armed-state safety barrier (MSP_STATUS_EX and MSP_STATUS fallback)
 *   3. End-to-end read -> modify -> SET -> EEPROM_WRITE -> reboot persistence (VTX, Rates, PID)
 *   4. Cable disconnect detection & automatic reconnect recovery over real PTY
 *   5. 5-way joystick UI state machine & confirmation dialogs
 *   6. Real tg_ui font-metric zero-overlap & bounds verification across all tabs & states
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../msp.h"
#include "../ui.h"
#include "mock_fc.h"
#include "tg_ui.h"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

/* ---- 1. Pure MSP v1 framing, bounds & corruption tests ------------------- */

static void test_msp_parser_valid_and_bounds(void) {
    uint8_t buf[MSP_FRAME_MAX];

    /* 0-byte payload frame */
    int n = msp_encode_frame(MSP_DIR_REQUEST, MSP_API_VERSION, NULL, 0, buf, sizeof buf);
    CHECK(n == 6);
    CHECK(buf[0] == '$' && buf[1] == 'M' && buf[2] == '<' && buf[3] == 0 && buf[4] == MSP_API_VERSION && buf[5] == MSP_API_VERSION);

    /* Buffer too small rejected */
    CHECK(msp_encode_frame(MSP_DIR_REQUEST, MSP_API_VERSION, NULL, 0, buf, 5) == MSP_ERR_ARGS);
    /* Invalid direction rejected */
    CHECK(msp_encode_frame('?', MSP_API_VERSION, NULL, 0, buf, sizeof buf) == MSP_ERR_ARGS);
    /* NULL payload with len > 0 rejected */
    CHECK(msp_encode_frame(MSP_DIR_REQUEST, MSP_SET_PID, NULL, 9, buf, sizeof buf) == MSP_ERR_ARGS);

    /* Maximum 255-byte payload encode & parse roundtrip */
    uint8_t big[MSP_MAX_PAYLOAD];
    for (int i = 0; i < MSP_MAX_PAYLOAD; i++) big[i] = (uint8_t)((i * 37 + 13) & 0xff);
    n = msp_encode_frame(MSP_DIR_RESPONSE, 99, big, MSP_MAX_PAYLOAD, buf, sizeof buf);
    CHECK(n == MSP_FRAME_MAX);

    msp_parser p;
    msp_frame out;
    msp_parser_init(&p);
    int got = 0;
    for (int i = 0; i < n; i++) {
        int r = msp_parser_feed(&p, buf[i], &out);
        if (i < n - 1) CHECK(r == MSP_PARSE_NEED_MORE);
        else { CHECK(r == MSP_PARSE_FRAME); got = 1; }
    }
    CHECK(got == 1);
    CHECK(out.dir == MSP_DIR_RESPONSE && out.cmd == 99 && out.len == MSP_MAX_PAYLOAD);
    CHECK(memcmp(out.payload, big, MSP_MAX_PAYLOAD) == 0);

    /* Malformed short payload decoders reject cleanly */
    msp_fc_info info;
    msp_status_info st;
    msp_analog_info an;
    msp_vtx_config vtx;
    msp_rc_tuning rc;
    msp_pid_config pid;
    uint8_t tiny[4] = { 1, 2, 3, 4 };
    CHECK(msp_decode_api_version(tiny, 2, &info) == MSP_ERR_PROTO);
    CHECK(msp_decode_fc_variant(tiny, 3, &info) == MSP_ERR_PROTO);
    CHECK(msp_decode_fc_version(tiny, 2, &info) == MSP_ERR_PROTO);
    CHECK(msp_decode_board_info(tiny, 3, &info) == MSP_ERR_PROTO);
    CHECK(msp_decode_status(MSP_STATUS_EX, tiny, 4, &st) == MSP_ERR_PROTO);
    CHECK(msp_decode_analog(tiny, 4, &an) == MSP_ERR_PROTO);
    CHECK(msp_decode_vtx_config(tiny, 4, &vtx) == MSP_ERR_PROTO);
    CHECK(msp_decode_rc_tuning(tiny, 4, &rc) == MSP_ERR_PROTO);
    CHECK(msp_decode_pid(tiny, 4, &pid) == MSP_ERR_PROTO);

    /* Board info with crafted oversized target_name_len does not read out of bounds */
    uint8_t crafted_board[10] = { 'S', '4', '0', '5', 1, 0, 2, 0, 200, 'A' };
    memset(&info, 0, sizeof info);
    CHECK(msp_decode_board_info(crafted_board, sizeof crafted_board, &info) == MSP_OK);
    CHECK(strcmp(info.board_id, "S405") == 0);
    CHECK(info.target_name[0] == 0); /* oversized target_name_len safely ignored */

    /* Status with oversized extra_fm_bytes does not read out of bounds */
    uint8_t crafted_status[18];
    memset(crafted_status, 0, sizeof crafted_status);
    crafted_status[6] = 1;  /* ARMED bit */
    crafted_status[15] = 99; /* extra_fm_bytes exceeding payload */
    CHECK(msp_decode_status(MSP_STATUS_EX, crafted_status, sizeof crafted_status, &st) == MSP_OK);
    CHECK(st.armed == 1 && st.has_extended == 0);

    /* RC tuning throttle limit decode/encode bounds (legacy 14-byte vs API 1.42+ 24-byte) */
    uint8_t rc14[14] = { 100, 10, 70, 70, 65, 35, 50, 20, 0x46, 0x05, 5, 100, 100, 10 };
    CHECK(msp_decode_rc_tuning(rc14, sizeof rc14, &rc) == MSP_OK);
    CHECK(rc.has_throttle_limit == 0 && rc.throttle_limit_type == MSP_THR_LIMIT_OFF && rc.throttle_limit_percent == 100);

    uint8_t rc24[24];
    memset(rc24, 0, sizeof rc24);
    memcpy(rc24, rc14, sizeof rc14);
    rc24[14] = 99; /* invalid type -> clamped to Off */
    rc24[15] = 0;  /* invalid 0% -> clamped to 1% */
    CHECK(msp_decode_rc_tuning(rc24, sizeof rc24, &rc) == MSP_OK);
    CHECK(rc.has_throttle_limit == 1 && rc.throttle_limit_type == MSP_THR_LIMIT_OFF && rc.throttle_limit_percent == 1);

    uint8_t enc_rc[32];
    rc.throttle_limit_type = 3; /* invalid */
    CHECK(msp_encode_set_rc_tuning(&rc, enc_rc, sizeof enc_rc) == MSP_ERR_ARGS);
    rc.throttle_limit_type = MSP_THR_LIMIT_SCALE;
    rc.throttle_limit_percent = 0; /* invalid */
    CHECK(msp_encode_set_rc_tuning(&rc, enc_rc, sizeof enc_rc) == MSP_ERR_ARGS);
    rc.throttle_limit_percent = 101; /* invalid */
    CHECK(msp_encode_set_rc_tuning(&rc, enc_rc, sizeof enc_rc) == MSP_ERR_ARGS);
    rc.throttle_limit_percent = 80;
    CHECK(msp_encode_set_rc_tuning(&rc, enc_rc, sizeof enc_rc) == 24);
    CHECK(enc_rc[14] == MSP_THR_LIMIT_SCALE && enc_rc[15] == 80);

    /* MSP_NAME / MSP_SET_NAME codec bounds */
    char nbuf[MSP_NAME_MAX_LEN + 1];
    uint8_t enc_name[MSP_NAME_MAX_LEN];
    CHECK(msp_decode_name(NULL, 0, nbuf, sizeof nbuf) == MSP_OK && nbuf[0] == 0);
    const uint8_t padded[] = "ALTAIR   ";
    CHECK(msp_decode_name(padded, 9, nbuf, sizeof nbuf) == MSP_OK && strcmp(nbuf, "ALTAIR") == 0);
    const uint8_t over16[] = "ABCDEFGHIJKLMNOPQRST";
    CHECK(msp_decode_name(over16, 20, nbuf, sizeof nbuf) == MSP_OK && strcmp(nbuf, "ABCDEFGHIJKLMNOP") == 0);
    CHECK(msp_encode_set_name("ALTAIR", enc_name, sizeof enc_name) == 6);
    CHECK(msp_encode_set_name("", enc_name, sizeof enc_name) == 0);
    CHECK(msp_encode_set_name("0123456789ABCDEFG", enc_name, sizeof enc_name) == MSP_ERR_ARGS); /* 17 chars */
    CHECK(msp_encode_set_name("BAD\nNAME", enc_name, sizeof enc_name) == MSP_ERR_ARGS);
    CHECK(msp_name_step_char(' ', 1) == 'A' && msp_name_step_char('A', -1) == ' ');

    /* MSP_BATTERY_CONFIG / MSP_SET_BATTERY_CONFIG codec bounds (legacy 7-byte & API 1.41+ 13/15-byte) */
    msp_battery_config bat;
    uint8_t enc_bat[32];
    CHECK(msp_decode_battery_config(tiny, 4, &bat) == MSP_ERR_PROTO);

    uint8_t bat7[7] = { 33, 43, 35, 0x14, 0x05, 1, 2 }; /* 1300 mAh = 0x0514, V=ADC, I=Virtual */
    CHECK(msp_decode_battery_config(bat7, sizeof bat7, &bat) == MSP_OK);
    CHECK(bat.has_16bit_voltage == 0 && bat.vbat_min_cell_cv == 330 && bat.vbat_max_cell_cv == 430 &&
          bat.vbat_warn_cell_cv == 350 && bat.capacity_mah == 1300 &&
          bat.voltage_meter_source == 1 && bat.current_meter_source == 2);
    CHECK(msp_encode_set_battery_config(&bat, enc_bat, sizeof enc_bat) == 7);
    CHECK(enc_bat[0] == 33 && enc_bat[1] == 43 && enc_bat[2] == 35 && enc_bat[5] == 1 && enc_bat[6] == 2);

    uint8_t bat15[15] = {
        33, 43, 35, 0x14, 0x05, 1, 3,
        0x45, 0x01, /* 325 = 3.25 V min */
        0xb3, 0x01, /* 435 = 4.35 V max */
        0x5c, 0x01, /* 348 = 3.48 V warn */
        0xaa, 0x55  /* trailing future-API sentinel bytes */
    };
    CHECK(msp_decode_battery_config(bat15, sizeof bat15, &bat) == MSP_OK);
    CHECK(bat.has_16bit_voltage == 1 && bat.vbat_min_cell_cv == 325 && bat.vbat_max_cell_cv == 435 &&
          bat.vbat_warn_cell_cv == 348 && bat.voltage_meter_source == 1 && bat.current_meter_source == 3);
    bat.capacity_mah = 1550;
    CHECK(msp_encode_set_battery_config(&bat, enc_bat, sizeof enc_bat) == 15);
    CHECK(enc_bat[0] == 33 && enc_bat[1] == 44 && enc_bat[2] == 35); /* rounded decivolts */
    CHECK(enc_bat[5] == 1 && enc_bat[6] == 3 && enc_bat[13] == 0xaa && enc_bat[14] == 0x55);
    bat.vbat_min_cell_cv = 99;
    CHECK(msp_encode_set_battery_config(&bat, enc_bat, sizeof enc_bat) == MSP_ERR_ARGS);
    bat.vbat_min_cell_cv = 501;
    CHECK(msp_encode_set_battery_config(&bat, enc_bat, sizeof enc_bat) == MSP_ERR_ARGS);

    /* MSP_SELECT_SETTING encoding & bounds + write-command classification */
    uint8_t sel_b = 0;
    CHECK(msp_encode_select_setting(0, 0, &sel_b) == 1 && sel_b == 0);
    CHECK(msp_encode_select_setting(0, 2, &sel_b) == 1 && sel_b == 2);
    CHECK(msp_encode_select_setting(0, 3, &sel_b) == MSP_ERR_ARGS);
    CHECK(msp_encode_select_setting(1, 0, &sel_b) == 1 && sel_b == 0x80);
    CHECK(msp_encode_select_setting(1, 2, &sel_b) == 1 && sel_b == 0x82);
    CHECK(msp_encode_select_setting(1, 3, &sel_b) == MSP_ERR_ARGS);
    CHECK(msp_is_write_cmd(MSP_SET_BATTERY_CONFIG) == 1);
    CHECK(msp_is_write_cmd(MSP_ACC_CALIBRATION) == 1);
    CHECK(msp_is_write_cmd(MSP_SELECT_SETTING) == 1);
    CHECK(msp_is_write_cmd(MSP_BATTERY_CONFIG) == 0);

    printf("  [ok] msp parser valid & bounds\n");
}

static void test_msp_parser_corrupted_and_resync(void) {
    msp_parser p;
    msp_frame out;
    msp_parser_init(&p);

    /* Garbage + double dollar + invalid dir + valid frame */
    uint8_t valid[MSP_FRAME_MAX];
    uint8_t pay[3] = { 4, 5, 1 };
    int vlen = msp_encode_frame(MSP_DIR_RESPONSE, MSP_FC_VERSION, pay, 3, valid, sizeof valid);
    CHECK(vlen == 9);

    const uint8_t noise[] = { 0x00, 0xff, '$', 'X', '$', '$', 'M', '?', '$' };
    for (size_t i = 0; i < sizeof noise; i++) {
        CHECK(msp_parser_feed(&p, noise[i], &out) == MSP_PARSE_NEED_MORE);
    }
    /* Note: last byte of noise was '$', followed by valid starting with '$' -> tests '$$' resync! */
    int got = 0;
    for (int i = 0; i < vlen; i++) {
        int r = msp_parser_feed(&p, valid[i], &out);
        if (r == MSP_PARSE_FRAME) got = 1;
    }
    CHECK(got == 1 && out.cmd == MSP_FC_VERSION && out.len == 3 && out.payload[0] == 4 && out.payload[1] == 5);

    /* Corrupted CRC followed immediately by a valid frame starting with '$' */
    uint8_t bad[MSP_FRAME_MAX];
    memcpy(bad, valid, (size_t)vlen);
    bad[vlen - 1] ^= 0x01;
    int bad_seen = 0;
    for (int i = 0; i < vlen; i++) {
        int r = msp_parser_feed(&p, bad[i], &out);
        if (r == MSP_PARSE_BAD_CRC) bad_seen = 1;
    }
    CHECK(bad_seen == 1);

    /* Now feed a valid frame directly after bad CRC */
    got = 0;
    for (int i = 0; i < vlen; i++) {
        if (msp_parser_feed(&p, valid[i], &out) == MSP_PARSE_FRAME) got = 1;
    }
    CHECK(got == 1 && out.cmd == MSP_FC_VERSION);

    /* Live transport test over socketpair with fault injections */
    mock_fc fc;
    mock_fc_init(&fc);
    int cfd = -1;
    CHECK(mock_fc_start_socketpair(&fc, &cfd) == 0);

    msp_conn conn;
    msp_conn_init(&conn);
    conn.timeout_ms = 200;
    CHECK(msp_conn_attach_fd(&conn, cfd, "socketpair") == MSP_OK);

    /* Inject garbage + bad CRC + wrong-cmd frame ahead of real response */
    pthread_mutex_lock(&fc.mu);
    fc.inject_garbage_once = 1;
    fc.inject_bad_crc_once = 1;
    fc.inject_wrong_cmd_once = 1;
    pthread_mutex_unlock(&fc.mu);

    msp_analog_info an;
    CHECK(msp_get_analog(&conn, &an) == MSP_OK);
    CHECK(an.vbat_cv == 1624);
    CHECK(conn.crc_errors >= 1);
    CHECK(conn.unexpected_frames >= 1);

    /* Inject truncated frame -> must time out cleanly without hanging */
    pthread_mutex_lock(&fc.mu);
    fc.inject_truncated_once = 1;
    pthread_mutex_unlock(&fc.mu);
    conn.timeout_ms = 80;
    CHECK(msp_get_analog(&conn, &an) == MSP_ERR_TIMEOUT);
    CHECK(conn.consec_timeouts == 1);

    /* Next normal request succeeds and resets consec_timeouts */
    conn.timeout_ms = 250;
    CHECK(msp_get_analog(&conn, &an) == MSP_OK);
    CHECK(conn.consec_timeouts == 0);

    msp_conn_close(&conn);
    mock_fc_stop(&fc);
    printf("  [ok] msp corrupted packets, resync, stale skip & timeout\n");
}

/* ---- 2. Armed safety barrier tests --------------------------------------- */

static void test_armed_barrier_blocks_all_writes(void) {
    mock_fc fc;
    mock_fc_init(&fc);
    mock_fc_set_armed(&fc, 1);
    int cfd = -1;
    CHECK(mock_fc_start_socketpair(&fc, &cfd) == 0);

    msp_conn conn;
    msp_conn_init(&conn);
    CHECK(msp_conn_attach_fd(&conn, cfd, "socketpair-armed") == MSP_OK);

    /* Reads MUST still work while armed */
    msp_fc_info info;
    msp_status_info st;
    msp_vtx_config vtx;
    msp_rc_tuning rct;
    msp_pid_config pid;
    msp_battery_config bat;
    CHECK(msp_get_fc_info(&conn, &info) == MSP_OK);
    CHECK(msp_get_status(&conn, &st) == MSP_OK && st.armed == 1);
    CHECK(msp_get_vtx_config(&conn, &vtx) == MSP_OK);
    CHECK(msp_get_rc_tuning(&conn, &rct) == MSP_OK);
    CHECK(msp_get_pid(&conn, &pid) == MSP_OK);
    CHECK(msp_get_battery_config(&conn, &bat) == MSP_OK);

    /* Every single write/profile/calib/reboot/DFU command MUST be blocked with MSP_ERR_ARMED */
    CHECK(msp_set_name(&conn, "BLOCKED") == MSP_ERR_ARMED);
    vtx.band = 1; vtx.channel = 2;
    CHECK(msp_set_vtx_config(&conn, &vtx) == MSP_ERR_ARMED);
    rct.rc_rate[0] = 150;
    rct.throttle_limit_type = MSP_THR_LIMIT_CLIP;
    rct.throttle_limit_percent = 70;
    CHECK(msp_set_rc_tuning(&conn, &rct) == MSP_ERR_ARMED);
    pid.p[0] = 80;
    CHECK(msp_set_pid(&conn, &pid) == MSP_ERR_ARMED);
    bat.vbat_min_cell_cv = 320;
    CHECK(msp_set_battery_config(&conn, &bat) == MSP_ERR_ARMED);
    CHECK(msp_select_pid_profile(&conn, 1) == MSP_ERR_ARMED);
    CHECK(msp_select_rate_profile(&conn, 1) == MSP_ERR_ARMED);
    CHECK(msp_acc_calibration(&conn) == MSP_ERR_ARMED);
    CHECK(msp_eeprom_write(&conn) == MSP_ERR_ARMED);
    CHECK(msp_reboot(&conn, MSP_REBOOT_FIRMWARE) == MSP_ERR_ARMED);
    CHECK(msp_reboot(&conn, MSP_REBOOT_BOOTLOADER_ROM) == MSP_ERR_ARMED);

    /* Fallback path: FC rejects MSP_STATUS_EX -> client falls back to MSP_STATUS and STILL blocks! */
    mock_fc_set_reject_status_ex(&fc, 1);
    CHECK(msp_get_status(&conn, &st) == MSP_OK && st.armed == 1);
    CHECK(msp_set_vtx_config(&conn, &vtx) == MSP_ERR_ARMED);
    CHECK(msp_set_battery_config(&conn, &bat) == MSP_ERR_ARMED);
    CHECK(msp_select_pid_profile(&conn, 1) == MSP_ERR_ARMED);
    CHECK(msp_select_rate_profile(&conn, 1) == MSP_ERR_ARMED);
    CHECK(msp_acc_calibration(&conn) == MSP_ERR_ARMED);
    CHECK(msp_eeprom_write(&conn) == MSP_ERR_ARMED);
    CHECK(msp_reboot(&conn, MSP_REBOOT_BOOTLOADER_ROM) == MSP_ERR_ARMED);

    /* Verify ZERO mutating packets ever hit the wire! */
    pthread_mutex_lock(&fc.mu);
    CHECK(fc.total_write_cmds == 0);
    CHECK(fc.set_name_count == 0);
    CHECK(fc.set_bat_count == 0);
    CHECK(fc.set_vtx_count == 0);
    CHECK(fc.set_rc_tuning_count == 0);
    CHECK(fc.set_pid_count == 0);
    CHECK(fc.select_setting_count == 0);
    CHECK(fc.acc_calib_count == 0);
    CHECK(fc.eeprom_write_count == 0);
    CHECK(fc.reboot_count == 0);
    CHECK(fc.dfu_count == 0);
    pthread_mutex_unlock(&fc.mu);

    msp_conn_close(&conn);
    mock_fc_stop(&fc);
    printf("  [ok] armed safety barrier blocks SET_*, EEPROM_WRITE, Reboot, DFU (EX & legacy fallback)\n");
}

/* ---- 3. Full read -> modify -> SET -> EEPROM_WRITE -> reboot cycle ------- */

static void test_read_modify_set_eeprom_cycle_pty(void) {
    mock_fc fc;
    mock_fc_init(&fc);
    CHECK(mock_fc_start_pty(&fc) == 0);
    CHECK(setenv("BFCONFIG_PORT", fc.pty_path, 1) == 0);

    msp_conn conn;
    msp_conn_init(&conn);
    CHECK(msp_conn_open_auto(&conn) == MSP_OK);
    CHECK(strcmp(conn.port, fc.pty_path) == 0);

    /* Read FC identity */
    msp_fc_info info;
    CHECK(msp_get_fc_info(&conn, &info) == MSP_OK);
    CHECK(strcmp(info.variant, "BTFL") == 0);
    CHECK(info.fc_major == 4 && info.fc_minor == 5 && info.fc_patch == 1);
    CHECK(info.api_major == 1 && info.api_minor == 46);
    CHECK(strcmp(info.board_id, "S405") == 0);
    CHECK(strcmp(info.target_name, "SPEEDYBEEF405V4") == 0);

    /* Pilot / Craft Name: read -> modify -> SET_NAME -> EEPROM_WRITE */
    char pilot_name[MSP_NAME_MAX_LEN + 1];
    CHECK(msp_get_name(&conn, pilot_name, sizeof pilot_name) == MSP_OK);
    CHECK(strcmp(pilot_name, "BFQUAD") == 0);
    CHECK(msp_set_name(&conn, "ALTAIR") == MSP_OK);
    CHECK(msp_eeprom_write(&conn) == MSP_OK);

    /* VTX: read -> modify -> SET -> EEPROM_WRITE */
    msp_vtx_config vtx;
    CHECK(msp_get_vtx_config(&conn, &vtx) == MSP_OK);
    CHECK(vtx.band == 5 && vtx.channel == 5 && vtx.power == 3 && vtx.pit_mode == 0);
    vtx.band = 4;    /* F (Fatshark) */
    vtx.channel = 2; /* F2 = 5760 MHz */
    vtx.power = 5;
    vtx.pit_mode = 1;
    CHECK(msp_set_vtx_config(&conn, &vtx) == MSP_OK);
    CHECK(msp_eeprom_write(&conn) == MSP_OK);

    /* Rates + Throttle Limit: read -> modify -> SET -> EEPROM_WRITE + check untouched sentinel bytes */
    msp_rc_tuning rct;
    CHECK(msp_get_rc_tuning(&conn, &rct) == MSP_OK);
    CHECK(rct.rc_rate[MSP_AXIS_ROLL] == 100 && rct.super_rate[MSP_AXIS_PITCH] == 70 && rct.expo[MSP_AXIS_YAW] == 5);
    CHECK(rct.has_throttle_limit == 1 && rct.throttle_limit_type == MSP_THR_LIMIT_SCALE && rct.throttle_limit_percent == 95);
    rct.rc_rate[MSP_AXIS_ROLL] = 115;
    rct.super_rate[MSP_AXIS_ROLL] = 75;
    rct.expo[MSP_AXIS_ROLL] = 15;
    rct.rc_rate[MSP_AXIS_PITCH] = 112;
    rct.super_rate[MSP_AXIS_PITCH] = 74;
    rct.expo[MSP_AXIS_PITCH] = 14;
    rct.rc_rate[MSP_AXIS_YAW] = 108;
    rct.super_rate[MSP_AXIS_YAW] = 68;
    rct.expo[MSP_AXIS_YAW] = 12;
    rct.throttle_limit_type = MSP_THR_LIMIT_CLIP;
    rct.throttle_limit_percent = 75;
    CHECK(msp_set_rc_tuning(&conn, &rct) == MSP_OK);
    CHECK(msp_eeprom_write(&conn) == MSP_OK);

    /* PID: read -> modify -> SET -> EEPROM_WRITE + check untouched sentinel bytes */
    msp_pid_config pid;
    CHECK(msp_get_pid(&conn, &pid) == MSP_OK);
    CHECK(pid.p[MSP_AXIS_ROLL] == 45 && pid.i[MSP_AXIS_PITCH] == 90 && pid.d[MSP_AXIS_YAW] == 0);
    pid.p[MSP_AXIS_ROLL] = 52;  pid.i[MSP_AXIS_ROLL] = 88;  pid.d[MSP_AXIS_ROLL] = 33;
    pid.p[MSP_AXIS_PITCH] = 54; pid.i[MSP_AXIS_PITCH] = 92; pid.d[MSP_AXIS_PITCH] = 36;
    pid.p[MSP_AXIS_YAW] = 48;   pid.i[MSP_AXIS_YAW] = 86;   pid.d[MSP_AXIS_YAW] = 2;
    CHECK(msp_set_pid(&conn, &pid) == MSP_OK);
    CHECK(msp_eeprom_write(&conn) == MSP_OK);

    /* Profile switching (MSP_SELECT_SETTING): PID Profile 1 -> 2 -> 3 -> 1 & Rate Profile 1 -> 2 -> 1 */
    msp_status_info st_prof;
    msp_pid_config pid_p2;
    CHECK(msp_select_pid_profile(&conn, 1) == MSP_OK);
    CHECK(msp_get_status(&conn, &st_prof) == MSP_OK && st_prof.pid_profile == 1);
    CHECK(msp_get_pid(&conn, &pid_p2) == MSP_OK && pid_p2.p[MSP_AXIS_ROLL] == 55 && pid_p2.d[MSP_AXIS_ROLL] == 38);
    CHECK(msp_select_pid_profile(&conn, 2) == MSP_OK);
    CHECK(msp_get_status(&conn, &st_prof) == MSP_OK && st_prof.pid_profile == 2);
    CHECK(msp_get_pid(&conn, &pid_p2) == MSP_OK && pid_p2.p[MSP_AXIS_ROLL] == 38 && pid_p2.d[MSP_AXIS_ROLL] == 25);
    CHECK(msp_select_pid_profile(&conn, 0) == MSP_OK);

    msp_rc_tuning rc_p2;
    CHECK(msp_select_rate_profile(&conn, 1) == MSP_OK);
    CHECK(msp_get_status(&conn, &st_prof) == MSP_OK && st_prof.rate_profile == 1);
    CHECK(msp_get_rc_tuning(&conn, &rc_p2) == MSP_OK && rc_p2.rc_rate[MSP_AXIS_ROLL] == 120 &&
          rc_p2.throttle_limit_type == MSP_THR_LIMIT_CLIP && rc_p2.throttle_limit_percent == 80);
    CHECK(msp_select_rate_profile(&conn, 0) == MSP_OK);

    /* Accelerometer calibration (MSP_ACC_CALIBRATION): OK path + FC error path */
    mock_fc_set_arming_flags(&fc, (1u << 16) | (1u << 23)); /* MSP | ACC_CALIB */
    CHECK(msp_acc_calibration(&conn) == MSP_OK);
    CHECK(msp_get_status(&conn, &st_prof) == MSP_OK && (st_prof.arming_disable_flags & (1u << 23)) == 0);
    mock_fc_set_reject_acc_calib(&fc, 1);
    CHECK(msp_acc_calibration(&conn) == MSP_ERR_FC_ERROR);
    mock_fc_set_reject_acc_calib(&fc, 0);

    /* Battery Config: read -> modify -> SET_BATTERY_CONFIG -> EEPROM_WRITE + check untouched meter sources */
    msp_battery_config bat;
    CHECK(msp_get_battery_config(&conn, &bat) == MSP_OK);
    CHECK(bat.has_16bit_voltage == 1 && bat.vbat_min_cell_cv == 330 && bat.vbat_warn_cell_cv == 350 &&
          bat.vbat_max_cell_cv == 430 && bat.capacity_mah == 1300 &&
          bat.voltage_meter_source == 1 && bat.current_meter_source == 3);
    bat.vbat_min_cell_cv = 325;
    bat.vbat_warn_cell_cv = 348;
    bat.vbat_max_cell_cv = 435;
    bat.capacity_mah = 1550;
    CHECK(msp_set_battery_config(&conn, &bat) == MSP_OK);
    CHECK(msp_eeprom_write(&conn) == MSP_OK);

    /* Modify Name, VTX & Battery in RAM WITHOUT EEPROM_WRITE, then reboot: EEPROM values MUST survive, unsaved RAM changes MUST revert! */
    CHECK(msp_set_name(&conn, "UNSAVED") == MSP_OK);
    vtx.band = 1; vtx.channel = 8;
    CHECK(msp_set_vtx_config(&conn, &vtx) == MSP_OK);
    bat.vbat_min_cell_cv = 310; bat.capacity_mah = 900;
    CHECK(msp_set_battery_config(&conn, &bat) == MSP_OK);
    CHECK(msp_reboot(&conn, MSP_REBOOT_FIRMWARE) == MSP_OK);

    CHECK(msp_get_name(&conn, pilot_name, sizeof pilot_name) == MSP_OK);
    CHECK(strcmp(pilot_name, "ALTAIR") == 0);

    msp_vtx_config vtx_after;
    CHECK(msp_get_vtx_config(&conn, &vtx_after) == MSP_OK);
    CHECK(vtx_after.band == 4 && vtx_after.channel == 2 && vtx_after.power == 5 && vtx_after.pit_mode == 1);
    CHECK(vtx_after.freq_mhz == 5760);

    msp_rc_tuning rc_after;
    CHECK(msp_get_rc_tuning(&conn, &rc_after) == MSP_OK);
    CHECK(rc_after.rc_rate[MSP_AXIS_ROLL] == 115 && rc_after.super_rate[MSP_AXIS_ROLL] == 75 && rc_after.expo[MSP_AXIS_ROLL] == 15);
    CHECK(rc_after.rc_rate[MSP_AXIS_PITCH] == 112 && rc_after.super_rate[MSP_AXIS_PITCH] == 74 && rc_after.expo[MSP_AXIS_PITCH] == 14);
    CHECK(rc_after.rc_rate[MSP_AXIS_YAW] == 108 && rc_after.super_rate[MSP_AXIS_YAW] == 68 && rc_after.expo[MSP_AXIS_YAW] == 12);
    CHECK(rc_after.has_throttle_limit == 1 && rc_after.throttle_limit_type == MSP_THR_LIMIT_CLIP && rc_after.throttle_limit_percent == 75);
    /* Verify untouched RC tuning sentinel bytes (TPA, throttle mid/expo, rate limits, throttle hover) survived! */
    CHECK(rc_after.raw[5] == 35 && rc_after.raw[6] == 50 && rc_after.raw[7] == 20 && rc_after.raw[23] == 35);

    msp_pid_config pid_after;
    CHECK(msp_get_pid(&conn, &pid_after) == MSP_OK);
    CHECK(pid_after.p[MSP_AXIS_ROLL] == 52 && pid_after.i[MSP_AXIS_ROLL] == 88 && pid_after.d[MSP_AXIS_ROLL] == 33);
    CHECK(pid_after.p[MSP_AXIS_PITCH] == 54 && pid_after.i[MSP_AXIS_PITCH] == 92 && pid_after.d[MSP_AXIS_PITCH] == 36);
    CHECK(pid_after.p[MSP_AXIS_YAW] == 48 && pid_after.i[MSP_AXIS_YAW] == 86 && pid_after.d[MSP_AXIS_YAW] == 2);
    /* Verify untouched Level/Mag sentinel PID bytes survived! */
    CHECK(pid_after.raw[21] == 50 && pid_after.raw[23] == 75 && pid_after.raw[29] == 99);

    msp_battery_config bat_after;
    CHECK(msp_get_battery_config(&conn, &bat_after) == MSP_OK);
    CHECK(bat_after.has_16bit_voltage == 1 && bat_after.vbat_min_cell_cv == 325 &&
          bat_after.vbat_warn_cell_cv == 348 && bat_after.vbat_max_cell_cv == 435 &&
          bat_after.capacity_mah == 1550);
    /* Verify untouched meter source bytes survived! */
    CHECK(bat_after.voltage_meter_source == 1 && bat_after.current_meter_source == 3);

    msp_conn_close(&conn);
    mock_fc_stop(&fc);
    unsetenv("BFCONFIG_PORT");
    printf("  [ok] read -> modify -> SET -> EEPROM_WRITE -> reboot cycle (PTY, Name/VTX/Rates/PID/Profiles/AccCal/Battery)\n");
}

/* ---- 4. Cable disconnect & reconnect recovery ---------------------------- */

static void test_disconnect_and_reconnect_pty(void) {
    mock_fc fc;
    mock_fc_init(&fc);
    CHECK(mock_fc_start_pty(&fc) == 0);
    CHECK(setenv("BFCONFIG_PORT", fc.pty_path, 1) == 0);

    bf_app app;
    bf_app_init(&app);
    CHECK(bf_app_try_connect(&app, 1000) == 1);
    CHECK(app.connected == 1);
    uint32_t first_session = app.session_id;
    CHECK(first_session != 0);
    CHECK(app.fc.valid == 1 && app.vtx_live.valid == 1);

    /* Simulate user editing a value when the USB cable is pulled */
    app.tab = BF_TAB_VTX;
    app.editing = 1;

    /* Yank cable (closes PTY master cleanly via condvar handoff) */
    mock_fc_simulate_disconnect(&fc);

    /* Poll triggers immediate disconnect detection */
    CHECK(bf_app_poll(&app, 2000) == 1);
    CHECK(app.connected == 0);
    CHECK(app.editing == 0);
    CHECK(!msp_conn_is_open(&app.msp));
    CHECK(app.fc.valid == 0 && app.vtx_live.valid == 0);
    CHECK(strstr(app.notice, "disconnected") != NULL);

    /* Re-plug USB FC (new PTY device node) */
    mock_fc_set_vbat(&fc, 1580);
    CHECK(mock_fc_reconnect_pty(&fc) == 0);
    CHECK(setenv("BFCONFIG_PORT", fc.pty_path, 1) == 0);

    /* Poll after reconnect interval re-establishes connection cleanly */
    CHECK(bf_app_poll(&app, 3000) == 1);
    CHECK(app.connected == 1);
    CHECK(app.session_id > first_session);
    CHECK(app.analog.vbat_cv == 1580);
    /* Stale disconnect failure notice must not persist after reconnect */
    CHECK(app.notice_failed == 0);

    bf_app_shutdown(&app);
    mock_fc_stop(&fc);
    unsetenv("BFCONFIG_PORT");
    printf("  [ok] disconnect detection & automatic reconnect recovery (PTY)\n");
}

/* ---- 5. 5-way joystick UI workflow & confirmation modal tests ------------ */

static void test_ui_joystick_flows_and_safety(void) {
    mock_fc fc;
    mock_fc_init(&fc);
    CHECK(mock_fc_start_pty(&fc) == 0);
    CHECK(setenv("BFCONFIG_PORT", fc.pty_path, 1) == 0);

    bf_app app;
    bf_app_init(&app);
    CHECK(bf_app_try_connect(&app, 1000) == 1);
    CHECK(app.tab == BF_TAB_STATUS);
    CHECK(app.name_valid == 1 && strcmp(app.name_live, "BFQUAD") == 0);

    /* Edit Pilot Name on Status tab: open modal (OK), change 'B' -> 'C', cancel (BACK) -> unchanged */
    bf_ui_handle_key(&app, TG_UI_OK, 1001);
    CHECK(app.name_editing == 1 && app.name_cursor == 0);
    bf_ui_handle_key(&app, TG_UI_UP, 1002); /* 'B' -> 'C' */
    CHECK(app.name_buf[0] == 'C');
    bf_ui_handle_key(&app, TG_UI_BACK, 1003);
    CHECK(app.name_editing == 0 && strcmp(app.name_edit, "BFQUAD") == 0 && app.name_dirty == 0);

    /* Open modal again, change 'B' -> 'C', move cursor to slot 6 -> '7', commit (OK), Save Name (row 1) */
    bf_ui_handle_key(&app, TG_UI_OK, 1004);
    bf_ui_handle_key(&app, TG_UI_UP, 1005);    /* 'B' -> 'C' */
    for (int i = 0; i < 6; i++) bf_ui_handle_key(&app, TG_UI_RIGHT, 1006);
    CHECK(app.name_cursor == 6);
    bf_ui_handle_key(&app, TG_UI_UP, 1007);    /* ' ' -> 'A' */
    bf_ui_handle_key(&app, TG_UI_OK, 1008);    /* commit -> "CFQUADA" */
    CHECK(app.name_editing == 0 && strcmp(app.name_edit, "CFQUADA") == 0 && app.name_dirty == 1);
    bf_ui_handle_key(&app, TG_UI_DOWN, 1009);  /* row 1 = Save Name (EEPROM) */
    bf_ui_handle_key(&app, TG_UI_OK, 1010);
    CHECK(app.name_dirty == 0 && strcmp(app.name_live, "CFQUADA") == 0);

    /* Switch to VTX tab (RIGHT), edit Band, cancel with BACK -> must revert */
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1010);
    CHECK(app.tab == BF_TAB_VTX);
    CHECK(app.vtx_edit.band == 5);
    bf_ui_handle_key(&app, TG_UI_OK, 1020);
    CHECK(app.editing == 1);
    bf_ui_handle_key(&app, TG_UI_LEFT, 1030);
    CHECK(app.vtx_edit.band == 4 && app.vtx_dirty == 1);
    bf_ui_handle_key(&app, TG_UI_BACK, 1040);
    CHECK(app.editing == 0 && app.vtx_edit.band == 5 && app.vtx_dirty == 0);

    /* Edit Channel 5 -> 6, commit with OK, toggle Pit Mode, Save to EEPROM (row 5) */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1050); /* row 1 = Channel */
    bf_ui_handle_key(&app, TG_UI_OK, 1060);
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1070); /* CH 5 -> 6 */
    bf_ui_handle_key(&app, TG_UI_OK, 1080);
    CHECK(app.vtx_edit.channel == 6 && app.vtx_dirty == 1);
    bf_ui_handle_key(&app, TG_UI_DOWN, 1090); /* row 2 = Power */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1100); /* row 3 = Pit Mode */
    bf_ui_handle_key(&app, TG_UI_OK, 1110);   /* toggle Pit ON */
    CHECK(app.vtx_edit.pit_mode == 1);
    bf_ui_handle_key(&app, TG_UI_DOWN, 1120); /* row 4 = Apply */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1130); /* row 5 = Save to EEPROM */
    bf_ui_handle_key(&app, TG_UI_OK, 1140);
    CHECK(app.vtx_dirty == 0 && app.vtx_live.channel == 6 && app.vtx_live.pit_mode == 1);

    /* Switch to Rates tab -> test Rate Profile switching (row 0), then Throttle Limit editing & Save */
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1150); /* Rates */
    CHECK(app.tab == BF_TAB_RATES);
    CHECK(app.sel[BF_TAB_RATES] == BF_RATES_ROW_PROFILE);
    CHECK(app.status.rate_profile == 0 && app.rc_live.rc_rate[0] == 100);
    /* Switch Rate Profile 1 -> 2 and verify Rates + Status reloaded */
    bf_ui_handle_key(&app, TG_UI_OK, 1151);
    CHECK(app.editing == 1 && app.profile_edit_idx == 0);
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1152); /* Profile 2 (idx 1) */
    CHECK(app.profile_edit_idx == 1);
    bf_ui_handle_key(&app, TG_UI_OK, 1153);
    CHECK(app.editing == 0 && app.status.rate_profile == 1 && app.rc_live.rc_rate[0] == 120 &&
          app.rc_live.throttle_limit_type == MSP_THR_LIMIT_CLIP && app.rc_live.throttle_limit_percent == 80);
    /* Switch Rate Profile back 2 -> 1 */
    bf_ui_handle_key(&app, TG_UI_OK, 1154);
    bf_ui_handle_key(&app, TG_UI_LEFT, 1154);
    bf_ui_handle_key(&app, TG_UI_OK, 1154);
    CHECK(app.status.rate_profile == 0 && app.rc_live.rc_rate[0] == 100 &&
          app.rc_live.throttle_limit_type == MSP_THR_LIMIT_SCALE);

    app.sel[BF_TAB_RATES] = BF_RATES_ROW_THR_TYPE;
    CHECK(app.rc_edit.throttle_limit_type == MSP_THR_LIMIT_SCALE);
    bf_ui_handle_key(&app, TG_UI_OK, 1155);
    CHECK(app.editing == 1);
    bf_ui_handle_key(&app, TG_UI_LEFT, 1160); /* Scale -> Off */
    CHECK(app.rc_edit.throttle_limit_type == MSP_THR_LIMIT_OFF && app.rc_dirty == 1);
    bf_ui_handle_key(&app, TG_UI_OK, 1165); /* Commit Off locally */
    CHECK(app.editing == 0);

    /* Move to Limit Percent while Off -> OK MUST NOT enter edit mode */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1170);
    CHECK(app.sel[BF_TAB_RATES] == BF_RATES_ROW_THR_PCT);
    bf_ui_handle_key(&app, TG_UI_OK, 1175);
    CHECK(app.editing == 0);

    /* Switch Throttle Limit back to Clip, then edit Limit Percent with -5% (DOWN) and -1% (LEFT) + BACK revert test */
    bf_ui_handle_key(&app, TG_UI_UP, 1180);
    bf_ui_handle_key(&app, TG_UI_OK, 1182);
    bf_ui_handle_key(&app, TG_UI_LEFT, 1184); /* Off -> Clip (wraps) */
    bf_ui_handle_key(&app, TG_UI_OK, 1186);
    CHECK(app.rc_edit.throttle_limit_type == MSP_THR_LIMIT_CLIP);

    bf_ui_handle_key(&app, TG_UI_DOWN, 1188); /* row 11 Limit Percent */
    bf_ui_handle_key(&app, TG_UI_OK, 1190);
    CHECK(app.editing == 1);
    bf_ui_handle_key(&app, TG_UI_DOWN, 1192); /* 95 -> 90 (-5%) */
    bf_ui_handle_key(&app, TG_UI_LEFT, 1194); /* 90 -> 89 (-1%) */
    CHECK(app.rc_edit.throttle_limit_percent == 89);
    bf_ui_handle_key(&app, TG_UI_BACK, 1196); /* Revert -> 95 */
    CHECK(app.editing == 0 && app.rc_edit.throttle_limit_percent == 95);

    bf_ui_handle_key(&app, TG_UI_OK, 1197);
    bf_ui_handle_key(&app, TG_UI_DOWN, 1198); /* 95 -> 90 */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1199); /* 90 -> 85 */
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1200); /* 85 -> 86 */
    bf_ui_handle_key(&app, TG_UI_OK, 1201);
    CHECK(app.rc_edit.throttle_limit_percent == 86 && app.rc_dirty == 1);
    bf_ui_handle_key(&app, TG_UI_DOWN, 1202); /* row 12 Apply Rates */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1203); /* row 13 Save to EEPROM */
    bf_ui_handle_key(&app, TG_UI_OK, 1204);
    CHECK(app.rc_dirty == 0 && app.rc_live.throttle_limit_type == MSP_THR_LIMIT_CLIP &&
          app.rc_live.throttle_limit_percent == 86);

    /* Switch to PID tab -> test PID Profile switching (row 0) + BACK cancel */
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1210); /* PID */
    CHECK(app.tab == BF_TAB_PID && app.sel[BF_TAB_PID] == BF_PID_ROW_PROFILE);
    CHECK(app.status.pid_profile == 0 && app.pid_live.p[0] == 45);
    bf_ui_handle_key(&app, TG_UI_OK, 1211);
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1212);
    bf_ui_handle_key(&app, TG_UI_BACK, 1213); /* cancel -> remains Profile 1 */
    CHECK(app.editing == 0 && app.status.pid_profile == 0 && app.pid_live.p[0] == 45);
    bf_ui_handle_key(&app, TG_UI_OK, 1214);
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1215); /* Profile 2 (idx 1) */
    bf_ui_handle_key(&app, TG_UI_OK, 1216);
    CHECK(app.status.pid_profile == 1 && app.pid_live.p[0] == 55 && app.pid_live.d[0] == 38);

    /* Switch to Battery tab -> edit Min Cell & Capacity + BACK revert + Save EEPROM */
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1217); /* Battery */
    CHECK(app.tab == BF_TAB_BATTERY);
    CHECK(app.bat_live.valid == 1 && app.bat_live.vbat_min_cell_cv == 330 && app.bat_live.capacity_mah == 1300);
    bf_ui_handle_key(&app, TG_UI_OK, 1218);   /* row 0 Min Cell */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1218); /* 330 -> 320 (-0.10V) */
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1218);/* 320 -> 321 (+0.01V) */
    CHECK(app.bat_edit.vbat_min_cell_cv == 321 && app.bat_dirty == 1);
    bf_ui_handle_key(&app, TG_UI_BACK, 1218); /* revert -> 330 */
    CHECK(app.editing == 0 && app.bat_edit.vbat_min_cell_cv == 330 && app.bat_dirty == 0);

    bf_ui_handle_key(&app, TG_UI_OK, 1219);
    bf_ui_handle_key(&app, TG_UI_LEFT, 1219); /* 330 -> 329 (-0.01V) */
    bf_ui_handle_key(&app, TG_UI_OK, 1219);
    bf_ui_handle_key(&app, TG_UI_DOWN, 1219); /* row 1 Warn */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1219); /* row 2 Max */
    bf_ui_handle_key(&app, TG_UI_OK, 1219);
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1219);/* 430 -> 431 (+0.01V) */
    bf_ui_handle_key(&app, TG_UI_OK, 1219);
    bf_ui_handle_key(&app, TG_UI_DOWN, 1219); /* row 3 Capacity */
    bf_ui_handle_key(&app, TG_UI_OK, 1219);
    bf_ui_handle_key(&app, TG_UI_UP, 1219);   /* 1300 -> 1400 (+100 mAh) */
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1219);/* 1400 -> 1410 (+10 mAh) */
    bf_ui_handle_key(&app, TG_UI_OK, 1219);
    CHECK(app.bat_dirty == 1 && app.bat_edit.capacity_mah == 1410);
    bf_ui_handle_key(&app, TG_UI_DOWN, 1219); /* row 4 Apply */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1219); /* row 5 Save EEPROM */
    bf_ui_handle_key(&app, TG_UI_OK, 1219);
    CHECK(app.bat_dirty == 0 && app.bat_live.vbat_min_cell_cv == 329 &&
          app.bat_live.vbat_max_cell_cv == 431 && app.bat_live.capacity_mah == 1410 &&
          app.bat_live.voltage_meter_source == 1 && app.bat_live.current_meter_source == 3);

    /* Switch to Actions tab -> test Calibrate Acc (confirm -> Keep quad level -> Done), Reboot cancel, ARMED block & DFU */
    bf_ui_handle_key(&app, TG_UI_RIGHT, 1220); /* Actions */
    CHECK(app.tab == BF_TAB_ACTIONS);

    /* Row 1: Calibrate Acc -> confirm dialog defaults to Cancel (focus 1) */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1221); /* row 1 = Calibrate Acc */
    bf_ui_handle_key(&app, TG_UI_OK, 1222);
    CHECK(app.confirm_kind == BF_CONFIRM_ACC_CALIB && app.confirm_focus == 1);
    bf_ui_handle_key(&app, TG_UI_LEFT, 1223); /* focus Calibrate */
    bf_ui_handle_key(&app, TG_UI_OK, 1224);
    CHECK(app.confirm_kind == BF_CONFIRM_NONE && app.acc_calib_pending == 1);
    CHECK(strstr(app.notice, "keep quad level") != NULL);
    CHECK(bf_app_run_pending(&app, 1225) == 1);
    CHECK(app.acc_calib_pending == 0 && app.notice_failed == 0 && strstr(app.notice, "Done") != NULL);

    /* Select Reboot (row 2), press OK -> modal defaults to Cancel (focus 1) */
    bf_ui_handle_key(&app, TG_UI_DOWN, 1230); /* row 2 = Reboot */
    bf_ui_handle_key(&app, TG_UI_OK, 1240);
    CHECK(app.confirm_kind == BF_CONFIRM_REBOOT && app.confirm_focus == 1);
    /* Pressing OK immediately cancels (safety default!) */
    bf_ui_handle_key(&app, TG_UI_OK, 1250);
    CHECK(app.confirm_kind == BF_CONFIRM_NONE && app.connected == 1);
    pthread_mutex_lock(&fc.mu);
    CHECK(fc.reboot_count == 0);
    pthread_mutex_unlock(&fc.mu);

    /* Arm the FC -> auto-refresh is paused on Actions tab, so switch to Status to observe live
     * ARMED update, then return to Actions and verify UI blocks confirmation AND Profile switch! */
    mock_fc_set_armed(&fc, 1);
    CHECK(bf_app_auto_refresh_active(&app) == 0);
    app.tab = BF_TAB_STATUS;
    app.last_poll_ms = 0;
    bf_app_poll(&app, 3000);
    CHECK(app.status.armed == 1);
    app.tab = BF_TAB_ACTIONS;
    bf_ui_handle_key(&app, TG_UI_OK, 3010);
    CHECK(app.confirm_kind == BF_CONFIRM_NONE);
    CHECK(app.notice_failed == 1 && strstr(app.notice, "ARMED") != NULL);
    /* Also verify PID Profile row is blocked when ARMED */
    app.tab = BF_TAB_PID;
    app.sel[BF_TAB_PID] = BF_PID_ROW_PROFILE;
    bf_ui_handle_key(&app, TG_UI_OK, 3020);
    CHECK(app.editing == 0 && app.notice_failed == 1 && strstr(app.notice, "ARMED") != NULL);

    /* Disarm, observe live status on Status tab, and confirm Enter DFU on Actions */
    mock_fc_set_armed(&fc, 0);
    app.tab = BF_TAB_STATUS;
    app.last_poll_ms = 0;
    bf_app_poll(&app, 5000);
    CHECK(app.status.armed == 0);
    app.tab = BF_TAB_ACTIONS;
    bf_ui_handle_key(&app, TG_UI_DOWN, 5010); /* row 3 = Enter DFU */
    bf_ui_handle_key(&app, TG_UI_OK, 5020);
    CHECK(app.confirm_kind == BF_CONFIRM_DFU && app.confirm_focus == 1);
    bf_ui_handle_key(&app, TG_UI_LEFT, 5030); /* focus Confirm */
    bf_ui_handle_key(&app, TG_UI_OK, 5040);
    CHECK(app.confirm_kind == BF_CONFIRM_NONE);
    CHECK(app.connected == 0); /* disconnected for DFU */

    pthread_mutex_lock(&fc.mu);
    CHECK(fc.set_name_count == 1 && fc.set_vtx_count == 1 && fc.set_rc_tuning_count == 1 &&
          fc.set_bat_count == 1 && fc.select_setting_count == 3 && fc.acc_calib_count == 1 &&
          fc.eeprom_write_count == 4 && fc.dfu_count == 1);
    pthread_mutex_unlock(&fc.mu);

    /* BACK on main screen sets quit = 1 */
    bf_ui_handle_key(&app, TG_UI_BACK, 5050);
    CHECK(app.quit == 1);

    bf_app_shutdown(&app);
    mock_fc_stop(&fc);
    unsetenv("BFCONFIG_PORT");
    printf("  [ok] 5-way joystick UI state machine & confirmation dialogs\n");
}

/* ---- 5b. Status live auto-refresh timing, pause conditions, toggle & disconnect ---- */

static void test_status_auto_refresh_policy_and_disconnect(void) {
    mock_fc fc;
    mock_fc_init(&fc);
    CHECK(mock_fc_start_pty(&fc) == 0);
    setenv("BFCONFIG_PORT", fc.pty_path, 1);

    bf_app app;
    bf_app_init(&app);
    CHECK(app.auto_refresh == 1);
    CHECK(app.tab == BF_TAB_STATUS);

    CHECK(bf_app_try_connect(&app, 1000) == 1);
    CHECK(app.connected == 1);
    CHECK(bf_app_auto_refresh_active(&app) == 1);

    int st0, an0;
    pthread_mutex_lock(&fc.mu);
    st0 = fc.get_status_count;
    an0 = fc.get_analog_count;
    pthread_mutex_unlock(&fc.mu);

    /* 1. Interval gate: no poll before BF_POLL_INTERVAL_MS (600 ms = ~1.67 Hz) */
    mock_fc_set_vbat(&fc, 1590);
    CHECK(bf_app_poll(&app, 1000 + BF_POLL_INTERVAL_MS - 1) == 0);
    pthread_mutex_lock(&fc.mu);
    CHECK(fc.get_status_count == st0 && fc.get_analog_count == an0);
    pthread_mutex_unlock(&fc.mu);

    /* At BF_POLL_INTERVAL_MS, polls status + analog and updates UI */
    CHECK(bf_app_poll(&app, 1000 + BF_POLL_INTERVAL_MS) == 1);
    CHECK(app.analog.vbat_cv == 1590);
    pthread_mutex_lock(&fc.mu);
    CHECK(fc.get_status_count == st0 + 1 && fc.get_analog_count == an0 + 1);
    st0 = fc.get_status_count;
    an0 = fc.get_analog_count;
    pthread_mutex_unlock(&fc.mu);

    /* 2. Paused on all non-Status tabs (VTX, Rates, PID, Battery, Actions) */
    app.notice[0] = 0;
    app.notice_until_ms = 0;
    mock_fc_set_vbat(&fc, 1520);
    for (int t = BF_TAB_VTX; t < BF_TAB_COUNT; t++) {
        app.tab = t;
        CHECK(bf_app_auto_refresh_active(&app) == 0);
        CHECK(bf_app_poll(&app, 5000 + t * 1000) == 0);
    }
    pthread_mutex_lock(&fc.mu);
    CHECK(fc.get_status_count == st0 && fc.get_analog_count == an0);
    pthread_mutex_unlock(&fc.mu);
    CHECK(app.analog.vbat_cv == 1590);

    /* Switching back to Status via LEFT resets last_poll_ms and resumes promptly */
    app.tab = BF_TAB_VTX;
    CHECK(bf_ui_handle_key(&app, TG_UI_LEFT, 12000) == 1);
    CHECK(app.tab == BF_TAB_STATUS && bf_app_auto_refresh_active(&app) == 1);
    CHECK(bf_app_poll(&app, 12010) == 1);
    CHECK(app.analog.vbat_cv == 1520);
    pthread_mutex_lock(&fc.mu);
    CHECK(fc.get_status_count == st0 + 1 && fc.get_analog_count == an0 + 1);
    st0 = fc.get_status_count;
    an0 = fc.get_analog_count;
    pthread_mutex_unlock(&fc.mu);

    /* 3. Paused when popup_hidden, msp_write_busy, name_editing, or confirm dialog active */
    mock_fc_set_vbat(&fc, 1480);
    app.popup_hidden = 1;
    CHECK(bf_app_auto_refresh_active(&app) == 0);
    CHECK(bf_app_poll(&app, 14000) == 0);
    app.popup_hidden = 0;

    app.msp_write_busy = 1;
    CHECK(bf_app_auto_refresh_active(&app) == 0);
    CHECK(bf_app_poll(&app, 15000) == 0);
    app.msp_write_busy = 0;

    app.name_editing = 1;
    CHECK(bf_app_auto_refresh_active(&app) == 0);
    CHECK(bf_app_poll(&app, 16000) == 0);
    app.name_editing = 0;

    app.confirm_kind = BF_CONFIRM_EEPROM;
    CHECK(bf_app_auto_refresh_active(&app) == 0);
    CHECK(bf_app_poll(&app, 17000) == 0);
    app.confirm_kind = BF_CONFIRM_NONE;

    pthread_mutex_lock(&fc.mu);
    CHECK(fc.get_status_count == st0 && fc.get_analog_count == an0);
    pthread_mutex_unlock(&fc.mu);

    /* 4. Auto-refresh toggle: turn Off -> paused; manual Refresh still works; persists across reconnect */
    app.sel[BF_TAB_STATUS] = BF_STATUS_ROW_AUTO_REFRESH;
    CHECK(bf_ui_handle_key(&app, TG_UI_OK, 18000) == 1);
    CHECK(app.auto_refresh == 0);
    CHECK(bf_app_auto_refresh_active(&app) == 0);
    app.notice[0] = 0;
    app.notice_until_ms = 0;
    CHECK(bf_app_poll(&app, 20000) == 0);
    pthread_mutex_lock(&fc.mu);
    CHECK(fc.get_status_count == st0 && fc.get_analog_count == an0);
    pthread_mutex_unlock(&fc.mu);

    /* Manual Refresh button still works when Auto-refresh is Off */
    app.sel[BF_TAB_STATUS] = BF_STATUS_ROW_REFRESH;
    CHECK(bf_ui_handle_key(&app, TG_UI_OK, 20100) == 1);
    CHECK(app.analog.vbat_cv == 1480);

    /* USB disconnect keeps auto_refresh == 0 (session setting preserved) */
    mock_fc_simulate_disconnect(&fc);
    app.sel[BF_TAB_STATUS] = BF_STATUS_ROW_REFRESH;
    CHECK(bf_ui_handle_key(&app, TG_UI_OK, 20200) == 1);
    CHECK(app.connected == 0);
    CHECK(app.auto_refresh == 0);

    /* Reconnect also preserves auto_refresh == 0 */
    CHECK(mock_fc_reconnect_pty(&fc) == 0);
    setenv("BFCONFIG_PORT", fc.pty_path, 1);
    CHECK(bf_app_poll(&app, 21000) == 1);
    CHECK(app.connected == 1);
    CHECK(app.auto_refresh == 0);

    /* Turn Auto-refresh back On -> resumes polling, then live disconnect transitions cleanly to Waiting */
    app.sel[BF_TAB_STATUS] = BF_STATUS_ROW_AUTO_REFRESH;
    CHECK(bf_ui_handle_key(&app, TG_UI_OK, 21100) == 1);
    CHECK(app.auto_refresh == 1 && bf_app_auto_refresh_active(&app) == 1);

    mock_fc_simulate_disconnect(&fc);
    CHECK(bf_app_poll(&app, 21200) == 1);
    CHECK(app.connected == 0);
    CHECK(app.auto_refresh == 1);
    CHECK(strstr(app.notice, "disconnected") != NULL);

    bf_app_shutdown(&app);
    mock_fc_stop(&fc);
    unsetenv("BFCONFIG_PORT");
    printf("  [ok] status auto-refresh timing, pause rules, toggle persistence & disconnect\n");
}

/* ---- 6. Real tg_ui font-metric zero-overlap & clipping audit ------------- */

static void assert_audit_clean(const char *label, const bf_ui_audit *a, int allow_trunc) {
    if (a->overflow || a->count <= 0) {
        fprintf(stderr, "FAIL layout [%s]: count=%d overflow=%d\n", label, a->count, a->overflow);
        exit(1);
    }
    for (int i = 0; i < a->count; i++) {
        const bf_ui_box *b = &a->boxes[i];
        if (!allow_trunc && b->truncated) {
            fprintf(stderr, "FAIL layout [%s]: unexpected truncation on \"%s\" (w=%d clip_w=%d)\n",
                    label, b->text, b->w, b->clip_w);
            exit(1);
        }
        /* Must fit strictly inside popup card */
        if (b->x < BF_CARD_X || b->y < BF_CARD_Y ||
            b->x + b->w > BF_CARD_X + BF_CARD_W || b->y + b->h > BF_CARD_Y + BF_CARD_H) {
            fprintf(stderr, "FAIL layout [%s]: box \"%s\" (%d,%d %dx%d) exceeds popup card\n",
                    label, b->text, b->x, b->y, b->w, b->h);
            exit(1);
        }
        /* Must fit strictly inside its own container clip rect */
        if (b->x < b->clip_x || b->y < b->clip_y ||
            b->x + b->w > b->clip_x + b->clip_w || b->y + b->h > b->clip_y + b->clip_h) {
            fprintf(stderr, "FAIL layout [%s]: box \"%s\" (%d,%d %dx%d) exceeds clip (%d,%d %dx%d)\n",
                    label, b->text, b->x, b->y, b->w, b->h,
                    b->clip_x, b->clip_y, b->clip_w, b->clip_h);
            exit(1);
        }
        /* Pairwise overlap check on same layer */
        for (int j = i + 1; j < a->count; j++) {
            const bf_ui_box *o = &a->boxes[j];
            if (b->layer != o->layer) continue;
            int sep = (b->x + b->w <= o->x) || (o->x + o->w <= b->x) ||
                      (b->y + b->h <= o->y) || (o->y + o->h <= b->y);
            if (!sep) {
                fprintf(stderr,
                        "FAIL layout [%s]: OVERLAP between \"%s\" (%d,%d %dx%d) and \"%s\" (%d,%d %dx%d)\n",
                        label, b->text, b->x, b->y, b->w, b->h,
                        o->text, o->x, o->y, o->w, o->h);
                exit(1);
            }
        }
    }
}

static void test_ui_layout_no_text_overlap(void) {
    tg_ui *ui = tg_ui_open_popup("bfconfig-test");
    CHECK(ui != NULL);

    bf_app app;
    bf_app_init(&app);
    bf_ui_audit audit;

    /* A. All 5 tabs while disconnected */
    for (int t = 0; t < BF_TAB_COUNT; t++) {
        app.tab = t;
        bf_ui_render(ui, &app, &audit);
        char lbl[48];
        snprintf(lbl, sizeof lbl, "disconnected tab %d", t);
        assert_audit_clean(lbl, &audit, 0);
    }

    /* B. Connect to mock FC and check all 5 tabs disarmed */
    mock_fc fc;
    mock_fc_init(&fc);
    int cfd = -1;
    CHECK(mock_fc_start_socketpair(&fc, &cfd) == 0);
    CHECK(msp_conn_attach_fd(&app.msp, cfd, "/dev/ttyACM0") == MSP_OK);
    CHECK(bf_app_sync_all(&app, 1000) == 1);
    CHECK(app.connected == 1);

    for (int t = 0; t < BF_TAB_COUNT; t++) {
        app.tab = t;
        bf_ui_render(ui, &app, &audit);
        char lbl[48];
        snprintf(lbl, sizeof lbl, "connected-disarmed tab %d", t);
        assert_audit_clean(lbl, &audit, 0);
    }

    /* C. Armed state with red banner across all 5 tabs */
    app.status.armed = 1;
    for (int t = 0; t < BF_TAB_COUNT; t++) {
        app.tab = t;
        bf_ui_render(ui, &app, &audit);
        char lbl[48];
        snprintf(lbl, sizeof lbl, "connected-armed tab %d", t);
        assert_audit_clean(lbl, &audit, 0);
    }
    app.status.armed = 0;

    /* D. Editing states on VTX, Rates, PID, Battery with dirty flags & profile editing */
    app.vtx_dirty = 1; app.rc_dirty = 1; app.pid_dirty = 1; app.bat_dirty = 1;
    app.editing = 1;
    app.tab = BF_TAB_VTX; app.sel[BF_TAB_VTX] = 0;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing VTX", &audit, 0);

    app.tab = BF_TAB_RATES; app.sel[BF_TAB_RATES] = BF_RATES_ROW_PROFILE; app.profile_edit_idx = 1;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing Rate Profile", &audit, 0);

    app.sel[BF_TAB_RATES] = 5;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing Rates", &audit, 0);

    app.sel[BF_TAB_RATES] = BF_RATES_ROW_THR_TYPE;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing Rates Throttle Limit type", &audit, 0);

    app.sel[BF_TAB_RATES] = BF_RATES_ROW_THR_PCT;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing Rates Throttle Limit percent", &audit, 0);

    app.editing = 0;
    app.rc_edit.throttle_limit_type = MSP_THR_LIMIT_OFF;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("Rates Throttle Limit Off (dimmed percent)", &audit, 0);
    app.rc_edit.throttle_limit_type = MSP_THR_LIMIT_SCALE;
    app.editing = 1;

    app.tab = BF_TAB_PID; app.sel[BF_TAB_PID] = BF_PID_ROW_PROFILE; app.profile_edit_idx = 2;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing PID Profile", &audit, 0);

    app.sel[BF_TAB_PID] = 9;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing PID", &audit, 0);

    app.tab = BF_TAB_BATTERY; app.sel[BF_TAB_BATTERY] = BF_BAT_ROW_MIN_CELL;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing Battery Min Cell", &audit, 0);

    app.sel[BF_TAB_BATTERY] = BF_BAT_ROW_CAPACITY;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing Battery Capacity", &audit, 0);

    app.bat_edit.has_16bit_voltage = 0;
    app.sel[BF_TAB_BATTERY] = BF_BAT_ROW_MIN_CELL;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("editing Battery legacy 8-bit voltage", &audit, 0);
    app.bat_edit.has_16bit_voltage = 1;
    app.editing = 0;

    /* Check calibration progress & completion notices on Actions tab */
    app.tab = BF_TAB_ACTIONS;
    app.name_dirty = 1;
    bf_app_set_notice(&app, "Calibrating accelerometer — keep quad level…", 0, 2000);
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("actions calibrating notice", &audit, 0);
    bf_app_set_notice(&app, "Accelerometer calibration: Done", 0, 2000);
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("actions calibration done notice", &audit, 0);
    app.notice[0] = 0;

    /* E. Name Editor modal (including worst-case 16 wide 'W' characters!) & all 4 confirmation modals */
    app.tab = BF_TAB_STATUS;
    app.name_editing = 1;
    memset(app.name_buf, 'W', MSP_NAME_MAX_LEN);
    app.name_buf[MSP_NAME_MAX_LEN] = 0;
    app.name_cursor = 5;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("name editor modal 16xW", &audit, 0);
    memset(app.name_buf, ' ', MSP_NAME_MAX_LEN);
    app.name_cursor = 0;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("name editor modal empty", &audit, 0);
    app.name_editing = 0;

    app.tab = BF_TAB_ACTIONS;
    for (int k = BF_CONFIRM_EEPROM; k <= BF_CONFIRM_DFU; k++) {
        app.confirm_kind = k;
        app.confirm_focus = (k == BF_CONFIRM_EEPROM) ? 0 : 1;
        bf_ui_render(ui, &app, &audit);
        char lbl[48];
        snprintf(lbl, sizeof lbl, "confirm modal %d", k);
        assert_audit_clean(lbl, &audit, 0);
    }
    app.confirm_kind = BF_CONFIRM_NONE;

    /* F. Stress test: very long target name, Auto-refresh OFF/selected & many arming disable flags */
    app.tab = BF_TAB_STATUS;
    app.auto_refresh = 0;
    app.sel[BF_TAB_STATUS] = BF_STATUS_ROW_AUTO_REFRESH;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("status auto-refresh off selected", &audit, 0);
    app.auto_refresh = 1;
    app.sel[BF_TAB_STATUS] = BF_STATUS_ROW_REFRESH;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("status refresh selected", &audit, 0);
    snprintf(app.fc.target_name, sizeof app.fc.target_name, "SUPER_LONG_CUSTOM_FLIGHT_CONTROLLER_H743_REV9");
    app.status.arming_disable_flags = 0x03ffffffu;
    bf_ui_render(ui, &app, &audit);
    assert_audit_clean("stress long strings", &audit, 1);

    bf_app_shutdown(&app);
    mock_fc_stop(&fc);
    tg_ui_close(ui);
    printf("  [ok] real tg_ui font-metric layout audit (0 overlaps, 0 out-of-bounds across all views)\n");
}

int main(void) {
    printf("bfconfig C test suite:\n");
    test_msp_parser_valid_and_bounds();
    test_msp_parser_corrupted_and_resync();
    test_armed_barrier_blocks_all_writes();
    test_read_modify_set_eeprom_cycle_pty();
    test_disconnect_and_reconnect_pty();
    test_ui_joystick_flows_and_safety();
    test_status_auto_refresh_policy_and_disconnect();
    test_ui_layout_no_text_overlap();
    printf("ALL PASSED\n");
    return 0;
}
