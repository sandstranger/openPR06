// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The geometry pool and the batches of different geometry

	Instances are draws of one geometry: a room of thirty different models of
	one material is thirty draws however they are instanced. Here such
	surfaces are one glMultiDrawElementsIndirectEXT: a command a geometry,
	its instances' rows found by its base instance (GL_EXT_base_instance),
	both proven by their test when the context was made
	(gles3_Geometry.cpp's R_GLES3_TestMultiDrawIndirect). Without them
	nothing here draws: RB_GLES3_MixedBatches() is false and the passes
	instance and merge as they did.

	One multi draw reads one vertex and one index buffer, and the vertex cache
	gives every static block a buffer of its own. So every static surface a
	view draws, lights or casts with is copied once, GPU to GPU
	(glCopyBufferSubData), into the pool: one buffer of idDrawVerts, one of
	indexes. A block is known by its serial, which no other allocation ever
	has (vertCache_t::serial; the render thread's snapshot copies it with the
	header). It is copied before the view's first pass
	(RB_GLES3_PoolView): a copy between a pass' draws would end the pass on a
	tile GPU. Nothing is ever written where the GPU may be reading (Mali's
	rule): blocks are appended, a full buffer moves whole into a bigger one,
	and one that may not grow starts over in fresh storage, at most every few
	hundred frames. The frame's temporary blocks (posed models, effects) share
	the vertex cache's frame buffer already and stay in it. Some static blocks
	are made anew every frame (the triangles a moving light lights, generated
	surfaces): a block is copied only once a frame after its first still draws
	it, a posed surface's (a model at rest keeps its last pose's) after eight.
	Till then a surface is drawn from its own buffer, its indexes streamed into
	a batch's.

	A batch (RB_GLES3_BeginBatch .. RB_GLES3_EndBatch) is commands over one
	vertex buffer. Where some of their indexes are in another buffer than the
	others' the batch takes all of them through the backend's stream if they
	are few, else a draw a buffer.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include <algorithm>

#include "gles3_local.h"

static idCVar r_gles3GeometryPool( "r_gles3GeometryPool", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: surfaces of different geometry that draw alike go into one multi draw, every static surface "
	"copied once into a buffer they share (needs GL_EXT_multi_draw_indirect and GL_EXT_base_instance, both tested)" );
extern idCVar r_gles3Instancing;
static idCVar r_gles3PoolCopiesPerFrame( "r_gles3PoolCopiesPerFrame", "128", CVAR_RENDERER | CVAR_INTEGER,
	"OpenGL ES 3.2 renderer: the most static blocks copied into the geometry pool in one frame, 0 no limit. Geometry seen "
	"for the first time (a map's start, a new room, a view moved far) gave thousands of copies in one frame (2067 on the "
	"stand at roadhouse); the rest wait for the next frames, drawn from their own buffers as before (the same picture)" );

bool RB_GLES3_MixedBatches( void ) {
	return r_gles3GeometryPool.GetBool() && r_gles3Instancing.GetBool() && RB_GLES3_MultiDrawBaseInstances();
}

/*
===============================================================================

	The pool

===============================================================================
*/
enum {
	GLES3_POOL_VERTS,
	GLES3_POOL_INDEXES,
	GLES3_NUM_POOLS
};

struct gles3Pool_t {
	GLuint	buffer;
	int		storage;		// bytes
	int		used;
	byte *	mapped;			// the index pool on GL_EXT_buffer_storage: mapped for good (RB_GLES3_PoolIndexes)
};

static gles3Pool_t		gles3Pools[GLES3_NUM_POOLS];
static const int		GLES3_POOL_UNIT[GLES3_NUM_POOLS] = { static_cast<int>( sizeof( idDrawVert ) ), static_cast<int>( sizeof( glIndex_t ) ) };
static const int		GLES3_POOL_MIN[GLES3_NUM_POOLS] = { 4 * 1024 * 1024, 1024 * 1024 };
static const int		GLES3_POOL_MAX[GLES3_NUM_POOLS] = { ( sizeof( void * ) >= 8 ? 64 : 32 ) * 1024 * 1024,
	( sizeof( void * ) >= 8 ? 16 : 8 ) * 1024 * 1024 };
