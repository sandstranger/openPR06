// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	Geometry of the GLES3 backend: one vertex array object on OpenGL ES 3.2's
	vertex attrib binding and base vertex draws. A layout's attribute formats
	are set once when the layout changes (idDrawVert, the shadow volumes'
	xyzw, the debug tools' stream vertices); its buffer is one
	glBindVertexBuffer, kept at the buffer's phase (offset modulo stride) so
	that every surface of a buffer is drawn with its first vertex as the base
	vertex and no GL call between them. The instances' model rows have a
	binding of their own, divisor 1, set up once.

	ES reads client memory arrays only with vertex array object 0, so the
	backend draws from buffers alone: what the vertex cache still keeps in
	CPU memory (a cache without buffers, CPU indexes) goes through a stream
	of the backend's own. Written the way the BFG port found right on Mali:
	appended with glMapBufferRange( WRITE | UNSYNCHRONIZED ) into storage no
	earlier draw of it reads, orphaned with glBufferData( NULL ) when full,
	never GL_MAP_INVALIDATE_BUFFER_BIT.

	Ranges of one index buffer (the merged world's) go in one draw:
	glMultiDrawElementsIndirectEXT where the driver lists
	GL_EXT_multi_draw_indirect, gives its entry point and draws its test
	right when the context is made (R_GLES3_TestMultiDrawIndirect: a native
	driver or ANGLE may list it and still draw it wrong), the commands
	through a stream of their own; else glMultiDrawElementsEXT
	(EXT_multi_draw_arrays) at base vertex 0; else a draw a range.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"

#include <unordered_map>
#include "../GLStateCache.h"
#include "../RendererUpload.h"
// (VertexCache.h comes with tr_local.h)

#if defined( _MD5R_SUPPORT ) || defined( Q4SDK_MD5R )
bool R_CreatePackedSurfaceFrameCaches( srfTriangles_t *tri, bool needsLighting, bool createIndexCache );
#endif

enum gles3VertexLayout_t {
	GLES3_LAYOUT_NONE,
	GLES3_LAYOUT_DRAWVERT,		// idDrawVert: every attribute
	GLES3_LAYOUT_SHADOW,		// shadowCache_t: the position, xyzw
	GLES3_LAYOUT_STREAM			// gles3StreamVert_t: position, coordinates, colour (the debug tools)
};

// the vertex buffer bindings of the array object
enum {
	GLES3_BINDING_VERTS = 0,	// the layout's vertices
	GLES3_BINDING_TEXCOORD,		// a texgen's own coordinates (RB_GLES3_BindTexCoordStream)
	GLES3_BINDING_COLOR,		// a decal's stage colours (RB_GLES3_BindDecalColors)
	GLES3_BINDING_INSTANCE		// the instances' model rows, divisor 1
};

static const GLsizei GLES3_INSTANCE_STRIDE = 12 * sizeof( float );	// three vec4 rows an instance

static GLuint	gles3Vao = 0;

// what the array object holds
static struct {
	gles3VertexLayout_t	layout;				// the attributes' formats
	GLuint				vbo;				// GLES3_BINDING_VERTS's buffer,
	uintptr_t			offset;				// its offset (the phase, but for an override's exact binding)
	GLsizei				stride;				// and stride
	GLint				baseVertex;			// every draw's base vertex: the bound vertices' first past the offset
	bool				texCoordOverridden;
	bool				colorOverridden;
} gles3Bound;

/*
===============================================================================

	The backend's own stream

===============================================================================
*/
static const int GLES3_STREAM_BYTES = 2 * 1024 * 1024;

struct gles3Stream_t {
	GLenum	target;
	GLuint	buffer;
	int		used;
	// GL_EXT_buffer_storage (R_GLES3_StreamPersistent): the buffer mapped for good, GLES3_STREAM_FRAMES segments of
	// 'segment' bytes, the frame 'frame' writing into its own
	byte *	mapped;
	int		segment;
	int		frame;
};

// the vertices, the indexes, the multi draws' indirect commands, the light instances' lights, GPU skinning's joint
// palettes (R_GLES3_StreamStorage)
static gles3Stream_t gles3Streams[5] = { { GL_ARRAY_BUFFER, 0, 0, NULL, 0, -1 }, { GL_ELEMENT_ARRAY_BUFFER, 0, 0, NULL, 0, -1 },
	{ GL_DRAW_INDIRECT_BUFFER, 0, 0, NULL, 0, -1 }, { GL_UNIFORM_BUFFER, 0, 0, NULL, 0, -1 }, { GL_SHADER_STORAGE_BUFFER, 0, 0, NULL, 0, -1 } };
static const int GLES3_NUM_STREAMS = 5;
static int gles3StorageAlignment = 256;	// GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, asked once a context (R_GLES3_StreamsSetup)
static GLuint gles3BoundIndirect = 0;	// what GL_DRAW_INDIRECT_BUFFER names (R_GLES3_BindStream)
static bool gles3IndexRebind = false;	// ANGLE: the index buffer bound again after a multi draw (RB_GLES3_DrawIndexRanges)

static void R_GLES3_BindStream( const gles3Stream_t &stream ) {
	if ( stream.target == GL_ARRAY_BUFFER ) {
		idVertexCache::BindArrayBuffer( stream.buffer );
	} else if ( stream.target == GL_ELEMENT_ARRAY_BUFFER ) {
		idVertexCache::BindIndexBuffer( stream.buffer );
	} else if ( stream.target == GL_DRAW_INDIRECT_BUFFER ) {
		// the multi draws' alone (the test leaves it unbound): bound again only for another buffer
		if ( gles3BoundIndirect != stream.buffer ) {
			glBindBuffer( stream.target, stream.buffer );
			gles3BoundIndirect = stream.buffer;
		}
	} else {
		glBindBuffer( stream.target, stream.buffer );
	}
}

/*
====================
The streams on GL_EXT_buffer_storage

Each stream one buffer mapped for good: GLES3_STREAM_FRAMES segments, a frame's writes going into its own (a memcpy and
one glFlushMappedBufferRange of what it wrote: the user's rule for GLES uploads, as RendererUpload's frame stream - mapped
for good on every driver, ANGLE included, flushed explicitly, never coherent memory). The segment moves on with the
swap, however many command streams a frame has. For a tile GPU nothing here touches a render pass or waits: the frame's
fence is made right after its swap, where no pass is open (R_GLES3_StreamsPresented), and is asked once, before the
first pass of the frame that comes back to its segment (R_GLES3_StreamsBeginFrame), with no timeout and no
GL_SYNC_FLUSH_COMMANDS_BIT. Signalled, as after GLES3_STREAM_FRAMES swaps it is: the segment is free. Not signalled: the
streams this frame writes move into fresh buffers, the GPU reads the old ones on. A map and an unmap a write were ~2300 pairs
of a frame's 7500 GL calls with rain outside the roadhouse (stand), the render thread's time under ANGLE. A frame that
fills its segment moves the stream into a buffer of twice the segment (the old one deleted: the GL keeps it for the
draws that read it).
====================
*/
static idCVar r_gles3PersistentStreams( "r_gles3PersistentStreams", "1", CVAR_RENDERER | CVAR_BOOL,
	"the GLES3 backend's own streams (batch indexes, multi draw commands, instance rows, CPU-side vertices) persistently "
	"mapped on GL_EXT_buffer_storage, a write flushed explicitly; 0: a map and an unmap a write (from the next context)" );
static bool		gles3StreamsPersistent = false;
static int		gles3StreamFrame = 0;				// the frames presented that wrote (R_GLES3_StreamsPresented)
static bool		gles3StreamFrameWrote = false;
static bool		gles3StreamFrameAsked = false;		// this frame's segment asked for (R_GLES3_StreamsBeginFrame)
static bool		gles3StreamFrameBusy = false;		// the GPU may still read it: this frame writes into fresh buffers
static GLsync	gles3StreamFences[GLES3_STREAM_FRAMES];

static void R_GLES3_StreamsSetup( void ) {
	for ( int i = 0; i < GLES3_STREAM_FRAMES; i++ ) {
		gles3StreamFences[i] = NULL;
	}
	gles3StreamFrame = 0;
	gles3StreamFrameWrote = gles3StreamFrameAsked = gles3StreamFrameBusy = false;
	gles3StreamsPersistent = r_gles3PersistentStreams.GetBool() && GLAD_GL_EXT_buffer_storage && glBufferStorage != NULL
		&& glMapBufferRange != NULL && glFlushMappedBufferRange != NULL && glFenceSync != NULL && glClientWaitSync != NULL
		&& glDeleteSync != NULL;
	common->Printf( "GLES3: the backend's streams %s\n", gles3StreamsPersistent
		? "persistently mapped, a write flushed explicitly (glFlushMappedBufferRange)" : "mapped and unmapped a write" );
	GLint alignment = 0;
	glGetIntegerv( GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &alignment );
	gles3StorageAlignment = 16;
	while ( gles3StorageAlignment < alignment ) {
		gles3StorageAlignment *= 2;	// (a power of two for R_GLES3_Stream's offsets)
	}
}

// R_ExecuteBackEndCommands' start, before any pass: whether the GPU is done with this frame's segment, asked once a frame.
// No wait and no flush: a segment still read is left to the GPU
void R_GLES3_StreamsBeginFrame( void ) {
	if ( !gles3StreamsPersistent || gles3StreamFrameAsked ) {
		return;
	}
	gles3StreamFrameAsked = true;
	gles3StreamFrameBusy = false;
	GLsync &fence = gles3StreamFences[gles3StreamFrame % GLES3_STREAM_FRAMES];
	if ( fence == NULL ) {
		return;
	}
	const GLenum status = glClientWaitSync( fence, 0, 0 );
	gles3StreamFrameBusy = status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED;
	glDeleteSync( fence );
	fence = NULL;
}

// right after the swap, no pass open: the fence of the segment the frame wrote, the next frame's segment from here on
void R_GLES3_StreamsPresented( void ) {
	if ( !gles3StreamsPersistent ) {
		return;
	}
	if ( gles3StreamFrameWrote ) {
		GLsync &fence = gles3StreamFences[gles3StreamFrame % GLES3_STREAM_FRAMES];
		if ( fence != NULL ) {
			glDeleteSync( fence );
		}
		fence = glFenceSync( GL_SYNC_GPU_COMMANDS_COMPLETE, 0 );
		gles3StreamFrame++;
	}
	gles3StreamFrameWrote = false;
	gles3StreamFrameAsked = false;
}

static void R_GLES3_BindStream( const gles3Stream_t &stream );

// the stream in a fresh buffer of GLES3_STREAM_FRAMES segments of 'segment' bytes, mapped
static bool R_GLES3_StreamAllocate( gles3Stream_t &stream, int segment ) {
	if ( stream.buffer != 0 ) {
		glDeleteBuffers( 1, &stream.buffer );
		stream.buffer = 0;
	}
	stream.mapped = NULL;
	// (the binding caches may name the deleted buffer, and a new one may get its name)
	memset( &gles3Bound, 0, sizeof( gles3Bound ) );
	idVertexCache::InvalidateBufferBindings();
	gles3BoundIndirect = 0;
	glGenBuffers( 1, &stream.buffer );
	R_GLES3_BindStream( stream );
	stream.mapped = R_GLES3_PersistentStorage( stream.target, static_cast<GLsizeiptr>( segment ) * GLES3_STREAM_FRAMES );
	if ( stream.mapped == NULL ) {
		glDeleteBuffers( 1, &stream.buffer );
		stream.buffer = 0;
		idVertexCache::InvalidateBufferBindings();
		return false;
	}
	stream.segment = segment;
	stream.used = 0;
	return true;
}

// storage of bytes on the buffer bound to target, mapped for good for explicitly flushed writes; NULL if refused
byte *R_GLES3_PersistentStorage( GLenum target, GLsizeiptr bytes ) {
	glBufferStorage( target, bytes, NULL, GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT );
	if ( glGetError() != GL_NO_ERROR ) {
		return NULL;
	}
	return static_cast<byte *>( glMapBufferRange( target, 0, bytes, GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_FLUSH_EXPLICIT_BIT ) );
}

bool R_GLES3_PersistentStreams( void ) {
	return gles3StreamsPersistent;
}

// the segment of the frame being drawn, the frame marked as writing (fenced after its swap); frameId: the frame's number,
// another for the next frame that writes; busy: the GPU may still read that segment of a buffer made before this frame,
// the frame's first write wants a new buffer
int R_GLES3_StreamSlot( int &frameId, bool &busy ) {
	R_GLES3_StreamsBeginFrame();	// (asked already, but for a write outside the command streams)
	gles3StreamFrameWrote = true;
	frameId = gles3StreamFrame;
	busy = gles3StreamFrameBusy;
	return gles3StreamFrame % GLES3_STREAM_FRAMES;
}

static int R_GLES3_StreamPersistent( gles3Stream_t &stream, const void *data, int bytes, int alignment, int reserve ) {
	int frameId = 0;
	bool busy = false;
	const int slot = R_GLES3_StreamSlot( frameId, busy );
	if ( stream.frame != frameId ) {
		stream.frame = frameId;
		stream.used = 0;
		if ( busy && stream.buffer != 0 && !R_GLES3_StreamAllocate( stream, stream.segment ) ) {
			return -1;
		}
	}
	if ( stream.buffer == 0 && !R_GLES3_StreamAllocate( stream, GLES3_STREAM_BYTES ) ) {
		return -1;
	}
	int offset = ( stream.used + alignment - 1 ) & ~( alignment - 1 );
	if ( offset + reserve > stream.segment ) {
		// this frame filled its segment: twice the segment (from the next frame on every segment is the new buffer's)
		int segment = stream.segment * 2;
		while ( segment < reserve ) {
			segment *= 2;
		}
		if ( !R_GLES3_StreamAllocate( stream, segment ) ) {
			return -1;
		}
		common->Printf( "GLES3: a backend stream grew to %d KB a frame\n", segment / 1024 );
		offset = 0;
	}
	R_GLES3_BindStream( stream );
	const int at = slot * stream.segment + offset;
	memcpy( stream.mapped + at, data, bytes );
	glFlushMappedBufferRange( stream.target, at, bytes );
	stream.used = offset + reserve;
	return at;
}

// The data in the stream of its target, bound there; its offset, -1 if it does not fit
// (reserve: the bytes it takes, when they are more; alignment a power of two)
static int R_GLES3_Stream( gles3Stream_t &stream, const void *data, int bytes, int alignment = 16, int reserve = 0 ) {
	reserve = Max( reserve, bytes );
	if ( bytes <= 0 || reserve > GLES3_STREAM_BYTES ) {
		return -1;
	}
	if ( gles3StreamsPersistent ) {
		return R_GLES3_StreamPersistent( stream, data, bytes, alignment, reserve );
	}
	R_GLES3_BindStream( stream );
	const int offset = ( stream.used + alignment - 1 ) & ~( alignment - 1 );
	if ( stream.buffer == 0 || offset + reserve > GLES3_STREAM_BYTES ) {
		if ( stream.buffer == 0 ) {
			glGenBuffers( 1, &stream.buffer );
			R_GLES3_BindStream( stream );
		}
		// fresh storage: the draws of the old one keep it until they are done
		glBufferData( stream.target, GLES3_STREAM_BYTES, NULL, GL_STREAM_DRAW );
		stream.used = 0;
		return R_GLES3_Stream( stream, data, bytes, alignment, reserve );
	}
	void *mapped = glMapBufferRange( stream.target, offset, bytes, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT );
	if ( mapped == NULL ) {
		glBufferSubData( stream.target, offset, bytes, data );
	} else {
		memcpy( mapped, data, bytes );
		glUnmapBuffer( stream.target );
	}
	stream.used = offset + reserve;
	return offset;
}

/*
====================
R_GLES3_StreamStorage

GPU skinning's joint palettes of a frame (GpuSkinningGL.cpp's R_GpuSkinningGL_RunQueued), bound by the caller with
glBindBufferRange at the offset: in the stream of GL_SHADER_STORAGE_BUFFER as the backend's other writes (mapped for
good, flushed explicitly, its frame's segment fenced), not a glBufferData of the palettes every frame. The buffer and
the offset; -1 if they do not fit.
====================
*/
int R_GLES3_StreamStorage( const void *data, int bytes, GLuint &buffer ) {
	const int offset = R_GLES3_Stream( gles3Streams[4], data, bytes, gles3StorageAlignment );
	buffer = gles3Streams[4].buffer;
	return offset;
}

// The instance attribute arrays (GLES3_ATTRIB_INSTANCE0 on) enabled so far: an instanced draw enables those it reads
// and they stay so. Only the instanced variants declare attributes there (ATTR_INSTANCE*), no other program reads them,
// so no draw reads rows of a stream since reused. Enabled and disabled around every instanced draw they were ~450 of a
// frame's 3083 GL calls (stand, 2026-12-17). The array object's state: R_GLES3_Geometry_Init forgets it.
static int gles3InstanceAttribs = 0;

static void R_GLES3_InstanceAttribs( int vec4s ) {
	for ( ; gles3InstanceAttribs < vec4s; gles3InstanceAttribs++ ) {
		glEnableVertexAttribArray( GLES3_ATTRIB_INSTANCE0 + gles3InstanceAttribs );
	}
}

/*
===============================================================================

	Attributes

===============================================================================
*/
/*
===============================================================================

	GL_EXT_multi_draw_indirect

===============================================================================
*/
static idCVar r_gles3MultiDrawIndirect( "r_gles3MultiDrawIndirect", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: ranges of one index buffer in one glMultiDrawElementsIndirectEXT where the driver has "
	"GL_EXT_multi_draw_indirect and it drew its test right when the context was made" );

static bool gles3MultiDrawIndirect = false;	// the driver has it and it passed the test (this context)
static bool gles3BaseInstances = false;		// and GL_EXT_base_instance, with its own test

bool RB_GLES3_MultiDrawIndirect( void ) {
	return gles3MultiDrawIndirect && r_gles3MultiDrawIndirect.GetBool();
}

bool RB_GLES3_MultiDrawBaseInstances( void ) {
	return gles3BaseInstances && RB_GLES3_MultiDrawIndirect();
}

// several ranges of an index buffer in one draw (RB_GLES3_DrawIndexRanges): indirect, or EXT_multi_draw_arrays
bool RB_GLES3_MultiDrawRanges( void ) {
	return RB_GLES3_MultiDrawIndirect() || ( GLAD_GL_EXT_multi_draw_arrays && glMultiDrawElementsEXT != NULL );
}

// the extension in the context's own list (glGetStringi), word for word
static bool R_GLES3_ContextListsExtension( const char *name ) {
	GLint count = 0;
	glGetIntegerv( GL_NUM_EXTENSIONS, &count );
	for ( GLint i = 0; i < count; i++ ) {
		const char *extension = reinterpret_cast<const char *>( glGetStringi( GL_EXTENSIONS, static_cast<GLuint>( i ) ) );
		if ( extension != NULL && idStr::Cmp( extension, name ) == 0 ) {
			return true;
		}
	}
	return false;
}

static GLuint R_GLES3_TestShader( GLenum type, const char *source ) {
	GLuint shader = glCreateShader( type );
	glShaderSource( shader, 1, &source, NULL );
	glCompileShader( shader );
	GLint compiled = GL_FALSE;
	glGetShaderiv( shader, GL_COMPILE_STATUS, &compiled );
	if ( compiled != GL_TRUE ) {
		glDeleteShader( shader );
		return 0;
	}
	return shader;
}

/*
====================
R_GLES3_RunMultiDrawIndirectTest

Three commands of one glMultiDrawElementsIndirectEXT into a 6 x 1 target:
quads over columns 0, 2 and 4, the first from the start of the indexes, the
second from its own (firstIndex 6), the third from the first's indexes with
base vertex 8. Columns 0, 2, 4 white and 1, 3, 5 black, no GL error: NULL;
else what went wrong. Its objects are its own, made and deleted here.

baseInstances: the colour is an instance's (an attribute with divisor 1:
black, red, green, red, blue, white), the first command's base instance 1, the
second's 2 with two instances (green, then red over it), the third's 4: the
columns red, red, blue. A driver that ignores the base instance draws them
from black on.
====================
*/
static const char *R_GLES3_RunMultiDrawIndirectTest( bool baseInstances ) {
	static char failure[128];
	static const int WIDTH = 6;
	static const char *const vsSource = "#version 320 es\nlayout(location = 0) in vec4 a_position;\nlayout(location = 1) in vec4 a_color;\n"
		"flat out mediump vec4 v_color;\nvoid main() { gl_Position = a_position; v_color = a_color; }\n";
	static const char *const fsSource = "#version 320 es\nprecision mediump float;\nflat in mediump vec4 v_color;\n"
		"layout(location = 0) out vec4 fragColor;\nvoid main() { fragColor = v_color; }\n";

	const GLuint vs = R_GLES3_TestShader( GL_VERTEX_SHADER, vsSource );
	const GLuint fs = R_GLES3_TestShader( GL_FRAGMENT_SHADER, fsSource );
	GLuint program = 0;
	if ( vs != 0 && fs != 0 ) {
		program = glCreateProgram();
		glAttachShader( program, vs );
		glAttachShader( program, fs );
		glLinkProgram( program );
		GLint linked = GL_FALSE;
		glGetProgramiv( program, GL_LINK_STATUS, &linked );
		if ( linked != GL_TRUE ) {
			glDeleteProgram( program );
			program = 0;
		}
	}
	if ( vs != 0 ) {
		glDeleteShader( vs );
	}
	if ( fs != 0 ) {
		glDeleteShader( fs );
	}
	if ( program == 0 ) {
		return "its test program did not build";
	}

	float verts[12][4];
	static const int columns[3] = { 0, 2, 4 };
	for ( int q = 0; q < 3; q++ ) {
		const float x0 = -1.0f + columns[q] * ( 2.0f / WIDTH );
		const float x1 = x0 + 2.0f / WIDTH;
		const float corners[4][2] = { { x0, -1.0f }, { x1, -1.0f }, { x1, 1.0f }, { x0, 1.0f } };
		for ( int c = 0; c < 4; c++ ) {
			verts[q * 4 + c][0] = corners[c][0];
			verts[q * 4 + c][1] = corners[c][1];
			verts[q * 4 + c][2] = 0.0f;
			verts[q * 4 + c][3] = 1.0f;
		}
	}
	static const glIndex_t indexes[18] = { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7, 0, 1, 2, 0, 2, 3 };
	static const gles3DrawCommand_t plainCommands[3] = { { 6, 1, 0, 0, 0 }, { 6, 1, 6, 0, 0 }, { 6, 1, 12, 8, 0 } };
	static const gles3DrawCommand_t instanceCommands[3] = { { 6, 1, 0, 0, 1 }, { 6, 2, 6, 0, 2 }, { 6, 1, 12, 8, 4 } };
	static const float colors[6][4] = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f, 1.0f },
		{ 1.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } };

	GLuint vao = 0;
	GLuint buffers[4] = { 0, 0, 0, 0 };
	GLuint renderbuffer = 0;
	GLuint framebuffer = 0;
	glGenVertexArrays( 1, &vao );
	glBindVertexArray( vao );
	glGenBuffers( 4, buffers );
	glBindBuffer( GL_ARRAY_BUFFER, buffers[0] );
	glBufferData( GL_ARRAY_BUFFER, sizeof( verts ), verts, GL_STATIC_DRAW );
	glVertexAttribPointer( 0, 4, GL_FLOAT, GL_FALSE, 0, NULL );
	glEnableVertexAttribArray( 0 );
	if ( baseInstances ) {
		glBindBuffer( GL_ARRAY_BUFFER, buffers[3] );
		glBufferData( GL_ARRAY_BUFFER, sizeof( colors ), colors, GL_STATIC_DRAW );
		glVertexAttribPointer( 1, 4, GL_FLOAT, GL_FALSE, 0, NULL );
		glVertexAttribDivisor( 1, 1 );
		glEnableVertexAttribArray( 1 );
	} else {
		glVertexAttrib4f( 1, 1.0f, 1.0f, 1.0f, 1.0f );
	}
	glBindBuffer( GL_ELEMENT_ARRAY_BUFFER, buffers[1] );
	glBufferData( GL_ELEMENT_ARRAY_BUFFER, sizeof( indexes ), indexes, GL_STATIC_DRAW );
	glBindBuffer( GL_DRAW_INDIRECT_BUFFER, buffers[2] );
	glBufferData( GL_DRAW_INDIRECT_BUFFER, sizeof( plainCommands ), baseInstances ? instanceCommands : plainCommands, GL_STATIC_DRAW );
	glGenRenderbuffers( 1, &renderbuffer );
	glBindRenderbuffer( GL_RENDERBUFFER, renderbuffer );
	glRenderbufferStorage( GL_RENDERBUFFER, GL_RGBA8, WIDTH, 1 );
	glGenFramebuffers( 1, &framebuffer );
	glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
	glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer );

	const char *result = NULL;
	if ( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
		result = "its test target was incomplete";
	} else {
		glViewport( 0, 0, WIDTH, 1 );
		glDisable( GL_SCISSOR_TEST );
		glDisable( GL_DEPTH_TEST );
		glDisable( GL_STENCIL_TEST );
		glDisable( GL_BLEND );
		glDisable( GL_CULL_FACE );
		glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		glClearColor( 0.0f, 0.0f, 0.0f, 1.0f );
		glClear( GL_COLOR_BUFFER_BIT );
		glUseProgram( program );
		for ( int i = 0; i < 32 && glGetError() != GL_NO_ERROR; i++ ) {
		}
		glMultiDrawElementsIndirectEXT( GL_TRIANGLES, GL_INDEX_TYPE, NULL, 3, sizeof( gles3DrawCommand_t ) );
		const GLenum error = glGetError();
		byte pixels[WIDTH * 4];
		memset( pixels, 0x7f, sizeof( pixels ) );
		glReadPixels( 0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels );
		if ( error != GL_NO_ERROR ) {
			idStr::snPrintf( failure, sizeof( failure ), "its test draw raised GL error 0x%04x", error );
			result = failure;
		} else {
			static const int instanceWanted[WIDTH][3] = { { 255, 0, 0 }, { 0, 0, 0 }, { 255, 0, 0 }, { 0, 0, 0 }, { 0, 0, 255 }, { 0, 0, 0 } };
			for ( int x = 0; x < WIDTH && result == NULL; x++ ) {
				for ( int c = 0; c < 3; c++ ) {
					const int wanted = baseInstances ? instanceWanted[x][c] : ( x & 1 ) == 0 ? 255 : 0;
					if ( abs( pixels[x * 4 + c] - wanted ) > 16 ) {
						idStr::snPrintf( failure, sizeof( failure ), "its test drew column %d wrong (%d %d %d)", x,
							pixels[x * 4 + 0], pixels[x * 4 + 1], pixels[x * 4 + 2] );
						result = failure;
						break;
					}
				}
			}
		}
	}

	glUseProgram( 0 );
	glBindFramebuffer( GL_FRAMEBUFFER, 0 );
	glDeleteFramebuffers( 1, &framebuffer );
	glBindRenderbuffer( GL_RENDERBUFFER, 0 );
	glDeleteRenderbuffers( 1, &renderbuffer );
	glBindBuffer( GL_DRAW_INDIRECT_BUFFER, 0 );
	glBindBuffer( GL_ARRAY_BUFFER, 0 );
	glBindVertexArray( 0 );
	glDeleteVertexArrays( 1, &vao );
	glDeleteBuffers( 4, buffers );
	glDeleteProgram( program );
	return result;
}

