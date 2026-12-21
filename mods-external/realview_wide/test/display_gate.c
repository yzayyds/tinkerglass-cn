/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include "../display.c"

static unsigned crops, blends;
static bool reject_shift;
static struct crop_arg crop;
static struct blend_arg blend;

static int fake_crop(void *sink, uint8_t plane, struct crop_arg *arg) {
    (void)sink;
    (void)plane;
    crop = *arg;
    crops++;
    return 0;
}

static int fake_blend(void *sink, uint8_t plane, struct blend_arg *arg) {
    (void)sink;
    (void)plane;
    if (reject_shift && arg->x != 240) return -1;
    blend = *arg;
    blends++;
    return 0;
}

static int fake_push(void *sink, uint8_t plane, void *f) {
    (void)sink;
    (void)plane;
    (void)f;
    return 0;
}

static void frame(void *sink, uint8_t plane, uint32_t width, uint32_t height) {
    uint32_t data[16] = {0};
    data[0x38 / 4] = width;
    data[0x3c / 4] = height;
    assert(hook_push(sink, plane, data) == 0);
}

int main(void) {
    real_crop = fake_crop;
    real_blend = fake_blend;
    real_push = fake_push;
    int sink = 1;
    struct blend_arg base = {.x = 240};
    g_want = (struct crop_arg){.en = 1, .w = 928, .h = 720};
    g_of_w = 1280;
    g_of_h = 720;

    /* The shared sink displays the full drone frame while Real View is closed. */
    hook_blend(&sink, 4, &base);
    frame(&sink, 4, 1440, 1080);
    frame(&sink, 4, 1920, 1080);
    assert(crops == 0 && blends == 1 && blend.x == 240);

    g_view = RVW_PIP;
    g_gen++;
    frame(&sink, 4, 1440, 1080);
    frame(&sink, 4, 1920, 1080);
    assert(crops == 0);
    frame(&sink, 4, 1280, 720);
    assert(crops == 1 && crop.en && crop.w == 928 && blend.x == 416);
    frame(&sink, 4, 1440, 1080);
    assert(crops == 2 && !crop.en && blend.x == 240);

    /* A late hook must wait for the original position before cropping. */
    g_view = RVW_FULL;
    g_gen++;
    frame(&sink, 5, 1920, 1080);
    assert(crops == 2);
    hook_blend(&sink, 5, &base);
    frame(&sink, 5, 1920, 1080);
    assert(crops == 3 && crop.en && crop.w == 1392 && blend.x == 504);
    g_view = RVW_OFF;
    g_gen++;
    frame(&sink, 5, 1920, 1080);
    assert(crops == 4 && !crop.en && blend.x == 240);

    /* If the driver rejects the shifted position, revert to the uncropped frame. */
    g_view = RVW_FULL;
    g_gen++;
    reject_shift = true;
    frame(&sink, 5, 1920, 1080);
    assert(crops == 6 && !crop.en && blend.x == 240);
    puts("FPV left uncropped. Real View centered. Original position restored.");
}
