/*
 * msp.h — Betaflight MSP v1 protocol, serial transport, and armed-state safety barrier.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef BFCONFIG_MSP_H
#define BFCONFIG_MSP_H

#include <stddef.h>
#include <stdint.h>

#define MSP_MAX_PAYLOAD 255
#define MSP_FRAME_OVERHEAD 6
#define MSP_FRAME_MAX (MSP_FRAME_OVERHEAD + MSP_MAX_PAYLOAD)

#define MSP_DIR_REQUEST  ((uint8_t)'<')
#define MSP_DIR_RESPONSE ((uint8_t)'>')
#define MSP_DIR_ERROR    ((uint8_t)'!')

#define MSP_DEFAULT_TIMEOUT_MS   400
#define MSP_EEPROM_TIMEOUT_MS    1500
#define MSP_ACC_CALIB_TIMEOUT_MS 2500
#define MSP_MAX_SKIP_FRAMES      16

/* Betaflight MSP v1 command identifiers. */
enum msp_cmd {
    MSP_API_VERSION        = 1,
    MSP_FC_VARIANT         = 2,
    MSP_FC_VERSION         = 3,
    MSP_BOARD_INFO         = 4,
    MSP_NAME               = 10,
    MSP_SET_NAME           = 11,
    MSP_BATTERY_CONFIG     = 32,
    MSP_SET_BATTERY_CONFIG = 33,
    MSP_REBOOT             = 68,
    MSP_VTX_CONFIG         = 88,
    MSP_SET_VTX_CONFIG     = 89,
    MSP_STATUS             = 101,
    MSP_ANALOG             = 110,
    MSP_RC_TUNING          = 111,
    MSP_PID                = 112,
    MSP_STATUS_EX          = 150,
    MSP_SET_PID            = 202,
    MSP_SET_RC_TUNING      = 204,
    MSP_ACC_CALIBRATION    = 205,
    MSP_SELECT_SETTING     = 210,
    MSP_EEPROM_WRITE       = 250,
};

#define MSP_NAME_MAX_LEN        16
#define MSP_RATEPROFILE_MASK    0x80u
#define MSP_PID_PROFILE_COUNT   3
#define MSP_RATE_PROFILE_COUNT  3
#define MSP_BAT_CELL_MIN_CV     100   /* 1.00 V in 0.01 V units */
#define MSP_BAT_CELL_MAX_CV     500   /* 5.00 V in 0.01 V units */
#define MSP_BAT_CAP_MAX_MAH     20000

enum msp_reboot_mode {
    MSP_REBOOT_FIRMWARE       = 0,
    MSP_REBOOT_BOOTLOADER_ROM = 1, /* STM32 DFU */
};

/* Bit 0 of flight_mode_flags is BOXARM in MSP_STATUS / MSP_STATUS_EX. */
#define MSP_MODE_ARMED 0x00000001u

/* Canonical 5.8 GHz VTX bands supported by BF Configurator UI (1-based on wire). */
#define MSP_VTX_BAND_COUNT 5
#define MSP_VTX_CHAN_COUNT 8
#define MSP_VTX_DEFAULT_POWER_LEVELS 5

enum msp_err {
    MSP_OK               = 0,
    MSP_ERR_ARGS         = -1,
    MSP_ERR_IO           = -2,
    MSP_ERR_TIMEOUT      = -3,
    MSP_ERR_DISCONNECTED = -4,
    MSP_ERR_CRC          = -5,
    MSP_ERR_PROTO        = -6,
    MSP_ERR_FC_ERROR     = -7,
    MSP_ERR_ARMED        = -8,
    MSP_ERR_NOT_OPEN     = -9,
    MSP_ERR_NO_PORT      = -10,
};

enum msp_parse_result {
    MSP_PARSE_NEED_MORE = 0,
    MSP_PARSE_FRAME     = 1,
    MSP_PARSE_BAD_CRC   = -1,
};

typedef struct {
    uint8_t dir;
    uint8_t cmd;
    uint8_t len;
    uint8_t payload[MSP_MAX_PAYLOAD];
} msp_frame;

typedef struct {
    int state;
    uint8_t dir;
    uint8_t len;
    uint8_t cmd;
    uint8_t crc;
    uint16_t idx;
    uint8_t payload[MSP_MAX_PAYLOAD];
} msp_parser;

typedef struct {
    uint8_t msp_proto_ver;
    uint8_t api_major;
    uint8_t api_minor;
    char variant[5];
    uint8_t fc_major;
    uint8_t fc_minor;
    uint8_t fc_patch;
    char board_id[5];
    char target_name[48];
    uint16_t hw_rev;
    int valid;
} msp_fc_info;