/*
====================
R_GLES3_TestMultiDrawIndirect

With the context: whether the backend draws ranges with
glMultiDrawElementsIndirectEXT. The flag and the pointer glad gives say
little - a driver, or ANGLE over a Vulkan device, may list the extension
and draw it wrong (the BFG port turned its batching off on a Snapdragon 8+
Gen 1 for that) - so it has to be in the context's own list, ES 3.1 or more
(ES draws indirect only there), its entry point loaded, and a test of
three commands drawn right; then, the same way, whether its commands' base
instances draw their own instances (GL_EXT_base_instance: the batches of
different geometry, gles3_GeometryPool.cpp). The state the test touched is
the caches' to set again.
====================
*/
static void R_GLES3_TestMultiDrawIndirect( void ) {
	gles3MultiDrawIndirect = false;
	gles3BaseInstances = false;
	gles3BoundIndirect = 0;		// (the test leaves the indirect binding at 0)
	gles3IndexRebind = glConfig.renderer_string != NULL && idStr::FindText( glConfig.renderer_string, "ANGLE", false ) != -1;
	const char *failure = NULL;
	if ( !GLAD_GL_ES_VERSION_3_1 ) {
		failure = "the context is below OpenGL ES 3.1";
	} else if ( !R_GLES3_ContextListsExtension( "GL_EXT_multi_draw_indirect" ) ) {
		failure = "not listed by the driver";
	} else if ( !GLAD_GL_EXT_multi_draw_indirect || glMultiDrawElementsIndirectEXT == NULL ) {
		failure = "listed, but glMultiDrawElementsIndirectEXT did not load";
	} else {
		failure = R_GLES3_RunMultiDrawIndirectTest( false );
		gles3MultiDrawIndirect = failure == NULL;
		if ( gles3MultiDrawIndirect ) {
			const char *baseFailure = !GLAD_GL_EXT_base_instance || !R_GLES3_ContextListsExtension( "GL_EXT_base_instance" )
				? "not listed by the driver" : R_GLES3_RunMultiDrawIndirectTest( true );
			gles3BaseInstances = baseFailure == NULL;
			common->Printf( "GLES3: GL_EXT_base_instance %s%s\n", gles3BaseInstances ? "used" : "not used: ",
				baseFailure != NULL ? baseFailure : "" );
		}
		// the test's binds went past the caches: the array object, the buffers, the program, the state bits
		if ( gles3Vao != 0 ) {
			glBindVertexArray( gles3Vao );
		}
		idVertexCache::InvalidateBufferBindings();
		R_GLStateCache().InvalidateAll( "GLES3 multi draw indirect test" );
		backEnd.glState.forceGlState = true;
		backEnd.glState.faceCulling = -1;
	}
	common->Printf( "GLES3: GL_EXT_multi_draw_indirect %s%s\n", gles3MultiDrawIndirect ? "used" : "not used: ",
		failure != NULL ? failure : "" );
}

