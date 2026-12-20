/*
 * realview_wide — the mod's program: puts Real View into the chosen mode and keeps it there.
 *
 * Modes (setting `mode`):
 *   stock  DJI's Real View: the centre 1420 x 799 of the stock sensor window, ~39 x 22 deg.
 *   wide   the sensor's 2x2-binned full-width readout; the ISP keeps its usual crop and
 *          the display shows the real part of it: 928 x 720, ~54 x 43 deg, full size.
 * Any other stored mode (the earlier `off` and `full`) reads as stock.
 *
 * Two DJI processes are involved, and both get our library (the mod's preload .so) by
 * injection (inject.c): dji_camera3 (camera.c, the sensor mode and its tables, only
 * possible within the first second of a camera start, so the camera is restarted) and
 * dji_media_server (display.c, the display crop that hides the padding and centres the
 * picture). Nothing is written outside our run folder; a camera restart or a power
 * cycle undoes everything.
 *
 * Started by the preload (rvw.c) when the UI starts and when the setting changes, with the
 * mode and the time of the request as arguments; one instance at a time, the newest request wins. While wide is on it stays and re-applies
 * the mode when DJI restarts either process. Back to stock: on the setting, on SIGTERM,
 * when the UI runs without the mod, or when the camera keeps failing.
 *
 * Injection needs ptrace, which the goggles' policy allows only because tinkerglass
 * sessions run SELinux permissive.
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
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include "inject.h"
#include "tg_realview_wide_contract.h"

#define CAMERA TG_REALVIEW_WIDE_CAMERA_PROCESS
#define MEDIA TG_REALVIEW_WIDE_MEDIA_PROCESS
#define UI TG_REALVIEW_WIDE_UI_PROCESS
#define CAMERA_PROP TG_REALVIEW_WIDE_CAMERA_SERVICE_PROP
#define MEDIA_PROP TG_REALVIEW_WIDE_MEDIA_SERVICE_PROP
#define UI_PROP TG_REALVIEW_WIDE_UI_SERVICE_PROP
#define LIB_NAME "/realview_wide.so"
/* camera.c's addresses and the sensor register values belong to this build. */
#define BUILD_TESTED TG_REALVIEW_WIDE_BUILD_TESTED

/* The sensor's 2x2-binned full-width readout (1296 x 814 of a 2592 x 1628 window), padded
 * into the stock 1920 x 814 frame; the register rewrites the stock mode table gets for it. */
#define SENSOR_WIDE                                                                                      \
    "geom = 1296x814-pad\nw = 1296\nh = 814\ntiming = 0\npreload = 1\nwait = 8000\nfll = 2080\n"        \
    "padzero = 1296\n"                                                                                  \
    "i2cset = 004c:0100:0000,000c:0022:0122,0012:00dc:000c,0018:0963:0a33,0024:025d:00c4,"              \
    "0026:0264:00cc,002a:0262:00c9,002c:0592:072b,002e:1111:3311,0030:1111:3311,0032:1111:3311,"        \
    "0804:8400:0200,0a04:014a:016a,0008:0a04:0b00,0a12:0780:0510,0b0a:8252:8259,0f32:7067:7167,"        \
    "0914:c10a:c106,0916:071f:040e,0918:0408:0304,091a:0c0d:0708,091c:0f09:0e06,091e:0a00:0300,"        \
    "090c:0e62:09c0,090e:0133:0010\n"

static const struct mode {
    const char *name;
    const char *camera;      /* camera.c config, NULL = stock camera */
    const char *crop;        /* display crop, in a PiP frame (display.c scales it to others) */
    const char *of;          /* that frame's size */
} MODES[] = {
    {"stock", NULL, "off", ""},
    /* the ISP's own crop: the real image ends just before x = 944 of the 1280 x 720 output */
    {"wide", SENSOR_WIDE "res = 0\nports = 0\n", "0,0,928,720", "1280x720"},
};

