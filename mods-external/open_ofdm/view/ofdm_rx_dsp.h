/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The host's half of the DSP engine, see ofdm_rx_dsp.c. Its ofdm_frontend_t is its own: never pass it to another receiver. */
#ifndef OFDM_RX_DSP_H
#define OFDM_RX_DSP_H
#include "ofdm_rx.h"

ofdm_frontend_t  *ofdm_dsp_create(ofdm_band_t band);
void              ofdm_dsp_destroy(ofdm_frontend_t *fe);
/* One demodulated symbol (hook/s2/s2_usb_proto.h, struct s2_ofdm_sym_pkt); rows and frames come on the caller's thread. */
void              ofdm_dsp_push(ofdm_frontend_t *fe, uint32_t sym_idx, uint8_t ph, uint8_t flags,
                                uint16_t inner_q15, uint16_t evm_q15, float band_pwr,
                                const int16_t dl_iq[6], const uint8_t nib[448],
                                ofdm_frame_cb_t on_frame, void *ctx);
void              ofdm_dsp_set_row_cb(ofdm_frontend_t *fe, ofdm_row_cb_t on_row, void *ctx);
void              ofdm_dsp_came(ofdm_frontend_t *fe, uint64_t t_us);      /* ofdm_frontend_came */
uint64_t          ofdm_dsp_row_came(const ofdm_frontend_t *fe);
/* != 0: the cells of a symbol received badly are marked OFDM_DOUBT_SIGN, for drawing them soft (ofdm_blocks.h soft);
 * 4: and all with how badly, OFDM_SYMBOL_* (ofdm_mode.h), for hiding broken blocks (ofdm_conceal.h) */
void              ofdm_dsp_set_doubt(ofdm_frontend_t *fe, int on);
/* 1: "DSP 4 antennas (upstream)", earlynerd's firmware of 67d9f44 (ant4u/): as his view of that commit, the share on the
 * axes his AP sends (flag 0x20) is used to tell the symbols' kinds, and a picture begun on schedule counts a symbol as
 * bad from -10.7 dB on instead of -13 dB while the header sequences are known. 0 (the default): unchanged. */
void              ofdm_dsp_set_upstream(ofdm_frontend_t *fe, int on);
void              ofdm_dsp_status(const ofdm_frontend_t *fe, ofdm_status_t *out);
const ofdm_osd_t *ofdm_dsp_osd(const ofdm_frontend_t *fe);

/* Since the start: what went wrong with the number of symbols in a picture, and what was done about it */
typedef struct {
    uint64_t short_pics, lost_pics;     /* pictures that ended with cells missing; with more than a row of them */
    uint64_t saved_pics, kept;          /* pictures with symbols that were kept although they look like none; these symbols */
    uint64_t gap_pics, filled;          /* pictures with skipped symbols, their place kept; these symbols */
    uint64_t twice;                     /* symbols that came again, left out */
    uint64_t ph_odd, ph_turns;          /* symbols whose pilot phase was not the one due; times the count was changed */
} ofdm_dsp_count_t;
void ofdm_dsp_count(const ofdm_frontend_t *fe, ofdm_dsp_count_t *out);
/* Of the symbol pushed last: 1 bad (so the radio says, or worse than -13 dB in a picture), 0 good, -1 none of a picture's;
 * err: its error by its power, 0 outside of one */
int ofdm_dsp_last(const ofdm_frontend_t *fe, double *err);

extern const ofdm_rx_t OFDM_RX_DSP;

#endif
