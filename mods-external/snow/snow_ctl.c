/*
 * snow_ctl.c — lightweight action helper invoked by the "Shake / Clear snow"
 * button on the Snow mod page. Sends one RAM-only abstract-namespace AF_UNIX
 * datagram to snow.so inside dji_glasses and exits immediately (0 disk writes).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define SNOW_HAS_CONTRACT 1
#include "snow_ctl_proto.h"

static uint32_t make_req_id(void) {
    struct timespec ts;
    uint32_t id = (uint32_t)getpid();
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        id ^= (uint32_t)ts.tv_sec * 1000u + (uint32_t)(ts.tv_nsec / 1000000L);
    }
    return id | 1u; /* guaranteed non-zero */
}

int main(int argc, char **argv) {
    uint32_t cmd = SNOW_CMD_SHAKE;
    if (argc > 1 && strcmp(argv[1], "shake") != 0 && strcmp(argv[1], "clear") != 0) {
        fprintf(stderr, "usage: snow_ctl [shake]\n");
        return 2;
    }

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return 1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    const char *name = TG_SNOW_CTL_SOCKET;
    size_t nlen = strlen(name);
    if (nlen + 2 > sizeof addr.sun_path) {
        close(fd);
        return 1;
    }
    addr.sun_path[0] = '\0'; /* abstract namespace: pure RAM, no filesystem node */
    memcpy(addr.sun_path + 1, name, nlen);
    socklen_t alen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + nlen);

    snow_ctl_pkt pkt = {
        .magic = TG_SNOW_CTL_MAGIC,
        .req_id = make_req_id(),
        .cmd = cmd,
        .reserved = 0,
    };

    ssize_t rc = sendto(fd, &pkt, sizeof pkt, 0, (const struct sockaddr *)&addr, alen);
    int saved = errno;
    close(fd);
    if (rc != (ssize_t)sizeof pkt && saved != ECONNREFUSED && saved != ENOENT) {
        return 1;
    }
    return 0;
}
