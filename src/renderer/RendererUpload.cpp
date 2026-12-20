// Copyright (C) 2004 Id Software, Inc.
//

#include "tr_local.h"
#include "RendererUpload.h"
#include "RendererMetrics.h"
#include "GLStateCache.h"
#include "GpuSkinning.h"
#include "RendererResourceSettings.h"
#include <atomic>
#include <functional>
#include <limits>

#if defined( OPR06_GL_RENDER_THREAD_MODULE )
extern idCVar r_glRenderThread;	// gl_RenderThread.cpp
extern bool R_GLRenderThread_RunOnThreadWithContext( const std::function<void()> &fn, const char *reason );
#endif

// -1: automatic (Mali uses explicit flush; other GPUs prefer coherent mapping),
//  0: explicit flush, 1: coherent mapping.
idCVar r_rendererUploadPersistentCoherent(
	"r_rendererUploadPersistentCoherent", "0",
	CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER,
	"persistent upload visibility: 0 explicit flush (default), 1 coherent, -1 auto" );

static const int RENDERER_UPLOAD_MIN_FRAME_BUFFERS = 3;
static const int RENDERER_UPLOAD_GLES3_FRAME_BUFFERS = 4;
static const int RENDERER_UPLOAD_MIN_MEGS = 1;
static const int RENDERER_UPLOAD_MAX_MEGS = 128;
static const uint64_t RENDERER_UPLOAD_INVALID_FRAME = ~static_cast<uint64_t>( 0 );
// A slot's fence is waited in 50 ms steps until the GPU is done with the slot: its storage is rewritten right after.
// (Doom 3 BFG gave up after 16 + 50 ms and overwrote vertex and index data the GPU could still be reading; a3dbecc0a
// copied that, before it a glFinish drained everything.) No flush: a frame's fence goes after its swap and is flushed by
// the next one (Presented), long before the slot comes back; one no swap followed yet (a capture's stream, a fence just
// made for recovery) is waited for with GL_SYNC_FLUSH_COMMANDS_BIT, without which it could never signal.
static const GLuint64 RENDERER_UPLOAD_FENCE_WAIT_NS = 50000000ull;
static const int RENDERER_UPLOAD_FENCE_WARN_STEPS = 20;	// a warning after a second, the wait goes on

// buffer-name pool limits: per-frame regenerated surfaces are tens to a few
// hundred KB, so a generous per-buffer cap keeps PurgeAll's world-sized
// buffers from pinning storage in the pool
static const int RENDERER_UPLOAD_POOL_MAX_NAMES = 256;
static const int RENDERER_UPLOAD_POOL_MAX_BUFFER_BYTES = 4 << 20;
static const int RENDERER_UPLOAD_POOL_MAX_TOTAL_BYTES = 32 << 20;

static idUploadManager rg_uploadManager;
static std::atomic<uint64_t> rg_uploadStorageGeneration{1};

// Upload-frame admission is closed synchronously before renderer teardown.
// FatalError can call Shutdown from inside BeginFrame, so this must never wait
// for an active acquire: that acquire is suspended on the very stack doing
// the shutdown. Frontend frame recording and renderer teardown are serialized
// on the engine thread; the atomic also rejects any later BeginFrame entry.
static std::atomic<bool> rg_uploadFrameAdmissionOpen{false};

void R_RendererUpload_BeginShutdown( void ) {
	rg_uploadFrameAdmissionOpen.store( false, std::memory_order_release );
}

static void R_RendererUpload_EnableFrameAdmission() {
	rg_uploadFrameAdmissionOpen.store( true, std::memory_order_release );
}

static uint64_t R_RendererUpload_NextStorageGeneration() {
	uint64_t value = rg_uploadStorageGeneration.load();
	while (value != (std::numeric_limits<uint64_t>::max)()) {
		if (rg_uploadStorageGeneration.compare_exchange_weak(value, value + 1)) return value;
	}
	return 0;
}

static bool R_RendererUpload_DefaultCoherentMapping() {
#if defined( OPR06_GLES3 )
	const char *renderer = reinterpret_cast<const char *>( glGetString( GL_RENDERER ) );
	// Coherent mappings have been a slower path on Mali in this tile renderer.
	// Keep the BFG-style explicit-flush path there; use coherent writes elsewhere.
	if ( renderer != NULL && idStr::FindText( renderer, "Mali", false ) >= 0 ) {
		return false;
	}
#endif
	return true;
}

// Drain a bounded number of native errors. They are failures for this storage
// operation, including pre-existing errors; none may turn into a ready receipt.
static bool R_RendererUpload_StorageErrorsClear() {
	bool clean = true;
	for (int i = 0; i < 32; ++i) {
		if (glGetError() == GL_NO_ERROR) return clean;
		clean = false;
	}
	return false;
}

static bool R_RendererUpload_BoundStorageMatches(int expectedBytes) {
	if (glGetBufferParameterivARB == NULL || expectedBytes <= 0) return false;
	GLint actualBytes = 0;
	glGetBufferParameterivARB(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &actualBytes);
	return R_RendererUpload_StorageErrorsClear() && actualBytes == expectedBytes;
}

static void R_RendererUpload_DeleteBufferName( unsigned int &vbo ) {
	if ( vbo == 0 ) {
		return;
	}
	// Without a context the name already died with it. ShutdownOpenGL leaves the
	// vertex cache's names behind (a client that became a dedicated server), and
	// renderer Shutdown frees them later; a GL call there has no context to use.
	if ( glConfig.isInitialized && glDeleteBuffersARB != NULL ) {
		glDeleteBuffersARB( 1, &vbo );
	}
	vbo = 0;
}

idBufferAllocator::idBufferAllocator()
	: pooledBytes( 0 )
	, capacityBytes( 0 )
	, frameStaticUploadBytes( 0 )
	, frameStaticAllocations( 0 )
	, staticBuffersLive( 0 )
	, staticBytesLive( 0 )
	, persistentMapped( false ) {
}

void idBufferAllocator::Init( int bytes, bool persistent ) {
	capacityBytes = bytes;
	frameStaticUploadBytes = 0;
	frameStaticAllocations = 0;
	staticBuffersLive = 0;
	staticBytesLive = 0;
	persistentMapped = persistent;
	// drop (do NOT glDelete) any leftover pooled names: a fresh Init may run
	// under a new GL context where the old names are meaningless
	for ( int i = 0; i < 2; i++ ) {
		pooledNames[i].SetNum( 0, false );
		pooledSizes[i].SetNum( 0, false );
	}
	pooledBytes = 0;
	std::lock_guard<std::mutex> lock( deferredMutex );
	deferredOps.clear();
	freshNames.clear();
}

void idBufferAllocator::Shutdown( void ) {
	// the GL context is still current here (upload shutdown precedes
	// GLimp_Shutdown in both the vid_restart and full shutdown paths)
	deferred = false;
	ExecuteDeferred();
	{
		std::lock_guard<std::mutex> lock( deferredMutex );
		for ( size_t i = 0; i < freshNames.size(); ++i ) {
			R_RendererUpload_DeleteBufferName( freshNames[i] );
		}
		freshNames.clear();
	}
	DrainPool();
	capacityBytes = 0;
	frameStaticUploadBytes = 0;
	frameStaticAllocations = 0;
	staticBuffersLive = 0;
	staticBytesLive = 0;
	persistentMapped = false;
}

bool idBufferAllocator::PoolEnabled( void ) const {
	return r_rendererUploadBufferPool.GetBool();
}

void idBufferAllocator::DrainPool( void ) {
	bool deletedAny = false;
	for ( int i = 0; i < 2; i++ ) {
		for ( int j = 0; j < pooledNames[i].Num(); j++ ) {
			unsigned int vbo = pooledNames[i][j];
			R_RendererUpload_DeleteBufferName( vbo );
			deletedAny = true;
		}
		pooledNames[i].SetNum( 0, false );
		pooledSizes[i].SetNum( 0, false );
	}
	if ( deletedAny ) {
		// deleting bound buffers implicitly resets the GL binding to zero
		idVertexCache::InvalidateBufferBindings();
		R_GLStateCache_InvalidateBufferBinding( GL_ARRAY_BUFFER, "renderer upload pool drain" );
		R_GLStateCache_InvalidateBufferBinding( GL_ELEMENT_ARRAY_BUFFER, "renderer upload pool drain" );
	}
	pooledBytes = 0;
}

void idBufferAllocator::BeginFrame( void ) {
	frameStaticUploadBytes = 0;
	frameStaticAllocations = 0;
	// eager drain when the pool cvar was switched off, so the rollback /
	// A-B toggle takes effect immediately instead of waiting for the next
	// static allocation (the GL context is current here)
	if ( !PoolEnabled() && ( pooledNames[0].Num() + pooledNames[1].Num() ) > 0 ) {
		DrainPool();
	}
}

bool idBufferAllocator::AllocStaticBuffer( void *data, int bytes, bool indexBuffer, bool streamDraw, unsigned int &vbo ) {
	if ( bytes <= 0 ) {
		return false;
	}

	const bool newlyAllocated = ( vbo == 0 );
	if ( DeferNow() ) {
		// another thread has the context: no GL here (SetDeferred)
		if ( newlyAllocated ) {
			const int pool = indexBuffer ? 1 : 0;
			const int numPooled = pooledNames[pool].Num();
			if ( numPooled > 0 ) {
				vbo = pooledNames[pool][numPooled - 1];
				pooledBytes -= pooledSizes[pool][numPooled - 1];
				pooledNames[pool].SetNum( numPooled - 1, false );
				pooledSizes[pool].SetNum( numPooled - 1, false );
			} else {
				std::lock_guard<std::mutex> lock( deferredMutex );
				if ( freshNames.empty() ) {
					return false;	// the caller creates it with GL, which takes the context
				}
				vbo = freshNames.back();
				freshNames.pop_back();
			}
			staticBuffersLive++;
		}
		deferredOp_t op;
		op.vbo = vbo;
		op.bytes = bytes;
		op.indexBuffer = indexBuffer;
		op.streamDraw = streamDraw;
		op.remove = false;
		if ( data != NULL ) {
			// one memcpy: vector::assign from pointers went byte by byte through construct_at (the main thread's
			// third cost on the phone, every frame's dynamic geometry)
			op.data.resize( static_cast<size_t>( bytes ) );
			memcpy( op.data.data(), data, static_cast<size_t>( bytes ) );
		}
		{
			std::lock_guard<std::mutex> lock( deferredMutex );
			deferredOps.push_back( std::move( op ) );
		}
		frameStaticUploadBytes += data != NULL ? bytes : 0;
		frameStaticAllocations++;
		if ( newlyAllocated ) {
			staticBytesLive += bytes;
		}
		return true;
	}
	if ( newlyAllocated ) {
		const int pool = indexBuffer ? 1 : 0;
		if ( !PoolEnabled() ) {
			DrainPool();	// cvar was toggled off with names still pooled
		}
		const int numPooled = pooledNames[pool].Num();
		if ( numPooled > 0 ) {
			// recycle the name; glBufferData below re-specifies the storage
			// (orphaning), which is safe against in-flight GPU reads
			vbo = pooledNames[pool][numPooled - 1];
			pooledBytes -= pooledSizes[pool][numPooled - 1];
			pooledNames[pool].SetNum( numPooled - 1, false );
			pooledSizes[pool].SetNum( numPooled - 1, false );
		} else {
			glGenBuffersARB( 1, &vbo );
			if ( vbo == 0 ) {
				return false;
			}
		}
		staticBuffersLive++;
	}

	const GLenum target = indexBuffer ? GL_ELEMENT_ARRAY_BUFFER_ARB : GL_ARRAY_BUFFER_ARB;
	const GLenum usage = streamDraw ? GL_STREAM_DRAW_ARB : GL_STATIC_DRAW_ARB;
	if ( indexBuffer ) {
		idVertexCache::BindIndexBuffer( vbo );
	} else {
		idVertexCache::BindArrayBuffer( vbo );
	}
	glBufferDataARB( target, (GLsizeiptrARB)bytes, data, usage );
	R_GLStateCache_InvalidateBufferBinding( target, "renderer upload static buffer" );

	frameStaticUploadBytes += data != NULL ? bytes : 0;
	frameStaticAllocations++;
	if ( newlyAllocated ) {
		staticBytesLive += bytes;
	}
	return true;
}

