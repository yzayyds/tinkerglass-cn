/*
 * DVR Audio's part in dji_glasses: DJI's DVR as a source for the sound recorder (rec/event.h). Hears the DVR
 * start, stop and tell its time, and passes that on to the recorder (rec/record.c), a process of its own.
 *
 * DJI's RecordManager (libapp_util.so) calls setRecordStateByID and recTimeInfoChangeCb through the
 * library's own GOT. The hooks call DJI's function and note the time; they change nothing and never wait.
 * N3 fw 01.00.0900: status 1 idle, 2 starting, 3 recording, 4 stopping; the recorder that makes the
 * background clips has another id than getGogglesRecordID's.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

#include "tg.h"
#include "tg_contract.h"
#include "tg_status.h"
#include "tg_zoladkow_dvraudio_contract.h"
#include "../rec/event.h"
#include "../platform.h"
#include "slots.h"

TG_MOD("zoladkow_dvraudio");
#define EXPORT __attribute__((visibility("default")))

enum { ST_IDLE = 1, ST_STARTING, ST_RECORDING, ST_STOPPING };

static const tg_host *H;
static const tg_display_api *g_display;
static int g_pipe[2] = { -1, -1 };
static void (*real_state)(void *, int, int);
static void (*real_time)(void *, int, int64_t, int64_t);
static int (*goggles_id)(void *);

static void tell(int kind, int value) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    const event_t e = { t.tv_sec * 1000000000LL + t.tv_nsec, kind, value };
    const int err = errno;
    if (write(g_pipe[1], &e, sizeof e) < 0) { /* full: the worker is stuck, the UI is not to be */ }
    errno = err;
}

static void hook_state(void *self, int id, int status) {
    if (real_state) real_state(self, id, status);
    if (id != goggles_id(self)) return;
    if (status == ST_STARTING || status == ST_RECORDING) tell(EV_START, 0);
    else tell(status == ST_STOPPING ? EV_STOP : EV_IDLE, 0);
}

/* media_rec_time_info: two 64-bit numbers, both the DVR's time in ms */
static void hook_time(void *self, int id, int64_t ms, int64_t ms2) {
    if (real_time) real_time(self, id, ms, ms2);
    if (id == goggles_id(self)) tell(EV_TIME, (int)ms);
}

/* ---- awake (UI thread; as the qol mod's) ---- */

enum { IDLE_ACTIVE = 0, IDLE_SCREENSAVER = 1, IDLE_BUSY = 3, IDLE_AWAY = 4 };
static struct {
    void *idle, *cls;
    void *(*object)(void *, void *);
    int (*state)(void *), (*reason)(void *);
    void (*busy)(void *), (*leave)(void *);
    int held;                                   /* UI thread */
} A;

static void awake_cb(void *want) {
    if (!want && !A.held) return;
    void *o = A.object(A.idle, A.cls);
    if (!o) return;
    const int st = A.state(o);
    if (want && (st == IDLE_ACTIVE || st == IDLE_SCREENSAVER || st == IDLE_AWAY)) A.busy(o);
    else if (!want && st == IDLE_BUSY && !(A.reason(o) & 0xff)) A.leave(o);
    A.held = want != NULL;
}

static void awake(int want) { if (g_display && A.busy) g_display->ui_post(awake_cb, want ? (void *)1 : NULL); }

static void awake_init(void) {
    A.idle = tg_sym("DuPowerManagementgIdleManager");
    A.cls = tg_sym("__vmt_DuPowerManagementIdleManager");
    *(void **)&A.object = tg_sym("EwGetAutoObject");
    *(void **)&A.state = tg_sym("MxPowerManagementIdleManager_OnGetState");
    *(void **)&A.reason = tg_sym("MxPowerManagementIdleManager_Busy");
    *(void **)&A.leave = tg_sym("MxPowerManagementIdleManager_onLeaveBusy");
    if (A.idle && A.cls && A.object && A.state && A.reason && A.leave) *(void **)&A.busy = tg_sym("MxPowerManagementIdleManager_onBecomeBusy");
}

/* ---- the worker ---- */

