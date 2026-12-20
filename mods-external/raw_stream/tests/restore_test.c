/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define main launcher_main
#include "../launcher.c"
#undef main

#include <assert.h>
#include <sys/time.h>

static pid_t stock_child;
static unsigned requests;

int __system_property_get(const char *name, char *value) {
    (void)name;
    (void)value;
    return 0;
}

int __system_property_set(const char *name, const char *value) {
    assert(strcmp(name, TG_RAW_STREAM_MEDIA_PROP) == 0 && strcmp(value, "1") == 0);
    if (++requests == 1) return -1;

    stock_child = fork();
    assert(stock_child >= 0);
    if (!stock_child) {
        for (unsigned i = 0; i < 3; i++) sleep_ms(900);
        execl(TG_RAW_STREAM_MEDIA, "sleep", "30", (char *)NULL);
        _exit(127);
    }
    return 0;
}

int main(void) {
    assert(media_pid() == 0);
    assert(request_media_mode(0, NULL, NULL));
    assert(request_media_mode(1, NULL, NULL));
    assert(setenv("TG_TEST_BAD_MODE", "1", 1) == 0);
    assert(!request_media_mode(0, NULL, NULL));
    assert(unsetenv("TG_TEST_BAD_MODE") == 0);
    const struct sigaction sa = {.sa_handler = stop};
    assert(sigaction(SIGALRM, &sa, NULL) == 0);
    const struct itimerval timer = {.it_interval.tv_usec = 10000, .it_value.tv_usec = 10000};
    assert(setitimer(ITIMER_REAL, &timer, NULL) == 0);
    const uint64_t started = raw_time_us();
    int restored = restore_stock();
    const uint64_t elapsed = raw_time_us() - started;
    const struct itimerval off = {0};
    assert(setitimer(ITIMER_REAL, &off, NULL) == 0);
    assert(quiesce_media(restored));
    char retry[] = "binder-retry-XXXXXX";
    int retry_fd = mkstemp(retry);
    assert(retry_fd >= 0);
    close(retry_fd);
    assert(unlink(retry) == 0);
    assert(setenv("TG_TEST_RETRY_FILE", retry, 1) == 0);
    assert(resume_media(restored, NULL, NULL));
    assert(unsetenv("TG_TEST_RETRY_FILE") == 0);
    assert(unlink(retry) == 0);
    stop_media(stock_child);

    assert(requests == 2 && restored == stock_child);
    assert(elapsed >= 3400000 && elapsed < RESTORE_MS * 1000u + 100000u);
}
