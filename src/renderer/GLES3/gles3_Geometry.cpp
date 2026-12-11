// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	Geometry of the GLES3 backend: one vertex array object, the attribute
	pointers set again only when the buffer or the offset of what is drawn
	changes, and the draws.

	ES 3.0 reads client memory arrays only with vertex array object 0, so the
	backend draws from buffers alone: what the vertex cache still keeps in
	CPU memory (a cache without buffers, CPU indexes) goes through a stream
	of the backend's own. Written the way the BFG port found right on Mali:
	appended with glMapBufferRange( WRITE | UNSYNCHRONIZED ) into storage no
	earlier draw of it reads, orphaned with glBufferData( NULL ) when full,
	never GL_MAP_INVALIDATE_BUFFER_BIT.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
// (VertexCache.h comes with tr_local.h)

#if defined( _MD5R_SUPPORT ) || defined( Q4SDK_MD5R )
bool R_CreatePackedSurfaceFrameCaches( srfTriangles_t *tri, bool needsLighting, bool createIndexCache );
#endif

enum gles3VertexLayout_t {
	GLES3_LAYOUT_NONE,
	GLES3_LAYOUT_DRAWVERT,
	GLES3_LAYOUT_SHADOW
};

static GLuint	gles3Vao = 0;

// what the attribute pointers hold
static struct {
	gles3VertexLayout_t	layout;
	GLuint				vbo;
	uintptr_t			offset;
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
};

static gles3Stream_t gles3Streams[2] = { { GL_ARRAY_BUFFER, 0, 0 }, { GL_ELEMENT_ARRAY_BUFFER, 0, 0 } };

// The data in the stream of its target, bound there; its offset, -1 if it does not fit
static int R_GLES3_Stream( gles3Stream_t &stream, const void *data, int bytes ) {
	if ( bytes <= 0 || bytes > GLES3_STREAM_BYTES ) {
		return -1;
	}
	if ( stream.target == GL_ARRAY_BUFFER ) {
		idVertexCache::BindArrayBuffer( stream.buffer );
	} else {
		idVertexCache::BindIndexBuffer( stream.buffer );
	}
	const int offset = ( stream.used + 15 ) & ~15;
	if ( stream.buffer == 0 || offset + bytes > GLES3_STREAM_BYTES ) {
		if ( stream.buffer == 0 ) {
			glGenBuffers( 1, &stream.buffer );
			if ( stream.target == GL_ARRAY_BUFFER ) {
				idVertexCache::BindArrayBuffer( stream.buffer );
			} else {
				idVertexCache::BindIndexBuffer( stream.buffer );
			}
		}
		// fresh storage: the draws of the old one keep it until they are done
		glBufferData( stream.target, GLES3_STREAM_BYTES, NULL, GL_STREAM_DRAW );
		stream.used = 0;
		return R_GLES3_Stream( stream, data, bytes );
	}
	void *mapped = glMapBufferRange( stream.target, offset, bytes, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT );
	if ( mapped == NULL ) {
		glBufferSubData( stream.target, offset, bytes, data );
	} else {
		memcpy( mapped, data, bytes );
		glUnmapBuffer( stream.target );
	}
	stream.used = offset + bytes;
	return offset;
}

/*
===============================================================================

	Attributes

===============================================================================
*/
void R_GLES3_Geometry_Init( void ) {
	if ( gles3Vao == 0 ) {
		glGenVertexArrays( 1, &gles3Vao );
	}
	glBindVertexArray( gles3Vao );
	memset( &gles3Bound, 0, sizeof( gles3Bound ) );
	for ( int i = 0; i < GLES3_NUM_ATTRIBS; i++ ) {
		glDisableVertexAttribArray( i );
	}
	// a buffer the element binding of the array object may still name from before
	idVertexCache::InvalidateBufferBindings();
}

void R_GLES3_Geometry_Shutdown( void ) {
	// the context is gone with its objects
	gles3Vao = 0;
	gles3Streams[0].buffer = gles3Streams[1].buffer = 0;
	gles3Streams[0].used = gles3Streams[1].used = 0;
	memset( &gles3Bound, 0, sizeof( gles3Bound ) );
}

void RB_GLES3_InvalidateGeometryState( void ) {
	memset( &gles3Bound, 0, sizeof( gles3Bound ) );
	if ( gles3Vao != 0 ) {
		glBindVertexArray( gles3Vao );
	}
	idVertexCache::InvalidateBufferBindings();
}

