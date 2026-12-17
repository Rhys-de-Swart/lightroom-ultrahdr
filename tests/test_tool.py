"""End-to-end checks of uhdrtool: SDR untouched, HDR accurate, crops aligned.

    cmake --build build --target uhdrtool uhdrdecode && python3 tests/test_tool.py
"""
import struct
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

from PIL import Image as PILImage

from common import (decode_avif, decode_hdr, error_in_stops, merge, srgb_encode,
                    write_hdr_tiff, write_sdr_tiff16)


def scene(w, h):
    """SDR and HDR edits that differ both ways, like a real pair: the SDR midtones are
    lifted above the HDR ones and its highlights are rolled off."""
    rng = np.random.default_rng(1)
    y, x = np.mgrid[0:h, 0:w] / np.array([h, w]).reshape(2, 1, 1)
    light = .02 + .5 * (1 - y) ** 2 + 3.5 * np.exp(-((x - .6) ** 2 + (y - .35) ** 2) / .02)
    tint = np.stack([1 + .25 * x, 0 * x + 1, 1.1 - .5 * x], -1)
    s = (light[..., None] * tint * (1 + .05 * rng.standard_normal((h, w, 1)))).clip(.001, None)
    sdr = (s / (1 + s.mean(-1, keepdims=True)) * 1.45).clip(0, 1)
    return sdr, np.minimum(s, 4).astype("f4")


def check(w, h, want, crop=False, subsampling=0, progressive=False):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        sdr, hdr = scene(w, h)
        Image.fromarray((srgb_encode(sdr) * 255 + .5).astype("u1")).save(
            d / "s.jpg", quality=95, subsampling=subsampling, progressive=progressive)
        write_hdr_tiff(d / "h.tif", hdr)
        limits = ["--min-aspect", .75, "--max-aspect", 1.91] if crop else []
        log = merge("--hdr", d / "h.tif", "--sdr", d / "s.jpg", "--out", d / "o.jpg", *limits).stderr

        out = Image.open(d / "o.jpg")
        assert out.size == want, f"{w}x{h}: got {out.size}, wanted {want}"
        at = [line for line in log.splitlines() if line.startswith("cropped")]
        x0, y0 = map(int, at[0].split(" at ")[1].split(",")) if at else (0, 0)
        region = np.s_[y0:y0 + want[1], x0:x0 + want[0]]

        # Subsampled chroma is interpolated across the cut, so skip the outer pixels.
        before = np.asarray(Image.open(d / "s.jpg").convert("RGB")).astype(int)[region]
        after = np.asarray(out.convert("RGB")).astype(int)
        assert (before == after)[2:-2, 2:-2].all(), f"{w}x{h}: SDR pixels changed"

        err = error_in_stops(decode_hdr(d / "o.jpg", want, d), hdr[region])
        assert err.mean() < .04 and np.percentile(err, 99) < .12, \
            f"{w}x{h}: HDR off by {err.mean():.3f} stops (p99 {np.percentile(err, 99):.3f})"
        assert b"hdrgm:Version" in (d / "o.jpg").read_bytes(), "XMP gain-map metadata missing"
        print(f"ok  {w}x{h} -> {want[0]}x{want[1]}  HDR error {err.mean():.3f} stops, "
              f"p99 {np.percentile(err, 99):.3f}")


