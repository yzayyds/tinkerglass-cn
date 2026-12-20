#!/usr/bin/env python3
# Renders the lap card's fonts into .tgf glyph atlases (tinkerglass's format, device/lib/ui/font/gen_font.py),
# so the goggles draw text with no font engine. The outputs in assets/ are committed; run after changing sizes:
#   python3 tools/gen_fonts.py          (needs Pillow)
# Fonts: Atkinson Hyperlegible and Atkinson Hyperlegible Mono (SIL OFL 1.1, tools/fonts/OFL.txt).
#
# .tgf, little-endian:
#   "TGF1", u16 size_px, u16 line_h, u16 ascent, u16 count, u32 reserved
#   count x { u32 codepoint, u16 w, u16 h, i16 xoff, i16 yoff, u16 advance, u16 0, u32 offset }
#   8-bit coverage rows of every glyph (offset is relative to the end of the table)
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
OUT = HERE.parent / "assets"
FACES = {"regular": ("AtkinsonHyperlegible-Regular.ttf", None), "bold": ("AtkinsonHyperlegible-Bold.ttf", None),
         "mono": ("AtkinsonHyperlegibleMono.ttf", b"Regular")}
ASCII = [chr(c) for c in range(32, 127)]
EXTRA = list("−—·…±")
# name -> (face, size in px, characters): the sizes of GoggleOSD's LapWidgetRenderer.drawCard
FONTS = {
    "kicker": ("mono", 18, ASCII + EXTRA),
    "chip": ("mono", 15, ASCII + EXTRA),
    "line": ("regular", 23, ASCII + EXTRA),
    "delta": ("bold", 30, ASCII + EXTRA),
    "main": ("bold", 88, list("0123456789.:+−—-? ") + list("ABCDEFGHIJKLMNOPQRSTUVWXYZ")),
    "compact": ("bold", 36, list("0123456789.:+−—-? ") + list("ABCDEFGHIJKLMNOPQRSTUVWXYZ")),   # drawCompact's main
    # the result card (GoggleOSD's drawSummary): the best lap, the stats' values, their keys and the bars' labels
    "big": ("bold", 76, list("0123456789.:—? ")),
    # the split card: the gap and the lap time
    "gap": ("bold", 72, list("0123456789.:+−—-? ") + list("ABCDEFGHIJKLMNOPQRSTUVWXYZ")),
    "stat": ("regular", 24, ASCII + EXTRA),
    "tiny": ("mono", 12, ASCII + EXTRA),
}


def build(face: str, px: int, chars: list[str]) -> bytes:
    file, instance = FACES[face]
    font = ImageFont.truetype(str(HERE / "fonts" / file), px)
    if instance:
        font.set_variation_by_name(instance)
    ascent, descent = font.getmetrics()
    table, data = [], bytearray()
    for ch in chars:
        x0, y0, x1, y1 = font.getbbox(ch)
        w, h = max(0, x1 - x0), max(0, y1 - y0)
        adv = round(font.getlength(ch))
        img = Image.new("L", (max(w, 1), max(h, 1)), 0)
        if w and h:
            ImageDraw.Draw(img).text((-x0, -y0), ch, font=font, fill=255)
        table.append((ord(ch), w, h, x0, y0, adv, len(data)))
        if w and h:
            data += img.tobytes()
    head = b"TGF1" + struct.pack("<HHHHI", px, ascent + descent + px // 6, ascent, len(table), 0)
    tab = b"".join(struct.pack("<IHHhhHHI", cp, w, h, xo, yo, adv, 0, off) for cp, w, h, xo, yo, adv, off in table)
    return head + tab + bytes(data)


def main() -> int:
    OUT.mkdir(exist_ok=True)
    for name, (face, px, chars) in FONTS.items():
        blob = build(face, px, chars)
        (OUT / f"{name}.tgf").write_bytes(blob)
        print(f"{name}.tgf: {len(blob)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
