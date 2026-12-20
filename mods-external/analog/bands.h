// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * bands.h — Shared 5.8 GHz analog FPV band/channel table and Sparrow2 tunable range.
 */
#ifndef ANALOG_BANDS_H
#define ANALOG_BANDS_H

#define ANALOG_BANDS     11
#define ANALOG_COMMON    5              /* A B E F R */
#define ANALOG_RADIO_MIN 5470           /* Sparrow2 receiver tunable range (view/service.c) */
#define ANALOG_RADIO_MAX 5969
#define ANALOG_SCAN_MIN  5472           /* scan frequency window (view/scan.c) */
#define ANALOG_SCAN_MAX  5967

static const char ANALOG_BAND_LETTER[ANALOG_BANDS + 1] = "ABEFRLDUOHX";
static const unsigned short ANALOG_MHZ[ANALOG_BANDS][8] = {
    { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 }, /* A */
    { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 }, /* B */
    { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 }, /* E */
    { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 }, /* F */
    { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 }, /* R */
    { 5333, 5373, 5413, 5453, 5493, 5533, 5573, 5613 }, /* L */
    { 5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621 }, /* D */
    { 5325, 5348, 5371, 5394, 5417, 5440, 5463, 5486 }, /* U */
    { 5474, 5492, 5510, 5528, 5546, 5564, 5582, 5600 }, /* O */
    { 5653, 5703, 5753, 5803, 5853, 5903, 5953, 6003 }, /* H */
    { 4990, 5020, 5050, 5080, 5110, 5140, 5170, 5200 }, /* X */
};

static inline const char *analog_band_name(int band)
{
    static const char *const NAMES[ANALOG_BANDS] = {
        "Boscam A", "Boscam B", "Boscam E", "Fatshark", "Raceband",
        "Lowband", "Band D", "Band U", "Band O", "Band H", "Band X",
    };
    return band >= 0 && band < ANALOG_BANDS ? NAMES[band] : "Unknown";
}

static inline int analog_band_index(char letter)
{
    for (int i = 0; i < ANALOG_BANDS; i++)
        if (ANALOG_BAND_LETTER[i] == letter) return i;
    return -1;
}

static inline int analog_tunable(int band, int ch)
{
    return band >= 0 && band < ANALOG_BANDS && ch >= 0 && ch < 8 &&
           ANALOG_MHZ[band][ch] >= ANALOG_RADIO_MIN && ANALOG_MHZ[band][ch] <= ANALOG_RADIO_MAX;
}

#endif /* ANALOG_BANDS_H */
