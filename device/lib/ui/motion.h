/*
 * motion.h — decoder for the RC Motion 3's ext_touch events: the pointer as multitouch positions
 * (with or without a contact) and the trigger as a contact.
 *
 * Header-only so a host test can drive it. SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef TG_MOTION_H
#define TG_MOTION_H

#include <linux/input.h>

#define TGM_UNKNOWN (-(1 << 30))   /* no position yet; real ones can be negative */

typedef struct {
    int x, y;
    int press_x, press_y;          /* where the trigger was pressed: pulling it moves the aim */
    int slot, down, pressed, released, moved, stale;
} tgm_touch;

#define TGM_MOVE  1
#define TGM_CLICK 2                /* the trigger was released; the target is press_x, press_y */

static inline void tgm_reset(tgm_touch *t) {
    *t = (tgm_touch){ .x = TGM_UNKNOWN, .y = TGM_UNKNOWN, .press_x = TGM_UNKNOWN, .press_y = TGM_UNKNOWN };
}

/* The screen changed under a held trigger: its release is no click. */
static inline void tgm_cancel(tgm_touch *t) {
    if (t->down || t->pressed) t->stale = 1;
}

/* One event; returns TGM_* bits at the end of a report, else 0. */
static inline int tgm_feed(tgm_touch *t, const struct input_event *e) {
    if (e->type == EV_ABS) {
        if (e->code == ABS_MT_SLOT) t->slot = e->value;
        else if (t->slot) return 0;
        else if (e->code == ABS_MT_POSITION_X && e->value != t->x) t->x = e->value, t->moved = 1;
        else if (e->code == ABS_MT_POSITION_Y && e->value != t->y) t->y = e->value, t->moved = 1;
        else if (e->code == ABS_MT_TRACKING_ID) {
            int down = e->value >= 0;
            if (down && !t->down) t->pressed = 1, t->stale = 0;
            if (!down && t->down) t->released = 1;
            t->down = down;
        }
        return 0;
    }
    if (e->type != EV_SYN || e->code != SYN_REPORT) return 0;
    if (t->pressed) t->press_x = t->x, t->press_y = t->y;
    int r = (t->moved ? TGM_MOVE : 0) | (t->released && !t->stale ? TGM_CLICK : 0);
    t->moved = t->pressed = t->released = 0;
    return r;
}

#endif
