/*
 * record — records the receiver while a video is recorded, to a WAV file that begins with the video and plays at
 * its speed.
 *
 * A source (event.h; today DJI's DVR through ui/hook.c) starts this program when the video starts and sends it
 * what happens. DJI's "recording" comes up to 1.9 s before the video's first frame (measured), so the beginning
 * is taken from the video's own time, which DJI tells every 0.5 s: the median of "now minus that time".
 *
 * Sound is placed by the clock: what is missing while the receiver is away is silence. The file is written as it
 * comes, from before the beginning; a JUNK chunk, which players skip, covers what lies before it, so nothing has to
 * be moved. Its header is brought up to date every few seconds: a power cut leaves a file that plays, which the
 * next recording finds and saves (recover).
 *
 * Speed: the WAV's sample rate is what makes it last as long as the video. Two things differ from 48 kHz: the
 * receiver's clock (100 ppm fast against the goggles', measured from the sound itself, on long recordings) and
 * the video's (DJI writes some 29.97 fps videos as 30, which then play 0.1 % fast; the length of the file against
 * the time it took tells).
 *
 * It goes to /data first, as the DVR is writing to the card, and is copied next to the video after.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>

#include "event.h"
#include "pcm.h"
#include "record.h"
#include "wav.h"

#define LOG "dvraudio.rec"
#define TIMES_MAX 16384
#define BODY 52                  /* RIFF, fmt, JUNK header, data header: then samples, 16-bit mono */
#define CHUNK 4800               /* frames */
#define VIDEOS_MAX 16            /* files of one recording */
#define BLOCKS_MAX 4096

static int64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

static struct {
    int out, pcm, channels, bytes;
    int src;                     /* SRC_* */
    int64_t origin;              /* when the file's first sample is */
    int64_t stop;                /* when the source said its video stopped */
    int64_t frames, heard;       /* in the file; of those from the receiver */
    int64_t retry, header_at;
    double zero;                 /* s after origin when the video's time was 0, once fixed */
    int fixed;
    int fresh, gaps, peak;       /* fresh: the next sound is placed by the clock */
    int write_err;
    int ntimes;
    int card;                    /* the card's DCIM could be read when it began */
    char before[64];             /* the newest video then, "<folder>/<name>"; "" for none */
    int64_t before_size;         /* its size then */
} D = { .out = -1, .pcm = -1 };
static double g_times[TIMES_MAX];   /* s after origin when the video's time was 0, one per message */

/*
 * The receiver's clock: over each unbroken stretch of sound, how far the samples run ahead of the goggles' clock.
 * A read returns late by up to a period (10 to 100 ms), never early: the least lateness in each block of time is
 * close to the truth, and a line through those gives the rate.
 */
static struct {
    int64_t anchor_ns, anchor_frame;     /* the stretch's first sample */
    int nb, block;
    double t[BLOCKS_MAX], lag[BLOCKS_MAX];
    double best_s, ppm;
    int have;
} K;

static int64_t clock_min_ms(void) {
#ifdef TG_HOST
    if (getenv("DVRAUDIO_CLOCK_MIN_MS")) return atoll(getenv("DVRAUDIO_CLOCK_MIN_MS"));
#endif
    return TG_SYNC_CLOCK_MIN_MS;
}

static void clock_note(int64_t now) {
    const double dt = (double)(now - K.anchor_ns) / 1e9, lag = dt - (double)(D.frames - K.anchor_frame) / TG_MIC_RATE;
    const int b = (int)(dt * 1000 / (double)(clock_min_ms() / TG_SYNC_CLOCK_BLOCKS));
    if (K.nb && b == K.block) {
        if (lag < K.lag[K.nb - 1]) { K.lag[K.nb - 1] = lag; K.t[K.nb - 1] = dt; }
        return;
    }
    if (K.nb == BLOCKS_MAX) return;
    K.t[K.nb] = dt;
    K.lag[K.nb++] = lag;
    K.block = b;
}

