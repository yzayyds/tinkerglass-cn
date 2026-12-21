/* fwdump rootfs: the files of each source filesystem as one POSIX (pax) tar archive. It stays on
 * each filesystem like `tar --one-file-system`: a mount point inside is stored as an empty folder.
 * Long names, long link targets and SELinux labels go into pax records, which GNU tar
 * (--xattrs --selinux) and bsdtar read. SPDX-License-Identifier: AGPL-3.0-or-later */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "fwdump.h"

typedef struct {
    char name[100], mode[8], uid[8], gid[8], size[12], mtime[12], chksum[8], type, linkname[100];
    char magic[6], version[2], uname[32], gname[32], devmajor[8], devminor[8], prefix[155], pad[12];
} tar_hdr;
_Static_assert(sizeof(tar_hdr) == 512, "a tar block");

/* a slot of the hard-link table (open addressing, a power of two long); arc NULL: empty */
typedef struct { dev_t dev; ino_t ino; char *arc; } tar_link;

typedef struct {
    fw_out out;
    uint64_t *done;
    int unreadable, fatal;
    tar_link *links;
    size_t nlinks, cap;
    unsigned char *buf;
    char pax[3 * PATH_MAX + 512];
    size_t paxlen;
} tar_t;

static const unsigned char ZERO[1024];

/* the slot holding (dev, ino), or the empty one where it goes; the table is never full */
static tar_link *link_slot(tar_link *tab, size_t cap, dev_t dev, ino_t ino) {
    uint64_t h = ((uint64_t)ino * 0x9E3779B97F4A7C15ULL ^ (uint64_t)dev) * 0xC2B2AE3D27D4EB4FULL;
    size_t i = (size_t)(h >> 32) & (cap - 1);
    while (tab[i].arc && !(tab[i].dev == dev && tab[i].ino == ino)) i = (i + 1) & (cap - 1);
    return &tab[i];
}

static int link_grow(tar_t *t) {
    size_t cap = t->cap ? t->cap * 2 : 64;
    tar_link *tab = calloc(cap, sizeof *tab);
    if (!tab) return -1;
    for (size_t i = 0; i < t->cap; i++)
        if (t->links[i].arc) *link_slot(tab, cap, t->links[i].dev, t->links[i].ino) = t->links[i];
    free(t->links);
    t->links = tab;
    t->cap = cap;
    return 0;
}

/* octal, or base-256 where octal does not fit (GNU; read by every current tar) */
static void num(char *f, size_t w, uint64_t v) {
    if (v < (1ULL << (3 * (w - 1)))) {
        f[w - 1] = 0;
        for (size_t i = w - 1; i > 0; i--, v >>= 3) f[i - 1] = (char)('0' + (v & 7));
        return;
    }
    memset(f, 0, w);
    for (size_t i = w - 1; i > 0; i--, v >>= 8) f[i] = (char)(v & 0xff);
    f[0] = (char)0x80;
}

static void unreadable(tar_t *t, const char *path, const char *why) {
    if (t->unreadable++ < TG_DUMP_LOG_ERRORS) fw_log("cannot read %s: %s", path, why);
}

static int digits(size_t n) {
    int d = 1;
    while (n >= 10) { n /= 10; d++; }
    return d;
}

/* one "<len> key=value\n" record; its length counts itself */
static void pax_add(tar_t *t, const char *key, const char *val, size_t vlen) {
    size_t base = strlen(key) + vlen + 3, n = base + 1;
    while (n != base + (size_t)digits(n)) n = base + (size_t)digits(n);
    if (t->paxlen + n > sizeof t->pax) return;
    int k = snprintf(t->pax + t->paxlen, sizeof t->pax - t->paxlen, "%zu %s=", n, key);
    memcpy(t->pax + t->paxlen + k, val, vlen);
    t->pax[t->paxlen + n - 1] = '\n';
    t->paxlen += n;
}

static int put(tar_t *t, const void *p, size_t n) {
    if (!t->fatal && fw_out_write(&t->out, p, n) < 0) t->fatal = 1;
    return t->fatal ? -1 : 0;
}

static int pad(tar_t *t, uint64_t size) {
    size_t r = (size_t)(size % 512);
    return r ? put(t, ZERO, 512 - r) : 0;
}

