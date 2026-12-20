// SPDX-License-Identifier: AGPL-3.0-or-later
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include "owner.h"
#include "tg_backpack_contract.h"
#include "tg_contract.h"
#include "tg_status.h"

static int g_lock = -1;

int owner_take(const char *run) {
    char p[256];
    snprintf(p, sizeof p, "%s/" TG_BACKPACK_RADIO_LOCK_FILE, run);
    if (g_lock < 0) g_lock = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (g_lock >= 0 && flock(g_lock, LOCK_EX | LOCK_NB) == 0) return 0;
    owner_give();
    return -1;
}

static size_t boot_id(char *out, size_t n) {
    const int fd = open(TG_BACKPACK_RADIO_BOOT_ID, O_RDONLY | O_CLOEXEC);
    const ssize_t k = fd < 0 ? -1 : read(fd, out, n - 1);
    if (fd >= 0) close(fd);
    out[k > 0 ? k : 0] = 0;
    return strlen(out);
}

int owner_mark(int changed) {
    char id[64];
    if (g_lock < 0 || ftruncate(g_lock, 0)) return -1;
    if (!changed) return 0;
    const size_t n = boot_id(id, sizeof id);
    return n && pwrite(g_lock, id, n, 0) == (ssize_t)n ? 0 : -1;
}

void owner_give(void) {
    if (g_lock >= 0) close(g_lock);
    g_lock = -1;
}

/* Its state file names its holder's pid and start time, as tg_status does */
int owner_network(const char *run) {
    char p[256], text[1024];
    snprintf(p, sizeof p, "%s/../" TG_NETWORK_MOD "/" TG_BACKPACK_RADIO_NETWORK_STATE_FILE, run);
    const int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno != ENOENT;     /* a state that cannot be read: not ours to take */
    const ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n < 0) return 1;
    text[n] = 0;
    tg_status s;
    tg_status_parse(text, &s);
    return s.pid > 1 && tg_status_writer_alive(&s);
}
