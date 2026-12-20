/* The card's layout on disk (layout.h).
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "layout.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int read_file(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    return (int)n;
}

#if defined(__APPLE__)
#define MTIME_NSEC(st) ((st).st_mtimespec.tv_nsec)
#else
#define MTIME_NSEC(st) ((st).st_mtim.tv_nsec)
#endif

/* stat a source; 1 when it exists */
static int stamp(const char *path, time_t *sec, long *nsec) {
    struct stat st;
    if (!path[0] || stat(path, &st) < 0) { *sec = 0; *nsec = 0; return 0; }
    *sec = st.st_mtime;
    *nsec = MTIME_NSEC(st);
    return 1;
}

int layout_load(layout_files *f, olp_look *lk) {
    time_t ss, cs;
    long sn, cn;
    int has_saved = stamp(f->saved, &ss, &sn), has_config = stamp(f->config, &cs, &cn);
    if (f->loaded && ss == f->saved_mtime && sn == f->saved_nsec && cs == f->config_mtime && cn == f->config_nsec) return 0;
    f->loaded = 1;
    f->saved_mtime = ss; f->saved_nsec = sn; f->config_mtime = cs; f->config_nsec = cn;

    olp_look_default(lk);
    char buf[OLP_MAX + 1];
    int n;
    if (has_saved && (n = read_file(f->saved, buf, sizeof buf)) > 0) {
        olp_look saved;
        if (olp_parse(buf, (size_t)n, NULL, &saved) == OLP_LOOK) *lk = saved;
    }
    int config_newer = has_config && (!has_saved || cs > ss || (cs == ss && cn > sn));
    if (config_newer && read_file(f->config, buf, sizeof buf) > 0) {
        for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
            line[strcspn(line, "\r")] = 0;
            if (strncmp(line, "position=", 9)) continue;
            int a = olp_anchor_from_name(line + 9);
            if (a >= 0) lk->anchor = a;
        }
    }
    return 1;
}

int layout_save(layout_files *f, const olp_look *lk) {
    if (!f->saved[0]) return -1;
    char text[OLP_MAX], tmp[600];
    int n = olp_look_format(text, sizeof text, lk);
    if (n < 0 || snprintf(tmp, sizeof tmp, "%s.%d.tmp", f->saved, (int)getpid()) >= (int)sizeof tmp) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    int ok = write(fd, text, (size_t)n) == n;
    if (close(fd) < 0) ok = 0;
    if (!ok || rename(tmp, f->saved) < 0) { unlink(tmp); return -1; }
    time_t s; long ns;
    stamp(f->saved, &s, &ns);
    f->saved_mtime = s; f->saved_nsec = ns;                  /* our own write is no news */
    return 0;
}
