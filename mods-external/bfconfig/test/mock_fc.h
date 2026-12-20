/*
 * mock_fc.h — Deterministic mock Betaflight flight controller over PTY or socketpair.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef BFCONFIG_MOCK_FC_H
#define BFCONFIG_MOCK_FC_H

#include <pthread.h>
#include <stdint.h>

#include "../msp.h"

typedef struct {
    /* Transport */
    int fd;
    int pending_fd;
    int cmd_disconnect;
    int cmd_reconnect;
    int ctrl_pipe[2];
    int is_pty;
    char pty_path[128];
    pthread_t thread;
    int running;
    int stop;

    pthread_mutex_t mu;
    pthread_cond_t cv;

    /* Identity & telemetry */
    uint8_t api_major, api_minor;
    char variant[5];
    uint8_t fc_major, fc_minor, fc_patch;
    char board_id[5];
    char target_name[48];
    uint16_t hw_rev;

    int armed;
    uint32_t arming_disable_flags;
    uint16_t cpu_load;
    uint16_t cycle_time_us;
    uint8_t pid_profile;
    uint8_t pid_profile_eeprom;
    uint8_t rate_profile;
    uint8_t rate_profile_eeprom;

    uint16_t vbat_cv;
    uint16_t mah_drawn;
    uint16_t rssi;
    int16_t amperage_ca;

    /* Active RAM config vs persisted EEPROM config */
    char name_ram[MSP_NAME_MAX_LEN + 1];
    char name_eeprom[MSP_NAME_MAX_LEN + 1];

    msp_vtx_config vtx_ram;
    msp_vtx_config vtx_eeprom;

    uint8_t rc_ram[MSP_RATE_PROFILE_COUNT][24];
    uint8_t rc_eeprom[MSP_RATE_PROFILE_COUNT][24];

    uint8_t pid_ram[MSP_PID_PROFILE_COUNT][30];
    uint8_t pid_eeprom[MSP_PID_PROFILE_COUNT][30];

    uint8_t bat_ram[13];
    uint8_t bat_eeprom[13];

    /* Fault injection flags */
    int reject_status_ex;
    int reject_acc_calib;
    int inject_garbage_once;
    int inject_bad_crc_once;
    int inject_wrong_cmd_once;
    int inject_truncated_once;
    int disconnect_on_reboot;

    /* Received command counters */
    int get_status_count;
    int get_analog_count;
    int set_name_count;
    int set_bat_count;
    int set_vtx_count;
    int set_rc_tuning_count;
    int set_pid_count;
    int select_setting_count;
    int acc_calib_count;
    int eeprom_write_count;
    int reboot_count;
    int dfu_count;
    int total_write_cmds;
} mock_fc;

void mock_fc_init(mock_fc *fc);
int  mock_fc_start_pty(mock_fc *fc);
int  mock_fc_start_socketpair(mock_fc *fc, int *client_fd_out);
void mock_fc_simulate_disconnect(mock_fc *fc);
int  mock_fc_reconnect_pty(mock_fc *fc);
void mock_fc_stop(mock_fc *fc);

void mock_fc_set_armed(mock_fc *fc, int armed);
void mock_fc_set_arming_flags(mock_fc *fc, uint32_t flags);
void mock_fc_set_vbat(mock_fc *fc, uint16_t vbat_cv);
void mock_fc_set_reject_status_ex(mock_fc *fc, int reject);
void mock_fc_set_reject_acc_calib(mock_fc *fc, int reject);
void mock_fc_set_disconnect_on_reboot(mock_fc *fc, int on);

#endif
