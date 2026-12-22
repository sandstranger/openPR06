/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company. 

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).  

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/




#include "tr_local.h"
#include "RendererUpload.h"

#include <array>
#include <map>
#include <mutex>
#include <string>
#if defined( __ANDROID__ )
#include <dlfcn.h>
#include <unwind.h>
#endif

/*
==================
r_vertexCacheStaticTrace

Who makes the static vertex cache blocks over the next N frames: each is a buffer the render thread creates with
glBufferData at a frame's start (RendererUpload's deferred static buffers) and deletes when the block is freed, so a
block made every frame or every tic is a surface rebuilt that often with its buffer. The callers, three frames above
idVertexCache::Alloc ("librenderer-gles_arm64.so+0x1a2b3c", symbolized offline against the unstripped module), with
their count and bytes, are printed when the frames are over. Android only (the unwinder).
==================
*/
static idCVar r_vertexCacheStaticTrace( "r_vertexCacheStaticTrace", "0", CVAR_RENDERER | CVAR_INTEGER,
	"for the next N frames: the callers of static vertex cache allocations (buffers made with glBufferData every time), "
	"their counts and bytes, printed then; 0 off", 0, 100000 );

struct vertexCacheTraceSite_t {
	int			count;
	int64		bytes;
	bool		indexBuffer;
};
typedef std::array<uintptr_t, 3> vertexCacheTraceKey_t;
static std::mutex &vertexCacheTraceMutex = *new std::mutex;
static std::map<vertexCacheTraceKey_t, vertexCacheTraceSite_t> &vertexCacheTraceSites = *new std::map<vertexCacheTraceKey_t, vertexCacheTraceSite_t>;
static int vertexCacheTraceFramesLeft = 0;
static int vertexCacheTraceFrames = 0;
// what the front end knows of a static block's surface (R_VertexCacheTrace_Note): a key (model, material, vertexes),
// its count and the last frame's ages
struct vertexCacheTraceNote_t {
	int			count;
	idStr		last;
};
static std::map<std::string, vertexCacheTraceNote_t> &vertexCacheTraceNotes = *new std::map<std::string, vertexCacheTraceNote_t>;

// the trace running: the front end notes the surfaces it gives static blocks
bool R_VertexCacheTrace_Active( void ) {
	return vertexCacheTraceFramesLeft > 0;
}

void R_VertexCacheTrace_Note( const char *key, const char *detail ) {
	std::lock_guard<std::mutex> lock( vertexCacheTraceMutex );
	vertexCacheTraceNote_t &note = vertexCacheTraceNotes[key];
	note.count++;
	note.last = detail;
}

#if defined( __ANDROID__ )
struct vertexCacheBacktrace_t {
	uintptr_t	pcs[6];
	int			count;
};

static _Unwind_Reason_Code R_VertexCacheTrace_UnwindFrame( struct _Unwind_Context *context, void *arg ) {
	vertexCacheBacktrace_t *trace = static_cast<vertexCacheBacktrace_t *>( arg );
	const uintptr_t pc = _Unwind_GetIP( context );
	if ( pc != 0 ) {
		trace->pcs[trace->count++] = pc;
	}
	return trace->count < 6 ? _URC_NO_REASON : _URC_END_OF_STACK;
}

static void R_VertexCacheTrace_FormatPc( uintptr_t pc, char *out, int size ) {
	Dl_info info;
	if ( pc != 0 && dladdr( reinterpret_cast<void *>( pc ), &info ) != 0 && info.dli_fname != NULL ) {
		const char *name = strrchr( info.dli_fname, '/' );
		idStr::snPrintf( out, size, "%s+0x%x", name != NULL ? name + 1 : info.dli_fname,
			static_cast<unsigned int>( pc - reinterpret_cast<uintptr_t>( info.dli_fbase ) ) );
	} else {
		idStr::snPrintf( out, size, "0x%llx", static_cast<unsigned long long>( pc ) );
	}
}
#endif

// a static block just made: its callers counted (not inlined: the frames skipped below are this and Alloc)
static __attribute__(( noinline )) void R_VertexCacheTrace_Static( int size, bool indexBuffer ) {
#if defined( __ANDROID__ )
	vertexCacheBacktrace_t trace = {};
	_Unwind_Backtrace( R_VertexCacheTrace_UnwindFrame, &trace );
	// [0] this function, [1] idVertexCache::Alloc, [2..4] its callers
	vertexCacheTraceKey_t key = { 0, 0, 0 };
	for ( int i = 0; i < 3 && i + 2 < trace.count; i++ ) {
		key[i] = trace.pcs[i + 2];
	}
	std::lock_guard<std::mutex> lock( vertexCacheTraceMutex );
	vertexCacheTraceSite_t &site = vertexCacheTraceSites[key];
	site.count++;
	site.bytes += size;
	site.indexBuffer = indexBuffer;
#else
	( void )size;
	( void )indexBuffer;
#endif
}

