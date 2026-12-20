/*
 * sounds — choose how the goggles' buttons sound (patterns.h).
 *
 * The UI asks for a sound with buzzer_play(id, wav, sync, count) from
 * libapp_util.so. DJI's BuzzerManager maps the WAV name to a pattern of
 * buzzer.json and plays it note by note on its own thread, each note through
 * BuzzerManager::playBack(freq, duty, ms), which writes the PWM files the
 * stock code opened at start. This mod interposes buzzer_play: sounds a set
 * replaces are played by our thread through that same playBack (so nothing is
 * opened or written that the stock UI doesn't write anyway, and DJI's mute
 * flag and mutex still apply); everything else goes to the real buzzer_play.
 *
 * Volume scales the duty of the notes we play (patterns.h, snd_duty); away
 * from 100 % Original's clicks are played by us from DJI's own patterns.
 *
 * "Apply to all sounds": every note of DJI's player, ours included, ends in
 * gs_buzzer_playback(buzzer, freq, duty, ms) (libapp_util.so, called through
 * its PLT, so a preload can wrap it). With the setting on, the wrapper scales
 * the notes DJI plays by the volume, or with Off sleeps through them instead
 * of sounding, so DJI's timing, repeats and stop stay as they are. Notes from
 * our own thread are already scaled and pass untouched.
 *
 * The settings are live: the loader's change notice (tg_mod_changed) re-reads them and plays
 * the new choice or volume once as a preview, so no UI reload is needed.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "tg.h"
#include "patterns.h"

TG_MOD("sounds");

#define PREVIEW_WAV "2-ButtonAndSelectBox.wav"   /* what Original's preview asks DJI for */

typedef int (*buzzer_play_fn)(unsigned int, const char *, bool, unsigned int);
typedef void *(*get_instance_fn)(void);
typedef int (*play_back_fn)(void *, int, int, int);
typedef int (*gs_playback_fn)(void *, unsigned int, unsigned int, int);

static const tg_host *H;
static int g_active;                 /* tg_mod_init ran and DJI's buzzer API was found */
static int g_choice = SND_ORIGINAL;
static int g_volume = SND_VOL_DEFAULT;
static int g_all = 1;                /* volume and Off apply to every buzzer sound */
static buzzer_play_fn g_real_play;
static gs_playback_fn g_real_note;   /* the real gs_buzzer_playback */
static pthread_t g_worker;           /* our thread: its notes are scaled already */
static get_instance_fn g_instance;   /* BuzzerManager::getInstance() */
static play_back_fn g_play_back;     /* BuzzerManager::playBack(int, int, int) */

/* one pending request; a newer one replaces it (fast scrolling drops clicks
 * instead of queueing them) */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv;
static const snd_pattern *g_pending;
static int g_pending_stock;          /* preview of Original: one stock click */

static void request(const snd_pattern *p, int stock) {
    pthread_mutex_lock(&g_mu);
    g_pending = p;
    g_pending_stock = stock;
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mu);
}

/* Exported: preloaded into dji_glasses' children too, where tg_mod_init never
 * ran; resolve the real function lazily. */
__attribute__((visibility("default")))
int buzzer_play(unsigned int id, const char *wav, bool sync, unsigned int count) {
    if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) {
        const snd_pattern *p = NULL;
        switch (snd_decide(__atomic_load_n(&g_choice, __ATOMIC_RELAXED), __atomic_load_n(&g_volume, __ATOMIC_RELAXED),
                           wav, count, &p)) {
        case SND_MUTE: return 1;
        case SND_PLAY: request(p, 0); return 1;   /* async even if sync: the UI never waits for us */
        default: break;
        }
    }
    buzzer_play_fn real = __atomic_load_n(&g_real_play, __ATOMIC_RELAXED);
    if (!real) {
        real = (buzzer_play_fn)dlsym(RTLD_NEXT, "buzzer_play");
        __atomic_store_n(&g_real_play, real, __ATOMIC_RELAXED);
    }
    return real ? real(id, wav, sync, count) : 0;
}

/* Exported: every buzzer note, DJI's and ours, goes through here. */
__attribute__((visibility("default")))
int gs_buzzer_playback(void *buzzer, unsigned int hz, unsigned int duty, int ms) {
    if (__atomic_load_n(&g_active, __ATOMIC_ACQUIRE) && !pthread_equal(pthread_self(), g_worker)) {
        int d = snd_note_duty(__atomic_load_n(&g_choice, __ATOMIC_RELAXED), __atomic_load_n(&g_volume, __ATOMIC_RELAXED),
                              __atomic_load_n(&g_all, __ATOMIC_RELAXED), (int)duty);
        if (d < 0) {   /* silent, but as long as the note: DJI's timing stays */
            if (ms > 0) usleep((useconds_t)ms * 1000);
            return 0;
        }
        duty = (unsigned int)d;
    }
    gs_playback_fn real = __atomic_load_n(&g_real_note, __ATOMIC_RELAXED);
    if (!real) {
        real = (gs_playback_fn)dlsym(RTLD_NEXT, "gs_buzzer_playback");
        __atomic_store_n(&g_real_note, real, __ATOMIC_RELAXED);
    }
    return real ? real(buzzer, hz, duty, ms) : -1;
}