static char g_run[256], g_lib[300], g_log[300], g_cam_conf[300], g_disp_conf[300];
static const struct mode *g_mode;
static volatile sig_atomic_t g_term, g_handover, g_stop;   /* g_stop: either of them */
static pid_t g_cam, g_media;          /* the processes that carry our library */
static long g_cam_armed;              /* when g_cam got the mode (ms) */
static int g_crop_failures;           /* the mode's crop is not published yet: tries so far */
static int g_wake = -1;               /* eventfd: a watched service changed state, or a signal came */

static void logf_(const char *fmt, ...) {
    char line[600];
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    int n = snprintf(line, sizeof line, "[%ld.%03ld] ", (long)t.tv_sec, t.tv_nsec / 1000000L);
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    int fd = open(g_log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0) return;
    (void)!write(fd, line, (size_t)n);
    close(fd);
}

static void sleep_ms(long ms) {
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR && !g_stop) {}
}

static long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void wake(void) {
    int e = errno;
    uint64_t one = 1;
    (void)!write(g_wake, &one, sizeof one);
    errno = e;
}

static void on_term(int s) { (void)s; g_term = g_stop = 1; wake(); }
static void on_handover(int s) { (void)s; g_handover = g_stop = 1; wake(); }
static int stopping(void) { return g_stop; }

/* Written whole, then renamed: the readers never see half a file. Readable by the DJI
 * processes whatever their uid. */
static int write_file(const char *path, const char *text) {
    char tmp[320];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t n = strlen(text);
    int ok = write(fd, text, n) == (ssize_t)n;
    fchmod(fd, 0644);
    close(fd);
    return ok && rename(tmp, path) == 0 ? 0 : -1;
}

static int set_crop(const char *crop) {
    char text[400];
    snprintf(text, sizeof text, "crop = %s\nof = %s\nlog = %s\n", crop, g_mode->of, g_log);
    if (write_file(g_disp_conf, text) == 0) return 0;
    logf_("cannot write %s: %s", g_disp_conf, strerror(errno));
    return -1;
}

static int svc_running(const char *prop) {
    char v[PROP_VALUE_MAX] = {0};
    __system_property_get(prop, v);
    return !strcmp(v, "running");
}

static int prop_flag(const char *key) {
    char v[PROP_VALUE_MAX] = {0};
    if (__system_property_get(key, v) <= 0) return -1;
    return atoi(v) ? 1 : 0;
}

/* This build's library (a RAM try or an update is another path: it has to go in again). */
static int has_lib(pid_t pid) { return pid > 0 && inject_maps_has(pid, g_lib) == 1; }
/* Any build's: the UI carries the mod. */
static int has_any_lib(pid_t pid) { return pid > 0 && inject_maps_has(pid, LIB_NAME) == 1; }

/* ---- the display crop -------------------------------------------------------------------- */

static pid_t g_disp_failed;
static int g_disp_tries;

static int display_given_up(pid_t p) { return p == g_disp_failed && g_disp_tries >= 3; }

/* Called even when our library is mapped there already: only rvw_display_arm()'s answer says
 * the hook is armed (a second call just re-reads the file). Three tries per process: every
 * try stops all of its threads. */
static int arm_display(void) {
    pid_t p = inject_find(MEDIA);
    if (!p) {
        logf_("display: no %s running", MEDIA);
        return -1;
    }
    if (p != g_disp_failed) g_disp_tries = 0;
    if (g_disp_tries >= 3) return -1;
    char err[200];
    long r = -1;
    int rc = inject_call(p, g_lib, "rvw_display_arm", g_disp_conf, 3000, &r, err, sizeof err);
    if (rc < 0 || r != 0) {
        logf_("display: injecting into %s (%d) failed: %s (%ld)%s", MEDIA, (int)p, err[0] ? err : "arm", r,
              rc == -2 ? "; its registers were not restored" : "");
        g_disp_failed = p;
        if (++g_disp_tries == 3) logf_("display: giving up on %s (%d): no crop", MEDIA, (int)p);
        return -1;
    }
    logf_("display: armed in %s (%d)", MEDIA, (int)p);
    g_media = p;
    return 0;
}

/* ---- the camera -------------------------------------------------------------------------- */

