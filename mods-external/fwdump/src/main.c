/* fwdump: `fwdump rootfs`, `raw`, `kernel`, `dtb` or `info`, started by the buttons on the mod's page. Checks the SD
 * card, writes dump/<date>_<kind>/ on it (README.md) and reports through run/fwdump/status and
 * dump.log. Only reads the goggles' storage. SPDX-License-Identifier: AGPL-3.0-or-later */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "fwdump.h"
#include "tg_status.h"

#ifdef TG_I18N_ZH
#define TG_TR_FMT(en, zh) zh
#else
#define TG_TR_FMT(en, zh) en
#endif

#ifndef TG_BUILD_VERSION
#define TG_BUILD_VERSION "host"
#endif

static char g_status[PATH_MAX], g_log[PATH_MAX];
static const char *g_label;          /* "rootFS", "raw", "kernel", "dtb" or "info", as the buttons say */
static uint64_t g_total;
static int g_pct = -1;

const char *fw_env_path(const char *env, const char *dflt) {
#ifdef TG_HOST
    const char *v = getenv(env);
    if (v && *v) return v;
#else
    (void)env;
#endif
    return dflt;
}

uint64_t fw_part_max(void) {
#ifdef TG_HOST
    const char *v = getenv("TG_DUMP_PART_MAX");
    if (v && *v) return strtoull(v, NULL, 10);
#endif
    return 0;
}

int fw_join(char *out, size_t n, const char *dir, const char *name) {
    int k = snprintf(out, n, "%s/%s", dir, name);
    if (k < 0 || (size_t)k >= n) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

void fw_log(const char *fmt, ...) {
    char line[PATH_MAX + 256];
    time_t now = time(NULL);
    struct tm tm;
    size_t n = strftime(line, sizeof line, "%H:%M:%S ", localtime_r(&now, &tm));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof line - n - 1, fmt, ap);
    va_end(ap);
    strcat(line, "\n");
    fputs(line, stderr);
    int fd = *g_log ? open(g_log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644) : -1;
    if (fd < 0) return;
    if (write(fd, line, strlen(line)) < 0) { /* the log is best effort */ }
    close(fd);
}

static void human(char *out, size_t n, uint64_t bytes) {
    if (bytes >= 1000000000ULL) snprintf(out, n, "%.1f GB", (double)bytes / 1e9);
    else snprintf(out, n, "%llu MB", (unsigned long long)((bytes + 999999) / 1000000));
}

/* live: tied to this process (gone with it); otherwise it stays until the next session */
static void status(int live, const char *tone, const char *value, const char *detail) {
    if (!*g_status) return;
    char text[512];
    int n = live ? tg_status_self(text, sizeof text) : 0;
    if (n < 0 || (size_t)n >= sizeof text) n = 0;
    snprintf(text + n, sizeof text - n, "tone=%s\nvalue=%s\ndetail=%s\n", tone, value, detail);
    if (tg_status_store(g_status, text) < 0) fw_log("cannot write %s", g_status);
}

void fw_progress(uint64_t done) {
    int pct = g_total ? (int)(done * 100 / g_total) : 0;
    if (pct > 99) pct = 99;
    if (pct == g_pct) return;
    g_pct = pct;
    char value[64], detail[96], a[24], b[24];
    human(a, sizeof a, done);
    human(b, sizeof b, g_total);
    snprintf(value, sizeof value, "%s %d%%", g_label, pct);
    snprintf(detail, sizeof detail, TG_TR_FMT("%s of about %s", "已写入 %s，共约 %s"), a, b);
    status(1, "blue", value, detail);
}

static int fail(const char *value, const char *detail) {
    fw_log("failed: %s (%s)", value, detail);
    status(0, "red", value, detail);
    return 1;
}

/* /proc/mounts escapes spaces and the like as \ooo */
static void unescape(char *s) {
    char *o = s;
    for (; *s; s++)
        if (s[0] == '\\' && s[1] >= '0' && s[1] <= '3' && s[2] >= '0' && s[2] <= '7' && s[3] >= '0' && s[3] <= '7') {
            *o++ = (char)((s[1] - '0') << 6 | (s[2] - '0') << 3 | (s[3] - '0'));
            s += 3;
        } else *o++ = *s;
    *o = 0;
}

