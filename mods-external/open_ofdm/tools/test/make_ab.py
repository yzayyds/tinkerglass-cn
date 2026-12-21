# SPDX-License-Identifier: AGPL-3.0-or-later
"""Build 'two goggles' test clips with known truth from one source recording.

The frames of the source are taken as a 60 fps broadcast. A imitates the DJI recorder, B the Goggle 2."""
import json
import os
import sys
from fractions import Fraction

import av
import cv2
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import dvrlib as lib


def encode(path, w, h, pts, frames, rate, crf=20, tb=90000, codec='libx264'):
    """Write frames with exactly the timestamps pts (seconds)."""
    with av.open(path, 'w') as c:
        s = c.add_stream(codec, rate=60, options={'preset': 'veryfast', 'crf': str(crf), 'maxrate': rate, 'bufsize': rate})
        s.width, s.height, s.pix_fmt = w, h, 'yuv420p'
        s.codec_context.time_base = s.time_base = Fraction(1, tb)
        s.codec_context.max_b_frames = 0
        for t, f in zip(pts, frames):
            v = av.VideoFrame.from_ndarray(f, format='bgr24').reformat(format='yuv420p')
            v.pts, v.time_base = int(round(t * tb)), Fraction(1, tb)
            for p in s.encode(v):
                c.mux(p)
        for p in s.encode():
            c.mux(p)


def breakup(f, rng, kind):
    """Noise like lost packets: a band of grey noise, or scattered specks. Returns picture and area share."""
    h, w = f.shape[:2]
    f = f.copy()
    if kind == 'band':
        y0 = int(rng.integers(0, h * 3 // 4))
        y1 = min(h, y0 + int(rng.integers(h // 10, h // 3)))
        nz = rng.integers(40, 215, ((y1 - y0) // 4 + 2, w // 4 + 2), np.uint8)
        nz = cv2.resize(nz, None, fx=4, fy=4, interpolation=cv2.INTER_NEAREST)[:y1 - y0, :w]
        f[y0:y1] = nz[..., None]
        return f, (y1 - y0) / h
    c, n = h // 18, int(rng.integers(10, 60))
    mask = np.zeros((h, w), bool)
    for _ in range(n):
        x, y = int(rng.integers(0, w - c)), int(rng.integers(0, h - c))
        nz = rng.integers(30, 225, (c // 4 + 1, c // 4 + 1), np.uint8)
        f[y:y + c, x:x + c] = cv2.resize(nz, None, fx=4, fy=4, interpolation=cv2.INTER_NEAREST)[:c, :c, None]
        mask[y:y + c, x:x + c] = True
    return f, float(mask.mean())


def make(src, outdir, name, start=0, n=1800, a=(0, 1800), b=(0, 1800), seed=1, b_shape='16:9', b_drop=0.01,
         b_cfr=False, a_kind='dji', brk=(0.02, 0.02), src_b=None, start_b=None):
    rng = np.random.default_rng(seed)

    def load(path, st):
        # the source file repeats pictures itself; a repeat changes far less than the frames around it
        sm, _, _ = lib.read_all(path, (320, 180), start=st, dur=n / 30)
        d = np.array([1e3] + [cv2.absdiff(x, y).mean() for x, y in zip(sm[1:], sm[:-1])])
        usual = np.array([np.median(d[max(0, i - 15):i + 16]) for i in range(len(d))])
        rep = d < 0.35 * usual
        out = []
        for k, f in enumerate(lib.Reader(path, (1280, 720), pix='bgr24', start=st)):
            if k >= len(rep):
                break
            if rep[k]:
                continue
            out.append(cv2.imencode('.jpg', f, [cv2.IMWRITE_JPEG_QUALITY, 96])[1])     # keeps memory small
            if len(out) >= n:
                break
        return out
    SA = load(src, start)
    SB = load(src_b or src, start if start_b is None else start_b) if src_b or start_b is not None else SA
    ia = list(range(a[0], min(a[1], len(SA))))
    if a_kind == 'dji':       # 50 of 60 frames, on a 20 ms grid with odd gaps that have nothing to do with the content
        ia = [i for i in ia if i % 6 != 5 and rng.random() > 0.01]
        gaps = rng.choice([0.02, 0.04, 0.06], len(ia), p=[0.876, 0.118, 0.006])
        gaps[0] = 0
        ta = np.cumsum(gaps)
    else:
        ta = np.arange(len(ia)) / 60
    ib = [i for i in range(b[0], min(b[1], len(SB))) if rng.random() >= b_drop]
    tb = np.arange(len(ib)) / 60 if b_cfr else (np.array(ib) - ib[0]) / 60
    sh = [np.zeros(len(ia)), np.zeros(len(ib))]

    def damage(S, idx, rate, share, look, r):
        left = 0
        for k, i in enumerate(idx):
            f = look(cv2.imdecode(S[i], cv2.IMREAD_COLOR), i)
            if left == 0 and r.random() < rate / 3:
                left = int(r.integers(1, 6))
            if left:
                left -= 1
                f, share[k] = breakup(f, r, 'band' if r.random() < .5 else 'specks')
            yield f

    lut = np.clip(255 * (np.arange(256) / 255.0) ** 0.8 * 1.05 + 4, 0, 255).astype(np.uint8)
    rn = np.random.default_rng(seed + 100)

    def look_b(f, i):
        f = cv2.LUT(f, lut).astype(np.float32) * np.float32([1.12, 1.0, 0.88])
        f = cv2.GaussianBlur(f, (0, 0), 0.8) + cv2.resize(rn.normal(0, 5, (360, 640)).astype(np.float32), (1280, 720))[..., None]
        return np.clip(f, 0, 255).astype(np.uint8)

    def finish_b(frames):
        for k, f in enumerate(frames):
            i = ib[k]
            if b_shape == '4:3':        # a 4:3 camera shown with bars here, stretched to 16:9 by the other goggle
                g = np.zeros_like(f)
                g[:, 160:1120] = cv2.resize(f, (960, 720))
                f = g
            f = np.ascontiguousarray(f)
            for s, xy in (('%02d:%02d' % (i // 3600, i // 60 % 60), (60, 90)), ('LQ 99', (560, 60)),
                          ('4.%02dV' % (i // 90 % 100), (1000, 690)), ('OSD', (90, 600))):
                cv2.putText(f, s, xy, cv2.FONT_HERSHEY_SIMPLEX, 1.1, (255, 255, 255), 3, cv2.LINE_AA)
            yield f
    pa, pb = os.path.join(outdir, name + '_A.mov'), os.path.join(outdir, name + '_B.ts')
    ra, rb = np.random.default_rng(seed + 1), np.random.default_rng(seed + 2)
    encode(pa, 1920, 1080, ta, (cv2.resize(f, (1920, 1080)) for f in damage(SA, ia, brk[0], sh[0], lambda f, i: f, ra)), '20M')
    encode(pb, 1280, 720, tb, finish_b(damage(SB, ib, brk[1], sh[1], look_b, rb)), '12M')
    with open(os.path.join(outdir, name + '.json'), 'w') as f:
        json.dump(dict(ia=ia, ib=ib, share_a=sh[0].tolist(), share_b=sh[1].tolist(), b_cfr=b_cfr), f)
    return pa, pb