static void clock_end(int64_t now) {
    const double s = (double)(now - K.anchor_ns) / 1e9;
    if (K.nb >= 3 && s * 1000 >= (double)clock_min_ms() && s > K.best_s) {
        double mt = 0, ml = 0, stt = 0, stl = 0;
        for (int i = 0; i < K.nb; i++) { mt += K.t[i]; ml += K.lag[i]; }
        mt /= K.nb;
        ml /= K.nb;
        for (int i = 0; i < K.nb; i++) { stt += (K.t[i] - mt) * (K.t[i] - mt); stl += (K.t[i] - mt) * (K.lag[i] - ml); }
        const double ppm = stt > 0 ? -stl / stt * 1e6 : 0;      /* samples running ahead: the lateness shrinks */
        if (stt > 0 && fabs(ppm) <= TG_SYNC_CLOCK_MAX_PPM) { K.ppm = ppm; K.best_s = s; K.have = 1; }
        else tgc_log('W', LOG, "the microphone's clock: %.0f ppm over %.0f s, not believed", ppm, s);
    }
    K.nb = 0;
}

static int64_t frame_at(int64_t ns) { return (ns - D.origin) / 1000 * TG_MIC_RATE / 1000000; }

static void put(const int16_t *s, size_t n) {
    const char *p = (const char *)s;
    size_t left = n * 2;
    while (left && !D.write_err) {
        ssize_t w = write(D.out, p, left);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { D.write_err = w ? errno : ENOSPC; return; }
        p += w;
        left -= (size_t)w;
    }
    D.frames += (int64_t)n;
}

static void silence_to(int64_t frame) {
    static const int16_t zero[CHUNK];
    while (D.frames < frame && !D.write_err) {
        const int64_t n = frame - D.frames;
        put(zero, n > CHUNK ? CHUNK : (size_t)n);
    }
}

static void pcm_drop(void) {
    if (D.pcm >= 0) close(D.pcm);
    D.pcm = -1;
    D.fresh = 1;
    D.retry = mono_ns() + TG_DVR_RETRY_MS * 1000000LL;
}

static void pcm_try(void) {
    char id[32];
    const char *step = "";
    const int card = find_card(id, sizeof id);
    D.retry = mono_ns() + TG_DVR_RETRY_MS * 1000000LL;
    if (card < 0) return;
    D.pcm = pcm_open(card, &D.channels, &D.bytes, &step);
    D.fresh = 1;
    if (D.pcm >= 0) tgc_log('I', LOG, "microphone %s, card %d, %d channels, %d bits", id, card, D.channels, D.bytes * 8);
    else tgc_log('W', LOG, "microphone %s: %s: %s", id, step, strerror(errno));
}

static void pcm_take(void) {
    static uint8_t raw[CHUNK * 6];
    int16_t mono[CHUNK];
    const size_t fb = (size_t)(D.channels * D.bytes);
    static int burst;                                   /* reads failed in a row */
    for (;;) {
        const ssize_t got = read(D.pcm, raw, CHUNK * fb);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0 && errno == EPIPE) {                /* the sound stopped: what was lost becomes silence */
            if (!D.fresh) {
                D.gaps++;
                tgc_log('W', LOG, "a gap at %.1f s: the microphone's sound stopped", (double)D.frames / TG_MIC_RATE);
            }
            D.fresh = 1;
            if (++burst >= 20 || ioctl(D.pcm, SNDRV_PCM_IOCTL_PREPARE) < 0) { burst = 0; pcm_drop(); return; }
            continue;
        }
        if (got > 0) burst = 0;
        if (got < 0 && errno != EAGAIN) {
            tgc_log('W', LOG, "the microphone went away at %.1f s: %s", (double)D.frames / TG_MIC_RATE, strerror(errno));
            if (!D.fresh) D.gaps++;                     /* one that came back without a sound is the same gap */
            pcm_drop();
            return;
        }
        if (got <= 0) return;
        const size_t n = (size_t)got / fb;
        const int64_t now = mono_ns();
        if (D.fresh) {
            clock_end(now);
            silence_to(frame_at(now) - (int64_t)n);
            K.anchor_ns = now - (int64_t)n * 1000000000LL / TG_MIC_RATE;
            K.anchor_frame = D.frames;
            D.fresh = 0;
        }
        for (size_t i = 0; i < n; i++) {
            double v = 0;
            for (int c = 0; c < D.channels; c++) v += wav_sample(raw + i * fb + (size_t)(c * D.bytes), D.bytes);
            const long s = lrint(v / D.channels * 32767);
            mono[i] = (int16_t)s;
            if (labs(s) > D.peak) D.peak = (int)labs(s);
        }
        put(mono, n);
        D.heard += (int64_t)n;
        clock_note(now);
        if (n < CHUNK) return;
    }
}