/* Inject into a camera that started at `seen` (ms): camera.c has to be in before the sensor
 * probe (~1 s), and the remote dlopen aborts the camera while it is inside a dlopen of its
 * own; ~600 ms after the start is the quiet window (measured). */
static int arm_camera(pid_t pid, long seen) {
    long wait = seen + 600 - now_ms();
    if (wait > 0) sleep_ms(wait);
    pid_t again = inject_find(CAMERA);
    if (again != pid) {
        logf_("camera: pid changed %d -> %d before the injection", (int)pid, (int)again);
        return -1;
    }
    char err[200];
    long r = -1;
    int rc = inject_call(pid, g_lib, "camfov_arm", g_cam_conf, 2000, &r, err, sizeof err);
    if (rc < 0 || r != 0) {
        logf_("camera: injecting into %d failed: %s (%ld)%s", (int)pid, err[0] ? err : "arm", r,
              rc == -2 ? "; its registers were not restored" : "");
        return -1;
    }
    /* A patch that does not fit makes the camera abort within a few seconds. */
    for (int i = 0; i < 40 && !stopping(); i++) {
        sleep_ms(100);
        if (inject_find(CAMERA) != pid) {
            logf_("camera: %d died after the injection", (int)pid);
            return -1;
        }
    }
    logf_("camera: %s mode in %d", g_mode->name, (int)pid);
    g_cam = pid;
    g_cam_armed = now_ms();
    return 0;
}

/* A new camera process: the one init starts after `old` is gone. */
static pid_t wait_camera(pid_t old, long ms, long *seen) {
    long end = now_ms() + ms;
    while (now_ms() < end && !stopping()) {
        pid_t p = inject_find(CAMERA);
        if (p && p != old) {
            *seen = now_ms();
            return p;
        }
        sleep_ms(5);
    }
    return 0;
}

/* Stopping (tgd kills us 3 s after SIGTERM): no waiting, and ctl.restart, which init completes
 * for a camera that is still exiting, where a ctl.start would be ignored. */
static void restart_camera(void) {
    __system_property_set("ctl.stop", CAMERA);
    for (int i = 0; i < 40 && !stopping() && inject_find(CAMERA); i++) sleep_ms(50);
    if (!stopping()) sleep_ms(1000);
    if (prop_flag("dji.camera_service") != 0) __system_property_set(stopping() ? "ctl.restart" : "ctl.start", CAMERA);
}

/* Restart the camera with our library in it; a few tries, the window is narrow. */
static int apply_camera(void) {
    for (int attempt = 1; attempt <= 4 && !stopping(); attempt++) {
        if (prop_flag("dji.camera_service") == 0) {
            logf_("camera: switched off by the firmware (dji.camera_service = 0), waiting");
            return -1;
        }
        pid_t old = inject_find(CAMERA);
        restart_camera();
        long seen = 0;
        pid_t p = wait_camera(old, 8000, &seen);
        if (!p) {
            logf_("camera: did not come back after the restart");
            continue;
        }
        if (arm_camera(p, seen) == 0) return 0;
        logf_("camera: attempt %d missed the window", attempt);
        sleep_ms(3000);
    }
    return -1;
}

/* One ctl.restart, not stop + start: init completes it even if we are killed right after
 * (tgd allows 3 s after SIGTERM). 0 once the crop is off and no camera carries our library. */
static int back_to_stock(const char *why) {
    logf_("back to stock: %s", why);
    int rc;
    for (int i = 0; (rc = set_crop("off")) < 0 && i < 2; i++) sleep_ms(50);
    pid_t cam = inject_find(CAMERA);
    if (has_any_lib(cam)) {
        __system_property_set("ctl.restart", CAMERA);
        int i;
        for (i = 0; i < 40 && inject_find(CAMERA) == cam; i++) sleep_ms(50);
        if (i == 40) {
            logf_("camera: %d still runs our library after the restart request", (int)cam);
            rc = -1;
        }
    }
    g_cam = 0;
    if (rc < 0) logf_("stock is not fully restored");
    return rc;
}

/* DJI restarted the camera (its power scripts do): the new one is stock. 1: look again at once
 * (a camera that missed the mode), -1: gave up, back to stock. */
