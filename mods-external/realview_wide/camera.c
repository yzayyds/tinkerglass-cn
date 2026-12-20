/*
 * realview_wide — the camera half: the wide sensor mode inside dji_camera3.
 *
 * The camera service fixes the MIPI receiver geometry once, inside
 * sensor_hi556_probe, about a second after it starts; nothing in the running
 * process can change it afterwards (no stream start calls it again). The mod's
 * program therefore restarts the service and injects this library (inject.c)
 * within its first second; camfov_arm() then patches what is mapped and a
 * thread catches the rest as it loads.
 *
 * Three layers have to agree, and this library fixes two of them:
 *
 *   1. libsensor_hi556.so, patched right after the service dlopen()s it:
 *      - hi556_plat_config_mipi_rx builds the combo_rx descriptor from the
 *        runtime mode struct: `ldrh w8,[x19,#0x6c]` (width) and
 *        `ldrh w9,[x19,#0x6e]` (height) become `mov w8,#W` / `mov w9,#H`, so the
 *        receiver accepts the wide frame whatever the mode struct says;
 *      - the sensor mode table (.data.rel.ro) is set to the wide window, so the
 *        sensor really sends W x H and not the stock 1920 x 814.
 *   2. the stream-group configs the service reads from /system/etc: the RAW
 *      streams' `res = 1920, 814` lines, served from a memfd with the wide
 *      geometry. The ISP buffer has to match the sensor, or FrameMonitor tears
 *      the stream down a moment after the first frame.
 *
 * Every patch is gated on the exact bytes it replaces. A different firmware (or
 * a different sensor library) leaves the camera untouched and stock.
 *
 * Nothing here runs by itself: this file is part of the mod's preload library
 * (so it is also mapped into dji_glasses), but only camfov_arm() starts it, and
 * only in dji_camera3.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* ---- the firmware's own numbers ---------------------------------------- */

/* libsensor_hi556.so as built into fw 10.00.67.17. Addresses are vaddrs of the
 * unrelocated image: the first LOAD segment starts at 0x7000 (so a file offset f
 * is vaddr f + 0x7000) and the RW one at vaddr = file offset + 0x20000. */
#define SENSOR_LIB      "libsensor_hi556.so"
/* sensor_hi556_readout_output_info_table, one 0xb0-byte entry. It is the single source
 * for the MIPI receiver geometry (hi556_plat_config_mipi_rx) *and* for the readout
 * info librcam hands to the VI (_hi556_imgsys_get_readout_info). Patching the two
 * width/height pairs here - instead of the instructions that read them - is what
 * makes the framework and the VI agree with the sensor. +0x54 is the MIPI data rate
 * (877500 kbps/lane, 2 lanes), not a frame rate: leave it alone. */
#define OUTPUT_INFO_AT  0x1bee0u
#define OUTPUT_INFO_SZ  0xb0u
#define OUTPUT_W_AT     (OUTPUT_INFO_AT + 0x6cu)
#define OUTPUT_H_AT     (OUTPUT_INFO_AT + 0x6eu)
#define OUTPUT_W2_AT    (OUTPUT_INFO_AT + 0x74u)
#define OUTPUT_H2_AT    (OUTPUT_INFO_AT + 0x76u)
#define OUTPUT_LINK_AT  (OUTPUT_INFO_AT + 0x54u)   /* for the log only */
#define OUTPUT_NAME     "HI556_FULL_1920_814_26M"

/* librcam.so carries the 0x50-byte sensor mode structs it passes to the sensor. Two
 * copies (left/right), name inline at +0, readout mode at +0x40, pixel clock in kHz
 * at +0x48, llp at +0x4c, fll at +0x4e. _hi556_get_frame_rate() recomputes the
 * frame rate from +0x48/+0x4c/+0x4e, so patching the struct (not the code) gives the
 * sensor, the receiver and librcam's own readout info the same 30 fps timing. */
#define LIBRCAM_LIB     "librcam.so"
/* The two A/B slots ship different librcam builds: the pair sits at 0x407274/0x4072d4
 * on the running slot (2) and at 0x407384/0x4073e4 on the other. Each candidate is
 * validated by name and fields before it is patched, so both builds are covered. */
#define LIBRCAM_MODE_A0 0x407274u
#define LIBRCAM_MODE_A1 0x4072d4u
#define LIBRCAM_MODE_B0 0x407384u
#define LIBRCAM_MODE_B1 0x4073e4u
#define MODE_NAME       "HI556_FULL_1920_814_60FPS"
#define MODE_PCLK_AT    0x48u
#define MODE_LLP_AT     0x4cu
#define MODE_FLL_AT     0x4eu
#define MODE_PCLK       174200u           /* kHz, DJI's pixel clock */
#define MODE_LLP_STOCK  2564u
#define MODE_FLL_STOCK  1134u

/* One {u16 reg, u16 value} pair of the sensor's single mode table. */
struct mode_word {
    uint16_t reg;
    uint32_t vaddr;
    uint16_t stock;
    uint16_t wide;
};

/* The stock values, and what the wide window needs: the public mainline HI556
 * register set (crop off, full-width window) with the PLL untouched, so the
 * sensor keeps its pixel rate and the taller frame halves the frame rate to
 * about 30 fps - which is what a 1080p live view needs anyway. */
static const struct mode_word MODE_16X9[] = {
    {0x004c, 0x3a628, 0x0100, 0x0000},   /* crop_fhd_enable    */
    {0x0008, 0x3a688, 0x0a04, 0x0b00},   /* line_length_pck    */
    {0x0012, 0x3a6e8, 0x00dc, 0x000e},   /* x_addr_start       */
    {0x0018, 0x3a718, 0x0963, 0x0a33},   /* x_addr_end         */
    {0x0024, 0x3a7a8, 0x025d, 0x0122},   /* y offset above the window (start - 8) */
    {0x0026, 0x3a808, 0x0264, 0x012a},   /* y_addr_start       */
    {0x002a, 0x3a7d8, 0x0262, 0x0127},   /* y offset above the window (start - 3) */
    {0x002c, 0x3a838, 0x0592, 0x06cf},   /* y_addr_end         */
    {0x0006, 0x3a8f8, 0x0474, 0x0814},   /* frame_length_lines */
    {0x0a12, 0x3a958, 0x0780, 0x0a20},   /* x_output_size      */
    {0x0a14, 0x3a988, 0x032e, 0x05a4},   /* y_output_size      */
};
/* The same vertical expansion on the stock 1920-wide line: the diagnostic
 * geometry, it tells the receiver's width check apart from its height check. */
static const struct mode_word MODE_1920X1444[] = {
    {0x004c, 0x3a628, 0x0100, 0x0000},
    {0x0008, 0x3a688, 0x0a04, 0x0a04},
    {0x0012, 0x3a6e8, 0x00dc, 0x00dc},
    {0x0018, 0x3a718, 0x0963, 0x0963},
    {0x0024, 0x3a7a8, 0x025d, 0x0122},
    {0x0026, 0x3a808, 0x0264, 0x012a},
    {0x002a, 0x3a7d8, 0x0262, 0x0127},
    {0x002c, 0x3a838, 0x0592, 0x06cf},
    {0x0006, 0x3a8f8, 0x0474, 0x0814},
    {0x0a12, 0x3a958, 0x0780, 0x0780},
    {0x0a14, 0x3a988, 0x032e, 0x05a4},
};

/* The earliest place to downscale: the sensor's own 2x2 binning. 1296 x 722 is the
 * binned 16:9 window (full 2592-wide FOV, a quarter of the pixels), so the ISP only
 * has to scale 1296 x 722 to 1280 x 720 instead of cropping 2592 x 1444 and throwing
 * three quarters of it away. Values from the public mainline HI556 mode table; DJI's
 * analog/PLL values (0x0070/0x0074/0x0804/0x0a04) are left untouched. Experimental. */
static const struct mode_word MODE_1296X722[] = {
    {0x000c, 0x3a658, 0x0022, 0x0122},   /* binning_mode: 2x2 */
    {0x0008, 0x3a688, 0x0a04, 0x0b00},   /* line_length_pck */
    {0x005a, 0x3a6b8, 0x0202, 0x0404},
    {0x0012, 0x3a6e8, 0x00dc, 0x000c},   /* x_addr_start */
    {0x0018, 0x3a718, 0x0963, 0x0a33},   /* x_addr_end */
    {0x0024, 0x3a7a8, 0x025d, 0x0122},
    {0x002a, 0x3a7d8, 0x0262, 0x0127},
    {0x0026, 0x3a808, 0x0264, 0x012a},   /* y_addr_start */
    {0x002c, 0x3a838, 0x0592, 0x06cf},   /* y_addr_end */
    {0x002e, 0x3a868, 0x1111, 0x3311},
    {0x0030, 0x3a898, 0x1111, 0x3311},
    {0x0032, 0x3a8c8, 0x1111, 0x3311},
    {0x0006, 0x3a8f8, 0x0474, 0x0814},   /* frame_length_lines: 30 fps */
    {0x0a12, 0x3a958, 0x0780, 0x0510},   /* x_output_size 1296 */
    {0x0a14, 0x3a988, 0x032e, 0x02d2},   /* y_output_size 722 */
    /* 0x0804 is x_start (output window x offset, Hi-556W datasheet 4.9). DJI's 0x84 = 132
     * centres a 1920 crop in its 2184-column window; here it would push the 1296-px line
     * 132 px past its end (filler on the right, and at half-rate MIPI dropped lines). */
    {0x0804, 0x3aa48, 0x8400, 0x0308},
    /* 0x0a05 bit 5 = scaler_en: the Bayer scaler halves the width (hscale_mode 0x0a22 = 0
     * is 1/2). Without it the frame is 2x binned vertically but 1296 unbinned columns.
     * The rest of the binned mode is outside this table and goes through i2cset: the
     * MIPI clock divider (0x0f32 0x7067 -> 0x7167, half rate, as the D-PHY timings below
     * assume) and 0x0b0a 0x8252 -> 0x8259. */
    {0x0a04, 0x3aa78, 0x014a, 0x016a},
    {0x090c, 0x3aaa8, 0x0e62, 0x09c0},
    {0x090e, 0x3aad8, 0x0133, 0x0010},
    {0x0914, 0x3abf8, 0xc10a, 0xc106},
    {0x0916, 0x3ac28, 0x071f, 0x040e},
    {0x0918, 0x3ac58, 0x0408, 0x0304},
    {0x091a, 0x3ac88, 0x0c0d, 0x0708},
    {0x091c, 0x3acb8, 0x0f09, 0x0e06},
    {0x091e, 0x3ace8, 0x0a00, 0x0300},
};