static int by_value(const void *a, const void *b) { return (*(const double *)a > *(const double *)b) - (*(const double *)a < *(const double *)b); }

static double median(const double *v, int n) {
    static double t[TIMES_MAX];
    memcpy(t, v, (size_t)n * sizeof *t);
    qsort(t, (size_t)n, sizeof *t, by_value);
    return n % 2 ? t[n / 2] : (t[n / 2 - 1] + t[n / 2]) / 2;
}

static int late_ms(void) { return D.src == SRC_ANALOG ? TG_SYNC_LATE_MS_ANALOG : TG_SYNC_LATE_MS_O4; }
static int extra_ms(void) { return D.src == SRC_ANALOG ? TG_SYNC_VIDEO_EXTRA_MS_ANALOG : TG_SYNC_VIDEO_EXTRA_MS_O4; }

static int64_t speed_min_ms(void) {
#ifdef TG_HOST
    if (getenv("DVRAUDIO_SPEED_MIN_MS")) return atoll(getenv("DVRAUDIO_SPEED_MIN_MS"));
#endif
    return TG_SYNC_SPEED_MIN_MS;
}

/* s after origin when the video's time was 0 */
static double zero_s(void) {
    if (D.fixed) return D.zero;
    return D.ntimes ? median(g_times, D.ntimes) : (double)TG_DVR_PAD_MS / 1000;
}

/* The frames before the sound of the video's first picture */
static int64_t skip_now(void) {
    const int64_t skip = llrint((zero_s() - late_ms() / 1000.0) * TG_MIC_RATE);
    return skip < 0 ? 0 : skip;
}

/*
 * The chunks in front of the sound: `skip` frames of the file lie before the beginning. Once the beginning is fixed
 * the same `skip` is written each time; before, 0, whose data header lies inside every later JUNK chunk.
 */
static int write_header(int64_t skip, uint32_t rate) {
    uint8_t h[44], d[8];
    if (skip > D.frames) skip = D.frames;
    const uint32_t data = (uint32_t)((D.frames - skip) * 2), junk = (uint32_t)(skip * 2);
    wav_header(h, rate, 1, 2, data);
    wav_le(h + 4, (uint32_t)(BODY - 8 + D.frames * 2), 4);
    memcpy(h + 36, "JUNK", 4);
    wav_le(h + 40, junk, 4);
    memcpy(d, "data", 4);
    wav_le(d + 4, data, 4);
    if (pwrite(D.out, d, sizeof d, BODY - 8 + skip * 2) != sizeof d || pwrite(D.out, h, sizeof h, 0) != sizeof h) return -1;
    return fdatasync(D.out);
}

/* While recording: fixes the beginning once the video has told its time often enough, and keeps the header current */
static void keep_header(void) {
    if (!D.fixed && D.ntimes >= TG_DVR_FREEZE_TIMES) { D.zero = zero_s(); D.fixed = 1; }
    if (mono_ns() < D.header_at) return;
    D.header_at = mono_ns() + TG_DVR_HEADER_MS * 1000000LL;
    if (write_header(D.fixed ? skip_now() : 0, TG_MIC_RATE) < 0 && !D.write_err) D.write_err = errno;
}

/* ---- the card ---- */

static int sd_mounted(const char *p) {
    struct stat a, b;
    char up[TGC_PATH_MAX + 8];
    snprintf(up, sizeof up, "%s/..", p);
#ifdef TG_HOST
    return stat(p, &a) == 0 && stat(up, &b) == 0;
#else
    return stat(p, &a) == 0 && stat(up, &b) == 0 && a.st_dev != b.st_dev;
#endif
}

