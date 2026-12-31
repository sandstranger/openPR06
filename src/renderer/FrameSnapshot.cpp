// Copyright (C) 2026 DarkMatter Productions
#include "tr_local.h"
#include "GpuSkinning.h"
#include "RendererMetrics.h"
#include "FrameSnapshotCopy.h"
#include "FrameSnapshotRetain.h"
#include <cstdint>
#include <new>
#include <ctime>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#if defined( __ANDROID__ ) || defined( __linux__ )
#include <pthread.h>
#endif

struct frameLightReceipt_s {
	frameLightReceipt_s *next;
	idRenderLightLocal *source;
	idRenderLightLocal *snapshot;
};

namespace {
// Main-thread diagnostics, enabled explicitly for a measured window. Ordinary
// play pays no clock reads or per-copy accounting.
struct snapshotStats_t {
	unsigned long long copiedBytes, reusedBytes, cacheBytes, geometryBytes, copies, views, frames, microseconds;
	unsigned long long retainedVertexBytes;	// part of reusedBytes: static vertex-class bytes served across views
	unsigned long long temporaryIndexBytes;	// frame-temporary index bytes kept out of the retained cache
	unsigned long long omittedBytes;		// front-end-only stream bytes the snapshot did not take
	unsigned long long aliasedVertexBytes;	// tri->verts bytes served directly from tri->ambientCache
	unsigned long long threadWork;		// SnapshotThreadWork() units spent freezing views
	int lastFrame;
};
snapshotStats_t snapshotStats = {};
// Work done on the calling thread rather than wall time: cycles on Windows,
// nanoseconds where POSIX has a thread CPU clock, otherwise 0. Time the
// thread spends preempted by other processes does not count, so builds can
// still be compared on a busy host; memory contention still does.
unsigned long long SnapshotThreadWork() {
#if defined( _WIN32 )
	ULONG64 cycles = 0;
	return QueryThreadCycleTime( GetCurrentThread(), &cycles ) ? static_cast<unsigned long long>( cycles ) : 0;
#elif defined( CLOCK_THREAD_CPUTIME_ID )
	timespec now;
	return clock_gettime( CLOCK_THREAD_CPUTIME_ID, &now ) == 0
		? static_cast<unsigned long long>( now.tv_sec ) * 1000000000ull + static_cast<unsigned long long>( now.tv_nsec ) : 0;
#else
	return 0;
#endif
}
const char *SnapshotThreadWorkUnit() {
#if defined( _WIN32 )
	return "cycles";
#elif defined( CLOCK_THREAD_CPUTIME_ID )
	return "ns";
#else
	return "none";
#endif
}
bool snapshotProfiling = false;
idCVar r_vkSnapshotRetain( "r_vkSnapshotRetain", "2", CVAR_RENDERER | CVAR_INTEGER,
	"retain validated immutable copies across overlap frames: 0 = per-view copies only, 1 = index streams, 2 = index streams and static vertex streams", 0, 2 );
idCVar r_snapshotWorkers( "r_snapshotWorkers", "-1", CVAR_RENDERER | CVAR_INTEGER,
	"0 = the main thread alone resolves a frozen view's geometry streams (validates the retained versions, copies the rest), otherwise the front end's worker threads (r_frontEndWorkers) share it", -1, 8 );
idCVar r_frontEndWorkers( "r_frontEndWorkers", "-1", CVAR_RENDERER | CVAR_INTEGER,
	"threads that share the front end's jobs with the main thread (the occlusion buffer, animated models and the interactions built for them, a frozen view's streams): -1 = by core count, 0 = the main thread alone", -1, MAX_FRONT_END_JOB_THREADS - 1 );

// The OpenGL ES 3.0 back end reads a static triangle's vertexes and indexes (the
// world's, a static model's, their light triangles') where the front end keeps
// them, as Doom 3 BFG's does: the snapshot copies the records (triangles, caches,
// entities, lights) and not those two arrays, which were most of its work (6 MB
// compared a frame on a phone). A freed surface's arrays are held until no frame
// that may have reached them is being drawn (R_FreeRetiredTriArrays, tr_main.cpp),
// and a static surface's do not change while it lives. The Vulkan back end
// uploads from CPU copies and keeps copying them.
#if defined( OPR06_GLES3 )
const bool snapshotGeometryByReference = true;
#else
const bool snapshotGeometryByReference = false;
#endif

// The retained versions are split by source address into shards. While a view's
// streams resolve, each shard belongs to one thread: a source always maps to the
// same shard, so its versions, refusals and recency stay in one place and no
// shard needs a lock. Each keeps an equal part of the byte and entry budgets.
const int SNAPSHOT_SHARDS = 8;
const std::size_t RETAINED_INDEX_BYTES = std::size_t( 64 ) * 1024 * 1024;
const std::size_t RETAINED_STREAM_BYTES = std::size_t( 128 ) * 1024 * 1024;
// A view whose streams total less resolves on the main thread alone: waking the
// workers would cost more than it saves (GUI and small subviews).
const std::size_t SNAPSHOT_PARALLEL_BYTES = 256 * 1024;

struct shardStats_t {
	unsigned long long copiedBytes, reusedBytes, retainedVertexBytes, geometryBytes, cacheBytes, copies;
};

struct snapshotShard_t {
	idFrameSnapshotRetainedIndexes indexes;
	idFrameSnapshotRetainedStreams streams;
	// Either frame slot's versions; a submitted frame releases them at
	// retirement. A slot's holders all empty together, under one epoch.
	std::vector<std::shared_ptr<const void>> leases[2];
	std::vector<int> requests;		// this view's requests on the shard, in freezing order
	shardStats_t stats;
	snapshotShard_t()
		: indexes( RETAINED_INDEX_BYTES / SNAPSHOT_SHARDS, idFrameSnapshotRetainedIndexes::maximumEntries / SNAPSHOT_SHARDS )
		, streams( RETAINED_STREAM_BYTES / SNAPSHOT_SHARDS, idFrameSnapshotRetainedStreams::maximumEntries / SNAPSHOT_SHARDS ) {}
};
// Never deleted: exit() must not run their destructors.
snapshotShard_t *const snapshotShards = new snapshotShard_t[SNAPSHOT_SHARDS];

int SnapshotShard( const void *source ) {
	std::size_t hash = reinterpret_cast<std::uintptr_t>( source ) >> 4;
	hash ^= hash >> 17;
	hash *= 0xed5ad4bbu;
	return static_cast<int>( ( hash ^ ( hash >> 11 ) ) % SNAPSHOT_SHARDS );
}

// Each holder's epoch changes whenever it is emptied (see Lease).
std::uint64_t retainedLeaseEpochs[2] = { 1, 2 };
std::uint64_t retainedLeaseEpochCounter = 2;
void ReleaseRetainedLeases( int slot, bool shrink = false ) {
	for ( int i = 0; i < SNAPSHOT_SHARDS; ++i ) {
		snapshotShards[i].leases[slot].clear();
		if ( shrink ) snapshotShards[i].leases[slot].shrink_to_fit();
	}
	retainedLeaseEpochs[slot] = ++retainedLeaseEpochCounter;
}
void ClearRetainedIndexes() { for ( int i = 0; i < SNAPSHOT_SHARDS; ++i ) snapshotShards[i].indexes.Clear(); }
void ClearRetainedStreams() { for ( int i = 0; i < SNAPSHOT_SHARDS; ++i ) snapshotShards[i].streams.Clear(); }
std::size_t RetainedStreamEntries() {
	std::size_t entries = 0;
	for ( int i = 0; i < SNAPSHOT_SHARDS; ++i ) entries += snapshotShards[i].streams.Size();
	return entries;
}

// The source ranges one view freezes. Freezing records a request per distinct
// range (source address and length) and the pointer fields of the copies that
// take it; the view resolves them all at its end, the shards in parallel.
enum streamKind_t : unsigned char {
	STREAM_COPY,		// a per-view copy in frame memory
	STREAM_INDEXES,		// a retained index version, validated against the source
	STREAM_VERTEXES		// a retained vertex-class version of static geometry
};
enum streamBucket_t : unsigned char { BUCKET_NONE, BUCKET_GEOMETRY, BUCKET_CACHE };
struct streamRequest_t {
	const void *source;
	std::size_t bytes;
	void *data;				// STREAM_COPY: allocated when recorded; otherwise set by the resolve
	streamKind_t kind;
	streamBucket_t bucket;	// what a copy counts as in the statistics
	bool neverRewritten;	// STREAM_VERTEXES: the range never compared unequal since it was retained
};
// a copied header of a persistent vertex cache: it names its source once the resolve finds its bytes immutable
struct staticCache_t {
	vertCache_t *copy;
	const vertCache_t *source;
	int request;
};
struct streamField_t {
	void *field;			// the address of a pointer member of a copy
	int request;
};

// (source, length) to request, for one view. Storage persists across views and
// a view starts by advancing the generation, as idFrameSnapshotIdentities does.
class streamTable_t {
	struct entry_t {
		const void *source;
		std::size_t bytes;
		int request;
		std::uint32_t generation;
	};
	std::vector<entry_t> entries;
	std::size_t count = 0;
	std::uint32_t generation = 1;
	static std::size_t Hash( const void *source, std::size_t bytes ) {
		std::size_t hash = ( reinterpret_cast<std::uintptr_t>( source ) >> 4 ) ^ bytes;
		hash ^= hash >> 17;
		hash *= 0xed5ad4bbu;
		return hash ^ ( hash >> 11 );
	}
	std::size_t Slot( const void *source, std::size_t bytes ) const {
		const std::size_t mask = entries.size() - 1;
		std::size_t slot = Hash( source, bytes ) & mask;
		while ( entries[slot].generation == generation && ( entries[slot].source != source || entries[slot].bytes != bytes ) ) {
			slot = ( slot + 1 ) & mask;
		}
		return slot;
	}
	void Grow() {
		std::vector<entry_t> previous( entries.size() < 1024 ? 1024 : entries.size() * 2, entry_t{ nullptr, 0, 0, 0 } );
		previous.swap( entries );
		for ( const entry_t &entry : previous ) {
			if ( entry.generation == generation ) entries[Slot( entry.source, entry.bytes )] = entry;
		}
	}
public:
	void Begin() {
		count = 0;
		if ( ++generation == 0 ) {
			for ( entry_t &entry : entries ) entry.generation = 0;
			generation = 1;
		}
	}
	void Release() {
		std::vector<entry_t>().swap( entries );
		count = 0;
	}
	// The request slot for the range; a range new to this view starts at -1.
	int &Insert( const void *source, std::size_t bytes, bool &inserted ) {
		if ( ( count + 1 ) * 2 > entries.size() ) Grow();
		entry_t &entry = entries[Slot( source, bytes )];
		inserted = entry.generation != generation;
		if ( inserted ) {
			entry = entry_t{ source, bytes, -1, generation };
			++count;
		}
		return entry.request;
	}
};

struct snapshotStreams_t {
	streamTable_t table;
	std::vector<streamRequest_t> requests;
	std::vector<streamField_t> fields;
	std::vector<staticCache_t> staticCaches;
	std::size_t bytes = 0;		// of the distinct ranges
	int slot = 0;				// the frame slot and lease epoch of the view resolving
	std::uint64_t epoch = 0;
	void Begin() {
		table.Begin();
		requests.clear();
		fields.clear();
		staticCaches.clear();
		bytes = 0;
		for ( int i = 0; i < SNAPSHOT_SHARDS; ++i ) snapshotShards[i].requests.clear();
	}
};
snapshotStreams_t &snapshotStreams = *new snapshotStreams_t;	// never deleted, as the shards

// Fork-join threads of the front end (R_RunFrontEndJobs): the resolve below, the occlusion buffer, the animated
// models' jobs. Run hands out job indexes under the lock; the calling thread takes jobs too and returns once every
// job has finished, so a worker that wakes late finds nothing left and sleeps again. Jobs are a few dozen a run
// (the callers hand out chunks), so the lock is not the cost. Never deleted: the threads sleep in it through exit().
thread_local int frontEndJobSlot = -1;	// the slot of the job this thread runs: 0 the caller, 1.. a worker; -1 none
class frontEndWorkers_t {
	std::mutex mutex;
	std::condition_variable wake, done;
	std::vector<std::thread> threads;
	frontEndJob_t job = nullptr;
	void *data = nullptr;
	int jobs = 0, next = 0, completed = 0;
	bool stopping = false;
	void Work( int slot ) {
#if defined( __ANDROID__ ) || defined( __linux__ )
		pthread_setname_np( pthread_self(), "R_FrontEnd" );
#endif
		frontEndJobSlot = slot;
		std::unique_lock<std::mutex> lock( mutex );
		for ( ;; ) {
			wake.wait( lock, [this] { return stopping || next < jobs; } );
			if ( stopping ) return;
			const int index = next++;
			const frontEndJob_t run = job;
			void *const runData = data;
			lock.unlock();
			run( index, slot, runData );
			lock.lock();
			if ( ++completed == jobs ) done.notify_all();
		}
	}
public:
	int Count() const { return static_cast<int>( threads.size() ); }
	void Resize( int count ) {
		if ( count == Count() ) return;
		Stop();
		for ( int i = 0; i < count; ++i ) threads.emplace_back( &frontEndWorkers_t::Work, this, i + 1 );
	}
	void Stop() {
		{
			std::lock_guard<std::mutex> lock( mutex );
			stopping = true;
		}
		wake.notify_all();
		for ( std::thread &thread : threads ) thread.join();
		threads.clear();
		std::lock_guard<std::mutex> lock( mutex );
		stopping = false;
	}
	void Run( int count, frontEndJob_t fn, void *fnData ) {
		std::unique_lock<std::mutex> lock( mutex );
		job = fn;
		data = fnData;
		jobs = count;
		next = 0;
		completed = 0;
		lock.unlock();
		wake.notify_all();
		lock.lock();
		frontEndJobSlot = 0;
		while ( next < jobs ) {
			const int index = next++;
			lock.unlock();
			fn( index, 0, fnData );
			lock.lock();
			++completed;
		}
		frontEndJobSlot = -1;
		done.wait( lock, [this] { return completed == jobs; } );
		job = nullptr;
		data = nullptr;
		jobs = next = completed = 0;
	}
};
frontEndWorkers_t &frontEndWorkers = *new frontEndWorkers_t;
std::mutex &frontEndRunMutex = *new std::mutex;	// one run at a time: a second thread's run waits for the first

// A copy owned by the frame's holder, for a range the shard would not retain
// (refused after a rewrite, or larger than the shard's budget).
void *OwnedCopy( const void *source, std::size_t bytes, std::vector<std::shared_ptr<const void>> &holder ) {
	auto copy = std::make_shared<idFrameSnapshotRetainedStreams::block_t>( bytes );
	std::memcpy( copy->data(), source, bytes );
	void *data = copy->data();
	holder.push_back( std::move( copy ) );
	return data;
}

void ResolveShard( int index ) {
	const int slot = snapshotStreams.slot;
	const std::uint64_t epoch = snapshotStreams.epoch;
	snapshotShard_t &shard = snapshotShards[index];
	std::vector<std::shared_ptr<const void>> &holder = shard.leases[slot];
	shardStats_t &stats = shard.stats;
	std::vector<streamRequest_t> &requests = snapshotStreams.requests;
	for ( const int requestIndex : shard.requests ) {
		streamRequest_t &request = requests[requestIndex];
		bool reused = false;
		if ( request.kind == STREAM_COPY ) {
			std::memcpy( request.data, request.source, request.bytes );
		} else if ( request.kind == STREAM_INDEXES ) {
			request.data = const_cast<std::uint32_t *>( shard.indexes.Lease( request.source, request.bytes, epoch, holder, reused ) );
		} else {
			request.data = const_cast<void *>( shard.streams.Lease( request.source, request.bytes, epoch, holder, reused, &request.neverRewritten ) );
			if ( reused ) stats.retainedVertexBytes += request.bytes;
		}
		if ( request.data == nullptr ) request.data = OwnedCopy( request.source, request.bytes, holder );
		if ( reused ) {
			stats.reusedBytes += request.bytes;
		} else {
			stats.copiedBytes += request.bytes;
			stats.copies++;
			if ( request.bucket == BUCKET_GEOMETRY ) stats.geometryBytes += request.bytes;
			else if ( request.bucket == BUCKET_CACHE ) stats.cacheBytes += request.bytes;
		}
	}
}

// One view's identities: geometry, caches, surfaces and entities. Reused by
// every view; only one view is frozen at a time.
idFrameSnapshotIdentities snapshotGeometry, snapshotCaches, snapshotSurfaces, snapshotEntities;
bool snapshotInProgress = false;

// The Vulkan consumer never reads these streams: silhouette indexes and
// edges, face planes, dominant triangles, shadow vertexes and the mirrored
// and duplicated vertex tables feed the front end's shadow volumes, culling
// and tangent derivation, which ran before the snapshot. The back end derives
// tangents only to repair GPU skinning a view deferred, and preparation has
// already finished that for every snapshot copy. The debug tools below read
// some of them, null-checked; a snapshot taken while one is enabled keeps
// them all. Omitting them leaves the counts and nulls the pointers, so a
// reader that was missed fails at once rather than reading a live stream.
bool SnapshotKeepsFrontEndStreams() {
	return r_showEdges.GetBool() || r_showDominantTri.GetBool() || r_showTextureVectors.GetFloat() != 0.0f;
}

// Candidates for cross-view retention are the vertex-class streams of static
// geometry: a world area or a static model drawn through its own persistent
// triangle record. Everything posed or deformed keeps its per-view copy:
// - an entity with a dynamic model, joints or a non-static model class
//   (animated meshes, effects, liquids, beams, GUI and other generated models);
// - frame-allocated triangle records: material deforms, decals, overlays and
//   dynamic light or shadow tris, whatever entity draws them;
// - surfaces with a GPU-skinning sidecar, captured previous positions or a
//   packed MD5R mesh, and every frame-temporary vertex cache.
// The classification selects candidates only; idFrameSnapshotRetainedStreams
// still compares the complete range before it reuses a version.
bool StableSpace( const viewEntity_t *space ) {
	const idRenderEntityLocal *def = space != NULL ? space->entityDef : NULL;
	return def != NULL && def->dynamicModel == NULL && def->parms.joints == NULL
		&& def->parms.hModel != NULL && def->parms.hModel->IsDynamicModel() == DM_STATIC;
}

bool StableGeometry( const srfTriangles_t *tri ) {
	return !tri->deformedSurface && !tri->gpuSkinningDeferred && tri->numGpuSkinningVerts == 0
		&& tri->gpuSkinningJointPalette == NULL && tri->previousPositions == NULL
		&& !R_TriHasPrimBatchMesh( tri ) && !R_FrameMemoryContains( tri );
}

// The command arena owns these copies. No model/def/cache destructor runs on
// them: they are render inputs, with all mutable streams copied below.
template<class T> T *Copy( const T *source, size_t count = 1 ) {
	if ( source == NULL || count == 0 ) return NULL;
	if ( count > ( idMath::INT_MAX - 16 ) / sizeof( T ) ) {
		common->FatalError( "render snapshot size overflow" );
	}
	T *result = static_cast<T *>( R_FrameAlloc( static_cast<int>( count * sizeof( T ) ) ) );
	memcpy( result, source, count * sizeof( T ) );
	if ( snapshotProfiling ) {
		snapshotStats.copiedBytes += count * sizeof( T );
		snapshotStats.copies++;
	}
	return result;
}

class viewSnapshot_t {
	idFrameSnapshotIdentities &geometry = snapshotGeometry;
	idFrameSnapshotIdentities &caches = snapshotCaches;
	idFrameSnapshotIdentities &surfaces = snapshotSurfaces;
	idFrameSnapshotIdentities &entities = snapshotEntities;
	snapshotStreams_t &streams = snapshotStreams;
	const bool retainIndexes = r_vkSnapshotRetain.GetBool();
	const bool retainStreams = r_vkSnapshotRetain.GetInteger() >= 2;
	const bool frontEndStreams = SnapshotKeepsFrontEndStreams();
	viewSnapshot_t( const viewSnapshot_t & ) = delete;
	viewSnapshot_t &operator=( const viewSnapshot_t & ) = delete;

