// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	OpenGL ES dispatch of the GLES3 backend, declared by qgl_gles3.h. Follows
	upstream's GLES/gles_GLStubs.cpp, on glad:

	1. glewInit (the GL module's dispatch point, called by the context code
	   and RenderSystem_init.cpp alike) loads glad from the GLES library SDL
	   opened -- the driver's or ANGLE's -- and resolves the optional entry
	   points from the context's version: everything above ES 3.0 stays NULL
	   unless the context has it, which keeps the front end's `!= NULL`
	   fallbacks on ES-capable paths.
	2. ES shims for desktop calls with an ES equivalent of another name or
	   signature (glClearDepth, glDepthRange, glDrawBuffer).
	3. No-op fixed-function entry points, so the mixed front-end translation
	   units (debug drawing behind r_show* cvars) link.

===============================================================================
*/

#ifdef OPR06_GLES3

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "qgl_gles3.h"

#include <SDL3/SDL_video.h>

/*
===============================================================================

	Optional entry points, NULL until resolved.

===============================================================================
*/

PFN_glBindVertexBuffer				glBindVertexBuffer = NULL;
PFN_glVertexAttribFormat			glVertexAttribFormat = NULL;
PFN_glVertexAttribBinding			glVertexAttribBinding = NULL;
PFN_glVertexBindingDivisor			glVertexBindingDivisor = NULL;
PFN_glDispatchCompute				glDispatchCompute = NULL;
PFN_glMemoryBarrier					glMemoryBarrier = NULL;
PFN_glGetProgramResourceIndex		glGetProgramResourceIndex = NULL;
PFN_glMultiDrawElementsIndirect		glMultiDrawElementsIndirect = NULL;
PFN_glBindBuffersBase				glBindBuffersBase = NULL;
PFN_glBindSamplers					glBindSamplers = NULL;
PFN_glBindTextures					glBindTextures = NULL;
PFN_glBufferStorage					glBufferStorage = NULL;
PFN_glBindTextureUnit				glBindTextureUnit = NULL;
PFN_glBindMultiTextureEXT			glBindMultiTextureEXT = NULL;
PFN_glCreateBuffers					glCreateBuffers = NULL;
PFN_glCreateFramebuffers			glCreateFramebuffers = NULL;
PFN_glCreateSamplers				glCreateSamplers = NULL;
PFN_glCreateTextures				glCreateTextures = NULL;
PFN_glNamedBufferData				glNamedBufferData = NULL;
PFN_glNamedBufferSubData			glNamedBufferSubData = NULL;
PFN_glNamedFramebufferDrawBuffer	glNamedFramebufferDrawBuffer = NULL;
PFN_glNamedFramebufferDrawBuffers	glNamedFramebufferDrawBuffers = NULL;
PFN_glNamedFramebufferReadBuffer	glNamedFramebufferReadBuffer = NULL;
PFN_glNamedFramebufferTexture		glNamedFramebufferTexture = NULL;
PFN_glFramebufferTexture			glFramebufferTexture = NULL;
PFN_glCheckNamedFramebufferStatus	glCheckNamedFramebufferStatus = NULL;
PFN_glTextureParameteri				glTextureParameteri = NULL;
PFN_glTextureStorage2D				glTextureStorage2D = NULL;
PFN_glTextureStorage2DMultisample	glTextureStorage2DMultisample = NULL;
PFN_glTexImage2DMultisample			glTexImage2DMultisample = NULL;
PFN_glGetBufferSubData				glGetBufferSubData = NULL;
PFN_glGetQueryObjectiv				glGetQueryObjectiv = NULL;
PFN_glGetQueryObjectui64v			glGetQueryObjectui64v = NULL;
PFN_glQueryCounter					glQueryCounter = NULL;

typedef void ( GL_APIENTRY *PFN_GLES3_GetTexLevelParameteriv )( GLenum target, GLint level, GLenum pname, GLint *params );
static PFN_GLES3_GetTexLevelParameteriv gles3_getTexLevelParameteriv = NULL;

static void *GLES3_LookupEntryPoint( const char *name ) {
	return reinterpret_cast<void *>( SDL_GL_GetProcAddress( name ) );
}