static int header(tar_t *t, const char *name, const struct stat *st, char type, uint64_t size, const char *link) {
    tar_hdr h;
    memset(&h, 0, sizeof h);
    snprintf(h.name, sizeof h.name, "%s", name);
    num(h.mode, sizeof h.mode, st->st_mode & 07777);
    num(h.uid, sizeof h.uid, st->st_uid);
    num(h.gid, sizeof h.gid, st->st_gid);
    num(h.size, sizeof h.size, size);
    num(h.mtime, sizeof h.mtime, st->st_mtime > 0 ? (uint64_t)st->st_mtime : 0);
    h.type = type;
    if (link) snprintf(h.linkname, sizeof h.linkname, "%s", link);
    memcpy(h.magic, "ustar", 6);
    memcpy(h.version, "00", 2);
    if (type == '3' || type == '4') {
        num(h.devmajor, sizeof h.devmajor, major(st->st_rdev));
        num(h.devminor, sizeof h.devminor, minor(st->st_rdev));
    }
    memset(h.chksum, ' ', sizeof h.chksum);
    unsigned sum = 0;
    for (size_t i = 0; i < sizeof h; i++) sum += ((unsigned char *)&h)[i];
    snprintf(h.chksum, sizeof h.chksum, "%06o", sum);
    return put(t, &h, sizeof h);
}

/* the pax records (if any), then the entry's own header */
static int entry(tar_t *t, const char *fs, const char *arc, const struct stat *st, char type, uint64_t size, const char *link) {
    char name[PATH_MAX + 2];
    snprintf(name, sizeof name, "%s%s", arc, type == '5' ? "/" : "");
    t->paxlen = 0;
    if (strlen(name) >= sizeof ((tar_hdr *)0)->name) pax_add(t, "path", name, strlen(name));
    if (link && strlen(link) >= sizeof ((tar_hdr *)0)->linkname) pax_add(t, "linkpath", link, strlen(link));
    char label[1024];
    ssize_t ln = lgetxattr(fs, "security.selinux", label, sizeof label);
    if (ln < 0 && errno == ERANGE) fw_log("%s: the SELinux label is too long, left out", fs);
    while (ln > 0 && !label[ln - 1]) ln--;
    if (ln > 0) pax_add(t, "SCHILY.xattr.security.selinux", label, (size_t)ln);
    if (t->paxlen) {
        const char *base = strrchr(arc, '/');
        char pname[100];
        snprintf(pname, sizeof pname, "PaxHeaders/%.80s", base ? base + 1 : arc);
        if (header(t, pname, st, 'x', t->paxlen, NULL) < 0 || put(t, t->pax, t->paxlen) < 0 || pad(t, t->paxlen) < 0)
            return -1;
    }
    return header(t, name, st, type, size, link);
}

/* a regular file: a hard link to one already stored, or its bytes (a file that shrinks is padded
 * with zeros, one that grows is cut: the header has its size) */
static void file(tar_t *t, const char *fs, const char *arc, const struct stat *st) {
    if (st->st_nlink > 1 && t->cap) {
        tar_link *l = link_slot(t->links, t->cap, st->st_dev, st->st_ino);
        if (l->arc) {
            entry(t, fs, arc, st, '1', 0, l->arc);
            return;
        }
    }
    int fd = open(fs, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) { unreadable(t, fs, strerror(errno)); return; }
    if (st->st_nlink > 1 && (t->nlinks * 2 < t->cap || link_grow(t) == 0)) {
        char *copy = strdup(arc);
        if (copy) {
            *link_slot(t->links, t->cap, st->st_dev, st->st_ino) = (tar_link){ st->st_dev, st->st_ino, copy };
            t->nlinks++;
        }
    }
    uint64_t size = (uint64_t)st->st_size, left = size;
    if (entry(t, fs, arc, st, '0', size, NULL) < 0) { close(fd); return; }
    posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
    int failed = 0;
    while (left && !t->fatal) {
        size_t want = left < FW_CHUNK ? (size_t)left : FW_CHUNK;
        ssize_t r = failed ? 0 : read(fd, t->buf, want);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { unreadable(t, fs, strerror(errno)); failed = 1; continue; }
        if (r == 0) { memset(t->buf, 0, want); r = (ssize_t)want; }
        put(t, t->buf, (size_t)r);
        left -= (uint64_t)r;
        fw_progress(*t->done += (uint64_t)r);
    }
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    close(fd);
    pad(t, size);
}

