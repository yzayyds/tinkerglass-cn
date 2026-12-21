/* The USB receiver's ALSA capture device. SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef DVRAUDIO_PCM_H
#define DVRAUDIO_PCM_H
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <sound/asound.h>

#include "tg_zoladkow_dvraudio_contract.h"
#include "tgc.h"

/* The first USB sound card that records: its number, or -1 */
static int find_card(char *usbid, size_t n) {
    for (int c = 0; c < 8; c++) {
        char abs[96], p[TGC_PATH_MAX];
        snprintf(abs, sizeof abs, TG_MIC_PROC_DIR "/card%d/usbid", c);
        tgc_path(p, sizeof p, abs);
        if (tgc_read(p, usbid, n) <= 0) continue;
        usbid[strcspn(usbid, "\r\n")] = 0;
        snprintf(abs, sizeof abs, TG_MIC_DEV_DIR "/pcmC%dD0c", c);
        tgc_path(p, sizeof p, abs);
        if (tgc_exists(p)) return c;
    }
    return -1;
}

static void set_mask(struct snd_pcm_hw_params *h, int param, unsigned v) {
    struct snd_mask *m = &h->masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m, 0, sizeof *m);
    m->bits[v / 32] = 1u << (v % 32);
}

static void set_range(struct snd_pcm_hw_params *h, int param, unsigned min, unsigned max) {
    struct snd_interval *i = &h->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    i->min = min;
    i->max = max;
    i->integer = 1;
}

static int configure(int fd, unsigned format, int channels) {
    struct snd_pcm_hw_params h;
    memset(&h, 0, sizeof h);
    for (size_t i = 0; i < sizeof h.masks / sizeof h.masks[0]; i++) memset(&h.masks[i], 0xff, sizeof h.masks[i]);
    for (size_t i = 0; i < sizeof h.intervals / sizeof h.intervals[0]; i++) h.intervals[i].max = ~0u;
    h.rmask = ~0u;
    h.info = ~0u;
    set_mask(&h, SNDRV_PCM_HW_PARAM_ACCESS, (unsigned)SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    set_mask(&h, SNDRV_PCM_HW_PARAM_FORMAT, format);
    set_range(&h, SNDRV_PCM_HW_PARAM_CHANNELS, (unsigned)channels, (unsigned)channels);
    set_range(&h, SNDRV_PCM_HW_PARAM_RATE, TG_MIC_RATE, TG_MIC_RATE);
    /* up to a second of buffer, which the kernel maximises: drawing a frame must not lose sound */
    set_range(&h, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, TG_MIC_RATE / 100, TG_MIC_RATE / 10);
    set_range(&h, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, TG_MIC_RATE / 10, TG_MIC_RATE);
    return ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &h);
}

/* Opens and prepares the card: the fd, or -1 with the failed step. The first read starts the capture.
 * Menu programs and the preload's children run as dji_services: DJI's SELinux policy allows that
 * domain HW_PARAMS and PREPARE but not START, READI_FRAMES or DROP; read() is allowed. */
static int pcm_open(int card, int *channels, int *bytes, const char **step) {
    static const struct { unsigned format; int bytes, channels; } TRY[] = {
        { (unsigned)SNDRV_PCM_FORMAT_S24_3LE, 3, 2 }, { (unsigned)SNDRV_PCM_FORMAT_S16_LE, 2, 2 },
        { (unsigned)SNDRV_PCM_FORMAT_S24_3LE, 3, 1 }, { (unsigned)SNDRV_PCM_FORMAT_S16_LE, 2, 1 },
    };
    char abs[96], p[TGC_PATH_MAX];
    snprintf(abs, sizeof abs, TG_MIC_DEV_DIR "/pcmC%dD0c", card);
    tgc_path(p, sizeof p, abs);
    *step = "open";
    const int fd = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    *step = "format";
    size_t i = 0;
    while (i < sizeof TRY / sizeof TRY[0] && configure(fd, TRY[i].format, TRY[i].channels)) i++;
    if (i < sizeof TRY / sizeof TRY[0]) {
        *channels = TRY[i].channels;
        *bytes = TRY[i].bytes;
        *step = "start";
        if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) == 0) return fd;
    }
    const int err = errno;
    close(fd);
    errno = err;
    return -1;
}

#endif
