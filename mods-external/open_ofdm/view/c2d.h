/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* c2d.c: the goggles' 2D unit (/dev/dji_c2d) stretches the picture, strip by strip, instead of upscale.c.
 *
 * Only DJI's own library is called, never the device itself. The structures below are read off the disassembly of
 * libduml_hal.so and libOmxC2dCompositor.so of firmware 01.00.1600; C2dCompositor::blending() there scales NV12 to NV12
 * with the very fields used here. What cannot be seen there, as the kernel's part is not at hand: how fast the unit is, its
 * filter (bilinear or not) and whether the kernel looks after the caches. `open_ofdm_view c2d-test` tells. */
#ifndef OFDM_C2D_H
#define OFDM_C2D_H
#include <stddef.h>
#include <stdint.h>

#define C2D_WAIT_US 4000        /* a strip that takes longer: the unit is left alone until the program is started anew */
#define C2D_OVER    4           /* lines of the strip before that are stretched again, for the filter at the seam */

typedef struct { uint32_t x, y, w, h; } c2d_rect_t;
typedef struct {
    uint32_t cap;               /* C2D_SCALE | C2D_CROP */
    c2d_rect_t crop;
    uint32_t more[7];
    void *frame;                /* duss_frame_buffer */
} c2d_plane_t;
typedef struct {
    uint32_t blending;          /* 0: one plane is copied or scaled */
    uint8_t software, enable[2], pad;
    c2d_plane_t plane[2];
    uint32_t cap;               /* C2D_DST_WIN */
    c2d_rect_t dst_win;
    uint32_t fmt, rotate, base, up, bl, scale_type, more[5];
    uint32_t one, pad2;         /* its first byte is always 1 at DJI's */
    void *out;
    uint32_t result, pad3;      /* the kernel's error code; 0: done */
    uint64_t pad4;
} c2d_param_t;
#define C2D_SCALE   0x02u       /* a plane's: DJI sets it where it scales, not where it copies */
#define C2D_CROP    0x04u       /* a plane's: else the library's own software way takes the whole frame. DJI never has it with C2D_SCALE */
#define C2D_DST_WIN 0x02u       /* the output's */

typedef struct { uint32_t strips, failed, us_sum, us_max; } c2d_stats_t;

/* ion: the HAL's open memory device. A source buffer of w x h is made. Again with it open: nothing happens. */
int  c2d_open(void *ion, int w, int h);
int  c2d_ok(void);
int  c2d_stuck(void);                   /* it never answered: what it was given has to stay */
uint8_t *c2d_source(uint8_t **uv, int *stride);
/* Lines from..to of the source (w wide) onto lines d0..d1 of the frame, dw wide. Waits for it. -1: not done, c2d_ok() is 0 then */
int  c2d_strip(void *frame, int w, int from, int to, int dw, int d0, int d1, int wait_us);
void c2d_stats(c2d_stats_t *s);         /* starts anew */
void c2d_close(void);
#endif
