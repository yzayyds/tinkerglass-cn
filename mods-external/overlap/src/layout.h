/* The card's layout on disk. Two sources: the layout the phone sent last (saved as an `OLP1 look` text in the mod's data
 * folder) and the goggles' own Card position setting (tinkerglass's config file, `position=<anchor>`). The newer
 * file wins, so a change made on the goggles holds until the phone sends another.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OVERLAP_LAYOUT_H
#define OVERLAP_LAYOUT_H

#include <time.h>
#include "olp.h"

typedef struct {
    char saved[512], config[512];   /* paths; empty: that source is unused */
    time_t saved_mtime, config_mtime;
    long saved_nsec, config_nsec;
    int loaded;
} layout_files;

/* Reads both sources into *lk. Returns 1 when either file changed since the last call (or the first time), else 0
 * and leaves *lk alone. */
int layout_load(layout_files *f, olp_look *lk);

/* Saves a layout from the phone (atomic rename). 0 on success. */
int layout_save(layout_files *f, const olp_look *lk);

#endif
