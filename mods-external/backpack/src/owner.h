// SPDX-License-Identifier: AGPL-3.0-or-later
/* Sharing the radio with the network mod. This mod holds a lock while it has the radio and gives it back once that
 * mod's link starts; the network mod publishes its state before it waits for the lock, so one always sees the other
 * (mods/network/src/wifi.c). */
#ifndef BACKPACK_OWNER_H
#define BACKPACK_OWNER_H

/* run: this mod's run directory. 0 the lock is ours, -1 */
int owner_take(const char *run);
void owner_give(void);
/* While the lock is held: that the driver is (1) or no longer is (0) our copy. It stays in the lock file, so the
 * network mod refuses a radio that a crash or a failed restore left changed; a reboot makes the mark stale */
int owner_mark(int changed);            /* -1: not written */
/* The network mod's link is up, starting or stopping */
int owner_network(const char *run);
#endif