static const int		GLES3_POOL_RESTART_FRAMES = 300;
static int				gles3PoolGeneration = -1;
static int				gles3PoolStartFrame = 0;
static bool				gles3PoolFull = false;
static int				gles3PoolEpoch = 0;			// another one each time the pool starts over: every place in it went
static int				gles3PoolWanted = 0;		// bytes of indexes RB_GLES3_PoolIndexes had no room for

// a block's first vertex or index in its pool, by its serial: open addressing, a power of two, half full at most;
// grown, never freed: nothing here may run a destructor at exit()
struct gles3PoolEntry_t {
	unsigned long long	serial;		// 0: free
	int					first;
};
static gles3PoolEntry_t *	gles3PoolTable = NULL;
static int					gles3PoolTableSize = 0;
static int					gles3PoolEntries = 0;

static ID_INLINE unsigned int R_GLES3_PoolSlot( unsigned long long serial ) {
	return static_cast<unsigned int>( ( serial * 0x9E3779B97F4A7C15ull ) >> 32 ) & static_cast<unsigned int>( gles3PoolTableSize - 1 );
}

static int R_GLES3_PoolFind( unsigned long long serial ) {
	if ( gles3PoolEntries == 0 ) {
		return -1;
	}
	for ( unsigned int slot = R_GLES3_PoolSlot( serial ); gles3PoolTable[slot].serial != 0;
			slot = ( slot + 1 ) & static_cast<unsigned int>( gles3PoolTableSize - 1 ) ) {
		if ( gles3PoolTable[slot].serial == serial ) {
			return gles3PoolTable[slot].first;
		}
	}
	return -1;
}

static void R_GLES3_PoolInsert( unsigned long long serial, int first ) {
	if ( ( gles3PoolEntries + 1 ) * 2 > gles3PoolTableSize ) {
		gles3PoolEntry_t *old = gles3PoolTable;
		const int oldSize = gles3PoolTableSize;
		gles3PoolTableSize = Max( 4096, oldSize * 2 );
		gles3PoolTable = static_cast<gles3PoolEntry_t *>( Mem_Alloc( gles3PoolTableSize * sizeof( gles3PoolEntry_t ), MA_RENDER ) );
		memset( gles3PoolTable, 0, gles3PoolTableSize * sizeof( gles3PoolEntry_t ) );
		gles3PoolEntries = 0;
		for ( int i = 0; i < oldSize; i++ ) {
			if ( old[i].serial != 0 ) {
				R_GLES3_PoolInsert( old[i].serial, old[i].first );
			}
		}
		if ( old != NULL ) {
			Mem_Free( old );
		}
	}
	unsigned int slot = R_GLES3_PoolSlot( serial );
	while ( gles3PoolTable[slot].serial != 0 ) {
		slot = ( slot + 1 ) & static_cast<unsigned int>( gles3PoolTableSize - 1 );
	}
	gles3PoolTable[slot].serial = serial;
	gles3PoolTable[slot].first = first;
	gles3PoolEntries++;
}

static void R_GLES3_PoolForget( void ) {
	if ( gles3PoolTable != NULL ) {
		memset( gles3PoolTable, 0, gles3PoolTableSize * sizeof( gles3PoolEntry_t ) );
	}
	gles3PoolEntries = 0;
	gles3PoolFull = false;
	gles3PoolEpoch++;
	gles3PoolWanted = 0;
	for ( int i = 0; i < GLES3_NUM_POOLS; i++ ) {
		gles3Pools[i].buffer = 0;
		gles3Pools[i].storage = 0;
		gles3Pools[i].used = 0;
		gles3Pools[i].mapped = NULL;	// (unmapped with its buffer)
	}
}

