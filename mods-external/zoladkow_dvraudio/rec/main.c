/*
 * DVR Audio's program. From the menu: the microphone test, 10 seconds from a USB receiver to a WAV file, and how the
 * last recording with the DVR went. Started with "dvr": the recorder that runs beside a video (record.c).
 *
 * Talks to the kernel's ALSA device itself. The test's sound stays in RAM until it ends. The goggles have one
 * USB port: with a PC connected there is no receiver, and when they sleep it goes away.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "event.h"
#include "record.h"
#include "pcm.h"
#include "tg_ui.h"
#include "../platform.h"
#include "wav.h"

#define LOG "dvraudio"
#define LEFT_X 420
#define BAR_W 1080
#define LINE_H 55

typedef struct {
    int fd, channels, bytes;      /* bytes of one sample */
    uint8_t *buf;                 /* WAV header, then the sound */
    size_t frames, want;
    int card, overruns, burst;    /* overruns: gaps; burst: reads failed in a row */
    int64_t last_ms, retry_ms;    /* when sound last arrived; when to open the receiver again */
    double level, peak;
} rec_t;

static size_t frame_bytes(const rec_t *r) { return (size_t)(r->channels * r->bytes); }

static void rec_close(rec_t *r) {
    if (r->fd >= 0) close(r->fd);
    r->fd = -1;
    free(r->buf);
    r->buf = NULL;
}

/* 0, or -1 with the failed step in `why` */
static int rec_open(rec_t *r, int card, char *why, size_t n) {
    const char *step;
    memset(r, 0, sizeof *r);
    r->card = card;
    r->fd = pcm_open(card, &r->channels, &r->bytes, &step);
    if (r->fd < 0) goto fail;
    step = "memory";
    r->want = (size_t)TG_MIC_RATE * TG_MIC_SECONDS;
    r->buf = malloc(WAV_HEADER + r->want * frame_bytes(r));
    if (!r->buf) goto fail;
    r->last_ms = tgc_mono_ms();
    tgc_log('I', LOG, "recording: card %d, %d Hz, %d channels, %d bits", card, TG_MIC_RATE, r->channels, r->bytes * 8);
    return 0;
fail:
    snprintf(why, n, "%s: %s", step, strerror(errno));
    tgc_log('E', LOG, "can't record: %s", why);
    rec_close(r);
    return -1;
}

static void rec_reopen(rec_t *r) {
    int channels, bytes;
    const char *step;
    r->retry_ms = tgc_mono_ms() + TG_DVR_RETRY_MS;
    const int fd = pcm_open(r->card, &channels, &bytes, &step);
    if (fd < 0) return;
    if (channels != r->channels || bytes != r->bytes) { close(fd); return; }
    r->fd = fd;
    r->burst = 0;
    tgc_log('I', LOG, "the microphone is back after %.1f s", (double)(tgc_mono_ms() - r->last_ms) / 1000);
}

/* Takes the sound that is there: 1 complete, 0 more to come, -1 ended early (errno). The sound stopping (EPIPE) is a gap:
 * the receiver is opened again, and when it stays away the recording ends. */
static int rec_pump(rec_t *r) {
    const size_t before = r->frames;
    int result = 0;
    if (r->fd < 0 && tgc_mono_ms() >= r->retry_ms) rec_reopen(r);
    while (r->fd >= 0 && r->frames < r->want) {
        uint8_t *at = r->buf + WAV_HEADER + r->frames * frame_bytes(r);
        const ssize_t got = read(r->fd, at, (r->want - r->frames) * frame_bytes(r));
        if (got > 0) { r->frames += (size_t)got / frame_bytes(r); r->burst = 0; continue; }
        if (got == 0) break;
        if (errno == EINTR) continue;
        if (errno == EPIPE) {
            if (!r->burst++) {
                r->overruns++;
                tgc_log('W', LOG, "a gap at %.1f s: the microphone's sound stopped", (double)r->frames / TG_MIC_RATE);
            }
            if (r->burst < 20 && ioctl(r->fd, SNDRV_PCM_IOCTL_PREPARE) == 0) continue;   /* the next read starts it again */
            close(r->fd);
            r->fd = -1;
            r->retry_ms = tgc_mono_ms() + TG_DVR_RETRY_MS;
            break;
        }
        if (errno != EAGAIN) result = -1;
        break;
    }
    const int err = errno;
    if (r->frames > before) {
        r->last_ms = tgc_mono_ms();
        r->level = wav_peak(r->buf + WAV_HEADER + before * frame_bytes(r), (r->frames - before) * (size_t)r->channels, r->bytes);
        if (r->level > r->peak) r->peak = r->level;
    }
    if (r->frames >= r->want) return 1;
    if (!result && tgc_mono_ms() - r->last_ms > TG_MIC_STALL_MS) { errno = r->fd < 0 ? ENODEV : ETIMEDOUT; return -1; }
    errno = err;
    return result;
}

