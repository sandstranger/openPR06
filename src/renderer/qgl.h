// Copyright (C) 2004 Id Software, Inc.
//
/*
** QGL.H
*/

#ifndef __QGL_H__
#define __QGL_H__

// A module with the OpenGL render thread (OpenGL/gl_RenderThread.cpp) and the GL state shadow (GLQueryShadow.h): the
// GL module, and on Android (com.mobilerpgpack.phone) PREY's OpenGL ES 3.0 tile renderer (GLES3/)
#if defined( OPENQ4_RENDERER_GL_MODULE ) || defined( OPR06_GLES3 )
#define OPR06_GL_RENDER_THREAD_MODULE 1
#endif
// A renderer module of the com.mobilerpgpack.phone app on Android, on glad: the GL module on gl4es / NG-GL4ES
// (OPR06_ANDROID_GLAD) or the OpenGL ES 3.0 tile renderer (OPR06_GLES3). Both load glad as soon as a context is
// current, keep ANGLE's program cache, pace frames with Swappy, pick DXT or ETC2 by the GPU (android/etc2) and
// clear / invalidate for tile GPUs. (Every renderer source gets this first: idlib/precompiled.h includes qgl.h.)
#if defined( OPR06_ANDROID_GLAD ) || defined( OPR06_GLES3 )
#define OPR06_ANDROID_RENDERER 1
#endif

#if defined(OPR06_GLES3)
// Android (com.mobilerpgpack.phone): PREY's own OpenGL ES 3.0 tile renderer, the GLES module with the backend of
// GLES3/, on glad (android/glad_gles3) so that ANGLE works too
#include "GLES3/qgl_gles3.h"
#elif defined(OPENQ4_RENDERER_GLES_MODULE)
// The GLES module resolves GL through the Khronos ES headers plus its own
// optional-entry-point table; GLEW's loader is desktop GL only. See
// GLES/qgl_gles.h for why the above-ES-3.0 entry points must stay NULL.
#include "GLES/qgl_gles.h"
#elif defined(OPR06_ANDROID_GLAD)
// Android (com.mobilerpgpack.phone): the GL module draws on gl4es / NG-GL4ES through glad, GLEW's names
// mapped onto it (android/glad/opr06_glew.h)
#include "opr06_glew.h"
#else
#include "../external/glew/glew.h"
#endif

#if defined(_WIN32) || defined(_WINDOWS)
// RAVEN BEGIN
// dluetscher: added some wgl calls to the XENON version, as well as the Windows version
typedef struct tagPIXELFORMATDESCRIPTOR PIXELFORMATDESCRIPTOR, *PPIXELFORMATDESCRIPTOR, FAR *LPPIXELFORMATDESCRIPTOR;
// RAVEN END

extern  int   ( WINAPI * qwglChoosePixelFormat )(HDC, CONST PIXELFORMATDESCRIPTOR * RESTRICT );
extern  int   ( WINAPI * qwglDescribePixelFormat) (HDC, int, UINT, LPPIXELFORMATDESCRIPTOR);
extern  int   ( WINAPI * qwglGetPixelFormat)(HDC);
extern  BOOL  ( WINAPI * qwglSetPixelFormat)(HDC, int, CONST PIXELFORMATDESCRIPTOR * RESTRICT );
extern  BOOL  ( WINAPI * qwglSwapBuffers)(HDC);

// RAVEN BEGIN
// dluetscher: added block of functions from WGL ARB pbuffer and render texture extensions
typedef struct HPBUFFERARB__ *HPBUFFERARB;
extern BOOL  ( WINAPI * qwglBindTexImageARB)(HPBUFFERARB, int);
extern BOOL	 ( WINAPI * qwglChoosePixelFormatARB)(HDC hdc, const int * RESTRICT piAttribIList, const FLOAT * RESTRICT pfAttribFList, UINT nMaxFormats, int * RESTRICT piFormats, UINT * RESTRICT nNumFormats);
extern HPBUFFERARB ( WINAPI * qwglCreatePbufferARB)(HDC hDC, int iPixelFormat, int iWidth, int iHeight, const int * RESTRICT piAttribList);
extern BOOL  ( WINAPI * qwglDestroyPbufferARB)(HPBUFFERARB);
extern HDC	 ( WINAPI * qwglGetPbufferDCARB)(HPBUFFERARB);
extern int	 ( WINAPI * qwglReleasePbufferDCARB)(HPBUFFERARB, HDC);
extern BOOL  ( WINAPI * qwglReleaseTexImageARB)(HPBUFFERARB, int);
extern BOOL  ( WINAPI * qwglSetPbufferAttribARB)(HPBUFFERARB, const int * RESTRICT );
// RAVEN END

extern BOOL  ( WINAPI * qwglCopyContext)(HGLRC, HGLRC, UINT);
extern HGLRC ( WINAPI * qwglCreateContext)(HDC);
extern HGLRC ( WINAPI * qwglCreateLayerContext)(HDC, int);
extern BOOL  ( WINAPI * qwglDeleteContext)(HGLRC);
extern HGLRC ( WINAPI * qwglGetCurrentContext)(VOID);
extern HDC   ( WINAPI * qwglGetCurrentDC)(VOID);
extern PROC  ( WINAPI * qwglGetProcAddress)(LPCSTR);
extern BOOL  ( WINAPI * qwglMakeCurrent)(HDC, HGLRC);
extern BOOL  ( WINAPI * qwglShareLists)(HGLRC, HGLRC);

extern BOOL  ( WINAPI * qwglUseFontBitmaps)(HDC, DWORD, DWORD, DWORD);

extern BOOL  ( WINAPI * qwglUseFontOutlines)(HDC, DWORD, DWORD, DWORD, FLOAT,
                                           FLOAT, int, LPGLYPHMETRICSFLOAT);

extern BOOL ( WINAPI * qwglDescribeLayerPlane)(HDC, int, int, UINT,
                                            LPLAYERPLANEDESCRIPTOR);
extern int  ( WINAPI * qwglSetLayerPaletteEntries)(HDC, int, int, int,
                                                CONST COLORREF * RESTRICT );
extern int  ( WINAPI * qwglGetLayerPaletteEntries)(HDC, int, int, int,
                                                COLORREF * RESTRICT );
extern BOOL ( WINAPI * qwglRealizeLayerPalette)(HDC, int, BOOL);
extern BOOL ( WINAPI * qwglSwapLayerBuffers)(HDC, UINT);
#endif

// OpenGL state the renderer set is answered without the driver (OpenGL module only)
#include "GLQueryShadow.h"

#endif