// once a frame (idVertexCache::EndFrame): the trace begun, counted down, printed
static void R_VertexCacheTrace_EndFrame( void ) {
	if ( vertexCacheTraceFramesLeft == 0 ) {
		if ( r_vertexCacheStaticTrace.GetInteger() > 0 ) {
			std::lock_guard<std::mutex> lock( vertexCacheTraceMutex );
			vertexCacheTraceSites.clear();
			vertexCacheTraceNotes.clear();
			vertexCacheTraceFramesLeft = r_vertexCacheStaticTrace.GetInteger();
			vertexCacheTraceFrames = 0;
			r_vertexCacheStaticTrace.SetInteger( 0 );
			common->Printf( "vertex cache static trace: the next %d frames\n", vertexCacheTraceFramesLeft );
		}
		return;
	}
	vertexCacheTraceFrames++;
	if ( --vertexCacheTraceFramesLeft > 0 ) {
		return;
	}
	std::vector<std::pair<vertexCacheTraceKey_t, vertexCacheTraceSite_t>> sites;
	std::vector<std::pair<std::string, vertexCacheTraceNote_t>> notes;
	{
		std::lock_guard<std::mutex> lock( vertexCacheTraceMutex );
		sites.assign( vertexCacheTraceSites.begin(), vertexCacheTraceSites.end() );
		vertexCacheTraceSites.clear();
		notes.assign( vertexCacheTraceNotes.begin(), vertexCacheTraceNotes.end() );
		vertexCacheTraceNotes.clear();
	}
	std::sort( sites.begin(), sites.end(), []( const auto &a, const auto &b ) { return a.second.count > b.second.count; } );
	int total = 0;
	int64 totalBytes = 0;
	for ( const auto &site : sites ) {
		total += site.second.count;
		totalBytes += site.second.bytes;
	}
	common->Printf( "vertex cache static trace: %d blocks, %lld KB in %d frames (%.1f a frame), %d callers\n", total,
		static_cast<long long>( totalBytes / 1024 ), vertexCacheTraceFrames, vertexCacheTraceFrames > 0 ? total / static_cast<float>( vertexCacheTraceFrames ) : 0.0f,
		static_cast<int>( sites.size() ) );
	for ( size_t i = 0; i < sites.size() && i < 24; i++ ) {
		idStr line = va( "  %6d x %s %8lld KB from", sites[i].second.count, sites[i].second.indexBuffer ? "index " : "vertex",
			static_cast<long long>( sites[i].second.bytes / 1024 ) );
#if defined( __ANDROID__ )
		for ( int k = 0; k < 3; k++ ) {
			char pc[128];
			R_VertexCacheTrace_FormatPc( sites[i].first[k], pc, sizeof( pc ) );
			line += k == 0 ? " " : " <- ";
			line += pc;
		}
#endif
		common->Printf( "%s\n", line.c_str() );
	}
	std::sort( notes.begin(), notes.end(), []( const auto &a, const auto &b ) { return a.second.count > b.second.count; } );
	for ( size_t i = 0; i < notes.size() && i < 24; i++ ) {
		common->Printf( "  %6d x %s (last: %s)\n", notes[i].second.count, notes[i].first.c_str(), notes[i].second.last.c_str() );
	}
}


// The legacy frame-temp arena. OpenGL streams temp allocations through the
// renderer upload ring instead, so only Vulkan fills this: effects, decals,
// deforms and interface geometry of one frame, 1.8 MB of it in a stock
// firefight. An allocation that does not fit takes a heap block of its own.
#ifdef OPENQ4_RENDERER_VK_MODULE
static const int	FRAME_MEMORY_BYTES = 0x800000;
#else
static const int	FRAME_MEMORY_BYTES = 0x200000;
#endif
static const int	EXPAND_HEADERS = 1024;

idCVar idVertexCache::r_showVertexCache( "r_showVertexCache", "0", CVAR_INTEGER|CVAR_RENDERER, "" );
idCVar idVertexCache::r_vertexBufferMegs( "r_vertexBufferMegs", "32", CVAR_INTEGER|CVAR_RENDERER, "" );

idVertexCache		vertexCache;

// shadow copies of the GL array/element buffer bindings so the legacy backend
// can skip redundant glBindBufferARB calls; 0xFFFFFFFF means unknown
static const GLuint VERTCACHE_BIND_UNKNOWN = 0xFFFFFFFFu;
static GLuint vc_boundArrayBuffer = VERTCACHE_BIND_UNKNOWN;
static GLuint vc_boundIndexBuffer = VERTCACHE_BIND_UNKNOWN;

/*
==============
idVertexCache::BindArrayBuffer
==============
*/
void idVertexCache::BindArrayBuffer( GLuint vbo ) {
	if ( glBindBufferARB == NULL ) {
		vc_boundArrayBuffer = VERTCACHE_BIND_UNKNOWN;
		return;
	}
	if ( vbo == vc_boundArrayBuffer && r_useRedundantStateFiltering.GetBool() ) {
		return;
	}
	glBindBufferARB( GL_ARRAY_BUFFER_ARB, vbo );
	vc_boundArrayBuffer = vbo;
}

/*
==============
idVertexCache::BindIndexBuffer
==============
*/
bool idVertexCache::BoundArrayBuffer( unsigned int &vbo ) {
	if ( vc_boundArrayBuffer == VERTCACHE_BIND_UNKNOWN ) {
		return false;
	}
	vbo = vc_boundArrayBuffer;
	return true;
}

void idVertexCache::BindIndexBuffer( GLuint vbo ) {
	if ( glBindBufferARB == NULL ) {
		vc_boundIndexBuffer = VERTCACHE_BIND_UNKNOWN;
		return;
	}
	if ( vbo == vc_boundIndexBuffer && r_useRedundantStateFiltering.GetBool() ) {
		return;
	}
	glBindBufferARB( GL_ELEMENT_ARRAY_BUFFER_ARB, vbo );
	vc_boundIndexBuffer = vbo;
}

