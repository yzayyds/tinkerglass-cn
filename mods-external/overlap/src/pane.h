/* A per-pixel-alpha pane on the GFX1 plane, over the live video and under DJI's own UI (GFX0).
 * Device only (DJI's libduml_hal.so). SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef PANE_H
#define PANE_H

#include <stdint.h>

typedef struct pane pane_t;

/* Stops dji_arhome (it owns GFX1 by default) and takes GFX1 at (x, y) for a w x h ARGB8 pane.
 * NULL when it can't (another app holds GFX1, the HAL is missing): the reason is in the log. */
pane_t *pane_open(int w, int h, int x, int y);

/* Copies a straight-alpha BGRA canvas (stride in pixels) into a free buffer and shows it. 0 on success. */
int pane_show(pane_t *p, const uint32_t *px, int stride);

int pane_move(pane_t *p, int x, int y);

/* Releases GFX1. dji_arhome stays stopped, so the next card's pane opens without restarting it: restore it with
 * pane_restore_arhome once no card has shown for a while, and on exit. Idempotent for NULL. */
void pane_close(pane_t *p);

/* 1 while this process holds dji_arhome stopped. */
int pane_holds_arhome(void);

/* Restores dji_arhome if this process stopped it. */
void pane_restore_arhome(void);

#endif