typedef void (*mount_fn)(const char *mnt, char *opts, void *ctx);

/* every line of the mounts table, in order: its mount point (unescaped) and options */
static int each_mount(mount_fn fn, void *ctx) {
    FILE *f = fopen(fw_env_path("TG_DUMP_MOUNTS", TG_DUMP_MOUNTS), "re");
    if (!f) return -1;
    char line[PATH_MAX + 512];
    while (fgets(line, sizeof line, f)) {
        char *save = NULL, *dev = strtok_r(line, " ", &save), *mnt = strtok_r(NULL, " ", &save);
        char *type = strtok_r(NULL, " ", &save), *opts = strtok_r(NULL, " ", &save);
        if (!dev || !mnt || !type || !opts) continue;
        unescape(mnt);
        fn(mnt, opts, ctx);
    }
    fclose(f);
    return 0;
}

typedef struct { const char *sd; int state; } sd_scan;

static void sd_mount(const char *mnt, char *opts, void *ctx) {
    sd_scan *c = ctx;
    if (strcmp(mnt, c->sd)) return;
    c->state = 0;   /* the last mount on it counts */
    for (char *s = NULL, *o = strtok_r(opts, ",", &s); o; o = strtok_r(NULL, ",", &s))
        if (!strcmp(o, "ro")) c->state = -2;
}

/* 0: mounted writable; -1: not mounted; -2: mounted read-only */
static int sd_state(const char *sd) {
    sd_scan c = { sd, -1 };
    if (each_mount(sd_mount, &c) < 0) return -1;
#ifndef TG_HOST
    /* the folder itself must be another filesystem than the one it is in: never the goggles' flash */
    char parent[PATH_MAX];
    struct stat a, b;
    snprintf(parent, sizeof parent, "%s/..", sd);
    if (!c.state && (stat(sd, &a) < 0 || stat(parent, &b) < 0 || a.st_dev == b.st_dev)) c.state = -1;
#endif
    return c.state;
}

/* dump/: there, a folder, not a link */
static int dump_dir(const char *path) {
    if (mkdir(path, 0775) < 0 && errno != EEXIST) {
        fw_log("cannot create %s: %s", path, strerror(errno));
        return -1;
    }
    struct stat st;
    if (lstat(path, &st) < 0 || !S_ISDIR(st.st_mode)) {
        fw_log("%s is not a folder", path);
        return -1;
    }
    return 0;
}

/* a partial folder holds files only (fw_out writes no others) */
static void remove_folder(const char *path) {
    DIR *d = opendir(path);
    if (d) {
        for (struct dirent *e; (e = readdir(d));)
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && unlinkat(dirfd(d), e->d_name, 0) < 0)
                fw_log("cannot remove %s/%s: %s", path, e->d_name, strerror(errno));
        closedir(d);
    }
    if (rmdir(path) < 0 && errno != ENOENT) fw_log("cannot remove %s: %s", path, strerror(errno));
}

/* what an interrupted dump left: .<name>.partial */
static void remove_leftovers(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    size_t sl = strlen(TG_DUMP_PARTIAL);
    for (struct dirent *e; (e = readdir(d));) {
        size_t nl = strlen(e->d_name);
        if (e->d_name[0] != '.' || nl <= sl + 1 || strcmp(e->d_name + nl - sl, TG_DUMP_PARTIAL)) continue;
        char path[PATH_MAX];
        if (fw_join(path, sizeof path, dir, e->d_name) < 0) continue;
        struct stat st;
        fw_log("removing the leftover %s", path);
        /* a link is unlinked, never followed into */
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode)) remove_folder(path);
        else if (unlinkat(dirfd(d), e->d_name, 0) < 0) fw_log("cannot remove %s: %s", path, strerror(errno));
    }
    closedir(d);
}

#define MAX_EXCLUDE 64

static char g_config[TG_DUMP_CONFIG_MAX];

