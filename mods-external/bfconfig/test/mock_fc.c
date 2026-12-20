/*
 * mock_fc.c — In-process Betaflight MSP v1 flight controller simulator (PTY & socketpair).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "mock_fc.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

static void write_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void write_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint16_t read_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void wake_worker(mock_fc *fc) {
    if (fc->ctrl_pipe[1] >= 0) {
        uint8_t b = 1;
        ssize_t r = write(fc->ctrl_pipe[1], &b, 1);
        (void)r;
    }
}

static void send_bytes(int fd, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n > 0) { sent += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd p = { .fd = fd, .events = POLLOUT, .revents = 0 };
            if (poll(&p, 1, 200) <= 0) break;
            continue;
        }
        break;
    }
}

static void send_msp(mock_fc *fc, int fd, uint8_t dir, uint8_t cmd, const uint8_t *payload, uint8_t len) {
    uint8_t raw[MSP_FRAME_MAX];
    int flen = msp_encode_frame(dir, cmd, payload, len, raw, sizeof raw);
    if (flen < 0) return;

    if (fc->inject_truncated_once) {
        fc->inject_truncated_once = 0;
        if (flen > 3) send_bytes(fd, raw, (size_t)(flen - 2));
        return;
    }
    if (fc->inject_garbage_once) {
        fc->inject_garbage_once = 0;
        const uint8_t junk[] = { 0x00, 0xaa, '$', 'X', '$', '$', 'M', 'Z', 0x55 };
        send_bytes(fd, junk, sizeof junk);
    }
    if (fc->inject_bad_crc_once) {
        fc->inject_bad_crc_once = 0;
        uint8_t bad[MSP_FRAME_MAX];
        memcpy(bad, raw, (size_t)flen);
        bad[flen - 1] ^= 0xffu;
        send_bytes(fd, bad, (size_t)flen);
    }
    if (fc->inject_wrong_cmd_once) {
        fc->inject_wrong_cmd_once = 0;
        uint8_t wrong[MSP_FRAME_MAX];
        uint8_t dummy[2] = { 0x12, 0x34 };
        int wlen = msp_encode_frame(MSP_DIR_RESPONSE, 254, dummy, 2, wrong, sizeof wrong);
        if (wlen > 0) send_bytes(fd, wrong, (size_t)wlen);
    }
    send_bytes(fd, raw, (size_t)flen);
}

static void handle_frame(mock_fc *fc, int fd, const msp_frame *req, int *drop_after) {
    uint8_t out[MSP_MAX_PAYLOAD];
    uint8_t olen = 0;
    uint8_t dir = MSP_DIR_RESPONSE;
    *drop_after = 0;

    pthread_mutex_lock(&fc->mu);
    switch (req->cmd) {
    case MSP_API_VERSION:
        out[0] = 0;
        out[1] = fc->api_major;
        out[2] = fc->api_minor;
        olen = 3;
        break;

    case MSP_FC_VARIANT:
        memcpy(out, fc->variant, 4);
        olen = 4;
        break;

    case MSP_FC_VERSION:
        out[0] = fc->fc_major;
        out[1] = fc->fc_minor;
        out[2] = fc->fc_patch;
        olen = 3;
        break;

    case MSP_BOARD_INFO: {
        size_t tlen = strlen(fc->target_name);
        if (tlen > 40) tlen = 40;
        memcpy(out, fc->board_id, 4);
        write_u16(out + 4, fc->hw_rev);
        out[6] = 2; /* board type */
        out[7] = 0x1f;
        out[8] = (uint8_t)tlen;
        memcpy(out + 9, fc->target_name, tlen);
        olen = (uint8_t)(9 + tlen);
        break;
    }

    case MSP_NAME: {
        size_t nlen = strlen(fc->name_ram);
        if (nlen > MSP_NAME_MAX_LEN) nlen = MSP_NAME_MAX_LEN;
        if (nlen > 0) memcpy(out, fc->name_ram, nlen);
        olen = (uint8_t)nlen;
        break;
    }

    case MSP_SET_NAME:
        fc->set_name_count++;
        fc->total_write_cmds++;
        if (req->len > MSP_NAME_MAX_LEN) {
            dir = MSP_DIR_ERROR;
            break;
        }
        if (req->len > 0) memcpy(fc->name_ram, req->payload, req->len);
        fc->name_ram[req->len] = 0;
        olen = 0;
        break;

    case MSP_BATTERY_CONFIG:
        memcpy(out, fc->bat_ram, sizeof fc->bat_ram);
        olen = (uint8_t)sizeof fc->bat_ram;
        break;

    case MSP_SET_BATTERY_CONFIG:
        fc->set_bat_count++;
        fc->total_write_cmds++;
        if (req->len < 7) {
            dir = MSP_DIR_ERROR;
            break;
        }
        {
            uint8_t n = req->len <= sizeof fc->bat_ram ? req->len : (uint8_t)sizeof fc->bat_ram;
            memcpy(fc->bat_ram, req->payload, n);
            if (req->len < 13) {
                write_u16(fc->bat_ram + 7,  (uint16_t)req->payload[0] * 10u);
                write_u16(fc->bat_ram + 9,  (uint16_t)req->payload[1] * 10u);
                write_u16(fc->bat_ram + 11, (uint16_t)req->payload[2] * 10u);
            }
        }
        olen = 0;
        break;

    case MSP_STATUS_EX:
        fc->get_status_count++;
        if (fc->reject_status_ex) {
            dir = MSP_DIR_ERROR;
            olen = 0;
            break;
        }
        write_u16(out + 0, fc->cycle_time_us);
        write_u16(out + 2, 0);
        write_u16(out + 4, 0x0007);
        write_u32(out + 6, fc->armed ? MSP_MODE_ARMED : 0u);
        out[10] = fc->pid_profile;
        write_u16(out + 11, fc->cpu_load);
        out[13] = 3; /* max_profile_count */
        out[14] = fc->rate_profile;
        out[15] = 0; /* extra flight mode flags bytes */
        out[16] = 26; /* arming disable flags count */
        write_u32(out + 17, fc->arming_disable_flags);
        out[21] = 0; /* config state flags */
        olen = 22;
        break;

    case MSP_STATUS:
        fc->get_status_count++;
        write_u16(out + 0, fc->cycle_time_us);
        write_u16(out + 2, 0);
        write_u16(out + 4, 0x0007);
        write_u32(out + 6, fc->armed ? MSP_MODE_ARMED : 0u);
        out[10] = fc->pid_profile;
        write_u16(out + 11, fc->cpu_load);
        write_u16(out + 13, 125); /* gyro cycle */
        out[15] = 0;
        out[16] = 26;
        write_u32(out + 17, fc->arming_disable_flags);
        out[21] = 0;
        olen = 22;
        break;

    case MSP_ANALOG:
        fc->get_analog_count++;
        out[0] = (uint8_t)(fc->vbat_cv / 10u);
        write_u16(out + 1, fc->mah_drawn);
        write_u16(out + 3, fc->rssi);
        write_u16(out + 5, (uint16_t)fc->amperage_ca);
        write_u16(out + 7, fc->vbat_cv);
        olen = 9;
        break;

    case MSP_VTX_CONFIG:
        out[0] = fc->vtx_ram.vtx_type;
        out[1] = fc->vtx_ram.band;
        out[2] = fc->vtx_ram.channel;
        out[3] = fc->vtx_ram.power;
        out[4] = fc->vtx_ram.pit_mode;
        write_u16(out + 5, fc->vtx_ram.freq_mhz);
        out[7] = fc->vtx_ram.device_ready;
        out[8] = fc->vtx_ram.low_power_disarm;
        write_u16(out + 9, fc->vtx_ram.pit_mode_freq);
        out[11] = fc->vtx_ram.table_available;
        out[12] = fc->vtx_ram.table_bands;
        out[13] = fc->vtx_ram.table_channels;
        out[14] = fc->vtx_ram.table_power_levels;
        olen = 15;
        break;

    case MSP_SET_VTX_CONFIG:
        fc->set_vtx_count++;
        fc->total_write_cmds++;
        if (req->len < 4) {
            dir = MSP_DIR_ERROR;
            break;
        }
        {
            uint16_t idx = read_u16(req->payload + 0);
            if (req->len >= 9) {
                fc->vtx_ram.band = req->payload[7];
                fc->vtx_ram.channel = req->payload[8];
            } else if (idx < MSP_VTX_BAND_COUNT * MSP_VTX_CHAN_COUNT) {
                fc->vtx_ram.band = (uint8_t)(idx / MSP_VTX_CHAN_COUNT + 1);
                fc->vtx_ram.channel = (uint8_t)(idx % MSP_VTX_CHAN_COUNT + 1);
            }
            fc->vtx_ram.power = req->payload[2];
            fc->vtx_ram.pit_mode = req->payload[3] ? 1 : 0;
            if (req->len >= 5) fc->vtx_ram.low_power_disarm = req->payload[4];
            if (req->len >= 7) fc->vtx_ram.pit_mode_freq = read_u16(req->payload + 5);
            fc->vtx_ram.freq_mhz = msp_vtx_freq_mhz(fc->vtx_ram.band, fc->vtx_ram.channel);
        }
        olen = 0;
        break;

    case MSP_RC_TUNING: {
        uint8_t rp = fc->rate_profile < MSP_RATE_PROFILE_COUNT ? fc->rate_profile : 0;
        memcpy(out, fc->rc_ram[rp], sizeof fc->rc_ram[rp]);
        olen = (uint8_t)sizeof fc->rc_ram[rp];
        break;
    }

    case MSP_SET_RC_TUNING:
        fc->set_rc_tuning_count++;
        fc->total_write_cmds++;
        if (req->len < 11) {
            dir = MSP_DIR_ERROR;
            break;
        }
        {
            uint8_t rp = fc->rate_profile < MSP_RATE_PROFILE_COUNT ? fc->rate_profile : 0;
            uint8_t n = req->len <= sizeof fc->rc_ram[rp] ? req->len : (uint8_t)sizeof fc->rc_ram[rp];
            memcpy(fc->rc_ram[rp], req->payload, n);
        }
        olen = 0;
        break;

    case MSP_PID: {
        uint8_t pp = fc->pid_profile < MSP_PID_PROFILE_COUNT ? fc->pid_profile : 0;
        memcpy(out, fc->pid_ram[pp], sizeof fc->pid_ram[pp]);
        olen = (uint8_t)sizeof fc->pid_ram[pp];
        break;
    }

    case MSP_SET_PID:
        fc->set_pid_count++;
        fc->total_write_cmds++;
        if (req->len < 9) {
            dir = MSP_DIR_ERROR;
            break;
        }
        {
            uint8_t pp = fc->pid_profile < MSP_PID_PROFILE_COUNT ? fc->pid_profile : 0;
            uint8_t n = req->len <= sizeof fc->pid_ram[pp] ? req->len : (uint8_t)sizeof fc->pid_ram[pp];
            memcpy(fc->pid_ram[pp], req->payload, n);
        }
        olen = 0;
        break;

    case MSP_SELECT_SETTING:
        fc->select_setting_count++;
        fc->total_write_cmds++;
        if (req->len < 1) {
            dir = MSP_DIR_ERROR;
            break;
        }
        {
            uint8_t v = req->payload[0];
            if (v & MSP_RATEPROFILE_MASK) {
                uint8_t idx = (uint8_t)(v & ~MSP_RATEPROFILE_MASK);
                if (idx >= MSP_RATE_PROFILE_COUNT) dir = MSP_DIR_ERROR;
                else fc->rate_profile = idx;
            } else {
                if (v >= MSP_PID_PROFILE_COUNT) dir = MSP_DIR_ERROR;
                else fc->pid_profile = v;
            }
        }
        olen = 0;
        break;

    case MSP_ACC_CALIBRATION:
        fc->acc_calib_count++;
        fc->total_write_cmds++;
        if (fc->reject_acc_calib) {
            dir = MSP_DIR_ERROR;
            break;
        }
        fc->arming_disable_flags &= ~(1u << 23); /* clear ACC_CALIB flag */
        olen = 0;
        break;

    case MSP_EEPROM_WRITE:
        fc->eeprom_write_count++;
        fc->total_write_cmds++;
        snprintf(fc->name_eeprom, sizeof fc->name_eeprom, "%s", fc->name_ram);
        fc->vtx_eeprom = fc->vtx_ram;
        fc->pid_profile_eeprom = fc->pid_profile;
        fc->rate_profile_eeprom = fc->rate_profile;
        memcpy(fc->rc_eeprom, fc->rc_ram, sizeof fc->rc_ram);
        memcpy(fc->pid_eeprom, fc->pid_ram, sizeof fc->pid_ram);
        memcpy(fc->bat_eeprom, fc->bat_ram, sizeof fc->bat_ram);
        olen = 0;
        break;

    case MSP_REBOOT:
        fc->total_write_cmds++;
        if (req->len >= 1 && req->payload[0] == MSP_REBOOT_BOOTLOADER_ROM) {
            fc->dfu_count++;
        } else {
            fc->reboot_count++;
            /* Firmware reboot discards unsaved RAM changes and reloads EEPROM. */
            snprintf(fc->name_ram, sizeof fc->name_ram, "%s", fc->name_eeprom);
            fc->vtx_ram = fc->vtx_eeprom;
            fc->pid_profile = fc->pid_profile_eeprom;
            fc->rate_profile = fc->rate_profile_eeprom;
            memcpy(fc->rc_ram, fc->rc_eeprom, sizeof fc->rc_ram);
            memcpy(fc->pid_ram, fc->pid_eeprom, sizeof fc->pid_ram);
            memcpy(fc->bat_ram, fc->bat_eeprom, sizeof fc->bat_ram);
        }
        *drop_after = fc->disconnect_on_reboot;
        olen = 0;
        break;

    default:
        dir = MSP_DIR_ERROR;
        olen = 0;
        break;
    }

    send_msp(fc, fd, dir, req->cmd, out, olen);
    pthread_mutex_unlock(&fc->mu);
}

