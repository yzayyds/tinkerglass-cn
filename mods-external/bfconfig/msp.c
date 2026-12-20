/*
 * msp.c — Betaflight MSP v1 parser, encoder, non-blocking USB serial transport,
 *         disconnect handling, and armed-state write interlock.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "msp.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ---- Monotonic clock ----------------------------------------------------- */

static int64_t mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- Little-endian helpers ----------------------------------------------- */

static inline uint16_t read_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline int16_t read_s16_le(const uint8_t *p) {
    return (int16_t)read_u16_le(p);
}

static inline uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void write_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void copy_ascii_clean(char *dst, size_t cap, const uint8_t *src, size_t n) {
    if (!cap) return;
    size_t k = n < cap - 1 ? n : cap - 1;
    size_t out = 0;
    for (size_t i = 0; i < k; i++) {
        uint8_t ch = src[i];
        if (ch == 0) break;
        dst[out++] = (ch >= 32 && ch <= 126) ? (char)ch : '?';
    }
    dst[out] = 0;
}

/* ---- Canonical tables ---------------------------------------------------- */

static const char VTX_BAND_LETTERS[MSP_VTX_BAND_COUNT] = { 'A', 'B', 'E', 'F', 'R' };

static const char *const VTX_BAND_NAMES[MSP_VTX_BAND_COUNT] = {
    "Boscam A", "Boscam B", "Boscam E", "Fatshark", "Raceband",
};

static const uint16_t VTX_FREQ_TABLE[MSP_VTX_BAND_COUNT][MSP_VTX_CHAN_COUNT] = {
    { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 }, /* A */
    { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 }, /* B */
    { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 }, /* E */
    { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 }, /* F */
    { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 }, /* R */
};

static const char *const ARMING_FLAG_NAMES[] = {
    "NO_GYRO",         /* 0 */
    "FAILSAFE",        /* 1 */
    "RX_FAILSAFE",     /* 2 */
    "BAD_RX_RECV",     /* 3 */
    "BOXFAILSAFE",     /* 4 */
    "RUNAWAY",         /* 5 */
    "CRASH",           /* 6 */
    "THROTTLE",        /* 7 */
    "ANGLE",           /* 8 */
    "BOOT_GRACE",      /* 9 */
    "NOPREARM",        /* 10 */
    "LOAD",            /* 11 */
    "CALIB",           /* 12 */
    "CLI",             /* 13 */
    "CMS",             /* 14 */
    "BST",             /* 15 */
    "MSP",             /* 16 */
    "PARALYZE",        /* 17 */
    "GPS",             /* 18 */
    "RESC",            /* 19 */
    "RPMFILTER",       /* 20 */
    "REBOOT_REQ",      /* 21 */
    "DSHOT_BB",        /* 22 */
    "ACC_CALIB",       /* 23 */
    "MOTOR_PROTO",     /* 24 */
    "ARM_SWITCH",      /* 25 */
};

static const char *const AUTO_PORTS[] = {
    "/dev/ttyACM0", "/dev/ttyACM1", "/dev/ttyACM2", "/dev/ttyACM3",
    "/dev/ttyUSB0", "/dev/ttyUSB1", "/dev/ttyUSB2", "/dev/ttyUSB3",
};

char msp_vtx_band_letter(uint8_t band) {
    if (band >= 1 && band <= MSP_VTX_BAND_COUNT) return VTX_BAND_LETTERS[band - 1];
    return '?';
}

const char *msp_vtx_band_name(uint8_t band) {
    if (band >= 1 && band <= MSP_VTX_BAND_COUNT) return VTX_BAND_NAMES[band - 1];
    return "Custom";
}

uint16_t msp_vtx_freq_mhz(uint8_t band, uint8_t channel) {
    if (band >= 1 && band <= MSP_VTX_BAND_COUNT && channel >= 1 && channel <= MSP_VTX_CHAN_COUNT)
        return VTX_FREQ_TABLE[band - 1][channel - 1];
    return 0;
}

uint8_t msp_vtx_max_power(const msp_vtx_config *cfg) {
    if (cfg && cfg->table_power_levels >= 1 && cfg->table_power_levels <= 8)
        return cfg->table_power_levels;
    return MSP_VTX_DEFAULT_POWER_LEVELS;
}

const char *msp_vtx_type_name(uint8_t vtx_type) {
    switch (vtx_type) {
    case 0:    return "Unsupported";
    case 1:    return "RTC6705";
    case 3:    return "SmartAudio";
    case 4:    return "Tramp";
    case 5:    return "MSP VTX";
    case 0xff: return "Unknown";
    default:   return "VTX";
    }
}

const char *msp_rates_type_name(uint8_t rates_type) {
    switch (rates_type) {
    case 0:  return "Betaflight";
    case 1:  return "Raceflight";
    case 2:  return "KISS";
    case 3:  return "Actual";
    case 4:  return "Quick";
    default: return "Unknown";
    }
}

const char *msp_throttle_limit_name(uint8_t limit_type) {
    switch (limit_type) {
    case MSP_THR_LIMIT_OFF:   return "Off";
    case MSP_THR_LIMIT_SCALE: return "Scale";
    case MSP_THR_LIMIT_CLIP:  return "Clip";
    default:                  return "Unknown";
    }
}

const char *msp_voltage_meter_source_name(uint8_t src) {
    switch (src) {
    case 0:  return "None";
    case 1:  return "ADC";
    case 2:  return "ESC";
    default: return "Other";
    }
}

const char *msp_current_meter_source_name(uint8_t src) {
    switch (src) {
    case 0:  return "None";
    case 1:  return "ADC";
    case 2:  return "Virtual";
    case 3:  return "ESC";
    case 4:  return "MSP";
    default: return "Other";
    }
}

