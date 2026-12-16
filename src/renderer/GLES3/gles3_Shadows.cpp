// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	Shadow maps for a tile GPU (r_useShadowMap), after the app's Doom 3 BFG
	port's ShadowAtlasPass and shadow cache (7f6f25d1, 39fa6721, bb8e4df7,
	32e1d1a7): every map of a view is made before the view, in render passes
	of their own, so the view's pass samples them and never leaves its tiles
	for a light (the GL module renders a light's map between its draws into
	the window, and the stencil volumes it falls back to fill the screen for
	every light). Depth is DEPTH_COMPONENT16, compared in hardware.

	The front end decides what the GL and Vulkan back ends map (tr_light.cpp,
	Interaction.cpp, ShadowMap*.cpp), and the casters and their parameters are
	its: the shadow map caster lists of every light (static casters and the
	dynamic ones apart), the projected light state
	(R_BuildShadowMapProjectedLightState: rows, cascades, biases), the tile
	every atlas light is given (R_ShadowMapAssignAtlasTiles, fitted to the
	atlas by area in power of two blocks, which this pass packs in Morton
	order), the point light settings. Two maps for a light whose noSelfShadow
	casters must not shadow its local receivers.

	The shadow cache (r_gles3ShadowCache, r_gles3ShadowCacheSize): the static
	casters of a light are drawn once into tiles of a persistent depth atlas,
	allocated as power of two squares by a buddy allocator, the least
	recently used entries making room. Every view, for every map of a light
	that is not moving, has no cascades and has static casters:
	- no dynamic casters: the receivers read the cache, nothing is drawn;
	- dynamic casters: the map's frame atlas tiles start as a copy of the
	  cached depth (a full tile quad writing gl_FragDepth from the cache) and
	  only the dynamic casters are drawn over it;
	- static casters the entry does not hold yet (the view now reaches them)
	  are drawn over the copy like dynamic ones; held for
	  r_gles3ShadowCacheRebuildFrames views in a row, the entry is drawn again
	  with them. An entry that holds a caster the view no longer has (moved,
	  removed or no longer admitted) is drawn again at once: its depth would
	  shadow from where nothing is.
	An entry used by a view of this frame is never evicted or drawn again in
	the same frame: a second view with other casters maps the light the
	uncached way. An entry is read only once drawn.

	The frame atlases (only what a view draws this frame):
	- projected, parallel and distant point lights: blocks of their tile in
	  Morton order, the most important lights first; the texture is the
	  smallest power of two square the blocks fill (r_shadowMapAtlasSize at
	  most), so nothing past them is cleared or written to memory.
	- point lights: six faces each, the least important lights' made smaller
	  first until they all fit (r_gles3PointShadowAtlasSize at most), in Morton
	  order in the smallest square that holds them; a caster is drawn only into
	  the faces its bounds reach.
	- a light this pass cannot map keeps the stencil volumes, which the front
	  end then builds for it from the next frame on (shadowMapStencilFallbackSticky).

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "../GLStateCache.h"
#include "../RenderTexture.h"
#include "../RenderWorld_local.h"
#include "../ShadowMapClassification.h"
#include "../ShadowMapProjected.h"
#include "../BlueNoiseCore.h"

idCVar r_gles3PointShadowAtlasSize( "r_gles3PointShadowAtlasSize", "4096", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER,
	"largest edge of the point lights' frame shadow atlas: the faces of the view's least important lights shrink from r_shadowMapPointSize first until they all fit", 1024, 8192 );
idCVar r_gles3ShadowCache( "r_gles3ShadowCache", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: the static casters of the lights that do not move are drawn once into a persistent depth atlas; "
	"a light without moving casters draws no shadow map at all, one with moving casters copies its cached depth and draws only those" );
#if defined( __LP64__ ) || defined( _WIN64 )
#define GLES3_SHADOW_CACHE_DEFAULT "4096"
#else
#define GLES3_SHADOW_CACHE_DEFAULT "2048"
#endif
idCVar r_gles3ShadowCacheSize( "r_gles3ShadowCacheSize", GLES3_SHADOW_CACHE_DEFAULT, CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER,
	"edge of the OpenGL ES 3.2 renderer's shadow cache atlas (DEPTH_COMPONENT16); 0 draws every caster every frame", 0, 8192 );
idCVar r_gles3ShadowCacheRebuildFrames( "r_gles3ShadowCacheRebuildFrames", "30", CVAR_RENDERER | CVAR_INTEGER,
	"views in a row a light draws static casters its shadow cache entry lacks over a copy of it, before the entry is drawn again with them", 0, 10000 );
idCVar r_gles3ShowShadows( "r_gles3ShowShadows", "0", CVAR_RENDERER | CVAR_BOOL,
	"print for every view what the shadow cache and the frame atlases of the OpenGL ES 3.2 renderer did" );
idCVar r_gles3ShadowFaceInstancing( "r_gles3ShadowFaceInstancing", "1", CVAR_RENDERER | CVAR_BOOL,
	"draw the point light casters of a frame atlas pass (all but the merged world's) as instances: one draw for every "
	"geometry, an instance for each light and face it reaches, clipped to the face (EXT_clip_cull_distance), instead of "
	"a draw per light and face; 0 = face by face" );

extern idCVar r_shadowMapPolygonOffset;
extern idCVar r_gles3Instancing;

static const int GLES3_MAX_SHADOW_LIGHTS = 64;
static const int GLES3_MIN_POINT_FACE = 32;

enum {
	GLES3_ATLAS_PROJECTED,		// the frame's projected blocks
	GLES3_ATLAS_POINT,			// the frame's point faces
	GLES3_ATLAS_CACHE,			// the shadow cache
	GLES3_NUM_ATLASES
};

// one map of a light: every receiver's, or the global or the local receivers'
struct gles3ShadowMap_t {
	bool	localCasters;		// the map has the light's noSelfShadow casters
	int		cacheEntry;			// the cache entry it reads or is copied from, -1: drawn whole every view
	bool	cacheRebuild;		// the entry's static casters are drawn this view
	bool	cacheCopy;			// its frame tiles start as a copy of the entry, the dynamic casters over it
	bool	inFrame;			// it has frame atlas tiles
	int		frameX[6];			// frame atlas: [0] a projected block, a point light's faces
	int		frameY[6];
	// what the receivers read
	int		readAtlas;			// GLES3_ATLAS_*
	int		readX[6];
	int		readY[6];
	int		readFaceSize;		// point
	int		frameFaceSize;		// point: its faces' edge in the frame atlas (RB_GLES3_PackPoint)
	shadowMapPointReceiverSettings_t pointSettings;
	// r_shadowMapTranslucentMoments: its moments in the moments atlas ([0] a projected block, a point light's faces)
	bool	moments;
	int		momentX[6];
	int		momentY[6];
	int		momentEdge;
};

struct gles3ShadowLight_t {
	const viewLight_t *	vLight;
	bool				point;
	bool				valid;
	float				priority;		// the screen share of its scissor: the least important fall back first
	int					numMaps;		// 1: every receiver's; 2: [0] the global receivers' (every caster), [1] the local ones'
	gles3ShadowMap_t	maps[2];
	// projected
	int					tileSize;
	int					blockEdge;
	shadowMapProjectedFilterSettings_t	filter;		// the light's filter (R_ShadowMapProjectedFilterSettings), once a view
	float				texelDepthSteps[SHADOWMAP_PROJECTED_MAX_CASCADES];
	// point
	float				pointFar;
	int					pointFace;		// its faces' edge: the cache's, smaller in an adaptive tier (RB_GLES3_SetPointFaces)
	float				fade;			// r_shadowMapDistanceFade: the share of its shadow taken off
};

// plain arrays: nothing here may run a destructor at exit()
static shadowMapProjectedLightState_t	gles3ShadowStates[GLES3_MAX_SHADOW_LIGHTS];
static gles3ShadowLight_t				gles3ShadowLights[GLES3_MAX_SHADOW_LIGHTS];
static int								gles3NumShadowLights = 0;
static const viewDef_t *				gles3ShadowViewDef = NULL;
// the frame's point faces in the projected atlas (RB_GLES3_MergePointFaces): one pass for both, no point atlas
static bool								gles3PointInProjected = false;

static GLuint		gles3ShadowAtlas[GLES3_NUM_ATLASES];
static int			gles3ShadowAtlasSize[GLES3_NUM_ATLASES];
static GLuint		gles3ShadowFbo[GLES3_NUM_ATLASES];
static GLuint		gles3ShadowFboTexture[GLES3_NUM_ATLASES];	// what each framebuffer has attached
static GLuint		gles3ShadowCopySampler = 0;			// the cache read as plain depth: no compare
static GLuint		gles3CacheScratchFbo = 0;			// the rebuilt cache blocks' scratch (RB_GLES3_DrawCacheRebuilds)
static GLuint		gles3MomentTexture[3];				// r_shadowMapTranslucentMoments' atlas: R, G, B
static GLuint		gles3MomentFbo = 0;
static GLuint		gles3MomentFboTexture = 0;			// the R texture its first attachment is
static int			gles3MomentSize = 0;
static int			gles3MomentMaps = 0;				// the view's maps with moments
static int			gles3ShadowGeneration = -1;
static int			gles3ShadowResourcesGoodRestart = -1;	// tr.videoRestartCount an atlas was made in

struct gles3ShadowStats_t {
	int		lights;
	int		maps;
	int		cacheDirect;
	int		cacheCopies;
	int		cacheRebuilds;
	int		cacheMissing;		// maps that drew static casters their entry lacks
	int		cacheSkips[7];		// lights / maps the cache did not take, by why (GLES3_CACHE_SKIP_*)
	int		frameMaps;
	int		casterDraws;
	int		culledFaces;
	int		fallbacks;
};
static gles3ShadowStats_t gles3ShadowStats;

/*
===============================================================================

	The front end's questions (tr_light.cpp)

===============================================================================
*/

// the front end may leave out the stencil volumes of mapped lights once an atlas was made in this video generation
bool RB_ShadowMapResourcesKnownGood( bool pointLight ) {
	( void )pointLight;
	return gles3ShadowResourcesGoodRestart == tr.videoRestartCount;
}

// the point faces shrink until the view's fit: there is always room
bool RB_ShadowMapPointPoolHasRoom( void ) {
	return true;
}

/*
===============================================================================

	The atlases

===============================================================================
*/

static void R_GLES3_ShadowCacheReset( int size );

static void R_GLES3_ShadowCheckContext( void ) {
	if ( gles3ShadowGeneration != tr.glContextGeneration ) {
		memset( gles3ShadowAtlas, 0, sizeof( gles3ShadowAtlas ) );
		memset( gles3ShadowAtlasSize, 0, sizeof( gles3ShadowAtlasSize ) );
		memset( gles3ShadowFbo, 0, sizeof( gles3ShadowFbo ) );
		memset( gles3ShadowFboTexture, 0, sizeof( gles3ShadowFboTexture ) );
		gles3ShadowCopySampler = 0;
		memset( gles3MomentTexture, 0, sizeof( gles3MomentTexture ) );
		gles3MomentFbo = 0;
		gles3MomentFboTexture = 0;
		gles3MomentSize = 0;
		gles3CacheScratchFbo = 0;
		gles3ShadowGeneration = tr.glContextGeneration;
		R_GLES3_ShadowCacheReset( 0 );
	}
}

// backEnd.frameCount when each atlas and the moments were last drawn into (RB_GLES3_AgeShadowAtlases)
static int gles3ShadowAtlasLastFrame[GLES3_NUM_ATLASES];
static int gles3MomentLastFrame = 0;
// the atlases the current view's pass took (RB_GLES3_ShadowStashView puts only those aside)
static bool gles3ShadowAtlasTaken[GLES3_NUM_ATLASES];
static bool gles3MomentTaken = false;

static void R_GLES3_ReleaseShadowAtlas( int atlas ) {
	if ( gles3ShadowAtlas[atlas] != 0 ) {
		R_GLES3_ReleaseTarget( gles3ShadowAtlas[atlas], false );
		gles3ShadowAtlas[atlas] = 0;
		gles3ShadowAtlasSize[atlas] = 0;
	}
}

// the atlas's depth texture of size x size, compared in hardware, bound to its framebuffer
static bool R_GLES3_EnsureShadowAtlas( int atlas, int size ) {
	R_GLES3_ShadowCheckContext();
	if ( gles3ShadowFbo[atlas] == 0 ) {
		glGenFramebuffers( 1, &gles3ShadowFbo[atlas] );
	}
	if ( gles3ShadowAtlas[atlas] == 0 || gles3ShadowAtlasSize[atlas] != size ) {
		R_GLES3_ReleaseShadowAtlas( atlas );
		if ( atlas == GLES3_ATLAS_CACHE ) {
			R_GLES3_ShadowCacheReset( 0 );		// the new storage holds none of the entries
		}
		const gles3TargetDesc_t desc = { false, size, size, GL_DEPTH_COMPONENT16, 0, false, false };
		gles3ShadowAtlas[atlas] = R_GLES3_AcquireTarget( desc, atlas == GLES3_ATLAS_POINT ? "point shadow atlas"
			: atlas == GLES3_ATLAS_CACHE ? "shadow cache" : "shadow atlas" );
		if ( gles3ShadowAtlas[atlas] == 0 ) {
			return false;
		}
		gles3ShadowAtlasSize[atlas] = size;
		GL_SelectTexture( 0 );
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, gles3ShadowAtlas[atlas] );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL );
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3ShadowFbo[atlas] );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, gles3ShadowAtlas[atlas], 0 );
		gles3ShadowFboTexture[atlas] = gles3ShadowAtlas[atlas];
		static const GLenum none[1] = { GL_NONE };
		glDrawBuffers( 1, none );
		glReadBuffer( GL_NONE );
		if ( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
			R_GLES3_ReleaseShadowAtlas( atlas );
			return false;
		}
		gles3ShadowResourcesGoodRestart = tr.videoRestartCount;
	}
	if ( gles3ShadowFboTexture[atlas] != gles3ShadowAtlas[atlas] ) {
		// the atlas a view put aside came back (RB_GLES3_ShadowRestoreView) after another view's pass attached its own
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3ShadowFbo[atlas] );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, gles3ShadowAtlas[atlas], 0 );
		gles3ShadowFboTexture[atlas] = gles3ShadowAtlas[atlas];
	}
	gles3ShadowAtlasLastFrame[atlas] = backEnd.frameCount;
	gles3ShadowAtlasTaken[atlas] = true;
	return true;
}

// the front end's atlas edge (tr_light.cpp's R_ShadowMapAtlasSizeValue): its tile fit is made for it
static int R_GLES3_ProjectedAtlasSize( void ) {
	const int size = Min( idMath::ClampInt( 2048, 16384, r_shadowMapAtlasSize.GetInteger() ),
		glConfig.maxTextureSize > 0 ? glConfig.maxTextureSize : 4096 );
	return R_ShadowMapAtlasRootEdge( size );
}

static int R_GLES3_PointAtlasLimit( void ) {
	// the device's renderer budget (DeviceMemoryClass.h) caps it as r_shadowMapAtlasSize
	const int budgetLimit = R_RendererMemoryLimits().shadowAtlasSize;
	const int wanted = budgetLimit > 0 ? Min( r_gles3PointShadowAtlasSize.GetInteger(), budgetLimit ) : r_gles3PointShadowAtlasSize.GetInteger();
	return Min( R_ShadowMapAtlasRootEdge( wanted ), glConfig.maxTextureSize > 0 ? glConfig.maxTextureSize : 4096 );
}

// the point faces' edge the cache keeps: r_shadowMapPointSize, a power of two
static int R_GLES3_PointFaceSize( void ) {
	int faceSize = 1;
	while ( faceSize * 2 <= idMath::ClampInt( GLES3_MIN_POINT_FACE, 4096, r_shadowMapPointSize.GetInteger() ) ) {
		faceSize *= 2;
	}
	return faceSize;
}

// the k-th block of edge e in Morton order: blocks of falling power of two edges never overlap
static void R_GLES3_MortonPlace( long long area, int edge, int &x, int &y ) {
	unsigned long long index = static_cast<unsigned long long>( area / ( static_cast<long long>( edge ) * edge ) );
	unsigned int bx = 0;
	unsigned int by = 0;
	for ( int bit = 0; index != 0; bit++, index >>= 2 ) {
		bx |= static_cast<unsigned int>( index & 1 ) << bit;
		by |= static_cast<unsigned int>( ( index >> 1 ) & 1 ) << bit;
	}
	x = static_cast<int>( bx ) * edge;
	y = static_cast<int>( by ) * edge;
}

static int R_GLES3_CeilPowerOfTwo( int value ) {
	int p = 1;
	while ( p < value ) {
		p *= 2;
	}
	return p;
}

// The edge of a frame atlas whose blocks reach this far: a power of two or three quarters of one. The pass writes out all
// of the atlas (two bytes a texel) whatever is in it: one block past 2048 made it 4096, 33 MB a frame
static int R_GLES3_FrameAtlasEdge( int extent ) {
	if ( extent <= 0 ) {
		return 0;
	}
	const int edge = R_GLES3_CeilPowerOfTwo( extent );
	return edge >= 1024 && extent <= edge / 4 * 3 ? edge / 4 * 3 : edge;
}

static void R_GLES3_ShadowFallBackToStencil( gles3ShadowLight_t &light ) {
	light.valid = false;
	gles3ShadowStats.fallbacks++;
	// the volumes the front end may have left out are built from the next frame on
	if ( light.vLight != NULL && light.vLight->lightDef != NULL ) {
		light.vLight->lightDef->shadowMapStencilFallbackSticky = true;
		light.vLight->lightDef->shadowMapStencilFallbackFrame = backEnd.frameCount;
	}
}

/*
===============================================================================

	Hashes

===============================================================================
*/

static uint64 R_GLES3_Hash64( uint64 hash, const void *data, size_t size ) {
	const byte *bytes = static_cast<const byte *>( data );
	for ( size_t i = 0; i < size; i++ ) {
		hash ^= bytes[i];
		hash *= 1099511628211ULL;
	}
	return hash;
}

template< typename T >
static uint64 R_GLES3_HashValue( uint64 hash, const T &value ) {
	return R_GLES3_Hash64( hash, &value, sizeof( value ) );
}

/*
===============================================================================

	The shadow cache: a buddy allocator of power of two squares

===============================================================================
*/

static const int GLES3_CACHE_ENTRIES = 96;
static const int GLES3_CACHE_LEVELS = 8;		// the cache's edge down to 1/128 of it
static const int GLES3_CACHE_FREE_SLOTS = ( ( 1 << ( 2 * GLES3_CACHE_LEVELS ) ) - 1 ) / 3;	// 4^0 + ... + 4^7

struct gles3ShadowCacheEntry_t {
	bool			used;
	uint64			key;				// the light, the map and everything its depth depends on but the casters
	int				edge;				// its blocks' edge
	int				numBlocks;
	int				level;
	int				blockX[6];
	int				blockY[6];
	int				lastUsedFrame;
	int				allocatedFrame;
	int				missingViews;		// views in a row that drew static casters it lacks over a copy of it
	bool			drawn;				// its blocks hold its casters; until then whatever was there before
	unsigned int *	casters;			// the sorted contents of the static casters it holds: grown, never freed
	int				numCasters;
	int				casterCapacity;
};

// plain arrays: nothing here may run a destructor at exit()
static gles3ShadowCacheEntry_t	gles3CacheEntries[GLES3_CACHE_ENTRIES];
static int						gles3CacheFree[GLES3_CACHE_FREE_SLOTS];	// packed x << 16 | y, per level from its start
static int						gles3CacheFreeCount[GLES3_CACHE_LEVELS];
static int						gles3CacheSize = 0;		// the edge the entries live in, 0: none

static int R_GLES3_CacheFreeStart( int level ) {
	return ( ( 1 << ( 2 * level ) ) - 1 ) / 3;
}

static void R_GLES3_ShadowCacheReset( int size ) {
	for ( int i = 0; i < GLES3_CACHE_ENTRIES; i++ ) {
		gles3CacheEntries[i].used = false;
		gles3CacheEntries[i].drawn = false;
		gles3CacheEntries[i].numCasters = 0;
	}
	memset( gles3CacheFreeCount, 0, sizeof( gles3CacheFreeCount ) );
	gles3CacheSize = size;
	if ( size > 0 ) {
		gles3CacheFree[ R_GLES3_CacheFreeStart( 0 ) ] = 0;
		gles3CacheFreeCount[0] = 1;
	}
}

static void R_GLES3_CachePush( int level, int packed ) {
	gles3CacheFree[ R_GLES3_CacheFreeStart( level ) + gles3CacheFreeCount[level]++ ] = packed;
}

static bool R_GLES3_CacheRemove( int level, int packed ) {
	int *list = &gles3CacheFree[ R_GLES3_CacheFreeStart( level ) ];
	for ( int i = 0; i < gles3CacheFreeCount[level]; i++ ) {
		if ( list[i] == packed ) {
			list[i] = list[ --gles3CacheFreeCount[level] ];
			return true;
		}
	}
	return false;
}

static bool R_GLES3_CacheAllocBlock( int level, int &x, int &y ) {
	int from = level;
	while ( from >= 0 && gles3CacheFreeCount[from] == 0 ) {
		from--;
	}
	if ( from < 0 ) {
		return false;
	}
	const int packed = gles3CacheFree[ R_GLES3_CacheFreeStart( from ) + --gles3CacheFreeCount[from] ];
	x = packed >> 16;
	y = packed & 0xffff;
	// split down to the level, the three other quarters are free
	while ( from < level ) {
		from++;
		const int half = gles3CacheSize >> from;
		R_GLES3_CachePush( from, ( ( x + half ) << 16 ) | y );
		R_GLES3_CachePush( from, ( x << 16 ) | ( y + half ) );
		R_GLES3_CachePush( from, ( ( x + half ) << 16 ) | ( y + half ) );
	}
	return true;
}

static void R_GLES3_CacheFreeBlock( int level, int x, int y ) {
	// merged with its three free buddies into the parent
	while ( level > 0 ) {
		const int size = gles3CacheSize >> level;
		const int parentX = ( x / ( size * 2 ) ) * ( size * 2 );
		const int parentY = ( y / ( size * 2 ) ) * ( size * 2 );
		int buddies[3];
		int numBuddies = 0;
		const int *list = &gles3CacheFree[ R_GLES3_CacheFreeStart( level ) ];
		for ( int i = 0; i < 4; i++ ) {
			const int bx = parentX + ( i & 1 ) * size;
			const int by = parentY + ( i >> 1 ) * size;
			if ( bx == x && by == y ) {
				continue;
			}
			const int packed = ( bx << 16 ) | by;
			bool found = false;
			for ( int k = 0; k < gles3CacheFreeCount[level] && !found; k++ ) {
				found = list[k] == packed;
			}
			if ( !found ) {
				break;
			}
			buddies[ numBuddies++ ] = packed;
		}
		if ( numBuddies != 3 ) {
			break;
		}
		for ( int i = 0; i < 3; i++ ) {
			R_GLES3_CacheRemove( level, buddies[i] );
		}
		x = parentX;
		y = parentY;
		level--;
	}
	R_GLES3_CachePush( level, ( x << 16 ) | y );
}

static void R_GLES3_CacheFreeEntry( gles3ShadowCacheEntry_t &entry ) {
	if ( !entry.used ) {
		return;
	}
	for ( int i = 0; i < entry.numBlocks; i++ ) {
		R_GLES3_CacheFreeBlock( entry.level, entry.blockX[i], entry.blockY[i] );
	}
	entry.used = false;
	entry.drawn = false;
	entry.numCasters = 0;
}

static gles3ShadowCacheEntry_t *R_GLES3_CacheFind( uint64 key ) {
	for ( int i = 0; i < GLES3_CACHE_ENTRIES; i++ ) {
		if ( gles3CacheEntries[i].used && gles3CacheEntries[i].key == key ) {
			return &gles3CacheEntries[i];
		}
	}
	return NULL;
}

