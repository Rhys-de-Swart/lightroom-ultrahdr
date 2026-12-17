"""Shared helpers. Needs numpy and Pillow; run from anywhere after building."""
import os
import struct
import subprocess
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
BUILD = Path(os.environ.get("UHDR_BUILD", ROOT / "build"))
TOOL = str(BUILD / "uhdrtool")
DECODER = str(BUILD / "uhdrdecode")


def srgb_encode(lin):
    return np.where(lin <= .0031308, lin * 12.92, 1.055 * np.maximum(lin, 0) ** (1 / 2.4) - .055)


def srgb_decode(v):
    return np.where(v <= .04045, v / 12.92, ((v + .055) / 1.055) ** 2.4)


def write_hdr_tiff(path, rgb):
    """Uncompressed 32-bit float RGB TIFF, the form Lightroom exports (1.0 = SDR white)."""
    h, w, _ = rgb.shape
    data = rgb.astype("<f4").tobytes()
    ifd = 8 + len(data)
    extra = ifd + 2 + 9 * 12 + 4
    tags = [(256, 4, 1, w), (257, 4, 1, h), (258, 3, 3, extra), (259, 3, 1, 1), (273, 4, 1, 8),
            (277, 3, 1, 3), (278, 4, 1, h), (279, 4, 1, len(data)), (339, 3, 3, extra + 6)]
    with open(path, "wb") as f:
        f.write(b"II*\0" + struct.pack("<I", ifd))
        f.write(data)
        f.write(struct.pack("<H", 9) + b"".join(struct.pack("<HHII", *t) for t in tags))
        f.write(b"\0" * 4 + struct.pack("<6H", 32, 32, 32, 3, 3, 3))


def merge(*args, ok=True):
    r = subprocess.run([TOOL, *map(str, args)], capture_output=True, text=True)
    if ok and r.returncode:
        raise SystemExit(f"uhdrtool failed: {r.stderr}")
    return r


def decode_hdr(path, size, tmp, boost=100):
    raw = Path(tmp) / "decoded.raw"
    subprocess.run([DECODER, str(path), str(boost), str(raw)], check=True)
    w, h = size
    return np.fromfile(raw, "<f2").reshape(h, w, 4)[..., :3].astype("f4")


def error_in_stops(got, want):
    return np.abs(np.log2((got + .01) / (want + .01)))