void R_GLES3_Geometry_Init( void ) {
	if ( gles3Vao == 0 ) {
		glGenVertexArrays( 1, &gles3Vao );
	}
	glBindVertexArray( gles3Vao );
	memset( &gles3Bound, 0, sizeof( gles3Bound ) );
	for ( int i = 0; i < GLES3_NUM_ATTRIBS; i++ ) {
		glDisableVertexAttribArray( i );
	}
	gles3InstanceAttribs = 0;
	// the instances' rows (the model's three, and what a program reads past them: the point shadow casters' light and
	// tile): their formats, binding and divisor are the array object's for good
	for ( int i = 0; i < GLES3_INSTANCE_VEC4S; i++ ) {
		glVertexAttribFormat( GLES3_ATTRIB_INSTANCE0 + i, 4, GL_FLOAT, GL_FALSE, static_cast<GLuint>( i * 4 * sizeof( float ) ) );
		glVertexAttribBinding( GLES3_ATTRIB_INSTANCE0 + i, GLES3_BINDING_INSTANCE );
	}
	glVertexBindingDivisor( GLES3_BINDING_INSTANCE, 1 );
	// a buffer the element binding of the array object may still name from before
	idVertexCache::InvalidateBufferBindings();

	R_GLES3_StreamsSetup();
	R_GLES3_TestMultiDrawIndirect();
}