int dvr_sd_dir(char *out, size_t n) {
    char p[TGC_PATH_MAX];
    tgc_path(p, sizeof p, TG_DVR_SD_DIR);
    if (!sd_mounted(p) || (size_t)snprintf(out, n, "%s/" TG_MIC_SD_DIR, p) >= n) return -1;
    if (mkdir(out, 0755) < 0 && errno != EEXIST) return -1;
    return 0;
}

typedef struct { char name[64], path[TGC_PATH_MAX + 64]; } video_t;

static int by_name(const void *a, const void *b) { return strcmp(((const video_t *)a)->name, ((const video_t *)b)->name); }

/*
 * DJI's videos in DCIM's folders whose "<folder>/<name>" sorts after `after` ("" for all; with `from`, `after` too),
 * oldest first, at most `max`: the oldest of them, or with `newest` the newest. How many there are, or -1 when DCIM
 * can't be read.
 */
static int videos(const char *after, int from, video_t *v, int max, int newest) {
    char top[TGC_PATH_MAX];
    tgc_path(top, sizeof top, TG_DVR_SD_DIR "/DCIM");
    DIR *t = opendir(top);
    if (!t) return -1;
    int n = 0, all = 0;
    for (struct dirent *e; (e = readdir(t));) {
        if (e->d_name[0] == '.' || strlen(e->d_name) > 40) continue;
        char sub[TGC_PATH_MAX + 48];
        snprintf(sub, sizeof sub, "%s/%.40s", top, e->d_name);
        DIR *s = opendir(sub);
        if (!s) continue;
        for (struct dirent *f; (f = readdir(s));) {
            int no, end = 0;
            char name[64];
            if (sscanf(f->d_name, "DJI_%4d.%*1[Mm]%*1[Oo]%*1[Vv]%n", &no, &end) < 1 || !end || f->d_name[end]) continue;
            snprintf(name, sizeof name, "%.40s/%.12s", e->d_name, f->d_name);
            const int c = strcmp(name, after);
            if (c < 0 || (c == 0 && !from)) continue;
            all++;
            int at = n < max ? n++ : -1;
            if (at < 0) {                                   /* full: this one in place of the one that is to go */
                const int sign = newest ? -1 : 1;
                at = 0;
                for (int i = 1; i < n; i++) if (sign * strcmp(v[i].name, v[at].name) > 0) at = i;
                if (sign * strcmp(name, v[at].name) > 0) continue;
            }
            snprintf(v[at].name, sizeof v[at].name, "%s", name);
            snprintf(v[at].path, sizeof v[at].path, "%s/%.12s", sub, f->d_name);
        }
        closedir(s);
    }
    closedir(t);
    qsort(v, (size_t)n, sizeof *v, by_name);
    if (all > n && !newest) tgc_log('W', LOG, "%d videos after %s: the first %d taken", all, *after ? after : "none", n);
    return n;
}

/* The size of the video "<folder>/<name>", or -1 */
static int64_t video_size(const char *name) {
    char p[TGC_PATH_MAX + 64], dcim[TGC_PATH_MAX];
    struct stat s;
    tgc_path(dcim, sizeof dcim, TG_DVR_SD_DIR "/DCIM");
    snprintf(p, sizeof p, "%s/%s", dcim, name);
    return *name && stat(p, &s) == 0 ? (int64_t)s.st_size : -1;
}

/* The newest video's "<folder>/<name>" ("" for none): 0, or -1 when DCIM can't be read */
static int newest_video(char *out, size_t n) {
    video_t v[1];
    const int k = videos("", 0, v, 1, 1);
    out[0] = 0;
    if (k < 0) return -1;
    if (k) snprintf(out, n, "%s", v[0].name);
    return 0;
}

static uint64_t be(const uint8_t *p, int n) {
    uint64_t v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
}