/* The stock mode, unchanged (the padded geometry's base: i2cset rewrites it in flight). */
static const struct mode_word MODE_STOCK[] = {
    {0x004c, 0x3a628, 0x0100, 0x0100},
    {0x0008, 0x3a688, 0x0a04, 0x0a04},
    {0x0012, 0x3a6e8, 0x00dc, 0x00dc},
    {0x0018, 0x3a718, 0x0963, 0x0963},
    {0x0024, 0x3a7a8, 0x025d, 0x025d},
    {0x0026, 0x3a808, 0x0264, 0x0264},
    {0x002a, 0x3a7d8, 0x0262, 0x0262},
    {0x002c, 0x3a838, 0x0592, 0x0592},
    {0x0006, 0x3a8f8, 0x0474, 0x0474},
    {0x0a12, 0x3a958, 0x0780, 0x0780},
    {0x0a14, 0x3a988, 0x032e, 0x032e},
};

/* Stock everything except crop_fhd_enable. The stock table runs the sensor in its
 * FHD crop mode; clearing that bit is the cheapest way to find out whether the
 * sensor has a wider field to give at all, with the frame, the receiver and the
 * ISP exactly as they are in the stock pipeline (so the only variable is the bit). */
static const struct mode_word MODE_1920X814_CROP_OFF[] = {
    {0x004c, 0x3a628, 0x0100, 0x0000},   /* crop_fhd_enable off */
    {0x0008, 0x3a688, 0x0a04, 0x0a04},
    {0x0012, 0x3a6e8, 0x00dc, 0x00dc},
    {0x0018, 0x3a718, 0x0963, 0x0963},
    {0x0024, 0x3a7a8, 0x025d, 0x025d},
    {0x0026, 0x3a808, 0x0264, 0x0264},
    {0x002a, 0x3a7d8, 0x0262, 0x0262},
    {0x002c, 0x3a838, 0x0592, 0x0592},
    {0x0006, 0x3a8f8, 0x0474, 0x0474},
    {0x0a12, 0x3a958, 0x0780, 0x0780},
    {0x0a14, 0x3a988, 0x032e, 0x032e},
};

/* Stock width and 1080 lines: the ISP's 16:9 output window is the full 1920 columns,
 * so the view widens from ~39 to ~50 degrees without changing the frame rate - 1080
 * lines fit inside the driver's own 1134-line frame, but only if the window starts
 * near the top of the array (the readout has to end before the frame does, or the
 * sensor streams across the frame boundary and the frame is a mix of two). */
static const struct mode_word MODE_1920X1080[] = {
    {0x004c, 0x3a628, 0x0100, 0x0100},   /* crop_fhd_enable as stock */
    {0x0008, 0x3a688, 0x0a04, 0x0a04},   /* line_length_pck unchanged */
    {0x0012, 0x3a6e8, 0x00dc, 0x00dc},   /* x window unchanged */
    {0x0018, 0x3a718, 0x0963, 0x0963},
    {0x0024, 0x3a7a8, 0x025d, 0x002e},   /* y offset above the window (start - 8) */
    {0x0026, 0x3a808, 0x0264, 0x0036},   /* y_addr_start 54 */
    {0x002a, 0x3a7d8, 0x0262, 0x0033},   /* y offset above the window (start - 3) */
    {0x002c, 0x3a838, 0x0592, 0x046d},   /* y_addr_end 1133 */
    {0x0006, 0x3a8f8, 0x0474, 0x0474},   /* frame_length_lines unchanged */
    {0x0a12, 0x3a958, 0x0780, 0x0780},   /* x_output_size unchanged */
    {0x0a14, 0x3a988, 0x032e, 0x0438},   /* y_output_size 1080 */
};

/* The same frame with crop_fhd_enable cleared, in case that bit is what makes the
 * sensor hand out a converted (wider) window instead of a crop of the array. */
static const struct mode_word MODE_1920X1080_NOCROP[] = {
    {0x004c, 0x3a628, 0x0100, 0x0000},   /* crop_fhd_enable off */
    {0x0008, 0x3a688, 0x0a04, 0x0a04},
    {0x0012, 0x3a6e8, 0x00dc, 0x00dc},
    {0x0018, 0x3a718, 0x0963, 0x0963},
    {0x0024, 0x3a7a8, 0x025d, 0x002e},
    {0x0026, 0x3a808, 0x0264, 0x0036},
    {0x002a, 0x3a7d8, 0x0262, 0x0033},
    {0x002c, 0x3a838, 0x0592, 0x046d},
    {0x0006, 0x3a8f8, 0x0474, 0x0474},
    {0x0a12, 0x3a958, 0x0780, 0x0780},
    {0x0a14, 0x3a988, 0x032e, 0x0438},
};

struct geometry {
    const char *name;
    unsigned w, h;
    const struct mode_word *words;
    unsigned n;
    uint16_t llp;          /* line length in pixels; 0 = keep the driver's */
    uint16_t fll;          /* frame length in lines; 0 = keep the driver's */
};

/* llp 2816 (the public register set's value for a 2592-wide readout) and fll 2068 give
 * 174 MHz / (2816 x 2068) = 29.9 fps, and a frame longer than the readout. The pair is
 * written into librcam's mode struct, which is what the sensor, the receiver and
 * librcam's own frame-rate calculation all read. */
static const struct geometry GEOMETRIES[] = {
    {"stock", 1920, 814, MODE_STOCK, sizeof MODE_STOCK / sizeof MODE_STOCK[0], 0, 0},
    {"2592x1444", 2592, 1444, MODE_16X9, sizeof MODE_16X9 / sizeof MODE_16X9[0], 2816, 2068},
    {"1296x722", 1296, 722, MODE_1296X722, sizeof MODE_1296X722 / sizeof MODE_1296X722[0], 2816, 2068},
    {"1920x814", 1920, 814, MODE_1920X814_CROP_OFF, sizeof MODE_1920X814_CROP_OFF / sizeof MODE_1920X814_CROP_OFF[0], 0, 0},
    {"1920x1080", 1920, 1080, MODE_1920X1080, sizeof MODE_1920X1080 / sizeof MODE_1920X1080[0], 0, 0},
    {"1920x1080-nocrop", 1920, 1080, MODE_1920X1080_NOCROP, sizeof MODE_1920X1080_NOCROP / sizeof MODE_1920X1080_NOCROP[0], 0, 0},
    {"1920x1444", 1920, 1444, MODE_1920X1444, sizeof MODE_1920X1444 / sizeof MODE_1920X1444[0], 0, 2068},
    /* The full field, 2x2-reduced, inside the stock frame: the sensor sends 1296 x 814 (its
     * mode table is rewritten in flight with i2cset), only the MIPI receiver is told so; the
     * VI and the ISP keep their 1920 x 814 contract and see the rest of each line as padding. */
    {"1296x814-pad", 1296, 814, MODE_STOCK, sizeof MODE_STOCK / sizeof MODE_STOCK[0], 0, 0},
};

/* ---- state ------------------------------------------------------------- */

static int g_on;                       /* we run inside dji_camera3 and were asked to patch */
static const struct geometry *g_geom;

/* A padded geometry ("...-pad") changes only what the sensor sends and the MIPI receiver
 * expects; the VI and the ISP keep the stock 1920 x 814 contract, so the stream-group `res`
 * lines and the sensor port records must not follow the geometry. */
static int geom_padded(void) {
    size_t n = strlen(g_geom->name);
    return n > 4 && !strcmp(g_geom->name + n - 4, "-pad");
}
static char g_log_path[256];
static int g_patched;                  /* the sensor library is already taken care of */
static int g_lumap;                    /* librcam's mode structs are already patched */
static int g_fail;                     /* a patch did not match: leave the camera stock */
static int g_res = 1;                  /* serve the stream-group configs at the wide geometry */
static int g_timing = 1;               /* write llp/fll into librcam's mode struct (30 fps) */
static int g_ports = 1;                /* patch the sensor port records */
static int g_fov = -1;                 /* "fov_ctrl" in the camera's default property tree; -1 = leave it */
static int g_wait_ms;                  /* how long an injected arm keeps looking for the libraries */
static int g_preload;                  /* map the sensor library ourselves, before the camera does */
static int g_vioctl;                   /* rewrite the VI format request to the selected geometry */
static char g_mmapdump[128];            /* write one dequeued VI buffer here (diagnostic) */
static int g_iotrace, g_iotrace_n;      /* log the first ioctl requests (diagnostic) */
static int g_dumpskip;                  /* dequeues to skip before writing the frame */
static int g_dumpcount = 1, g_dumpn;    /* frames to write, frames written */
static int g_expo;                      /* sensor coarse integration time in lines; 0 = AE's */
static int g_again = -1;                /* sensor analog gain register (1 + v/16); -1 = AE's */
static int g_fll;                       /* sensor frame length in lines (0x0006/7); 0 = AE's */
static int g_padzero;                   /* zero each capture buffer from this column on, once */
static int g_center;                    /* image width: centre it in every frame, clear the rest */
static int g_i2ctrace;                  /* log the sensor's i2c writes (diagnostic) */
static int g_croptrace, g_croptrace_n;   /* log ioctls whose argument carries the liveview crop (diagnostic) */
/* Extra 16-bit sensor registers to change in flight: i2cset = reg:from:to,... A write is
 * changed only when it carries exactly `from` (logged either way). */
static struct { uint16_t reg, from, to; } g_i2cset[32];
static int g_ni2cset;
/* Extra 8-bit sensor writes issued right after the sensor writes a trigger register:
 * i2cafter = trigger:reg:value,... (diagnostic: e.g. the test pattern generator). */
static struct { uint16_t trig, reg; uint8_t val; } g_i2cafter[8];
static int g_ni2cafter, g_after_due, g_after_addr;
static int g_cinfo;                    /* the cam-info plugin's port records are patched */

/* The camera's default property tree carries the still/video user settings, `fov_ctrl`
 * among them ("00" stock). It is the only place that knob is reachable from a file, and
 * a wider field would have to come from it: the ISP crops the frame to the aspect of its
 * output, and the output size itself is validated (see the README). */
#define CAMERA_CONF "dji_default_camera_dual_hi556_us.json"
static const char FOV_KEY[] = "\"fov_ctrl\":\"";

static int is_camera_conf(const char *path) {
    size_t n = strlen(path), want = sizeof CAMERA_CONF - 1;
    return n >= want && !strcmp(path + n - want, CAMERA_CONF);
}

static char *fov_text(const char *in, size_t len, size_t *out_len);

static char *fov_text_of(const char *path, size_t *out_len) {
    int fd = (int)syscall(__NR_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0 || st.st_size > (1 << 20)) { close(fd); return NULL; }
    char *in = malloc((size_t)st.st_size + 1);
    if (!in) { close(fd); return NULL; }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, in + got, (size_t)st.st_size - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    in[got] = 0;
    char *out = fov_text(in, got, out_len);
    free(in);
    return out;
}

/* Copies `in` with every fov_ctrl value replaced; NULL when nothing was rewritten. */
static char *fov_text(const char *in, size_t len, size_t *out_len) {
    if (g_fov < 0) return NULL;
    char *out = malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, in, len);
    out[len] = 0;
    char val[3];
    snprintf(val, sizeof val, "%02x", g_fov & 0xff);
    int hits = 0;
    for (size_t i = 0; i + sizeof FOV_KEY - 1 + 2 <= len; i++)
        if (!memcmp(out + i, FOV_KEY, sizeof FOV_KEY - 1)) {
            memcpy(out + i + sizeof FOV_KEY - 1, val, 2);
            hits++;
        }
    if (!hits) { free(out); return NULL; }
    *out_len = len;
    return out;
}