void R_GLES3_Geometry_Shutdown( void ) {
	// the context is gone with its objects
	gles3Vao = 0;
	for ( int i = 0; i < GLES3_NUM_STREAMS; i++ ) {
		gles3Streams[i].buffer = 0;
		gles3Streams[i].used = 0;
		gles3Streams[i].mapped = NULL;
		gles3Streams[i].segment = 0;
		gles3Streams[i].frame = -1;
	}
	for ( int i = 0; i < GLES3_STREAM_FRAMES; i++ ) {
		gles3StreamFences[i] = NULL;	// (with the context)
	}
	gles3StreamsPersistent = false;
	memset( &gles3Bound, 0, sizeof( gles3Bound ) );
	gles3MultiDrawIndirect = false;
	gles3BaseInstances = false;
}

void RB_GLES3_InvalidateGeometryState( void ) {
	memset( &gles3Bound, 0, sizeof( gles3Bound ) );
	if ( gles3Vao != 0 ) {
		glBindVertexArray( gles3Vao );
	}
	idVertexCache::InvalidateBufferBindings();
}

// an attribute of the layout's vertices: its format, read from the vertices' binding
static void RB_GLES3_VertexAttribute( int attrib, GLint size, GLenum type, GLboolean normalized, size_t offset ) {
	glVertexAttribFormat( attrib, size, type, normalized, static_cast<GLuint>( offset ) );
	glVertexAttribBinding( attrib, GLES3_BINDING_VERTS );
}

// the attributes a layout reads, enabled, and the others disabled; the overrides go with a change
static void RB_GLES3_SetLayout( gles3VertexLayout_t layout ) {
	if ( gles3Bound.layout == layout ) {
		if ( gles3Bound.texCoordOverridden ) {
			RB_GLES3_RestoreTexCoordStream();
		}
		if ( gles3Bound.colorOverridden ) {
			RB_GLES3_RestoreColorStream();
		}
		return;
	}
	switch ( layout ) {
		case GLES3_LAYOUT_DRAWVERT:
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_POSITION, 3, GL_FLOAT, GL_FALSE, DRAWVERT_XYZ_OFFSET );
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_TEXCOORD, 2, GL_FLOAT, GL_FALSE, offsetof( idDrawVert, st ) );
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_NORMAL, 3, GL_FLOAT, GL_FALSE, DRAWVERT_NORMAL_OFFSET );
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_TANGENT0, 3, GL_FLOAT, GL_FALSE, DRAWVERT_TANGENT0_OFFSET );
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_TANGENT1, 3, GL_FLOAT, GL_FALSE, DRAWVERT_TANGENT1_OFFSET );
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, DRAWVERT_COLOR_OFFSET );
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_COLOR2, 4, GL_UNSIGNED_BYTE, GL_TRUE, DRAWVERT_COLOR2_OFFSET );
			for ( int i = GLES3_ATTRIB_POSITION; i <= GLES3_ATTRIB_COLOR2; i++ ) {
				glEnableVertexAttribArray( i );
			}
			break;
		case GLES3_LAYOUT_SHADOW:
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_POSITION, 4, GL_FLOAT, GL_FALSE, 0 );
			glEnableVertexAttribArray( GLES3_ATTRIB_POSITION );
			for ( int i = GLES3_ATTRIB_TEXCOORD; i <= GLES3_ATTRIB_COLOR2; i++ ) {
				glDisableVertexAttribArray( i );
			}
			break;
		case GLES3_LAYOUT_STREAM:
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_POSITION, 3, GL_FLOAT, GL_FALSE, offsetof( gles3StreamVert_t, xyz ) );
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_TEXCOORD, 2, GL_FLOAT, GL_FALSE, offsetof( gles3StreamVert_t, st ) );
			RB_GLES3_VertexAttribute( GLES3_ATTRIB_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof( gles3StreamVert_t, color ) );
			glEnableVertexAttribArray( GLES3_ATTRIB_POSITION );
			glEnableVertexAttribArray( GLES3_ATTRIB_TEXCOORD );
			glEnableVertexAttribArray( GLES3_ATTRIB_COLOR );
			glDisableVertexAttribArray( GLES3_ATTRIB_NORMAL );
			glDisableVertexAttribArray( GLES3_ATTRIB_TANGENT0 );
			glDisableVertexAttribArray( GLES3_ATTRIB_TANGENT1 );
			glDisableVertexAttribArray( GLES3_ATTRIB_COLOR2 );
			break;
		default:
			break;
	}
	gles3Bound.layout = layout;
	gles3Bound.texCoordOverridden = false;
	gles3Bound.colorOverridden = false;
}

// The vertices of buffer vbo from byte offset on, stride bytes each, in a layout. The binding stays on the buffer's
// phase (the offset modulo the stride: the vertex cache's surfaces share a handful) and each draw starts at the
// surface's first vertex as its base vertex, so going from surface to surface of a buffer costs no GL call at all --
// it was seven glVertexAttribPointer a draw, the render thread's largest cost under ANGLE.
static void RB_GLES3_BindVerts( gles3VertexLayout_t layout, GLuint vbo, uintptr_t offset, GLsizei stride ) {
	RB_GLES3_SetLayout( layout );
	const uintptr_t phase = offset % static_cast<uintptr_t>( stride );
	if ( gles3Bound.vbo != vbo || gles3Bound.offset != phase || gles3Bound.stride != stride ) {
		glBindVertexBuffer( GLES3_BINDING_VERTS, vbo, static_cast<GLintptr>( phase ), stride );
		gles3Bound.vbo = vbo;
		gles3Bound.offset = phase;
		gles3Bound.stride = stride;
	}
	gles3Bound.baseVertex = static_cast<GLint>( offset / static_cast<uintptr_t>( stride ) );
}

// An override (a buffer of the surface's own coordinates or colours, read from its first element) takes vertex 0 as
// the surface's first: the vertices bound where they start, base vertex 0
static void RB_GLES3_BindVertsExactly( void ) {
	if ( gles3Bound.baseVertex == 0 ) {
		return;
	}
	const uintptr_t offset = gles3Bound.offset + static_cast<uintptr_t>( gles3Bound.baseVertex ) * gles3Bound.stride;
	glBindVertexBuffer( GLES3_BINDING_VERTS, gles3Bound.vbo, static_cast<GLintptr>( offset ), gles3Bound.stride );
	gles3Bound.offset = offset;
	gles3Bound.baseVertex = 0;
}

bool RB_GLES3_BindDrawVerts( const srfTriangles_t *tri, bool needsLighting ) {
	if ( tri == NULL || tri->numIndexes <= 0 ) {
		return false;
	}
#if defined( _MD5R_SUPPORT ) || defined( Q4SDK_MD5R )
	if ( tri->primBatchMesh != NULL ) {
		srfTriangles_t *mutableTri = const_cast<srfTriangles_t *>( tri );
		if ( mutableTri->ambientCache == NULL || ( mutableTri->indexCache == NULL && tri->numIndexes > 0 ) ) {
			if ( !R_CreatePackedSurfaceFrameCaches( mutableTri, needsLighting, true ) ) {
				return false;
			}
		}
	}
#else
	( void )needsLighting;
#endif
	// Packed surface cache creation above may append CPU data after the frame-start
	// upload. Publish it as one batch before the geometry is consumed.
	R_RendererUpload_FlushFrameWrites();
	vertCache_t *cache = tri->ambientCache;
	if ( cache == NULL ) {
		if ( tri->verts == NULL || tri->numVerts <= 0 ) {
			return false;
		}
		// no cache at all: the verts through the stream
		const int offset = R_GLES3_Stream( gles3Streams[0], tri->verts, tri->numVerts * sizeof( idDrawVert ) );
		if ( offset < 0 ) {
			return false;
		}
		RB_GLES3_BindVerts( GLES3_LAYOUT_DRAWVERT, gles3Streams[0].buffer, static_cast<uintptr_t>( offset ), sizeof( idDrawVert ) );
		return true;
	}
	if ( cache->vbo == 0 ) {
		const int offset = R_GLES3_Stream( gles3Streams[0], vertexCache.Position( cache ), tri->numVerts * sizeof( idDrawVert ) );
		if ( offset < 0 ) {
			return false;
		}
		RB_GLES3_BindVerts( GLES3_LAYOUT_DRAWVERT, gles3Streams[0].buffer, static_cast<uintptr_t>( offset ), sizeof( idDrawVert ) );
		return true;
	}
	const uintptr_t offset = reinterpret_cast<uintptr_t>( vertexCache.Position( cache ) );
	RB_GLES3_BindVerts( GLES3_LAYOUT_DRAWVERT, cache->vbo, offset, sizeof( idDrawVert ) );
	return true;
}

