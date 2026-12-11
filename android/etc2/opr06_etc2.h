/*
 * ETC2 in the com.mobilerpgpack.phone build of the renderer module (PREY's OpenGL ES 3.0 tile renderer):
 *   - what the GPU takes, asked of the GLES library the context is of (ANGLE's when the launcher turned it on, the
 *     system's otherwise), and the driver's identity the shader cache keys on;
 *   - etcpak (NEON on ARM): the encoder of the textures the engine decodes (src/imagetools/BinaryImage.cpp).
 *
 * DXT in hardware: the DDS files go to the GPU as they are. No DXT: the engine decodes them as it does the TGA and
 * the like, and keeps their ETC2 in its generated image cache (DeriveOpts, image_useETC2).
 *
 * Plain C++ (no idlib), called from src/renderer/OpenGL/gl_ContextSDL3.cpp, RenderSystem_init.cpp, Image_load.cpp,
 * src/renderer/GLES3/gles3_Programs.cpp and src/imagetools/BinaryImage.cpp.
 */
#ifndef OPR06_ETC2_H
#define OPR06_ETC2_H

#include <cstddef>
#include <cstdint>

namespace opr06etc2 {

// the ETC2 formats (GL_COMPRESSED_RGB8_ETC2, GL_COMPRESSED_RGBA8_ETC2_EAC), for the callers with no GL headers
enum : uint32_t { ETC2_RGB8 = 0x9274, ETC2_RGBA8_EAC = 0x9278 };

// After the GL context is made current (GLimp_Init): the GPU asked, the decision made. A line for the log.
const char *DetectGpu(void);

// The driver's vendor, renderer and version as the context's GLES library gives them (and which library), "" before
// DetectGpu: what the program binaries it makes are good for (the tile renderer's shader cache keys on it)
const char *DriverIdentity(void);

// the GPU takes ETC2 (with DXT in hardware or not)
bool GpuHasEtc2(void);

// opr06_etc2_encode.cpp (etcpak alone behind it): RGBA rows to the BGRA etcpak reads, in place
void SwapRedBlue(uint8_t *pixels, size_t count);
// width x height (multiples of 4) BGRA pixels to ETC2 blocks of etc2Format: etcpak's, each pixel's index then chosen
// again against the colours the decoder makes (clamped), so pure black and white stay exact
void EncodeEtc2Bgra(const uint8_t *bgra, uint8_t *dst, int width, int height, uint32_t etc2Format);
// the same of RGBA pixels, left as they are (a band of an image idBinaryImage encodes on several threads)
void EncodeEtc2(const uint8_t *rgba, uint8_t *dst, int width, int height, uint32_t etc2Format);

}

#endif