// blocks for a map, the least recently used entries of earlier frames making room; NULL when even that is not enough
static gles3ShadowCacheEntry_t *R_GLES3_CacheAlloc( uint64 key, int edge, int numBlocks ) {
	if ( gles3CacheSize <= 0 || edge <= 0 || edge > gles3CacheSize ) {
		return NULL;
	}
	int level = 0;
	while ( ( gles3CacheSize >> level ) > edge && level < GLES3_CACHE_LEVELS - 1 ) {
		level++;
	}
	if ( ( gles3CacheSize >> level ) != edge ) {
		return NULL;
	}
	const int frame = backEnd.frameCount;
	auto evictOne = [frame]() -> bool {
		gles3ShadowCacheEntry_t *oldest = NULL;
		for ( int i = 0; i < GLES3_CACHE_ENTRIES; i++ ) {
			gles3ShadowCacheEntry_t &entry = gles3CacheEntries[i];
			if ( entry.used && entry.lastUsedFrame != frame && ( oldest == NULL || entry.lastUsedFrame < oldest->lastUsedFrame ) ) {
				oldest = &entry;
			}
		}
		if ( oldest == NULL ) {
			return false;
		}
		R_GLES3_CacheFreeEntry( *oldest );
		return true;
	};
	gles3ShadowCacheEntry_t *entry = NULL;
	while ( entry == NULL ) {
		for ( int i = 0; i < GLES3_CACHE_ENTRIES && entry == NULL; i++ ) {
			if ( !gles3CacheEntries[i].used ) {
				entry = &gles3CacheEntries[i];
			}
		}
		if ( entry == NULL && !evictOne() ) {
			return NULL;
		}
	}
	for ( ;; ) {
		int allocated = 0;
		for ( ; allocated < numBlocks; allocated++ ) {
			if ( !R_GLES3_CacheAllocBlock( level, entry->blockX[allocated], entry->blockY[allocated] ) ) {
				break;
			}
		}
		if ( allocated == numBlocks ) {
			break;
		}
		for ( int i = 0; i < allocated; i++ ) {
			R_GLES3_CacheFreeBlock( level, entry->blockX[i], entry->blockY[i] );
		}
		if ( !evictOne() ) {
			return NULL;
		}
	}
	entry->used = true;
	entry->key = key;
	entry->edge = edge;
	entry->numBlocks = numBlocks;
	entry->level = level;
	entry->lastUsedFrame = frame;
	entry->allocatedFrame = frame;
	entry->missingViews = 0;
	entry->drawn = false;
	entry->numCasters = 0;
	return entry;
}

// an entry is read only once drawn, or in the frame a view allocated it (drawn before anything reads it)
static bool R_GLES3_CacheReadable( const gles3ShadowCacheEntry_t &entry ) {
	return entry.drawn || entry.allocatedFrame == backEnd.frameCount;
}

/*
===============================================================================

	Which lights, which maps

===============================================================================
*/

/*
====================
RB_GLES3_LightFadedOut

r_shadowMapDistanceFade at its end (draw_arb2.cpp's RB_ShadowMapRunPass): a light too small and far for a shadow. No map
is drawn for it, nor its volumes: their chains go from the view's light, so every pass takes it for a light without
shadows -- one the light instances draw with the others.
====================
*/
static bool RB_GLES3_LightFadedOut( viewLight_t *vLight ) {
	if ( vLight->shadowMapFade < 0.999f || RB_GLES3_ShadowDebugMode() != 0 ) {
		return false;
	}
	vLight->globalShadows = NULL;
	vLight->localShadows = NULL;
	vLight->globalShadowMapStencilSupplements = NULL;
	vLight->localShadowMapStencilSupplements = NULL;
	return true;
}

static bool RB_GLES3_LightWantsShadowMap( const viewLight_t *vLight ) {
	const idMaterial *lightShader = vLight->lightShader;
	if ( vLight->lightDef == NULL || lightShader == NULL || lightShader->IsFogLight() || lightShader->IsBlendLight()
			|| lightShader->IsAmbientLight() || !lightShader->LightCastsShadows() ) {
		return false;
	}
	// r_shadowMapTranslucentReceivers: the translucent surfaces read the global receivers' map (ClassicInteractionDomain)
	const bool translucentReceivers = r_shadowMapTranslucentReceivers.GetBool() && vLight->translucentInteractions != NULL;
	if ( vLight->localInteractions == NULL && vLight->globalInteractions == NULL && !translucentReceivers ) {
		return false;
	}
	if ( vLight->shadowBudgetRejected ) {
		return false;	// r_shadowedLightBudget: the light lights the view without shadows
	}
	// the front end's word on whether the light is mapped at all (point light policy, noShadows, ...)
	return R_ShadowMapsNeedPerSurfaceStencilVolumes( vLight->lightDef );
}

static void RB_GLES3_GatherShadowLights( void ) {
	gles3NumShadowLights = 0;
	const float viewArea = Max( 1.0f, static_cast<float>( backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1 )
		* static_cast<float>( backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1 ) );
	for ( viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		if ( gles3NumShadowLights >= GLES3_MAX_SHADOW_LIGHTS ) {
			break;
		}
		if ( RB_GLES3_LightFadedOut( vLight ) || !RB_GLES3_LightWantsShadowMap( vLight ) ) {
			continue;
		}
		gles3ShadowLight_t &light = gles3ShadowLights[ gles3NumShadowLights ];
		memset( &light, 0, sizeof( light ) );
		light.vLight = vLight;
		light.fade = idMath::ClampFloat( 0.0f, 1.0f, vLight->shadowMapFade );
		light.priority = vLight->scissorRect.IsEmpty() ? 0.0f
			: static_cast<float>( vLight->scissorRect.x2 - vLight->scissorRect.x1 + 1 )
				* static_cast<float>( vLight->scissorRect.y2 - vLight->scissorRect.y1 + 1 ) / viewArea;
		const bool localReceivers = vLight->localInteractions != NULL;
		const bool globalReceivers = vLight->globalInteractions != NULL
			|| ( r_shadowMapTranslucentReceivers.GetBool() && vLight->translucentInteractions != NULL );
		const bool localCasters = vLight->localShadowMapCasters != NULL || vLight->localShadowMapDynamicCasters != NULL;
		if ( localReceivers && globalReceivers && localCasters ) {
			light.numMaps = 2;
			light.maps[0].localCasters = true;		// the global receivers': every caster
			light.maps[1].localCasters = false;		// the local receivers': the global casters
		} else {
			light.numMaps = 1;
			// the local receivers alone never see the noSelfShadow casters
			light.maps[0].localCasters = globalReceivers && localCasters;
		}
		for ( int map = 0; map < 2; map++ ) {
			light.maps[map].cacheEntry = -1;
		}
		const shadowMapLightClassification_t classification = R_ClassifyShadowMapLight( vLight );
		if ( classification.pointLight ) {
			light.point = true;
			light.pointFar = R_ShadowMapPointFarDistance( vLight );
			if ( light.pointFar <= 0.0f ) {
				continue;
			}
		} else {
			const int rootEdge = R_GLES3_ProjectedAtlasSize();
			const int atlasDiv = idMath::ClampInt( 1, 2, classification.atlasDiv );
			light.tileSize = vLight->shadowMapTileSize > 0 ? vLight->shadowMapTileSize
				: R_ShadowMapProjectedTileSize( vLight, atlasDiv, rootEdge );
			if ( light.tileSize <= 0 ) {
				continue;
			}
			shadowMapProjectedLightState_t &state = gles3ShadowStates[ gles3NumShadowLights ];
			R_ShadowMapResetProjectedLightState( state );
			R_BuildShadowMapProjectedLightState( vLight, backEnd.viewDef, light.tileSize, state );
			if ( !state.valid || state.cascadeCount <= 0 ) {
				continue;
			}
			light.blockEdge = R_ShadowMapAtlasBlockEdge( light.tileSize, Max( 1, state.atlasDiv ) );
			if ( light.blockEdge <= 0 || light.blockEdge > rootEdge ) {
				continue;
			}
			// the receivers' filter: classified once here, not for every surface's slot
			light.filter = R_ShadowMapProjectedFilterSettings( vLight );
			R_ShadowMapProjectedTexelDepthSteps( state, light.texelDepthSteps );
		}
		light.valid = true;
		gles3NumShadowLights++;
	}
}

/*
===============================================================================

	The casters

===============================================================================
*/

// Whether the context lists EXT_clip_cull_distance with four clip distances or more: the instanced shadow casters (an
// instance a tile or a face, clipped to it) need it. Asked once a context.
static int		gles3ClipDistancesGeneration = -1;
static bool		gles3ClipDistancesListed = false;

bool R_GLES3_ClipDistancesAvailable( void ) {
	if ( gles3ClipDistancesGeneration != tr.glContextGeneration ) {
		gles3ClipDistancesGeneration = tr.glContextGeneration;
		gles3ClipDistancesListed = false;
		GLint count = 0;
		glGetIntegerv( GL_NUM_EXTENSIONS, &count );
		for ( GLint i = 0; i < count && !gles3ClipDistancesListed; i++ ) {
			const char *extension = reinterpret_cast<const char *>( glGetStringi( GL_EXTENSIONS, static_cast<GLuint>( i ) ) );
			gles3ClipDistancesListed = extension != NULL && idStr::Cmp( extension, "GL_EXT_clip_cull_distance" ) == 0;
		}
		if ( gles3ClipDistancesListed ) {
			GLint distances = 0;
			glGetIntegerv( GL_MAX_CLIP_DISTANCES_EXT, &distances );
			gles3ClipDistancesListed = distances >= 4;
		}
		common->Printf( "GLES3: %s\n", gles3ClipDistancesListed
			? "EXT_clip_cull_distance: shadow casters drawn once for all the tiles they reach"
			: "no EXT_clip_cull_distance: shadow casters drawn tile by tile" );
	}
	return gles3ClipDistancesListed;
}

// whether the casters can be drawn once for all the tiles they reach (r_gles3ShadowFaceInstancing)
static bool RB_GLES3_ShadowFacesAvailable( void ) {
	return r_gles3ShadowFaceInstancing.GetBool() && R_GLES3_ClipDistancesAvailable();
}

// the point faces' axes (gles3_ShadowGLSL.h): the face looks along F, S and T its texture axes
static const idVec3 gles3PointFaceF[6] = { idVec3( 1, 0, 0 ), idVec3( -1, 0, 0 ), idVec3( 0, 1, 0 ), idVec3( 0, -1, 0 ),
	idVec3( 0, 0, 1 ), idVec3( 0, 0, -1 ) };
static const idVec3 gles3PointFaceS[6] = { idVec3( 0, 0, 1 ), idVec3( 0, 0, -1 ), idVec3( 1, 0, 0 ), idVec3( 1, 0, 0 ),
	idVec3( -1, 0, 0 ), idVec3( 1, 0, 0 ) };
static const idVec3 gles3PointFaceT[6] = { idVec3( 0, 1, 0 ), idVec3( 0, 1, 0 ), idVec3( 0, 0, 1 ), idVec3( 0, 0, -1 ),
	idVec3( 0, 1, 0 ), idVec3( 0, 1, 0 ) };

// a GL matrix of four world planes as its rows (the z row left at 0: the caster writes its own depth)
static void RB_GLES3_PlanesToMatrix( const idPlane &x, const idPlane &y, const idPlane &w, float matrix[16] ) {
	for ( int i = 0; i < 4; i++ ) {
		matrix[ i * 4 + 0 ] = x[i];
		matrix[ i * 4 + 1 ] = y[i];
		matrix[ i * 4 + 2 ] = 0.0f;
		matrix[ i * 4 + 3 ] = w[i];
	}
}

static int		gles3CasterCullApplied = -1;
static bool		gles3CasterWindingMirrored = false;
static const viewLight_t *gles3CasterLight = NULL;

// the face R_ShadowMapCasterFaces leaves for the caster: GL_FRONT, GL_BACK or 0 (both)
static int RB_GLES3_CasterCullFace( const drawSurf_t *surf ) {
	const srfTriangles_t *tri = surf->geo;
	const shadowMapCasterFaces_t faces = R_ShadowMapCasterFaces( R_ShadowMapCasterCullingMode(), gles3CasterLight,
		gles3CasterWindingMirrored, tri != NULL, tri != NULL && tri->perfectHull, tri != NULL && tri->deformedSurface,
		surf->space->modelMatrix,
		tri != NULL ? tri->bounds[0].ToFloatPtr() : NULL, tri != NULL ? tri->bounds[1].ToFloatPtr() : NULL,
		surf->material != NULL ? surf->material->GetCullType() : CT_FRONT_SIDED );
	// idTech4's winding makes a front sided material's visible side GL_BACK: culling GL_FRONT keeps the near shell
	return faces == SHADOWMAP_CASTER_FACES_NEAR ? static_cast<int>( GL_FRONT )
		: faces == SHADOWMAP_CASTER_FACES_FAR ? static_cast<int>( GL_BACK ) : 0;
}

static void RB_GLES3_SetCasterCull( int desired ) {
	if ( desired == gles3CasterCullApplied ) {
		return;
	}
	gles3CasterCullApplied = desired;
	if ( desired == 0 ) {
		glDisable( GL_CULL_FACE );
	} else {
		glEnable( GL_CULL_FACE );
		glCullFace( static_cast<GLenum>( desired ) );
	}
}

/*
====================
RB_GLES3_PointCulledFaces

A bit for every point light face the caster cannot reach (the app's Doom 3
BFG port's R_PointLightShadowCulledSides): its world bounds, relative to the
light, completely outside the face's 90 degree pyramid. A culled face never
loses a shadow.
====================
*/
static int RB_GLES3_PointCulledFaces( const drawSurf_t *surf, const idVec3 &lightOrigin ) {
	const srfTriangles_t *tri = surf->geo;
	if ( tri == NULL || tri->bounds.IsCleared() ) {
		return 0;
	}
	const float *m = surf->space->modelMatrix;
	const idVec3 center = tri->bounds.GetCenter();
	const idVec3 extents = tri->bounds[1] - center;
	float mins[3];
	float maxs[3];
	for ( int i = 0; i < 3; i++ ) {
		const float c = center[0] * m[0 * 4 + i] + center[1] * m[1 * 4 + i] + center[2] * m[2 * 4 + i] + m[3 * 4 + i] - lightOrigin[i];
		const float e = extents[0] * idMath::Fabs( m[0 * 4 + i] ) + extents[1] * idMath::Fabs( m[1 * 4 + i] )
			+ extents[2] * idMath::Fabs( m[2 * 4 + i] );
		mins[i] = c - e;
		maxs[i] = c + e;
	}
	// a little slack for the rounding of the transformed bounds
	const float tanHalfFov = 1.01f;
	int culled = 0;
	for ( int face = 0; face < 6; face++ ) {
		const int axis = face >> 1;
		// the farthest the bounds reach in the direction the face looks
		const float forward = ( face & 1 ) ? -mins[axis] : maxs[axis];
		bool reachable = forward > 0.0f;
		// and the bounds must get inside the face's pyramid on both other axes
		for ( int k = 1; k < 3 && reachable; k++ ) {
			const int other = ( axis + k ) % 3;
			const float nearest = mins[other] > 0.0f ? mins[other] : ( maxs[other] < 0.0f ? -maxs[other] : 0.0f );
			reachable = nearest <= forward * tanHalfFov + 1.0f;
		}
		if ( !reachable ) {
			culled |= 1 << face;
		}
	}
	return culled;
}

// a perforated caster's alpha tested stage, as the depth pre-pass picks it; NULL: drawn solid
static const shaderStage_t *RB_GLES3_CasterAlphaStage( const drawSurf_t *surf ) {
	const idMaterial *shader = surf->material;
	if ( shader == NULL || shader->Coverage() != MC_PERFORATED || surf->shaderRegisters == NULL ) {
		return NULL;
	}
	const float *regs = surf->shaderRegisters;
	for ( int stage = 0; stage < shader->GetNumStages(); stage++ ) {
		const shaderStage_t *pStage = shader->GetStage( stage );
		if ( pStage->hasAlphaTest && regs[ pStage->conditionRegister ] != 0 && pStage->texture.image != NULL
				&& pStage->texture.image->GetOpts().textureType == TT_2D ) {
			return pStage;
		}
	}
	return NULL;
}

// what a static caster puts into a map: the cache keeps the sorted list of them (no entityDef: the front end may be
// changing it, r_glRenderThread; the triangles a snapshot copied, not the copy, new every frame)
static unsigned int RB_GLES3_CasterContent( const drawSurf_t *surf ) {
	uint64 hash = 14695981039346656037ULL;
	hash = R_GLES3_HashValue( hash, R_GLES3_SourceTri( surf->geo ) );
	hash = R_GLES3_HashValue( hash, surf->material );
	hash = R_GLES3_HashValue( hash, surf->geo->numIndexes );
	hash = R_GLES3_Hash64( hash, surf->space->modelMatrix, sizeof( surf->space->modelMatrix ) );
	return static_cast<unsigned int>( hash ^ ( hash >> 32 ) );
}

static bool RB_GLES3_CasterDrawable( const drawSurf_t *surf ) {
	return surf->geo != NULL && surf->geo->numIndexes > 0 && surf->space != NULL
		&& ( surf->material == NULL || surf->material->IsDrawn() );
}

static bool R_GLES3_SortedContains( const unsigned int *list, int count, unsigned int value ) {
	int low = 0;
	int high = count - 1;
	while ( low <= high ) {
		const int mid = ( low + high ) >> 1;
		if ( list[mid] == value ) {
			return true;
		}
		if ( list[mid] < value ) {
			low = mid + 1;
		} else {
			high = mid - 1;
		}
	}
	return false;
}

static int R_GLES3_CompareUints( const void *a, const void *b ) {
	const unsigned int ia = *static_cast<const unsigned int *>( a );
	const unsigned int ib = *static_cast<const unsigned int *>( b );
	return ia < ib ? -1 : ( ia > ib ? 1 : 0 );
}

// the contents of the map's static casters, sorted and unique; grown, never freed
static unsigned int *	gles3StaticContents = NULL;
static int				gles3NumStaticContents = 0;
static int				gles3StaticContentCapacity = 0;

static void RB_GLES3_GatherStaticContents( const viewLight_t *vLight, bool localCasters ) {
	gles3NumStaticContents = 0;
	const drawSurf_t *lists[2] = { vLight->globalShadowMapCasters, localCasters ? vLight->localShadowMapCasters : NULL };
	for ( int list = 0; list < 2; list++ ) {
		for ( const drawSurf_t *surf = lists[list]; surf != NULL; surf = surf->nextOnLight ) {
			if ( !RB_GLES3_CasterDrawable( surf ) ) {
				continue;
			}
			if ( gles3NumStaticContents == gles3StaticContentCapacity ) {
				const int capacity = Max( 256, gles3StaticContentCapacity * 2 );
				unsigned int *contents = static_cast<unsigned int *>( Mem_Alloc( capacity * sizeof( unsigned int ), MA_RENDER ) );
				if ( gles3StaticContents != NULL ) {
					memcpy( contents, gles3StaticContents, gles3NumStaticContents * sizeof( unsigned int ) );
					Mem_Free( gles3StaticContents );
				}
				gles3StaticContents = contents;
				gles3StaticContentCapacity = capacity;
			}
			gles3StaticContents[ gles3NumStaticContents++ ] = RB_GLES3_CasterContent( surf );
		}
	}
	if ( gles3NumStaticContents > 1 ) {
		qsort( gles3StaticContents, gles3NumStaticContents, sizeof( unsigned int ), R_GLES3_CompareUints );
		int unique = 1;
		for ( int i = 1; i < gles3NumStaticContents; i++ ) {
			if ( gles3StaticContents[i] != gles3StaticContents[ unique - 1 ] ) {
				gles3StaticContents[ unique++ ] = gles3StaticContents[i];
			}
		}
		gles3NumStaticContents = unique;
	}
}

static bool RB_GLES3_MapHasDynamicCasters( const viewLight_t *vLight, bool localCasters ) {
	const drawSurf_t *lists[2] = { vLight->globalShadowMapDynamicCasters, localCasters ? vLight->localShadowMapDynamicCasters : NULL };
	for ( int list = 0; list < 2; list++ ) {
		for ( const drawSurf_t *surf = lists[list]; surf != NULL; surf = surf->nextOnLight ) {
			if ( RB_GLES3_CasterDrawable( surf ) ) {
				return true;
			}
		}
	}
	return false;
}

/*
====================
The casters of one map

Gathered once for the map (its culling, the point faces it reaches and whether
it can be an instance), then drawn into each of its tiles: the world's casters
of one space and culling merged, the casters of one geometry and culling as
instances (the same mesh of a model's entities, r_gles3Instancing), alpha
tested ones as instances of their stage too, the others one at a time. The
light's clip planes and its world falloff plane are the tile's; a caster gives
its model rows.
====================
*/
enum gles3CasterFilter_t {
	GLES3_CASTERS_ALL,			// every caster of the map
	GLES3_CASTERS_STATIC,		// the static ones: what the cache keeps
	GLES3_CASTERS_DYNAMIC		// the dynamic ones and the static ones the cache entry lacks
};

struct gles3Caster_t {
	const drawSurf_t *		surf;
	const shaderStage_t *	alphaStage;		// perforated: the alpha tested stage
	int						cull;
	int						culledFaces;	// point: the faces it cannot reach
	bool					instanceable;
	bool					faceInstanced;	// point: an instance of a draw for every light and face (RB_GLES3_DrawPointCastersInstanced)
	bool					world;			// a static world surface: merged (gles3_WorldMerge.cpp)
	gles3GeoPlace_t			place;			// faceInstanced, gles3CasterMixed: its place for the multi draws
};

static bool gles3CasterWorldMerge = false;	// the view's world vertexes are ready
static bool gles3CasterMixed = false;		// multi draws take casters of different geometry, the world's too (gles3_GeometryPool.cpp)

// grown, never freed: nothing here may run a destructor at exit()
static gles3Caster_t *	gles3Casters = NULL;
static int				gles3NumCasters = 0;
static int				gles3CasterCapacity = 0;
static int *			gles3FaceCasters = NULL;		// the casters of the tile being drawn
static int				gles3FaceCasterCapacity = 0;
static float *			gles3CasterRows = NULL;
static int				gles3CasterRowsCapacity = 0;
static const drawSurf_t **gles3CasterMerge = NULL;
static int				gles3CasterMergeCapacity = 0;

static int RB_GLES3_CasterKind( const gles3Caster_t &caster ) {
	return caster.world ? 3 : caster.instanceable ? ( caster.alphaStage != NULL ? 2 : 1 ) : 0;
}

static int RB_GLES3_CompareCasters( const void *a, const void *b ) {
	const gles3Caster_t *ca = static_cast<const gles3Caster_t *>( a );
	const gles3Caster_t *cb = static_cast<const gles3Caster_t *>( b );
	const int kindA = RB_GLES3_CasterKind( *ca );
	const int kindB = RB_GLES3_CasterKind( *cb );
	if ( kindA != kindB ) {
		return kindA - kindB;
	}
	if ( ca->world ) {
		// (the world's surfaces come in a space an area, all the identity: the matrices, not the spaces)
		if ( ca->surf->space != cb->surf->space ) {
			const int c = memcmp( ca->surf->space->modelMatrix, cb->surf->space->modelMatrix, sizeof( ca->surf->space->modelMatrix ) );
			if ( c != 0 ) {
				return c;
			}
		}
		if ( ca->cull != cb->cull ) {
			return ca->cull - cb->cull;
		}
		// the alpha tested world's: one merged draw a material state
		if ( ca->alphaStage != cb->alphaStage ) {
			return reinterpret_cast<uintptr_t>( ca->alphaStage ) < reinterpret_cast<uintptr_t>( cb->alphaStage ) ? -1 : 1;
		}
		if ( ca->alphaStage != NULL && ca->surf->shaderRegisters != cb->surf->shaderRegisters ) {
			return reinterpret_cast<uintptr_t>( ca->surf->shaderRegisters ) < reinterpret_cast<uintptr_t>( cb->surf->shaderRegisters ) ? -1 : 1;
		}
		return 0;
	}
	if ( ca->surf->geo != cb->surf->geo ) {
		return reinterpret_cast<uintptr_t>( ca->surf->geo ) < reinterpret_cast<uintptr_t>( cb->surf->geo ) ? -1 : 1;
	}
	if ( ca->alphaStage != cb->alphaStage ) {
		return reinterpret_cast<uintptr_t>( ca->alphaStage ) < reinterpret_cast<uintptr_t>( cb->alphaStage ) ? -1 : 1;
	}
	return ca->cull - cb->cull;
}

