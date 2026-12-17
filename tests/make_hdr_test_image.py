"""Make a "canary" JPEG: plain grey in SDR, with a glowing word only in the gain map.

    python3 tests/make_hdr_test_image.py out.jpg [width height]

If the word is readable after passing through an app, HDR survived. A dull but
readable word means the app tone-mapped the HDR version itself.
"""
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from common import merge, srgb_decode, write_hdr_tiff

out = sys.argv[1]
w, h = (int(sys.argv[2]), int(sys.argv[3])) if len(sys.argv) > 3 else (1080, 1350)


def font(size):
    return ImageFont.load_default(size=round(size * w / 1080))   # Pillow 10.1+


sdr = Image.new("L", (w, h), 150)
draw = ImageDraw.Draw(sdr)
draw.text((w / 2, h * .12), f"{w} x {h}", font=font(70), fill=30, anchor="mm")
draw.text((w / 2, h * .8), "HDR is on if you can", font=font(46), fill=30, anchor="mm")
draw.text((w / 2, h * .85), "read a glowing word above", font=font(46), fill=30, anchor="mm")
mask = Image.new("L", (w, h), 0)
ImageDraw.Draw(mask).text((w / 2, h * .45), "HDR", font=font(430), fill=255, anchor="mm")
k = np.asarray(mask) / 255
lin = srgb_decode(np.asarray(sdr) / 255) * (1 - k) + 4 * k

with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    sdr.convert("RGB").save(d / "s.jpg", quality=95, subsampling=0)
    write_hdr_tiff(d / "h.tif", np.repeat(lin[..., None], 3, -1))
    merge("--hdr", d / "h.tif", "--sdr", d / "s.jpg", "--out", out)
print("wrote", out)
