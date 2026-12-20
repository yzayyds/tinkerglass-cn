/* fwdump's output: buffered, synced as it goes, split where the SD card's filesystem ends a file.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fwdump.h"

#define SYNC_BYTES ((uint64_t)TG_DUMP_SYNC_MB << 20)

static int create(fw_out *o) {
    o->fd = open(o->path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (o->fd < 0) fw_log("cannot create %s: %s", o->path, strerror(errno));
    return o->fd < 0 ? -1 : 0;
}

/* Written pages leave the page cache once they are on the card: 1 GB of dump would otherwise push
 * out the pages DJI's UI runs from. */
static int sync_drop(fw_out *o) {
    if (fdatasync(o->fd) < 0) { fw_log("cannot sync %s: %s", o->path, strerror(errno)); return -1; }
    posix_fadvise(o->fd, 0, 0, POSIX_FADV_DONTNEED);
    o->since_sync = 0;
    return 0;
}

static int next_part(fw_out *o) {
    if (sync_drop(o) < 0) return -1;
    close(o->fd);
    o->fd = -1;
    char name[80];
    if (o->part < 0) {
        char first[PATH_MAX];
        snprintf(name, sizeof name, "%s.000", o->name);
        if (fw_join(first, sizeof first, o->dir, name) < 0 || rename(o->path, first) < 0) {
            fw_log("cannot rename %s: %s", o->path, strerror(errno));
            return -1;
        }
        o->part = 0;
        fw_log("%s split into parts of %llu bytes", o->name, (unsigned long long)o->part_max);
    }
    snprintf(name, sizeof name, "%s.%03d", o->name, ++o->part % 1000);
    if (fw_join(o->path, sizeof o->path, o->dir, name) < 0) return -1;
    o->part_bytes = 0;
    return create(o);
}

static int put(fw_out *o, const unsigned char *p, size_t n) {
    while (n) {
        size_t room = n;
        if (o->part_max && o->part_bytes >= o->part_max) {
            if (next_part(o) < 0) return -1;
            continue;
        }
        if (o->part_max && o->part_bytes + room > o->part_max) room = (size_t)(o->part_max - o->part_bytes);
        ssize_t w = write(o->fd, p, room);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno == EFBIG && o->part_bytes) {
            o->part_max = o->part_bytes;   /* the filesystem's own limit: every part gets this size */
            continue;
        }
        if (w <= 0) { fw_log("cannot write %s: %s", o->path, w < 0 ? strerror(errno) : "no progress"); return -1; }
        p += w;
        n -= (size_t)w;
        o->part_bytes += (uint64_t)w;
        o->total += (uint64_t)w;
        if ((o->since_sync += (uint64_t)w) >= SYNC_BYTES && sync_drop(o) < 0) return -1;
    }
    return 0;
}

int fw_out_open(fw_out *o, const char *dir, const char *name, uint64_t part_max) {
    memset(o, 0, sizeof *o);
    o->fd = -1;
    o->part = -1;
    o->part_max = part_max;
    snprintf(o->dir, sizeof o->dir, "%s", dir);
    snprintf(o->name, sizeof o->name, "%s", name);
    if (fw_join(o->path, sizeof o->path, dir, name) < 0) { fw_log("%s/%s: path too long", dir, name); return -1; }
    if (!(o->buf = malloc(FW_CHUNK))) { fw_log("out of memory"); return -1; }
    if (create(o) < 0) { free(o->buf); o->buf = NULL; return -1; }
    return 0;
}

int fw_out_write(fw_out *o, const void *data, size_t n) {
    const unsigned char *p = data;
    if (n >= FW_CHUNK) {   /* whole chunks bypass the buffer */
        if (o->fill && put(o, o->buf, o->fill) < 0) return -1;
        o->fill = 0;
        return put(o, p, n);
    }
    while (n) {
        size_t k = FW_CHUNK - o->fill < n ? FW_CHUNK - o->fill : n;
        memcpy(o->buf + o->fill, p, k);
        o->fill += k;
        p += k;
        n -= k;
        if (o->fill == FW_CHUNK) {
            if (put(o, o->buf, o->fill) < 0) return -1;
            o->fill = 0;
        }
    }
    return 0;
}

int fw_out_close(fw_out *o) {
    int rc = o->fill && put(o, o->buf, o->fill) < 0 ? -1 : 0;
    if (!rc && sync_drop(o) < 0) rc = -1;
    if (close(o->fd) < 0 && !rc) { fw_log("cannot close %s: %s", o->path, strerror(errno)); rc = -1; }
    o->fd = -1;
    free(o->buf);
    o->buf = NULL;
    return rc;
}

/* the caller removes the whole partial folder */
void fw_out_abort(fw_out *o) {
    if (o->fd >= 0) close(o->fd);
    o->fd = -1;
    free(o->buf);
    o->buf = NULL;
}
