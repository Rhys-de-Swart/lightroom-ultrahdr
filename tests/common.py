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


AVIF_DECODER = str(BUILD / "avifdecode")


def pack_ifd(entries, base):
    """A little-endian TIFF IFD placed at offset `base`, followed by its data.
    `entries` holds (tag, type, value bytes), or (tag, "ifd", entries) for a
    sub-IFD such as Exif or GPS."""
    sizes = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1}
    table, data = [], b""
    pos = base + 2 + 12 * len(entries) + 4
    for tag, typ, val in sorted(entries, key=lambda e: e[0]):
        if typ == "ifd":
            table.append([tag, 4, 1, None, val])
        elif len(val) <= 4:
            table.append([tag, typ, len(val) // sizes[typ], val.ljust(4, b"\0"), None])
        else:
            table.append([tag, typ, len(val) // sizes[typ], struct.pack("<I", pos + len(data)), None])
            data += val + b"\0" * (len(val) & 1)
    for t in table:
        if t[4] is not None:
            t[3] = struct.pack("<I", pos + len(data))
            data += pack_ifd(t[4], pos + len(data))
    return (struct.pack("<H", len(table)) + b"".join(struct.pack("<HHI", *t[:3]) + t[3] for t in table)
            + b"\0" * 4 + data)


def write_sdr_tiff16(path, rgb, xmp=b"", exif=()):
    """Uncompressed 16-bit RGB TIFF, as Lightroom exports the SDR edit for AVIF.
    `rgb` is sRGB-encoded, 0 to 1. `exif` adds entries to IFD0, as for pack_ifd."""
    h, w, _ = rgb.shape
    data = (rgb.clip(0, 1) * 65535 + .5).astype("<u2").tobytes()
    short, long = (lambda *v: struct.pack(f"<{len(v)}H", *v)), (lambda v: struct.pack("<I", v))
    entries = [(256, 4, long(w)), (257, 4, long(h)), (258, 3, short(16, 16, 16)), (259, 3, short(1)),
               (262, 3, short(2)), (273, 4, long(8)), (274, 3, short(1)), (277, 3, short(3)),
               (278, 4, long(h)), (279, 4, long(len(data))), (339, 3, short(1, 1, 1)), *exif]
    if xmp:
        entries.append((700, 1, xmp))
    with open(path, "wb") as f:
        f.write(b"II*\0" + struct.pack("<I", 8 + len(data)) + data + pack_ifd(entries, 8 + len(data)))


def pq_to_linear(v):
    """SMPTE ST 2084 signal (0 to 1) to linear light, with 1.0 = SDR white (203 nits)."""
    m1, m2 = 2610 / 16384, 2523 / 4096 * 128
    c1, c2, c3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
    p = np.power(np.clip(v, 0, 1), 1 / m2)
    return np.power(np.maximum(p - c1, 0) / (c2 - c3 * p), 1 / m1) * 10000 / 203


def decode_avif(path, tmp):
    """Returns (facts, SDR base as stored 0 to 1, HDR as linear light or None).
    facts["exif"] is the EXIF block's bytes."""
    sdr_raw, hdr_raw, exif = (Path(tmp) / n for n in ("avif_sdr.raw", "avif_hdr.raw", "exif.bin"))
    out = subprocess.run([AVIF_DECODER, str(path), str(sdr_raw), str(hdr_raw), str(exif)],
                         check=True, capture_output=True, text=True).stdout
    facts = dict(line.split("=", 1) for line in out.split())
    facts["exif"] = exif.read_bytes()
    w, h = int(facts["width"]), int(facts["height"])
    sdr = np.fromfile(sdr_raw, "<u2").reshape(h, w, 3) / 65535
    hdr = None
    if facts["gainmap"] == "1":
        hdr = pq_to_linear(np.fromfile(hdr_raw, "<u2").reshape(h, w, 3) / 65535).astype("f4")
    return facts, sdr, hdr
