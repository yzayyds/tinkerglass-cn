/* fwdump kernel: the running kernel's code and read-only data, copied from physical memory
 * (read-only) the way tinkerglass-kernel's extract-config.py finds them: /sys/kernel/vmcoreinfo
 * names the VMCOREINFO note, whose symbols give the range. Only that note and that range are
 * read, and only inside the device tree's RAM and outside its reserved memory.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "fwdump.h"

#define PAGE 4096ULL

typedef struct { uint64_t lo, hi; } range;
typedef struct { range r[TG_KERNEL_RANGES_MAX]; int n; } ranges;

static int read_file(const char *path, void *buf, size_t max, size_t *n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t have = 0;
    for (ssize_t r; have < max && (r = read(fd, (char *)buf + have, max - have)) != 0;) {
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { close(fd); return -1; }
        have += (size_t)r;
    }
    close(fd);
    *n = have;
    return 0;
}

static uint64_t be(const unsigned char *p, int cells) {
    uint64_t v = 0;
    for (int i = 0; i < cells * 4; i++) v = v << 8 | p[i];
    return v;
}

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* <device tree>[/node][/name] */
static int dt_path(char *out, size_t n, const char *node, const char *name) {
    int k = snprintf(out, n, "%s%s%s%s%s", fw_env_path("TG_DUMP_DT", TG_KERNEL_DT), *node ? "/" : "", node, name ? "/" : "",
                     name ? name : "");
    return k < 0 || (size_t)k >= n ? -1 : 0;
}

static int cell(const char *node, const char *name, int *v) {
    char path[PATH_MAX];
    unsigned char b[8];
    size_t n;
    if (dt_path(path, sizeof path, node, name) < 0 || read_file(path, b, sizeof b, &n) < 0 || n != 4) {
        fw_log("invalid device-tree cell %s/%s", node, name);
        return -1;
    }
    *v = (int)be(b, 1);
    return 0;
}

/* a "reg" property: (address, size) pairs of ac and sc cells */
static int add_ranges(const char *path, int ac, int sc, ranges *out) {
    unsigned char data[512];
    size_t n, entry = (size_t)(ac + sc) * 4;
    if (read_file(path, data, sizeof data, &n) < 0) { fw_log("cannot read %s: %s", path, strerror(errno)); return -1; }
    if (ac < 1 || ac > 2 || sc < 1 || sc > 2 || !n || n == sizeof data || n % entry) {
        fw_log("unsupported device-tree memory range in %s", path);
        return -1;
    }
    for (size_t off = 0; off < n; off += entry) {
        uint64_t addr = be(data + off, ac), size = be(data + off + (size_t)ac * 4, sc);
        if (!size || addr + size < addr || out->n == TG_KERNEL_RANGES_MAX) {
            fw_log("unsupported device-tree memory range in %s", path);
            return -1;
        }
        out->r[out->n++] = (range){ addr, addr + size };
    }
    return 0;
}

static int memory_layout(ranges *ram, ranges *reserved) {
    char path[PATH_MAX];
    int ac, sc;
    if (cell("", "#address-cells", &ac) < 0 || cell("", "#size-cells", &sc) < 0) return -1;
    if (dt_path(path, sizeof path, TG_KERNEL_MEMORY, "reg") < 0 || add_ranges(path, ac, sc, ram) < 0) return -1;
    if (cell(TG_KERNEL_RESERVED, "#address-cells", &ac) < 0 || cell(TG_KERNEL_RESERVED, "#size-cells", &sc) < 0) return -1;
    char root[PATH_MAX];
    if (dt_path(root, sizeof root, TG_KERNEL_RESERVED, NULL) < 0) return -1;
    DIR *d = opendir(root);
    if (!d) { fw_log("cannot read %s: %s", root, strerror(errno)); return -1; }
    int rc = 0;
    for (struct dirent *e; !rc && (e = readdir(d));) {
        char node[PATH_MAX];
        struct stat st;
        if (e->d_name[0] == '.' || fw_join(node, sizeof node, root, e->d_name) < 0 || stat(node, &st) < 0 || !S_ISDIR(st.st_mode))
            continue;
        if (fw_join(path, sizeof path, node, "reg") < 0 || add_ranges(path, ac, sc, reserved) < 0) rc = -1;
    }
    closedir(d);
    return rc;
}

static int check_range(uint64_t start, uint64_t size, const ranges *ram, const ranges *reserved, const char *what) {
    uint64_t end = start + size;
    int inside = 0;
    for (int i = 0; i < ram->n; i++) inside |= start >= ram->r[i].lo && end <= ram->r[i].hi;
    if (!size || end < start || !inside) {
        fw_log("%s (%#llx, %llu bytes) is outside the device tree's RAM", what, (unsigned long long)start, (unsigned long long)size);
        return -1;
    }
    for (int i = 0; i < reserved->n; i++)
        if (start < reserved->r[i].hi && end > reserved->r[i].lo) {
            fw_log("%s (%#llx, %llu bytes) overlaps reserved memory", what, (unsigned long long)start, (unsigned long long)size);
            return -1;
        }
    return 0;
}

static int phys_read(int fd, uint64_t addr, void *buf, size_t n) {
    for (size_t done = 0; done < n;) {
        ssize_t r = pread(fd, (char *)buf + done, n - done, (off_t)(addr + done));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            fw_log("cannot read memory at %#llx: %s", (unsigned long long)(addr + done), r < 0 ? strerror(errno) : "it ended early");
            return -1;
        }
        done += (size_t)r;
    }
    return 0;
}