/*
==============
idVertexCache::InvalidateBufferBindings
==============
*/
void idVertexCache::InvalidateBufferBindings() {
	vc_boundArrayBuffer = VERTCACHE_BIND_UNKNOWN;
	vc_boundIndexBuffer = VERTCACHE_BIND_UNKNOWN;
}

/*
==============
R_ListVertexCache_f
==============
*/
static void R_ListVertexCache_f( const idCmdArgs &args ) {
	vertexCache.List();
}

// Serial of the last static allocation (vertCache_t::serial).
static unsigned long long vertexCacheAllocSerial = 0;

/*
==============
idVertexCache::ActuallyFree
==============
*/
void idVertexCache::ActuallyFree( vertCache_t *block ) {
	if (!block) {
		common->Error( "idVertexCache Free: NULL pointer" );
	}

	if ( block->user ) {
		// let the owner know we have purged it
		*block->user = NULL;
		block->user = NULL;
	}
	block->serial = 0;
	block->snapshotSource = NULL;

	// temp blocks are in a shared space that won't be freed
	if ( block->tag != TAG_TEMP ) {
		staticAllocTotal -= block->size;
		staticCountTotal--;

		if ( block->vbo ) {
			R_RendererUpload_FreeStaticBuffer( block->vbo, block->size, block->indexBuffer );
		} else if ( block->virtMem ) {
			Mem_Free( block->virtMem );
			block->virtMem = NULL;
		}
	}
	block->tag = TAG_FREE;		// mark as free

	// unlink stick it back on the free list
	block->next->prev = block->prev;
	block->prev->next = block->next;

#if 1
	// stick it on the front of the free list so it will be reused immediately
	block->next = freeStaticHeaders.next;
	block->prev = &freeStaticHeaders;
#else
	// stick it on the back of the free list so it won't be reused soon (just for debugging)
	block->next = &freeStaticHeaders;
	block->prev = freeStaticHeaders.prev;
#endif

	block->next->prev = block;
	block->prev->next = block;
}

/*
==============
idVertexCache::Position

this will be a real pointer with virtual memory,
but it will be an int offset cast to a pointer with
ARB_vertex_buffer_object

The ARB_vertex_buffer_object will be bound
==============
*/
void *idVertexCache::Position( vertCache_t *buffer ) {
	if ( !buffer || buffer->tag == TAG_FREE ) {
		common->FatalError( "idVertexCache::Position: bad vertCache_t" );
	}

	// the ARB vertex object just uses an offset
	if ( buffer->vbo ) {
		if ( r_showVertexCache.GetInteger() == 2 ) {
			if ( buffer->tag == TAG_TEMP ) {
				common->Printf( "GL_ARRAY_BUFFER_ARB = %i + %i (%i bytes)\n", buffer->vbo, buffer->offset, buffer->size ); 
			} else {
				common->Printf( "GL_ARRAY_BUFFER_ARB = %i (%i bytes)\n", buffer->vbo, buffer->size ); 
			}
		}
		if ( buffer->indexBuffer ) {
			BindIndexBuffer( buffer->vbo );
		} else {
			BindArrayBuffer( buffer->vbo );
		}
		return reinterpret_cast<void *>( static_cast<uintptr_t>( buffer->offset ) );
	}

	// Client-memory array and index pointers are only interpreted as CPU
	// addresses when both buffer-object targets are zero. Clear both here:
	// Apple GL 2.1 deliberately uses a CPU-backed cache, r_useIndexBuffers is
	// disabled in that mode, and another pass may still have left an EBO bound.
#ifndef OPENQ4_RENDERER_VK_MODULE
	BindArrayBuffer( 0 );
	BindIndexBuffer( 0 );
#endif

	// virtual memory is a real pointer
	return (void *)((byte *)buffer->virtMem + buffer->offset);
}

void idVertexCache::UnbindIndex() {
	BindIndexBuffer( 0 );
}


//================================================================================

/*
===========
idVertexCache::ReclaimHeaderList

Moves every block on the list back onto freeStaticHeaders without touching GL.
Only valid during a re-Init after the GL context was destroyed: the buffer
names died with the old context, so they are dropped (never glDelete'd or
pooled) and zeroed so Alloc can't recycle a dead name into the new context.
===========
*/
void idVertexCache::ReclaimHeaderList( vertCache_t *list ) {
	while ( list->next != list ) {
		vertCache_t *block = list->next;

		if ( block->user ) {
			// let the owner know we have purged it
			*block->user = NULL;
			block->user = NULL;
		}
		if ( block->virtMem ) {
			Mem_Free( block->virtMem );
			block->virtMem = NULL;
		}
		block->vbo = 0;
		block->tag = TAG_FREE;
		block->serial = 0;
		block->snapshotSource = NULL;

		block->next->prev = block->prev;
		block->prev->next = block->next;

		block->next = freeStaticHeaders.next;
		block->prev = &freeStaticHeaders;
		block->next->prev = block;
		block->prev->next = block;
	}
}

