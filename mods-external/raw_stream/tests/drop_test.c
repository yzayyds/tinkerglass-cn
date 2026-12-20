/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../stream.c"

#include <assert.h>

static void check_level_change(void) {
    const uint8_t start[] = {
        0, 0, 1, 0x67, 0x42, 0, 0x1e, 0xf4, 0xf2,
        0, 0, 1, 0x68, 0xce, 0x3c, 0x80,
        0, 0, 1, 0x65, 0x88,
    };
    uint8_t update[] = {0, 0, 1, 0x67, 0x42, 0, 0x20, 0xf4, 0xf2};
    const uint8_t p[] = {0, 0, 1, 0x41, 0x88};
    struct stream s = {.active = -1, .format = STREAM_ANNEXB};
    s.out = malloc(MAX_AU_OUT + PS_CAP * PS_COUNT);
    struct raw_frame *frame = calloc(1, sizeof(*frame));
    assert(s.out && frame);
    for (unsigned i = 0; i < CLIENTS; i++) s.clients[i].fd = -1;
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    s.clients[0] = (struct client){.fd = pair[0], .connected = 1};
    frame->decoder = 1;
    frame->time_us = 2;
    frame->len = sizeof start;
    memcpy(frame->data, start, frame->len);
    received(&s, frame, 2);
    uint8_t buf[128];
    assert(recv(pair[1], buf, sizeof buf, MSG_DONTWAIT) > 0);
    frame->time_us++;
    frame->len = sizeof update;
    memcpy(frame->data, update, frame->len);
    received(&s, frame, 3);
    assert(s.clients[0].fd == pair[0] && s.sources[s.active].params_pending);
    frame->time_us++;
    frame->len = sizeof p;
    memcpy(frame->data, p, frame->len);
    received(&s, frame, 4);
    assert(s.clients[0].fd == pair[0] && !s.sources[s.active].params_pending);
    assert(recv(pair[1], buf, sizeof buf, MSG_DONTWAIT) > 0 && buf[7] == 0x20);
    update[4] = 0x4d; /* Profile change still requires a reset. */
    frame->time_us++;
    frame->len = sizeof update;
    memcpy(frame->data, update, frame->len);
    received(&s, frame, 5);
    assert(s.clients[0].fd == -1);
    close(pair[1]);
    free(frame);
    free(s.out);
}

static void check_native_hevc(void) {
    const uint8_t vps[] = {0, 0, 0, 1, 0x40, 1, 0x80};
    const uint8_t slice[] = {0, 0, 1, 0x02, 1, 0xd5, 0x40};
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    struct stream s = {.active = -1, .format = STREAM_ANNEXB};
    for (unsigned i = 0; i < CLIENTS; i++) s.clients[i].fd = -1;
    s.clients[0].fd = pair[0];
    struct raw_frame *f = calloc(1, sizeof(*f));
    assert(f);
    f->decoder = 1;
    f->time_us = 2;
    f->len = sizeof vps;
    memcpy(f->data, vps, f->len);
    received(&s, f, 2);
    uint8_t out[32];
    assert(recv(pair[1], out, sizeof out, MSG_DONTWAIT) == sizeof vps);
    assert(!memcmp(vps, out, sizeof vps));
    f->time_us++;
    f->len = sizeof slice;
    memcpy(f->data, slice, f->len);
    received(&s, f, 3);
    assert(recv(pair[1], out, sizeof out, MSG_DONTWAIT) == sizeof slice);
    assert(!memcmp(slice, out, sizeof slice));
    assert(s.sources[s.active].have_picture);
    close_client(&s.clients[0]);
    close(pair[1]);
    free(f);
}

int main(void) {
    struct stream stream = {.active = 0};
    for (unsigned i = 0; i < CLIENTS; i++) stream.clients[i].fd = -1;
    stream.sources[0].decoder = 1;
    stream.sources[1].decoder = 2;
    stream.sources[0].seen = stream.sources[1].seen = 1;

    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    stream.clients[0] = (struct client){.fd = pair[0], .origin = 1};
    struct raw_frame *frame = calloc(1, sizeof(*frame));
    assert(frame);
    frame->time_us = 2;
    frame->len = 1;
    frame->decoder = 2;
    frame->dropped = 1;
    received(&stream, frame, 2);
    assert(stream.clients[0].fd == pair[0]);

    frame->decoder = 1;
    frame->dropped = 0;
    received(&stream, frame, 2);
    assert(stream.clients[0].fd == pair[0]);

    frame->dropped = 1;
    received(&stream, frame, 2);
    assert(stream.clients[0].fd == -1);
    char byte;
    assert(recv(pair[1], &byte, 1, MSG_DONTWAIT) == 0);
    close(pair[1]);
    free(frame);
    check_level_change();
    check_native_hevc();
}
