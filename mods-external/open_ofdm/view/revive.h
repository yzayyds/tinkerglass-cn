/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The radio stopped in the middle of a flight: start it again, hook and all, and go on.
 * It happens: of 741 retunes in the logs up to 2026-12-19 seven were followed by no sample and no answer at all, each
 * time while the signal was lost, and a change of gain can do it too (radio.c). The viewer then ended, and the pilot was
 * in DJI's menus. The radio's reset line works whatever state it is in, and from there to the hook's answer it takes
 * 3.6 s. */
#ifndef OFDM_REVIVE_H
#define OFDM_REVIVE_H

#include <stdint.h>
#include "load.h"
#include "radio.h"

#define REVIVE_MAX    4             /* in a row; then something else is wrong */
#define REVIVE_FORGET 60000000u     /* us: one that ran for this long since was all right */

typedef struct { int n; unsigned all; uint64_t last; } revive_t;

/* 0: the radio is open as after radio_open(), tune and start it. -1: given up or *stop; it is closed and to be restarted stock */
static int radio_revive(revive_t *r, const char *hook, const volatile int *stop) {
    radio_drop();
    if (r->last && now_us() - r->last > REVIVE_FORGET) r->n = 0;
    while (r->n < REVIVE_MAX && !*stop) {
        r->n++; r->all++;
        if (radio_load(hook, stop) == 0 && radio_park(8000, stop) == 0 && !*stop && radio_open() == 0) {
            r->last = now_us();
            return 0;
        }
    }
    return -1;
}

#endif
