// SPDX-License-Identifier: AGPL-3.0-or-later
/* The head tracking thread. The main loop only says what it knows (the setting, the radio, its HT switch); this
 * thread owns the hub connection and the sending, so the 20 ms tick never waits for the chip's buffers. Nothing is
 * sent unless the radio asked for it, and nothing stale: once the IMU is silent the sending stops, never repeats.
 * The hub is subscribed only while sending is wanted: its first subscriber switches the MCU's stream on. */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <time.h>

#include "ht.h"
#include "ptr.h"
#include "radio.h"
#include "tg_backpack_contract.h"
#include "tg_hub.h"

#define GRACE_MS 1000           /* after opening the hub, before a missing sample counts as no IMU */

static volatile int g_setting, g_radio, g_switch = -1, g_state = HT_OFF;
static volatile sig_atomic_t g_recenter;
static volatile long long g_recentered_at = -1;
static volatile int g_stop;
static pthread_t g_thread;
static int g_running;

static long long mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static int get(volatile int *v) { return __atomic_load_n(v, __ATOMIC_RELAXED); }
static void set(volatile int *v, int x) { __atomic_store_n(v, x, __ATOMIC_RELAXED); }

void ht_set(int setting, int radio_up) {
    set(&g_setting, setting);
    set(&g_radio, radio_up);
}

void ht_switch(int on) { set(&g_switch, on); }
void ht_recenter(void) { g_recenter = 1; }
ht_state_t ht_state(void) { return (ht_state_t)get(&g_state); }

int ht_recentered(void) {
    const long long at = __atomic_load_n(&g_recentered_at, __ATOMIC_RELAXED);
    return at >= 0 && mono_ms() - at < TG_BACKPACK_HT_RECENTERED_MS;
}

static void *loop(void *arg) {
    (void)arg;
    int hub = -1, was_wanted = 0, have = 0;
    long long hub_retry = 0, opened = 0, sample_at = 0;
    float yaw = 0, pitch = 0, roll = 0, y0 = 0, p0 = 0, r0 = 0;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!get(&g_stop)) {
        const long long now = mono_ms();
        const int wanted = get(&g_setting) && get(&g_radio) && get(&g_switch) == 1;
        if (wanted && !was_wanted) g_recenter = 1;          /* as ExpressLRS: the switch turned on recenters */
        was_wanted = wanted;
        if (wanted && hub < 0 && now >= hub_retry) {
            tg_hub_welcome w;
            int st = 0;
            hub = tg_hub_open("backpack", &w, &st);
            if (hub >= 0 && tg_hub_subscribe(hub, TG_HUB_TOPIC_IMU) < 0) { tg_hub_close(hub); hub = -1; }
            if (hub < 0) hub_retry = now + TG_BACKPACK_HT_HUB_RETRY_MS;
            opened = now;
            have = 0;
        } else if (!wanted && hub >= 0) {
            tg_hub_close(hub);                              /* the last subscriber stops the MCU's stream */
            hub = -1;
        }
        if (hub >= 0) {
            tg_hub_msg m;
            int rc;
            while ((rc = tg_hub_recv(hub, &m, 0)) > 0)
                if (m.hdr.type == TG_HUB_SAMPLE && m.hdr.topic == TG_HUB_TOPIC_IMU) {
                    tg_hub_imu_ypr(&m.u.imu, &yaw, &pitch, &roll);
                    sample_at = now;
                    have = 1;
                }
            if (rc < 0) {                                   /* the hub went away; tgd starts it again */
                tg_hub_close(hub);
                hub = -1;
                hub_retry = now + TG_BACKPACK_HT_HUB_RETRY_MS;
                have = 0;
            }
        }
        int state;
        if (!get(&g_setting)) state = HT_OFF;
        else if (!wanted) state = HT_IDLE;
        else if (have && now - sample_at < TG_BACKPACK_HT_STALE_MS) {
            if (g_recenter) {
                g_recenter = 0;
                y0 = yaw;
                p0 = pitch;
                r0 = roll;
                __atomic_store_n(&g_recentered_at, now, __ATOMIC_RELAXED);
            }
            uint8_t packet[16];
            const size_t n = ptr_packet(packet, ptr_wrap(yaw - y0), ptr_wrap(pitch - p0), ptr_wrap(roll - r0));
            radio_send(packet, n);
            state = HT_SENDING;
        } else state = hub >= 0 && now - opened < GRACE_MS ? get(&g_state) : HT_NO_IMU;
        set(&g_state, state);

        next.tv_nsec += TG_BACKPACK_HT_PERIOD_MS * 1000000L;
        while (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec > next.tv_sec + 1) next = t;           /* far behind (suspended): no burst to catch up */
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    if (hub >= 0) tg_hub_close(hub);
    set(&g_state, HT_OFF);
    return NULL;
}

int ht_start(void) {
    if (g_running) return 0;
    set(&g_stop, 0);
    if (pthread_create(&g_thread, NULL, loop, NULL)) return -1;
    g_running = 1;
    return 0;
}

void ht_stop(void) {
    if (!g_running) return;
    set(&g_stop, 1);
    pthread_join(g_thread, NULL);
    g_running = 0;
}
