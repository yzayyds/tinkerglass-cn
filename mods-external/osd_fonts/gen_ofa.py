#!/usr/bin/env python3
# Build .ofa atlases (one file, all four stock OSD faces) for osd_fonts' goggles_font setting.
#
#   python3 mods/osd_fonts/gen_ofa.py --inav /path/to/inav/resources/osd/digital/default/24x36
#   python3 mods/osd_fonts/gen_ofa.py --ttf  device/lib/ui/font/AtkinsonHyperlegible-Regular.ttf \
#                                     --out mods/osd_fonts/assets/goggles-atkinson.ofa
#
# Source glyphs are placed on the baseline of each stock face, whose cap heights are 13/16/22/22
# px (measured from DuFontOSDFontSize22/26/32/38), by scaling the source so that its 'T' matches.
# The INAV 24x36 set has a 22 px cap on a 31 px baseline, i.e. it is native for the 32 and 38 px
# faces and is scaled down for 22 and 26. Digits get a common advance so readouts do not jitter.
#
# .ofa, little-endian:
#   u32 magic "OFA1", u16 version 1, u16 faces
#   faces x { u16 ascent, u16 descent, u16 nglyphs, u16 0, u32 rec_off, u32 blob_off }
#   per face: nglyphs x 16 B, sorted by code { u16 code, i16 ox, i16 oy, u8 w, u8 h, u8 advance, u8 0, u8 0, u8 0, u32 off }
#   8-bit coverage, off relative to blob_off
import argparse
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
TARGET_CAP = [13, 16, 22, 22]          # DuFontOSDFontSize 22 / 26 / 32 / 38
TARGET_ADV = [20, 25, 31, 33]          # the faces' ascent, for the record only
CHARS = [chr(c) for c in range(32, 127)] + ["°", "µ", "±", "×", "÷", "…", "·", "–", "—", "ä", "ö", "ü", "ß", "é"]
# The INAV/Betaflight character sets are uppercase only: 0x20-0x5F is text, 0x60-0xFF is symbols.
# Lowercase codepoints are therefore served with their uppercase glyph (normal for an OSD), and
# nothing above 0x5F is taken from the pack at all.
INAV_TEXT = [chr(c) for c in range(0x20, 0x60)]


def ofa_write(path: Path, faces):
    """faces: list of (ascent, descent, [(code, ox, oy, w, h, advance, bytes)])"""
    head = bytearray(struct.pack("<IHH", 0x3141464F, 1, len(faces)))
    table_off = len(head)
    head += b"\0" * (16 * len(faces))
    body = bytearray()
    tables = []
    for ascent, descent, glyphs in faces:
        glyphs = sorted(glyphs, key=lambda g: g[0])   # the mod looks codes up by binary search
        rec_off = len(head) + len(body)
        blob = bytearray()
        recs = bytearray()
        for code, ox, oy, w, h, adv, cov in glyphs:
            recs += struct.pack("<HhhBBBBxxI", code, ox, oy, w, h, adv, 0, len(blob))
            blob += cov
        tables.append((ascent, descent, len(glyphs), rec_off, rec_off + len(recs)))
        body += recs + blob
    out = head + body
    for i, (ascent, descent, count, rec_off, blob_off) in enumerate(tables):
        struct.pack_into("<HHHHII", out, table_off + 16 * i, ascent, descent, count, 0, rec_off, blob_off)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(out))
    return len(out)


def tile(alpha, scale, baseline_src, baseline_dst):
    w, h = alpha.size
    nw, nh = max(1, round(w * scale)), max(1, round(h * scale))
    # area-average when shrinking (no ringing, so the ink box stays inside the glyph)
    im = alpha.resize((nw, nh), Image.BOX if scale < 1 else Image.LANCZOS)
    if scale < 1:
        im = im.point(lambda v: 0 if v < 4 else v)
    bb = im.getbbox()
    if not bb:
        return None
    x0, y0, x1, y1 = bb
    return im.crop(bb), x0, y0 - baseline_dst, x1 - x0, y1 - y0


def digits_advance(glyphs):
    return max((g[5] for g in glyphs if g[0] in range(0x30, 0x3A)), default=0)


def from_inav(directory: Path):
    # INAV draws lowercase almost as tall as the caps ('e' 26 px against 'O' 22), while the stock
    # OSD faces use a normal x-height (~0.75 of the cap). Scaling everything by the cap would make
    # every lowercase run ~1.5x too tall and collide with the line above, so lowercase gets its own
    # scale that brings it to 0.75 of the target cap.
    faces = []
    for size, cap in zip(TARGET_ADV, TARGET_CAP):
        scale = cap / 22.0                # INAV 'T' ink height is 22 px over a 31 px baseline
        base = round(31 * scale)
        glyphs = []
        for ch in CHARS:
            # lowercase is served with the uppercase glyph; anything INAV does not have as text
            # is left out so it falls through to DJI's own glyph
            want = ord(ch)
            src_ch = ch.upper() if ch.islower() else ch
            if len(src_ch) != 1 or ord(src_ch) not in range(0x20, 0x60):
                continue
            src = directory / f"{ord(src_ch):03d}.png"
            if not src.exists():
                continue
            alpha = Image.open(src).convert("RGBA").getchannel("A")
            t = tile(alpha, scale, 31, base)
            if not t:
                continue
            img, _cell_x, oy, w, h = t
            # a cell-based source has no bearing: the ink is centred in a 24 px cell, so keeping
            # the cell-relative x would shift every glyph right and make neighbours collide
            glyphs.append([want, 0, oy, w, h, w + 2, img.tobytes()])
        adv = digits_advance(glyphs)
        for g in glyphs:
            if g[0] in range(0x30, 0x3A):   # tabular digits only; '.' keeps its own width
                g[5] = adv
        faces.append((size, size - 6, [tuple(g) for g in glyphs]))
    return faces


def from_ttf(path: Path):
    faces = []
    for ascent, cap in zip(TARGET_ADV, TARGET_CAP):
        px = 8
        while px < 80:
            f = ImageFont.truetype(str(path), px)
            b = ImageDraw.Draw(Image.new("L", (1, 1))).textbbox((0, 0), "T", font=f, anchor="ls")
            if b[3] - b[1] >= cap:
                break
            px += 1
        font = ImageFont.truetype(str(path), px)
        d = ImageDraw.Draw(Image.new("L", (1, 1)))
        glyphs = []
        for ch in CHARS:
            x0, y0, x1, y1 = d.textbbox((0, 0), ch, font=font, anchor="ls")
            if x1 - x0 <= 0 or y1 - y0 <= 0:
                continue
            img = Image.new("L", (x1 - x0, y1 - y0), 0)
            ImageDraw.Draw(img).text((-x0, -y0), ch, font=font, fill=255, anchor="ls")
            glyphs.append((ord(ch), x0, y0, x1 - x0, y1 - y0, round(font.getlength(ch)), img.tobytes()))
        faces.append((ascent, ascent - 6, glyphs))
    return faces


def main():
    ap = argparse.ArgumentParser()
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--inav", type=Path, help="INAV resources/osd/digital/default/24x36")
    src.add_argument("--ttf", type=Path, help="a TrueType font")
    ap.add_argument("--out", type=Path)
    a = ap.parse_args()
    faces = from_inav(a.inav) if a.inav else from_ttf(a.ttf)
    out = a.out or (HERE / "assets" / f"goggles-{'inav' if a.inav else a.ttf.stem.lower()}.ofa")
    n = ofa_write(out, faces)
    print(f"{out}: {n} B, " + ", ".join(f"{len(f[2])} glyphs" for f in faces))


if __name__ == "__main__":
    main()
