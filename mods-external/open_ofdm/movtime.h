/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* movtime — the frame times of a finished MOV, rewritten in place (movtime.c). */
#ifndef OFDM_MOVTIME_H
#define OFDM_MOVTIME_H

#include <stdint.h>

#define MOVTIME_SLOT 0.020              /* s: DJI's grid, a frame every second refresh of the panel at 100 Hz */
#define MOVTIME_HOLE 2.5                /* slots: a gap longer than this is a hole: frames are missing there */

typedef struct {
    uint32_t frames, created;           /* created: as in mvhd, s since 1904 */
    double seconds, holes;              /* as the file has them; holes: what its long gaps last beyond one slot each */
} movtime_t;

void movtime_slot(double s);            /* the recorder took a frame so often; MOVTIME_SLOT until told otherwise */

/* A MOV of one video track whose tables we can rewrite without moving a byte: 0, else -1 */
int movtime_read(int fd, movtime_t *out);

/* Every frame `period` s after the one before, and the file's holes kept on top of that if `holes`; the sample counts
 * and every box keep their size. 0; -1 for a file that is not such a MOV or cannot take these times (nothing written),
 * -2 for a failed write after which the file is as it was, -3 when it could not be put back: it plays, but its times are
 * partly old and partly new. `out`: the file after it. */
int movtime_retime(int fd, double period, int holes, movtime_t *out);

#endif
