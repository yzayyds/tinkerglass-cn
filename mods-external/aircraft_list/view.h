/*
 * view.h — which rows of DJI's Select Aircraft list are left out (pure, host-tested in test/).
 *
 * DJI's list is a table of product types (DuStatusMenu::UavSwitchDataSource, filled once at UI
 * start from the registered aircraft). The mod leaves that table alone and only removes rows: a
 * row whose type is hidden, unless the radio mark is on it, so the mark always has a row to sit
 * on, and the list never drops to no aircraft at all: with every row hidden and the mark off the
 * table (on analog's ANALOG), DJI's selected row stays, so analog still has a tile to copy. Every
 * other row stays, rows another mod adds past the table included.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef AL_VIEW_H
#define AL_VIEW_H

#define AL_LUT_MAX 13   /* DJI's table: int[13] */

/* The product types DJI's table holds on 01.00.1600, in its order; mod.json has one setting
 * "show_<type>" for each, in the same order. A type not listed here is always shown. */
static const int AL_TYPES[] = { 152, 159, 182, 158, 289, 124, 140, 141, 120, 126 };
#define AL_NTYPES ((int)(sizeof AL_TYPES / sizeof AL_TYPES[0]))

/* hide: bit i hides AL_TYPES[i] */
static inline int al_hidden(int type, unsigned hide) {
    for (int i = 0; i < AL_NTYPES; i++)
        if (AL_TYPES[i] == type) return (int)(hide >> i & 1u);
    return 0;
}

/* 1 if table index row of lut[n] is left out. marked: the index the radio mark is on (kept even
 * when hidden; outside the table, -1 or analog's ANALOG at n, keeps none). selected: DJI's
 * selected index, kept only when no row of the table would be left (row 0 if it is outside the
 * table). A row outside the table is not DJI's and is never left out. */
static inline int al_row_hidden(const int *lut, int n, int marked, int selected, unsigned hide, int row) {
    if (n > AL_LUT_MAX) n = AL_LUT_MAX;
    if (row < 0 || row >= n || row == marked || !al_hidden(lut[row], hide)) return 0;
    if (marked >= 0 && marked < n) return 1;
    for (int r = 0; r < n; r++)
        if (!al_hidden(lut[r], hide)) return 1;
    return row != (selected >= 0 && selected < n ? selected : 0);
}

#endif