static bool RB_GLES3_SameCasterSpace( const drawSurf_t *a, const drawSurf_t *b ) {
	return a->space == b->space || memcmp( a->space->modelMatrix, b->space->modelMatrix, sizeof( a->space->modelMatrix ) ) == 0;
}

// an alpha tested caster of another surface drawn as an instance of the first: the same material registers
static bool RB_GLES3_SameAlphaState( const drawSurf_t *a, const drawSurf_t *b ) {
	if ( a->material != b->material ) {
		return false;
	}
	if ( a->shaderRegisters == b->shaderRegisters ) {
		return true;
	}
	if ( a->shaderRegisters == NULL || b->shaderRegisters == NULL ) {
		return false;
	}
	return memcmp( a->shaderRegisters, b->shaderRegisters, a->material->GetNumRegisters() * sizeof( float ) ) == 0;
}

static void RB_GLES3_AddCaster( const drawSurf_t *surf, bool point, const idVec3 &lightOrigin, bool faces ) {
	if ( gles3NumCasters == gles3CasterCapacity ) {
		const int capacity = Max( 512, gles3CasterCapacity * 2 );
		gles3Caster_t *casters = static_cast<gles3Caster_t *>( Mem_Alloc( capacity * sizeof( gles3Caster_t ), MA_RENDER ) );
		if ( gles3Casters != NULL ) {
			memcpy( casters, gles3Casters, gles3NumCasters * sizeof( gles3Caster_t ) );
			Mem_Free( gles3Casters );
		}
		gles3Casters = casters;
		gles3CasterCapacity = capacity;
	}
	gles3Caster_t &caster = gles3Casters[ gles3NumCasters++ ];
	caster.surf = surf;
	caster.alphaStage = RB_GLES3_CasterAlphaStage( surf );
	caster.cull = RB_GLES3_CasterCullFace( surf );
	caster.culledFaces = point ? RB_GLES3_PointCulledFaces( surf, lightOrigin ) : 0;
	const bool solid = caster.alphaStage == NULL;
	// the world's casters merged, the alpha tested ones too (a draw a material state: RB_GLES3_DrawCasters)
	// (multi draws of different geometry take the world's casters with the models', one draw for every tile and light)
	const bool mixed = faces && gles3CasterMixed && RB_GLES3_GeoPlace( surf->geo, caster.place );
	caster.world = !mixed && gles3CasterWorldMerge && RB_GLES3_WorldBase( surf->geo ) >= 0;
	caster.instanceable = !caster.world && r_gles3Instancing.GetBool() && RB_GLES3_GeometryInstanceable( surf->geo )
		&& ( solid || !caster.alphaStage->texture.hasMatrix );
	// the world's merged draws stay one per face: an instance per face of the union of their faces would run every
	// world triangle through the faces it misses as well
	caster.faceInstanced = faces && !caster.world && RB_GLES3_GeometryInstanceable( surf->geo );
	if ( point && caster.culledFaces != 0 ) {
		for ( int face = 0; face < 6; face++ ) {
			gles3ShadowStats.culledFaces += ( caster.culledFaces >> face ) & 1;
		}
	}
}

static void RB_GLES3_GatherCasters( const viewLight_t *vLight, bool localCasters, gles3CasterFilter_t filter,
		const gles3ShadowCacheEntry_t *entry, bool point ) {
	gles3NumCasters = 0;
	const idVec3 &lightOrigin = vLight->globalLightOrigin;
	const bool faces = RB_GLES3_ShadowFacesAvailable();
	const drawSurf_t *statics[2] = { vLight->globalShadowMapCasters, localCasters ? vLight->localShadowMapCasters : NULL };
	const drawSurf_t *dynamics[2] = { vLight->globalShadowMapDynamicCasters, localCasters ? vLight->localShadowMapDynamicCasters : NULL };
	for ( int list = 0; list < 2; list++ ) {
		for ( const drawSurf_t *surf = statics[list]; surf != NULL; surf = surf->nextOnLight ) {
			if ( !RB_GLES3_CasterDrawable( surf ) ) {
				continue;
			}
			if ( filter == GLES3_CASTERS_DYNAMIC && ( entry == NULL
					|| R_GLES3_SortedContains( entry->casters, entry->numCasters, RB_GLES3_CasterContent( surf ) ) ) ) {
				continue;	// in the cached depth
			}
			RB_GLES3_AddCaster( surf, point, lightOrigin, faces );
		}
		if ( filter == GLES3_CASTERS_STATIC ) {
			continue;
		}
		for ( const drawSurf_t *surf = dynamics[list]; surf != NULL; surf = surf->nextOnLight ) {
			if ( RB_GLES3_CasterDrawable( surf ) ) {
				RB_GLES3_AddCaster( surf, point, lightOrigin, faces );
			}
		}
	}
	if ( gles3NumCasters > 1 ) {
		qsort( gles3Casters, gles3NumCasters, sizeof( gles3Caster_t ), RB_GLES3_CompareCasters );
	}
	// A world caster alone in its merged run in every tile it reaches (no other of its space, culling and alpha state
	// there) gains nothing from the world merge: a draw of one surface a tile. All the frame's single caster draws were
	// those. It goes with the instanced casters of its geometry instead: one draw for every face and light it reaches.
	if ( faces && gles3CasterWorldMerge ) {
		for ( int first = 0; first < gles3NumCasters; ) {
			const gles3Caster_t &head = gles3Casters[first];
			int run = 1;
			while ( head.world && first + run < gles3NumCasters ) {
				const gles3Caster_t &next = gles3Casters[ first + run ];
				if ( !next.world || !RB_GLES3_SameCasterSpace( next.surf, head.surf ) || next.cull != head.cull || next.alphaStage != head.alphaStage
						|| ( head.alphaStage != NULL && !RB_GLES3_SameAlphaState( head.surf, next.surf ) ) ) {
					break;
				}
				run++;
			}
			if ( head.world ) {
				// the run's casters in each tile; a caster alone in every tile it reaches
				int inTile[6] = { 0, 0, 0, 0, 0, 0 };
				for ( int k = 0; k < run; k++ ) {
					for ( int tile = 0; tile < 6; tile++ ) {
						inTile[tile] += ( point ? ( gles3Casters[ first + k ].culledFaces & ( 1 << tile ) ) == 0 : tile == 0 ) ? 1 : 0;
					}
				}
				for ( int k = 0; k < run; k++ ) {
					gles3Caster_t &caster = gles3Casters[ first + k ];
					if ( gles3CasterMixed || !RB_GLES3_GeometryInstanceable( caster.surf->geo ) ) {
						continue;
					}
					bool alone = true;
					for ( int tile = 0; tile < 6 && alone; tile++ ) {
						const bool reaches = point ? ( caster.culledFaces & ( 1 << tile ) ) == 0 : tile == 0;
						alone = !reaches || inTile[tile] == 1;
					}
					caster.faceInstanced = alone;
				}
			}
			first += run;
		}
	}
	if ( gles3FaceCasterCapacity < gles3NumCasters ) {
		if ( gles3FaceCasters != NULL ) {
			Mem_Free( gles3FaceCasters );
		}
		gles3FaceCasterCapacity = Max( gles3NumCasters, Max( 512, gles3FaceCasterCapacity * 2 ) );
		gles3FaceCasters = static_cast<int *>( Mem_Alloc( gles3FaceCasterCapacity * sizeof( int ), MA_RENDER ) );
	}
}

// the alpha tested stage's state: its texture on unit 0, its matrix and test
static int RB_GLES3_SetCasterAlphaStage( const drawSurf_t *surf, const shaderStage_t *alphaStage ) {
	int variant = GLES3_VAR_ALPHA_TEST;
	if ( alphaStage->texture.hasMatrix ) {
		variant |= GLES3_VAR_TEXMATRIX;
		float matrix[16];
		RB_GetShaderTextureMatrix( surf->shaderRegisters, &alphaStage->texture, matrix );
		R_GLES3_SetMatrixRows( RP_TEXMATRIX_S, matrix, 2 );
	}
	float mode = 1.0f;
	switch ( alphaStage->alphaTestMode ) {
		case GL_GEQUAL:	mode = 2.0f; break;
		case GL_LESS:
		case GL_LEQUAL:	mode = 3.0f; break;
		default:		mode = 1.0f; break;
	}
	// r_shadowMapHashedAlpha, r_shadowMapStableAlphaHash: 0 the stage's test, 1 hashed by the pixel, 2 by the world
	const float hash = !r_shadowMapHashedAlpha.GetBool() ? 0.0f : r_shadowMapStableAlphaHash.GetBool() ? 2.0f : 1.0f;
	// draw_arb2.cpp's RB_ShadowMapSetAlphaMapSize: the hash reaches the minified texels of a static map with mips
	// only (a video frame or a render target has none)
	const textureStage_t &texture = alphaStage->texture;
	const idImage *image = texture.cinematic == NULL && texture.dynamic == DI_STATIC ? texture.image : NULL;
	const float mipped = image != NULL && image->GetFilter() == TF_DEFAULT && image->GetOpts().numLevels != 1 ? 1.0f : 0.0f;
	R_GLES3_SetParm( RP_ALPHA_TEST, surf->shaderRegisters[ alphaStage->alphaTestRegister ], mode, hash, mipped );
	GL_SelectTexture( 0 );
	alphaStage->texture.image->Bind();
	return variant;
}

// one caster: alpha tested where perforated
static void RB_GLES3_DrawCaster( const gles3Caster_t &caster, bool point ) {
	const drawSurf_t *surf = caster.surf;
	const srfTriangles_t *tri = surf->geo;
	if ( !RB_GLES3_BindDrawVerts( tri, false ) ) {
		return;
	}
	int variant = point ? GLES3_VAR_PROGRAM_B : 0;
	if ( caster.alphaStage != NULL ) {
		variant |= RB_GLES3_SetCasterAlphaStage( surf, caster.alphaStage );
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_CASTER, variant );
	if ( program == NULL ) {
		return;
	}
	R_GLES3_SetMatrixRows( RP_MODEL_X, surf->space->modelMatrix, 3 );
	RB_GLES3_SetCasterCull( caster.cull );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( tri );
	gles3ShadowStats.casterDraws++;
	gles3FrameStats.casterSingleDraws++;
}

// the gathered casters into the bound tile; point: those that reach the face; skipFaceInstanced: not those drawn as
// instances after (RB_GLES3_DrawPointCastersInstanced)
static void RB_GLES3_DrawCasters( const float worldClip[16], const idPlane *depthPlane, bool point, int face,
		bool skipFaceInstanced = false ) {
	// TRANSFORM_POSITION: the caster's model rows, then the light's clip planes
	R_GLES3_SetMatrixRows( RP_VP_X, worldClip );
	if ( depthPlane != NULL ) {
		R_GLES3_SetParm( RP_SHADOW_DEPTH_ROW, depthPlane->ToFloatPtr() );
	}
	int count = 0;
	for ( int i = 0; i < gles3NumCasters; i++ ) {
		if ( skipFaceInstanced && gles3Casters[i].faceInstanced ) {
			continue;
		}
		if ( !point || face < 0 || ( gles3Casters[i].culledFaces & ( 1 << face ) ) == 0 ) {
			gles3FaceCasters[ count++ ] = i;
		}
	}
	for ( int i = 0; i < count; ) {
		const gles3Caster_t &first = gles3Casters[ gles3FaceCasters[i] ];
		int run = 1;
		if ( first.world ) {
			// the world's casters of one space, culling and alpha state, merged
			while ( i + run < count ) {
				const gles3Caster_t &next = gles3Casters[ gles3FaceCasters[ i + run ] ];
				if ( !next.world || !RB_GLES3_SameCasterSpace( next.surf, first.surf ) || next.cull != first.cull
						|| next.alphaStage != first.alphaStage
						|| ( first.alphaStage != NULL && !RB_GLES3_SameAlphaState( first.surf, next.surf ) ) ) {
					break;
				}
				run++;
			}
			int worldVariant = point ? GLES3_VAR_PROGRAM_B : 0;
			if ( run > 1 && first.alphaStage != NULL ) {
				worldVariant |= RB_GLES3_SetCasterAlphaStage( first.surf, first.alphaStage );
			}
			gles3Program_t *program = run > 1 ? R_GLES3_Program( GLES3_PROG_SHADOW_CASTER, worldVariant ) : NULL;
			bool drawn = false;
			if ( program != NULL ) {
				if ( gles3CasterMergeCapacity < run ) {
					if ( gles3CasterMerge != NULL ) {
						Mem_Free( gles3CasterMerge );
					}
					gles3CasterMergeCapacity = Max( run, Max( 512, gles3CasterMergeCapacity * 2 ) );
					gles3CasterMerge = static_cast<const drawSurf_t **>( Mem_Alloc( gles3CasterMergeCapacity * sizeof( drawSurf_t * ), MA_RENDER ) );
				}
				for ( int k = 0; k < run; k++ ) {
					gles3CasterMerge[k] = gles3Casters[ gles3FaceCasters[ i + k ] ].surf;
				}
				R_GLES3_SetMatrixRows( RP_MODEL_X, first.surf->space->modelMatrix, 3 );
				RB_GLES3_SetCasterCull( first.cull );
				R_GLES3_UseProgram( program );
				drawn = RB_GLES3_DrawMergedWorld( gles3CasterMerge, run );
				gles3ShadowStats.casterDraws += drawn ? 1 : 0;
				gles3FrameStats.casterMergedDraws += drawn ? 1 : 0;
			}
			if ( !drawn ) {
				for ( int k = 0; k < run; k++ ) {
					RB_GLES3_DrawCaster( gles3Casters[ gles3FaceCasters[ i + k ] ], point );
				}
			}
			i += run;
			continue;
		}
		if ( first.instanceable ) {
			while ( i + run < count ) {
				const gles3Caster_t &next = gles3Casters[ gles3FaceCasters[ i + run ] ];
				if ( !next.instanceable || next.surf->geo != first.surf->geo || next.cull != first.cull
						|| next.alphaStage != first.alphaStage
						|| ( first.alphaStage != NULL && !RB_GLES3_SameAlphaState( first.surf, next.surf ) ) ) {
					break;
				}
				run++;
			}
		}
		bool drawn = false;
		if ( run > 1 && RB_GLES3_BindDrawVerts( first.surf->geo, false ) ) {
			int variant = GLES3_VAR_INSTANCED | ( point ? GLES3_VAR_PROGRAM_B : 0 );
			if ( first.alphaStage != NULL ) {
				variant |= RB_GLES3_SetCasterAlphaStage( first.surf, first.alphaStage );
			}
			gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_CASTER, variant );
			if ( program != NULL ) {
				if ( gles3CasterRowsCapacity < run ) {
					if ( gles3CasterRows != NULL ) {
						Mem_Free( gles3CasterRows );
					}
					gles3CasterRowsCapacity = Max( run, Max( 256, gles3CasterRowsCapacity * 2 ) );
					gles3CasterRows = static_cast<float *>( Mem_Alloc( gles3CasterRowsCapacity * 12 * sizeof( float ), MA_RENDER ) );
				}
				for ( int k = 0; k < run; k++ ) {
					R_GLES3_InstanceRows( gles3Casters[ gles3FaceCasters[ i + k ] ].surf->space->modelMatrix, &gles3CasterRows[ k * 12 ] );
				}
				RB_GLES3_SetCasterCull( first.cull );
				R_GLES3_UseProgram( program );
				drawn = RB_GLES3_DrawElementsInstanced( first.surf->geo, gles3CasterRows, run );
				gles3ShadowStats.casterDraws += drawn ? 1 : 0;
				gles3FrameStats.casterInstancedDraws += drawn ? 1 : 0;
			}
		}
		if ( !drawn ) {
			for ( int k = 0; k < run; k++ ) {
				RB_GLES3_DrawCaster( gles3Casters[ gles3FaceCasters[ i + k ] ], point );
			}
		}
		i += run;
	}
}

static void RB_GLES3_BeginCasterState( void ) {
	backEnd.glState.forceGlState = true;
	GL_State( GLS_DEPTHFUNC_LESS | GLS_COLORMASK | GLS_ALPHAMASK );
	glDisable( GL_STENCIL_TEST );
	glFrontFace( GL_CCW );
	gles3CasterCullApplied = -1;
	// r_shadowMapDebugMode 10: the casters without their offset
	const bool offsetOff = RB_GLES3_ShadowDebugMode() == SHADOWMAP_DEBUGMODE_CASTER_OFFSET_OFF;
	const float factor = offsetOff ? 0.0f : r_shadowMapPolygonFactor.GetFloat();
	const float units = offsetOff ? 0.0f : r_shadowMapPolygonOffset.GetFloat() / 65536.0f;		// one step of DEPTH_COMPONENT16
	R_GLES3_SetParm( RP_SHADOW_CASTER_OFFSET, factor, units, 0.0f, 0.0f );
}

// a frame atlas: nothing of an earlier frame loaded, the whole of it cleared (it is as big as the view needs)
static void RB_GLES3_BeginFramePass( int atlas ) {
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3ShadowFbo[atlas] );
	static const GLenum depth[1] = { GL_DEPTH_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, depth );
	glDisable( GL_SCISSOR_TEST );
	glDepthMask( GL_TRUE );
	glClearDepthf( 1.0f );
	glClear( GL_DEPTH_BUFFER_BIT );		// the pass' clear: nothing loaded
	glEnable( GL_SCISSOR_TEST );
	RB_GLES3_BeginCasterState();
}

static void RB_GLES3_SetTile( int x, int y, int size ) {
	glViewport( x, y, size, size );
	glScissor( x, y, size, size );
}

/*
====================
RB_GLES3_DrawCacheCopy

The cached depth of one block into the frame tile, before its dynamic casters
(the BFG port's DrawShadowCacheCopy): gl_FragDepth from a plain fetch of the
cache, its compare mode overridden by a sampler object. A tile smaller than the
block (point faces shrunk for the frame atlas, a power of two) reads every
cacheEdge / size'th texel.
====================
*/
// a depth atlas read as plain depth: the compare off, nearest (the cache copy, PCSS's blocker search on unit 15)
static GLuint RB_GLES3_ShadowRawSampler( void ) {
	if ( gles3ShadowCopySampler == 0 ) {
		glGenSamplers( 1, &gles3ShadowCopySampler );
		glSamplerParameteri( gles3ShadowCopySampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		glSamplerParameteri( gles3ShadowCopySampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		glSamplerParameteri( gles3ShadowCopySampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		glSamplerParameteri( gles3ShadowCopySampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		glSamplerParameteri( gles3ShadowCopySampler, GL_TEXTURE_COMPARE_MODE, GL_NONE );
	}
	return gles3ShadowCopySampler;
}

static void RB_GLES3_DrawCacheCopy( int cacheX, int cacheY, int cacheEdge, int frameX, int frameY, int size ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_CACHE_COPY, 0 );
	if ( program == NULL ) {
		return;
	}
	RB_GLES3_ShadowRawSampler();
	RB_GLES3_SetTile( frameX, frameY, size );
	// depth writes with the test off: the copy is the first thing in the tile
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_COLORMASK | GLS_ALPHAMASK );
	RB_GLES3_SetCasterCull( 0 );
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, gles3ShadowAtlas[GLES3_ATLAS_CACHE] );
	glBindSampler( 0, gles3ShadowCopySampler );
	const int scale = Max( 1, cacheEdge / Max( 1, size ) );
	R_GLES3_SetParm( RP_USER_0, static_cast<float>( cacheX - frameX * scale ), static_cast<float>( cacheY - frameY * scale ),
		static_cast<float>( scale ), 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	glBindSampler( 0, 0 );
	GL_State( GLS_DEPTHFUNC_LESS | GLS_COLORMASK | GLS_ALPHAMASK );
	gles3ShadowStats.cacheCopies++;
}

// a projected map's casters into the block at x, y: each cascade's rectangle of it
static void RB_GLES3_DrawProjectedTiles( int lightIndex, int x, int y, bool skipFaceInstanced = false ) {
	const gles3ShadowLight_t &light = gles3ShadowLights[lightIndex];
	const shadowMapProjectedLightState_t &state = gles3ShadowStates[lightIndex];
	for ( int cascade = 0; cascade < state.cascadeCount; cascade++ ) {
		const idVec4 &rect = state.atlasRect[cascade];
		const int tileX = x + idMath::Ftoi( rect.x * light.blockEdge );
		const int tileY = y + idMath::Ftoi( rect.y * light.blockEdge );
		const int size = idMath::Ftoi( ( rect.z - rect.x ) * light.blockEdge );
		RB_GLES3_SetTile( tileX, tileY, size );
		float worldClip[16];
		RB_GLES3_PlanesToMatrix( state.clipPlanes[cascade][0], state.clipPlanes[cascade][1],
			state.clipPlanes[cascade][3], worldClip );
		RB_GLES3_DrawCasters( worldClip, &state.clipPlanes[cascade][2], false, -1, skipFaceInstanced );
	}
}

// a point light's casters into the face at x, y
// a point light's face as the casters' clip space: its S, T and F planes through the light
static void RB_GLES3_PointFaceClip( const gles3ShadowLight_t &light, int face, float worldClip[16] ) {
	const idVec3 &origin = light.vLight->globalLightOrigin;
	const idPlane s( gles3PointFaceS[face].x, gles3PointFaceS[face].y, gles3PointFaceS[face].z, -( gles3PointFaceS[face] * origin ) );
	const idPlane t( gles3PointFaceT[face].x, gles3PointFaceT[face].y, gles3PointFaceT[face].z, -( gles3PointFaceT[face] * origin ) );
	const idPlane f( gles3PointFaceF[face].x, gles3PointFaceF[face].y, gles3PointFaceF[face].z, -( gles3PointFaceF[face] * origin ) );
	RB_GLES3_PlanesToMatrix( s, t, f, worldClip );
}

static void RB_GLES3_DrawPointFace( const gles3ShadowLight_t &light, int face, int x, int y, int size,
		bool skipFaceInstanced = false ) {
	RB_GLES3_SetTile( x, y, size );
	float worldClip[16];
	RB_GLES3_PointFaceClip( light, face, worldClip );
	RB_GLES3_DrawCasters( worldClip, NULL, true, face, skipFaceInstanced );
}

static void RB_GLES3_BeginLightCasters( const gles3ShadowLight_t &light ) {
	gles3CasterLight = light.vLight;
	gles3CasterWindingMirrored = light.point ? false		// a cube face is a camera at the light: it never mirrors
		: R_ShadowMapLightMirrorsCasterWinding( light.vLight );
	gles3CasterCullApplied = -1;
	if ( light.point ) {
		const idVec3 &origin = light.vLight->globalLightOrigin;
		R_GLES3_SetParm( RP_SHADOW_LIGHT_ORIGIN, origin.x, origin.y, origin.z, 1.0f );
		R_GLES3_SetParm( RP_SHADOW_POINT, 1.0f / light.pointFar, 0.0f, 0.0f, 0.0f );
	}
}

/*
===============================================================================

	The cache of a view

===============================================================================
*/

static uint64 RB_GLES3_ShadowMapKey( int lightIndex, int map, int edge ) {
	const gles3ShadowLight_t &light = gles3ShadowLights[lightIndex];
	const viewLight_t *vLight = light.vLight;
	const idRenderWorldLocal *world = static_cast<const idRenderWorldLocal *>( backEnd.viewDef->renderWorld );
	uint64 hash = 14695981039346656037ULL;
	hash = R_GLES3_HashValue( hash, world );
	hash = R_GLES3_HashValue( hash, world != NULL ? world->mapTimeStamp : static_cast<ID_TIME_T>( 0 ) );
	hash = R_GLES3_HashValue( hash, vLight->lightDef != NULL ? vLight->lightDef->index : -1 );
	hash = R_GLES3_HashValue( hash, map );
	hash = R_GLES3_HashValue( hash, light.maps[map].localCasters );
	hash = R_GLES3_HashValue( hash, light.point );
	hash = R_GLES3_HashValue( hash, edge );
	hash = R_GLES3_HashValue( hash, vLight->globalLightOrigin );
	hash = R_GLES3_HashValue( hash, vLight->lightRadius );
	hash = R_GLES3_Hash64( hash, vLight->lightProject, sizeof( vLight->lightProject ) );
	hash = R_GLES3_HashValue( hash, light.pointFar );
	if ( !light.point ) {
		hash = R_GLES3_HashValue( hash, R_ShadowMapProjectedStateHash( 0, gles3ShadowStates[lightIndex] ) );
		hash = R_GLES3_HashValue( hash, light.blockEdge );
	}
	hash = R_GLES3_HashValue( hash, r_shadowMapPolygonFactor.GetFloat() );
	hash = R_GLES3_HashValue( hash, r_shadowMapPolygonOffset.GetFloat() );
	hash = R_GLES3_HashValue( hash, static_cast<int>( R_ShadowMapCasterCullingMode() ) );
	return hash;
}

// why the cache did not take a light or a map (r_gles3ShowStats, r_gles3ShowShadows)
enum {
	GLES3_CACHE_SKIP_NO_CACHE,		// no cache atlas (size 0, its program missing)
	GLES3_CACHE_SKIP_MOVING,		// the light moved lately (R_ShadowMapMovingLightSkipsCache)
	GLES3_CACHE_SKIP_PARALLEL,		// a parallel light, or a cascaded projected one
	GLES3_CACHE_SKIP_NO_STATIC,		// the front end counted no static caster
	GLES3_CACHE_SKIP_NO_CONTENTS,	// a map whose casters gave no drawable content
	GLES3_CACHE_SKIP_FULL,			// no room in the cache for its entry
	GLES3_CACHE_SKIP_SHARED,		// its entry is read by another view of the frame and wants drawing again
};

// the light's map may come from the cache: it stands still, has no cascades and has static casters
static bool RB_GLES3_MapCacheable( int lightIndex ) {
	const gles3ShadowLight_t &light = gles3ShadowLights[lightIndex];
	int skip = -1;
	if ( gles3CacheSize <= 0 ) {
		skip = GLES3_CACHE_SKIP_NO_CACHE;
	} else if ( light.vLight->parallel || ( !light.point && gles3ShadowStates[lightIndex].cascadeCount != 1 ) ) {
		skip = GLES3_CACHE_SKIP_PARALLEL;
	} else if ( R_ShadowMapMovingLightSkipsCache( light.vLight, backEnd.frameCount ) ) {
		skip = GLES3_CACHE_SKIP_MOVING;
	} else if ( light.vLight->shadowMapStaticCasterCount <= 0 ) {
		skip = GLES3_CACHE_SKIP_NO_STATIC;
	}
	if ( skip >= 0 ) {
		gles3ShadowStats.cacheSkips[skip]++;
		return false;
	}
	return true;
}

/*
====================
RB_GLES3_SetPointFaces

Each point light's faces at its own size: r_shadowMapPointSize, or the tier the front end gave it
(r_shadowMapAdaptiveResolution by its size and coverage of the view, r_shadowMapAutoBudget by the memory the targets
take: ShadowMapClassification.cpp). A cached map's size is in its key: a light that changes its tier (after the tier's
hysteresis) draws its static casters once at the new size, the old entry ages out.
====================
*/
static void RB_GLES3_SetPointFaces( int cacheFaceSize ) {
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid || !light.point ) {
			continue;
		}
		const int wanted = light.vLight->shadowMapPointSize > 0 ? R_ShadowMapPointFaceSize( light.vLight, cacheFaceSize ) : cacheFaceSize;
		light.pointFace = cacheFaceSize;
		while ( light.pointFace > wanted && light.pointFace > GLES3_MIN_POINT_FACE ) {
			light.pointFace /= 2;
		}
	}
}