void msp_format_arming_flags(uint32_t flags, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (flags == 0) {
        snprintf(out, cap, "None (ready)");
        return;
    }
    size_t pos = 0;
    size_t count = sizeof ARMING_FLAG_NAMES / sizeof ARMING_FLAG_NAMES[0];
    int added = 0;
    for (size_t bit = 0; bit < 32; bit++) {
        if (!(flags & (1u << bit))) continue;
        char fallback[16];
        const char *name;
        if (bit < count) {
            name = ARMING_FLAG_NAMES[bit];
        } else {
            snprintf(fallback, sizeof fallback, "BIT%u", (unsigned)bit);
            name = fallback;
        }
        int n = snprintf(out + pos, cap - pos, "%s%s", added ? ", " : "", name);
        if (n < 0) break;
        if ((size_t)n >= cap - pos) {
            /* Cleanly indicate truncation when many flags are set. */
            if (cap >= 4) {
                out[cap - 4] = '.';
                out[cap - 3] = '.';
                out[cap - 2] = '.';
                out[cap - 1] = 0;
            }
            return;
        }
        pos += (size_t)n;
        added++;
    }
}

const char *msp_err_str(int err) {
    switch (err) {
    case MSP_OK:               return "OK";
    case MSP_ERR_ARGS:         return "Invalid argument";
    case MSP_ERR_IO:           return "Serial I/O error";
    case MSP_ERR_TIMEOUT:      return "FC response timeout";
    case MSP_ERR_DISCONNECTED: return "USB FC disconnected";
    case MSP_ERR_CRC:          return "MSP checksum mismatch";
    case MSP_ERR_PROTO:        return "Malformed MSP payload";
    case MSP_ERR_FC_ERROR:     return "Command rejected by FC";
    case MSP_ERR_ARMED:        return "Blocked: FC is ARMED";
    case MSP_ERR_NOT_OPEN:     return "FC port not open";
    case MSP_ERR_NO_PORT:      return "No USB FC port found";
    default:                   return "MSP error";
    }
}

int msp_is_write_cmd(uint8_t cmd) {
    switch (cmd) {
    case MSP_SET_NAME:
    case MSP_SET_BATTERY_CONFIG:
    case MSP_SET_VTX_CONFIG:
    case MSP_SET_PID:
    case MSP_SET_RC_TUNING:
    case MSP_ACC_CALIBRATION:
    case MSP_SELECT_SETTING:
    case MSP_EEPROM_WRITE:
    case MSP_REBOOT:
        return 1;
    default:
        return 0;
    }
}

/* ---- MSP v1 framing & parser --------------------------------------------- */

enum {
    ST_DOLLAR = 0,
    ST_M,
    ST_DIR,
    ST_LEN,
    ST_CMD,
    ST_PAYLOAD,
    ST_CRC,
};

void msp_parser_init(msp_parser *p) {
    if (!p) return;
    memset(p, 0, sizeof *p);
    p->state = ST_DOLLAR;
}

int msp_encode_frame(uint8_t dir, uint8_t cmd, const uint8_t *payload, uint8_t len,
                     uint8_t *out, size_t out_cap) {
    if (!out || (len > 0 && !payload)) return MSP_ERR_ARGS;
    if (dir != MSP_DIR_REQUEST && dir != MSP_DIR_RESPONSE && dir != MSP_DIR_ERROR) return MSP_ERR_ARGS;
    size_t total = (size_t)MSP_FRAME_OVERHEAD + (size_t)len;
    if (out_cap < total) return MSP_ERR_ARGS;

    out[0] = '$';
    out[1] = 'M';
    out[2] = dir;
    out[3] = len;
    out[4] = cmd;
    uint8_t crc = len ^ cmd;
    for (size_t i = 0; i < (size_t)len; i++) {
        out[5 + i] = payload[i];
        crc ^= payload[i];
    }
    out[5 + (size_t)len] = crc;
    return (int)total;
}

int msp_parser_feed(msp_parser *p, uint8_t byte, msp_frame *out) {
    if (!p || !out) return MSP_PARSE_NEED_MORE;

    switch (p->state) {
    case ST_DOLLAR:
        if (byte == '$') p->state = ST_M;
        return MSP_PARSE_NEED_MORE;

    case ST_M:
        if (byte == 'M') p->state = ST_DIR;
        else if (byte == '$') p->state = ST_M;
        else p->state = ST_DOLLAR;
        return MSP_PARSE_NEED_MORE;

    case ST_DIR:
        if (byte == MSP_DIR_REQUEST || byte == MSP_DIR_RESPONSE || byte == MSP_DIR_ERROR) {
            p->dir = byte;
            p->state = ST_LEN;
        } else if (byte == '$') {
            p->state = ST_M;
        } else {
            p->state = ST_DOLLAR;
        }
        return MSP_PARSE_NEED_MORE;

    case ST_LEN:
        p->len = byte;
        p->crc = byte;
        p->idx = 0;
        p->state = ST_CMD;
        return MSP_PARSE_NEED_MORE;

    case ST_CMD:
        p->cmd = byte;
        p->crc ^= byte;
        p->state = p->len > 0 ? ST_PAYLOAD : ST_CRC;
        return MSP_PARSE_NEED_MORE;

    case ST_PAYLOAD:
        if (p->idx < MSP_MAX_PAYLOAD) {
            p->payload[p->idx++] = byte;
            p->crc ^= byte;
        }
        if (p->idx >= p->len) p->state = ST_CRC;
        return MSP_PARSE_NEED_MORE;

    case ST_CRC: {
        uint8_t expected = p->crc;
        p->state = ST_DOLLAR;
        if (byte != expected) {
            /* If the bad byte happened to be '$', allow immediate resync on next frame. */
            if (byte == '$') p->state = ST_M;
            return MSP_PARSE_BAD_CRC;
        }
        out->dir = p->dir;
        out->cmd = p->cmd;
        out->len = p->len;
        if (p->len > 0) memcpy(out->payload, p->payload, p->len);
        return MSP_PARSE_FRAME;
    }

    default:
        p->state = ST_DOLLAR;
        return MSP_PARSE_NEED_MORE;
    }
}