static void RB_GLES3_PointDrawVerts( GLuint vbo, uintptr_t offset ) {
	const GLsizei stride = sizeof( idDrawVert );
	const void *base = reinterpret_cast<const void *>( offset );
	if ( gles3Bound.layout != GLES3_LAYOUT_DRAWVERT ) {
		glEnableVertexAttribArray( GLES3_ATTRIB_POSITION );
		glEnableVertexAttribArray( GLES3_ATTRIB_TEXCOORD );
		glEnableVertexAttribArray( GLES3_ATTRIB_NORMAL );
		glEnableVertexAttribArray( GLES3_ATTRIB_TANGENT0 );
		glEnableVertexAttribArray( GLES3_ATTRIB_TANGENT1 );
		glEnableVertexAttribArray( GLES3_ATTRIB_COLOR );
		glEnableVertexAttribArray( GLES3_ATTRIB_COLOR2 );
	}
	glVertexAttribPointer( GLES3_ATTRIB_POSITION, 3, GL_FLOAT, GL_FALSE, stride, RB_DrawVertAttributePointer( base, DRAWVERT_XYZ_OFFSET ) );
	glVertexAttribPointer( GLES3_ATTRIB_TEXCOORD, 2, GL_FLOAT, GL_FALSE, stride, RB_DrawVertAttributePointer( base, offsetof( idDrawVert, st ) ) );
	glVertexAttribPointer( GLES3_ATTRIB_NORMAL, 3, GL_FLOAT, GL_FALSE, stride, RB_DrawVertAttributePointer( base, DRAWVERT_NORMAL_OFFSET ) );
	glVertexAttribPointer( GLES3_ATTRIB_TANGENT0, 3, GL_FLOAT, GL_FALSE, stride, RB_DrawVertAttributePointer( base, DRAWVERT_TANGENT0_OFFSET ) );
	glVertexAttribPointer( GLES3_ATTRIB_TANGENT1, 3, GL_FLOAT, GL_FALSE, stride, RB_DrawVertAttributePointer( base, DRAWVERT_TANGENT1_OFFSET ) );
	glVertexAttribPointer( GLES3_ATTRIB_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, RB_DrawVertAttributePointer( base, DRAWVERT_COLOR_OFFSET ) );
	glVertexAttribPointer( GLES3_ATTRIB_COLOR2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, RB_DrawVertAttributePointer( base, DRAWVERT_COLOR2_OFFSET ) );
	gles3Bound.layout = GLES3_LAYOUT_DRAWVERT;
	gles3Bound.vbo = vbo;
	gles3Bound.offset = offset;
	gles3Bound.texCoordOverridden = false;
	gles3Bound.colorOverridden = false;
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
		RB_GLES3_PointDrawVerts( gles3Streams[0].buffer, static_cast<uintptr_t>( offset ) );
		return true;
	}
	if ( cache->vbo == 0 ) {
		const int offset = R_GLES3_Stream( gles3Streams[0], vertexCache.Position( cache ), tri->numVerts * sizeof( idDrawVert ) );
		if ( offset < 0 ) {
			return false;
		}
		RB_GLES3_PointDrawVerts( gles3Streams[0].buffer, static_cast<uintptr_t>( offset ) );
		return true;
	}
	if ( gles3Bound.layout == GLES3_LAYOUT_DRAWVERT && gles3Bound.vbo == cache->vbo
			&& gles3Bound.offset == static_cast<uintptr_t>( cache->offset )
			&& !gles3Bound.texCoordOverridden && !gles3Bound.colorOverridden ) {
		return true;	// the pointers hold it already
	}
	const uintptr_t offset = reinterpret_cast<uintptr_t>( vertexCache.Position( cache ) );	// binds GL_ARRAY_BUFFER
	RB_GLES3_PointDrawVerts( cache->vbo, offset );
	return true;
}

void RB_GLES3_BindTexCoordStream( vertCache_t *cache, int components ) {
	if ( cache == NULL ) {
		return;
	}
	const void *pointer = vertexCache.Position( cache );
	if ( cache->vbo == 0 ) {
		const int offset = R_GLES3_Stream( gles3Streams[0], pointer, cache->size );
		if ( offset < 0 ) {
			return;
		}
		pointer = reinterpret_cast<const void *>( static_cast<uintptr_t>( offset ) );
	}
	glVertexAttribPointer( GLES3_ATTRIB_TEXCOORD, components, GL_FLOAT, GL_FALSE, components * sizeof( float ), pointer );
	gles3Bound.texCoordOverridden = true;
}

