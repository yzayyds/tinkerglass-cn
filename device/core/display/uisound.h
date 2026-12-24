/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TG_UI_SOUND_H
#define TG_UI_SOUND_H

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "tg_contract.h"

typedef int (*ui_sound_player)(unsigned int, const char *, bool, unsigned int);

static int ui_sound_open(const char *path) {
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    int n = snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    if (n < 0 || (size_t)n >= sizeof a.sun_path) { errno = ENAMETOOLONG; return -1; }
    struct stat st;
    if (lstat(path, &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) { errno = EEXIST; return -1; }
        if (unlink(path) < 0) return -1;
    } else if (errno != ENOENT) return -1;
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0 ||
        bind(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

static int ui_sound_poll(int fd, ui_sound_player play) {
    int invalid = 0;
    for (int i = 0; i < TG_LIMIT_UI_SOUND_BATCH; i++) {
        char b[2];
        ssize_t n = recv(fd, b, sizeof b, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return invalid;
            if (errno == EINTR) continue;
            return -1;
        }
        if (n != 1) { invalid++; continue; }
        if (b[0] == 'f') continue;   /* a popup frame, or its end: the datagram only wakes the worker */
        const char *wav = b[0] == 'm' ? "15-MoveFocus.wav" :
                          b[0] == 's' ? "2-ButtonAndSelectBox.wav" :
                          b[0] == 'b' ? "4-Back.wav" : NULL;
        if (!wav) invalid++;
        else if (play) play(0, wav, false, 0);
    }
    return invalid;
}

#endif