/* ---- Payload codecs ------------------------------------------------------ */

int msp_decode_api_version(const uint8_t *p, uint8_t len, msp_fc_info *info) {
    if (!p || !info || len < 3) return MSP_ERR_PROTO;
    info->msp_proto_ver = p[0];
    info->api_major = p[1];
    info->api_minor = p[2];
    return MSP_OK;
}

int msp_decode_fc_variant(const uint8_t *p, uint8_t len, msp_fc_info *info) {
    if (!p || !info || len < 4) return MSP_ERR_PROTO;
    copy_ascii_clean(info->variant, sizeof info->variant, p, 4);
    return MSP_OK;
}

int msp_decode_fc_version(const uint8_t *p, uint8_t len, msp_fc_info *info) {
    if (!p || !info || len < 3) return MSP_ERR_PROTO;
    info->fc_major = p[0];
    info->fc_minor = p[1];
    info->fc_patch = p[2];
    return MSP_OK;
}

int msp_decode_board_info(const uint8_t *p, uint8_t len, msp_fc_info *info) {
    if (!p || !info || len < 4) return MSP_ERR_PROTO;
    copy_ascii_clean(info->board_id, sizeof info->board_id, p, 4);
    info->hw_rev = len >= 6 ? read_u16_le(p + 4) : 0;
    info->target_name[0] = 0;
    if (len >= 9) {
        uint8_t tlen = p[8];
        if (tlen > 0 && (size_t)9 + (size_t)tlen <= (size_t)len)
            copy_ascii_clean(info->target_name, sizeof info->target_name, p + 9, tlen);
    }
    return MSP_OK;
}

int msp_decode_status(uint8_t cmd, const uint8_t *p, uint8_t len, msp_status_info *out) {
    if (!p || !out || len < 11) return MSP_ERR_PROTO;
    memset(out, 0, sizeof *out);
    out->cycle_time_us = read_u16_le(p + 0);
    out->i2c_errors = read_u16_le(p + 2);
    out->sensors = read_u16_le(p + 4);
    out->flight_mode_flags = read_u32_le(p + 6);
    out->pid_profile = p[10];
    out->armed = (out->flight_mode_flags & MSP_MODE_ARMED) != 0;
    out->valid = 1;

    if (len >= 13) out->cpu_load = read_u16_le(p + 11);
    if (cmd == MSP_STATUS_EX && len >= 15) {
        out->rate_profile = p[14];
    }
    if (len >= 16) {
        uint8_t extra_fm_bytes = p[15];
        size_t off = (size_t)16 + (size_t)extra_fm_bytes;
        if (off + 5 <= (size_t)len) {
            /* p[off] is arming_disable_flags_count; followed by u32 arming_disable_flags */
            out->arming_disable_flags = read_u32_le(p + off + 1);
            out->has_extended = 1;
        }
    }
    return MSP_OK;
}

int msp_decode_analog(const uint8_t *p, uint8_t len, msp_analog_info *out) {
    if (!p || !out || len < 7) return MSP_ERR_PROTO;
    memset(out, 0, sizeof *out);
    uint8_t vbat_dv = p[0];
    out->mah_drawn = read_u16_le(p + 1);
    out->rssi = read_u16_le(p + 3);
    out->amperage_ca = read_s16_le(p + 5);
    out->vbat_cv = len >= 9 ? read_u16_le(p + 7) : (uint16_t)vbat_dv * 10u;
    out->valid = 1;
    return MSP_OK;
}

int msp_decode_vtx_config(const uint8_t *p, uint8_t len, msp_vtx_config *out) {
    if (!p || !out || len < 5) return MSP_ERR_PROTO;
    memset(out, 0, sizeof *out);
    out->vtx_type = p[0];
    out->band = p[1];
    out->channel = p[2];
    out->power = p[3];
    out->pit_mode = p[4] ? 1 : 0;
    if (len >= 7) out->freq_mhz = read_u16_le(p + 5);
    if (len >= 8) out->device_ready = p[7] ? 1 : 0;
    if (len >= 9) out->low_power_disarm = p[8];
    if (len >= 11) out->pit_mode_freq = read_u16_le(p + 9);
    if (len >= 12) out->table_available = p[11] ? 1 : 0;
    if (len >= 13) out->table_bands = p[12];
    if (len >= 14) out->table_channels = p[13];
    if (len >= 15) out->table_power_levels = p[14];
    if (out->freq_mhz == 0 && out->band >= 1 && out->channel >= 1)
        out->freq_mhz = msp_vtx_freq_mhz(out->band, out->channel);
    out->valid = 1;
    return MSP_OK;
}

int msp_encode_set_vtx_config(const msp_vtx_config *cfg, uint8_t *out, size_t cap) {
    if (!cfg || !out || cap < 9) return MSP_ERR_ARGS;
    if (cfg->band < 1 || cfg->band > MSP_VTX_BAND_COUNT) return MSP_ERR_ARGS;
    if (cfg->channel < 1 || cfg->channel > MSP_VTX_CHAN_COUNT) return MSP_ERR_ARGS;
    uint8_t max_pwr = msp_vtx_max_power(cfg);
    if (cfg->power < 1 || cfg->power > max_pwr) return MSP_ERR_ARGS;

    /* 9-byte Betaflight API 1.42+ format: preserves VTX table untouched (no bytes 11..14). */
    uint16_t idx = (uint16_t)((cfg->band - 1u) * MSP_VTX_CHAN_COUNT + (cfg->channel - 1u));
    write_u16_le(out + 0, idx);
    out[2] = cfg->power;
    out[3] = cfg->pit_mode ? 1u : 0u;
    out[4] = cfg->low_power_disarm;
    write_u16_le(out + 5, cfg->pit_mode_freq);
    out[7] = cfg->band;
    out[8] = cfg->channel;
    return 9;
}