void idBufferAllocator::FreeStaticBuffer( unsigned int &vbo, int bytes, bool indexBuffer ) {
	if ( vbo == 0 ) {
		return;
	}
	R_GpuSkinningGL_BufferFreed( vbo );

	const int pool = indexBuffer ? 1 : 0;
	if ( PoolEnabled()
			&& bytes > 0
			&& bytes <= RENDERER_UPLOAD_POOL_MAX_BUFFER_BYTES
			&& pooledBytes + bytes <= RENDERER_UPLOAD_POOL_MAX_TOTAL_BYTES
			&& pooledNames[pool].Num() < RENDERER_UPLOAD_POOL_MAX_NAMES ) {
		// keep the name (and its orphan-ready storage) for the next alloc;
		// no GL calls and no binding invalidation: the buffer still exists,
		// so any binding shadow that references it remains valid
		pooledNames[pool].Append( vbo );
		pooledSizes[pool].Append( bytes );
		pooledBytes += bytes;
		vbo = 0;
	} else if ( DeferNow() ) {
		// deleted by the GL thread, after the uploads queued before it
		deferredOp_t op;
		op.vbo = vbo;
		op.bytes = 0;
		op.indexBuffer = indexBuffer;
		op.streamDraw = false;
		op.remove = true;
		{
			std::lock_guard<std::mutex> lock( deferredMutex );
			deferredOps.push_back( std::move( op ) );
		}
		vbo = 0;
	} else {
		R_RendererUpload_DeleteBufferName( vbo );
		// deleting a bound buffer implicitly unbinds the name from EVERY
		// target it is bound to, so invalidate both modern shadows (matches
		// DrainPool; the legacy call already covers both legacy shadows)
		idVertexCache::InvalidateBufferBindings();
		R_GLStateCache_InvalidateBufferBinding( GL_ARRAY_BUFFER, "renderer upload static buffer free" );
		R_GLStateCache_InvalidateBufferBinding( GL_ELEMENT_ARRAY_BUFFER, "renderer upload static buffer free" );
		vbo = 0;
	}

	if ( staticBuffersLive > 0 ) {
		staticBuffersLive--;
	}
	if ( bytes > 0 ) {
		staticBytesLive -= bytes;
		if ( staticBytesLive < 0 ) {
			staticBytesLive = 0;
		}
	}
}

#if defined( OPR06_GL_RENDER_THREAD_MODULE )
// gl_ContextSDL3.cpp: the context is current on the calling thread
bool GLimp_ContextCurrentHere( void );
#endif

void idBufferAllocator::SetDeferred( bool defer ) {
	deferred = defer;
}

bool idBufferAllocator::DeferNow( void ) const {
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
	// the main thread with the context back (level loads, inline frames) creates them itself
	return deferred && !GLimp_ContextCurrentHere();
#else
	return false;
#endif
}

/*
====================
idBufferAllocator::ExecuteDeferred

On the thread that has the context, before a backend frame's draws: the static
buffers the front end created and freed without GL, in the order it did, and
a reserve of names for the next frames' new buffers.
====================
*/
void idBufferAllocator::ExecuteDeferred( void ) {
	std::vector<deferredOp_t> ops;
	size_t reserve;
	{
		std::lock_guard<std::mutex> lock( deferredMutex );
		ops.swap( deferredOps );
		reserve = freshNames.size();
	}
	if ( !ops.empty() ) {
		for ( size_t i = 0; i < ops.size(); ++i ) {
			deferredOp_t &op = ops[i];
			if ( op.remove ) {
				R_RendererUpload_DeleteBufferName( op.vbo );
				continue;
			}
			const GLenum target = op.indexBuffer ? GL_ELEMENT_ARRAY_BUFFER_ARB : GL_ARRAY_BUFFER_ARB;
			glBindBufferARB( target, op.vbo );
			glBufferDataARB( target, (GLsizeiptrARB)op.bytes, op.data.empty() ? NULL : op.data.data(), op.streamDraw ? GL_STREAM_DRAW_ARB : GL_STATIC_DRAW_ARB );
		}
		idVertexCache::InvalidateBufferBindings();
		R_GLStateCache_InvalidateBufferBinding( GL_ARRAY_BUFFER, "renderer upload deferred static buffers" );
		R_GLStateCache_InvalidateBufferBinding( GL_ELEMENT_ARRAY_BUFFER, "renderer upload deferred static buffers" );
	}
	// names only (no storage: free). The front end of one frame took more than 256 when it met new surfaces (a new area,
	// shadow maps turned on: the casters' caches) and made the rest with GL on the main thread, the context taken back
	// from the render thread for each (glRenderThreadCalls)
	if ( deferred && reserve < 1024 ) {
		static unsigned int names[2048];
		const int count = static_cast<int>( 2048 - reserve );
		glGenBuffersARB( count, names );
		std::lock_guard<std::mutex> lock( deferredMutex );
		for ( int i = 0; i < count; ++i ) {
			if ( names[i] != 0 ) freshNames.push_back( names[i] );
		}
	}
}

int idBufferAllocator::Capacity( void ) const {
	return capacityBytes;
}

bool idBufferAllocator::IsPersistentMapped( void ) const {
	return persistentMapped;
}

int idBufferAllocator::FrameStaticUploadBytes( void ) const {
	return frameStaticUploadBytes;
}

int idBufferAllocator::FrameStaticAllocations( void ) const {
	return frameStaticAllocations;
}

int idBufferAllocator::StaticBuffersLive( void ) const {
	return staticBuffersLive;
}

int idBufferAllocator::StaticBytesLive( void ) const {
	return staticBytesLive;
}

int idBufferAllocator::StaticBuffersPooled( void ) const {
	return pooledNames[0].Num() + pooledNames[1].Num();
}

int idBufferAllocator::StaticBytesPooled( void ) const {
	return pooledBytes;
}

idRingBuffer::idRingBuffer()
	: capacityBytes( 0 )
	, head( 0 )
	, top( 0 )
	, highWater( 0 )
	, overflowBytes( 0 )
	, persistentMapped( false ) {
}

void idRingBuffer::Init( int bytes, bool persistent ) {
	capacityBytes = bytes;
	head = 0;
	top = 0;
	highWater = 0;
	overflowBytes = 0;
	persistentMapped = persistent;
}

void idRingBuffer::Shutdown( void ) {
	capacityBytes = 0;
	head = 0;
	top = 0;
	highWater = 0;
	overflowBytes = 0;
	persistentMapped = false;
}

void idRingBuffer::BeginFrame( void ) {
	head = 0;
	top = 0;
	highWater = 0;
	overflowBytes = 0;
}

int idRingBuffer::Allocate( int bytes, int alignment, bool &wrapped ) {
	wrapped = false;
	if ( bytes <= 0 || capacityBytes <= 0 || bytes > capacityBytes ) {
		if ( bytes > 0 ) {
			overflowBytes += bytes;
		}
		return -1;
	}
	if ( alignment <= 1 ) {
		alignment = 1;
	} else if ( ( alignment & ( alignment - 1 ) ) != 0 ) {
		int pot = 1;
		while ( pot < alignment && pot < 4096 ) {
			pot <<= 1;
		}
		alignment = pot;
	}

	const size_t mask = static_cast<size_t>( alignment - 1 );
	const size_t alignedHead = ( static_cast<size_t>( head ) + mask ) & ~mask;
	const size_t limit = static_cast<size_t>( capacityBytes - top );
	if ( alignedHead > limit || static_cast<size_t>( bytes ) > limit - alignedHead ) {
		overflowBytes += bytes;
		wrapped = true;
		return -1;
	} else {
		head = static_cast<int>( alignedHead );
	}

	const int offset = head;
	head += bytes;
	if ( head + top > highWater ) {
		highWater = head + top;
	}
	return offset;
}

/*
====================
idRingBuffer::ReserveTop

alignment is a power of two.
====================
*/
int idRingBuffer::ReserveTop( int bytes, int alignment ) {
	if ( bytes <= 0 || bytes > capacityBytes - top - head ) {
		overflowBytes += Max( bytes, 0 );
		return -1;
	}
	const int offset = ( capacityBytes - top - bytes ) & ~( alignment - 1 );
	if ( offset < head ) {
		overflowBytes += bytes;
		return -1;
	}
	top = capacityBytes - offset;
	if ( head + top > highWater ) {
		highWater = head + top;
	}
	return offset;
}

void idRingBuffer::EndFrame( void ) {
}

int idRingBuffer::Capacity( void ) const {
	return capacityBytes;
}

int idRingBuffer::Used( void ) const {
	return head + top;
}

int idRingBuffer::HighWater( void ) const {
	return highWater;
}

int idRingBuffer::OverflowBytes( void ) const {
	return overflowBytes;
}

idLegacyStreamBuffer::idLegacyStreamBuffer() {
	memset( &stats, 0, sizeof( stats ) );
	stats.legacyBridge = true;
}

void idLegacyStreamBuffer::Init( bool useMapRange ) {
	memset( &stats, 0, sizeof( stats ) );
	stats.legacyBridge = true;
	stats.mapRangeFallback = useMapRange;
}

void idLegacyStreamBuffer::RecordUpload( int bytes ) {
	if ( bytes > 0 ) {
		stats.frameUploadBytes += bytes;
		R_RendererMetrics_AddUploadBytes( bytes );
	}
}

void idLegacyStreamBuffer::RecordStall( void ) {
	stats.frameStalls++;
	R_RendererMetrics_AddBufferStall();
}

void idLegacyStreamBuffer::EndFrame( void ) {
	stats.frameUploadBytes = 0;
	stats.frameStalls = 0;
}

const rendererUploadStats_t &idLegacyStreamBuffer::Stats( void ) const {
	return stats;
}

idUploadManager::idUploadManager() {
	memset( &stats, 0, sizeof( stats ) );
	memset( frameBuffers, 0, sizeof( frameBuffers ) );
	memset( frameFences, 0, sizeof( frameFences ) );
	for ( int i = 0; i < RENDERER_UPLOAD_MAX_FRAME_BUFFERS; ++i ) {
		frameFences[i].frame = RENDERER_UPLOAD_INVALID_FRAME;
		frameFences[i].completionUnknown = false;
		publishedFenceFrames[i].store( RENDERER_UPLOAD_INVALID_FRAME, std::memory_order_relaxed );
	}
	path = UPLOAD_PATH_DISABLED;
	frameIndex = 0;
	currentFrameSerial = RENDERER_UPLOAD_INVALID_FRAME;
	currentFrameBuffer = 0;
	frameBufferCount = 0;
	initialized = false;
	hasSync = false;
	persistentCoherent = false;
}