static void one(tar_t *t, const char *fs, const char *arc, const struct stat *st) {
    char link[PATH_MAX];
    if (S_ISREG(st->st_mode)) file(t, fs, arc, st);
    else if (S_ISDIR(st->st_mode)) entry(t, fs, arc, st, '5', 0, NULL);
    else if (S_ISLNK(st->st_mode)) {
        ssize_t n = readlink(fs, link, sizeof link - 1);
        if (n < 0) { unreadable(t, fs, strerror(errno)); return; }
        link[n] = 0;
        entry(t, fs, arc, st, '2', 0, link);
    } else if (S_ISCHR(st->st_mode)) entry(t, fs, arc, st, '3', 0, NULL);
    else if (S_ISBLK(st->st_mode)) entry(t, fs, arc, st, '4', 0, NULL);
    else if (S_ISFIFO(st->st_mode)) entry(t, fs, arc, st, '6', 0, NULL);
    /* sockets: nothing to keep */
}

/* fs and arc are buffers of PATH_MAX that grow by each name and are restored */
static void walk(tar_t *t, char *fs, char *arc, dev_t root, int self) {
    struct stat st;
    if (lstat(fs, &st) < 0) { unreadable(t, fs, strerror(errno)); return; }
    if (st.st_dev != root && !S_ISDIR(st.st_mode)) return;   /* a file bind-mounted from elsewhere */
    if (self) one(t, fs, arc, &st);
    if (!S_ISDIR(st.st_mode) || st.st_dev != root || t->fatal) return;
    DIR *d = opendir(fs);
    if (!d) { unreadable(t, fs, strerror(errno)); return; }
    size_t fl = strlen(fs), al = strlen(arc);
    for (struct dirent *e; !t->fatal && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        size_t nl = strlen(e->d_name);
        if (fl + nl + 2 > PATH_MAX || al + nl + 2 > PATH_MAX) { unreadable(t, e->d_name, "path too long"); continue; }
        snprintf(fs + fl, PATH_MAX - fl, "%s%s", fl && fs[fl - 1] == '/' ? "" : "/", e->d_name);
        snprintf(arc + al, PATH_MAX - al, "/%s", e->d_name);
        walk(t, fs, arc, root, 1);
        fs[fl] = 0;
        arc[al] = 0;
    }
    closedir(d);
}

/* a mount point inside another source is in the archive as an empty folder, stored by that
 * source's walk, wherever the mounts table lists the two */
static int stored_by_parent(const fw_source *src, int n, int i) {
    char parent[PATH_MAX];
    struct stat st;
    snprintf(parent, sizeof parent, "%s", src[i].mnt);
    char *slash = strrchr(parent, '/');
    if (!slash || !slash[1]) return 0;
    slash[slash == parent ? 1 : 0] = 0;
    if (stat(parent, &st) < 0) return 0;
    for (int j = 0; j < n; j++)
        if (j != i && src[j].dev == st.st_dev) return 1;
    return 0;
}

int fw_tar_dump(const fw_source *src, int n, const char *dir, const char *file_name, uint64_t *done, int *unreadable_out) {
    tar_t *t = calloc(1, sizeof *t);
    if (!t || !(t->buf = malloc(FW_CHUNK))) { fw_log("out of memory"); free(t); return -1; }
    t->done = done;
    int rc = -1;
    if (fw_out_open(&t->out, dir, file_name, fw_part_max()) == 0) {
        char fs[PATH_MAX], arc[PATH_MAX];
        for (int i = 0; i < n && !t->fatal; i++) {
            fw_log("rootfs %s", src[i].mnt);
            snprintf(fs, sizeof fs, "%s", src[i].mnt);
            /* "/" is "."; "/system" is "./system" */
            if (src[i].arc[0]) snprintf(arc, sizeof arc, "%s", src[i].arc);
            else snprintf(arc, sizeof arc, ".%s", strcmp(src[i].mnt, "/") ? src[i].mnt : "");
            walk(t, fs, arc, src[i].dev, !stored_by_parent(src, n, i));
        }
        put(t, ZERO, sizeof ZERO);   /* the end: two empty blocks */
        if (t->fatal) fw_out_abort(&t->out);
        else rc = fw_out_close(&t->out);
    }
    *unreadable_out = t->unreadable;
    for (size_t i = 0; i < t->cap; i++) free(t->links[i].arc);
    free(t->links);
    free(t->buf);
    free(t);
    return rc;
}
