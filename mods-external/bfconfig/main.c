/*
 * main.c — Standalone native Betaflight Configurator app for DJI Goggles 3 (tinkerglass).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

#include "msp.h"
#include "tg_ui.h"
#include "tgc.h"
#include "ui.h"

#define LOOP_WAIT_MS 50

int main(void) {
    signal(SIGPIPE, SIG_IGN);

    tg_ui *ui = tg_ui_open_popup("bfconfig");
    if (!ui) {
        tgc_log('E', "bfconfig", "failed to open tg_ui");
        return 1;
    }
    tg_ui_key_sounds(ui);

    bf_app app;
    bf_app_init(&app);

    int64_t now = tgc_mono_ms();
    bf_app_try_connect(&app, now);

    int dirty = 1;
    while (!app.quit) {
        if (dirty) {
            bf_ui_render(ui, &app, NULL);
            if (tg_ui_present(ui) != 0) {
                if (!app.popup_hidden) tgc_log('W', "bfconfig", "tg_ui_present failed");
                app.popup_hidden = 1;
            } else {
                app.popup_hidden = 0;
            }
            dirty = 0;
        }

        if (app.acc_calib_pending) {
            now = tgc_mono_ms();
            if (bf_app_run_pending(&app, now)) dirty = 1;
            continue;
        }

        int key = tg_ui_key(ui, LOOP_WAIT_MS);
        now = tgc_mono_ms();
        if (key != TG_UI_NONE) {
            if (bf_ui_handle_key(&app, key, now)) dirty = 1;
        } else if (!app.quit && bf_app_poll(&app, now)) {
            dirty = 1;
        }
    }

    bf_app_shutdown(&app);
    tg_ui_close(ui);
    return 0;
}
