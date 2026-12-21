# SPDX-License-Identifier: AGPL-3.0-or-later
"""Render phone slow-motion clips of a goggles lens with a known delay."""
import json
import os
import sys

import cv2
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_ab import encode

DT = 0.0001       # step of the simulation, s


def noise_img(rng, h, w, s, lo, hi):
    n = rng.random((h // s + 2, w // s + 2)).astype(np.float32)
    return lo + (hi - lo) * cv2.resize(n, (w, h), interpolation=cv2.INTER_CUBIC).clip(0, 1)


def make(path, lat_ms, seed=1, n_flash=20, period=0.8, w=960, h=540, fps=240.0, rise=0.001, flicker=0.3, mains=100.0,
         direct=0.25, ae=True, shake=3.0, noise=2.5, readout=3.0, expo=1 / 480, tb=600, portrait=False, quad_fps=60.0, drop=0.0,
         lens_at=(0.66, 0.55), lens_r=0.28, quad_ae=True):
    rng = np.random.default_rng(seed)
    T = 1.0 + n_flash * period + 0.6
    N = int(T / DT)
    ts = np.arange(N) * DT
    # lamp: switched at random moments, on first
    sw = 0.8 + np.arange(n_flash) * period + rng.uniform(-0.08, 0.08, n_flash)
    state = (np.searchsorted(sw, ts, 'right') % 2).astype(np.float32)
    k = max(1, int(rise / 0.8 / DT))          # straight ramp: 10-90 % takes `rise`
    lamp = np.convolve(np.pad(state, (k, 0), 'edge'), np.ones(k) / k, 'valid')[:N]
    flick = 1 - flicker * 0.5 * (1 + np.cos(2 * np.pi * mains * ts))
    amb = 0.02
    light = lamp * flick + amb
    mid = k / 2 * DT                          # the lamp's own 50 % point after the switch
    ci = np.concatenate([[0], np.cumsum(light)]) * DT

    def mean(t0, t1):
        a, b = np.clip(t0 / DT, 0, N), np.clip(t1 / DT, 0, N)
        return (np.interp(b, np.arange(N + 1), ci) - np.interp(a, np.arange(N + 1), ci)) / np.maximum(t1 - t0, 1e-9)

    # quad camera: 60 fps, rolling over 12 ms, 6 ms exposure; the panel shows row y `proc` after it was read
    BAND = 24
    ys = (np.arange(BAND) + 0.5) / BAND
    qe, qr = 0.006, 0.012
    nf = int(T * quad_fps) + 4
    phase = rng.uniform(0, 1 / quad_fps)
    read = phase + np.arange(-2, nf - 2)[:, None] / quad_fps + ys[None] * qr        # frames x bands, end of exposure
    val = mean(read - qe, read)
    if quad_ae:     # overexposed at first, settles within 0.2 s
        g = np.ones(nf)
        for i in range(1, nf):
            tgt = 0.6 / max(val[i - 1].mean(), 0.12)
            g[i] = g[i - 1] * (max(min(tgt, 2.5), 0.5) / g[i - 1]) ** 0.12
        val = np.clip(val * g[:, None], 0, 1.0)

    def panel(t, b, proc):
        f = np.floor((t - proc - read[0, b]) * quad_fps + 1e-9).astype(int)
        return val[np.clip(f, 0, nf - 1), b]

    def truths(proc):
        out = []
        for s in sw:
            t = s + np.arange(-0.02, 0.16, 0.0002)
            p = np.mean([panel(t, b, proc) for b in range(BAND)], axis=0)
            lo, up = p[:60].mean(), p[(t > s + 0.10) & (t < s + 0.14)].mean()
            # level right after the change, as the picture then drifts with the camera's exposure
            z = (p - lo) / (up - lo)
            c = np.convolve(z, np.ones(5) / 5, 'same')
            j = np.flatnonzero(c >= 0.5)
            out.append(1000 * (t[j[0]] - s - mid))
        return np.array(out)
    # choose the processing time so that the median of the flashes is the wanted delay
    proc = lat_ms / 1000
    for _ in range(12):
        proc -= (np.median(truths(proc)) - lat_ms) / 1000 * 0.8
    truth = truths(proc)

    # still parts of the scene
    M = 60
    W2, H2 = w + 2 * M, h + 2 * M
    table = noise_img(rng, H2, W2, 90, 0.25, 0.7) * noise_img(rng, H2, W2, 7, 0.75, 1.0)
    cx, cy, r = int(lens_at[0] * w) + M, int(lens_at[1] * h) + M, int(lens_r * min(w, h) * 1.2)
    yy, xx = np.mgrid[0:H2, 0:W2]
    rr = np.hypot(xx - cx, yy - cy)
    soft = np.clip((r - rr) / 6 + 0.5, 0, 1).astype(np.float32)
    body = (rr < r * 1.45)
    table[body] = 0.05
    view = noise_img(rng, H2, W2, 40, 0.15, 0.95) * noise_img(rng, H2, W2, 12, 0.6, 1.0)
    view *= np.clip(1.15 - 0.5 * (rr / r) ** 2, 0.2, 1)
    band_of = np.clip((yy - (cy - r)) / (2 * r) * BAND, 0, BAND - 1).astype(int)
    glass = noise_img(rng, H2, W2, 120, 0.6, 1.0) * direct * 0.5

    n = int((T - 0.05) * fps)
    t = 0.01 + np.arange(n) / fps
    keep = rng.random(n) >= drop
    walk = np.cumsum(rng.normal(0, 1, (n, 2)), axis=0)
    walk = np.array([np.convolve(walk[:, i], np.ones(60) / 60, 'same') for i in (0, 1)]).T
    walk = walk / (np.abs(walk).max() + 1e-9) * shake * 4 + shake * 0.4 * np.column_stack([np.sin(2 * np.pi * 8 * t), np.cos(2 * np.pi * 9.3 * t)])
    walk = np.clip(walk, -M + 2, M - 2)
    rows = np.arange(h) / h

    def frames():
        g = 1.6 if ae else 1.0
        hist = []
        for i in range(n):
            ta = t[i] + rows * readout / 1000
            room = mean(ta, ta + expo).astype(np.float32)               # per row of the phone picture
            m = np.float32([[1, 0, M + walk[i, 0]], [0, 1, M + walk[i, 1]]])
            wp = lambda a: cv2.warpAffine(a, m, (w, h), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP)
            # the panel as seen during the exposure of each phone row: mean of three moments
            row_band = np.clip(((np.arange(h) + M + walk[i, 1]) - (cy - r)) / (2 * r) * BAND, 0, BAND - 1).astype(int)
            pv = np.mean([panel(ta + expo * q, row_band, proc) for q in (0.15, 0.5, 0.85)], axis=0).astype(np.float32)
            s = wp(soft)
            x = wp(table) * room[:, None] * (1 - s) + s * (wp(view) * pv[:, None] * 0.8 + wp(glass) * room[:, None])
            if ae:          # phone exposure: sees the picture 40 ms late, then follows slowly
                hist.append(float(x[::16, ::16].mean()))
                past = hist[max(0, len(hist) - 10)]
                g *= (np.clip(0.22 / max(past, 0.01), 0.7, 5.0) / g) ** (1 / (0.12 * fps))
            x = np.clip(x * g, 0, 1) ** (1 / 2.2) * 255
            x = x + cv2.resize(rng.normal(0, noise, (h // 2, w // 2)).astype(np.float32), (w, h))
            x = np.clip(x, 0, 255).astype(np.uint8)
            if keep[i]:
                yield cv2.merge([cv2.convertScaleAbs(x, alpha=0.93), x, x])
    encode(path, w, h, np.round(t[keep] * tb) / tb, frames(), '40M', crf=22, tb=tb)
    json.dump(dict(truth=truth.tolist(), switch=(sw + mid).tolist(), median=float(np.median(truth)), proc=1000 * proc,
                   lens=[cx - M - r, cy - M - r, 2 * r, 2 * r], readout=readout), open(path + '.json', 'w'))
