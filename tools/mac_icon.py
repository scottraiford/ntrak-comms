#!/usr/bin/env python3
"""The app icon: the logo on the theme's dark green, as the .iconset layout
iconutil expects.   tools/mac_icon.py build-host/mac/icon.iconset"""
import pathlib, sys
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parent.parent
BG = (0x1F, 0x4D, 0x2E, 255)

def main():
    out = pathlib.Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
    logo = Image.open(ROOT / "assets" / "orlando-ntrak-logo.png").convert("RGBA")
    base = Image.new("RGBA", (1024, 1024), BG)
    l = logo.copy(); l.thumbnail((860, 860), Image.LANCZOS)
    base.alpha_composite(l, ((1024 - l.width) // 2, (1024 - l.height) // 2))
    # rounded corners, as macOS draws them
    mask = Image.new("L", (1024, 1024), 0)
    from PIL import ImageDraw
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, 1023, 1023), radius=180, fill=255)
    base.putalpha(mask)
    for size in (16, 32, 128, 256, 512):
        for scale in (1, 2):
            px = size * scale
            name = f"icon_{size}x{size}{'@2x' if scale == 2 else ''}.png"
            base.resize((px, px), Image.LANCZOS).save(out / name)
    print(f"{out}: 10 icon sizes")

if __name__ == "__main__":
    main()