	// field (a pointer member of a copy) takes the view's frozen version of the
	// range. Until the view resolves it holds the source, so a NULL check made
	// meanwhile already has its final answer; nothing reads the bytes before.
	void Request( void *field, const void *source, size_t bytes, streamKind_t kind, streamBucket_t bucket ) {
		bool inserted = false;
		int &slot = streams.table.Insert( source, bytes, inserted );
		if ( !inserted ) {
			// A range this view already froze, whoever owns its bytes: light tris
			// sharing their ambient surface's vertices take them once per view.
			if ( snapshotProfiling ) snapshotStats.reusedBytes += bytes;
		} else {
			const int shard = SnapshotShard( source );
			if ( kind == STREAM_INDEXES && ( bytes % sizeof( std::uint32_t ) != 0 || bytes > snapshotShards[shard].indexes.Budget() ) ) {
				kind = STREAM_COPY;
			}
			streamRequest_t request = { source, bytes, nullptr, kind, bucket, false };
			if ( kind == STREAM_COPY ) request.data = R_FrameAlloc( static_cast<int>( bytes ) );
			slot = static_cast<int>( streams.requests.size() );
			streams.requests.push_back( request );
			snapshotShards[shard].requests.push_back( slot );
			streams.bytes += bytes;
		}
		streams.fields.push_back( streamField_t{ field, slot } );
	}
	template<class F, class T> void Stream( F *&field, const T *source, size_t count, streamKind_t kind, streamBucket_t bucket ) {
		if ( source == NULL || count == 0 ) {
			field = NULL;
			return;
		}
		if ( count > ( idMath::INT_MAX - 16 ) / sizeof( T ) ) common->FatalError( "render snapshot stream size overflow" );
		field = ( F * )( source );
		Request( &field, source, count * sizeof( T ), kind, bucket );
	}
	template<class F, class T> void CopyStream( F *&field, const T *source, size_t count, streamBucket_t bucket = BUCKET_NONE ) {
		Stream( field, source, count, STREAM_COPY, bucket );
	}
	// A vertex-class stream of geometry classified as static.
	template<class F, class T> void StableStream( F *&field, const T *source, size_t count, bool stable, streamBucket_t bucket ) {
		Stream( field, source, count, stable && retainStreams ? STREAM_VERTEXES : STREAM_COPY, bucket );
	}
	// temporary: the bytes are frame-temporary (frame memory or a temporary
	// vertex cache). Their addresses are refilled every frame, so retaining
	// them only displaced the persistent streams: the working set exceeded the
	// cache's entry cap and least-recently-used eviction then missed on nearly
	// every acquisition. They take the ordinary per-view copy.
	template<class F, class T> void Indexes( F *&field, const T *source, size_t count, streamBucket_t bucket, bool temporary = false ) {
		streamKind_t kind = retainIndexes ? STREAM_INDEXES : STREAM_COPY;
		if ( retainIndexes && source != NULL && count != 0 && ( temporary || R_FrameMemoryContains( source ) ) ) {
			if ( snapshotProfiling ) snapshotStats.temporaryIndexBytes += count * sizeof( T );
			kind = STREAM_COPY;
		}
		Stream( field, source, count, kind, bucket );
	}
public:
	viewSnapshot_t() {
		if ( snapshotInProgress ) common->FatalError( "render snapshot re-entered" );
		snapshotInProgress = true;
		geometry.Begin(); caches.Begin(); surfaces.Begin(); entities.Begin();
		streams.Begin();
	}
	~viewSnapshot_t() { snapshotInProgress = false; }