/* A video's length by its own header (moov/mvhd), in s; 0: not told */
static double video_seconds(const char *path) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    uint8_t h[16], m[40];
    double s = 0;
    if (fd < 0) return 0;
    for (off_t at = 0; pread(fd, h, 8, at) == 8;) {
        uint64_t n = be(h, 4);
        if (!memcmp(h + 4, "moov", 4)) {
            if (pread(fd, m, sizeof m, at + 8) != sizeof m || memcmp(m + 4, "mvhd", 4)) break;
            const int wide = m[8] == 1;
            const uint64_t scale = be(m + (wide ? 28 : 20), 4), length = wide ? be(m + 32, 8) : be(m + 24, 4);
            if (scale) s = (double)length / (double)scale;
            break;
        }
        if (n == 1) { if (pread(fd, h + 8, 8, at + 8) != 8) break; n = be(h + 8, 8); }
        if (n < 8 || n > INT64_MAX / 2) break;
        at += (off_t)n;
    }
    close(fd);
    return s;
}

/* The same once nobody changes it any more: the analog mod corrects its recordings after the stop */
static double settled_seconds(const char *path, int64_t end) {
    double s = video_seconds(path);
    for (int64_t since = mono_ns(); mono_ns() < end && mono_ns() - since < TG_DVR_LENGTH_STILL_MS * 1000000LL;) {
        poll(NULL, 0, 200);
        const double now = video_seconds(path);
        if (now != s) { s = now; since = mono_ns(); }
    }
    return s;
}

/*
 * The sample rate at which the sound lasts as long as the video: its samples (the receiver's clock, `ppm` against
 * the goggles') over the video's length. `real`: s from the video's beginning to its stop; `video`: its length.
 * *matched: 1 when the video told its speed; 0 when it is too short to tell, or its length too far off (or unknown).
 */
static uint32_t dvr_rate(double ppm, double real, double video, int *matched) {
    const double clock = 1 + ppm / 1e6, length = video - extra_ms() / 1000.0;
    *matched = video > 0 && real * 1000 >= (double)speed_min_ms() && length > 0 && fabs(real / length - 1) * 1e6 <= TG_SYNC_SPEED_MAX_PPM;
    return (uint32_t)lrint(TG_MIC_RATE * clock * (*matched ? real / length : 1));
}

static int copy_to(const char *from, const char *to) {
    char tmp[TGC_PATH_MAX];
    if (tgc_exists(to)) { errno = EEXIST; return -1; }
    if ((size_t)snprintf(tmp, sizeof tmp, "%s.part", to) >= sizeof tmp) { errno = ENAMETOOLONG; return -1; }
    const int in = open(from, O_RDONLY | O_CLOEXEC), out = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    static char b[1 << 18];
    ssize_t n = -1;
    int ok = in >= 0 && out >= 0;
    while (ok && (n = read(in, b, sizeof b)) > 0)
        for (ssize_t at = 0; ok && at < n;) {
            const ssize_t w = write(out, b + at, (size_t)(n - at));
            if (w <= 0) { if (!w) errno = ENOSPC; ok = 0; } else at += w;
        }
    ok = ok && n == 0 && fsync(out) == 0;
    const int err = errno;
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    if (ok && rename(tmp, to) == 0) return 0;
    const int why = ok ? errno : err;
    if (out >= 0) unlink(tmp);
    errno = why;
    return -1;
}

static const char *data_dir(void) {
    const char *d = getenv("TG_DATA_DIR");
    return d && *d ? d : ".";
}

static void last_path(char *p, size_t n) { tgc_join(p, n, data_dir(), "last-dvr.txt"); }

void dvr_last(char *out, size_t n) {
    char p[TGC_PATH_MAX];
    last_path(p, sizeof p);
    if (tgc_read(p, out, n) <= 0) snprintf(out, n, "None yet");
}

