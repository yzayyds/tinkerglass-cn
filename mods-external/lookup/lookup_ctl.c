/*
 * lookup_ctl.c — lightweight action helper invoked by "Mods -> Look Up -> Set neutral"
 * or CLI calibration commands. Sends one RAM-only abstract-namespace AF_UNIX datagram
 * to lookup.so inside dji_glasses and exits immediately (0 disk writes, 0 libm).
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

#include "lookup_ctl_proto.h"

static uint32_t make_req_id(void) {
    struct timespec ts;
    uint32_t id = (uint32_t)getpid();
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        id ^= (uint32_t)ts.tv_sec * 1000u + (uint32_t)(ts.tv_nsec / 1000000L);
    }
    return id | 1u; /* guaranteed non-zero */
}

static int parse_deg_d10(const char *s, int32_t *out_d10) {
    if (!s || !*s || !out_d10) return -1;
    int sign = 1;
    if (*s == '-') {
        sign = -1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    if (*s < '0' || *s > '9') return -1;

    int32_t whole = 0;
    while (*s >= '0' && *s <= '9') {
        if (whole < 1000) whole = whole * 10 + (*s - '0');
        s++;
    }
    int32_t frac = 0;
    if (*s == '.') {
        s++;
        if (*s >= '0' && *s <= '9') {
            frac = *s - '0';
            s++;
            while (*s >= '0' && *s <= '9') s++;
        }
    }
    if (*s != '\0') return -1;

    int32_t val = sign * (whole * 10 + frac);
    if (val < -450) val = -450;
    if (val > 450) val = 450;
    *out_d10 = val;
    return 0;
}

int main(int argc, char **argv) {
    uint32_t cmd = LOOKUP_CMD_SET_NEUTRAL;
    int32_t pitch_d10 = 0;
    int32_t roll_d10 = 0;

    if (argc > 1) {
        if (strcmp(argv[1], "neutral") == 0) {
            cmd = LOOKUP_CMD_SET_NEUTRAL;
        } else if (strcmp(argv[1], "reset") == 0) {
            cmd = LOOKUP_CMD_RESET_NEUTRAL;
        } else if (strcmp(argv[1], "offset") == 0 && argc >= 3) {
            cmd = LOOKUP_CMD_SET_NEUTRAL_DEG;
            if (parse_deg_d10(argv[2], &pitch_d10) < 0) {
                fprintf(stderr, "invalid pitch degrees: %s\n", argv[2]);
                return 2;
            }
            if (argc >= 4 && parse_deg_d10(argv[3], &roll_d10) < 0) {
                fprintf(stderr, "invalid roll degrees: %s\n", argv[3]);
                return 2;
            }
        } else {
            fprintf(stderr, "usage: lookup_ctl [neutral | reset | offset <pitch_deg> [roll_deg]]\n");
            return 2;
        }
    }

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return 1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    const char *name = TG_LOOKUP_CTL_SOCKET;
    size_t nlen = strlen(name);
    if (nlen + 2 > sizeof addr.sun_path) {
        close(fd);
        return 1;
    }
    addr.sun_path[0] = '\0'; /* abstract namespace: pure RAM, no filesystem node */
    memcpy(addr.sun_path + 1, name, nlen);
    socklen_t alen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + nlen);

    lookup_ctl_pkt pkt = {
        .magic = TG_LOOKUP_CTL_MAGIC,
        .req_id = make_req_id(),
        .cmd = cmd,
        .reserved = 0u,
        .pitch_d10 = pitch_d10,
        .roll_d10 = roll_d10,
    };

    ssize_t rc = sendto(fd, &pkt, sizeof pkt, 0, (const struct sockaddr *)&addr, alen);
    int saved = errno;
    close(fd);
    if (rc != (ssize_t)sizeof pkt && saved != ECONNREFUSED && saved != ENOENT) {
        return 1;
    }
    return 0;
}