/*
 * Analog or O4: the analog mod says whether it shows a picture (its analog.status, in a folder the platform names).
 * Not an interface it promises: anything else counts as O4. A status left by a service that died says the
 * same, so a crash of the analog service can make one recording use analog's lateness.
 */
static int source(void) {
    char p[300] = TG_PATH_ANALOG_DIR "/analog.status", t[24] = "";
#ifdef TG_HOST
    if (getenv("DVRAUDIO_ANALOG_STATUS")) snprintf(p, sizeof p, "%s", getenv("DVRAUDIO_ANALOG_STATUS"));
#endif
    const int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return SRC_O4;
    const ssize_t n = read(fd, t, sizeof t - 1);
    close(fd);
    if (n <= 0) return SRC_O4;
    return !strncmp(t, "state=viewing\n", 14) || !strncmp(t, "state=live\n", 11) ? SRC_ANALOG : SRC_O4;
}

/* Starts the recorder, not as our child and without our preloads: the fd of its stdin, or -1 */
static int recorder(void) {
    extern char **environ;
    static char *env[256], data[300], bin[600], files[300];
    int n = 0, in[2];
    if (H->path(TG_PATH_KIND_FILES, NULL, files, sizeof files) < 0) files[0] = 0;
#ifdef TG_HOST
    if (getenv("DVRAUDIO_BIN")) snprintf(bin, sizeof bin, "%s", getenv("DVRAUDIO_BIN"));
    else
#endif
    if (pf_program(files, H->mod_id, TG_DVR_BIN, bin, sizeof bin) < 0) { errno = ENOENT; return -1; }
    for (int i = 0; environ[i] && n < 254; i++)
        if (strncmp(environ[i], "LD_PRELOAD=", 11) && strncmp(environ[i], "TG_DATA_DIR=", 12)) env[n++] = environ[i];
    memcpy(data, "TG_DATA_DIR=", 12);
    if (H->path(TG_PATH_KIND_DATA, NULL, data + 12, sizeof data - 12) < 0 || pipe2(in, O_CLOEXEC) < 0) return -1;
    env[n++] = data;
    env[n] = NULL;
    char *argv[] = { bin, (char *)"dvr", NULL };
    const pid_t pid = fork();
    if (pid == 0) {
        if (fork() != 0) _exit(0);
        setsid();
        dup2(in[0], 0);
        const int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 1); dup2(nul, 2); }
        for (int fd = 3; fd < 1024; fd++) close(fd);            /* the UI's devices */
        execve(bin, argv, env);
        _exit(127);
    }
    close(in[0]);
    if (pid < 0) { close(in[1]); return -1; }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    fcntl(in[1], F_SETFL, O_NONBLOCK);
    return in[1];
}

/* the microphone test asks to be kept awake (rec/event.h, AWAKE_FILE) */
static int asked(void) {
    char p[400];
    struct stat s;
    if (H->path(TG_PATH_KIND_RUN, NULL, p, sizeof p - 8) < 0) return 0;
    strcat(p, "/" AWAKE_FILE);
    return stat(p, &s) == 0 && time(NULL) - s.st_mtime <= AWAKE_S;
}

static int wanted(void) {
    char v[8] = "";
    return H->cfg_get(NULL, "with_dvr", v, sizeof v) > 0 && v[0] == '1';
}

/* ---- the Home row (docs/mods.md, Home): what the DVR's sound is doing, or how the last recording went ---- */

enum { REC_NO, REC_ON, REC_SAVING, REC_FAILED };

static int64_t last_mtime(void) {
    char p[400];
    struct stat s;
    if (H->path(TG_PATH_KIND_DATA, NULL, p, sizeof p - 16) < 0) return -1;
    strcat(p, "/last-dvr.txt");
    return stat(p, &s) == 0 ? (int64_t)s.st_mtime * 1000000000LL + s.st_mtim.tv_nsec : -1;
}