void idUploadManager::Init( const renderBackendCaps_t &caps ) {
	Shutdown();
	storage.generation = R_RendererUpload_NextStorageGeneration();
	storage.requestedMegs = r_rendererUploadMegs.GetInteger();
	storage.requestedBuffers = r_rendererUploadFrameBuffers.GetInteger();

	const bool driverQuirkPersistentDisabled =
		( RendererDriverQuirks_LastReport().flags & RENDERER_DRIVER_QUIRK_DISABLE_PERSISTENT_UPLOADS ) != 0;
#if defined( OPR06_GLES3 )
	// GLES: the frame stream is persistent mapped whenever the driver has it (EXT_buffer_storage), ANGLE included,
	// whatever r_rendererUploadPersistent and the driver rules say, and always with explicit flushes
	// (GL_MAP_FLUSH_EXPLICIT_BIT, glFlushMappedBufferRange of the written range), never coherent memory
	const bool persistentUploadsRequested = glConfig.renderFeatures.persistentMappedUploads;
	const int coherentChoice = 0;
#else
	const bool persistentUploadsRequested =
		glConfig.renderFeatures.persistentMappedUploads &&
		r_rendererUploadPersistent.GetBool() &&
		!driverQuirkPersistentDisabled;
	const int coherentChoice = idMath::ClampInt( -1, 1, r_rendererUploadPersistentCoherent.GetInteger() );
#endif
	const bool lowOverheadPersistentDefault = persistentUploadsRequested;
	const bool syncAvailable = caps.hasSync && glFenceSync != NULL && glClientWaitSync != NULL && glDeleteSync != NULL;
	persistentCoherent = coherentChoice < 0
		? R_RendererUpload_DefaultCoherentMapping()
		: coherentChoice != 0;
	// Persistent mappings reuse the same storage. Without a complete fence
	// contract the CPU could overwrite bytes the GPU is still consuming.
	if ( !persistentCoherent && glFlushMappedBufferRange == NULL && coherentChoice < 0 ) {
		persistentCoherent = true;
	}
	const bool usePersistent = lowOverheadPersistentDefault && syncAvailable &&
		caps.hasBufferStorage && caps.hasMapBufferRange &&
		glBufferStorage != NULL && glMapBufferRange != NULL &&
		( persistentCoherent || glFlushMappedBufferRange != NULL );
	const bool useMapRange = caps.hasMapBufferRange && glMapBufferRange != NULL;
	const int ringMegs = idMath::ClampInt( RENDERER_UPLOAD_MIN_MEGS, RENDERER_UPLOAD_MAX_MEGS, storage.requestedMegs );
	const int ringBytes = ringMegs * 1024 * 1024;
	#if defined( OPR06_GLES3 )
	frameBufferCount = RENDERER_UPLOAD_GLES3_FRAME_BUFFERS;
#else
	frameBufferCount = idMath::ClampInt( RENDERER_UPLOAD_MIN_FRAME_BUFFERS, RENDERER_UPLOAD_MAX_FRAME_BUFFERS, storage.requestedBuffers );
#endif
	uploadPath_t requestedPath = UPLOAD_PATH_DISABLED;

	if ( caps.hasVBO ) {
		if ( usePersistent ) {
			requestedPath = UPLOAD_PATH_PERSISTENT;
		} else if ( useMapRange ) {
			requestedPath = UPLOAD_PATH_MAP_RANGE;
		} else {
			requestedPath = UPLOAD_PATH_SUBDATA;
		}
	}
	if ( requestedPath == UPLOAD_PATH_DISABLED ) {
		frameBufferCount = 0;
	}

	const int activeRingBytes = requestedPath == UPLOAD_PATH_DISABLED ? 0 : ringBytes;
	allocator.Init( activeRingBytes, requestedPath == UPLOAD_PATH_PERSISTENT );
	legacy.Init( useMapRange );

	memset( &stats, 0, sizeof( stats ) );
	stats.ringSizeBytes = activeRingBytes;
	stats.ringBufferCount = frameBufferCount;
	stats.persistentMapped = requestedPath == UPLOAD_PATH_PERSISTENT;
	stats.persistentCoherent = stats.persistentMapped && persistentCoherent;
	stats.lowOverheadPersistentDefault = lowOverheadPersistentDefault;
	stats.mapRangeFallback = requestedPath == UPLOAD_PATH_MAP_RANGE;
	stats.legacyBridge = true;
	stats.dynamicFrameBridge = false;
	stats.staticBufferAllocator = requestedPath != UPLOAD_PATH_DISABLED;
	// Only persistent storage reuses the same mapped backing and therefore
	// needs explicit proof that the GPU has released a frame slot.  The
	// map-range and subdata paths orphan their storage before reuse; carrying
	// persistent-path fences into those fallbacks can turn a recoverable busy
	// GPU (for example, while a capture application is sharing it) into an
	// unbounded driver wait.
	hasSync = requestedPath == UPLOAD_PATH_PERSISTENT && syncAvailable;
	stats.fenceSyncAvailable = hasSync;
	stats.driverQuirkPersistentDisabled = driverQuirkPersistentDisabled;
	if ( driverQuirkPersistentDisabled && glConfig.renderFeatures.persistentMappedUploads && r_rendererUploadPersistent.GetBool() ) {
		common->Printf(
			"Renderer upload manager: persistent mapped uploads disabled by driver quirk; using the orphaned map-range stream without persistent-path fences for capture interoperability\n" );
	}

	bool created = requestedPath != UPLOAD_PATH_DISABLED && storage.generation && CreateFrameBuffers(requestedPath);
	if ( !created && requestedPath == UPLOAD_PATH_PERSISTENT &&
			coherentChoice < 0 && storage.generation && glFlushMappedBufferRange != NULL ) {
		common->Warning( "Renderer upload manager: persistent mapping mode failed; retrying the other visibility mode" );
		ShutdownFrameBuffers();
		persistentCoherent = !persistentCoherent;
		created = CreateFrameBuffers( UPLOAD_PATH_PERSISTENT );
	}
	if ( !created && requestedPath == UPLOAD_PATH_PERSISTENT && storage.generation ) {
		common->Warning( "Renderer upload manager: persistent mapped stream failed, falling back to map-range streaming" );
		ShutdownFrameBuffers();
		requestedPath = useMapRange ? UPLOAD_PATH_MAP_RANGE : UPLOAD_PATH_SUBDATA;
		storage.persistentFallback = true;
		persistentCoherent = false;
		created = CreateFrameBuffers(requestedPath);
	}
	if (!created) {
		ShutdownFrameBuffers();
		path = UPLOAD_PATH_DISABLED;
		frameBufferCount = 0;
		for ( int i = 0; i < RENDERER_UPLOAD_MAX_FRAME_BUFFERS; ++i ) {
			ring[i].Shutdown();
		}
		stats.ringSizeBytes = stats.ringBufferCount = 0;
		if (requestedPath != UPLOAD_PATH_DISABLED)
			common->Warning("Renderer upload manager: frame storage allocation failed; using legacy uploads");
	}
	stats.persistentMapped = path == UPLOAD_PATH_PERSISTENT;
	stats.persistentCoherent = stats.persistentMapped && persistentCoherent;
	stats.mapRangeFallback = path == UPLOAD_PATH_MAP_RANGE;
	hasSync = path == UPLOAD_PATH_PERSISTENT && syncAvailable;
	stats.fenceSyncAvailable = hasSync;
	// Allocator bookkeeping must follow the actual fallback, too.
	allocator.Init(created ? activeRingBytes : 0, stats.persistentMapped);
	for ( int i = 0; i < RENDERER_UPLOAD_MAX_FRAME_BUFFERS; ++i ) {
		ring[i].Init( created ? activeRingBytes : 0, stats.persistentMapped );
	}
	storage.bytesPerBuffer = created ? activeRingBytes : 0;
	storage.bufferCount = frameBufferCount;
	storage.path = static_cast<unsigned int>(path);
	storageReady = created;

	initialized = true;
	stats.dynamicFrameBridge = path != UPLOAD_PATH_DISABLED;
	stats.staticBufferAllocator = path != UPLOAD_PATH_DISABLED;
	UpdateAllocatorStats();

	const char *bridgeMode = "disabled";
	if ( path == UPLOAD_PATH_PERSISTENT ) {
		bridgeMode = "persistent-mapped";
	} else if ( path != UPLOAD_PATH_DISABLED ) {
		bridgeMode = "streaming";
	}

	common->Printf(
		"Renderer upload manager: %s legacy bridge, frameStream=%s, staticAllocator=%s, buffers=%d, ring=%dKB, sync=%s, coherent=%s\n",
		bridgeMode,
		PathName(),
		stats.staticBufferAllocator ? "yes" : "no",
		frameBufferCount,
		stats.ringSizeBytes / 1024,
		hasSync ? "yes" : "no",
		stats.persistentMapped ? ( stats.persistentCoherent ? "yes" : "no (explicit flush)" ) : "n/a" );
}

void idUploadManager::Shutdown( void ) {
	storageReady = false;
	ShutdownFrameBuffers();
	allocator.Shutdown();
	for ( int i = 0; i < RENDERER_UPLOAD_MAX_FRAME_BUFFERS; ++i ) {
		ring[i].Shutdown();
	}
	memset( &stats, 0, sizeof( stats ) );
	path = UPLOAD_PATH_DISABLED;
	frameIndex = 0;
	currentFrameSerial = RENDERER_UPLOAD_INVALID_FRAME;
	currentFrameBuffer = 0;
	frameBufferCount = 0;
	initialized = false;
	hasSync = false;
	persistentCoherent = false;
	storage = {};
}