// r_shadowMapAutoBudget's sample: what the module's render targets take against the device's budget for them
static void RB_GLES3_PublishShadowMemory( void ) {
	if ( !r_shadowMapAutoBudget.GetBool() || backEnd.viewDef->isSubview ) {
		return;
	}
	const int budgetMB = R_RendererMemoryLimits().targetMB > 0 ? R_RendererMemoryLimits().targetMB
		: glConfig.dedicatedVideoMemoryMB > 0 ? glConfig.dedicatedVideoMemoryMB
		: R_ShadowMapPointCacheBudgetMegsFor( r_shadowMapPointCacheMegs.GetInteger(), R_GLES3_PointFaceSize() );
	R_ShadowMapPublishLiveVramSample( static_cast<double>( R_GLES3_TargetPoolBytes() ), budgetMB * 1048576.0, 0.0 );
}

/*
====================
RB_GLES3_PlanCache

Which maps of the view come from the cache, which entries are drawn again.
====================
*/
static void RB_GLES3_PlanCache( void ) {
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid || !RB_GLES3_MapCacheable( i ) ) {
			continue;
		}
		for ( int map = 0; map < light.numMaps; map++ ) {
			gles3ShadowMap_t &smap = light.maps[map];
			RB_GLES3_GatherStaticContents( light.vLight, smap.localCasters );
			if ( gles3NumStaticContents == 0 ) {
				gles3ShadowStats.cacheSkips[ GLES3_CACHE_SKIP_NO_CONTENTS ]++;
				continue;
			}
			const int edge = light.point ? light.pointFace : light.blockEdge;
			const int numBlocks = light.point ? 6 : 1;
			const uint64 key = RB_GLES3_ShadowMapKey( i, map, edge );
			gles3ShadowCacheEntry_t *entry = R_GLES3_CacheFind( key );
			bool missing = false;
			bool stale = false;
			if ( entry != NULL ) {
				// what the view casts that the entry lacks is drawn over a copy of it; what it holds that the view
				// no longer casts (moved, removed, left out) would shadow from where nothing is: drawn again
				for ( int c = 0; c < gles3NumStaticContents && !missing; c++ ) {
					missing = !R_GLES3_SortedContains( entry->casters, entry->numCasters, gles3StaticContents[c] );
				}
				for ( int c = 0; c < entry->numCasters && !stale; c++ ) {
					stale = !R_GLES3_SortedContains( gles3StaticContents, gles3NumStaticContents, entry->casters[c] );
				}
			}
			bool rebuild = entry == NULL || !R_GLES3_CacheReadable( *entry ) || stale;
			if ( !rebuild && entry->lastUsedFrame != backEnd.frameCount ) {
				entry->missingViews = missing ? entry->missingViews + 1 : 0;
				rebuild = entry->missingViews > r_gles3ShadowCacheRebuildFrames.GetInteger();
			}
			if ( rebuild && entry != NULL ) {
				if ( entry->lastUsedFrame == backEnd.frameCount ) {
					gles3ShadowStats.cacheSkips[ GLES3_CACHE_SKIP_SHARED ]++;
					continue;	// another view of this frame reads the entry: this one maps the light the uncached way
				}
				R_GLES3_CacheFreeEntry( *entry );
				entry = NULL;
			}
			if ( entry == NULL ) {
				entry = R_GLES3_CacheAlloc( key, edge, numBlocks );
				if ( entry == NULL ) {
					gles3ShadowStats.cacheSkips[ GLES3_CACHE_SKIP_FULL ]++;
					continue;
				}
				if ( entry->casterCapacity < gles3NumStaticContents ) {
					if ( entry->casters != NULL ) {
						Mem_Free( entry->casters );
					}
					entry->casterCapacity = Max( gles3NumStaticContents, Max( 64, entry->casterCapacity * 2 ) );
					entry->casters = static_cast<unsigned int *>( Mem_Alloc( entry->casterCapacity * sizeof( unsigned int ), MA_RENDER ) );
				}
				memcpy( entry->casters, gles3StaticContents, gles3NumStaticContents * sizeof( unsigned int ) );
				entry->numCasters = gles3NumStaticContents;
				missing = false;
				smap.cacheRebuild = true;
				gles3ShadowStats.cacheRebuilds++;
			}
			entry->lastUsedFrame = backEnd.frameCount;
			smap.cacheEntry = static_cast<int>( entry - gles3CacheEntries );
			const bool dynamic = RB_GLES3_MapHasDynamicCasters( light.vLight, smap.localCasters );
			smap.cacheCopy = dynamic || missing;
			gles3ShadowStats.cacheMissing += missing ? 1 : 0;
		}
	}
}

/*
===============================================================================

	The frame atlases

===============================================================================
*/

static int RB_GLES3_ComparePriority( const void *a, const void *b ) {
	const float pa = gles3ShadowLights[ *static_cast<const int *>( a ) ].priority;
	const float pb = gles3ShadowLights[ *static_cast<const int *>( b ) ].priority;
	return pa > pb ? -1 : ( pa < pb ? 1 : 0 );
}

// the maps the view draws: an uncached map, or a cached one with dynamic casters
static bool RB_GLES3_MapNeedsFrame( const gles3ShadowMap_t &smap ) {
	return smap.cacheEntry < 0 || smap.cacheCopy;
}

/*
====================
RB_GLES3_PackProjected

The projected blocks of the maps the view draws, the most important lights
first, largest blocks first within those admitted, in Morton order: the lights
left over keep their stencil volumes. Returns the frame atlas's edge.
====================
*/
static int RB_GLES3_PackProjected( void ) {
	const int rootEdge = R_GLES3_ProjectedAtlasSize();
	const long long capacity = static_cast<long long>( rootEdge ) * rootEdge;
	int order[GLES3_MAX_SHADOW_LIGHTS];
	int numOrder = 0;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		if ( gles3ShadowLights[i].valid && !gles3ShadowLights[i].point ) {
			order[ numOrder++ ] = i;
		}
	}
	qsort( order, numOrder, sizeof( int ), RB_GLES3_ComparePriority );
	// admission by priority
	long long area = 0;
	for ( int k = 0; k < numOrder; k++ ) {
		gles3ShadowLight_t &light = gles3ShadowLights[ order[k] ];
		const long long blockArea = static_cast<long long>( light.blockEdge ) * light.blockEdge;
		int frameMaps = 0;
		for ( int map = 0; map < light.numMaps; map++ ) {
			frameMaps += RB_GLES3_MapNeedsFrame( light.maps[map] ) ? 1 : 0;
		}
		if ( area + blockArea * frameMaps > capacity ) {
			R_GLES3_ShadowFallBackToStencil( light );
			continue;
		}
		area += blockArea * frameMaps;
	}
	// placement: largest first, Morton order packs blocks of falling edges without gaps
	area = 0;
	int extent = 0;
	for ( int edge = rootEdge; edge >= 1; edge >>= 1 ) {
		for ( int k = 0; k < numOrder; k++ ) {
			gles3ShadowLight_t &light = gles3ShadowLights[ order[k] ];
			if ( !light.valid || light.blockEdge != edge ) {
				continue;
			}
			for ( int map = 0; map < light.numMaps; map++ ) {
				gles3ShadowMap_t &smap = light.maps[map];
				if ( !RB_GLES3_MapNeedsFrame( smap ) ) {
					continue;
				}
				R_GLES3_MortonPlace( area, edge, smap.frameX[0], smap.frameY[0] );
				area += static_cast<long long>( edge ) * edge;
				smap.inFrame = true;
				extent = Max( extent, Max( smap.frameX[0], smap.frameY[0] ) + edge );
			}
		}
	}
	return R_GLES3_FrameAtlasEdge( extent );
}

/*
====================
RB_GLES3_PackPoint

The point faces of the maps the view draws, at their light's size
(r_shadowMapPointSize, or its adaptive tier) while they all fit the largest
atlas. When they do not, the least important light's faces
are halved first, then the next one's, and a light's shrink again only once
every other light's are as small: the lights that fill the screen keep their
texels. Halving every face at once (one size for all) dropped the thin shadows
of every light whenever one more light was in view, against the same light
drawn from the cache at full size. Below the smallest face the least important
lights fall back to stencil shadows. The faces go into Morton order of falling
edges (no gaps), in the smallest square that holds them; each map keeps its
faces' edge (frameFaceSize). A cached map whose faces had to shrink still
copies its entry (RB_GLES3_DrawCacheCopy reads every n-th texel). Returns the
frame atlas's edge.
====================
*/
static int RB_GLES3_PackPoint( void ) {
	int order[GLES3_MAX_SHADOW_LIGHTS];
	int frameMaps[GLES3_MAX_SHADOW_LIGHTS];
	int faceSize[GLES3_MAX_SHADOW_LIGHTS];
	int numOrder = 0;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid || !light.point ) {
			continue;
		}
		for ( int map = 0; map < light.numMaps; map++ ) {
			if ( RB_GLES3_MapNeedsFrame( light.maps[map] ) ) {
				order[ numOrder++ ] = i;
				break;
			}
		}
	}
	if ( numOrder == 0 ) {
		return 0;
	}
	qsort( order, numOrder, sizeof( int ), RB_GLES3_ComparePriority );
	const int limit = R_GLES3_PointAtlasLimit();
	const long long capacity = static_cast<long long>( limit ) * limit;
	int full = 1;
	long long area = 0;
	for ( int k = 0; k < numOrder; k++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[ order[k] ];
		frameMaps[k] = 0;
		for ( int map = 0; map < light.numMaps; map++ ) {
			frameMaps[k] += RB_GLES3_MapNeedsFrame( light.maps[map] ) ? 1 : 0;
		}
		faceSize[k] = Min( light.pointFace, limit );
		full = Max( full, faceSize[k] );
		area += 6LL * frameMaps[k] * faceSize[k] * faceSize[k];
	}
	int numKept = numOrder;
	while ( area > capacity && numKept > 0 ) {
		// the largest faces left, the least important light's of them
		int pick = -1;
		for ( int k = numKept - 1; k >= 0; k-- ) {
			if ( faceSize[k] > GLES3_MIN_POINT_FACE && ( pick < 0 || faceSize[k] > faceSize[pick] ) ) {
				pick = k;
			}
		}
		if ( pick < 0 ) {
			// every face as small as it gets: the least important light on stencil shadows
			numKept--;
			area -= 6LL * frameMaps[numKept] * faceSize[numKept] * faceSize[numKept];
			R_GLES3_ShadowFallBackToStencil( gles3ShadowLights[ order[numKept] ] );
			continue;
		}
		const long long edge = faceSize[pick];
		area -= 6LL * frameMaps[pick] * ( edge * edge - ( edge / 2 ) * ( edge / 2 ) );
		faceSize[pick] /= 2;
	}
	// placement: largest first, the most important first among the same edge
	area = 0;
	int extent = 0;
	for ( int edge = full; edge >= 1; edge >>= 1 ) {
		for ( int k = 0; k < numKept; k++ ) {
			if ( faceSize[k] != edge ) {
				continue;
			}
			gles3ShadowLight_t &light = gles3ShadowLights[ order[k] ];
			for ( int map = 0; map < light.numMaps; map++ ) {
				gles3ShadowMap_t &smap = light.maps[map];
				if ( !RB_GLES3_MapNeedsFrame( smap ) ) {
					continue;
				}
				for ( int face = 0; face < 6; face++ ) {
					R_GLES3_MortonPlace( area, edge, smap.frameX[face], smap.frameY[face] );
					area += static_cast<long long>( edge ) * edge;
					extent = Max( extent, Max( smap.frameX[face], smap.frameY[face] ) + edge );
				}
				smap.frameFaceSize = edge;
				smap.inFrame = true;
			}
		}
	}
	return R_GLES3_FrameAtlasEdge( extent );
}

/*
====================
RB_GLES3_MergePointFaces

The point faces RB_GLES3_PackPoint placed, moved into the projected atlas where that stores no more texels than the
two atlases did: every projected block and point face placed again in one Morton order of falling edges (no gaps),
taken when the square that holds them is no bigger than both atlases' squares together and no bigger than the
projected atlas may be. Then the frame's maps draw in one pass, not two (the receivers read one square atlas: two in
one square of their summed size or less, never a larger one). Returns whether it moved them; projectedEdge becomes
the merged atlas's edge.
====================
*/
struct gles3MergedBlock_t {
	gles3ShadowMap_t *	smap;
	int					index;		// the projected block (0) or the point face
	int					edge;
	int					x;
	int					y;
};

static bool RB_GLES3_MergePointFaces( int &projectedEdge, int pointEdge ) {
	if ( projectedEdge <= 0 || pointEdge <= 0 ) {
		return false;
	}
	static gles3MergedBlock_t blocks[ GLES3_MAX_SHADOW_LIGHTS * 2 * 6 ];
	int numBlocks = 0;
	const int rootEdge = R_GLES3_ProjectedAtlasSize();
	// faces bigger than the projected atlas may be stay in their own
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[i];
		for ( int map = 0; light.valid && light.point && map < light.numMaps; map++ ) {
			if ( light.maps[map].inFrame && light.maps[map].frameFaceSize > rootEdge ) {
				return false;
			}
		}
	}
	for ( int edge = rootEdge; edge >= 1; edge >>= 1 ) {
		// the projected blocks of this edge, then the point faces when they are this big: falling edges throughout
		for ( int i = 0; i < gles3NumShadowLights; i++ ) {
			gles3ShadowLight_t &light = gles3ShadowLights[i];
			if ( !light.valid || light.point || light.blockEdge != edge ) {
				continue;
			}
			for ( int map = 0; map < light.numMaps; map++ ) {
				if ( light.maps[map].inFrame ) {
					blocks[ numBlocks++ ] = { &light.maps[map], 0, edge, 0, 0 };
				}
			}
		}
		for ( int i = 0; i < gles3NumShadowLights; i++ ) {
			gles3ShadowLight_t &light = gles3ShadowLights[i];
			if ( !light.valid || !light.point ) {
				continue;
			}
			for ( int map = 0; map < light.numMaps; map++ ) {
				if ( !light.maps[map].inFrame || light.maps[map].frameFaceSize != edge ) {
					continue;
				}
				for ( int face = 0; face < 6; face++ ) {
					blocks[ numBlocks++ ] = { &light.maps[map], face, edge, 0, 0 };
				}
			}
		}
	}
	long long area = 0;
	int extent = 0;
	for ( int k = 0; k < numBlocks; k++ ) {
		R_GLES3_MortonPlace( area, blocks[k].edge, blocks[k].x, blocks[k].y );
		area += static_cast<long long>( blocks[k].edge ) * blocks[k].edge;
		extent = Max( extent, Max( blocks[k].x, blocks[k].y ) + blocks[k].edge );
	}
	const int merged = R_GLES3_FrameAtlasEdge( extent );
	const long long separate = static_cast<long long>( projectedEdge ) * projectedEdge + static_cast<long long>( pointEdge ) * pointEdge;
	if ( merged <= 0 || merged > rootEdge || static_cast<long long>( merged ) * merged > separate ) {
		return false;
	}
	for ( int k = 0; k < numBlocks; k++ ) {
		blocks[k].smap->frameX[ blocks[k].index ] = blocks[k].x;
		blocks[k].smap->frameY[ blocks[k].index ] = blocks[k].y;
	}
	projectedEdge = merged;
	return true;
}

/*
===============================================================================

	The pass

===============================================================================
*/

/*
====================
RB_GLES3_DrawInstancedCasters

The shadow casters of a pass that can be drawn as instances (all but the merged world's and the geometry outside the
vertex cache), every caster of one geometry, alpha state and culling in one draw, whatever map and light it is in: an
instance a caster, light and tile it reaches (a point light's face, a projected light's cascade). The tiles a map's
casters go into are a tile set (RB_GLES3_AddTileSet: the frame atlas', or the cache rebuild scratch's); its casters
are gathered as the map is drawn (RB_GLES3_CollectInstancedCasters) and drawn when the pass or batch ends. The shadow
caster program's SHADOW_FACES variant reads the light and tile from the instance, maps the tile's clip space into it
and clips it to the tile (gl_ClipDistance). A character in reach of five lights was five draws a face before, the same
props of a room under several lights as many draws as lights (ANGLE's per draw cost on the render thread).

Where multi draws take different geometry (gles3CasterMixed, gles3_GeometryPool.cpp) every caster of one culling and
alpha state goes into one draw, the world's with the models': a solid caster's material plays no part in its depth. A
command a geometry, its instances the tiles it reaches: no tile gets a triangle its own draw would not have given it.
====================
*/
struct gles3CasterTileSet_t {
	short	light;
	int		mask;		// its tiles: a point light's faces, a projected light's cascades
	int		x[6];
	int		y[6];
	int		size[6];
};

struct gles3InstancedCasterRef_t {
	const drawSurf_t *		surf;
	const shaderStage_t *	alphaStage;
	int						cull;
	int						tiles;		// the tiles of its set it reaches
	short					set;
	bool					point;
	gles3GeoPlace_t			place;		// gles3CasterMixed
};

static gles3CasterTileSet_t		gles3TileSets[ GLES3_MAX_SHADOW_LIGHTS * 2 ];
static int						gles3NumTileSets = 0;
// grown, never freed: nothing here may run a destructor at exit()
static gles3InstancedCasterRef_t *	gles3InstancedRefs = NULL;
static int						gles3NumInstancedRefs = 0;
static int						gles3InstancedRefCapacity = 0;
static float *					gles3CasterInstances = NULL;
static int						gles3CasterInstanceCapacity = 0;		// in floats
static const int				GLES3_POINT_INSTANCE_VEC4S = 6;		// the model rows, light, tile, face
static const int				GLES3_PROJECTED_INSTANCE_VEC4S = 8;	// the model rows, clip planes x y w, depth plane, tile

// a new tile set of the light's, without tiles yet: -1 when the pass has as many as it holds
static int RB_GLES3_AddTileSet( int light ) {
	if ( gles3NumTileSets >= static_cast<int>( sizeof( gles3TileSets ) / sizeof( gles3TileSets[0] ) ) ) {
		return -1;
	}
	gles3CasterTileSet_t &set = gles3TileSets[ gles3NumTileSets ];
	set.light = static_cast<short>( light );
	set.mask = 0;
	return gles3NumTileSets++;
}

static void RB_GLES3_SetTileOfSet( int set, int tile, int x, int y, int size ) {
	gles3CasterTileSet_t &tiles = gles3TileSets[set];
	tiles.mask |= 1 << tile;
	tiles.x[tile] = x;
	tiles.y[tile] = y;
	tiles.size[tile] = size;
}

// a projected light's cascade in its block at x, y (RB_GLES3_DrawProjectedTiles' tile)
static void RB_GLES3_ProjectedTile( int lightIndex, int cascade, int x, int y, int &tileX, int &tileY, int &size ) {
	const gles3ShadowLight_t &light = gles3ShadowLights[lightIndex];
	const idVec4 &rect = gles3ShadowStates[lightIndex].atlasRect[cascade];
	tileX = x + idMath::Ftoi( rect.x * light.blockEdge );
	tileY = y + idMath::Ftoi( rect.y * light.blockEdge );
	size = idMath::Ftoi( ( rect.z - rect.x ) * light.blockEdge );
}