/* the settings file (key=value lines, only what someone set; the first of a key counts) */
static void config_load(void) {
    const char *path = getenv("TG_CONFIG_FILE");
    int fd = path && *path ? open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW) : -1;
    if (fd < 0) return;
    ssize_t n = read(fd, g_config, sizeof g_config - 1);
    close(fd);
    g_config[n > 0 ? n : 0] = 0;
}

static int config_bool(const char *key, int dflt) {
    size_t kl = strlen(key);
    for (const char *l = g_config; *l;) {
        if (!strncmp(l, key, kl) && l[kl] == '=') return l[kl + 1] == '1' ? 1 : l[kl + 1] == '0' ? 0 : dflt;
        const char *nl = strchr(l, '\n');
        if (!nl) break;
        l = nl + 1;
    }
    return dflt;
}

/* the switch of the filesystem at mnt (the root's for the root, wherever it is) */
static int fs_on(const char *mnt, int root) {
    static const char *const mounts[] = TG_DUMP_FS_MOUNTS, *const keys[] = TG_DUMP_FS_KEYS;
    static const int defaults[] = TG_DUMP_FS_DEFAULTS;
    for (int i = 0; i < TG_DUMP_FS_MOUNTS_COUNT; i++)
        if (!strcmp(root ? "/" : mnt, mounts[i])) return config_bool(keys[i], defaults[i]);
    return config_bool(TG_DUMP_FS_OTHER_KEY, TG_DUMP_FS_OTHER_DEFAULT);
}

typedef struct {
    fw_source *out;
    int n, max, raw, any_dev;
    const char *excl[TG_DUMP_EXCLUDE_COUNT + 1];
    int nexcl;
    dev_t exdev[MAX_EXCLUDE];
    int nexdev, off;
    const char *root;
} src_scan;

static int under(const char *path, const char *dir) {
    size_t n = strlen(dir);
    while (n > 1 && dir[n - 1] == '/') n--;
    return !strncmp(path, dir, n) && (path[n] == 0 || path[n] == '/');
}

static int excluded_path(const src_scan *c, const char *mnt) {
    for (int i = 0; i < c->nexcl; i++)
        if (under(mnt, c->excl[i])) return 1;
    return 0;
}

/* the filesystems mounted at or under an excluded path, and those switched off: also skipped
 * where else they are mounted */
static void exclude_mount(const char *mnt, char *opts, void *ctx) {
    (void)opts;
    src_scan *c = ctx;
    struct stat st;
    if (stat(mnt, &st) < 0) return;
    int excluded = excluded_path(c, mnt);
    int off = !excluded && strcmp(mnt, c->root) && (major(st.st_dev) || c->any_dev) && !fs_on(mnt, 0);
    if (off) {
        fw_log("%s is off in the settings, skipped", mnt);
        c->off++;
    }
    if ((excluded || off) && c->nexdev < MAX_EXCLUDE) c->exdev[c->nexdev++] = st.st_dev;
}

static void add_source(src_scan *c, const char *mnt, int root) {
    struct stat st;
    struct statfs fs;
    if (excluded_path(c, mnt) || stat(mnt, &st) < 0) return;
    for (int i = 0; i < c->nexdev && !root; i++)
        if (c->exdev[i] == st.st_dev) return;
    /* virtual filesystems have no device number of a disk (major 0); the root is the ramdisk */
    if (!root && !major(st.st_dev) && !c->any_dev) return;
    for (int i = 0; i < c->n; i++)
        if (c->out[i].dev == st.st_dev) return;
    if (!fs_on(mnt, root)) {
        fw_log("%s is off in the settings, skipped", mnt);
        c->off++;
        return;
    }
    if (statfs(mnt, &fs) < 0) { fw_log("%s: %s, skipped", mnt, strerror(errno)); return; }
    if (c->n == c->max) { fw_log("more than %d filesystems: %s skipped", c->max, mnt); return; }
    fw_source *s = &c->out[c->n];
    memset(s, 0, sizeof *s);
    snprintf(s->mnt, sizeof s->mnt, "%s", mnt);
    s->dev = st.st_dev;
    s->used = (uint64_t)(fs.f_blocks - fs.f_bfree) * (uint64_t)fs.f_bsize;
    if (c->raw && fw_raw_resolve(s) < 0) return;
    c->n++;
}

