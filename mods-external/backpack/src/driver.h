// SPDX-License-Identifier: AGPL-3.0-or-later
/* A copy of the goggles' Wi-Fi driver with a few words changed: its log level, and the two lines it logs for every
 * frame sent whatever the level. */
#ifndef BACKPACK_DRIVER_H
#define BACKPACK_DRIVER_H
#include <stddef.h>
#include <stdint.h>

typedef struct { size_t offset; uint32_t was, now; } driver_word_t;

/* src must be size bytes with each word's was at its offset: dst becomes src with their now there. 0, or -1 with
 * the reason in err and no dst. src is only read. */
int driver_patch(const char *src, const char *dst, size_t size, const driver_word_t *w, size_t count, char *err, size_t n);
#endif
