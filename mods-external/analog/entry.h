/* entry — what a press on ANALOG in Select Aircraft does (entry.c). */
#ifndef ANALOG_ENTRY_H
#define ANALOG_ENTRY_H

#include "tg.h"

/* Start the consumer thread (a detached worker). 0 = running. */
int analog_entry_start(const tg_host *host);

#endif