static int check_camera(void) {
    static int failures, crashes;
    static long fail_t0, crash_t0;
    long seen = now_ms();
    pid_t p = g_cam && inject_alive(g_cam, CAMERA) ? g_cam : inject_find(CAMERA);
    /* init says "running" right after its fork, before the exec gives the process its name */
    if (!p && svc_running(CAMERA_PROP)) p = wait_camera(0, 1000, &seen);
    if (p == g_cam) return 0;
    set_crop("off");
    /* A camera that dies soon after getting the mode is the mode's fault: twice in two
     * minutes and it stays stock (every crash also costs a core dump in /blackbox). */
    if (g_cam && now_ms() - g_cam_armed < 60000) {
        if (!crash_t0 || now_ms() - crash_t0 > 120000) {
            crash_t0 = now_ms();
            crashes = 0;
        }
        logf_("camera: %d ended %ld s after getting the mode", (int)g_cam, (now_ms() - g_cam_armed) / 1000);
        if (++crashes >= 2) {
            back_to_stock("the camera does not survive this mode");
            return -1;
        }
    }
    g_cam = 0;
    g_crop_failures = 0;
    if (!p) return 0;                                   /* off for now: wait for it */
    logf_("camera: restarted by the firmware (%d)", (int)p);
    if (arm_camera(p, seen) == 0 || apply_camera() == 0) {
        g_crop_failures = set_crop(g_mode->crop) < 0;
        return 0;
    }
    if (!fail_t0 || now_ms() - fail_t0 > 120000) {
        fail_t0 = now_ms();
        failures = 0;
    }
    if (++failures >= 3) {
        back_to_stock("the camera keeps failing");
        return -1;
    }
    return 1;
}

/* ---- noticing changes -------------------------------------------------------------------- */

/* One thread per init state property (init.svc.<service>), asleep in a futex on the property's
 * serial until init changes it: a service starts, stops or restarts. No wakeups while nothing
 * happens. A property not set since boot is waited for on the global serial, which every
 * property change wakes, until it appears. */
static void *watch_prop(void *name) {
    const prop_info *pi;
    uint32_t s = 0;
    while (!(pi = __system_property_find(name))) __system_property_wait(NULL, s, &s, NULL);
    s = 0;                                              /* 0 fetches the current serial and wakes once */
    for (;;)
        if (__system_property_wait(pi, s, &s, NULL)) wake();
    return NULL;
}

/* The signals stay with the main thread, whose sleeps they cut short. */
static int start_watch(void) {
    static const char *props[] = {CAMERA_PROP, MEDIA_PROP, UI_PROP};
    g_wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (g_wake < 0) return -1;
    sigset_t ours, old;
    sigemptyset(&ours);
    sigaddset(&ours, SIGTERM);
    sigaddset(&ours, SIGINT);
    sigaddset(&ours, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &ours, &old);
    int rc = 0;
    for (unsigned i = 0; i < sizeof props / sizeof props[0]; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, watch_prop, (void *)props[i]) == 0) pthread_detach(t);
        else rc = -1;
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    return rc;
}

/* *t: the poll timeout so far (-1: none); due in `ms` at the latest. */
static void due_in(long *t, long ms) {
    if (ms < 0) ms = 0;
    if (*t < 0 || ms < *t) *t = ms;
}

/* ---- the setting and the single instance ------------------------------------------------- */

/* The newest request wins: its instance asks the running one to hand over (SIGUSR1: leave
 * everything as it is), then takes the lock. The lock file says "<pid> <stamp> <boot id>" of the
 * newest request that got it (an older file only "<pid>"); a request older than that one is
 * stale (-2) and touches nothing. Stamp 0 (started by hand) is never stale. The stamps are
 * CLOCK_BOOTTIME (rvw.c), so they only compare within one boot; the file is on /data. */