// the gathered casters of the set's map that can be drawn as instances
static void RB_GLES3_CollectInstancedCasters( int set ) {
	if ( set < 0 ) {
		return;
	}
	const gles3CasterTileSet_t &tiles = gles3TileSets[set];
	const bool point = gles3ShadowLights[ tiles.light ].point;
	for ( int i = 0; i < gles3NumCasters; i++ ) {
		const gles3Caster_t &caster = gles3Casters[i];
		const int reach = ( point ? ~caster.culledFaces : 63 ) & tiles.mask;
		if ( !caster.faceInstanced || reach == 0 ) {
			continue;
		}
		if ( gles3NumInstancedRefs == gles3InstancedRefCapacity ) {
			const int capacity = Max( 512, gles3InstancedRefCapacity * 2 );
			gles3InstancedCasterRef_t *refs = static_cast<gles3InstancedCasterRef_t *>( Mem_Alloc( capacity * sizeof( gles3InstancedCasterRef_t ), MA_RENDER ) );
			if ( gles3InstancedRefs != NULL ) {
				memcpy( refs, gles3InstancedRefs, gles3NumInstancedRefs * sizeof( gles3InstancedCasterRef_t ) );
				Mem_Free( gles3InstancedRefs );
			}
			gles3InstancedRefs = refs;
			gles3InstancedRefCapacity = capacity;
		}
		gles3InstancedCasterRef_t &ref = gles3InstancedRefs[ gles3NumInstancedRefs++ ];
		ref.surf = caster.surf;
		ref.alphaStage = caster.alphaStage;
		ref.cull = caster.cull;
		ref.tiles = reach;
		ref.set = static_cast<short>( set );
		ref.point = point;
		ref.place = caster.place;
	}
}

// what the casters of one multi draw share
static int RB_GLES3_MixedCasterKey( const gles3InstancedCasterRef_t &a, const gles3InstancedCasterRef_t &b ) {
	if ( a.point != b.point ) {
		return a.point ? 1 : -1;
	}
	if ( a.alphaStage != b.alphaStage ) {
		return reinterpret_cast<uintptr_t>( a.alphaStage ) < reinterpret_cast<uintptr_t>( b.alphaStage ) ? -1 : 1;
	}
	if ( a.cull != b.cull ) {
		return a.cull - b.cull;
	}
	if ( a.alphaStage != NULL && a.surf->shaderRegisters != b.surf->shaderRegisters ) {
		if ( a.surf->material != b.surf->material ) {
			return reinterpret_cast<uintptr_t>( a.surf->material ) < reinterpret_cast<uintptr_t>( b.surf->material ) ? -1 : 1;
		}
		if ( a.surf->shaderRegisters == NULL || b.surf->shaderRegisters == NULL ) {
			return a.surf->shaderRegisters == NULL ? -1 : 1;
		}
		const int c = memcmp( a.surf->shaderRegisters, b.surf->shaderRegisters, a.surf->material->GetNumRegisters() * sizeof( float ) );
		if ( c != 0 ) {
			return c;
		}
	}
	return R_GLES3_ComparePlaceBuffers( a.place, b.place );
}

static int RB_GLES3_CompareMixedCasters( const void *x, const void *y ) {
	const gles3InstancedCasterRef_t &a = *static_cast<const gles3InstancedCasterRef_t *>( x );
	const gles3InstancedCasterRef_t &b = *static_cast<const gles3InstancedCasterRef_t *>( y );
	int c = RB_GLES3_MixedCasterKey( a, b );
	if ( c == 0 ) {
		c = R_GLES3_ComparePlaces( a.place, b.place );
	}
	if ( c == 0 ) {
		c = a.surf->geo->numIndexes - b.surf->geo->numIndexes;
	}
	// (the set keeps the order of a run steady from frame to frame)
	return c != 0 ? c : a.set - b.set;
}

static int RB_GLES3_CompareInstancedRefs( const void *a, const void *b ) {
	const gles3InstancedCasterRef_t *ra = static_cast<const gles3InstancedCasterRef_t *>( a );
	const gles3InstancedCasterRef_t *rb = static_cast<const gles3InstancedCasterRef_t *>( b );
	if ( ra->point != rb->point ) {
		return ra->point ? 1 : -1;
	}
	if ( ra->surf->geo != rb->surf->geo ) {
		return reinterpret_cast<uintptr_t>( ra->surf->geo ) < reinterpret_cast<uintptr_t>( rb->surf->geo ) ? -1 : 1;
	}
	if ( ra->alphaStage != rb->alphaStage ) {
		return reinterpret_cast<uintptr_t>( ra->alphaStage ) < reinterpret_cast<uintptr_t>( rb->alphaStage ) ? -1 : 1;
	}
	if ( ra->cull != rb->cull ) {
		return ra->cull - rb->cull;
	}
	if ( ra->surf->shaderRegisters != rb->surf->shaderRegisters ) {
		return reinterpret_cast<uintptr_t>( ra->surf->shaderRegisters ) < reinterpret_cast<uintptr_t>( rb->surf->shaderRegisters ) ? -1 : 1;
	}
	// the set keeps the order of a run steady from frame to frame
	return ra->set - rb->set;
}

// a caster into one tile, as RB_GLES3_DrawPointFace / RB_GLES3_DrawProjectedTiles draw it (a run the stream refused)
static void RB_GLES3_DrawCasterInTile( const gles3InstancedCasterRef_t &ref, int tile ) {
	const gles3CasterTileSet_t &tiles = gles3TileSets[ ref.set ];
	const gles3ShadowLight_t &light = gles3ShadowLights[ tiles.light ];
	gles3Caster_t caster;
	memset( &caster, 0, sizeof( caster ) );
	caster.surf = ref.surf;
	caster.alphaStage = ref.alphaStage;
	caster.cull = ref.cull;
	float worldClip[16];
	RB_GLES3_SetTile( tiles.x[tile], tiles.y[tile], tiles.size[tile] );
	if ( ref.point ) {
		RB_GLES3_PointFaceClip( light, tile, worldClip );
	} else {
		const shadowMapProjectedLightState_t &state = gles3ShadowStates[ tiles.light ];
		RB_GLES3_PlanesToMatrix( state.clipPlanes[tile][0], state.clipPlanes[tile][1], state.clipPlanes[tile][3], worldClip );
		R_GLES3_SetParm( RP_SHADOW_DEPTH_ROW, state.clipPlanes[tile][2].ToFloatPtr() );
	}
	R_GLES3_SetMatrixRows( RP_VP_X, worldClip );
	RB_GLES3_DrawCaster( caster, ref.point );
}

static int RB_GLES3_CasterTiles( const gles3InstancedCasterRef_t &ref ) {
	int tiles = 0;
	for ( int t = 0; t < 6; t++ ) {
		tiles += ( ref.tiles >> t ) & 1;
	}
	return tiles;
}

// the caster's instances, one for every tile it reaches, in a target the scales take to clip space; past the last one
static float *RB_GLES3_CasterInstances( const gles3InstancedCasterRef_t &ref, int width, int height, float *out ) {
	const float toClipX = 2.0f / static_cast<float>( width );
	const float toClipY = 2.0f / static_cast<float>( height );
	const gles3CasterTileSet_t &tiles = gles3TileSets[ ref.set ];
	const gles3ShadowLight_t &light = gles3ShadowLights[ tiles.light ];
	const int vec4s = ref.point ? GLES3_POINT_INSTANCE_VEC4S : GLES3_PROJECTED_INSTANCE_VEC4S;
	float rows[12];
	R_GLES3_InstanceRows( ref.surf->space->modelMatrix, rows );
	for ( int t = 0; t < 6; t++ ) {
		if ( ( ref.tiles & ( 1 << t ) ) == 0 ) {
			continue;
		}
		memcpy( out, rows, sizeof( rows ) );
		float *extra = out + 12;
		if ( ref.point ) {
			const idVec3 &origin = light.vLight->globalLightOrigin;
			extra[0] = origin.x;
			extra[1] = origin.y;
			extra[2] = origin.z;
			extra[3] = 1.0f / light.pointFar;
			extra += 4;
		} else {
			const idPlane *planes = gles3ShadowStates[ tiles.light ].clipPlanes[t];
			memcpy( extra + 0, planes[0].ToFloatPtr(), 4 * sizeof( float ) );
			memcpy( extra + 4, planes[1].ToFloatPtr(), 4 * sizeof( float ) );
			memcpy( extra + 8, planes[3].ToFloatPtr(), 4 * sizeof( float ) );
			memcpy( extra + 12, planes[2].ToFloatPtr(), 4 * sizeof( float ) );
			extra += 16;
		}
		extra[0] = tiles.size[t] * toClipX * 0.5f;
		extra[1] = tiles.size[t] * toClipY * 0.5f;
		extra[2] = ( tiles.x[t] * 2.0f + tiles.size[t] ) / width - 1.0f;
		extra[3] = ( tiles.y[t] * 2.0f + tiles.size[t] ) / height - 1.0f;
		if ( ref.point ) {
			extra[4] = static_cast<float>( t );
			extra[5] = extra[6] = extra[7] = 0.0f;
		}
		out += vec4s * 4;
	}
	return out;
}

// the collected casters into the bound target, width x height; the sets and refs start over
static void RB_GLES3_DrawInstancedCasters( int width, int height ) {
	const int count = gles3NumInstancedRefs;
	gles3NumInstancedRefs = 0;
	gles3NumTileSets = 0;
	if ( count == 0 || width <= 0 || height <= 0 ) {
		return;
	}
	if ( count > 1 ) {
		qsort( gles3InstancedRefs, count, sizeof( gles3InstancedCasterRef_t ), gles3CasterMixed ? RB_GLES3_CompareMixedCasters : RB_GLES3_CompareInstancedRefs );
	}
	glViewport( 0, 0, width, height );
	glScissor( 0, 0, width, height );
	for ( int c = 0; c < 4; c++ ) {
		glEnable( GL_CLIP_DISTANCE0_EXT + c );
	}
	gles3CasterCullApplied = -1;
	for ( int i = 0; i < count; ) {
		const gles3InstancedCasterRef_t &first = gles3InstancedRefs[i];
		int run = 1;
		while ( i + run < count ) {
			const gles3InstancedCasterRef_t &next = gles3InstancedRefs[ i + run ];
			if ( gles3CasterMixed ) {
				if ( RB_GLES3_MixedCasterKey( first, next ) != 0 ) {
					break;
				}
				run++;
				continue;
			}
			if ( next.point != first.point || next.surf->geo != first.surf->geo || next.alphaStage != first.alphaStage
					|| next.cull != first.cull || ( first.alphaStage != NULL && !RB_GLES3_SameAlphaState( first.surf, next.surf ) ) ) {
				break;
			}
			run++;
		}
		const int vec4s = first.point ? GLES3_POINT_INSTANCE_VEC4S : GLES3_PROJECTED_INSTANCE_VEC4S;
		int instances = 0;
		if ( gles3CasterMixed ) {
			RB_GLES3_BeginBatch( first.place, vec4s );
			for ( int k = 0; k < run; ) {
				const gles3InstancedCasterRef_t &head = gles3InstancedRefs[ i + k ];
				int same = 0;
				do {
					const gles3InstancedCasterRef_t &ref = gles3InstancedRefs[ i + k + same ];
					RB_GLES3_CasterInstances( ref, width, height, RB_GLES3_BatchInstances( RB_GLES3_CasterTiles( ref ) ) );
					same++;
				} while ( k + same < run && R_GLES3_SameTriangles( head.surf->geo, head.place,
					gles3InstancedRefs[ i + k + same ].surf->geo, gles3InstancedRefs[ i + k + same ].place ) );
				RB_GLES3_BatchCommand( head.surf->geo, head.place );
				k += same;
			}
		} else {
			for ( int k = 0; k < run; k++ ) {
				instances += RB_GLES3_CasterTiles( gles3InstancedRefs[ i + k ] );
			}
			if ( gles3CasterInstanceCapacity < instances * vec4s * 4 ) {
				if ( gles3CasterInstances != NULL ) {
					Mem_Free( gles3CasterInstances );
				}
				gles3CasterInstanceCapacity = Max( instances * vec4s * 4, Max( 8192, gles3CasterInstanceCapacity * 2 ) );
				gles3CasterInstances = static_cast<float *>( Mem_Alloc( gles3CasterInstanceCapacity * sizeof( float ), MA_RENDER ) );
			}
			float *out = gles3CasterInstances;
			for ( int k = 0; k < run; k++ ) {
				out = RB_GLES3_CasterInstances( gles3InstancedRefs[ i + k ], width, height, out );
			}
		}
		bool drawn = false;
		if ( gles3CasterMixed || RB_GLES3_BindDrawVerts( first.surf->geo, false ) ) {
			int variant = GLES3_VAR_INSTANCED | GLES3_VAR_SHADOW_FACES | ( first.point ? GLES3_VAR_PROGRAM_B : 0 );
			if ( first.alphaStage != NULL ) {
				variant |= RB_GLES3_SetCasterAlphaStage( first.surf, first.alphaStage );
			}
			gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_CASTER, variant );
			if ( program != NULL ) {
				RB_GLES3_SetCasterCull( first.cull );
				R_GLES3_UseProgram( program );
				if ( gles3CasterMixed ) {
					RB_GLES3_EndBatch();
					drawn = true;
				} else {
					drawn = RB_GLES3_DrawElementsInstanced( first.surf->geo, gles3CasterInstances, instances, -1, vec4s );
				}
				gles3ShadowStats.casterDraws += drawn ? 1 : 0;
				gles3FrameStats.casterInstancedDraws += drawn ? 1 : 0;
			}
		}
		if ( !drawn ) {
			// tile by tile: programs that write no clip distance draw unclipped
			for ( int c = 0; c < 4; c++ ) {
				glDisable( GL_CLIP_DISTANCE0_EXT + c );
			}
			for ( int k = 0; k < run; k++ ) {
				const gles3InstancedCasterRef_t &ref = gles3InstancedRefs[ i + k ];
				RB_GLES3_BeginLightCasters( gles3ShadowLights[ gles3TileSets[ ref.set ].light ] );
				for ( int t = 0; t < 6; t++ ) {
					if ( ref.tiles & ( 1 << t ) ) {
						RB_GLES3_DrawCasterInTile( ref, t );
					}
				}
			}
			glViewport( 0, 0, width, height );
			glScissor( 0, 0, width, height );
			for ( int c = 0; c < 4; c++ ) {
				glEnable( GL_CLIP_DISTANCE0_EXT + c );
			}
			gles3CasterCullApplied = -1;
		}
		i += run;
	}
	for ( int c = 0; c < 4; c++ ) {
		glDisable( GL_CLIP_DISTANCE0_EXT + c );
	}
}

// RB_GLES3_DrawCacheRebuilds' fallback when its scratch cannot be made: the blocks drawn in the cache itself, each
// cleared first; the other entries stay, so that pass loads the whole cache and stores it back
static void RB_GLES3_DrawCacheRebuildsInPlace( void ) {
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3ShadowFbo[GLES3_ATLAS_CACHE] );
	RB_GLES3_BeginCasterState();
	glEnable( GL_SCISSOR_TEST );
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid ) {
			continue;
		}
		RB_GLES3_BeginLightCasters( light );
		for ( int map = 0; map < light.numMaps; map++ ) {
			const gles3ShadowMap_t &smap = light.maps[map];
			if ( !smap.cacheRebuild || smap.cacheEntry < 0 ) {
				continue;
			}
			gles3ShadowCacheEntry_t &entry = gles3CacheEntries[ smap.cacheEntry ];
			RB_GLES3_GatherCasters( light.vLight, smap.localCasters, GLES3_CASTERS_STATIC, NULL, light.point );
			for ( int block = 0; block < entry.numBlocks; block++ ) {
				// the whole block, depth writes on for the clear
				RB_GLES3_SetTile( entry.blockX[block], entry.blockY[block], entry.edge );
				glDepthMask( GL_TRUE );
				glClear( GL_DEPTH_BUFFER_BIT );
				backEnd.glState.forceGlState = true;
				GL_State( GLS_DEPTHFUNC_LESS | GLS_COLORMASK | GLS_ALPHAMASK );
				if ( light.point ) {
					RB_GLES3_DrawPointFace( light, block, entry.blockX[block], entry.blockY[block], entry.edge );
				} else {
					RB_GLES3_DrawProjectedTiles( i, entry.blockX[block], entry.blockY[block] );
				}
			}
			entry.drawn = true;
		}
	}
}

// a rebuilt cache block: its light, map and face, and its place in the scratch
struct gles3RebuildBlock_t {
	short	light;
	short	map;
	short	block;
	int		edge;
	int		x;
	int		y;
};
static gles3RebuildBlock_t	gles3RebuildBlocks[ GLES3_MAX_SHADOW_LIGHTS * 2 * 6 ];

/*
====================
RB_GLES3_DrawCacheRebuilds

The cache entries drawn again this view. Their static casters go into a scratch depth target only as big as the
rebuilt blocks, cleared at its pass' start (nothing loaded), and each block is then copied into its place in the
cache (ES 3.2's glCopyImageSubData, depth to depth): the cache is written where it changed and never read back. Drawn
in the cache itself, scissored to the blocks, the pass loaded the whole cache from memory and stored it back (with
r_gles3ShadowCacheSize 4096, 32 MB each way) on every view that rebuilt an entry.
====================
*/
static void RB_GLES3_DrawCacheRebuilds( void ) {
	int count = 0;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid ) {
			continue;
		}
		for ( int map = 0; map < light.numMaps; map++ ) {
			const gles3ShadowMap_t &smap = light.maps[map];
			if ( !smap.cacheRebuild || smap.cacheEntry < 0 ) {
				continue;
			}
			const gles3ShadowCacheEntry_t &entry = gles3CacheEntries[ smap.cacheEntry ];
			for ( int block = 0; block < entry.numBlocks; block++ ) {
				gles3RebuildBlock_t &rebuilt = gles3RebuildBlocks[ count++ ];
				rebuilt.light = static_cast<short>( i );
				rebuilt.map = static_cast<short>( map );
				rebuilt.block = static_cast<short>( block );
				rebuilt.edge = entry.edge;
			}
		}
	}
	const int cacheSize = gles3ShadowAtlasSize[GLES3_ATLAS_CACHE];
	const GLuint cacheTexture = gles3ShadowAtlas[GLES3_ATLAS_CACHE];
	if ( count == 0 || cacheSize <= 0 || cacheTexture == 0 ) {
		return;
	}
	if ( gles3CacheScratchFbo == 0 ) {
		glGenFramebuffers( 1, &gles3CacheScratchFbo );
	}
	for ( int first = 0; first < count; ) {
		// the batch: the blocks in order, packed in rows across a width about the square root of their area
		int maxEdge = 0;
		int64 area = 0;
		for ( int k = first; k < count; k++ ) {
			maxEdge = Max( maxEdge, gles3RebuildBlocks[k].edge );
			area += static_cast<int64>( gles3RebuildBlocks[k].edge ) * gles3RebuildBlocks[k].edge;
		}
		int width = Min( maxEdge, cacheSize );
		while ( static_cast<int64>( width ) * width < area && width < cacheSize ) {
			width *= 2;
		}
		int x = 0;
		int y = 0;
		int rowHeight = 0;
		int usedHeight = 0;
		int last = first;
		for ( ; last < count; last++ ) {
			gles3RebuildBlock_t &rebuilt = gles3RebuildBlocks[last];
			if ( x + rebuilt.edge > width ) {
				y += rowHeight;
				x = 0;
				rowHeight = 0;
			}
			if ( y + rebuilt.edge > cacheSize || rebuilt.edge > width ) {
				break;
			}
			rebuilt.x = x;
			rebuilt.y = y;
			x += rebuilt.edge;
			rowHeight = Max( rowHeight, rebuilt.edge );
			usedHeight = Max( usedHeight, y + rebuilt.edge );
		}
		if ( last == first ) {
			RB_GLES3_DrawCacheRebuildsInPlace();
			return;
		}
		int height = 1;
		while ( height < usedHeight ) {
			height *= 2;
		}
		const gles3TargetDesc_t desc = { false, width, height, GL_DEPTH_COMPONENT16, 0, false, false };
		const GLuint scratch = R_GLES3_AcquireTarget( desc, "shadow cache scratch" );
		if ( scratch == 0 ) {
			RB_GLES3_DrawCacheRebuildsInPlace();
			return;
		}
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3CacheScratchFbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, scratch, 0 );
		static const GLenum none[1] = { GL_NONE };
		glDrawBuffers( 1, none );
		glReadBuffer( GL_NONE );
		if ( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0 );
			R_GLES3_ReleaseTarget( scratch, false );
			RB_GLES3_DrawCacheRebuildsInPlace();
			return;
		}
		// the pass' clear: nothing loaded
		static const GLenum depth[1] = { GL_DEPTH_ATTACHMENT };
		glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, depth );
		glDisable( GL_SCISSOR_TEST );
		glDepthMask( GL_TRUE );
		glClearDepthf( 1.0f );
		glClear( GL_DEPTH_BUFFER_BIT );
		glEnable( GL_SCISSOR_TEST );
		RB_GLES3_BeginCasterState();
		int lightDrawn = -1;
		int mapDrawn = -1;
		// the casters that can be drawn as instances: a tile set a map of the batch, all of them in one draw a
		// geometry once the batch is drawn (RB_GLES3_DrawInstancedCasters)
		const bool instancing = RB_GLES3_ShadowFacesAvailable();
		int set = -1;
		for ( int k = first; k < last; k++ ) {
			const gles3RebuildBlock_t &rebuilt = gles3RebuildBlocks[k];
			const gles3ShadowLight_t &light = gles3ShadowLights[ rebuilt.light ];
			if ( rebuilt.light != lightDrawn ) {
				RB_GLES3_BeginLightCasters( light );
				lightDrawn = rebuilt.light;
				mapDrawn = -1;
			}
			if ( rebuilt.map != mapDrawn ) {
				RB_GLES3_CollectInstancedCasters( set );	// the map before's, while its casters are the gathered ones
				RB_GLES3_GatherCasters( light.vLight, light.maps[ rebuilt.map ].localCasters, GLES3_CASTERS_STATIC, NULL, light.point );
				mapDrawn = rebuilt.map;
				set = instancing ? RB_GLES3_AddTileSet( rebuilt.light ) : -1;
			}
			backEnd.glState.forceGlState = true;
			GL_State( GLS_DEPTHFUNC_LESS | GLS_COLORMASK | GLS_ALPHAMASK );
			if ( light.point ) {
				RB_GLES3_DrawPointFace( light, rebuilt.block, rebuilt.x, rebuilt.y, rebuilt.edge, set >= 0 );
				if ( set >= 0 ) {
					RB_GLES3_SetTileOfSet( set, rebuilt.block, rebuilt.x, rebuilt.y, rebuilt.edge );
				}
			} else {
				RB_GLES3_DrawProjectedTiles( rebuilt.light, rebuilt.x, rebuilt.y, set >= 0 );
				for ( int cascade = 0; set >= 0 && cascade < gles3ShadowStates[ rebuilt.light ].cascadeCount && cascade < 6; cascade++ ) {
					int tileX, tileY, size;
					RB_GLES3_ProjectedTile( rebuilt.light, cascade, rebuilt.x, rebuilt.y, tileX, tileY, size );
					RB_GLES3_SetTileOfSet( set, cascade, tileX, tileY, size );
				}
			}
		}
		if ( instancing ) {
			RB_GLES3_CollectInstancedCasters( set );
			backEnd.glState.forceGlState = true;
			GL_State( GLS_DEPTHFUNC_LESS | GLS_COLORMASK | GLS_ALPHAMASK );
			RB_GLES3_DrawInstancedCasters( width, height );
		}
		// each block into its place in the cache
		for ( int k = first; k < last; k++ ) {
			const gles3RebuildBlock_t &rebuilt = gles3RebuildBlocks[k];
			const gles3ShadowMap_t &smap = gles3ShadowLights[ rebuilt.light ].maps[ rebuilt.map ];
			gles3ShadowCacheEntry_t &entry = gles3CacheEntries[ smap.cacheEntry ];
			glCopyImageSubData( scratch, GL_TEXTURE_2D, 0, rebuilt.x, rebuilt.y, 0, cacheTexture, GL_TEXTURE_2D, 0,
				entry.blockX[ rebuilt.block ], entry.blockY[ rebuilt.block ], 0, rebuilt.edge, rebuilt.edge, 1 );
			entry.drawn = true;
		}
		// the framebuffer lets go of the scratch, which goes back to the pool
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0 );
		R_GLES3_ReleaseTarget( scratch, false );
		first = last;
	}
}