typedef struct {
    uint16_t cycle_time_us;
    uint16_t i2c_errors;
    uint16_t sensors;
    uint32_t flight_mode_flags;
    uint8_t pid_profile;
    uint8_t rate_profile;
    uint16_t cpu_load;
    uint32_t arming_disable_flags;
    int armed;
    int has_extended;
    int valid;
} msp_status_info;

typedef struct {
    uint16_t vbat_cv;     /* battery voltage in 0.01 V units (centivolts) */
    uint16_t mah_drawn;
    uint16_t rssi;        /* 0..1023 */
    int16_t amperage_ca;  /* current in 0.01 A units */
    int valid;
} msp_analog_info;

typedef struct {
    uint8_t vtx_type;
    uint8_t band;               /* 1..5 (A/B/E/F/R), 0 if user freq */
    uint8_t channel;            /* 1..8 */
    uint8_t power;              /* 1..table_power_levels */
    uint8_t pit_mode;           /* 0 or 1 */
    uint16_t freq_mhz;
    uint8_t device_ready;
    uint8_t low_power_disarm;
    uint16_t pit_mode_freq;
    uint8_t table_available;
    uint8_t table_bands;
    uint8_t table_channels;
    uint8_t table_power_levels;
    int valid;
} msp_vtx_config;

/* Roll = 0, Pitch = 1, Yaw = 2 */
enum msp_axis {
    MSP_AXIS_ROLL  = 0,
    MSP_AXIS_PITCH = 1,
    MSP_AXIS_YAW   = 2,
    MSP_AXIS_COUNT = 3,
};

/* Betaflight MSP_RC_TUNING throttle_limit_type values (API >= 1.42). */
enum msp_throttle_limit_type {
    MSP_THR_LIMIT_OFF   = 0,
    MSP_THR_LIMIT_SCALE = 1,
    MSP_THR_LIMIT_CLIP  = 2,
    MSP_THR_LIMIT_COUNT = 3,
};

#define MSP_THR_LIMIT_MIN_PCT 1
#define MSP_THR_LIMIT_MAX_PCT 100

typedef struct {
    uint8_t rc_rate[MSP_AXIS_COUNT];
    uint8_t super_rate[MSP_AXIS_COUNT];
    uint8_t expo[MSP_AXIS_COUNT];
    uint8_t throttle_limit_type;     /* MSP_THR_LIMIT_* */
    uint8_t throttle_limit_percent;  /* 1..100 */
    int has_throttle_limit;          /* 1 when payload length >= 16 (API >= 1.42) */
    uint8_t rates_type;
    uint8_t raw[32];
    uint8_t raw_len;
    int valid;
} msp_rc_tuning;

typedef struct {
    uint8_t p[MSP_AXIS_COUNT];
    uint8_t i[MSP_AXIS_COUNT];
    uint8_t d[MSP_AXIS_COUNT];
    uint8_t raw[32];
    uint8_t raw_len;
    int valid;
} msp_pid_config;

typedef struct {
    uint16_t vbat_min_cell_cv;   /* 0.01 V units, e.g. 330 = 3.30 V */
    uint16_t vbat_max_cell_cv;   /* 0.01 V units, e.g. 430 = 4.30 V */
    uint16_t vbat_warn_cell_cv;  /* 0.01 V units, e.g. 350 = 3.50 V */
    uint16_t capacity_mah;       /* battery capacity in mAh */
    uint8_t voltage_meter_source;
    uint8_t current_meter_source;
    int has_16bit_voltage;       /* 1 when payload length >= 13 (API >= 1.41) */
    uint8_t raw[32];
    uint8_t raw_len;
    int valid;
} msp_battery_config;

typedef struct {
    int fd;
    char port[128];
    int timeout_ms;
    uint32_t session_id;
    int consec_timeouts;
    int last_armed;
    uint32_t crc_errors;
    uint32_t unexpected_frames;
    msp_parser parser;
    uint8_t rx_buf[512];
    size_t rx_pos;
    size_t rx_len;
} msp_conn;

/* ---- Protocol helpers (pure, no I/O) ------------------------------------- */

const char *msp_err_str(int err);
int msp_is_write_cmd(uint8_t cmd);

void msp_parser_init(msp_parser *p);
int msp_parser_feed(msp_parser *p, uint8_t byte, msp_frame *out);
int msp_encode_frame(uint8_t dir, uint8_t cmd, const uint8_t *payload, uint8_t len,
                     uint8_t *out, size_t out_cap);

