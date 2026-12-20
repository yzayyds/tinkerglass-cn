/*
 * Background suppression for core.display: while an app shows the GUI over its own picture
 * (a GUI-hide lease with alpha above 0), the UI's background layer must not cover that picture.
 *
 * It is done through the layer's opacity only. Its visibility is the UI's own state: DJI's UI
 * reads it back, and hiding the layer from outside moved the UI's key focus to it and left the
 * UI drawing nothing after the app had gone (BACK and OK did nothing until a restart).
 *
 *  - suppressing remembers the layer's opacity and sets 0;
 *  - while suppressed, an opacity the UI sets itself (a fade, a theme change) is kept as the
 *    value to restore and the layer goes back to 0;
 *  - restoring sets the remembered opacity again.
 *
 * Header-only so a host test can drive it. SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef BGSUPP_H
#define BGSUPP_H

typedef struct {
    int suppressed;
    int saved;          /* the layer's opacity before (or set by the UI during) suppression */
} bg_supp;

typedef int (*bgsupp_get_fn)(void *layer);
typedef void (*bgsupp_set_fn)(void *layer, int opacity);

/* Called on the UI thread, once per round of its loop. want: suppress now. */
static inline void bgsupp_tick(bg_supp *s, int want, void *layer, bgsupp_get_fn get, bgsupp_set_fn set) {
    if (!layer) return;
    if (want && !s->suppressed) {
        s->saved = get(layer);
        s->suppressed = 1;
        set(layer, 0);
    } else if (want) {
        int now = get(layer);
        if (now != 0) {              /* the UI changed it: remember, keep it hidden */
            s->saved = now;
            set(layer, 0);
        }
    } else if (s->suppressed) {
        s->suppressed = 0;
        set(layer, s->saved);
    }
}

#endif
