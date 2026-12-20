#!/usr/bin/env python3
# Render the UI fonts into small glyph atlases (.tgf) the goggles read with no
# font engine. Run after changing sizes or glyphs; the outputs are committed:
#   python3 device/lib/ui/font/gen_font.py
# Needs Pillow. Fonts: Atkinson Hyperlegible, Atkinson Hyperlegible Mono, and
# Noto Sans SC for Chinese (all SIL OFL 1.1, see OFL.txt). Chinese glyphs are
# limited to zh-chars.txt, which build-device.mjs derives from the reviewed UI
# translations: don't put the whole CJK font into these small device atlases.
#
# .tgf, little-endian:
#   "TGF1", u16 size_px, u16 line_h, u16 ascent, u16 count, u32 reserved
#   count x { u32 codepoint, u16 w, u16 h, i16 xoff, i16 yoff, u16 advance, u16 0, u32 offset }
#   8-bit coverage rows of every glyph (offset is relative to the end of the table)
# xoff/yoff place the glyph box relative to the pen position at the top of the line.
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
# face -> (file, variable-font instance or None)
FACES = {"regular": ("AtkinsonHyperlegible-Regular.ttf", None), "bold": ("AtkinsonHyperlegible-Bold.ttf", None),
         "mono": ("AtkinsonHyperlegibleMono.ttf", b"Regular")}
# face -> the Noto face used for the extra (non-Latin) glyphs in that atlas
CJK_FACES = {"regular": "NotoSansSC-Regular.otf", "bold": "NotoSansSC-Bold.otf", "mono": "NotoSansSC-Regular.otf"}
# name -> (face, size in px)
FONTS = {"body": ("regular", 34), "strong": ("bold", 34), "small": ("regular", 26), "title": ("bold", 52),
         "mono": ("mono", 26)}
EXTRA = "·…–—‹›°×"
CHARS = [chr(c) for c in range(32, 127)] + list(EXTRA)
CJK = [ch for ch in (HERE / "zh-chars.txt").read_text(encoding="utf-8").strip() if ch not in CHARS and not ch.isspace()]
CHARS += list(dict.fromkeys(CJK))


def build(face: str, px: int) -> bytes:
    file, instance = FACES[face]
    font = ImageFont.truetype(str(HERE / file), px)
    if instance:
        font.set_variation_by_name(instance)
    cjk = ImageFont.truetype(str(HERE / CJK_FACES[face]), px)
    latin_glyphs = set(chr(c) for c in range(32, 127)) | set(EXTRA)
    ascent, descent = font.getmetrics()
    table, data = [], bytearray()
    for ch in CHARS:
        f = font if ch in latin_glyphs else cjk
        x0, y0, x1, y1 = f.getbbox(ch)
        w, h = max(0, x1 - x0), max(0, y1 - y0)
        adv = round(f.getlength(ch))
        img = Image.new("L", (max(w, 1), max(h, 1)), 0)
        if w and h:
            ImageDraw.Draw(img).text((-x0, -y0), ch, font=f, fill=255)
        table.append((ord(ch), w, h, x0, y0, adv, len(data)))
        if w and h:
            data += img.tobytes()
    head = b"TGF1" + struct.pack("<HHHHI", px, ascent + descent + px // 6, ascent, len(table), 0)
    tab = b"".join(struct.pack("<IHHhhHHI", cp, w, h, xo, yo, adv, 0, off) for cp, w, h, xo, yo, adv, off in table)
    return head + tab + bytes(data)


def main() -> int:
    for name, (face, px) in FONTS.items():
        out = HERE / f"{name}.tgf"
        blob = build(face, px)
        if len(blob) > 4 << 20:
            raise SystemExit(f"{out.name}: {len(blob)} bytes exceeds tg_ui's 4 MiB font atlas limit")
        out.write_bytes(blob)
        print(f"{out.name}: {len(blob)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