int msp_decode_rc_tuning(const uint8_t *p, uint8_t len, msp_rc_tuning *out) {
    if (!p || !out || len < 11) return MSP_ERR_PROTO;
    memset(out, 0, sizeof *out);
    uint8_t keep = len <= sizeof out->raw ? len : (uint8_t)sizeof out->raw;
    memcpy(out->raw, p, keep);
    out->raw_len = keep;

    out->rc_rate[MSP_AXIS_ROLL]     = p[0];
    out->expo[MSP_AXIS_ROLL]        = p[1];
    out->super_rate[MSP_AXIS_ROLL]  = p[2];
    out->super_rate[MSP_AXIS_PITCH] = p[3];
    out->super_rate[MSP_AXIS_YAW]   = p[4];
    out->expo[MSP_AXIS_YAW]         = p[10];
    out->rc_rate[MSP_AXIS_YAW]      = len >= 12 ? p[11] : p[0];
    out->rc_rate[MSP_AXIS_PITCH]    = len >= 13 ? p[12] : p[0];
    out->expo[MSP_AXIS_PITCH]       = len >= 14 ? p[13] : p[1];
    if (len >= 16) {
        out->has_throttle_limit = 1;
        out->throttle_limit_type = p[14] < MSP_THR_LIMIT_COUNT ? p[14] : MSP_THR_LIMIT_OFF;
        uint8_t pct = p[15];
        if (pct < MSP_THR_LIMIT_MIN_PCT) pct = MSP_THR_LIMIT_MIN_PCT;
        if (pct > MSP_THR_LIMIT_MAX_PCT) pct = MSP_THR_LIMIT_MAX_PCT;
        out->throttle_limit_percent = pct;
    } else {
        out->has_throttle_limit = 0;
        out->throttle_limit_type = MSP_THR_LIMIT_OFF;
        out->throttle_limit_percent = MSP_THR_LIMIT_MAX_PCT;
    }
    out->rates_type                 = len >= 23 ? p[22] : 0;
    out->valid = 1;
    return MSP_OK;
}

int msp_encode_set_rc_tuning(const msp_rc_tuning *rc, uint8_t *out, size_t cap) {
    if (!rc || !out) return MSP_ERR_ARGS;
    if (rc->has_throttle_limit) {
        if (rc->throttle_limit_type >= MSP_THR_LIMIT_COUNT) return MSP_ERR_ARGS;
        if (rc->throttle_limit_percent < MSP_THR_LIMIT_MIN_PCT ||
            rc->throttle_limit_percent > MSP_THR_LIMIT_MAX_PCT)
            return MSP_ERR_ARGS;
    }
    uint8_t min_len = rc->has_throttle_limit ? 16 : 14;
    uint8_t len = rc->raw_len >= min_len ? rc->raw_len : min_len;
    if (len > sizeof rc->raw || cap < len) return MSP_ERR_ARGS;
    memset(out, 0, len);
    if (rc->raw_len > 0) {
        uint8_t n = rc->raw_len < len ? rc->raw_len : len;
        memcpy(out, rc->raw, n);
    }
    out[0]  = rc->rc_rate[MSP_AXIS_ROLL];
    out[1]  = rc->expo[MSP_AXIS_ROLL];
    out[2]  = rc->super_rate[MSP_AXIS_ROLL];
    out[3]  = rc->super_rate[MSP_AXIS_PITCH];
    out[4]  = rc->super_rate[MSP_AXIS_YAW];
    out[10] = rc->expo[MSP_AXIS_YAW];
    out[11] = rc->rc_rate[MSP_AXIS_YAW];
    out[12] = rc->rc_rate[MSP_AXIS_PITCH];
    out[13] = rc->expo[MSP_AXIS_PITCH];
    if (len >= 16 && rc->has_throttle_limit) {
        out[14] = rc->throttle_limit_type;
        out[15] = rc->throttle_limit_percent;
    }
    if (len >= 23) out[22] = rc->rates_type;
    return (int)len;
}

int msp_decode_pid(const uint8_t *p, uint8_t len, msp_pid_config *out) {
    if (!p || !out || len < 9) return MSP_ERR_PROTO;
    memset(out, 0, sizeof *out);
    uint8_t keep = len <= sizeof out->raw ? len : (uint8_t)sizeof out->raw;
    memcpy(out->raw, p, keep);
    out->raw_len = keep;

    for (int a = 0; a < MSP_AXIS_COUNT; a++) {
        out->p[a] = p[a * 3 + 0];
        out->i[a] = p[a * 3 + 1];
        out->d[a] = p[a * 3 + 2];
    }
    out->valid = 1;
    return MSP_OK;
}

int msp_encode_set_pid(const msp_pid_config *pid, uint8_t *out, size_t cap) {
    if (!pid || !out) return MSP_ERR_ARGS;
    uint8_t len = pid->raw_len >= 9 ? pid->raw_len : 30;
    if (len > sizeof pid->raw || cap < len) return MSP_ERR_ARGS;
    memset(out, 0, len);
    if (pid->raw_len > 0) {
        uint8_t n = pid->raw_len < len ? pid->raw_len : len;
        memcpy(out, pid->raw, n);
    }
    for (int a = 0; a < MSP_AXIS_COUNT; a++) {
        out[a * 3 + 0] = pid->p[a];
        out[a * 3 + 1] = pid->i[a];
        out[a * 3 + 2] = pid->d[a];
    }
    return (int)len;
}

static const char NAME_CHARSET[] =
    " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.abcdefghijklmnopqrstuvwxyz";

char msp_name_step_char(char current, int delta) {
    size_t n = sizeof NAME_CHARSET - 1;
    int idx = 0;
    const char *hit = strchr(NAME_CHARSET, current);
    if (hit) idx = (int)(hit - NAME_CHARSET);
    int next = (idx + delta) % (int)n;
    if (next < 0) next += (int)n;
    return NAME_CHARSET[next];
}