	// Validates, leases and copies every recorded range, the shards on the
	// worker threads and this one, then points the copies' fields at the results.
	void Resolve() {
		if ( streams.requests.empty() ) return;
		streams.slot = frameData->slot;
		streams.epoch = retainedLeaseEpochs[streams.slot];
		for ( int i = 0; i < SNAPSHOT_SHARDS; ++i ) snapshotShards[i].stats = shardStats_t{};
		if ( r_snapshotWorkers.GetInteger() != 0 && streams.bytes >= SNAPSHOT_PARALLEL_BYTES && R_FrontEndJobThreads() > 1 ) {
			R_RunFrontEndJobs( SNAPSHOT_SHARDS, []( int index, int, void * ) { ResolveShard( index ); }, NULL );
		} else {
			for ( int i = 0; i < SNAPSHOT_SHARDS; ++i ) ResolveShard( i );
		}
		for ( const streamField_t &field : streams.fields ) {
			std::memcpy( field.field, &streams.requests[field.request].data, sizeof( void * ) );
		}
		for ( const staticCache_t &cache : streams.staticCaches ) {
			if ( streams.requests[cache.request].neverRewritten ) cache.copy->snapshotSource = cache.source;
		}
		if ( snapshotProfiling ) {
			for ( int i = 0; i < SNAPSHOT_SHARDS; ++i ) {
				const shardStats_t &stats = snapshotShards[i].stats;
				snapshotStats.copiedBytes += stats.copiedBytes;
				snapshotStats.reusedBytes += stats.reusedBytes;
				snapshotStats.retainedVertexBytes += stats.retainedVertexBytes;
				snapshotStats.geometryBytes += stats.geometryBytes;
				snapshotStats.cacheBytes += stats.cacheBytes;
				snapshotStats.copies += stats.copies;
			}
		}
	}