/*
====================
GLES3_ResolveOptionalEntryPoints

Driver exports are not capability evidence: every pointer is reset on each
context, from that context's version and extension list (glad's GLAD_GL_*).
====================
*/
static void GLES3_ResolveOptionalEntryPoints( void ) {
	GLint major = 0;
	GLint minor = 0;
	glGetIntegerv( GL_MAJOR_VERSION, &major );
	glGetIntegerv( GL_MINOR_VERSION, &minor );
	const bool es31 = major > 3 || ( major == 3 && minor >= 1 );

#define GLES3_RESOLVE( supported, type, fn, symbol ) \
	fn = ( supported ) ? ( type )GLES3_LookupEntryPoint( symbol ) : NULL;

	GLES3_RESOLVE( es31, PFN_glBindVertexBuffer, glBindVertexBuffer, "glBindVertexBuffer" )
	GLES3_RESOLVE( es31, PFN_glVertexAttribFormat, glVertexAttribFormat, "glVertexAttribFormat" )
	GLES3_RESOLVE( es31, PFN_glVertexAttribBinding, glVertexAttribBinding, "glVertexAttribBinding" )
	GLES3_RESOLVE( es31, PFN_glVertexBindingDivisor, glVertexBindingDivisor, "glVertexBindingDivisor" )
	GLES3_RESOLVE( es31, PFN_glDispatchCompute, glDispatchCompute, "glDispatchCompute" )
	GLES3_RESOLVE( es31, PFN_glMemoryBarrier, glMemoryBarrier, "glMemoryBarrier" )
	GLES3_RESOLVE( es31, PFN_glGetProgramResourceIndex, glGetProgramResourceIndex, "glGetProgramResourceIndex" )
	GLES3_RESOLVE( es31, PFN_GLES3_GetTexLevelParameteriv, gles3_getTexLevelParameteriv, "glGetTexLevelParameteriv" )
	GLES3_RESOLVE( GLAD_GL_EXT_buffer_storage, PFN_glBufferStorage, glBufferStorage, "glBufferStorageEXT" )
	GLES3_RESOLVE( GLAD_GL_EXT_multi_draw_indirect, PFN_glMultiDrawElementsIndirect, glMultiDrawElementsIndirect,
		"glMultiDrawElementsIndirectEXT" )
	GLES3_RESOLVE( GLAD_GL_EXT_disjoint_timer_query, PFN_glGetQueryObjectiv, glGetQueryObjectiv, "glGetQueryObjectivEXT" )
	GLES3_RESOLVE( GLAD_GL_EXT_disjoint_timer_query, PFN_glGetQueryObjectui64v, glGetQueryObjectui64v,
		"glGetQueryObjectui64vEXT" )
	GLES3_RESOLVE( GLAD_GL_EXT_disjoint_timer_query, PFN_glQueryCounter, glQueryCounter, "glQueryCounterEXT" )

#undef GLES3_RESOLVE

	// DSA, multi-bind, desktop multisample allocation and glGetBufferSubData have no ES equivalent: NULL
}

/*
===============================================================================

	GLEW initialisation shim: the context code calls it as soon as a context
	is current (the renderer reads glGetString right after), RenderSystem_init
	again later. Each call loads glad and the optional pointers for the
	current context.

===============================================================================
*/

GLboolean glewExperimental = GL_FALSE;

GLenum glewInit( void ) {
	if ( !gladLoadGLES2Loader( reinterpret_cast<GLADloadproc>( SDL_GL_GetProcAddress ) ) ) {
		return 1;
	}
	if ( !GLAD_GL_ES_VERSION_3_0 ) {
		// GLES 2.0 is not a target of this renderer
		return 1;
	}
	GLES3_ResolveOptionalEntryPoints();
	return GLEW_OK;
}

const GLubyte *glewGetErrorString( GLenum error ) {
	return reinterpret_cast<const GLubyte *>( error == GLEW_OK ? "no error"
		: "glad could not load OpenGL ES 3.0 from the GLES library SDL opened" );
}

/*
===============================================================================

	ES shims.

===============================================================================
*/

void GLES_ClearDepth( GLclampd depth ) {
	glClearDepthf( static_cast<GLfloat>( depth ) );
}

void GLES_DepthRange( GLclampd zNear, GLclampd zFar ) {
	glDepthRangef( static_cast<GLfloat>( zNear ), static_cast<GLfloat>( zFar ) );
}

void GLES_GetTexLevelParameteriv( GLenum target, GLint level, GLenum pname, GLint *params ) {
	if ( gles3_getTexLevelParameteriv != NULL ) {
		gles3_getTexLevelParameteriv( target, level, pname, params );
	} else if ( params != NULL ) {
		// ES 3.0 has no texture level queries: the caller's own record of the image answers
		*params = 0;
	}
}

void GLES_DrawBuffer( GLenum buffer ) {
	// glDrawBuffers takes GL_NONE / GL_BACK for the window and GL_COLOR_ATTACHMENTi for a framebuffer
	const GLenum buffers[1] = { buffer };
	glDrawBuffers( 1, buffers );
}

/*
===============================================================================

	ARB object-model calls with no ES mapping (the desktop GLSL bring-up path,
	which never runs here).

===============================================================================
*/

void GL_APIENTRY glDeleteObjectARB( GLhandleARB obj ) {
	( void )obj;
}

void *GL_APIENTRY glMapBufferARB( GLenum target, GLenum access ) {
	( void )target;
	( void )access;
	return NULL;
}