/*
===========
idVertexCache::ReclaimAllHeaders

Called when Init runs again after a full vid_restart. Re-pointing the list
heads would orphan every header in headerAllocator (which never reclaims
nodes), so instead put all blocks back onto the free lists. Headers are never
deallocated and temp headers stay segregated on the dynamic free list, so
stale cache pointers held by tri surfs keep their documented tag-check
behavior (see R_FreeTriSurfVertCache).
===========
*/
void idVertexCache::ReclaimAllHeaders() {
	for ( int slot = 0; slot < NUM_VERTEX_FRAMES; ++slot ) {
		ReclaimHeaderList( &deferredFreeList[slot] );
	}
	ReclaimHeaderList( &staticHeaders );

	// the fixed temp buffer headers were unlinked from the lists at the
	// previous Init, so their next/prev are stale and must not be unlinked
	for ( int i = 0; i < NUM_VERTEX_FRAMES; i++ ) {
		vertCache_t *block = tempBuffers[i];
		if ( block == NULL ) {
			continue;
		}
		if ( block->virtMem ) {
			Mem_Free( block->virtMem );
			block->virtMem = NULL;
		}
		block->vbo = 0;
		block->user = NULL;
		block->tag = TAG_FREE;
		block->serial = 0;
		block->snapshotSource = NULL;
		block->next = freeStaticHeaders.next;
		block->prev = &freeStaticHeaders;
		block->next->prev = block;
		block->prev->next = block;
		tempBuffers[i] = NULL;
	}

	for ( int slot = 0; slot < NUM_VERTEX_FRAMES; ++slot ) {
		RetireFrame( slot );
	}
}

/*
===========
idVertexCache::Init
===========
*/
void idVertexCache::Init() {
	cmdSystem->AddCommand( "listVertexCache", R_ListVertexCache_f, CMD_FL_RENDERER, "lists vertex cache" );

	if ( r_vertexBufferMegs.GetInteger() < 8 ) {
		r_vertexBufferMegs.SetInteger( 8 );
	}

	virtualMemory = false;
	InvalidateBufferBindings();

	// Core and ES contexts have no client-memory vertex path. An archived
	// setting from a compatibility renderer must not select virtual memory
	// and turn every subsequent draw into an invalid buffer access.
	const bool clientMemoryIllegal =
		glConfig.backendCaps.profile == RENDERER_CONTEXT_PROFILE_CORE
		|| glConfig.backendCaps.profile == RENDERER_CONTEXT_PROFILE_ES;
	if ( clientMemoryIllegal && glConfig.ARBVertexBufferObjectAvailable
			&& !r_useVertexBuffers.GetInteger() ) {
		r_useVertexBuffers.SetInteger( 1 );
		common->Printf( "forcing r_useVertexBuffers 1: this profile requires vertex buffers\n" );
	}

	// use ARB_vertex_buffer_object unless explicitly disabled
	if( r_useVertexBuffers.GetInteger() && glConfig.ARBVertexBufferObjectAvailable ) {
		common->Printf( "using ARB_vertex_buffer_object memory\n" );

		// r_useIndexBuffers defaults to 0, so index data normally stays in
		// client memory and glDrawElements receives a real pointer. That is
		// legal in a compatibility context and removed outright in a core
		// profile and in OpenGL ES, where a bound element-array buffer is the
		// only way to draw indexed geometry. Leaving it off there makes every
		// indexed draw fail with GL_INVALID_VALUE and render nothing --
		// measured on game/mcc_1, all 375 forward+ draws submitted with ibo=0
		// and the scene target read back as entirely zero.
#if defined( OPR06_GLES3 )
		// The tile renderer draws a surface whose index list has no buffer from a stream of its own (RB_GLES3_DrawIndexes
		// and its instanced form map it in, unsynchronized): static geometry in index buffers, the rest streamed. All
		// geometry in buffers (2) gave every surface rebuilt every tic one, made with glBufferData and deleted a tic later:
		// the interactions of animated models and of moving entities, 20 a frame on the phone (r_vertexCacheStaticTrace).
		if ( clientMemoryIllegal && r_useIndexBuffers.GetInteger() < 1 ) {
			r_useIndexBuffers.SetInteger( 1 );
			common->Printf( "forcing r_useIndexBuffers 1: static geometry in index buffers, the rest streamed by the GLES3 back end\n" );
		}
#else
		if ( clientMemoryIllegal && r_useIndexBuffers.GetInteger() < 2 ) {
			r_useIndexBuffers.SetInteger( 2 );
			common->Printf( "forcing r_useIndexBuffers 2: this profile cannot draw from client index memory\n" );
		}
#endif
	} else {
		virtualMemory = true;
		r_useIndexBuffers.SetBool( false );
		// Establish the client-memory invariant immediately. Bind helpers are
		// entry-point guarded, so this is also safe on implementations without
		// ARB_vertex_buffer_object.
		BindArrayBuffer( 0 );
		BindIndexBuffer( 0 );
#ifdef OPENQ4_RENDERER_VK_MODULE
		// Vulkan uploads this CPU cache through its own device-buffer rings.
		// The OpenGL client-array fallback warning does not describe that path.
		common->Printf( "using CPU vertex cache for Vulkan upload staging\n" );
#else
		common->Printf( "WARNING: vertex array range in virtual memory (SLOW)\n" );
#endif
	}

	// initialize the cache memory blocks
	if ( tempBuffers[0] == NULL ) {
		freeStaticHeaders.next = freeStaticHeaders.prev = &freeStaticHeaders;
		staticHeaders.next = staticHeaders.prev = &staticHeaders;
		freeDynamicHeaders.next = freeDynamicHeaders.prev = &freeDynamicHeaders;
		for ( int slot = 0; slot < NUM_VERTEX_FRAMES; ++slot ) {
			dynamicHeaders[slot].next = dynamicHeaders[slot].prev = &dynamicHeaders[slot];
			deferredFreeList[slot].next = deferredFreeList[slot].prev = &deferredFreeList[slot];
		}
	} else {
		// a full vid_restart re-runs Init under a fresh GL context
		ReclaimAllHeaders();
	}

	// set up the dynamic frame memory
	frameBytes = FRAME_MEMORY_BYTES;
	staticAllocTotal = 0;
	staticCountTotal = 0;

	for ( int i = 0 ; i < NUM_VERTEX_FRAMES ; i++ ) {
		allocatingTempBuffer = true;	// force the alloc to use GL_STREAM_DRAW_ARB
		Alloc( NULL, frameBytes, &tempBuffers[i] );
		allocatingTempBuffer = false;
		tempBuffers[i]->tag = TAG_FIXED;
		// unlink these from the static list, so they won't ever get purged
		tempBuffers[i]->next->prev = tempBuffers[i]->prev;
		tempBuffers[i]->prev->next = tempBuffers[i]->next;
	}

	if ( R_RendererUpload_DynamicFrameBridgeAvailable() ) {
		common->Printf(
			"vertex cache: frame-temp uploads routed through renderer upload stream (%dKB per frame buffer)\n",
			R_RendererUpload_FrameCapacity() / 1024 );
	}

	EndFrame();
}