static void logf_(const char *fmt, ...) {
    if (!g_log_path[0]) return;
    char line[300];
    int pre = snprintf(line, sizeof line, "[%d] ", (int)getpid());
    if (pre < 0) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line + pre, sizeof line - (size_t)pre - 2, fmt, ap);
    va_end(ap);
    n += pre;
    if (n < 0) return;
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    int fd = (int)syscall(__NR_openat, AT_FDCWD, g_log_path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return;
    ssize_t w = write(fd, line, (size_t)n);
    (void)w;
    close(fd);
}

/* /proc/self/exe ends in /dji_camera3 only in the camera service. */
static int is_camera_process(void) {
    char exe[128];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return 0;
    exe[n] = 0;
    const char *b = strrchr(exe, '/');
    return b && !strcmp(b + 1, "dji_camera3");
}

/* Armed only by camfov_arm(); until then every hook is a pass-through. */
static int g_ready;
static int patch_sensor_lib(void);
static int patch_librcam(void);
static void patch_if_loaded(void);
static void patch_librcam_if_loaded(void);

static void ensure_init(void) {
}

/* ---- memory patches ---------------------------------------------------- */

static long page_size(void) {
    static long s;
    if (!s) s = sysconf(_SC_PAGESIZE);
    return s > 0 ? s : 4096;
}