static void *worker_main(void *arg) {
    mock_fc *fc = arg;
    msp_parser parser;
    msp_parser_init(&parser);
    uint8_t buf[256];

    for (;;) {
        pthread_mutex_lock(&fc->mu);
        if (fc->cmd_disconnect) {
            if (fc->fd >= 0) {
                close(fc->fd);
                fc->fd = -1;
            }
            fc->cmd_disconnect = 0;
            msp_parser_init(&parser);
            pthread_cond_broadcast(&fc->cv);
        }
        if (fc->cmd_reconnect) {
            if (fc->fd >= 0) close(fc->fd);
            fc->fd = fc->pending_fd;
            fc->pending_fd = -1;
            fc->is_pty = 1;
            fc->cmd_reconnect = 0;
            msp_parser_init(&parser);
            pthread_cond_broadcast(&fc->cv);
        }
        int stop = fc->stop;
        int fd = fc->fd;
        pthread_mutex_unlock(&fc->mu);
        if (stop) break;

        struct pollfd pf[2];
        nfds_t nfds = 1;
        pf[0].fd = fc->ctrl_pipe[0];
        pf[0].events = POLLIN;
        pf[0].revents = 0;
        if (fd >= 0) {
            pf[1].fd = fd;
            pf[1].events = POLLIN;
            pf[1].revents = 0;
            nfds = 2;
        }

        int pr = poll(pf, nfds, 250);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pf[0].revents & POLLIN) {
            uint8_t drain[32];
            ssize_t r = read(fc->ctrl_pipe[0], drain, sizeof drain);
            (void)r;
            msp_parser_init(&parser);
            continue;
        }
        if (nfds < 2) continue;

        if (pf[1].revents & POLLIN) {
            ssize_t n = read(fd, buf, sizeof buf);
            if (n > 0) {
                for (ssize_t i = 0; i < n; i++) {
                    msp_frame frame;
                    int res = msp_parser_feed(&parser, buf[i], &frame);
                    if (res == MSP_PARSE_FRAME && frame.dir == MSP_DIR_REQUEST) {
                        int drop_after = 0;
                        handle_frame(fc, fd, &frame, &drop_after);
                        if (drop_after) {
                            pthread_mutex_lock(&fc->mu);
                            if (fc->fd == fd) {
                                close(fc->fd);
                                fc->fd = -1;
                            }
                            pthread_mutex_unlock(&fc->mu);
                            break;
                        }
                    }
                }
            } else if (n == 0) {
                /* Peer closed socketpair; for PTYs wait until re-opened or stopped. */
                if (!fc->is_pty) {
                    pthread_mutex_lock(&fc->mu);
                    if (fc->fd == fd) {
                        close(fc->fd);
                        fc->fd = -1;
                    }
                    pthread_mutex_unlock(&fc->mu);
                }
            } else if (errno == EIO && fc->is_pty) {
                /* On Linux PTY master, EIO means no slave currently open; wait briefly. */
                struct pollfd w = { .fd = fc->ctrl_pipe[0], .events = POLLIN, .revents = 0 };
                poll(&w, 1, 20);
            }
        } else if (pf[1].revents & (POLLHUP | POLLERR | POLLNVAL)) {
            if (fc->is_pty) {
                /* Slave closed; keep PTY master open so a reconnect can open the same slave. */
                struct pollfd w = { .fd = fc->ctrl_pipe[0], .events = POLLIN, .revents = 0 };
                poll(&w, 1, 20);
            } else {
                pthread_mutex_lock(&fc->mu);
                if (fc->fd == fd) {
                    close(fc->fd);
                    fc->fd = -1;
                }
                pthread_mutex_unlock(&fc->mu);
            }
        }
    }
    return NULL;
}

