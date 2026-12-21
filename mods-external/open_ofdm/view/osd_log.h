/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * osd_log — where the flight controller writes on the screen, for the log, and never what: pilots post this log, and the
 * OSD has their name and the place they fly at in it. Which cells are filled is enough to see a wrong grid or a switch
 * that is not read.
 */
#ifndef OFDM_OSD_LOG_H
#define OFDM_OSD_LOG_H

#include <stdio.h>
#include <string.h>
#include "rec_switch.h"

/* "osd 53x20, record switch 1: [3] 10-17 20 [19] 0-4": grid, switch, and of each row the columns that are filled.
 * Cut at a whole entry if it does not fit. Returns the length */
static inline int osd_layout(const ofdm_osd_t *o, char *out, size_t cap) {
    const int rows = o->rows < OFDM_OSD_ROWS ? o->rows : OFDM_OSD_ROWS, cols = o->cols < OFDM_OSD_COLS ? o->cols : OFDM_OSD_COLS;
    int n = snprintf(out, cap, "osd %dx%d, record switch %d:", o->cols, o->rows, rec_switch_read(o));
    if (n < 0 || (size_t)n >= cap) return 0;
    for (int r = 0; r < rows; r++) {
        for (int c = 0, first = 1; c < cols; c++) {
            if (!o->cell[r][c] || o->cell[r][c] == ' ') continue;
            const int from = c;
            while (c + 1 < cols && o->cell[r][c + 1] && o->cell[r][c + 1] != ' ') c++;
            char t[48];
            int k = first ? snprintf(t, sizeof t, " [%d] %d", r, from) : snprintf(t, sizeof t, " %d", from);
            if (c > from) k += snprintf(t + k, sizeof t - (size_t)k, "-%d", c);
            if ((size_t)(n + k) >= cap) { out[n] = 0; return n; }
            memcpy(out + n, t, (size_t)k + 1);
            n += k; first = 0;
        }
    }
    return n;
}

#endif
