/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host-only harness for taking screenshots of the real G3 console renderer
 * without touching goggles. It initializes the same schema and app indexes as
 * settings.c's device main(), then accepts one command per stdin line:
 *   tab N | down | up | right | left | ok | back | refresh | dump
 * Screenshots use TG_UI_DUMP (a .ppm pattern), text state uses TG_UI_TEXT.
 * Upstream's own tests don't compile this file; device builds don't either. */
#define main settings_main
#include "../../device/core/settings/settings.c"
#undef main

static int preview_key(const char *s) {
    if (!strcmp(s, "down")) return TG_UI_DOWN;
    if (!strcmp(s, "up")) return TG_UI_UP;
    if (!strcmp(s, "right")) return TG_UI_RIGHT;
    if (!strcmp(s, "left")) return TG_UI_LEFT;
    if (!strcmp(s, "ok")) return TG_UI_OK;
    if (!strcmp(s, "back")) return TG_UI_BACK;
    return TG_UI_NONE;
}

int main(void) {
    g_sources[0].label = "tinkerglass";
    tgc_join(g_sources[0].path, sizeof g_sources[0].path, TG_PATH_LOG, TG_FILE_LOG);
    g_nsources = 1;
    if (load_schema() < 0) return 2;
    for (int i = 0; i < g_nmods; i++) load_values(&g_mods[i]);
    load_apps();
    link_apps();
    sort_mods();
    sort_home();
    tg_ui *ui = tg_ui_open_popup("settings");
    if (!ui) return 1;
    console_t c = { .page = -1, .follow = -1, .action = ACT_NONE };
    frame_t f;
    char cmd[64];
    refresh(ui, &c);
    render(ui, &c, &f);
    while (fgets(cmd, sizeof cmd, stdin)) {
        cmd[strcspn(cmd, "\r\n")] = 0;
        if (!strncmp(cmd, "tab ", 4)) {
            int tab = atoi(cmd + 4);
            if (tab >= 0 && tab < NTABS) { c.tab = tab; c.content = 0; c.page = -1; g_drawn = 0; }
        } else if (!strcmp(cmd, "dump")) {
            c.note = "已应用";
        } else {
            int key = preview_key(cmd);
            if (key != TG_UI_NONE) { handle_key(ui, &c, &f, key); g_drawn = 0; }
        }
        refresh(ui, &c);
        render(ui, &c, &f);
        printf("%s\n", tg_ui_move(f.it, f.n, 0, 0) >= 0 ? "items" : "empty");
        fflush(stdout);
    }
    return 0;
}
