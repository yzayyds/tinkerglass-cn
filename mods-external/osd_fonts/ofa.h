/*
 * osd_fonts: the .ofa atlas of the goggles' own OSD text, parsed and checked. Header-only and free
 * of tg.h, so a host driver (test/driver.c) runs exactly what the mod runs.
 *
 *   u32 magic "OFA1", u16 version 1, u16 faces (4: DuFontOSDFontSize22/26/32/38 in that order)
 *   faces x { u16 ascent, u16 descent, u16 glyphs, u16 0, u32 rec_off, u32 blob_off }
 *   per face: glyphs x 16 B { u16 code, i16 ox, i16 oy, u8 w, u8 h, u8 advance, u8 0, u8 0, u8 0,
 *                             u32 off }, codes strictly ascending
 *   8-bit coverage per glyph at blob_off + off, w x h, row-major
 *
 * A file is used only if every record and every glyph's coverage lies inside it and the codes are
 * sorted (the lookup is a binary search), so an uploaded file can never make the mod read past it.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef OSD_FONTS_OFA_H
#define OSD_FONTS_OFA_H

#include <stddef.h>
#include <string.h>

#define OFA_FACES 4
#define OFA_RECORD 16

typedef struct {
    unsigned short code;
    short ox, oy;
    unsigned char w, h, advance;
    unsigned int off;
} ofa_glyph;

typedef struct {
    unsigned short ascent, descent, count;
    const unsigned char *rec;       /* count records */
    const unsigned char *blob;      /* coverage, glyph offsets are relative to it */
} ofa_face;

static unsigned short ofa_rd16(const unsigned char *p) { return (unsigned short)(p[0] | (p[1] << 8)); }
static unsigned int ofa_rd32(const unsigned char *p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) |
           ((unsigned int)p[3] << 24);
}

static void ofa_record(const unsigned char *r, ofa_glyph *g) {
    g->code = ofa_rd16(r);
    g->ox = (short)ofa_rd16(r + 2);
    g->oy = (short)ofa_rd16(r + 4);
    g->w = r[6];
    g->h = r[7];
    g->advance = r[8];
    g->off = ofa_rd32(r + 12);
}

/* 0 = `buf` is a complete, consistent atlas; `face` then points into it. */
static int ofa_parse(const unsigned char *buf, size_t len, ofa_face face[OFA_FACES]) {
    if (len < 8 + 16 * OFA_FACES || memcmp(buf, "OFA1", 4) != 0 || ofa_rd16(buf + 4) != 1 ||
        ofa_rd16(buf + 6) != OFA_FACES)
        return -1;
    for (int i = 0; i < OFA_FACES; i++) {
        const unsigned char *h = buf + 8 + 16 * i;
        size_t count = ofa_rd16(h + 4), rec_off = ofa_rd32(h + 8), blob_off = ofa_rd32(h + 12);
        if (rec_off > len || count * OFA_RECORD > len - rec_off || blob_off > len) return -1;
        face[i].ascent = ofa_rd16(h);
        face[i].descent = ofa_rd16(h + 2);
        face[i].count = (unsigned short)count;
        face[i].rec = buf + rec_off;
        face[i].blob = buf + blob_off;
        int last = -1;
        for (size_t k = 0; k < count; k++) {
            ofa_glyph g;
            ofa_record(face[i].rec + OFA_RECORD * k, &g);
            if ((int)g.code <= last) return -1;
            last = g.code;
            if (g.off > len - blob_off || (size_t)g.w * g.h > len - blob_off - g.off) return -1;
        }
    }
    return 0;
}

/* 1 and *g filled if the face has `code`. */
static int ofa_find(const ofa_face *f, unsigned short code, ofa_glyph *g) {
    unsigned lo = 0, hi = f->count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        unsigned short c = ofa_rd16(f->rec + OFA_RECORD * mid);
        if (c == code) {
            ofa_record(f->rec + OFA_RECORD * mid, g);
            return 1;
        }
        if (c < code) lo = mid + 1; else hi = mid;
    }
    return 0;
}

#endif