void R_GLES3_GeometryPool_PurgeGL( void ) {
	if ( gles3PoolGeneration == tr.glContextGeneration && glConfig.isInitialized ) {
		bool deleted = false;
		for ( int i = 0; i < GLES3_NUM_POOLS; i++ ) {
			if ( gles3Pools[i].buffer != 0 ) {
				// (the draws that read it keep its storage until they are done)
				glDeleteBuffers( 1, &gles3Pools[i].buffer );
				deleted = true;
			}
		}
		if ( deleted ) {
			RB_GLES3_InvalidateGeometryState();		// the array object may name them
		}
	}
	R_GLES3_PoolForget();
}

void R_GLES3_GeometryPool_Shutdown( void ) {
	R_GLES3_PoolForget();	// the context went with its buffers
	gles3PoolGeneration = -1;
}

// room for bytes more: the pool made, or moved whole into a bigger buffer; false: it is as big as it may get
static bool R_GLES3_PoolReserve( int which, int bytes ) {
	gles3Pool_t &pool = gles3Pools[which];
	if ( pool.used + bytes <= pool.storage ) {
		return true;
	}
	int storage = Max( GLES3_POOL_MIN[which], pool.storage );
	while ( storage < pool.used + bytes && storage < GLES3_POOL_MAX[which] ) {
		storage *= 2;
	}
	if ( storage < pool.used + bytes || storage > GLES3_POOL_MAX[which] ) {
		return false;
	}
	GLuint buffer = 0;
	glGenBuffers( 1, &buffer );
	glBindBuffer( GL_COPY_WRITE_BUFFER, buffer );
	// the index pool takes the back end's own lists too (RB_GLES3_PoolIndexes): mapped for good, a write flushed, as the
	// back end's streams; the vertex pool only ever gets GPU copies
	byte *mapped = which == GLES3_POOL_INDEXES && R_GLES3_PersistentStreams() ? R_GLES3_PersistentStorage( GL_COPY_WRITE_BUFFER, storage ) : NULL;
	if ( mapped == NULL ) {
		if ( which == GLES3_POOL_INDEXES && R_GLES3_PersistentStreams() ) {
			glDeleteBuffers( 1, &buffer );		// (storage refused: a buffer of the plain kind)
			glGenBuffers( 1, &buffer );
			glBindBuffer( GL_COPY_WRITE_BUFFER, buffer );
		}
		glBufferData( GL_COPY_WRITE_BUFFER, storage, NULL, GL_STATIC_DRAW );
	}
	if ( pool.buffer != 0 ) {
		if ( pool.used > 0 ) {
			glBindBuffer( GL_COPY_READ_BUFFER, pool.buffer );
			glCopyBufferSubData( GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, pool.used );
		}
		glDeleteBuffers( 1, &pool.buffer );
		RB_GLES3_InvalidateGeometryState();
	}
	pool.buffer = buffer;
	pool.storage = storage;
	pool.mapped = mapped;
	return true;
}

// the copies of this frame (r_gles3PoolCopiesPerFrame)
static int gles3PoolCopiesFrame = -1;
static int gles3PoolCopiesThisFrame = 0;

