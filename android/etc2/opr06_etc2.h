/*
 * DXT to ETC2 for the GPUs without S3TC, in the com.mobilerpgpack.phone build of the OpenGL renderer module (ported
 * from the app's Doom 3 BFG port, Classic-RBDOOM-3-BFG/neo/renderer/OpenGL/Image_GL.cpp): every DXT level the game
 * uploads is decoded and encoded again as ETC2 with etcpak (NEON on ARM), kept in the RAM and disk caches
 * (opr06_texture_cache.h) so a level is encoded once.
 *
 * Whether to: the GPU's own support, asked of the GLES library gl4es drives (ANGLE's when the launcher turned it on,
 * the system's otherwise), as gl4es reports S3TC whatever the GPU does:
 *   - DXT in hardware (GL_EXT_texture_compression_s3tc, GL_NV_texture_compression_s3tc, or DXT1 and DXT5 under
 *     their own names, ANGLE's included): DXT always, straight to the GPU;
 *   - no DXT, ETC2 there: transcoded. ETC2 is core in OpenGL ES 3.0, so always with NG-GL4ES (the launcher's GLES 3);
 *     with gl4es (GLES 2) when the context has it (an ES 3 context, or the OES ETC2 extensions, or ANGLE's);
 *   - neither: DXT, gl4es decodes it itself.
 *
 * The textures the game decodes itself (TGA and the like) are encoded as ETC2 where the GPU has it, DXT in hardware
 * or not, by the engine's own path (DeriveOpts, image_useETC2, the generated image cache): its encoder is etcpak
 * here too (EncodeEtc2, from src/imagetools/BinaryImage.cpp).
 *
 * Plain C++ (no idlib), called from src/renderer/OpenGL/gl_Image.cpp, gl_ContextSDL3.cpp, RenderSystem_init.cpp
 * and src/imagetools/BinaryImage.cpp.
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

// The driver's vendor, renderer and version as the GLES library gl4es drives gives them (and which library), "" before
// DetectGpu: what the program binaries it makes are good for (android/arbglsl's cache keys on it)
const char *DriverIdentity(void);

// DXT uploads are transcoded to ETC2
bool TranscodeDxt(void);

// the GPU takes ETC2 (with DXT in hardware or not)
bool GpuHasEtc2(void);

// The ETC2 of a DXT texture: RGB8 where the alpha is not read (the specular maps, the images whose alpha is their
// green channel), RGBA8 EAC otherwise (DXT1's one bit alpha included)
uint32_t FormatForDxt(bool alphaUnused);

// The bytes of an ETC2 level (whole 4x4 blocks)
size_t LevelSize(uint32_t etc2Format, int width, int height);

// Fills paddedWidth x paddedHeight RGBA pixels (the level's DXT blocks decoded, rows of whole blocks)
typedef void (*DecodeFn)(void *context, uint8_t *rgba, int paddedWidth, int paddedHeight);

// The ETC2 of one DXT level of width x height: from the RAM cache, the disk cache, or decoded and encoded now.
// Valid until the next call on this thread.
const uint8_t *Transcode(const void *dxt, size_t dxtSize, int width, int height, uint32_t etc2Format,
                         DecodeFn decode, void *decodeContext, size_t *outSize);

// opr06_etc2_encode.cpp (etcpak alone behind it): RGBA rows to the BGRA etcpak reads, in place
void SwapRedBlue(uint8_t *pixels, size_t count);
// width x height (multiples of 4) BGRA pixels to ETC2 blocks of etc2Format
void EncodeEtc2Bgra(const uint8_t *bgra, uint8_t *dst, int width, int height, uint32_t etc2Format);
// the same of RGBA pixels, left as they are (a band of an image idBinaryImage encodes on several threads)
void EncodeEtc2(const uint8_t *rgba, uint8_t *dst, int width, int height, uint32_t etc2Format);

// The cache's writer done and stopped, its RAM copies freed (GLimp_Shutdown: the module may be unloaded after it)
void Shutdown(void);

}

#endif
