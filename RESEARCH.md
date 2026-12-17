# Research notes

What we found while building this fork, and how we found it. Each finding says how
it was tested: on a real phone or Mac, with a test file, or only reasoned out. Dates
are when the test was run.

## Instagram

### What Instagram needs for a photo to stay HDR

| Requirement | Evidence |
|---|---|
| **The gain map must never make anything darker** (`GainMapMin` ≥ 0, so the gain-map minimum ratio is 1) | Tested Dec 2026; see below. −1, −2 and −3 stops all came out SDR; 0 kept HDR. |
| Upload from a **web browser on a computer**, view in the **phone app** | Tested. Instagram on the web shows SDR only. |
| Upload at the **original ratio**: no cropping in Instagram, no filter | Reported by Greg Benz, and fits what we saw: Instagram re-encodes a cropped photo. |
| 1080 px wide | Tested: wider uploads were compressed harder. |
| Aspect ratio between 3:4 and 1.91:1 | Tested: 3:4 (1080×1440) keeps HDR; Instagram crops 2:3 portraits. |
| Feed posts, not Stories | Reported by several sources; not tested here. |

### Things that turned out not to matter

Each was ruled out with a test file that changed only that one thing (Dec 2026).

| Suspect | Result |
|---|---|
| A second XMP packet (Lightroom writes its own XMP as well as the gain-map XMP) | Canary with Lightroom's 17 KB XMP added: HDR kept. |
| 3:4 instead of 4:5 | 1080×1440 canary: HDR kept. |
| Display P3 instead of sRGB | P3 canary with Lightroom's ICC profile: HDR kept. |
| EXIF (with thumbnail), Photoshop APP13 block, Adobe APP14 marker | Photo with them removed: still SDR. |
| File size | Canary of about 1 MB: HDR kept. Photo cut to 265 KB: still SDR. |
| Lightroom's JPEG encoder | Photo re-encoded with Pillow: still SDR. |
| Colour vs brightness-only (grey) gain map | Photo with a grey gain map: still SDR. |
| Gain-map resolution | Quarter-size gain map: still SDR. |

### How the minimum was found

The test image was a "canary": plain grey in SDR, with a word that is visible only
when the gain map is applied (`tests/make_hdr_test_image.py`). If the word shows on the
phone, HDR survived. Every canary worked and every version of a real photo failed,
even with the canary's word stamped into the photo's HDR. So the cause was in the gain
map numbers, not the image.

Reading the gain-map metadata of every file showed the pattern:

| Files | GainMapMin (stops) | Result |
|---|---|---|
| Canaries | −0.50, −0.96 | HDR |
| Every photo version | −3 | SDR |
| Photo, minimum forced to −2 | −2 | SDR |
| Photo, minimum forced to −1 | −1 | SDR |
| Photo, minimum forced to 0 | 0 | **HDR** |

Why real photos hit −3: the gain-map range fix (below) allows ratios down to 1/8. In
near-black pixels, tiny differences between the SDR and HDR renders become large
ratios, so almost every real photo reaches that floor whatever the edit looks like.
The canaries have no near-black areas.

**What the plugin does:** the Instagram option passes `--never-darker`, which sets
libultrahdr's minimum content boost to 1. Anywhere the HDR edit is darker than the SDR
edit shows at SDR brightness. On the test photo that changed the HDR by 0.08 stops on
average: 26% of pixels by more than 0.1 stop, 3% by more than a quarter stop. Without
the option, nothing changes.

### Not yet known

- Whether ISO 21496-1 metadata alone is enough, or Instagram needs the older XMP
  (`hdrgm`) metadata too. The first file that kept HDR had both (`UHDR_WRITE_XMP` is on).
- Whether a minimum just above zero is ever accepted. Only 0, −1, −2 and −3 were tried.
- Whether uploading from the phone app works for files made on a computer. Sources
  disagree.

## The gain map itself

### Upstream limited the range too much

Upstream set libultrahdr's range to a minimum ratio of 1 and a maximum equal to the
HDR peak. That breaks two common cases:
- A highlight that is dark in the SDR edit but bright in the HDR edit needs a ratio
  **above** the HDR peak.
- Any area that is darker in the HDR edit needs a ratio **below** 1.

The fix (`src/encoder.cpp`) lets libultrahdr measure the real range and only limits it
to 1/8 through 16 (−3 to +4 stops), with the maximum raised further for bright HDR
peaks. On a synthetic photo-like pair, mean HDR error went from 0.23 to 0.02 stops,
and the file grew about 35%. As found above, this is also what made Instagram drop
HDR, so the Instagram option goes back to a minimum of 1.

### Real photos change less than you'd think

The test photo's HDR copy had a few very bright spots, but its median pixel was 0.08
stops darker than the SDR, and only 0.7% of pixels were more than half a stop
brighter. When checking whether HDR survived somewhere, use a canary, or a photo with
a big obvious highlight.

## AVIF

- **libavif clamps "linear" input at 1.0.** HDR values above SDR white are lost, so
  the HDR is passed in as 16-bit PQ, with 1.0 = 203 nits.
