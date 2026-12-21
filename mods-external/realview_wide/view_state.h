/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RVW_VIEW_STATE_H
#define RVW_VIEW_STATE_H

#include <stdbool.h>
#include <stdint.h>

enum rvw_view { RVW_OFF, RVW_PIP, RVW_FULL };

struct tg_host;

/* Publishes view.state in the run dir and keeps it current (view_state.c); -1 on failure. */
int rvw_view_start(const struct tg_host *host);

/* The stock sink also carries the drone's picture. Its frames must never
 * inherit the crop for the front cameras, even after a media restart. */
static inline bool rvw_matches_view(enum rvw_view view, uint32_t w, uint32_t h) {
    return (view == RVW_PIP && w == 1280 && h == 720) ||
           (view == RVW_FULL && w >= 1912 && w <= 1920 && h == 1080);
}

#endif
