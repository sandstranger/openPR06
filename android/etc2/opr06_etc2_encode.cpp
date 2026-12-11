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

// ---------------------------------------------------------------------------------------------------------------
// etcpak picks each pixel's modifier by the luma of its difference from the base colour, unclamped: a black pixel on
// a black base takes +2 as readily as -2, which the decoder clamps to the 0 it is. Pure black came out 2/255 and pure
// white 253, unseen under an alpha blend but not under the ones that add the colour whatever the alpha: the
// crosshairs (gl_one_minus_dst_color, gl_one_minus_src_alpha) drew their transparent square grey once the gamma lifted
// it. So every pixel's index is chosen again against the colours the decoder makes of the block (clamped), keeping
// etcpak's where it is as good: never worse, and black and white exact wherever the block's colours reach them.
// Bump BIMAGE_ETC2_ENCODER_REVISION (src/imagetools/BinaryImageData.h) when what this makes changes.
// ---------------------------------------------------------------------------------------------------------------
static const int kModifiers[8][4] = {{2, 8, -2, -8},     {5, 17, -5, -17},   {9, 29, -9, -29},   {13, 42, -13, -42},
                                     {18, 60, -18, -60}, {24, 80, -24, -80}, {33, 106, -33, -106}, {47, 183, -47, -183}};
static const int kDistances[8] = {3, 6, 11, 16, 23, 32, 41, 64};

