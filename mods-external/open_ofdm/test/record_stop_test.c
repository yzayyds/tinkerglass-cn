/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* OpenOFDM ends while the recording it began runs on: it is stopped, also if DJI's recorder refuses at first, and one that
 * was not begun here is left alone. On the host, with a recorder that only exists here:
 *   cc -std=gnu11 -I<tinkerglass>/device/sdk test/record_stop_test.c && ./a.out */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include "../record.c"

void ofdm_times_step(const tg_host *h, int idle, int rec) { (void)h; (void)idle; (void)rec; }
void ofdm_times_began(int64_t t) { (void)t; }
void ofdm_times_stopped(void) {}
void ofdm_times_dropped(void) {}
void ofdm_times_slot(double s) { (void)s; }
int ofdm_stock_ui_active(void) { return 1; }

static int st = IDLE, refuse, stops;
static void *t_get(void) { return &st; }
static int t_start(void *r) { (void)r; st = RECORDING; return 0; }
static int t_stop(void *r) { (void)r; stops++; if (refuse > 0) { refuse--; return -1; } st = IDLE; return 0; }
static int t_state(void *r) { (void)r; return st; }
static void t_log(char l, const char *w, const char *f, ...) { (void)l; (void)w; (void)f; }
static int t_cfg(const char *m, const char *k, char *o, int n) { (void)m; (void)k; if (n > 0) o[0] = 0; return 0; }
static const tg_host HOST = { .sdk = "1", .mod_id = "open_ofdm", .log = t_log, .cfg_get = t_cfg };

static void live(int sw, int n) { while (n-- > 0) ofdm_record_step(1, sw, 0); }

int main(void) {
    H = &HOST;
    R.get = t_get; R.start = t_start; R.stop = t_stop; R.state = t_state;
    live(0, 10); live(1, 2); assert(st == RECORDING);
    refuse = 3;
    for (int i = 0; i < 8; i++) ofdm_record_step(0, -1, 0);
    assert(st == IDLE && stops == 4);                       /* refused three times, then stopped, then left alone */

    live(0, 10); live(1, 2); assert(st == RECORDING);       /* for good: given up, not for ever */
    stops = 0; refuse = 1000;
    for (int i = 0; i < 100; i++) ofdm_record_step(0, -1, 0);
    assert(stops == TRIES);

    refuse = 0; st = IDLE;                                  /* the tries a start or stop took before do not count */
    live(0, 10); live(1, 2); assert(st == RECORDING);
    stops = 0; refuse = 25; live(0, 10); assert(stops == 10 && st == RECORDING);
    for (int i = 0; i < 30; i++) ofdm_record_step(0, -1, 0);
    assert(st == IDLE && stops == 26);

    refuse = 0; stops = 0; st = RECORDING;                  /* begun by somebody else */
    live(-1, 10); ofdm_record_step(0, -1, 0);
    assert(st == RECORDING && stops == 0);
    puts("record stop ok");
    return 0;
}
