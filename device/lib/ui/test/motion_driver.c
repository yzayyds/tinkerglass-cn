/* Feeds motion.h a trigger pull while the aim drifts. SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>

#include "motion.h"

static tgm_touch t;

static void ev(int type, int code, int value) {
    struct input_event e = { .type = (unsigned short)type, .code = (unsigned short)code, .value = value };
    int r = tgm_feed(&t, &e);
    if (r & TGM_MOVE) printf("move %d %d\n", t.x, t.y);
    if (r & TGM_CLICK) printf("click %d %d\n", t.press_x, t.press_y);
}
static void at(int x, int y) { ev(EV_ABS, ABS_MT_POSITION_X, x); ev(EV_ABS, ABS_MT_POSITION_Y, y); }
static void syn(void) { ev(EV_SYN, SYN_REPORT, 0); }

int main(void) {
    tgm_reset(&t);
    at(-200, 50); syn();
    at(300, 400); syn();
    ev(EV_ABS, ABS_MT_TRACKING_ID, 0); ev(EV_ABS, ABS_MT_PRESSURE, 10); syn();
    at(320, 430); syn();
    ev(EV_ABS, ABS_MT_TRACKING_ID, -1); syn();
    at(320, 430); syn();   /* unchanged: nothing */
    /* held while the screen changes: no click; the next pull clicks again */
    ev(EV_ABS, ABS_MT_TRACKING_ID, 1); syn();
    tgm_cancel(&t);
    ev(EV_ABS, ABS_MT_TRACKING_ID, -1); syn();
    ev(EV_ABS, ABS_MT_TRACKING_ID, 2); syn();
    ev(EV_ABS, ABS_MT_TRACKING_ID, -1); syn();
    return 0;
}