/*
====================
RB_GLES3_DrawFrameCopies

Every copy of a cache entry the frame atlas pass of one kind takes, in one draw: a quad an instance, each a tile
(RB_GLES3_DrawCacheCopy's, as the shadowCacheCopy program's INSTANCED variant reads them). They were a draw a tile:
sixty a frame with ten point lights copied. The casters drawn after test against the copied depth. False: nothing
drawn, the copies are left to RB_GLES3_DrawCacheCopy.
====================
*/
static float	gles3CopyRows[ GLES3_MAX_SHADOW_LIGHTS * 2 * 6 * 12 ];

static bool RB_GLES3_DrawFrameCopies( bool point ) {
	const int atlas = point && !gles3PointInProjected ? GLES3_ATLAS_POINT : GLES3_ATLAS_PROJECTED;
	const int edge = gles3ShadowAtlasSize[atlas];
	if ( edge <= 0 ) {
		return false;
	}
	const float toClip = 2.0f / static_cast<float>( edge );
	int count = 0;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid || light.point != point ) {
			continue;
		}
		for ( int map = 0; map < light.numMaps; map++ ) {
			const gles3ShadowMap_t &smap = light.maps[map];
			if ( !smap.inFrame || !smap.cacheCopy || smap.cacheEntry < 0 ) {
				continue;
			}
			const gles3ShadowCacheEntry_t &entry = gles3CacheEntries[ smap.cacheEntry ];
			const int tiles = point ? 6 : 1;
			const int size = point ? smap.frameFaceSize : light.blockEdge;
			const int scale = Max( 1, entry.edge / Max( 1, size ) );
			for ( int t = 0; t < tiles; t++ ) {
				float *row = &gles3CopyRows[ count++ * 12 ];
				row[0] = smap.frameX[t] * toClip - 1.0f;
				row[1] = smap.frameY[t] * toClip - 1.0f;
				row[2] = ( smap.frameX[t] + size ) * toClip - 1.0f;
				row[3] = ( smap.frameY[t] + size ) * toClip - 1.0f;
				row[4] = static_cast<float>( entry.blockX[t] - smap.frameX[t] * scale );
				row[5] = static_cast<float>( entry.blockY[t] - smap.frameY[t] * scale );
				row[6] = static_cast<float>( scale );
				row[7] = 0.0f;
				row[8] = row[9] = row[10] = row[11] = 0.0f;
			}
		}
	}
	if ( count == 0 ) {
		return true;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_CACHE_COPY, GLES3_VAR_INSTANCED );
	if ( program == NULL ) {
		return false;
	}
	RB_GLES3_ShadowRawSampler();
	glViewport( 0, 0, edge, edge );
	glScissor( 0, 0, edge, edge );
	// depth writes with the test off: the copies are the first thing in their tiles
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_COLORMASK | GLS_ALPHAMASK );
	RB_GLES3_SetCasterCull( 0 );
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, gles3ShadowAtlas[GLES3_ATLAS_CACHE] );
	glBindSampler( 0, gles3ShadowCopySampler );
	R_GLES3_UseProgram( program );
	const bool drawn = RB_GLES3_DrawArraysInstanced( 6, gles3CopyRows, count );
	glBindSampler( 0, 0 );
	GL_State( GLS_DEPTHFUNC_LESS | GLS_COLORMASK | GLS_ALPHAMASK );
	if ( drawn ) {
		gles3ShadowStats.cacheCopies += count;
	}
	return drawn;
}

// the frame atlas of one kind: every map the view draws, a copy of its cache entry first where it has one; beginPass
// false: into the pass already begun (the point faces in the projected atlas)
static void RB_GLES3_DrawFrameMaps( bool point, bool beginPass ) {
	if ( beginPass ) {
		RB_GLES3_BeginFramePass( point ? GLES3_ATLAS_POINT : GLES3_ATLAS_PROJECTED );
	}
	const bool copied = RB_GLES3_DrawFrameCopies( point );
	const bool faceInstancing = RB_GLES3_ShadowFacesAvailable();
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid || light.point != point ) {
			continue;
		}
		RB_GLES3_BeginLightCasters( light );
		for ( int map = 0; map < light.numMaps; map++ ) {
			const gles3ShadowMap_t &smap = light.maps[map];
			if ( !smap.inFrame ) {
				continue;
			}
			const gles3ShadowCacheEntry_t *entry = smap.cacheCopy && smap.cacheEntry >= 0 ? &gles3CacheEntries[ smap.cacheEntry ] : NULL;
			RB_GLES3_GatherCasters( light.vLight, smap.localCasters, entry != NULL ? GLES3_CASTERS_DYNAMIC : GLES3_CASTERS_ALL, entry, point );
			gles3ShadowStats.frameMaps++;
			if ( point ) {
				// face by face: the world's merged draws (and every caster without face instancing)
				for ( int face = 0; face < 6; face++ ) {
					if ( entry != NULL && !copied ) {
						RB_GLES3_DrawCacheCopy( entry->blockX[face], entry->blockY[face], entry->edge, smap.frameX[face], smap.frameY[face],
							smap.frameFaceSize );
					}
					RB_GLES3_DrawPointFace( light, face, smap.frameX[face], smap.frameY[face], smap.frameFaceSize, faceInstancing );
				}
				if ( faceInstancing ) {
					// drawn with every other map's after the loop
					const int set = RB_GLES3_AddTileSet( i );
					if ( set >= 0 ) {
						for ( int face = 0; face < 6; face++ ) {
							RB_GLES3_SetTileOfSet( set, face, smap.frameX[face], smap.frameY[face], smap.frameFaceSize );
						}
						RB_GLES3_CollectInstancedCasters( set );
					} else {
						// no set left: these casters drawn here, face by face
						for ( int face = 0; face < 6; face++ ) {
							RB_GLES3_DrawPointFace( light, face, smap.frameX[face], smap.frameY[face], smap.frameFaceSize, false );
						}
					}
				}
			} else {
				if ( entry != NULL && !copied ) {
					RB_GLES3_DrawCacheCopy( entry->blockX[0], entry->blockY[0], entry->edge, smap.frameX[0], smap.frameY[0], light.blockEdge );
				}
				const int set = faceInstancing ? RB_GLES3_AddTileSet( i ) : -1;
				RB_GLES3_DrawProjectedTiles( i, smap.frameX[0], smap.frameY[0], set >= 0 );
				if ( set >= 0 ) {
					for ( int cascade = 0; cascade < gles3ShadowStates[i].cascadeCount && cascade < 6; cascade++ ) {
						int tileX, tileY, size;
						RB_GLES3_ProjectedTile( i, cascade, smap.frameX[0], smap.frameY[0], tileX, tileY, size );
						RB_GLES3_SetTileOfSet( set, cascade, tileX, tileY, size );
					}
					RB_GLES3_CollectInstancedCasters( set );
				}
			}
		}
	}
	if ( faceInstancing ) {
		const int atlas = point && !gles3PointInProjected ? GLES3_ATLAS_POINT : GLES3_ATLAS_PROJECTED;
		RB_GLES3_DrawInstancedCasters( gles3ShadowAtlasSize[atlas], gles3ShadowAtlasSize[atlas] );
	}
}

// where the receivers read each map
static void RB_GLES3_SetReadPlacements( void ) {
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid ) {
			continue;
		}
		for ( int map = 0; map < light.numMaps; map++ ) {
			gles3ShadowMap_t &smap = light.maps[map];
			const int numBlocks = light.point ? 6 : 1;
			if ( smap.inFrame ) {
				smap.readAtlas = light.point && !gles3PointInProjected ? GLES3_ATLAS_POINT : GLES3_ATLAS_PROJECTED;
				for ( int b = 0; b < numBlocks; b++ ) {
					smap.readX[b] = smap.frameX[b];
					smap.readY[b] = smap.frameY[b];
				}
				smap.readFaceSize = smap.frameFaceSize;
			} else {
				const gles3ShadowCacheEntry_t &entry = gles3CacheEntries[ smap.cacheEntry ];
				smap.readAtlas = GLES3_ATLAS_CACHE;
				for ( int b = 0; b < numBlocks; b++ ) {
					smap.readX[b] = entry.blockX[b];
					smap.readY[b] = entry.blockY[b];
				}
				smap.readFaceSize = entry.edge;
				gles3ShadowStats.cacheDirect++;
			}
			if ( light.point ) {
				smap.pointSettings = R_ShadowMapPointReceiverSettings( light.pointFar, smap.readFaceSize );
			}
		}
	}
}

/*
===============================================================================

	Translucent shadow moments (r_shadowMapTranslucentMoments)

	The GL module's translucent casters (the front end's translucent caster
	chains) made for the tile: one atlas of three RGBA16F targets, a channel's
	optical depth and its moments over the light's depth in each, every map's
	casters drawn in one pass (one clear, the blend on the tile, one store) at
	a quarter of its depth map's edge (soft by nature, and the depth maps'
	size would be hundreds of megabytes); the receivers read them with the
	filter on units 9, 10 and 11, and a light with them draws alone.

===============================================================================
*/

idCVar r_gles3TranslucentShadowAtlasSize( "r_gles3TranslucentShadowAtlasSize", "1024", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER,
	"OpenGL ES 3.2 renderer: the edge of r_shadowMapTranslucentMoments' atlas (three RGBA16F targets); a map takes a quarter "
	"of its depth map's edge, the maps that do not fit cast no translucent shadow", 256, 4096 );


static void R_GLES3_ReleaseMomentAtlas( void ) {
	for ( int i = 0; i < 3; i++ ) {
		if ( gles3MomentTexture[i] != 0 ) {
			R_GLES3_ReleaseTarget( gles3MomentTexture[i], false );
			gles3MomentTexture[i] = 0;
		}
	}
	gles3MomentSize = 0;
}

static bool R_GLES3_EnsureMomentAtlas( int size ) {
	if ( gles3MomentFbo == 0 ) {
		glGenFramebuffers( 1, &gles3MomentFbo );
	}
	gles3MomentLastFrame = backEnd.frameCount;
	gles3MomentTaken = true;
	if ( gles3MomentTexture[0] != 0 && gles3MomentSize == size ) {
		if ( gles3MomentFboTexture != gles3MomentTexture[0] ) {
			// put aside and back (RB_GLES3_ShadowRestoreView) after another view's pass attached its own
			R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3MomentFbo );
			for ( int i = 0; i < 3; i++ ) {
				glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, gles3MomentTexture[i], 0 );
			}
			gles3MomentFboTexture = gles3MomentTexture[0];
		}
		return true;
	}
	R_GLES3_ReleaseMomentAtlas();
	static const char *const owners[3] = { "translucent shadow moments R", "translucent shadow moments G", "translucent shadow moments B" };
	for ( int i = 0; i < 3; i++ ) {
		const gles3TargetDesc_t desc = { false, size, size, GL_RGBA16F, 0, false, true };
		gles3MomentTexture[i] = R_GLES3_AcquireTarget( desc, owners[i] );
		if ( gles3MomentTexture[i] == 0 ) {
			R_GLES3_ReleaseMomentAtlas();
			return false;
		}
	}
	gles3MomentSize = size;
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3MomentFbo );
	for ( int i = 0; i < 3; i++ ) {
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, gles3MomentTexture[i], 0 );
	}
	gles3MomentFboTexture = gles3MomentTexture[0];
	static const GLenum buffers[3] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2 };
	glDrawBuffers( 3, buffers );
	if ( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
		static bool warned = false;
		if ( !warned ) {
			warned = true;
			common->Printf( "GLES3: no translucent shadow moments: three RGBA16F targets are not a complete framebuffer here\n" );
		}
		R_GLES3_ReleaseMomentAtlas();
		return false;
	}
	return true;
}

// frames an atlas nobody drew into is kept: longer than the pool's own age, so a menu or a light out of view for a
// moment does not cost the shadow cache's entries
static const int GLES3_SHADOW_ATLAS_AGE = 300;

/*
====================
RB_GLES3_AgeShadowAtlases

Once a frame (RB_GLES3_BeginFrame): an atlas or the translucent moments nobody drew into for GLES3_SHADOW_ATLAS_AGE
frames (shadow maps or the moments turned off, no shadowed light in view) go back to the pool, which frees them
after r_gles3TargetAge frames more; the shadow cache loses its entries with its storage. They are taken again,
empty, when a light draws into them.
====================
*/
void RB_GLES3_AgeShadowAtlases( void ) {
	R_GLES3_ShadowCheckContext();
	for ( int atlas = 0; atlas < GLES3_NUM_ATLASES; atlas++ ) {
		if ( gles3ShadowAtlas[atlas] != 0 && backEnd.frameCount - gles3ShadowAtlasLastFrame[atlas] > GLES3_SHADOW_ATLAS_AGE ) {
			R_GLES3_ReleaseShadowAtlas( atlas );
			if ( atlas == GLES3_ATLAS_CACHE ) {
				R_GLES3_ShadowCacheReset( 0 );
			}
		}
	}
	if ( gles3MomentTexture[0] != 0 && backEnd.frameCount - gles3MomentLastFrame > GLES3_SHADOW_ATLAS_AGE ) {
		R_GLES3_ReleaseMomentAtlas();
	}
}

static bool RB_GLES3_MomentsWanted( void ) {
	return r_shadowMapTranslucentMoments.GetBool() && R_GLES3_FloatFrameAvailable();
}

// draw_arb2.cpp's translucent stage modes
enum gles3TranslucentStageMode_t {
	GLES3_TRANSLUCENT_NONE,
	GLES3_TRANSLUCENT_ALPHA,		// blend (or its premultiplied form) of an image: its alpha and colour
	GLES3_TRANSLUCENT_ADDITIVE,		// add of an image
	GLES3_TRANSLUCENT_CUBE_ADDITIVE	// add of a reflection cube: its colour alone
};

static bool RB_GLES3_StageHasImage( const shaderStage_t *pStage ) {
	return pStage->texture.image != NULL || pStage->texture.cinematic != NULL;
}

static gles3TranslucentStageMode_t RB_GLES3_TranslucentStageMode( const shaderStage_t *pStage ) {
	if ( pStage == NULL || pStage->newStage != NULL ) {
		return GLES3_TRANSLUCENT_NONE;
	}
	const int blend = pStage->drawStateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS );
	if ( blend == ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) || blend == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) ) {
		return RB_GLES3_StageHasImage( pStage ) && pStage->texture.texgen == TG_EXPLICIT ? GLES3_TRANSLUCENT_ALPHA : GLES3_TRANSLUCENT_NONE;
	}
	if ( blend == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE ) && RB_GLES3_StageHasImage( pStage ) ) {
		if ( pStage->texture.texgen == TG_EXPLICIT ) {
			return GLES3_TRANSLUCENT_ADDITIVE;
		}
		if ( pStage->texture.texgen == TG_REFLECT_CUBE ) {
			return GLES3_TRANSLUCENT_CUBE_ADDITIVE;
		}
	}
	return GLES3_TRANSLUCENT_NONE;
}

static bool RB_GLES3_TranslucentCoverageCapable( const shaderStage_t *pStage, const float *regs ) {
	return pStage != NULL && pStage->newStage == NULL && regs[ pStage->conditionRegister ] != 0.0f
		&& RB_GLES3_StageHasImage( pStage ) && pStage->texture.texgen == TG_EXPLICIT;
}

// draw_arb2.cpp's RB_FindTranslucentShadowCoverageStage: the stage whose alpha best says where the surface is
static const shaderStage_t *RB_GLES3_TranslucentCoverageStage( const idMaterial *shader, const float *regs ) {
	const shaderStage_t *best = NULL;
	int bestPriority = -1;
	for ( int i = 0; i < shader->GetNumStages(); i++ ) {
		const shaderStage_t *pStage = shader->GetStage( i );
		if ( !RB_GLES3_TranslucentCoverageCapable( pStage, regs ) ) {
			continue;
		}
		int priority = 100 + ( pStage->hasAlphaTest ? 400 : 0 );
		const gles3TranslucentStageMode_t mode = RB_GLES3_TranslucentStageMode( pStage );
		priority += mode == GLES3_TRANSLUCENT_ALPHA ? 300 : mode == GLES3_TRANSLUCENT_ADDITIVE ? 150 : 0;
		priority += pStage->lighting == SL_AMBIENT ? 20 : 0;
		if ( priority > bestPriority ) {
			bestPriority = priority;
			best = pStage;
		}
	}
	return best;
}

static float RB_GLES3_TranslucentOpacityScale( const shaderStage_t *pStage, const float *regs, gles3TranslucentStageMode_t mode ) {
	const float luma = regs[ pStage->color.registers[0] ] * 0.2126f + regs[ pStage->color.registers[1] ] * 0.7152f
		+ regs[ pStage->color.registers[2] ] * 0.0722f;
	if ( mode == GLES3_TRANSLUCENT_ALPHA ) {
		return regs[ pStage->color.registers[3] ];
	}
	if ( mode == GLES3_TRANSLUCENT_CUBE_ADDITIVE ) {
		return Max( 0.0f, 1.0f - idMath::ClampFloat( 0.0f, 1.0f, luma ) );
	}
	return Max( regs[ pStage->color.registers[3] ], luma );
}

static float RB_GLES3_TranslucentCoverageScale( const shaderStage_t *pStage, const float *regs ) {
	if ( pStage == NULL ) {
		return 1.0f;
	}
	const gles3TranslucentStageMode_t mode = RB_GLES3_TranslucentStageMode( pStage );
	return mode != GLES3_TRANSLUCENT_NONE ? RB_GLES3_TranslucentOpacityScale( pStage, regs, mode )
		: Max( regs[ pStage->color.registers[3] ], 0.0f );
}

static float RB_GLES3_TranslucentVertexColorMode( const shaderStage_t *pStage ) {
	return pStage == NULL ? 0.0f : pStage->vertexColor == SVC_MODULATE ? 1.0f : pStage->vertexColor == SVC_INVERSE_MODULATE ? 2.0f : 0.0f;
}

// a stage's vertex alpha as scale and bias: none (1), modulate, inverse
static void RB_GLES3_TranslucentVertexAlpha( const shaderStage_t *pStage, float &scale, float &bias ) {
	scale = 0.0f;
	bias = 1.0f;
	if ( pStage != NULL && pStage->vertexColor == SVC_MODULATE ) {
		scale = 1.0f;
		bias = 0.0f;
	} else if ( pStage != NULL && pStage->vertexColor == SVC_INVERSE_MODULATE ) {
		scale = -1.0f;
		bias = 1.0f;
	}
}

static float RB_GLES3_AlphaTestModeValue( int alphaTestMode ) {
	switch ( alphaTestMode ) {
		case GL_GEQUAL:	return 2.0f;
		case GL_LESS:
		case GL_LEQUAL:	return 3.0f;
		default:		return 1.0f;
	}
}

// a texture stage's matrix as two rows into parm (and parm + 1), the identity without one
static void RB_GLES3_SetStageRows( gles3RenderParm_t parm, const shaderStage_t *pStage, const float *regs ) {
	if ( pStage != NULL && pStage->texture.hasMatrix ) {
		float matrix[16];
		RB_GetShaderTextureMatrix( regs, &pStage->texture, matrix );
		R_GLES3_SetMatrixRows( parm, matrix, 2 );
	} else {
		R_GLES3_SetParm( parm, 1.0f, 0.0f, 0.0f, 0.0f );
		R_GLES3_SetParm( static_cast<gles3RenderParm_t>( parm + 1 ), 0.0f, 1.0f, 0.0f, 0.0f );
	}
}

// draw_arb2.cpp's RB_ShadowMapDrawTranslucentCasterChain: every supported stage of each caster, its absorption added
static void RB_GLES3_DrawTranslucentChain( const drawSurf_t *surf, bool point ) {
	const float minAlpha = r_shadowMapTranslucentMinAlpha.GetFloat();
	for ( ; surf != NULL; surf = surf->nextOnLight ) {
		const idMaterial *shader = surf->material;
		const float *regs = surf->shaderRegisters;
		if ( shader == NULL || regs == NULL || surf->space == NULL || surf->geo == NULL || !surf->geo->numIndexes ) {
			continue;
		}
		if ( !RB_GLES3_BindDrawVerts( surf->geo, false ) ) {
			continue;
		}
		R_GLES3_SetMatrixRows( RP_MODEL_X, surf->space->modelMatrix, 3 );
		RB_GLES3_SetCasterCull( RB_GLES3_CasterCullFace( surf ) );
		const shaderStage_t *coverageStage = RB_GLES3_TranslucentCoverageStage( shader, regs );
		for ( int i = 0; i < shader->GetNumStages(); i++ ) {
			const shaderStage_t *pStage = shader->GetStage( i );
			const gles3TranslucentStageMode_t mode = RB_GLES3_TranslucentStageMode( pStage );
			if ( mode == GLES3_TRANSLUCENT_NONE || regs[ pStage->conditionRegister ] == 0.0f ) {
				continue;
			}
			const shaderStage_t *coverage = RB_GLES3_TranslucentCoverageCapable( pStage, regs ) ? pStage : coverageStage;
			if ( RB_GLES3_TranslucentOpacityScale( pStage, regs, mode ) * RB_GLES3_TranslucentCoverageScale( coverage, regs ) <= minAlpha ) {
				continue;
			}
			gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_TRANSLUCENT, point ? GLES3_VAR_PROGRAM_B : 0 );
			if ( program == NULL ) {
				return;
			}
			RB_GLES3_SetStageRows( RP_TEXMATRIX_S, mode == GLES3_TRANSLUCENT_CUBE_ADDITIVE ? NULL : pStage, regs );
			RB_GLES3_SetStageRows( RP_USER_0, coverage, regs );
			float stageScale, stageBias, coverageScale, coverageBias;
			RB_GLES3_TranslucentVertexAlpha( pStage, stageScale, stageBias );
			RB_GLES3_TranslucentVertexAlpha( coverage, coverageScale, coverageBias );
			R_GLES3_SetParm( RP_USER_2, stageScale, stageBias, coverageScale, coverageBias );
			R_GLES3_SetParm( RP_USER_3, regs[ pStage->color.registers[0] ], regs[ pStage->color.registers[1] ],
				regs[ pStage->color.registers[2] ], regs[ pStage->color.registers[3] ] );
			if ( coverage != NULL ) {
				R_GLES3_SetParm( RP_USER_4, regs[ coverage->color.registers[0] ], regs[ coverage->color.registers[1] ],
					regs[ coverage->color.registers[2] ], regs[ coverage->color.registers[3] ] );
			} else {
				R_GLES3_SetParm( RP_USER_4, 1.0f, 1.0f, 1.0f, 1.0f );
			}
			const float coverageSource = coverage == NULL ? 0.0f
				: ( coverage->hasAlphaTest || RB_GLES3_TranslucentStageMode( coverage ) == GLES3_TRANSLUCENT_ALPHA ) ? 1.0f : 2.0f;
			R_GLES3_SetParm( RP_USER_5, mode == GLES3_TRANSLUCENT_ADDITIVE ? 1.0f : mode == GLES3_TRANSLUCENT_CUBE_ADDITIVE ? 2.0f : 0.0f,
				RB_GLES3_TranslucentVertexColorMode( pStage ), coverageSource, RB_GLES3_TranslucentVertexColorMode( coverage ) );
			const bool coverageTest = coverage != NULL && coverage->hasAlphaTest;
			R_GLES3_SetParm( RP_USER_6, coverageTest ? regs[ coverage->alphaTestRegister ] : 0.0f,
				coverageTest ? RB_GLES3_AlphaTestModeValue( coverage->alphaTestMode ) : 1.0f, coverageTest ? 1.0f : 0.0f, minAlpha );
			GL_SelectTexture( 0 );
			if ( mode == GLES3_TRANSLUCENT_CUBE_ADDITIVE ) {
				globalImages->whiteImage->Bind();	// the colour alone: the shader reads no image
			} else {
				RB_BindVariableStageImage( &pStage->texture, regs );
			}
			GL_SelectTexture( 1 );
			if ( coverage != NULL ) {
				RB_BindVariableStageImage( &coverage->texture, regs );
			} else {
				globalImages->whiteImage->Bind();
			}
			GL_SelectTexture( 0 );
			R_GLES3_UseProgram( program );
			RB_GLES3_DrawElements( surf->geo );
			gles3ShadowStats.casterDraws++;
			gles3FrameStats.casterSingleDraws++;
		}
	}
}

