// Minimal baseline-TIFF reader for Lightroom's exports: the *direct* HDR export
// (a single-page, uncompressed, 32-bit IEEE-float RGB TIFF, no gain map), and the
// 16-bit SDR TIFF used as the base image for AVIF output.
//
// This is deliberately not a general TIFF library. It parses just enough of the
// first IFD to (a) classify the file and (b) read uncompressed float32 strips,
// producing the interleaved RGBA half-float buffer libultrahdr wants for a
// UHDR_IMG_FMT_64bppRGBAHalfFloat raw image. Gain-mapped or non-float TIFFs are
// rejected with actionable guidance rather than mis-read.
#ifndef UHDRTOOL_TIFF_READER_H
#define UHDRTOOL_TIFF_READER_H

#include <cstdint>
#include <string>
#include <vector>

namespace uhdrtool {

// Decoded direct-HDR image: interleaved RGBA half-float pixels (R, G, B, 1.0),
// row-major, 8 bytes/pixel. `rgba_f16` holds raw IEEE-754 half bit patterns and
// is sized exactly width*height*4.
struct HdrImage {
    int width = 0;
    int height = 0;
    std::vector<uint16_t> rgba_f16;
};

// Read a Lightroom direct-HDR float TIFF into `out`. Returns true on success.
// On failure returns false and fills `error` with a user-facing message
// (including how to produce a supported file when the input is the wrong form).
bool readDirectHdrTiff(const std::string& path, HdrImage& out, std::string& error);

// SDR image from Lightroom's 16-bit TIFF export: interleaved RGB, 16 bits per
// sample in native byte order, plus its metadata (each empty if the file has none):
// the XMP packet, and the EXIF tags rebuilt as a standalone TIFF-structured block
// (IFD0 without the image-structure tags or Orientation, plus the Exif, GPS and
// Interop sub-IFDs).
struct SdrImage {
    int width = 0;
    int height = 0;
    std::vector<uint16_t> rgb16;
    std::vector<uint8_t> xmp;
    std::vector<uint8_t> exif;
};

// Read an uncompressed 16-bit RGB(A) TIFF, as Lightroom exports it. Alpha is dropped.
bool readSdrTiff16(const std::string& path, SdrImage& out, std::string& error);

}  // namespace uhdrtool

#endif  // UHDRTOOL_TIFF_READER_H
