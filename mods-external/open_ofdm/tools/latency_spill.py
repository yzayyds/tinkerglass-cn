#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Latency of one pair of goggles from a phone's 240 fps clip in which the lamp itself is not to be seen.

The lamp's light on something beside the lens (a bed, a table, a wall) tells when it was switched, the lens tells when
the picture followed. Both are found by themselves: the lens is what changes most, the lamp's light is what is already
dark while the lens is still bright.

    latency_spill.py off.MOV on.MOV                 one result per clip, and the difference to the first
    latency_spill.py clip.MOV --fps 240             the true rate of a clip exported as slow motion (default 240)

Needs numpy and ffmpeg. Trust "lamp off" more: going bright, the lens is burnt out to white before the picture is complete.
"""
import argparse, math, os, subprocess, sys
import numpy as np

W, H = 160, 90


def read(path):
    r = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-vf", f"scale={W}:{H}:flags=area,format=gray16le",
                        "-fps_mode", "passthrough", "-f", "rawvideo", "-"], stdout=subprocess.PIPE, check=True).stdout
    return (np.frombuffer(r, np.uint16).reshape(-1, H, W) / 257.0).astype(np.float32)


def cross(x, a, b, level, sign):
    """Where x passes the level between the pictures a and b, as a fraction of a picture"""
    for i in range(a, b):
        u, v = x[i - 1], x[i]
        if (sign > 0 and u < level <= v) or (sign < 0 and u >= level > v):
            return i - 1 + (level - u) / (v - u)
    return math.nan


def measure(path, fps):
    y = read(path)
    if len(y) < 200:
        sys.exit(f"{path}: too short")
    swing = np.percentile(y[::7], 90, 0) - np.percentile(y[::7], 10, 0)
    lens = swing > 0.6 * swing.max()
    x = y[:, lens].mean(1)
    mid = (np.percentile(x, 10) + np.percentile(x, 90)) / 2
    r = range(40, len(x) - 40)
    edges = {
        +1: [i for i in r if x[i-1] < mid <= x[i] and x[i-30:i-3].max() < mid and x[i+3:i+30].min() > mid],
        -1: [i for i in r if x[i-1] >= mid > x[i] and x[i-30:i-3].min() > mid and x[i+3:i+30].max() < mid],
    }
    if min(map(len, edges.values())) < 5:
        sys.exit(f"{path}: hardly any flashes found")
    cut = np.stack([y[i-24:i+12] for i in edges[-1]])
    lit, late = cut[:, :8].mean(1), cut[:, 18:20].mean(1)       # lamp on; lamp off but the lens still bright
    d = lit - late
    sure = d.mean(0) / (d.std(0) / math.sqrt(len(d)) + 0.02)
    left, right = np.where(lens)[1].min() - 8, np.where(lens)[1].max() + 8
    col = np.arange(W)[None]
    fits = (sure > 15) & (late.mean(0) < 0.15 * lit.mean(0))
    side = max(fits & (col < left), fits & (col > right), key=np.count_nonzero)
    if np.count_nonzero(side) < 20:
        sys.exit(f"{path}: the lamp's light is nowhere to be seen beside the lens")
    w = y[:, side].mean(1)
    out = {}
    for sign in edges:
        z = []
        for i in edges[sign]:
            t_lens = cross(x, i - 6, i + 8, (np.median(x[i-14:i-9]) + np.median(x[i+5:i+10])) / 2, sign)
            w0, w1 = np.median(w[i-24:i-14]), np.median(w[i-3:i if sign < 0 else i - 1])
            if abs(w1 - w0) < 0.25:
                continue
            t_lamp = cross(w, i - 18, i, (w0 + w1) / 2, sign)
            if t_lens == t_lens and t_lamp == t_lamp:
                z.append((t_lens - t_lamp) / fps * 1e3)
        z = np.array(z)
        out[sign] = z[abs(z - np.median(z)) < 20] if len(z) else z
    level = float(lit.mean(0)[side].mean())
    print(f"{os.path.basename(path)}: {len(y) / fps:.0f} s; lamp's light on {np.count_nonzero(side)} of {W * H} places, "
          f"level {level:.1f} of 255")
    if level < 2:
        print("  WARNING: the lamp's light is very weak: 'off' comes out too long and 'on' too short")
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("clip", nargs="+")
    p.add_argument("--fps", type=float, default=240.0, help="pictures a second the phone took")
    o = p.parse_args()
    first = None
    for path in o.clip:
        m = measure(path, o.fps)
        for sign, name in ((-1, "lamp off"), (1, "lamp on ")):
            z = m[sign]
            if len(z) < 5:
                print(f"  {name}: too few flashes")
                continue
            s = z.std(ddof=1)
            line = f"  {name}: {z.mean():5.1f} ms +- {1.97 * s / math.sqrt(len(z)):.1f} (95 %), sd {s:.1f}, {len(z)} flashes"
            if first and len(first[sign]) >= 5:
                q = first[sign]
                line += (f"; {z.mean() - q.mean():+.1f} ms +- "
                         f"{1.97 * math.sqrt(z.var(ddof=1) / len(z) + q.var(ddof=1) / len(q)):.1f} against the first clip")
            print(line)
        first = first or m


if __name__ == "__main__":
    main()
