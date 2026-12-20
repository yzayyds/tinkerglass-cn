// SPDX-License-Identifier: AGPL-3.0-or-later
/* As ExpressLRS's Backpack, src/module_base.cpp: each angle in hundredths of a degree, truncated, through Arduino's
 * map() from -180..180 degrees to CRSF's 1000..2000 us; pan is the negated yaw; the payload is pan, roll, tilt. */
#include "msg.h"
#include "ptr.h"
#include "tg_backpack_contract.h"

float ptr_wrap(float deg) {
    while (deg > 180.f) deg -= 360.f;
    while (deg < -180.f) deg += 360.f;
    return deg;
}

static uint16_t servo(float deg) {
    const long x = (long)(ptr_wrap(deg) * 100.f), lo = TG_BACKPACK_HT_MIN_VALUE, hi = TG_BACKPACK_HT_MAX_VALUE;
    return (uint16_t)((x + 18000) * (hi - lo) / 36000 + lo);
}

size_t ptr_packet(uint8_t *out, float yaw, float pitch, float roll) {
    const uint16_t pan = servo(-yaw), tilt = servo(pitch), rl = servo(roll);
    const uint8_t p[6] = { (uint8_t)pan, (uint8_t)(pan >> 8), (uint8_t)rl, (uint8_t)(rl >> 8), (uint8_t)tilt, (uint8_t)(tilt >> 8) };
    return msg_command(out, MSP_ELRS_SET_PTR, p, sizeof p);
}