static void play(const snd_pattern *p) {
    void *mgr = g_instance();
    if (!mgr) return;
    int vol = __atomic_load_n(&g_volume, __ATOMIC_RELAXED);
    for (int i = 0; i < p->count; i++) {
        const snd_note *n = &p->n[i];
        if (n->duty) g_play_back(mgr, n->hz, snd_duty(n->duty, vol), n->ms);   /* blocks for the note */
        else usleep((useconds_t)n->ms * 1000);
    }
}

static int read_choice(void) {
    char v[32];
    return snd_choice(H->cfg_get(NULL, "sound", v, sizeof v) > 0 ? v : SND_CHOICE_DEFAULT);   /* unset: the default; unknown: Original */
}

static int read_volume(void) {
    char v[16];
    if (H->cfg_get(NULL, "volume", v, sizeof v) <= 0) return SND_VOL_DEFAULT;
    int x = atoi(v);
    return x < SND_VOL_MIN ? SND_VOL_MIN : x > SND_VOL_MAX ? SND_VOL_MAX : x;
}

static int read_all(void) {
    char v[8];
    return H->cfg_get(NULL, "all", v, sizeof v) <= 0 || strcmp(v, "0") != 0;   /* unset: on */
}

/* Play the current choice once at the current volume (after a change). */
static void preview(void) {
    int c = __atomic_load_n(&g_choice, __ATOMIC_RELAXED);
    if (c == SND_OFF) return;
    if (c == SND_ORIGINAL && __atomic_load_n(&g_volume, __ATOMIC_RELAXED) == 100) request(NULL, 1);   /* DJI's own */
    else request(&snd_set_of(c)->p[SND_SELECT], 0);
}

static void *worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (!g_pending && !g_pending_stock) pthread_cond_wait(&g_cv, &g_mu);
        const snd_pattern *p = g_pending;
        int stock = g_pending_stock;
        g_pending = NULL;
        g_pending_stock = 0;
        pthread_mutex_unlock(&g_mu);

        if (p) play(p);
        if (stock) buzzer_play(0, PREVIEW_WAV, false, 0);   /* g_choice is Original: goes to DJI */
    }
    return NULL;
}

/* The loader's notice: new settings. A new choice or volume plays once as a preview. */
__attribute__((visibility("default"))) void tg_mod_changed(int what) {
    if (!(what & TG_CHANGED_CONFIG) || !__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) return;
    int c = read_choice(), v = read_volume(), all = read_all();
    if (all != __atomic_load_n(&g_all, __ATOMIC_RELAXED)) {
        __atomic_store_n(&g_all, all, __ATOMIC_RELAXED);
        TG_LOG(H, TG_INFO, "all sounds: %s", all ? "on" : "off");
    }
    if (c == __atomic_load_n(&g_choice, __ATOMIC_RELAXED) && v == __atomic_load_n(&g_volume, __ATOMIC_RELAXED)) return;
    __atomic_store_n(&g_choice, c, __ATOMIC_RELAXED);
    __atomic_store_n(&g_volume, v, __ATOMIC_RELAXED);
    TG_LOG(H, TG_INFO, "sound set: %s, volume %d %%", snd_choice_name(c), v);
    preview();
}

__attribute__((visibility("default")))
int tg_mod_init(const tg_host *host) {
    H = host;
    g_choice = read_choice();
    g_volume = read_volume();
    g_all = read_all();

    /* C++ members of DJI's BuzzerManager (libapp_util.so), by their mangled names */
    g_instance = (get_instance_fn)dlsym(RTLD_DEFAULT, "_ZN13BuzzerManager11getInstanceEv");
    g_play_back = (play_back_fn)dlsym(RTLD_DEFAULT, "_ZN13BuzzerManager8playBackEiii");
    if (!g_instance || !g_play_back) {
        TG_LOG(H, TG_WARN, "DJI's buzzer API not found; all sounds stay stock");
        return 0;   /* harmless: stock sounds, not a failed start */
    }

    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&g_cv, &ca);
    pthread_condattr_destroy(&ca);
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&g_worker, &a, worker, NULL);
    pthread_attr_destroy(&a);
    if (r != 0) { TG_LOG(H, TG_ERROR, "no sound thread; all sounds stay stock"); return 0; }

    __atomic_store_n(&g_active, 1, __ATOMIC_RELEASE);
    TG_LOG(H, TG_INFO, "sound set: %s, volume %d %%, all sounds %s", snd_choice_name(g_choice), g_volume,
           g_all ? "on" : "off");
    return 0;
}
