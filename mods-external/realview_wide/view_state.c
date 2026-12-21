/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/eventfd.h>

#include "tg.h"
#include "tg_realview_wide_contract.h"
#include "tg_status.h"
#include "view_state.h"

static atomic_int signal_fd = -1;
/* VstManager reports state 1 while Real View is open and type 1 for virtual liveview. */
static atomic_int view_state;
static atomic_int view_type;
static char state_path[304];
static _Atomic(const tg_host *) log_host;

static void notify_display(void) {
    int fd = atomic_load_explicit(&signal_fd, memory_order_acquire);
    if (fd >= 0) {
        int saved = errno;
        uint64_t event = 1;
        (void)!write(fd, &event, sizeof event);
        errno = saved;
    }
}

static void *publish_view(void *arg) {
    int fd = *(int *)arg;
    struct pollfd signal = {.fd = fd, .events = POLLIN};
    enum rvw_view last = RVW_OFF;
    while (true) {
        int rc = poll(&signal, 1, -1);
        if (rc < 0 && errno == EINTR) continue;
        if (rc != 1 || !(signal.revents & POLLIN)) break;
        uint64_t ready;
        if (read(fd, &ready, sizeof ready) != sizeof ready) continue;

        int state = atomic_load_explicit(&view_state, memory_order_acquire);
        int type = atomic_load_explicit(&view_type, memory_order_acquire);
        enum rvw_view view = state != 1 ? RVW_OFF : type == 1 ? RVW_FULL : RVW_PIP;
        if (view == last) continue;
        char text[160];
        int n = tg_status_self(text, sizeof text);
        if (n < 0 || (size_t)n >= sizeof text) continue;
        snprintf(text + n, sizeof text - (size_t)n, "value=%s\n",
                 view == RVW_FULL ? "full" : view == RVW_PIP ? "pip" : "off");
        if (tg_status_store(state_path, text) == 0) last = view;
    }
    return NULL;
}

int rvw_view_start(const tg_host *host) {
    char run[256], text[160];
    atomic_store_explicit(&log_host, host, memory_order_release);
    if (host->path(TG_PATH_KIND_RUN, NULL, run, sizeof run) <= 0 ||
        snprintf(state_path, sizeof state_path, "%s/" TG_REALVIEW_WIDE_VIEW_STATE_FILE, run) >=
            (int)sizeof state_path)
        return -1;
    int n = tg_status_self(text, sizeof text);
    if (n < 0 || (size_t)n >= sizeof text) return -1;
    snprintf(text + n, sizeof text - (size_t)n, "value=off\n");
    if (tg_status_store(state_path, text) < 0) return -1;
    static int fd;
    fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) return -1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, publish_view, &fd) != 0) {
        close(fd);
        return -1;
    }
    pthread_detach(thread);
    atomic_store_explicit(&signal_fd, fd, memory_order_release);
    notify_display();
    return 0;
}

#define EXPORT __attribute__((visibility("default")))

/* The hook still runs without the UI's own function, but that call is then dropped: say so once. */
static void report_missing(const char *sym, atomic_bool *reported) {
    const tg_host *host = atomic_load_explicit(&log_host, memory_order_acquire);
    if (!host || atomic_exchange_explicit(reported, true, memory_order_relaxed)) return;
    int saved = errno;
    TG_LOG(host, TG_ERROR, "%s not found in the UI, its calls are dropped", sym);
    errno = saved;
}

EXPORT long _ZN10VstManager16pushVstStateToEWE20LIVEVIEW_VST_STATE_t19VST_SWITCH_RESULT_E(void *self, int state, int result) {
    static _Atomic(long (*)(void *, int, int)) target;
    static atomic_bool reported;
    long (*next)(void *, int, int) = atomic_load_explicit(&target, memory_order_acquire);
    if (!next) {
        next = (long (*)(void *, int, int))dlsym(RTLD_NEXT, __func__);
        if (next) atomic_store_explicit(&target, next, memory_order_release);
        else report_missing(__func__, &reported);
    }
    if (atomic_load_explicit(&signal_fd, memory_order_relaxed) >= 0 &&
        atomic_exchange_explicit(&view_state, state, memory_order_acq_rel) != state)
        notify_display();
    return next ? next(self, state, result) : 0;
}

EXPORT long _ZN10VstManager15pushVstTypeToEWE19LIVEVIEW_VST_TYPE_t(void *self, int type) {
    static _Atomic(long (*)(void *, int)) target;
    static atomic_bool reported;
    long (*next)(void *, int) = atomic_load_explicit(&target, memory_order_acquire);
    if (!next) {
        next = (long (*)(void *, int))dlsym(RTLD_NEXT, __func__);
        if (next) atomic_store_explicit(&target, next, memory_order_release);
        else report_missing(__func__, &reported);
    }
    if (atomic_load_explicit(&signal_fd, memory_order_relaxed) >= 0 &&
        atomic_exchange_explicit(&view_type, type, memory_order_acq_rel) != type)
        notify_display();
    return next ? next(self, type) : 0;
}