void RB_GLES3_RestoreTexCoordStream( void ) {
	if ( gles3Bound.texCoordOverridden && gles3Bound.layout == GLES3_LAYOUT_DRAWVERT ) {
		idVertexCache::BindArrayBuffer( gles3Bound.vbo );
		glVertexAttribPointer( GLES3_ATTRIB_TEXCOORD, 2, GL_FLOAT, GL_FALSE, sizeof( idDrawVert ),
			RB_DrawVertAttributePointer( reinterpret_cast<const void *>( gles3Bound.offset ), offsetof( idDrawVert, st ) ) );
		gles3Bound.texCoordOverridden = false;
	}
}

bool RB_GLES3_BindDecalColors( const drawSurf_t *surf, int stage ) {
	if ( surf->decalColorCache == NULL || stage < 0 || stage >= surf->decalColorStageCount || surf->decalColorStride <= 0 ) {
		return false;
	}
	const int byteOffset = surf->decalColorOffset + stage * surf->decalColorStride;
	const void *pointer = RB_DrawVertAttributePointer( vertexCache.Position( surf->decalColorCache ), byteOffset );
	if ( surf->decalColorCache->vbo == 0 ) {
		const int offset = R_GLES3_Stream( gles3Streams[0], pointer, surf->decalColorStride );
		if ( offset < 0 ) {
			return false;
		}
		pointer = reinterpret_cast<const void *>( static_cast<uintptr_t>( offset ) );
	}
	glVertexAttribPointer( GLES3_ATTRIB_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4, pointer );
	gles3Bound.colorOverridden = true;
	return true;
}

void RB_GLES3_RestoreColorStream( void ) {
	if ( gles3Bound.colorOverridden && gles3Bound.layout == GLES3_LAYOUT_DRAWVERT ) {
		idVertexCache::BindArrayBuffer( gles3Bound.vbo );
		glVertexAttribPointer( GLES3_ATTRIB_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof( idDrawVert ),
			RB_DrawVertAttributePointer( reinterpret_cast<const void *>( gles3Bound.offset ), DRAWVERT_COLOR_OFFSET ) );
		gles3Bound.colorOverridden = false;
	}
}

