/* Host driver for the background mod's choice. stdin, one tab-separated command per line;
 * every answer ends with "--":
 *   presets                         "<name>\t<slug>" for every preset
 *   decide <picture> <enabled> <mine 0|1>
 *                                   a preset's slug, "mine" or "stock";
 *                                   "-" for a setting that is not set
 *   path <preset> <files dir>       the preset's shipped file
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../choice.h"

static const char *what(int c) {
    return c == BG_STOCK ? "stock" : c == BG_MINE ? "mine" : BG_PRESETS[c].slug;
}

static const char *opt(const char *s) { return s && strcmp(s, "-") ? s : NULL; }

int main(void) {
    char line[1024];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        char *f[4] = { line };
        for (int i = 1; i < 4 && f[i - 1]; i++) {
            char *t = strchr(f[i - 1], '\t');
            if (t) { *t = 0; f[i] = t + 1; }
        }
        if (!strcmp(f[0], "presets")) {
            for (int p = 0; p < BG_PRESET_COUNT; p++) printf("%s\t%s\n", BG_PRESETS[p].name, BG_PRESETS[p].slug);
        } else if (!strcmp(f[0], "decide") && f[3]) {
            printf("%s\n", what(bg_decide(opt(f[1]), opt(f[2]), atoi(f[3]))));
        } else if (!strcmp(f[0], "path") && f[2]) {
            char p[256];
            bg_preset_path(bg_preset_find(f[1]), f[2], p, sizeof p);
            printf("%s\n", p);
        }
        printf("--\n");
        fflush(stdout);
    }
    return 0;
}