/*
===========
idVertexCache::PurgeAll

Used when toggling vertex programs on or off, because
the cached data isn't valid
===========
*/
void idVertexCache::PurgeAll() {
	if ( staticHeaders.next == NULL ) {
		// Init() has never run, so the list sentinels are not self-linked yet.
		// Without this the loop condition is immediately true and ActuallyFree()
		// is handed a NULL block, which raises an error from inside whatever
		// teardown reached us - typically an early-startup fatal error unwinding
		// through idRenderSystem::Shutdown() long before R_InitOpenGL() ran.
		return;
	}
	R_RenderThread_Sync( "vertex cache" );
	while( staticHeaders.next != &staticHeaders ) {
		ActuallyFree( staticHeaders.next );
	}
}

/*
===========
idVertexCache::Shutdown
===========
*/
void idVertexCache::Shutdown() {
	if ( staticHeaders.next == NULL || deferredFreeList[listNum].next == NULL ) {
		// never initialized; the sentinels still hold their zero-initialized
		// static-storage values and there is nothing to free
		return;
	}

	PurgeAll();

	for ( int slot = 0; slot < NUM_VERTEX_FRAMES; ++slot ) {
		RetireFrame( slot );
	}

	for ( int i = 0; i < NUM_VERTEX_FRAMES; i++ ) {
		vertCache_t *block = tempBuffers[i];
		if ( block == NULL ) {
			continue;
		}
		if ( block->vbo ) {
			R_RendererUpload_FreeStaticBuffer( block->vbo, block->size, block->indexBuffer );
		} else if ( block->virtMem ) {
			Mem_Free( block->virtMem );
			block->virtMem = NULL;
		}
		block->tag = TAG_FREE;
		tempBuffers[i] = NULL;
	}

	headerAllocator.Shutdown();
}

/*
===========
idVertexCache::Alloc
===========
*/
void idVertexCache::Alloc( void *data, int size, vertCache_t **buffer, bool indexBuffer ) {
	if ( R_RenderThread_OnRenderThread() && R_RenderThread_FrontEndMayOverlap() ) {
		*buffer = AllocFrameTemp( data, size, indexBuffer );
		return;
	}
	// a frame on the render thread owns the cache lists until it completes
	R_RenderThread_SyncFrontEnd( "vertex cache" );
	vertCache_t	*block;

	if ( size < 0 ) {
		common->Error( "idVertexCache::Alloc: size = %i\n", size );
	}

	// if we can't find anything, it will be NULL
	*buffer = NULL;
	if ( size == 0 ) {
		return;
	}

	// if we don't have any remaining unused headers, allocate some more
	if ( freeStaticHeaders.next == &freeStaticHeaders ) {

		for ( int i = 0; i < EXPAND_HEADERS; i++ ) {
			block = headerAllocator.Alloc();
			memset( block, 0, sizeof( *block ) );
			block->next = freeStaticHeaders.next;
			block->prev = &freeStaticHeaders;
			block->next->prev = block;
			block->prev->next = block;
		}
	}

	// move it from the freeStaticHeaders list to the staticHeaders list
	block = freeStaticHeaders.next;
	block->next->prev = block->prev;
	block->prev->next = block->next;
	block->next = staticHeaders.next;
	block->prev = &staticHeaders;
	block->next->prev = block;
	block->prev->next = block;

	block->size = size;
	block->offset = 0;
	block->tag = TAG_USED;
	// never zero and never repeated, across re-initialization too
	block->serial = ++vertexCacheAllocSerial;
	block->snapshotSource = NULL;

	// save data for debugging
	staticAllocThisFrame += block->size;
	staticCountThisFrame++;
	staticCountTotal++;
	staticAllocTotal += block->size;

	// this will be set to zero when it is purged
	block->user = buffer;
	*buffer = block;

	// allocation doesn't imply used-for-drawing, because at level
	// load time lots of things may be created, but they aren't
	// referenced by the GPU yet, and can be purged if needed.
	block->frameUsed = currentFrame - NUM_VERTEX_FRAMES;

	block->indexBuffer = indexBuffer;
	if ( vertexCacheTraceFramesLeft > 0 ) {
		R_VertexCacheTrace_Static( size, indexBuffer );
	}

	// copy the data (NULL reserves storage without an upload, e.g. compute-written GPU skinning outputs)
	if ( !virtualMemory ) {
		if ( !R_RendererUpload_AllocStaticBuffer( data, size, indexBuffer, allocatingTempBuffer, block->vbo ) ) {
			if ( block->vbo == 0 ) {
				glGenBuffersARB( 1, &block->vbo );
			}
			if ( indexBuffer ) {
				BindIndexBuffer( block->vbo );
				glBufferDataARB( GL_ELEMENT_ARRAY_BUFFER_ARB, (GLsizeiptrARB)size, data, GL_STATIC_DRAW_ARB );
			} else {
				BindArrayBuffer( block->vbo );
				if ( allocatingTempBuffer ) {
					glBufferDataARB( GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)size, data, GL_STREAM_DRAW_ARB );
				} else {
					glBufferDataARB( GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)size, data, GL_STATIC_DRAW_ARB );
				}
			}
			if ( data != NULL ) {
				R_RendererUpload_RecordLegacyUpload( size );
			}
		}
		block->virtMem = NULL;
	} else {
		block->virtMem = Mem_Alloc( size );
		if ( data != NULL ) {
			SIMDProcessor->Memcpy( block->virtMem, data, size );
			R_RendererUpload_RecordLegacyUpload( size );
		}
	}
}