static int open_pty_master(char *slave_out, size_t cap) {
    int mfd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (mfd < 0) return -1;
    if (grantpt(mfd) < 0 || unlockpt(mfd) < 0 || ptsname_r(mfd, slave_out, cap) != 0) {
        close(mfd);
        return -1;
    }
    struct termios tio;
    if (tcgetattr(mfd, &tio) == 0) {
        cfmakeraw(&tio);
        tcsetattr(mfd, TCSANOW, &tio);
    }
    int flags = fcntl(mfd, F_GETFL, 0);
    if (flags >= 0) fcntl(mfd, F_SETFL, flags | O_NONBLOCK);
    return mfd;
}

void mock_fc_init(mock_fc *fc) {
    memset(fc, 0, sizeof *fc);
    fc->fd = -1;
    fc->pending_fd = -1;
    fc->ctrl_pipe[0] = -1;
    fc->ctrl_pipe[1] = -1;
    pthread_mutex_init(&fc->mu, NULL);
    pthread_cond_init(&fc->cv, NULL);

    fc->api_major = 1;
    fc->api_minor = 46;
    snprintf(fc->variant, sizeof fc->variant, "BTFL");
    fc->fc_major = 4;
    fc->fc_minor = 5;
    fc->fc_patch = 1;
    snprintf(fc->board_id, sizeof fc->board_id, "S405");
    snprintf(fc->target_name, sizeof fc->target_name, "SPEEDYBEEF405V4");
    fc->hw_rev = 4;

    fc->armed = 0;
    fc->arming_disable_flags = (1u << 16) | (1u << 7); /* MSP | THROTTLE */
    fc->cpu_load = 14;
    fc->cycle_time_us = 125;
    fc->pid_profile = 0;
    fc->pid_profile_eeprom = 0;
    fc->rate_profile = 0;
    fc->rate_profile_eeprom = 0;

    fc->vbat_cv = 1624; /* 16.24 V (4S LiPo) */
    fc->mah_drawn = 142;
    fc->rssi = 1012;
    fc->amperage_ca = 82; /* 0.82 A */

    snprintf(fc->name_ram, sizeof fc->name_ram, "BFQUAD");
    snprintf(fc->name_eeprom, sizeof fc->name_eeprom, "BFQUAD");

    fc->vtx_ram = (msp_vtx_config){
        .vtx_type = 3, /* SmartAudio */
        .band = 5,     /* Raceband R */
        .channel = 5,  /* R5 = 5806 MHz */
        .power = 3,
        .pit_mode = 0,
        .freq_mhz = 5806,
        .device_ready = 1,
        .low_power_disarm = 1,
        .pit_mode_freq = 5658,
        .table_available = 1,
        .table_bands = 5,
        .table_channels = 8,
        .table_power_levels = 5,
        .valid = 1,
    };
    fc->vtx_eeprom = fc->vtx_ram;

    /* Betaflight 4.5 default-ish RC tuning (3 rate profiles x 24 bytes) with sentinel untouched fields */
    memset(fc->rc_ram, 0, sizeof fc->rc_ram);
    for (int p = 0; p < MSP_RATE_PROFILE_COUNT; p++) {
        uint8_t *r = fc->rc_ram[p];
        r[5]  = 35;  /* dynThrPID (TPA sentinel) */
        r[6]  = 50;  /* thrMid sentinel */
        r[7]  = 20;  /* thrExpo sentinel */
        write_u16(r + 8, 1350); /* tpa_breakpoint sentinel */
        write_u16(r + 16, 1998);
        write_u16(r + 18, 1998);
        write_u16(r + 20, 1998);
        r[22] = 0;   /* Betaflight rates */
        r[23] = 35;  /* throttle hover sentinel */
    }
    /* Rate Profile #1 (idx 0) */
    fc->rc_ram[0][0]  = 100; fc->rc_ram[0][1]  = 10; fc->rc_ram[0][2]  = 70;
    fc->rc_ram[0][3]  = 70;  fc->rc_ram[0][4]  = 65; fc->rc_ram[0][10] = 5;
    fc->rc_ram[0][11] = 100; fc->rc_ram[0][12] = 100; fc->rc_ram[0][13] = 10;
    fc->rc_ram[0][14] = MSP_THR_LIMIT_SCALE; fc->rc_ram[0][15] = 95;
    /* Rate Profile #2 (idx 1) */
    fc->rc_ram[1][0]  = 120; fc->rc_ram[1][1]  = 15; fc->rc_ram[1][2]  = 75;
    fc->rc_ram[1][3]  = 75;  fc->rc_ram[1][4]  = 70; fc->rc_ram[1][10] = 10;
    fc->rc_ram[1][11] = 115; fc->rc_ram[1][12] = 120; fc->rc_ram[1][13] = 15;
    fc->rc_ram[1][14] = MSP_THR_LIMIT_CLIP; fc->rc_ram[1][15] = 80;
    /* Rate Profile #3 (idx 2) */
    fc->rc_ram[2][0]  = 85;  fc->rc_ram[2][1]  = 20; fc->rc_ram[2][2]  = 60;
    fc->rc_ram[2][3]  = 60;  fc->rc_ram[2][4]  = 55; fc->rc_ram[2][10] = 12;
    fc->rc_ram[2][11] = 85;  fc->rc_ram[2][12] = 85;  fc->rc_ram[2][13] = 20;
    fc->rc_ram[2][14] = MSP_THR_LIMIT_OFF; fc->rc_ram[2][15] = 100;
    memcpy(fc->rc_eeprom, fc->rc_ram, sizeof fc->rc_ram);

    /* Betaflight PIDs (3 PID profiles x 30 bytes: 10 items x 3) */
    memset(fc->pid_ram, 0, sizeof fc->pid_ram);
    for (int p = 0; p < MSP_PID_PROFILE_COUNT; p++) {
        uint8_t *pd = fc->pid_ram[p];
        /* Sentinel non-RPY PIDs (Level, Mag, etc.) to verify they are preserved verbatim */
        pd[21] = 50; pd[22] = 50; pd[23] = 75;
        pd[24] = 40; pd[27] = 55; pd[29] = 99;
    }
    /* PID Profile #1 (idx 0) */
    fc->pid_ram[0][0] = 45; fc->pid_ram[0][1] = 85; fc->pid_ram[0][2] = 30;
    fc->pid_ram[0][3] = 47; fc->pid_ram[0][4] = 90; fc->pid_ram[0][5] = 34;
    fc->pid_ram[0][6] = 45; fc->pid_ram[0][7] = 85; fc->pid_ram[0][8] = 0;
    /* PID Profile #2 (idx 1) */
    fc->pid_ram[1][0] = 55; fc->pid_ram[1][1] = 90; fc->pid_ram[1][2] = 38;
    fc->pid_ram[1][3] = 58; fc->pid_ram[1][4] = 95; fc->pid_ram[1][5] = 42;
    fc->pid_ram[1][6] = 50; fc->pid_ram[1][7] = 88; fc->pid_ram[1][8] = 2;
    /* PID Profile #3 (idx 2) */
    fc->pid_ram[2][0] = 38; fc->pid_ram[2][1] = 75; fc->pid_ram[2][2] = 25;
    fc->pid_ram[2][3] = 40; fc->pid_ram[2][4] = 80; fc->pid_ram[2][5] = 28;
    fc->pid_ram[2][6] = 42; fc->pid_ram[2][7] = 78; fc->pid_ram[2][8] = 0;
    memcpy(fc->pid_eeprom, fc->pid_ram, sizeof fc->pid_ram);

    /* Betaflight Battery Config (API 1.41+ 13 bytes: Min/Max/Warn + Capacity + Meter sources) */
    fc->bat_ram[0] = 33;  /* legacy vbat_min 3.3V */
    fc->bat_ram[1] = 43;  /* legacy vbat_max 4.3V */
    fc->bat_ram[2] = 35;  /* legacy vbat_warn 3.5V */
    write_u16(fc->bat_ram + 3, 1300); /* 1300 mAh */
    fc->bat_ram[5] = 1;   /* voltage_meter_source = ADC (untouched sentinel) */
    fc->bat_ram[6] = 3;   /* current_meter_source = ESC (untouched sentinel) */
    write_u16(fc->bat_ram + 7,  330); /* 3.30 V min */
    write_u16(fc->bat_ram + 9,  430); /* 4.30 V max */
    write_u16(fc->bat_ram + 11, 350); /* 3.50 V warn */
    memcpy(fc->bat_eeprom, fc->bat_ram, sizeof fc->bat_ram);
}