	vertCache_t *Cache( const vertCache_t *source, bool indexStream = false, bool stable = false ) {
		if ( source == NULL ) return NULL;
		if ( void *found = caches.Find( source ) ) return static_cast<vertCache_t *>( found );
		vertCache_t *copy = Copy( source );
		caches.Insert( source ) = copy;
		// Vulkan consumes CPU staging bytes. Owning the bytes as well as the
		// header permits skinning fallback to repair the submitted stream.
		if ( source->virtMem != NULL && source->size > 0 && source->offset >= 0 ) {
			const byte *bytes = static_cast<const byte *>( source->virtMem ) + source->offset;
			if ( indexStream ) {
				Indexes( copy->virtMem, bytes, static_cast<size_t>( source->size ), BUCKET_CACHE, source->tag == TAG_TEMP );
			} else {
				StableStream( copy->virtMem, bytes, static_cast<size_t>( source->size ), stable && source->tag != TAG_TEMP, BUCKET_CACHE );
				// the retained version knows after the resolve whether the bytes ever changed
				if ( source->tag == TAG_USED && source->serial != 0 ) {
					streams.staticCaches.push_back( staticCache_t{ copy, source, streams.fields.back().request } );
				}
			}
			copy->offset = 0;
		} else {
			// a buffer object's range: the OpenGL backend draws from the VBO at this offset (a frame temp
			// shares its slot's VBO with the frame's other temps), and the bytes there stay put until the
			// slot is reused, frames later. Zeroing it drew every frame temp from the slot's start.
			copy->virtMem = NULL;
		}
		copy->snapshotSource = NULL;	// (Resolve names the source of a static cache whose bytes never changed)
		copy->tag = TAG_TEMP;
		copy->user = NULL;
		copy->next = copy->prev = NULL;
		return copy;
	}

	void PrepareGeometry( const srfTriangles_t *source ) {
		bool inserted = false;
		if ( source == NULL ) return;
		geometry.Insert( source, &inserted );
		if ( !inserted ) return;
		// Finish every potentially mutating preparation before taking any stream
		// copy. Two triangle records can share vertices while only one still
		// needs tangents or a CPU skinning fallback.
		srfTriangles_t *prepared = const_cast<srfTriangles_t *>( source );
		if ( prepared->gpuSkinningDeferred ) {
			prepared->gpuSkinningDeferred = false;
			if ( prepared->verts != NULL && prepared->numVerts > 0 && !prepared->tangentsCalculated ) R_DeriveTangents( prepared );
			vertCache_t *cache = prepared->ambientCache;
			if ( prepared->numVerts > 0 && cache != NULL && cache->virtMem != NULL && cache->size >= 0 && cache->offset >= 0 && prepared->verts != NULL ) {
				const size_t bytes = static_cast<size_t>( prepared->numVerts ) * sizeof( idDrawVert );
				if ( static_cast<size_t>( cache->size ) >= bytes ) {
					memcpy( static_cast<byte *>( cache->virtMem ) + cache->offset, prepared->verts, bytes );
				}
			}
		}
		if ( R_TriHasPrimBatchMesh( prepared ) ) {
			R_CreatePackedSurfaceFrameCaches( prepared, true, true );
		} else if ( prepared->ambientCache == NULL && prepared->verts != NULL && prepared->numVerts > 0 ) {
			R_CreateAmbientCache( prepared, false );
		}
		PrepareGeometry( source->ambientSurface );
		PrepareGeometry( source->topAmbientSurface );
	}

	// stableSpace: the drawing entity is static. A light tri or a deform source
	// passes it on to the ambient surface it references.
	srfTriangles_t *Geometry( const srfTriangles_t *source, bool stableSpace = false ) {
		if ( source == NULL ) return NULL;
		if ( void *found = geometry.Find( source ) ) return static_cast<srfTriangles_t *>( found );
		srfTriangles_t *copy = Copy( source );
		geometry.Insert( source ) = copy;
		const bool stable = stableSpace && retainStreams && StableGeometry( source );
		const size_t numVerts = source->numVerts > 0 ? static_cast<size_t>( source->numVerts ) : 0;
		const size_t numIndexes = source->numIndexes > 0 ? static_cast<size_t>( source->numIndexes ) : 0;
		const size_t numSilEdges = source->numSilEdges > 0 ? static_cast<size_t>( source->numSilEdges ) : 0;
		const size_t numMirroredVerts = source->numMirroredVerts > 0 ? static_cast<size_t>( source->numMirroredVerts ) : 0;
		const size_t numDupVerts = source->numDupVerts > 0 ? static_cast<size_t>( source->numDupVerts ) : 0;
		// Freeze ambientCache first: Vulkan draws from ambientCache, which holds
		// the verbatim idDrawVert[numVerts] stream prepared before snapshot.
		// Taking copy->verts from the same range avoids validating and retaining
		// static vertex bytes twice and double-copying dynamic vertices into
		// frame memory, while still supplying owned idDrawVert storage to every
		// back-end reader (debug tools, ray tracing). The OpenGL module's caches
		// are buffer objects: they have no bytes to take.
		copy->ambientCache = Cache( source->ambientCache, false, stable );
		const size_t vertBytes = ( numVerts > 0 && numVerts <= ( idMath::INT_MAX - 16 ) / sizeof( idDrawVert ) )
			? numVerts * sizeof( idDrawVert ) : 0;
		const bool aliasVertsToAmbientCache = !frontEndStreams
			&& !source->gpuSkinningDeferred
			&& !R_TriHasPrimBatchMesh( source )
			&& source->verts != NULL && vertBytes > 0
			&& copy->ambientCache != NULL
			&& copy->ambientCache->virtMem != NULL
			&& copy->ambientCache->offset == 0
			&& static_cast<size_t>( copy->ambientCache->size ) >= vertBytes;
		// Only static geometry: posed and generated surfaces (animated meshes,
		// particles, effects) may rewrite their arrays in place for the next
		// frame, and keep their copies.
		if ( snapshotGeometryByReference && stableSpace && StableGeometry( source ) ) {
			copy->verts = numVerts > 0 ? source->verts : NULL;
			copy->indexes = numIndexes > 0 ? source->indexes : NULL;
		} else {
			if ( aliasVertsToAmbientCache ) {
				// the cache's own range: one request, the same frozen bytes for both
				const vertCache_t *cache = source->ambientCache;
				Stream( copy->verts, static_cast<const byte *>( cache->virtMem ) + cache->offset, static_cast<size_t>( cache->size ),
					stable && retainStreams && cache->tag != TAG_TEMP ? STREAM_VERTEXES : STREAM_COPY, BUCKET_CACHE );
				if ( snapshotProfiling ) snapshotStats.aliasedVertexBytes += vertBytes;
			} else {
				StableStream( copy->verts, source->verts, numVerts, stable, BUCKET_GEOMETRY );
			}
			Indexes( copy->indexes, source->indexes, numIndexes, BUCKET_GEOMETRY );
		}
		// A copy still deferring its skinning would be repaired on the render
		// thread, which derives tangents from these tables. Preparation
		// finishes that first, so this only guards a geometry it never saw.
		if ( frontEndStreams || source->gpuSkinningDeferred ) {
			Indexes( copy->silIndexes, source->silIndexes, numIndexes, BUCKET_GEOMETRY );
			StableStream( copy->silEdges, source->silEdges, numSilEdges, stable, BUCKET_GEOMETRY );
			StableStream( copy->shadowVertexes, source->shadowVertexes, numVerts, stable, BUCKET_GEOMETRY );
			StableStream( copy->facePlanes, source->facePlanes, numIndexes / 3, stable, BUCKET_GEOMETRY );
			StableStream( copy->dominantTris, source->dominantTris, numVerts, stable, BUCKET_GEOMETRY );
			StableStream( copy->mirroredVerts, source->mirroredVerts, numMirroredVerts, stable, BUCKET_GEOMETRY );
			StableStream( copy->dupVerts, source->dupVerts, numDupVerts * 2, stable, BUCKET_GEOMETRY );
		} else {
			if ( snapshotProfiling ) {
				auto bytes = []( const void *stream, size_t size ) { return stream != NULL ? static_cast<unsigned long long>( size ) : 0ull; };
				snapshotStats.omittedBytes += bytes( source->silIndexes, numIndexes * sizeof( glIndex_t ) )
					+ bytes( source->silEdges, numSilEdges * sizeof( silEdge_t ) )
					+ bytes( source->shadowVertexes, numVerts * sizeof( shadowCache_t ) )
					+ bytes( source->facePlanes, ( numIndexes / 3 ) * sizeof( idPlane ) )
					+ bytes( source->dominantTris, numVerts * sizeof( dominantTri_t ) )
					+ bytes( source->mirroredVerts, numMirroredVerts * sizeof( int ) )
					+ bytes( source->dupVerts, numDupVerts * 2 * sizeof( int ) );
			}
			copy->silIndexes = NULL;
			copy->silEdges = NULL;
			copy->shadowVertexes = NULL;
			copy->facePlanes = NULL;
			copy->dominantTris = NULL;
			copy->mirroredVerts = NULL;
			copy->dupVerts = NULL;
		}
		copy->indexCache = Cache( source->indexCache, true );
		copy->shadowCache = Cache( source->shadowCache, false, stable );
		copy->lightingCache = Cache( source->lightingCache, false, stable );
		const size_t numGpuSkinningVerts = source->numGpuSkinningVerts > 0 ? static_cast<size_t>( source->numGpuSkinningVerts ) : 0;
		const size_t numGpuSkinningJoints = source->numGpuSkinningJoints > 0 ? static_cast<size_t>( source->numGpuSkinningJoints ) : 0;
		const size_t numPreviousPositions = source->numPreviousPositions > 0 ? static_cast<size_t>( source->numPreviousPositions ) : 0;
#if defined( OPR06_GLES3 )
		// The tile backend draws a skinned surface from its cache alone, and the cache is made by now: the bind pose,
		// the weights and the joints (a hundred bytes a vertex, every frame) are not needed past it.
		const bool skinned = copy->ambientCache != NULL && copy->ambientCache->vbo != 0;
#else
		const bool skinned = false;
#endif
		if ( skinned ) {
			R_ClearStaticGpuSkinningJointPalette( copy );
		} else {
			CopyStream( copy->gpuSkinningBindPoseVerts, source->gpuSkinningBindPoseVerts, numGpuSkinningVerts );
			CopyStream( copy->gpuSkinningVerts, source->gpuSkinningVerts, numGpuSkinningVerts );
			CopyStream( copy->gpuSkinningJointPalette, source->gpuSkinningJointPalette, numGpuSkinningJoints * GPU_SKINNING_JOINT_FLOATS );
		}
		copy->gpuSkinningJointPaletteAlloc = NULL;
		CopyStream( copy->previousPositions, source->previousPositions, numPreviousPositions );
#if defined( _MD5R_SUPPORT ) || defined( Q4SDK_MD5R )
		const size_t numSkinToModelTransforms = source->numSkinToModelTransforms > 0 ? static_cast<size_t>( source->numSkinToModelTransforms ) : 0;
		CopyStream( copy->skinToModelTransforms, source->skinToModelTransforms, numSkinToModelTransforms * 16 );
		copy->skinToModelTransformsAlloc = NULL;
#endif
		copy->ambientSurface = Geometry( source->ambientSurface, stableSpace );
		copy->topAmbientSurface = Geometry( source->topAmbientSurface, stableSpace );
		copy->nextDeferredFree = NULL;
		copy->snapshotSource = source->snapshotSource != NULL ? source->snapshotSource : source;
		return copy;
	}

