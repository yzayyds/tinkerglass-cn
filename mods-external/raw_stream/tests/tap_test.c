/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "capture.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

long wl_codec_vdec_recv_dump(void *, const void *, unsigned);

static void call_hook(uintptr_t decoder) {
    errno = EPERM;
    assert(wl_codec_vdec_recv_dump((void *)decoder, "test", 4) == 81);
    assert(errno == ENOSPC);
}

static int mock_media(void) {
    if (!getenv("TEST_INVALID_RING")) {
        for (unsigned i = 0; i < RAW_FRAMES; i++) call_hook(1);
        call_hook(2);
        call_hook(1);
    } else {
        int fd = atoi(getenv(RAW_FD_ENV));
        call_hook(1);
        assert(fcntl(fd, F_GETFD) < 0 && errno == EBADF);
    }
    return 0;
}

static void run_child(const char *program, int fd, int invalid) {
    char value[32];
    snprintf(value, sizeof value, "%d", fd);
    assert(setenv(RAW_FD_ENV, value, 1) == 0);
    assert(setenv("LD_PRELOAD", "./tap.so", 1) == 0);
    if (invalid) assert(setenv("TEST_INVALID_RING", "1", 1) == 0);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        execl(program, program, "child", (char *)NULL);
        _exit(127);
    }
    int status;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int main(int argc, char **argv) {
    if (argc > 1) return mock_media();
    int fd = memfd_create("tap test", 0);
    assert(fd > STDERR_FILENO);
    assert(ftruncate(fd, sizeof(struct raw_ring)) == 0);
    struct raw_ring *ring = mmap(NULL, sizeof(*ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    assert(ring != MAP_FAILED);
    ring->magic = RAW_RING_MAGIC;
    atomic_init(&ring->read_at, 0);
    atomic_init(&ring->write_at, 0);
    for (unsigned i = 0; i < RAW_DROP_SLOTS; i++) {
        atomic_init(&ring->drops[i].decoder, 0);
        atomic_init(&ring->drops[i].count, 0);
    }
    atomic_init(&ring->untracked_drops, 0);
    run_child(argv[0], fd, 0);
    assert(atomic_load(&ring->write_at) == RAW_FRAMES);
    for (unsigned i = 0; i < RAW_FRAMES; i++) {
        const struct raw_frame *frame = &ring->frames[i];
        assert(frame->decoder == 1 && frame->len == 4 && frame->dropped == 0);
        assert(memcmp(frame->data, "test", 4) == 0);
    }
    for (unsigned i = 0; i < 2; i++) {
        assert(atomic_load(&ring->drops[i].decoder) == i + 1);
        assert(atomic_load(&ring->drops[i].count) == 1);
    }
    munmap(ring, sizeof(*ring));
    assert(ftruncate(fd, 0) == 0);
    run_child(argv[0], fd, 1);
    close(fd);
}
