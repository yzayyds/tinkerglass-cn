/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * wbdiv — which refreshes of the panel DJI's write-back takes (Goggles 3, fw 01.00.1600).
 *
 * dji_media_server's dji::LcdcWBSource (libOmxLcdcWBSource.so) hands the display a frame to fill after every sync, or,
 * with its "drop frame type" 1, after every second one (frameProducerLoop, 0x5908 .. 0x5988). DJI's LiveviewWorkMode
 * sets 1 for a stream that is not 60 or 120 fps (updateRecordParam), so 50 frames a second come from a panel at 100 Hz.
 * With an aircraft of 60 fps DJI runs the panel at 60 Hz and takes every refresh; with ours at 60 Hz the 1 stays, and 30
 * frames a second are left. Nothing outside that process can ask for another type, so this writes the one word, as the
 * setConfig there does: only where the library's code is the one read, and only when exactly one such object is found.
 * Both values are DJI's own; a restart of dji_media_server or of the goggles brings DJI's back.
 */
#ifndef OFDM_WBDIV_H
#define OFDM_WBDIV_H

#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WB_LIB    "/libOmxLcdcWBSource.so"
#define WB_LOOP   0x5908u               /* ldr w8, [x19, #0x270]; cmp w8, #3; b.eq; cmp w8, #1 */
#define WB_VTABLE 0x1f950u
enum { WB_OPEN = 0x238, WB_PLANE = 0x241, WB_PORT = 0x248, WB_TYPE = 0x270, WB_QUIT = 0x280, WB_SIZE = 0x288 };
enum { WB_EVERY = 0, WB_SECOND = 1 };
#define WB_HEAP_MAX (512ull << 20)

typedef struct { int pid; uint64_t vtable, at; } wbdiv_t;

static inline int wb_mem(const char *proc, int pid, int flags)
{
    char p[300];
    snprintf(p, sizeof p, "%s/%d/mem", proc, pid);
    return open(p, flags | O_CLOEXEC);
}

static inline int wb_pid(const char *proc)
{
    DIR *d = opendir(proc);
    struct dirent *e;
    int pid = -1;
    while (d && pid < 0 && (e = readdir(d))) {
        char p[300], cmd[64] = "";
        const int id = atoi(e->d_name);
        if (id <= 0) continue;
        snprintf(p, sizeof p, "%s/%d/cmdline", proc, id);
        const int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        if (read(fd, cmd, sizeof cmd - 1) > 0 && !strcmp(cmd, "/system/bin/dji_media_server")) pid = id;
        close(fd);
    }
    if (d) closedir(d);
    return pid;
}

/* The type of the object at `at`, -1: there is none (any more). The vtable's address alone also lies about elsewhere: an
 * object has its port from the constructor on, and a plane or 0xff for none. *runs: it has the display and a plane of it;
 * its stop() gives the plane back and keeps the type */
static inline int wb_type(int fd, uint64_t vtable, uint64_t at, int *runs)
{
    uint8_t o[WB_SIZE];
    uint64_t vt, open, port;
    uint32_t type;
    if (pread(fd, o, sizeof o, (off_t)at) != (ssize_t)sizeof o) return -1;
    memcpy(&vt, o, 8); memcpy(&open, o + WB_OPEN, 8); memcpy(&type, o + WB_TYPE, 4);
    memcpy(&port, o + WB_PORT, 8);
    if (runs) *runs = open && o[WB_PLANE] < 16 && !o[WB_QUIT];
    if (!port || port % 8 || (o[WB_PLANE] >= 16 && o[WB_PLANE] != 0xff) || o[WB_QUIT] > 1) return -1;
    return vt == vtable && type <= WB_SECOND ? (int)type : -1;
}

/* Finds the object, the one that runs or the only one there is: 0, else -1. Reads
 * the service's heap once (not timed on the goggles); wbdiv_get and _set are cheap */
static inline int wbdiv_find(wbdiv_t *w, const char *proc)
{
    static const uint32_t LOOP[4] = { 0xb9427268, 0x71000d1f, 0x540001c0, 0x7100051f };
    char p[300], line[512];
    uint32_t code[4];
    uint64_t total = 0;
    uint64_t idle = 0;
    int found = 0, idles = 0;
    memset(w, 0, sizeof *w);
    const int pid = wb_pid(proc);
    if (pid < 0) return -1;
    const int fd = wb_mem(proc, pid, O_RDONLY);
    uint8_t *buf = malloc(1 << 20);
    snprintf(p, sizeof p, "%s/%d/maps", proc, pid);
    for (int pass = 0; pass < 2 && fd >= 0 && buf; pass++) {
        FILE *f = fopen(p, "re");
        while (f && fgets(line, sizeof line, f)) {
            unsigned long long a, b, off, ino;
            char perm[8];
            if (sscanf(line, "%llx-%llx %7s %llx %*s %llu", &a, &b, perm, &off, &ino) != 5) continue;
            if (!pass) {
                if (off || !strstr(line, WB_LIB)) continue;
                if (pread(fd, code, sizeof code, (off_t)(a + WB_LOOP)) == (ssize_t)sizeof code && !memcmp(code, LOOP, sizeof code))
                    w->vtable = a + WB_VTABLE;
                break;
            }
            if (ino || strncmp(perm, "rw-p", 4) || strstr(line, "stack") || (total += b - a) > WB_HEAP_MAX) continue;
            for (uint64_t at = a; at < b; at += 1 << 20) {
                const ssize_t n = pread(fd, buf, (size_t)(b - at < (1 << 20) ? b - at : (1 << 20)), (off_t)at);
                for (ssize_t i = 0; i + 8 <= n; i += 16) {      /* what new returns is aligned to 16 */
                    const uint64_t o = at + (uint64_t)i;
                    int runs = 0;
                    if (memcmp(buf + i, &w->vtable, 8) || wb_type(fd, w->vtable, o, &runs) < 0) continue;
                    if (runs) { w->at = o; found++; }
                    else { idle = o; idles++; }
                }
            }
        }
        if (f) fclose(f);
        if (!w->vtable) break;
    }
    free(buf);
    if (fd >= 0) close(fd);
    if (!found && idles == 1) { w->at = idle; found = 1; }
    if (found != 1) return -1;
    w->pid = pid;
    return 0;
}

static inline int wbdiv_get(const wbdiv_t *w, const char *proc)
{
    const int fd = w->pid ? wb_mem(proc, w->pid, O_RDONLY) : -1;
    const int r = fd < 0 ? -1 : wb_type(fd, w->vtable, w->at, NULL);
    if (fd >= 0) close(fd);
    return r;
}

static inline int wbdiv_set(const wbdiv_t *w, const char *proc, uint32_t type)
{
    const int fd = w->pid && type <= WB_SECOND ? wb_mem(proc, w->pid, O_RDWR) : -1;
    if (fd < 0) return -1;
    const int ok = wb_type(fd, w->vtable, w->at, NULL) >= 0 && pwrite(fd, &type, 4, (off_t)(w->at + WB_TYPE)) == 4 &&
                   wb_type(fd, w->vtable, w->at, NULL) == (int)type;
    close(fd);
    return ok ? 0 : -1;
}
#endif