	void Entity( const viewEntity_t *source ) {
		bool inserted = false;
		if ( source == NULL ) return;
		entities.Insert( source, &inserted );
		if ( !inserted || source->entityDef == NULL ) return;
		viewEntity_t *view = const_cast<viewEntity_t *>( source );
		const idRenderEntityLocal *def = source->entityDef;
		view->entityDef = new ( R_FrameAlloc( sizeof( *def ) ) ) idRenderEntityLocal( *def );
		const size_t numJoints = def->parms.numJoints > 0 ? static_cast<size_t>( def->parms.numJoints ) : 0;
		CopyStream( view->entityDef->parms.joints, def->parms.joints, numJoints );
		view->entityDef->parms.remoteRenderView = Copy( def->parms.remoteRenderView );
	}

	void Surface( const drawSurf_t *source, bool finalized = false, bool prepare = false ) {
		if ( source != NULL && prepare ) {
			PrepareGeometry( source->geo );
			PrepareGeometry( source->pbrLightGeo );
			if ( finalized && source->classicDeform.initialized && source->classicDeform.valid ) {
				PrepareGeometry( source->classicDeform.sourceGeometry.geometry );
			}
			return;
		}
		bool inserted = false;
		if ( source == NULL ) return;
		surfaces.Insert( source, &inserted );
		if ( !inserted ) return;
		drawSurf_t *surf = const_cast<drawSurf_t *>( source );
		const bool stableSpace = retainStreams && StableSpace( surf->space );
		Entity( surf->space );
		// Interaction/volume surfaces do not initialize the embedded deform
		// record. Only finalized ambient draws may carry a source to rebase.
		const srfTriangles_t *deformSource = finalized && surf->classicDeform.initialized && surf->classicDeform.valid
			? Geometry( surf->classicDeform.sourceGeometry.geometry, stableSpace ) : NULL;
		surf->geo = Geometry( surf->geo, stableSpace );
		if ( finalized ) R_ClassicDeformDomain_RebaseFrameCopy( surf->classicDeform, deformSource, surf->geo );
		surf->pbrLightGeo = Geometry( surf->pbrLightGeo, stableSpace );
		surf->dynamicTexCoords = Cache( surf->dynamicTexCoords );
		surf->decalColorCache = Cache( surf->decalColorCache );
		surf->previousPositionCache = Cache( surf->previousPositionCache );
	}
	void Chain( const drawSurf_t *surf, bool prepare = false ) {
		for ( ; surf != NULL; surf = surf->nextOnLight ) Surface( surf, false, prepare );
	}
};
}

static void R_SnapshotRenderViewInternal( viewDef_t *view ) {
	if ( view == NULL || view->frameSnapshot ) return;
	view->frameSnapshot = true;
	view->lightGridAvailable = view->renderWorld != NULL && view->renderWorld->AnyLightGridAvailable();
	viewSnapshot_t snapshot;
	// Preparation may mutate aliased streams. Freeze only after the complete
	// view has been prepared, including geometry reached through light chains.
	for ( int i = 0; i < view->numDrawSurfs; ++i ) snapshot.Surface( view->drawSurfs[i], true, true );
	for ( int i = 0; i < view->numOutlineDrawSurfs; ++i ) snapshot.Surface( view->outlineDrawSurfs[i], false, true );
	for ( const viewLight_t *light = view->viewLights; light; light = light->next ) {
		if ( light->lightDef != NULL ) snapshot.PrepareGeometry( light->lightDef->frustumTris );
		snapshot.PrepareGeometry( light->frustumTris );
		snapshot.Chain( light->globalShadows, true );
		snapshot.Chain( light->localShadows, true );
		snapshot.Chain( light->localInteractions, true );
		snapshot.Chain( light->globalInteractions, true );
		snapshot.Chain( light->translucentInteractions, true );
		snapshot.Chain( light->globalShadowMapStencilSupplements, true );
		snapshot.Chain( light->localShadowMapStencilSupplements, true );
		snapshot.Chain( light->localShadowMapCasters, true );
		snapshot.Chain( light->globalShadowMapCasters, true );
		snapshot.Chain( light->localShadowMapDynamicCasters, true );
		snapshot.Chain( light->globalShadowMapDynamicCasters, true );
		snapshot.Chain( light->localTranslucentShadowMapCasters, true );
		snapshot.Chain( light->globalTranslucentShadowMapCasters, true );
	}
	for ( viewEntity_t *entity = view->viewEntitys; entity; entity = entity->next ) snapshot.Entity( entity );
	for ( int i = 0; i < view->numDrawSurfs; ++i ) snapshot.Surface( view->drawSurfs[i], true );
	for ( int i = 0; i < view->numOutlineDrawSurfs; ++i ) snapshot.Surface( view->outlineDrawSurfs[i] );
	for ( viewLight_t *light = view->viewLights; light; light = light->next ) {
		if ( light->lightDef != NULL ) {
			frameLightReceipt_s *receipt = static_cast<frameLightReceipt_s *>( R_FrameAlloc( sizeof( *receipt ) ) );
			receipt->source = light->lightDef;
			light->lightDef = new ( R_FrameAlloc( sizeof( idRenderLightLocal ) ) ) idRenderLightLocal( *light->lightDef );
			light->lightDef->frustumTris = snapshot.Geometry( light->lightDef->frustumTris );
			receipt->snapshot = light->lightDef;
			receipt->next = frameData->lightReceipts;
			frameData->lightReceipts = receipt;
		}
		light->frustumTris = snapshot.Geometry( light->frustumTris );
		snapshot.Chain( light->globalShadows );
		snapshot.Chain( light->localShadows );
		snapshot.Chain( light->localInteractions );
		snapshot.Chain( light->globalInteractions );
		snapshot.Chain( light->translucentInteractions );
		snapshot.Chain( light->globalShadowMapStencilSupplements );
		snapshot.Chain( light->localShadowMapStencilSupplements );
		snapshot.Chain( light->localShadowMapCasters );
		snapshot.Chain( light->globalShadowMapCasters );
		snapshot.Chain( light->localShadowMapDynamicCasters );
		snapshot.Chain( light->globalShadowMapDynamicCasters );
		snapshot.Chain( light->localTranslucentShadowMapCasters );
		snapshot.Chain( light->globalTranslucentShadowMapCasters );
	}
	snapshot.Resolve();
}

