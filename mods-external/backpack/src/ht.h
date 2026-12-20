// SPDX-License-Identifier: AGPL-3.0-or-later
/* Head tracking: the goggles' head movement to the radio, as ExpressLRS's own head trackers send it, while the radio's
 * HT switch is on. A thread of its own: the IMU comes from core.hub at 100 Hz, SET_PTR leaves every 20 ms. */
#ifndef BACKPACK_HT_H
#define BACKPACK_HT_H

typedef enum {
    HT_OFF = 0,         /* the setting is off */
    HT_IDLE,            /* waiting for the radio, or for its HT switch */
    HT_SENDING,
    HT_NO_IMU,          /* the radio wants it, the goggles' motion sensor does not answer */
} ht_state_t;

/* 0, or -1 when the thread cannot start */
int ht_start(void);
void ht_stop(void);

/* From the main loop, as often as it likes: the setting, and whether the radio is up to send on */
void ht_set(int setting, int radio_up);
/* The radio's HT switch (MSP_ELRS_BACKPACK_SET_HEAD_TRACKING), -1 not known: turning it on recenters */
void ht_switch(int on);
/* Straight ahead is where the head looks now. Async-signal-safe */
void ht_recenter(void);

ht_state_t ht_state(void);
/* 1 for a few seconds after a recenter */
int ht_recentered(void);

#endif
