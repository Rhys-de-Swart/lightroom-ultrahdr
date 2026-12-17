// Lossless JPEG cropping, and the matching crop for the HDR buffer.
//
// The JPEG's compressed blocks are copied rather than decoded, so the SDR image
// keeps exactly the pixels Lightroom exported. The price is that the top-left
// corner can only land on a block boundary (8 or 16 px), so a "centered" crop may
// be off by up to half a block.
#ifndef UHDRTOOL_JPEG_CROP_H
#define UHDRTOOL_JPEG_CROP_H

#include <cstdint>
#include <string>
#include <vector>

#include "tiff_reader.h"

namespace uhdrtool {

struct CropRect {
    int x = 0, y = 0, width = 0, height = 0;
};

// Find the centered, block-aligned crop that brings the JPEG's width/height ratio
// into [minAspect, maxAspect]. The result covers the whole image when it already
// fits. Returns false and fills `error` if the JPEG can't be read.
bool planAspectCrop(const std::vector<uint8_t>& jpeg, double minAspect, double maxAspect,
                    CropRect& rect, int& imageWidth, int& imageHeight, std::string& error);

// Replace `jpeg` with its `rect` region, keeping all metadata and the ICC profile.
bool cropJpegLossless(std::vector<uint8_t>& jpeg, const CropRect& rect, std::string& error);

// Crop the HDR buffer to the same region.
void cropHdr(HdrImage& image, const CropRect& rect);

}  // namespace uhdrtool

#endif  // UHDRTOOL_JPEG_CROP_H
