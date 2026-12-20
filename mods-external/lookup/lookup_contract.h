/*
 * lookup_contract.h — single bridge to generated gen/tg_lookup_contract.h
 * (with matching compile-time fallbacks for standalone host unit tests).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef LOOKUP_CONTRACT_H
#define LOOKUP_CONTRACT_H

#if defined(__has_include)
#if __has_include("tg_lookup_contract.h")
#include "tg_lookup_contract.h"
#endif
#endif

#ifndef TG_LOOKUP_CTL_SOCKET
#define TG_LOOKUP_CTL_SOCKET "tg.lookup.ctl"
#endif
#ifndef TG_LOOKUP_CTL_MAGIC
#define TG_LOOKUP_CTL_MAGIC 1280005456u /* "LKUP" = 0x4C4B5550 */
#endif
#ifndef TG_LOOKUP_BEEP_SOCKET
#define TG_LOOKUP_BEEP_SOCKET "tg.lookup.beep.sock"
#endif
#ifndef TG_LOOKUP_BEEP_MAGIC
#define TG_LOOKUP_BEEP_MAGIC 1346716994u /* "BEEP" = 0x50454542 */
#endif
#ifndef TG_LOOKUP_FPS
#define TG_LOOKUP_FPS 20
#endif
#ifndef TG_LOOKUP_HYST_DEG
#define TG_LOOKUP_HYST_DEG 3
#endif
#ifndef TG_LOOKUP_BEEP_COOLDOWN_MS
#define TG_LOOKUP_BEEP_COOLDOWN_MS 4000
#endif
#ifndef TG_LOOKUP_BEEP_REPEAT_MS
#define TG_LOOKUP_BEEP_REPEAT_MS 8000
#endif

#endif /* LOOKUP_CONTRACT_H */
