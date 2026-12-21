# SPDX-License-Identifier: AGPL-3.0-or-later
"""Shared helpers: reading video with its real timestamps, writing video, drawing text."""
import json
import os
import re
import subprocess
import sys
import tempfile
import threading

import cv2
import numpy as np

# Colours are B, G, R
SURFACE = (25, 25, 25)
INK = (239, 239, 239)
INK2 = (156, 156, 156)
GRID = (58, 58, 58)
COL_A = (237, 140, 51)   # blue
COL_B = (36, 102, 231)   # orange

FONT = cv2.FontFace('sans') if hasattr(cv2, 'FontFace') else None


class ToolError(Exception):
    """A problem the user can do something about; printed without a traceback."""


def die(msg, code=2):
    print('ERROR: ' + msg, file=sys.stderr)
    sys.exit(code)


def text(img, s, org, size=24, color=INK, weight=400, align='left'):
    """Draw s with its baseline start (or end / centre) at org. Returns the width."""
    x, y = org
    if FONT is not None:
        w = cv2.getTextSize((10000, 10000), s, (0, 0), FONT, size, weight)[2]
        if align != 'left':
            x -= w if align == 'right' else w // 2
        cv2.putText(img, s, (int(x), int(y)), color, FONT, size, weight)
        return w
    sc, th = size / 30.0, max(1, int(round(size / 18 * (1.5 if weight > 500 else 1))))
    (w, _), _ = cv2.getTextSize(s, cv2.FONT_HERSHEY_DUPLEX, sc, th)
    if align != 'left':
        x -= w if align == 'right' else w // 2
    cv2.putText(img, s, (int(x), int(y)), cv2.FONT_HERSHEY_DUPLEX, sc, color, th, cv2.LINE_AA)
    return w


def probe(path):
    if not os.path.isfile(path):
        raise ToolError('no such file: %s' % path)
    r = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_streams',
                        '-show_format', '-of', 'json', path], capture_output=True, text=True)
    try:
        j = json.loads(r.stdout)
        s = j['streams'][0]
    except (ValueError, KeyError, IndexError):
        raise ToolError('ffprobe finds no video in %s: %s' % (path, r.stderr.strip()[-300:]))
    rot = 0
    for sd in s.get('side_data_list', []):
        if 'rotation' in sd:
            rot = int(round(float(sd['rotation']))) % 360
    w, h = int(s['width']), int(s['height'])
    try:
        n, d = [float(v) for v in s.get('sample_aspect_ratio', '1:1').split(':')]
        sar = n / d if n and d else 1.0
    except ValueError:
        sar = 1.0
    tb = [float(v) for v in s.get('time_base', '1/90000').split('/')]
    if rot in (90, 270):
        w, h, sar = h, w, 1 / sar
    return dict(path=path, w=w, h=h, rot=rot, sar=sar, codec=s.get('codec_name'), tb=tb[0] / tb[1],
                tags=j.get('format', {}).get('tags', {}))


class Reader:
    """Every frame ffmpeg can decode, in display order, scaled, with its real timestamp.

    No frame is doubled or dropped to fit a frame rate. self.pts is complete at the end."""

    def __init__(self, path, size=None, pix='gray', vf='', start=None, dur=None, hw=True):
        self.info = probe(path)
        self.w, self.h = size or (self.info['w'], self.info['h'])
        self.ch = 1 if pix == 'gray' else 3
        self.pts, self.errors = [], 0
        filt = ([vf] if vf else []) + (['scale=%d:%d:flags=area' % (self.w, self.h)] if size else [])
        filt.append('showinfo=checksum=0')
        cmd = ['ffmpeg', '-hide_banner', '-nostdin', '-nostats', '-loglevel', 'level+info']
        if hw and sys.platform == 'darwin':
            cmd += ['-hwaccel', 'videotoolbox']
        if start:
            cmd += ['-ss', '%.6f' % start]
        if dur:
            cmd += ['-t', '%.6f' % dur]
        cmd += ['-i', path, '-map', '0:v:0', '-vf', ','.join(filt), '-fps_mode', 'passthrough',
                '-f', 'rawvideo', '-pix_fmt', pix, '-']
        self.p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=1 << 22)
        self.t = threading.Thread(target=self._log, daemon=True)
        self.t.start()

    def _log(self):
        for line in self.p.stderr:
            m = re.search(rb'\bn: *\d+ +pts: *\S+ +pts_time: *(\S+)', line)
            if m:
                try:
                    self.pts.append(float(m.group(1)))
                except ValueError:
                    self.pts.append(float('nan'))
            elif b'[error]' in line or b'[fatal]' in line:
                self.errors += 1

    def __iter__(self):
        n = self.w * self.h * self.ch
        shape = (self.h, self.w) if self.ch == 1 else (self.h, self.w, 3)
        try:
            while True:
                b = self.p.stdout.read(n)
                if len(b) < n:
                    break
                yield np.frombuffer(b, np.uint8).reshape(shape)
        finally:
            self.close()

    def close(self):
        self.p.stdout.close()
        self.p.wait()
        self.t.join()


def read_all(path, size, **kw):
    """(frames, pts, reader), timestamps in seconds from the start of the file."""
    r = Reader(path, size, **kw)
    fr = [f.copy() for f in r]
    if len(fr) < 5:
        raise ToolError('%s: only %d frames can be decoded' % (path, len(fr)))
    pts = np.array(r.pts[:len(fr)], float)
    if len(pts) < len(fr) or not np.isfinite(pts).all():
        raise ToolError('%s: frames without a timestamp' % path)
    return np.array(fr), pts, r


class Writer:
    def __init__(self, path, w, h, fps, crf=18, preset='veryfast'):
        self.path = path
        self.log = tempfile.TemporaryFile()
        self.p = subprocess.Popen(
            ['ffmpeg', '-v', 'error', '-nostdin', '-y', '-f', 'rawvideo', '-pix_fmt', 'bgr24', '-s', '%dx%d' % (w, h),
             '-r', str(fps), '-i', '-', '-vf', 'scale=out_color_matrix=bt709:out_range=tv,'
             'setparams=range=tv:color_primaries=bt709:color_trc=bt709:colorspace=bt709',
             '-c:v', 'libx264', '-preset', preset, '-crf', str(crf), '-profile:v', 'high', '-pix_fmt', 'yuv420p',
             '-colorspace', 'bt709', '-color_primaries', 'bt709', '-color_trc', 'bt709',
             '-movflags', '+faststart', path], stdin=subprocess.PIPE, stderr=self.log)

    def write(self, img):
        try:
            self.p.stdin.write(img.tobytes())
        except BrokenPipeError:
            self._fail()

    def _fail(self):
        self.log.seek(0)
        raise ToolError('ffmpeg could not write %s: %s' % (self.path, self.log.read().decode()[-300:]))

    def close(self):
        self.p.stdin.close()
        if self.p.wait():
            self._fail()
