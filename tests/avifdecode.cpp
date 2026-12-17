// Test helper: decode a gain-map AVIF.
//   avifdecode <in.avif> <sdr.raw> <hdr.raw> [exif.bin]
// sdr.raw: the base image as 16-bit RGB, as stored (sRGB-encoded).
// hdr.raw: the gain map fully applied, 16-bit RGB PQ in the alternate image's
//          primaries (libavif can't write linear values above SDR white).
// exif.bin: the EXIF block, if any.
// Prints key=value facts about the file to stdout.
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avif/avif.h"

static bool writeRgb(const avifRGBImage& rgb, const char* path) {
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    for (uint32_t y = 0; y < rgb.height; ++y) {
        std::fwrite(rgb.pixels + size_t(y) * rgb.rowBytes, 1, size_t(rgb.width) * 6, f);
    }
    return std::fclose(f) == 0;
}

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) {
        std::fprintf(stderr, "usage: avifdecode in.avif sdr.raw hdr.raw [exif.bin]\n");
        return 2;
    }
    avifDecoder* dec = avifDecoderCreate();
    dec->imageContentToDecode = AVIF_IMAGE_CONTENT_ALL;
    avifImage* img = avifImageCreateEmpty();
    avifResult r = avifDecoderReadFile(dec, img, argv[1]);
    if (r != AVIF_RESULT_OK) {
        std::fprintf(stderr, "decode: %s (%s)\n", avifResultToString(r), dec->diag.error);
        return 1;
    }
    std::printf("width=%u\nheight=%u\ndepth=%u\nyuv=%d\nprimaries=%d\nicc=%zu\nxmp=%zu\n",
                img->width, img->height, img->depth, static_cast<int>(img->yuvFormat),
                static_cast<int>(img->colorPrimaries), img->icc.size, img->xmp.size);
    std::printf("exif=%zu\n", img->exif.size);
    if (argc == 5) {
        std::FILE* f = std::fopen(argv[4], "wb");
        if (!f) return 1;
        std::fwrite(img->exif.data, 1, img->exif.size, f);
        std::fclose(f);
    }

    avifRGBImage sdr;
    avifRGBImageSetDefaults(&sdr, img);
    sdr.format = AVIF_RGB_FORMAT_RGB;
    sdr.depth = 16;
    if (avifRGBImageAllocatePixels(&sdr) != AVIF_RESULT_OK ||
        avifImageYUVToRGB(img, &sdr) != AVIF_RESULT_OK || !writeRgb(sdr, argv[2])) {
        std::fprintf(stderr, "cannot write SDR\n");
        return 1;
    }

    const avifGainMap* gm = img->gainMap;
    std::printf("gainmap=%d\n", gm && gm->image ? 1 : 0);
    if (gm && gm->image) {
        std::printf("gainmap_width=%u\nbase_headroom=%.4f\nalternate_headroom=%.4f\n",
                    gm->image->width,
                    static_cast<double>(gm->baseHdrHeadroom.n) / gm->baseHdrHeadroom.d,
                    static_cast<double>(gm->alternateHdrHeadroom.n) / gm->alternateHdrHeadroom.d);
        // 1 when all three channels share one range and offsets, so the file stores
        // the metadata once. Apple's decoders need that (see RESEARCH.md).
        bool shared = true;
        auto same = [](avifSignedFraction a, avifSignedFraction b) {
            return static_cast<int64_t>(a.n) * b.d == static_cast<int64_t>(b.n) * a.d;
        };
        for (int c = 1; c < 3; ++c) {
            shared = shared && same(gm->gainMapMin[c], gm->gainMapMin[0]) &&
                     same(gm->gainMapMax[c], gm->gainMapMax[0]) &&
                     same(gm->baseOffset[c], gm->baseOffset[0]) &&
                     same(gm->alternateOffset[c], gm->alternateOffset[0]);
        }
        std::printf("gainmap_shared_range=%d\n", shared ? 1 : 0);
        avifRGBImage hdr;
        std::memset(&hdr, 0, sizeof(hdr));
        avifRGBImageSetDefaults(&hdr, img);
        hdr.format = AVIF_RGB_FORMAT_RGB;
        hdr.depth = 16;
        if (avifRGBImageAllocatePixels(&hdr) != AVIF_RESULT_OK) return 1;
        avifDiagnostics diag;
        r = avifImageApplyGainMap(img, gm, 100.0f, gm->altColorPrimaries,
                                  AVIF_TRANSFER_CHARACTERISTICS_PQ, &hdr, nullptr, &diag);
        if (r != AVIF_RESULT_OK) {
            std::fprintf(stderr, "apply gain map: %s (%s)\n", avifResultToString(r), diag.error);
            return 1;
        }
        if (!writeRgb(hdr, argv[3])) return 1;
        avifRGBImageFreePixels(&hdr);
    }
    avifRGBImageFreePixels(&sdr);
    avifImageDestroy(img);
    avifDecoderDestroy(dec);
    return 0;
}