/*
========================
idUploadManager::ResizeFrameStream

r_rendererUploadMegs and r_rendererUploadFrameBuffers size the per-frame
stream. They were read once, when the device started, so a change of either
(a Performance Preset moves both) restarted the whole device. Nothing outlives
a frame in the stream: its allocations belong to the frame that made them, and
BeginFrame runs after the previous frame's back end has finished recording.
So the stream alone is replaced here, on the running device. Static buffers,
their pool and their counters are untouched.

The path the device chose is kept. A persistent stream that cannot be created
at the new size falls back as it does at start, and a stream that cannot be
created at all retires to the legacy uploads, as a failed orphan does below.
========================
*/
void idUploadManager::ResizeFrameStream( void ) {
	storage.requestedMegs = r_rendererUploadMegs.GetInteger();
	storage.requestedBuffers = r_rendererUploadFrameBuffers.GetInteger();
	if ( path == UPLOAD_PATH_DISABLED ) {
		// no stream was allocated: the next device start decides again
		return;
	}

	const uploadPath_t previousPath = path;
	const bool syncAvailable = hasSync;
	const int ringBytes = idMath::ClampInt( RENDERER_UPLOAD_MIN_MEGS, RENDERER_UPLOAD_MAX_MEGS, storage.requestedMegs ) * 1024 * 1024;
	#if defined( OPR06_GLES3 )
	const int bufferCount = RENDERER_UPLOAD_GLES3_FRAME_BUFFERS;
#else
	const int bufferCount = idMath::ClampInt( RENDERER_UPLOAD_MIN_FRAME_BUFFERS, RENDERER_UPLOAD_MAX_FRAME_BUFFERS, storage.requestedBuffers );
#endif

	// ShutdownFrameBuffers retires persistent storage before unmapping it.
	// Orphaned map-range/subdata storage remains alive in the driver as needed.
	ShutdownFrameBuffers();
	// Recreated storage starts a fresh frame-serial domain.
	frameIndex = 0;
	currentFrameSerial = RENDERER_UPLOAD_INVALID_FRAME;

	frameBufferCount = bufferCount;
	currentFrameBuffer = 0;
	stats.ringSizeBytes = ringBytes;
	stats.ringBufferCount = bufferCount;
	storage.generation = R_RendererUpload_NextStorageGeneration();
	storage.persistentFallback = false;

	uploadPath_t requestedPath = previousPath;
	bool created = storage.generation && CreateFrameBuffers( requestedPath );
	if ( !created && requestedPath == UPLOAD_PATH_PERSISTENT &&
			r_rendererUploadPersistentCoherent.GetInteger() < 0 &&
			storage.generation && glFlushMappedBufferRange != NULL ) {
		common->Warning( "Renderer upload manager: persistent mapping mode failed at the new size; retrying the other visibility mode" );
		ShutdownFrameBuffers();
		persistentCoherent = !persistentCoherent;
		created = CreateFrameBuffers( UPLOAD_PATH_PERSISTENT );
	}
	if ( !created && requestedPath == UPLOAD_PATH_PERSISTENT && storage.generation ) {
		common->Warning( "Renderer upload manager: persistent mapped stream failed at the new size, falling back to map-range streaming" );
		ShutdownFrameBuffers();
		requestedPath = glMapBufferRange != NULL ? UPLOAD_PATH_MAP_RANGE : UPLOAD_PATH_SUBDATA;
		storage.persistentFallback = true;
		persistentCoherent = false;
		created = CreateFrameBuffers( requestedPath );
	}
	if ( !created ) {
		ShutdownFrameBuffers();
		path = UPLOAD_PATH_DISABLED;
		frameBufferCount = 0;
		stats.ringSizeBytes = stats.ringBufferCount = 0;
		common->Warning( "Renderer upload manager: frame storage allocation failed at the new size; using legacy uploads" );
	}

	stats.persistentMapped = path == UPLOAD_PATH_PERSISTENT;
	stats.persistentCoherent = stats.persistentMapped && persistentCoherent;
	stats.mapRangeFallback = path == UPLOAD_PATH_MAP_RANGE;
	hasSync = path == UPLOAD_PATH_PERSISTENT && syncAvailable;
	stats.fenceSyncAvailable = hasSync;
	stats.dynamicFrameBridge = path != UPLOAD_PATH_DISABLED;
	for ( int i = 0; i < RENDERER_UPLOAD_MAX_FRAME_BUFFERS; ++i ) {
		ring[i].Init( created ? ringBytes : 0, stats.persistentMapped );
	}
	storage.bytesPerBuffer = created ? ringBytes : 0;
	storage.bufferCount = frameBufferCount;
	storage.path = static_cast<unsigned int>( path );
	storageReady = created;

	common->Printf( "Renderer upload manager: frame stream resized on the running device, frameStream=%s, buffers=%d, ring=%dKB\n",
		PathName(), frameBufferCount, stats.ringSizeBytes / 1024 );
}

void idUploadManager::BeginFrame( int ) {
	// the stream follows its two settings on the running device
	if ( initialized && ( r_rendererUploadMegs.GetInteger() != storage.requestedMegs
			|| r_rendererUploadFrameBuffers.GetInteger() != storage.requestedBuffers ) ) {
		ResizeFrameStream();
	}

	stats.frameUploadBytes = 0;
	stats.frameStaticUploadBytes = 0;
	stats.frameStalls = 0;
	stats.frameAllocations = 0;
	stats.frameStaticAllocations = 0;
	stats.frameRingUsedBytes = 0;
	stats.frameRingHighWaterBytes = 0;
	stats.frameOverflowBytes = 0;
	stats.framePersistentWrites = 0;
	stats.frameMapRangeWrites = 0;
	stats.frameSubDataWrites = 0;
	stats.frameFencesSubmitted = 0;
	stats.frameFencesRetired = 0;
	stats.frameFenceSubmissionFailures = 0;
	stats.frameFenceWaits = 0;
	stats.frameFenceTimeouts = 0;
	stats.frameFenceFallbacks = 0;
	stats.frameFenceWaitFailures = 0;
	stats.frameBufferIndex = 0;
	allocator.BeginFrame();
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
	allocator.SetDeferred( r_glRenderThread.GetInteger() != 0 );
#endif
	UpdateAllocatorStats();

	currentFrameSerial = RENDERER_UPLOAD_INVALID_FRAME;
	if ( path == UPLOAD_PATH_DISABLED || frameBufferCount <= 0 ) {
		return;
	}

	// This serial belongs to this frontend frame. The backend receives an
	// immutable copy in frameData_t and never reads a later slot generation.
	const uint64_t currentFrame = frameIndex++;
	currentFrameSerial = currentFrame;
	const int preferredFrameBuffer = static_cast<int>( currentFrame % static_cast<uint64_t>( frameBufferCount ) );
	currentFrameBuffer = preferredFrameBuffer;
	const bool stageThisFrame = StagingWanted();
	// In threaded GLES3 mode, the frontend must never wait for the worker just
	// to acquire a persistent slot. It writes to staged[slot].data instead;
	// the backend retires the old GPU use before copying into the mapped VBO.
	const bool deferPersistentRetirement = path == UPLOAD_PATH_PERSISTENT && stageThisFrame;
	const unsigned long long retirementBegin = deferPersistentRetirement
		? 0 : R_RendererMetrics_CpuClock();
	if ( path == UPLOAD_PATH_PERSISTENT &&
			currentFrame >= static_cast<uint64_t>( frameBufferCount ) &&
			!deferPersistentRetirement ) {
		// Direct-mapped (non-threaded) callers must retire the previous slot
		// generation before they write into its persistent mapping.
		const uint64_t previousFrame = currentFrame - static_cast<uint64_t>( frameBufferCount );
		bool slotSelected = false;
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
		const bool contextReady = R_GLRenderThread_RunOnThreadWithContext(
			[this, preferredFrameBuffer, previousFrame, currentFrame, &slotSelected] {
				slotSelected = SelectFrameBufferForFrame( preferredFrameBuffer, previousFrame, currentFrame );
			},
			"renderer upload persistent frame-slot acquire" );
		if ( !contextReady ) {
			common->FatalError( "Renderer upload manager: GL context unavailable while acquiring slot %d for frame %llu (previous frame %llu)",
				preferredFrameBuffer,
				static_cast<unsigned long long>( currentFrame ),
				static_cast<unsigned long long>( previousFrame ) );
		}
#else
		slotSelected = SelectFrameBufferForFrame( preferredFrameBuffer, previousFrame, currentFrame );
#endif
		if ( !slotSelected ) {
			common->FatalError( "Renderer upload manager: slot %d was not retired from frame %llu before reuse by frame %llu",
				preferredFrameBuffer,
				static_cast<unsigned long long>( previousFrame ),
				static_cast<unsigned long long>( currentFrame ) );
		}
	}
	R_RendererMetrics_EndUploadRetirement( retirementBegin );
	stats.frameBufferIndex = currentFrameBuffer;
	ring[currentFrameBuffer].BeginFrame();
	frameBuffer_t &frame = frameBuffers[currentFrameBuffer];
	frame.mappedWrittenBytes = 0;
	frame.mappedFlushedBytes = 0;

	// Staging ownership is a property of the selected slot, not of the upload
	// manager as a whole: in render-thread mode 2 the frontend can already be
	// building N+1 while the backend still consumes N.
	stagedFrame_t &slot = staged[currentFrameBuffer];
	slot.active = stageThisFrame;
	slot.used = 0;
	slot.flushed = 0;
	slot.orphaned = false;
	slot.reserved = false;
	// A frame that held this slot and was never drawn leaves its skinning behind.
	R_GpuSkinningGL_DropFrame( currentFrameBuffer );
	if ( slot.active ) {
		// The backend publishes the staged bytes into this slot. Persistent
		// storage stays mapped; the map-range fallback orphans its storage.
		storageReady = frame.vbo != 0;
		return;
	}

	if ( path != UPLOAD_PATH_PERSISTENT ) {
		storageReady = false;
		// The modern executor may have rebound GL_ARRAY_BUFFER through its state
		// cache since the legacy vertex-cache shadow was last updated. Force the
		// real buffer bind before orphaning this frame slot so the orphan cannot
		// accidentally apply to the most recently submitted geometry VBO.
		idVertexCache::InvalidateBufferBindings();
		idVertexCache::BindArrayBuffer( frame.vbo );
		const bool clean = R_RendererUpload_StorageErrorsClear();
		if (clean) {
			glBufferDataARB( GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)stats.ringSizeBytes, NULL, GL_STREAM_DRAW_ARB );
			storageReady = R_RendererUpload_BoundStorageMatches(stats.ringSizeBytes);
		}
		R_GLStateCache_InvalidateBufferBinding( GL_ARRAY_BUFFER, "renderer upload frame orphan" );
		if (!storageReady) {
			// Preserve already allocated static geometry; only the failed dynamic
			// stream retires and ordinary callers fall back to legacy uploads.
			ShutdownFrameBuffers();
			path = UPLOAD_PATH_DISABLED;
			frameBufferCount = 0;
			for ( int i = 0; i < RENDERER_UPLOAD_MAX_FRAME_BUFFERS; ++i ) {
				ring[i].Shutdown();
			}
			stats.ringSizeBytes = stats.ringBufferCount = 0;
			stats.dynamicFrameBridge = stats.persistentMapped = stats.mapRangeFallback = false;
		}
	}
}

void idUploadManager::EndFrame( void ) {
	idRingBuffer &frameRing = ring[currentFrameBuffer];
	stats.frameRingUsedBytes = frameRing.Used();
	stats.frameRingHighWaterBytes = frameRing.HighWater();
	// ring overflow is already accumulated per-allocation into
	// stats.frameOverflowBytes in AllocFrameTemp (which also counts the
	// frame.vbo==0 bytes the ring counter misses), so adding
	// ring.OverflowBytes() here would double-count regardless of read order;
	// the per-allocation site must stay the canonical counter because the
	// metrics are read before EndFrame runs
	UpdateAllocatorStats();
	legacy.EndFrame();
	frameRing.EndFrame();
}

