/* Host driver for view.h. stdin, one tab-separated command per line; every answer ends with "--":
 *   types                                         AL_TYPES, one per line
 *   shown <types,> <marked> <selected> <hide> <rows>
 *                                                 of indices 0..rows-1 (rows may pass the table's
 *                                                 end, as another mod's do), those not left out,
 *                                                 space-separated
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../view.h"

static int parse_lut(char *s, int *lut) {
    int n = 0;
    for (char *t = strtok(s, ","); t && n < 32; t = strtok(NULL, ",")) lut[n++] = atoi(t);
    return n;
}

int main(void) {
    char line[1024];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        char *f[7] = { line };
        for (int i = 1; i < 7 && f[i - 1]; i++) {
            char *t = strchr(f[i - 1], '\t');
            if (t) { *t = 0; f[i] = t + 1; }
        }
        if (!strcmp(f[0], "types")) {
            for (int i = 0; i < AL_NTYPES; i++) printf("%d\n", AL_TYPES[i]);
        } else if (!strcmp(f[0], "shown") && f[5]) {
            int lut[32];
            int n = parse_lut(f[1], lut), k = 0;
            for (int r = 0; r < atoi(f[5]); r++)
                if (!al_row_hidden(lut, n, atoi(f[2]), atoi(f[3]), (unsigned)strtoul(f[4], NULL, 0), r))
                    printf(k++ ? " %d" : "%d", r);
            printf("\n");
        }
        printf("--\n");
        fflush(stdout);
    }
    return 0;
}
