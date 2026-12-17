#include "jpeg_crop.h"

#include <algorithm>
#include <cmath>
#include <csetjmp>
#include <cstdio>   // jpeglib.h needs FILE and size_t
#include <cstdlib>
#include <cstring>

#include <jpeglib.h>

namespace uhdrtool {
namespace {

// libjpeg reports errors through a callback that must not return.
struct ErrorTrap {
    jpeg_error_mgr base;  // first member: libjpeg hands back a pointer to it
    std::jmp_buf jump;
    char message[JMSG_LENGTH_MAX];
};

void onError(j_common_ptr info) {
    auto* trap = reinterpret_cast<ErrorTrap*>(info->err);
    info->err->format_message(info, trap->message);
    std::longjmp(trap->jump, 1);
}

void onMessage(j_common_ptr) {}

void installTrap(ErrorTrap& trap) {
    jpeg_std_error(&trap.base);
    trap.base.error_exit = onError;
    trap.base.output_message = onMessage;
    trap.message[0] = '\0';
}

JDIMENSION divUp(JDIMENSION a, JDIMENSION b) { return (a + b - 1) / b; }

int blockWidth(const jpeg_decompress_struct& j) { return j.max_h_samp_factor * DCTSIZE; }
int blockHeight(const jpeg_decompress_struct& j) { return j.max_v_samp_factor * DCTSIZE; }

// JFIF and Adobe markers are written by the encoder itself; copying them as well
// would duplicate them.
bool writtenByEncoder(const jpeg_compress_struct& out, jpeg_saved_marker_ptr m) {
    if (out.write_JFIF_header && m->marker == JPEG_APP0 && m->data_length >= 5 &&
        std::memcmp(m->data, "JFIF\0", 5) == 0) return true;
    return out.write_Adobe_marker && m->marker == JPEG_APP0 + 14 && m->data_length >= 5 &&
           std::memcmp(m->data, "Adobe", 5) == 0;
}

int alignedOffset(int slack, int block) {
    int aligned = static_cast<int>(std::lround(slack / 2.0 / block)) * block;
    return aligned <= slack ? aligned : aligned - block;
}

}  // namespace

bool planAspectCrop(const std::vector<uint8_t>& jpeg, double minAspect, double maxAspect,
                    CropRect& rect, int& imageWidth, int& imageHeight, std::string& error) {
    jpeg_decompress_struct in;
    ErrorTrap trap;
    installTrap(trap);
    in.err = &trap.base;
    if (setjmp(trap.jump)) {
        error = std::string("cannot read SDR JPEG: ") + trap.message;
        jpeg_destroy_decompress(&in);
        return false;
    }
    jpeg_create_decompress(&in);
    jpeg_mem_src(&in, jpeg.data(), static_cast<unsigned long>(jpeg.size()));
    jpeg_read_header(&in, TRUE);
    // jpeg_read_header leaves the maximum sampling factors unset.
    int hMax = 1, vMax = 1;
    for (int c = 0; c < in.num_components; ++c) {
        hMax = std::max(hMax, in.comp_info[c].h_samp_factor);
        vMax = std::max(vMax, in.comp_info[c].v_samp_factor);
    }
    const int w = static_cast<int>(in.image_width);
    const int h = static_cast<int>(in.image_height);
    jpeg_destroy_decompress(&in);

    imageWidth = w;
    imageHeight = h;
    rect = CropRect{0, 0, w, h};
    // Round so the cropped ratio is inside the limit, never a hair outside it.
    const int maxHeight = static_cast<int>(std::floor(w / minAspect + 1e-6));
    const int maxWidth = static_cast<int>(std::floor(h * maxAspect + 1e-6));
    if (h > maxHeight) {
        rect.height = maxHeight;
        rect.y = alignedOffset(h - maxHeight, vMax * DCTSIZE);
    } else if (w > maxWidth) {
        rect.width = maxWidth;
        rect.x = alignedOffset(w - maxWidth, hMax * DCTSIZE);
    }
    if (rect.width < 1 || rect.height < 1) {
        error = "image is too small to crop";
        return false;
    }
    return true;
}

bool cropJpegLossless(std::vector<uint8_t>& jpeg, const CropRect& rect, std::string& error) {
    jpeg_decompress_struct in;
    jpeg_compress_struct out;
    ErrorTrap trap;
    unsigned char* buffer = nullptr;
    unsigned long bufferSize = 0;

    installTrap(trap);
    in.err = &trap.base;
    out.err = &trap.base;
    jpeg_create_decompress(&in);
    jpeg_create_compress(&out);
    if (setjmp(trap.jump)) {
        error = std::string("cannot crop SDR JPEG: ") + trap.message;
        jpeg_destroy_compress(&out);
        jpeg_destroy_decompress(&in);
        return false;
    }

    jpeg_mem_src(&in, jpeg.data(), static_cast<unsigned long>(jpeg.size()));
    jpeg_save_markers(&in, JPEG_COM, 0xffff);
    for (int m = 0; m < 16; ++m) jpeg_save_markers(&in, JPEG_APP0 + m, 0xffff);
    jpeg_read_header(&in, TRUE);
    jvirt_barray_ptr* source = jpeg_read_coefficients(&in);

    const int bw = blockWidth(in), bh = blockHeight(in);
    if (rect.x % bw != 0 || rect.y % bh != 0) {
        error = "crop is not aligned to the JPEG's blocks";
        jpeg_destroy_compress(&out);
        jpeg_destroy_decompress(&in);
        return false;
    }
    const JDIMENSION mcusWide = divUp(rect.width, bw), mcusHigh = divUp(rect.height, bh);

    jpeg_copy_critical_parameters(&in, &out);
    out.image_width = static_cast<JDIMENSION>(rect.width);
    out.image_height = static_cast<JDIMENSION>(rect.height);
    out.optimize_coding = TRUE;

    // The output keeps its own arrays, filled while the source ones stay readable.
    jvirt_barray_ptr target[MAX_COMPONENTS];
    auto* common = reinterpret_cast<j_common_ptr>(&out);
    for (int c = 0; c < in.num_components; ++c) {
        const jpeg_component_info& comp = in.comp_info[c];
        target[c] = out.mem->request_virt_barray(
            common, JPOOL_IMAGE, TRUE, mcusWide * comp.h_samp_factor,
            mcusHigh * comp.v_samp_factor, static_cast<JDIMENSION>(comp.v_samp_factor));
    }
    jpeg_mem_dest(&out, &buffer, &bufferSize);
    jpeg_write_coefficients(&out, target);   // allocates the arrays, writes the header
    for (jpeg_saved_marker_ptr m = in.marker_list; m; m = m->next) {
        if (!writtenByEncoder(out, m)) jpeg_write_marker(&out, m->marker, m->data, m->data_length);
    }

    for (int c = 0; c < in.num_components; ++c) {
        const jpeg_component_info& comp = in.comp_info[c];
        const JDIMENSION firstCol = rect.x / bw * comp.h_samp_factor;
        const JDIMENSION firstRow = rect.y / bh * comp.v_samp_factor;
        const JDIMENSION cols = mcusWide * comp.h_samp_factor;
        const JDIMENSION rows = mcusHigh * comp.v_samp_factor;
        for (JDIMENSION r = 0; r < rows; r += comp.v_samp_factor) {
            JBLOCKARRAY from = in.mem->access_virt_barray(
                reinterpret_cast<j_common_ptr>(&in), source[c], firstRow + r,
                static_cast<JDIMENSION>(comp.v_samp_factor), FALSE);
            JBLOCKARRAY to = out.mem->access_virt_barray(
                common, target[c], r, static_cast<JDIMENSION>(comp.v_samp_factor), TRUE);
            for (int v = 0; v < comp.v_samp_factor; ++v) {
                std::memcpy(to[v][0], from[v][firstCol], cols * sizeof(JBLOCK));
            }
        }
    }
    jpeg_finish_compress(&out);
    jpeg_destroy_compress(&out);
    jpeg_destroy_decompress(&in);

    std::vector<uint8_t> cropped(buffer, buffer + bufferSize);
    std::free(buffer);
    jpeg.swap(cropped);
    return true;
}

void cropHdr(HdrImage& image, const CropRect& rect) {
    std::vector<uint16_t> cropped(size_t(rect.width) * rect.height * 4);
    for (int row = 0; row < rect.height; ++row) {
        const uint16_t* from =
            image.rgba_f16.data() + (size_t(rect.y + row) * image.width + rect.x) * 4;
        std::copy(from, from + size_t(rect.width) * 4,
                  cropped.begin() + size_t(row) * rect.width * 4);
    }
    image.rgba_f16.swap(cropped);
    image.width = rect.width;
    image.height = rect.height;
}

}  // namespace uhdrtool
