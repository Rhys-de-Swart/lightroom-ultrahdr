// uhdrtool — fuse a Lightroom direct-HDR float TIFF with the SDR edit into one
// ISO 21496-1 gain-map image: an UltraHDR JPEG (libultrahdr; the SDR JPEG passes
// through untouched) or an AVIF (libavif; encoded from a 16-bit SDR TIFF).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ultrahdr_api.h"
#include "tiff_reader.h"
#include "encoder.h"
#include "jpeg_crop.h"
#include "avif_encoder.h"
#include "avif/avif.h"

namespace {

constexpr char kToolVersion[] = "1.1.1";

void printUsage(const char* argv0) {
    std::printf(
        "uhdrtool %s — Lightroom HDR TIFF + SDR JPEG -> UltraHDR JPEG\n"
        "\n"
        "Usage:\n"
        "  %s --hdr <in.tif> --sdr <in.jpg> --out <out.jpg> [options]\n"
        "  %s --format avif --hdr <in.tif> --sdr <in16.tif> --out <out.avif> [options]\n"
        "\n"
        "Required:\n"
        "  --hdr <path>     32-bit float direct-HDR TIFF (Maximize Compatibility OFF).\n"
        "                   For AVIF it may be left out to write a plain AVIF\n"
        "  --sdr <path>     SDR JPEG (passed through as the primary image), or for\n"
        "                   AVIF an uncompressed 16-bit TIFF\n"
        "  --out <path>     output file\n"
        "\n"
        "Options:\n"
        "  --format <jpeg|avif>\n"
        "                   output format (default jpeg). AVIF encodes the SDR image\n"
        "                   at 10 bits, 4:2:0, keeping its EXIF and XMP\n"
        "  --quality <1-100>\n"
        "                   AVIF only: quality of the SDR base image (default 80)\n"
        "  --cgamut <0|1|2> HDR color gamut: 0 Rec.709 (default), 1 P3, 2 Rec.2020\n"
        "  --sgamut <0|1|2> SDR color gamut: 0 sRGB (default), 1 P3, 2 Rec.2020\n"
        "  --gainmap-quality <1-100>\n"
        "                   JPEG quality of the gain map only (default 95); the SDR\n"
        "                   base image is passed through, not re-encoded\n"
        "  --gainmap-scale <1-128>\n"
        "                   store the gain map downscaled by this factor per dimension\n"
        "                   (default 1 = full res, 2 = half, 4 = quarter); gain map only\n"
        "  --never-darker   keep the HDR rendition at least as bright as the SDR one\n"
        "                   everywhere. Instagram drops HDR from files whose gain map\n"
        "                   would darken anything\n"
        "  --min-aspect <r>, --max-aspect <r>\n"
        "                   center-crop both images so width/height is within these\n"
        "                   limits (e.g. 0.75 and 1.91); the SDR JPEG is cropped\n"
        "                   losslessly. Without --hdr, only the JPEG is cropped\n"
        "  --version        print version (incl. linked libultrahdr) and exit\n"
        "  --help           print this help and exit\n",
        kToolVersion, argv0, argv0);
}

void printVersion() {
    // UHDR_LIB_VERSION_STR comes from the linked libultrahdr header; printing it
    // confirms we are compiled against the vendored copy.
    char codecs[256];
    avifCodecVersions(codecs);
    std::printf("uhdrtool %s (libultrahdr %s, libavif %s [%s])\n", kToolVersion,
                UHDR_LIB_VERSION_STR, avifVersion(), codecs);
}

bool readFile(const std::string& path, std::vector<uint8_t>& bytes) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t chunk[65536];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
        bytes.insert(bytes.end(), chunk, chunk + got);
    }
    const bool ok = !std::ferror(f) && !bytes.empty();
    std::fclose(f);
    return ok;
}