/* On the card's own folder, else on the goggles; `name` says where */
static int rec_save(rec_t *r, char *name, size_t n) {
    char file[40], sd[TGC_PATH_MAX], path[TGC_PATH_MAX];
    const char *dir = getenv("TG_DATA_DIR");
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(file, sizeof file, "mic-%Y%m%d-%H%M%S.wav", &tm);
    const size_t data = r->frames * frame_bytes(r);
    wav_header(r->buf, TG_MIC_RATE, r->channels, r->bytes, (uint32_t)data);
    if (dvr_sd_dir(sd, sizeof sd) == 0) {
        tgc_join(path, sizeof path, sd, file);
        if (tgc_write_atomic(path, r->buf, WAV_HEADER + data, 0644) == 0) { snprintf(name, n, "on the SD card as " TG_MIC_SD_DIR "/%s", file); return 0; }
        tgc_log('W', LOG, "not on the SD card: %s: %s", path, strerror(errno));
    }
    if (!dir || !*dir) { errno = ENOENT; return -1; }
    tgc_join(path, sizeof path, dir, file);
    tgc_mkdirs(dir, 0755);
    snprintf(name, n, "on the goggles as %s", file);
    return tgc_write_atomic(path, r->buf, WAV_HEADER + data, 0644);
}

typedef struct { char line[3][160]; int bad; } result_t;

static void finish(rec_t *r, int ended, int err, result_t *res) {
    char name[96] = "";
    const double secs = (double)r->frames / TG_MIC_RATE, peak = r->peak;
    char level[48];
    memset(res, 0, sizeof *res);
    res->bad = ended < 0 || r->peak == 0;
    if (ended > 0) snprintf(res->line[0], sizeof res->line[0], r->peak > 0 ? "Sound recorded" : "Only silence: is the microphone on?");
    else if (!ended) snprintf(res->line[0], sizeof res->line[0], "Stopped");
    else snprintf(res->line[0], sizeof res->line[0], "Ended early: %s", err == ETIMEDOUT ? "no sound arrived" :
                  err == ENODEV || err == EPIPE ? "the microphone went away" : strerror(err));
    snprintf(res->line[1], sizeof res->line[1], "%.1f s, %d channels, %d bits, %s, %d gaps", secs, r->channels, r->bytes * 8, wav_level(level, sizeof level, peak), r->overruns);
    if (r->frames && rec_save(r, name, sizeof name) < 0) {
        snprintf(res->line[2], sizeof res->line[2], "Not saved: %s", strerror(errno));
        res->bad = 1;
    } else if (r->frames) snprintf(res->line[2], sizeof res->line[2], "Saved %s", name);
    tgc_log(res->bad ? 'W' : 'I', LOG, "%s; %s; %s", res->line[0], res->line[1], res->line[2]);
    rec_close(r);
}

/* Asks the preload to keep the goggles awake (on: again every second) or no longer */
static void awake(int on) {
    static int64_t next;
    const char *run = getenv("TG_RUN_DIR");
    char p[TGC_PATH_MAX];
    if (!run || !*run || (size_t)snprintf(p, sizeof p, "%s/" AWAKE_FILE, run) >= sizeof p) return;
    if (!on) { unlink(p); next = 0; return; }
    if (tgc_mono_ms() < next) return;
    next = tgc_mono_ms() + 1000;
    const int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) { if (write(fd, "1\n", 2) < 0) {} close(fd); }
}

static void text(tg_ui *ui, int font, int y, const char *s, int role) { tg_ui_text(ui, font, LEFT_X, y, s, tg_ui_color(ui, role)); }

/* s on as many lines as it takes to fit the panel; the y of the next line */
static int wrap(tg_ui *ui, int font, int y, const char *s, int role) {
    char line[256] = "", next[256];
    for (const char *p = s; *p;) {
        while (*p == ' ') p++;
        const char *e = p;
        while (*e && *e != ' ') e++;
        if (e == p) break;
        snprintf(next, sizeof next, "%s%s%.*s", line, *line ? " " : "", (int)(e - p), p);
        if (*line && tg_ui_text_width(ui, font, next) > BAR_W) {
            text(ui, font, y, line, role);
            y += LINE_H;
            snprintf(next, sizeof next, "%.*s", (int)(e - p), p);
        }
        memcpy(line, next, sizeof line);
        p = e;
    }
    if (*line) { text(ui, font, y, line, role); y += LINE_H; }
    return y;
}

