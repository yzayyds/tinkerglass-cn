/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* OpenOFDM channels the Sparrow2 can tune (5470..5969 MHz): Raceband, its E/F extras, and the Lowband from L4 up.
 * Frequencies as OpenOFDM goggles and fpvDROID (native/dsp/spectrum.h) use them; a channel 4 MHz off is ~240 OFDM bins
 * away and never locks. L1-L3 (5362..5436 MHz) are below the radio's range. */
#ifndef OFDM_CHANNELS_H
#define OFDM_CHANNELS_H
#include <string.h>

typedef struct { const char *label; int freq_mhz; const char *band; } ofdm_ch_t;

static const ofdm_ch_t OFDM_CH[] = {
    { "R1", 5658, "Raceband" }, { "R2", 5695, "Raceband" }, { "R3", 5732, "Raceband" }, { "R4", 5769, "Raceband" },
    { "R5", 5806, "Raceband" }, { "R6", 5843, "Raceband" }, { "R7", 5880, "Raceband" }, { "R8", 5917, "Raceband" },
    { "E1", 5705, "Extra" },    { "F1", 5740, "Extra" },    { "F2", 5760, "Extra" },    { "F4", 5800, "Extra" },
    { "L4", 5473, "Lowband" },  { "L5", 5510, "Lowband" },  { "L6", 5547, "Lowband" },  { "L7", 5584, "Lowband" },
    { "L8", 5621, "Lowband" },
};
#define OFDM_NUM_CH ((int)(sizeof(OFDM_CH) / sizeof(OFDM_CH[0])))

static inline int ofdm_ch_index(int freq_mhz) {
    for (int i = 0; i < OFDM_NUM_CH; i++)
        if (OFDM_CH[i].freq_mhz == freq_mhz) return i;
    return -1;
}

static inline const char *ofdm_ch_label(int freq_mhz) {
    int i = ofdm_ch_index(freq_mhz);
    return i < 0 ? "CH" : OFDM_CH[i].label;
}

/* UP/DOWN in the picture: the next channel of the same band (Raceband, Extra, Lowband) in the list's order, round at the
 * band's end; R1 goes to R8, not to L8 */
static inline int ofdm_ch_step(int idx, int delta) {
    if (idx < 0 || idx >= OFDM_NUM_CH) return 0;
    int first = idx, n = 0;
    while (first > 0 && !strcmp(OFDM_CH[first - 1].band, OFDM_CH[idx].band)) first--;
    while (first + n < OFDM_NUM_CH && !strcmp(OFDM_CH[first + n].band, OFDM_CH[idx].band)) n++;
    return first + (((idx - first + delta) % n) + n) % n;
}

/* The 5.8 GHz SRD band (5725..5875 MHz, EN 300 440): 0 inside, 1 at its edge (a 20 MHz signal reaches over it),
 * 2 outside. Shown in the channel list, nothing more. */
#define OFDM_SRD_LO   5725
#define OFDM_SRD_HI   5875
#define OFDM_SRD_HALF 10
static inline int ofdm_ch_srd(int freq_mhz) {
    if (freq_mhz < OFDM_SRD_LO || freq_mhz > OFDM_SRD_HI) return 2;
    return freq_mhz - OFDM_SRD_HALF < OFDM_SRD_LO || freq_mhz + OFDM_SRD_HALF > OFDM_SRD_HI;
}

#endif /* OFDM_CHANNELS_H */
