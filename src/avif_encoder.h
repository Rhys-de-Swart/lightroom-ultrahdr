// AVIF output: the SDR edit as the base image, plus an ISO 21496-1 gain map that
// brings it to the HDR edit, written with libavif.
//
// Unlike the JPEG path, the SDR image is encoded here (from Lightroom's 16-bit
// TIFF), because AVIF can't carry another encoder's image data through. Colour is
// signalled with CICP only (no ICC profile), which is exact for sRGB and Display P3.
#ifndef UHDRTOOL_AVIF_ENCODER_H
#define UHDRTOOL_AVIF_ENCODER_H

#include <string>

#include "tiff_reader.h"

namespace uhdrtool {

struct AvifOptions {
    int quality = 80;          // base image, 1-100
    int gainmapQuality = 95;   // gain map, 1-100
    int gainmapScale = 1;      // gain map is this many times smaller per dimension
    int depth = 10;            // base image bits per sample
    int speed = 6;             // libaom speed, 0 (slowest) to 10
};

// `sdrGamut` and `hdrGamut` use uhdrtool's numbering: 0 sRGB / Rec. 709, 1 Display
// P3, 2 Rec. 2020. `hdr` may be null for a plain AVIF. `hdrPeak` is the HDR
// brightness, relative to SDR white, that the gain map should fully reach (the
// clamps' peak_boost). Returns false and fills `error` on failure.
bool encodeAvif(const SdrImage& sdr, int sdrGamut, const HdrImage* hdr, int hdrGamut,
                double hdrPeak, const AvifOptions& options, const std::string& outPath,
                std::string& error);

}  // namespace uhdrtool

#endif  // UHDRTOOL_AVIF_ENCODER_H