bool idUploadManager::AllocFrameTemp( void *data, int bytes, int alignment, int frameBufferIndex, rendererUploadAllocation_t &allocation ) {
	memset( &allocation, 0, sizeof( allocation ) );

	if ( !initialized || path == UPLOAD_PATH_DISABLED || bytes <= 0 || data == NULL ||
			frameBufferIndex < 0 || frameBufferIndex >= frameBufferCount ) {
		return false;
	}

	idRingBuffer &frameRing = ring[frameBufferIndex];
	bool wrapped = false;
	const int offset = frameRing.Allocate( bytes, alignment, wrapped );
	if ( offset < 0 ) {
		stats.frameOverflowBytes += bytes;
		return false;
	}

	frameBuffer_t &frame = frameBuffers[frameBufferIndex];
	if ( frame.vbo == 0 ) {
		stats.frameOverflowBytes += bytes;
		return false;
	}

	if ( staged[frameBufferIndex].active ) {
		stagedFrame_t &slot = staged[frameBufferIndex];
		const int end = offset + bytes;
		if ( slot.data.Num() < end ) {
			// grows to the frames' high water, at most the ring
			slot.data.SetNum( Min( stats.ringSizeBytes, Max( end, slot.data.Num() * 2 ) ) );
		}
		SIMDProcessor->Memcpy( slot.data.Ptr() + offset, data, bytes );
		if ( end > slot.used ) {
			slot.used = end;
		}
		allocation.vbo = frame.vbo;
		allocation.offset = offset;
		allocation.size = bytes;
		allocation.persistentMapped = false;
		allocation.mapRange = false;
		if ( path == UPLOAD_PATH_PERSISTENT ) {
			stats.framePersistentWrites++;
		} else {
			stats.frameSubDataWrites++;
		}
		stats.frameAllocations++;
		stats.frameUploadBytes += bytes;
		stats.frameRingUsedBytes = frameRing.Used();
		stats.frameRingHighWaterBytes = frameRing.HighWater();
		R_RendererMetrics_AddUploadBytes( bytes );
		return true;
	}

	// A persistent+coherent mapping is written through the pointer - no GL call
	// touches GL_ARRAY_BUFFER on that branch, so the real binding and both
	// binding shadows stay untouched. The map-range/subdata branches DO target
	// GL_ARRAY_BUFFER and can be interleaved with modern submissions that bind
	// it outside idVertexCache's redundant-bind shadow, so for those the
	// ownership transfer stays explicit before writing a range in the stream.
	const bool persistentWrite = path == UPLOAD_PATH_PERSISTENT && frame.mapped != NULL;
	if ( !persistentWrite ) {
		idVertexCache::InvalidateBufferBindings();
		idVertexCache::BindArrayBuffer( frame.vbo );
	}

	if ( persistentWrite ) {
		SIMDProcessor->Memcpy( frame.mapped + offset, data, bytes );
		const int writtenEnd = offset + bytes;
		if ( writtenEnd > frame.mappedWrittenBytes ) {
			frame.mappedWrittenBytes = writtenEnd;
		}
		stats.framePersistentWrites++;
	} else if ( path == UPLOAD_PATH_MAP_RANGE && glMapBufferRange != NULL && glUnmapBuffer != NULL ) {
		void *mapped = glMapBufferRange(
			GL_ARRAY_BUFFER,
			offset,
			bytes,
			GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT );
		if ( mapped != NULL ) {
			SIMDProcessor->Memcpy( mapped, data, bytes );
			if ( glUnmapBuffer( GL_ARRAY_BUFFER ) == GL_FALSE ) {
				glBufferSubDataARB( GL_ARRAY_BUFFER_ARB, offset, (GLsizeiptrARB)bytes, data );
				stats.frameSubDataWrites++;
			} else {
				stats.frameMapRangeWrites++;
			}
		} else {
			glBufferSubDataARB( GL_ARRAY_BUFFER_ARB, offset, (GLsizeiptrARB)bytes, data );
			stats.frameSubDataWrites++;
		}
	} else {
		glBufferSubDataARB( GL_ARRAY_BUFFER_ARB, offset, (GLsizeiptrARB)bytes, data );
		stats.frameSubDataWrites++;
	}

	allocation.vbo = frame.vbo;
	allocation.offset = offset;
	allocation.size = bytes;
	allocation.persistentMapped = path == UPLOAD_PATH_PERSISTENT;
	allocation.mapRange = path == UPLOAD_PATH_MAP_RANGE;

	stats.frameAllocations++;
	stats.frameUploadBytes += bytes;
	stats.frameRingUsedBytes = frameRing.Used();
	stats.frameRingHighWaterBytes = frameRing.HighWater();
	R_RendererMetrics_AddUploadBytes( bytes );
	if ( !persistentWrite ) {
		// the legacy bind above changed GL_ARRAY_BUFFER behind the modern cache
		R_GLStateCache_InvalidateBufferBinding( GL_ARRAY_BUFFER, "renderer upload frame stream" );
	}
	return true;
}

/*
====================
idUploadManager::ReserveFrameTemp

A range of the staged slot the GPU writes before the frame's draws. It comes
from the far end of the ring, past everything FlushStagedFrame uploads, and
sits in the buffer the frame's other temps are in: the draws of a skinned
surface bind nothing more than those of a streamed one.
====================
*/
bool idUploadManager::ReserveFrameTemp( int bytes, int alignment, int frameBufferIndex, rendererUploadAllocation_t &allocation ) {
	memset( &allocation, 0, sizeof( allocation ) );
	bool allowPersistentGpuOutput = false;
#if defined( OPR06_GLES3 )
	allowPersistentGpuOutput = path == UPLOAD_PATH_PERSISTENT;
#endif
	if ( !initialized || frameBufferIndex < 0 || frameBufferIndex >= frameBufferCount ||
			( !staged[frameBufferIndex].active && !allowPersistentGpuOutput ) ||
			frameBuffers[frameBufferIndex].vbo == 0 ) {
		return false;
	}
	idRingBuffer &frameRing = ring[frameBufferIndex];
	const int offset = frameRing.ReserveTop( bytes, alignment );
	if ( offset < 0 ) {
		stats.frameOverflowBytes += Max( bytes, 0 );
		return false;
	}
	if ( staged[frameBufferIndex].active ) {
		staged[frameBufferIndex].reserved = true;
	}
	allocation.vbo = frameBuffers[frameBufferIndex].vbo;
	allocation.offset = offset;
	allocation.size = bytes;
	stats.frameAllocations++;
	stats.frameRingUsedBytes = frameRing.Used();
	stats.frameRingHighWaterBytes = frameRing.HighWater();
	return true;
}

bool idUploadManager::AllocStaticBuffer( void *data, int bytes, bool indexBuffer, bool streamDraw, unsigned int &vbo ) {
	if ( !initialized || !stats.staticBufferAllocator || bytes <= 0 ) {
		return false;
	}

	if ( !allocator.AllocStaticBuffer( data, bytes, indexBuffer, streamDraw, vbo ) ) {
		return false;
	}

	UpdateAllocatorStats();
	if ( data != NULL ) {
		stats.frameUploadBytes += bytes;
		R_RendererMetrics_AddUploadBytes( bytes );
	}
	return true;
}

void idUploadManager::FreeStaticBuffer( unsigned int &vbo, int bytes, bool indexBuffer ) {
	if ( vbo == 0 ) {
		return;
	}

	if ( !initialized || !stats.staticBufferAllocator ) {
		R_RendererUpload_DeleteBufferName( vbo );
		return;
	}

	allocator.FreeStaticBuffer( vbo, bytes, indexBuffer );
	UpdateAllocatorStats();
}

void idUploadManager::RecordLegacyUpload( int bytes ) {
	legacy.RecordUpload( bytes );
	if ( bytes > 0 ) {
		stats.frameUploadBytes += bytes;
	}
}

void idUploadManager::RecordLegacyStall( void ) {
	legacy.RecordStall();
	stats.frameStalls++;
}

const rendererUploadStats_t &idUploadManager::Stats( void ) const {
	return stats;
}

bool idUploadManager::DynamicFrameBridgeAvailable( void ) const {
	return initialized && path != UPLOAD_PATH_DISABLED;
}

bool idUploadManager::StaticBufferAllocatorAvailable( void ) const {
	return initialized && stats.staticBufferAllocator;
}

int idUploadManager::FrameCapacity( void ) const {
	return ring[0].Capacity();
}

bool idUploadManager::CreateFrameBuffers( uploadPath_t requestedPath ) {
	storageReady = false;
	path = requestedPath;
	if ( path == UPLOAD_PATH_DISABLED ) {
		return false;
	}

	const GLbitfield persistentBaseFlags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT;
	// GL_MAP_FLUSH_EXPLICIT_BIT is a mapping flag only. It must never be passed
	// to BufferStorageEXT; on the storage call only coherent visibility is valid.
	const GLbitfield persistentFlags = persistentBaseFlags |
		( persistentCoherent ? GL_MAP_COHERENT_BIT : 0 );
	const GLbitfield mapFlags = persistentBaseFlags |
		( persistentCoherent ? GL_MAP_COHERENT_BIT : GL_MAP_FLUSH_EXPLICIT_BIT );
	if (!R_RendererUpload_StorageErrorsClear()) return false;

	for ( int i = 0; i < frameBufferCount; ++i ) {
		frameBuffers[i].mapped = NULL;
		frameBuffers[i].mappedWrittenBytes = 0;
		frameBuffers[i].mappedFlushedBytes = 0;
		glGenBuffersARB( 1, &frameBuffers[i].vbo );
		if (!R_RendererUpload_StorageErrorsClear() || frameBuffers[i].vbo == 0) return false;
		idVertexCache::InvalidateBufferBindings();
		idVertexCache::BindArrayBuffer( frameBuffers[i].vbo );
		if (!R_RendererUpload_StorageErrorsClear()) return false;

		if ( path == UPLOAD_PATH_PERSISTENT ) {
			glBufferStorage( GL_ARRAY_BUFFER, (GLsizeiptr)stats.ringSizeBytes, NULL, persistentFlags );
			if (!R_RendererUpload_BoundStorageMatches(stats.ringSizeBytes)) return false;
			frameBuffers[i].mapped = static_cast<byte *>( glMapBufferRange( GL_ARRAY_BUFFER, 0, stats.ringSizeBytes, mapFlags ) );
			if ( !R_RendererUpload_StorageErrorsClear() || frameBuffers[i].mapped == NULL ) {
				return false;
			}
		} else {
			glBufferDataARB( GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)stats.ringSizeBytes, NULL, GL_STREAM_DRAW_ARB );
			if (!R_RendererUpload_BoundStorageMatches(stats.ringSizeBytes)) return false;
		}
	}

	idVertexCache::BindArrayBuffer( 0 );
	R_GLStateCache_InvalidateBufferBinding( GL_ARRAY_BUFFER, "renderer upload init" );
	return R_RendererUpload_StorageErrorsClear();
}

void idUploadManager::ShutdownFrameBuffers( void ) {
	// a frame on the render thread may be uploading from a staged slot
	R_RenderThread_Sync( "upload frame stream" );
	storageReady = false;
	for ( int i = 0; i < RENDERER_UPLOAD_MAX_FRAME_BUFFERS; ++i ) {
		staged[i].active = false;
		staged[i].data.Clear();
		staged[i].used = staged[i].flushed = 0;
		staged[i].orphaned = false;
		staged[i].reserved = false;
		R_GpuSkinningGL_DropFrame( i );
	}
	// the shadow may be stale at teardown (the modern executor binds the real
	// GL_ARRAY_BUFFER behind it), so force the unmap binds below to be real
	idVertexCache::InvalidateBufferBindings();
	for ( int i = 0; i < RENDERER_UPLOAD_MAX_FRAME_BUFFERS; ++i ) {
		if ( frameFences[i].fence != NULL ) {
			if ( glConfig.isInitialized && glDeleteSync != NULL ) {
				glDeleteSync( frameFences[i].fence );
			}
			frameFences[i].fence = NULL;
		}
		frameFences[i].frame = RENDERER_UPLOAD_INVALID_FRAME;
		frameFences[i].completionUnknown = false;
		frameFences[i].flushed = false;
		publishedFenceFrames[i].store( RENDERER_UPLOAD_INVALID_FRAME, std::memory_order_release );
		if ( frameBuffers[i].vbo != 0 ) {
			if ( frameBuffers[i].mapped != NULL ) {
				if ( path != UPLOAD_PATH_PERSISTENT && glConfig.isInitialized && glUnmapBuffer != NULL ) {
					idVertexCache::BindArrayBuffer( frameBuffers[i].vbo );
					glUnmapBuffer( GL_ARRAY_BUFFER );
				}
				// Persistent mappings are released with their buffer object. Do not unmap storage
				// that queued GPU commands may still be reading.
				frameBuffers[i].mapped = NULL;
			}
			R_RendererUpload_DeleteBufferName( frameBuffers[i].vbo );
		}
		frameBuffers[i].mappedWrittenBytes = 0;
		frameBuffers[i].mappedFlushedBytes = 0;
	}
	idVertexCache::InvalidateBufferBindings();
	if ( glConfig.isInitialized ) {
		idVertexCache::BindArrayBuffer( 0 );
	}
	R_GLStateCache_InvalidateBufferBinding( GL_ARRAY_BUFFER, "renderer upload shutdown" );
}

