// SPDX-License-Identifier: AGPL-3.0-or-later
/* Screen Cast reads the network mod's link: it runs `mods/network/bin/network status` (mods/network/README.md) and
 * reads its stdout. It never starts or stops the link. */
#ifndef TG_SCREENCAST_NET_ASK_H
#define TG_SCREENCAST_NET_ASK_H

#include <arpa/inet.h>
#include <net/if.h>
#include <signal.h>
#include <stddef.h>
#include <sys/types.h>

typedef struct {
    char ifname[IFNAMSIZ];
    char ip[INET_ADDRSTRLEN];
    char link[16];
    char mode[8];
    char holder[48];            /* "pid:start" of the link's holder process, the link instance this call got */
} net_link_t;

int net_current(const volatile sig_atomic_t *stop, net_link_t *link);
/* Is the link still held? `network status` runs as a child that never blocks the caller, bounded to a poll interval:
 * the caller polls net_probe_fd (when >= 0), waits at most net_probe_wait_ms, and calls net_probe_step until it is no
 * longer -1. Result: 1 the link is up under link's holder; 0 otherwise (down, stopping, another holder's after the
 * network mod gave it up, e.g. to DJI's Wi-Fi, or no answer: unverified counts as gone). */
typedef struct {
    pid_t pid;
    int fd;
    size_t len;
    long long end;
    int killed;                 /* SIGKILL sent; pid stays until it is reaped */
    char out[2048];
} net_probe_t;
int net_probe_start(net_probe_t *p);
int net_probe_fd(const net_probe_t *p);
int net_probe_wait_ms(const net_probe_t *p);
int net_probe_step(net_probe_t *p, const net_link_t *link);
/* A probe past its bound is killed and step answers 0 at once; the process is collected without waiting (it may be
 * stuck in the kernel), so pid stays positive until then. net_probe_kill signals one still running (nothing to do for
 * none); net_probe_reap collects it for at most ms: 1 collected or none, 0 still there. */
void net_probe_kill(net_probe_t *p);
int net_probe_reap(net_probe_t *p, int ms);
/* the value of key in key=value lines (the first wins): 1, or 0 when missing */
int conf_value(const char *text, const char *key, char *out, size_t n);

#endif
