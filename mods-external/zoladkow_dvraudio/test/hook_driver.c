/* Runs the hook (ui/hook.c) as the loader does and plays DJI's events: "S <id> <status>", "T <id> <ms>" per line.
 * At the end: what DJI's own functions got, and how often the idle manager was made busy and let go. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "tg.h"

extern int dji_states, dji_times;
void dji_state(int id, int status);
void dji_time(int id, long ms);
static int busy, left, state;
int DuPowerManagementgIdleManager, __vmt_DuPowerManagementIdleManager;
void *EwGetAutoObject(void *a, void *b) { (void)b; return a; }
int MxPowerManagementIdleManager_OnGetState(void *o) { (void)o; return state; }
int MxPowerManagementIdleManager_Busy(void *o) { (void)o; return 0; }
void MxPowerManagementIdleManager_onBecomeBusy(void *o) { (void)o; state = 3; busy++; }
void MxPowerManagementIdleManager_onLeaveBusy(void *o) { (void)o; state = 0; left++; }
static void say(char l, const char *c, const char *f, ...) { va_list a; va_start(a, f); fprintf(stderr, "%c %s ", l, c); vfprintf(stderr, f, a); fputc('\n', stderr); va_end(a); }
static int cfg(const char *m, const char *k, char *o, int n) { (void)m; (void)k; return snprintf(o, (size_t)n, "%s", getenv("WITH_DVR")); }
static int path(int k, const char *m, char *o, int n) { (void)k; (void)m; return snprintf(o, (size_t)n, "%s", getenv("DATA")); }
static int post(void (*fn)(void *), void *a) { fn(a); return 0; }
static const tg_display_api display = { .ui_post = post };
static const void *service(const char *n, int v) { (void)n; (void)v; return &display; }

int main(void) {
    const tg_host h = { .sdk = TG_SDK_VERSION, .mod_id = "zoladkow_dvraudio", .log = say, .cfg_get = cfg, .path = path, .service_get = service };
    if (tg_mod_init(&h)) return 1;
    char l[64], k;
    int id;
    long v;
    while (fgets(l, sizeof l, stdin))
        if (sscanf(l, "%c %d %ld", &k, &id, &v) == 3) { if (k == 'S') dji_state(id, (int)v); else dji_time(id, v); }
    usleep(200000);
    printf("states=%d times=%d busy=%d left=%d\n", dji_states, dji_times, busy, left);
    return 0;
}
