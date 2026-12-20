/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Media service takeover adapted from OpenG3 goggles/scripts/openg3_studio.sh.
 * Copyright (C) 2026 OpenG3 contributors
 */
#define _GNU_SOURCE
#include "stream.h"
#include "tg_status.h"
#include "tg_raw_stream_contract.h"

#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <sys/wait.h>

#define ENV_BYTES 16384
#define ENV_ITEMS 128
#define START_MS 5000
#define RESTORE_MS START_MS
#define TERM_MS 450
#define MODE_MS 3500
#define RESUME_MS 10000
#define RESUME_GRACE_MS 2000
#define RELEASE_MS 2000
#define RELEASE_STABLE_MS 300

#ifdef TG_I18N_ZH
#define TG_TR_FMT(en, zh) zh
#else
#define TG_TR_FMT(en, zh) en
#endif

struct stock {
    char context[256];
    char env[ENV_BYTES];
    char *vars[ENV_ITEMS];
};

static volatile sig_atomic_t stopping;
static volatile sig_atomic_t stopped_by_toggle;
static volatile sig_atomic_t session_stopping;
static char status_path[PATH_MAX];

static void stop(int sig) {
    if (sig == SIGUSR1) stopped_by_toggle = 1;
    else session_stopping = 1;
    stopping = 1;
}

static bool real_view_wide_enabled(const char *config_path) {
    char config[1024], *save = NULL;
    if (tg_status_read(config_path, config, sizeof config) < 0) return false;
    for (char *line = strtok_r(config, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        if (!strcmp(line, "mode=wide")) return true;
    }
    return false;
}

/* Recreate the UI's video planes after the stock service is back.
 * A Real View crop attached to an existing sink can miss its original blend position. */
static int refresh_wide_display(const char *config_path, const char *run_root) {
    if (!stopped_by_toggle || session_stopping || !real_view_wide_enabled(config_path)) return 0;
    char request[512];
    if (!run_root || run_root[0] != '/' ||
        snprintf(request, sizeof request, "%s/" TG_FILE_RELOAD_REQ, run_root) >= (int)sizeof request)
        return -1;
    return tg_status_store(request, "raw_stream: refresh Real View\n") < 0 ? -1 : 1;
}

static void show(const char *tone, const char *value, const char *detail, bool live) {
    char text[384];
    int n = live ? tg_status_self(text, sizeof text) : 0;
    if (n < 0 || (size_t)n >= sizeof text) return;
    snprintf(text + n, sizeof text - (size_t)n, "tone=%s\nvalue=%s\ndetail=%s\n",
             tone, value, detail);
    tg_status_store(status_path, text);
}

static bool proc_exe(pid_t pid, char *out, size_t cap) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/exe", pid);
    ssize_t n = readlink(path, out, cap - 1);
    if (n <= 0 || (size_t)n >= cap - 1) return false;
    out[n] = 0;
    return true;
}

/* Refuse takeover if more than one media instance exists. */
static int media_pid(void) {
    DIR *proc = opendir("/proc");
    if (!proc) return -1;
    int found = 0;
    struct dirent *e;
    while ((e = readdir(proc))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        int pid = atoi(e->d_name);
        char exe[PATH_MAX];
        if (!proc_exe(pid, exe, sizeof exe) || strcmp(exe, TG_RAW_STREAM_MEDIA)) continue;
        if (found) {
            found = -1;
            break;
        }
        found = pid;
    }
    closedir(proc);
    return found;
}

static bool read_stock(int pid, struct stock *stock) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/attr/current", pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, stock->context, sizeof stock->context - 1);
    close(fd);
    if (n <= 0 || (size_t)n >= sizeof stock->context - 1) return false;
    stock->context[n] = 0;
    stock->context[strcspn(stock->context, "\r\n")] = 0;
    if (strcmp(stock->context, TG_INIT_SESSION_DOMAIN)) return false;

    snprintf(path, sizeof path, "/proc/%d/environ", pid);
    FILE *file = fopen(path, "re");
    if (!file) return false;
    size_t size = fread(stock->env, 1, sizeof stock->env, file);
    bool complete = feof(file) && !ferror(file);
    fclose(file);
    if (!complete || !size || stock->env[size - 1]) return false;

    unsigned count = 0;
    for (size_t off = 0; off < size; ) {
        char *entry = stock->env + off;
        off += strlen(entry) + 1;
        if (!strncmp(entry, "LD_PRELOAD=", 11) && entry[11]) return false;
        if (!*entry || !strncmp(entry, "LD_PRELOAD=", 11) ||
            !strncmp(entry, RAW_FD_ENV "=", sizeof RAW_FD_ENV)) continue;
        if (count + 1 >= ENV_ITEMS) return false;
        stock->vars[count++] = entry;
    }
    stock->vars[count] = NULL;
    return count != 0;
}