bool RB_GLES3_BindShadowVerts( const srfTriangles_t *tri ) {
	if ( tri == NULL || tri->shadowCache == NULL ) {
		return false;
	}
	vertCache_t *cache = tri->shadowCache;
	const void *pointer = vertexCache.Position( cache );
	GLuint vbo = cache->vbo;
	if ( vbo == 0 ) {
		const int offset = R_GLES3_Stream( gles3Streams[0], pointer, cache->size );
		if ( offset < 0 ) {
			return false;
		}
		vbo = gles3Streams[0].buffer;
		pointer = reinterpret_cast<const void *>( static_cast<uintptr_t>( offset ) );
	}
	if ( gles3Bound.layout != GLES3_LAYOUT_SHADOW ) {
		for ( int i = GLES3_ATTRIB_TEXCOORD; i <= GLES3_ATTRIB_COLOR2; i++ ) {
			glDisableVertexAttribArray( i );
		}
		glEnableVertexAttribArray( GLES3_ATTRIB_POSITION );
	}
	glVertexAttribPointer( GLES3_ATTRIB_POSITION, 4, GL_FLOAT, GL_FALSE, sizeof( shadowCache_t ), pointer );
	gles3Bound.layout = GLES3_LAYOUT_SHADOW;
	gles3Bound.vbo = vbo;
	gles3Bound.offset = reinterpret_cast<uintptr_t>( pointer );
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
	const GLsizei stride = sizeof( gles3StreamVert_t );
	const uintptr_t base = static_cast<uintptr_t>( offset );
	for ( int i = GLES3_ATTRIB_NORMAL; i <= GLES3_ATTRIB_COLOR2; i++ ) {
		glDisableVertexAttribArray( i );
	}
	glEnableVertexAttribArray( GLES3_ATTRIB_POSITION );
	glEnableVertexAttribArray( GLES3_ATTRIB_TEXCOORD );
	glEnableVertexAttribArray( GLES3_ATTRIB_COLOR );
	glVertexAttribPointer( GLES3_ATTRIB_POSITION, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>( base + offsetof( gles3StreamVert_t, xyz ) ) );
	glVertexAttribPointer( GLES3_ATTRIB_TEXCOORD, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>( base + offsetof( gles3StreamVert_t, st ) ) );
	glVertexAttribPointer( GLES3_ATTRIB_COLOR, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, reinterpret_cast<const void *>( base + offsetof( gles3StreamVert_t, color ) ) );
	// the next drawVert bind points every attribute again
	gles3Bound.layout = GLES3_LAYOUT_NONE;
	R_GLES3_CommitParms();
	RB_GLES3_CountDraw( numVerts );
	glDrawArrays( mode, 0, numVerts );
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
	if ( r_singleTriangle.GetBool() ) {
		numIndexes = 3;
	}
	RB_GLES3_CountDraw( numIndexes );
	if ( tri->indexCache != NULL && tri->indexCache->vbo != 0 ) {
		const void *offset = vertexCache.Position( tri->indexCache );	// binds GL_ELEMENT_ARRAY_BUFFER
		glDrawElements( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, offset );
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
	glDrawElements( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, reinterpret_cast<const void *>( static_cast<uintptr_t>( offset ) ) );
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

void RB_GLES3_EndGroup( void ) {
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
RB_GLES3_DrawElementsInstanced

The triangles once for every instance: rows holds three vec4 rows of each
instance's model matrix (INSTANCED programs read them as attributes 7..9).
The geometry must be in a vertex buffer of the cache: the rows go through the
backend's stream, which a full one orphans. False: nothing drawn.
====================
*/
bool RB_GLES3_DrawElementsInstanced( const srfTriangles_t *tri, const float *rows, int instances, int numIndexes ) {
	if ( numIndexes < 0 ) {
		numIndexes = tri->numIndexes;
	}
	if ( instances <= 0 || numIndexes <= 0 ) {
		return false;
	}
	const int offset = R_GLES3_Stream( gles3Streams[0], rows, instances * 12 * static_cast<int>( sizeof( float ) ) );
	if ( offset < 0 ) {
		return false;
	}
	const uintptr_t base = static_cast<uintptr_t>( offset );
	for ( int i = 0; i < 3; i++ ) {
		glEnableVertexAttribArray( GLES3_ATTRIB_INSTANCE0 + i );
		glVertexAttribPointer( GLES3_ATTRIB_INSTANCE0 + i, 4, GL_FLOAT, GL_FALSE, 12 * sizeof( float ),
			reinterpret_cast<const void *>( base + i * 4 * sizeof( float ) ) );
		glVertexAttribDivisor( GLES3_ATTRIB_INSTANCE0 + i, 1 );
	}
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
		glDrawElementsInstanced( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, indexOffset, instances );
		drawn = true;
	} else {
		const void *indexes = tri->indexCache != NULL ? vertexCache.Position( tri->indexCache ) : tri->indexes;
		const int indexOffset = indexes != NULL ? R_GLES3_Stream( gles3Streams[1], indexes, numIndexes * sizeof( glIndex_t ) ) : -1;
		if ( indexOffset >= 0 ) {
			glDrawElementsInstanced( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE,
				reinterpret_cast<const void *>( static_cast<uintptr_t>( indexOffset ) ), instances );
			drawn = true;
		}
	}
	for ( int i = 0; i < 3; i++ ) {
		glDisableVertexAttribArray( GLES3_ATTRIB_INSTANCE0 + i );
	}
	return drawn;
}

// the idDrawVerts of the buffer from its start: the merged world (gles3_WorldMerge.cpp)
void RB_GLES3_PointDrawVertsBuffer( GLuint vbo ) {
	if ( gles3Bound.layout == GLES3_LAYOUT_DRAWVERT && gles3Bound.vbo == vbo && gles3Bound.offset == 0
			&& !gles3Bound.texCoordOverridden && !gles3Bound.colorOverridden ) {
		return;
	}
	idVertexCache::BindArrayBuffer( vbo );
	RB_GLES3_PointDrawVerts( vbo, 0 );
}

// the indexes through the backend's stream; false: they did not fit
bool RB_GLES3_DrawStreamIndexes( const glIndex_t *indexes, int numIndexes ) {
	const int offset = R_GLES3_Stream( gles3Streams[1], indexes, numIndexes * sizeof( glIndex_t ) );
	if ( offset < 0 ) {
		return false;
	}
	RB_GLES3_CountDraw( numIndexes );
	glDrawElements( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, reinterpret_cast<const void *>( static_cast<uintptr_t>( offset ) ) );
	return true;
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
		return;
	}
	backEnd.pc.c_shadowElements++;
	backEnd.pc.c_shadowIndexes += numIndexes;
	backEnd.pc.c_shadowVertexes += tri->numVerts;
	R_GLES3_CommitParms();
	RB_GLES3_DrawIndexes( tri, numIndexes );
}

#endif /* OPR06_GLES3 */