void R_SnapshotRenderView( viewDef_t *view ) {
	// Ray-traced frames run inline (R_RenderThread_FrameQualifies) and the RT
	// scene matches drawn surfaces against live model geometry, so their views
	// stay uncopied.
	if ( !R_RenderThread_OverlapRequested() || R_RayTracing_IsActiveInFrontEnd()
			|| view == NULL || view->frameSnapshot ) return;
	const unsigned long long begin = snapshotProfiling ? R_RendererMetrics_CpuClock() : 0;
	const unsigned long long beginWork = snapshotProfiling ? SnapshotThreadWork() : 0;
	R_SnapshotRenderViewInternal( view );
	if ( snapshotProfiling ) {
		snapshotStats.microseconds += R_RendererMetrics_CpuClock() - begin;
		snapshotStats.threadWork += SnapshotThreadWork() - beginWork;
		snapshotStats.views++;
		if ( snapshotStats.lastFrame != tr.frameCount ) {
			snapshotStats.lastFrame = tr.frameCount;
			snapshotStats.frames++;
		}
	}
}

void R_FrameSnapshotStats_f( const idCmdArgs &args ) {
	R_RenderThread_Sync( "snapshot stats" );
	if ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "reset" ) == 0 ) {
		snapshotStats = {};
		snapshotStats.lastFrame = -1;
		snapshotProfiling = true;
		return;
	}
	unsigned long long indexEntries = 0, indexResidentBytes = 0, vertexEntries = 0, vertexResidentBytes = 0, leases = 0;
	for ( int i = 0; i < SNAPSHOT_SHARDS; ++i ) {
		const snapshotShard_t &shard = snapshotShards[i];
		indexEntries += shard.indexes.Size();
		indexResidentBytes += shard.indexes.ResidentBytes();
		vertexEntries += shard.streams.Size();
		vertexResidentBytes += shard.streams.ResidentBytes();
		leases += shard.leases[0].size() + shard.leases[1].size();
	}
	common->Printf( "Frame snapshot stats %s: frames=%llu views=%llu copies=%llu bytes=%llu geometryBytes=%llu cacheBytes=%llu cpuUs=%llu threadWork=%llu threadWorkUnit=%s reusedBytes=%llu"
		" retainedVertexBytes=%llu temporaryIndexBytes=%llu omittedBytes=%llu aliasedVertexBytes=%llu indexEntries=%llu indexResidentBytes=%llu vertexEntries=%llu vertexResidentBytes=%llu leases=%llu workers=%d\n",
		args.Argc() > 1 ? args.Argv( 1 ) : "total", snapshotStats.frames, snapshotStats.views,
		snapshotStats.copies, snapshotStats.copiedBytes, snapshotStats.geometryBytes,
		snapshotStats.cacheBytes, snapshotStats.microseconds, snapshotStats.threadWork, SnapshotThreadWorkUnit(), snapshotStats.reusedBytes,
		snapshotStats.retainedVertexBytes, snapshotStats.temporaryIndexBytes, snapshotStats.omittedBytes, snapshotStats.aliasedVertexBytes,
		indexEntries, indexResidentBytes, vertexEntries, vertexResidentBytes, leases, frontEndWorkers.Count() );
	snapshotProfiling = false;
}

void R_RetireRenderSnapshots( frameData_t *frame ) {
	ReleaseRetainedLeases( frame->slot );
	// Lowering the selection drops the cached versions; submitted leases stay.
	const int retain = r_vkSnapshotRetain.GetInteger();
	if ( retain < 1 ) ClearRetainedIndexes();
	if ( retain < 2 ) ClearRetainedStreams();
	for ( frameLightReceipt_s *receipt = frame->lightReceipts; receipt; receipt = receipt->next ) {
		idRenderLightLocal *source = receipt->source;
		const idRenderLightLocal *snapshot = receipt->snapshot;
		// Deletion of live light defs is deferred until this receipt retires.
		// Ignore a reused handle or a light whose parameters changed meanwhile.
		// A snapshot carries the flag the light had when it was taken, so the
		// flag alone says nothing new, and copied back it would undo a release
		// the front end decided meanwhile. Only a failure the back end stamped
		// on the snapshot after that is news: it marks the light and restarts
		// its wait.
		if ( snapshot->shadowMapStencilFallbackSticky && snapshot->world != NULL
			&& snapshot->index >= 0 && snapshot->index < snapshot->world->lightDefs.Num()
			&& snapshot->world->lightDefs[snapshot->index] == source
			&& source->lastModifiedFrameNum == snapshot->lastModifiedFrameNum
			&& snapshot->shadowMapStencilFallbackFrame > source->shadowMapStencilFallbackFrame ) {
			source->shadowMapStencilFallbackSticky = true;
			source->shadowMapStencilFallbackFrame = snapshot->shadowMapStencilFallbackFrame;
			source->shadowMapStencilFallbackCleanViews = 0;
		}
	}
	frame->lightReceipts = NULL;
}

// Frame shutdown, and every teardown that frees or purges what the cached
// versions were keyed by (vertex-cache purge on a video restart, world free):
// those entries could only age out under pressure.
//
// The leases stay: they belong to the frames, the one on the render thread and
// the one being built, whose views frozen so far draw from them, and a frame
// releases its own when it retires. A GUI render window rebuilds its world in
// the middle of building a frame (idRenderWindow::PreRender -> InitFromMap ->
// FreeWorld): releasing every lease there freed the index versions the menu's
// earlier views had taken, and the render thread read them freed
// (RB_GLES3_MarkTriangleLights, a crash within seconds of a start).
void R_ClearRetainedSnapshotStreams() {
	ClearRetainedIndexes();
	ClearRetainedStreams();
	snapshotGeometry.Release(); snapshotCaches.Release(); snapshotSurfaces.Release(); snapshotEntities.Release();
	snapshotStreams.table.Release();
}

// Frame shutdown: the frames go, and the leases they held with them.
void R_ReleaseRetainedSnapshotLeases() {
	for ( int slot = 0; slot < 2; ++slot ) ReleaseRetainedLeases( slot, true );
}

// Renderer shutdown: the resolve threads run this module's code.
void R_FrameSnapshot_StopWorkers() {
	std::lock_guard<std::mutex> run( frontEndRunMutex );
	frontEndWorkers.Stop();
}

int R_FrontEndJobSlot( void ) {
	return frontEndJobSlot;
}

// The calling thread and the workers.
int R_FrontEndJobThreads( void ) {
	const int requested = r_frontEndWorkers.GetInteger();
	if ( requested >= 0 ) {
		return Min( requested, MAX_FRONT_END_JOB_THREADS - 1 ) + 1;
	}
	// The main thread, the render thread and the sound mixer already run: the
	// jobs take half the cores, the main thread among them, at most four.
	const int cores = static_cast<int>( std::thread::hardware_concurrency() );
	return ( cores >= 4 ? Min( 3, cores / 2 - 1 ) : 0 ) + 1;
}

void R_RunFrontEndJobs( int count, frontEndJob_t job, void *data ) {
	if ( count <= 0 ) {
		return;
	}
	if ( frontEndJobSlot != -1 ) {
		// a job that starts jobs runs them itself, in its own slot
		for ( int i = 0; i < count; ++i ) {
			job( i, frontEndJobSlot, data );
		}
		return;
	}
	std::lock_guard<std::mutex> run( frontEndRunMutex );
	const int workers = R_FrontEndJobThreads() - 1;
	if ( count == 1 || workers <= 0 ) {
		frontEndJobSlot = 0;
		for ( int i = 0; i < count; ++i ) {
			job( i, 0, data );
		}
		frontEndJobSlot = -1;
		return;
	}
	if ( workers != frontEndWorkers.Count() ) {
		frontEndWorkers.Resize( workers );
	}
	frontEndWorkers.Run( count, job, data );
}