/* the text after "key=" on its line of the note's text, or NULL */
static const char *info_line(const char *desc, const char *key) {
    size_t kl = strlen(key);
    for (const char *l = desc; *l;) {
        if (!strncmp(l, key, kl) && l[kl] == '=') return l + kl + 1;
        const char *nl = strchr(l, '\n');
        if (!nl) break;
        l = nl + 1;
    }
    return NULL;
}

static int info_hex(const char *desc, const char *key, uint64_t *v) {
    const char *s = info_line(desc, key);
    char *end = NULL;
    errno = 0;
    if (s) *v = strtoull(s, &end, 16);
    if (!s || end == s || errno || (*end && *end != '\n')) {
        fw_log("VMCOREINFO has no usable %s", key);
        return -1;
    }
    return 0;
}

int fw_kernel_plan(fw_kernel *k) {
    memset(k, 0, sizeof *k);
    struct utsname u;
    if (uname(&u) < 0) { fw_log("uname: %s", strerror(errno)); return -1; }
    snprintf(k->release, sizeof k->release, "%s", u.release);

    ranges *ram = calloc(2, sizeof *ram), *reserved;
    static unsigned char note[TG_KERNEL_NOTE_MAX + 1];
    int rc = -1, mem = -1;
    if (!ram) { fw_log("out of memory"); return -1; }
    reserved = ram + 1;
    if (memory_layout(ram, reserved) < 0) goto out;

    char text[64];
    size_t n;
    unsigned long long addr, size;
    if (read_file(fw_env_path("TG_DUMP_VMCOREINFO", TG_KERNEL_VMCOREINFO), text, sizeof text - 1, &n) < 0) {
        fw_log("cannot read %s: %s", TG_KERNEL_VMCOREINFO, strerror(errno));
        goto out;
    }
    text[n] = 0;
    if (sscanf(text, "%llx %llx", &addr, &size) != 2 || !size || size > TG_KERNEL_NOTE_MAX || addr % 4 || size % 4) {
        fw_log("invalid %s", TG_KERNEL_VMCOREINFO);
        goto out;
    }
    if (check_range(addr, size, ram, reserved, "the VMCOREINFO note") < 0) goto out;
    mem = open(fw_env_path("TG_DUMP_MEM", TG_KERNEL_MEM), O_RDONLY | O_CLOEXEC);
    if (mem < 0) { fw_log("cannot open %s: %s", TG_KERNEL_MEM, strerror(errno)); goto out; }
    if (phys_read(mem, addr, note, size) < 0) goto out;

    uint32_t name_size = size >= 12 ? le32(note) : 0, desc_size = size >= 12 ? le32(note + 4) : 0;
    size_t offset = 12 + ((name_size + 3) & ~3u);
    if (name_size < 10 || name_size > 32 || memcmp(note + 12, "VMCOREINFO", 10) || offset > size || !desc_size || desc_size > size - offset) {
        fw_log("invalid VMCOREINFO note");
        goto out;
    }
    for (uint32_t i = 10; i < name_size; i++)
        if (note[12 + i]) { fw_log("invalid VMCOREINFO note"); goto out; }
    note[offset + desc_size] = 0;
    const char *info = (const char *)note + offset, *osrelease = info_line(info, "OSRELEASE");
    size_t rl = strlen(k->release);
    if (!osrelease || strncmp(osrelease, k->release, rl) || (osrelease[rl] && osrelease[rl] != '\n')) {
        fw_log("VMCOREINFO release does not match the running kernel (%s)", k->release);
        goto out;
    }
    uint64_t voffset, stext, swapper;
    if (info_hex(info, "NUMBER(kimage_voffset)", &voffset) < 0 || info_hex(info, "SYMBOL(_stext)", &stext) < 0 ||
        info_hex(info, "SYMBOL(swapper_pg_dir)", &swapper) < 0)
        goto out;
    uint64_t start = (stext - voffset) & ~(PAGE - 1), end = (swapper - voffset) & ~(PAGE - 1);
    if (end <= start || end - start > (uint64_t)TG_KERNEL_IMAGE_MAX_MB << 20) {
        fw_log("unsupported kernel image range");
        goto out;
    }
    if (check_range(start, end - start, ram, reserved, "the kernel image") < 0) goto out;
    k->start = start;
    k->size = end - start;
    rc = 0;
out:
    if (mem >= 0) close(mem);
    free(ram);
    return rc;
}

int fw_kernel_dump(const fw_kernel *k, const char *dir, const char *file, uint64_t *done) {
    int mem = open(fw_env_path("TG_DUMP_MEM", TG_KERNEL_MEM), O_RDONLY | O_CLOEXEC);
    if (mem < 0) { fw_log("cannot open %s: %s", TG_KERNEL_MEM, strerror(errno)); return -1; }
    unsigned char *buf = malloc(FW_CHUNK);
    fw_out out;
    if (!buf || fw_out_open(&out, dir, file, fw_part_max()) < 0) {
        free(buf);
        close(mem);
        return -1;
    }
    fw_log("kernel %s: %#llx, %llu bytes", k->release, (unsigned long long)k->start, (unsigned long long)k->size);
    int rc = 0;
    for (uint64_t off = 0; off < k->size && !rc;) {
        size_t want = k->size - off < FW_CHUNK ? (size_t)(k->size - off) : FW_CHUNK;
        if (phys_read(mem, k->start + off, buf, want) < 0 || fw_out_write(&out, buf, want) < 0) rc = -1;
        off += want;
        fw_progress(*done += want);
    }
    if (rc) fw_out_abort(&out);
    else rc = fw_out_close(&out);
    free(buf);
    close(mem);
    return rc;
}