void RB_GLES3_BindTexCoordStream( vertCache_t *cache, int components ) {
	if ( cache == NULL ) {
		return;
	}
	R_RendererUpload_FlushFrameWrites();
	GLuint vbo = cache->vbo;
	uintptr_t offset = 0;
	if ( vbo == 0 ) {
		const int streamed = R_GLES3_Stream( gles3Streams[0], vertexCache.Position( cache ), cache->size );
		if ( streamed < 0 ) {
			return;
		}
		vbo = gles3Streams[0].buffer;
		offset = static_cast<uintptr_t>( streamed );
	} else {
		offset = reinterpret_cast<uintptr_t>( vertexCache.Position( cache ) );
	}
	RB_GLES3_BindVertsExactly();
	glVertexAttribFormat( GLES3_ATTRIB_TEXCOORD, components, GL_FLOAT, GL_FALSE, 0 );
	glVertexAttribBinding( GLES3_ATTRIB_TEXCOORD, GLES3_BINDING_TEXCOORD );
	glBindVertexBuffer( GLES3_BINDING_TEXCOORD, vbo, static_cast<GLintptr>( offset ), components * static_cast<GLsizei>( sizeof( float ) ) );
	gles3Bound.texCoordOverridden = true;
}

void RB_GLES3_RestoreTexCoordStream( void ) {
	if ( gles3Bound.texCoordOverridden && gles3Bound.layout == GLES3_LAYOUT_DRAWVERT ) {
		RB_GLES3_VertexAttribute( GLES3_ATTRIB_TEXCOORD, 2, GL_FLOAT, GL_FALSE, offsetof( idDrawVert, st ) );
	}
	gles3Bound.texCoordOverridden = false;
}

bool RB_GLES3_BindDecalColors( const drawSurf_t *surf, int stage ) {
	if ( surf->decalColorCache == NULL || stage < 0 || stage >= surf->decalColorStageCount || surf->decalColorStride <= 0 ) {
		return false;
	}
	R_RendererUpload_FlushFrameWrites();
	const int byteOffset = surf->decalColorOffset + stage * surf->decalColorStride;
	const void *position = vertexCache.Position( surf->decalColorCache );
	GLuint vbo = surf->decalColorCache->vbo;
	uintptr_t offset = 0;
	if ( vbo == 0 ) {
		const int streamed = R_GLES3_Stream( gles3Streams[0], RB_DrawVertAttributePointer( position, byteOffset ), surf->decalColorStride );
		if ( streamed < 0 ) {
			return false;
		}
		vbo = gles3Streams[0].buffer;
		offset = static_cast<uintptr_t>( streamed );
	} else {
		offset = reinterpret_cast<uintptr_t>( position ) + static_cast<uintptr_t>( byteOffset );
	}
	RB_GLES3_BindVertsExactly();
	glVertexAttribFormat( GLES3_ATTRIB_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0 );
	glVertexAttribBinding( GLES3_ATTRIB_COLOR, GLES3_BINDING_COLOR );
	glBindVertexBuffer( GLES3_BINDING_COLOR, vbo, static_cast<GLintptr>( offset ), 4 );
	gles3Bound.colorOverridden = true;
	return true;
}

void RB_GLES3_RestoreColorStream( void ) {
	if ( gles3Bound.colorOverridden && gles3Bound.layout == GLES3_LAYOUT_DRAWVERT ) {
		RB_GLES3_VertexAttribute( GLES3_ATTRIB_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, DRAWVERT_COLOR_OFFSET );
	}
	gles3Bound.colorOverridden = false;
}

bool RB_GLES3_BindShadowVerts( const srfTriangles_t *tri ) {
	if ( tri == NULL || tri->shadowCache == NULL ) {
		return false;
	}
	R_RendererUpload_FlushFrameWrites();
	vertCache_t *cache = tri->shadowCache;
	GLuint vbo = cache->vbo;
	uintptr_t offset = 0;
	if ( vbo == 0 ) {
		const int streamed = R_GLES3_Stream( gles3Streams[0], vertexCache.Position( cache ), cache->size );
		if ( streamed < 0 ) {
			return false;
		}
		vbo = gles3Streams[0].buffer;
		offset = static_cast<uintptr_t>( streamed );
	} else {
		offset = reinterpret_cast<uintptr_t>( vertexCache.Position( cache ) );
	}
	RB_GLES3_BindVerts( GLES3_LAYOUT_SHADOW, vbo, offset, sizeof( shadowCache_t ) );
	return true;
}

void RB_GLES3_DrawStreamVerts( const gles3StreamVert_t *verts, int numVerts, GLenum mode ) {
	if ( verts == NULL || numVerts <= 0 ) {
		return;
	}
	// lines and triangles past what one stream allocation takes (r_showTris, r_showNormals: millions of vertices) go
	// in pieces of whole primitives: the stream refused them whole and nothing was drawn
	static const int chunk = 6 * 5461;		// 32766 vertices, whole lines and whole triangles
	if ( ( mode == GL_LINES || mode == GL_TRIANGLES ) && numVerts > chunk ) {
		for ( int first = 0; first < numVerts; first += chunk ) {
			RB_GLES3_DrawStreamVerts( verts + first, Min( chunk, numVerts - first ), mode );
		}
		return;
	}
	const int offset = R_GLES3_Stream( gles3Streams[0], verts, numVerts * static_cast<int>( sizeof( gles3StreamVert_t ) ) );
	if ( offset < 0 ) {
		return;
	}
	RB_GLES3_BindVerts( GLES3_LAYOUT_STREAM, gles3Streams[0].buffer, static_cast<uintptr_t>( offset ), sizeof( gles3StreamVert_t ) );
	R_GLES3_CommitParms();
	RB_GLES3_CountDraw( numVerts );
	glDrawArrays( mode, gles3Bound.baseVertex, numVerts );
}

void RB_GLES3_DrawFullscreenTriangle( void ) {
	R_GLES3_CommitParms();
	RB_GLES3_CountDraw( 3 );
	glDrawArrays( GL_TRIANGLES, 0, 3 );
}

/*
===============================================================================

	Draws

===============================================================================
*/
static void RB_GLES3_DrawIndexes( const srfTriangles_t *tri, int numIndexes ) {
	R_RendererUpload_FlushFrameWrites();
	if ( r_singleTriangle.GetBool() ) {
		numIndexes = 3;
	}
	RB_GLES3_CountDraw( numIndexes );
	if ( tri->indexCache != NULL && tri->indexCache->vbo != 0 ) {
		const void *offset = vertexCache.Position( tri->indexCache );	// binds GL_ELEMENT_ARRAY_BUFFER
		glDrawElementsBaseVertex( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, offset, gles3Bound.baseVertex );
		backEnd.pc.c_vboIndexes += numIndexes;
		return;
	}
	const void *indexes = tri->indexCache != NULL ? vertexCache.Position( tri->indexCache ) : tri->indexes;
	if ( indexes == NULL ) {
		return;
	}
	const int offset = R_GLES3_Stream( gles3Streams[1], indexes, numIndexes * sizeof( glIndex_t ) );
	if ( offset < 0 ) {
		return;
	}
	glDrawElementsBaseVertex( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, reinterpret_cast<const void *>( static_cast<uintptr_t>( offset ) ),
		gles3Bound.baseVertex );
}

/*
===============================================================================

	Group draws

===============================================================================
*/
static const srfTriangles_t *		gles3GroupTri = NULL;
static const drawSurf_t *const *	gles3GroupSurfs = NULL;		// merged world surfaces
static int							gles3GroupNumSurfs = 0;
static const float *				gles3GroupRows = NULL;		// instances' model rows
static int							gles3GroupInstances = 0;
static const gles3GeoPlace_t *		gles3GroupPlaces = NULL;	// a mixed group: gles3GroupSurfs of different geometry, each an instance
static bool							gles3GroupOrdered = false;

void RB_GLES3_BeginMergedGroup( const srfTriangles_t *tri, const drawSurf_t *const *surfs, int count ) {
	gles3GroupTri = tri;
	gles3GroupSurfs = surfs;
	gles3GroupNumSurfs = count;
	gles3GroupRows = NULL;
	gles3GroupInstances = 0;
}

void RB_GLES3_BeginInstancedGroup( const srfTriangles_t *tri, const float *rows, int count ) {
	gles3GroupTri = tri;
	gles3GroupSurfs = NULL;
	gles3GroupNumSurfs = 0;
	gles3GroupRows = rows;
	gles3GroupInstances = count;
}

void RB_GLES3_BeginMixedGroup( const srfTriangles_t *tri, const drawSurf_t *const *surfs, const gles3GeoPlace_t *places, const float *rows,
		int count, bool ordered ) {
	gles3GroupTri = tri;
	gles3GroupSurfs = surfs;
	gles3GroupNumSurfs = count;
	gles3GroupRows = rows;
	gles3GroupInstances = count;
	gles3GroupPlaces = places;
	gles3GroupOrdered = ordered;
}