static int take_lock(long long stamp) {
    char path[300], boot[40] = "";
    int bfd = open(TG_REALVIEW_WIDE_BOOT_ID_FILE, O_RDONLY | O_CLOEXEC);
    if (bfd >= 0) {
        (void)!read(bfd, boot, sizeof boot - 1);
        close(bfd);
        boot[strcspn(boot, "\n")] = 0;
    }
    snprintf(path, sizeof path, "%s/%s", g_run, TG_REALVIEW_WIDE_LOCK_FILE);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    pid_t signalled = 0;
    long long newest = 0;
    for (int i = 0, locked = 0;; i++) {
        char b[96] = {0}, rec_boot[40] = "";
        int pid = 0;
        long long rec = 0;
        (void)!pread(fd, b, sizeof b - 1, 0);
        if (sscanf(b, "%d %lld %39s", &pid, &rec, rec_boot) < 3 || !boot[0] || strcmp(rec_boot, boot)) rec = 0;
        newest = rec;
        if (stamp && stamp < rec) {
            close(fd);
            return -2;
        }
        if (locked) break;
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            locked = 1;                                 /* read the record again, under the lock */
            continue;
        }
        if (i == 100) {
            close(fd);
            return -1;
        }
        if (pid > 1 && pid != signalled) kill(signalled = pid, SIGUSR1);
        sleep_ms(100);
    }
    char b[96];
    int n = snprintf(b, sizeof b, "%d %lld %s\n", (int)getpid(), stamp > newest ? stamp : newest, boot[0] ? boot : "-");
    if (ftruncate(fd, 0) == 0) (void)!pwrite(fd, b, (size_t)n, 0);
    return fd;
}

/* The mod's library is in the UI while the mod is part of the running session. A UI process
 * that had it keeps it, so only a new one needs its maps read. */
static int ui_has_mod(void) {
    static pid_t ok;
    if (ok && inject_alive(ok, UI)) return 1;
    pid_t p = inject_find(UI);
    ok = p && has_any_lib(p) ? p : 0;
    return ok != 0;
}

