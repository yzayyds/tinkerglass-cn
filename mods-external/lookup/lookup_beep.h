/*
 * lookup_beep.h — RAM-only abstract-namespace AF_UNIX SOCK_DGRAM bridge to DJI's
 * BuzzerManager::playBack inside dji_glasses (0 eMMC writes, non-blocking sender).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef LOOKUP_BEEP_H
#define LOOKUP_BEEP_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "lookup_contract.h"

enum lookup_beep_kind {
    LOOKUP_BEEP_TONE = 0,
    LOOKUP_BEEP_CHIME = 1,
};

typedef struct lookup_beep_pkt {
    uint32_t magic;
    uint32_t req_id; /* non-zero unique request id */
    uint16_t hz;     /* 1500..5000 Hz */
    uint16_t duty;   /* 1..20 % */
    uint16_t ms;     /* 10..120 ms */
    uint16_t kind;   /* enum lookup_beep_kind */
} lookup_beep_pkt;

_Static_assert(sizeof(lookup_beep_pkt) == 16, "lookup_beep_pkt layout");

static inline socklen_t lookup_beep_addr(struct sockaddr_un *addr, const char *name) {
    memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    if (!name) return 0;
    size_t nlen = strlen(name);
    if (nlen + 2 > sizeof addr->sun_path) return 0;
    addr->sun_path[0] = '\0'; /* abstract namespace: pure RAM, zero disk/eMMC nodes */
    memcpy(addr->sun_path + 1, name, nlen);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + nlen);
}

static inline int lookup_beep_send_to(int *fd_cache, const char *sock_name, uint32_t req_id,
                                      uint16_t hz, uint16_t duty, uint16_t ms, uint16_t kind) {
    if (!fd_cache || req_id == 0u) return -1;
    if (*fd_cache < 0) {
        int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) return -1;
        *fd_cache = fd;
    }
    struct sockaddr_un addr;
    socklen_t alen = lookup_beep_addr(&addr, sock_name);
    if (alen == 0) return -1;

    lookup_beep_pkt pkt = {
        .magic = TG_LOOKUP_BEEP_MAGIC,
        .req_id = req_id,
        .hz = hz,
        .duty = duty,
        .ms = ms,
        .kind = kind,
    };
    ssize_t w;
    do {
        w = sendto(*fd_cache, &pkt, sizeof pkt, MSG_NOSIGNAL,
                   (const struct sockaddr *)&addr, alen);
    } while (w < 0 && errno == EINTR);
    return (w == (ssize_t)sizeof pkt) ? 0 : -1;
}

static inline int lookup_beep_send(int *fd_cache, uint32_t req_id,
                                   uint16_t hz, uint16_t duty, uint16_t ms, uint16_t kind) {
    return lookup_beep_send_to(fd_cache, TG_LOOKUP_BEEP_SOCKET, req_id, hz, duty, ms, kind);
}

#ifdef TG_H
/* Preload side (called once from tg_mod_init inside dji_glasses). */
int lookup_beep_start(const tg_host *host);
#endif

#endif /* LOOKUP_BEEP_H */
