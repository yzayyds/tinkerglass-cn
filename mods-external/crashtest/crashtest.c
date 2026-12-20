/*
 * crashtest — misbehaves on purpose, to prove the fallbacks on hardware
 * (docs/safety.md). Experimental: never in release bundles.
 *
 * Setting "mode" (config/crashtest.conf):
 *   none   do nothing (default)
 *   init   crash inside tg_mod_init      → suspect named via breadcrumb, stock UI
 *   fail   return an error from init     → start reported unhealthy, stock UI
 *   later  crash 60 s after start        → after the health check: respawn, then crash loop → stock UI
 *   hang   block the UI's main thread in init → no health report → stock UI after 35 s
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include "tg.h"

TG_MOD("crashtest");

static void *later(void *arg) {
    (void)arg;
    sleep(60);
    raise(SIGSEGV);
    return NULL;
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *h) {
    char mode[16] = "none";
    h->cfg_get(NULL, "mode", mode, sizeof mode);
    TG_LOG(h, TG_WARN, "crashtest mode=%s", mode);
    if (!strcmp(mode, "init")) raise(SIGSEGV);
    if (!strcmp(mode, "fail")) return -1;
    if (!strcmp(mode, "hang")) for (;;) pause();
    if (!strcmp(mode, "later")) {
        pthread_t t;
        pthread_create(&t, NULL, later, NULL);
        pthread_detach(t);
    }
    return 0;
}