def check_avif(w, h, gamut=0, scale=1, hdr_too=True):
    """AVIF output: the SDR base is re-encoded, so it is checked for closeness, not
    equality. EXIF (including GPS) and XMP must come through, without the TIFF's
    own structure tags or Orientation. An ICC profile must not: libavif won't
    apply a gain map to an image that has one."""
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        sdr, hdr = scene(w, h)
        xmp = b'<x:xmpmeta xmlns:x="adobe:ns:meta/">uhdrtool-test</x:xmpmeta>'
        rational = lambda *v: b"".join(struct.pack("<II", n, 1) for n in v)
        exif = [(271, 2, b"TestCam\0"), (306, 2, b"2026:12:05 10:20:30\0"),
                (34665, "ifd", [(36867, 2, b"2026:12:05 10:20:30\0"), (33434, 5, rational(1))]),
                (34853, "ifd", [(1, 2, b"S\0"), (2, 5, rational(33, 55, 12))])]
        write_sdr_tiff16(d / "s.tif", srgb_encode(sdr), xmp=xmp, exif=exif)
        write_hdr_tiff(d / "h.tif", hdr)
        args = ["--format", "avif", "--sdr", d / "s.tif", "--out", d / "o.avif",
                "--sgamut", gamut, "--cgamut", gamut, "--gainmap-scale", scale]
        merge(*args, *(["--hdr", d / "h.tif"] if hdr_too else []))

        facts, base, out_hdr = decode_avif(d / "o.avif", d)
        assert (int(facts["width"]), int(facts["height"])) == (w, h)
        assert facts["depth"] == "10" and facts["icc"] == "0" and int(facts["xmp"]) == len(xmp)
        tags = PILImage.Exif()
        tags.load(facts["exif"])
        assert tags[271] == "TestCam" and tags[306] == "2026:12:05 10:20:30", dict(tags)
        assert not {256, 257, 273, 274, 279} & set(tags), sorted(tags)
        assert tags.get_ifd(0x8769)[36867] == "2026:12:05 10:20:30"
        gps = tags.get_ifd(0x8825)
        assert gps[1] == "S" and [float(v) for v in gps[2]] == [33, 55, 12], gps
        sdr_err = np.abs(base - srgb_encode(sdr))
        assert sdr_err.mean() < .01 and np.percentile(sdr_err, 99) < .04, \
            f"AVIF SDR off by {sdr_err.mean():.4f} (p99 {np.percentile(sdr_err, 99):.4f})"
        size = (d / "o.avif").stat().st_size
        if not hdr_too:
            assert facts["gainmap"] == "0"
            print(f"ok  AVIF {w}x{h} plain  SDR error {sdr_err.mean():.4f}  {size // 1024} KB")
            return
        assert facts["gainmap"] == "1"
        # macOS shows the AVIF about a stop too dark on SDR screens if each colour
        # channel has its own gain-map range (patched in libavif).
        assert facts["gainmap_shared_range"] == "1", "gain map ranges differ per channel"
        assert int(facts["gainmap_width"]) == (w + scale // 2) // scale
        err = error_in_stops(out_hdr, hdr)
        assert err.mean() < .05 and np.percentile(err, 99) < .2, \
            f"AVIF {w}x{h}: HDR off by {err.mean():.3f} stops (p99 {np.percentile(err, 99):.3f})"
        print(f"ok  AVIF {w}x{h} gamut {gamut} scale {scale}  SDR error {sdr_err.mean():.4f}  "
              f"HDR error {err.mean():.3f} stops, p99 {np.percentile(err, 99):.3f}  "
              f"headroom {float(facts['alternate_headroom']):.2f}  {size // 1024} KB")


def check_never_darker(w, h):
    """--never-darker: no gain-map value below 1, so HDR is never darker than SDR,
    and the HDR still matches wherever the edit was brighter."""
    import re
    from common import srgb_decode
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        sdr, hdr = scene(w, h)
        Image.fromarray((srgb_encode(sdr) * 255 + .5).astype("u1")).save(d / "s.jpg", quality=95)
        write_hdr_tiff(d / "h.tif", hdr)
        mins = {}
        for name, flags in (("default", []), ("never", ["--never-darker"])):
            merge("--hdr", d / "h.tif", "--sdr", d / "s.jpg", "--out", d / f"{name}.jpg", *flags)
            xmp = (d / f"{name}.jpg").read_bytes()
            found = re.findall(rb'hdrgm:GainMapMin="([-0-9.e]+)"', xmp) or \
                re.findall(rb'<hdrgm:GainMapMin>([-0-9.e]+)<', xmp)
            assert found, f"{name}: GainMapMin not found"
            mins[name] = min(float(v) for v in found)
        assert mins["default"] < 0, f"scene should need a negative minimum, got {mins['default']}"
        assert mins["never"] >= 0, f"--never-darker wrote GainMapMin {mins['never']}"

        sdr_lin = srgb_decode(np.asarray(Image.open(d / "s.jpg").convert("RGB")) / 255)
        want = np.maximum(hdr, sdr_lin)
        got = decode_hdr(d / "never.jpg", (w, h), d)
        assert (got >= sdr_lin * .97 - .002).mean() > .999, "HDR darker than SDR somewhere"
        err = error_in_stops(got, want)
        assert err.mean() < .04 and np.percentile(err, 99) < .12, \
            f"never-darker: HDR off by {err.mean():.3f} stops (p99 {np.percentile(err, 99):.3f})"
        print(f"ok  never-darker {w}x{h}  GainMapMin {mins['default']:.2f} -> {mins['never']:.2f}  "
              f"HDR error vs brighter-of-both {err.mean():.3f} stops")


check(1200, 800, (1200, 800))
check_never_darker(1200, 800)
for ss in (0, 1, 2):
    check(1080, 1620, (1080, 1440), crop=True, subsampling=ss)
check(1080, 1620, (1080, 1440), crop=True, subsampling=2, progressive=True)
check(1077, 1613, (1077, 1436), crop=True, subsampling=2)
check(1080, 1350, (1080, 1350), crop=True)
check(1080, 720, (1080, 720), crop=True)
check(1080, 400, (764, 400), crop=True, subsampling=2)
check_avif(1200, 800)
check_avif(1200, 800, gamut=1)
check_avif(1201, 799, scale=4)
check_avif(640, 480, hdr_too=False)
with tempfile.TemporaryDirectory() as d:
    r = merge("--format", "avif", "--sdr", Path(d) / "s.tif", "--out", Path(d) / "o.avif",
              "--min-aspect", .75, ok=False)
    assert r.returncode == 2 and "only available for JPEG" in r.stderr
print("all passed")
