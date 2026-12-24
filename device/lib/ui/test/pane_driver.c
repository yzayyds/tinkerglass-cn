// SPDX-License-Identifier: AGPL-3.0-or-later
/* tg_ui_pane draws only what changed since the last pane, and publishes only that. Random panes on
 * a popup, each compared with a full redraw on a second canvas: the pixels of the card, and the
 * frame file with a whole publish of that canvas. argv: seed, panes. Prints "ok <partial>", how many
 * were not drawn whole, or the first difference. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_internal.h"

static unsigned rnd(unsigned n) { return (unsigned)rand() % n; }
static const char *pick(const char *const *v, unsigned n) { return v[rnd(n)]; }

static const char *const TEXTS[] = { "", "Volume", "PC Display", "A label far too long for the width that its row leaves for it, so it is cut",
                                     "gjpqy ÄÖ", "30 %", "›" };
#define TEXT pick(TEXTS, 7)
#define MAYBE(v) (rnd(2) ? (v) : NULL)

static tg_ui_item any_item(void) {
    static const uint32_t dots[] = { 0, TG_UI_DOT_AMBER, 0x80ffffffu };
    return (tg_ui_item){ .label = TEXT, .detail = MAYBE(TEXT), .value = TEXT, .kind = (int)rnd(TG_ITEM_METER + 1), .pos = (int)rnd(101), .max = 100,
                         .icon = (int)rnd(8), .level = (int)rnd(4), .dot = dots[rnd(3)], .danger = !rnd(5), .tag = MAYBE("live"),
                         .keys = MAYBE("OK  open") };
}

static void themed(tg_ui *a, tg_ui *b, tg_palette *pal, tg_style *st) {
    for (int i = 0; i < TG_PAL_COUNT; i++) pal->color[i] = (rnd(4) ? 0xff000000u : (uint32_t)rnd(256) << 24) | (rnd(4096) << 12 | rnd(4096));
    *st = (tg_style){ .square = rnd(3) * 50, .flags = rnd(8), .bevel_light = 0xffffffffu, .bevel_dark = 0xff000000u,
                      .title_from = rnd(2) ? 0xff000080u : 0, .title_to = 0xff1084d0u, .title_text = 0xffffffffu, .field = 0xffffffffu,
                      .field_edge = 0xff808080u, .check = 0xff000000u, .thumb = 0xffc0c0c0u };
    tg_ui *both[] = { a, b };
    for (int i = 0; i < 2; i++) { tg_ui_set_palette(both[i], pal); tg_ui_set_style(both[i], st); }
}

int main(int argc, char **argv) {
    srand(argc > 1 ? (unsigned)atoi(argv[1]) : 1);
    int panes = argc > 2 ? atoi(argv[2]) : 100, partial = 0;
    tg_ui *ui = tg_ui_open_popup("pane-test"), *full = tg_ui_open_canvas("pane-test");
    if (!ui || !full || !ui->popup) { puts("open failed"); return 1; }
    full->popup = 1;
    full->pop_x = ui->pop_x; full->pop_y = ui->pop_y; full->pop_w = ui->pop_w; full->pop_h = ui->pop_h;
    tg_ui_pixels(full);                  /* the pointer is out: always drawn whole */
    size_t len = sizeof(tg_popup_hdr) + (size_t)ui->pop_w * ui->pop_h * 4;
    tg_popup_hdr *want = calloc(1, len);
    if (!want) return 1;
    *want = (tg_popup_hdr){ .magic = TG_POPUP_MAGIC, .x = ui->pop_x, .y = ui->pop_y, .w = ui->pop_w, .h = ui->pop_h };

    static tg_palette pal[2];
    static tg_style st[2];
    tg_ui_tab tabs[4] = { { "Home", 1, 0, NULL }, { "Mods", 2, 0, "11" }, { "Logs", 3, TG_UI_DOT_AMBER, NULL }, { "System", 4, 0, NULL } };
    tg_ui_line live[2] = { { "Link", "90 %", TG_UI_DOT_AMBER }, { "Video", "off", 0 } };
    tg_ui_item it[12];
    int n = 0;
    tg_ui_screen s = { .tabs = tabs, .ntabs = 4, .live = live, .nlive = 2, .items = it, .hint = "BACK  categories" };
    for (int i = 0; i < panes; i++) {
        unsigned what = i ? rnd(12) : 0;
        if (what == 0) { n = (int)rnd(12) + 1; for (int k = 0; k < n; k++) it[k] = any_item(); s.pinned = rnd(3) ? 0 : (int)rnd(3); s.scroll = !rnd(4); }
        else if (what == 1) { s.focus = !s.focus; }
        else if (what == 2) { s.tab = (int)rnd(4); s.dim_rail = rnd(2); }
        else if (what == 3) { s.head = (tg_ui_head){ .title = TEXT, .status = MAYBE(TEXT), .note = MAYBE("Saved"), .note_failed = rnd(2) }; }
        else if (what == 4) { tabs[rnd(4)].value = MAYBE("7"); live[rnd(2)].value = TEXT; }
        else if (what == 5) { it[rnd((unsigned)n)] = any_item(); }
        else if (what == 6 && !rnd(4)) { int k = i & 1; themed(ui, full, &pal[k], &st[k]); }
        else if (what == 7) {            /* something over the pane, shown or not */
            int x = ui->pop_x + (int)rnd(900), y = ui->pop_y + (int)rnd(800);
            uint32_t c = 0x80ff0000u | rnd(256);
            tg_ui_rect(ui, x, y, 200, 90, 12, c); tg_ui_rect(full, x, y, 200, 90, 12, c);
            if (rnd(2)) { tg_ui_present(ui); tg_popup_write(want, full->px, TG_UI_W); }
        } else if (what == 8 && !rnd(3)) {
            tg_ui_message(ui, TEXT, TEXT); tg_ui_present(ui);
        } else s.sel = (int)rnd((unsigned)n);
        if (s.sel >= n) s.sel = 0;
        s.n = n;
        tg_ui_pane(ui, &s);
        tg_ui_pane(full, &s);
        long area = 0;
        for (int k = 0; k < ui->ndamage; k++) area += (long)(ui->damage[k].x1 - ui->damage[k].x0) * (ui->damage[k].y1 - ui->damage[k].y0);
        partial += area < (long)ui->pop_w * ui->pop_h;
        for (int y = ui->pop_y; y < ui->pop_y + ui->pop_h; y++)
            for (int x = ui->pop_x; x < ui->pop_x + ui->pop_w; x++)
                if (ui->px[y * TG_UI_W + x] != full->px[y * TG_UI_W + x]) { printf("pane %d (change %u): canvas differs at %d,%d\n", i, what, x, y); return 1; }
        if (!rnd(5)) continue;           /* not shown: the next frame has to bring it too */
        tg_ui_present(ui);
        tg_popup_write(want, full->px, TG_UI_W);
        if (memcmp(tg_popup_pixels(ui->popup_map), tg_popup_pixels(want), len - sizeof *want)) { printf("pane %d (change %u): frame differs\n", i, what); return 1; }
    }
    printf("ok %d\n", partial);
    tg_ui_close(ui);
    return 0;
}
