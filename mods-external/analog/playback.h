/* playback — a video from the Album while the radio is analog (playback.c). */
#ifndef ANALOG_PLAYBACK_H
#define ANALOG_PLAYBACK_H

#include "tg.h"

void playback_start(const tg_host *host, const char *dir);      /* dir: the analog runtime directory */

/* 1: the system may hear of it. held: the picture is paused for a video */
int playback_decide(int scene, int event, int analog, int *held);

#endif
