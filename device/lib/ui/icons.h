/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TG_ICONS_H
#define TG_ICONS_H

#include <string.h>

enum tg_ui_icon {
    TG_ICON_NONE, TG_ICON_HOME, TG_ICON_APPS, TG_ICON_SETTINGS, TG_ICON_SYSTEM, TG_ICON_WIFI,
    TG_ICON_CAST, TG_ICON_SIGNAL, TG_ICON_ROUTER, TG_ICON_DEVICES, TG_ICON_LOGS, TG_ICON_FAULT,
    TG_ICON_PERSON, TG_ICON_DISPLAY, TG_ICON_PICTURE, TG_ICON_REBOOT, TG_ICON_DISABLE,
    TG_ICON_UNINSTALL, TG_ICON_INFO, TG_ICON_CLOCK, TG_ICON_STORAGE, TG_ICON_TAG, TG_ICON_CPU,
    TG_ICON_MEMORY, TG_ICON_THERMOMETER, TG_ICON_BATTERY, TG_ICON_FAN,
};

static inline int tg_ui_icon_named(const char *name) {
    static const struct { const char *name; int icon; } glyphs[] = {
        { "signal", TG_ICON_SIGNAL }, { "router", TG_ICON_ROUTER }, { "wifi", TG_ICON_WIFI },
        { "cast", TG_ICON_CAST }, { "display", TG_ICON_DISPLAY }, { "picture", TG_ICON_PICTURE },
        { "person", TG_ICON_PERSON }, { "devices", TG_ICON_DEVICES }, { "fault", TG_ICON_FAULT },
        { "settings", TG_ICON_SETTINGS },
    };
    for (size_t i = 0; i < sizeof glyphs / sizeof glyphs[0]; i++)
        if (name && !strcmp(name, glyphs[i].name)) return glyphs[i].icon;
    return TG_ICON_NONE;
}

static inline float icon_d2(float x, float y) { return x * x + y * y; }