/* rec/record.c's last-dvr.txt as tone, value and detail */
static void last_result(char *tone, char *value, char *detail, size_t n) {
    char p[400], t[700] = "", *l[3] = { "", "", "" };
    if (H->path(TG_PATH_KIND_DATA, NULL, p, sizeof p - 16) >= 0) {
        strcat(p, "/last-dvr.txt");
        const int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            const ssize_t k = read(fd, t, sizeof t - 1);
            t[k > 0 ? k : 0] = 0;
            close(fd);
        }
    }
    if (!*t) { strcpy(tone, "green"); snprintf(value, n, "Ready"); snprintf(detail, n, "Records with the DVR"); return; }
    char *s = t;
    for (int i = 0; i < 3 && s; i++) {
        l[i] = s;
        if ((s = strchr(s, '\n'))) *s++ = 0;
    }
    if (!strncmp(l[0], "Nothing recorded", 16)) {
        const int none = !strncmp(l[1], "No microphone", 13);
        strcpy(tone, none ? "red" : "amber");
        snprintf(value, n, "%s", none ? "No microphone" : "Nothing recorded");
        snprintf(detail, n, "%s", none ? "Last recording with the DVR" : l[1]);
        return;
    }
    const char *gaps = strstr(l[0], " gaps"), *g = gaps;
    while (g && g > l[0] && g[-1] >= '0' && g[-1] <= '9') g--;
    const int ngaps = g && g < gaps ? atoi(g) : 0;
    const int aligned = strncmp(l[1], "Not aligned", 11) != 0;
    const char *saved = "Saved on the SD card as ";
    if (!strncmp(l[2], saved, strlen(saved))) {
        strcpy(tone, ngaps || !aligned ? "amber" : "green");
        snprintf(value, n, "Saved %.*s", (int)strcspn(l[2] + strlen(saved), ","), l[2] + strlen(saved));
    } else if (!strncmp(l[2], "Kept on the goggles", 19)) {
        strcpy(tone, "amber");
        snprintf(value, n, "Kept on the goggles");
    } else {
        strcpy(tone, "red");
        snprintf(value, n, "%s", *l[2] ? l[2] : "Not saved");
    }
    char sync[64];
    snprintf(sync, sizeof sync, "%.*s", (int)strcspn(l[1], ","), l[1]);
    snprintf(detail, n, "%.*s%s%.0d%s, %s", (int)strcspn(l[0], ","), l[0], ngaps ? ", " : "", ngaps, ngaps ? " gaps" : "", sync);
}

static void status(int rec, int src, const char *why) {
    static char path[400], written[TG_HOME_STATUS_MAX];
    if (!*path) {
        if (H->path(TG_PATH_KIND_RUN, NULL, path, sizeof path - 8) < 0) return;
        strcat(path, "/" TG_HOME_STATUS);
    }
    char tone[8], value[96], detail[160], text[512];
    if (rec == REC_ON) { strcpy(tone, "blue"); snprintf(value, sizeof value, "Recording"); snprintf(detail, sizeof detail, "With the DVR (%s)", src == SRC_ANALOG ? "analog" : "O4"); }
    else if (rec == REC_SAVING) { strcpy(tone, "blue"); snprintf(value, sizeof value, "Saving"); snprintf(detail, sizeof detail, "The sound of the last recording"); }
    else if (rec == REC_FAILED) { strcpy(tone, "red"); snprintf(value, sizeof value, "Can't record"); snprintf(detail, sizeof detail, "%s", why); }
    else if (!wanted()) { strcpy(tone, "grey"); snprintf(value, sizeof value, "Off"); snprintf(detail, sizeof detail, "Record with the DVR is off"); }
    else last_result(tone, value, detail, sizeof value);
    const int k = tg_status_self(text, sizeof text);
    if (k < 0 || (size_t)k >= sizeof text) return;
    snprintf(text + k, sizeof text - (size_t)k, "tone=%s\nvalue=%s\ndetail=%s\n", tone, value, detail);
    if (!strcmp(text, written)) return;
    if (tg_status_store(path, text) == 0) snprintf(written, sizeof written, "%s", text);
    else TG_LOG(H, TG_WARN, "cannot write %s", path);
}