int msp_decode_name(const uint8_t *p, uint8_t len, char *out, size_t cap) {
    if (!out || cap == 0 || (len > 0 && !p)) return MSP_ERR_ARGS;
    size_t n = len > MSP_NAME_MAX_LEN ? MSP_NAME_MAX_LEN : (size_t)len;
    if (n > cap - 1) n = cap - 1;
    if (n > 0) copy_ascii_clean(out, cap, p, n);
    else out[0] = 0;
    /* Trim trailing whitespace from FC response for consistent editing/display. */
    size_t end = strlen(out);
    while (end > 0 && out[end - 1] == ' ') out[--end] = 0;
    return MSP_OK;
}

int msp_encode_set_name(const char *name, uint8_t *out, size_t cap) {
    if (!name || !out) return MSP_ERR_ARGS;
    size_t len = strlen(name);
    if (len > MSP_NAME_MAX_LEN || len > cap) return MSP_ERR_ARGS;
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)name[i];
        if (ch < 32 || ch > 126) return MSP_ERR_ARGS;
        out[i] = ch;
    }
    return (int)len;
}

int msp_decode_battery_config(const uint8_t *p, uint8_t len, msp_battery_config *out) {
    if (!p || !out || len < 7) return MSP_ERR_PROTO;
    memset(out, 0, sizeof *out);
    uint8_t keep = len <= sizeof out->raw ? len : (uint8_t)sizeof out->raw;
    memcpy(out->raw, p, keep);
    out->raw_len = keep;

    out->capacity_mah = read_u16_le(p + 3);
    out->voltage_meter_source = p[5];
    out->current_meter_source = p[6];
    if (len >= 13) {
        out->has_16bit_voltage = 1;
        out->vbat_min_cell_cv  = read_u16_le(p + 7);
        out->vbat_max_cell_cv  = read_u16_le(p + 9);
        out->vbat_warn_cell_cv = read_u16_le(p + 11);
    } else {
        out->has_16bit_voltage = 0;
        out->vbat_min_cell_cv  = (uint16_t)p[0] * 10u;
        out->vbat_max_cell_cv  = (uint16_t)p[1] * 10u;
        out->vbat_warn_cell_cv = (uint16_t)p[2] * 10u;
    }
    out->valid = 1;
    return MSP_OK;
}

int msp_encode_set_battery_config(const msp_battery_config *bat, uint8_t *out, size_t cap) {
    if (!bat || !out) return MSP_ERR_ARGS;
    if (bat->vbat_min_cell_cv < MSP_BAT_CELL_MIN_CV || bat->vbat_min_cell_cv > MSP_BAT_CELL_MAX_CV)
        return MSP_ERR_ARGS;
    if (bat->vbat_max_cell_cv < MSP_BAT_CELL_MIN_CV || bat->vbat_max_cell_cv > MSP_BAT_CELL_MAX_CV)
        return MSP_ERR_ARGS;
    if (bat->vbat_warn_cell_cv < MSP_BAT_CELL_MIN_CV || bat->vbat_warn_cell_cv > MSP_BAT_CELL_MAX_CV)
        return MSP_ERR_ARGS;

    uint8_t min_len = bat->has_16bit_voltage ? 13 : 7;
    uint8_t len = bat->raw_len >= min_len ? bat->raw_len : min_len;
    if (len > sizeof bat->raw || cap < len) return MSP_ERR_ARGS;

    memset(out, 0, len);
    if (bat->raw_len > 0) {
        uint8_t n = bat->raw_len < len ? bat->raw_len : len;
        memcpy(out, bat->raw, n);
    }
    out[0] = (uint8_t)((bat->vbat_min_cell_cv + 5u) / 10u);
    out[1] = (uint8_t)((bat->vbat_max_cell_cv + 5u) / 10u);
    out[2] = (uint8_t)((bat->vbat_warn_cell_cv + 5u) / 10u);
    write_u16_le(out + 3, bat->capacity_mah);
    out[5] = bat->voltage_meter_source;
    out[6] = bat->current_meter_source;
    if (len >= 13 && bat->has_16bit_voltage) {
        write_u16_le(out + 7, bat->vbat_min_cell_cv);
        write_u16_le(out + 9, bat->vbat_max_cell_cv);
        write_u16_le(out + 11, bat->vbat_warn_cell_cv);
    }
    return (int)len;
}

int msp_encode_select_setting(int is_rate, uint8_t profile_idx, uint8_t *out) {
    if (!out) return MSP_ERR_ARGS;
    uint8_t max_profiles = is_rate ? MSP_RATE_PROFILE_COUNT : MSP_PID_PROFILE_COUNT;
    if (profile_idx >= max_profiles) return MSP_ERR_ARGS;
    *out = is_rate ? (uint8_t)(MSP_RATEPROFILE_MASK | profile_idx) : profile_idx;
    return 1;
}

/* ---- Serial transport ---------------------------------------------------- */

static uint32_t g_next_session = 1;

static int is_disconnect_errno(int e) {
    return e == ENODEV || e == EIO || e == EPIPE || e == ENXIO ||
           e == EBADF || e == ECONNRESET || e == ENOTCONN;
}

static int configure_serial(int fd) {
    if (!isatty(fd)) return 0;
    struct termios tio;
    if (tcgetattr(fd, &tio) < 0) return -1;
    cfmakeraw(&tio);
    tio.c_cflag &= (tcflag_t)~(PARENB | CSTOPB | CSIZE | CRTSCTS);
    tio.c_cflag |= (tcflag_t)(CS8 | CREAD | CLOCAL);
    tio.c_iflag &= (tcflag_t)~(IXON | IXOFF | IXANY);
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;
    if (cfsetispeed(&tio, B115200) < 0 || cfsetospeed(&tio, B115200) < 0) return -1;
    if (tcsetattr(fd, TCSANOW, &tio) < 0) return -1;
    tcflush(fd, TCIOFLUSH);
    return 0;
}

