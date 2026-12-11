/*
 * ETC2 encoding with the app's etcpak (NEON on ARM): see opr06_etc2.h. A file of its own, with nothing but etcpak
 * behind it: src/imagetools (idBinaryImage, linked into the client too) encodes through it.
 */
#include "opr06_etc2.h"

#include "ProcessRGB.hpp"        // etcpak (the app's etcpak target)

#include <utility>
#include <vector>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSSE3__)
#include <tmmintrin.h>
#endif

#define OPR06_GL_COMPRESSED_RGB8_ETC2 0x9274

namespace opr06etc2 {

void SwapRedBlue(uint8_t *pixels, const size_t count) {
    size_t i = 0;
#if defined(__ARM_NEON)
    for (; i + 16 <= count; i += 16) {
        uint8x16x4_t rgba = vld4q_u8(pixels + i * 4);
        const uint8x16_t red = rgba.val[0];
        rgba.val[0] = rgba.val[2];
        rgba.val[2] = red;
        vst4q_u8(pixels + i * 4, rgba);
    }
#elif defined(__SSSE3__)
    const __m128i order = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
    for (; i + 4 <= count; i += 4) {
        __m128i *at = reinterpret_cast<__m128i *>(pixels + i * 4);
        _mm_storeu_si128(at, _mm_shuffle_epi8(_mm_loadu_si128(at), order));
    }
#endif
    for (; i < count; i++) {
        std::swap(pixels[i * 4], pixels[i * 4 + 2]);
    }
}

void EncodeEtc2Bgra(const uint8_t *bgra, uint8_t *dst, const int width, const int height, const uint32_t etc2Format) {
    const uint32_t blocks = static_cast<uint32_t>((width / 4) * (height / 4));
    if (blocks == 0) {
        return;
    }
    // (etcpak's width is the rows' stride: the blocks are read 4 rows at a time). The app's etcpak chooses each
    // pixel's index again against the decoder's clamped values, so pure black and white stay exact
    // (app/src/main/jni/etcpaksources/Etc2ExactIndices.cpp; bump BIMAGE_ETC2_ENCODER_REVISION when it changes).
    if (etc2Format == OPR06_GL_COMPRESSED_RGB8_ETC2) {
        CompressEtc2Rgb(reinterpret_cast<const uint32_t *>(bgra), reinterpret_cast<uint64_t *>(dst), blocks,
                        static_cast<size_t>(width), true);
    } else {
        CompressEtc2Rgba(reinterpret_cast<const uint32_t *>(bgra), reinterpret_cast<uint64_t *>(dst), blocks,
                         static_cast<size_t>(width), true);
    }
}

void EncodeEtc2(const uint8_t *rgba, uint8_t *dst, const int width, const int height, const uint32_t etc2Format) {
    // the caller's pixels stay as they are: a copy of the band is swapped (each encoding thread has its own)
    thread_local std::vector<uint8_t> bgra;
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    if (bgra.capacity() > 8u * 1024 * 1024 && bgra.capacity() > bytes * 4) {
        std::vector<uint8_t>().swap(bgra);
    }
    bgra.assign(rgba, rgba + bytes);
    SwapRedBlue(bgra.data(), bytes / 4);
    EncodeEtc2Bgra(bgra.data(), dst, width, height, etc2Format);
}

}
