"""Build fixtures and run test_plugin.lua. Set LUA if Lua 5.1 isn't called lua5.1."""
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

from common import ROOT, TOOL, merge, srgb_encode, write_hdr_tiff, write_sdr_tiff16

with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    (d / "fixtures").mkdir()
    (d / "plugin/bin/mac").mkdir(parents=True)
    shutil.copy(TOOL, d / "plugin/bin/mac/uhdrtool")
    for name, (w, h) in {"hdr": (640, 480), "small": (320, 240)}.items():
        ramp = np.repeat(np.linspace(.05, 1, w, dtype="f4")[None, :, None], h, 0).repeat(3, -1)
        write_hdr_tiff(d / f"fixtures/{name}.tif", ramp * 3)
        if name == "hdr":
            base = d / "fixtures/plain.jpg"
            Image.fromarray((srgb_encode(ramp) * 255 + .5).astype("u1")).save(base, quality=95)
            # Merging an untagged JPEG as P3 makes libultrahdr write a P3 profile; reuse it.
            merge("--hdr", d / "fixtures/hdr.tif", "--sdr", base, "--out", d / "p3.jpg",
                  "--cgamut", 1, "--sgamut", 1)
            icc = Image.open(d / "p3.jpg").info["icc_profile"]
            Image.open(base).save(d / "fixtures/sdr.jpg", quality=95, icc_profile=icc)
            write_sdr_tiff16(d / "fixtures/sdr16.tif", srgb_encode(ramp))
    lua = os.environ.get("LUA", "lua5.1")
    raise SystemExit(subprocess.run(
        [lua, ROOT / "tests/test_plugin.lua", ROOT, d / "fixtures", d]).returncode)