static int set_nonblock_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;
    int fdflags = fcntl(fd, F_GETFD, 0);
    if (fdflags < 0 || fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC) < 0) return -1;
    return 0;
}

void msp_conn_init(msp_conn *c) {
    if (!c) return;
    memset(c, 0, sizeof *c);
    c->fd = -1;
    c->timeout_ms = MSP_DEFAULT_TIMEOUT_MS;
    msp_parser_init(&c->parser);
}

void msp_conn_close(msp_conn *c) {
    if (!c) return;
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->port[0] = 0;
    c->consec_timeouts = 0;
    c->rx_pos = 0;
    c->rx_len = 0;
    msp_parser_init(&c->parser);
}

int msp_conn_is_open(const msp_conn *c) {
    return c && c->fd >= 0;
}

int msp_conn_check_alive(const msp_conn *c) {
    if (!c || c->fd < 0) return 0;
    struct pollfd pfd = { .fd = c->fd, .events = 0, .revents = 0 };
    int r = poll(&pfd, 1, 0);
    if (r < 0) return errno == EINTR ? 1 : 0;
    if (r > 0 && (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))) return 0;
    return 1;
}

int msp_conn_attach_fd(msp_conn *c, int fd, const char *label) {
    if (!c || fd < 0) return MSP_ERR_ARGS;
    signal(SIGPIPE, SIG_IGN);
    msp_conn_close(c);
    if (set_nonblock_cloexec(fd) < 0) return MSP_ERR_IO;
    if (configure_serial(fd) < 0) return MSP_ERR_IO;

    c->fd = fd;
    snprintf(c->port, sizeof c->port, "%s", label && *label ? label : "fd");
    c->session_id = g_next_session++;
    if (c->session_id == 0) c->session_id = g_next_session++;
    c->consec_timeouts = 0;
    c->rx_pos = 0;
    c->rx_len = 0;
    msp_parser_init(&c->parser);
    return MSP_OK;
}

int msp_conn_open(msp_conn *c, const char *path) {
    if (!c || !path || !*path) return MSP_ERR_ARGS;
    signal(SIGPIPE, SIG_IGN);
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return is_disconnect_errno(errno) ? MSP_ERR_DISCONNECTED : MSP_ERR_NO_PORT;
    }
    int rc = msp_conn_attach_fd(c, fd, path);
    if (rc != MSP_OK) {
        close(fd);
        return rc;
    }
    return MSP_OK;
}

const char *msp_port_candidate(size_t index) {
    const char *env_port = getenv("BFCONFIG_PORT");
    if (env_port && *env_port) {
        return index == 0 ? env_port : NULL;
    }
    if (index < sizeof AUTO_PORTS / sizeof AUTO_PORTS[0]) {
        return AUTO_PORTS[index];
    }
    return NULL;
}

int msp_conn_open_auto(msp_conn *c) {
    if (!c) return MSP_ERR_ARGS;
    const char *env_port = getenv("BFCONFIG_PORT");
    if (env_port && *env_port) {
        return msp_conn_open(c, env_port);
    }
    for (size_t i = 0; i < sizeof AUTO_PORTS / sizeof AUTO_PORTS[0]; i++) {
        if (access(AUTO_PORTS[i], R_OK | W_OK) != 0) continue;
        if (msp_conn_open(c, AUTO_PORTS[i]) == MSP_OK) return MSP_OK;
    }
    return MSP_ERR_NO_PORT;
}

static int write_all_nb(msp_conn *c, const uint8_t *buf, size_t len, int timeout_ms) {
    int64_t deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : MSP_DEFAULT_TIMEOUT_MS);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(c->fd, buf + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n == 0) {
            msp_conn_close(c);
            return MSP_ERR_DISCONNECTED;
        }
        int e = errno;
        if (e == EINTR) continue;
        if (is_disconnect_errno(e)) {
            msp_conn_close(c);
            return MSP_ERR_DISCONNECTED;
        }
        if (e != EAGAIN && e != EWOULDBLOCK) return MSP_ERR_IO;

        int64_t rem = deadline - mono_ms();
        if (rem <= 0) return MSP_ERR_TIMEOUT;
        struct pollfd pfd = { .fd = c->fd, .events = POLLOUT, .revents = 0 };
        int pr = poll(&pfd, 1, (int)rem);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return MSP_ERR_IO;
        }
        if (pr == 0) return MSP_ERR_TIMEOUT;
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            msp_conn_close(c);
            return MSP_ERR_DISCONNECTED;
        }
    }
    return MSP_OK;
}

static int read_frame_nb(msp_conn *c, msp_frame *out, int timeout_ms) {
    int64_t deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : MSP_DEFAULT_TIMEOUT_MS);
    for (;;) {
        while (c->rx_pos < c->rx_len) {
            int res = msp_parser_feed(&c->parser, c->rx_buf[c->rx_pos++], out);
            if (res == MSP_PARSE_FRAME) return MSP_OK;
            if (res == MSP_PARSE_BAD_CRC) c->crc_errors++;
        }
        c->rx_pos = 0;
        c->rx_len = 0;

        int64_t rem = deadline - mono_ms();
        if (rem <= 0) return MSP_ERR_TIMEOUT;

        struct pollfd pfd = { .fd = c->fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, (int)rem);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return MSP_ERR_IO;
        }
        if (pr == 0) return MSP_ERR_TIMEOUT;

        if (pfd.revents & POLLIN) {
            ssize_t n = read(c->fd, c->rx_buf, sizeof c->rx_buf);
            if (n > 0) {
                c->rx_len = (size_t)n;
                c->rx_pos = 0;
                continue;
            }
            if (n == 0) {
                msp_conn_close(c);
                return MSP_ERR_DISCONNECTED;
            }
            int e = errno;
            if (e == EINTR || e == EAGAIN || e == EWOULDBLOCK) continue;
            if (is_disconnect_errno(e)) {
                msp_conn_close(c);
                return MSP_ERR_DISCONNECTED;
            }
            return MSP_ERR_IO;
        }
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            msp_conn_close(c);
            return MSP_ERR_DISCONNECTED;
        }
    }
}