static void source_mount(const char *mnt, char *opts, void *ctx) {
    (void)opts;
    src_scan *c = ctx;
    if (strcmp(mnt, c->root)) add_source(c, mnt, 0);
}

/* the root first, then every filesystem on a disk in the mounts table's order, each once;
 * *off: how many the settings left out */
static int sources(fw_source *out, int max, int raw, const char *sd, int *off) {
    src_scan c = { .out = out, .max = max, .raw = raw, .root = fw_env_path("TG_DUMP_ROOT", TG_DUMP_ROOT) };
    const char *list[] = TG_DUMP_EXCLUDE;
    for (int i = 0; i < TG_DUMP_EXCLUDE_COUNT; i++) c.excl[c.nexcl++] = list[i];
#ifdef TG_HOST
    static char env[PATH_MAX];
    const char *e = getenv("TG_DUMP_EXCLUDE");
    if (e) {
        snprintf(env, sizeof env, "%s", e);
        c.nexcl = 0;
        for (char *s = NULL, *p = strtok_r(env, ",", &s); p && c.nexcl < TG_DUMP_EXCLUDE_COUNT; p = strtok_r(NULL, ",", &s))
            c.excl[c.nexcl++] = p;
    }
    c.any_dev = getenv("TG_DUMP_ANY_DEV") != NULL;   /* host tests: their tmpfs trees stand for disks */
#endif
    c.excl[c.nexcl++] = sd;
    if (each_mount(exclude_mount, &c) < 0) fw_log("cannot read the mounts table");
    add_source(&c, c.root, 1);
    each_mount(source_mount, &c);
    *off = c.off;
    return c.n;
}

/* "/" → root.img, "/system" → system.img; a name taken by an earlier source (/a/b and /a_b) gets -2, -3 */
static void image_name(const fw_source *s, char used[][64], int i, char *out, size_t n) {
    char stem[40];
    const char *m = s->mnt[1] ? s->mnt + 1 : "root";
    size_t k = 0;
    for (; *m && k + 1 < sizeof stem; m++) stem[k++] = *m == '/' ? '_' : *m;
    stem[k] = 0;
    snprintf(out, n, "%s.img", stem);
    for (int j = 0, c = 2; j < i;) {
        if (strcmp(used[j], out)) j++;
        else {
            snprintf(out, n, "%s-%d.img", stem, c++);
            j = 0;
        }
    }
}

static void write_info(const char *dir, const char *kind, const char *when, const fw_source *src, int n, const char *extra) {
    char path[PATH_MAX], text[8192];
    struct utsname u;
    if (uname(&u) < 0) memset(&u, 0, sizeof u);
    int k = snprintf(text, sizeof text, "kind=%s\ndate=%s\ntinkerglass=%s\nkernel=%s %s\n", kind, when,
                     TG_BUILD_VERSION, u.release, u.version);
    for (int i = 0; i < n && k > 0 && (size_t)k < sizeof text; i++)
        k += snprintf(text + k, sizeof text - k, "source=%s used=%llu%s%s%s%s size=%llu\n", src[i].mnt,
                      (unsigned long long)src[i].used, src[i].devname[0] ? " device=" : "", src[i].devname,
                      src[i].node[0] ? " node=" : "", src[i].node, (unsigned long long)src[i].size);
    if (extra && k > 0 && (size_t)k < sizeof text) snprintf(text + k, sizeof text - k, "%s", extra);
    int fd = fw_join(path, sizeof path, dir, "info.txt") < 0 ? -1 : open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    if (write(fd, text, strlen(text)) < 0 || fsync(fd) < 0) fw_log("cannot write %s: %s", path, strerror(errno));
    close(fd);
}

/* a dump must not slow the UI: lowest CPU and best-effort I/O priority */
static void background(void) {
    setpriority(PRIO_PROCESS, 0, 19);
#ifdef SYS_ioprio_set
    syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, 0, 2 << 13 | 7 /* best effort, lowest */);
