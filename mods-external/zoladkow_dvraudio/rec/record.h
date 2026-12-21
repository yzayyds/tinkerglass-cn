/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef DVRAUDIO_RECORD_H
#define DVRAUDIO_RECORD_H
#include <stddef.h>
int dvr_record(void);                    /* the recorder: events on stdin (event.h); an exit code */
void dvr_last(char *out, size_t n);      /* how the last one went, a few lines */
void dvr_sd_text(char *out, size_t n);   /* whether files can go to the SD card */
int dvr_sd_dir(char *out, size_t n);     /* the card's folder for files that belong to no video: 0, or -1 without a card */
#endif
