/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define main settings_main
#include "../settings.c"
#undef main

/* The console's loop one step per line, so a host test can change files between refreshes:
 * "poll" refreshes with the last CPU sample old enough for a share, "early" with one that is not, "down" is a key on the rail (and redraws, like main); each step renders. */
int main(void) {
    g_sources[0].label = "tinkerglass";
    tgc_join(g_sources[0].path, sizeof g_sources[0].path, TG_PATH_LOG, TG_FILE_LOG);
    g_nsources = 1;
    tg_ui *ui = tg_ui_open_popup("settings");
    if (!ui) return 1;
    console_t c = { .page = -1, .action = ACT_NONE };
    frame_t f;
    char cmd[64];
    refresh(ui, &c);
    render(ui, &c, &f);
    while (fgets(cmd, sizeof cmd, stdin)) {
        if (!strcmp(cmd, "down\n")) { handle_key(ui, &c, &f, TG_UI_DOWN); g_drawn = 0; }
        else {
            g_cpu.ms = tgc_mono_ms() + (strcmp(cmd, "early\n") ? -CPU_WINDOW_MS : CPU_WINDOW_MS);
            refresh(ui, &c);
        }
        render(ui, &c, &f);
        printf("%s\n", tg_ui_move(f.it, f.n, 0, 0) >= 0 ? "items" : "empty");
        fflush(stdout);
    }
    return 0;
}