static bool media_has_library(pid_t pid, const char *library) {
    char path[64], line[PATH_MAX + 128];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE *maps = fopen(path, "re");
    if (!maps) return false;
    bool found = false;
    while (!found && fgets(line, sizeof line, maps)) found = strstr(line, library) != NULL;
    fclose(maps);
    return found;
}

static bool firmware_ok(void) {
    const char *const properties[] = TG_INIT_BUILD_PROPERTIES;
    char value[PROP_VALUE_MAX];
    return __system_property_get(properties[0], value) > 0 &&
           !strcmp(value, TG_RAW_STREAM_FIRMWARE_BUILD);
}

static bool permissive(void) {
    int fd = open("/sys/fs/selinux/enforce", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char value = 0;
    bool enabled = read(fd, &value, 1) == 1 && value == '0';
    close(fd);
    return enabled;
}

static int toggle_lock(const char *run) {
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/launch.lock", run) >= (int)sizeof path) return -1;
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    struct flock lock = {.l_type = F_WRLCK, .l_whence = SEEK_SET};
    if (fcntl(fd, F_SETLK, &lock) == 0) return fd;
    int result = -1;
    if ((errno == EAGAIN || errno == EACCES) && fcntl(fd, F_GETLK, &lock) == 0 &&
        lock.l_type == F_WRLCK && lock.l_pid > 1) {
        char other[PATH_MAX], ours[PATH_MAX];
        if (proc_exe(lock.l_pid, other, sizeof other) && proc_exe(getpid(), ours, sizeof ours) &&
            !strcmp(ours, other)) {
            result = kill(lock.l_pid, SIGUSR1) == 0 ? -2 : -1;
        }
    }
    close(fd);
    return result;
}

static bool library_path(char path[PATH_MAX]) {
    if (!proc_exe(getpid(), path, PATH_MAX)) return false;
    char *bin = strrchr(path, '/');
    if (!bin) return false;
    *bin = 0;
    bin = strrchr(path, '/');
    if (!bin || strcmp(bin, "/bin")) return false;
    size_t cap = PATH_MAX - (size_t)(bin + 1 - path);
    if (snprintf(bin + 1, cap, "%s", TG_RAW_STREAM_LIBRARY) >= (int)cap) return false;
    return access(path, R_OK) == 0;
}

static enum stream_format load_settings(char ip[16], bool *fix_hevc) {
    char text[4096], *save = NULL;
    const char *path = getenv("TG_CONFIG_FILE");
    enum stream_format format = STREAM_ANNEXB;
    strcpy(ip, "127.0.0.1");
    *fix_hevc = true;
    if (path && tg_status_read(path, text, sizeof text) == 0) {
        for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            if (!strncmp(line, "listen_ip=", 10)) {
                const char *value = line + 10;
                if (*value && strlen(value) < 16) strcpy(ip, value);
                else if (*value) ip[0] = 0;
            } else if (!strcmp(line, "hevc_poc=1")) {
                *fix_hevc = true;
            } else if (!strcmp(line, "hevc_poc=0")) {
                *fix_hevc = false;
            } else if (!strncmp(line, "output=", 7)) {
                format = !strcmp(line + 7, "MPEG-TS") ? STREAM_MPEGTS : STREAM_ANNEXB;
            }
        }
    }
    if (format == STREAM_ANNEXB) strcpy(ip, TG_RAW_STREAM_RNDIS_IP);
    return format;
}

static int make_ring(struct raw_ring **ring) {
    int fd = (int)syscall(__NR_memfd_create, "tg-raw-frames", 1u /* MFD_CLOEXEC */);
    if (fd < 0) return -1;
    if (ftruncate(fd, sizeof(**ring)) < 0) {
        close(fd);
        return -1;
    }
    *ring = mmap(NULL, sizeof(**ring), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (*ring == MAP_FAILED) {
        close(fd);
        return -1;
    }
    (*ring)->magic = RAW_RING_MAGIC;
    atomic_init(&(*ring)->read_at, 0);
    atomic_init(&(*ring)->write_at, 0);
    for (unsigned i = 0; i < RAW_DROP_SLOTS; i++) {
        atomic_init(&(*ring)->drops[i].decoder, 0);
        atomic_init(&(*ring)->drops[i].count, 0);
    }
    atomic_init(&(*ring)->untracked_drops, 0);
    return fd;
}

static pid_t start_media(struct stock *stock, const char *library, int fd) {
    char preload[PATH_MAX + 16], frames[80];
    snprintf(preload, sizeof preload, "LD_PRELOAD=%s", library);
    snprintf(frames, sizeof frames, RAW_FD_ENV "=%d", fd);
    char *argv[] = {TG_RAW_STREAM_RUNCON, stock->context, TG_RAW_STREAM_ENV,
                    preload, frames, TG_RAW_STREAM_MEDIA, NULL};

    pid_t parent = getpid();
    pid_t child = fork();
    if (child) return child;
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0 || getppid() != parent ||
        fcntl(fd, F_SETFD, 0) < 0) _exit(126);
    execve(argv[0], argv, stock->vars);
    _exit(127);
}