int main(int argc, char **argv) {
    const char *run = getenv("TG_RUN_DIR");
    if (!run || !*run) {
        fprintf(stderr, "realview_wide: start it through tinkerglass (TG_RUN_DIR)\n");
        return 2;
    }
    snprintf(g_run, sizeof g_run, "%s", run);
    snprintf(g_log, sizeof g_log, "%s/%s", g_run, TG_REALVIEW_WIDE_LOG_FILE);
    snprintf(g_cam_conf, sizeof g_cam_conf, "%s/%s", g_run, TG_REALVIEW_WIDE_CAMERA_CONF);
    snprintf(g_disp_conf, sizeof g_disp_conf, "%s/%s", g_run, TG_REALVIEW_WIDE_DISPLAY_CONF);

    /* <files>/bin/realview_wide -> <files>/realview_wide.so */
    char exe[256];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return 2;
    exe[n] = 0;
    for (int i = 0; i < 2; i++) {
        char *s = strrchr(exe, '/');
        if (!s) return 2;
        *s = 0;
    }
    snprintf(g_lib, sizeof g_lib, "%s%s", exe, LIB_NAME);

    /* the mode as the loader read the setting, and when (rvw.c): one reader for both */
    g_mode = &MODES[0];
    for (unsigned i = 0; argc > 1 && i < sizeof MODES / sizeof MODES[0]; i++)
        if (!strcmp(argv[1], MODES[i].name)) g_mode = &MODES[i];

    int lock = take_lock(argc > 2 ? atoll(argv[2]) : 0);
    if (lock == -2) {
        logf_("stale request, ignoring");
        return 0;
    }
    if (lock < 0) {
        logf_("another instance holds the lock: giving up");
        return 1;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = on_handover;
    sigaction(SIGUSR1, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    inject_set_cancel(&g_stop);

    char build[PROP_VALUE_MAX] = {0};
    __system_property_get("ro.dji.build.version", build);
    logf_("mode %s (build %s)", g_mode->name, build);

    if (!g_mode->camera) return back_to_stock("the setting") < 0;
    if (strcmp(build, BUILD_TESTED)) {
        logf_("the patches are for %s: staying stock", BUILD_TESTED);
        back_to_stock("other firmware");
        return 1;
    }
    char conf[1200];                                     /* camera.c logs here too */
    snprintf(conf, sizeof conf, "%slog = %s\n", g_mode->camera, g_log);
    if (write_file(g_cam_conf, conf) < 0) {
        logf_("cannot write %s: %s", g_cam_conf, strerror(errno));
        return 1;
    }

    /* A camera that already runs this mode (a handover from the previous instance) stays, with
     * the time it got the mode: "<pid> <mode> <armed ms, CLOCK_MONOTONIC>". */
    char state[300], cur[96] = "", cur_mode[16] = "";
    snprintf(state, sizeof state, "%s/%s", g_run, TG_REALVIEW_WIDE_STATE_FILE);
    int sfd = open(state, O_RDONLY | O_CLOEXEC);
    if (sfd >= 0) {
        (void)!read(sfd, cur, sizeof cur - 1);
        close(sfd);
    }
    int cur_pid = 0;
    long cur_armed = 0;
    pid_t cam = inject_find(CAMERA);
    if (cam && has_lib(cam) && sscanf(cur, "%d %15s %ld", &cur_pid, cur_mode, &cur_armed) == 3 &&
        cur_pid == (int)cam && !strcmp(cur_mode, g_mode->name)) {
        g_cam = cam;
        g_cam_armed = cur_armed;
        logf_("camera: %d already runs %s", (int)cam, g_mode->name);
    } else {
        set_crop("off");
        if (apply_camera() < 0) {
            back_to_stock("the camera did not take the mode");
            return 1;
        }
    }
    arm_display();
    g_crop_failures = set_crop(g_mode->crop) < 0;

    if (start_watch() < 0) {
        logf_("cannot watch the services: %s", strerror(errno));
        back_to_stock("no watch");
        return 1;
    }

    /* Idle cost: none. Each pass runs when a watched service changes state, on a signal, or
     * while a retry or the UI's grace period is due. */
    long crop_due = 0, ui_missing = 0, timeout = 0;     /* the first pass looks at everything */
    pid_t written = -1;
    while (!stopping()) {
        if (g_cam != written) {                         /* for the next instance (handover) */
            char want_state[96];
            snprintf(want_state, sizeof want_state, "%d %s %ld\n", (int)g_cam, g_mode->name, g_cam_armed);
            write_file(state, g_cam ? want_state : "");
            written = g_cam;
        }
        struct pollfd w = {g_wake, POLLIN, 0};
        if (poll(&w, 1, (int)timeout) > 0) {
            uint64_t v;
            (void)!read(g_wake, &v, sizeof v);
        }
        if (stopping()) break;
        timeout = -1;

        int cam = check_camera();
        if (cam < 0) break;
        if (cam > 0) due_in(&timeout, 0);
        /* Without the crop the picture has a flickering band: a mode that cannot show it goes. */
        if (g_crop_failures && now_ms() >= crop_due) {
            crop_due = now_ms() + 1000;
            if (set_crop(g_mode->crop) == 0) g_crop_failures = 0;
            else if (++g_crop_failures >= 5) {
                back_to_stock("cannot publish the crop");
                break;
            }
        }
        if (g_crop_failures) due_in(&timeout, crop_due - now_ms());
        /* The media server came back: it has lost the crop hook. */
        pid_t m = g_media && inject_alive(g_media, MEDIA) ? g_media : inject_find(MEDIA);
        if (m && m != g_media && !display_given_up(m)) {
            sleep_ms(1000);
            arm_display();
        }
        /* not armed yet, or init's "running" before the exec: try again in a second */
        if (m ? m != g_media && !display_given_up(m) : svc_running(MEDIA_PROP)) due_in(&timeout, 1000);
        /* Session over (tg stop), or the mod removed: nothing must outlive it. */
        if (ui_has_mod()) ui_missing = 0;
        else if (!ui_missing) ui_missing = now_ms();
        else if (now_ms() - ui_missing > 15000) {
            back_to_stock("the UI runs without the mod");
            break;
        }
        if (ui_missing) due_in(&timeout, ui_missing + 15001 - now_ms());
    }
    if (g_term) back_to_stock("stopped");
    else if (g_handover) logf_("handing over to the new instance");
    close(lock);
    return 0;
}