// the chains a map's moments hold: the global translucent casters, the noSelfShadow ones where the map has its casters
static bool RB_GLES3_MapHasTranslucentCasters( const gles3ShadowLight_t &light, const gles3ShadowMap_t &smap ) {
	return light.vLight->globalTranslucentShadowMapCasters != NULL
		|| ( smap.localCasters && light.vLight->localTranslucentShadowMapCasters != NULL );
}

static void RB_GLES3_DrawTranslucentChains( const gles3ShadowLight_t &light, const gles3ShadowMap_t &smap, bool point ) {
	RB_GLES3_DrawTranslucentChain( light.vLight->globalTranslucentShadowMapCasters, point );
	if ( smap.localCasters ) {
		RB_GLES3_DrawTranslucentChain( light.vLight->localTranslucentShadowMapCasters, point );
	}
}

// places the maps' moments in the atlas, in rows (a map that does not fit casts no translucent shadow)
static void RB_GLES3_PlanMoments( void ) {
	gles3MomentMaps = 0;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		for ( int map = 0; map < 2; map++ ) {
			gles3ShadowLights[i].maps[map].moments = false;
		}
	}
	if ( !RB_GLES3_MomentsWanted() ) {
		return;
	}
	int size = 256;
	while ( size * 2 <= r_gles3TranslucentShadowAtlasSize.GetInteger() ) {
		size *= 2;
	}
	int x = 0, y = 0, rowHeight = 0;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid ) {
			continue;
		}
		for ( int map = 0; map < light.numMaps; map++ ) {
			gles3ShadowMap_t &smap = light.maps[map];
			if ( !RB_GLES3_MapHasTranslucentCasters( light, smap ) ) {
				continue;
			}
			const int edge = light.point ? Max( 16, smap.readFaceSize / 4 ) : Max( 32, light.blockEdge / 4 );
			const int blocks = light.point ? 6 : 1;
			bool placed = true;
			for ( int b = 0; b < blocks && placed; b++ ) {
				if ( x + edge > size ) {
					x = 0;
					y += rowHeight;
					rowHeight = 0;
				}
				if ( y + edge > size ) {
					placed = false;
					break;
				}
				smap.momentX[b] = x;
				smap.momentY[b] = y;
				x += edge;
				rowHeight = Max( rowHeight, edge );
			}
			if ( placed ) {
				smap.moments = true;
				smap.momentEdge = edge;
				gles3MomentMaps++;
			}
		}
	}
	if ( gles3MomentMaps > 0 && !R_GLES3_EnsureMomentAtlas( size ) ) {
		for ( int i = 0; i < gles3NumShadowLights; i++ ) {
			for ( int map = 0; map < 2; map++ ) {
				gles3ShadowLights[i].maps[map].moments = false;
			}
		}
		gles3MomentMaps = 0;
	}
}

// every map's moments in one pass: the atlas cleared on the tile, the casters added, stored once
static void RB_GLES3_DrawMoments( void ) {
	if ( gles3MomentMaps == 0 ) {
		return;
	}
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3MomentFbo );
	static const GLenum colors[3] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2 };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 3, colors );
	glDisable( GL_SCISSOR_TEST );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	glClear( GL_COLOR_BUFFER_BIT );
	glEnable( GL_SCISSOR_TEST );
	backEnd.glState.forceGlState = true;
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS );
	glDisable( GL_STENCIL_TEST );
	glFrontFace( GL_CCW );
	gles3CasterCullApplied = -1;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid ) {
			continue;
		}
		RB_GLES3_BeginLightCasters( light );
		for ( int map = 0; map < light.numMaps; map++ ) {
			const gles3ShadowMap_t &smap = light.maps[map];
			if ( !smap.moments ) {
				continue;
			}
			if ( light.point ) {
				const idVec3 &origin = light.vLight->globalLightOrigin;
				for ( int face = 0; face < 6; face++ ) {
					RB_GLES3_SetTile( smap.momentX[face], smap.momentY[face], smap.momentEdge );
					const idPlane s( gles3PointFaceS[face].x, gles3PointFaceS[face].y, gles3PointFaceS[face].z, -( gles3PointFaceS[face] * origin ) );
					const idPlane t( gles3PointFaceT[face].x, gles3PointFaceT[face].y, gles3PointFaceT[face].z, -( gles3PointFaceT[face] * origin ) );
					const idPlane f( gles3PointFaceF[face].x, gles3PointFaceF[face].y, gles3PointFaceF[face].z, -( gles3PointFaceF[face] * origin ) );
					float worldClip[16];
					RB_GLES3_PlanesToMatrix( s, t, f, worldClip );
					R_GLES3_SetMatrixRows( RP_VP_X, worldClip );
					RB_GLES3_DrawTranslucentChains( light, smap, true );
				}
			} else {
				const shadowMapProjectedLightState_t &state = gles3ShadowStates[i];
				for ( int cascade = 0; cascade < state.cascadeCount; cascade++ ) {
					const idVec4 &rect = state.atlasRect[cascade];
					RB_GLES3_SetTile( smap.momentX[0] + idMath::Ftoi( rect.x * smap.momentEdge ),
						smap.momentY[0] + idMath::Ftoi( rect.y * smap.momentEdge ), idMath::Ftoi( ( rect.z - rect.x ) * smap.momentEdge ) );
					float worldClip[16];
					RB_GLES3_PlanesToMatrix( state.clipPlanes[cascade][0], state.clipPlanes[cascade][1], state.clipPlanes[cascade][3], worldClip );
					R_GLES3_SetMatrixRows( RP_VP_X, worldClip );
					R_GLES3_SetParm( RP_SHADOW_DEPTH_ROW, state.clipPlanes[cascade][2].ToFloatPtr() );
					RB_GLES3_DrawTranslucentChains( light, smap, false );
				}
			}
		}
	}
	GL_State( GLS_DEPTHFUNC_LESS );
}

/*
====================
RB_GLES3_ShadowAtlasPass

Before a 3D view: the maps of every light the view draws with shadow maps.
====================
*/
void RB_GLES3_ShadowAtlasPass( void ) {
	gles3NumShadowLights = 0;
	gles3ShadowViewDef = backEnd.viewDef;
	memset( gles3ShadowAtlasTaken, 0, sizeof( gles3ShadowAtlasTaken ) );
	gles3MomentTaken = false;
	memset( &gles3ShadowStats, 0, sizeof( gles3ShadowStats ) );
	if ( !r_shadows.GetBool() || !r_useShadowMap.GetBool() || backEnd.viewDef->viewEntitys == NULL
			|| backEnd.viewDef->viewLights == NULL ) {
		return;
	}
	R_GLES3_ShadowCheckContext();
	RB_GLES3_PublishShadowMemory();
	RB_GLES3_GatherShadowLights();
	if ( gles3NumShadowLights == 0 ) {
		return;
	}
	gles3ShadowStats.lights = gles3NumShadowLights;

	// the cache: its size, the entries the view reads and those drawn again
	int cacheSize = 0;
	if ( r_gles3ShadowCache.GetBool() && R_GLES3_Program( GLES3_PROG_SHADOW_CACHE_COPY, 0 ) != NULL ) {
		int wanted = Min( r_gles3ShadowCacheSize.GetInteger(), glConfig.maxTextureSize > 0 ? glConfig.maxTextureSize : 4096 );
		// the device's renderer budget (DeviceMemoryClass.h) caps the cache as the frame atlases
		const int budgetLimit = R_RendererMemoryLimits().shadowAtlasSize;
		if ( budgetLimit > 0 ) {
			wanted = Min( wanted, budgetLimit );
		}
		if ( wanted >= 256 ) {
			cacheSize = 256;
			while ( cacheSize * 2 <= wanted ) {
				cacheSize *= 2;
			}
		}
	}
	if ( cacheSize > 0 && !R_GLES3_EnsureShadowAtlas( GLES3_ATLAS_CACHE, cacheSize ) ) {
		cacheSize = 0;
	}
	if ( cacheSize != gles3CacheSize ) {
		R_GLES3_ShadowCacheReset( cacheSize );
		if ( cacheSize == 0 ) {
			R_GLES3_ReleaseShadowAtlas( GLES3_ATLAS_CACHE );
		}
	}
	const int cacheFaceSize = cacheSize > 0 ? Min( R_GLES3_PointFaceSize(), cacheSize / 4 ) : R_GLES3_PointFaceSize();
	gles3CasterWorldMerge = RB_GLES3_BeginWorldMerge();
	gles3CasterMixed = RB_GLES3_ShadowFacesAvailable() && RB_GLES3_MixedBatches();
	RB_GLES3_SetPointFaces( cacheFaceSize );
	RB_GLES3_PlanCache();

	// the frame atlases, as big as the maps the view draws
	int projectedEdge = RB_GLES3_PackProjected();
	const int pointEdge = RB_GLES3_PackPoint();
	gles3PointInProjected = RB_GLES3_MergePointFaces( projectedEdge, pointEdge );
	const bool projected = projectedEdge > 0 && R_GLES3_EnsureShadowAtlas( GLES3_ATLAS_PROJECTED, Max( 64, projectedEdge ) );
	const bool point = gles3PointInProjected ? projected
		: pointEdge > 0 && R_GLES3_EnsureShadowAtlas( GLES3_ATLAS_POINT, Max( 64, pointEdge ) );
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid ) {
			continue;
		}
		for ( int map = 0; map < light.numMaps; map++ ) {
			if ( light.maps[map].inFrame && !( light.point ? point : projected ) ) {
				R_GLES3_ShadowFallBackToStencil( light );
				break;
			}
		}
		if ( light.valid ) {
			gles3ShadowStats.maps += light.numMaps;
		}
	}

	RB_GLES3_InvalidateGeometryState();
	bool anyRebuild = false;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		for ( int map = 0; map < gles3ShadowLights[i].numMaps; map++ ) {
			anyRebuild |= gles3ShadowLights[i].valid && gles3ShadowLights[i].maps[map].cacheRebuild;
		}
	}
	if ( anyRebuild ) {
		RB_GLES3_DrawCacheRebuilds();
	}
	if ( projected ) {
		RB_GLES3_DrawFrameMaps( false, true );
	}
	if ( point ) {
		RB_GLES3_DrawFrameMaps( true, !gles3PointInProjected );
	}
	RB_GLES3_SetReadPlacements();
	RB_GLES3_PlanMoments();
	RB_GLES3_DrawMoments();

	gles3FrameStats.shadowLights += gles3ShadowStats.lights;
	gles3FrameStats.shadowMaps += gles3ShadowStats.maps;
	gles3FrameStats.shadowCasterDraws += gles3ShadowStats.casterDraws;
	gles3FrameStats.shadowCacheDirect += gles3ShadowStats.cacheDirect;
	gles3FrameStats.shadowCacheCopies += gles3ShadowStats.cacheCopies;
	gles3FrameStats.shadowCacheRebuilds += gles3ShadowStats.cacheRebuilds;
	for ( int s = 0; s < 7; s++ ) {
		gles3FrameStats.shadowCacheSkips[s] += gles3ShadowStats.cacheSkips[s];
	}
	gles3FrameStats.shadowFaceCulls += gles3ShadowStats.culledFaces;
	if ( r_gles3ShowShadows.GetBool() ) {
		common->Printf( "GLES3 shadows: %d lights, %d maps; cache %d: %d read directly, %d tiles copied (%d maps lacking static "
			"casters), %d maps drawn again; frame atlases %d / %d: %d maps, %d caster draws, %d faces culled, %d lights on stencil\n",
			gles3ShadowStats.lights, gles3ShadowStats.maps, gles3CacheSize, gles3ShadowStats.cacheDirect,
			gles3ShadowStats.cacheCopies, gles3ShadowStats.cacheMissing, gles3ShadowStats.cacheRebuilds,
			projected ? gles3ShadowAtlasSize[GLES3_ATLAS_PROJECTED] : 0,
			point && !gles3PointInProjected ? gles3ShadowAtlasSize[GLES3_ATLAS_POINT] : 0,
			gles3ShadowStats.frameMaps, gles3ShadowStats.casterDraws, gles3ShadowStats.culledFaces, gles3ShadowStats.fallbacks );
		if ( R_ShadowMapAdaptiveActive() || r_shadowMapDistanceFade.GetFloat() > 0.0f ) {
			const shadowMapAdaptiveViewStats_t adaptive = R_ShadowMapAdaptiveGetViewStats();
			common->Printf( "GLES3 shadows: tiers 128 x %d, 256 x %d, 512 x %d, 1024 x %d, 2048 x %d, %d changed, %d lights faded out; "
				"targets at %.0f%% of their budget, pressure %.2f\n", adaptive.tierCounts[0], adaptive.tierCounts[1], adaptive.tierCounts[2],
				adaptive.tierCounts[3], adaptive.tierCounts[4], adaptive.tierTransitions, adaptive.fadedOutLights,
				adaptive.vramOccupancy * 100.0f, adaptive.vramPressureBias );
		}
	}

	// back to the view's target
	if ( anyRebuild || projected || point || gles3MomentMaps > 0 ) {
		if ( backEnd.renderTexture != NULL ) {
			backEnd.renderTexture->MakeCurrent();
		} else {
			idRenderTexture::BindNull();
		}
	}
	backEnd.currentSpace = NULL;
	backEnd.glState.faceCulling = -1;
	backEnd.glState.forceGlState = true;
	backEnd.currentScissor.Clear();
	gles3CasterLight = NULL;
}

/*
===============================================================================

	The receivers

===============================================================================
*/

static const gles3ShadowLight_t *RB_GLES3_FindShadowLight( const viewLight_t *vLight ) {
	if ( gles3ShadowViewDef != backEnd.viewDef ) {
		return NULL;
	}
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		if ( gles3ShadowLights[i].vLight == vLight ) {
			return gles3ShadowLights[i].valid ? &gles3ShadowLights[i] : NULL;
		}
	}
	return NULL;
}

bool RB_GLES3_LightShadowMapped( const viewLight_t *vLight ) {
	return RB_GLES3_FindShadowLight( vLight ) != NULL;
}

static const gles3ShadowLight_t *	gles3BoundShadowLight = NULL;
static int							gles3BoundShadowMap = 0;

static float RB_GLES3_AtlasTexel( int atlas ) {
	return gles3ShadowAtlasSize[atlas] > 0 ? 1.0f / gles3ShadowAtlasSize[atlas] : 0.0f;
}

// r_shadowMapFilterMode 3, r_shadowMapPointFilterMode 2: upstream's Vogel disc (GLES3_VAR_SHADOW_VOGEL), its turn of the
// frame while the temporal AA jitters
static const int GLES3_PROJECTED_FILTER_VOGEL = 3;
static const int GLES3_POINT_FILTER_VOGEL = 2;

static float RB_GLES3_VogelPhase( void ) {
	return BlueNoiseCore_ShadowTemporalPhase( backEnd.viewDef->temporalJitterEnabled, backEnd.frameCount );
}

// a point light's filter (draw_arb2.cpp's point receiver uniforms): x mode, y taps, z radius in texels, w one face
// texel in face coordinates
static void RB_GLES3_PointShadowFilter( int faceSize, float filter[4] ) {
	filter[0] = static_cast<float>( idMath::ClampInt( 0, GLES3_POINT_FILTER_VOGEL, r_shadowMapPointFilterMode.GetInteger() ) );
	filter[1] = static_cast<float>( idMath::ClampInt( 1, 13, r_shadowMapPointFilterTaps.GetInteger() ) );
	filter[2] = Max( 0.0f, r_shadowMapPointFilterRadius.GetFloat() );
	filter[3] = faceSize > 0 ? 2.0f / static_cast<float>( faceSize ) : 0.0f;
}

GLuint RB_GLES3_ShadowRawSamplerObject( void ) {
	return RB_GLES3_ShadowRawSampler();
}

void RB_GLES3_ShadowOverlayInfo( gles3ShadowOverlay_t &overlay ) {
	memset( &overlay, 0, sizeof( overlay ) );
	const gles3ShadowLight_t *chosen = NULL;
	const int singleLight = r_singleLight.GetInteger();
	if ( gles3ShadowViewDef == backEnd.viewDef ) {
		for ( int i = 0; i < gles3NumShadowLights; i++ ) {
			const gles3ShadowLight_t &light = gles3ShadowLights[i];
			if ( !light.valid ) {
				continue;
			}
			const int index = light.vLight->lightDef != NULL ? light.vLight->lightDef->index : -1;
			if ( singleLight >= 0 ? index == singleLight : ( chosen == NULL || light.priority > chosen->priority ) ) {
				chosen = &light;
			}
		}
	}
	int mappedLights = 0;
	int totalLights = 0;
	for ( const viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		totalLights++;
		mappedLights += RB_GLES3_LightShadowMapped( vLight ) ? 1 : 0;
	}
	idStr::snPrintf( overlay.lines[2], sizeof( overlay.lines[2] ), "SUP %d/%d MAP %d FB %d", gles3ShadowStats.lights, totalLights,
		mappedLights, gles3ShadowStats.fallbacks );
	if ( chosen == NULL ) {
		idStr::Copynz( overlay.lines[0], "NO MAP", sizeof( overlay.lines[0] ) );
		idStr::Copynz( overlay.lines[3], "NO CAST", sizeof( overlay.lines[3] ) );
		return;
	}
	const viewLight_t *vLight = chosen->vLight;
	const gles3ShadowMap_t &smap = chosen->maps[0];
	overlay.valid = true;
	overlay.point = chosen->point;
	overlay.atlas = gles3ShadowAtlas[ smap.readAtlas ];
	const float texel = RB_GLES3_AtlasTexel( smap.readAtlas );
	if ( chosen->point ) {
		overlay.tiles = 6;
		overlay.atlasDiv = 3;
		for ( int face = 0; face < 6; face++ ) {
			overlay.rect[face][0] = smap.readX[face] * texel;
			overlay.rect[face][1] = smap.readY[face] * texel;
			overlay.rect[face][2] = ( smap.readX[face] + smap.readFaceSize ) * texel;
			overlay.rect[face][3] = ( smap.readY[face] + smap.readFaceSize ) * texel;
		}
	} else {
		const shadowMapProjectedLightState_t &state = gles3ShadowStates[ chosen - gles3ShadowLights ];
		overlay.tiles = Min( 4, state.cascadeCount );
		overlay.atlasDiv = overlay.tiles > 1 ? 2 : 1;
		for ( int cascade = 0; cascade < overlay.tiles; cascade++ ) {
			const idVec4 &rect = state.atlasRect[cascade];
			overlay.rect[cascade][0] = ( smap.readX[0] + rect.x * chosen->blockEdge ) * texel;
			overlay.rect[cascade][1] = ( smap.readY[0] + rect.y * chosen->blockEdge ) * texel;
			overlay.rect[cascade][2] = ( smap.readX[0] + rect.z * chosen->blockEdge ) * texel;
			overlay.rect[cascade][3] = ( smap.readY[0] + rect.w * chosen->blockEdge ) * texel;
		}
	}
	idStr::snPrintf( overlay.lines[0], sizeof( overlay.lines[0] ), "%s %c L%d %c%d MAP %s", chosen->point ? "POINT" : "PROJ",
		chosen->numMaps == 2 ? 'L' : 'G', vLight->lightDef != NULL ? vLight->lightDef->index : -1, chosen->point ? 'F' : 'C',
		overlay.tiles, smap.readAtlas == GLES3_ATLAS_CACHE ? "CACHE" : "FRAME" );
	idStr::snPrintf( overlay.lines[1], sizeof( overlay.lines[1] ), "CAST %d STATIC %d DYN %d", vLight->shadowMapCasterCount,
		vLight->shadowMapStaticCasterCount, vLight->shadowMapDynamicCasterCount );
	idStr::snPrintf( overlay.lines[3], sizeof( overlay.lines[3] ), "A %d T %d R %d E %d", vLight->shadowMapAlphaCasterCount,
		vLight->shadowMapTranslucentCasterCount, vLight->shadowMapRejectedCasterCount, vLight->shadowMapExpandedCasterCount );
}

// r_shadowMapDebugMode (draw_arb2.cpp's RB_ShadowMapDebugMode), 0 when off
int RB_GLES3_ShadowDebugMode( void ) {
	return idMath::ClampInt( 0, SHADOWMAP_DEBUGMODE_COUNT - 1, r_shadowMapDebugMode.GetInteger() );
}

static idCVar r_gles3ShadowSkipDark( "r_gles3ShadowSkipDark", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: a receiver the light leaves dark (facing away, past the falloff or the projection) reads "
	"neither its material's maps nor its shadow map, black either way; 0 reads them everywhere (comparisons)" );

// a receiver's debug view (rp_shadowDebug): the variant bits, 0 when off (and r_gles3ShadowSkipDark's)
int RB_GLES3_ShadowDebugReason( float reason ) {
	const int mode = RB_GLES3_ShadowDebugMode();
	if ( mode == 0 ) {
		return r_gles3ShadowSkipDark.GetBool() ? 0 : GLES3_VAR_SHADOW_EVERY;
	}
	R_GLES3_SetParm( RP_SHADOW_DEBUG, static_cast<float>( mode ), reason, 0.0f, 0.0f );
	return GLES3_VAR_SHADOW_DEBUG;
}

// r_shadowMapTranslucentMoments at the receivers: the atlas on units 9 to 11, the map's rectangles in it, the filter's
// reach (r_shadowMapTranslucentFilterRadius, else the opaque radius, in the depth map's texels: a quarter there)
static void RB_GLES3_BindMoments( const gles3ShadowLight_t *light, const gles3ShadowMap_t &smap, float opaqueRadius ) {
	if ( !smap.moments || gles3MomentSize <= 0 ) {
		R_GLES3_SetParm( RP_SHADOW_MOMENT, 0.0f, 0.0f, 0.0f, 0.0f );
		return;
	}
	for ( int i = 0; i < 3; i++ ) {
		R_BindUntrackedTextureUnit( 9 + i, GL_TEXTURE_2D, gles3MomentTexture[i] );
	}
	const float texel = 1.0f / static_cast<float>( gles3MomentSize );
	const float radius = r_shadowMapTranslucentFilterRadius.GetFloat() >= 0.0f ? r_shadowMapTranslucentFilterRadius.GetFloat() : opaqueRadius;
	const int depthEdge = light->point ? Max( 1, smap.readFaceSize ) : Max( 1, light->blockEdge );
	const float reach = radius > 0.0f ? Max( radius, 0.5f ) * static_cast<float>( smap.momentEdge ) / static_cast<float>( depthEdge ) * texel : 0.0f;
	R_GLES3_SetParm( RP_SHADOW_MOMENT, 1.0f, r_shadowMapTranslucentDensity.GetFloat(), reach, r_shadowMapTranslucentMinVariance.GetFloat() );
	R_GLES3_SetParm( RP_SHADOW_MOMENT2, r_shadowMapTranslucentBleedReduction.GetFloat(), texel, 0.0f, 0.0f );
	if ( light->point ) {
		const float edge = smap.momentEdge * texel;
		for ( int face = 0; face < 6; face++ ) {
			R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_SHADOW_MOMENT_RECT_0 + face ), smap.momentX[face] * texel,
				smap.momentY[face] * texel, edge, edge );
		}
		return;
	}
	const shadowMapProjectedLightState_t &state = gles3ShadowStates[ light - gles3ShadowLights ];
	for ( int cascade = 0; cascade < state.cascadeCount && cascade < 4; cascade++ ) {
		const idVec4 &rect = state.atlasRect[cascade];
		R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_SHADOW_MOMENT_RECT_0 + cascade ),
			( smap.momentX[0] + rect.x * smap.momentEdge ) * texel, ( smap.momentY[0] + rect.y * smap.momentEdge ) * texel,
			( smap.momentX[0] + rect.z * smap.momentEdge ) * texel, ( smap.momentY[0] + rect.w * smap.momentEdge ) * texel );
	}
}