static inline int icon_line(float x, float y, float x0, float y0, float x1, float y1) {
    float dx = x1 - x0, dy = y1 - y0;
    float t = ((x - x0) * dx + (y - y0) * dy) / icon_d2(dx, dy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return icon_d2(x - x0 - t * dx, y - y0 - t * dy) <= 1.1f * 1.1f;
}

static inline int icon_box(float x, float y, float x0, float y0, float x1, float y1) {
    return x >= x0 && x < x1 && y >= y0 && y < y1;
}

static inline int icon_frame(float x, float y, int x0, int y0, int x1, int y1) {
    return icon_box(x, y, x0, y0, x1, y1) && !icon_box(x, y, x0 + 2, y0 + 2, x1 - 2, y1 - 2);
}

static inline int icon_ring(float x, float y, float cx, float cy, float radius) {
    float d = icon_d2(x - cx, y - cy);
    return d <= (radius + 1) * (radius + 1) && d >= (radius - 1) * (radius - 1);
}

/* Both canvases sample this 24-unit drawing: one composites straight alpha, the other premultiplied. */
static inline unsigned icon_sample(int icon, int level, float x, float y) {
    int on = 0;
#define LINE(x0,y0,x1,y1) icon_line(x, y, x0, y0, x1, y1)
#define BOX(x0,y0,x1,y1) icon_box(x, y, x0, y0, x1, y1)
#define FRAME(x0,y0,x1,y1) icon_frame(x, y, x0, y0, x1, y1)
#define RING(cx,cy,r) icon_ring(x, y, cx, cy, r)
#define DISC(cx,cy,r) (icon_d2(x - (cx), y - (cy)) <= (r) * (r))
    switch (icon) {
    case TG_ICON_HOME:
        on = LINE(2, 11, 12, 3) || LINE(12, 3, 22, 11) || LINE(5, 9, 5, 21) || LINE(19, 9, 19, 21) ||
             LINE(5, 21, 9, 21) || LINE(9, 21, 9, 14) || LINE(9, 14, 15, 14) || LINE(15, 14, 15, 21) || LINE(15, 21, 19, 21);
        break;
    case TG_ICON_APPS:
        on = (BOX(3, 3, 10, 10) || BOX(14, 3, 21, 10) || BOX(3, 14, 10, 21) || BOX(14, 14, 21, 21));
        break;
    case TG_ICON_SETTINGS:
        on = LINE(3, 5, 21, 5) || DISC(8, 5, 2.7f) || LINE(3, 12, 21, 12) || DISC(16, 12, 2.7f) ||
             LINE(3, 19, 21, 19) || DISC(8, 19, 2.7f);
        break;
    case TG_ICON_SYSTEM:
        on = LINE(12, 2.5f, 12, 12) || (RING(12, 13, 8.5f) && (y >= 13 || x < 8 || x > 16));
        break;
    case TG_ICON_LOGS:
        on = FRAME(4, 2, 20, 22) || BOX(8, 7, 16, 9) || BOX(8, 11, 16, 13) || BOX(8, 15, 14, 17);
        break;
    case TG_ICON_WIFI:
        on = DISC(12, 19, 1.7f) || (y - 20 <= -0.9f * (x > 12 ? x - 12 : 12 - x) &&
             (RING(12, 20, 7) || RING(12, 20, 13)));
        break;
    case TG_ICON_CAST:
        on = (FRAME(2, 4, 22, 19) && (x > 13 || y < 9)) || DISC(3, 19, 1.4f) ||
             (x >= 2 && y <= 20 && (RING(2, 20, 6) || RING(2, 20, 10)));
        break;
    case TG_ICON_SIGNAL: {
        int i = x >= 3 ? (int)(x - 3) / 5 : 0;
        if (i > 3 || !BOX(3 + i * 5, 16 - i * 4, 6 + i * 5, 21)) return 0;
        return i < level ? 255 : 90;
    }
    case TG_ICON_ROUTER:
        on = LINE(5, 4, 5, 13) || LINE(19, 4, 19, 13) || FRAME(2, 12, 22, 21) || BOX(6, 15.5f, 8, 17.5f) || BOX(10, 15.5f, 12, 17.5f);
        break;
    case TG_ICON_DEVICES:
        on = ((FRAME(2, 4, 18, 16) || BOX(8, 16, 10, 19) || BOX(5, 18, 13, 20)) && !BOX(12, 8, 23, 23)) || FRAME(14, 10, 22, 22);
        break;
    case TG_ICON_FAULT:
        on = LINE(12, 3, 22, 21) || LINE(22, 21, 2, 21) || LINE(2, 21, 12, 3) || LINE(12, 10, 12, 14) || DISC(12, 17.5f, 1.2f);
        break;
    case TG_ICON_PERSON:
        on = RING(12, 7, 4) || (y >= 13 && y <= 21 && RING(12, 21, 8)) || LINE(4, 21, 20, 21);
        break;
    case TG_ICON_DISPLAY:
        on = FRAME(2, 3, 22, 17) || BOX(11, 17, 13, 21) || BOX(7, 20, 17, 22);
        break;
    case TG_ICON_PICTURE:
        on = FRAME(2, 3, 22, 21) || DISC(8, 8.5f, 1.6f) || LINE(4, 17, 9, 12) || LINE(9, 12, 12, 15) ||
             LINE(12, 15, 16, 10) || LINE(16, 10, 20, 14);
        break;
    case TG_ICON_REBOOT:
        on = (RING(12, 12, 8) && !(x > 15 && y < 10)) || LINE(20, 4, 20, 10) || LINE(20, 10, 14, 10);
        break;
    case TG_ICON_DISABLE:
        on = RING(12, 12, 8) || LINE(5, 19, 19, 5);
        break;
    case TG_ICON_UNINSTALL:
        on = LINE(4, 5, 20, 5) || LINE(8, 5, 9, 3) || LINE(9, 3, 15, 3) || LINE(15, 3, 16, 5) ||
             LINE(6, 8, 7, 21) || LINE(7, 21, 17, 21) || LINE(17, 21, 18, 8) ||
             LINE(10, 9, 10, 18) || LINE(14, 9, 14, 18);
        break;
    case TG_ICON_INFO:
        on = RING(12, 12, 9) || DISC(12, 7.5f, 1.4f) || BOX(11, 10.5f, 13, 17.5f);
        break;
    case TG_ICON_CLOCK:
        on = RING(12, 12, 9) || LINE(12, 12, 12, 6.5f) || LINE(12, 12, 16, 14);
        break;
    case TG_ICON_STORAGE:
        on = FRAME(3, 4, 21, 11) || FRAME(3, 13, 21, 20) || DISC(17, 7.5f, 1.2f) || DISC(17, 16.5f, 1.2f);
        break;
    case TG_ICON_TAG:
        on = LINE(3, 3, 12, 3) || LINE(12, 3, 21, 12) || LINE(21, 12, 12, 21) || LINE(12, 21, 3, 12) ||
             LINE(3, 12, 3, 3) || DISC(8, 8, 1.7f);
        break;
    case TG_ICON_CPU:
        on = FRAME(6, 6, 18, 18) || BOX(10, 10, 14, 14) ||
             LINE(9.5f, 2, 9.5f, 5) || LINE(14.5f, 2, 14.5f, 5) || LINE(9.5f, 19, 9.5f, 22) || LINE(14.5f, 19, 14.5f, 22) ||
             LINE(2, 9.5f, 5, 9.5f) || LINE(2, 14.5f, 5, 14.5f) || LINE(19, 9.5f, 22, 9.5f) || LINE(19, 14.5f, 22, 14.5f);
        break;
    case TG_ICON_MEMORY:
        on = FRAME(2, 6, 22, 16) || BOX(5, 9, 8, 13) || BOX(10.5f, 9, 13.5f, 13) || BOX(16, 9, 19, 13) ||
             LINE(5, 16, 5, 19) || LINE(9.5f, 16, 9.5f, 19) || LINE(14.5f, 16, 14.5f, 19) || LINE(19, 16, 19, 19);
        break;
    case TG_ICON_THERMOMETER:
        on = (RING(12, 18, 3.5f) && !(y < 16 && x > 10 && x < 14)) || LINE(10, 5, 10, 15.5f) || LINE(14, 5, 14, 15.5f) ||
             (RING(12, 5, 2) && y < 5) || DISC(12, 18, 2) || LINE(12, 10, 12, 18) ||
             LINE(16.5f, 7, 19, 7) || LINE(16.5f, 10, 19, 10);
        break;
    case TG_ICON_BATTERY:
        on = FRAME(2, 7, 19, 17) || BOX(19, 10, 22, 14) || BOX(5, 10, 13, 14);
        break;
    case TG_ICON_FAN:
        on = RING(12, 12, 10) || DISC(12, 12, 1.6f) || DISC(12, 7, 2.6f) || DISC(17, 12, 2.6f) ||
             DISC(12, 17, 2.6f) || DISC(7, 12, 2.6f);
        break;
    default: break;
    }
#undef DISC
#undef RING
#undef FRAME
#undef BOX
#undef LINE
    return on ? 255 : 0;
}

static inline unsigned icon_coverage(int icon, int level, int x, int y, int size) {
    float scale = 24.0f / (float)size, l = (x + 0.25f) * scale, t = (y + 0.25f) * scale;
    float r = l + 0.5f * scale, b = t + 0.5f * scale;
    return (icon_sample(icon, level, l, t) + icon_sample(icon, level, r, t) +
            icon_sample(icon, level, l, b) + icon_sample(icon, level, r, b) + 2) / 4;
}
#endif
