// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * rec_mode.h — the settings "Recording" and "Start recording", out of the menu's file text, for the viewer
 * (settings.c) and the recorder in the preload (record.c) alike. Pure C.
 *
 * "Recording" took the place of "Lossless recording" (cells): a file of before without it is read by its cells value
 * (Off: DJI's recorder alone, Both, Lossless only). Neither there: Both, as released.
 */
#ifndef OFDM_REC_MODE_H
#define OFDM_REC_MODE_H

#include <string.h>
#include "dev_conf.h"

enum { OFDM_REC_OFF, OFDM_REC_DJI, OFDM_REC_LOSSLESS, OFDM_REC_BOTH };
enum { OFDM_REC_START_SWITCH, OFDM_REC_START_PICTURE };

static const char *const OFDM_REC_MODES[] = { "Off", "DJI (30 fps)", "Lossless (60 fps)", "Both", NULL };
static const char *const OFDM_REC_STARTS[] = { "Switch or button", "Automatic", NULL };

/* OFDM_REC_* of a value of "recording" (have_rec) or else of the old "cells" (have_cells); -1 neither tells */
static inline int ofdm_rec_mode_of(const char *rec, const char *cells) {
    if (rec)
        for (int i = 0; OFDM_REC_MODES[i]; i++)
            if (!strcmp(rec, OFDM_REC_MODES[i])) return i;
    if (cells) {
        if (!strcmp(cells, "Off")) return OFDM_REC_DJI;
        if (!strcmp(cells, "Both")) return OFDM_REC_BOTH;
        if (!strcmp(cells, "Lossless only")) return OFDM_REC_LOSSLESS;
    }
    return -1;
}

/* The menu's file text (NULL: none) */
static inline int ofdm_rec_mode(const char *text) {
    char rec[40], cells[40];
    const int r = text && ofdm_conf_value(text, "recording", rec, sizeof rec);
    const int c = text && ofdm_conf_value(text, "cells", cells, sizeof cells);
    const int m = ofdm_rec_mode_of(r ? rec : NULL, c ? cells : NULL);
    return m < 0 ? OFDM_REC_BOTH : m;
}

static inline int ofdm_rec_start_of(const char *v) {
    /* "As soon as the picture is there": its name before it was shortened */
    return v && (!strcmp(v, OFDM_REC_STARTS[OFDM_REC_START_PICTURE]) || !strcmp(v, "As soon as the picture is there"))
           ? OFDM_REC_START_PICTURE : OFDM_REC_START_SWITCH;
}

static inline int ofdm_rec_start(const char *text) {
    char v[48];
    return ofdm_rec_start_of(text && ofdm_conf_value(text, "rec_start", v, sizeof v) ? v : NULL);
}

/* The lossless part, as cells_rec.h counts it: 0 none, 1 next to DJI's, 2 instead of it */
static inline int ofdm_rec_cells(int mode) {
    return mode == OFDM_REC_BOTH ? 1 : mode == OFDM_REC_LOSSLESS ? 2 : 0;
}

#endif /* OFDM_REC_MODE_H */
