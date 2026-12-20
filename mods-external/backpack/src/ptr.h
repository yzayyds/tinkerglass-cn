// SPDX-License-Identifier: AGPL-3.0-or-later
/* The head's angles as ExpressLRS's head trackers send them to the radio: MSP_ELRS_BACKPACK_SET_PTR. */
#ifndef BACKPACK_PTR_H
#define BACKPACK_PTR_H
#include <stddef.h>
#include <stdint.h>

/* SET_PTR for angles relative to straight ahead, degrees (yaw + right, pitch + up, roll + right ear down), into
 * out (at least 15 bytes): its length */
size_t ptr_packet(uint8_t *out, float yaw, float pitch, float roll);

/* An angle into -180..180 */
float ptr_wrap(float deg);
#endif