static int start_common(mock_fc *fc, int fd, int is_pty) {
    signal(SIGPIPE, SIG_IGN);
    if (pipe2(fc->ctrl_pipe, O_NONBLOCK | O_CLOEXEC) < 0) return -1;
    fc->fd = fd;
    fc->is_pty = is_pty;
    fc->stop = 0;
    fc->running = 1;
    if (pthread_create(&fc->thread, NULL, worker_main, fc) != 0) {
        fc->running = 0;
        close(fc->ctrl_pipe[0]);
        close(fc->ctrl_pipe[1]);
        fc->ctrl_pipe[0] = fc->ctrl_pipe[1] = -1;
        return -1;
    }
    return 0;
}

int mock_fc_start_pty(mock_fc *fc) {
    int mfd = open_pty_master(fc->pty_path, sizeof fc->pty_path);
    if (mfd < 0) return -1;
    if (start_common(fc, mfd, 1) < 0) {
        close(mfd);
        return -1;
    }
    return 0;
}

int mock_fc_start_socketpair(mock_fc *fc, int *client_fd_out) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sv) < 0) return -1;
    if (start_common(fc, sv[1], 0) < 0) {
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    *client_fd_out = sv[0];
    return 0;
}

void mock_fc_simulate_disconnect(mock_fc *fc) {
    pthread_mutex_lock(&fc->mu);
    if (fc->running) {
        fc->cmd_disconnect = 1;
        wake_worker(fc);
        while (fc->cmd_disconnect && !fc->stop) pthread_cond_wait(&fc->cv, &fc->mu);
    } else if (fc->fd >= 0) {
        close(fc->fd);
        fc->fd = -1;
    }
    pthread_mutex_unlock(&fc->mu);
}

