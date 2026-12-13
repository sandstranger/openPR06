/*
 * What the GPU takes, in the com.mobilerpgpack.phone build of the renderer module (PREY's OpenGL ES 3.2 tile renderer),
 * asked of the GLES library the context is of (ANGLE's when the launcher turned it on, the system's otherwise), and the
 * driver's identity the shader cache keys on.
 *
 * Textures: every one the engine compresses is ASTC LDR (core in OpenGL ES 3.2; encoded by the app's astc-encoder,
 * AstcTextures). DXT in hardware or not, the DDS files are decoded as the TGA ones are and kept as ASTC in the
 * generated image cache (RenderSystem_init.cpp tells the engine of no DXT and no BPTC then).
 *
 * Plain C++ (no idlib), called from src/renderer/OpenGL/gl_ContextSDL3.cpp, RenderSystem_init.cpp and
 * src/renderer/GLES3/gles3_Programs.cpp.
 */
#ifndef OPR06_GPU_H
#define OPR06_GPU_H

namespace opr06gpu {

// After the GL context is made current (GLimp_Init): the GPU asked, the decision made. A line for the log.
const char *DetectGpu(void);

// The driver's vendor, renderer and version as the context's GLES library gives them (and which library), "" before
// DetectGpu: what the program binaries it makes are good for (the tile renderer's shader cache keys on it)
const char *DriverIdentity(void);

// the GPU decodes ASTC LDR (OpenGL ES 3.2, or GL_KHR_texture_compression_astc_ldr)
bool GpuHasAstc(void);
// the GPU takes DXT1 / DXT5 (for the log: the engine is told of none when ASTC is there)
bool GpuHasDxt(void);

}

#endif
