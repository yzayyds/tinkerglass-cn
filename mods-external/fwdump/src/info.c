/* fwdump info: what is running on the goggles, one read-only command per text file (the list is
 * contract.json's info block, taken from tinkerglass-kernel's device-analysis.md).
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fwdump.h"

/* Runs cmd with its output in path; returns the exit status, 128 + the signal that ended it, or
 * -1 when it could not be started. The child has no input, a time limit and a limit on the file. */
static int run(const char *cmd, const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) { fw_log("cannot create %s: %s", path, strerror(errno)); return -1; }
    pid_t pid = fork();
    if (pid < 0) { fw_log("cannot start %s: %s", cmd, strerror(errno)); close(fd); return -1; }
    if (!pid) {
        int in = open("/dev/null", O_RDONLY);
        if (in >= 0) dup2(in, 0);
        dup2(fd, 1);
        dup2(fd, 2);
        struct rlimit lim = { (rlim_t)TG_INFO_MAX_MB << 20, (rlim_t)TG_INFO_MAX_MB << 20 };
        setrlimit(RLIMIT_FSIZE, &lim);
        alarm(TG_INFO_TIMEOUT_S);
        execl(fw_env_path("TG_DUMP_SHELL", TG_INFO_SHELL), "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    int st = 0, rc;
    while ((rc = waitpid(pid, &st, 0)) < 0 && errno == EINTR) {}
    if (rc < 0) { close(fd); return -1; }
    if (fdatasync(fd) < 0) fw_log("cannot sync %s: %s", path, strerror(errno));
    close(fd);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

int fw_info_dump(const char *dir, uint64_t *done, int *failed, char *index, size_t n) {
    static const char *const files[] = TG_INFO_FILES, *const cmds[] = TG_INFO_CMDS;
    size_t used = 0;
    for (int i = 0; i < TG_INFO_FILES_COUNT; i++) {
        char name[80], path[PATH_MAX];
        struct stat st;
        snprintf(name, sizeof name, "%s.txt", files[i]);
        if (fw_join(path, sizeof path, dir, name) < 0) return -1;
        int rc = run(cmds[i], path);
        if (rc < 0) return -1;
        if (rc) {
            fw_log("%s: exit %d", cmds[i], rc);
            (*failed)++;
        }
        if (stat(path, &st) == 0) fw_progress(*done += (uint64_t)st.st_size);
        if (used < n) used += (size_t)snprintf(index + used, n - used, "%s exit=%d cmd=%s\n", name, rc, cmds[i]);
    }
    return 0;
}