/*
===============================================================================

	Fixed-function no-ops: debug and portal visualisation of mixed front-end
	translation units, behind r_show* cvars. The backend draws its debug
	geometry itself.

===============================================================================
*/

void GL_APIENTRY glBegin( GLenum mode ) { ( void )mode; }
void GL_APIENTRY glEnd( void ) { }
void GL_APIENTRY glMatrixMode( GLenum mode ) { ( void )mode; }
void GL_APIENTRY glPushMatrix( void ) { }
void GL_APIENTRY glPopMatrix( void ) { }
void GL_APIENTRY glLoadIdentity( void ) { }
void GL_APIENTRY glEnableClientState( GLenum array ) { ( void )array; }
void GL_APIENTRY glShadeModel( GLenum mode ) { ( void )mode; }
void GL_APIENTRY glTexEnvi( GLenum target, GLenum pname, GLint param ) { ( void )target; ( void )pname; ( void )param; }
void GL_APIENTRY glTexGenf( GLenum coord, GLenum pname, GLfloat param ) { ( void )coord; ( void )pname; ( void )param; }
void GL_APIENTRY glAlphaFunc( GLenum func, GLclampf ref ) { ( void )func; ( void )ref; }
void GL_APIENTRY glClientActiveTextureARB( GLenum texture ) { ( void )texture; }
void GL_APIENTRY glPolygonMode( GLenum face, GLenum mode ) { ( void )face; ( void )mode; }
void GL_APIENTRY glColor3f( GLfloat r, GLfloat g, GLfloat b ) { ( void )r; ( void )g; ( void )b; }
void GL_APIENTRY glColor4f( GLfloat r, GLfloat g, GLfloat b, GLfloat a ) { ( void )r; ( void )g; ( void )b; ( void )a; }
void GL_APIENTRY glVertex3f( GLfloat x, GLfloat y, GLfloat z ) { ( void )x; ( void )y; ( void )z; }
void GL_APIENTRY glVertex3fv( const GLfloat *v ) { ( void )v; }
void GL_APIENTRY glTexCoord2f( GLfloat s, GLfloat t ) { ( void )s; ( void )t; }
void GL_APIENTRY glLoadMatrixf( const GLfloat *m ) { ( void )m; }
void GL_APIENTRY glDisableClientState( GLenum array ) { ( void )array; }
// (the names in parentheses: GLQueryShadow.h has function-like macros of them)
void GL_APIENTRY ( glPushAttrib )( GLbitfield mask ) { ( void )mask; }
void GL_APIENTRY ( glPopAttrib )( void ) { }
void GL_APIENTRY glOrtho( GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f ) {
	( void )l; ( void )r; ( void )b; ( void )t; ( void )n; ( void )f;
}

/*
===============================================================================

	ARB assembly, ATI and legacy EXT entry points: NULL for good, see
	qgl_gles3.h (the front end's probes must answer "absent").

===============================================================================
*/

PFN_glLegacyVoid	glProgramStringARB = NULL;
PFN_glLegacyVoid	glBindProgramARB = NULL;
PFN_glLegacyVoid	glProgramEnvParameter4fvARB = NULL;
PFN_glLegacyVoid	glProgramLocalParameter4fvARB = NULL;
PFN_glLegacyVoid	glMultiTexCoord2fARB = NULL;
PFN_glLegacyVoid	glGetInfoLogARB = NULL;
PFN_glLegacyVoid	glGetObjectParameterivARB = NULL;
PFN_glLegacyVoid	glColorTableEXT = NULL;
PFN_glLegacyVoid	glActiveStencilFaceEXT = NULL;
PFN_glLegacyVoid	glStencilFuncSeparateATI = NULL;
PFN_glLegacyVoid	glStencilOpSeparateATI = NULL;
PFN_glLegacyVoid	glGenFragmentShadersATI = NULL;
PFN_glLegacyVoid	glBindFragmentShaderATI = NULL;
PFN_glLegacyVoid	glDeleteFragmentShaderATI = NULL;
PFN_glLegacyVoid	glBeginFragmentShaderATI = NULL;
PFN_glLegacyVoid	glEndFragmentShaderATI = NULL;
PFN_glLegacyVoid	glPassTexCoordATI = NULL;
PFN_glLegacyVoid	glSampleMapATI = NULL;
PFN_glLegacyVoid	glSetFragmentShaderConstantATI = NULL;
PFN_glLegacyVoid	glColorFragmentOp1ATI = NULL;
PFN_glLegacyVoid	glColorFragmentOp2ATI = NULL;
PFN_glLegacyVoid	glColorFragmentOp3ATI = NULL;
PFN_glLegacyVoid	glAlphaFragmentOp1ATI = NULL;
PFN_glLegacyVoid	glAlphaFragmentOp2ATI = NULL;
PFN_glLegacyVoid	glAlphaFragmentOp3ATI = NULL;

#endif /* OPR06_GLES3 */