static int patch(void) {
    if (!goggles_id) *(void **)&goggles_id = tg_sym("_ZN13RecordManager18getGogglesRecordIDEv");
    if (!goggles_id) return 0;
    gs_slot s[] = {
        { "_ZN13RecordManager18setRecordStateByIDE21media_rec_record_id_e25media_rec_record_status_e", (void *)hook_state, (void **)&real_state },
        { "_ZN13RecordManager19recTimeInfoChangeCbE21media_rec_record_id_e19media_rec_time_info", (void *)hook_time, (void **)&real_time },
    };
    gs_patch p = { TG_DVR_APP_UTIL, s, 2, 0 };
    dl_iterate_phdr(gs_patch_cb, &p);
    return p.patched;
}

static void *worker(void *arg) {
    (void)arg;
    /* a recorder that ended leaves a pipe without a reader */
    sigset_t pipe_sig;
    sigemptyset(&pipe_sig);
    sigaddset(&pipe_sig, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_sig, NULL);
    for (int i = 0; i < 100 && !tg_sym("_ZN13RecordManager18getGogglesRecordIDEv"); i++) usleep(100000);
    const int n = patch();
    g_display = H->service_get(TG_SERVICE_DISPLAY, 2);
    awake_init();
    TG_LOG(H, n == 2 ? TG_INFO : TG_WARN, "DVR events: %d/2 hooks, awake=%d", n, A.busy && g_display);
    if (!n) return NULL;
    int to = -1, rolling = 0, test = 0;         /* rolling: the DVR records, with our recorder or without */
    int rec = REC_NO, src = SRC_O4;             /* the Home row's state */
    int64_t mtime = 0, saving_until = 0;        /* last-dvr.txt's when the recording began; how long to wait for it */
    char why[96] = "";
    status(rec, src, why);
    for (;;) {
        struct pollfd p = { g_pipe[0], POLLIN, 0 };
        event_t e;
        if (poll(&p, 1, 1000) == 0) {
            const int was = test;
            test = asked();
            if (test != was) TG_LOG(H, TG_INFO, "the microphone test %s", test ? "keeps the goggles awake" : "no longer keeps them awake");
            if (test || (to >= 0 && rolling)) awake(1);
            else if (was) awake(0);
            if (rec == REC_SAVING && (last_mtime() != mtime || time(NULL) > saving_until)) rec = REC_NO;
            if (rec == REC_FAILED && !wanted()) rec = REC_NO;
            status(rec, src, why);
            continue;
        }
        if (read(g_pipe[0], &e, sizeof e) != (ssize_t)sizeof e) continue;
        if (e.kind == EV_START) {
            if (rolling) continue;
            rolling = 1;
            if (to >= 0) close(to);
            to = wanted() ? recorder() : -1;
            e.value = source();
            if (to >= 0) TG_LOG(H, TG_INFO, "the DVR starts: %s", e.value == SRC_ANALOG ? "analog" : "O4");
            if (to >= 0) { awake(1); rec = REC_ON; src = e.value; mtime = last_mtime(); }
            else if (wanted()) {
                snprintf(why, sizeof why, "%s", strerror(errno));
                TG_LOG(H, TG_ERROR, "the recorder could not be started: %s", why);
                rec = REC_FAILED;
            }
            status(rec, src, why);
        }
        if (to >= 0 && write(to, &e, sizeof e) < 0 && errno != EAGAIN) {
            TG_LOG(H, TG_WARN, "the recorder is gone: %s", strerror(errno));
            close(to);
            to = -1;
            awake(0);
        }
        if (e.kind == EV_STOP || e.kind == EV_IDLE) {
            if (rolling) awake(0);
            rolling = 0;
            if (rec == REC_ON) {
                rec = REC_SAVING;
                saving_until = time(NULL) + (TG_DVR_NAME_WAIT_MS + TG_DVR_LENGTH_WAIT_MS) / 1000 + 10;
                status(rec, src, why);
            }
        }
        if (e.kind == EV_IDLE && to >= 0) { close(to); to = -1; }
    }
    return NULL;
}

EXPORT int tg_mod_init(const tg_host *host) {
    H = host;
    if (pipe2(g_pipe, O_CLOEXEC | O_NONBLOCK) < 0) return -1;
    pthread_t th;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    const int r = pthread_create(&th, &a, worker, NULL);
    pthread_attr_destroy(&a);
    return r ? -1 : 0;
}
