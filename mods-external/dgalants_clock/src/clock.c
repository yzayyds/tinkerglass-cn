// SPDX-License-Identifier: AGPL-3.0-or-later
/* clock set --epoch=S[.mmm] --offset=MINUTES | clock ntp, each with an optional --id=ID. Sets the goggles'
 * clock through dji_sys's sys_event_set_date (README.md), prints key=value lines and writes them to
 * result in the mod's run folder, and keeps the last outcome in home there. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#include "tg_dgalants_clock_contract.h"
#include "tg_status.h"
#include "../../../device/lib/ui/zh_cn_lookup.h"

#define ERR_MAX 256
/* Measured on Goggles 3: the call's route is the agent's channel, and Analog stops the agent while it runs. */
#define AGENT_STOPPED "DJI's 2.4 GHz service carries this call and is stopped; Analog stops it while analog is on."

static unsigned short ntp_port = TG_NTP_PORT; /* the test points it at a silent local server */
static volatile sig_atomic_t stop_sig;

static void on_stop(int sig) {
    stop_sig = sig;
}

#ifdef TG_CLOCK_HOST_TEST
#define DUSS_PATH(env, def) (getenv(env) ? getenv(env) : (def))
#else
#define DUSS_PATH(env, def) (def)
#endif

static int fail(char *err, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int fail(char *err, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, ERR_MAX, tg_zh_lookup(fmt), ap);
    va_end(ap);
    return -1;
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* The goggles keep whole hours only (measured: README.md). */
static long long whole_hours(long long minutes) {
    return minutes / 60 * 60;
}

static void format_time(long long epoch, long long offset, char *out, size_t n) {
    time_t t = (time_t)(epoch + offset * 60);
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(out, n, "%04d-%02d-%02d %02d:%02d:%02d GMT%+d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(offset / 60));
}

/* sys_event_set_date's payload: year (LE16), month, day, hour, minute, second, offset in minutes (LE16), all local. */
static int payload(long long epoch, long long offset, uint8_t out[9], char *err) {
    if (offset < -TG_TIME_OFFSET_LIMIT_MINUTES || offset > TG_TIME_OFFSET_LIMIT_MINUTES)
        return fail(err, "UTC offset must be within %d minutes of UTC", TG_TIME_OFFSET_LIMIT_MINUTES);
    time_t t = (time_t)(epoch + offset * 60);
    struct tm tm;
    if (t < 0 || !gmtime_r(&t, &tm)) return fail(err, "time is before 1970 or out of range");
    int year = tm.tm_year + 1900;
    if (year > TG_TIME_YEAR_MAX) return fail(err, "year %d is after %d", year, TG_TIME_YEAR_MAX);
    out[0] = (uint8_t)year;
    out[1] = (uint8_t)(year >> 8);
    out[2] = (uint8_t)(tm.tm_mon + 1);
    out[3] = (uint8_t)tm.tm_mday;
    out[4] = (uint8_t)tm.tm_hour;
    out[5] = (uint8_t)tm.tm_min;
    out[6] = (uint8_t)tm.tm_sec;
    out[7] = (uint8_t)offset;
    out[8] = (uint8_t)(offset >> 8);
    return 0;
}

/* duss_shell prints "resp_len 1, resp_data:\n<result byte> \nfailed count: 0/1" for a call that was answered. */
static int duss_result(const char *text, char *err) {
    const char *len = strstr(text, "resp_len"), *data = strstr(text, "resp_data:");
    int n = 0, result = 0;
    if (!strstr(text, "failed count: 0/")) return fail(err, "the date service call did not complete");
    if (!len || !data || sscanf(len, "resp_len %d", &n) != 1 || n != 1 || sscanf(data, "resp_data: %x", &result) != 1)
        return fail(err, "the date service gave no readable answer");
    if (result) return fail(err, "sys_event_set_date returned result %d", result);
    return 0;
}

/* Runs argv with stdout and stderr in out: its exit status, or -1 with err set after a timeout, a stop signal, a
 * crash or a failed spawn. The child gets its own process group, so a kill takes anything it started too. */
static int run(const char *const argv[], char *out, size_t n, char *err) {
    int fd[2];
    out[0] = 0;
    if (stop_sig) return fail(err, "stopped by signal %d", (int)stop_sig);
    if (pipe2(fd, O_CLOEXEC) < 0) return fail(err, "pipe: %s", strerror(errno));
    pid_t pid = fork();
    if (pid < 0) {
        close(fd[0]);
        close(fd[1]);
        return fail(err, "fork: %s", strerror(errno));
    }
    sigset_t none;
    sigemptyset(&none);
    if (pid == 0) {
        setpgid(0, 0);
        sigprocmask(SIG_SETMASK, &none, NULL);
        dup2(fd[1], STDOUT_FILENO);
        dup2(fd[1], STDERR_FILENO);
        execv(argv[0], (char *const *)argv);
        dprintf(STDERR_FILENO, "%s: %s", argv[0], strerror(errno));
        _exit(127);
    }
    setpgid(pid, pid);
    close(fd[1]);
    size_t used = 0;
    int eof = 0;
    long long end = now_ms() + TG_DUSS_TIMEOUT_MS;
    struct pollfd p = { .fd = fd[0], .events = POLLIN };
    while (!eof && !stop_sig && used < n - 1) {
        long long left = end - now_ms();
        if (left <= 0) break;
        struct timespec ts = { left / 1000, left % 1000 * 1000000 };
        if (ppoll(&p, 1, &ts, &none) <= 0) continue;
        ssize_t k = read(fd[0], out + used, n - 1 - used);
        if (k <= 0) eof = 1;
        else used += (size_t)k;
    }
    out[used] = 0;
    close(fd[0]);
    if (!eof) kill(-pid, SIGKILL);
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (!eof && stop_sig) return fail(err, "stopped by signal %d before %s finished", (int)stop_sig, argv[0]);
    if (!eof) return fail(err, "%s timed out after %d ms", argv[0], TG_DUSS_TIMEOUT_MS);
    if (!WIFEXITED(st)) return fail(err, "%s was ended by signal %d", argv[0], WTERMSIG(st));
    return WEXITSTATUS(st);
}

/* Waits ms, or less when a stop signal arrives: -1 then. */
static int pause_ms(long long ms) {
    sigset_t none;
    sigemptyset(&none);
    for (long long end = now_ms() + ms; !stop_sig && now_ms() < end;) {
        long long left = end - now_ms();
        struct timespec ts = { left / 1000, left % 1000 * 1000000 };
        ppoll(NULL, 0, &ts, &none);
    }
    return stop_sig ? -1 : 0;
}

/* "stopped" in the init property of DJI's 2.4 GHz agent, whose channel the call goes through. */
static int agent_stopped(void) {
#ifdef TG_CLOCK_HOST_TEST
    const char *v = getenv("TG_CLOCK_AGENT_STATE");
    return v && !strcmp(v, TG_DUSS_AGENT_STOPPED);
#elif defined(__ANDROID__)
    char v[PROP_VALUE_MAX] = "";
    return __system_property_get(TG_DUSS_AGENT_PROP, v) > 0 && !strcmp(v, TG_DUSS_AGENT_STOPPED);
#else
    return 0;
#endif
}

/* duss_shell's config routes the call to dji_sys through the host in TG_DUSS_TARGET_HOST. The payload is the time
 * when msg_send starts: epoch_ms was right at since_ms (monotonic), and the send waits for a whole second of it,
 * TG_DUSS_SEND_LEAD_MS early for the time msg_send takes to reach dji_sys. *sent is the second that was sent. */
static int send_date(const char *shell, long long epoch_ms, long long since_ms, long long offset, long long *sent,
                     char *err) {
    char out[4096], data[32] = "data=0x";
    uint8_t pl[9];
    const char *config[] = { shell, "config", TG_DUSS_CONFIG_ID, TG_DUSS_CONFIG_MID, TG_DUSS_TARGET_HOST,
                             TG_DUSS_SELF_SERVICE, TG_DUSS_SELF_ROLE, NULL };
    int rc = run(config, out, sizeof out, err);
    if (rc < 0) return -1;
    if (rc) return fail(err, "cannot configure duss_shell (status %d): %.*s", rc, (int)strcspn(out, "\r\n"), out);
    const long long at = epoch_ms + now_ms() - since_ms + TG_DUSS_SEND_LEAD_MS;
    const long long wait = (1000 - at % 1000) % 1000;
    if (pause_ms(wait) < 0) return fail(err, "stopped by signal %d", (int)stop_sig);
    *sent = (at + wait) / 1000;
    if (payload(*sent, offset, pl, err) < 0) return -1;
    for (int i = 0; i < 9; i++) snprintf(data + 7 + 2 * i, 3, "%02x", pl[i]);
    const char *send[] = { shell, TG_DUSS_MSG_CONFIG_ID, "msg_send", "host_id=" TG_DUSS_REMOTE_HOST,
                           "cmd_set=" TG_DUSS_CMD_SET, "cmd_id=" TG_DUSS_SET_DATE_ID, data, NULL };
    rc = run(send, out, sizeof out, err);
    if (rc < 0) {
        /* measured: dji_sys applied a set whose msg_send was killed by a stop */
        char why[ERR_MAX];
        snprintf(why, sizeof why, "%s", err);
        return fail(err, "%s; the clock may have been set", why);
    }
    if (rc && (strstr(out, "host no response") || strstr(out, "Connection refused"))) {
        if (agent_stopped())
            return fail(err, "the goggles' date service did not answer; the clock was not set. %s", AGENT_STOPPED);
        return fail(err, "the goggles' date service did not answer; the clock was not set");
    }
    if (rc) return fail(err, "duss_shell msg_send failed (status %d): %.*s", rc, (int)strcspn(out, "\r\n"), out);
    return duss_result(out, err);
}

static int is_flock(const char *name) {
    size_t n = strlen(name), suffix = sizeof TG_DUSS_FLOCK_SUFFIX - 1;
    return !strncmp(name, TG_DUSS_FLOCK_PREFIX, sizeof TG_DUSS_FLOCK_PREFIX - 1) && n >= suffix &&
           !strcmp(name + n - suffix, TG_DUSS_FLOCK_SUFFIX);
}

/* The flock files in dir as "/a/b/"; 0 when they do not fit in names. */
static int list_flocks(const char *dir, char *names, size_t n) {
    DIR *d = opendir(dir);
    size_t used = (size_t)snprintf(names, n, "/");
    if (!d) return 1;
    for (struct dirent *e; used < n && (e = readdir(d));)
        if (is_flock(e->d_name)) used += (size_t)snprintf(names + used, n - used, "%s/", e->d_name);
    closedir(d);
    return used < n;
}

/* duss_shell leaves flock files behind: remove those that were not there before. By name, because the set moves
 * the clock their mtimes are in. */
static void drop_new_flocks(const char *dir, const char *before) {
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        char key[sizeof e->d_name + 2];
        snprintf(key, sizeof key, "/%s/", e->d_name);
        if (is_flock(e->d_name) && !strstr(before, key)) unlinkat(dirfd(d), e->d_name, 0);
    }
    closedir(d);
}

/* duss_shell config overwrites the shared config: set the date through a temporary one and put the old one back. */
static int set_date(long long epoch_ms, long long since_ms, long long offset, long long *sent, char *err) {
    const char *conf = DUSS_PATH("TG_CLOCK_DUSS_CONFIG", TG_DUSS_CONFIG);
    const char *tmp = DUSS_PATH("TG_CLOCK_DUSS_TMP", TG_DUSS_TMP_DIR);
    char saved[TG_DUSS_CONFIG_MAX_BYTES + 1], before[1024];
    struct stat st;
    int had = stat(conf, &st) == 0;
    if (had && (st.st_size > TG_DUSS_CONFIG_MAX_BYTES || tg_status_read(conf, saved, sizeof saved) < 0))
        return fail(err, "cannot read %s", conf);
    int listed = list_flocks(tmp, before, sizeof before);
    int rc = send_date(DUSS_PATH("TG_CLOCK_DUSS_SHELL", TG_DUSS_SHELL), epoch_ms, since_ms, offset, sent, err);
    if (!had) {
        unlink(conf);
    } else {
        int fd = open(conf, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, st.st_mode & 0777);
        int ok = fd >= 0 && write(fd, saved, (size_t)st.st_size) == st.st_size && fchmod(fd, st.st_mode & 0777) == 0;
        if (fd >= 0) close(fd);
        if (!ok && rc == 0) rc = fail(err, "the clock was set but %s could not be restored: %s", conf, strerror(errno));
    }
    if (listed) drop_new_flocks(tmp, before);
    return rc;
}

static long long wall_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* DJI applies the date asynchronously, so poll the system clock until it agrees. epoch_ms was right at since_ms
 * (monotonic): duss_shell takes seconds, so the expected time moves on with it. */
static int verify(long long epoch_ms, long long since_ms, long long offset, char *err) {
    long long now = 0;
    for (int i = 0; i < TG_DUSS_READBACK_TRIES; i++) {
        if (i) usleep(TG_DUSS_READBACK_POLL_MS * 1000);
        now = wall_ms();
        if (llabs(now - (epoch_ms + now_ms() - since_ms)) <= TG_DUSS_TOLERANCE_S * 1000) return 0;
    }
    char shown[48];
    format_time(now / 1000, offset, shown, sizeof shown);
    return fail(err, "the goggles accepted the time, but their clock shows %s", shown);
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* SNTP client request (version 3); the transmit time is echoed back, which ties the reply to it. */
static void ntp_request(uint8_t req[48]) {
    uint32_t t = (uint32_t)(time(NULL) + TG_NTP_UNIX_OFFSET);
    memset(req, 0, 48);
    req[0] = 3 << 3 | 3;
    for (int i = 0; i < 4; i++) req[40 + i] = (uint8_t)(t >> (24 - 8 * i));
}

static int ntp_reply(const uint8_t req[48], const uint8_t *r, ssize_t n, long long *epoch_ms, char *err) {
    if (n < 48 || (r[0] & 7) != 4) return fail(err, "not an NTP server reply");
    if (r[1] < 1 || r[1] > TG_NTP_STRATUM_MAX) return fail(err, "the NTP server is not synchronised (stratum %d)", r[1]);
    if (memcmp(r + 24, req + 40, 8)) return fail(err, "the NTP reply does not match the request");
    long long sec = be32(r + 40);
    if (!sec) return fail(err, "the NTP reply has no time");
    /* NTP seconds are 32 bits since 1900 and wrap in 2036: small values are after the wrap. */
    if (sec < TG_NTP_UNIX_OFFSET) sec += 1LL << 32;
    *epoch_ms = (sec - TG_NTP_UNIX_OFFSET) * 1000 + (((long long)be32(r + 44) * 1000) >> 32);
    return 0;
}

static int ntp_connect(const char *host, char *err) {
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *ai;
    int gai = getaddrinfo(host, NULL, &hints, &ai);
    if (gai) return fail(err, "cannot resolve %s: %s", host, gai_strerror(gai));
    ((struct sockaddr_in *)ai->ai_addr)->sin_port = htons(ntp_port);
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
        close(fd);
        fd = -1;
    }
    freeaddrinfo(ai);
    return fd < 0 ? fail(err, "cannot reach %s: %s", host, strerror(errno)) : fd;
}

static int ntp_query(const char *host, long long *epoch_ms, char *err) {
    uint8_t req[48], resp[128];
    int fd = ntp_connect(host, err);
    if (fd < 0) return -1;
    struct pollfd p = { .fd = fd, .events = POLLIN };
    ntp_request(req);
    int ready = send(fd, req, sizeof req, 0) == sizeof req ? poll(&p, 1, TG_NTP_TIMEOUT_MS) : -1;
    if (ready == 0) errno = ETIMEDOUT;
    ssize_t n = ready > 0 ? recv(fd, resp, sizeof resp, 0) : -1;
    int saved = errno;
    close(fd);
    if (n < 0) return fail(err, "no NTP reply from %s: %s", host, strerror(saved));
    return ntp_reply(req, resp, n, epoch_ms, err);
}

/* ntp_server from this mod's settings file, else the default. */
static void ntp_server(char *out, size_t n) {
    const char *env = getenv("TG_CONFIG_FILE");
    char path[256], text[4096], *save;
    snprintf(path, sizeof path, "%s", env && *env ? env : TG_PATH_CONFIG "/" TG_CLOCK_ID ".conf");
    snprintf(out, n, "%s", TG_NTP_SERVER_DEFAULT);
    if (tg_status_read(path, text, sizeof text) < 0) return;
    for (char *l = strtok_r(text, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
        if (!strncmp(l, "ntp_server=", 11)) {
            snprintf(out, n, "%.*s", (int)strcspn(l + 11, "\r"), l + 11);
            return;
        }
}

/* *sent: the second that went to dji_sys, else the asked one. */
static int sync_clock(int ntp, long long epoch_ms, long long *offset, long long *sent, char *err) {
    uint8_t pl[9];
    *sent = epoch_ms / 1000;
    if (ntp) {
        char host[128];
        ntp_server(host, sizeof host);
        if (!*host) return fail(err, "the NTP server setting is empty");
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        *offset = tm.tm_gmtoff / 60;
        if (ntp_query(host, &epoch_ms, err) < 0) return -1;
        *sent = epoch_ms / 1000;
    }
    const long long since_ms = now_ms();
    *offset = whole_hours(*offset);
    if (payload(*sent, *offset, pl, err) < 0 || set_date(epoch_ms, since_ms, *offset, sent, err) < 0) return -1;
    return verify(epoch_ms, since_ms, *offset, err);
}

static void store(const char *name, const char *text) {
    const char *dir = getenv("TG_RUN_DIR");
    char path[384];
    if (dir && snprintf(path, sizeof path, "%s/%s", dir, name) < (int)sizeof path) tg_status_store(path, text);
}

static void plain(char *s) {
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || *s == 0x7f) *s = ' ';
}

static int number(const char *s, long long *out) {
    char *end;
    errno = 0;
    *out = strtoll(s, &end, 10);
    return *s && !*end && !errno;
}

/* SECONDS or SECONDS.FRACTION, as milliseconds. */
static int epoch_ms_of(const char *s, long long *ms) {
    char whole[24], frac[4] = "000";
    size_t n = strcspn(s, "."), f = s[n] ? strlen(s + n + 1) : 0;
    long long sec, part;
    if (n >= sizeof whole || (s[n] && (f < 1 || f > 3 || strspn(s + n + 1, "0123456789") != f))) return 0;
    snprintf(whole, sizeof whole, "%.*s", (int)n, s);
    if (f) memcpy(frac, s + n + 1, f);
    if (!number(whole, &sec) || !number(frac, &part) || sec < 0 || sec > LLONG_MAX / 1000 - 1) return 0;
    *ms = sec * 1000 + part;
    return 1;
}

#ifndef CLOCK_TEST
int main(int argc, char **argv) {
    char id[64] = "", err[ERR_MAX] = "", text[512], pid[24];
    long long epoch_ms = 0, epoch = 0, offset = 0;
    int ntp = argc > 1 && !strcmp(argv[1], "ntp"), set = argc > 1 && !strcmp(argv[1], "set"), have = 0;
    int usage = !ntp && !set;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (!strncmp(a, "--id=", 5)) snprintf(id, sizeof id, "%s", a + 5);
        else if (set && !strncmp(a, "--epoch=", 8)) have |= epoch_ms_of(a + 8, &epoch_ms);
        else if (set && !strncmp(a, "--offset=", 9)) have |= number(a + 9, &offset) << 1;
        else usage = 1;
    }
    if (usage || (set && have != 3)) {
        fputs("usage: clock set --epoch=SECONDS[.MILLISECONDS] --offset=MINUTES | clock ntp\n", stderr);
        return 1;
    }

    /* tgd stops apps with SIGTERM, then SIGKILL 3 s later. These arrive only in run()'s wait, which then kills
     * duss_shell, or in the wait before msg_send, so set_date() still restores the shared config. */
    struct sigaction sa = { .sa_handler = on_stop };
    sigset_t stops;
    sigemptyset(&stops);
    sigaddset(&stops, SIGTERM);
    sigaddset(&stops, SIGINT);
    sigaddset(&stops, SIGHUP);
    sigprocmask(SIG_BLOCK, &stops, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    const char *dir = getenv("TG_RUN_DIR");
    char lock[384];
    snprintf(pid, sizeof pid, "%d\n", (int)getpid());
    store(TG_FILE_APP_READY, pid);
    int lock_fd = -1;
    if (dir && snprintf(lock, sizeof lock, "%s/%s", dir, TG_CLOCK_LOCK_FILE) < (int)sizeof lock)
        lock_fd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    while (lock_fd >= 0 && flock(lock_fd, LOCK_EX) < 0 && errno == EINTR) {}

    int ok = sync_clock(ntp, epoch_ms, &offset, &epoch, err) == 0;
    plain(id);
    plain(err);
    snprintf(text, sizeof text, "id=%s\nok=%d\nepoch=%lld\noffset_minutes=%lld\nerror=%s\n", id, ok, epoch, offset, err);
    fputs(text, stdout);
    store(TG_CLOCK_RESULT_FILE, text);

    if (ok) {
        char shown[48];
        format_time(epoch, offset, shown, sizeof shown);
        snprintf(text, sizeof text, "tone=green\nvalue=%s\ndetail=%s\nshort=Synced\n", ntp ? "NTP synced" : "Clock set", shown);
    } else {
        /* Home has room for the reason alone */
        const char *why = strstr(err, AGENT_STOPPED) ? AGENT_STOPPED : err;
        snprintf(text, sizeof text, "tone=red\nvalue=Failed\ndetail=%.*s\nshort=Error\n", TG_STATUS_TEXT - 1, why);
    }
    store(TG_CLOCK_HOME_FILE, text);

    /* core.link looks for a running pid in the run folder's ready file: stay alive long enough to be seen. */
    if (dir) usleep(TG_CLOCK_READY_HOLD_MS * 1000);
    return !ok;
}
#endif