static void R_GLES3_PoolBlock( const vertCache_t *cache, int which ) {
	if ( cache == NULL || cache->vbo == 0 || cache->serial == 0 || cache->tag == TAG_FREE || cache->offset < 0 || cache->size <= 0
			|| R_GLES3_PoolFind( cache->serial ) >= 0 ) {
		return;
	}
	if ( gles3PoolCopiesFrame != backEnd.frameCount ) {
		gles3PoolCopiesFrame = backEnd.frameCount;
		gles3PoolCopiesThisFrame = 0;
	}
	const int budget = r_gles3PoolCopiesPerFrame.GetInteger();
	if ( budget > 0 && gles3PoolCopiesThisFrame >= budget ) {
		return;	// next frame: the surface draws from its own buffer till then
	}
	const int unit = GLES3_POOL_UNIT[which];
	const int bytes = ( cache->size + unit - 1 ) / unit * unit;
	if ( !R_GLES3_PoolReserve( which, bytes ) ) {
		gles3PoolFull = true;
		return;
	}
	gles3Pool_t &pool = gles3Pools[which];
	glBindBuffer( GL_COPY_READ_BUFFER, cache->vbo );
	glBindBuffer( GL_COPY_WRITE_BUFFER, pool.buffer );
	glCopyBufferSubData( GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, cache->offset, pool.used, cache->size );
	R_GLES3_PoolInsert( cache->serial, pool.used / unit );
	pool.used += bytes;
	gles3FrameStats.poolCopies++;
	gles3PoolCopiesThisFrame++;
}

// whether a block has lasted frames: the frame it was first seen in, by its serial. A block that has gone from view for
// long, or whose place others took, starts over
bool R_GLES3_PoolBlockLasts( unsigned long long serial, int frames ) {
	static const int SETS = 2048;
	static const int WAYS = 4;
	struct seen_t {
		unsigned long long	serial;
		int					first;
		int					last;
	};
	static seen_t seen[SETS][WAYS];
	seen_t *set = seen[ static_cast<int>( ( serial * 0x9E3779B97F4A7C15ull ) >> 53 ) ];
	seen_t *oldest = &set[0];
	for ( int i = 0; i < WAYS; i++ ) {
		if ( set[i].serial == serial && backEnd.frameCount >= set[i].first ) {
			set[i].last = backEnd.frameCount;
			return backEnd.frameCount - set[i].first >= frames;
		}
		if ( set[i].last < oldest->last || backEnd.frameCount < set[i].last ) {
			oldest = &set[i];
		}
	}
	oldest->serial = serial;
	oldest->first = oldest->last = backEnd.frameCount;
	return false;
}

// a surface's static blocks
static void R_GLES3_PoolTri( const srfTriangles_t *tri ) {
	if ( tri == NULL || tri->numIndexes <= 0 || tri->ambientCache == NULL || tri->ambientCache->serial == 0 ) {
		return;
	}
#if defined( _MD5R_SUPPORT ) || defined( Q4SDK_MD5R )
	if ( tri->primBatchMesh != NULL ) {
		return;
	}
#endif
	const unsigned long long verts = tri->ambientCache->serial;
	if ( R_GLES3_PoolFind( verts ) < 0 ) {
		const bool posed = tri->deformedSurface || ( tri->ambientSurface != NULL && tri->ambientSurface->deformedSurface );
		if ( !R_GLES3_PoolBlockLasts( verts, posed ? 8 : 1 ) ) {
			return;
		}
		R_GLES3_PoolBlock( tri->ambientCache, GLES3_POOL_VERTS );
	}
	if ( tri->indexCache != NULL && tri->indexCache->serial != 0 && R_GLES3_PoolFind( tri->indexCache->serial ) < 0
			&& R_GLES3_PoolBlockLasts( tri->indexCache->serial, 1 ) ) {
		R_GLES3_PoolBlock( tri->indexCache, GLES3_POOL_INDEXES );
	}
}

static void R_GLES3_PoolChain( const drawSurf_t *surf ) {
	for ( ; surf != NULL; surf = surf->nextOnLight ) {
		R_GLES3_PoolTri( surf->geo );
	}
}

