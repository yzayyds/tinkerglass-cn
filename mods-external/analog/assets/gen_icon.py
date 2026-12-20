#!/usr/bin/env python3
"""Generate assets/icon.rgba (the Analog Channel menu icon, NC01).

An antenna dot with three radio-wave arcs, cyan on transparent, 104x104 like
pcdisplay's icon. Pure math, no image libraries: run it, commit the result.

    python3 mods/analog/assets/gen_icon.py
"""
import math
import pathlib
import struct

W = H = 104
CX, CY = 30.0, 74.0                     # the antenna
DOT_R, STROKE = 6.5, 6.0
# radius, angle span in degrees (0 = right, 90 = up from the antenna)
ARCS = [(20.0, 8, 80), (36.0, 6, 84), (52.0, 4, 88)]
CYAN = (125, 227, 255)                   # the toolkit's data colour
WHITE = (240, 248, 255)

px = bytearray(W * H * 4)
for y in range(H):
    for x in range(W):
        fx, fy = x + 0.5, y + 0.5
        dx, dy = fx - CX, fy - CY
        d = math.hypot(dx, dy)
        i = (y * W + x) * 4
        if d <= DOT_R + 0.5:
            px[i:i + 4] = bytes((*WHITE, 255))
            continue
        ang = math.degrees(math.atan2(-dy, dx))
        for r, a0, a1 in ARCS:
            if a0 <= ang <= a1 and abs(d - r) <= STROKE / 2 + 0.5:
                a = max(0.0, min(1.0, STROKE / 2 + 0.5 - abs(d - r)))
                px[i:i + 4] = bytes((*CYAN, int(255 * a)))
                break

out = pathlib.Path(__file__).with_name("icon.rgba")
out.write_bytes(b"NC01" + struct.pack("<II", W, H) + bytes(px))
print(f"wrote {out} ({12 + len(px)} bytes)")
