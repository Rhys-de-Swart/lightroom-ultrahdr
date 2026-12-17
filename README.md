# Lightroom UltraHDR

A Lightroom Classic plugin that merges an SDR edited photo and its HDR edited virtual copy to achieve a .jpg with hdr support via gainap, meaning clean sdr fallback.

### why not just use the built in way?

while Lightroom **does** have .jpg hdr support with gainmap, this plugin is meant to tackle a very specific issue: when enabling hdr editing in a photo, the sdr fallback is automatically changed, resulting in poor experience for non hdr compatible devices. this is especially noticed in the duller highlights.

### Example:
|| default SDR export | Plugin export | default HDR export |
|---|:------------------------------------------:|:------------------------------------------:|:------------------------------------------:|
|SDR|![](images/sdr/sdr-export.jpg)|![](images/UHDR/sdr-fallback.jpg)|![](images/hdr/sdr-fallback.jpg)|
|HDR||![](images/UHDR/hdr-export.jpg)|![](images/hdr/hdr-export.jpg)|
||:x:**no hdr support** |✅sdr identical to sdr mode|⚠️unreliable sdr fallback|
> Please view this table in an hdr compatible enviroment




## Installation

Download the latest .zip for your system from the [Releases](../../releases) page, unzip it, and add it in Lightroom via
**File ▸ Plug-in Manager ▸ Add**.

| System | Status |
|---|---|
| macOS 13 or later, Apple Silicon | Used and tested. Intel Macs are not supported. |
| Windows | Builds, but **completely untested** in Lightroom. |

**macOS: the plugin is not notarized.** It isn't signed with an Apple Developer ID, so
macOS blocks its `uhdrtool` helper when Lightroom tries to run it from a downloaded
zip. After unzipping, run this once in Terminal (adjust the path to where you put it):

```bash
xattr -dr com.apple.quarantine ~/Downloads/lightroom-hdr.lrplugin
```

This removes the "downloaded from the internet" mark from the plugin folder. Only do
it for a copy you downloaded from this repository's Releases page.


## Usage

### 1. Make the HDR copy

1. Edit your photo as normal, in SDR. This is what people without an HDR screen will see.
2. Create a virtual copy (**Photo ▸ Create Virtual Copy**).
3. In the copy, turn on **HDR** in the Develop module's Basic panel and edit it for HDR
   screens: brighter highlights, more contrast and so on. Keep the crop the same as the SDR edit.

The plugin tells the two apart by the HDR setting, so the copy's name doesn't matter.

### 2. Export

1. In the Library grid, select the **SDR** photos you want. You don't need to select
   their HDR copies; the plugin finds them.
2. Open **File ▸ Export…** and choose **UltraHDR** in the **Export To** menu at the top.
3. Set Export Location, File Naming, Image Sizing, Output Sharpening, Metadata and
   Watermarking as you would for any export. They apply to the final file, and the
   HDR copy is rendered with the same size, sharpening and watermark so the two line up.
4. Pick options in the **UltraHDR** section (below), then click **Export**.

Each photo is written as a single file that shows your SDR edit on normal screens
and your HDR edit on HDR screens. You can save the settings as an export preset
like any other.

If a photo can't be merged, it is listed at the end with the reason (for example, it
has no HDR copy). When a merge fails, the plain SDR file is kept with `_SDR-only` added
to its name.

### UltraHDR options

| Option | What it does |
|---|---|
| **Format** | **UltraHDR JPEG** works almost everywhere. **AVIF with gain map** is smaller and 10-bit, but fewer apps show its HDR. For AVIF, File Settings switches to TIFF while exporting; only its Color Space is used. |
| **AVIF quality** | Quality of the SDR image in an AVIF (1–100). |
| **HDR color space** | Leave on **Match SDR**. File Settings' Color Space must be sRGB, Display P3 or Rec. 2020. |
| **Gain map quality** | JPEG quality of the HDR layer only (1–100). With JPEG, the SDR image is never re-compressed; it keeps the Quality set in File Settings. |
| **Gain map resolution** | Full, half or quarter resolution. Smaller makes a smaller file, with softer HDR detail. |
| **Export photos without an HDR copy as normal JPEGs** | Otherwise photos without an HDR copy are skipped. |
| **Make it work on Instagram** | See below. |

### Instagram

Tick **Make it work on Instagram** (JPEG only). The plugin then:

- sets Image Sizing to 1080 px wide, the width Instagram uses;
- center-crops photos taller than 3:4 or wider than 1.91:1 to the nearest of those
  (a 2:3 portrait becomes 3:4). Photos already in that range aren't cropped;
- keeps the HDR version at least as bright as the SDR version everywhere. Instagram
  shows the photo in SDR otherwise. Any part of your HDR edit that is darker than the
  SDR edit shows at SDR brightness.

In our tests, HDR survived when the file was **uploaded from a web browser on a computer**
and viewed in the Instagram phone app. Upload at the original ratio: cropping or
adding a filter in Instagram removes the HDR. Instagram on the web shows SDR only. [RESEARCH.md](RESEARCH.md)
has the details of what Instagram accepts.

### The older menu command

**File ▸ Plug-in Extras ▸ Merge SDR + HDR to UltraHDR…** still works: select one SDR
photo and its HDR copy, then pick an output location. The export above is
recommended. The menu command doesn't keep location metadata, and its SDR quality is fixed.

### build from source

Requires CMake, a C++17 compiler (MSVC on Windows), `git`, and
[NASM](https://www.nasm.us/) (libjpeg-turbo's SIMD needs it). libultrahdr is
fetched from upstream at configure time (pinned to an exact commit) and built from
source together with its libjpeg-turbo dependency — nothing third-party is
committed to this repo.
The plugin is built on
[libultrahdr](https://github.com/google/libultrahdr); there is no ffmpeg or
external dependency at runtime.

```bash
cmake -B build
cmake --build build --config Release --target uhdrtool
```

That produces `uhdrtool` (`build/Release/uhdrtool.exe` on Windows) and copies it
into the plugin bundle at `lua/lightroom-hdr.lrplugin/bin/mac/` or `bin/win/`
automatically. On macOS, `brew install cmake nasm` covers the prerequisites. Building
it yourself needs no quarantine step.

`uhdrtool` on its own:

```
uhdrtool --hdr input.tif --sdr input.jpg --out result.jpg
```

`--hdr` is a 32-bit float TIFF (Lightroom HDR export, "Maximize Compatibility"
**off**); `--sdr` is a standard JPEG of the same image.

## Layout

| Path              | What                                                        |
| ----------------- | ----------------------------------------------------------- |
| `src/`            | `uhdrtool` C++ source (TIFF reader, gain-map encoder)       |
| `lua/`            | the `.lrplugin` Lightroom plugin                            |
| `licenses/`       | third-party attribution (`NOTICE.md`)                       |
| `.github/`        | CI: build, package the bundle, publish on tag               |
| `images/`        | sample images for this readme page              |
| `RESEARCH.md`     | what we found out: Instagram's requirements, gain-map range, AVIF, Lightroom quirks |