/*
====================
RB_GLES3_PoolView

Before the view's first pass: what it draws, lights and casts with into the
pool. A few table lookups a surface once they are there.
====================
*/
void RB_GLES3_PoolView( const viewDef_t *view ) {
	if ( view == NULL || view->viewEntitys == NULL || !RB_GLES3_MixedBatches() ) {
		return;
	}
	if ( gles3PoolGeneration != tr.glContextGeneration ) {
		R_GLES3_PoolForget();
		gles3PoolGeneration = tr.glContextGeneration;
		gles3PoolStartFrame = backEnd.frameCount;
	}
	if ( gles3PoolFull && ( backEnd.frameCount - gles3PoolStartFrame >= GLES3_POOL_RESTART_FRAMES
			|| backEnd.frameCount < gles3PoolStartFrame ) ) {
		// full of what earlier views drew: what this one draws, in fresh storage
		R_GLES3_GeometryPool_PurgeGL();
		gles3PoolStartFrame = backEnd.frameCount;
	}
	if ( gles3PoolWanted > 0 ) {
		gles3PoolFull |= !R_GLES3_PoolReserve( GLES3_POOL_INDEXES, gles3PoolWanted );
		gles3PoolWanted = 0;
	}
	for ( int i = 0; i < view->numDrawSurfs; i++ ) {
		R_GLES3_PoolTri( view->drawSurfs[i]->geo );
	}
	for ( const viewLight_t *vLight = view->viewLights; vLight != NULL; vLight = vLight->next ) {
		R_GLES3_PoolChain( vLight->localInteractions );
		R_GLES3_PoolChain( vLight->globalInteractions );
		R_GLES3_PoolChain( vLight->globalShadowMapCasters );
		R_GLES3_PoolChain( vLight->localShadowMapCasters );
		R_GLES3_PoolChain( vLight->globalShadowMapDynamicCasters );
		R_GLES3_PoolChain( vLight->localShadowMapDynamicCasters );
	}
}

int RB_GLES3_PoolEpoch( void ) {
	return gles3PoolEpoch;
}

/*
====================
RB_GLES3_PoolIndexes

A list of the back end's own that lasts (the multi light draws' triangles of
the same lights), over a pooled surface's vertexes, into the pool: written
where nothing was before (unsynchronized, as the streams: no GPU reads there
yet), so it may come between a pass' draws. Its first index; -1: no room till
the next view's pass over the pool (the caller streams it meanwhile). It
stays till RB_GLES3_PoolEpoch is another.
====================
*/
int RB_GLES3_PoolIndexes( const glIndex_t *indexes, int numIndexes ) {
	gles3Pool_t &pool = gles3Pools[GLES3_POOL_INDEXES];
	const int bytes = numIndexes * static_cast<int>( sizeof( glIndex_t ) );
	if ( pool.buffer == 0 || bytes <= 0 || pool.used + bytes > pool.storage ) {
		gles3PoolWanted += Max( bytes, 0 );
		return -1;
	}
	glBindBuffer( GL_COPY_WRITE_BUFFER, pool.buffer );
	if ( pool.mapped != NULL ) {
		// where nothing was written yet: no fence to wait for, the write flushed for the draws after it
		memcpy( pool.mapped + pool.used, indexes, bytes );
		glFlushMappedBufferRange( GL_COPY_WRITE_BUFFER, pool.used, bytes );
	} else {
		void *mapped = glMapBufferRange( GL_COPY_WRITE_BUFFER, pool.used, bytes, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT );
		if ( mapped == NULL ) {
			return -1;
		}
		memcpy( mapped, indexes, bytes );
		glUnmapBuffer( GL_COPY_WRITE_BUFFER );
	}
	const int first = pool.used / static_cast<int>( sizeof( glIndex_t ) );
	pool.used += bytes;
	gles3FrameStats.poolCopies++;
	return first;
}

GLuint RB_GLES3_PoolIndexBuffer( void ) {
	return gles3Pools[GLES3_POOL_INDEXES].buffer;
}

