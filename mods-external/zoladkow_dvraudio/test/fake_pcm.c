/* A pretended ALSA capture device (linked with --wrap=ioctl,--wrap=read,--wrap=close): stereo 24 bit only, as the DJI Mic
 * receiver, in real time. Refuses the ioctls DJI's SELinux policy refuses: read() starts the capture.
 * FAKE_PCM: tone, silence, gone (vanishes after 1 s), stall;
 * click: silence but for 2 ms at the monotonic times (s) of FAKE_CLICKS, and gone between the two of FAKE_AWAY.
 * FAKE_PPM: the receiver's clock this much fast (its samples come that much quicker than 48 kHz).
 * FAKE_XRUN: between these two monotonic times (s) every read fails with EPIPE, as when USB transfers fail. */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>

int __real_ioctl(int fd, unsigned long req, void *arg);
ssize_t __real_read(int fd, void *buf, size_t n);
static int pcm = -1, running;
static double t0;
static size_t given;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

int __wrap_ioctl(int fd, unsigned long req, ...) {
    va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
    if (req == SNDRV_PCM_IOCTL_HW_PARAMS) {
        struct snd_pcm_hw_params *h = arg;
        const unsigned f = SNDRV_PCM_FORMAT_S24_3LE, ch = h->intervals[SNDRV_PCM_HW_PARAM_CHANNELS - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
        if (!(h->masks[SNDRV_PCM_HW_PARAM_FORMAT].bits[f / 32] & (1u << (f % 32))) || ch != 2) { errno = EINVAL; return -1; }
        pcm = fd;
        return 0;
    }
    if (req == SNDRV_PCM_IOCTL_PREPARE) { running = 0; return 0; }
    if (((req >> 8) & 0xff) == 'A') { errno = EACCES; return -1; }
    return __real_ioctl(fd, req, arg);
}

int __real_close(int fd);
int __wrap_close(int fd) {
    if (fd == pcm) pcm = -1;          /* the number is another file's next */
    return __real_close(fd);
}

ssize_t __wrap_read(int fd, void *buf, size_t n) {
    if (pcm < 0 || fd != pcm) return __real_read(fd, buf, n);
    const char *mode = getenv("FAKE_PCM");
    if (!running) { running = 1; t0 = now(); given = 0; }
    double from, to;
    if (getenv("FAKE_AWAY") && sscanf(getenv("FAKE_AWAY"), "%lf,%lf", &from, &to) == 2 && now() > from && now() < to) { errno = ENODEV; return -1; }
    if (getenv("FAKE_XRUN") && sscanf(getenv("FAKE_XRUN"), "%lf,%lf", &from, &to) == 2 && now() > from && now() < to) { errno = EPIPE; return -1; }
    if (!strcmp(mode, "gone") && now() - t0 > 1) { errno = ENODEV; return -1; }
    const double rate = 48000 * (1 + (getenv("FAKE_PPM") ? atof(getenv("FAKE_PPM")) : 0) / 1e6);
    size_t have = !strcmp(mode, "stall") ? 0 : (size_t)((now() - t0) * rate) - given;
    if (!have) { errno = EAGAIN; return -1; }
    if (have > n / 6) have = n / 6;
    uint8_t *p = buf;
    for (size_t i = 0; i < have * 2; i++, p += 3) {       /* a square wave at half of full scale (-6 dB) */
        int32_t v = 0;
        if (!strcmp(mode, "click")) {
            const double at = t0 + (double)(given + i / 2) / rate;
            for (const char *c = getenv("FAKE_CLICKS"); c; c = strchr(c, ',') ? strchr(c, ',') + 1 : NULL)
                if (at >= atof(c) && at < atof(c) + 0.002) v = 0x400000;
        } else v = strcmp(mode, "silence") ? (((given + i / 2) / 48) % 2 ? 0x400000 : -0x400000) : 0;
        p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16);
    }
    given += have;
    return (ssize_t)(have * 6);
}
