/* see_through — DJI's camera view and analog (see_through.c). */
#ifndef ANALOG_SEE_THROUGH_H
#define ANALOG_SEE_THROUGH_H

#include "tg.h"

/* After the build check; before it every tap passes */
void see_through_start(const tg_host *host);

enum { SEE_THROUGH_GO = 0, SEE_THROUGH_WAIT, SEE_THROUGH_REFUSE };
/* Entry worker, every round before the service would start: may it start now? The first call with the
 * camera view on turns it off; REFUSE when it stays on. */
int see_through_clear(void);

#endif
