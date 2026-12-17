// Test helper: decode a gain-map JPEG to raw linear RGBA half floats.
//   uhdrdecode <in.jpg> <max display boost> <out.raw>
// 1.0 in the output is SDR white. A large boost (100) applies the whole gain map.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "ultrahdr_api.h"

int main(int argc, char** argv) {
    if (argc != 4) { std::fprintf(stderr, "usage: uhdrdecode in.jpg boost out.raw\n"); return 2; }
    std::FILE* f = std::fopen(argv[1], "rb");
    if (!f) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    std::fseek(f, 0, SEEK_END);
    std::vector<char> bytes(static_cast<size_t>(std::ftell(f)));
    std::rewind(f);
    const size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);

    uhdr_compressed_image_t in;
    std::memset(&in, 0, sizeof(in));
    in.data = bytes.data();
    in.data_sz = in.capacity = got;
    in.cg = UHDR_CG_UNSPECIFIED;
    in.ct = UHDR_CT_UNSPECIFIED;
    in.range = UHDR_CR_UNSPECIFIED;

    uhdr_codec_private_t* dec = uhdr_create_decoder();
    uhdr_dec_set_image(dec, &in);
    uhdr_dec_set_out_img_format(dec, UHDR_IMG_FMT_64bppRGBAHalfFloat);
    uhdr_dec_set_out_color_transfer(dec, UHDR_CT_LINEAR);
    uhdr_dec_set_out_max_display_boost(dec, static_cast<float>(std::atof(argv[2])));
    const uhdr_error_info_t e = uhdr_decode(dec);
    if (e.error_code != UHDR_CODEC_OK) { std::fprintf(stderr, "decode: %s\n", e.detail); return 1; }

    const uhdr_raw_image_t* img = uhdr_get_decoded_image(dec);
    std::FILE* o = std::fopen(argv[3], "wb");
    if (!o) return 1;
    for (unsigned y = 0; y < img->h; ++y) {
        std::fwrite(static_cast<char*>(img->planes[0]) + size_t(y) * img->stride[0] * 8, 8, img->w, o);
    }
    std::fclose(o);
    uhdr_release_decoder(dec);
    return 0;
}