int mock_fc_reconnect_pty(mock_fc *fc) {
    char next_path[128];
    int mfd = open_pty_master(next_path, sizeof next_path);
    if (mfd < 0) return -1;
    pthread_mutex_lock(&fc->mu);
    snprintf(fc->pty_path, sizeof fc->pty_path, "%s", next_path);
    if (fc->running) {
        fc->pending_fd = mfd;
        fc->cmd_reconnect = 1;
        wake_worker(fc);
        while (fc->cmd_reconnect && !fc->stop) pthread_cond_wait(&fc->cv, &fc->mu);
    } else {
        if (fc->fd >= 0) close(fc->fd);
        fc->fd = mfd;
        fc->is_pty = 1;
    }
    pthread_mutex_unlock(&fc->mu);
    return 0;
}

void mock_fc_stop(mock_fc *fc) {
    if (!fc) return;
    if (fc->running) {
        pthread_mutex_lock(&fc->mu);
        fc->stop = 1;
        pthread_cond_broadcast(&fc->cv);
        pthread_mutex_unlock(&fc->mu);
        wake_worker(fc);
        pthread_join(fc->thread, NULL);
        fc->running = 0;
    }
    if (fc->fd >= 0) { close(fc->fd); fc->fd = -1; }
    if (fc->pending_fd >= 0) { close(fc->pending_fd); fc->pending_fd = -1; }
    if (fc->ctrl_pipe[0] >= 0) { close(fc->ctrl_pipe[0]); fc->ctrl_pipe[0] = -1; }
    if (fc->ctrl_pipe[1] >= 0) { close(fc->ctrl_pipe[1]); fc->ctrl_pipe[1] = -1; }
    pthread_cond_destroy(&fc->cv);
    pthread_mutex_destroy(&fc->mu);
}

