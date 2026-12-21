/* fwdump dtb: the device tree the kernel runs with, read-only. The flattened blob of
 * /sys/firmware/fdt when there is one, else a tar of the unflattened tree.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fwdump.h"

#define FDT_MAGIC 0xd00dfeedU

/* the blob's bytes (0, or -1 when there is none or it is not a device tree) */
static int read_fdt(unsigned char *buf, size_t max, size_t *n) {
    const char *path = fw_env_path("TG_DUMP_FDT", TG_DTB_FDT);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { fw_log("cannot open %s: %s", path, strerror(errno)); return -1; }
    size_t have = 0;
    for (ssize_t r; have < max && (r = read(fd, buf + have, max - have)) != 0;) {
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { fw_log("cannot read %s: %s", path, strerror(errno)); close(fd); return -1; }
        have += (size_t)r;
    }
    close(fd);
    uint32_t magic = have >= 8 ? (uint32_t)buf[0] << 24 | buf[1] << 16 | buf[2] << 8 | buf[3] : 0;
    uint32_t total = have >= 8 ? (uint32_t)buf[4] << 24 | buf[5] << 16 | buf[6] << 8 | buf[7] : 0;
    if (magic != FDT_MAGIC || total < 40 || total > have) {
        fw_log("%s is not a device tree blob", path);
        return -1;
    }
    *n = total;
    return 0;
}

static int dump_blob(const unsigned char *buf, size_t n, const char *dir, const char *file, uint64_t *done) {
    fw_out out;
    if (fw_out_open(&out, dir, file, fw_part_max()) < 0) return -1;
    if (fw_out_write(&out, buf, n) < 0) { fw_out_abort(&out); return -1; }
    *done += n;
    fw_progress(*done);
    return fw_out_close(&out);
}

static int dump_tree(const char *dir, const char *file, uint64_t *done, int *unreadable) {
    static fw_source src;
    char real[PATH_MAX];
    const char *dt = fw_env_path("TG_DUMP_DT", TG_KERNEL_DT);
    struct stat st;
    /* the tree is a link to its place in /sys: the walk needs the folder itself */
    if (!realpath(dt, real) || stat(real, &st) < 0 || !S_ISDIR(st.st_mode)) {
        fw_log("cannot read %s: %s", dt, strerror(errno));
        return -1;
    }
    snprintf(src.mnt, sizeof src.mnt, "%s", real);
    snprintf(src.arc, sizeof src.arc, ".");
    src.dev = st.st_dev;
    fw_log("no usable %s: storing the tree %s", TG_DTB_FDT, real);
    return fw_tar_dump(&src, 1, dir, file, done, unreadable);
}

int fw_dtb_dump(const char *dir, uint64_t *done, int *unreadable, char *file, size_t n) {
    size_t max = (size_t)TG_DTB_MAX_MB << 20, len;
    unsigned char *buf = malloc(max);
    if (!buf) { fw_log("out of memory"); return -1; }
    int rc;
    if (read_fdt(buf, max, &len) == 0) {
        snprintf(file, n, "%s", TG_DTB_FILE);
        fw_log("dtb: %zu bytes", len);
        rc = dump_blob(buf, len, dir, file, done);
    } else {
        snprintf(file, n, "%s", TG_DTB_TREE_FILE);
        rc = dump_tree(dir, file, done, unreadable);
    }
    free(buf);
    return rc;
}