static inline int Clamp255(const int v) {
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static inline int Extend4(const int x) {
    return (x << 4) | x;
}

static inline int Extend5(const int x) {
    return (x << 3) | (x >> 2);
}

static inline int Signed3(const int x) {
    return (x & 4) != 0 ? x - 8 : x;
}

static inline void SetColour(int *colour, const int r, const int g, const int b) {
    colour[0] = r;
    colour[1] = g;
    colour[2] = b;
}

static inline void Offset(int *out, const int *colour, const int by) {
    for (int c = 0; c < 3; c++) {
        out[c] = Clamp255(colour[c] + by);
    }
}

// One ETC2 RGB block (8 bytes, the GL order: big endian) and its 4x4 source pixels (BGRA, rowPixels apart)
static void RefineIndices(uint8_t *block, const uint8_t *bgra, const size_t rowPixels) {
    const int b0 = block[0];
    const int b1 = block[1];
    const int b2 = block[2];
    const int b3 = block[3];
    const bool differential = (b3 & 2) != 0;
    const bool flip = (b3 & 1) != 0;

    // palette[subblock][index]: the colours the decoder makes (T and H modes: one palette for the whole block)
    int palette[2][4][3];
    bool onePalette = false;
    int base1[3];
    int base2[3];
    if (!differential) {
        SetColour(base1, Extend4(b0 >> 4), Extend4(b1 >> 4), Extend4(b2 >> 4));
        SetColour(base2, Extend4(b0 & 15), Extend4(b1 & 15), Extend4(b2 & 15));
    } else {
        const int r = b0 >> 3;
        const int g = b1 >> 3;
        const int b = b2 >> 3;
        const int r2 = r + Signed3(b0 & 7);
        const int g2 = g + Signed3(b1 & 7);
        const int bb2 = b + Signed3(b2 & 7);
        if (r2 < 0 || r2 > 31) {
            // T mode: the first colour, and the second one and the second one +- the distance
            int c1[3];
            int c2[3];
            SetColour(c1, Extend4(((b0 >> 3) & 3) << 2 | (b0 & 3)), Extend4(b1 >> 4), Extend4(b1 & 15));
            SetColour(c2, Extend4(b2 >> 4), Extend4(b2 & 15), Extend4(b3 >> 4));
            const int d = kDistances[((b3 >> 2) & 3) << 1 | (b3 & 1)];
            Offset(palette[0][0], c1, 0);
            Offset(palette[0][1], c2, d);
            Offset(palette[0][2], c2, 0);
            Offset(palette[0][3], c2, -d);
            onePalette = true;
        } else if (g2 < 0 || g2 > 31) {
            // H mode: both colours +- the distance, whose low bit is the colours' order
            const int r1 = (b0 >> 3) & 15;
            const int g1 = ((b0 & 7) << 1) | ((b1 >> 4) & 1);
            const int bl1 = (b1 & 8) | ((b1 & 3) << 1) | (b2 >> 7);
            const int rr2 = (b2 >> 3) & 15;
            const int gg2 = ((b2 & 7) << 1) | (b3 >> 7);
            const int bl2 = (b3 >> 3) & 15;
            const int first = (r1 << 8) | (g1 << 4) | bl1;
            const int second = (rr2 << 8) | (gg2 << 4) | bl2;
            const int d = kDistances[(b3 & 4) | ((b3 & 1) << 1) | (first >= second ? 1 : 0)];
            int c1[3];
            int c2[3];
            SetColour(c1, Extend4(r1), Extend4(g1), Extend4(bl1));
            SetColour(c2, Extend4(rr2), Extend4(gg2), Extend4(bl2));
            Offset(palette[0][0], c1, d);
            Offset(palette[0][1], c1, -d);
            Offset(palette[0][2], c2, d);
            Offset(palette[0][3], c2, -d);
            onePalette = true;
        } else if (bb2 < 0 || bb2 > 31) {
            return;    // planar: a gradient, no indices
        } else {
            SetColour(base1, Extend5(r), Extend5(g), Extend5(b));
            SetColour(base2, Extend5(r2), Extend5(g2), Extend5(bb2));
        }
    }
    if (!onePalette) {
        const int *table1 = kModifiers[(b3 >> 5) & 7];
        const int *table2 = kModifiers[(b3 >> 2) & 7];
        for (int i = 0; i < 4; i++) {
            Offset(palette[0][i], base1, table1[i]);
            Offset(palette[1][i], base2, table2[i]);
        }
    }

    // the indices: pixel x * 4 + y's bit in the high (bytes 4-5) and the low (bytes 6-7) planes
    uint32_t high = (static_cast<uint32_t>(block[4]) << 8) | block[5];
    uint32_t low = (static_cast<uint32_t>(block[6]) << 8) | block[7];
    for (int x = 0; x < 4; x++) {
        for (int y = 0; y < 4; y++) {
            const int bit = x * 4 + y;
            const int sub = onePalette ? 0 : (flip ? (y >= 2 ? 1 : 0) : (x >= 2 ? 1 : 0));
            const uint8_t *pixel = bgra + (static_cast<size_t>(y) * rowPixels + static_cast<size_t>(x)) * 4;
            const int source[3] = {pixel[2], pixel[1], pixel[0]};
            const int current = static_cast<int>(((high >> bit) & 1) << 1 | ((low >> bit) & 1));
            int best = current;
            int bestError = -1;
            for (int pass = 0; pass < 5; pass++) {
                // etcpak's index first, so a tie keeps it
                const int index = pass == 0 ? current : pass - 1;
                if (pass > 0 && index == current) {
                    continue;
                }
                const int dr = palette[sub][index][0] - source[0];
                const int dg = palette[sub][index][1] - source[1];
                const int db = palette[sub][index][2] - source[2];
                const int error = 38 * dr * dr + 76 * dg * dg + 14 * db * db;    // etcpak's luma weights
                if (bestError < 0 || error < bestError) {
                    bestError = error;
                    best = index;
                }
            }
            high = (high & ~(1u << bit)) | (static_cast<uint32_t>(best >> 1) << bit);
            low = (low & ~(1u << bit)) | (static_cast<uint32_t>(best & 1) << bit);
        }
    }
    block[4] = static_cast<uint8_t>(high >> 8);
    block[5] = static_cast<uint8_t>(high);
    block[6] = static_cast<uint8_t>(low >> 8);
    block[7] = static_cast<uint8_t>(low);
}

void EncodeEtc2Bgra(const uint8_t *bgra, uint8_t *dst, const int width, const int height, const uint32_t etc2Format) {
    const uint32_t blocks = static_cast<uint32_t>((width / 4) * (height / 4));
    if (blocks == 0) {
        return;
    }
    // (etcpak's width is the rows' stride: the blocks are read 4 rows at a time)
    const bool rgb = etc2Format == OPR06_GL_COMPRESSED_RGB8_ETC2;
    if (rgb) {
        CompressEtc2Rgb(reinterpret_cast<const uint32_t *>(bgra), reinterpret_cast<uint64_t *>(dst), blocks,
                        static_cast<size_t>(width), true);
    } else {
        CompressEtc2Rgba(reinterpret_cast<const uint32_t *>(bgra), reinterpret_cast<uint64_t *>(dst), blocks,
                         static_cast<size_t>(width), true);
    }
    // the blocks in rows of width / 4, each RGB8's 8 bytes or RGBA8's EAC alpha and then its 8 bytes of colour
    const size_t blocksWide = static_cast<size_t>(width / 4);
    const size_t blockBytes = rgb ? 8 : 16;
    const size_t colourOffset = rgb ? 0 : 8;
    for (size_t index = 0; index < blocks; index++) {
        const size_t bx = index % blocksWide;
        const size_t by = index / blocksWide;
        RefineIndices(dst + index * blockBytes + colourOffset,
                      bgra + (by * 4 * static_cast<size_t>(width) + bx * 4) * 4, static_cast<size_t>(width));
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