/* The /proc/self/maps line that contains `addr`; only used to explain a failure. */
static void log_maps_line(uintptr_t addr) {
    int fd = (int)syscall(__NR_openat, AT_FDCWD, "/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) { logf_("camfov: no maps: %s", strerror(errno)); return; }
    char buf[8192];
    size_t got = 0;
    while (got < sizeof buf - 1) {
        ssize_t r = read(fd, buf + got, sizeof buf - 1 - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = 0;
    for (char *line = buf; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        unsigned long lo = 0, hi = 0;
        if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && addr >= lo && addr < hi) {
            logf_("camfov: maps: %s", line);
            return;
        }
        line = nl ? nl + 1 : NULL;
    }
    logf_("camfov: address %#lx is not in any mapping", (unsigned long)addr);
}

/* Write through /proc/self/mem: the kernel breaks the private page through
 * FOLL_FORCE, so the mapping keeps its own protection throughout and no
 * "executable file mapping" check is involved. That matters for the text: a
 * temporary PROT_WRITE there can be granted, but turning the same page back into
 * PROT_EXEC afterwards is then refused (EACCES), which would leave the library
 * unexecutable. */
static int poke_mem(uintptr_t addr, const void *src, size_t n) {
    int fd = (int)syscall(__NR_openat, AT_FDCWD, "/proc/self/mem", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t w = pwrite(fd, src, n, (off_t)addr);
    int err = errno;
    close(fd);
    if (w != (ssize_t)n) { errno = err; return -1; }
    __builtin___clear_cache((char *)addr, (char *)(addr + n));
    return 0;
}

/* The protection a mapping really has, so a temporary writable window can be closed
 * with it: the GOT of a RELRO module is r--, but a module linked without RELRO has a
 * writable one, and making that read-only for the rest of the run is a crash. */
static int prot_of(uintptr_t addr) {
    int fd = (int)syscall(__NR_openat, AT_FDCWD, "/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return PROT_READ;
    char buf[8192];
    size_t got = 0;
    while (got < sizeof buf - 1) {
        ssize_t r = read(fd, buf + got, sizeof buf - 1 - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = 0;
    for (char *line = buf; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        unsigned long lo = 0, hi = 0;
        char perms[8] = {0};
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) == 3 && addr >= lo && addr < hi) {
            int prot = 0;
            if (perms[0] == 'r') prot |= PROT_READ;
            if (perms[1] == 'w') prot |= PROT_WRITE;
            if (perms[2] == 'x') prot |= PROT_EXEC;
            return prot;
        }
        line = nl ? nl + 1 : NULL;
    }
    return PROT_READ;
}

/* Replace `n` bytes at `addr`, which lives in a mapping protected `prot`. Every
 * library mapping is private, so a temporary writable window needs no exec
 * permission and no relabel: FILE__READ on the library is enough. */
static int poke(uintptr_t addr, const void *src, size_t n, int prot) {
    if (poke_mem(addr, src, n) == 0) return 0;
    logf_("camfov: /proc/self/mem write at %#lx: %s, trying mprotect", (unsigned long)addr, strerror(errno));
    long pg = page_size();
    uintptr_t start = addr & ~(uintptr_t)(pg - 1);
    uintptr_t end = (addr + n + (uintptr_t)pg - 1) & ~(uintptr_t)(pg - 1);
    if (mprotect((void *)start, (size_t)(end - start), PROT_READ | PROT_WRITE) < 0) {
        logf_("camfov: mprotect(rw) %#lx+%zu (page %ld): %s", (unsigned long)start,
              (size_t)(end - start), pg, strerror(errno));
        log_maps_line(addr);
        return -1;
    }
    memcpy((void *)addr, src, n);
    __builtin___clear_cache((char *)addr, (char *)(addr + n));
    if (mprotect((void *)start, (size_t)(end - start), prot) < 0) {
        logf_("camfov: mprotect(%d) %#lx+%zu: %s", prot, (unsigned long)start,
              (size_t)(end - start), strerror(errno));
        return -1;
    }
    return 0;
}

/*
 * The receiver's geometry instruction patch.
 *
 * sensor_hi556_probe() hands hi556_plat_config_mipi_rx a mode struct that the
 * pipeline builds in heap memory at init, so patching output_info's width/height
 * is not enough: the copy has been taken by then (verified on the goggles - the
 * sensor streams the wide readout, the receiver keeps expecting 814 lines and
 * reports REDUNDANT_LINE_ERR). The two loads that read the geometry are in the
 * library's own .text and are reached exactly once per camera process, so
 * replacing them makes the receiver take the requested size whatever its struct
 * says. Both words are checked before anything is written.
 */
#define RX_INS_WIDTH   0x15c08u      /* ldrh w8,[x19,#0x6c] */
#define RX_INS_HEIGHT  0x15c0cu      /* ldrh w9,[x19,#0x6e] */
#define RX_INS_STOCK_W 0x7940da68u
#define RX_INS_STOCK_H 0x7940de69u

static uint32_t movz_w(unsigned rd, unsigned imm) {
    return 0x52800000u | ((imm & 0xffffu) << 5) | (rd & 31u);
}

static int patch_rx_code(uintptr_t base) {
    uint32_t *pw = (uint32_t *)(base + RX_INS_WIDTH), *ph = (uint32_t *)(base + RX_INS_HEIGHT);
    uint32_t nw = movz_w(8, g_geom->w), nh = movz_w(9, g_geom->h);
    if (*pw == nw && *ph == nh) return 0;                       /* already patched */
    if (*pw != RX_INS_STOCK_W || *ph != RX_INS_STOCK_H) {
        logf_("camfov: rx geometry code reads %#x/%#x, expected %#x/%#x: not patching",
              *pw, *ph, RX_INS_STOCK_W, RX_INS_STOCK_H);
        return -1;
    }
    if (poke(base + RX_INS_WIDTH, &nw, sizeof nw, prot_of(base + RX_INS_WIDTH)) < 0 ||
        poke(base + RX_INS_HEIGHT, &nh, sizeof nh, prot_of(base + RX_INS_HEIGHT)) < 0) {
        logf_("camfov: cannot write rx geometry code: %s", strerror(errno));
        return -1;
    }
    logf_("camfov: rx geometry code %#x/%#x -> %#x/%#x (w %u, h %u)", RX_INS_STOCK_W,
          RX_INS_STOCK_H, nw, nh, g_geom->w, g_geom->h);
    return 0;
}

struct find_ctx { uintptr_t base; };

static int find_lib(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    struct find_ctx *c = data;
    const char *name = info->dlpi_name;
    if (!name || !*name) return 0;
    size_t n = strlen(name), want = strlen(SENSOR_LIB);
    if (n < want || strcmp(name + n - want, SENSOR_LIB)) return 0;
    c->base = (uintptr_t)info->dlpi_addr;
    return 1;
}

static int patch_sensor_lib(void) {
    struct find_ctx c = {0};
    dl_iterate_phdr(find_lib, &c);
    if (!c.base) { logf_("camfov: %s is loaded but not in the module list", SENSOR_LIB); return -1; }

    /* The output_info entry is the one structure the receiver (hi556_plat_config_mipi_rx)
     * and librcam's readout info (_hi556_imgsys_get_readout_info) both read. Gate on its
     * name and stock values; accept the target values too, so a second pass is a no-op. */
    const char *name = (const char *)(c.base + OUTPUT_INFO_AT);
    uint16_t *ow = (uint16_t *)(c.base + OUTPUT_W_AT);
    uint16_t *oh = (uint16_t *)(c.base + OUTPUT_H_AT);
    uint16_t *ow2 = (uint16_t *)(c.base + OUTPUT_W2_AT);
    uint16_t *oh2 = (uint16_t *)(c.base + OUTPUT_H2_AT);
    uint32_t link = *(const uint32_t *)(c.base + OUTPUT_LINK_AT);
    uint16_t tw = (uint16_t)g_geom->w, th = (uint16_t)g_geom->h;
    if (strcmp(name, OUTPUT_NAME) ||
        !((ow[0] == 1920 || ow[0] == tw) && (oh[0] == 814 || oh[0] == th) &&
          (ow2[0] == 1920 || ow2[0] == tw) && (oh2[0] == 814 || oh2[0] == th))) {
        logf_("camfov: output_info at %#x is '%s' %ux%u/%ux%u, expected %s: not patching",
              OUTPUT_INFO_AT, name, ow[0], oh[0], ow2[0], oh2[0], OUTPUT_NAME);
        return -1;
    }
    /* Every mode word is checked before anything is written: a mode table that is not
     * the one these offsets came from means the whole set is suspect. */
    for (unsigned i = 0; i < g_geom->n; i++) {
        const struct mode_word *m = &g_geom->words[i];
        const uint16_t *at = (const uint16_t *)(c.base + m->vaddr);
        if (at[0] != m->reg || (at[1] != m->stock && at[1] != m->wide)) {
            logf_("camfov: mode table %#06x at %#x reads %#06x/%#06x, expected %#06x/%#06x: not patching",
                  m->reg, m->vaddr, at[0], at[1], m->reg, m->stock);
            return -1;
        }
    }

    logf_("camfov: output_info before: %ux%u / %ux%u, link %u kbps/lane", ow[0], oh[0],
          ow2[0], oh2[0], link);
    if (ow[0] != tw || oh[0] != th || ow2[0] != tw || oh2[0] != th) {
        if (poke(c.base + OUTPUT_W_AT, &tw, sizeof tw, PROT_READ) < 0 ||
            poke(c.base + OUTPUT_H_AT, &th, sizeof th, PROT_READ) < 0 ||
            poke(c.base + OUTPUT_W2_AT, &tw, sizeof tw, PROT_READ) < 0 ||
            poke(c.base + OUTPUT_H2_AT, &th, sizeof th, PROT_READ) < 0) {
            logf_("camfov: cannot write output_info geometry: %s", strerror(errno));
            return -1;
        }
    }
    for (unsigned i = 0; i < g_geom->n; i++) {
        const struct mode_word *m = &g_geom->words[i];
        if (poke(c.base + m->vaddr + 2, (const void *)&m->wide, sizeof m->wide, PROT_READ) < 0) {
            logf_("camfov: cannot write mode table %#06x: %s", m->reg, strerror(errno));
            return -1;
        }
    }
    logf_("camfov: %s patched: output_info %ux%u / %ux%u, link %u, %u mode word(s), %s",
          SENSOR_LIB, ow[0], oh[0], ow2[0], oh2[0], link, g_geom->n, g_geom->name);
    /* the receiver has to take the new geometry too, or the sensor must not be asked for it */
    if ((g_geom->w != 1920 || g_geom->h != 814) && patch_rx_code(c.base) < 0) return -1;
    return 0;
}

/* The sensor library may already be mapped when ensure_init() first runs (a
 * dependency's constructor can dlopen it before ours runs); patch it then. */
struct base_ctx { const char *suffix; uintptr_t base; };

static int find_suffix(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    struct base_ctx *c = data;
    const char *name = info->dlpi_name;
    if (!name || !*name) return 0;
    size_t n = strlen(name), want = strlen(c->suffix);
    if (n < want || strcmp(name + n - want, c->suffix)) return 0;
    c->base = (uintptr_t)info->dlpi_addr;
    return 1;
}

/* Port records: {u32 valid=1; u16 pad; u16 width; u16 height; u16 pad}, 42 copies in
 * librcam's .data and 42 in the cam-info plugin. The 1920x814 ones are the sensor
 * output's port geometry the framework validates the stream against, so they follow
 * the selected mode. */
#define CAMINFO_LIB "libdcam_cam_info_e3t_zv902.so"
static const uint8_t PORT_REC[12] = {1, 0, 0, 0, 0, 0, 0x80, 0x07, 0x2e, 0x03, 0, 0};   /* 1920 x 814 */

struct port_scan { const char *suffix; unsigned seen, done; int found; };

static void scan_segment(struct port_scan *s, uintptr_t start, size_t size) {
    if (geom_padded()) return;                          /* the VI keeps 1920 x 814 */
    uint16_t nw = (uint16_t)g_geom->w, nh = (uint16_t)g_geom->h;
    for (size_t o = 0; o + sizeof PORT_REC <= size; o += 2) {
        if (memcmp((const void *)(start + o), PORT_REC, sizeof PORT_REC)) continue;
        uint16_t *w = (uint16_t *)(start + o + 6), *h = (uint16_t *)(start + o + 8);
        if (*w == nw && *h == nh) { s->done++; continue; }   /* already patched */
        if (*w != 1920 || *h != 814) continue;
        s->seen++;
        if (poke_mem((uintptr_t)w, &nw, sizeof nw) == 0 &&
            poke_mem((uintptr_t)h, &nh, sizeof nh) == 0) s->done++;
    }
}

static int scan_ports_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    struct port_scan *s = data;
    const char *name = info->dlpi_name;
    if (!name || !*name) return 0;
    size_t n = strlen(name), want = strlen(s->suffix);
    if (n < want || strcmp(name + n - want, s->suffix)) return 0;
    for (unsigned i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type != PT_LOAD || (p->p_flags & PF_X) || p->p_memsz < 4096) continue;
        scan_segment(s, (uintptr_t)info->dlpi_addr + p->p_vaddr, (size_t)p->p_memsz);
    }
    s->found = 1;
    return 1;
}

static void patch_port_records(const char *suffix) {
    struct port_scan s = {suffix, 0, 0, 0};
    dl_iterate_phdr(scan_ports_cb, &s);
    if (!s.found) return;
    if (s.seen || s.done)
        logf_("camfov: %s sensor port records %u/%u at %ux%u", suffix, s.done, s.seen, g_geom->w, g_geom->h);
}

/* librcam carries the 0x50-byte mode struct it hands to the sensor (two copies,
 * left/right). Patch the timing fields, not the instructions that read them, so
 * _hi556_get_frame_rate() reports the same frame rate the sensor runs at. */
static int patch_librcam(void) {
    struct base_ctx c = {LIBRCAM_LIB, 0};
    dl_iterate_phdr(find_suffix, &c);
    if (!c.base) return 1;                      /* not mapped yet; a later hook retries */

    static const uint32_t mode_at[] = { LIBRCAM_MODE_A0, LIBRCAM_MODE_A1, LIBRCAM_MODE_B0, LIBRCAM_MODE_B1 };
    unsigned found = 0;
    for (unsigned i = 0; i < sizeof mode_at / sizeof mode_at[0]; i++) {
        uint8_t *m = (uint8_t *)(c.base + mode_at[i]);
        uint32_t pclk = *(uint32_t *)(m + MODE_PCLK_AT);
        uint16_t llp = *(uint16_t *)(m + MODE_LLP_AT);
        uint16_t fll = *(uint16_t *)(m + MODE_FLL_AT);
        int stock = llp == MODE_LLP_STOCK && fll == MODE_FLL_STOCK;
        int already = g_geom->fll && llp == g_geom->llp && fll == g_geom->fll;
        if (strncmp((const char *)m, MODE_NAME, sizeof MODE_NAME)) continue;   /* not a mode struct in this slot */
        if (pclk != MODE_PCLK || (!stock && !already)) {
            logf_("camfov: librcam mode at %#x reads pclk %u llp %u fll %u, expected %u/%u/%u: not patching",
                  mode_at[i], pclk, llp, fll, MODE_PCLK, MODE_LLP_STOCK, MODE_FLL_STOCK);
            return -1;
        }
        if (g_timing && g_geom->fll && !already) {
            uint16_t nllp = g_geom->llp ? g_geom->llp : llp;
            if ((nllp != llp && poke(c.base + mode_at[i] + MODE_LLP_AT, &nllp, sizeof nllp, PROT_READ) < 0) ||
                (g_geom->fll != fll && poke(c.base + mode_at[i] + MODE_FLL_AT, &g_geom->fll, sizeof g_geom->fll, PROT_READ) < 0)) {
                logf_("camfov: cannot write librcam mode at %#x: %s", mode_at[i], strerror(errno));
                return -1;
            }
        }
        logf_("camfov: librcam mode at %#x timing %u/%u -> %u/%u (pclk %u, 30 fps target %s)",
              mode_at[i], llp, fll, *(uint16_t *)(m + MODE_LLP_AT), *(uint16_t *)(m + MODE_FLL_AT),
              pclk, g_timing ? "on" : "off");
        found++;
    }
    if (!found) {
        logf_("camfov: no librcam mode struct matched in %s: not patching", LIBRCAM_LIB);
        return -1;
    }
    if (g_ports) patch_port_records(LIBRCAM_LIB);
    return 0;
}

static void patch_librcam_if_loaded(void) {
    if (!g_on || g_lumap || g_fail) return;
    int r = patch_librcam();
    if (r == 0) g_lumap = 1;
    else if (r < 0) { g_fail = 1; logf_("camfov: librcam patch did not match; leaving the camera stock"); }
}

static void patch_if_loaded(void) {
    if (!g_on || g_patched || g_fail) return;
    struct find_ctx c = {0};
    dl_iterate_phdr(find_lib, &c);
    if (!c.base) return;
    g_patched = 1;
    if (patch_sensor_lib() < 0) { g_patched = 0; g_fail = 1; }
}

/* The cam-info plugin carries the second set of port records (the framework reads the
 * port geometry from there), and it is loaded after librcam. */
static void patch_caminfo_if_loaded(void) {
    if (!g_on || g_cinfo || g_fail || !g_ports) return;
    struct base_ctx c = {CAMINFO_LIB, 0};
    dl_iterate_phdr(find_suffix, &c);
    if (!c.base) return;
    g_cinfo = 1;
    patch_port_records(CAMINFO_LIB);
}

/*
 * GOT hooks: interposition for libraries that were already loaded.
 *
 * LD_PRELOAD puts this library in front of libc for every later lookup, which is how
 * the preload half of camfov reaches the camera's file opens. Injected into a running
 * process that is impossible - bionic resolves a library's imports from the global
 * scope, and a dlopen'ed library (even with RTLD_GLOBAL) is appended behind libc. The
 * imports can still be redirected: each slot in the module's .got.plt holds the address
 * the linker wrote, so writing our function's address there has the same effect for a
 * module that is already relocated.
 */
#define LIBFRWK_LIB "libdcam_frwk.so"

struct hook_want { const char *suffix, *sym; void *hook; int done; const char *mod; };

static int hook_import_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    struct hook_want *w = data;
    const char *name = info->dlpi_name;
    if (!name || !*name) return 0;
    size_t n = strlen(name), want = strlen(w->suffix);
    if (n < want || strcmp(name + n - want, w->suffix)) return 0;

    const ElfW(Dyn) *dyn = NULL;
    for (unsigned i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type == PT_DYNAMIC) { dyn = (const ElfW(Dyn) *)(info->dlpi_addr + p->p_vaddr); break; }
    }
    if (!dyn) return 0;
    const ElfW(Sym) *symtab = NULL;
    const char *strtab = NULL;
    const ElfW(Rela) *jmprel = NULL;
    size_t pltrelsz = 0;
    /* bionic's linker leaves the DT_* pointer tags absolute; on a plain interpreter they
     * are relative to the load bias. Take whichever reading points into the mapping. */
    for (const ElfW(Dyn) *d = dyn; d->d_tag != DT_NULL; d++) {
        uintptr_t v = (uintptr_t)d->d_un.d_ptr;
        if (v && v < info->dlpi_addr) v += (uintptr_t)info->dlpi_addr;
        switch (d->d_tag) {
        case DT_SYMTAB: symtab = (const ElfW(Sym) *)v; break;
        case DT_STRTAB: strtab = (const char *)v; break;
        case DT_JMPREL: jmprel = (const ElfW(Rela) *)v; break;
        case DT_PLTRELSZ: pltrelsz = d->d_un.d_val; break;
        }
    }
    if (!symtab || !strtab || !jmprel || !pltrelsz) {
        logf_("camfov: %s: no PLT relocations found (symtab %p strtab %p jmprel %p size %zu)",
              name, (const void *)symtab, (const void *)strtab, (const void *)jmprel, pltrelsz);
        return 1;
    }
    w->mod = name;
    for (size_t o = 0; o + sizeof *jmprel <= pltrelsz; o += sizeof *jmprel) {
        const ElfW(Rela) *r = &jmprel[o / sizeof *jmprel];
        unsigned type = (unsigned)ELF64_R_TYPE(r->r_info), idx = (unsigned)ELF64_R_SYM(r->r_info);
        if (type != R_AARCH64_JUMP_SLOT && type != R_AARCH64_GLOB_DAT) continue;
        if (strcmp(strtab + symtab[idx].st_name, w->sym)) continue;
        uintptr_t slot = (uintptr_t)info->dlpi_addr + (uintptr_t)r->r_offset;
        void *old = *(void **)slot;
        if (old == w->hook) { w->done = 1; return 1; }
        if (poke(slot, &w->hook, sizeof w->hook, prot_of(slot)) < 0) {
            logf_("camfov: cannot hook %s in %s: %s", w->sym, name, strerror(errno));
            return 1;
        }
        logf_("camfov: %s: %s hook installed at %#lx (was %p)", name, w->sym,
              (unsigned long)slot, old);
        w->done = 1;
        return 1;
    }
    return 0;
}

