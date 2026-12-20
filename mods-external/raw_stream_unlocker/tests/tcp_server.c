/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "stream.h"

static void step_until(struct stream *server, struct raw_ring *ring, uint64_t when) {
    do {
        stream_step(server, ring);
        usleep(1000);
    } while (raw_time_us() < when);
}

int main(int argc, char **argv) {
    if (argc < 3 || argc > 4) return 2;
    struct stream *server = stream_open("127.0.0.1", atoi(argv[2]) != 0, argc == 4 ? STREAM_ANNEXB : STREAM_MPEGTS);
    struct raw_ring *ring = calloc(1, sizeof(*ring));
    FILE *f = fopen(argv[1], "rb");
    if (!server || !ring || !f) { perror("startup"); return 1; }
    puts("ready");
    fflush(stdout);
    uint64_t start = raw_time_us() + 700000;
    step_until(server, ring, start);
    uint64_t count = 0;
    for (;;) {
        unsigned write_at = atomic_load(&ring->write_at);
        struct raw_frame *frame = &ring->frames[write_at % RAW_FRAMES];
        unsigned len;
        if (fread(&len, sizeof len, 1, f) != 1) break;
        if (len > RAW_MAX_AU || fread(frame->data, 1, len, f) != len) return 3;
        frame->time_us = raw_time_us();
        frame->decoder = 1;
        frame->len = len;
        atomic_store(&ring->write_at, write_at + 1);
        step_until(server, ring, start + ++count * 1000000 / 60);
    }
    step_until(server, ring, raw_time_us() + 150000);
    stream_close(server);
    free(ring);
    fclose(f);
    return 0;
}
