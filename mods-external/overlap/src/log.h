/* One log file in the run dir (shown in the console's Logs through mod.json home.logs).
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OVERLAP_LOG_H
#define OVERLAP_LOG_H

void olog_open(const char *path);
void olog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