// where a batch finds the surface: its vertexes' buffer (the pool, or the cache's own) and its indexes'; false: it is in none
bool RB_GLES3_GeoPlace( const srfTriangles_t *tri, gles3GeoPlace_t &place ) {
	if ( !RB_GLES3_GeometryInstanceable( tri ) || tri->ambientCache->offset < 0 ) {
		return false;
	}
	const vertCache_t *verts = tri->ambientCache;
	const int base = verts->serial != 0 ? R_GLES3_PoolFind( verts->serial ) : -1;
	if ( base >= 0 ) {
		place.vbo = gles3Pools[GLES3_POOL_VERTS].buffer;
		place.phase = 0;
		place.baseVertex = base;
	} else {
		place.vbo = verts->vbo;
		place.phase = verts->offset % static_cast<int>( sizeof( idDrawVert ) );
		place.baseVertex = verts->offset / static_cast<int>( sizeof( idDrawVert ) );
	}
	place.ibo = 0;
	place.firstIndex = 0;
	const vertCache_t *indexes = tri->indexCache;
	if ( indexes != NULL && indexes->vbo != 0 && indexes->offset >= 0 ) {
		const int first = indexes->serial != 0 ? R_GLES3_PoolFind( indexes->serial ) : -1;
		if ( first >= 0 ) {
			place.ibo = gles3Pools[GLES3_POOL_INDEXES].buffer;
			place.firstIndex = first;
		} else if ( ( indexes->serial == 0 || tri->indexes == NULL ) && indexes->offset % static_cast<int>( sizeof( glIndex_t ) ) == 0 ) {
			// (a static block that is not in the pool is in a buffer by itself: its indexes are rather streamed)
			place.ibo = indexes->vbo;
			place.firstIndex = indexes->offset / static_cast<int>( sizeof( glIndex_t ) );
		}
	}
	return place.ibo != 0 || tri->indexes != NULL;
}

/*
===============================================================================

	A batch

===============================================================================
*/
struct gles3BatchCommand_t {
	GLuint				ibo;			// 0: indexes
	int					firstIndex;
	int					numIndexes;
	int					baseVertex;
	int					firstInstance;
	int					numInstances;
	const glIndex_t *	indexes;		// in CPU memory, till the batch is drawn; NULL: in a buffer alone
};

// grown, never freed
static gles3BatchCommand_t *	gles3BatchCommands = NULL;
static int						gles3BatchCommandCapacity = 0;
static int						gles3NumBatchCommands = 0;
static float *					gles3BatchRows = NULL;
static int						gles3BatchRowCapacity = 0;		// floats
static int						gles3NumBatchInstances = 0;
static int						gles3BatchNextInstance = 0;		// the next command's first
static glIndex_t *				gles3BatchStreamed = NULL;
static int						gles3BatchStreamedCapacity = 0;
static GLuint					gles3BatchVbo = 0;
static int						gles3BatchPhase = 0;
static int						gles3BatchVec4s = 3;
static bool						gles3BatchOrdered = false;
// what one draw takes: the stream's allocations are 2 MB at most
static const int				GLES3_BATCH_ROW_BYTES = 1024 * 1024;
static const int				GLES3_BATCH_COMMANDS = 16384;
static const int				GLES3_BATCH_STREAM_INDEXES = 64 * 1024;		// rather streamed than another draw
static const int				GLES3_BATCH_MAX_INDEXES = ( 2 * 1024 * 1024 ) / static_cast<int>( sizeof( glIndex_t ) ) - 64;

template<typename T>
static void R_GLES3_GrowBatch( T *&array, int &capacity, int used, int needed ) {
	if ( needed <= capacity ) {
		return;
	}
	const int grown = Max( needed, Max( 1024, capacity * 2 ) );
	T *fresh = static_cast<T *>( Mem_Alloc( grown * sizeof( T ), MA_RENDER ) );
	if ( array != NULL ) {
		if ( used > 0 ) {
			memcpy( fresh, array, used * sizeof( T ) );
		}
		Mem_Free( array );
	}
	array = fresh;
	capacity = grown;
}