// the mixed group's surfaces: those of one geometry that follow each other one command's instances
static void RB_GLES3_DrawMixedGroup( void ) {
	RB_GLES3_BeginBatch( gles3GroupPlaces[0], 3, gles3GroupOrdered );
	for ( int first = 0; first < gles3GroupNumSurfs; ) {
		const srfTriangles_t *tri = gles3GroupSurfs[first]->geo;
		int run = 1;
		while ( first + run < gles3GroupNumSurfs
				&& R_GLES3_SameTriangles( tri, gles3GroupPlaces[first], gles3GroupSurfs[ first + run ]->geo, gles3GroupPlaces[ first + run ] ) ) {
			run++;
		}
		memcpy( RB_GLES3_BatchInstances( run ), gles3GroupRows + first * 12, run * 12 * sizeof( float ) );
		RB_GLES3_BatchCommand( tri, gles3GroupPlaces[first] );
		first += run;
	}
	RB_GLES3_EndBatch();
}

void RB_GLES3_EndGroup( void ) {
	gles3GroupPlaces = NULL;
	gles3GroupTri = NULL;
	gles3GroupSurfs = NULL;
	gles3GroupNumSurfs = 0;
	gles3GroupRows = NULL;
	gles3GroupInstances = 0;
}

bool RB_GLES3_GroupInstanced( void ) {
	return gles3GroupTri != NULL && gles3GroupRows != NULL;
}

// a draw of the group's triangles: the whole group; false when it is not the group's (drawn as it is)
static bool RB_GLES3_DrawGroup( const srfTriangles_t *tri, int numIndexes ) {
	if ( gles3GroupTri == NULL || tri != gles3GroupTri ) {
		return false;
	}
	if ( gles3GroupPlaces != NULL ) {
		RB_GLES3_DrawMixedGroup();
		return true;
	}
	if ( gles3GroupRows != NULL ) {
		if ( RB_GLES3_DrawElementsInstanced( tri, gles3GroupRows, gles3GroupInstances, numIndexes ) ) {
			return true;
		}
		// the program is an INSTANCED one: nothing else can be drawn with it
		return true;
	}
	if ( numIndexes != tri->numIndexes ) {
		return false;
	}
	R_GLES3_CommitParms();
	if ( !RB_GLES3_DrawMergedWorld( gles3GroupSurfs, gles3GroupNumSurfs ) ) {
		// the first surface at least, over the world's vertexes the merged draw left bound
		const glIndex_t *indexes = tri->indexes;
		const int base = RB_GLES3_WorldBase( tri );
		if ( indexes == NULL || base < 0 ) {
			return true;
		}
		static glIndex_t *rebased = NULL;	// grown, never freed
		static int rebasedCapacity = 0;
		if ( rebasedCapacity < numIndexes ) {
			if ( rebased != NULL ) {
				Mem_Free( rebased );
			}
			rebasedCapacity = Max( numIndexes, 65536 );
			rebased = static_cast<glIndex_t *>( Mem_Alloc( rebasedCapacity * sizeof( glIndex_t ), MA_RENDER ) );
		}
		for ( int i = 0; i < numIndexes; i++ ) {
			rebased[i] = indexes[i] + static_cast<glIndex_t>( base );
		}
		RB_GLES3_DrawStreamIndexes( rebased, numIndexes );
	}
	return true;
}

void RB_GLES3_DrawElements( const srfTriangles_t *tri, int numIndexes ) {
	if ( numIndexes < 0 ) {
		numIndexes = tri->numIndexes;
	}
	if ( numIndexes <= 0 ) {
		return;
	}
	if ( RB_GLES3_DrawGroup( tri, numIndexes ) ) {
		return;
	}
	backEnd.pc.c_drawElements++;
	backEnd.pc.c_drawIndexes += numIndexes;
	backEnd.pc.c_drawVertexes += tri->numVerts;
	if ( tri->ambientSurface != NULL ) {
		if ( tri->indexes == tri->ambientSurface->indexes ) {
			backEnd.pc.c_drawRefIndexes += numIndexes;
		}
		if ( tri->verts == tri->ambientSurface->verts ) {
			backEnd.pc.c_drawRefVertexes += tri->numVerts;
		}
	}
	R_GLES3_CommitParms();
	RB_GLES3_DrawIndexes( tri, numIndexes );
}

/*
====================
RB_GLES3_DrawArraysInstanced

Vertices generated by the program (gl_VertexID), once for every instance:
rows holds three vec4 rows of each instance, read through the instance binding
as RB_GLES3_DrawElementsInstanced's model rows. One glDrawArraysInstanced.
====================
*/
bool RB_GLES3_DrawArraysInstanced( int vertices, const float *rows, int instances ) {
	if ( instances <= 0 || vertices <= 0 ) {
		return false;
	}
	const int offset = R_GLES3_Stream( gles3Streams[0], rows, instances * GLES3_INSTANCE_STRIDE );
	if ( offset < 0 ) {
		return false;
	}
	glBindVertexBuffer( GLES3_BINDING_INSTANCE, gles3Streams[0].buffer, static_cast<GLintptr>( offset ), GLES3_INSTANCE_STRIDE );
	R_GLES3_InstanceAttribs( 3 );
	R_GLES3_CommitParms();
	RB_GLES3_CountDraw( vertices * instances );
	glDrawArraysInstanced( GL_TRIANGLES, 0, vertices, instances );
	return true;
}

/*
====================
RB_GLES3_DrawElementsInstanced

The triangles once for every instance: rows holds vec4s vec4 rows of each
instance, its model matrix's three first (INSTANCED programs read them as
attributes 7..9, from the instance binding: divisor 1, set up once), what the
program reads past them after. The geometry must be in a vertex buffer of the
cache: the rows go through the backend's stream, which a full one orphans. One
glDrawElementsInstancedBaseVertex. False: nothing drawn.
====================
*/
bool RB_GLES3_DrawElementsInstanced( const srfTriangles_t *tri, const float *rows, int instances, int numIndexes, int vec4s ) {
	R_RendererUpload_FlushFrameWrites();
	if ( numIndexes < 0 ) {
		numIndexes = tri->numIndexes;
	}
	if ( instances <= 0 || numIndexes <= 0 || vec4s < 3 || vec4s > GLES3_INSTANCE_VEC4S ) {
		return false;
	}
	const GLsizei stride = static_cast<GLsizei>( vec4s * 4 * sizeof( float ) );
	const int offset = R_GLES3_Stream( gles3Streams[0], rows, instances * stride );
	if ( offset < 0 ) {
		return false;
	}
	glBindVertexBuffer( GLES3_BINDING_INSTANCE, gles3Streams[0].buffer, static_cast<GLintptr>( offset ), stride );
	R_GLES3_InstanceAttribs( vec4s );
	backEnd.pc.c_drawElements++;
	backEnd.pc.c_drawIndexes += numIndexes * instances;
	backEnd.pc.c_drawVertexes += tri->numVerts * instances;
	R_GLES3_CommitParms();
	if ( r_singleTriangle.GetBool() ) {
		numIndexes = 3;
	}
	RB_GLES3_CountDraw( numIndexes * instances );
	gles3FrameStats.instancedDraws++;
	gles3FrameStats.instances += instances;
	bool drawn = false;
	if ( tri->indexCache != NULL && tri->indexCache->vbo != 0 ) {
		const void *indexOffset = vertexCache.Position( tri->indexCache );	// binds GL_ELEMENT_ARRAY_BUFFER
		glDrawElementsInstancedBaseVertex( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, indexOffset, instances, gles3Bound.baseVertex );
		drawn = true;
	} else {
		const void *indexes = tri->indexCache != NULL ? vertexCache.Position( tri->indexCache ) : tri->indexes;
		const int indexOffset = indexes != NULL ? R_GLES3_Stream( gles3Streams[1], indexes, numIndexes * sizeof( glIndex_t ) ) : -1;
		if ( indexOffset >= 0 ) {
			glDrawElementsInstancedBaseVertex( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE,
				reinterpret_cast<const void *>( static_cast<uintptr_t>( indexOffset ) ), instances, gles3Bound.baseVertex );
			drawn = true;
		}
	}
	return drawn;
}

/*
====================
RB_GLES3_DrawIndexesInstanced

Indexes of the bound vertices (RB_GLES3_BindDrawVerts of a surface in a
vertex buffer of the cache, or RB_GLES3_BindWorldVerts) once for every
instance, the indexes and the instances' vec4s vec4 each (model rows first)
through the backend's stream. One glDrawElementsInstancedBaseVertex; false:
nothing drawn.
====================
*/
bool RB_GLES3_DrawIndexesInstanced( const glIndex_t *indexes, int numIndexes, const float *rows, int instances, int vec4s ) {
	if ( indexes == NULL || instances <= 0 || numIndexes <= 0 || vec4s < 3 || vec4s > GLES3_INSTANCE_VEC4S ) {
		return false;
	}
	const GLsizei stride = static_cast<GLsizei>( vec4s * 4 * sizeof( float ) );
	const int offset = R_GLES3_Stream( gles3Streams[0], rows, instances * stride );
	if ( offset < 0 ) {
		return false;
	}
	const int indexOffset = R_GLES3_Stream( gles3Streams[1], indexes, numIndexes * sizeof( glIndex_t ) );
	if ( indexOffset < 0 ) {
		return false;
	}
	glBindVertexBuffer( GLES3_BINDING_INSTANCE, gles3Streams[0].buffer, static_cast<GLintptr>( offset ), stride );
	R_GLES3_InstanceAttribs( vec4s );
	backEnd.pc.c_drawElements++;
	backEnd.pc.c_drawIndexes += numIndexes * instances;
	R_GLES3_CommitParms();
	RB_GLES3_CountDraw( numIndexes * instances );
	gles3FrameStats.instancedDraws++;
	gles3FrameStats.instances += instances;
	glDrawElementsInstancedBaseVertex( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE,
		reinterpret_cast<const void *>( static_cast<uintptr_t>( indexOffset ) ), instances, gles3Bound.baseVertex );
	return true;
}

