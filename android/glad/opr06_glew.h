/*
 * opr06_glew.h -- GLEW's API on glad, for the Android OpenGL renderer module (OPR06_ANDROID_GLAD,
 * src/renderer/qgl.h).
 *
 * The module draws on gl4es (OpenGL ES 2.0) or NG-GL4ES (OpenGL ES 3.x), the launcher's choice, through glad: GL 2.1
 * and every extension, the GL 1.x entry points included, resolved by glewInit (opr06_glew.c) through
 * SDL_GL_GetProcAddress, i.e. from the GL library the launcher gives SDL. The GLEW names the renderer uses map
 * onto glad's (opr06_glew_names.h, generated): GLEW_<extension> is GLAD_GL_<extension>, the versions past 2.1 are
 * never there, so the renderer's GL 3+ paths stay off.
 */
#ifndef OPR06_GLEW_H
#define OPR06_GLEW_H

#include "glad.h"
#include "opr06_glew_names.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GLEW_OK 0
#define GLEW_NO_ERROR 0
#define GLEW_ERROR_NO_GL_VERSION 1
extern GLboolean glewExperimental;
GLenum glewInit(void);
const GLubyte *glewGetErrorString(GLenum error);
GLboolean glewIsSupported(const char *name);

/*
 * src/renderer/GLQueryShadow.h wraps these GL 1.1 calls in function-like macros of the same name and calls the real
 * ones as (glEnable)(cap): with GLEW they are the GL library's exported functions; glad's are object-like macros,
 * which the wrappers would replace. Real functions here, on glad's pointers.
 */
#undef glEnable
#undef glDisable
#undef glIsEnabled
#undef glScissor
#undef glViewport
#undef glClearColor
#undef glPushAttrib
#undef glPopAttrib
#undef glGetIntegerv
#undef glGetFloatv
#undef glGetBooleanv
#undef glGetError
static inline void glEnable(GLenum cap) { glad_glEnable(cap); }
static inline void glDisable(GLenum cap) { glad_glDisable(cap); }
static inline GLboolean glIsEnabled(GLenum cap) { return glad_glIsEnabled(cap); }
static inline void glScissor(GLint x, GLint y, GLsizei width, GLsizei height) { glad_glScissor(x, y, width, height); }
static inline void glViewport(GLint x, GLint y, GLsizei width, GLsizei height) { glad_glViewport(x, y, width, height); }
static inline void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { glad_glClearColor(r, g, b, a); }
static inline void glPushAttrib(GLbitfield mask) { glad_glPushAttrib(mask); }
static inline void glPopAttrib(void) { glad_glPopAttrib(); }
static inline void glGetIntegerv(GLenum pname, GLint *data) { glad_glGetIntegerv(pname, data); }
static inline void glGetFloatv(GLenum pname, GLfloat *data) { glad_glGetFloatv(pname, data); }
static inline void glGetBooleanv(GLenum pname, GLboolean *data) { glad_glGetBooleanv(pname, data); }
static inline GLenum glGetError(void) { return glad_glGetError(); }

/*
 * GL 3.x names the renderer's newer paths use (behind GLEW_VERSION_3_x checks, which are 0 here): the enums, and the
 * entry points as pointers glewInit looks up (NULL where the GL library has none).
 */
#ifndef GL_RGBA32F
#define GL_RGBA32F 0x8814
#endif
#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif
#ifndef GL_MAJOR_VERSION
#define GL_MAJOR_VERSION 0x821B
#endif
#ifndef GL_MINOR_VERSION
#define GL_MINOR_VERSION 0x821C
#endif
#ifndef GL_NUM_EXTENSIONS
#define GL_NUM_EXTENSIONS 0x821D
#endif
#ifndef GL_CONTEXT_FLAGS
#define GL_CONTEXT_FLAGS 0x821E
#endif
#ifndef GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT
#define GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT 0x00000001
#endif
#ifndef GL_CONTEXT_PROFILE_MASK
#define GL_CONTEXT_PROFILE_MASK 0x9126
#endif
#ifndef GL_CONTEXT_CORE_PROFILE_BIT
#define GL_CONTEXT_CORE_PROFILE_BIT 0x00000001
#endif
#ifndef GL_CONTEXT_COMPATIBILITY_PROFILE_BIT
#define GL_CONTEXT_COMPATIBILITY_PROFILE_BIT 0x00000002
#endif
#ifndef GL_UNSIGNED_INT_VEC4
#define GL_UNSIGNED_INT_VEC4 0x8DC8
#endif
#ifndef GL_FRAMEBUFFER_INCOMPLETE_LAYER_TARGETS
#define GL_FRAMEBUFFER_INCOMPLETE_LAYER_TARGETS 0x8DA8
#endif

typedef const GLubyte *(APIENTRYP PFNOPR06GLGETSTRINGIPROC)(GLenum name, GLuint index);
typedef void (APIENTRYP PFNOPR06GLFRAMEBUFFERTEXTUREPROC)(GLenum target, GLenum attachment, GLuint texture, GLint level);
typedef void (APIENTRYP PFNOPR06GLUNIFORM1UIPROC)(GLint location, GLuint v0);
typedef void (APIENTRYP PFNOPR06GLUNIFORM4UIPROC)(GLint location, GLuint v0, GLuint v1, GLuint v2, GLuint v3);
extern PFNOPR06GLGETSTRINGIPROC opr06_glGetStringi;
extern PFNOPR06GLFRAMEBUFFERTEXTUREPROC opr06_glFramebufferTexture;
extern PFNOPR06GLUNIFORM1UIPROC opr06_glUniform1ui;
extern PFNOPR06GLUNIFORM4UIPROC opr06_glUniform4ui;
#define glGetStringi opr06_glGetStringi
#define glFramebufferTexture opr06_glFramebufferTexture
#define glUniform1ui opr06_glUniform1ui
#define glUniform4ui opr06_glUniform4ui

/*
 * Tile GPUs (the com.mobilerpgpack.phone build): no glFinish and no glFlush from the engine. A tile GPU ends the
 * render pass for either -- every attachment written back to memory and loaded again after it -- and glFinish
 * waits for the whole pipeline on top. Nothing here needs them: eglSwapBuffers and eglMakeCurrent flush what they
 * need, the GPU frees what the engine deletes only once it is done with it, and the diagnostics that time GPU work
 * with them (r_finish, r_glSerializeDraws, r_shadowMapGpuSyncTimings) mean nothing on a phone.
 */
#undef glFinish
#define glFinish() ((void)0)
#undef glFlush
#define glFlush() ((void)0)

#ifdef __cplusplus
}
#endif

#endif /* OPR06_GLEW_H */