// ordered: the commands are drawn in the order they came (blended surfaces)
void RB_GLES3_BeginBatch( const gles3GeoPlace_t &place, int vec4s, bool ordered ) {
	gles3NumBatchCommands = 0;
	gles3NumBatchInstances = 0;
	gles3BatchNextInstance = 0;
	gles3BatchVbo = place.vbo;
	gles3BatchPhase = place.phase;
	gles3BatchVec4s = vec4s;
	gles3BatchOrdered = ordered;
}

// count instances more for the next command: their rows, the batch's vec4s vec4 each, to fill at once
float *RB_GLES3_BatchInstances( int count ) {
	const int stride = gles3BatchVec4s * 4;
	R_GLES3_GrowBatch( gles3BatchRows, gles3BatchRowCapacity, gles3NumBatchInstances * stride, ( gles3NumBatchInstances + count ) * stride );
	float *rows = gles3BatchRows + gles3NumBatchInstances * stride;
	gles3NumBatchInstances += count;
	return rows;
}

// a list over the place's vertexes for the instances added since the last command: in the place's index buffer, or (ibo 0)
// in CPU memory, where it stays till the batch is drawn
void RB_GLES3_BatchList( const gles3GeoPlace_t &place, const glIndex_t *indexes, int numIndexes ) {
	const int instances = gles3NumBatchInstances - gles3BatchNextInstance;
	if ( instances > 0 && numIndexes > 0 ) {
		R_GLES3_GrowBatch( gles3BatchCommands, gles3BatchCommandCapacity, gles3NumBatchCommands, gles3NumBatchCommands + 1 );
		gles3BatchCommand_t &command = gles3BatchCommands[ gles3NumBatchCommands++ ];
		command.ibo = place.ibo;
		command.firstIndex = place.firstIndex;
		command.numIndexes = numIndexes;
		command.baseVertex = place.baseVertex;
		command.firstInstance = gles3BatchNextInstance;
		command.numInstances = instances;
		command.indexes = indexes;
	}
	gles3BatchNextInstance = gles3NumBatchInstances;
}

// the surface's triangles for them
void RB_GLES3_BatchCommand( const srfTriangles_t *tri, const gles3GeoPlace_t &place ) {
	RB_GLES3_BatchList( place, tri->indexes, tri->numIndexes );
}

// commands [first, last), one index buffer's; or streamed, their indexes through the stream in one piece
static void RB_GLES3_DrawBatchRun( int first, int last, int firstInstance, int rowsOffset, bool streamed ) {
	static gles3DrawCommand_t *commands = NULL;		// grown, never freed
	static int commandCapacity = 0;
	R_GLES3_GrowBatch( commands, commandCapacity, 0, last - first );
	GLuint ibo = gles3BatchCommands[first].ibo;
	int streamedFirst = 0;
	if ( streamed ) {
		int numIndexes = 0;
		for ( int i = first; i < last; i++ ) {
			numIndexes += gles3BatchCommands[i].numIndexes;
		}
		R_GLES3_GrowBatch( gles3BatchStreamed, gles3BatchStreamedCapacity, 0, numIndexes );
		glIndex_t *out = gles3BatchStreamed;
		for ( int i = first; i < last; i++ ) {
			memcpy( out, gles3BatchCommands[i].indexes, gles3BatchCommands[i].numIndexes * sizeof( glIndex_t ) );
			out += gles3BatchCommands[i].numIndexes;
		}
		const int offset = RB_GLES3_StreamIndexes( gles3BatchStreamed, numIndexes, ibo );
		if ( offset < 0 ) {
			return;		// (one surface of more indexes than the stream takes: drawn by no path of the backend's)
		}
		streamedFirst = offset / static_cast<int>( sizeof( glIndex_t ) );
	}
	for ( int i = first; i < last; i++ ) {
		const gles3BatchCommand_t &command = gles3BatchCommands[i];
		gles3DrawCommand_t &draw = commands[ i - first ];
		draw.count = static_cast<GLuint>( command.numIndexes );
		draw.instanceCount = static_cast<GLuint>( command.numInstances );
		draw.firstIndex = static_cast<GLuint>( streamed ? streamedFirst : command.firstIndex );
		draw.baseVertex = command.baseVertex;
		draw.baseInstance = static_cast<GLuint>( command.firstInstance - firstInstance );
		streamedFirst += command.numIndexes;
	}
	RB_GLES3_DrawInstanceCommands( ibo, commands, last - first, rowsOffset, gles3BatchVec4s );
}

