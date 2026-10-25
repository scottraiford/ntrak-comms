#!/usr/bin/env python3
"""The logo for the remote-configuration page.

assets/orlando-ntrak-logo.png -> components/station/web/logo.jpg: 300 px wide,
composited onto the page header's light blue, JPEG so it stays small in flash
(the device serves it from an EMBED_FILES blob). Run by `make logo`.
"""
import pathlib
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "assets" / "orlando-ntrak-logo.png"
OUT = ROOT / "components" / "station" / "web" / "logo.jpg"
BAND = (0xD2, 0xDF, 0xF7)      # the club site's header band
WIDTH = 300

img = Image.open(SRC).convert("RGBA")
img = img.resize((WIDTH, round(img.height * WIDTH / img.width)), Image.LANCZOS)
bg = Image.new("RGB", img.size, BAND)
bg.paste(img, mask=img.split()[3])
bg.save(OUT, "JPEG", quality=82, optimize=True)
print(f"{OUT.relative_to(ROOT)}: {bg.size[0]}x{bg.size[1]}, {OUT.stat().st_size} bytes")
