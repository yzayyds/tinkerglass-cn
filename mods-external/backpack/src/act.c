// SPDX-License-Identifier: AGPL-3.0-or-later
/* The channel is kept in analog.conf as the analog mod's list keeps one. A tune command is appended only while
 * analog is on: a command waiting for no service would start analog (mods/analog/entry.c), which a radio
 * switch must not do in the middle of an O4 flight. Recording asks the analog mod's UI, which owns DJI's
 * recorder. The lock is the one of mods/analog/files_lock.h. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "act.h"
#include "tg_backpack_contract.h"

#define CONF_MAX 8192

static void path_of(char *p, size_t n, const char *dir, const char *name) { snprintf(p, n, "%s/%s", dir, name); }

static int lock_dir(const char *dir) {
    char p[256];
    path_of(p, sizeof p, dir, TG_BACKPACK_ANALOG_LOCK_FILE);
    const int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    for (int i = 0; i < 50; i++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
        usleep(10000);
    }
    close(fd);
    return -1;
}

static long slurp(const char *path, char *out, size_t cap) {
    out[0] = 0;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    const long n = read(fd, out, cap - 1);
    close(fd);
    out[n > 0 ? n : 0] = 0;
    return n;
}

static int replace(const char *path, const char *data, size_t n) {
    char tmp[280];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    const int ok = write(fd, data, n) == (ssize_t)n && fsync(fd) == 0;
    if (close(fd) == 0 && ok && rename(tmp, path) == 0) {
        snprintf(tmp, sizeof tmp, "%s", path);      /* its folder, so that the new name lasts too (I6) */
        char *const slash = strrchr(tmp, '/');
        if (slash) *slash = 0;
        const int dir = open(tmp, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir >= 0) { fsync(dir); close(dir); }
        return 0;
    }
    unlink(tmp);
    return -1;
}

static int has_line(const char *text, const char *line) {
    const size_t n = strlen(line);
    for (const char *p = text; *p; ) {
        const size_t len = strcspn(p, "\n");
        if (len == n && !memcmp(p, line, n)) return 1;
        p += len + (p[len] == '\n');
    }
    return 0;
}

void act_channel(const char *dir, const msg_t_ *m, char *said, size_t n) {
    static const char *const keys[] = { "band=", "channel=", "freq_mhz=", "locked=" };
    char conf[256], cmd[256], flying[256], cur[CONF_MAX], out[CONF_MAX + 128];
    if (!m->band || m->mhz < TG_BACKPACK_ANALOG_MIN_MHZ || m->mhz > TG_BACKPACK_ANALOG_MAX_MHZ) {
        snprintf(said, n, "%d MHz: analog cannot tune there", m->mhz);
        return;
    }
    path_of(conf, sizeof conf, dir, TG_BACKPACK_ANALOG_CONF_FILE);
    path_of(cmd, sizeof cmd, dir, TG_BACKPACK_ANALOG_CMD_FILE);
    path_of(flying, sizeof flying, dir, TG_BACKPACK_ANALOG_FLYING_FILE);
    const int lock = lock_dir(dir);
    const long got = lock < 0 ? -1 : slurp(conf, cur, sizeof cur);
    if (got < 0 || got >= CONF_MAX - 1) {
        snprintf(said, n, "%c%d: analog's settings cannot be read", m->band, m->channel + 1);
        if (lock >= 0) close(lock);
        return;
    }
    char want[3][24];
    snprintf(want[0], sizeof want[0], "band=%c", m->band);
    snprintf(want[1], sizeof want[1], "channel=%d", m->channel);
    snprintf(want[2], sizeof want[2], "freq_mhz=%d", m->mhz);
    static int unsent;                  /* saved, but the viewer was not told: the same again is not "there" */
    if (!unsent && has_line(cur, want[0]) && has_line(cur, want[1]) && has_line(cur, want[2])) {
        snprintf(said, n, "%c%d: already there", m->band, m->channel + 1);
        close(lock);
        return;
    }
    size_t used = 0;
    for (const char *p = cur; *p; ) {
        const size_t len = strcspn(p, "\n");
        int ours = 0;
        for (int k = 0; k < 4; k++) ours |= !strncmp(p, keys[k], strlen(keys[k]));
        if (!ours && len) { memcpy(out + used, p, len); used += len; out[used++] = '\n'; }
        p += len + (p[len] == '\n');
    }
    used += (size_t)snprintf(out + used, sizeof out - used, "%s\n%s\n%s\nlocked=1\n", want[0], want[1], want[2]);
    if (replace(conf, out, used)) {
        snprintf(said, n, "%c%d: not saved", m->band, m->channel + 1);
        close(lock);
        return;
    }
    const int on = has_line(cur, "mode=1") && access(flying, F_OK) != 0;
    int sent = 0;
    if (on) {
        char line[96];
        const int k = snprintf(line, sizeof line, "set-mode analog band %c ch %d freq %d\n", m->band, m->channel + 1, m->mhz);
        const int fd = open(cmd, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
        struct stat was;
        if (fd >= 0 && fstat(fd, &was) == 0) {
            sent = write(fd, line, (size_t)k) == k;
            /* a part of a line would spoil the next one */
            if (!sent && ftruncate(fd, was.st_size)) { /* the next try's line is then refused by analog */ }
        }
        if (fd >= 0) close(fd);
    }
    close(lock);
    unsent = on && !sent;
    snprintf(said, n, "%c%d  %d MHz%s", m->band, m->channel + 1, m->mhz, !on ? " (kept for analog)" : sent ? "" : ": not sent");
}

int act_record(const char *dir, int start, char *said, size_t n) {
    char conf[256], rec[256], cur[CONF_MAX];
    path_of(conf, sizeof conf, dir, TG_BACKPACK_ANALOG_CONF_FILE);
    path_of(rec, sizeof rec, dir, TG_BACKPACK_ANALOG_REC_FILE);
    if (slurp(conf, cur, sizeof cur) <= 0 || !has_line(cur, "mode=1")) {
        snprintf(said, n, "REC %s: analog is off", start ? "start" : "stop");
        return 0;
    }
    const int ok = replace(rec, start ? "on" : "off", start ? 2 : 3) == 0;
    snprintf(said, n, "REC %s%s", start ? "start" : "stop", ok ? "" : ": not sent");
    return ok ? 0 : -1;
}

int act_record_wanted(int *asked, int start) {
    const int wanted = start || *asked;
    *asked = start;
    return wanted;
}