/* Raw request/response without armed check (used internally by status probe and after check). */
static int request_raw(msp_conn *c, uint8_t cmd, const uint8_t *tx, uint8_t tx_len,
                       msp_frame *rx, int timeout_ms) {
    if (!c) return MSP_ERR_ARGS;
    if (c->fd < 0) return MSP_ERR_NOT_OPEN;
    if (timeout_ms <= 0) timeout_ms = c->timeout_ms > 0 ? c->timeout_ms : MSP_DEFAULT_TIMEOUT_MS;

    uint8_t frame[MSP_FRAME_MAX];
    int flen = msp_encode_frame(MSP_DIR_REQUEST, cmd, tx, tx_len, frame, sizeof frame);
    if (flen < 0) return flen;

    int rc = write_all_nb(c, frame, (size_t)flen, timeout_ms);
    if (rc != MSP_OK) return rc;

    int64_t deadline = mono_ms() + timeout_ms;
    msp_parser_init(&c->parser);
    msp_frame tmp;
    for (int tries = 0; tries < MSP_MAX_SKIP_FRAMES; tries++) {
        int64_t rem = deadline - mono_ms();
        if (rem <= 0) {
            c->consec_timeouts++;
            msp_parser_init(&c->parser);
            return MSP_ERR_TIMEOUT;
        }
        rc = read_frame_nb(c, &tmp, (int)rem);
        if (rc != MSP_OK) {
            if (rc == MSP_ERR_TIMEOUT) {
                c->consec_timeouts++;
                msp_parser_init(&c->parser);
            }
            return rc;
        }
        if (tmp.cmd != cmd || (tmp.dir != MSP_DIR_RESPONSE && tmp.dir != MSP_DIR_ERROR)) {
            c->unexpected_frames++;
            continue;
        }
        c->consec_timeouts = 0;
        if (tmp.dir == MSP_DIR_ERROR) return MSP_ERR_FC_ERROR;
        if (rx) *rx = tmp;
        return MSP_OK;
    }
    return MSP_ERR_PROTO;
}

/*
 * Armed safety barrier: query fresh FC status immediately before any mutating MSP command.
 * Fail-closed: if status cannot be read, or if ARMED bit is set, refuse the write.
 */
static int enforce_disarmed_barrier(msp_conn *c) {
    msp_status_info st;
    int rc = msp_get_status(c, &st);
    if (rc != MSP_OK) return rc;
    if (st.armed) return MSP_ERR_ARMED;
    return MSP_OK;
}

int msp_request(msp_conn *c, uint8_t cmd, const uint8_t *tx, uint8_t tx_len,
                msp_frame *rx, int timeout_ms) {
    if (!c) return MSP_ERR_ARGS;
    if (c->fd < 0) return MSP_ERR_NOT_OPEN;
    if (msp_is_write_cmd(cmd)) {
        int guard = enforce_disarmed_barrier(c);
        if (guard != MSP_OK) return guard;
    }
    return request_raw(c, cmd, tx, tx_len, rx, timeout_ms);
}

/* ---- Typed Betaflight RPCs ----------------------------------------------- */

int msp_get_status(msp_conn *c, msp_status_info *out) {
    if (!c || !out) return MSP_ERR_ARGS;
    msp_frame rx;
    int rc = request_raw(c, MSP_STATUS_EX, NULL, 0, &rx, c->timeout_ms);
    uint8_t used_cmd = MSP_STATUS_EX;
    if (rc == MSP_ERR_FC_ERROR) {
        used_cmd = MSP_STATUS;
        rc = request_raw(c, MSP_STATUS, NULL, 0, &rx, c->timeout_ms);
    }
    if (rc != MSP_OK) return rc;
    rc = msp_decode_status(used_cmd, rx.payload, rx.len, out);
    if (rc == MSP_OK) c->last_armed = out->armed;
    return rc;
}