static void sleep_ms(unsigned ms) {
    struct timespec delay = {.tv_nsec = (long)ms * 1000000};
    while (nanosleep(&delay, &delay) < 0 && errno == EINTR) {}
}

/* DJI's own binder client acknowledges the work mode. The child is only
 * a control client; ending it never means ending the media server. */
static bool request_media_mode(unsigned mode, struct stream *stream, struct raw_ring *ring) {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) < 0) return false;
    pid_t pid = fork();
    if (pid == 0) {
        close(sockets[0]);
        for (int i = 0; i <= 2; i++) if (dup2(sockets[1], i) < 0) _exit(126);
        close(sockets[1]);
        execl(TG_RAW_STREAM_TEST_BINDER, TG_RAW_STREAM_TEST_BINDER, (char *)NULL);
        _exit(127);
    }
    close(sockets[1]);
    if (pid < 0) { close(sockets[0]); return false; }
    char cmd[] = "m\n0\n", expected[] = "wormode 0";
    cmd[2] = expected[8] = (char)('0' + mode);
    bool acknowledged = false, changed = false;
    if (send(sockets[0], cmd, sizeof cmd - 1, MSG_NOSIGNAL) == sizeof cmd - 1) {
        uint64_t exit_at = raw_time_us() + 1000000u;
        uint64_t deadline = raw_time_us() + MODE_MS * 1000u;
        char log[4096];
        size_t used = 0;
        bool exit_sent = false;
        while (raw_time_us() < deadline && !(acknowledged && changed)) {
            if (stream) stream_step(stream, ring);
            if (!exit_sent && raw_time_us() >= exit_at) {
                (void)send(sockets[0], "x\n", 2, MSG_NOSIGNAL);
                exit_sent = true;
            }
            struct pollfd p = {.fd = sockets[0], .events = POLLIN};
            if (poll(&p, 1, stream ? 1 : 50) <= 0) continue;
            ssize_t n = recv(sockets[0], log + used, sizeof log - used - 1, MSG_DONTWAIT);
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
            if (n <= 0) break;
            used += (size_t)n;
            log[used] = 0;
            acknowledged |= strstr(log, "cmd excute succeed") != NULL;
            changed |= strstr(log, expected) != NULL;
            if (used >= sizeof log / 2) {
                memmove(log, log + used - 128, 128);
                used = 128;
            }
        }
    }
    (void)send(sockets[0], "x\n", 2, MSG_NOSIGNAL);
    close(sockets[0]);
    for (unsigned i = 0; i < 10; i++) {
        if (waitpid(pid, NULL, WNOHANG) == pid) return acknowledged && changed;
        sleep_ms(25);
    }
    kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    return acknowledged && changed;
}

static bool decoder_closed(pid_t pid) {
    char exe[PATH_MAX], path[64];
    if (!proc_exe(pid, exe, sizeof exe) || strcmp(exe, TG_RAW_STREAM_MEDIA)) return false;
    snprintf(path, sizeof path, "/proc/%d/fd", pid);
    DIR *dir = opendir(path);
    if (!dir) return false;
    bool closed = true;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (entry->d_name[0] == '.') continue;
        char target[PATH_MAX];
        ssize_t n = readlinkat(dirfd(dir), entry->d_name, target, sizeof target - 1);
        if (n < 0 && errno == ENOENT) continue;
        if (n < 0) { closed = false; break; }
        target[n] = 0;
        if (!strcmp(target, "/dev/hantrodec")) { closed = false; break; }
    }
    closedir(dir);
    return closed;
}

/* The decoder driver panics when an active instance is torn down and a
 * replacement reserves it. DJI's IDLE mode releases the device first. */
static bool quiesce_media(pid_t pid) {
    if (!request_media_mode(0, NULL, NULL)) return false;
    uint64_t deadline = raw_time_us() + RELEASE_MS * 1000u, stable = 0;
    while (raw_time_us() < deadline) {
        uint64_t now = raw_time_us();
        if (!decoder_closed(pid)) stable = 0;
        else if (!stable) stable = now;
        else if (now - stable >= RELEASE_STABLE_MS * 1000u) return true;
        sleep_ms(50);
    }
    return false;
}