bool idUploadManager::QueryStorage(rendererUploadStorage_t& output) const {
	if (!R_ImagePolicyRendererThread() || !initialized || !storageReady || !storage.generation ||
		path == UPLOAD_PATH_DISABLED || storage.path != static_cast<unsigned int>(path) ||
		storage.bufferCount != frameBufferCount || storage.bytesPerBuffer != ring[0].Capacity() ||
		storage.bytesPerBuffer <= 0 || frameBufferCount < RENDERER_UPLOAD_MIN_FRAME_BUFFERS ||
		frameBufferCount > RENDERER_UPLOAD_MAX_FRAME_BUFFERS) return false;
	for (int i = 0; i < frameBufferCount; ++i) {
		if (!frameBuffers[i].vbo || (path == UPLOAD_PATH_PERSISTENT && !frameBuffers[i].mapped)) return false;
	}
	output = storage;
	return true;
}

bool R_RendererUpload_QueryStorage(rendererUploadStorage_t& output) {
	return rg_uploadManager.QueryStorage(output);
}

static bool R_RendererUpload_FenceSignaled( GLenum result ) {
	return result == GL_ALREADY_SIGNALED || result == GL_CONDITION_SATISFIED;
}

bool idUploadManager::RetireFrameFence( int slot, uint64_t fenceFrame, uint64_t currentFrame ) {
	if ( !hasSync || slot < 0 || slot >= frameBufferCount ||
			currentFrame < static_cast<uint64_t>( frameBufferCount ) ||
			fenceFrame != currentFrame - static_cast<uint64_t>( frameBufferCount ) ||
			fenceFrame % static_cast<uint64_t>( frameBufferCount ) != static_cast<uint64_t>( slot ) ) {
		return false;
	}

	frameFenceSlot_t &frameFence = frameFences[slot];
	const uint64_t publishedFrame = publishedFenceFrames[slot].load( std::memory_order_acquire );
	const bool receiptMatches = !frameFence.completionUnknown &&
		publishedFrame == fenceFrame && frameFence.frame == fenceFrame;

	// Match Doom 3's two-stage per-fence wait. A timed-out or failed wait drops
	// that sync object rather than introducing a global completion barrier.
	// One frame interval, then 50 ms steps until the fence signals: the slot is rewritten right after, and a GPU
	// still reading it would draw another frame's vertices and indices (garbage indices can fault a native driver).
	// Only GL_WAIT_FAILED (an invalid sync, a lost context) ends the wait without it.
	const auto waitFence = [&]( GLsync fence, bool flushed ) -> bool {
		const GLbitfield flags = flushed ? 0 : GL_SYNC_FLUSH_COMMANDS_BIT;
		stats.frameFenceWaits++;
		GLenum status = glClientWaitSync( fence, flags, RENDERER_UPLOAD_FENCE_WAIT_NS );
		if ( status == GL_TIMEOUT_EXPIRED ) {
			stats.frameFenceTimeouts++;
			stats.frameStalls++;
			R_RendererMetrics_AddBufferStall();
			int steps = 1;
			do {
				if ( ++steps == RENDERER_UPLOAD_FENCE_WARN_STEPS ) {
					common->Warning( "Renderer upload manager: frame %llu still on the GPU after a second; waiting on",
						static_cast<unsigned long long>( fenceFrame ) );
				}
				stats.frameFenceWaits++;
				status = glClientWaitSync( fence, flags, RENDERER_UPLOAD_FENCE_WAIT_NS );
			} while ( status == GL_TIMEOUT_EXPIRED );
		}
		if ( R_RendererUpload_FenceSignaled( status ) ) {
			return true;
		}
		stats.frameFenceWaitFailures++;
		common->Warning( "Renderer upload manager: GPU frame fence wait failed (0x%x)", status );
		return false;
	};

	const auto clearReceipt = [&]() {
		if ( frameFence.fence != NULL ) {
			glDeleteSync( frameFence.fence );
			frameFence.fence = NULL;
		}
		frameFence.frame = RENDERER_UPLOAD_INVALID_FRAME;
		frameFence.completionUnknown = false;
		frameFence.flushed = false;
		publishedFenceFrames[slot].store( RENDERER_UPLOAD_INVALID_FRAME, std::memory_order_release );
		stats.frameFencesRetired++;
	};

	if ( !receiptMatches ) {
		// RC_NOP, r_skipBackEnd, or a failed glFenceSync can leave no trustworthy
		// receipt. Insert a fence now, after all earlier commands in this context:
		// waiting on it waits for everything queued so far (a drain, like glFinish),
		// the only safe answer without the slot's own fence.
		stats.frameFenceFallbacks++;
		common->Warning( "Renderer upload manager: missing or invalid frame fence receipt; inserting an ordered recovery fence" );
		GLsync recoveryFence = glFenceSync( GL_SYNC_GPU_COMMANDS_COMPLETE, 0 );
		if ( recoveryFence == NULL ) {
			stats.frameFenceSubmissionFailures++;
			common->Warning( "Renderer upload manager: ordered recovery fence creation failed; refusing to recycle the persistent slot" );
			return false;
		}
		// (made just now: in no command buffer the GPU got, only the flush sends it)
		( void )waitFence( recoveryFence, false );
		glDeleteSync( recoveryFence );
		clearReceipt();
		return true;
	}

	// A null GLsync with a matching receipt is a deliberate completed-frame
	// marker: this frame made no GPU use of the upload slot.
	if ( frameFence.fence == NULL ) {
		clearReceipt();
		return true;
	}

	( void )waitFence( frameFence.fence, frameFence.flushed );
	clearReceipt();
	return true;
}

bool idUploadManager::SelectFrameBufferForFrame( int preferredFrameBuffer, uint64_t fenceFrame, uint64_t currentFrame ) {
	if ( frameBufferCount <= 0 || preferredFrameBuffer < 0 || preferredFrameBuffer >= frameBufferCount ) {
		return false;
	}
	currentFrameBuffer = preferredFrameBuffer;
	if ( path != UPLOAD_PATH_PERSISTENT ) {
		return true;
	}
	if ( !hasSync ) {
		return false;
	}
	return RetireFrameFence( preferredFrameBuffer, fenceFrame, currentFrame );
}

void idUploadManager::FenceFrame( int frameBufferIndex, uint64_t frameSerial ) {
	if ( path != UPLOAD_PATH_PERSISTENT || !hasSync ||
			frameBufferIndex < 0 || frameBufferIndex >= frameBufferCount ) {
		return;
	}
	if ( frameSerial == RENDERER_UPLOAD_INVALID_FRAME ||
			frameSerial % static_cast<uint64_t>( frameBufferCount ) != static_cast<uint64_t>( frameBufferIndex ) ) {
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
		if ( R_RenderThread_OnRenderThread() ) {
			R_RenderThread_Error( "Renderer upload manager: backend received a frame serial for the wrong upload slot", true );
			return;
		}
#endif
		common->FatalError( "Renderer upload manager: backend received a frame serial for the wrong upload slot" );
		return;
	}

	frameBuffer_t &frame = frameBuffers[frameBufferIndex];
	frameFenceSlot_t &frameFence = frameFences[frameBufferIndex];
	const uint64_t publishedFrame = publishedFenceFrames[frameBufferIndex].load( std::memory_order_acquire );
	const bool sameFrameReceipt = !frameFence.completionUnknown &&
		frameFence.frame == frameSerial && publishedFrame == frameSerial;
	const bool sameFrameFailed = frameFence.completionUnknown && frameFence.frame == frameSerial;
	if ( !sameFrameReceipt && !sameFrameFailed && ( frameFence.fence != NULL ||
			frameFence.frame != RENDERER_UPLOAD_INVALID_FRAME ||
			publishedFrame != RENDERER_UPLOAD_INVALID_FRAME || frameFence.completionUnknown ) ) {
		// A different serial still owns this slot: only BeginFrame's acquire
		// path may retire that generation before the frontend writes into it.
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
		if ( R_RenderThread_OnRenderThread() ) {
			R_RenderThread_Error( "Renderer upload manager: backend reached a slot with an unretired fence", true );
			return;
		}
#endif
		common->FatalError( "Renderer upload manager: backend reached a slot with an unretired fence" );
		return;
	}

	if ( frame.vbo == 0 || ring[frameBufferIndex].Used() <= 0 ) {
		// No upload allocation or GPU-output reservation references this slot.
		// Do not submit a GPU fence for an empty frame: the receipt is enough
		// for the next acquire, and avoids manufacturing sync work for frames
		// that never touched the persistent stream. Preserve an earlier receipt
		// if another command stream for this same frontend frame already used it.
		if ( !sameFrameReceipt && !sameFrameFailed ) {
			frameFence.frame = frameSerial;
			frameFence.completionUnknown = false;
			publishedFenceFrames[frameBufferIndex].store( frameSerial, std::memory_order_release );
		}
		return;
	}

	// A synchronous capture can execute an additional backend command stream
	// inside the same frontend frame (e.g. the manual-save thumbnail). Replace
	// that frame's earlier fence with one after this later stream. GL command
	// ordering makes the newer fence cover every earlier use of the same slot.
	GLsync nextFence = glFenceSync( GL_SYNC_GPU_COMMANDS_COMPLETE, 0 );
	if ( nextFence != NULL ) {
		if ( frameFence.fence != NULL ) {
			glDeleteSync( frameFence.fence );
		}
		frameFence.fence = nextFence;
		frameFence.frame = frameSerial;
		frameFence.completionUnknown = false;
		frameFence.flushed = false;		// until the next swap (Presented)
		publishedFenceFrames[frameBufferIndex].store( frameSerial, std::memory_order_release );
		stats.frameFencesSubmitted++;
	} else {
		// Fence creation failure is not completion. Invalidate this receipt;
		// the next slot acquire will insert an ordered recovery fence.
		stats.frameFenceSubmissionFailures++;
		stats.frameStalls++;
		R_RendererMetrics_AddBufferStall();
		common->Warning( "Renderer upload manager: frame fence creation failed; slot will require ordered recovery before reuse" );
		if ( frameFence.fence != NULL ) {
			glDeleteSync( frameFence.fence );
		}
		frameFence.fence = NULL;
		frameFence.frame = frameSerial;
		frameFence.completionUnknown = true;
		publishedFenceFrames[frameBufferIndex].store( RENDERER_UPLOAD_INVALID_FRAME, std::memory_order_release );
	}
}