/*
===========
idVertexCache::Touch
===========
*/
void idVertexCache::Touch( vertCache_t *block ) {
	if ( R_RenderThread_OnRenderThread() && R_RenderThread_FrontEndMayOverlap() ) return;
	R_RenderThread_SyncFrontEnd( "vertex cache" );
	if ( !block ) {
		common->Error( "idVertexCache Touch: NULL pointer" );
	}

	if ( block->tag == TAG_FREE ) {
		common->FatalError( "idVertexCache Touch: freed pointer" );
	}
	if ( block->tag == TAG_TEMP ) {
		common->FatalError( "idVertexCache Touch: temporary pointer" );
	}

	// A block Free has already taken waits on the deferred list for its frames
	// to pass, with no owner left to clear. Alloc always records an owner, so
	// none means exactly that. A frame-temp allocation that overflows the temp
	// arena is such a block from birth (AllocFrameTemp), and its caller cannot
	// tell it from a static one: touching it used to pull it off the deferred
	// list back among the static blocks, where nothing ever freed it or its
	// memory again.
	if ( block->user == NULL ) {
		return;
	}

	block->frameUsed = currentFrame;

	// move to the head of the LRU list
	block->next->prev = block->prev;
	block->prev->next = block->next;

	block->next = staticHeaders.next;
	block->prev = &staticHeaders;
	staticHeaders.next->prev = block;
	staticHeaders.next = block;
}

/*
===========
idVertexCache::Free
===========
*/
void idVertexCache::Free( vertCache_t *block ) {
	if ( R_RenderThread_OnRenderThread() && R_RenderThread_FrontEndMayOverlap() ) return;
	R_RenderThread_SyncFrontEnd( "vertex cache" );
	if (!block) {
		return;
	}

	if ( block->tag == TAG_FREE ) {
		common->FatalError( "idVertexCache Free: freed pointer" );
	}
	if ( block->tag == TAG_TEMP ) {
		common->FatalError( "idVertexCache Free: temporary pointer" );
	}

	// this block still can't be purged until the frame count has expired,
	// but it won't need to clear a user pointer when it is
	block->user = NULL;

	block->next->prev = block->prev;
	block->prev->next = block->next;

	block->next = deferredFreeList[listNum].next;
	block->prev = &deferredFreeList[listNum];
	deferredFreeList[listNum].next->prev = block;
	deferredFreeList[listNum].next = block;
}

/*
===========
idVertexCache::FrameTempHeader

The header of a range of this frame's upload stream.
===========
*/
vertCache_t *idVertexCache::FrameTempHeader( unsigned int vbo, int offset, int size, bool indexBuffer ) {
	vertCache_t *block;
	if ( freeDynamicHeaders.next == &freeDynamicHeaders ) {
		for ( int i = 0; i < EXPAND_HEADERS; i++ ) {
			block = headerAllocator.Alloc();
			memset( block, 0, sizeof( *block ) );
			block->next = freeDynamicHeaders.next;
			block->prev = &freeDynamicHeaders;
			block->next->prev = block;
			block->prev->next = block;
		}
	}

	block = freeDynamicHeaders.next;
	block->next->prev = block->prev;
	block->prev->next = block->next;
	block->next = dynamicHeaders[listNum].next;
	block->prev = &dynamicHeaders[listNum];
	block->next->prev = block;
	block->prev->next = block;

	block->size = size;
	block->tag = TAG_TEMP;
	block->serial = 0;
	block->snapshotSource = NULL;
	block->indexBuffer = indexBuffer;
	block->offset = offset;
	block->virtMem = NULL;
	block->vbo = vbo;
	dynamicAllocThisFrame += block->size;
	dynamicCountThisFrame++;
	block->user = NULL;
	block->frameUsed = 0;
	return block;
}

