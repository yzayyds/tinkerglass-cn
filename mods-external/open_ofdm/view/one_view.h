/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * one_view — one viewer at a time, by a lock that others look at: entry.c takes it for a moment, shared, four times a
 * second, to see whether a viewer runs. A viewer that starts in that moment found it taken and ended with "another
 * instance is already running". So it is tried for a while before that is believed.
 */
#ifndef OFDM_ONE_VIEW_H
#define OFDM_ONE_VIEW_H

#include <errno.h>
#include <sys/file.h>
#include <unistd.h>

#define ONE_VIEW_TRIES 60           /* 5 ms apart: 0.3 s */

/* 0: ours until fd is closed; -1: another viewer has it */
static inline int one_view(int fd) {
    for (int i = 0; flock(fd, LOCK_EX | LOCK_NB) != 0; i++) {
        if ((errno != EWOULDBLOCK && errno != EINTR) || i >= ONE_VIEW_TRIES) return -1;
        usleep(5000);
    }
    return 0;
}

#endif
