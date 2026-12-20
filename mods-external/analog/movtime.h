/* movtime — the frame times of a finished MOV, rewritten in place (movtime.c). */
#ifndef ANALOG_MOVTIME_H
#define ANALOG_MOVTIME_H

#include <stdint.h>

typedef struct {
    uint32_t frames;
    double seconds;                     /* as the file has it */
} movtime_t;

/* A MOV of one video track whose tables we can rewrite without moving a byte: 0, else -1 */
int movtime_read(int fd, movtime_t *out);

/* Every frame `period` s after the one before; the sample counts and every box keep their size. 0; -1 for a file that
 * is not such a MOV (nothing written) or a failed write. `out`: the file after it. */
int movtime_retime(int fd, double period, movtime_t *out);

#endif
