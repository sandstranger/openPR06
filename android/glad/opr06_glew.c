/*
 * GLEW's entry points the OpenGL renderer module calls (src/renderer/RenderSystem_init.cpp), on glad
 * (opr06_glew.h). C, not C++: the module's C++ sources get idlib's precompiled.h, which takes the C string functions
 * away. The context is current when glewInit runs: glad takes GL 2.1 and the extensions the context lists from
 * SDL_GL_GetProcAddress, which answers from the GL library the launcher gave SDL (gl4es or NG-GL4ES).
 */
#include "opr06_glew.h"
#include "opr06_arb_shim.h"

#include <SDL3/SDL.h>
#include <string.h>

GLboolean glewExperimental = GL_FALSE;

PFNOPR06GLGETSTRINGIPROC opr06_glGetStringi = NULL;
PFNOPR06GLFRAMEBUFFERTEXTUREPROC opr06_glFramebufferTexture = NULL;
PFNOPR06GLUNIFORM1UIPROC opr06_glUniform1ui = NULL;
PFNOPR06GLUNIFORM4UIPROC opr06_glUniform4ui = NULL;

GLenum glewInit(void) {
    if (!gladLoadGLLoader((GLADloadproc)SDL_GL_GetProcAddress)) {
        return GLEW_ERROR_NO_GL_VERSION;
    }
    opr06_glGetStringi = (PFNOPR06GLGETSTRINGIPROC)SDL_GL_GetProcAddress("glGetStringi");
    opr06_glFramebufferTexture = (PFNOPR06GLFRAMEBUFFERTEXTUREPROC)SDL_GL_GetProcAddress("glFramebufferTexture");
    opr06_glUniform1ui = (PFNOPR06GLUNIFORM1UIPROC)SDL_GL_GetProcAddress("glUniform1ui");
    opr06_glUniform4ui = (PFNOPR06GLUNIFORM4UIPROC)SDL_GL_GetProcAddress("glUniform4ui");
    /* gl4es and NG-GL4ES export glInvalidateFramebuffer (they name the attachments of the framebuffer they draw
       the window into themselves, and hand it to the GPU) without listing GL_ARB_invalidate_subdata, which glad
       loads it under */
    if (glad_glInvalidateFramebuffer == NULL) {
        glad_glInvalidateFramebuffer =
            (PFNGLINVALIDATEFRAMEBUFFERPROC)SDL_GL_GetProcAddress("glInvalidateFramebuffer");
    }
    /* the ARB programs on GLSL of their own (android/arbglsl): its pointers in front of gl4es' again, after every
       load */
    opr06arb_Install();
    return GLEW_OK;
}

const GLubyte *glewGetErrorString(GLenum error) {
    return (const GLubyte *)(error == GLEW_OK ? "No error" : "glad could not load OpenGL 2.1 from the GL library");
}

GLboolean glewIsSupported(const char *name) {
    /* only extension names reach this ("GL_ARB_..."): the context's extension string */
    if (name == NULL || strncmp(name, "GL_", 3) != 0 || glad_glGetString == NULL) {
        return GL_FALSE;
    }
    const char *extensions = (const char *)glad_glGetString(GL_EXTENSIONS);
    const size_t length = strlen(name);
    for (const char *at = extensions; at != NULL && (at = strstr(at, name)) != NULL; at += length) {
        if ((at == extensions || at[-1] == ' ') && (at[length] == ' ' || at[length] == '\0')) {
            return GL_TRUE;
        }
    }
    return GL_FALSE;
}