// the idDrawVerts of the buffer from its start (the merged world, gles3_WorldMerge.cpp), or from their phase on (a batch's,
// gles3_GeometryPool.cpp): base vertex 0
void RB_GLES3_PointDrawVertsBuffer( GLuint vbo, int phase ) {
	RB_GLES3_BindVerts( GLES3_LAYOUT_DRAWVERT, vbo, static_cast<uintptr_t>( phase ), sizeof( idDrawVert ) );
}

int RB_GLES3_StreamInstances( const float *rows, int bytes ) {
	return R_GLES3_Stream( gles3Streams[0], rows, bytes );
}

int RB_GLES3_StreamIndexes( const glIndex_t *indexes, int numIndexes, GLuint &ibo ) {
	const int offset = R_GLES3_Stream( gles3Streams[1], indexes, numIndexes * static_cast<int>( sizeof( glIndex_t ) ) );
	ibo = gles3Streams[1].buffer;
	return offset;
}

// the lights of the light instances' next draws at the uniform block binding 0 (the block's whole size bound: less is
// undefined)
bool RB_GLES3_BindLightData( const float *data, int vec4s ) {
	static const int BLOCK_BYTES = GLES3_LIGHT_DATA_VEC4S * 4 * static_cast<int>( sizeof( float ) );
	static const int BLOCK_ALIGNMENT = 256;		// GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT is at most this in ES 3
	if ( vec4s <= 0 || vec4s > GLES3_LIGHT_DATA_VEC4S ) {
		return false;
	}
	const int offset = R_GLES3_Stream( gles3Streams[3], data, vec4s * 4 * static_cast<int>( sizeof( float ) ), BLOCK_ALIGNMENT, BLOCK_BYTES );
	if ( offset < 0 ) {
		return false;
	}
	glBindBufferRange( GL_UNIFORM_BUFFER, 0, gles3Streams[3].buffer, offset, BLOCK_BYTES );
	return true;
}

/*
====================
RB_GLES3_DrawInstanceCommands

The commands over the bound vertices and the indexes of ibo, each command's
instances those of the streamed rows (vec4s vec4 each, from rowsOffset on) its
base instance starts at: one glMultiDrawElementsIndirectEXT. A lone command is
a direct draw with its instances bound where they start (and so is every one
where the base instance is not to be used).
====================
*/
void RB_GLES3_DrawInstanceCommands( GLuint ibo, const gles3DrawCommand_t *commands, int numCommands, int rowsOffset, int vec4s ) {
	if ( numCommands <= 0 || ibo == 0 ) {
		return;
	}
	const GLsizei stride = static_cast<GLsizei>( vec4s * 4 * sizeof( float ) );
	R_GLES3_InstanceAttribs( vec4s );
	int instances = 0;
	int total = 0;
	for ( int i = 0; i < numCommands; i++ ) {
		instances += static_cast<int>( commands[i].instanceCount );
		total += static_cast<int>( commands[i].count * commands[i].instanceCount );
	}
	backEnd.pc.c_drawElements++;
	backEnd.pc.c_drawIndexes += total;
	gles3FrameStats.instancedDraws++;
	gles3FrameStats.instances += instances;
	gles3FrameStats.mixedDraws++;
	gles3FrameStats.mixedCommands += numCommands;
	gles3FrameStats.mixedInstances += instances;
	const int offset = numCommands > 1 && RB_GLES3_MultiDrawBaseInstances()
		? R_GLES3_Stream( gles3Streams[2], commands, numCommands * static_cast<int>( sizeof( gles3DrawCommand_t ) ) ) : -1;
	idVertexCache::BindIndexBuffer( ibo );
	if ( offset >= 0 ) {
		glBindVertexBuffer( GLES3_BINDING_INSTANCE, gles3Streams[0].buffer, static_cast<GLintptr>( rowsOffset ), stride );
		RB_GLES3_CountDraw( total );
		gles3FrameStats.multiDrawCommands += numCommands;
		glMultiDrawElementsIndirectEXT( GL_TRIANGLES, GL_INDEX_TYPE, reinterpret_cast<const void *>( static_cast<uintptr_t>( offset ) ),
			numCommands, sizeof( gles3DrawCommand_t ) );
		// (as RB_GLES3_DrawIndexRanges: ANGLE forgets the last direct draw's index offset with the buffer)
		if ( gles3IndexRebind ) {
			glBindBuffer( GL_ELEMENT_ARRAY_BUFFER, 0 );
			glBindBuffer( GL_ELEMENT_ARRAY_BUFFER, ibo );
		}
	} else {
		for ( int i = 0; i < numCommands; i++ ) {
			const gles3DrawCommand_t &command = commands[i];
			glBindVertexBuffer( GLES3_BINDING_INSTANCE, gles3Streams[0].buffer,
				static_cast<GLintptr>( rowsOffset ) + static_cast<GLintptr>( command.baseInstance ) * stride, stride );
			RB_GLES3_CountDraw( static_cast<int>( command.count * command.instanceCount ) );
			glDrawElementsInstancedBaseVertex( GL_TRIANGLES, static_cast<GLsizei>( command.count ), GL_INDEX_TYPE,
				reinterpret_cast<const void *>( static_cast<uintptr_t>( command.firstIndex ) * sizeof( glIndex_t ) ),
				static_cast<GLsizei>( command.instanceCount ), command.baseVertex );
		}
	}
}

// the indexes through the backend's stream, over the bound vertices; false: they did not fit
bool RB_GLES3_DrawStreamIndexes( const glIndex_t *indexes, int numIndexes ) {
	const int offset = R_GLES3_Stream( gles3Streams[1], indexes, numIndexes * sizeof( glIndex_t ) );
	if ( offset < 0 ) {
		return false;
	}
	RB_GLES3_CountDraw( numIndexes );
	glDrawElementsBaseVertex( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, reinterpret_cast<const void *>( static_cast<uintptr_t>( offset ) ),
		gles3Bound.baseVertex );
	return true;
}

// Ranges of an index buffer over the bound vertices (the merged world's surfaces of its static indexes): one
// glMultiDrawElementsIndirectEXT where GL_EXT_multi_draw_indirect passed its test, else one glMultiDrawElementsEXT
// where the context has EXT_multi_draw_arrays (base vertex 0), a draw a range otherwise
void RB_GLES3_DrawIndexRanges( GLuint ibo, const GLsizei *counts, const void *const *offsets, int numRanges ) {
	if ( numRanges <= 0 ) {
		return;
	}
	idVertexCache::BindIndexBuffer( ibo );
	if ( numRanges > 1 && RB_GLES3_MultiDrawIndirect() ) {
		static gles3DrawCommand_t *commands = NULL;	// grown, never freed: no destructor at exit()
		static int commandCapacity = 0;
		if ( commandCapacity < numRanges ) {
			if ( commands != NULL ) {
				Mem_Free( commands );
			}
			commandCapacity = Max( numRanges, Max( 1024, commandCapacity * 2 ) );
			commands = static_cast<gles3DrawCommand_t *>( Mem_Alloc( commandCapacity * sizeof( gles3DrawCommand_t ), MA_RENDER ) );
		}
		GLsizei total = 0;
		for ( int i = 0; i < numRanges; i++ ) {
			commands[i].count = static_cast<GLuint>( counts[i] );
			commands[i].instanceCount = 1;
			commands[i].firstIndex = static_cast<GLuint>( reinterpret_cast<uintptr_t>( offsets[i] ) / sizeof( glIndex_t ) );
			commands[i].baseVertex = gles3Bound.baseVertex;
			commands[i].baseInstance = 0;
			total += counts[i];
		}
		const int offset = R_GLES3_Stream( gles3Streams[2], commands, numRanges * static_cast<int>( sizeof( gles3DrawCommand_t ) ) );
		if ( offset >= 0 ) {
			RB_GLES3_CountDraw( total );
			gles3FrameStats.multiDrawCommands += numRanges;
			glMultiDrawElementsIndirectEXT( GL_TRIANGLES, GL_INDEX_TYPE, reinterpret_cast<const void *>( static_cast<uintptr_t>( offset ) ),
				numRanges, sizeof( gles3DrawCommand_t ) );
			// ANGLE (ContextVk::multiDrawElementsIndirectHelper, 2.1.27953 to 2.1.29500 at least) binds the index buffer
			// at offset 0 for the indirect draw but keeps the byte offset of the last direct draw: the next
			// glDrawElements* of the same buffer, type and offset marks nothing dirty and reads its indexes from the
			// start of the buffer (Doom 3 BFG's merged world went to garbage triangles on the Adreno 830, ae981de9).
			// An element buffer change makes it forget that offset: the same buffer bound again through 0. On ANGLE
			// alone: native drivers (Mesa, Adreno, Mali) need none, two GL calls a multi draw
			if ( gles3IndexRebind ) {
				glBindBuffer( GL_ELEMENT_ARRAY_BUFFER, 0 );
				glBindBuffer( GL_ELEMENT_ARRAY_BUFFER, ibo );
			}
			return;
		}
	}
	if ( numRanges > 1 && gles3Bound.baseVertex == 0 && GLAD_GL_EXT_multi_draw_arrays && glMultiDrawElementsEXT != NULL ) {
		GLsizei total = 0;
		for ( int i = 0; i < numRanges; i++ ) {
			total += counts[i];
		}
		RB_GLES3_CountDraw( total );
		glMultiDrawElementsEXT( GL_TRIANGLES, counts, GL_INDEX_TYPE, offsets, numRanges );
		return;
	}
	for ( int i = 0; i < numRanges; i++ ) {
		RB_GLES3_CountDraw( counts[i] );
		glDrawElementsBaseVertex( GL_TRIANGLES, counts[i], GL_INDEX_TYPE, offsets[i], gles3Bound.baseVertex );
	}
}

