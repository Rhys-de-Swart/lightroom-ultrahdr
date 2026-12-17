#include "avif_encoder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "avif/avif.h"

namespace uhdrtool {
namespace {

constexpr double kSdrWhiteNits = 203.0;   // ITU-R BT.2408 reference white
constexpr double kPqMaxNits = 10000.0;

// The gain map must reach at least this far (log2), or the base and alternate
// headrooms would be equal and the gain map could never be applied.
constexpr double kMinHeadroomStops = 0.1;

avifColorPrimaries primariesFor(int gamut) {
    switch (gamut) {
        case 1: return AVIF_COLOR_PRIMARIES_SMPTE432;   // Display P3
        case 2: return AVIF_COLOR_PRIMARIES_BT2020;
        default: return AVIF_COLOR_PRIMARIES_BT709;     // sRGB
    }
}

float halfToFloat(uint16_t h) {
    const uint32_t sign = (h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1fu;
    uint32_t mant = h & 0x3ffu;
    uint32_t bits;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            exp = 1;
            while ((mant & 0x400u) == 0) { mant <<= 1; --exp; }
            mant &= 0x3ffu;
            bits = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
        }
    } else if (exp == 0x1f) {
        bits = sign | 0x7f800000u | (mant << 13);
    } else {
        bits = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
    }
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

// SMPTE ST 2084 inverse EOTF: nits -> PQ signal in [0, 1].
double nitsToPq(double nits) {
    const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
    const double c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
    const double y = std::min(std::max(nits / kPqMaxNits, 0.0), 1.0);
    const double p = std::pow(y, m1);
    return std::pow((c1 + c2 * p) / (1.0 + c3 * p), m2);
}

struct ImageDeleter { void operator()(avifImage* i) const { avifImageDestroy(i); } };
struct EncoderDeleter { void operator()(avifEncoder* e) const { avifEncoderDestroy(e); } };
using ImagePtr = std::unique_ptr<avifImage, ImageDeleter>;
using EncoderPtr = std::unique_ptr<avifEncoder, EncoderDeleter>;

bool failed(avifResult r, const char* where, const avifDiagnostics* diag, std::string& error) {
    if (r == AVIF_RESULT_OK) return false;
    error = std::string(where) + " failed: " + avifResultToString(r);
    if (diag && diag->error[0]) error += std::string(" (") + diag->error + ")";
    return true;
}

}  // namespace

bool encodeAvif(const SdrImage& sdr, int sdrGamut, const HdrImage* hdr, int hdrGamut,
                double hdrPeak, const AvifOptions& options, const std::string& outPath,
                std::string& error) {
    if (hdr && (hdr->width != sdr.width || hdr->height != sdr.height)) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
            "dimension mismatch: SDR TIFF is %dx%d but HDR TIFF is %dx%d; "
            "both renditions must export at the same resolution",
            sdr.width, sdr.height, hdr->width, hdr->height);
        error = buf;
        return false;
    }
    const uint32_t w = static_cast<uint32_t>(sdr.width);
    const uint32_t h = static_cast<uint32_t>(sdr.height);
    avifDiagnostics diag;
    std::memset(&diag, 0, sizeof(diag));

    // --- base image: the SDR edit -----------------------------------------
    ImagePtr base(avifImageCreate(w, h, static_cast<uint32_t>(options.depth),
                                  AVIF_PIXEL_FORMAT_YUV420));
    if (!base) { error = "out of memory"; return false; }
    base->colorPrimaries = primariesFor(sdrGamut);
    base->transferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_SRGB;
    base->matrixCoefficients = AVIF_MATRIX_COEFFICIENTS_BT601;
    base->yuvRange = AVIF_RANGE_FULL;
    // Colours are described by the CICP values above, not Lightroom's ICC profile:
    // libavif refuses to apply a gain map to an image with an ICC profile, so
    // viewers built on it would only ever show the SDR image.
    if (!sdr.exif.empty() &&
        failed(avifImageSetMetadataExif(base.get(), sdr.exif.data(), sdr.exif.size()),
               "set EXIF metadata", nullptr, error)) return false;
    if (!sdr.xmp.empty() &&
        failed(avifImageSetMetadataXMP(base.get(), sdr.xmp.data(), sdr.xmp.size()),
               "set XMP metadata", nullptr, error)) return false;

    avifRGBImage baseRgb;
    avifRGBImageSetDefaults(&baseRgb, base.get());
    baseRgb.format = AVIF_RGB_FORMAT_RGB;
    baseRgb.depth = 16;
    baseRgb.pixels = reinterpret_cast<uint8_t*>(const_cast<uint16_t*>(sdr.rgb16.data()));
    baseRgb.rowBytes = w * 3 * sizeof(uint16_t);
    if (failed(avifImageRGBToYUV(base.get(), &baseRgb), "convert SDR image", nullptr, error))
        return false;

    // --- gain map: from the SDR edit to the HDR edit ----------------------
    if (hdr) {
        // libavif reads linear input only up to SDR white, so hand it the HDR
        // render as PQ, which it decodes with 1.0 = SDR white (203 nits).
        std::vector<uint16_t> altPixels(size_t(w) * h * 3);
        for (size_t p = 0; p < size_t(w) * h; ++p) {
            for (int c = 0; c < 3; ++c) {
                const double linear = halfToFloat(hdr->rgba_f16[p * 4 + c]);
                const double pq = nitsToPq(linear * kSdrWhiteNits);
                altPixels[p * 3 + c] = static_cast<uint16_t>(std::lround(pq * 65535.0));
            }
        }
        avifRGBImage altRgb = baseRgb;
        altRgb.pixels = reinterpret_cast<uint8_t*>(altPixels.data());

        avifGainMap* gainMap = avifGainMapCreate();
        if (!gainMap) { error = "out of memory"; return false; }
        base->gainMap = gainMap;   // owned by `base` from here on
        const uint32_t scale = static_cast<uint32_t>(std::max(1, options.gainmapScale));
        gainMap->image = avifImageCreate(std::max(1u, (w + scale / 2) / scale),
                                         std::max(1u, (h + scale / 2) / scale), 8,
                                         AVIF_PIXEL_FORMAT_YUV444);
        if (!gainMap->image) { error = "out of memory"; return false; }

        const avifColorPrimaries altPrimaries = primariesFor(hdrGamut);
        if (failed(avifRGBImageComputeGainMap(&baseRgb, base->colorPrimaries,
                                              base->transferCharacteristics, &altRgb,
                                              altPrimaries, AVIF_TRANSFER_CHARACTERISTICS_PQ,
                                              gainMap, &diag),
                   "compute gain map", &diag, error)) return false;

        // libavif takes the headroom from the single brightest pixel. Use the same
        // peak as the JPEG path instead, so a few hot pixels don't mean the HDR
        // only shows in full on the brightest screens.
        const double stops = std::max(std::log2(std::max(hdrPeak, 1.0)), kMinHeadroomStops);
        if (!avifDoubleToUnsignedFraction(stops, &gainMap->alternateHdrHeadroom)) {
            error = "cannot store the HDR headroom";
            return false;
        }
        gainMap->altColorPrimaries = altPrimaries;
        gainMap->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_PQ;
        gainMap->altMatrixCoefficients = AVIF_MATRIX_COEFFICIENTS_BT601;
        gainMap->altYUVRange = AVIF_RANGE_FULL;
        gainMap->altDepth = 10;
        gainMap->altPlaneCount = 3;
        gainMap->altCLLI.maxCLL = static_cast<uint16_t>(
            std::min(kPqMaxNits, std::max(hdrPeak, 1.0) * kSdrWhiteNits));
    }

    // --- encode ----------------------------------------------------------
    EncoderPtr encoder(avifEncoderCreate());
    if (!encoder) { error = "out of memory"; return false; }
    encoder->quality = options.quality;
    encoder->qualityGainMap = options.gainmapQuality;
    encoder->speed = options.speed;
    encoder->maxThreads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    encoder->autoTiling = AVIF_TRUE;

    avifRWData output = AVIF_DATA_EMPTY;
    const avifResult r = avifEncoderWrite(encoder.get(), base.get(), &output);
    if (failed(r, "encode AVIF", &encoder->diag, error)) {
        avifRWDataFree(&output);
        return false;
    }

    std::FILE* f = std::fopen(outPath.c_str(), "wb");
    if (!f) { avifRWDataFree(&output); error = "cannot open output '" + outPath + "'"; return false; }
    const size_t wrote = std::fwrite(output.data, 1, output.size, f);
    const bool closed = std::fclose(f) == 0;
    const bool ok = closed && wrote == output.size;
    avifRWDataFree(&output);
    if (!ok) { error = "short write on output"; return false; }
    return true;
}

}  // namespace uhdrtool