void dvr_sd_text(char *out, size_t n) {
    static int64_t next;
    static char text[96];
    if (tgc_mono_ms() >= next) {
        char p[TGC_PATH_MAX], f[TGC_PATH_MAX + 32];
        struct statvfs v;
        next = tgc_mono_ms() + 5000;
        tgc_path(p, sizeof p, TG_DVR_SD_DIR);
        if (!sd_mounted(p)) snprintf(text, sizeof text, "No SD card: files stay on the goggles");
        else {
            snprintf(f, sizeof f, "%s/.dvraudio_%d", p, (int)getpid());
            const int fd = open(f, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
            if (fd < 0) snprintf(text, sizeof text, "SD card: can't write (%s)", strerror(errno));
            else {
                close(fd);
                unlink(f);
                snprintf(text, sizeof text, "SD card: can write, %.1f GB free",
                         statvfs(p, &v) ? 0 : (double)v.f_bavail * (double)v.f_frsize / 1e9);
            }
        }
        static char was[96];
        if (strcmp(was, text)) { tgc_log('I', LOG, "%s", text); snprintf(was, sizeof was, "%s", text); }
    }
    snprintf(out, n, "%s", text);
}

static void result(const char *l1, const char *l2, const char *l3) {
    char p[TGC_PATH_MAX], t[600];
    last_path(p, sizeof p);
    snprintf(t, sizeof t, "%s\n%s\n%s\n", l1, l2, l3);
    tgc_write_str(p, t);
    tgc_log('I', LOG, "%s; %s; %s", l1, l2, l3);
}

/* `part` to the card's own folder, or to the data folder as `name`: where it went, in `where` */
static void keep(const char *part, const char *name, char *where, size_t n) {
    char dir[TGC_PATH_MAX], to[2 * TGC_PATH_MAX];
    if (dvr_sd_dir(dir, sizeof dir) == 0) {
        snprintf(to, sizeof to, "%s/%s", dir, name);
        if (copy_to(part, to) == 0) { unlink(part); snprintf(where, n, "on the SD card as " TG_MIC_SD_DIR "/%s", name); return; }
    }
    snprintf(to, sizeof to, "%s/%s", data_dir(), name);
    if (rename(part, to) < 0) snprintf(to, sizeof to, "%s", part);
    snprintf(where, n, "on the goggles as %s", strrchr(to, '/') + 1);
}

static void save(const char *part, const char *why) {
    char level[48], l1[160], l2[200], l3[200], to[2 * TGC_PATH_MAX];
    static video_t v[VIDEOS_MAX];
    const double zero = zero_s();
    const double begin = zero - late_ms() / 1000.0;      /* the sound of the first picture */
    const int64_t skip = skip_now();
    const double late = begin < 0 ? -begin : 0;          /* the video ran long before us */
    if (!D.heard || skip >= D.frames) {
        unlink(part);
        result("Nothing recorded", D.heard ? "The DVR stopped at once" : "No microphone, or no sound from it", why);
        return;
    }
    /* this recording's files: those after the newest when it began, and that one too when it has grown since (DJI had
     * opened it already); when the card could not be read then, the newest */
    const int grew = D.card && D.before[0] && video_size(D.before) > D.before_size;
    if (grew) tgc_log('I', LOG, "%s has grown since the start: it is this recording's", D.before);
    int nv = D.card ? videos(D.before, grew, v, VIDEOS_MAX, 0) : videos("", 0, v, 1, 1);
    uint32_t rate = 0;
    int matched = 0;
    double length = 0;
    if (nv > 0 && D.ntimes && D.stop) {
        const double real = (double)(D.stop - D.origin) / 1e9 - zero;
        const int64_t end = mono_ns() + TG_DVR_LENGTH_WAIT_MS * 1000000LL;
        for (int i = 0; i < nv; i++) length += settled_seconds(v[i].path, end);
        rate = dvr_rate(K.have ? K.ppm : 0, real, length, &matched);
        tgc_log('I', LOG, "%s%s: %.3f s, recorded in %.3f s; microphone's clock %+.0f ppm%s: sound at %u Hz", v[0].name, nv > 1 ? " and more" : "",
                length, real, K.have ? K.ppm : 0, K.have ? "" : " (not measured)", rate);
    }
    if (!rate) rate = dvr_rate(K.have ? K.ppm : 0, 0, 0, &matched);
    if (write_header(skip, rate) < 0 && !D.write_err) D.write_err = errno;
    snprintf(l1, sizeof l1, "%.1f s, %s, %d gaps%s%s", (double)(D.frames - skip) / TG_MIC_RATE,
             wav_level(level, sizeof level, D.peak / 32767.0), D.gaps, *why ? ", " : "", why);
    const char *src = D.src == SRC_ANALOG ? "analog" : "O4";
    char speed[64];
    if (matched) snprintf(speed, sizeof speed, "at the video's speed (%+.2f %%)", ((double)rate / TG_MIC_RATE - 1) * 100);
    else snprintf(speed, sizeof speed, rate && length > 0 && (double)(D.stop - D.origin) / 1e9 - zero < speed_min_ms() / 1000.0 ? "too short to check the speed" : "speed not checked");
    if (!D.ntimes) snprintf(l2, sizeof l2, "Not aligned: the DVR told no time");
    else if (late > 0) snprintf(l2, sizeof l2, "%s: begins %.2f s after the video, %s", src, late, speed);
    else snprintf(l2, sizeof l2, "%s: in sync, %s", src, speed);
    if (D.ntimes) tgc_log('I', LOG, "the video began %+.2f s after the start", zero - TG_DVR_PAD_MS / 1000.0);
    if (D.write_err) snprintf(l3, sizeof l3, "Incomplete: %s", strerror(D.write_err));
    if (nv > 0) {
        char dir[TGC_PATH_MAX + 128], stem[16];
        snprintf(dir, sizeof dir, "%s", v[0].path);
        *strrchr(dir, '/') = 0;
        snprintf(stem, sizeof stem, "%.8s", strrchr(v[0].name, '/') + 1);
        snprintf(to, sizeof to, "%s/%s.WAV", dir, stem);
        if (copy_to(part, to) == 0) {
            unlink(part);
            if (!D.write_err) snprintf(l3, sizeof l3, "Saved on the SD card as %s.WAV%s", stem, nv > 1 ? ", for all its files" : "");
            result(l1, l2, l3);
            return;
        }
        tgc_log('W', LOG, "not on the SD card: %s: %s", to, strerror(errno));
    }
    const int err = errno;
    char name[64], stamp[32];
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(stamp, sizeof stamp, "dvr-%Y%m%d-%H%M%S", &tm);
    snprintf(name, sizeof name, "%s%s%.8s.WAV", stamp, nv > 0 ? "-" : "", nv > 0 ? strrchr(v[0].name, '/') + 1 : "");
    snprintf(to, sizeof to, "%s/%s", data_dir(), name);
    if (rename(part, to) < 0) snprintf(to, sizeof to, "%s", part);
    if (!D.write_err) snprintf(l3, sizeof l3, "Kept on the goggles as %s%s%s%s", strrchr(to, '/') + 1, nv > 0 ? " (SD card: " : "", nv > 0 ? strerror(err) : "", nv > 0 ? ")" : "");
    result(l1, l2, l3);
}

/*
 * A recording whose recorder never finished (a power cut, the battery out): its file plays up to its last header
 * (keep_header). Its sizes are made to cover what was written, and it is kept, as it may not belong to a video that
 * survived. Returns how many.
 */
static int recover(void) {
    DIR *d = opendir(data_dir());
    int n = 0;
    if (!d) return 0;
    for (struct dirent *e; (e = readdir(d));) {
        int pid, end = 0;
        if (sscanf(e->d_name, "dvr-%d.part%n", &pid, &end) < 1 || !end || e->d_name[end] || pid == getpid()) continue;
        if (kill(pid, 0) == 0 || errno != ESRCH) continue;           /* still recording */
        char p[TGC_PATH_MAX], name[64], where[160];
        struct stat st;
        uint8_t h[BODY];
        tgc_join(p, sizeof p, data_dir(), e->d_name);
        const int fd = open(p, O_RDWR | O_CLOEXEC);
        if (fd < 0 || fstat(fd, &st) < 0 || pread(fd, h, sizeof h, 0) != (ssize_t)sizeof h || memcmp(h, "RIFF", 4) ||
            memcmp(h + 36, "JUNK", 4) || st.st_size < BODY) {
            if (fd >= 0) close(fd);
            unlink(p);                                               /* nothing usable was written */
            continue;
        }
        const uint32_t junk = h[40] | h[41] << 8 | h[42] << 16 | (uint32_t)h[43] << 24;
        const off_t data_at = 44 + (off_t)junk + 8;
        uint8_t sz[4];
        if (data_at <= st.st_size) {
            wav_le(sz, (uint32_t)((st.st_size - data_at) & ~(off_t)1), 4);
            if (pwrite(fd, sz, 4, data_at - 4) != 4) { /* the header's own size stays */ }
            wav_le(sz, (uint32_t)(st.st_size - 8), 4);
            if (pwrite(fd, sz, 4, 4) != 4) { /* idem */ }
            fsync(fd);
        }
        close(fd);
        struct tm tm;
        localtime_r(&st.st_mtime, &tm);
        strftime(name, sizeof name, "dvr-recovered-%Y%m%d-%H%M%S.WAV", &tm);
        keep(p, name, where, sizeof where);
        tgc_log('W', LOG, "a recording that was cut off: kept %s", where);
        n++;
    }
    closedir(d);
    return n;
}

/* 1: an event read; 0: none now; -1: the other end is gone */
static int next_event(event_t *e) {
    static uint8_t b[sizeof *e];
    static size_t have;
    while (have < sizeof b) {
        const ssize_t n = read(0, b + have, sizeof b - have);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return errno == EAGAIN ? 0 : -1;
        if (!n) return -1;
        have += (size_t)n;
    }
    memcpy(e, b, sizeof *e);
    have = 0;
    return 1;
}

int dvr_record(void) {
    char part[TGC_PATH_MAX], name[48];
    event_t e;
    const char *why = "";
    signal(SIGPIPE, SIG_IGN);
    tgc_mkdirs(data_dir(), 0755);
    snprintf(name, sizeof name, "dvr-%d.part", (int)getpid());
    tgc_join(part, sizeof part, data_dir(), name);
    if (read(0, &e, sizeof e) != sizeof e || e.kind != EV_START) return 2;
    fcntl(0, F_SETFL, O_NONBLOCK);
    D.out = open(part, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (D.out < 0 || lseek(D.out, BODY, SEEK_SET) < 0) { tgc_log('E', LOG, "%s: %s", part, strerror(errno)); return 1; }
    D.origin = e.mono_ns - TG_DVR_PAD_MS * 1000000LL;
    D.src = e.value;
    D.card = newest_video(D.before, sizeof D.before) == 0;
    D.before_size = video_size(D.before);
    tgc_log('I', LOG, "the video starts (%s), after %s", D.src == SRC_ANALOG ? "analog" : "O4", !D.card ? "? (no card)" : D.before[0] ? D.before : "none");
    int64_t stop = 0, space = 0;
    while (!stop) {
        if (D.pcm < 0 && mono_ns() >= D.retry) pcm_try();
        if (D.pcm >= 0) pcm_take();
        struct pollfd p[2] = { { 0, POLLIN, 0 }, { D.pcm, POLLIN, 0 } };
        poll(p, D.pcm >= 0 ? 2 : 1, 50);
        int r;
        while ((r = next_event(&e)) > 0) {
            if (e.kind == EV_TIME && D.ntimes < TIMES_MAX) g_times[D.ntimes++] = (double)(e.mono_ns - D.origin) / 1e9 - e.value / 1e3;
            if (e.kind == EV_STOP || e.kind == EV_IDLE) { stop = e.mono_ns; if (e.kind == EV_STOP) D.stop = stop; break; }
        }
        if (r < 0) { stop = mono_ns(); why = "the goggles' UI ended"; }
        if (D.write_err) { stop = mono_ns(); why = "storage error"; }
        if (!stop) keep_header();
        if (!stop && mono_ns() >= space) {
            struct statvfs v;
            space = mono_ns() + 2000000000LL;
            if (fstatvfs(D.out, &v) == 0 && (uint64_t)v.f_bavail * v.f_frsize < TG_DVR_MIN_FREE_MB * 1000000ULL) { stop = mono_ns(); why = "storage full"; }
        }
    }
    if (D.pcm >= 0) pcm_take();
    clock_end(mono_ns());
    pcm_drop();
    /* the source closes its file shortly after the stop; the video is on the card then */
    for (int64_t end = mono_ns() + TG_DVR_NAME_WAIT_MS * 1000000LL; !*why && e.kind != EV_IDLE && mono_ns() < end;) {
        struct pollfd p = { 0, POLLIN, 0 };
        poll(&p, 1, 100);
        if (next_event(&e) < 0) break;
    }
    save(part, why);
    close(D.out);
    recover();
    return 0;
}