void idUploadManager::Presented( void ) {
	for ( int i = 0; i < RENDERER_UPLOAD_MAX_FRAME_BUFFERS; ++i ) {
		if ( frameFences[i].fence != NULL ) {
			frameFences[i].flushed = true;
		}
	}
}

void idUploadManager::CompleteUnusedFrame( int frameBufferIndex, uint64_t frameSerial ) {
	if ( path != UPLOAD_PATH_PERSISTENT || !hasSync ||
			frameBufferIndex < 0 || frameBufferIndex >= frameBufferCount ||
			frameSerial == RENDERER_UPLOAD_INVALID_FRAME ||
			frameSerial % static_cast<uint64_t>( frameBufferCount ) != static_cast<uint64_t>( frameBufferIndex ) ) {
		return;
	}

	frameFenceSlot_t &frameFence = frameFences[frameBufferIndex];
	const uint64_t publishedFrame = publishedFenceFrames[frameBufferIndex].load( std::memory_order_acquire );
	if ( frameFence.frame == frameSerial &&
			( frameFence.completionUnknown || publishedFrame == frameSerial ) ) {
		return;
	}

	// An unused frame adds no GPU work. Carry the previous generation forward,
	// including an unknown receipt: the next acquire can place a recovery fence
	// after all queued commands without a global completion barrier.
	if ( frameSerial >= static_cast<uint64_t>( frameBufferCount ) ) {
		const uint64_t previousFrame = frameSerial - static_cast<uint64_t>( frameBufferCount );
		if ( frameFence.frame == previousFrame &&
				( frameFence.completionUnknown || publishedFrame == previousFrame ) ) {
			frameFence.frame = frameSerial;
			publishedFenceFrames[frameBufferIndex].store(
				frameFence.completionUnknown ? RENDERER_UPLOAD_INVALID_FRAME : frameSerial,
				std::memory_order_release );
			return;
		}
	}

	if ( frameFence.fence != NULL ||
			frameFence.frame != RENDERER_UPLOAD_INVALID_FRAME ||
			publishedFrame != RENDERER_UPLOAD_INVALID_FRAME ||
			frameFence.completionUnknown ) {
		// An unexpected owner must not be overwritten. The next acquire inserts
		// an ordered recovery fence before the slot can be reused.
		return;
	}

	// No earlier GPU use or backend stream can reference this frame's slot.
	frameFence.frame = frameSerial;
	frameFence.completionUnknown = false;
	publishedFenceFrames[frameBufferIndex].store( frameSerial, std::memory_order_release );
}

void idUploadManager::UpdateAllocatorStats( void ) {
	stats.frameStaticUploadBytes = allocator.FrameStaticUploadBytes();
	stats.frameStaticAllocations = allocator.FrameStaticAllocations();
	stats.staticBuffersLive = allocator.StaticBuffersLive();
	stats.staticBytesLive = allocator.StaticBytesLive();
	stats.staticBuffersPooled = allocator.StaticBuffersPooled();
	stats.staticBytesPooled = allocator.StaticBytesPooled();
}

const char *idUploadManager::PathName( void ) const {
	switch ( path ) {
	case UPLOAD_PATH_PERSISTENT:
		return "persistent";
	case UPLOAD_PATH_MAP_RANGE:
		return "map-range";
	case UPLOAD_PATH_SUBDATA:
		return "subdata";
	case UPLOAD_PATH_DISABLED:
	default:
		return "disabled";
	}
}

void R_RendererUpload_Init( const renderBackendCaps_t &caps ) {
	R_RendererUpload_BeginShutdown();
	R_RecordRendererStartupPhase( RENDERER_STARTUP_PHASE_R_RENDERER_UPLOAD_INIT );
	rg_uploadManager.Init( caps );
	R_RendererUpload_EnableFrameAdmission();
}

void R_RendererUpload_Shutdown( void ) {
	R_RendererUpload_BeginShutdown();
	rg_uploadManager.Shutdown();
}

/*
====================
idUploadManager::StagingWanted

With the OpenGL render thread (r_glRenderThread) the front end must not call
GL: the render thread may own the context while the main thread builds the
next frame. Frame temps are written to a per-slot CPU copy. The backend then
uploads that copy with glBufferSubData for the orphaned map-range fallback, or
copies it into persistent mapped storage only after retiring the old slot fence.
A single slot would be rewritten by the next front end under its own upload,
so staged paths need at least two.
====================
*/
bool idUploadManager::StagingWanted( void ) const {
#if defined( OPR06_GLES3 )
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
	// A threaded frontend cannot write a slot that may still be in use by the
	// GPU. Keep persistent uploads mapped, but stage this frame's bytes in CPU
	// memory until its backend has retired the slot fence.
	if ( path == UPLOAD_PATH_PERSISTENT && r_glRenderThread.GetInteger() != 0 ) {
		return frameBufferCount >= 2;
	}
#endif
	// GLES3's orphaned map-range fallback is staged even without a render thread.
	return path != UPLOAD_PATH_DISABLED && path != UPLOAD_PATH_PERSISTENT && frameBufferCount >= 2;
#elif defined( OPR06_GL_RENDER_THREAD_MODULE )
	return r_glRenderThread.GetInteger() != 0 && path != UPLOAD_PATH_DISABLED && path != UPLOAD_PATH_PERSISTENT
		&& frameBufferCount >= 2;
#else
	return false;
#endif
}

int idUploadManager::FrameBufferIndex( void ) const {
	return ( currentFrameBuffer >= 0 && currentFrameBuffer < frameBufferCount &&
			( staged[currentFrameBuffer].active || path == UPLOAD_PATH_PERSISTENT ) )
		? currentFrameBuffer : -1;
}

int idUploadManager::ActiveFrameBufferIndex( void ) const {
	int frameBufferIndex = -1;
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
	// The render-thread backend owns the immutable frameData snapshot it was
	// handed. Do not even read the producer's mutable currentFrameBuffer here.
	if ( R_RenderThread_OnRenderThread() ) {
		const frameData_t *backEndFrame = R_BackEndFrameData();
		if ( backEndFrame != NULL && backEndFrame->uploadFrameBuffer >= 0 ) {
			frameBufferIndex = backEndFrame->uploadFrameBuffer;
		}
	} else {
		frameBufferIndex = currentFrameBuffer;
	}
#else
	frameBufferIndex = currentFrameBuffer;
#endif
	return frameBufferIndex >= 0 && frameBufferIndex < frameBufferCount
		? frameBufferIndex : -1;
}

uint64_t idUploadManager::FrameSerial( void ) const {
	return currentFrameSerial;
}

int idUploadManager::StagedFrameBuffer( int frameBufferIndex ) const {
	return frameBufferIndex >= 0 && frameBufferIndex < frameBufferCount &&
			staged[frameBufferIndex].active ? frameBufferIndex : -1;
}

bool idUploadManager::CanQueueGpuSkinning( int frameBufferIndex ) const {
	if ( frameBufferIndex < 0 || frameBufferIndex >= frameBufferCount ) {
		return false;
	}
	if ( staged[frameBufferIndex].active ) {
		return true;
	}
#if defined( OPR06_GLES3 )
	// Persistent GLES slots can reserve GPU-written output ranges in the same
	// retired per-frame buffer. Use the same cached-source/palette-batch path as
	// staged streaming instead of uploading bind pose and weights every frame.
	return path == UPLOAD_PATH_PERSISTENT;
#else
	return false;
#endif
}

/*
====================
idUploadManager::FlushStagedFrame

Threaded slots use CPU staging so the frontend never has to seize the GL
context merely to retire a fence. Persistent storage is copied into its mapped
range only after the backend retires the prior slot generation; the orphaned
map-range fallback keeps its glBufferData + glBufferSubData path.
====================
*/
void idUploadManager::FlushPersistentFrame( int frameBufferIndex ) {
	if ( path != UPLOAD_PATH_PERSISTENT || persistentCoherent ||
			frameBufferIndex < 0 || frameBufferIndex >= frameBufferCount ) {
		return;
	}
	frameBuffer_t &frame = frameBuffers[frameBufferIndex];
	if ( frame.vbo == 0 || frame.mapped == NULL ||
			frame.mappedWrittenBytes <= frame.mappedFlushedBytes ) {
		return;
	}
	// Keep the vertex-array binding untouched: buffer storage is the same
	// object regardless of target, and COPY_WRITE_BUFFER is core GLES 3.0.
	glBindBuffer( GL_COPY_WRITE_BUFFER, frame.vbo );
	glFlushMappedBufferRange( GL_COPY_WRITE_BUFFER, frame.mappedFlushedBytes,
		frame.mappedWrittenBytes - frame.mappedFlushedBytes );
	glBindBuffer( GL_COPY_WRITE_BUFFER, 0 );
	frame.mappedFlushedBytes = frame.mappedWrittenBytes;
}

void idUploadManager::FlushStagedFrame( int frameBufferIndex ) {
	if ( frameBufferIndex < 0 || frameBufferIndex >= frameBufferCount ||
			!staged[frameBufferIndex].active ) {
		return;
	}
	stagedFrame_t &slot = staged[frameBufferIndex];
	frameBuffer_t &frame = frameBuffers[frameBufferIndex];
	if ( frame.vbo == 0 ) {
		return;
	}

	if ( slot.used <= slot.flushed && ( slot.orphaned || !slot.reserved ) ) {
		return;
	}

	if ( path == UPLOAD_PATH_PERSISTENT ) {
		// The frontend wrote into a private CPU staging copy while the render
		// thread owned the GL context. The old fence is retired before we reach
		// this point, so it is now safe to copy into the persistent VBO.
		if ( slot.used > slot.flushed ) {
			if ( frame.mapped == NULL ) {
				common->FatalError( "Renderer upload manager: persistent frame slot %d lost its mapping", frameBufferIndex );
				return;
			}
			const int pendingBytes = slot.used - slot.flushed;
			SIMDProcessor->Memcpy( frame.mapped + slot.flushed, slot.data.Ptr() + slot.flushed, pendingBytes );
			if ( slot.used > frame.mappedWrittenBytes ) {
				frame.mappedWrittenBytes = slot.used;
			}
			slot.flushed = slot.used;
		}
		return;
	}
	idVertexCache::InvalidateBufferBindings();
	idVertexCache::BindArrayBuffer( frame.vbo );
	if ( !slot.orphaned ) {
		glBufferDataARB( GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)stats.ringSizeBytes, NULL, GL_STREAM_DRAW_ARB );
		slot.orphaned = true;
		slot.flushed = 0;
	}
	if ( slot.used > slot.flushed ) {
		glBufferSubDataARB( GL_ARRAY_BUFFER_ARB, slot.flushed, (GLsizeiptrARB)( slot.used - slot.flushed ), slot.data.Ptr() + slot.flushed );
		slot.flushed = slot.used;
	}
	// client-memory-safe bindings, as idVertexCache::EndFrame leaves them inline
	idVertexCache::BindArrayBuffer( 0 );
	R_GLStateCache_InvalidateBufferBinding( GL_ARRAY_BUFFER, "renderer upload staged flush" );
}

void idUploadManager::FlushFrameWrites( int frameBufferIndex ) {
	if ( frameBufferIndex < 0 || frameBufferIndex >= frameBufferCount ) {
		return;
	}
	// Direct-mapped (non-staged) persistent slots are populated through their
	// mapped pointer. Publish only the dirty range before its next GPU consumer.
	FlushPersistentFrame( frameBufferIndex );
}

