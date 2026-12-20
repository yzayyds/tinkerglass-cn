/* Host driver for patterns.h. stdin, one tab-separated command per line:
 *   choices                      every choice name, one per line
 *   decide <choice> <count> <wav> [volume]
 *                                "pass", "mute" or "play hz/duty/ms ..." (duty as played)
 *   duty <duty> <volume>         the scaled duty
 *   note <choice> <volume> <all> <duty>
 *                                the duty a note of DJI's player gets, -1 = silent
 *   sets                         "<set>\t<kind>\t hz/duty/ms ..." for every pattern
 * Every answer ends with "--". SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../patterns.h"

static void notes(const snd_pattern *p) {
    for (int i = 0; i < p->count; i++) printf(" %u/%u/%u", p->n[i].hz, p->n[i].duty, p->n[i].ms);
    printf("\n");
}

int main(void) {
    static const char *const kinds[SND_KINDS] = { "move", "select", "back", "done" };
    char line[512];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        char *f[5] = { line, NULL, NULL, NULL, NULL };
        for (int i = 1; i < 5 && f[i - 1]; i++) {
            char *t = strchr(f[i - 1], '\t');
            if (t) { *t = 0; f[i] = t + 1; }
        }
        if (!strcmp(f[0], "choices")) {
            for (int c = 0; snd_choice_name(c); c++) printf("%s\n", snd_choice_name(c));
        } else if (!strcmp(f[0], "decide") && f[3]) {
            const snd_pattern *p = NULL;
            const char *wav = strcmp(f[3], "(null)") ? f[3] : NULL;
            int vol = f[4] ? atoi(f[4]) : SND_VOL_DEFAULT;
            int a = snd_decide(snd_choice(f[1]), vol, wav, (unsigned)atoi(f[2]), &p);
            if (a == SND_PLAY) {
                printf("play");
                for (int i = 0; i < p->count; i++) printf(" %u/%d/%u", p->n[i].hz, snd_duty(p->n[i].duty, vol), p->n[i].ms);
                printf("\n");
            }
            else printf("%s\n", a == SND_MUTE ? "mute" : "pass");
        } else if (!strcmp(f[0], "duty") && f[2]) {
            printf("%d\n", snd_duty(atoi(f[1]), atoi(f[2])));
        } else if (!strcmp(f[0], "note") && f[4]) {
            printf("%d\n", snd_note_duty(snd_choice(f[1]), atoi(f[2]), atoi(f[3]), atoi(f[4])));
        } else if (!strcmp(f[0], "sets")) {
            for (int s = 0; s < SND_NSETS; s++)
                for (int k = 0; k < SND_KINDS; k++) {
                    printf("%s\t%s\t", SND_SETS[s].name, kinds[k]);
                    notes(&SND_SETS[s].p[k]);
                }
        }
        printf("--\n");
    }
    return 0;
}
