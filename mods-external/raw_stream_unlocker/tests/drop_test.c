/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../stream.c"

#include <assert.h>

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
}
