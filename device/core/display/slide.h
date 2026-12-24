/*
 * The popup's slide-in: where the card is `t` ms into a slide of `dur` ms from `from` to `to`
 * (ease-out cubic: fast at first, settling on `to`).
 *
 * Its time is the UI's rounds added up, each counted as SLIDE_STEP_MS at most: a slow round makes
 * the slide longer instead of making the card jump.
 *
 * Header-only so a host test can drive it. SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef SLIDE_H
#define SLIDE_H

#define SLIDE_FRAME_MS 17
#define SLIDE_STEP_MS 34    /* two frames of the 60 Hz panel */

static inline long slide_time(long t, long round) {
    return t + (round < 0 ? 0 : round > SLIDE_STEP_MS ? SLIDE_STEP_MS : round);
}

static inline int slide_x(int from, int to, long t, long dur) {
    if (t >= dur) return to;
    if (t <= 0) return from;
    double u = 1.0 - (double)t / (double)dur;
    double x = to + (from - to) * u * u * u;
    return (int)(x < 0 ? x - 0.5 : x + 0.5);
}

#endif