/*
====================
RB_GLES3_EndBatch

The batch drawn with the program in use, its parms committed: one multi draw,
but for what one cannot take (more instances than a stream allocation, long
index lists in different buffers).
====================
*/
void RB_GLES3_EndBatch( void ) {
	if ( gles3NumBatchCommands == 0 ) {
		return;
	}
	const int stride = gles3BatchVec4s * 4 * static_cast<int>( sizeof( float ) );
	const int maxInstances = GLES3_BATCH_ROW_BYTES / stride;
	RB_GLES3_PointDrawVertsBuffer( gles3BatchVbo, gles3BatchPhase );
	R_GLES3_CommitParms();
	for ( int first = 0; first < gles3NumBatchCommands; ) {
		// the commands whose instances one stream allocation takes
		const int firstInstance = gles3BatchCommands[first].firstInstance;
		int last = first + 1;
		while ( last < gles3NumBatchCommands && last - first < GLES3_BATCH_COMMANDS
				&& gles3BatchCommands[last].firstInstance + gles3BatchCommands[last].numInstances - firstInstance <= maxInstances ) {
			last++;
		}
		const gles3BatchCommand_t &end = gles3BatchCommands[ last - 1 ];
		const int rowsOffset = RB_GLES3_StreamInstances( gles3BatchRows + firstInstance * gles3BatchVec4s * 4,
			( end.firstInstance + end.numInstances - firstInstance ) * stride );
		if ( rowsOffset < 0 ) {
			first = last;	// (cannot be: one geometry of more instances than the stream takes)
			continue;
		}
		bool oneBuffer = true;
		bool cpuIndexes = true;
		int numIndexes = 0;
		for ( int i = first; i < last; i++ ) {
			const gles3BatchCommand_t &command = gles3BatchCommands[i];
			oneBuffer = oneBuffer && command.ibo != 0 && command.ibo == gles3BatchCommands[first].ibo;
			cpuIndexes = cpuIndexes && command.indexes != NULL;
			numIndexes += command.numIndexes;
		}
		if ( oneBuffer ) {
			RB_GLES3_DrawBatchRun( first, last, firstInstance, rowsOffset, false );
		} else if ( cpuIndexes && numIndexes <= GLES3_BATCH_STREAM_INDEXES ) {
			RB_GLES3_DrawBatchRun( first, last, firstInstance, rowsOffset, true );
		} else {
			// a draw a buffer, those in none through the stream
			if ( !gles3BatchOrdered ) {
				std::stable_sort( gles3BatchCommands + first, gles3BatchCommands + last,
					[]( const gles3BatchCommand_t &x, const gles3BatchCommand_t &y ) { return x.ibo < y.ibo; } );
			}
			for ( int run = first; run < last; ) {
				const GLuint ibo = gles3BatchCommands[run].ibo;
				int next = run + 1;
				int runIndexes = gles3BatchCommands[run].numIndexes;
				while ( next < last && gles3BatchCommands[next].ibo == ibo
						&& ( ibo != 0 || runIndexes + gles3BatchCommands[next].numIndexes <= GLES3_BATCH_MAX_INDEXES ) ) {
					runIndexes += gles3BatchCommands[next].numIndexes;
					next++;
				}
				RB_GLES3_DrawBatchRun( run, next, firstInstance, rowsOffset, ibo == 0 );
				run = next;
			}
		}
		first = last;
	}
	gles3NumBatchCommands = 0;
}

#endif /* OPR06_GLES3 */