/* Returns 1 when the module is mapped and the slot is ours, 0 when it is not mapped
 * yet (a later attempt), -1 when the module has no such import. */
static int g_hook_quiet;                 /* re-hook passes: no per-module noise */
static int hook_import(const char *suffix, const char *sym, void *hook) {
    struct hook_want w = {suffix, sym, hook, 0, NULL};
    dl_iterate_phdr(hook_import_cb, &w);
    if (w.done) return 1;
    if (!w.mod) return 0;
    if (!g_hook_quiet) logf_("camfov: %s does not import %s", suffix, sym);
    return -1;
}

/* Wrappers installed into already-loaded modules (see hook_import). */
static void *camfov_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
static int camfov_open2(const char *path, int flags);
static FILE *camfov_fopen(const char *path, const char *mode);
static int camfov_ioctl(int fd, unsigned long req, void *arg);

/*
 * Map the sensor library before the camera does.
 *
 * librcam dlopen()s it ~0.9 s into the start and copies output_info's geometry into its
 * readout info within a few ms; an injection that attaches at ~0.7 s cannot reliably be
 * faster than that copy. Loading the library first turns the race into a no-op: the
 * camera's own dlopen() then returns this mapping (bionic does not re-run constructors),
 * and it reads tables that were patched long before.
 */
static void preload_sensor_lib(void) {
    if (!g_preload || !g_on || g_fail || g_patched) return;
    struct find_ctx c = {0};
    dl_iterate_phdr(find_lib, &c);
    if (c.base) return;                              /* already mapped by the camera */
    void *h = dlopen("/system/lib64/libsensor_hi556.so", RTLD_NOW);
    if (!h) {
        logf_("camfov: preloading %s failed: %s", SENSOR_LIB, dlerror());
        return;
    }
    logf_("camfov: preloaded %s (handle %p)", SENSOR_LIB, h);
    patch_if_loaded();
}

/* librcam is the module that issues the VI format ioctl and maps the frame buffers; it is
 * mapped from the start. */
/* Hook every loaded module that imports `sym`. A single library is not enough: the VI is
 * reached through half a dozen layers (frog, sensor_phy, mdev, dcam_base ...) and which one
 * issues the ioctl is not obvious from the log. */
static int hook_all_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    struct { const char *sym; void *hook; int n; } *w = data;
    const char *name = info->dlpi_name;
    if (!name || !*name) return 0;
    struct hook_want hw = {name + strlen(name), "", w->hook, 0, NULL};
    /* hook_import() matches on a suffix; pass the module's own name as the suffix */
    if (hook_import(name, w->sym, w->hook) == 1) w->n++;
    (void)hw;
    return 0;
}

/* The ISP plugins (frog, stream filters) are dlopen'ed when a liveview opens, long after
 * the arming window: with croptrace, keep hooking modules that appear, for 3 minutes. */
static void *crop_rehook(void *arg) {
    (void)arg;
    g_hook_quiet = 1;
    for (int i = 0; i < 600; i++) {
        struct { const char *sym; void *hook; int n; } w = {"ioctl", (void *)&camfov_ioctl, 0};
        dl_iterate_phdr(hook_all_cb, &w);
        struct timespec sl = {0, 300000000L};
        nanosleep(&sl, NULL);
    }
    return NULL;
}

static int g_io_hooked;
static void hook_vdev_format(void) {
    if (!g_on || g_io_hooked || (!g_vioctl && !g_mmapdump[0] && !g_iotrace && !g_expo && g_again < 0 && !g_fll && !g_padzero && !g_center && !g_i2ctrace && !g_ni2cset && !g_ni2cafter && !g_croptrace)) return;
    struct { const char *sym; void *hook; int n; } w = {"ioctl", (void *)&camfov_ioctl, 0};
    dl_iterate_phdr(hook_all_cb, &w);
    struct { const char *sym; void *hook; int n; } m = {"mmap", (void *)&camfov_mmap, 0};
    if (g_mmapdump[0]) dl_iterate_phdr(hook_all_cb, &m);
    if (w.n > 0) g_io_hooked = 1;
    logf_("camfov: ioctl hook in %d module(s), mmap in %d", w.n, m.n);
    if (g_croptrace && g_io_hooked) {
        pthread_t t;
        if (pthread_create(&t, NULL, crop_rehook, NULL) == 0) pthread_detach(t);
    }
}

/* The stream-group configs are read by the framework's config parser, not by librcam,
 * and it sits in libraries that are DT_NEEDED (mapped before any injection). Point
 * every module that reads files at our pair of wrappers. */
static int camfov_open2(const char *path, int flags);
static FILE *camfov_fopen(const char *path, const char *mode);
static int camfov_ioctl(int fd, unsigned long req, void *arg);
static void patch_if_loaded(void);

static const char *const CONF_READERS[] = {
    "libdcam_base.so", "libdcam_frwk.so", "libdcam_camdev.so",
};
static int g_conf_hooks;                 /* modules hooked so far */

static void hook_stream_configs(void) {
    if (!g_on || (size_t)g_conf_hooks >= sizeof CONF_READERS / sizeof CONF_READERS[0]) return;
    for (unsigned i = 0; i < sizeof CONF_READERS / sizeof CONF_READERS[0]; i++) {
        int r = hook_import(CONF_READERS[i], "__open_2", (void *)&camfov_open2);
        int f = hook_import(CONF_READERS[i], "fopen", (void *)&camfov_fopen);
        if (r < 0 && f < 0) continue;              /* not mapped yet, or nothing to hook */
        if (r == 1 || f == 1) g_conf_hooks++;
        if (r < 0 || f < 0) g_conf_hooks++;        /* counts as done either way */
    }
}

/*
 * Arming into a running process.
 *
 * The libraries the patch has to touch are loaded in two stages: librcam at exec,
 * libsensor_hi556.so about 700 ms later (measured on the goggles), and the probe
 * that fixes the receiver geometry a moment after that. Injected into a process
 * that is already running, the patches therefore cannot all be applied in the
 * arm call itself: a thread keeps looking for the rest, at 200 us, until the
 * window closes.
 */
