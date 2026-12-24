/* Host driver for slide.h. argv: <from> <to> <dur> [<round>]; prints slide_x for t = -1, 0 .. dur + 1, one
 * per line. With <round> too: x after each round of that many ms, until it is there. SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>

#include "../slide.h"

int main(int argc, char **argv) {
    if (argc != 4 && argc != 5) return 2;
    int from = atoi(argv[1]), to = atoi(argv[2]);
    long dur = atol(argv[3]);
    if (argc == 5) {
        long t = 0, round = atol(argv[4]);
        if (round <= 0) return 2;
        do printf("%d\n", slide_x(from, to, t = slide_time(t, round), dur)); while (t < dur);
        return 0;
    }
    for (long t = -1; t <= dur + 1; t++) printf("%d\n", slide_x(from, to, t, dur));
    return 0;
}
