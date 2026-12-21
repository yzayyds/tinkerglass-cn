/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* rec_times — DJI's files of a recording of ours get the time they really took (rec_times.c). */
#ifndef OFDM_REC_TIMES_H
#define OFDM_REC_TIMES_H

#include <stdint.h>

#include "tg.h"

#define HID __attribute__((visibility("hidden")))
HID void ofdm_times_began(int64_t t0);          /* any thread: a start that was accepted, asked for at t0 (monotonic ns) */
HID void ofdm_times_stopped(void);              /* any thread: a stop that was accepted */
HID void ofdm_times_dropped(void);              /* the one before is left as it is: another begins at once */
/* The worker, while one runs: the recorder takes a frame every `s` seconds now */
HID void ofdm_times_slot(double s);
/* The worker, every 250 ms, with the recorder's state. Touches the card only once a recording of ours is over */
HID void ofdm_times_step(const tg_host *host, int idle, int recording);

/* The time between the frames of a recording that lasted `wall` s, 0: the file's own are to stay. `slot`, `slow`: they came
 * so often at the most and at the least. *holes: the file's long gaps (hole_s in all) are to be kept on top of it */
HID double ofdm_rec_period(double wall, unsigned frames, double hole_s, double slot, double slow, int *holes);
#undef HID
#endif