int msp_decode_api_version(const uint8_t *p, uint8_t len, msp_fc_info *info);
int msp_decode_fc_variant(const uint8_t *p, uint8_t len, msp_fc_info *info);
int msp_decode_fc_version(const uint8_t *p, uint8_t len, msp_fc_info *info);
int msp_decode_board_info(const uint8_t *p, uint8_t len, msp_fc_info *info);
int msp_decode_status(uint8_t cmd, const uint8_t *p, uint8_t len, msp_status_info *out);
int msp_decode_analog(const uint8_t *p, uint8_t len, msp_analog_info *out);
int msp_decode_vtx_config(const uint8_t *p, uint8_t len, msp_vtx_config *out);
int msp_encode_set_vtx_config(const msp_vtx_config *cfg, uint8_t *out, size_t cap);
int msp_decode_rc_tuning(const uint8_t *p, uint8_t len, msp_rc_tuning *out);
int msp_encode_set_rc_tuning(const msp_rc_tuning *rc, uint8_t *out, size_t cap);
int msp_decode_pid(const uint8_t *p, uint8_t len, msp_pid_config *out);
int msp_encode_set_pid(const msp_pid_config *pid, uint8_t *out, size_t cap);
int msp_decode_name(const uint8_t *p, uint8_t len, char *out, size_t cap);
int msp_encode_set_name(const char *name, uint8_t *out, size_t cap);
char msp_name_step_char(char current, int delta);
int msp_decode_battery_config(const uint8_t *p, uint8_t len, msp_battery_config *out);
int msp_encode_set_battery_config(const msp_battery_config *bat, uint8_t *out, size_t cap);
int msp_encode_select_setting(int is_rate, uint8_t profile_idx, uint8_t *out);

/* Canonical VTX metadata, rates type names, meter sources, and arming disable flag names. */
char msp_vtx_band_letter(uint8_t band);
const char *msp_vtx_band_name(uint8_t band);
uint16_t msp_vtx_freq_mhz(uint8_t band, uint8_t channel);
uint8_t msp_vtx_max_power(const msp_vtx_config *cfg);
const char *msp_vtx_type_name(uint8_t vtx_type);
const char *msp_rates_type_name(uint8_t rates_type);
const char *msp_throttle_limit_name(uint8_t limit_type);
const char *msp_voltage_meter_source_name(uint8_t src);
const char *msp_current_meter_source_name(uint8_t src);
void msp_format_arming_flags(uint32_t flags, char *out, size_t cap);

/* ---- Serial transport & guarded MSP RPCs --------------------------------- */

void msp_conn_init(msp_conn *c);
const char *msp_port_candidate(size_t index);
int msp_conn_open(msp_conn *c, const char *path);
int msp_conn_open_auto(msp_conn *c);
int msp_conn_attach_fd(msp_conn *c, int fd, const char *label);
void msp_conn_close(msp_conn *c);
int msp_conn_is_open(const msp_conn *c);
/* Zero-traffic non-blocking POLLHUP/POLLERR check on the open serial fd. 1 = alive, 0 = dead/closed. */
int msp_conn_check_alive(const msp_conn *c);

/* Low-level request/response. Write commands automatically enforce the armed safety barrier. */
int msp_request(msp_conn *c, uint8_t cmd, const uint8_t *tx, uint8_t tx_len,
                msp_frame *rx, int timeout_ms);

/* Typed Betaflight RPCs. */
int msp_get_fc_info(msp_conn *c, msp_fc_info *out);
int msp_get_name(msp_conn *c, char *out, size_t cap);
int msp_set_name(msp_conn *c, const char *name);
int msp_get_battery_config(msp_conn *c, msp_battery_config *out);
int msp_set_battery_config(msp_conn *c, const msp_battery_config *bat);
int msp_get_status(msp_conn *c, msp_status_info *out);
int msp_get_analog(msp_conn *c, msp_analog_info *out);
int msp_get_vtx_config(msp_conn *c, msp_vtx_config *out);
int msp_set_vtx_config(msp_conn *c, const msp_vtx_config *cfg);
int msp_get_rc_tuning(msp_conn *c, msp_rc_tuning *out);
int msp_set_rc_tuning(msp_conn *c, const msp_rc_tuning *rc);
int msp_get_pid(msp_conn *c, msp_pid_config *out);
int msp_set_pid(msp_conn *c, const msp_pid_config *pid);
int msp_select_pid_profile(msp_conn *c, uint8_t profile_idx);
int msp_select_rate_profile(msp_conn *c, uint8_t profile_idx);
int msp_acc_calibration(msp_conn *c);
int msp_eeprom_write(msp_conn *c);
int msp_reboot(msp_conn *c, uint8_t mode);

#endif
