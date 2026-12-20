/*
 * snow_sprites.h — compact pixel-art festive sprites for Theme: Xmas.
 * Single source of truth shared by snow_patch.c (device) and snow_render.c (host).
 *
 * Each sprite is a 7x7 palette-indexed grid rendered at 2x2 screen pixels (14x14 px)
 * so it stays crisp on 1080p OLED panels while touching only ~90-140 pixels per sprite.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef SNOW_SPRITES_H
#define SNOW_SPRITES_H

#include <stdint.h>

#define SNOW_SPRITE_W     7
#define SNOW_SPRITE_H     7
#define SNOW_SPRITE_COUNT 4 /* 1..4; 0 means regular snowflake */

enum snow_sprite_id {
    SNOW_SPRITE_NONE = 0,
    SNOW_SPRITE_BAUBLE = 1, /* red & gold ornament ball */
    SNOW_SPRITE_STAR = 2,   /* sparkling golden star */
    SNOW_SPRITE_CANE = 3,   /* red & white candy cane */
    SNOW_SPRITE_TREE = 4,   /* green Christmas tree with gold star & ornaments */
};

/* Strictly premultiplied 0xAARRGGBB palette (r,g,b <= a; BGRA in little-endian memory). */
#define SNOW_PREMUL(a, r, g, b) \
    ((((uint32_t)(a)) << 24) | \
     ((((uint32_t)(r) * (uint32_t)(a) + 127u) / 255u) << 16) | \
     ((((uint32_t)(g) * (uint32_t)(a) + 127u) / 255u) << 8) | \
     (((uint32_t)(b) * (uint32_t)(a) + 127u) / 255u))

static const uint32_t SNOW_SPRITE_PAL[10] = {
    0x00000000u,                         /* 0: transparent */
    SNOW_PREMUL(242, 224,  42,  42),     /* 1: festive crimson red */
    SNOW_PREMUL(246, 255, 206, 210),     /* 2: glossy red highlight */
    SNOW_PREMUL(248, 255, 214,  76),     /* 3: bright warm gold */
    SNOW_PREMUL(242, 245, 158,  11),     /* 4: rich amber gold */
    SNOW_PREMUL(250, 255, 253, 238),     /* 5: sparkling white-gold */
    SNOW_PREMUL(246, 255, 255, 255),     /* 6: peppermint white */
    SNOW_PREMUL(244,  44, 128,  50),     /* 7: deep pine green */
    SNOW_PREMUL(246,  72, 174,  76),     /* 8: bright pine green */
    SNOW_PREMUL(240, 126,  86,  72),     /* 9: tree trunk brown */
};

/* 7x7 indexed bitmaps for sprites 1..4 (indexed by sprite_id - 1). */
static const uint8_t SNOW_SPRITES[SNOW_SPRITE_COUNT][SNOW_SPRITE_H][SNOW_SPRITE_W] = {
    /* 1: Red-Gold Ornament Bauble */
    {
        { 0, 0, 4, 3, 4, 0, 0 },
        { 0, 1, 1, 1, 1, 1, 0 },
        { 1, 2, 2, 1, 1, 1, 1 },
        { 1, 2, 1, 1, 1, 1, 1 },
        { 4, 3, 3, 3, 3, 3, 4 },
        { 0, 1, 1, 1, 1, 1, 0 },
        { 0, 0, 1, 1, 1, 0, 0 },
    },
    /* 2: Sparkling Golden Star */
    {
        { 0, 0, 0, 3, 0, 0, 0 },
        { 0, 4, 0, 3, 0, 4, 0 },
        { 0, 0, 3, 5, 3, 0, 0 },
        { 3, 3, 5, 5, 5, 3, 3 },
        { 0, 0, 3, 5, 3, 0, 0 },
        { 0, 4, 0, 3, 0, 4, 0 },
        { 0, 0, 0, 3, 0, 0, 0 },
    },
    /* 3: Red-White Candy Cane */
    {
        { 0, 0, 1, 6, 1, 0, 0 },
        { 0, 6, 1, 0, 6, 1, 0 },
        { 0, 1, 0, 0, 1, 6, 0 },
        { 0, 0, 0, 0, 6, 1, 0 },
        { 0, 0, 0, 0, 1, 6, 0 },
        { 0, 0, 0, 0, 6, 1, 0 },
        { 0, 0, 0, 0, 1, 6, 0 },
    },
    /* 4: Green Christmas Tree */
    {
        { 0, 0, 0, 3, 0, 0, 0 },
        { 0, 0, 8, 7, 8, 0, 0 },
        { 0, 8, 1, 8, 7, 8, 0 },
        { 0, 0, 8, 7, 3, 0, 0 },
        { 0, 8, 7, 8, 7, 1, 0 },
        { 8, 7, 3, 8, 7, 8, 7 },
        { 0, 0, 0, 9, 0, 0, 0 },
    },
};

#define SNOW_CONFETTI_COLORS 6

/* Strictly premultiplied festive confetti palette (BGRA in little-endian memory). */
static const uint32_t SNOW_CONFETTI_PAL[SNOW_CONFETTI_COLORS] = {
    SNOW_PREMUL(244, 255,  72,  88),     /* 0: coral red */
    SNOW_PREMUL(246, 255, 214,  58),     /* 1: sunny yellow */
    SNOW_PREMUL(244,  56, 214, 255),     /* 2: sky cyan */
    SNOW_PREMUL(244,  76, 232, 134),     /* 3: mint green */
    SNOW_PREMUL(244, 242,  92, 236),     /* 4: vivid magenta */
    SNOW_PREMUL(244, 255, 152,  48),     /* 5: warm orange */
};

#endif /* SNOW_SPRITES_H */