void mock_fc_set_armed(mock_fc *fc, int armed) {
    pthread_mutex_lock(&fc->mu);
    fc->armed = armed ? 1 : 0;
    pthread_mutex_unlock(&fc->mu);
}

void mock_fc_set_arming_flags(mock_fc *fc, uint32_t flags) {
    pthread_mutex_lock(&fc->mu);
    fc->arming_disable_flags = flags;
    pthread_mutex_unlock(&fc->mu);
}

void mock_fc_set_vbat(mock_fc *fc, uint16_t vbat_cv) {
    pthread_mutex_lock(&fc->mu);
    fc->vbat_cv = vbat_cv;
    pthread_mutex_unlock(&fc->mu);
}

void mock_fc_set_reject_status_ex(mock_fc *fc, int reject) {
    pthread_mutex_lock(&fc->mu);
    fc->reject_status_ex = reject ? 1 : 0;
    pthread_mutex_unlock(&fc->mu);
}

void mock_fc_set_reject_acc_calib(mock_fc *fc, int reject) {
    pthread_mutex_lock(&fc->mu);
    fc->reject_acc_calib = reject ? 1 : 0;
    pthread_mutex_unlock(&fc->mu);
}

void mock_fc_set_disconnect_on_reboot(mock_fc *fc, int on) {
    pthread_mutex_lock(&fc->mu);
    fc->disconnect_on_reboot = on ? 1 : 0;
    pthread_mutex_unlock(&fc->mu);
}