// the light's map as the receivers' parms, its atlas bound with them (textures NULL) or left to the caller
static int RB_GLES3_SetLightShadowMap( const viewLight_t *vLight, bool localReceivers, gles3LightShadowTextures_t *textures ) {
	const gles3ShadowLight_t *light = RB_GLES3_FindShadowLight( vLight );
	gles3BoundShadowLight = light;
	if ( light == NULL ) {
		return 0;
	}
	const int map = ( localReceivers && light->numMaps == 2 ) ? 1 : 0;
	gles3BoundShadowMap = map;
	const gles3ShadowMap_t &smap = light->maps[map];
	const float texel = RB_GLES3_AtlasTexel( smap.readAtlas );
	gles3LightShadowTextures_t bound;
	bound.atlas = gles3ShadowAtlas[ smap.readAtlas ];
	bound.raw = !light->point && light->filter.filterMode == 2 ? 1 : 0;
	if ( textures != NULL ) {
		*textures = bound;
	} else {
		RB_GLES3_BindLightShadowTextures( bound );
	}
	if ( light->point ) {
		const shadowMapPointReceiverSettings_t &settings = smap.pointSettings;
		const bool vogel = r_shadowMapPointFilterMode.GetInteger() >= GLES3_POINT_FILTER_VOGEL;
		R_GLES3_SetParm( RP_SHADOW_PARMS, light->fade, texel, vogel ? RB_GLES3_VogelPhase() : 0.0f, settings.constantBias );
		// per distance: a face spans twice the distance across its texels
		R_GLES3_SetParm( RP_SHADOW_POINT, 1.0f / light->pointFar, settings.texelBiasScale / smap.readFaceSize,
			2.0f * settings.normalOffsetScale / smap.readFaceSize, settings.normalBias );
		float filter[4];
		RB_GLES3_PointShadowFilter( smap.readFaceSize, filter );
		R_GLES3_SetParm( RP_SHADOW_FILTER, filter );
		RB_GLES3_BindMoments( light, smap, filter[2] );
		if ( RB_GLES3_ShadowDebugMode() == SHADOWMAP_DEBUGMODE_COMPARE_DELTA ) {
			R_BindUntrackedTextureUnit( 15, GL_TEXTURE_2D, gles3ShadowAtlas[ smap.readAtlas ] );
			glBindSampler( 15, RB_GLES3_ShadowRawSampler() );
		}
		const float faceUv = smap.readFaceSize * texel;
		for ( int face = 0; face < 6; face++ ) {
			R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_SHADOW_FACE_0 + face ), smap.readX[face] * texel,
				smap.readY[face] * texel, faceUv, faceUv );
		}
		return GLES3_VAR_PROGRAM_B | ( vogel ? GLES3_VAR_SHADOW_VOGEL : 0 ) | RB_GLES3_ShadowDebugReason( 0.0f );
	}
	const int index = static_cast<int>( light - gles3ShadowLights );
	const shadowMapProjectedLightState_t &state = gles3ShadowStates[index];
	// draw_arb2.cpp's projected receiver: the filter by its mode, taps and radius, PCSS (mode 2) with its blocker search
	// on the raw depth: unit 15 holds the same atlas through the sampler object without the compare
	const shadowMapProjectedFilterSettings_t &filter = light->filter;
	const bool pcss = filter.filterMode == 2;
	const bool vogel = filter.filterMode == GLES3_PROJECTED_FILTER_VOGEL;
	const int debugMode = RB_GLES3_ShadowDebugMode();
	if ( debugMode == SHADOWMAP_DEBUGMODE_ATLAS || debugMode == SHADOWMAP_DEBUGMODE_COMPARE_DELTA ) {
		R_BindUntrackedTextureUnit( 15, GL_TEXTURE_2D, gles3ShadowAtlas[ smap.readAtlas ] );
		glBindSampler( 15, RB_GLES3_ShadowRawSampler() );
	}
	R_GLES3_SetParm( RP_SHADOW_PARMS, static_cast<float>( state.cascadeCount ), texel, pcss ? 1.0f : 0.0f, 0.0f );
	R_GLES3_SetParm( RP_SHADOW_FILTER, static_cast<float>( filter.filterMode ), static_cast<float>( filter.filterTaps ),
		filter.filterRadius, filter.pcssLightRadius );
	R_GLES3_SetParm( RP_SHADOW_FILTER2, filter.pcssMaxRadius, idMath::ClampFloat( 0.0f, 0.5f, r_shadowMapCascadeBlend.GetFloat() ),
		r_shadowMapReceiverPlaneBias.GetBool() ? 1.0f : 0.0f, static_cast<float>( state.wholeLightCascade + 1 ) );
	R_GLES3_SetParm( RP_SHADOW_SCALAR_BIAS, r_shadowMapBias.GetFloat(), r_shadowMapNormalBias.GetFloat(),
		vogel ? RB_GLES3_VogelPhase() : 0.0f, light->fade );
	float biasScale[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	float sun[SHADOWMAP_PROJECTED_MAX_CASCADES];
	const float *steps = light->texelDepthSteps;
	R_ShadowMapProjectedSunPenumbraScales( state, filter.sunPenumbraTan, sun );
	for ( int cascade = 0; cascade < 4; cascade++ ) {
		biasScale[cascade] = cascade < state.cascadeCount ? state.biasScale[cascade] : 1.0f;
	}
	R_GLES3_SetParm( RP_SHADOW_BIAS_SCALE, biasScale );
	R_GLES3_SetParm( RP_SHADOW_STEP, steps );
	R_GLES3_SetParm( RP_SHADOW_SUN, sun );
	RB_GLES3_BindMoments( light, smap, filter.filterRadius );
	float splits[4] = { idMath::INFINITY, idMath::INFINITY, idMath::INFINITY, idMath::INFINITY };
	float bias[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	float normalOffset[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	const float normalOffsetScale = Max( 0.0f, r_shadowMapNormalOffsetScale.GetFloat() );
	for ( int cascade = 0; cascade < state.cascadeCount && cascade < 4; cascade++ ) {
		splits[cascade] = state.splitDepths[cascade];
		bias[cascade] = state.texelDepthBias[cascade] * state.receiverBiasScale;
		normalOffset[cascade] = R_ShadowMapProjectedNormalOffsetWorld( state, cascade, normalOffsetScale,
			r_shadowMapDistantNormalOffsetDepth.GetBool() );
		const idVec4 &rect = state.atlasRect[cascade];
		R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_SHADOW_RECT_0 + cascade ),
			( smap.readX[0] + rect.x * light->blockEdge ) * texel, ( smap.readY[0] + rect.y * light->blockEdge ) * texel,
			( smap.readX[0] + rect.z * light->blockEdge ) * texel, ( smap.readY[0] + rect.w * light->blockEdge ) * texel );
	}
	R_GLES3_SetParm( RP_SHADOW_SPLITS, splits );
	R_GLES3_SetParm( RP_SHADOW_BIAS, bias );
	R_GLES3_SetParm( RP_SHADOW_NORMAL_OFFSET, normalOffset );
	return GLES3_VAR_PROGRAM_A | ( vogel ? GLES3_VAR_SHADOW_VOGEL : 0 ) | RB_GLES3_ShadowDebugReason( 0.0f );
}

int RB_GLES3_BindLightShadowMap( const viewLight_t *vLight, bool localReceivers ) {
	return RB_GLES3_SetLightShadowMap( vLight, localReceivers, NULL );
}

void RB_GLES3_BindLightShadowTextures( const gles3LightShadowTextures_t &textures ) {
	R_BindUntrackedTextureUnit( 8, GL_TEXTURE_2D, textures.atlas );
	if ( textures.raw ) {
		R_BindUntrackedTextureUnit( 15, GL_TEXTURE_2D, textures.atlas );
		glBindSampler( 15, RB_GLES3_ShadowRawSampler() );
	}
}

bool RB_GLES3_LightShadowInstanceable( const viewLight_t *vLight ) {
	const gles3ShadowLight_t *light = RB_GLES3_FindShadowLight( vLight );
	if ( light == NULL ) {
		return false;
	}
	for ( int map = 0; map < light->numMaps; map++ ) {
		if ( light->maps[map].moments ) {
			return false;
		}
	}
	return true;
}

int RB_GLES3_LightShadowMaps( const viewLight_t *vLight ) {
	const gles3ShadowLight_t *light = RB_GLES3_FindShadowLight( vLight );
	return light != NULL && light->numMaps == 2 ? 2 : 1;
}

/*
====================
RB_GLES3_LightShadowData

What RB_GLES3_BindLightShadowMap and RB_GLES3_SetWorldShadowRows set as parms for the light's receivers, as data: the
parms set by the same function, copied in the order gles3_ShadowGLSL.h's LIGHT_INSTANCES reads them in.
====================
*/
int RB_GLES3_LightShadowData( const viewLight_t *vLight, bool localReceivers, float *data, int &vec4s, gles3LightShadowTextures_t &textures ) {
	vec4s = 0;
	const int variant = RB_GLES3_SetLightShadowMap( vLight, localReceivers, &textures );
	if ( variant == 0 || gles3BoundShadowLight == NULL ) {
		return 0;
	}
	static const gles3RenderParm_t pointParms[] = { RP_SHADOW_PARMS, RP_SHADOW_FILTER, RP_SHADOW_POINT, RP_SHADOW_FACE_0, RP_SHADOW_FACE_1,
		RP_SHADOW_FACE_2, RP_SHADOW_FACE_3, RP_SHADOW_FACE_4, RP_SHADOW_FACE_5 };
	static const gles3RenderParm_t projectedParms[] = { RP_SHADOW_PARMS, RP_SHADOW_FILTER, RP_SHADOW_SPLITS, RP_SHADOW_BIAS,
		RP_SHADOW_NORMAL_OFFSET, RP_SHADOW_FILTER2, RP_SHADOW_SCALAR_BIAS, RP_SHADOW_BIAS_SCALE, RP_SHADOW_STEP, RP_SHADOW_SUN,
		RP_SHADOW_RECT_0, RP_SHADOW_RECT_1, RP_SHADOW_RECT_2, RP_SHADOW_RECT_3 };
	const bool point = gles3BoundShadowLight->point;
	const gles3RenderParm_t *parms = point ? pointParms : projectedParms;
	const int numParms = point ? static_cast<int>( sizeof( pointParms ) / sizeof( pointParms[0] ) )
		: static_cast<int>( sizeof( projectedParms ) / sizeof( projectedParms[0] ) );
	for ( int i = 0; i < numParms; i++ ) {
		memcpy( &data[ vec4s++ * 4 ], R_GLES3_GetParm( parms[i] ), 4 * sizeof( float ) );
	}
	if ( !point ) {
		RB_GLES3_SetWorldShadowRows();
		const int rows = 4 * Min( 4, gles3ShadowStates[ gles3BoundShadowLight - gles3ShadowLights ].cascadeCount );
		for ( int i = 0; i < rows; i++ ) {
			memcpy( &data[ vec4s++ * 4 ], R_GLES3_GetParm( static_cast<gles3RenderParm_t>( RP_SHADOW_PROJ_0 + i ) ), 4 * sizeof( float ) );
		}
	}
	return variant;
}

// the projected rows localized to the surface (point lights read the model rows the space sets)
void RB_GLES3_SetSurfaceShadowRows( const viewEntity_t *space ) {
	const gles3ShadowLight_t *light = gles3BoundShadowLight;
	if ( light == NULL || light->point || space == NULL ) {
		return;
	}
	const shadowMapProjectedLightState_t &state = gles3ShadowStates[ light - gles3ShadowLights ];
	for ( int cascade = 0; cascade < state.cascadeCount && cascade < 4; cascade++ ) {
		for ( int row = 0; row < 4; row++ ) {
			idPlane local;
			R_GlobalPlaneToLocal( space->modelMatrix, state.clipPlanes[cascade][row], local );
			R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_SHADOW_PROJ_0 + cascade * 4 + row ), local.ToFloatPtr() );
		}
	}
}

// the projected rows unlocalized: an instanced draw's, its instances bring the receivers into world space
void RB_GLES3_SetWorldShadowRows( void ) {
	const gles3ShadowLight_t *light = gles3BoundShadowLight;
	if ( light == NULL || light->point ) {
		return;
	}
	const shadowMapProjectedLightState_t &state = gles3ShadowStates[ light - gles3ShadowLights ];
	for ( int cascade = 0; cascade < state.cascadeCount && cascade < 4; cascade++ ) {
		for ( int row = 0; row < 4; row++ ) {
			R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_SHADOW_PROJ_0 + cascade * 4 + row ),
				state.clipPlanes[cascade][row].ToFloatPtr() );
		}
	}
}

// the light's map this view: 0 none, 1 projected, 2 point (the volumetric march reads it through RB_GLES3_BindLightShadowMap)
int RB_GLES3_LightShadowKind( const viewLight_t *vLight ) {
	const gles3ShadowLight_t *light = RB_GLES3_FindShadowLight( vLight );
	return light == NULL ? 0 : light->point ? 2 : 1;
}

/*
===============================================================================

	Init and shutdown

===============================================================================
*/

/*
===============================================================================

	Views drawn into one surface

	RB_GLES3_PrepareViewGroup (gles3_Backend.cpp) runs the passes of a view and of
	the subviews drawn under it before any of them draws. Each view's maps are put
	aside after its atlas pass, its atlases with them (the next view's pass takes
	atlases of its own from the pool), and put back before it draws; a view's
	atlases go back to the pool when the next view's come back, and the last
	view's (the root's) stay for the next frame, as a lone view's do.

===============================================================================
*/
struct gles3ShadowStash_t {
	const viewDef_t *				view;
	bool							restored;
	int								numLights;
	shadowMapProjectedLightState_t *states;			// GLES3_MAX_SHADOW_LIGHTS, kept for the next group
	gles3ShadowLight_t *			lights;
	bool							pointInProjected;
	GLuint							atlas[2];		// projected, point
	int								atlasSize[2];
	GLuint							moments[3];
	int								momentSize;
	int								momentMaps;
	gles3ShadowStats_t				stats;
};
static const int					GLES3_MAX_SHADOW_STASHES = 8;
static gles3ShadowStash_t			gles3ShadowStashes[ GLES3_MAX_SHADOW_STASHES ];
static int							gles3NumShadowStashes = 0;

int RB_GLES3_ShadowStashCapacity( void ) {
	return GLES3_MAX_SHADOW_STASHES;
}

// after the view's RB_GLES3_ShadowAtlasPass: its maps put aside, the module left without atlases for the next pass
bool RB_GLES3_ShadowStashView( void ) {
	if ( gles3NumShadowStashes >= GLES3_MAX_SHADOW_STASHES ) {
		return false;
	}
	gles3ShadowStash_t &stash = gles3ShadowStashes[ gles3NumShadowStashes ];
	if ( stash.states == NULL ) {
		stash.states = static_cast<shadowMapProjectedLightState_t *>(
			Mem_Alloc( GLES3_MAX_SHADOW_LIGHTS * sizeof( shadowMapProjectedLightState_t ), MA_RENDER ) );
		stash.lights = static_cast<gles3ShadowLight_t *>( Mem_Alloc( GLES3_MAX_SHADOW_LIGHTS * sizeof( gles3ShadowLight_t ), MA_RENDER ) );
		if ( stash.states == NULL || stash.lights == NULL ) {
			return false;
		}
	}
	gles3NumShadowStashes++;
	stash.view = gles3ShadowViewDef;
	stash.restored = false;
	stash.numLights = gles3NumShadowLights;
	if ( gles3NumShadowLights > 0 ) {
		memcpy( stash.states, gles3ShadowStates, gles3NumShadowLights * sizeof( shadowMapProjectedLightState_t ) );
		memcpy( stash.lights, gles3ShadowLights, gles3NumShadowLights * sizeof( gles3ShadowLight_t ) );
	}
	stash.pointInProjected = gles3PointInProjected;
	// the atlases its pass took go aside with it; the others stay for the next pass
	static const int kinds[2] = { GLES3_ATLAS_PROJECTED, GLES3_ATLAS_POINT };
	for ( int a = 0; a < 2; a++ ) {
		const int atlas = kinds[a];
		const bool taken = gles3ShadowAtlasTaken[atlas] && gles3ShadowAtlas[atlas] != 0;
		stash.atlas[a] = taken ? gles3ShadowAtlas[atlas] : 0;
		stash.atlasSize[a] = taken ? gles3ShadowAtlasSize[atlas] : 0;
		if ( taken ) {
			gles3ShadowAtlas[atlas] = 0;
			gles3ShadowAtlasSize[atlas] = 0;
		}
	}
	const bool momentsTaken = gles3MomentTaken && gles3MomentTexture[0] != 0;
	if ( momentsTaken ) {
		memcpy( stash.moments, gles3MomentTexture, sizeof( stash.moments ) );
		stash.momentSize = gles3MomentSize;
		memset( gles3MomentTexture, 0, sizeof( gles3MomentTexture ) );
		gles3MomentSize = 0;
	} else {
		memset( stash.moments, 0, sizeof( stash.moments ) );
		stash.momentSize = 0;
	}
	stash.momentMaps = gles3MomentMaps;
	stash.stats = gles3ShadowStats;
	gles3MomentMaps = 0;
	memset( gles3ShadowAtlasTaken, 0, sizeof( gles3ShadowAtlasTaken ) );
	gles3MomentTaken = false;
	gles3NumShadowLights = 0;
	gles3ShadowViewDef = NULL;
	gles3BoundShadowLight = NULL;
	return true;
}

// the frame atlases and moments the module holds (a view drawn) back to the pool
static void R_GLES3_ShadowReleaseFrameAtlases( void ) {
	R_GLES3_ReleaseShadowAtlas( GLES3_ATLAS_PROJECTED );
	R_GLES3_ReleaseShadowAtlas( GLES3_ATLAS_POINT );
	R_GLES3_ReleaseMomentAtlas();
}

// before a view put aside draws: its maps back, those of the view drawn before it back to the pool
void RB_GLES3_ShadowRestoreView( const viewDef_t *view ) {
	for ( int i = 0; i < gles3NumShadowStashes; i++ ) {
		gles3ShadowStash_t &stash = gles3ShadowStashes[i];
		if ( stash.view != view || stash.restored ) {
			continue;
		}
		R_GLES3_ShadowReleaseFrameAtlases();
		stash.restored = true;
		gles3NumShadowLights = stash.numLights;
		if ( stash.numLights > 0 ) {
			memcpy( gles3ShadowStates, stash.states, stash.numLights * sizeof( shadowMapProjectedLightState_t ) );
			memcpy( gles3ShadowLights, stash.lights, stash.numLights * sizeof( gles3ShadowLight_t ) );
		}
		gles3ShadowViewDef = stash.view;
		gles3PointInProjected = stash.pointInProjected;
		gles3ShadowAtlas[GLES3_ATLAS_PROJECTED] = stash.atlas[0];
		gles3ShadowAtlas[GLES3_ATLAS_POINT] = stash.atlas[1];
		gles3ShadowAtlasSize[GLES3_ATLAS_PROJECTED] = stash.atlasSize[0];
		gles3ShadowAtlasSize[GLES3_ATLAS_POINT] = stash.atlasSize[1];
		memcpy( gles3MomentTexture, stash.moments, sizeof( gles3MomentTexture ) );
		gles3MomentSize = stash.momentSize;
		gles3MomentMaps = stash.momentMaps;
		gles3ShadowStats = stash.stats;
		gles3BoundShadowLight = NULL;
		return;
	}
}

// the group drawn: the maps of a view put aside that never drew back to the pool
void RB_GLES3_ShadowStashesEnd( void ) {
	for ( int i = 0; i < gles3NumShadowStashes; i++ ) {
		gles3ShadowStash_t &stash = gles3ShadowStashes[i];
		if ( stash.restored ) {
			continue;
		}
		for ( int a = 0; a < 2; a++ ) {
			if ( stash.atlas[a] != 0 ) {
				R_GLES3_ReleaseTarget( stash.atlas[a], false );
			}
		}
		for ( int m = 0; m < 3; m++ ) {
			if ( stash.moments[m] != 0 ) {
				R_GLES3_ReleaseTarget( stash.moments[m], false );
			}
		}
		stash.restored = true;
	}
	gles3NumShadowStashes = 0;
}

// the context gone: the names in the stashes with it (the arrays are kept)
static void R_GLES3_ShadowStashesForget( void ) {
	for ( int i = 0; i < GLES3_MAX_SHADOW_STASHES; i++ ) {
		gles3ShadowStashes[i].view = NULL;
		gles3ShadowStashes[i].restored = true;
	}
	gles3NumShadowStashes = 0;
}

void R_GLES3_Shadows_PurgeGL( void ) {
	if ( gles3ShadowGeneration == tr.glContextGeneration && glConfig.isInitialized ) {
		for ( int atlas = 0; atlas < GLES3_NUM_ATLASES; atlas++ ) {
			if ( gles3ShadowFbo[atlas] != 0 ) {
				R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
				glDeleteFramebuffers( 1, &gles3ShadowFbo[atlas] );
				R_GLStateCache().NotifyFramebufferDeleted( gles3ShadowFbo[atlas] );
			}
			R_GLES3_ReleaseShadowAtlas( atlas );
		}
		if ( gles3ShadowCopySampler != 0 ) {
			glDeleteSamplers( 1, &gles3ShadowCopySampler );
		}
		if ( gles3MomentFbo != 0 ) {
			R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
			glDeleteFramebuffers( 1, &gles3MomentFbo );
			R_GLStateCache().NotifyFramebufferDeleted( gles3MomentFbo );
		}
		if ( gles3CacheScratchFbo != 0 ) {
			R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
			glDeleteFramebuffers( 1, &gles3CacheScratchFbo );
			R_GLStateCache().NotifyFramebufferDeleted( gles3CacheScratchFbo );
		}
		R_GLES3_ReleaseMomentAtlas();
	}
	R_GLES3_Shadows_Shutdown();
}

void R_GLES3_Shadows_Shutdown( void ) {
	memset( gles3ShadowAtlas, 0, sizeof( gles3ShadowAtlas ) );
	memset( gles3ShadowAtlasSize, 0, sizeof( gles3ShadowAtlasSize ) );
	memset( gles3ShadowFbo, 0, sizeof( gles3ShadowFbo ) );
	memset( gles3ShadowFboTexture, 0, sizeof( gles3ShadowFboTexture ) );
	gles3ShadowCopySampler = 0;
	memset( gles3MomentTexture, 0, sizeof( gles3MomentTexture ) );
	gles3MomentFbo = 0;
	gles3MomentFboTexture = 0;
	gles3MomentSize = 0;
	gles3MomentMaps = 0;
	gles3CacheScratchFbo = 0;
	R_GLES3_ShadowStashesForget();
	R_GLES3_ShadowCacheReset( 0 );
	R_ShadowMapAdaptiveResetHistory();
	gles3NumShadowLights = 0;
	gles3ShadowViewDef = NULL;
	gles3BoundShadowLight = NULL;
	gles3ShadowGeneration = -1;
}

#endif /* OPR06_GLES3 */
