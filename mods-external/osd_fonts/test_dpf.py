#!/usr/bin/env python3
"""Read a .dpf the way osd_fonts.c does and check every sheet decodes to its stated size.

Three kinds of file share the format:
  complete  four sheets at the stock sizes, text and symbols in one
  text      two sheets (the BF ones; the loader falls back by cell size), four sparse rows
            holding codes 0x20-0x5F - the typeface only
  icons     four sheets, symbols only, text cells empty
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_dpf import SHEETS, lzw_decode

EXPECT = {name: (cw * 16, ch * rows) for name, (cw, ch, cols, rows) in SHEETS.items()}


def cell_ink(px, fw, index, cw, ch):
    """Does cell `index` of a decoded RGBA sheet carry any coverage?"""
    r, c = divmod(index, 16)
    for y in range(r * ch, r * ch + ch):
        for x in range(c * cw, c * cw + cw):
            if px[(y * fw + x) * 4 + 3]:
                return True
    return False


def check(path):
    d = Path(path).read_bytes()
    assert d[:4] == b"DPF1" and struct.unpack_from("<H", d, 4)[0] == 1, "magic/version"
    count = struct.unpack_from("<H", d, 6)[0]
    assert 8 + 64 * count <= len(d), "header fits"
    seen, kind = set(), None
    for i in range(count):
        h = 8 + 64 * i
        name = d[h:h + 32].rstrip(b"\0").decode()
        cw, ch, fw, fh, cols, rows, off = struct.unpack_from("<HHHHHHI", d, h + 32)
        assert name in SHEETS, f"unexpected sheet {name}"
        assert (cw, ch) == SHEETS[name][:2], f"{name}: cell {cw}x{ch} != {SHEETS[name][:2]}"
        assert cols == 16, f"{name}: {cols} columns"
        assert rows in (4, SHEETS[name][3]), f"{name}: {rows} rows"
        assert (fw, fh) == (cw * cols, ch * rows), f"{name}: {fw}x{fh} != {cw * cols}x{ch * rows}"
        assert off < len(d), f"{name}: offset past end"
        nxt = struct.unpack_from("<I", d, 8 + 64 * (i + 1) + 44)[0] if i + 1 < count else len(d)
        px = lzw_decode(d[off:nxt], fw * fh * 4)
        assert len(px) == fw * fh * 4, f"{name}: decoded {len(px)} bytes"
        assert all(px[j] == 255 for j in range(0, len(px), 4)), f"{name}: ink is not white"
        alphas = {px[j + 3] for j in range(0, len(px), 4)}
        used = sum(1 for j in range(0, len(px), 4) if px[j + 3])
        first = 0x20 if rows == 4 else 0
        text = [c for c in range(0x21, 0x5F) if not cell_ink(px, fw, c - first, cw, ch)]
        here = "text" if rows == 4 else ("icons" if len(text) == 0x5F - 0x21 else "complete")
        kind = kind or here
        assert here == kind, f"{name}: {here} sheet in a {kind} file"
        if here == "text":
            # every ASCII slot the FC can send must have art, except 0x22/0x24/0x27 where INAV's
            # own set holds a symbol instead of " $ ' (left blank rather than drawn wrong)
            assert not set(text) - {0x22, 0x24, 0x27}, \
                f"{name}: no glyph for {' '.join(f'{c:02X}' for c in text)}"
        elif here == "icons":
            symbols = [c for c in range(cols * rows) if cell_ink(px, fw, c, cw, ch)]
            assert symbols, f"{name}: an icons layer without symbols"
        seen.add(name)
        print(f"  {name:26s} {fw}x{fh}  {cols}x{rows} cells of {cw}x{ch}  "
              f"{len(d[off:nxt]):7d} B stream, {used:6d} ink px, {len(alphas)} alpha levels"
              + (f", blank: {' '.join(f'{c:02X}' for c in text)}" if text and here == "text" else ""))
    if kind == "complete":
        missing = set(SHEETS) - seen
        assert not missing, f"missing sheets: {missing}"
    else:
        assert any("BF" in s for s in seen), "a layer needs the BF sheets"
    print(f"  OK: {path} ({len(d)} bytes, {count} sheets, {kind})")


if __name__ == "__main__":
    args = sys.argv[1:] or sorted(p.name for p in Path(__file__).resolve().parent.glob("assets/*.dpf"))
    for p in args:
        check(Path(p) if Path(p).is_absolute() or Path(p).exists() else Path(__file__).resolve().parent / p)
