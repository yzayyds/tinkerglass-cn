/* fwdump raw: the block device under a mounted filesystem, copied byte for byte (read-only).
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "fwdump.h"

/* the device behind st_dev, by the kernel's own name for it (/sys/dev/block/M:m/uevent), so a
 * root mounted as /dev/root or through dm-verity is found too */
static int devname_of(dev_t dev, char *out, size_t n) {
    char path[PATH_MAX], line[256];
    snprintf(path, sizeof path, "%s/dev/block/%u:%u/uevent", fw_env_path("TG_DUMP_SYS", "/sys"), major(dev), minor(dev));
    FILE *f = fopen(path, "re");
    if (!f) return -1;
    int found = -1;
    while (found < 0 && fgets(line, sizeof line, f))
        if (!strncmp(line, "DEVNAME=", 8)) {
            line[strcspn(line, "\n")] = 0;
            int k = snprintf(out, n, "%s", line + 8);
            /* relative to /dev: the goggles' dm-verity root says block/dm-0 */
            found = out[0] && out[0] != '/' && k > 0 && (size_t)k < n && !strstr(out, "..") ? 0 : -1;
        }
    fclose(f);
    return found;
}

static int open_node(const fw_source *src, const char *node, uint64_t *size) {
    int fd = open(node, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISBLK(st.st_mode) && st.st_rdev == src->dev &&
        ioctl(fd, BLKGETSIZE64, size) == 0)
        return fd;
#ifdef TG_HOST
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {   /* host tests: a file stands for the device */
        *size = (uint64_t)st.st_size;
        return fd;
    }
#endif
    close(fd);
    errno = ENODEV;
    return -1;
}

int fw_raw_resolve(fw_source *src) {
#ifdef TG_HOST
    int anonymous_ok = getenv("TG_DUMP_SYS") != NULL;   /* host tests: their tmpfs stands for a disk */
#else
    int anonymous_ok = 0;
#endif
    if (!major(src->dev) && !anonymous_ok) {
        fw_log("%s is not on a block device (%u:%u), skipped", src->mnt, major(src->dev), minor(src->dev));
        return -1;
    }
    if (devname_of(src->dev, src->devname, sizeof src->devname) < 0) {
        fw_log("cannot find the block device of %s (%u:%u)", src->mnt, major(src->dev), minor(src->dev));
        return -1;
    }
    const char *devroot = fw_env_path("TG_DUMP_DEV", "/dev");
    const char *dirs[] = { "block/", "" };
    for (int i = 0; i < 2; i++) {
        snprintf(src->node, sizeof src->node, "%s/%s%s", devroot, dirs[i], src->devname);
        int fd = open_node(src, src->node, &src->size);
        if (fd >= 0) {
            close(fd);
            return 0;
        }
    }
    fw_log("cannot open the block device %s of %s: %s", src->devname, src->mnt, strerror(errno));
    return -1;
}

int fw_raw_dump(const fw_source *src, const char *dir, const char *file, uint64_t *done) {
    uint64_t size;
    int in = open_node(src, src->node, &size);
    if (in < 0) { fw_log("cannot open %s: %s", src->node, strerror(errno)); return -1; }
    posix_fadvise(in, 0, 0, POSIX_FADV_SEQUENTIAL);
    unsigned char *buf = malloc(FW_CHUNK);
    fw_out out;
    if (!buf || fw_out_open(&out, dir, file, fw_part_max()) < 0) {
        free(buf);
        close(in);
        return -1;
    }
    fw_log("raw %s: %s, %llu bytes", src->mnt, src->node, (unsigned long long)size);
    int rc = 0;
    for (uint64_t off = 0; off < size && !rc;) {
        size_t want = size - off < FW_CHUNK ? (size_t)(size - off) : FW_CHUNK;
        ssize_t r = pread(in, buf, want, (off_t)off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            fw_log("cannot read %s at %llu: %s", src->node, (unsigned long long)off, r < 0 ? strerror(errno) : "it ended early");
            rc = -1;
            break;
        }
        if (fw_out_write(&out, buf, (size_t)r) < 0) { rc = -1; break; }
        posix_fadvise(in, (off_t)off, r, POSIX_FADV_DONTNEED);
        off += (uint64_t)r;
        fw_progress(*done += (uint64_t)r);
    }
    if (rc) fw_out_abort(&out);
    else rc = fw_out_close(&out);
    free(buf);
    close(in);
    return rc;
}
