// SPDX-License-Identifier: AGPL-3.0-or-later
/* The radio's OSD messages, kept as a grid and left for the analog picture to draw (osd_file.h).
 * As on the goggles they were made for, clearing and writing show at the next draw. */
#ifndef BACKPACK_OSD_H
#define BACKPACK_OSD_H
#include "osd_file.h"
#include "msg.h"

typedef struct {
    const char *path;
    osd_file_t *file;                   /* NULL while analog's directory is not there yet */
    char cell[OSD_ROWS][OSD_COLS];
    long long changed;                  /* 0: nothing waits for a draw */
} osd_t;

void osd_open(osd_t *o, const char *path);
void osd_take(osd_t *o, const msg_t_ *m, long long now);
void osd_due(osd_t *o, long long now);  /* shows what has waited too long: its draw was lost */
void osd_blank(osd_t *o);               /* nothing on the picture, at once */
void osd_close(osd_t *o);               /* blank, and the file let go */
#endif