void R_RendererUpload_BeginFrame( int frameCount ) {
	if ( !rg_uploadFrameAdmissionOpen.load( std::memory_order_acquire ) ) {
		return;
	}
	rg_uploadManager.BeginFrame( frameCount );
	frameData->uploadFrameBuffer = rg_uploadManager.FrameBufferIndex();
	frameData->uploadFrameSerial = rg_uploadManager.FrameSerial();
}

void idUploadManager::BackEndFrameBegin( int frameBufferIndex ) {
	const bool validFrame = frameBufferIndex >= 0 && frameBufferIndex < frameBufferCount;
#if defined( OPR06_GLES3 ) && defined( OPR06_GL_RENDER_THREAD_MODULE )
	if ( validFrame && path == UPLOAD_PATH_PERSISTENT && staged[frameBufferIndex].active ) {
		// The immutable backend snapshot identifies this slot's generation; do
		// not read currentFrameSerial, which the frontend may already have advanced.
		const frameData_t *backendFrame = R_BackEndFrameData();
		const uint64_t frameSerial = backendFrame != NULL
			? backendFrame->uploadFrameSerial : RENDERER_UPLOAD_INVALID_FRAME;
		if ( frameSerial == RENDERER_UPLOAD_INVALID_FRAME ||
				frameSerial % static_cast<uint64_t>( frameBufferCount ) != static_cast<uint64_t>( frameBufferIndex ) ) {
			if ( R_RenderThread_OnRenderThread() ) {
				R_RenderThread_Error( "Renderer upload manager: backend has no matching persistent upload frame serial", true );
				return;
			}
			common->FatalError( "Renderer upload manager: backend has no matching persistent upload frame serial" );
			return;
		}
		const uint64_t publishedFrame = publishedFenceFrames[frameBufferIndex].load( std::memory_order_acquire );
		const bool sameFrameAlreadySubmitted =
			frameFences[frameBufferIndex].frame == frameSerial && publishedFrame == frameSerial;
		// A synchronous capture may execute another backend stream for the
		// same frontend frame. Its earlier fence covers this slot generation;
		// GL command ordering lets the later FenceFrame replace it afterwards.
		if ( !sameFrameAlreadySubmitted &&
				frameSerial >= static_cast<uint64_t>( frameBufferCount ) ) {
			const uint64_t previousFrame = frameSerial - static_cast<uint64_t>( frameBufferCount );
			const unsigned long long retirementBegin = R_RendererMetrics_CpuClock();
			const bool retired = RetireFrameFence( frameBufferIndex, previousFrame, frameSerial );
			R_RendererMetrics_EndUploadRetirement( retirementBegin );
			if ( !retired ) {
				if ( R_RenderThread_OnRenderThread() ) {
					R_RenderThread_Error( va( "Renderer upload manager: persistent slot %d could not retire frame %llu",
						frameBufferIndex, static_cast<unsigned long long>( previousFrame ) ), true );
					return;
				}
				common->FatalError( "Renderer upload manager: persistent slot %d could not retire frame %llu",
					frameBufferIndex, static_cast<unsigned long long>( previousFrame ) );
				return;
			}
		}
	}
#endif
	// Only after the old GPU use is retired may the backend consume this slot's
	// staged bytes or run GPU skinning into its reserved output range.
	// the frontend of the next frame may be queuing more of both meanwhile
	const bool skinning = validFrame ? R_GpuSkinningGL_TakeQueued( frameBufferIndex ) : false;
	allocator.ExecuteDeferred();
	// For GLES3 persistent uploads, staged bytes are copied into the mapping
	// here before one range flush. The streaming fallback keeps its orphan +
	// subdata behavior in the same helper.
	FlushStagedFrame( frameBufferIndex );
	FlushPersistentFrame( frameBufferIndex );
	if ( skinning ) {
		R_GpuSkinningGL_RunQueued();
	}
}

void R_RendererUpload_CompleteUnusedFrame( int frameBufferIndex, uint64_t frameSerial ) {
	rg_uploadManager.CompleteUnusedFrame( frameBufferIndex, frameSerial );
}

void R_RendererUpload_FlushStagedFrame( int frameBufferIndex ) {
	rg_uploadManager.BackEndFrameBegin( frameBufferIndex );
}

void R_RendererUpload_FlushFrameWrites( void ) {
	rg_uploadManager.FlushFrameWrites( rg_uploadManager.ActiveFrameBufferIndex() );
}

void R_RendererUpload_FenceFrame( int frameBufferIndex, uint64_t frameSerial ) {
	rg_uploadManager.FenceFrame( frameBufferIndex, frameSerial );
}

void R_RendererUpload_Presented( void ) {
	rg_uploadManager.Presented();
}

bool R_RendererUpload_CanQueueGpuSkinning( void ) {
	return rg_uploadManager.CanQueueGpuSkinning(
		rg_uploadManager.ActiveFrameBufferIndex() );
}

void R_RendererUpload_EndFrame( void ) {
	rg_uploadManager.EndFrame();
}

bool R_RendererUpload_AllocFrameTemp( void *data, int bytes, int alignment, rendererUploadAllocation_t &allocation ) {
	return rg_uploadManager.AllocFrameTemp(
		data, bytes, alignment, rg_uploadManager.ActiveFrameBufferIndex(), allocation );
}

bool R_RendererUpload_ReserveFrameTemp( int bytes, int alignment, rendererUploadAllocation_t &allocation ) {
	return rg_uploadManager.ReserveFrameTemp(
		bytes, alignment, rg_uploadManager.ActiveFrameBufferIndex(), allocation );
}

int R_RendererUpload_StagedFrameBuffer( void ) {
	return rg_uploadManager.StagedFrameBuffer(
		rg_uploadManager.ActiveFrameBufferIndex() );
}

int R_RendererUpload_FrameBufferIndex( void ) {
	return rg_uploadManager.ActiveFrameBufferIndex();
}

bool R_RendererUpload_AllocStaticBuffer( void *data, int bytes, bool indexBuffer, bool streamDraw, unsigned int &vbo ) {
	return rg_uploadManager.AllocStaticBuffer( data, bytes, indexBuffer, streamDraw, vbo );
}

bool R_RendererUpload_DeferringGL( void ) {
	return rg_uploadManager.DeferringGL();
}

void R_RendererUpload_FreeStaticBuffer( unsigned int &vbo, int bytes, bool indexBuffer ) {
	rg_uploadManager.FreeStaticBuffer( vbo, bytes, indexBuffer );
}

void R_RendererUpload_RecordLegacyUpload( int bytes ) {
	rg_uploadManager.RecordLegacyUpload( bytes );
}

void R_RendererUpload_RecordLegacyStall( void ) {
	rg_uploadManager.RecordLegacyStall();
}

const rendererUploadStats_t &R_RendererUpload_Stats( void ) {
	return rg_uploadManager.Stats();
}

bool R_RendererUpload_DynamicFrameBridgeAvailable( void ) {
	return rg_uploadManager.DynamicFrameBridgeAvailable();
}

bool R_RendererUpload_StaticBufferAllocatorAvailable( void ) {
	return rg_uploadManager.StaticBufferAllocatorAvailable();
}

int R_RendererUpload_FrameCapacity( void ) {
	return rg_uploadManager.FrameCapacity();
}

bool RendererUpload_RunSelfTest( void ) {
	idRingBuffer ring;
	bool wrapped = false;

	ring.Init( 1024, false );
	ring.BeginFrame();
	if ( ring.Allocate( 1, 16, wrapped ) != 0 || wrapped ) {
		common->Printf( "RendererUpload self-test failed: first aligned allocation\n" );
		return false;
	}
	if ( ring.Allocate( 15, 16, wrapped ) != 16 || wrapped ) {
		common->Printf( "RendererUpload self-test failed: second aligned allocation\n" );
		return false;
	}
	if ( ring.HighWater() != 31 ) {
		common->Printf( "RendererUpload self-test failed: high-water tracking\n" );
		return false;
	}
	if ( ring.Allocate( 2048, 16, wrapped ) != -1 ) {
		common->Printf( "RendererUpload self-test failed: oversize allocation\n" );
		return false;
	}
	ring.BeginFrame();
	if ( ring.Used() != 0 || ring.HighWater() != 0 || ring.OverflowBytes() != 0 ) {
		common->Printf( "RendererUpload self-test failed: begin-frame reset\n" );
		return false;
	}
	if ( ring.Allocate( 1024, 1, wrapped ) != 0 || wrapped || ring.Used() != 1024 ) {
		common->Printf( "RendererUpload self-test failed: exact allocation\n" );
		return false;
	}
	if ( ring.Allocate( 1, 1, wrapped ) != -1 || !wrapped ) {
		common->Printf( "RendererUpload self-test failed: overflow detection\n" );
		return false;
	}
	ring.Shutdown();

	idBufferAllocator allocator;
	allocator.Init( 2048, false );
	allocator.BeginFrame();
	if ( allocator.Capacity() != 2048 || allocator.FrameStaticUploadBytes() != 0 || allocator.FrameStaticAllocations() != 0 ) {
		common->Printf( "RendererUpload self-test failed: allocator begin-frame state\n" );
		return false;
	}
	allocator.Shutdown();

	if ( R_RendererUpload_StaticBufferAllocatorAvailable() ) {
		byte data[16];
		memset( data, 0x5a, sizeof( data ) );
		unsigned int vbo = 0;
		if ( !R_RendererUpload_AllocStaticBuffer( data, sizeof( data ), false, false, vbo ) || vbo == 0 ) {
			common->Printf( "RendererUpload self-test failed: static buffer allocation\n" );
			return false;
		}
		const rendererUploadStats_t &stats = R_RendererUpload_Stats();
		if ( stats.frameStaticUploadBytes < static_cast<int>( sizeof( data ) ) || stats.frameStaticAllocations <= 0 || stats.staticBuffersLive <= 0 ) {
			common->Printf( "RendererUpload self-test failed: static buffer stats\n" );
			R_RendererUpload_FreeStaticBuffer( vbo, sizeof( data ), false );
			return false;
		}
		R_RendererUpload_FreeStaticBuffer( vbo, sizeof( data ), false );
		if ( vbo != 0 ) {
			common->Printf( "RendererUpload self-test failed: static buffer free\n" );
			return false;
		}
	}

	common->Printf(
		"RendererUpload self-test passed (ring, allocator, static buffers, buffers=%d persistent=%d lowOverheadDefault=%d fences=%d/%d submitFailures=%d waits=%d timeouts=%d fallbacks=%d waitFailures=%d sync=%d)\n",
		R_RendererUpload_Stats().ringBufferCount,
		R_RendererUpload_Stats().persistentMapped ? 1 : 0,
		R_RendererUpload_Stats().lowOverheadPersistentDefault ? 1 : 0,
		R_RendererUpload_Stats().frameFencesSubmitted,
		R_RendererUpload_Stats().frameFencesRetired,
		R_RendererUpload_Stats().frameFenceSubmissionFailures,
		R_RendererUpload_Stats().frameFenceWaits,
		R_RendererUpload_Stats().frameFenceTimeouts,
		R_RendererUpload_Stats().frameFenceFallbacks,
		R_RendererUpload_Stats().frameFenceWaitFailures,
		R_RendererUpload_Stats().fenceSyncAvailable ? 1 : 0 );
	return true;
}
