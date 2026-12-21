#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Compare the display delay of two goggles from two phone slow-motion clips.

Film (240 fps) through one lens of the goggles, with a piece of table or wall beside the lens in the picture,
while the quad camera looks into the same room. Switch the room light on and off about 10 times, at least one
second apart. One clip per goggles. The tool measures the time from the room getting bright (or dark) to the
picture in the lens getting bright (or dark).

The result is the whole way: quad camera, radio, goggles, display. The quad camera takes a picture every
16.7 ms, so single flashes scatter by about that much; the median of many flashes is the result, and the
difference between two goggles with the same quad is the difference of the goggles.
"""
import argparse
import json
import os
import sys

import cv2
import numpy as np

import dvrlib as lib
from dvrlib import ToolError

LONG = 320             # longer side of the analysis picture
CELL = 10              # cell size in it
PRE, POST = 0.45, 0.45  # seconds kept around a flash
MAXLAT = 0.160         # longest delay looked for
READOUT = 4.2          # ms: a 240 fps phone cannot need longer to read one picture


# ---------------------------------------------------------------- reading

def clean_times(pts, warn):
    """Real capture times. Phones write them on a coarse grid (often 1/600 s); where the frames are evenly
    spaced apart from that rounding, the even spacing is the better value."""
    gap = np.median(np.diff(pts))
    run = np.diff(pts)
    gap = run[(run > 0.5 * gap) & (run < 1.5 * gap)].mean()
    k = np.concatenate([[0], np.cumsum(np.maximum(1, np.round(run / gap)))])
    for _ in range(3):
        c = np.polyfit(k, pts, 1)
        gap2 = c[0]
        k2 = np.round((pts - pts[0]) / gap2)
        if np.all(np.diff(k2) >= 1):
            k = k2
        gap = gap2
    res = pts - np.polyval(c, k)
    if np.abs(res).max() < 0.3 * gap:           # a sensor runs on a steady clock; so little is rounding
        return np.polyval(c, k), gap
    if np.percentile(np.abs(res), 95) > 0.25 * gap:
        warn('the frame times wander by %.1f ms against an even 1/%.0f s spacing; the times in the file are used as they are'
             % (1000 * np.percentile(np.abs(res), 95), 1 / gap))
    return pts, gap


class Clip:
    def __init__(self, path, capture_fps=None):
        self.path, self.warnings = path, []
        info = lib.probe(path)
        s = LONG / max(info['w'], info['h'])
        self.size = (int(round(info['w'] * s)), int(round(info['h'] * s)))
        self.gray, self.pts, r = lib.read_all(path, self.size)
        self.info = info
        self.scale = info['w'] / self.size[0]
        gaps = np.diff(self.pts)
        if (gaps <= 0).any():
            raise ToolError('%s: the timestamps do not increase' % path)
        gap = np.median(gaps)
        self.even = None
        if capture_fps:
            self.t = np.arange(len(self.pts)) / capture_fps
            self.gap = 1 / capture_fps
            self.warn('the times in the file are ignored: every frame is taken as 1/%g s' % capture_fps)
            if np.mean(np.abs(gaps - gap) > 0.5 * gap) > 0.02:
                self.warn('the file mixes slow and normal parts. Only flashes inside the slow part are right with --capture-fps')
            return
        slow = np.mean(gaps > 2.5 * gap)
        fast = 1 / gap > 100
        if not fast:
            raise ToolError(
                '%s: %.0f pictures per second in the file. This is not the original slow-motion clip (or not slow motion). '
                'iOS writes a 30 fps copy when a clip is edited, sent by a messenger or shared without "All Photos Data". '
                'Send the original (AirDrop > Options > All Photos Data, or by cable). If you know that the copy holds every '
                'picture of a 240 fps recording, add --capture-fps 240.' % (path, 1 / gap))
        if 1 / gap < 200:
            self.warn('only %.0f pictures per second: the single values are coarse' % (1 / gap))
        if slow > 0.02:
            self.warn('%.0f%% of the frames come with much longer gaps: an exported clip with a slow and a normal part. '
                      'Only flashes in the part with even 1/%.0f s gaps are used' % (100 * slow, 1 / gap))
            self.t, self.gap = self.pts, gap
            self.even = np.concatenate([[True], gaps < 1.6 * gap])
        else:
            self.t, self.gap = clean_times(self.pts, self.warn)

    def warn(self, s):
        self.warnings.append(s)


def linear(x):
    return (np.asarray(x, np.float32) / 255.0) ** 2.2


# ---------------------------------------------------------------- flashes

def find_flashes(c):
    """Indices and directions (+1 on, -1 off) of the moments the light is switched."""
    small = np.array([cv2.resize(g, (16, 9), interpolation=cv2.INTER_AREA) for g in c.gray], np.float32)
    n = max(2, int(round(0.020 / c.gap)))
    cs = np.concatenate([np.zeros((1, 9, 16), np.float32), np.cumsum(small, axis=0)])
    s = np.zeros((len(small), 9, 16), np.float32)
    k = np.arange(n, len(small) - 2 * n)
    # level 1-2 steps after minus level before; the pause leaves room for the edge itself
    s[k] = (cs[k + 2 * n] - cs[k + n]) / n - (cs[k] - cs[k - n]) / n
    v = np.sort(s.reshape(len(s), -1), axis=1)
    m = v[:, 144 // 3:].mean(1)                      # the third that changes least does not count
    dn = v[:, :144 * 2 // 3].mean(1)
    m = np.where(np.abs(dn) > np.abs(m), dn, m)
    top = np.percentile(np.abs(m), 99.5)
    if top < 5:
        raise ToolError('%s: no light switching found (the brightness never jumps)' % c.path)
    out, sep = [], int(0.25 / c.gap)
    a = np.abs(m).copy()
    peak = a.max()
    while True:
        i = int(np.argmax(a))
        if a[i] < 0.3 * min(peak, 2 * top):
            break
        out.append((i, 1 if m[i] > 0 else -1))
        a[max(0, i - sep):i + sep] = 0
    out.sort()
    need = int(0.12 / c.gap), int((MAXLAT + 0.05) / c.gap)
    good = []
    for i, d in out:
        if i < need[0] or i + need[1] >= len(a):
            continue
        if c.even is not None and not c.even[i - need[0]:i + need[1]].all():
            continue
        if good and d == good[-1][1]:
            # two edges the same way: one of them is something else (a person, a second lamp). Keep both, the fit judges
            pass
        good.append((i, d))
    if len(good) < 3:
        raise ToolError('%s: only %d usable switching moments found, need at least 3 (better 20)' % (c.path, len(good)))
    return good


def register(c, fl):
    """Shift of the picture at each flash against the first lit one (hand shake). Pixels of the analysis picture."""
    def lit(i, d):
        j = i + int(0.22 / c.gap) if d > 0 else i - int(0.03 / c.gap)
        f = c.gray[min(max(j, 0), len(c.gray) - 1)].astype(np.float32)
        f = np.log(f + 8)
        return f - cv2.GaussianBlur(f, (0, 0), 8)
    win = cv2.createHanningWindow(c.size, cv2.CV_32F)
    ref = lit(*fl[len(fl) // 2])
    out = []
    for i, d in fl:
        (dx, dy), q = cv2.phaseCorrelate(ref, lit(i, d), win)
        if q < 0.05 or max(abs(dx), abs(dy)) > 0.25 * LONG:
            dx = dy = 0.0
        out.append((dx, dy))
    return np.array(out)


# ---------------------------------------------------------------- signals

class Flash:
    """One switching moment: cell brightness over time, hand shake taken out."""

    def __init__(self, c, i, d, shift):
        a, b = max(0, i - int(PRE / c.gap)), min(len(c.t), i + int(POST / c.gap))
        self.d, self.shift, self.a, self.b, self.i = d, shift, a, b, i
        self.t = c.t[a:b] - c.t[i]
        if c.even is not None:
            bad = np.flatnonzero(~c.even[a:b])
            lo, hi = bad[bad <= i - a], bad[bad > i - a]
            s0, s1 = (lo[-1] if len(lo) else 0), (hi[0] if len(hi) else b - a)
            self.a, self.b = a + s0, a + s1
            self.t = self.t[s0:s1]

    def frames(self, c):
        m = np.float32([[1, 0, self.shift[0]], [0, 1, self.shift[1]]])
        for g in c.gray[self.a:self.b]:
            if max(abs(self.shift)) < 0.2:
                yield g
            else:
                yield cv2.warpAffine(g, m, c.size, flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP, borderMode=cv2.BORDER_REPLICATE)

    def cells(self, c):
        gw, gh = c.size[0] // CELL, c.size[1] // CELL
        out = np.empty((self.b - self.a, gh, gw), np.float32)
        sat = np.empty_like(out)
        for k, g in enumerate(self.frames(c)):
            g = g[:gh * CELL, :gw * CELL]
            out[k] = cv2.resize(linear(g), (gw, gh), interpolation=cv2.INTER_AREA)
            sat[k] = cv2.resize((g >= 250).astype(np.float32), (gw, gh), interpolation=cv2.INTER_AREA)
        self.y, self.white, self.sat = out, sat, sat.max(0)


def cross(t, y, lev, t_from, rising=True):
    """First time after t_from where y passes lev (linear between samples), or nan."""
    z = y if rising else -y
    l = lev if rising else -lev
    k = np.flatnonzero((z[1:] >= l) & (z[:-1] < l) & (t[1:] >= t_from))
    if not len(k):
        return np.nan
    k = k[0]
    return t[k] + (l - z[k]) / (z[k + 1] - z[k]) * (t[k + 1] - t[k])


def room_edge(t, r, d):
    """(time of 50 %, 10-90 % time, dark level, lit level) of a room signal."""
    base = np.median(r[(t > -0.09) & (t < -0.03)])
    gap = np.median(np.diff(t))
    k = max(1, int(round(0.010 / gap)))          # 10 ms: one period of 100 Hz flicker
    s = np.convolve(np.pad(r, (k // 2, k - 1 - k // 2), 'edge'), np.ones(k) / k, 'valid')
    if d > 0:
        w = (t > 0) & (t < 0.12)
        lev = s[w].max()
    else:
        w = (t > 0.0) & (t < 0.12)
        lev = s[w].min()
    amp = lev - base
    z = (r - base) / (amp if abs(amp) > 1e-9 else 1e-9)
    t50 = cross(t, z, 0.5, -0.04)
    t10 = cross(t, z, 0.1, (t50 if np.isfinite(t50) else 0) - 0.06)
    t90 = cross(t, z, 0.9, t50 if np.isfinite(t50) else 0)
    return t50, t90 - t10, base, lev


def mains_freq(flashes, rooms):
    """Flicker of the lamp: 100 or 120 Hz, as the one that explains more of the lit signal. Returns (Hz or None, depth)."""
    best = (None, 0.0)
    for f0 in (100.0, 120.0):
        gain, depth = [], []
        for fl, r in zip(flashes, rooms):
            sel = fl.t > 0.2 if fl.d > 0 else fl.t < -0.03
            if sel.sum() < 30:
                continue
            t, y = fl.t[sel], r[sel]
            p = np.polynomial.polynomial.polyvander((t - t.mean()) * 5, 4)
            h = np.column_stack([fn(2 * np.pi * k * f0 * t) for k in (1, 2, 3) for fn in (np.sin, np.cos)])
            e0 = y - p @ np.linalg.lstsq(p, y, rcond=None)[0]
            q = np.column_stack([p, h])
            x = np.linalg.lstsq(q, y, rcond=1e-3)[0]
            e1 = y - q @ x
            gain.append(1 - (e1 @ e1) / (e0 @ e0 + 1e-12))
            depth.append(np.hypot(x[5], x[6]) / (abs(y.mean()) + 1e-9))
        if gain and np.median(gain) > 0.4 and np.median(gain) > best[1]:
            best = (f0, float(np.median(gain)), float(np.median(depth)))
    return (best[0], best[2]) if best[0] else (None, 0.0)


def deflicker(fl, r, f0):
    """Room signal without the flicker: its shape is learned where the light is steady and divided out."""
    if not f0:
        return r
    sel = fl.t > 0.2 if fl.d > 0 else fl.t < -0.03
    if sel.sum() < 30:
        return r
    t, y = fl.t[sel], r[sel]
    H = lambda t: np.column_stack([fn(2 * np.pi * k * f0 * t) for k in (1, 2, 3) for fn in (np.sin, np.cos)])
    p = np.polynomial.polynomial.polyvander((t - t.mean()) * 5, 4)
    x = np.linalg.lstsq(np.column_stack([p, H(t) * (p @ np.linalg.lstsq(p, y, rcond=None)[0])[:, None]]), y, rcond=1e-3)[0]
    k = 1 + H(fl.t) @ x[5:]
    lit = fl.t > -0.01 if fl.d > 0 else fl.t < 0.01
    return np.where(lit, r / np.clip(k, 0.3, 3), r)


def split(t, L, R, t0, d, taus=None):
    """Split the lens signal into the part that follows the room at once and the part that comes later.

    L = a + b*R(t) + s*ramp(t; delay, width) + slow drifts of the exposure. Returns a dict."""
    w = (t > t0 - 0.06) & (t < t0 + MAXLAT + 0.01)
    t_, L_, R_ = t[w] - t0, L[w], R[w]
    sc = max(np.ptp(L_), 1e-6)
    rs = max(np.ptp(R_), 1e-6)
    L_, R_ = L_ / sc, R_ / rs
    one = np.ones_like(t_)
    base = np.column_stack([one, R_, np.maximum(0, t_) * 5])
    x = np.linalg.lstsq(base, L_, rcond=None)[0]
    sse0 = float(np.sum((L_ - base @ x) ** 2))
    best = None

    def run(taus, widths):
        nonlocal best
        for wd in widths:
            for tau in taus:
                e = np.clip((t_ - tau) / wd + 0.5, 0, 1)
                m = np.column_stack([base, e, np.maximum(0, t_ - tau - wd / 2) * 5])
                g = m.T @ m + 1e-7 * np.eye(5)
                x = np.linalg.solve(g, m.T @ L_)
                r = L_ - m @ x
                sse = float(r @ r)
                if x[3] * d > 0 and (best is None or sse < best[0]):
                    best = (sse, tau, wd, x)
    run(np.arange(0.004, MAXLAT - 0.015, 0.002) if taus is None else taus, (0.004, 0.010, 0.017, 0.026))
    if best is None:
        return None
    _, tau, wd, _ = best
    run(np.arange(max(0.002, tau - 0.003), tau + 0.0031, 0.0005), np.clip([wd * 0.7, wd * 0.85, wd, wd * 1.2, wd * 1.45], 0.002, 0.04))
    sse, tau, wd, x = best
    late = (L_ - base[:, :2] @ x[:2]) - x[2] * base[:, 2]
    z = late / x[3]
    # 50 % point read from the curve itself, next to the fitted place
    tc = np.nan
    k = np.flatnonzero((z[1:] >= 0.5) & (z[:-1] < 0.5))
    if len(k):
        c = t_[k] + (0.5 - z[k]) / (z[k + 1] - z[k]) * (t_[k + 1] - t_[k])
        c = c[np.argmin(abs(c - tau))]
        tc = float(c) if abs(c - tau) < 0.012 else np.nan
    noise = np.sqrt(sse / max(1, len(t_) - 7)) / max(abs(x[3]), 1e-6)
    return dict(tau=float(tau), cross=tc, width=float(wd), late=float(abs(x[3]) * sc), now=float(abs(x[1]) * sc), noise=float(noise),
                gain=1 - sse / max(sse0, 1e-12), z=z, t=t_)


# ---------------------------------------------------------------- regions

def find_regions(c, flashes):
    """Cells of the room (react at once) and of the lens (react later), from all flashes together."""
    gh, gw = flashes[0].y.shape[1:]
    sat = np.median([f.sat for f in flashes], axis=0)
    # a first room signal: the cells with the earliest clear edge
    t50, amp, snr = [], [], []
    for f in flashes:
        y = f.y
        base = np.median(y[(f.t > -0.09) & (f.t < -0.03)], axis=0)
        nz = y[(f.t > -0.09) & (f.t < -0.03)].std(0) if f.d > 0 else y[f.t > 0.12].std(0)
        w = (f.t > 0.0) & (f.t < 0.10)
        lev = y[w].max(0) if f.d > 0 else y[w].min(0)
        a = (lev - base) * f.d
        m = np.full((gh, gw), np.nan)
        for q in zip(*np.nonzero(a > 4 * nz + 1e-4)):
            z = (y[:, q[0], q[1]] - base[q]) / (lev[q] - base[q])
            m[q] = cross(f.t, z, 0.5, -0.04)
        t50.append(m)
        amp.append(a)
    t50, amp = np.array(t50), np.median(amp, axis=0)
    strong = (np.isfinite(t50).mean(0) > 0.6) & (amp > 0.08 * np.percentile(amp, 98))
    if strong.sum() < 4:
        raise ToolError('%s: hardly any part of the picture follows the light' % c.path)
    with np.errstate(all='ignore'):
        ref = np.nanpercentile(np.where(strong, t50, np.nan).reshape(len(t50), -1), 15, axis=1)
        rel = np.nanmedian(t50 - ref[:, None, None], axis=0)
    early = strong & (np.abs(rel) < 0.005)
    if early.sum() < 2:
        raise ToolError('%s: no part of the picture follows the light at once; give --room and --lens' % c.path)
    # curves averaged over the flashes of one direction; then look for a sharp step after the room's own edge.
    # The phone's exposure control only makes slow changes, and in the other direction.
    grid = np.arange(-0.10, MAXLAT + 0.04, 0.002)
    score, first = np.zeros((2, gh, gw)), np.zeros((2, gh, gw))
    for n, d in enumerate((1, -1)):
        fs = [(f, r) for f, r in zip(flashes, ref) if f.d == d and np.isfinite(r)]
        if not fs:
            continue
        acc = []
        for f, r in fs:
            k = np.interp(grid + r, f.t, np.arange(len(f.t)))
            i = np.floor(k).astype(int).clip(0, len(f.t) - 2)
            w = (k - i)[:, None, None]
            acc.append(f.y[i] * (1 - w) + f.y[i + 1] * w)
        acc = np.array(acc)
        y = acc.mean(0) * d
        flat = (grid > -0.09) & (grid < -0.01)
        nz = y[flat].std(0) if d > 0 else y[grid > 0.1].std(0)
        nz = np.maximum(nz, acc[:, grid > 0.12].std(0).mean(0) / np.sqrt(len(fs)))
        edge = int(np.searchsorted(grid, 0.006 + np.nanmedian(rel[early]) if early.any() else 0.006))
        first[n] = np.abs(y[edge:edge + 2].mean(0) - y[flat].mean(0))
        best = np.zeros((gh, gw))
        for k in range(edge + 2, int(np.searchsorted(grid, 0.13))):
            m = min(6, k - edge)
            st = y[k + 2:k + 8].mean(0) - y[k - m:k].mean(0)
            # compared with the level before the light changed, so that only part of a step counts
            best = np.maximum(best, st)
        rng_ = np.abs(y[grid > 0.0].max(0) - y[flat].mean(0)) if d > 0 else np.abs(y[flat].mean(0) - y.max(0))
        score[n] = np.where((best > 5 * nz) & (best > 0.10 * rng_), best / np.maximum(rng_, 1e-4), 0)
        first[n] /= np.maximum(rng_, 1e-4)
    dirs = [n for n, d in enumerate((1, -1)) if any(f.d == d for f in flashes)]
    sc = np.mean([score[n] for n in dirs], axis=0)
    # a lamp that fades makes the room itself rise for a while: only what goes beyond that is a later step
    own = float(np.median(sc[early]))
    sc = np.maximum(0, sc - 1.3 * own)
    top = np.percentile(sc, 97)
    lens = sc > max(0.10, 0.35 * top)
    lens = cv2.morphologyEx(lens.astype(np.uint8), cv2.MORPH_CLOSE, np.ones((3, 3), np.uint8))
    lens = cv2.morphologyEx(lens, cv2.MORPH_OPEN, cv2.getStructuringElement(cv2.MORPH_CROSS, (3, 3)))
    n, lab, st, _ = cv2.connectedComponentsWithStats(lens, connectivity=4)
    if n < 2 or top <= 0.05:
        raise ToolError('%s: no region found that gets bright later than the room; give --room and --lens' % c.path)
    tot = [sc[lab == k].sum() for k in range(1, n)]
    lens = lab == 1 + int(np.argmax(tot))
    near = cv2.dilate(lens.astype(np.uint8), np.ones((3, 3), np.uint8)).astype(bool)
    if lens.sum() >= 12:        # the rim mixes lens and surroundings
        core = cv2.erode(lens.astype(np.uint8), np.ones((3, 3), np.uint8), borderValue=1).astype(bool)
        if core.sum() >= 4:
            lens = core
    room = early & ~near & (sc < 0.05)
    if room.sum() < 2:
        raise ToolError('%s: nothing but the lens follows the light; film some table or wall beside the lens, or give --room' % c.path)
    return room, lens


def unclipped(flashes, mask, share=0.08):
    """The cells of a region that are not driven into white at any flash, if there are enough of them."""
    sat = np.max([f.sat for f in flashes], axis=0) if len(flashes) < 4 else np.percentile([f.sat for f in flashes], 75, axis=0)
    for lim in (0.02, 0.10, 0.25):
        m = mask & (sat <= lim)
        if m.sum() >= max(3, share * mask.sum()):
            return m
    return mask


def rect_cells(c, rect, gh, gw):
    x, y, w, h = [v / c.scale / CELL for v in rect]
    m = np.zeros((gh, gw), bool)
    m[max(0, int(round(y))):max(int(round(y)) + 1, int(round(y + h))), max(0, int(round(x))):max(int(round(x)) + 1, int(round(x + w)))] = True
    if not m.any():
        raise ToolError('the region %s lies outside the picture' % (rect,))
    return m


# ---------------------------------------------------------------- one clip

def rolling(c, flashes, room, f0):
    """Reading direction of the phone sensor: apparent edge time against the position. (ms per picture side, error, axis)."""
    axis = 1 if c.info['rot'] in (90, 270) else 0      # the sensor is read along its short side
    size = room.shape[axis]
    rows = [k for k in range(size) if (room[k] if axis == 0 else room[:, k]).sum() >= 1]
    P, T = [], []
    for f in flashes:
        ps, ts = [], []
        for k in rows:
            m = np.zeros_like(room)
            if axis == 0:
                m[k] = room[k]
            else:
                m[:, k] = room[:, k]
            r = f.y[:, m].mean(1)
            e = room_edge(f.t, deflicker(f, r, f0), f.d)
            if np.isfinite(e[0]) and abs(e[0]) < 0.06:
                ps.append((k + 0.5) / size)
                ts.append(e[0] * 1000)
        if len(ps) >= 4:
            P.append(np.array(ps) - np.mean(ps))
            T.append(np.array(ts) - np.median(ts))
    if not P or np.ptp(np.concatenate(P)) < 0.15:
        return 0.0, READOUT / np.sqrt(3), axis, False
    sl = []
    for p, t in zip(P, T):                      # slope per flash, then the median of the flashes
        dp = p[:, None] - p[None]
        dt = t[:, None] - t[None]
        q = np.abs(dp) > 0.1
        if q.any():
            sl.append(np.median(dt[q] / dp[q]))
    if len(sl) < 4:
        return 0.0, READOUT / np.sqrt(3), axis, False
    s = float(np.median(sl))
    e = 1.25 * 1.48 * float(np.median(np.abs(np.array(sl) - s))) / np.sqrt(len(sl)) + 0.15
    if e > 1.5 or abs(s) > READOUT * 1.4:
        return 0.0, READOUT / np.sqrt(3), axis, False
    return float(np.clip(s, -READOUT, READOUT)), e, axis, True


def boot(v, n=4000, seed=1):
    v = np.asarray(v)
    g = np.random.default_rng(seed)
    return np.median(v[g.integers(0, len(v), (n, len(v)))], axis=1)


def measure(path, args_room, args_lens, capture_fps, log):
    c = Clip(path, capture_fps)
    log('%s: %d pictures, %.1f s, %.1f per second, %s%s' % (os.path.basename(path), len(c.t), c.t[-1] - c.t[0], 1 / c.gap, c.info['codec'],
                                                          ', rotated' if c.info['rot'] else ''))
    fl = find_flashes(c)
    sh = register(c, fl)
    fs = [Flash(c, i, d, s) for (i, d), s in zip(fl, sh)]
    for f in fs:
        f.cells(c)
    gh, gw = fs[0].y.shape[1:]
    room = rect_cells(c, args_room, gh, gw) if args_room else None
    lens = rect_cells(c, args_lens, gh, gw) if args_lens else None
    if room is None or lens is None:
        r, l = find_regions(c, fs)
        room = r if room is None else room
        lens = l if lens is None else lens
    # the phone is most sensitive in the dark: when the light comes on, bright parts run into white and would
    # seem to react early. Use the parts that do not, the same for all flashes of one clip.
    room_all, lens_all = room, lens
    room, lens = unclipped(fs, room), unclipped(fs, lens, 0.25)
    R = [f.y[:, room].mean(1) for f in fs]
    L = [f.y[:, lens].mean(1) for f in fs]
    f0, depth = mains_freq(fs, R)
    roll, roll_e, axis, roll_ok = rolling(c, fs, room, f0)
    pos = lambda m: (np.nonzero(m)[axis].mean() + 0.5) / m.shape[axis]
    dist = pos(lens) - pos(room)
    corr = -roll * dist                         # ms to add
    rows, rise = [], []
    for k, (f, r, l) in enumerate(zip(fs, R, L)):
        rd = deflicker(f, r, f0)
        t0, w, base, lev = room_edge(f.t, rd, f.d)
        row = dict(n=k + 1, at=float(c.t[f.i]), on=f.d > 0, ok=False, why='')
        rows.append(row)
        f.row = row
        if not np.isfinite(t0):
            row['why'] = 'no clear edge in the room'
            continue
        f.t0 = t0
        s = split(f.t, l, r, t0, f.d)
        if s is None:
            row['why'] = 'no later change in the lens'
            continue
        f.s = s
        v = s['cross'] if np.isfinite(s['cross']) else s['tau']
        lat = 1000 * v + corr
        nz = 1000 * s['noise'] * max(s['width'], c.gap)        # noise level times the time the edge takes
        row.update(ms=float(lat), fit=float(1000 * s['tau'] + corr), err=float(np.hypot(min(nz, 20), 1000 * c.gap / np.sqrt(12))),
                   direct=float(s['now'] / (s['now'] + s['late'])), rise=float(1000 * w) if np.isfinite(w) else None, t0=float(c.t[f.i] + t0))
        now = (f.t > t0 + 0.002) & (f.t < t0 + 0.010)       # white before the picture can have arrived
        if f.d > 0 and now.any() and f.white[now][:, lens].mean() > 0.12:
            row['why'] = 'lens region driven into white'
        elif s['noise'] > 0.35 or s['gain'] < 0.4:
            row['why'] = 'the later change is not clear enough'
        elif abs(row['ms'] - row['fit']) > 8:
            row['why'] = 'fit and curve disagree'
        else:
            row['ok'] = True
            if np.isfinite(w):
                rise.append(1000 * w)
    v = np.array([r['ms'] for r in rows if r['ok']])
    if len(v) >= 5:                              # a person walking by, a second lamp: far from all others
        med, mad = np.median(v), 1.48 * np.median(abs(v - np.median(v)))
        for r in rows:
            if r['ok'] and abs(r['ms'] - med) > max(25, 5 * mad):
                r['ok'], r['why'] = False, 'far from the others'
    good = [r for r in rows if r['ok']]
    if len(good) < 3:
        raise ToolError('%s: only %d of %d flashes could be measured (%s). Look at the debug picture, give --room and --lens.'
                        % (path, len(good), len(rows), '; '.join(sorted({r['why'] for r in rows if r['why']}))))
    out = dict(path=path, rows=rows, warnings=c.warnings, flicker=f0, flicker_depth=depth, rise=float(np.median(rise)) if rise else 0.0,
               roll=roll, roll_err=roll_e, roll_measured=roll_ok, roll_corr=corr, fps=1 / c.gap)
    # systematic part: position in the picture, slow lamp (50 % of a fading lamp is not 50 % for a camera), time grid
    sys_ = np.sqrt((roll_e * abs(dist)) ** 2 + (0.15 * out['rise']) ** 2 + 0.5 ** 2)
    out['systematic'] = float(sys_)
    groups = {'on': [r['ms'] for r in good if r['on']], 'off': [r['ms'] for r in good if not r['on']], 'all': [r['ms'] for r in good]}
    for k, v in groups.items():
        if v:
            b = boot(v) if len(v) > 1 else np.array(v)
            stat = float(b.std()) if len(v) > 1 else float('nan')
            out[k] = dict(n=len(v), median=float(np.median(v)), mean=float(np.mean(v)), sd=float(np.std(v, ddof=1)) if len(v) > 1 else 0.0,
                          iqr=[float(x) for x in np.percentile(v, [25, 75])], lo=float(min(v)), hi=float(max(v)), stat=stat,
                          err=float(2 * np.hypot(stat, sys_)))
    if out['rise'] > 15:
        c.warn('the lamp needs %.0f ms to get bright or dark. Use a lamp that switches at once; a slow one makes the result unsure' % out['rise'])
    clip_r = np.median([f.sat[room].mean() for f in fs if f.d > 0] or [0])
    clip_l = np.median([f.sat[lens].mean() for f in fs if f.d > 0] or [0])
    if max(clip_r, clip_l) > 0.3:
        c.warn('%s is overexposed when the light comes on. Lock the exposure (hold the finger on the picture: AE/AF LOCK) while the light is ON'
               % ('the room region' if clip_r > clip_l else 'the lens region'))
    direct = np.median([r['direct'] for r in good])
    if direct > 0.7:
        c.warn('%.0f%% of the change in the lens region is room light falling on it, not the picture; shade the lens' % (100 * direct))
    if np.ptp(sh, axis=0).max() > 0.08 * LONG:
        c.warn('the phone moved a lot between the flashes; rest it on something')
    if not roll_ok:
        c.warn('the reading direction of the phone sensor could not be measured; up to %.1f ms error from the position is in the uncertainty' % (2 * roll_e * abs(dist)))
    if len(good) < 10:
        c.warn('only %d flashes: switch the light at least 10 times on and off' % len(good))
    if {True, False} == {r['on'] for r in good} and abs(out['on']['median'] - out['off']['median']) > 12:
        c.warn('on and off differ by %.0f ms: cameras and displays react differently to bright and dark; compare on with on' % abs(out['on']['median'] - out['off']['median']))
    c.flashes, c.room, c.lens, c.out, c.R, c.L, c.f0 = fs, room, lens, out, R, L, f0
    c.room_all, c.lens_all = room_all, lens_all
    return c


# ---------------------------------------------------------------- pictures

def outline(img, mask, k, col, th=2):
    m = cv2.resize(mask.astype(np.uint8), None, fx=k, fy=k, interpolation=cv2.INTER_NEAREST)
    cs, _ = cv2.findContours(m, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)
    cv2.drawContours(img, cs, -1, col, th)


def debug_picture(c, label, col, path):
    """A lit and a dark picture with both regions, and the curves of all flashes."""
    f = next((f for f in c.flashes if f.row['ok'] and f.d > 0), c.flashes[0])
    fr = list(f.frames(c))
    z = np.searchsorted(f.t, f.t0 if hasattr(f, 't0') else 0)
    mid = f.row.get('ms', 30) / 2000
    pics = [(max(0, z - 5), 'before'), (np.searchsorted(f.t, f.t0 + mid), 'light on, lens still dark'), (min(len(fr) - 1, np.searchsorted(f.t, f.t0 + 0.12)), '120 ms later')]
    s = 560 / c.size[0] if c.size[0] >= c.size[1] else 420 / c.size[1]
    w, h = int(c.size[0] * s), int(c.size[1] * s)
    H = h + 110 + 420
    img = np.full((H, max(3 * w + 80, 1760), 3), lib.SURFACE, np.uint8)
    lib.text(img, '%s: regions found' % label if label else 'regions', (20, 40), 28, lib.INK, 600)
    for k, (i, cap) in enumerate(pics):
        p = cv2.cvtColor(cv2.resize(fr[min(i, len(fr) - 1)], (w, h)), cv2.COLOR_GRAY2BGR)
        outline(p, c.room, CELL * s, (200, 200, 200))
        outline(p, c.lens, CELL * s, col)
        x = 20 + k * (w + 20)
        img[60:60 + h, x:x + w] = p
        lib.text(img, cap, (x, 60 + h + 28), 20, lib.INK2)
    lib.text(img, 'grey outline: room    coloured outline: lens', (20 + 2 * (w + 20) + w, 40), 20, lib.INK2, 400, 'right')
    y0, y1 = h + 150, H - 50
    for n, d in enumerate((1, -1)):
        x0 = 60 + n * (img.shape[1] // 2)
        axes(img, (x0, y0, x0 + img.shape[1] // 2 - 110, y1), -40, 140, 'light %s: all flashes, as filmed' % ('on' if d > 0 else 'off'))
        for f, r, l in zip(c.flashes, c.R, c.L):
            if f.d == d and f.row['ok']:
                for y, cc in ((r, (130, 130, 130)), (l, col)):
                    w_ = (f.t - f.t0 > -0.04) & (f.t - f.t0 < 0.14)
                    q = y[w_]
                    q = (q - q.min()) / max(np.ptp(q), 1e-6)
                    curve(img, (x0, y0, x0 + img.shape[1] // 2 - 110, y1), -40, 140, (f.t[w_] - f.t0) * 1000, q, cc, 1)
    cv2.imwrite(path, img)


def axes(img, box, lo, hi, title, step=20):
    x0, y0, x1, y1 = box
    lib.text(img, title, (x0, y0 - 14), 20, lib.INK2)
    for v in range(int(np.ceil(lo / step)) * step, int(hi) + 1, step):
        x = int(x0 + (v - lo) / (hi - lo) * (x1 - x0))
        cv2.line(img, (x, y0), (x, y1), lib.GRID if v else (110, 110, 110), 1)
        lib.text(img, '%d' % v if v < hi - step / 2 else '%d ms' % v, (x, y1 + 26), 18, lib.INK2, 400, 'center')


def curve(img, box, lo, hi, x, y, col, th=2):
    x0, y0, x1, y1 = box
    p = np.column_stack([x0 + (np.asarray(x) - lo) / (hi - lo) * (x1 - x0), y1 - np.clip(y, -0.08, 1.15) * (y1 - y0) / 1.15])
    cv2.polylines(img, [np.round(p * 8).astype(np.int32)], False, col, th, cv2.LINE_AA, 3)


def mean_curve(c, d=1):
    """Room and delayed lens part, averaged over the flashes, 0..1, light switched at 0 ms."""
    grid = np.arange(-40, 141, 1.0)
    rs, ls = [], []
    for f, r in zip(c.flashes, c.R):
        if f.d != d or not f.row['ok']:
            continue
        rd = deflicker(f, r, c.f0)
        _, _, b, lv = room_edge(f.t, rd, f.d)
        rs.append(np.interp(grid, (f.t - f.t0) * 1000, (rd - b) / (lv - b)))
        ls.append(np.interp(grid, f.s['t'] * 1000, f.s['z']))
    return (grid, np.mean(rs, axis=0), np.mean(ls, axis=0)) if rs else None


def chart(clips, labels, path):
    cols = (lib.COL_A, lib.COL_B)
    n = len(clips)
    W, H = 1800, 300 + n * 130 + n * 250 + 60
    img = np.full((H, W, 3), lib.SURFACE, np.uint8)
    lib.text(img, 'From room light to picture in the goggles', (50, 62), 38, lib.INK, 600)
    lib.text(img, 'Quad camera, radio, goggles and display together. One dot per flash, line: median. Filmed with a phone at %.0f fps.' % clips[0].out['fps'],
             (50, 100), 22, lib.INK2)
    vals = [r['ms'] for c in clips for r in c.out['rows'] if r['ok']]
    hi = max(60, int(np.ceil((max(vals) + 8) / 20)) * 20)
    box = (430, 150, W - 60, 150 + n * 130)
    axes(img, box, 0, hi, '', 10 if hi <= 120 else 20)
    X = lambda v: int(round(box[0] + v / hi * (box[2] - box[0])))
    for k, (c, lab, col) in enumerate(zip(clips, labels, cols)):
        y = box[1] + k * 130 + 65
        lib.text(img, lab, (50, y - 10), 26, lib.INK, 600)
        a = c.out['all']
        lib.text(img, '%.0f ms  (± %.0f)' % (a['median'], np.ceil(a['err'])), (50, y + 24), 26, lib.INK)
        g = np.random.default_rng(3)
        for r in c.out['rows']:
            if r['ok']:
                p = (X(r['ms']), y + int(g.integers(-16, 17)) + (-18 if r['on'] else 18))
                cv2.circle(img, p, 8, lib.SURFACE, -1, cv2.LINE_AA)
                cv2.circle(img, p, 6, col, -1 if r['on'] else 2, cv2.LINE_AA)
        cv2.line(img, (X(a['median']), y - 50), (X(a['median']), y + 50), lib.INK, 3)
    yl = box[3] + 60
    cv2.circle(img, (box[0] + 8, yl - 7), 6, lib.INK2, -1, cv2.LINE_AA)
    w = lib.text(img, 'light switched on', (box[0] + 24, yl), 20, lib.INK2)
    cv2.circle(img, (box[0] + w + 64, yl - 7), 6, lib.INK2, 2, cv2.LINE_AA)
    lib.text(img, 'light switched off', (box[0] + w + 80, yl), 20, lib.INK2)
    if n == 2:
        d, e = difference(clips)
        lib.text(img, '%s is %.0f ms %s (± %.0f)' % (labels[0], abs(d), 'slower' if d > 0 else 'faster', np.ceil(e)) if abs(d) > e else
                 'Difference %.0f ms (± %.0f): not clear from these clips' % (abs(d), np.ceil(e)), (W - 60, yl + 2), 26, lib.INK, 600, 'right')
    for k, (c, lab, col) in enumerate(zip(clips, labels, cols)):
        y0 = 300 + n * 130 + k * 250
        b = (430, y0, W - 60, y0 + 180)
        axes(img, b, -40, 140, 'average of the flashes, light switched on at 0')
        lib.text(img, lab, (50, y0 + 60), 24, lib.INK, 600)
        cv2.line(img, (50, y0 + 90), (80, y0 + 90), (170, 170, 170), 3)
        lib.text(img, 'room', (92, y0 + 97), 20, lib.INK2)
        cv2.line(img, (50, y0 + 120), (80, y0 + 120), col, 3)
        lib.text(img, 'picture in the lens', (92, y0 + 127), 20, lib.INK2)
        m = mean_curve(c, 1) or mean_curve(c, -1)
        curve(img, b, -40, 140, m[0], m[1], (170, 170, 170), 3)
        curve(img, b, -40, 140, m[0], m[2], col, 3)
    cv2.imwrite(path, img)


def difference(clips):
    """Median difference A - B in ms and its 95 % uncertainty."""
    a, b = [np.array([r['ms'] for r in c.out['rows'] if r['ok']]) for c in clips]
    d = np.median(a) - np.median(b)
    s = np.hypot((boot(a, seed=1) - boot(b, seed=2)).std(), np.hypot(clips[0].out['systematic'], clips[1].out['systematic']))
    return float(d), float(2 * s)


def slowmo(clips, labels, path, slow, crf, repeat=2):
    """Both clips with the light coming on at the same moment, and a running clock."""
    W, H, fps = 1920, 1080, 60
    n = len(clips)
    cols = (lib.COL_A, lib.COL_B)
    side = (W - 40 * (n + 1)) // n
    tall = H - 330
    out = lib.Writer(path, W, H, fps, crf)
    used = []
    for d in (1, -1):
        pick = []
        for c in clips:
            g = [f for f in c.flashes if f.row['ok'] and f.d == d]
            if not g:
                pick = []
                break
            m = c.out['on' if d > 0 else 'off']['median']
            pick.append(min(g, key=lambda f: abs(f.row['ms'] - m)))
        if not pick:
            continue
        used.append([f.row['n'] for f in pick])
        lat = [f.row['ms'] for f in pick]
        t_lo, t_hi = -0.030, min(0.25, max(lat) / 1000 + 0.045)
        frames = []
        for c, f in zip(clips, pick):
            rd = {}
            a = int(np.searchsorted(c.t, c.t[f.i] + f.t0 + t_lo)) - 2
            b = int(np.searchsorted(c.t, c.t[f.i] + f.t0 + t_hi)) + 2
            s = min(side / c.info['w'], tall / c.info['h'])
            size = (int(c.info['w'] * s) // 2 * 2, int(c.info['h'] * s) // 2 * 2)
            for k, fr in enumerate(lib.Reader(c.path, size, pix='bgr24')):
                if k >= b:
                    break
                if k >= a:
                    rd[k] = fr.copy()
            frames.append(rd)
        steps = int(round((t_hi - t_lo) * slow * fps))
        word = 'ON' if d > 0 else 'OFF'
        for rep in range(repeat):
            for i in range(steps + fps):            # one second still at the end
                t = t_lo + min(i, steps) / (slow * fps)
                img = np.full((H, W, 3), lib.SURFACE, np.uint8)
                lib.text(img, 'Room light %s at 0 ms' % word, (40, 62), 34, lib.INK, 600)
                lib.text(img, '%d times slower' % slow, (40, 100), 24, lib.INK2)
                lib.text(img, '%+.1f ms' % (t * 1000), (W // 2 + 130, 92), 72, lib.INK, 600, 'right')
                cv2.circle(img, (W - 60, 66), 22, (90, 220, 255) if (t >= 0) == (d > 0) else (70, 70, 70), -1, cv2.LINE_AA)
                lib.text(img, 'room light', (W - 96, 74), 24, lib.INK2, 400, 'right')
                for k, (c, f, lab, col) in enumerate(zip(clips, pick, labels, cols)):
                    x = 40 + k * (side + 40)
                    cv2.rectangle(img, (x, 146), (x + 8, 180), col, -1)
                    lib.text(img, lab, (x + 22, 176), 32, lib.INK, 600)
                    j = int(np.searchsorted(c.t, c.t[f.i] + f.t0 + t + 1e-9, 'right')) - 1
                    p = frames[k].get(j)
                    if p is None:
                        j = min(frames[k], key=lambda q: abs(q - j))
                        p = frames[k][j]
                    ph, pw = p.shape[:2]
                    yy, xx = 200 + (tall - ph) // 2, x + (side - pw) // 2
                    img[yy:yy + ph, xx:xx + pw] = p
                    # progress bar up to the measured moment
                    yb, full = H - 100, side
                    cv2.rectangle(img, (x, yb), (x + full, yb + 14), (50, 50, 50), -1)
                    q = np.clip(t * 1000, 0, lat[k]) / (t_hi * 1000)
                    cv2.rectangle(img, (x, yb), (x + int(q * full), yb + 14), col, -1)
                    if t * 1000 >= lat[k]:
                        lib.text(img, 'picture %s after %.0f ms' % ('bright' if d > 0 else 'dark', lat[k]), (x, H - 42), 34, lib.INK, 600)
                    else:
                        lib.text(img, 'waiting for the picture' if t >= 0 else '', (x, H - 42), 34, lib.INK2)
                out.write(img)
    out.close()
    return used


# ---------------------------------------------------------------- main

def report(c, label, log):
    o = c.out
    log('')
    log('== %s' % label)
    log('  flash  at s    light  delay ms  +-ms  note')
    for r in o['rows']:
        log('  %5d %7.2f  %-5s  %s  %s' % (r['n'], r['at'], 'on' if r['on'] else 'off', '%8.1f %5.1f' % (r['ms'], 2 * r['err']) if 'ms' in r else '       -     -',
                                           '' if r['ok'] else 'left out: ' + r['why']))
    for k in ('on', 'off', 'all'):
        if k in o:
            s = o[k]
            log('  %-3s: median %.1f ms, +- %.1f (95 %%), middle half %.1f..%.1f, range %.1f..%.1f, sd %.1f, %d flashes'
                % (k, s['median'], s['err'], s['iqr'][0], s['iqr'][1], s['lo'], s['hi'], s['sd'], s['n']))
    log('  lamp: 10-90%% in %.1f ms, flicker %s; phone sensor readout %s, correction %+.1f ms'
        % (o['rise'], '%.0f Hz, depth %.0f%%' % (o['flicker'], 100 * o['flicker_depth']) if o['flicker'] else 'not seen',
           '%.1f +- %.1f ms per picture' % (o['roll'], o['roll_err']) if o['roll_measured'] else 'not measured', o['roll_corr']))
    for w in o['warnings']:
        log('  WARNING: ' + w)


def rect(s):
    v = [float(x) for x in s.split(',')]
    if len(v) != 4 or min(v) < 0 or min(v[2:]) <= 0:
        raise argparse.ArgumentTypeError('needs x,y,w,h in pixels of the clip')
    return v


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('a', metavar='CLIP_A', help='phone clip of the first goggles')
    ap.add_argument('b', metavar='CLIP_B', nargs='?', help='phone clip of the second goggles')
    ap.add_argument('-o', '--out', default='latency_out', help='folder for the results')
    ap.add_argument('--label-a', default='DJI Goggles 3 (mod)')
    ap.add_argument('--label-b', default='Goggles B')
    for k in 'ab':
        ap.add_argument('--room-' + k, type=rect, metavar='x,y,w,h', help='table or wall in clip %s, pixels of the clip' % k.upper())
        ap.add_argument('--lens-' + k, type=rect, metavar='x,y,w,h', help='picture in the lens in clip %s' % k.upper())
    ap.add_argument('--room', type=rect, metavar='x,y,w,h', help='the same for both clips')
    ap.add_argument('--lens', type=rect, metavar='x,y,w,h', help='the same for both clips')
    ap.add_argument('--capture-fps', type=float, help='for clips whose timestamps are wrong: pictures per second while filming (240)')
    ap.add_argument('--slow', type=int, default=40, help='slow-motion factor of the video')
    ap.add_argument('--no-video', action='store_true')
    ap.add_argument('--crf', type=int, default=18)
    args = ap.parse_args()
    log = lambda s: print(s, flush=True)
    try:
        os.makedirs(args.out, exist_ok=True)
        clips, labels = [], [args.label_a, args.label_b][:2 if args.b else 1]
        for k, p in zip('ab', [args.a, args.b][:len(labels)]):
            c = measure(p, getattr(args, 'room_' + k) or args.room, getattr(args, 'lens_' + k) or args.lens, args.capture_fps, log)
            clips.append(c)
            debug_picture(c, labels[len(clips) - 1], (lib.COL_A, lib.COL_B)[len(clips) - 1], os.path.join(args.out, 'regions_%s.png' % k))
        for c, l in zip(clips, labels):
            report(c, l, log)
        res = dict(clips=[dict(c.out, label=l) for c, l in zip(clips, labels)])
        if len(clips) == 2:
            d, e = difference(clips)
            res['difference'] = dict(ms=d, err95=e)
            log('')
            log('%s minus %s: %+.1f ms, +- %.1f (95 %%)%s' % (labels[0], labels[1], d, e, '' if abs(d) > e else ' - no clear difference'))
        with open(os.path.join(args.out, 'latency.json'), 'w') as f:
            json.dump(res, f, indent=1, default=float)
        chart(clips, labels, os.path.join(args.out, 'latency.png'))
        if not args.no_video:
            log('writing the slow-motion video')
            slowmo(clips, labels, os.path.join(args.out, 'latency.mp4'), args.slow, args.crf)
        log('results in %s: latency.png, latency.json, regions_*.png%s' % (args.out, '' if args.no_video else ', latency.mp4'))
    except ToolError as e:
        lib.die(str(e))


if __name__ == '__main__':
    main()
