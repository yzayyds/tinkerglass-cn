// SPDX-License-Identifier: AGPL-3.0-or-later
/* The goggles' own Wi-Fi as a receiver and sender of ESP-NOW frames: DJI's driver, quietened, holding channel 1. */
#ifndef BACKPACK_RADIO_H
#define BACKPACK_RADIO_H
#include <stddef.h>
#include <stdint.h>

#define RADIO_BUSY (-2)         /* DJI's or the network mod's Wi-Fi holds the radio */

/* run: the mod's run directory, for the driver copy. 0 listening, RADIO_BUSY, or -1 with the reason in err */
int radio_open(const uint8_t uid[6], const char *run, char *err, size_t n);

/* From a signal handler, for good: a radio_open in progress stops waiting and fails */
void radio_cancel(void);

/* frame: RING_FRAME bytes. A frame's length (802.11, no FCS), 0 none (then it sleeps ms after its reads), RADIO_BUSY once another
 * Wi-Fi has started, -1 the radio is lost */
int radio_receive(uint8_t *frame, int ms);

/* An MSP packet to the radio's backpack, from any thread: 0 sent, -1 not (no radio, or refused) */
int radio_send(const uint8_t *msp, size_t n);

/* Gives the radio back: unloads the copy, unless another Wi-Fi is using it by now. -1: the interface could not be
 * made a station again */
int radio_close(void);
#endif
