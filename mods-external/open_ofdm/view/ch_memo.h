/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The channel the goggles come back to, in TG_DATA_DIR/open_ofdm.conf: the picker (channels.c) writes the one chosen in
 * the list, the viewer the one it has a picture on after UP/DOWN. The viewer writes after CH_SAVE_US of lock with
 * pictures coming and only when it differs from the stored one: never at a key press, never without a signal. Other
 * keys of the file stay. */
#ifndef OFDM_CH_MEMO_H
#define OFDM_CH_MEMO_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CH_SAVE_US   3000000u   /* lock without a break */
#define CH_SAVE_PICS 20u        /* pictures shown in it, at least */
#define CH_NOTICE_US 2000000u   /* "R5 · 5806 MHz" after a channel change in the picture */

/* the band in the file: 0 not known, 1 narrow, 2 wide (as the scan file's hit) */
static inline const char *ch_band_word(int b) { return b == 1 ? "narrow" : b == 2 ? "wide" : ""; }

/* a key's value where a line begins; NULL when not there */
static inline const char *ch_conf_value(const char *text, const char *key) {
    const size_t k = strlen(key);
    for (const char *p = text; p && *p;) {
        if (!strncmp(p, key, k) && p[k] == '=') return p + k + 1;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return NULL;
}

/* freq 0 when the file has none */
static inline void ch_conf_get(const char *text, int *freq, int *band) {
    const char *f = text ? ch_conf_value(text, "freq_mhz") : NULL, *b = text ? ch_conf_value(text, "band") : NULL;
    *freq = f ? atoi(f) : 0;
    *band = !b ? 0 : !strncmp(b, "narrow", 6) ? 1 : !strncmp(b, "wide", 4) ? 2 : 0;
}

static inline int ch_conf_ours(const char *p, size_t len) {
    return (len >= 8 && !strncmp(p, "channel=", 8)) || (len >= 9 && !strncmp(p, "freq_mhz=", 9)) ||
           (len >= 5 && !strncmp(p, "band=", 5));
}

/* The new file into out: channel, freq_mhz and band, then old's other lines as they were. band 0 keeps the old band when
 * the frequency stays, else there is none (it belonged to another transmitter). Its length, -1: no room. */
static inline int ch_conf_merge(char *out, size_t n, const char *old, const char *label, int freq, int band) {
    int old_freq, old_band;
    ch_conf_get(old, &old_freq, &old_band);
    if (!band && old_freq == freq) band = old_band;
    int w = snprintf(out, n, "channel=%s\nfreq_mhz=%d\n%s%s%s", label, freq, band ? "band=" : "", ch_band_word(band), band ? "\n" : "");
    if (w < 0 || (size_t)w >= n) return -1;
    for (const char *p = old ? old : ""; *p;) {
        const char *e = strchr(p, '\n');
        const size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len && !ch_conf_ours(p, len)) {
            if ((size_t)w + len + 2 > n) return -1;
            memcpy(out + w, p, len);
            w += (int)len;
            out[w++] = '\n';
            out[w] = 0;
        }
        p += len;
        if (*p) p++;
    }
    return w;
}

/* When to write. Fed every few 100 ms with what the receiver has now: channel index, band (1 narrow, 2 wide), lock,
 * pictures shown since the tune; saved_*: what the file has. 1: write (ch, band) now, once for this lock. */
typedef struct { int ch, band, done; uint64_t since, pics0; } ch_save_t;
#define CH_SAVE_INIT ((ch_save_t){ .ch = -1 })

static inline int ch_save_step(ch_save_t *s, uint64_t now, int ch, int band, int locked, uint64_t pics, int saved_ch, int saved_band) {
    if (!locked || ch < 0 || band <= 0 || ch != s->ch || band != s->band || pics < s->pics0) {
        *s = (ch_save_t){ .ch = locked ? ch : -1, .band = band, .since = now, .pics0 = pics };
        return 0;
    }
    if (s->done || now - s->since < CH_SAVE_US || pics - s->pics0 < CH_SAVE_PICS) return 0;
    s->done = 1;
    return ch != saved_ch || band != saved_band;
}

/* "R5 · 5806 MHz"; sep between the two (" \xC2\xB7 ", or " - " for a font without the dot) */
static inline void ch_notice_text(char *out, size_t n, const char *label, int freq_mhz, const char *sep) {
    snprintf(out, n, "%s%s%d MHz", label, sep ? sep : " ", freq_mhz);
}

/* view.c: 1 while the notice of the last UP/DOWN retune is due (CH_NOTICE_US), with its text. For the HUD thread. */
int ofdm_ch_notice(char *out, size_t n, const char *sep);

#endif /* OFDM_CH_MEMO_H */
