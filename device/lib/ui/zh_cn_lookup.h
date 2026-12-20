/* Generated display strings and their read-only lookup.
 * Shared by tg_ui (canvas text) and core.menu (DJI's native More menu). */
#ifndef TG_ZH_CN_LOOKUP_H
#define TG_ZH_CN_LOOKUP_H

#include <string.h>

#ifdef TG_I18N_ZH
typedef struct { const char *source, *target; } tg_zh_entry;
#include "zh_cn_table.h"

/* Exact, display-time lookup. State/files stay English. */
static inline const char *tg_zh_lookup(const char *s) {
    if (!s) return s;
    int lo = 0, hi = (int)(TG_ZH_END - TG_ZH_TABLE) - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        int cmp = strcmp(s, TG_ZH_TABLE[mid].source);
        if (!cmp) return TG_ZH_TABLE[mid].target;
        if (cmp < 0) hi = mid - 1; else lo = mid + 1;
    }
    return s;
}
#else
static inline const char *tg_zh_lookup(const char *s) { return s; }
#endif

#endif
