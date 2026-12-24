/* Host driver for layers.h. stdin: /proc/display/plane; argv: the GUI's plane; prints the place it takes.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../layers.h"

int main(int argc, char **argv) {
    static char text[8192];
    if (argc != 2) return 2;
    text[fread(text, 1, sizeof text - 1, stdin)] = 0;
    printf("%d\n", gui_order(text, atoi(argv[1])));
    return 0;
}
