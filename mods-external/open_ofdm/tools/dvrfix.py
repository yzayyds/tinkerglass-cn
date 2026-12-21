#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""dvrfix - a DJI Goggles 3 recording of 60 fps video, back to a steady 60 fps at true speed.

The recorder samples the panel 50 times a second, so about every sixth source frame is missing, some more get lost, and
the file's timestamps do not say which. dvrfix finds the source frame number of every recorded frame, puts the frames
where they belong and makes the missing ones from their neighbours. A sidecar JSON says for every output frame whether
it is real, made or repeated.

    dvrfix.py DJI_0100.MOV                      -> DJI_0100_60.mp4 + DJI_0100_60.json
    dvrfix.py DJI_0100.MOV --no-interp          missing frames are repeats, nothing is made
    dvrfix.py DJI_0100.MOV --keep-real-only     recorded frames only, true times (no re-encoding unless cut)

Needs numpy, opencv and ffmpeg/ffprobe in the PATH.
"""
import argparse
import base64
import collections
import concurrent.futures as cf
import io
import json
import os
import struct
import subprocess
import sys
import time

import cv2
import numpy as np

VERSION = "1.0"
AW, AH = 960, 540               # analysis picture
FW, FH = 480, 270               # motion between recorded frames
MW, MH = 640, 360               # motion for made frames
GRID = (16, 9)                  # motion field kept per step
Q = 10                          # phase bins per source frame
CHUNK = 300                     # recorded frames per OSD map
REC_CLOCK = (825, 178, 47, 18)  # DJI's recording time in the analysis picture: x, y, w, h
REC_DIGITS = ((0, 12), (11, 23), (24, 36), (35, 47))
GLYPH_KERNEL = np.ones((11, 11), np.uint8)
# The digits 0-9 of the recording clock, averaged from recordings: only there to read the time.
REC_TEMPLATES = (
    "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"
    "wQYWt4MNubE2sIENt4cNpYeNGjxq2AB49LBBttfABgF8DxtZBxsAjw42EI962Ih62JDg0cCGtwEbeNDBBr6kgw0sUAcbAI8ONvC9HWxAjx1sQI"
    "8bsFF2sKFswAaEDCmfIWTmM8OehBUOkzpt7cDbAjL51HVWOK3SmQlAy99cjb5NaA7x21oZKQ9pzXfNFwiBeAN0x25HlJbC5kfpa8PQGKXrEMnx"
    "bI8FpN9seoqoYYsW+F8w8oBY2d3fmsosd5Zi87J9OhqW2Jp5KGmZDiyUi0GMkP4FnypljpvgKknpkw4w1VdKKeVGKUWWVZpSiiyrNKUUWVZpSi"
    "myrNKUUmRZpSmlyMNaU0qRNtCUUmQKvimlyLJKU0qRZZWmlCL9qyml1GWVupQiyyptKYXKKm0phcoqTSmlLj80pZSiL6XIskpTSpFllaaUUseQ"
    "upQiTzJNKUWWVdpSCpVVmlKKLKs0pRRZVmlLKbKsUpdS6rJKfaqUZZW2lEIH26aUIssqTSlFytiUUgabpRSZsq9LKVKuvpRStKUUWVZpSimyrN"
    "KUUmTGsimlyLJKs+3IskpTSpFllaaUIssqTSlFllWaUoosqzSlFFlWaUopsqzSlFKkTptSiiyrNKUUaXJNKUXGyraUQvmlppQiyypdcqPcSG7Q"
    "wblNbtDBuU1uYFiX3IBfd8kNCNknN7DsbXIj2khuUKKjS24kcZfcgBt0yQ3I2CU3YDNdcgO+0CU3yD675AYOm31yo+qSG5C3S26Um8kN9NvkRl"
    "H0yQ3orktuwHf65EbWJzewShvJjfSryQ30u+RGlvXJDZwbuuQGbKZLbiCkfzW5Uf1JcqPokhvAqV9541fe+JU3/v94438BUEsBAi0DLQAAAAgA"
    "AAAhADIQRdV/EAAAQCIAAAUAAAAAAAAAAAAAAIABAAAAAFQubnB5UEsFBgAAAAABAAEAMwAAALYQAAAAAA=="
)     # npz (base64): T[position, digit, y, x]


def log(*a):
    print(*a, file=sys.stderr, flush=True)


# ---------------------------------------------------------------------------------------------------------------- input

def probe(path):
    out = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                          "stream=codec_name,width,height,color_range,color_space,color_transfer,color_primaries,"
                          "has_b_frames:packet=pts_time", "-of", "json", path], capture_output=True, text=True)
    if out.returncode:
        sys.exit(f"dvrfix: cannot read {path}: {out.stderr.strip()}")
    d = json.loads(out.stdout)
    if not d.get("streams"):
        sys.exit(f"dvrfix: no video in {path}")
    info = d["streams"][0]
    info["pts"] = np.sort(np.array([float(p["pts_time"]) for p in d["packets"] if "pts_time" in p]))
    return info


def decode(path, size, pix):
    """Every recorded frame as raw bytes, none dropped or doubled."""
    w, h = size
    vf = ["-vf", f"scale={w}:{h}:flags=area"] if pix == "gray" else []
    n = w * h if pix == "gray" else w * h * 3 // 2
    p = subprocess.Popen(["ffmpeg", "-v", "error", "-i", path, "-map", "0:v:0", "-fps_mode", "passthrough", *vf,
                          "-pix_fmt", pix, "-f", "rawvideo", "-"], stdout=subprocess.PIPE, bufsize=n)
    try:
        while True:
            b = p.stdout.read(n)
            if len(b) < n:
                break
            yield np.frombuffer(b, np.uint8)
    finally:
        p.stdout.close()
        p.terminate()
        p.wait()


def glyph_mask(g):
    """Thin bright strokes: OSD letters (and whatever looks like them)."""
    return (cv2.morphologyEx(g, cv2.MORPH_TOPHAT, GLYPH_KERNEL) > 70) & (g > 150)


def analyse(path, info):
    """One pass over the file: motion per step, changes of the OSD, places of the OSD."""
    dis = cv2.DISOpticalFlow_create(cv2.DISOPTICAL_FLOW_PRESET_FAST)
    flow, diff, change, clock, persist, static = [], [], [], [], [], []
    cx, cy, cw, ch = REC_CLOCK
    prev_s = prev_g = prev_m = None
    count = np.zeros((AH, AW), np.uint16)
    moved = np.zeros((AH, AW), np.float32)
    n = n_moved = 0

    def close_chunk():
        persist.append(np.packbits(count > 0.35 * max(n, 1)))
        if n_moved >= 20:
            m = cv2.GaussianBlur(moved, (5, 5), 0)
            persist_static = m < 0.3 * np.median(m)
        else:
            persist_static = np.zeros((AH, AW), bool)
        static.append(np.packbits(persist_static))

    for b in decode(path, (AW, AH), "gray"):
        g = b.reshape(AH, AW)
        s = cv2.resize(g, (FW, FH), interpolation=cv2.INTER_AREA)
        m = glyph_mask(g).astype(np.uint8)
        clock.append(g[cy:cy + ch, cx:cx + cw].copy())
        if prev_s is not None:
            f = dis.calc(prev_s, s, None)
            f = cv2.resize(f, GRID, interpolation=cv2.INTER_AREA)
            flow.append(f)
            diff.append(float(cv2.absdiff(prev_s, s)[40:230, 20:410].mean()))
            change.append(cv2.resize(cv2.absdiff(m, prev_m) * 255, (160, 54), interpolation=cv2.INTER_AREA))
            if np.sqrt((f ** 2).sum(-1)).mean() > 1:
                cv2.accumulate(cv2.absdiff(g, prev_g), moved)
                n_moved += 1
        count += m
        n += 1
        if n == CHUNK:
            close_chunk()
            count[:] = 0
            moved[:] = 0
            n = n_moved = 0
        prev_s, prev_g, prev_m = s, g, m
    if n:
        close_chunk()
    if len(clock) < 3:
        sys.exit("dvrfix: fewer than three frames")
    return dict(flow=np.array(flow, np.float32), diff=np.array(diff), change=np.array(change), clock=np.array(clock),
                persist=np.array(persist), static=np.array(static))


# ------------------------------------------------------------------------------------------------------------ the steps
#
# The panel is sampled in slots of 20 ms. `rate` source frames pass per slot (60/50 = 1.2), so the source position is
# u(k) = u(k-1) + rate * m, m the slots since the last recorded frame (1, or more where the recorder lost some), and the
# picture shown is frame floor(u). Without losses that gives the steps 1 1 1 1 2. Viterbi over u finds the path that
# fits the measured motion and the clocks in the picture best.

def steps_evidence(flow, step=None):
    """Motion of each step in units of the local motion per source frame, how far off it may be, and the motion."""
    f = flow[:, 1:8, 1:13].reshape(len(flow), -1)
    n, r = len(f), 4
    per = f if step is None else f / np.maximum(step, 1)[:, None]
    pad = np.pad(per, ((r, r), (0, 0)), mode="edge")
    win = np.stack([pad[i:i + n] for i in range(2 * r + 1) if i != r or step is None])
    v = np.median(win, axis=0)
    # every cell of the picture says how far it moved; the weighted median does not mind broken blocks or the overlay
    f2, v2 = f.reshape(n, -1, 2), v.reshape(n, -1, 2)
    vv = (v2 ** 2).sum(-1)
    cell = (f2 * v2).sum(-1) / (vv + 1e-6)
    weight = np.sqrt(vv) + 1e-6
    order = np.argsort(cell, axis=1)
    c, w = np.take_along_axis(cell, order, 1), np.take_along_axis(weight, order, 1)
    cum = np.cumsum(w, 1) / w.sum(1, keepdims=True)
    at = lambda q: np.take_along_axis(c, (cum < q).sum(1, keepdims=True).clip(0, c.shape[1] - 1), 1)[:, 0]
    ratio = at(0.5)
    spread = (at(0.75) - at(0.25)) / 1.35
    mag = np.sqrt(vv.mean(1))
    sigma = np.sqrt(0.1 ** 2 + (0.25 / (mag + 1e-3)) ** 2 + (0.35 * spread) ** 2)
    return ratio, sigma, mag


def evidence_table(ratio, sigma, mag, smax):
    s = np.arange(smax + 1)[None]
    sg = np.sqrt(sigma[:, None] ** 2 + (0.07 * s) ** 2 + (np.maximum(s * mag[:, None] - 20, 0) / 10) ** 2)
    # a wide error must not win by itself, so only the misfit counts
    return -np.minimum(0.5 * ((ratio[:, None] - s) / sg) ** 2, 6.0)


def viterbi(table, rate, least, p_loss, ref=None, anchors=None, half=20, burst=None):
    """Source position per recorded frame, in 1/Q frames. ref: position expected per frame (the band's middle, int bins);
    anchors: {frame: [(position, sigma)]} in bins; without ref only the phase is followed.
    burst: slots per step where the file's own times show a long stop. Elsewhere lost slots come one at a time."""
    n, smax = len(table), table.shape[1] - 1
    size = Q if ref is None else 2 * half * Q
    mmax = min(50, max([8, int(least.max()) + 4] + ([] if burst is None else [int(burst.max()) + 2])))
    moves = []
    for m in range(1, mmax + 1):
        lm = np.log(1 - p_loss) if m == 1 else np.log(p_loss) - 2.5 * (m - 2)
        for e, pe in ((0, 0.8), (-1, 0.098), (1, 0.098), (-3, 0.002), (3, 0.002)):
            moves.append((m, int(round(rate * Q * m)) + e, lm + np.log(pe)))
    score = np.zeros(size, np.float32)
    back = np.zeros((n, size), np.uint8)
    idx = np.arange(size)
    if anchors and 0 in anchors:
        for a, sg in anchors[0]:
            score -= np.minimum(np.abs(idx - size // 2 + ref[0] - a) / sg, 8)
    for k in range(n):                          # step k: frame k -> k + 1
        shift = 0 if ref is None else ref[k + 1] - ref[k]
        best = np.full(size, -1e9, np.float32)
        which = np.zeros(size, np.uint8)
        base = 0 if ref is None else ref[k] - size // 2
        for i, (m, adv, lp) in enumerate(moves):
            if m < least[k]:
                continue
            if m > 2:                               # slots known to have passed cost nothing
                known = max(least[k], burst[k] if burst is not None else 1)
                lp = lp + 2.5 * min(m - 2, known - 1)
            src = idx - adv + shift             # state before, for every state after
            if ref is None:
                src, ok = src % Q, None
                ph = src
            else:
                ok = (src >= 0) & (src < size)
                ph = (src + base) % Q
            s = np.minimum((ph + adv) // Q, smax)
            c = (score[src] if ok is None else np.where(ok, score[np.clip(src, 0, size - 1)], -1e9)) + lp + table[k, s]
            w = c > best
            best[w] = c[w]
            which[w] = i
        if anchors and k + 1 in anchors:
            for a, sg in anchors[k + 1]:
                best = best - np.minimum(np.abs(idx - size // 2 + ref[k + 1] - a) / sg, 8)
        top = best.max()
        score = best - top
        back[k] = which
    # total score again along the path, for comparing rates
    b = int(score.argmax())
    u = np.zeros(n + 1, np.int64)
    slots = np.zeros(n, np.int32)
    advs = np.zeros(n, np.int64)
    total = 0.0
    for k in range(n - 1, -1, -1):
        m, adv, lp = moves[back[k, b]]
        slots[k], advs[k] = m, adv
        shift = 0 if ref is None else ref[k + 1] - ref[k]
        b = (b - adv + shift) % Q if ref is None else b - adv + shift
        total += lp
    start = b if ref is None else b - size // 2 + ref[0]
    u[0] = start
    u[1:] = start + np.cumsum(advs)
    st = np.diff(u // Q)
    total += float(table[np.arange(n), np.minimum(st, smax)].sum())
    return u, slots, total


# clocks in the picture: whole seconds that pass where a digit changes

def read_rec_clock(crops):
    """DJI's recording time (mm:ss): [(recorded frame where a second begins, second)] and how well it reads, or None."""
    if not REC_TEMPLATES:
        return None
    t = np.load(io.BytesIO(base64.b64decode(REC_TEMPLATES)))["T"].astype(np.float32)
    x = np.stack([c - cv2.GaussianBlur(c, (0, 0), 4) for c in crops.astype(np.float32)]).clip(-40, 40)
    x -= x.mean((1, 2), keepdims=True)
    n, top = len(crops), min(3599, int(len(crops) / 25) + 30)
    pos = []
    for p, (a, b) in enumerate(REC_DIGITS):
        v = x[:, :, a:b].reshape(n, -1)
        v = v / (np.linalg.norm(v, axis=1, keepdims=True) + 30)
        q = t[p].reshape(10, -1)
        q = q - q.mean(1, keepdims=True)
        pos.append(v @ (q / (np.linalg.norm(q, axis=1, keepdims=True) + 1e-6)).T)
    sec = np.arange(top)
    s = 4 * (pos[0][:, sec // 600 % 6] + pos[1][:, sec // 60 % 10] + pos[2][:, sec // 10 % 6] + pos[3][:, sec % 10])
    hidden = s.max(1) / 16 < 0.45                   # a menu in front of it, or not there at all
    s[hidden] = 0
    score, back = s[0].copy(), np.zeros((n, top), np.int8)
    for k in range(1, n):
        c = np.stack([score, np.r_[-1e9, score[:-1]] - 2, np.r_[-1e9, -1e9, score[:-2]] - 5])
        back[k] = c.argmax(0)
        score = c.max(0) + s[k]
    out = np.zeros(n, int)
    out[-1] = score.argmax()
    for k in range(n - 1, 0, -1):
        out[k - 1] = out[k] - int(back[k, out[k]])
    if hidden.mean() > 0.5:
        return None
    fit = float(np.median(s[np.arange(n), out][~hidden]) / 16)
    ticks = [(int(k), int(out[k])) for k in np.where(np.diff(out) > 0)[0] + 1 if not hidden[max(0, k - 3):k + 3].any()]
    return ticks, fit


def find_ticks(change, pos, sure):
    """Any other clock: a place where strokes change once a second. pos: source frame per recorded frame (roughly),
    sure: where the motion says so.     Returns [(recorded frame, second)], chains split where seconds cannot be counted."""
    x = np.maximum(change.astype(np.float32) - 8, 0)
    n = len(x)
    if n < 400:
        return []

    def later(lo, hi):
        r = np.zeros_like(x)
        for d in range(lo, hi + 1):
            r[:-d] = np.maximum(r[:-d], x[d:])
        return np.minimum(x, r).sum(0)
    act = x.sum(0)
    rate = n / max(pos[-1] - pos[0], 1) * 60                            # recorded frames per second
    once = later(int(rate * .92), int(rate * 1.1)) - later(int(rate * .4), int(rate * .58))
    score = np.where(act > 200, once / (act + 50), 0)
    best, seen = [], []
    for i in np.argsort(-score, axis=None)[:200]:
        y0, x0 = divmod(int(i), score.shape[1])
        if any(abs(y0 - y) < 4 and abs(x0 - x) < 4 for y, x in seen):
            continue
        if len(seen) == 6:
            break
        seen.append((y0, x0))
        if score[y0, x0] < 0.25:
            break
        near = np.zeros_like(score, bool)
        near[max(0, y0 - 3):y0 + 4, max(0, x0 - 3):x0 + 4] = True
        sig = x[:, near & (score > 0.3 * score[y0, x0])].mean(1)
        sig = sig / (np.percentile(sig, 99.5) + 1e-6)
        cand = np.where(sig > 0.25)[0]
        t = pos[cand + 1]
        val, prev, secs = np.zeros(len(cand)), np.full(len(cand), -1), np.zeros(len(cand), int)
        for a in range(len(cand)):
            w = min(float(sig[cand[a]]), 1.0)
            val[a] = w - 0.3
            for b in range(a - 1, max(-1, a - 200), -1):
                dt = t[a] - t[b]
                if dt < 40:
                    continue
                if dt > 60 * 8.5:
                    break
                s = int(round(dt / 60))
                c = w - 0.3 + val[b] - min(((dt - 60 * s) / (5 + 1.2 * s)) ** 2 * 0.3, 2) - 0.3 * (s - 1)
                if c > val[a]:
                    val[a], prev[a], secs[a] = c, b, s
        if len(cand) == 0:
            continue
        a, chain = int(val.argmax()), []
        total = float(val[a])
        while a >= 0:
            chain.append((int(cand[a]) + 1, int(secs[a])))
            a = int(prev[a])
        chain.reverse()
        out, s = [], 0
        for j, (k, d) in enumerate(chain):
            s += d if j else 0
            out.append((k, s))
        # a clock ticks evenly; a value that happens to change about once a second does not
        k, s = np.array(out).T
        if len(k) >= 6 and len(k) >= 0.6 * (s[-1] + 1):
            late = np.diff(pos[k]) - 60 * np.diff(s)
            uneven = float(np.std(late))
            seen_moving = np.array([sure[p:q].mean() > 0.9 for p, q in zip(k[:-1], k[1:])])
            off = abs(float(np.median(late[seen_moving]))) if seen_moving.sum() >= 5 else 0.0
            if uneven < 6 and off < 1.2:
                best.append((total / (2 + uneven + off), (x0 * 12, y0 * 20), out))
    if not best:
        return []
    _, where, ticks = max(best)
    return ticks, where


def duplicates(diff):
    """Recorded frames that show the same picture as the one before."""
    med = np.array([np.median(diff[max(0, i - 25):i + 26]) for i in range(len(diff))])
    return np.r_[False, (diff < 0.3) & (diff < 0.15 * med)]


def steps_from_motion(an, info, use_clock=True, rate=None):
    """Source frame number per recorded frame from the picture itself. Replaceable: see steps_from_log."""
    n = len(an["diff"]) + 1
    dup = duplicates(an["diff"])
    # short freezes (a source frame did not arrive) are taken out and their slots given to the next step
    keep = np.ones(n, bool)
    k = 1
    while k < n:
        if dup[k]:
            e = k
            while e < n and dup[e]:
                e += 1
            if e - k <= 3 and e < n:
                keep[k:e] = False
            k = e
        k += 1
    kept = np.where(keep)[0]
    least = np.diff(kept)
    flow = an["flow"].copy()
    flat = an["diff"] < 0.3                         # nothing to see in a frozen picture
    f = flow[kept[1:] - 1]
    flat = flat[kept[1:] - 1]
    flat = flat | np.r_[False, flat[:-1]]

    def table_for(step):
        ratio, sigma, mag = steps_evidence(f, step)
        tb = evidence_table(ratio, sigma, mag, 24)
        tb[flat] = 0
        tb[:, 0] = -50                              # two recorded frames never share a source frame
        return tb, mag, ratio

    pts = info["pts"]
    tb, mag, ratio = table_for(None)
    moving = float(np.mean((mag > 1) & ~flat))
    rc = read_rec_clock(an["clock"]) if use_clock and info["width"] == 1920 else None
    if rate is None:
        second = np.median([b[0] - a[0] for a, b in zip(rc[0], rc[0][1:]) if b[1] == a[1] + 1]) if rc and len(rc[0]) > 9 else 0
        if second:                                  # recorded frames per second on the clock: 50 at most, or 60
            rate = 1.2 if second < 54 else 1.0
        elif moving * len(tb) > 300:
            rate = max((1.2, 1.0), key=lambda r: viterbi(tb, r, least, 0.05)[2])
        else:                                       # too little to see: believe the file
            rate = 1.0 if len(pts) > 2 and abs(np.median(np.diff(pts)) - 1 / 60) < 1e-3 else 1.2
    burst = np.add.reduceat(np.maximum(np.round(np.diff(pts) * 50), 1) - 1, kept[:-1]).astype(int) + 1
    burst[burst < 4] = 1                            # shorter gaps in the file say nothing, they are noise
    p_loss = 0.05
    for _ in range(3):
        u, slots, total = viterbi(tb, rate, least, p_loss, burst=burst)
        extra = (slots > least).mean()
        p_loss = float(np.clip(extra, 0.005, 0.4))
        tb, mag, ratio = table_for(np.diff(u // Q))
    rep = dict(method="motion", rate=rate, moving=round(moving, 3), duplicates=int(dup.sum()),
               frames_without_clock=int(u[-1] // Q - u[0] // Q + 1), clock=None)

    # clocks: they say how much time passed where the motion cannot
    ticks, sig = [], 2.5
    if use_clock and rate != 1.0:
        if rc:
            ticks, fit = rc
            rep["clock"] = dict(kind="recording time", fit=round(fit, 2))
        else:
            full = np.interp(np.arange(n), kept, u / Q)
            sure = np.ones(n - 1, bool)
            sure[kept[1:] - 1] = (mag > 1) & ~flat
            r = find_ticks(an["change"], full, sure)
            if r:
                ticks, where = r
                sig = 4.0
                rep["clock"] = dict(kind="found", at=where)
    if len(ticks) >= 4:
        rep["clock"]["ticks"] = len(ticks)
        tk = np.array(ticks, float)
        # ticks come late by a varying bit; a straight line through (second, position) is exact by definition
        slot_of = {int(k): i for i, k in enumerate(kept)}
        want = tk[:, 1] * 60 * Q
        base = np.interp(tk[:, 0], kept, u)
        for _ in range(3):
            drift = want - base
            smooth = np.array([np.median(drift[max(0, i - 3):i + 4]) for i in range(len(drift))])
            ref = u + np.interp(kept, tk[:, 0], smooth)
            ref = np.round(np.maximum.accumulate(ref)).astype(np.int64)
            anchors = collections.defaultdict(list)
            for (k, s), w in zip(ticks, want):
                while k not in slot_of and k < n:
                    k += 1
                if k in slot_of:
                    anchors[slot_of[k]].append((w, sig * Q))
            u2, slots, _ = viterbi(tb, rate, least, p_loss, ref, anchors, burst=burst)
            extra = float(np.clip((slots > least).mean(), 0.005, 0.5))
            tb, mag, ratio = table_for(np.diff(u2 // Q))
            if abs(extra - p_loss) < 0.002:
                break
            p_loss = extra
            u, base = u2, np.interp(tk[:, 0], kept, u2)
        u = u2
        res = np.interp(tk[:, 0], kept, u) - want
        rep["clock"]["spread_frames"] = round(float(np.std(res) / Q), 2)
    rep["loss"] = round(float((slots > least).mean()), 4)
    src = u // Q
    out = np.zeros(n, np.int64)
    out[kept] = src
    for k in np.where(~keep)[0]:                    # a frozen frame stands where it was shown
        out[k] = out[k - 1] + 1
    out -= out[0]
    step = np.diff(src)
    hard = (mag > 1) & ~flat
    if hard.any():
        rep["misfit"] = round(float(np.mean(np.abs(ratio - step)[hard] > 0.5)), 4)
    return out, ~keep, rep


def steps_from_pts(info):
    """The file's own times: right only for a recording that was clean from the start."""
    src = np.round((info["pts"] - info["pts"][0]) * 60).astype(np.int64)
    return src, np.r_[False, np.diff(src) <= 0], dict(method="pts", rate=None)


def steps_from_log(path, n):
    """A timeline from the goggles: one line per recorded frame, `source_frame[,seconds]`, # for comments.
    Provisional format: the log does not exist yet. Any reader that returns (numbers, repeated, report) will do."""
    src = []
    with open(path) as fh:
        for line in fh:
            line = line.split("#")[0].strip()
            if line:
                src.append(int(line.split(",")[0]))
    if len(src) != n:
        sys.exit(f"dvrfix: {path} has {len(src)} lines for {n} recorded frames")
    src = np.array(src, np.int64)
    if (np.diff(src) < 0).any():
        sys.exit(f"dvrfix: the numbers in {path} go backwards")
    return src - src[0], np.r_[False, np.diff(src) == 0], dict(method="log", rate=None)


# --------------------------------------------------------------------------------------------------------- made frames

class Maker:
    """Pictures between two recorded ones. Planar YUV 4:2:0 in and out, real frames never pass through here."""

    def __init__(self, w, h, persist, static, grain=0.5, max_diff=14.0):
        self.w, self.h, self.grain, self.max_diff = w, h, grain, max_diff
        yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
        self.xx, self.yy = xx, yy
        self.regions = []
        un = [np.unpackbits(p)[:AW * AH].reshape(AH, AW) for p in persist]
        st = [np.unpackbits(p)[:AW * AH].reshape(AH, AW) for p in static]
        for i in range(len(un)):
            near = np.maximum.reduce(un[max(0, i - 1):i + 2])
            cell = cv2.dilate(near, np.ones((15, 13), np.uint8))
            self.regions.append((cell, cv2.morphologyEx(st[i], cv2.MORPH_OPEN, np.ones((5, 5), np.uint8))))

    def split(self, f):
        w, h = self.w, self.h
        y = f[:w * h].reshape(h, w)
        c = f[w * h:].reshape(2, h // 2, w // 2)
        return y, c[0], c[1]

    def osd(self, y, k):
        """Pixels of the overlay in recorded frame k (strokes with their outline, and what never moves)."""
        cell, static = self.regions[min(k // CHUNK, len(self.regions) - 1)]
        g = cv2.resize(y, (AW, AH), interpolation=cv2.INTER_AREA)
        m = (cv2.morphologyEx(g, cv2.MORPH_TOPHAT, GLYPH_KERNEL) > 45) & (g > 110) & (cell > 0)
        m = cv2.dilate(m.astype(np.uint8), np.ones((5, 5), np.uint8)) | static
        return cv2.resize(m, (self.w, self.h), interpolation=cv2.INTER_NEAREST)

    @staticmethod
    def fill(y, m):
        """The picture without its overlay, for the motion search and as a last resort."""
        g = cv2.resize(y, (MW, MH), interpolation=cv2.INTER_AREA).astype(np.float32)
        v = 1 - cv2.resize(m.astype(np.float32), (MW, MH), interpolation=cv2.INTER_AREA)
        v[v < 0.99] = 0
        num, den, out = g * v, v, g * v
        have = v.copy()
        for r in (9, 25, 71):
            b, d = cv2.blur(num, (r, r)), cv2.blur(den, (r, r))
            take = (have == 0) & (d > 0.02)
            out[take] = b[take] / d[take]
            have[take] = 1
        return out.clip(0, 255).astype(np.uint8)

    def warp(self, planes, mask, fx, fy):
        mx, my = self.xx + fx, self.yy + fy
        y = cv2.remap(planes[0], mx, my, cv2.INTER_CUBIC, borderMode=cv2.BORDER_REPLICATE)
        hx, hy = (mx[::2, ::2] - 0.0) / 2, (my[::2, ::2] - 0.0) / 2
        c = [cv2.remap(p, hx, hy, cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE) for p in planes[1:]]
        bad = cv2.remap(mask, mx, my, cv2.INTER_NEAREST, borderMode=cv2.BORDER_CONSTANT, borderValue=2)
        return y, c, bad

    def between(self, a, b, ka, kb, times, before=None, after=None, d_before=1, d_after=1, gap=2):
        """Made frames at `times` (0..1 between a and b); None where no honest picture can be made.
        before/after: the recorded frames around, d_*: their distance in source frames, gap: that of a and b."""
        pa, pb = self.split(a), self.split(b)
        ma, mb = self.osd(pa[0], ka), self.osd(pb[0], kb)
        dis = cv2.DISOpticalFlow_create(cv2.DISOPTICAL_FLOW_PRESET_MEDIUM)
        ga, gb = self.fill(pa[0], ma), self.fill(pb[0], mb)
        f01, f10 = dis.calc(ga, gb, None), dis.calc(gb, ga, None)
        sx, sy = self.w / MW, self.h / MH
        gx, gy = np.meshgrid(np.arange(MW, dtype=np.float32), np.arange(MH, dtype=np.float32))
        fast = cv2.DISOpticalFlow_create(cv2.DISOPTICAL_FLOW_PRESET_FAST)
        out = []
        for t in times:
            ft0 = -(1 - t) * t * f01 + t * t * f10
            ft1 = (1 - t) ** 2 * f01 - t * (1 - t) * f10
            # what is left between the two warped pictures is the error of the motion: share it out
            wa = cv2.remap(ga, gx + ft0[..., 0], gy + ft0[..., 1], cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
            wb = cv2.remap(gb, gx + ft1[..., 0], gy + ft1[..., 1], cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
            rest = cv2.blur(fast.calc(wa, wb, None), (9, 9))
            ft0, ft1 = ft0 - t * rest, ft1 + (1 - t) * rest
            up = lambda f, s: cv2.resize(f, (self.w, self.h), interpolation=cv2.INTER_LINEAR) * s
            a0, a1 = up(ft0[..., 0], sx), up(ft0[..., 1], sy)
            b0, b1 = up(ft1[..., 0], sx), up(ft1[..., 1], sy)
            ya, ca, bada = self.warp(pa, ma, a0, a1)
            yb, cb, badb = self.warp(pb, mb, b0, b1)
            near = t <= 0.5
            g = 0.5 + 0.5 * self.grain
            w0 = g if near else 1 - g
            # where the two disagree one of them is broken or covered: the recorded frames around tell which
            small = (self.w // 2, self.h // 2)
            d = cv2.resize(cv2.absdiff(ya, yb), small, interpolation=cv2.INTER_AREA).astype(np.float32)
            known = cv2.resize(((bada == 0) & (badb == 0)).astype(np.float32), small, interpolation=cv2.INTER_AREA)
            d = cv2.blur(d * known, (9, 9))
            noise = float(np.median(d))
            fight = d > max(self.max_diff, 2.2 * noise)
            share = float(fight.mean())
            if share > 0.35 or noise > self.max_diff:
                out.append(None)
                continue
            w = np.full((self.h, self.w), w0, np.float32)
            if share > 0:
                sa, sb = (cv2.resize(p, small, interpolation=cv2.INTER_AREA).astype(np.float32) for p in (ya, yb))
                ea, eb = np.full_like(d, 1e3), np.full_like(d, 1e3)
                for img, dist, sign, fx, fy in ((before, d_before, 1, a0, a1), (after, d_after, -1, b0, b1)):
                    if img is None:
                        continue
                    full = t * gap if sign > 0 else (1 - t) * gap
                    k = (full + dist) / max(full, 1e-3)
                    ref = cv2.remap(self.split(img)[0], (self.xx + fx * k)[::2, ::2], (self.yy + fy * k)[::2, ::2],
                                    cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE).astype(np.float32)
                    ea = np.minimum(ea, cv2.blur(np.abs(sa - ref), (9, 9)))
                    eb = np.minimum(eb, cv2.blur(np.abs(sb - ref), (9, 9)))
                pick = np.where(ea <= eb, 1.0, 0.0).astype(np.float32)
                # covered by something: the side that sees it. Broken picture: as broken as the nearer recorded frame,
                # so a made frame neither hides a break-up nor spreads it
                limit = max(self.max_diff, 2.2 * noise)
                broken = fight & (np.maximum(ea, eb) > limit)
                pick[broken] = 1.0 if near else 0.0
                zone = cv2.dilate(fight.astype(np.uint8), np.ones((9, 9), np.uint8)).astype(np.float32)
                zone = cv2.blur(zone, (5, 5))
                w = cv2.resize(zone * pick + (1 - zone) * w0, (self.w, self.h), interpolation=cv2.INTER_LINEAR)
            w[(bada > 0) & (badb == 0)] = 0
            w[(badb > 0) & (bada == 0)] = 1
            y = ya.astype(np.float32) * w + yb.astype(np.float32) * (1 - w)
            both = ((bada > 0) & (badb > 0)).astype(np.uint8)
            src, m, cc = (pa, ma, pa) if near else (pb, mb, pb)
            if both.any():                          # the overlay hides it in both: the filled picture
                f = cv2.remap(ga if near else gb, gx + (ft0 if near else ft1)[..., 0], gy + (ft0 if near else ft1)[..., 1],
                              cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
                y = np.where(both > 0, cv2.resize(f, (self.w, self.h)).astype(np.float32), y)
            y = np.where(m > 0, src[0], y.clip(0, 255) + 0.5).astype(np.uint8)      # the overlay: whole, from one frame
            if cv2.absdiff(y, src[0]).mean() < 1 and cv2.absdiff(pa[0], pb[0]).mean() > 10:
                out.append(None)                    # nothing but a copy, as in a total break-up: call it that
                continue
            mc = m.reshape(self.h // 2, 2, self.w // 2, 2).max((1, 3)) > 0
            wc = cv2.resize(w, (self.w // 2, self.h // 2), interpolation=cv2.INTER_AREA)
            uv = [np.where(mc, o, p.astype(np.float32) * wc + q.astype(np.float32) * (1 - wc) + 0.5).astype(np.uint8)
                  for p, q, o in zip(ca, cb, cc[1:])]
            out.append(np.concatenate([y.ravel(), uv[0].ravel(), uv[1].ravel()]))
        return out


# ------------------------------------------------------------------------------------------------------------- output

def encoder(a, info, out, meta_from):
    w, h = info["width"], info["height"]
    col = []
    for k, f in (("color_range", "-color_range"), ("color_space", "-colorspace"), ("color_transfer", "-color_trc"),
                 ("color_primaries", "-color_primaries")):
        v = info.get(k) or "unknown"
        if v == "unknown" and k != "color_range" and info.get("color_space", "unknown") in ("bt709", "unknown"):
            v = "bt709"                             # the goggles name the matrix only
        if v != "unknown":
            col += [f, v]
    q = {"x264": ["-c:v", "libx264", "-preset", a.preset, "-crf", str(a.crf)],
         "x265": ["-c:v", "libx265", "-preset", a.preset, "-crf", str(a.crf), "-tag:v", "hvc1"],
         "vt": ["-c:v", "h264_videotoolbox", "-b:v", a.bitrate, "-profile:v", "high"]}[a.encoder]
    if a.keep_real_only:
        q += ["-bf", "0"]
    bsf = []
    if info.get("color_space", "unknown") in ("bt709", "unknown"):      # ffmpeg drops these two for raw input
        bsf = [("hevc" if a.encoder == "x265" else "h264") +
               "_metadata=colour_primaries=1:transfer_characteristics=1:matrix_coefficients=1"]
    if a.strip_metadata:
        meta = ["-map_metadata", "-1", "-fflags", "+bitexact", "-flags:v", "+bitexact", "-metadata:s:v", "encoder="]
        if a.encoder != "x265":
            bsf += ["filter_units=remove_types=6"]
        src = []
    else:
        src, meta = ["-i", meta_from], ["-map_metadata", "1"]
    return subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", f"{w}x{h}",
                             "-r", "60", "-i", "-", *src, "-map", "0:v", *meta, *(["-bsf:v", ",".join(bsf)] if bsf else []), *q, "-pix_fmt", "yuv420p", *col,
                             *([] if a.keep_real_only else ["-movflags", "+faststart"]), out],
                            stdin=subprocess.PIPE, bufsize=w * h * 2)


def boxes(b, at=0, end=None):
    end = len(b) if end is None else end
    while at + 8 <= end:
        size, kind = struct.unpack(">I4s", b[at:at + 8])
        head = 8
        if size == 1:
            size, head = struct.unpack(">Q", b[at + 8:at + 16])[0], 16
        elif size == 0:
            size = end - at
        if size < head or at + size > end:
            raise ValueError("broken MOV")
        yield kind, at, at + head, at + size
        at += size


def retime(path, gaps, unit=60):
    """Give every sample of a one-track file without B-frames its own duration (gaps in 1/unit s). moov must be last."""
    scale = unit * 1000
    runs = []
    for g in gaps:
        if runs and runs[-1][1] == g:
            runs[-1][0] += 1
        else:
            runs.append([1, g])
    total = int(sum(gaps))
    with open(path, "r+b") as fh:
        at, size = 0, os.path.getsize(path)
        while at < size:
            fh.seek(at)
            h = fh.read(16)
            n, kind = struct.unpack(">I4s", h[:8])
            n = struct.unpack(">Q", h[8:16])[0] if n == 1 else n or size - at
            if kind == b"moov":
                break
            at += n
        if at + n != size:
            raise ValueError("moov is not the last box")
        fh.seek(at)
        moov = fh.read(n)
        movie_scale = None

        def build(b, at, end):
            nonlocal movie_scale
            out = b""
            for kind, a, p, e in boxes(b, at, end):
                d = bytearray(b[p:e])
                if kind in (b"trak", b"mdia", b"minf", b"stbl", b"edts"):
                    d = build(b, p, e)
                elif kind == b"mvhd":
                    movie_scale = struct.unpack(">I", d[12:16])[0]
                    struct.pack_into(">I", d, 16, total * movie_scale // unit)
                elif kind == b"tkhd":
                    struct.pack_into(">I", d, 20, total * movie_scale // unit)
                elif kind == b"mdhd":
                    struct.pack_into(">II", d, 12, scale, total * 1000)
                elif kind == b"elst":
                    d = bytearray(struct.pack(">IIIiI", 0, 1, total * movie_scale // unit, 0, 0x10000))
                elif kind == b"stts":
                    d = struct.pack(">II", 0, len(runs)) + b"".join(
                        struct.pack(">II", c, int(g) * 1000) for c, g in runs)
                out += struct.pack(">I4s", len(d) + 8, kind) + bytes(d)
            return out
        new = build(moov, 8, len(moov))
        fh.seek(at)
        fh.write(struct.pack(">I4s", len(new) + 8, b"moov") + new)
        fh.truncate()


def copy_retimed(path, out, gaps, strip):
    meta = ["-map_metadata", "-1", "-fflags", "+bitexact"] if strip else []
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", path, "-map", "0:v:0", "-c", "copy", *meta, out], check=True)
    retime(out, gaps)


def render(path, out, info, src, dup, an, a, first, last):
    """Recorded frames to their places, the gaps filled. Returns a record per output frame."""
    w, h = info["width"], info["height"]
    maker = Maker(w, h, an["persist"], an["static"], a.grain, a.max_diff) if not a.no_interp else None
    enc = encoder(a, info, out, path)
    pool = cf.ThreadPoolExecutor(a.jobs)
    cv2.setNumThreads(2)
    frames, queue = [], collections.deque()
    zero = int(src[first])

    def drain(limit):
        while len(queue) > limit:
            job, recs, hold = queue.popleft()
            if job is None:
                enc.stdin.write(hold[0])
                frames.extend(recs)
                continue
            made = job.result()
            for i, (pic, rec) in enumerate(zip(made, recs)):
                if pic is None:
                    side = 0 if rec["t"] <= 0.5 else 1
                    pic = hold[side]
                    rec.update(kind="repeated", of=rec["between"][side])
                    if rec["why"] == "made":
                        rec["why"] = "pictures do not fit"
                if rec["kind"] == "made":
                    rec.pop("why")
                rec.pop("t")
                enc.stdin.write(pic)
                frames.append(rec)

    # real frames in order, with one before and one after each gap
    win = collections.deque(maxlen=4)           # (recorded number, picture)
    started = time.time()

    def gap_between(p, q, before, after):
        n = int(src[q[0]] - src[p[0]]) - 1
        if n <= 0:
            return
        ts = [(i + 1) / (n + 1) for i in range(n)]
        recs = [dict(src=int(src[p[0]]) + i + 1 - zero, kind="made", between=[p[0], q[0]], t=t, why="made")
                for i, t in enumerate(ts)]
        if a.no_interp or n > a.max_gap:
            for r in recs:
                r["why"] = "asked for" if a.no_interp else "gap too long"
            job = cf.Future()
            job.set_result([None] * n)
        else:
            job = pool.submit(maker.between, p[1], q[1], p[0], q[0], ts, before and before[1], after and after[1],
                              int(src[p[0]] - src[before[0]]) if before else 1,
                              int(src[after[0]] - src[q[0]]) if after else 1, n + 1)
        queue.append((job, recs, (p[1], q[1])))

    def real(p):
        queue.append((None, [dict(src=int(src[p[0]]) - zero, kind="real", rec=p[0])], (p[1],)))

    def push(item):
        """win = [.., before, p, q]; the gap p-q is made once the frame after q is known."""
        win.append(item)
        if len(win) == 1:
            real(item)
        elif len(win) >= 3:
            before = win[-4] if len(win) == 4 else None
            gap_between(win[-3], win[-2], before, item)
            real(win[-2])
        drain(2 * a.jobs)

    try:
        for k, b in enumerate(decode(path, (w, h), "yuv420p")):
            if k < first or (dup[k] and k != first):
                continue
            if k > last:
                break
            push((k, b))
            if k % 600 == 0 and k > first:
                log(f"  {k}/{last}  {(k - first) / (time.time() - started):.1f} recorded frames/s")
        if len(win) >= 2:
            gap_between(win[-2], win[-1], win[-3] if len(win) > 2 else None, None)
            real(win[-1])
        drain(0)
    finally:
        pool.shutdown(cancel_futures=True)
        enc.stdin.close()
        rc = enc.wait()
    if rc:
        sys.exit("dvrfix: the encoder failed")
    return frames


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], epilog="Times for --start/--end are the input file's.")
    p.add_argument("input")
    p.add_argument("-o", "--output")
    p.add_argument("--no-interp", action="store_true", help="repeat a recorded frame where one is missing")
    p.add_argument("--keep-real-only", action="store_true", help="recorded frames only, at their true times (VFR)")
    p.add_argument("--start", type=float, default=0, help="seconds in the input file")
    p.add_argument("--end", type=float, help="seconds in the input file")
    p.add_argument("--strip-metadata", action="store_true", help="no dates, names or encoder notes in the output")
    p.add_argument("--steps-from", default="motion", metavar="motion|pts|log:FILE",
                   help="where the source frame numbers come from (default: motion)")
    p.add_argument("--no-clock", action="store_true", help="do not use the clocks in the picture")
    p.add_argument("--rate", type=float, choices=(1.0, 1.2), help="source frames per recorder slot (default: found out)")
    p.add_argument("--max-gap", type=int, default=4, help="longer gaps are filled with repeats (default 4)")
    p.add_argument("--max-diff", type=float, default=14, help="how much the two sides may differ (default 14)")
    p.add_argument("--grain", type=float, default=0.5, help="0 = equal blend, 1 = one side only, keeps the noise (0.5)")
    p.add_argument("--encoder", choices=("x264", "x265", "vt"), default="x264")
    p.add_argument("--crf", type=int, default=17)
    p.add_argument("--preset", default="fast")
    p.add_argument("--bitrate", default="40M", help="for --encoder vt")
    p.add_argument("--jobs", type=int, default=max(2, (os.cpu_count() or 4) // 2))
    p.add_argument("--json", help="sidecar file (default: next to the output)")
    p.add_argument("--no-video", action="store_true", help="numbers only: write the sidecar, no video")
    p.add_argument("--cache", help="npz to keep the analysis in, for repeated runs")
    a = p.parse_args()

    stem = os.path.splitext(a.input)[0]
    out = a.output or stem + ("_real.mov" if a.keep_real_only else "_60.mp4")
    if os.path.abspath(out) == os.path.abspath(a.input):
        sys.exit("dvrfix: output would overwrite the input")
    info = probe(a.input)
    t0 = time.time()
    if a.cache and os.path.exists(a.cache):
        an = dict(np.load(a.cache))
    else:
        an = analyse(a.input, info)
        if a.cache:
            np.savez(a.cache, **an)
    n = len(an["clock"])
    t1 = time.time()
    if len(info["pts"]) != n:
        log(f"dvrfix: {len(info['pts'])} packets but {n} pictures; using the pictures")
        info["pts"] = info["pts"][:n] if len(info["pts"]) > n else np.arange(n) / 50
    pts = info["pts"]
    if a.steps_from == "motion":
        src, dup, rep = steps_from_motion(an, info, not a.no_clock, a.rate)
    elif a.steps_from == "pts":
        src, dup, rep = steps_from_pts(info)
    elif a.steps_from.startswith("log:"):
        src, dup, rep = steps_from_log(a.steps_from[4:], n)
    else:
        sys.exit("dvrfix: --steps-from motion, pts or log:FILE")
    t2 = time.time()
    inside = np.where((pts - pts[0] >= a.start) & (pts - pts[0] < (a.end if a.end is not None else 1e9)))[0]
    if not len(inside):
        sys.exit("dvrfix: nothing between --start and --end")
    first, last = int(inside[0]), int(inside[-1])
    whole = first == 0 and last == n - 1
    missing = int(src[last] - src[first] + 1 - len(np.unique(src[first:last + 1])))
    clean = missing == 0 and not dup[first:last + 1].any()
    rep.update(recorded=n, source_frames=int(src[-1] + 1), seconds=round(float(src[-1] + 1) / 60, 3),
               file_seconds=round(float(pts[-1] - pts[0] + np.median(np.diff(pts))), 3))
    log(f"dvrfix: {n} recorded frames are {rep['source_frames']} source frames: {rep['seconds']} s (file: "
        f"{rep['file_seconds']} s); {json.dumps({k: v for k, v in rep.items() if k not in ('recorded', 'source_frames')})}")

    gaps = np.maximum(np.diff(src[first:last + 1]), 1).tolist() + [1]
    times = np.r_[0, np.cumsum(gaps)[:-1]]
    no_b = not int(info.get("has_b_frames") or 0)
    real = [dict(src=int(t), kind="real", rec=first + i) for i, t in enumerate(times)]
    how = "encoded"
    if a.no_video:
        frames, how, out = real, "no video", None
    elif whole and no_b and (a.keep_real_only or clean) and info["codec_name"] in ("h264", "hevc") \
            and out.lower().endswith((".mov", ".mp4", ".m4v")):
        copy_retimed(a.input, out, gaps, a.strip_metadata)
        frames, how = real, "copied, only the times are new"
    elif a.keep_real_only:
        enc = encoder(a, info, out, a.input)
        for k, b in enumerate(decode(a.input, (info["width"], info["height"]), "yuv420p")):
            if k > last:
                break
            if k >= first:
                enc.stdin.write(b)
        enc.stdin.close()
        if enc.wait():
            sys.exit("dvrfix: the encoder failed")
        retime(out, gaps)
        frames = real
    else:
        frames = render(a.input, out, info, src, dup, an, a, first, last)
    kinds = collections.Counter(f["kind"] for f in frames)
    doc = dict(tool="dvrfix " + VERSION, input=os.path.basename(a.input), output=out and os.path.basename(out), fps=60,
               video=how, steps=rep, counts=dict(kinds), dropped_duplicates=[int(k) for k in np.where(dup)[0]],
               fields="src: source frame number (0 = first), also the output time in 1/60 s; rec: recorded frame number; "
                      "between: recorded frames it was made from; of: recorded frame repeated", frames=frames)
    side = a.json or (os.path.splitext(out)[0] if out else stem + "_steps") + ".json"
    with open(side, "w") as fh:
        head = json.dumps({k: v for k, v in doc.items() if k != "frames"}, indent=1)
        fh.write(head[:-2] + ',\n "frames": [\n  ' + ",\n  ".join(json.dumps(f) for f in frames) + "\n ]\n}\n")
    t3 = time.time()
    log(f"dvrfix: {dict(kinds)} -> {out or side} ({how}); analysis {t1 - t0:.1f} s, steps {t2 - t1:.1f} s, "
        f"output {t3 - t2:.1f} s")


if __name__ == "__main__":
    main()
