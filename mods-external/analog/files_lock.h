// SPDX-License-Identifier: AGPL-3.0-or-later
/* One lock for whoever changes analog.cmd or analog.conf: the UI, the channel list and the service. Without it the
 * service can take a command file away under a writer, and two writers of the conf lose one's change. */
#ifndef ANALOG_FILES_LOCK_H
#define ANALOG_FILES_LOCK_H
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

/* path: any file in the analog dir. The lock's fd (close it to let go), or -1 after half a second. */
static inline int files_lock(const char *path)
{
    char p[512];
    const char *slash = strrchr(path, '/');
    snprintf(p, sizeof p, "%.*s/files.lock", slash ? (int)(slash - path) : 1, slash ? path : ".");
    const int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    for (int i = 0; i < 50; i++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
        usleep(10000);
    }
    close(fd);
    return -1;
}

/* A conf that could not be read may start empty only if there is none: else its other keys would be lost */
static inline int files_missing(const char *path) { return access(path, F_OK) != 0 && errno == ENOENT; }

static inline int files_replace(const char *path, const char *data, size_t n)
{
    char tmp[512];
    int k = snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (k < 0 || (size_t)k >= sizeof tmp) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    int ok = write(fd, data, n) == (ssize_t)n;
    if (close(fd) == 0 && ok && rename(tmp, path) == 0) return 0;
    unlink(tmp);
    return -1;
}

static inline int files_mode_locked(const char *path, int analog, int create)
{
    char cur[8192], out[sizeof cur + 16];
    size_t n = 0, used = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        n = fread(cur, 1, sizeof cur, f);
        int ok = !ferror(f) && n < sizeof cur && !memchr(cur, 0, n);
        fclose(f);
        if (!ok || (!create && !n)) return -1;
    } else if (!create || errno != ENOENT) return -1;

    const char *mode = analog ? "mode=1\n" : "mode=0\n";
    int replaced = 0;
    for (size_t i = 0; i < n;) {
        const char *p = cur + i, *nl = memchr(p, '\n', n - i);
        const size_t len = nl ? (size_t)(nl - p) : n - i;
        i += len + (nl != NULL);
        if (len >= 5 && !memcmp(p, "mode=", 5)) {
            if (replaced) continue;
            replaced = 1;
            memcpy(out + used, mode, 7); used += 7;
            continue;
        }
        memcpy(out + used, p, len);
        used += len;
        out[used++] = '\n';
    }
    if (!replaced) { memcpy(out + used, mode, 7); used += 7; }
    return files_replace(path, out, used);
}

/* There while an O4 aircraft is armed (entry.c): nobody takes the radio then */
#define FILES_FLYING "flying"

/* One whole line, or the file as it was: 0, -1 */
static inline int cmd_append(const char *path, const char *line)
{
    char b[128];
    const int n = snprintf(b, sizeof b, "%s\n", line);
    if (n <= 0 || n >= (int)sizeof b) return -1;
    const int lock = files_lock(path);
    if (lock < 0) return -1;
    const int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    struct stat st;
    int ok = fd >= 0 && fstat(fd, &st) == 0;
    if (ok && write(fd, b, (size_t)n) != n) {
        ok = 0;
        if (ftruncate(fd, st.st_size) != 0) unlink(path);       /* half a line would spoil the next one */
    }
    if (fd >= 0) close(fd);
    close(lock);
    return ok ? 0 : -1;
}
#endif
