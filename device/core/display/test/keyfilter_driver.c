/* Host driver for keyfilter.h. stdin, one command per line:
 *   hidden 0|1           an app is (not) in front: it takes all buttons
 *   claim <code>...      an app takes these buttons only (none: no codes)
 * trigger <code>...     these buttons' presses are ours (none: no codes)
 * touch 0|1            filter the next reads as the touch device's, blocked or not
 *   ev <type> <code> <value>
 *   read                 filter the events given since the last read, print
 *                        the kept ones as "type code value", "fired N" when
 *                        trigger presses were taken, then "--"
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "../keyfilter.h"

int main(void) {
    static const unsigned codes[] = { 158, 28, 108, 103, 106, 105, 102 };   /* the contract's buttons, Motion left */
    kf_state s;
    memset(&s, 0, sizeof s);
    struct input_event ev[64];
    size_t n = 0;
    unsigned drop[7];
    int ndrop = 0, hidden;
    unsigned triggers[7];
    int ntriggers = 0, block = -1;
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        unsigned type, code;
        int value;
        if (sscanf(line, "hidden %d", &hidden) == 1) {
            ndrop = hidden ? 7 : 0;
            memcpy(drop, codes, sizeof drop);
            continue;
        }
        if (sscanf(line, "touch %d", &block) == 1) continue;
        if (!strncmp(line, "trigger", 7)) {
            ntriggers = 0;
            char *p = line + 7;
            int used;
            while (ntriggers < 7 && sscanf(p, "%u%n", &code, &used) == 1) { triggers[ntriggers++] = code; p += used; }
            continue;
        }
        if (!strncmp(line, "claim", 5)) {
            ndrop = 0;
            char *p = line + 5;
            int used;
            while (ndrop < 7 && sscanf(p, "%u%n", &code, &used) == 1) { drop[ndrop++] = code; p += used; }
            continue;
        }
        if (sscanf(line, "ev %u %u %d", &type, &code, &value) == 3 && n < 64) {
            memset(&ev[n], 0, sizeof ev[n]);
            ev[n].type = (unsigned short)type;
            ev[n].code = (unsigned short)code;
            ev[n].value = value;
            n++;
            continue;
        }
        if (!strncmp(line, "read", 4)) {
            int fired = 0;
            size_t k = kf_filter(&s, ev, n, drop, ndrop, codes, 7, triggers, ntriggers, &fired);
            if (block >= 0) k = kf_touch(&s, ev, k, block);
            for (size_t i = 0; i < k; i++) printf("%u %u %d\n", ev[i].type, ev[i].code, ev[i].value);
            if (fired) printf("fired %d\n", fired);
            printf("--\n");
            n = 0;
        }
    }
    return 0;
}