bool writeFile(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const size_t wrote = std::fwrite(bytes.data(), 1, bytes.size(), f);
    return std::fclose(f) == 0 && wrote == bytes.size();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 2;
    }

    std::string hdrPath, sdrPath, outPath;
    std::string dumpRawPath;  // hidden: dump decoded RGBA f16 buffer for regression tests
    bool printClamps = false; // hidden: print computed -K/-L and stop
    int cgamut = 0;  // Rec.709
    int sgamut = 0;  // sRGB
    int gainmapQuality = 95;  // libultrahdr's own gain-map default
    int gainmapScale = 1;     // full resolution, libultrahdr's default
    bool neverDarker = false;
    double minAspect = 0.0;   // 0 = no limit
    double maxAspect = 0.0;
    bool avif = false;
    int avifQuality = 80;

    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        auto needValue = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s requires a value\n", name);
                return nullptr;
            }
            return argv[++i];
        };

        if (std::strcmp(a, "--help") == 0) {
            printUsage(argv[0]);
            return 0;
        } else if (std::strcmp(a, "--version") == 0) {
            printVersion();
            return 0;
        } else if (std::strcmp(a, "--hdr") == 0) {
            const char* v = needValue("--hdr"); if (!v) return 2; hdrPath = v;
        } else if (std::strcmp(a, "--sdr") == 0) {
            const char* v = needValue("--sdr"); if (!v) return 2; sdrPath = v;
        } else if (std::strcmp(a, "--out") == 0) {
            const char* v = needValue("--out"); if (!v) return 2; outPath = v;
        } else if (std::strcmp(a, "--cgamut") == 0) {
            const char* v = needValue("--cgamut"); if (!v) return 2; cgamut = std::atoi(v);
        } else if (std::strcmp(a, "--sgamut") == 0) {
            const char* v = needValue("--sgamut"); if (!v) return 2; sgamut = std::atoi(v);
        } else if (std::strcmp(a, "--gainmap-quality") == 0) {
            const char* v = needValue("--gainmap-quality"); if (!v) return 2;
            char* end = nullptr;
            long q = std::strtol(v, &end, 10);
            if (end == v || *end != '\0' || q < 1 || q > 100) {
                std::fprintf(stderr,
                    "error: --gainmap-quality must be an integer from 1 to 100 (got '%s')\n", v);
                return 2;
            }
            gainmapQuality = static_cast<int>(q);
        } else if (std::strcmp(a, "--gainmap-scale") == 0) {
            const char* v = needValue("--gainmap-scale"); if (!v) return 2;
            char* end = nullptr;
            long s = std::strtol(v, &end, 10);
            if (end == v || *end != '\0' || s < 1 || s > 128) {
                std::fprintf(stderr,
                    "error: --gainmap-scale must be an integer from 1 to 128 (got '%s')\n", v);
                return 2;
            }
            gainmapScale = static_cast<int>(s);
        } else if (std::strcmp(a, "--never-darker") == 0) {
            neverDarker = true;
        } else if (std::strcmp(a, "--min-aspect") == 0 || std::strcmp(a, "--max-aspect") == 0) {
            const char* v = needValue(a); if (!v) return 2;
            char* end = nullptr;
            double r = std::strtod(v, &end);
            if (end == v || *end != '\0' || !(r >= 0.05 && r <= 20.0)) {
                std::fprintf(stderr, "error: %s must be a ratio from 0.05 to 20 (got '%s')\n", a, v);
                return 2;
            }
            (std::strcmp(a, "--min-aspect") == 0 ? minAspect : maxAspect) = r;
        } else if (std::strcmp(a, "--format") == 0) {
            const char* v = needValue("--format"); if (!v) return 2;
            if (std::strcmp(v, "avif") == 0) avif = true;
            else if (std::strcmp(v, "jpeg") == 0) avif = false;
            else {
                std::fprintf(stderr, "error: --format must be jpeg or avif (got '%s')\n", v);
                return 2;
            }
        } else if (std::strcmp(a, "--quality") == 0) {
            const char* v = needValue("--quality"); if (!v) return 2;
            char* end = nullptr;
            long q = std::strtol(v, &end, 10);
            if (end == v || *end != '\0' || q < 1 || q > 100) {
                std::fprintf(stderr,
                    "error: --quality must be an integer from 1 to 100 (got '%s')\n", v);
                return 2;
            }
            avifQuality = static_cast<int>(q);
        } else if (std::strcmp(a, "--dump-raw") == 0) {
            const char* v = needValue("--dump-raw"); if (!v) return 2; dumpRawPath = v;
        } else if (std::strcmp(a, "--print-clamps") == 0) {
            printClamps = true;
        } else {
            std::fprintf(stderr, "error: unknown argument '%s'\n", a);
            printUsage(argv[0]);
            return 2;
        }
    }

    const bool cropping = minAspect > 0.0 || maxAspect > 0.0;
    if (minAspect <= 0.0) minAspect = 0.05;
    if (maxAspect <= 0.0) maxAspect = 20.0;
    if (minAspect > maxAspect) {
        std::fprintf(stderr, "error: --min-aspect is larger than --max-aspect\n");
        return 2;
    }

    if (avif) {
        if (cropping) {
            std::fprintf(stderr, "error: cropping is only available for JPEG output\n");
            return 2;
        }
        if (sdrPath.empty() || outPath.empty()) {
            std::fprintf(stderr, "error: --sdr and --out are required\n");
            return 2;
        }
        std::string err;
        uhdrtool::SdrImage sdr;
        if (!uhdrtool::readSdrTiff16(sdrPath, sdr, err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        uhdrtool::HdrImage hdr;
        double peak = 1.0;
        if (!hdrPath.empty()) {
            if (!uhdrtool::readDirectHdrTiff(hdrPath, hdr, err)) {
                std::fprintf(stderr, "error: %s\n", err.c_str());
                return 1;
            }
            const uhdrtool::Clamps clamps = uhdrtool::computeClamps(hdr);
            peak = clamps.peak_boost;
            std::fprintf(stderr, "hdr: %dx%d, peak %.3f (%.2f stops)\n", hdr.width,
                         hdr.height, clamps.peak_boost, clamps.stops);
        }
        uhdrtool::AvifOptions options;
        options.quality = avifQuality;
        options.gainmapQuality = gainmapQuality;
        options.gainmapScale = gainmapScale;
        if (!uhdrtool::encodeAvif(sdr, sgamut, hdrPath.empty() ? nullptr : &hdr, cgamut, peak,
                                  options, outPath, err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        std::fprintf(stderr, "wrote %s\n", outPath.c_str());
        return 0;
    }

    if (hdrPath.empty() && cropping && !sdrPath.empty() && !outPath.empty()) {
        std::vector<uint8_t> jpeg;
        uhdrtool::CropRect rect;
        int w = 0, h = 0;
        std::string err;
        if (!readFile(sdrPath, jpeg)) {
            std::fprintf(stderr, "error: cannot read '%s'\n", sdrPath.c_str());
            return 1;
        }
        if (!uhdrtool::planAspectCrop(jpeg, minAspect, maxAspect, rect, w, h, err) ||
            ((rect.width != w || rect.height != h) &&
             !uhdrtool::cropJpegLossless(jpeg, rect, err))) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        if (!writeFile(outPath, jpeg)) {
            std::fprintf(stderr, "error: cannot write '%s'\n", outPath.c_str());
            return 1;
        }
        std::fprintf(stderr, "wrote %s (%dx%d)\n", outPath.c_str(), rect.width, rect.height);
        return 0;
    }

    if (hdrPath.empty()) {
        std::fprintf(stderr, "error: --hdr is required\n");
        return 2;
    }
    if (dumpRawPath.empty() && !printClamps && (sdrPath.empty() || outPath.empty())) {
        std::fprintf(stderr, "error: --hdr, --sdr, and --out are all required\n");
        return 2;
    }
    (void)cgamut;
    (void)sgamut;

    // --- read the direct-HDR float TIFF into an RGBA half-float buffer -------
    uhdrtool::HdrImage hdr;
    std::string err;
    if (!uhdrtool::readDirectHdrTiff(hdrPath, hdr, err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::fprintf(stderr, "hdr: %dx%d RGBA f16 (%zu bytes)\n",
                 hdr.width, hdr.height, hdr.rgba_f16.size() * sizeof(uint16_t));

    // Developer hook: write the raw RGBA f16 buffer and stop. Used by the
    // regression harness to compare against hdr_clamps.py --write byte-for-byte.
    if (!dumpRawPath.empty()) {
        std::FILE* f = std::fopen(dumpRawPath.c_str(), "wb");
        if (!f) {
            std::fprintf(stderr, "error: cannot open '%s' for writing\n", dumpRawPath.c_str());
            return 1;
        }
        std::fwrite(hdr.rgba_f16.data(), sizeof(uint16_t), hdr.rgba_f16.size(), f);
        std::fclose(f);
        return 0;
    }

    std::vector<uint8_t> sdrJpeg;
    if (!printClamps && !readFile(sdrPath, sdrJpeg)) {
        std::fprintf(stderr, "error: cannot read SDR JPEG '%s'\n", sdrPath.c_str());
        return 1;
    }
    if (cropping && !sdrJpeg.empty()) {
        uhdrtool::CropRect rect;
        int w = 0, h = 0;
        if (!uhdrtool::planAspectCrop(sdrJpeg, minAspect, maxAspect, rect, w, h, err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        // Mismatched inputs are left alone; the encoder reports them clearly.
        if (w == hdr.width && h == hdr.height && (rect.width != w || rect.height != h)) {
            if (!uhdrtool::cropJpegLossless(sdrJpeg, rect, err)) {
                std::fprintf(stderr, "error: %s\n", err.c_str());
                return 1;
            }
            uhdrtool::cropHdr(hdr, rect);
            std::fprintf(stderr, "cropped to %dx%d at %d,%d\n", rect.width, rect.height,
                         rect.x, rect.y);
        }
    }

    // --- compute the per-image gain-map clamps (-K / -L) ---------------------
    uhdrtool::Clamps clamps = uhdrtool::computeClamps(hdr);
    std::fprintf(stderr, "clamps: peak=%.3f (%.2f stops)  K=%.3f  L=%d\n",
                 clamps.peak_boost, clamps.stops, clamps.K, clamps.L);

    // Developer hook: print clamps as parseable key=value and stop. Used by the
    // regression harness to compare -K/-L against hdr_clamps.py.
    if (printClamps) {
        std::printf("peak=%.6f\nstops=%.6f\nK=%.3f\nL=%d\n",
                    clamps.peak_boost, clamps.stops, clamps.K, clamps.L);
        return 0;
    }

    // --- encode (scenario 3): fuse HDR buffer + SDR JPEG -> gain-map JPEG -----
    if (!uhdrtool::encodeUltraHdr(hdr, clamps, sdrJpeg, cgamut, sgamut, gainmapQuality,
                                  gainmapScale, neverDarker, outPath, err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    std::fprintf(stderr, "wrote %s\n", outPath.c_str());
    return 0;
}