// Device uploads and light-grid residency changes run after joining the prior
// consumer and before publishing this frame. Ordinary stock worlds have no grid.
void R_PrepareRenderFrameResources( const emptyCommand_t *commands ) {
	// Main-thread only. The material set is a hash index over a list, and both
	// are cleared without freeing, so a frame allocates nothing once they grew.
	static idHashIndex materialHash;
	static idList<const idMaterial *> materials;
	static std::vector<idRenderWorldLocal *> worlds;
	materialHash.Clear();
	materials.SetNum( 0, false );
	worlds.clear();
	auto prepareImage = []( idImage *image ) {
		if ( image != NULL && !image->IsLoaded() ) image->ActuallyLoadImage( false );
	};
	auto prepareMaterial = [&]( const idMaterial *material ) {
		if ( material == NULL ) return;
		const uintptr_t bits = reinterpret_cast<uintptr_t>( material );
		const int key = static_cast<int>( ( bits >> 4 ) ^ ( bits >> 15 ) );
		for ( int i = materialHash.First( key ); i != -1; i = materialHash.Next( i ) ) {
			if ( materials[i] == material ) return;
		}
		materialHash.Add( key, materials.Append( material ) );
		for ( int i = 0; i < material->GetNumStages(); ++i ) {
			const shaderStage_t *stage = material->GetStage( i );
			prepareImage( stage->texture.image );
			newShaderStage_t *program = stage->newStage;
			if ( program == NULL ) continue;
			for ( int j = 0; j < program->numShaderTextures; ++j ) prepareImage( program->shaderTextureImages[j] );
			for ( int j = 0; j < program->numFragmentProgramImages; ++j ) prepareImage( program->fragmentProgramImages[j] );
			if ( program->glslProgram ) R_ValidateGLSLProgram( program );
		}
		if ( material->HasPBR() ) {
			const pbrMaterialInfo_t &pbr = material->GetPBRInfo();
			prepareImage( pbr.albedo.image );
			prepareImage( pbr.normal.image );
			prepareImage( pbr.orm.image );
			prepareImage( pbr.metallic.image );
			prepareImage( pbr.roughness.image );
			prepareImage( pbr.ao.image );
			prepareImage( pbr.emissive.image );
			prepareImage( pbr.height.image );
			if ( pbr.blendLayer.enabled ) {
				prepareImage( pbr.blendLayer.albedo.image );
				prepareImage( pbr.blendLayer.normal.image );
				prepareImage( pbr.blendLayer.orm.image );
				prepareImage( pbr.blendLayer.metallic.image );
				prepareImage( pbr.blendLayer.roughness.image );
				prepareImage( pbr.blendLayer.ao.image );
				prepareImage( pbr.blendLayer.height.image );
			}
		}
	};
	auto prepareChain = [&]( const drawSurf_t *surf ) {
		for ( ; surf != NULL; surf = surf->nextOnLight ) prepareMaterial( surf->material );
	};
	for ( const emptyCommand_t *cmd = commands; cmd != NULL; cmd = reinterpret_cast<const emptyCommand_t *>( cmd->next ) ) {
		if ( cmd->commandId != RC_DRAW_VIEW ) continue;
		viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
		if ( view == NULL ) continue;
		for ( int i = 0; i < view->numDrawSurfs; ++i ) prepareMaterial( view->drawSurfs[i]->material );
		for ( int i = 0; i < view->numOutlineDrawSurfs; ++i ) prepareMaterial( view->outlineDrawSurfs[i]->material );
		for ( const viewLight_t *light = view->viewLights; light; light = light->next ) {
			prepareMaterial( light->lightShader );
			prepareImage( light->falloffImage );
			prepareChain( light->globalInteractions ); prepareChain( light->localInteractions );
			prepareChain( light->translucentInteractions );
			prepareChain( light->globalShadowMapCasters ); prepareChain( light->localShadowMapCasters );
			prepareChain( light->globalShadowMapDynamicCasters ); prepareChain( light->localShadowMapDynamicCasters );
			prepareChain( light->globalTranslucentShadowMapCasters ); prepareChain( light->localTranslucentShadowMapCasters );
		}
		if ( view->renderWorld == NULL ) continue;
		bool worldSeen = false;
		for ( size_t wi = 0; wi < worlds.size(); ++wi ) {
			if ( worlds[ wi ] == view->renderWorld ) {
				worldSeen = true;
				break;
			}
		}
		if ( worldSeen ) continue;
		worlds.push_back( view->renderWorld );
		idRenderWorldLocal *world = view->renderWorld;
		if ( !world->AnyLightGridAvailable() ) continue;
		for ( int area = 0; area < world->numPortalAreas; ++area ) {
			if ( world->portalAreas[area].lightGrid.IsUsable() && world->EnsureLightGridAreaImages( area ) ) {
				LightGrid &grid = world->portalAreas[area].lightGrid;
				prepareImage( grid.irradianceImage );
				prepareImage( grid.visibilityImage );
				prepareImage( grid.probeImage );
			}
		}
	}
}