/* A mapped preload is visible before DJI registers its Binder service.
 * Give the new process time to start LIVEVIEW by itself. Actual captured
 * video is also proof that LIVEVIEW is working, so preserve its first IDR. */
static bool resume_media(pid_t pid, struct stream *stream, struct raw_ring *ring) {
    uint64_t now = raw_time_us();
    const uint64_t deadline = now + RESUME_MS * 1000u;
    uint64_t attempt = now + RESUME_GRACE_MS * 1000u;
    while (now < deadline) {
        char exe[PATH_MAX];
        if (!proc_exe(pid, exe, sizeof exe) || strcmp(exe, TG_RAW_STREAM_MEDIA)) return false;
        if (stream && stopping) return false;
        if (stream && stream_step(stream, ring) != UNKNOWN) return true;
        if (now >= attempt) {
            if (request_media_mode(1, stream, ring)) return true;
            attempt = raw_time_us() + 500000u;
        }
        sleep_ms(stream ? 1 : 50);
        now = raw_time_us();
    }
    return stream && stream_step(stream, ring) != UNKNOWN;
}

/* Clear our child before asking Android init to bring back the stock service. */
static void stop_media(pid_t child) {
    if (child <= 0 || waitpid(child, NULL, WNOHANG) != 0) return;
    kill(child, SIGTERM);
    uint64_t deadline = raw_time_us() + TERM_MS * 1000;
    while (raw_time_us() < deadline) {
        if (waitpid(child, NULL, WNOHANG) != 0) return;
        sleep_ms(25);
    }
    kill(child, SIGKILL);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
}

static int restore_stock(void) {
    uint64_t now = raw_time_us(), retry_at = now, stable_since = now;
    uint64_t deadline = now + RESTORE_MS * 1000;
    int last = 0;
    bool requested = false;
    do {
        if (!requested && now >= retry_at) {
            requested = __system_property_set(TG_RAW_STREAM_MEDIA_PROP, "1") == 0;
            retry_at = now + 500000;
        }
        int pid = requested ? media_pid() : 0;
        if (pid != last) stable_since = raw_time_us();
        last = pid;
        if (pid > 0 && raw_time_us() - stable_since >= 250000) return pid;
        sleep_ms(50);
        now = raw_time_us();
    } while (now < deadline);
    return 0;
}

