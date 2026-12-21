/*
 * How a video recorder tells the sound recorder (rec/record.c) about one recording: fixed-size messages on the
 * recorder's stdin, one recorder process for each recording. The recorder knows nothing of DJI: DJI's DVR is
 * one source (ui/hook.c), and another mod's recorder could be another (README, "Other recorders"). Not yet a
 * stable interface: it may change until a second source uses it.
 *
 *   EV_START   first, once: when the video's time begins, or a little before. value: the source (SRC_*), which
 *              picks how late its pictures are against their sound (contract.json, sync.late_ms_*).
 *   EV_TIME    optional, any number: the video's own time is `value` ms now. The beginning is taken from these
 *              when there are some (their median), else from EV_START.
 *   EV_STOP    the video's last picture is about now.
 *   EV_IDLE    the video file is closed: the recorder saves the sound and ends. A closed stdin counts as one.
 *
 * The sound is saved as DJI_nnnn.WAV next to the newest video files in DCIM on the SD card: a source that writes
 * its videos elsewhere will need a message that names its file.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef DVRAUDIO_EVENT_H
#define DVRAUDIO_EVENT_H
#include <stdint.h>
enum { EV_START = 1, EV_TIME, EV_STOP, EV_IDLE };
enum { SRC_O4 = 0, SRC_ANALOG = 1 };
/* In the mod's run folder: while it was written less than AWAKE_S seconds ago, ui/hook.c keeps the goggles awake */
#define AWAKE_FILE "awake"
#define AWAKE_S 3
typedef struct {
    int64_t mono_ns;       /* CLOCK_MONOTONIC when it happened */
    int32_t kind, value;
} event_t;
#endif
