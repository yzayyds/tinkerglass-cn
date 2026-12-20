// SPDX-License-Identifier: AGPL-3.0-or-later
/* What a message does: requests to the analog mod, through the files it reads. */
#ifndef BACKPACK_ACT_H
#define BACKPACK_ACT_H
#include <stddef.h>

#include "msg.h"

/* dir: the analog mod's data folder. What happened, in words for the log and Home, into said. */
void act_channel(const char *dir, const msg_t_ *m, char *said, size_t n);
/* -1: the request could not be written */
int act_record(const char *dir, int start, char *said, size_t n);
/* asked: whether the radio's last word was a start. A radio says "stop" when it boots, which must not end a
 * recording it never started: 1 only for a start, or the stop of one */
int act_record_wanted(int *asked, int start);
#endif
