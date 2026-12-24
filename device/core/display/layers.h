/*
 * The GUI's place in the display's stack of layers.
 *
 * Two layers of VOP 0 carry a UI: gfx0 (plane 5, dji_glasses) and gfx1 (plane 6, dji_arhome), over the
 * video at 0. At power-on dji_arhome takes 1 and dji_glasses 2. A dji_arhome started again (PC Display
 * stops it for its picture) comes back at 2 and the GUI moves to 1. Two layers asked onto one place:
 * the display drops one, and the GUI was gone from the panel while everything still drew it.
 *
 * Header-only so a host test can drive it. SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef LAYERS_H
#define LAYERS_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the place of `plane` in VOP 0, from the text of /proc/display/plane; -1: off, or not in there */
static inline int layer_order(const char *text, int plane) {
    char head[24];
    snprintf(head, sizeof head, "plane %d - ", plane);
    const char *end = strstr(text, "VOP 1 "), *at = strstr(text, head);
    if (!end) end = text + strlen(text);
    if (!at || at >= end) return -1;
    const char *next = strstr(at + 1, "plane "), *on = strstr(at, "actually enabled"), *order = strstr(at, "order: ");
    if (next && next < end) end = next;
    return on && on < end && order && order < end ? atoi(order + 7) : -1;
}

/* the place for the GUI on `plane` (5 or 6): its own from power-on, or the other one if that is taken */
static inline int gui_order(const char *text, int plane) {
    int own = plane == 6 ? 1 : 2;
    return layer_order(text, plane == 6 ? 5 : 6) == own ? 3 - own : own;
}

#endif