/*
===========
idVertexCache::ReserveFrameTemp
===========
*/
vertCache_t *idVertexCache::ReserveFrameTemp( int size ) {
	if ( R_RenderThread_OnRenderThread() || virtualMemory || size <= 0 ) {
		return NULL;
	}
	R_RenderThread_SyncFrontEnd( "vertex cache" );
	// on a whole vertex: the surfaces skinned in a frame then draw from one binding of the stream
	rendererUploadAllocation_t reserved;
	if ( !R_RendererUpload_ReserveFrameTemp( size, sizeof( idDrawVert ), reserved ) ) {
		return NULL;
	}
	return FrameTempHeader( reserved.vbo, reserved.offset, size, false );
}

/*
===========
idVertexCache::AllocFrameTemp

A frame temp allocation must never be allowed to fail due to overflow.
We can't simply sync with the GPU and overwrite what we have, because
there may still be future references to dynamically created surfaces.
===========
*/
vertCache_t *idVertexCache::AllocFrameTemp( void *data, int size, bool indexBuffer ) {
	if ( R_RenderThread_OnRenderThread() && R_RenderThread_FrontEndMayOverlap() ) {
		if ( size <= 0 ) return NULL;
		vertCache_t *cache = static_cast<vertCache_t *>( R_ClearedFrameAlloc( sizeof( vertCache_t ) ) );
		cache->virtMem = R_FrameAlloc( size );
		if ( data != NULL ) {
			memcpy( cache->virtMem, data, size );
		} else {
			memset( cache->virtMem, 0, size );
		}
		cache->size = size;
		cache->tag = TAG_TEMP;
		cache->indexBuffer = indexBuffer;
		return cache;
	}
	R_RenderThread_SyncFrontEnd( "vertex cache" );
	vertCache_t	*block;

	if ( size < 0 ) {
		common->Error( "idVertexCache::AllocFrameTemp: size = %i\n", size );
	}
	if ( size == 0 ) {
		return NULL;
	}

	rendererUploadAllocation_t uploadAllocation;
	const int alignment = indexBuffer ? 4 : 16;
	if ( R_RendererUpload_AllocFrameTemp( data, size, alignment, uploadAllocation ) ) {
#if !defined( OPR06_GLES3 )
		// Desktop persistent writes are published here. GLES3 batches its
		// persistent-mapped writes and flushes at the geometry consumption boundary.
		R_RendererUpload_FlushFrameWrites();
#endif
		return FrameTempHeader( uploadAllocation.vbo, uploadAllocation.offset, size, indexBuffer );
	}

	// keep legacy temp offsets aligned (4 for index data, 16 for vertex data);
	// every current alloc size is already a multiple of these, so this is a
	// guard rather than a behavior change
	legacyAllocThisFrame = ( legacyAllocThisFrame + alignment - 1 ) & ~( alignment - 1 );

	if ( legacyAllocThisFrame + size > frameBytes ) {
		// if we don't have enough room in the temp block, allocate a static block,
		// but immediately free it so it will get freed at the next frame
		tempOverflow = true;
		R_RendererUpload_RecordLegacyStall();
		Alloc( data, size, &block, indexBuffer );
		Free( block);
		return block;
	}

	// this data is just going on the shared dynamic list

	// if we don't have any remaining unused headers, allocate some more
	if ( freeDynamicHeaders.next == &freeDynamicHeaders ) {

		for ( int i = 0; i < EXPAND_HEADERS; i++ ) {
			block = headerAllocator.Alloc();
			memset( block, 0, sizeof( *block ) );
			block->next = freeDynamicHeaders.next;
			block->prev = &freeDynamicHeaders;
			block->next->prev = block;
			block->prev->next = block;
		}
	}

	// move it from the freeDynamicHeaders list to the dynamicHeaders[listNum] list
	block = freeDynamicHeaders.next;
	block->next->prev = block->prev;
	block->prev->next = block->next;
	block->next = dynamicHeaders[listNum].next;
	block->prev = &dynamicHeaders[listNum];
	block->next->prev = block;
	block->prev->next = block;

	block->size = size;
	block->tag = TAG_TEMP;
	block->serial = 0;
	block->snapshotSource = NULL;
	block->indexBuffer = indexBuffer;
	block->offset = legacyAllocThisFrame;
	legacyAllocThisFrame += block->size;
	dynamicAllocThisFrame += block->size;
	dynamicCountThisFrame++;
	block->user = NULL;
	block->frameUsed = 0;

	// copy the data
	block->virtMem = tempBuffers[listNum]->virtMem;
	block->vbo = tempBuffers[listNum]->vbo;

	if ( block->vbo ) {
		const GLenum target = indexBuffer ? GL_ELEMENT_ARRAY_BUFFER_ARB : GL_ARRAY_BUFFER_ARB;
		if ( indexBuffer ) {
			BindIndexBuffer( block->vbo );
		} else {
			BindArrayBuffer( block->vbo );
		}
		glBufferSubDataARB( target, block->offset, (GLsizeiptrARB)size, data );
	} else {
		SIMDProcessor->Memcpy( (byte *)block->virtMem + block->offset, data, size );
	}
	R_RendererUpload_RecordLegacyUpload( size );

	return block;
}

