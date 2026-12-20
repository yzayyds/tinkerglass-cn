/* fwdump: dumps the root filesystem to the SD card (README.md). SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef FWDUMP_H
#define FWDUMP_H

#include <limits.h>
#include <stdint.h>
#include <sys/types.h>

#include "tg_fwdump_contract.h"

#define FW_CHUNK ((size_t)TG_DUMP_CHUNK_KB * 1024)

/* One mounted filesystem to dump. */
typedef struct {
    char mnt[PATH_MAX];      /* where it is mounted */
    dev_t dev;               /* st_dev of the mount point */
    uint64_t used;           /* bytes in use (statfs) */
    char devname[64];        /* raw: the kernel's name of its block device (dm-0, mmcblk0p12) */
    char node[PATH_MAX];     /* raw: the device node read */
    uint64_t size;           /* raw: the device's size */
} fw_source;

/* An output file on the SD card that becomes <name>.000, .001, ... once its filesystem refuses to
 * grow it further (EFBIG: FAT32 stops at 4 GiB). */
typedef struct {
    char dir[PATH_MAX], name[64], path[PATH_MAX];
    int fd, part;            /* part -1: one file, no suffix */
    uint64_t part_bytes, part_max, total, since_sync;
    unsigned char *buf;
    size_t fill;
} fw_out;

int fw_out_open(fw_out *o, const char *dir, const char *name, uint64_t part_max);
int fw_out_write(fw_out *o, const void *data, size_t n);
int fw_out_close(fw_out *o);   /* flush, sync, close; 0 = everything is on the card */
void fw_out_abort(fw_out *o);

/* main.c */
void fw_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void fw_progress(uint64_t done);   /* bytes of the dump done, against the total being estimated */
const char *fw_env_path(const char *env, const char *dflt);   /* host tests move the device paths */
uint64_t fw_part_max(void);
int fw_join(char *out, size_t n, const char *dir, const char *name);   /* "<dir>/<name>"; -1 if too long */

/* raw.c: find the block device of src (0, or -1 with a reason logged) and copy it */
int fw_raw_resolve(fw_source *src);
int fw_raw_dump(const fw_source *src, const char *dir, const char *file, uint64_t *done);

/* tar.c: every source into one archive; *unreadable counts files that could not be read */
int fw_tar_dump(const fw_source *src, int n, const char *dir, const char *file, uint64_t *done, int *unreadable);

#endif