static void *arm_watch(void *arg) {
    (void)arg;
    struct timespec t0, now;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        patch_librcam_if_loaded();
        preload_sensor_lib();
        patch_if_loaded();
        patch_caminfo_if_loaded();
        hook_stream_configs();
        hook_vdev_format();
        int io_done = !(g_mmapdump[0] || g_vioctl || g_iotrace || g_expo || g_again >= 0 || g_fll || g_padzero || g_center || g_i2ctrace || g_ni2cset || g_ni2cafter || g_croptrace) || g_io_hooked;
        if (g_fail || (g_lumap && g_patched && (g_cinfo || !g_ports) && io_done &&
                       (!g_res || (size_t)g_conf_hooks >= sizeof CONF_READERS / sizeof CONF_READERS[0])))
            break;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long ms = (now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L;
        if (ms >= g_wait_ms) break;
        struct timespec sl = {0, 200000L};
        nanosleep(&sl, NULL);
    }
    clock_gettime(CLOCK_MONOTONIC, &now);
    long ms = (now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L;
    logf_("camfov: arming window closed after %ld ms: librcam %d, sensor %d, port info %d, failed %d",
          ms, g_lumap, g_patched, g_cinfo, g_fail);
    return NULL;
}

/* ---- the stream-group configs ------------------------------------------ */

/* The RAW stream line the ISP takes its buffer geometry from, and the frame-rate
 * tokens. The sensor keeps DJI's pixel clock, so a 1444-line window can only run at
 * ~30 fps: a frame-rate request of 59.94 makes the driver write a VTS smaller than the
 * frame (1134 lines for 1444 active), and a sensor whose frame length is shorter than
 * its readout streams lines without a frame boundary - which the receiver reports as
 * REDUNDANT_LINE_ERR ("the height of image is larger than expected"). 29.97 gives a
 * VTS of ~2270, and the whole pipeline then paces itself at the sensor's frame rate. */
static const char RES_STOCK[] = "res = 1920, 814";

static void rewrite_line(char *out, size_t *o, const char *line, size_t len, size_t lead, size_t body) {
    const char *p = line + lead;
    char buf[48];
    int n = -1;
    if (!geom_padded() && body == sizeof RES_STOCK - 1 && !memcmp(p, RES_STOCK, sizeof RES_STOCK - 1))
        n = snprintf(buf, sizeof buf, "res = %u, %u", g_geom->w, g_geom->h);
    memcpy(out + *o, line, lead);
    *o += lead;
    if (n > 0) {
        memcpy(out + *o, buf, (size_t)n);
        *o += (size_t)n;
    } else {
        memcpy(out + *o, p, body);
        *o += body;
    }
    if (body + lead < len) out[(*o)++] = line[len - 1];   /* the \r, if any */
}
static const char FPS_STOCK[] = "DCAM_FPS_5994";
static const char FPS_WIDE[]  = "DCAM_FPS_2997";

static int is_stream_group(const char *path) {
    static const char dir[] = "/stream_group/", tail[] = "_hi556.conf";
    size_t len = strlen(path);
    if (len < sizeof dir - 1 + sizeof tail - 1) return 0;
    if (strcmp(path + len - (sizeof tail - 1), tail)) return 0;
    return strstr(path, dir) != NULL;
}

/* `path` with every RAW `res` line at the wide geometry. Returns a NUL-terminated
 * buffer (malloc'ed) and its length, or NULL when the file cannot be read. */
static char *wide_text(const char *path, size_t *out_len) {
    int fd = (int)syscall(__NR_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0 || st.st_size > (1 << 20)) { close(fd); return NULL; }
    char *in = malloc((size_t)st.st_size + 1);
    if (!in) { close(fd); return NULL; }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, in + got, (size_t)st.st_size - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    in[got] = 0;

    /* A rewritten line grows by a few bytes at most; a quarter of the file is plenty. */
    char *out = malloc(got + got / 4 + 64);
    if (!out) { free(in); return NULL; }
    size_t o = 0;
    for (size_t i = 0; i < got;) {
        size_t end = i;
        while (end < got && in[end] != '\n') end++;
        size_t len = end - i, lead = 0;
        while (lead < len && (in[i + lead] == ' ' || in[i + lead] == '\t')) lead++;
        size_t body = len - lead;
        rewrite_line(out, &o, in + i, len, lead, body);
        if (end < got) out[o++] = '\n';
        i = end + 1;
    }
    free(in);
    out[o] = 0;
    /* Same length, so this can be done in the finished buffer. Only when the sensor really
     * runs at half rate, otherwise the pipeline would pace a 59.94 fps stream at 29.97. */
    if (g_geom->llp) {
        for (char *p = out; (size_t)(p - out) + sizeof FPS_STOCK - 1 <= o; p++) {
            if (!memcmp(p, FPS_STOCK, sizeof FPS_STOCK - 1)) memcpy(p, FPS_WIDE, sizeof FPS_WIDE - 1);
        }
    }
    *out_len = o;
    return out;
}

/* An anonymous file holding the rewritten config; the caller owns the fd. */
static int memfd_of(const char *data, size_t len) {
    int fd = (int)syscall(__NR_memfd_create, "camfov", 0x0001 /* MFD_CLOEXEC */);
    if (fd < 0) return -1;
    size_t put = 0;
    while (put < len) {
        ssize_t w = write(fd, data + put, len - put);
        if (w <= 0) { close(fd); return -1; }
        put += (size_t)w;
    }
    /* Rewind: the reader gets the fd as it is, and an fd at EOF reads as an empty
     * config (which the stream-group parser asserts on). */
    if (lseek(fd, 0, SEEK_SET) != 0) { close(fd); return -1; }
    return fd;
}

/* Shared by the three file hooks: the rewritten config's fd for `path`, or -1. */
static int serve_config(const char *path) {
    if (!g_on) return -1;
    /* librcam is DT_NEEDED (not dlopen'ed), so retry here: the first config read
     * always happens after it is mapped and before the first sensor mode set. */
    patch_librcam_if_loaded();
    patch_if_loaded();
    if (g_fail || !path) return -1;
    size_t len = 0;
    char *text = NULL;
    if (g_res && is_stream_group(path)) text = wide_text(path, &len);
    if (!text && is_camera_conf(path)) text = fov_text_of(path, &len);
    if (!text) return -1;
    int fd = memfd_of(text, len);
    free(text);
    if (fd >= 0) {
        if (is_camera_conf(path)) logf_("camfov: served %s with fov_ctrl %02x", path, g_fov);
        else logf_("camfov: served %s at %ux%u", path, g_geom->w, g_geom->h);
    }
    return fd;
}

/* The real implementation, taken from libc's own handle: RTLD_NEXT is useless for a
 * library that was dlopen'ed into the process (it is not in the global scope), and
 * RTLD_DEFAULT can return our own hook when we were loaded with RTLD_GLOBAL. */
static void *libc_sym(const char *name) {
    static void *h;
    if (!h) h = dlopen("/system/lib64/libc.so", RTLD_NOW | RTLD_NOLOAD);
    return h ? dlsym(h, name) : NULL;
}

/* The hook body. It is file-static on purpose: &__open_2 inside a shared object is
 * its PLT slot, which resolves to libc's definition in an injected (non-preloaded)
 * process - installing that address would be a no-op. A static function's address is
 * the code itself. */
static void *(*real_mmap)(void *, size_t, int, int, int, off_t);
static int (*real_ioctl)(int, unsigned long, void *);
static int (*real_open2)(const char *, int);
static FILE *(*real_fopen)(const char *, const char *);

/* Resolved once, at arm time: resolving from inside a hook re-enters bionic's linker
 * whenever the intercepted call is itself part of a dlopen() - mmap is - and crashes. */
static void resolve_real(void) {
    if (!real_mmap) real_mmap = (void *(*)(void *, size_t, int, int, int, off_t))libc_sym("mmap");
    if (!real_ioctl) real_ioctl = (int (*)(int, unsigned long, void *))libc_sym("ioctl");
    if (!real_open2) real_open2 = (int (*)(const char *, int))libc_sym("__open_2");
    if (!real_fopen) real_fopen = (FILE *(*)(const char *, const char *))libc_sym("fopen");
}

static int camfov_open2(const char *path, int flags) {
    ensure_init();
    int fd = serve_config(path);
    if (fd >= 0) return fd;
    return real_open2 ? real_open2(path, flags) : -1;
}

/* Same for the stdio path: the framework reads the stream-group configs with fopen. */
static FILE *camfov_fopen(const char *path, const char *mode) {
    ensure_init();
    int fd = serve_config(path);
    if (fd >= 0) {
        FILE *f = fdopen(fd, mode);
        if (f) return f;
        close(fd);
    }
    return real_fopen ? real_fopen(path, mode) : NULL;
}

/*
 * One frame out of the pipeline.
 *
 * The output ports are V4L2 video nodes (/dev/video3,4): librcam mmap()s the buffers and
 * cycles them with DQBUF/QBUF, so the address of a dequeued frame is already known - no
 * scanning of the process's ION pools, which is what wedged the interconnect once. Keep
 * the mmap() results, and on a DQBUF write `bytesused` bytes of the matching buffer to a
 * file. The camera's own domain can write next to the files it already writes.
 */
#define MAX_MMAPS 192
#define VIDIOC_DQBUF_REQ 0xC0585611ul

static struct { int fd; unsigned long off; void *addr; size_t len; } g_mmaps[MAX_MMAPS];
static int g_nmmaps, g_dumped;

static void *camfov_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    void *p = real_mmap ? real_mmap(addr, len, prot, flags, fd, off) : MAP_FAILED;
    if (p != MAP_FAILED && g_on && len >= (1u << 20) && g_nmmaps < MAX_MMAPS) {
        g_mmaps[g_nmmaps].fd = fd;
        g_mmaps[g_nmmaps].off = (unsigned long)off;
        g_mmaps[g_nmmaps].addr = p;
        g_mmaps[g_nmmaps].len = len;
        g_nmmaps++;
    }
    return p;
}

/* The buffer librcam just dequeued, by offset (MMAP) or by size (a dmabuf fd it mapped). */
static const void *frame_addr(uint32_t m_off, uint32_t m_fd, uint32_t bytesused, size_t *len) {
    for (int i = 0; i < g_nmmaps; i++)
        if (g_mmaps[i].off == (unsigned long)m_off && g_mmaps[i].len >= bytesused) {
            *len = g_mmaps[i].len;
            return g_mmaps[i].addr;
        }
    for (int i = 0; i < g_nmmaps; i++)
        if (g_mmaps[i].fd == (int)m_fd && g_mmaps[i].len >= bytesused) {
            *len = g_mmaps[i].len;
            return g_mmaps[i].addr;
        }
    return NULL;
}

/* Frame n goes to <mmapdump> for n = 0, <mmapdump>.<n> after that. */
static void dump_frame(const void *src, size_t len, int n) {
    char path[sizeof g_mmapdump + 8];
    if (n) snprintf(path, sizeof path, "%s.%d", g_mmapdump, n);
    else snprintf(path, sizeof path, "%s", g_mmapdump);
    int fd = (int)syscall(__NR_openat, AT_FDCWD, path,
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        logf_("camfov: cannot create %s: %s", path, strerror(errno));
        return;
    }
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, (const char *)src + done, len - done);
        if (w <= 0) break;
        done += (size_t)w;
    }
    close(fd);
    logf_("camfov: wrote %zu bytes to %s", done, path);
}

/* Two format requests carry the frame geometry, both with width at +0x08 and height at
 * +0x0c:
 *   - 0xC0585605 = VIDIOC_SUBDEV_S_FMT (88-byte v4l2_subdev_format): every pad of the
 *     media graph, sensor -> receiver -> VI -> ISP, including the 1280x720 ISP outputs;
 *   - 0xC1585605 = the video node's S_FMT, a 0x158-byte DJI variant of v4l2_format that
 *     libduml_hal_cam's vdev_format() builds (type +0x00, fourcc +0x10, plane 0
 *     sizeimage/bytesperline +0x20/+0x24). This is the one that must agree with the pads:
 *     a vdev still at 1920x814 behind pads at the new size fails with EINVAL.
 * Only requests that are exactly the stock sensor geometry are rewritten; the liveview
 * and every other size keep theirs. bytesperline/sizeimage stay as the stock frame's,
 * which is at least as large as the new one (the buffers are the stock ones). */
#define SUBDEV_FMT_REQ 0xC0585605ul
#define VDEV_FMT_REQ   0xC1585605ul
static int g_fmt_logged;

/*
 * The sensor's exposure, for a capture that cannot wait for AE.
 *
 * The ISP cannot process a frame whose geometry differs from its own pipeline config, so
 * in a non-stock mode the camera dies a few frames after stream-on - before auto exposure
 * has seen a single statistic. The only frames that come out are exposed with AE's
 * initial guess (1/440 s, gain 1x): black indoors. libsensor_phy's
 * sensor_osif_i2c_write() reaches the sensor through ioctl(I2C_RDWR) on the i2c-dev
 * node, so the coarse integration time (HI556 0x0074 high byte, 0x0075 low byte, in
 * lines) can be raised in the very write that sets it. i2ctrace logs those writes.
 */
#define I2C_RDWR_REQ 0x0707ul
static int g_i2c_n;

struct i2c_msg_ { uint16_t addr, flags, len; uint8_t *buf; };
struct i2c_rdwr_ { struct i2c_msg_ *msgs; uint32_t nmsgs; };

static void i2c_write_hook(void *arg) {
    const struct i2c_rdwr_ *d = arg;
    if (!d->msgs || d->nmsgs > 8) return;
    for (uint32_t i = 0; i < d->nmsgs; i++) {
        struct i2c_msg_ *m = &d->msgs[i];
        if ((m->flags & 1u) || m->len < 3 || !m->buf) continue;        /* reads, short writes */
        unsigned reg = (unsigned)m->buf[0] << 8 | m->buf[1], n = m->len - 2u;
        /* frame length (0x0006/7) and the exposure/gain block (0x0070-0x007f) only: the
         * sensor's init table is hundreds of writes */
        int touches = g_i2ctrace > 1 || (reg <= 0x0007 && reg + n > 0x0006) || (reg <= 0x007f && reg + n > 0x0070);
        if (g_i2ctrace && touches && g_i2c_n < (g_i2ctrace > 1 ? 3000 : 400)) {
            char hex[3 * 8 + 1] = {0};
            for (unsigned k = 0; k < n && k < 8; k++) snprintf(hex + 3 * k, 4, " %02x", m->buf[2 + k]);
            logf_("camfov: i2c %#x w %#06x [%u]%s", m->addr, reg, n, hex);
            g_i2c_n++;
        }
        for (int e = 0; e < g_ni2cafter; e++)
            if (g_i2cafter[e].trig >= reg && g_i2cafter[e].trig < reg + n) {
                g_after_due = 1;
                g_after_addr = m->addr;
            }
        for (int e = 0; e < g_ni2cset; e++) {
            unsigned t = g_i2cset[e].reg;
            if (t < reg || t + 1 >= reg + n) continue;          /* both bytes in this write */
            uint8_t *b = &m->buf[2 + (t - reg)];
            unsigned cur = (unsigned)b[0] << 8 | b[1];
            if (cur == g_i2cset[e].from) { b[0] = (uint8_t)(g_i2cset[e].to >> 8); b[1] = (uint8_t)g_i2cset[e].to; }
            logf_("camfov: i2c %#x reg %#06x = %#06x%s", m->addr, t, cur,
                  cur == g_i2cset[e].from ? " -> rewritten" : " (unexpected, left alone)");
        }
        if (g_fll > 0)
            for (unsigned k = 0; k < n; k++) {
                if (reg + k == 0x0006) m->buf[2 + k] = (uint8_t)(g_fll >> 8);
                if (reg + k == 0x0007) m->buf[2 + k] = (uint8_t)g_fll;
            }
        if (g_expo > 0 || g_again >= 0) {
            int changed = 0;
            for (unsigned k = 0; k < n; k++) {
                unsigned r = reg + k;
                if (r == 0x0077 && g_again >= 0) { m->buf[2 + k] = (uint8_t)g_again; changed = 1; }
                if (g_expo <= 0) continue;
                if (r == 0x0074) { m->buf[2 + k] = (uint8_t)(g_expo >> 8); changed = 1; }
                if (r == 0x0075) { m->buf[2 + k] = (uint8_t)g_expo; changed = 1; }
            }
            if (changed && g_i2c_n < 400) {
                logf_("camfov: i2c %#x exposure -> %d lines, gain reg -> %d", m->addr, g_expo, g_again);
                g_i2c_n++;
            }
        }
    }
}