/*
===========
idVertexCache::EndFrame
===========
*/
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
bool GLimp_ContextCurrentHere( void );	// gl_ContextSDL3.cpp: the context is current on the calling thread
#endif

void idVertexCache::EndFrame() {
	R_VertexCacheTrace_EndFrame();
	// display debug information
	if ( r_showVertexCache.GetBool() ) {
		int	staticUseCount = 0;
		int staticUseSize = 0;

		for ( vertCache_t *block = staticHeaders.next ; block != &staticHeaders ; block = block->next ) {
			if ( block->frameUsed == currentFrame ) {
				staticUseCount++;
				staticUseSize += block->size;
			}
		}

		const char *frameOverflow = tempOverflow ? "(OVERFLOW)" : "";

		common->Printf( "vertex dynamic:%i=%ik%s, static alloc:%i=%ik used:%i=%ik total:%i=%ik\n",
			dynamicCountThisFrame, dynamicAllocThisFrame/1024, frameOverflow,
			staticCountThisFrame, staticAllocThisFrame/1024,
			staticUseCount, staticUseSize/1024,
			staticCountTotal, staticAllocTotal/1024 );
	}

#if 0
	// if our total static count is above our working memory limit, start purging things
	while ( staticAllocTotal > r_vertexBufferMegs.GetInteger() * 1024 * 1024 ) {
		// free the least recently used

	}
#endif

	// Always finish the frame with client-memory-safe bindings. Mixed upload
	// paths can bind a buffer even while the legacy vertex cache is virtual,
	// and redundant-state filtering makes the zero-bind free when already set.
	// Not while the render thread has the frame (r_glRenderThread 2 ends the
	// producer's frame at the hand-off): it has the context, and a staged
	// frame's upload leaves the bindings at zero itself.
#ifndef OPENQ4_RENDERER_VK_MODULE
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
	// and only with the context here: a frame handed over may be done before this runs (in flight no more), its
	// context still the render thread's; a bind then took it back from the main thread (the guard's log, the phone)
	if ( !R_RenderThread_InFlight() && GLimp_ContextCurrentHere() ) {
#else
	if ( !R_RenderThread_InFlight() ) {
#endif
		BindArrayBuffer( 0 );
		BindIndexBuffer( 0 );
	}
#endif


	currentFrame = tr.frameCount;
	listNum = currentFrame % NUM_VERTEX_FRAMES;
	staticAllocThisFrame = 0;
	staticCountThisFrame = 0;
	dynamicAllocThisFrame = 0;
	dynamicCountThisFrame = 0;
	legacyAllocThisFrame = 0;
	tempOverflow = false;

	RetireFrame( listNum );
}

// The producer advances to the other buffer only after that buffer's frame
// has retired. Keep both header lists alive for the same interval as its bytes.
void idVertexCache::RetireFrame( int slot ) {
	// free all the deferred free headers
	while( deferredFreeList[slot].next != &deferredFreeList[slot] ) {
		ActuallyFree( deferredFreeList[slot].next );
	}

	// free all the frame temp headers
	vertCache_t	*block = dynamicHeaders[slot].next;
	if ( block != &dynamicHeaders[slot] ) {
		block->prev = &freeDynamicHeaders;
		dynamicHeaders[slot].prev->next = freeDynamicHeaders.next;
		freeDynamicHeaders.next->prev = dynamicHeaders[slot].prev;
		freeDynamicHeaders.next = block;

		dynamicHeaders[slot].next = dynamicHeaders[slot].prev = &dynamicHeaders[slot];
	}
}

/*
=============
idVertexCache::List
=============
*/
void idVertexCache::List( void ) {
	int	numActive = 0;
	int frameStatic = 0;
	int	totalStatic = 0;

	vertCache_t *block;
	for ( block = staticHeaders.next ; block != &staticHeaders ; block = block->next) {
		numActive++;

		totalStatic += block->size;
		if ( block->frameUsed == currentFrame ) {
			frameStatic += block->size;
		}
	}

	int	numFreeStaticHeaders = 0;
	for ( block = freeStaticHeaders.next ; block != &freeStaticHeaders ; block = block->next ) {
		numFreeStaticHeaders++;
	}

	int	numFreeDynamicHeaders = 0;
	for ( block = freeDynamicHeaders.next ; block != &freeDynamicHeaders ; block = block->next ) {
		numFreeDynamicHeaders++;
	}

	common->Printf( "%i megs working set\n", r_vertexBufferMegs.GetInteger() );
	common->Printf( "%i dynamic temp buffers of %ik\n", NUM_VERTEX_FRAMES, frameBytes / 1024 );
	common->Printf( "%5i active static headers\n", numActive );
	common->Printf( "%5i free static headers\n", numFreeStaticHeaders );
	common->Printf( "%5i free dynamic headers\n", numFreeDynamicHeaders );

	if ( !virtualMemory  ) {
		common->Printf( "Vertex cache is in ARB_vertex_buffer_object memory (FAST).\n");
	} else {
		common->Printf( "Vertex cache is in virtual memory (SLOW)\n" );
	}

	if ( r_useIndexBuffers.GetBool() ) {
		common->Printf( "Index buffers are accelerated.\n" );
	} else {
		common->Printf( "Index buffers are not used.\n" );
	}
}

/*
=============
idVertexCache::IsFast

just for gfxinfo printing
=============
*/
bool idVertexCache::IsFast() {
	if ( virtualMemory ) {
		return false;
	}
	return true;
}