// a surface whose triangles can be drawn as instances: its vertices in a buffer of the cache, shared by every
// entity of its model
bool RB_GLES3_GeometryInstanceable( const srfTriangles_t *tri ) {
	if ( tri == NULL || tri->numIndexes <= 0 || tri->ambientCache == NULL || tri->ambientCache->vbo == 0 ) {
		return false;
	}
#if defined( _MD5R_SUPPORT ) || defined( Q4SDK_MD5R )
	if ( tri->primBatchMesh != NULL ) {
		return false;	// a frame copy of its own
	}
#endif
	return true;
}

/*
===============================================================================

	The stencil volumes' vertexes in shared buffers (RB_GLES3_StencilShadowPass's batches)

	A light's volumes go into one draw only where their shadow vertexes share a
	buffer: the frame's temporary ones do (the vertex cache's frame buffer),
	the static ones have a buffer each (one GL buffer an allocation). A static
	volume's vertexes are copied once into a buffer of the batches' own, GPU
	to GPU (glCopyBufferSubData), appended where nothing was written before
	(no write where the GPU may be reading, Mali's rule), and found again by
	their cache block and its serial (headers are recycled, serials never).
	A block is static when it has a serial: the render thread's frame snapshot
	copies every header and marks the copy TAG_TEMP, the serial goes with it
	(frame temporaries have none).
	The copies come before the view's pass begins (RB_GLES3_PoolShadowVolumes),
	never between its draws: the pass has drawn volumes out of the buffer, so
	the driver ends it to copy into it, and the frame goes on with what it
	reads back of its samples. On the Adreno under ANGLE that was raw tile
	memory over the rest of the light's rectangle, a frame or two whenever a
	volume came into view. A volume is copied a frame after its first still
	draws it (some are made anew every frame); till then, and where there is no
	room, it is drawn alone.
	Full, the buffer starts over bigger, every entry copied again as a view
	draws it; as big as it may get, at most every few hundred frames.

===============================================================================
*/
// a static block's first vertex in the buffer, by its serial; heap allocated, never destroyed (nothing here may run a
// destructor at exit())
static std::unordered_map<unsigned long long, int> *	gles3MergedShadows = NULL;
static GLuint		gles3MergedShadowVbo = 0;
static int			gles3MergedShadowStorage = 0;	// bytes
static int			gles3MergedShadowUsed = 0;
static int			gles3MergedShadowGeneration = -1;
static bool			gles3MergedShadowFull = false;	// a volume found no room
static int			gles3MergedShadowStart = 0;		// the frame its storage is from
static const int	GLES3_MERGED_SHADOW_MIN = 4 * 1024 * 1024;
static const int	GLES3_MERGED_SHADOW_MAX = 32 * 1024 * 1024;
static const int	GLES3_MERGED_SHADOW_RESTART_FRAMES = 300;

// before a view's volumes are copied: the buffer made, grown or started over
void RB_GLES3_BeginShadowBatches( void ) {
	if ( gles3MergedShadows == NULL ) {
		gles3MergedShadows = new std::unordered_map<unsigned long long, int>();
	}
	if ( gles3MergedShadowGeneration != tr.glContextGeneration ) {
		gles3MergedShadowGeneration = tr.glContextGeneration;
		gles3MergedShadowVbo = 0;		// the context's buffers went with it
		gles3MergedShadowStorage = 0;
		gles3MergedShadowUsed = 0;
		gles3MergedShadowFull = false;
		gles3MergedShadows->clear();
	}
	if ( gles3MergedShadowVbo != 0 && ( !gles3MergedShadowFull || ( gles3MergedShadowStorage >= GLES3_MERGED_SHADOW_MAX
			&& backEnd.frameCount >= gles3MergedShadowStart
			&& backEnd.frameCount - gles3MergedShadowStart < GLES3_MERGED_SHADOW_RESTART_FRAMES ) ) ) {
		return;
	}
	const int storage = gles3MergedShadowVbo == 0 ? GLES3_MERGED_SHADOW_MIN
		: Min( gles3MergedShadowStorage * 2, GLES3_MERGED_SHADOW_MAX );
	if ( gles3MergedShadowVbo == 0 ) {
		glGenBuffers( 1, &gles3MergedShadowVbo );
	}
	// fresh storage: the draws of the old one keep it until they are done
	glBindBuffer( GL_COPY_WRITE_BUFFER, gles3MergedShadowVbo );
	glBufferData( GL_COPY_WRITE_BUFFER, storage, NULL, GL_STATIC_DRAW );
	gles3MergedShadowStorage = storage;
	gles3MergedShadowUsed = 0;
	gles3MergedShadowFull = false;
	gles3MergedShadowStart = backEnd.frameCount;
	gles3MergedShadows->clear();
}

void R_GLES3_ShadowBatches_PurgeGL( void ) {
	if ( gles3MergedShadowVbo != 0 && gles3MergedShadowGeneration == tr.glContextGeneration && glConfig.isInitialized ) {
		glDeleteBuffers( 1, &gles3MergedShadowVbo );
	}
	gles3MergedShadowVbo = 0;
	gles3MergedShadowStorage = 0;
	gles3MergedShadowUsed = 0;
	gles3MergedShadowFull = false;
	if ( gles3MergedShadows != NULL ) {
		gles3MergedShadows->clear();
	}
}

static bool R_GLES3_ShadowBatchBlock( const vertCache_t *cache ) {
	return cache != NULL && cache->vbo != 0 && cache->tag != TAG_FREE && cache->offset >= 0
		&& cache->offset % static_cast<int>( sizeof( shadowCache_t ) ) == 0;
}

// before the view's pass (RB_GLES3_PoolShadowVolumes): a static volume's vertexes into the batches' buffer, once
void RB_GLES3_PoolShadowVerts( const srfTriangles_t *tri ) {
	const vertCache_t *cache = tri != NULL ? tri->shadowCache : NULL;
	if ( !R_GLES3_ShadowBatchBlock( cache ) || cache->serial == 0 || gles3MergedShadowVbo == 0 || gles3MergedShadows == NULL
			|| cache->size <= 0 || cache->size % static_cast<int>( sizeof( shadowCache_t ) ) != 0
			|| gles3MergedShadows->find( cache->serial ) != gles3MergedShadows->end()
			|| !R_GLES3_PoolBlockLasts( cache->serial, 1 ) ) {
		return;
	}
	if ( gles3MergedShadowUsed + cache->size > gles3MergedShadowStorage ) {
		gles3MergedShadowFull = true;
		return;
	}
	glBindBuffer( GL_COPY_READ_BUFFER, cache->vbo );
	glBindBuffer( GL_COPY_WRITE_BUFFER, gles3MergedShadowVbo );
	glCopyBufferSubData( GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, cache->offset, gles3MergedShadowUsed, cache->size );
	( *gles3MergedShadows )[ cache->serial ] = gles3MergedShadowUsed / static_cast<int>( sizeof( shadowCache_t ) );
	gles3MergedShadowUsed += cache->size;
	gles3FrameStats.shadowVolumeCopies++;
}

// where a volume's shadow vertexes are for a batch: the buffer and their first vertex in it (counted from the buffer's
// start: gl_VertexID of a draw over it from offset 0); false: it is drawn alone (a static one not in the batches'
// buffer). Inside the view's pass: nothing is copied here.
bool RB_GLES3_ShadowBatchVerts( const srfTriangles_t *tri, GLuint &vbo, int &base ) {
	const vertCache_t *cache = tri != NULL ? tri->shadowCache : NULL;
	if ( !R_GLES3_ShadowBatchBlock( cache ) ) {
		return false;
	}
	if ( cache->serial == 0 ) {
		// a frame temporary: the frame's buffer, which the frame's other temporaries share
		vbo = cache->vbo;
		base = cache->offset / static_cast<int>( sizeof( shadowCache_t ) );
		return true;
	}
	if ( gles3MergedShadowVbo == 0 || gles3MergedShadows == NULL ) {
		return false;
	}
	const auto found = gles3MergedShadows->find( cache->serial );
	if ( found == gles3MergedShadows->end() ) {
		return false;
	}
	vbo = gles3MergedShadowVbo;
	base = found->second;
	return true;
}

// a batch of volumes: their indexes, each shifted to its vertexes' place in vbo, over vbo from its start (base vertex
// 0: gl_VertexID is the vertex's place in the buffer, the batch program's key to its volume); the parms committed
bool RB_GLES3_DrawShadowBatch( GLuint vbo, const glIndex_t *indexes, int numIndexes ) {
	if ( indexes == NULL || numIndexes <= 0 ) {
		return false;
	}
	RB_GLES3_BindVerts( GLES3_LAYOUT_SHADOW, vbo, 0, sizeof( shadowCache_t ) );
	R_GLES3_CommitParms();
	backEnd.pc.c_shadowElements++;
	backEnd.pc.c_shadowIndexes += numIndexes;
	if ( !RB_GLES3_DrawStreamIndexes( indexes, numIndexes ) ) {
		return false;
	}
	gles3FrameStats.shadowVolumeDraws++;
	return true;
}

void RB_GLES3_DrawShadowElements( const drawSurf_t *surf, int numIndexes ) {
	const srfTriangles_t *tri = surf->geo;
	if ( numIndexes <= 0 ) {
		return;
	}
	if ( gles3GroupRows != NULL && tri == gles3GroupTri ) {
		// the volumes of the instances: the same shadow vertexes and indexes, each instance's model rows
		backEnd.pc.c_shadowElements++;
		backEnd.pc.c_shadowIndexes += numIndexes * gles3GroupInstances;
		RB_GLES3_DrawElementsInstanced( tri, gles3GroupRows, gles3GroupInstances, numIndexes );
		gles3FrameStats.shadowVolumeDraws++;
		return;
	}
	gles3FrameStats.shadowVolumeDraws++;
	backEnd.pc.c_shadowElements++;
	backEnd.pc.c_shadowIndexes += numIndexes;
	backEnd.pc.c_shadowVertexes += tri->numVerts;
	R_GLES3_CommitParms();
	RB_GLES3_DrawIndexes( tri, numIndexes );
}

#endif /* OPR06_GLES3 */
