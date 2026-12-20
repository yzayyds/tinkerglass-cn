/*
 * mock_fc_pty.c — Standalone mock Betaflight FC helper process exposing a PTY for E2E tests
 *                 and visual TG_UI_DUMP preview capture.
 *
 * Usage: mock_fc_pty [--armed]
 * Prints "PTY=<path>\n" as soon as the PTY is ready, then reads control commands from stdin:
 *   armed 0|1
 *   disconnect
 *   stats
 *   quit
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mock_fc.h"

static void print_stats(mock_fc *fc) {
    pthread_mutex_lock(&fc->mu);
    uint8_t rp = fc->rate_profile_eeprom < MSP_RATE_PROFILE_COUNT ? fc->rate_profile_eeprom : 0;
    uint8_t pp = fc->pid_profile_eeprom < MSP_PID_PROFILE_COUNT ? fc->pid_profile_eeprom : 0;
    unsigned bat_min  = (unsigned)fc->bat_eeprom[7]  | ((unsigned)fc->bat_eeprom[8]  << 8);
    unsigned bat_max  = (unsigned)fc->bat_eeprom[9]  | ((unsigned)fc->bat_eeprom[10] << 8);
    unsigned bat_warn = (unsigned)fc->bat_eeprom[11] | ((unsigned)fc->bat_eeprom[12] << 8);
    unsigned bat_cap  = (unsigned)fc->bat_eeprom[3]  | ((unsigned)fc->bat_eeprom[4]  << 8);
    printf("STATS name=%s band=%u ch=%u pwr=%u pit=%u "
           "pid_prof=%u rate_prof=%u r_rc=%u r_sr=%u r_ex=%u tl_type=%u tl_pct=%u p_r=%u i_r=%u d_r=%u "
           "bat_min=%u bat_warn=%u bat_max=%u bat_cap=%u vsrc=%u isrc=%u "
           "set_name=%d set_bat=%d set_vtx=%d set_rc=%d set_pid=%d sel_set=%d acc_cal=%d eeprom=%d reboot=%d dfu=%d writes=%d armed=%d\n",
           fc->name_eeprom,
           (unsigned)fc->vtx_eeprom.band, (unsigned)fc->vtx_eeprom.channel,
           (unsigned)fc->vtx_eeprom.power, (unsigned)fc->vtx_eeprom.pit_mode,
           (unsigned)fc->pid_profile, (unsigned)fc->rate_profile,
           (unsigned)fc->rc_eeprom[rp][0], (unsigned)fc->rc_eeprom[rp][2], (unsigned)fc->rc_eeprom[rp][1],
           (unsigned)fc->rc_eeprom[rp][14], (unsigned)fc->rc_eeprom[rp][15],
           (unsigned)fc->pid_eeprom[pp][0], (unsigned)fc->pid_eeprom[pp][1], (unsigned)fc->pid_eeprom[pp][2],
           bat_min, bat_warn, bat_max, bat_cap,
           (unsigned)fc->bat_eeprom[5], (unsigned)fc->bat_eeprom[6],
           fc->set_name_count, fc->set_bat_count, fc->set_vtx_count, fc->set_rc_tuning_count, fc->set_pid_count,
           fc->select_setting_count, fc->acc_calib_count,
           fc->eeprom_write_count, fc->reboot_count, fc->dfu_count,
           fc->total_write_cmds, fc->armed);
    fflush(stdout);
    pthread_mutex_unlock(&fc->mu);
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    mock_fc fc;
    mock_fc_init(&fc);

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--armed")) {
            fc.armed = 1;
            fc.arming_disable_flags = 0;
        }
    }

    if (mock_fc_start_pty(&fc) != 0) {
        fprintf(stderr, "mock_fc_pty: failed to start PTY\n");
        return 1;
    }

    printf("PTY=%s\n", fc.pty_path);
    fflush(stdout);

    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        if (!strncmp(line, "armed 1", 7)) {
            mock_fc_set_armed(&fc, 1);
            printf("OK\n"); fflush(stdout);
        } else if (!strncmp(line, "armed 0", 7)) {
            mock_fc_set_armed(&fc, 0);
            printf("OK\n"); fflush(stdout);
        } else if (!strncmp(line, "disconnect", 10)) {
            mock_fc_simulate_disconnect(&fc);
            printf("OK\n"); fflush(stdout);
        } else if (!strncmp(line, "stats", 5)) {
            print_stats(&fc);
        } else if (!strncmp(line, "quit", 4)) {
            break;
        }
    }

    print_stats(&fc);
    mock_fc_stop(&fc);
    return 0;
}