/*
 * The padded full-field mode: the sensor sends shorter lines than the VI's 1920, so the
 * rest of every buffer row is never written and would show whatever an earlier frame
 * left there. Zero it once per capture buffer (a dmabuf; the VI never touches it again).
 */
#define DMA_BUF_SYNC_REQ 0x40086200ul
static int g_padded_fds[32], g_npadded;

/* Every frame of the padded mode, in the dequeued buffer before the ISP sees it: move each
 * row's image (the first g_center pixels) to the middle of the 1920-pixel line, clear both
 * sides, and repeat the last good row over the sensor's bad last row. The shift is even, so
 * the Bayer phase is kept. Buffers are mapped once and kept. */
static struct { int fd; uint8_t *p; uint32_t len; } g_cmaps[32];
static int g_ncmaps, g_centered;

static void center_frame(const void *arg) {
    const uint8_t *b = arg;
    if (*(const uint32_t *)(b + 0x04) != 9 || *(const uint32_t *)(b + 0x3c) != 4) return;
    uint64_t planes = *(const uint64_t *)(b + 0x40);
    if (!planes || !*(const uint32_t *)(b + 0x48)) return;
    const uint8_t *pl = (const uint8_t *)(uintptr_t)planes;
    uint32_t len = *(const uint32_t *)(pl + 0x04);
    int fd = (int)*(const uint32_t *)(pl + 0x08);
    const size_t stride = 1920 * 2;
    if (len < stride || len % stride || !real_mmap || !real_ioctl) return;
    uint8_t *p = NULL;
    for (int i = 0; i < g_ncmaps; i++) if (g_cmaps[i].fd == fd && g_cmaps[i].len == len) p = g_cmaps[i].p;
    if (!p) {
        if (g_ncmaps >= (int)(sizeof g_cmaps / sizeof g_cmaps[0])) return;
        p = real_mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (p == MAP_FAILED) { logf_("camfov: center: mmap fd %d: %s", fd, strerror(errno)); return; }
        g_cmaps[g_ncmaps].fd = fd; g_cmaps[g_ncmaps].p = p; g_cmaps[g_ncmaps].len = len; g_ncmaps++;
        logf_("camfov: center: mapped buffer fd %d", fd);
    }
    size_t w = (size_t)g_center * 2, shift = ((1920 - (size_t)g_center) / 2) & ~(size_t)1;
    size_t off = shift * 2, rows = len / stride;
    uint64_t sync = 3;                                   /* START | READ | WRITE */
    real_ioctl(fd, DMA_BUF_SYNC_REQ, &sync);
    for (size_t r = 0; r < rows; r++) {
        uint8_t *row = p + r * stride;
        memmove(row + off, row, w);
        memset(row, 0, off);
        memset(row + off + w, 0, stride - off - w);
    }
    if (rows >= 2) memcpy(p + (rows - 1) * stride, p + (rows - 2) * stride, stride);
    sync = 3 | 4;                                        /* END | READ | WRITE */
    real_ioctl(fd, DMA_BUF_SYNC_REQ, &sync);
    if (!g_centered++) logf_("camfov: center: first frame, image %d px moved by %zu", g_center, shift);
}

static void pad_zero(const void *arg) {
    const uint8_t *b = arg;
    if (*(const uint32_t *)(b + 0x04) != 9 || *(const uint32_t *)(b + 0x3c) != 4) return;   /* mplane, dmabuf */
    uint64_t planes = *(const uint64_t *)(b + 0x40);
    if (!planes || !*(const uint32_t *)(b + 0x48)) return;
    const uint8_t *pl = (const uint8_t *)(uintptr_t)planes;
    uint32_t len = *(const uint32_t *)(pl + 0x04);
    int fd = (int)*(const uint32_t *)(pl + 0x08);
    const size_t stride = 1920 * 2;
    if (len < stride || len % stride || !real_mmap || !real_ioctl) return;
    for (int i = 0; i < g_npadded; i++) if (g_padded_fds[i] == fd) return;
    if (g_npadded >= (int)(sizeof g_padded_fds / sizeof g_padded_fds[0])) return;
    uint8_t *p = real_mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { logf_("camfov: pad: mmap fd %d: %s", fd, strerror(errno)); return; }
    uint64_t sync = 2;                                   /* START | WRITE */
    real_ioctl(fd, DMA_BUF_SYNC_REQ, &sync);
    size_t from = (size_t)g_padzero * 2, rows = len / stride;
    for (size_t r = 0; r < rows; r++) memset(p + r * stride + from, 0, stride - from);
    sync = 2 | 4;                                        /* END | WRITE */
    real_ioctl(fd, DMA_BUF_SYNC_REQ, &sync);
    munmap(p, len);
    g_padded_fds[g_npadded++] = fd;
    logf_("camfov: pad: buffer fd %d zeroed from column %d (%zu rows)", fd, g_padzero, rows);
}

/*
 * Where does the liveview crop (1420 x 799 at x 250, y 7 of the 1920 x 814 frame) reach the
 * hardware? Scan every ioctl argument for it: u32 or u16 1420 within 16 bytes of 799, or of
 * 250. A hit names the request, the calling module and the bytes around it. Diagnostic.
 */
static int crop_hit(const uint8_t *a, size_t n, int w) {
    for (size_t i = 0; i + (size_t)w <= n; i += (size_t)w) {
        uint32_t v = w == 4 ? *(const uint32_t *)(a + i) : *(const uint16_t *)(a + i);
        if (v != 1420) continue;
        size_t lo = i >= 16 ? i - 16 : 0, hi = i + 16 + (size_t)w <= n ? i + 16 + (size_t)w : n;
        for (size_t j = lo; j + (size_t)w <= hi; j += (size_t)w) {
            uint32_t u = w == 4 ? *(const uint32_t *)(a + j) : *(const uint16_t *)(a + j);
            if (u == 799 || u == 798 || u == 800 || u == 250) return (int)i;
        }
    }
    return -1;
}

static void crop_trace(int fd, unsigned long req, const void *arg, const void *caller, int rc, int after) {
    if (!arg || g_croptrace_n >= 64) return;
    size_t n = (req >> 16) & 0x3fff;                 /* _IOC_SIZE */
    if (n < 8) return;
    const uint8_t *a = arg;
    int at = crop_hit(a, n, 4), w = 4;
    if (at < 0) { at = crop_hit(a, n, 2); w = 2; }
    if (at < 0) return;
    Dl_info di = {0};
    dladdr(caller, &di);
    char hex[3 * 64 + 1];
    size_t lo = at >= 24 ? (size_t)at - 24 : 0, k = 0;
    for (size_t j = lo; j < n && j < lo + 64; j++) k += (size_t)snprintf(hex + k, sizeof hex - k, "%02x ", a[j]);
    hex[k] = 0;
    logf_("camfov: crop? ioctl fd %d req %#lx size %zu u%d 1420 at +%#x (%s) from %s+%#lx -> %d: [+%#zx] %s",
          fd, req, n, w * 8, at, after ? "after" : "before", di.dli_fname ? di.dli_fname : "?",
          (unsigned long)((uintptr_t)caller - (uintptr_t)di.dli_fbase), rc, lo, hex);
    g_croptrace_n++;
}

