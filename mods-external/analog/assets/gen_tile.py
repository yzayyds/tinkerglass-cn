#!/usr/bin/env python3
"""tile.svg -> tile.rgba (NC01: "NC01", width, height, RGBA). Needs: pip install resvg-py pillow"""
import io, pathlib, struct
import resvg_py
from PIL import Image

here = pathlib.Path(__file__).parent
png = bytes(resvg_py.svg_to_bytes(svg_string=(here / "tile.svg").read_text(), zoom=4))
im = Image.open(io.BytesIO(png)).convert("RGBA")
# smaller with premultiplied colours, so that the transparent surroundings don't bleed into the edges
im = im.convert("RGBa").resize((200, 120), Image.LANCZOS).convert("RGBA")
(here / "tile.rgba").write_bytes(b"NC01" + struct.pack("<II", *im.size) + im.tobytes())