void R_FrameOwnershipSelfTest_f( const idCmdArgs &args ) {
	(void)args;
	R_RenderThread_Sync( "frame ownership self-test" );
	idDrawVert verts[2] = {};
	verts[0].xyz.Set( 1, 2, 3 );
	verts[1].xyz.Set( 4, 5, 6 );
	glIndex_t indexes[3] = { 0, 1, 0 };
	byte cacheBytes[16 + sizeof( verts )] = {};
	memcpy( cacheBytes + 16, verts, sizeof( verts ) );
	vertCache_t cache = {};
	cache.virtMem = cacheBytes;
	cache.offset = 16;
	cache.size = sizeof( verts );
	cache.tag = TAG_USED;
	float palette[GPU_SKINNING_JOINT_FLOATS] = {};
	palette[0] = 7;
	idVec3 previous[2] = { idVec3( 8, 9, 10 ), idVec3( 11, 12, 13 ) };
	srfTriangles_t geometry = {};
	geometry.verts = verts;
	geometry.numVerts = 2;
	geometry.indexes = indexes;
	geometry.numIndexes = 3;
	geometry.ambientCache = &cache;
	geometry.gpuSkinningJointPalette = palette;
	geometry.numGpuSkinningJoints = 1;
	geometry.previousPositions = previous;
	geometry.numPreviousPositions = 2;
	idJointMat joint;
	memset( &joint, 0, sizeof( joint ) );
	idRenderEntityLocal entity;
	entity.parms.origin.Set( 14, 15, 16 );
	entity.parms.joints = &joint;
	entity.parms.numJoints = 1;
	viewEntity_t space = {};
	space.entityDef = &entity;
	drawSurf_t surf = {};
	surf.geo = &geometry;
	surf.space = &space;
	surf.previousPositionCache = &cache;
	// Distinct interaction/ambient records can point at identical streams.
	srfTriangles_t aliasGeometry = geometry;
	drawSurf_t aliasSurf = {};
	aliasSurf.geo = &aliasGeometry;
	aliasSurf.space = &space;
	drawSurf_t *draws[3] = { &surf, &surf, &aliasSurf };
	idRenderLightLocal light;
	light.parms.lightRadius.Set( 17, 18, 19 );
	viewLight_t viewLight = {};
	drawSurf_t volume = {};
	volume.geo = &geometry;
	volume.space = &space;
	// Such records are intentionally uninitialized in ordinary light chains.
	memset( &volume.classicDeform, 0xcd, sizeof( volume.classicDeform ) );
	viewLight.lightDef = &light;
	viewLight.globalInteractions = &surf;
	viewLight.globalShadows = &volume;
	viewDef_t view = {};
	view.drawSurfs = draws;
	view.numDrawSurfs = 3;
	view.viewEntitys = &space;
	view.viewLights = &viewLight;
	frameLightReceipt_s *savedReceipts = frameData->lightReceipts;
	R_SnapshotRenderViewInternal( &view );
	// Repeating submission must not clone already-owned streams a second time.
	const srfTriangles_t *submitted = surf.geo;
	R_SnapshotRenderViewInternal( &view );
	verts[0].xyz.Zero(); indexes[1] = 0; palette[0] = 0;
	previous[0].Zero(); memset( cacheBytes, 0, sizeof( cacheBytes ) );
	entity.parms.origin.Zero(); light.parms.lightRadius.Zero();
	// The same addresses may already contain a new pose when another view is
	// assembled. Its lookup must not reuse the preceding view's frozen bytes.
	drawSurf_t laterSurf = {};
	laterSurf.geo = &geometry;
	drawSurf_t *laterDraws[1] = { &laterSurf };
	viewDef_t laterView = {};
	laterView.drawSurfs = laterDraws;
	laterView.numDrawSurfs = 1;
	R_SnapshotRenderViewInternal( &laterView );
	// This entity has no static model: its geometry is copied by every back end.
	const bool passed = surf.geo == submitted && submitted != &geometry
		&& aliasSurf.geo != submitted && aliasSurf.geo->verts == submitted->verts
		&& aliasSurf.geo->indexes == submitted->indexes
		&& laterSurf.geo->verts != submitted->verts && laterSurf.geo->verts[0].xyz.x == 0
		&& submitted->verts[0].xyz.x == 1 && submitted->indexes[1] == 1
		&& submitted->gpuSkinningJointPalette[0] == 7 && submitted->previousPositions[0].x == 8
		&& submitted->ambientCache != &cache && submitted->ambientCache->offset == 0
		&& submitted->ambientCache->tag == TAG_TEMP
		&& submitted->ambientCache->snapshotSource == NULL
		&& ( SnapshotKeepsFrontEndStreams() || submitted->verts == submitted->ambientCache->virtMem )
		&& static_cast<const idDrawVert *>( submitted->ambientCache->virtMem )[0].xyz.x == 1
		&& surf.previousPositionCache == submitted->ambientCache
		&& space.entityDef != &entity && space.entityDef->parms.origin.x == 14
		&& space.entityDef->parms.joints != &joint
		&& viewLight.lightDef != &light && viewLight.lightDef->parms.lightRadius.x == 17
		&& viewLight.globalInteractions == &surf && volume.geo == submitted;
	// Static geometry keeps one validated version across views while its bytes
	// are unchanged. A rewrite must reach neither that version nor a later
	// view's bytes: the later view takes its own copy of the new contents.
	bool retainedPassed = true;
	if ( snapshotGeometryByReference && r_vkSnapshotRetain.GetInteger() >= 2 ) {
		// A static entity's geometry is frozen by reference: the records are
		// the view's own, the arrays the surface's.
		idDrawVert staticVerts[2] = {};
		byte staticCacheBytes[sizeof( staticVerts )] = {};
		vertCache_t staticCache = {};
		staticCache.virtMem = staticCacheBytes;
		staticCache.size = sizeof( staticVerts );
		staticCache.tag = TAG_USED;
		glIndex_t staticIndexes[3] = { 0, 1, 0 };
		srfTriangles_t staticGeometry = {};
		staticGeometry.verts = staticVerts;
		staticGeometry.numVerts = 2;
		staticGeometry.indexes = staticIndexes;
		staticGeometry.numIndexes = 3;
		staticGeometry.ambientCache = &staticCache;
		idRenderEntityLocal staticEntity;
		staticEntity.parms.hModel = renderModelManager->DefaultModel();
		viewEntity_t staticSpace = {};
		staticSpace.entityDef = &staticEntity;
		drawSurf_t staticSurf = {};
		staticSurf.geo = &staticGeometry;
		staticSurf.space = &staticSpace;
		drawSurf_t *list[1] = { &staticSurf };
		viewDef_t staticView = {};
		staticView.drawSurfs = list;
		staticView.numDrawSurfs = 1;
		staticView.viewEntitys = &staticSpace;
		R_SnapshotRenderViewInternal( &staticView );
		retainedPassed = staticEntity.parms.hModel != NULL && staticSurf.geo != &staticGeometry
			&& staticSurf.geo->verts == staticVerts && staticSurf.geo->indexes == staticIndexes;
	} else if ( r_vkSnapshotRetain.GetInteger() >= 2 ) {
		// Stack fixtures reuse their addresses between runs of this command, and
		// the cache remembers a rewritten range. Start and end without them;
		// versions leased to a submitted frame are unaffected.
		ClearRetainedStreams();
		idDrawVert staticVerts[2] = {};
		staticVerts[0].xyz.Set( 21, 22, 23 );
		byte staticCacheBytes[sizeof( staticVerts )];
		memcpy( staticCacheBytes, staticVerts, sizeof( staticVerts ) );
		vertCache_t staticCache = {};
		staticCache.virtMem = staticCacheBytes;
		staticCache.size = sizeof( staticVerts );
		staticCache.tag = TAG_USED;
		staticCache.serial = 42;
		glIndex_t staticIndexes[3] = { 0, 1, 0 };
		srfTriangles_t staticGeometry = {};
		staticGeometry.verts = staticVerts;
		staticGeometry.numVerts = 2;
		staticGeometry.indexes = staticIndexes;
		staticGeometry.numIndexes = 3;
		staticGeometry.ambientCache = &staticCache;
		idRenderEntityLocal staticEntity;
		staticEntity.parms.hModel = renderModelManager->DefaultModel();
		drawSurf_t staticSurfs[4] = {};
		viewEntity_t staticSpaces[4] = {};
		auto freeze = [&]( int index ) {
			staticSpaces[index].entityDef = &staticEntity;
			staticSurfs[index].geo = &staticGeometry;
			staticSurfs[index].space = &staticSpaces[index];
			drawSurf_t *list[1] = { &staticSurfs[index] };
			viewDef_t staticView = {};
			staticView.drawSurfs = list;
			staticView.numDrawSurfs = 1;
			staticView.viewEntitys = &staticSpaces[index];
			R_SnapshotRenderViewInternal( &staticView );
			return staticSurfs[index].geo;
		};
		const srfTriangles_t *first = freeze( 0 );
		const srfTriangles_t *second = freeze( 1 );
		const std::size_t staticEntriesAfterSecond = RetainedStreamEntries();
		staticVerts[0].xyz.Zero();
		memset( staticCacheBytes, 0, sizeof( staticCacheBytes ) );
		const srfTriangles_t *rewritten = freeze( 2 );
		// The same static entity drawing frame-temporary (deformed) geometry.
		srfTriangles_t *deformed = static_cast<srfTriangles_t *>( R_ClearedFrameAlloc( sizeof( srfTriangles_t ) ) );
		deformed->verts = staticVerts;
		deformed->numVerts = 2;
		staticSpaces[3].entityDef = &staticEntity;
		retainedPassed = staticEntity.parms.hModel != NULL && StableSpace( &staticSpaces[3] )
			&& StableGeometry( &staticGeometry ) && !StableGeometry( deformed )
			&& first != &staticGeometry && second != first
			&& first->verts != staticVerts && second->verts == first->verts
			&& first->ambientCache != second->ambientCache
			&& first->ambientCache->virtMem == second->ambientCache->virtMem
			&& first->ambientCache->virtMem != staticCacheBytes
			&& first->ambientCache->snapshotSource == &staticCache
			&& second->ambientCache->snapshotSource == &staticCache
			&& ( SnapshotKeepsFrontEndStreams() || ( first->verts == first->ambientCache->virtMem && staticEntriesAfterSecond == 1 ) )
			&& first->verts[0].xyz.x == 21
			&& static_cast<const idDrawVert *>( first->ambientCache->virtMem )[0].xyz.x == 21
			&& rewritten->verts != first->verts && rewritten->verts != staticVerts
			&& rewritten->verts[0].xyz.x == 0
			&& rewritten->ambientCache->virtMem != first->ambientCache->virtMem
			&& rewritten->ambientCache->snapshotSource == NULL
			&& static_cast<const idDrawVert *>( rewritten->ambientCache->virtMem )[0].xyz.x == 0;
		ClearRetainedStreams();
	}
	// These fixtures are stack-owned, and are never eligible for light receipts.
	frameData->lightReceipts = savedReceipts;
	common->Printf( "Renderer frame ownership self-test %s: geometry, cache bytes, stream aliases, later-view isolation, palettes, previous positions and defs\n", passed ? "passed" : "FAILED" );
	common->Printf( "Renderer frame ownership self-test %s: static vertex streams shared across views, rewrites isolated, deformed geometry excluded (r_vkSnapshotRetain %d)\n",
		!retainedPassed ? "FAILED" : r_vkSnapshotRetain.GetInteger() >= 2 ? "passed" : "skipped", r_vkSnapshotRetain.GetInteger() );
	if ( !passed || !retainedPassed ) common->Error( "Renderer frame ownership self-test failed" );
}