- **libavif won't apply a gain map to an image with an ICC profile** ("Tone mapping
  for images with ICC profiles is not supported"). The AVIF carries CICP colour only,
  which is exact for sRGB and Display P3.
- **Downscaling the gain map needs libyuv.** It's built from source with libavif.
- **libavif sets the HDR headroom from the single brightest pixel.** One hot pixel
  would set the whole image's headroom, so the tool overrides it with the 99.9th
  percentile, as the JPEG path does.
- **HDR accuracy is about half the JPEG path's** (0.035 vs 0.017 stops on the test
  scene). libavif computes the gain map from the SDR image before it is compressed.
- **EXIF** is rebuilt from the 16-bit TIFF's tags (main, Exif, GPS and Interop
  directories). Orientation is dropped because the pixels are already upright.
- We didn't let Lightroom export the AVIF and add a gain map afterwards: the gain map
  has to be computed against the exact base image, and adding one would mean decoding
  and re-encoding Lightroom's AVIF anyway.
- **macOS shows AVIFs too dark on SDR screens if each colour channel has its own
  gain-map range** (Dec 2026, Preview on an SDR monitor). libavif works out a range
  per channel; libultrahdr gives the JPEG one shared range. macOS's HDR decode of
  both files was identical to libavif's and libultrahdr's (within 1%), and its SDR
  decode returned the stored SDR exactly. But when tone-mapping the HDR version
  for an SDR screen, which Preview does for AVIFs, the per-channel file came out
  about a stop darker (mean level 34.6 against 47.8 out of 255). Ruled out by
  editing a copy of the file: the HDR transfer label (PQ vs sRGB, linear,
  unspecified), the content light level (`clli`), and the 1/64 offsets.
  A greyscale gain map fixed it but put the red/green balance of bright areas off by
  1.2 stops on average (the taillight came out SDR-coloured). The fix is a patch to
  libavif (`cmake/patches/`) that gives the three channels one shared range and
  one set of offsets while keeping the colour gain map. The file then stores the
  metadata once; HDR accuracy was unchanged (0.033 vs 0.035 stops) and the file
  came out 17% smaller.
- To check a file: `avifdecode` prints `gainmap_shared_range=1` when it's right.
- Which apps show AVIF HDR hasn't been tested yet, beyond macOS Preview.

## Lightroom Classic

- **The HDR TIFF** must be 32-bit float, uncompressed, with **Maximize Compatibility
  off**.
- **HDR colour space names** have odd casing and fail silently if wrong: `sRGB_hdr`,
  `p3_hdr`, `Rec2020_hdr`. The SDR Display P3 name is `DisplayP3`.
- **The gamut given to libultrahdr must match the JPEG's ICC profile**, or it refuses
  the file. Only sRGB, Display P3 and Rec. 2020 work.
- **Lightroom's HDR export** derives the SDR version from the HDR edit, which is why
  this plugin exists.
- **In code that yields** (rendering, running the tool), use `LrTasks.pcall`, not
  `pcall`.
- **On macOS, `LrTasks.execute` returns the raw wait status**: exit code 1 arrives as 256.
- **Lightroom writes its own XMP packet** into exported JPEGs, after libultrahdr's
  gain-map XMP. It's harmless (see the Instagram table).
- iOS and macOS wallpapers show SDR only, in every format tried.

## Building and releasing

- **macOS minimum version:** `CMAKE_OSX_DEPLOYMENT_TARGET` doesn't reach
  libjpeg-turbo, which libultrahdr builds as a separate project. Release builds also
  set the `MACOSX_DEPLOYMENT_TARGET` environment variable, and CI checks the result.
  Without it, the tool needs the macOS version it was built on.
- **Intel Macs:** a universal build in one pass tends to fail because libjpeg-turbo
  and libaom have per-architecture assembly. It would need two builds joined with
  `lipo`. Not done; releases are Apple Silicon only.
- **Not notarized:** a browser-downloaded copy is blocked until the quarantine flag is
  removed (`xattr -dr com.apple.quarantine`). Notarizing needs a paid Apple Developer
  account.
- **Windows:** libaom needs NASM and Perl, both available on GitHub's Windows runners.
  The CI build succeeds, but it is untested in Lightroom.

## Sources

- Greg Benz, [How to share HDR photos on Instagram or Threads](https://gregbenzphotography.com/hdr-photos/how-to-share-hdr-photos-on-instagram-or-threads/)
  and [Instagram now supports HDR photos](https://gregbenzphotography.com/hdr-photos/instagram-now-supports-hdr-photos/)
- MakeHDR, [Post HDR photos on Instagram](https://makehdr.com/how-to/how-to-post-hdr-on-instagram)
- [karachungen/lightroom-plugin-export-hdr](https://github.com/karachungen/lightroom-plugin-export-hdr),
  another Lightroom plugin aimed at Instagram
- `TomD/GoGainmap` on Codeberg: tried first and dropped. It lost Display P3 on the SDR
  side and assumed BT.2020 for the HDR side.
