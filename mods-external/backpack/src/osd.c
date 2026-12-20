// SPDX-License-Identifier: AGPL-3.0-or-later
#include <string.h>

#include "osd.h"
#include "tg_backpack_contract.h"

static void show(osd_t *o) {
    if (!o->file) o->file = osd_file_map(o->path);
    if (!o->file) {                     /* analog's folder is not there: tried again by osd_due */
        if (!o->changed) o->changed = 1;
        return;
    }
    o->changed = 0;
    osd_file_write(o->file, (const char (*)[OSD_COLS])o->cell);
}

void osd_open(osd_t *o, const char *path) {
    memset(o, 0, sizeof *o);
    o->path = path;
    show(o);                            /* what a run before left */
}

void osd_take(osd_t *o, const msg_t_ *m, long long now) {
    if (m->op == MSP_OSD_DRAW) { show(o); return; }
    if (m->op == MSP_OSD_CLEAR) memset(o->cell, 0, sizeof o->cell);
    else {
        if (m->row >= OSD_ROWS || m->col >= OSD_COLS) return;
        const size_t room = (size_t)(OSD_COLS - m->col), len = strlen(m->text);
        memcpy(o->cell[m->row] + m->col, m->text, len < room ? len : room);
    }
    if (!o->changed) o->changed = now;  /* the first one waiting: more text does not put the draw off */
}

void osd_due(osd_t *o, long long now) {
    if (o->changed && now - o->changed >= TG_BACKPACK_OSD_DRAW_MS) show(o);
}

void osd_blank(osd_t *o) {
    memset(o->cell, 0, sizeof o->cell);
    show(o);
}

void osd_close(osd_t *o) {
    osd_blank(o);
    if (o->file) munmap(o->file, sizeof *o->file);
    o->file = NULL;
}