static int camfov_ioctl(int fd, unsigned long req, void *arg) {
    if (g_on && g_croptrace) crop_trace(fd, req, arg, __builtin_return_address(0), 0, 0);
    /* Sensor rewrites only once the receiver and its tables carry the same geometry. */
    if (g_on && g_patched && !g_fail && arg && req == I2C_RDWR_REQ && (g_expo > 0 || g_again >= 0 || g_fll > 0 || g_i2ctrace || g_ni2cset || g_ni2cafter)) i2c_write_hook(arg);
    int fmt = g_on && arg && (req == SUBDEV_FMT_REQ || req == VDEV_FMT_REQ);
    int rewrote = 0;
    if (fmt && g_vioctl && (g_geom->w != 1920 || g_geom->h != 814)) {
        uint32_t *w = (uint32_t *)((uint8_t *)arg + 0x08);
        uint32_t *h = (uint32_t *)((uint8_t *)arg + 0x0c);
        /* For the subdev pads, only the Bayer ones (media-bus codes 0x3000-0x3fff: the
         * sensor -> receiver -> VI chain). The ISP's own pads (YUV codes 0x1019, 0x2004)
         * keep 1920x814: the frog pipeline config behind them is not rewritten, and an
         * ISP whose pads disagree with it fails FROG_IOC_DEQUEUE and aborts the camera. */
        uint32_t code = ((const uint32_t *)arg)[4];
        int bayer = req == VDEV_FMT_REQ || (code & 0xf000u) == 0x3000u;
        if (*w == 1920 && *h == 814 && bayer) {
            *w = g_geom->w;
            *h = g_geom->h;
            rewrote = 1;
        }
    }
    int rc = real_ioctl ? real_ioctl(fd, req, arg) : -1;
    if (req == I2C_RDWR_REQ && g_after_due && real_ioctl) {
        g_after_due = 0;
        for (int e = 0; e < g_ni2cafter; e++) {
            uint8_t b[3] = {(uint8_t)(g_i2cafter[e].reg >> 8), (uint8_t)g_i2cafter[e].reg, g_i2cafter[e].val};
            struct i2c_msg_ m = {(uint16_t)g_after_addr, 0, 3, b};
            struct i2c_rdwr_ d = {&m, 1};
            int r = real_ioctl(fd, I2C_RDWR_REQ, &d);
            logf_("camfov: i2c %#x after %#06x: wrote %#06x = %#04x -> %d", g_after_addr,
                  g_i2cafter[e].trig, g_i2cafter[e].reg, g_i2cafter[e].val, r);
        }
    }
    if (fmt && (rewrote || req == VDEV_FMT_REQ) && g_fmt_logged < 16) {
        const uint32_t *a = arg;
        if (req == VDEV_FMT_REQ)
            logf_("camfov: vdev S_FMT fd %d type %u %ux%u fourcc %#x plane0 size %u bpl %u%s -> %d",
                  fd, a[0], a[2], a[3], a[4], a[8], a[9], rewrote ? " (rewritten)" : "", rc);
        else
            logf_("camfov: subdev S_FMT fd %d which %u pad %u %ux%u code %#x (rewritten) -> %d",
                  fd, a[0], a[1], a[2], a[3], a[4], rc);
        g_fmt_logged++;
    }
    if (g_on && g_croptrace && rc == 0 && (req >> 30) & 2) crop_trace(fd, req, arg, __builtin_return_address(0), rc, 1);
    if (g_on && g_iotrace && g_iotrace_n < 80) {
        logf_("camfov: ioctl fd %d req %#lx -> %d", fd, req, rc);
        g_iotrace_n++;
    }
    if (rc == 0 && g_on && g_center > 0 && req == VIDIOC_DQBUF_REQ && arg) center_frame(arg);
    else if (rc == 0 && g_on && g_padzero > 0 && req == VIDIOC_DQBUF_REQ && arg) pad_zero(arg);
    if (rc == 0 && g_on && g_mmapdump[0] && req == VIDIOC_DQBUF_REQ && arg) {
        /* struct v4l2_buffer, aarch64: index 0x00, type 0x04, bytesused 0x08,
         * sequence 0x38, memory 0x3c, union m 0x40, length 0x48. The ports are
         * multi-planar (type 9), so m is a pointer to an array of v4l2_plane and
         * length is the plane count; a plane is {bytesused, length, m{offset,ptr,fd},
         * data_offset, reserved[11]} = 0x40 bytes. */
        const uint8_t *b = arg;
        uint32_t index = *(const uint32_t *)(b + 0x00);
        uint32_t type = *(const uint32_t *)(b + 0x04);
        uint32_t bytesused = *(const uint32_t *)(b + 0x08);
        uint32_t sequence = *(const uint32_t *)(b + 0x38);
        uint32_t memory = *(const uint32_t *)(b + 0x3c);
        uint64_t planes = *(const uint64_t *)(b + 0x40);
        uint32_t nplanes = *(const uint32_t *)(b + 0x48);
        if (!g_dumped) {
            uint32_t p_used = 0, p_len = 0;
            uint64_t p_m = 0;
            if (type == 9 && planes && nplanes) {
                const uint8_t *pl = (const uint8_t *)(uintptr_t)planes;
                p_used = *(const uint32_t *)(pl + 0x00);
                p_len = *(const uint32_t *)(pl + 0x04);
                p_m = *(const uint64_t *)(pl + 0x08);
            }
            logf_("camfov: dqbuf fd %d index %u type %u seq %u used %u memory %u planes %u "
                  "n %u | plane0 used %u len %u m %#llx (mmaps %d)",
                  fd, index, type, sequence, bytesused, memory, (unsigned)!!planes, nplanes,
                  p_used, p_len, (unsigned long long)p_m, g_nmmaps);
            size_t len = p_used ? p_used : p_len;
            const void *src = NULL;
            void *own = NULL;
            size_t ownlen = 0;
            if (p_m >= 0x10000)                     /* a user pointer */
                src = (const void *)(uintptr_t)p_m;
            else if (memory == 4 && p_m) {           /* V4L2_MEMORY_DMABUF: mmap it once */
                unsigned fd_idx = (unsigned)(uint32_t)p_m;
                ownlen = (len + 4095) & ~(size_t)4095;
                own = camfov_mmap(NULL, ownlen, PROT_READ, MAP_SHARED, (int)fd_idx, 0);
                if (own != MAP_FAILED) src = own;
                else logf_("camfov: mmap of dmabuf fd %u failed: %s", fd_idx, strerror(errno));
            } else if (len) {                        /* an mmap offset */
                size_t mlen = 0;
                src = frame_addr((uint32_t)p_m, -1, len, &mlen);
            }
            if (src && len >= 65536) {
                if (g_dumpskip > 0) {
                    g_dumpskip--;
                } else {
                    dump_frame(src, len, g_dumpn);
                    if (++g_dumpn >= g_dumpcount) g_dumped = 1;
                }
            }
            if (own && own != MAP_FAILED) munmap(own, ownlen);
        }
    }
    return rc;
}

/* ---- arming ------------------------------------------------------------ */

/* The injector (inject.c) dlopen()s this library into the running camera and calls
 * camfov_arm() with a config file path. Keys, one `key = value` per line: geom, w, h,
 * res, timing, ports, fov, log, wait, preload, the sensor register rewrites
 * (i2cset, fll, padzero) and the diagnostics below. Anything not given keeps its
 * default. The mod's program writes this file for each mode (main.c). */
static void trim(char **b, char **e) {
    while (*b < *e && (**b == ' ' || **b == '\t')) (*b)++;
    while (*e > *b && ((*e)[-1] == ' ' || (*e)[-1] == '\t' || (*e)[-1] == '\r')) (*e)--;
}

__attribute__((visibility("default"))) int camfov_arm(const char *path);
__attribute__((visibility("default"))) int camfov_arm(const char *path) {
    if (!path || !*path || !is_camera_process()) return -2;
    int fd = (int)syscall(__NR_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -3;
    static char buf[2048];
    ssize_t got = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (got <= 0) return -3;
    buf[got] = 0;

    const char *geom = NULL;
    unsigned w = 0, h = 0;
    for (char *line = buf; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *eq = strchr(line, '=');
        if (eq) {
            char *k = line, *ke = eq, *v = eq + 1, *ve = eq + 1 + strlen(eq + 1);
            *eq = 0;
            trim(&k, &ke);
            *ke = 0;
            trim(&v, &ve);
            *ve = 0;
            if (!strcmp(k, "geom")) geom = v;
            else if (!strcmp(k, "w")) w = (unsigned)strtoul(v, NULL, 10);
            else if (!strcmp(k, "h")) h = (unsigned)strtoul(v, NULL, 10);
            else if (!strcmp(k, "res")) g_res = strcmp(v, "0") != 0;
            else if (!strcmp(k, "timing")) g_timing = strcmp(v, "0") != 0;
            else if (!strcmp(k, "ports")) g_ports = strcmp(v, "0") != 0;
            else if (!strcmp(k, "fov")) g_fov = atoi(v);
            else if (!strcmp(k, "log")) snprintf(g_log_path, sizeof g_log_path, "%s", v);
            else if (!strcmp(k, "wait")) g_wait_ms = atoi(v);
            else if (!strcmp(k, "preload")) g_preload = strcmp(v, "0") != 0;
            else if (!strcmp(k, "vioctl")) g_vioctl = strcmp(v, "0") != 0;
            else if (!strcmp(k, "mmapdump")) snprintf(g_mmapdump, sizeof g_mmapdump, "%s", v);
            else if (!strcmp(k, "iotrace")) g_iotrace = strcmp(v, "0") != 0;
            else if (!strcmp(k, "dumpafter")) g_dumpskip = atoi(v);
            else if (!strcmp(k, "dumpcount")) g_dumpcount = atoi(v) > 0 ? atoi(v) : 1;
            else if (!strcmp(k, "expo")) g_expo = atoi(v);
            else if (!strcmp(k, "i2cafter")) {
                for (char *t = v; t && *t && g_ni2cafter < 8;) {
                    unsigned tr, r, x;
                    if (sscanf(t, "%x:%x:%x", &tr, &r, &x) == 3) {
                        g_i2cafter[g_ni2cafter].trig = (uint16_t)tr; g_i2cafter[g_ni2cafter].reg = (uint16_t)r;
                        g_i2cafter[g_ni2cafter].val = (uint8_t)x; g_ni2cafter++;
                    }
                    t = strchr(t, ','); if (t) t++;
                }
            }
            else if (!strcmp(k, "i2cset")) {
                for (char *t = v; t && *t && g_ni2cset < 32;) {
                    unsigned r, a, b;
                    if (sscanf(t, "%x:%x:%x", &r, &a, &b) == 3) {
                        g_i2cset[g_ni2cset].reg = (uint16_t)r; g_i2cset[g_ni2cset].from = (uint16_t)a;
                        g_i2cset[g_ni2cset].to = (uint16_t)b; g_ni2cset++;
                    }
                    t = strchr(t, ','); if (t) t++;
                }
            }
            else if (!strcmp(k, "again")) g_again = atoi(v) > 255 ? 255 : atoi(v);
            else if (!strcmp(k, "fll")) g_fll = atoi(v);
            else if (!strcmp(k, "center")) g_center = atoi(v) > 0 && atoi(v) < 1920 ? atoi(v) : 0;
            else if (!strcmp(k, "padzero")) g_padzero = atoi(v) > 0 && atoi(v) < 1920 ? atoi(v) : 0;
            else if (!strcmp(k, "i2ctrace")) g_i2ctrace = atoi(v);
            else if (!strcmp(k, "croptrace")) g_croptrace = atoi(v);
        }
        line = nl ? nl + 1 : NULL;
    }
    for (unsigned i = 0; i < sizeof GEOMETRIES / sizeof GEOMETRIES[0]; i++)
        if (geom && !strcmp(GEOMETRIES[i].name, geom)) g_geom = &GEOMETRIES[i];
    if (!g_geom)
        for (unsigned i = 0; i < sizeof GEOMETRIES / sizeof GEOMETRIES[0]; i++)
            if (GEOMETRIES[i].w == w && GEOMETRIES[i].h == h) g_geom = &GEOMETRIES[i];
    if (!g_geom) {
        logf_("camfov: geometry '%s' (%ux%u) is not one of the presets: not arming",
              geom ? geom : "", w, h);
        return -4;
    }
    g_ready = 1;
    g_on = 1;
    logf_("camfov: armed by camfov_arm(%s) at %ux%u (pid %d)", path, g_geom->w, g_geom->h,
          (int)getpid());
    resolve_real();
    patch_librcam_if_loaded();
    preload_sensor_lib();
    patch_if_loaded();
    patch_caminfo_if_loaded();
    if (g_res) hook_stream_configs();
    hook_vdev_format();
    /* With the sensor library preloaded, everything the mode needs is in place now; the
     * caller only learns this call's result, so a later failure must not hide behind it. */
    if (!g_fail && g_preload && !(g_lumap && g_patched)) {
        logf_("camfov: librcam %d, sensor %d after the arm call: leaving the camera stock", g_lumap, g_patched);
        g_fail = 1;
    }
    if (g_wait_ms > 0 && !g_fail && !(g_lumap && g_patched && (g_cinfo || !g_ports))) {
        pthread_t th;
        int rc = pthread_create(&th, NULL, arm_watch, NULL);
        if (rc == 0) pthread_detach(th);
        else {
            logf_("camfov: cannot start the arming thread: %s", strerror(rc));
            g_fail = 1;
        }
    }
    return (g_fail ? -5 : 0);
}