#endif
}

int main(int argc, char **argv) {
    int raw = argc == 2 && !strcmp(argv[1], "raw"), kernel = argc == 2 && !strcmp(argv[1], "kernel");
    int dtb = argc == 2 && !strcmp(argv[1], "dtb"), info = argc == 2 && !strcmp(argv[1], "info");
    if (argc != 2 || (!raw && !kernel && !dtb && !info && strcmp(argv[1], "rootfs"))) {
        fprintf(stderr, "usage: fwdump rootfs|raw|kernel|dtb|info\n");
        return 2;
    }
    const char *kind = raw ? "raw" : kernel ? "kernel" : dtb ? "dtb" : info ? "info" : "rootfs";
    g_label = raw ? TG_TR_FMT("raw", "原始镜像") : kernel ? TG_TR_FMT("kernel", "内核") : dtb ? TG_TR_FMT("dtb", "设备树") : info ? TG_TR_FMT("info", "设备信息") : TG_TR_FMT("rootFS", "根文件系统");
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGXFSZ, SIG_IGN);   /* a file too large for the card: EFBIG, then the next part */
    background();

    const char *run = getenv("TG_RUN_DIR");
    if (run && *run) {
        char lock[PATH_MAX];
        snprintf(g_status, sizeof g_status, "%s/" TG_HOME_STATUS, run);
        snprintf(g_log, sizeof g_log, "%s/" TG_DUMP_LOG, run);
        snprintf(lock, sizeof lock, "%s/" TG_DUMP_LOCK, run);
        int fd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) < 0) {
            fw_log("%s: a dump is already running", kind);   /* its status stays */
            return 1;
        }
    }
    fw_log("%s: starting", kind);
    status(1, "blue", g_label, "Checking the SD card");

    const char *sd = fw_env_path("TG_DUMP_SD", TG_DUMP_SD);
    int sdst = sd_state(sd);
    if (sdst == -1) return fail("No SD card", "Insert one, then press again");
    if (sdst == -2) return fail("SD card read-only", "Check the card's lock switch");

    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s/" TG_DUMP_DIR, sd);
    if (dump_dir(dir) < 0) return fail("Cannot use the SD card", "No " TG_DUMP_DIR " folder (see Logs)");
    remove_leftovers(dir);

    time_t now = time(NULL);
    struct tm tm;
    char date[16], when[32], base[48];
    localtime_r(&now, &tm);
    strftime(date, sizeof date, "%Y-%m-%d", &tm);
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);
    if (tm.tm_year + 1900 < 2024) fw_log("the clock is not set (%s); the dump is named after it anyway", date);
    snprintf(base, sizeof base, "%s_%s", date, kind);

    static fw_source src[TG_DUMP_MAX_SOURCES];
    int off = 0;
    int n = 0;
    fw_kernel kern = { { 0 }, 0, 0 };
    if (info) {
        g_total = (uint64_t)TG_INFO_ESTIMATE_KB << 10;   /* the outputs are small; their size is not known beforehand */
    } else if (dtb) {
        g_total = (uint64_t)TG_DTB_ESTIMATE_KB << 10;   /* a blob is far smaller; the tree's size is not known */
    } else if (kernel) {
        if (fw_kernel_plan(&kern) < 0) return fail("Kernel not found", "Unsupported layout (see Logs)");
        g_total = kern.size;
        fw_log("kernel %s at %#llx", kern.release, (unsigned long long)kern.start);
    } else {
        config_load();
        n = sources(src, TG_DUMP_MAX_SOURCES, raw, sd, &off);
        if (!n && off) return fail("Nothing to dump", "Every filesystem found is off below");
        if (!n) return fail("Nothing to dump", raw ? "No block device found (see Logs)" : "No filesystem found (see Logs)");
        for (int i = 0; i < n; i++) {
            g_total += raw ? src[i].size : src[i].used;
            fw_log("source %s%s%s", src[i].mnt, raw ? " on " : "", raw ? src[i].devname : "");
        }
    }

    struct statfs fs;
    char need[24], have[24];
    uint64_t avail = statfs(sd, &fs) == 0 ? (uint64_t)fs.f_bavail * (uint64_t)fs.f_bsize : 0;
    /* a tar holds a little more than the data: headers, and blocks of 512; an image is exact */
    uint64_t want = g_total + (raw || kernel || dtb || info ? 0 : g_total / 50) + ((uint64_t)TG_DUMP_RESERVE_MB << 20);
    human(need, sizeof need, want);
    human(have, sizeof have, avail);
    if (avail < want) {
        char detail[96];
        snprintf(detail, sizeof detail, TG_TR_FMT("Needs %s, %s free", "需要 %s，可用 %s"), need, have);
        return fail("Not enough space", detail);
    }

    char work[PATH_MAX], hidden[64];
    snprintf(hidden, sizeof hidden, ".%s" TG_DUMP_PARTIAL, base);
    if (fw_join(work, sizeof work, dir, hidden) < 0 || mkdir(work, 0775) < 0) {
        fw_log("cannot create %s: %s", work, strerror(errno));
        return fail("Cannot write the SD card", "See Logs");
    }
    if (kernel || dtb || info) fw_log("%s: about %s, %s free", kind, need, have);
    else fw_log("%s: %d source(s), about %s, %s free", kind, n, need, have);

    uint64_t done = 0;
    int rc = 0, unreadable = 0;
    char dtb_file[64] = "";
    static char extra[6144];
    if (info) rc = fw_info_dump(work, &done, &unreadable, extra, sizeof extra);
    else if (dtb) rc = fw_dtb_dump(work, &done, &unreadable, dtb_file, sizeof dtb_file);
    else if (kernel) rc = fw_kernel_dump(&kern, work, TG_KERNEL_FILE, &done);
    else if (raw) {
        static char used[TG_DUMP_MAX_SOURCES][64];
        for (int i = 0; i < n && !rc; i++) {
            image_name(&src[i], used, i, used[i], sizeof used[i]);
            rc = fw_raw_dump(&src[i], work, used[i], &done);
        }
    } else rc = fw_tar_dump(src, n, work, "rootfs.tar", &done, &unreadable);
    if (dtb && !rc) fw_log("dtb: wrote %s", dtb_file);
    if (kernel)
        snprintf(extra, sizeof extra, "image=%#llx size=%llu\n", (unsigned long long)kern.start, (unsigned long long)kern.size);
    if (!rc) write_info(work, kind, when, src, n, extra);

    char final[PATH_MAX], name[64];
    snprintf(name, sizeof name, "%s", base);
    if (!rc && fw_join(final, sizeof final, dir, name) < 0) rc = -1;
    for (int i = 2; !rc && access(final, F_OK) == 0 && i < 100; i++) {
        snprintf(name, sizeof name, "%s-%d", base, i);
        if (fw_join(final, sizeof final, dir, name) < 0) rc = -1;
    }
    if (!rc && access(final, F_OK) == 0) {
        fw_log("no free name for %s in %s", base, dir);
        rc = -1;
    } else if (!rc && rename(work, final) < 0) {
        fw_log("cannot rename %s to %s: %s", work, final, strerror(errno));
        rc = -1;
    }
    if (rc) {
        remove_folder(work);
        return fail("Dump failed", sd_state(sd) ? "The SD card is gone" : "See Logs");
    }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) { fsync(dfd); close(dfd); }

    char detail[96], size[24];
    human(size, sizeof size, done);
    const char *bad = info ? TG_TR_FMT("command(s) failed", "条命令失败") : TG_TR_FMT("file(s) unreadable", "个文件无法读取");
    if (unreadable) snprintf(detail, sizeof detail, TG_TR_FMT(TG_DUMP_DIR "/%s, %d %s", TG_DUMP_DIR "/%s，%d %s"), name, unreadable, bad);
    else snprintf(detail, sizeof detail, TG_DUMP_DIR "/%s, %s", name, size);
    fw_log("%s: saved %s/%s (%s read, %d %s)", kind, dir, name, size, unreadable, bad);
    status(0, unreadable ? "amber" : "green", "Saved", detail);
    return 0;
}