int main(void) {
    const struct sigaction sa = {.sa_handler = stop};
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);

    const char *run = getenv("TG_RUN_DIR");
    char pid_path[PATH_MAX], library[PATH_MAX];
    if (!run || *run != '/' ||
        snprintf(status_path, sizeof status_path, "%s/" TG_HOME_STATUS, run) >= (int)sizeof status_path ||
        snprintf(pid_path, sizeof pid_path, "%s/stream.pid", run) >= (int)sizeof pid_path) return 1;
    int lock = toggle_lock(run);
    if (lock < 0) return lock == -2 ? 0 : 1;

    struct stock stock;
    struct raw_ring *ring;
    struct stream *stream = NULL;
    int ring_fd = -1;
    pid_t child = -1;
    bool restore = false;
    bool restore_pending = false;
    bool media_restarted = false;
    bool stock_idle = false;
    const char *error = NULL;
    char ip[16], self[160], endpoint[40];
    bool fix_hevc;
    enum stream_format format = load_settings(ip, &fix_hevc);
    snprintf(endpoint, sizeof endpoint, "%s:%d / %s", ip, TG_RAW_STREAM_PORT,
             format == STREAM_ANNEXB ? TG_TR_FMT("USB Annex B", "USB Annex B（裸流）") : "MPEG-TS");

    int stock_pid = 0;
    if (!firmware_ok()) error = "Requires Goggles 3 firmware 01.00.1600";
    else if (geteuid() || !permissive()) error = "Requires a permissive Tinkerglass session";
    else {
        stock_pid = media_pid();
        if (!stock_pid) {
            show("blue", "Starting", "Restoring DJI media", true);
            stock_pid = restore_stock();
        }
        if (stock_pid <= 0 || !read_stock(stock_pid, &stock)) error = "Stock media service unavailable";
        else if (!library_path(library)) error = "Missing media tap";
    }
    if (error || stopping) goto cleanup;

    if (!(stream = stream_open(ip, fix_hevc, format))) {
        if (format == STREAM_ANNEXB && errno == EADDRNOTAVAIL)
            error = "Enable USB RNDIS for Annex B";
        else error = "Check stream address and TCP port 9100";
    }
    else if ((ring_fd = make_ring(&ring)) < 0) error = "Cannot allocate capture queue";
    else if (!stopping &&
             (tg_status_self(self, sizeof self) < 0 || tg_status_store(pid_path, self) < 0))
        error = "Cannot publish mod state";
    if (error || stopping) goto cleanup;
    char log_path[PATH_MAX];
    int log_len = snprintf(log_path, sizeof log_path, "%s/stream.log", run);
    if (log_len > 0 && log_len < (int)sizeof log_path)
        stream_set_log(stream, log_path);

    show("blue", "Starting", "Releasing DJI video decoder", true);
    if (!quiesce_media(stock_pid)) {
        (void)resume_media(stock_pid, NULL, NULL);
        error = "DJI video decoder is busy. Broadcast was not started.";
        goto cleanup;
    }
    stock_idle = true;
    if (stopping) goto cleanup;
    show("blue", "Starting", "Restarting DJI media", true);
    restore = true;
    if (__system_property_set(TG_RAW_STREAM_MEDIA_PROP, "0") < 0) {
        error = "Cannot stop stock media";
        goto cleanup;
    }
    media_restarted = true;
    int left = stock_pid;
    for (unsigned t = 0; !stopping && t < START_MS; t += 50) {
        left = media_pid();
        if (left <= 0) break;
        usleep(50000);
    }
    if (stopping) goto cleanup;
    if (left != 0) {
        error = "Stock media did not stop";
        goto cleanup;
    }

    child = start_media(&stock, library, ring_fd);
    if (child < 0) {
        error = "Cannot start tapped DJI media";
        goto cleanup;
    }
    bool loaded = false;
    for (unsigned t = 0; !stopping && t < START_MS; t += 50) {
        if (waitpid(child, NULL, WNOHANG) != 0) break;
        stream_step(stream, ring);
        if (media_has_library(child, library)) {
            loaded = true;
            break;
        }
        usleep(50000);
    }
    if (stopping) goto cleanup;
    if (!loaded) {
        error = "DJI media did not load the tap";
        goto cleanup;
    }
    if (!resume_media(child, stream, ring)) {
        error = "Cannot resume DJI live video";
        goto cleanup;
    }

    enum codec last = UNKNOWN;
    show("blue", "Waiting for drone video", endpoint, true);
    while (!stopping) {
        if (waitpid(child, NULL, WNOHANG) != 0) {
            error = "DJI media process exited";
            break;
        }
        enum codec current = stream_step(stream, ring);
        if (current != last) {
            show(current == UNKNOWN ? "blue" : "green",
                 current == AVC ? "Broadcasting H.264" :
                 current == HEVC ? "Broadcasting H.265" : "Waiting for drone video", endpoint, true);
            last = current;
        }
        usleep(4000);
    }

cleanup:
    if (stock_idle && !media_restarted) (void)resume_media(stock_pid, NULL, NULL);
    /* A toggle must never tear down a still-open decoder. On refusal,
     * leave the existing media running and allow another deliberate stop.
     * An external supervisor may still forcibly terminate this launcher. */
    while (child > 0 && waitpid(child, NULL, WNOHANG) == 0 && !quiesce_media(child)) {
        (void)request_media_mode(1, stream, ring);
        show("amber", "Stop refused", "DJI decoder is busy. Retry on the ground.", true);
        stopping = 0;
        while (!stopping && waitpid(child, NULL, WNOHANG) == 0) {
            stream_step(stream, ring);
            sleep_ms(10);
        }
    }
    stream_close(stream);
    stop_media(child);
    if (restore) {
        int restored = restore_stock();
        restore_pending = !restored;
        if (!restore_pending && !resume_media(restored, NULL, NULL))
            error = "DJI media returned but live video was not confirmed";
    }
    if (restore_pending) error = "Stock media did not return in time. Retry Broadcast on the ground.";
    if (ring_fd >= 0) {
        munmap(ring, sizeof(*ring));
        close(ring_fd);
    }
    unlink(pid_path);
    if (!error && media_restarted &&
        refresh_wide_display(TG_PATH_CONFIG "/" TG_RAW_STREAM_REAL_VIEW_CONFIG, getenv("TG_RUN_ROOT")) < 0)
        error = "Cannot refresh Real View. Restart the goggles.";
    if (restore_pending) show("amber", "Waiting for DJI media", error, false);
    else if (error) show("red", "Broadcast unavailable", error, false);
    else unlink(status_path);
    close(lock);
    return error ? 1 : 0;
}
