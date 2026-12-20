/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RAW_STREAM_H
#define RAW_STREAM_H
#include "annexb.h"
#include "capture.h"

struct stream;
enum stream_format { STREAM_MPEGTS, STREAM_ANNEXB };

struct stream *stream_open(const char *ip, bool fix_hevc, enum stream_format format);
void stream_set_log(struct stream *s, const char *path);
void stream_close(struct stream *s);
enum codec stream_step(struct stream *s, struct raw_ring *ring);
#endif