static void render(tg_ui *ui, const rec_t *r, int card, const char *usbid, const result_t *res) {
    char t[160];
    tg_ui_load_palette(ui);
    tg_ui_message(ui, "DVR Audio", NULL);
    if (r->buf) {
        snprintf(t, sizeof t, "Recording: %.0f s left", ceil((double)(r->want - r->frames) / TG_MIC_RATE));
        text(ui, TG_FONT_STRONG, 300, t, TG_PAL_TEXT);
        /* -60 dB to 0 dB over the bar */
        double f = 1 + wav_db(r->level) / 60;
        const int w = f <= 0 ? 0 : (int)(f * BAR_W);
        tg_ui_rect(ui, LEFT_X, 400, BAR_W, 40, 0, tg_ui_color(ui, TG_PAL_TILE));
        if (w) tg_ui_rect(ui, LEFT_X, 400, w, 40, 0, tg_ui_color(ui, TG_PAL_ACCENT));
        text(ui, TG_FONT_BODY, 480, "Speak into the microphone", TG_PAL_MUTED);
    } else {
        if (card >= 0) snprintf(t, sizeof t, "Microphone found (%s)", usbid);
        else snprintf(t, sizeof t, "No USB microphone found");
        text(ui, TG_FONT_STRONG, 300, t, TG_PAL_TEXT);
        text(ui, TG_FONT_BODY, 370, card >= 0 ? "OK tests the microphone: 10 seconds, with its level" : "Unplug the PC and plug a USB microphone or adapter into the goggles", TG_PAL_MUTED);
        if (res->line[0][0]) {
            tg_ui_text(ui, TG_FONT_STRONG, LEFT_X, 520, res->line[0], res->bad ? TG_UI_DOT_RED : tg_ui_color(ui, TG_PAL_ACCENT));
            wrap(ui, TG_FONT_BODY, wrap(ui, TG_FONT_BODY, 590, res->line[1], TG_PAL_TEXT), res->line[2], TG_PAL_TEXT);
        } else {
            char last[400], *l = last;
            dvr_sd_text(t, sizeof t);
            text(ui, TG_FONT_BODY, 480, t, TG_PAL_MUTED);
            text(ui, TG_FONT_STRONG, 560, "Last recording with the DVR", TG_PAL_TEXT);
            dvr_last(last, sizeof last);
            for (int y = 630; l && *l && y < 860;) {
                char *end = strchr(l, '\n');
                if (end) *end++ = 0;
                y = wrap(ui, TG_FONT_BODY, y, l, TG_PAL_TEXT);
                l = end;
            }
        }
    }
    text(ui, TG_FONT_SMALL, 910, r->buf ? "BACK  stop and save" : "OK  record     BACK  close", TG_PAL_MUTED);
    tg_ui_present(ui);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "dvr")) return dvr_record();
    tg_ui *ui = tg_ui_open_popup(LOG);
    if (!ui) return 1;
    tg_ui_key_sounds(ui);
    rec_t r = { .fd = -1 };
    result_t res = { 0 };
    char usbid[32] = "";
    int64_t drawn = 0;
    for (;;) {
        const int recording = r.buf != NULL;
        const int card = recording ? 0 : find_card(usbid, sizeof usbid);
        if (!recording || tgc_mono_ms() - drawn >= 200) { render(ui, &r, card, usbid, &res); drawn = tgc_mono_ms(); }
        const int key = tg_ui_key(ui, recording ? 20 : 500);
        if (recording) {
            const int done = rec_pump(&r);
            const int err = errno;
            if (done || key == TG_UI_BACK || key == TG_UI_EXIT) { finish(&r, done, err, &res); awake(0); }
            else awake(1);
            if (key == TG_UI_EXIT) break;
            continue;
        }
        if (key == TG_UI_BACK || key == TG_UI_EXIT) break;
        if (key == TG_UI_OK && card >= 0) {
            memset(&res, 0, sizeof res);
            if (rec_open(&r, card, res.line[1], sizeof res.line[1]) < 0) {
                snprintf(res.line[0], sizeof res.line[0], "Can't record");
                res.bad = 1;
            }
        }
    }
    awake(0);
    tg_ui_close(ui);
    return 0;
}
