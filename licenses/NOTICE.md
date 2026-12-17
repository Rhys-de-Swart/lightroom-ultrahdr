# Third-party notices

uhdrtool statically links the following open-source components. They are fetched
from upstream at build time (not committed to this repo); their license texts are
available at the upstream URLs and in the fetched source under `build/_deps/`.

## libultrahdr
- Upstream: https://github.com/google/libultrahdr
- Pinned commit: 13a058f452d846e43d4691f6885eeeaa8b0ea8d0 (v1.4.0-18-g13a058f)
- License: Apache-2.0 (with MIT-licensed portions)
- Fetched by CMake `FetchContent` — keep the pinned commit here in sync with
  `CMakeLists.txt`.

## libjpeg-turbo
- Built from source as a libultrahdr dependency (UHDR_BUILD_DEPS), version 3.1.0
- License: IJG / BSD-style / zlib
- Cloned by libultrahdr's own build (`ExternalProject_Add`, pinned to tag 3.1.0).

## libavif
- Upstream: https://github.com/AOMediaCodec/libavif
- Pinned commit: c5240fc79fe5c2407e10afd35f5505ef6333ea49 (v1.4.2)
- License: BSD-2-Clause
- **Modified:** `src/gainmap.c` is patched at build time
  (`cmake/patches/libavif-shared-gainmap-range.patch`) so all three channels of a
  gain map share one range and one set of offsets.
- Fetched by CMake `FetchContent` — keep the pinned commit here in sync with
  `CMakeLists.txt`.

## libaom
- Built from source as a libavif dependency (`AVIF_CODEC_AOM=LOCAL`), tag v3.14.1
- License: BSD-2-Clause, plus the Alliance for Open Media Patent License 1.0
  (https://aomedia.org/license/patent-license/)

## libyuv
- Built from source as a libavif dependency (`AVIF_LIBYUV=LOCAL`), pinned by libavif
- License: BSD-3-Clause