int msp_get_fc_info(msp_conn *c, msp_fc_info *out) {
    if (!c || !out) return MSP_ERR_ARGS;
    msp_fc_info info;
    memset(&info, 0, sizeof info);

    msp_frame rx;
    int rc = request_raw(c, MSP_API_VERSION, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    rc = msp_decode_api_version(rx.payload, rx.len, &info);
    if (rc != MSP_OK) return rc;

    rc = request_raw(c, MSP_FC_VARIANT, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    rc = msp_decode_fc_variant(rx.payload, rx.len, &info);
    if (rc != MSP_OK) return rc;

    rc = request_raw(c, MSP_FC_VERSION, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    rc = msp_decode_fc_version(rx.payload, rx.len, &info);
    if (rc != MSP_OK) return rc;

    rc = request_raw(c, MSP_BOARD_INFO, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    rc = msp_decode_board_info(rx.payload, rx.len, &info);
    if (rc != MSP_OK) return rc;

    info.valid = 1;
    *out = info;
    return MSP_OK;
}

int msp_get_name(msp_conn *c, char *out, size_t cap) {
    if (!c || !out || cap == 0) return MSP_ERR_ARGS;
    msp_frame rx;
    int rc = request_raw(c, MSP_NAME, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    return msp_decode_name(rx.payload, rx.len, out, cap);
}

int msp_set_name(msp_conn *c, const char *name) {
    if (!c || !name) return MSP_ERR_ARGS;
    uint8_t buf[MSP_NAME_MAX_LEN];
    int len = msp_encode_set_name(name, buf, sizeof buf);
    if (len < 0) return len;
    return msp_request(c, MSP_SET_NAME, buf, (uint8_t)len, NULL, c->timeout_ms);
}

int msp_get_battery_config(msp_conn *c, msp_battery_config *out) {
    if (!c || !out) return MSP_ERR_ARGS;
    msp_frame rx;
    int rc = request_raw(c, MSP_BATTERY_CONFIG, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    return msp_decode_battery_config(rx.payload, rx.len, out);
}

int msp_set_battery_config(msp_conn *c, const msp_battery_config *bat) {
    if (!c || !bat) return MSP_ERR_ARGS;
    uint8_t buf[32];
    int len = msp_encode_set_battery_config(bat, buf, sizeof buf);
    if (len < 0) return len;
    return msp_request(c, MSP_SET_BATTERY_CONFIG, buf, (uint8_t)len, NULL, c->timeout_ms);
}

int msp_get_analog(msp_conn *c, msp_analog_info *out) {
    if (!c || !out) return MSP_ERR_ARGS;
    msp_frame rx;
    int rc = request_raw(c, MSP_ANALOG, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    return msp_decode_analog(rx.payload, rx.len, out);
}

int msp_get_vtx_config(msp_conn *c, msp_vtx_config *out) {
    if (!c || !out) return MSP_ERR_ARGS;
    msp_frame rx;
    int rc = request_raw(c, MSP_VTX_CONFIG, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    return msp_decode_vtx_config(rx.payload, rx.len, out);
}

int msp_set_vtx_config(msp_conn *c, const msp_vtx_config *cfg) {
    if (!c || !cfg) return MSP_ERR_ARGS;
    uint8_t buf[16];
    int len = msp_encode_set_vtx_config(cfg, buf, sizeof buf);
    if (len < 0) return len;
    return msp_request(c, MSP_SET_VTX_CONFIG, buf, (uint8_t)len, NULL, c->timeout_ms);
}

int msp_get_rc_tuning(msp_conn *c, msp_rc_tuning *out) {
    if (!c || !out) return MSP_ERR_ARGS;
    msp_frame rx;
    int rc = request_raw(c, MSP_RC_TUNING, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    return msp_decode_rc_tuning(rx.payload, rx.len, out);
}

int msp_set_rc_tuning(msp_conn *c, const msp_rc_tuning *rc_cfg) {
    if (!c || !rc_cfg) return MSP_ERR_ARGS;
    uint8_t buf[32];
    int len = msp_encode_set_rc_tuning(rc_cfg, buf, sizeof buf);
    if (len < 0) return len;
    return msp_request(c, MSP_SET_RC_TUNING, buf, (uint8_t)len, NULL, c->timeout_ms);
}

int msp_get_pid(msp_conn *c, msp_pid_config *out) {
    if (!c || !out) return MSP_ERR_ARGS;
    msp_frame rx;
    int rc = request_raw(c, MSP_PID, NULL, 0, &rx, c->timeout_ms);
    if (rc != MSP_OK) return rc;
    return msp_decode_pid(rx.payload, rx.len, out);
}

int msp_set_pid(msp_conn *c, const msp_pid_config *pid) {
    if (!c || !pid) return MSP_ERR_ARGS;
    uint8_t buf[32];
    int len = msp_encode_set_pid(pid, buf, sizeof buf);
    if (len < 0) return len;
    return msp_request(c, MSP_SET_PID, buf, (uint8_t)len, NULL, c->timeout_ms);
}

int msp_select_pid_profile(msp_conn *c, uint8_t profile_idx) {
    if (!c) return MSP_ERR_ARGS;
    uint8_t val = 0;
    int len = msp_encode_select_setting(0, profile_idx, &val);
    if (len < 0) return len;
    return msp_request(c, MSP_SELECT_SETTING, &val, 1, NULL, c->timeout_ms);
}

int msp_select_rate_profile(msp_conn *c, uint8_t profile_idx) {
    if (!c) return MSP_ERR_ARGS;
    uint8_t val = 0;
    int len = msp_encode_select_setting(1, profile_idx, &val);
    if (len < 0) return len;
    return msp_request(c, MSP_SELECT_SETTING, &val, 1, NULL, c->timeout_ms);
}

int msp_acc_calibration(msp_conn *c) {
    if (!c) return MSP_ERR_ARGS;
    msp_frame rx;
    return msp_request(c, MSP_ACC_CALIBRATION, NULL, 0, &rx, MSP_ACC_CALIB_TIMEOUT_MS);
}

int msp_eeprom_write(msp_conn *c) {
    if (!c) return MSP_ERR_ARGS;
    return msp_request(c, MSP_EEPROM_WRITE, NULL, 0, NULL, MSP_EEPROM_TIMEOUT_MS);
}

int msp_reboot(msp_conn *c, uint8_t mode) {
    if (!c) return MSP_ERR_ARGS;
    if (mode != MSP_REBOOT_FIRMWARE && mode != MSP_REBOOT_BOOTLOADER_ROM) return MSP_ERR_ARGS;
    int guard = enforce_disarmed_barrier(c);
    if (guard != MSP_OK) return guard;

    uint8_t frame[MSP_FRAME_MAX];
    int flen = msp_encode_frame(MSP_DIR_REQUEST, MSP_REBOOT, &mode, 1, frame, sizeof frame);
    if (flen < 0) return flen;

    int rc = write_all_nb(c, frame, (size_t)flen, c->timeout_ms);
    if (rc != MSP_OK) return rc;

    /* Wait briefly for ACK; if FC drops USB immediately upon reboot, treat as success. */
    msp_frame rx;
    int64_t deadline = mono_ms() + c->timeout_ms;
    for (int tries = 0; tries < MSP_MAX_SKIP_FRAMES; tries++) {
        int64_t rem = deadline - mono_ms();
        if (rem <= 0) break;
        rc = read_frame_nb(c, &rx, (int)rem);
        if (rc == MSP_ERR_DISCONNECTED) return MSP_OK;
        if (rc != MSP_OK) break;
        if (rx.cmd == MSP_REBOOT && rx.dir == MSP_DIR_ERROR) return MSP_ERR_FC_ERROR;
        if (rx.cmd == MSP_REBOOT && rx.dir == MSP_DIR_RESPONSE) return MSP_OK;
    }
    return MSP_OK;
}
