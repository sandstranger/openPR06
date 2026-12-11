/*
 * The ARB programs of the Android OpenGL renderer module (OPR06_ANDROID_GLAD) on GLSL ES of their own.
 *
 * The renderer's ARB2 backend draws with ARB vertex and fragment programs; gl4es and NG-GL4ES translate those to GLSL
 * themselves, through a generic ARB converter and then their GLSL conversions (NG-GL4ES: glslang, and a version
 * fix-up that left ESSL 1.00 built-ins in ESSL 3.00 code). Here the glad pointers of the ARB program entry points (and
 * of the draws, enables and queries that touch them) are replaced, after each glad load (glewInit):
 *   - glProgramStringARB parses the program (opr06_arb_glsl.h); one it translates is kept here, gl4es never sees it;
 *   - a draw with a vertex and a fragment program of ours enabled, and no GLSL program of the renderer in use, links
 *     the pair's GLSL (once, then from the caches) and draws with it as a GLSL program of gl4es (gl4es fills its
 *     matrices and attributes, which it does for any GLSL program); the env and local parameters it reads are
 *     uploaded only when they changed since its last draw;
 *   - every other draw is gl4es' as before: the renderer's GLSL programs, the fixed function, a lone vertex or
 *     fragment program, or a program this does not translate (whose text gl4es is then given);
 *   - the fixed function's alpha test is a variant of the fragment GLSL (ES has no alpha test, gl4es would wrap the
 *     shader in one of its own).
 *
 * The caches (opr06BlobCache::Shaders(), in SDL_GetAndroidCachePath()/openpr06_shaders): the GLSL of every program
 * and variant, and, where gl4es takes program binaries (GL_OES_get_program_binary; core in ES 3), the driver's binary
 * of every linked pair, on disk and in a RAM LRU.
 *
 * All of it on the thread that has the GL context (the render thread, r_glRenderThread).
 */
#ifndef OPR06_ARB_SHIM_H
#define OPR06_ARB_SHIM_H

#ifdef __cplusplus
extern "C" {
#endif

// glewInit's last step (android/glad/opr06_glew.c), with the context current: the entry points replaced if Configure
// turned this on. Every glad load puts gl4es' pointers back, so every load calls it.
void opr06arb_Install(void);

#ifdef __cplusplus
}

namespace opr06arb {

// Before a context's glewInit (GLimp_Init): on or off (r_arbGlsl), GLSL ES 3.00 (NG-GL4ES's OpenGL ES 3 context) or
// 1.00 (gl4es), and mediump floats for the fragment programs that ask for ARB_precision_hint_fastest
// (r_arbGlslFastPrecision).
void Configure(bool enabled, bool es3, bool fastPrecision);

// GLimp_Shutdown: the context and its objects are gone (nothing is deleted through GL), the cache's writer stopped.
void Shutdown(void);

// a line for the console: on or off, the dialect, program binaries
const char *Describe(void);

}  // namespace opr06arb
#endif

#endif
