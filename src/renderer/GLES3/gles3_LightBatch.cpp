// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
// The interactions of the lights without stencil shadows, many lights and surfaces a draw: the light instances, and on
// them the multi light draws. gles3_Passes.cpp draws what they leave, one light at a time.

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "../CelShading.h"

/*
===============================================================================

	Light instances: the lights without stencil shadows, a draw a surface
	state for all of them

	Drawn one light at a time, a room of thirty surfaces lit by ten lights is
	a draw a light and surface (a model surface, the instances of one
	geometry, a merged world material). Here every interaction of the lights
	whose shadows need no stencil -- those without shadows, those with shadow
	maps -- is recorded first (RB_GLES3_DecomposeInteractions, the per light
	draws' own), and those of one surface state are one draw: the winding, the
	polygon offset, the images, matrices and specular, the arrays the light's
	images are in (gles3_LightImages.cpp; or the images), the kind of its
	shadow map and its atlas. An instance is a light stage and space: its
	model rows, its colours and how its vertex colour counts, its scissor (the
	per light draw's glScissor rectangle in the target's pixels, which the
	fragment program keeps: clip distances would cut the triangles, and the
	equal depth test fails where a cut triangle's depth is not the depth
	pass's) and its light stage's place in the lights' data (u_lights, a
	uniform buffer written once for the view): its origin and planes, the
	world's, and what its shadow map's receivers have as uniforms when it
	draws alone, out of the same function (RB_GLES3_LightShadowData).

	A light lights only its own triangles of a surface (R_CreateLightTris
	leaves out those facing away from it and those out of its volume).

	Where multi draws take different geometry (gles3_GeometryPool.cpp) each
	interaction is a command over its own triangles, whatever surface it is
	of, world or model: a draw a material and shadow kind.

	Else a draw is one geometry's (a model surface's, or the merged world's),
	32 instances at most, its triangles those of all of them, and when an
	instance lacks some of them, each triangle's mask (a uint of a texture
	buffer, read with gl_PrimitiveID: both core in ES 3.2) holds the instances
	that light it, and the others discard it.

	Every pixel gets the light it got one light at a time, added in another
	order. A draw that cannot be made draws its interactions one at a time, as
	the per light draws would have.

	One light at a time as before: lights with stencil volumes, or whose map
	has translucent moments, fog and blend lights, lights of an invisible ink
	spectrum, translucent surfaces, surfaces with interaction programs of
	their own, cel shaded ones, and those with a depth hack, a deform, decal
	colours or coordinates of their own.

===============================================================================
*/
static idCVar r_gles3LightInstancing( "r_gles3LightInstancing", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: the interactions of the lights without stencil shadows drawn a draw a surface state for all "
	"of them, an instance a light stage and space" );
static idCVar r_gles3LightInstancingShadowMaps( "r_gles3LightInstancingShadowMaps", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: r_gles3LightInstancing takes the lights with shadow maps too" );

static idCVar r_gles3LightProgramOrder( "r_gles3LightProgramOrder", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: the light instances' draws go a program at a time, whatever their materials (a driver changes "
	"program less often); 0: a surface state at a time, as before 2026-12-31" );
static bool gles3LightProgramOrder = true;	// the view's

static const int GLES3_LIGHT_SLOTS = 256;			// light stages (and the maps of their local and global receivers) a page
static const int GLES3_LIGHT_SHADOW_DATA = 7;		// a light stage's vec4s before its shadow map's
static const int GLES3_LIGHT_INSTANCE_VEC4S = 7;	// model rows, diffuse, specular, scissor, slot
static const int GLES3_LIGHT_DRAW_INSTANCES = 32;	// a bit of a triangle's mask an instance
static const int GLES3_LIGHT_MASK_TEXELS = 65536;	// GL_MAX_TEXTURE_BUFFER_SIZE's floor in ES 3.2: a draw's triangles at most

struct gles3LightPair_t {
	const drawSurf_t *		surf;		// NULL: left to the per light draws
	const viewLight_t *		vLight;
	bool					local;		// of the light's local interactions: they read the map without their own casters
	gles3GeoPlace_t			place;		// its own triangles, for the multi draws of different geometry
	// for the draws of one geometry:
	const srfTriangles_t *	source;		// what its triangles' indexes index: its model surface, or its world surface
	int						worldBase;	// a world surface's first vertex in the world's vertexes; -1: a model surface
	int						firstId;	// its source's first triangle among its group's: the world's index buffer's
	int						firstTri;	// its triangles' positions in source's (gles3LightPairTris); -1: all of them
	int						numTris;
};

struct gles3LightRecord_t {
	drawInteraction_t		din;		// as RB_GLES3_DrawInteraction would draw it
	float					stageDiffuse[3];	// its surface stages' colours without the light's (the multi light draws)
	float					stageSpecular[3];
	int						pair;
	int						slot;
	int						variant;	// its program's variant bits but the instances': the draws' order (RB_GLES3_CompareLightRecords)
};

struct gles3LightSlot_t {
	const viewLight_t *			vLight;
	const shaderStage_t *		stage;
	bool						local;		// the map of the local receivers, where the light has one of its own for them
	int							first;		// into gles3LightData, in vec4s
	int							shadow;		// the interaction program's variant bits for its map
	gles3LightShadowTextures_t	textures;
	// its projection and falloff images' arrays and layers (gles3_LightImages.cpp); 0: the draw binds the images
	GLuint						arrays[2];
	int							layers[2];
};

// a triangle of the draw being built: its id (its place in its source), its indexes, its source's first vertex
struct gles3LightTri_t {
	int						id;
	const glIndex_t *		indexes;
	int						base;
};

// grown, never freed: nothing here may run a destructor at exit()
template<typename T>
static void R_GLES3_GrowArray( T *&array, int &capacity, int used, int needed ) {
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

static gles3LightPair_t *	gles3LightPairs = NULL;
static int					gles3LightPairCapacity = 0;
static int					gles3NumLightPairs = 0;
static int *				gles3LightPairTris = NULL;
static int					gles3LightPairTriCapacity = 0;
static int					gles3NumLightPairTris = 0;
static gles3LightRecord_t *	gles3LightRecords = NULL;
static int					gles3LightRecordCapacity = 0;
static int					gles3NumLightRecords = 0;
static int *				gles3LightOrder = NULL;
static int					gles3LightOrderCapacity = 0;
static gles3LightSlot_t		gles3LightSlots[GLES3_LIGHT_SLOTS];
static int					gles3NumLightSlots = 0;
static float				gles3LightData[GLES3_LIGHT_DATA_VEC4S * 4];
static int					gles3NumLightData = 0;		// vec4s
static bool					gles3LightsMixed = false;	// a draw takes different geometry
static int					gles3LightMaxId = 0;		// past the page's triangle ids
// the view's pairs' surfaces, sorted: RB_GLES3_CreateDrawInteractions leaves them
static const drawSurf_t **	gles3LightDrawn = NULL;
static int					gles3LightDrawnCapacity = 0;
static int					gles3NumLightDrawn = 0;
static const viewDef_t *	gles3LightDrawnView = NULL;
// the draw being built: the masks by triangle id (0 but for its triangles), its triangles, records and instances
static unsigned int *		gles3LightTriMasks = NULL;
static int					gles3LightTriMaskCapacity = 0;
static gles3LightTri_t *	gles3LightTris = NULL;
static int					gles3LightTriCapacity = 0;
static int					gles3NumLightTris = 0;
static int *				gles3LightDrawRecords = NULL;
static int					gles3LightDrawRecordCapacity = 0;
static int					gles3NumLightDrawRecords = 0;
static int					gles3LightInstanceRecord[GLES3_LIGHT_DRAW_INSTANCES];	// each instance's first record
static int					gles3NumLightInstances = 0;
static float				gles3LightInstanceRows[GLES3_LIGHT_DRAW_INSTANCES * GLES3_LIGHT_INSTANCE_VEC4S * 4];
static glIndex_t *			gles3LightIndexes = NULL;
static int					gles3LightIndexCapacity = 0;
static unsigned int *		gles3LightMasks = NULL;
static int					gles3LightMaskCapacity = 0;

static int R_GLES3_CompareInts( int a, int b ) {
	return a < b ? -1 : ( a > b ? 1 : 0 );
}

static int R_GLES3_CompareFloats( float a, float b ) {
	return a < b ? -1 : ( a > b ? 1 : 0 );
}

/*
====================
The masks: a texture buffer of GLES3_LIGHT_MASK_TEXELS uints on unit 7, written
past the last draw's (unsynchronized; Mali's rule, no write where the GPU may
be reading) and orphaned when full, as the backend's stream
====================
*/
static GLuint	gles3LightMaskBuffer = 0;
static GLuint	gles3LightMaskTexture = 0;
static int		gles3LightMaskUsed = 0;
static int		gles3LightMaskGeneration = -1;
// GL_EXT_buffer_storage (the backend's streams on it, gles3_Geometry.cpp): the buffer mapped for good, a frame's region
// of gles3LightMaskWindows windows of GLES3_LIGHT_MASK_TEXELS in each of GLES3_STREAM_FRAMES segments, the texture on
// one window at a time (glTexBufferRange: the texel count floor of a texture buffer is a window), a write flushed
static unsigned int *gles3LightMaskMapped = NULL;
static int		gles3LightMaskWindows = 0;
static int		gles3LightMaskFrame = -1;
static int		gles3LightMaskWindow = -1;		// the window the texture is on (of the whole buffer)
static bool		gles3LightMaskPlain = false;	// the storage was refused: map and unmap

// the buffer of 'windows' windows a frame, mapped (a new one: the old one's draws keep it)
static bool RB_GLES3_LightMaskStorage( int windows ) {
	if ( gles3LightMaskBuffer != 0 ) {
		glDeleteBuffers( 1, &gles3LightMaskBuffer );
	}
	glGenBuffers( 1, &gles3LightMaskBuffer );
	glBindBuffer( GL_TEXTURE_BUFFER, gles3LightMaskBuffer );
	gles3LightMaskMapped = reinterpret_cast<unsigned int *>( R_GLES3_PersistentStorage( GL_TEXTURE_BUFFER,
		static_cast<GLsizeiptr>( windows ) * GLES3_STREAM_FRAMES * GLES3_LIGHT_MASK_TEXELS * sizeof( unsigned int ) ) );
	gles3LightMaskWindows = windows;
	gles3LightMaskWindow = -1;
	gles3LightMaskFrame = -1;
	return gles3LightMaskMapped != NULL;
}

static void RB_GLES3_LightMaskWindow( int window ) {
	const GLsizeiptr bytes = GLES3_LIGHT_MASK_TEXELS * sizeof( unsigned int );
	glTexBufferRange( GL_TEXTURE_BUFFER, GL_R32UI, gles3LightMaskBuffer, static_cast<GLintptr>( window ) * bytes, bytes );
	gles3LightMaskWindow = window;
}

static int RB_GLES3_StreamLightMasksPersistent( const unsigned int *masks, int count ) {
	GL_SelectTexture( 7 );
	if ( gles3LightMaskBuffer == 0 ) {
		glGenTextures( 1, &gles3LightMaskTexture );
		if ( !RB_GLES3_LightMaskStorage( 4 ) ) {
			return -2;
		}
	}
	int frameId = 0;
	bool busy = false;
	const int slot = R_GLES3_StreamSlot( frameId, busy );
	if ( busy && gles3LightMaskFrame != frameId && !RB_GLES3_LightMaskStorage( gles3LightMaskWindows ) ) {
		return -2;	// (the GPU still reads this frame's windows of the old buffer: a new one)
	}
	glBindBuffer( GL_TEXTURE_BUFFER, gles3LightMaskBuffer );
	glBindTexture( GL_TEXTURE_BUFFER, gles3LightMaskTexture );
	int window = gles3LightMaskWindow;
	if ( gles3LightMaskFrame != frameId ) {
		gles3LightMaskFrame = frameId;
		window = slot * gles3LightMaskWindows;
		gles3LightMaskUsed = 0;
	} else if ( gles3LightMaskUsed + count > GLES3_LIGHT_MASK_TEXELS ) {
		// the window is full: the frame's next one, or (none left) a buffer of twice the windows
		window++;
		gles3LightMaskUsed = 0;
		if ( window >= ( slot + 1 ) * gles3LightMaskWindows ) {
			if ( !RB_GLES3_LightMaskStorage( gles3LightMaskWindows * 2 ) ) {
				return -2;
			}
			glBindTexture( GL_TEXTURE_BUFFER, gles3LightMaskTexture );
			gles3LightMaskFrame = frameId;
			window = slot * gles3LightMaskWindows;
		}
	}
	if ( window != gles3LightMaskWindow ) {
		RB_GLES3_LightMaskWindow( window );
	}
	const int first = gles3LightMaskUsed;
	const GLintptr at = ( static_cast<GLintptr>( window ) * GLES3_LIGHT_MASK_TEXELS + first ) * static_cast<GLintptr>( sizeof( unsigned int ) );
	memcpy( reinterpret_cast<byte *>( gles3LightMaskMapped ) + at, masks, count * sizeof( unsigned int ) );
	glFlushMappedBufferRange( GL_TEXTURE_BUFFER, at, static_cast<GLsizeiptr>( count ) * static_cast<GLsizeiptr>( sizeof( unsigned int ) ) );
	gles3LightMaskUsed += count;
	return first;
}

// the masks in the texture buffer, bound on unit 7: their first texel; -1 if they do not fit
static int RB_GLES3_StreamLightMasks( const unsigned int *masks, int count ) {
	if ( count <= 0 || count > GLES3_LIGHT_MASK_TEXELS ) {
		return -1;
	}
	if ( gles3LightMaskGeneration != tr.glContextGeneration ) {
		// a new context: the old one's names went with it
		gles3LightMaskGeneration = tr.glContextGeneration;
		gles3LightMaskBuffer = 0;
		gles3LightMaskTexture = 0;
		gles3LightMaskMapped = NULL;
		gles3LightMaskWindows = 0;
		gles3LightMaskFrame = gles3LightMaskWindow = -1;
		gles3LightMaskPlain = false;
	}
	if ( R_GLES3_PersistentStreams() && !gles3LightMaskPlain ) {
		const int first = RB_GLES3_StreamLightMasksPersistent( masks, count );
		if ( first != -2 ) {
			return first;
		}
		// storage refused: the buffer and the map and unmap path below, from a fresh buffer
		if ( gles3LightMaskBuffer != 0 ) {
			glDeleteBuffers( 1, &gles3LightMaskBuffer );
			gles3LightMaskBuffer = 0;
		}
		gles3LightMaskMapped = NULL;
		gles3LightMaskPlain = true;
	}
	const GLsizeiptr bytes = GLES3_LIGHT_MASK_TEXELS * sizeof( unsigned int );
	GL_SelectTexture( 7 );
	if ( gles3LightMaskBuffer == 0 ) {
		glGenBuffers( 1, &gles3LightMaskBuffer );
		glGenTextures( 1, &gles3LightMaskTexture );
		glBindBuffer( GL_TEXTURE_BUFFER, gles3LightMaskBuffer );
		glBufferData( GL_TEXTURE_BUFFER, bytes, NULL, GL_STREAM_DRAW );
		glBindTexture( GL_TEXTURE_BUFFER, gles3LightMaskTexture );
		glTexBuffer( GL_TEXTURE_BUFFER, GL_R32UI, gles3LightMaskBuffer );
		gles3LightMaskUsed = 0;
	} else {
		glBindBuffer( GL_TEXTURE_BUFFER, gles3LightMaskBuffer );
		glBindTexture( GL_TEXTURE_BUFFER, gles3LightMaskTexture );
	}
	if ( gles3LightMaskUsed + count > GLES3_LIGHT_MASK_TEXELS ) {
		// fresh storage: the draws of the old one keep it until they are done
		glBufferData( GL_TEXTURE_BUFFER, bytes, NULL, GL_STREAM_DRAW );
		glTexBuffer( GL_TEXTURE_BUFFER, GL_R32UI, gles3LightMaskBuffer );
		gles3LightMaskUsed = 0;
	}
	const int first = gles3LightMaskUsed;
	const GLintptr offset = static_cast<GLintptr>( first ) * static_cast<GLintptr>( sizeof( unsigned int ) );
	const GLsizeiptr size = static_cast<GLsizeiptr>( count ) * static_cast<GLsizeiptr>( sizeof( unsigned int ) );
	void *mapped = glMapBufferRange( GL_TEXTURE_BUFFER, offset, size, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT );
	if ( mapped == NULL ) {
		glBufferSubData( GL_TEXTURE_BUFFER, offset, size, masks );
	} else {
		memcpy( mapped, masks, size );
		glUnmapBuffer( GL_TEXTURE_BUFFER );
	}
	gles3LightMaskUsed += count;
	return first;
}

/*
====================
Which lights, which surfaces
====================
*/
static bool RB_GLES3_LightInstanceable( const viewLight_t *vLight ) {
	const idMaterial *lightShader = vLight->lightShader;
	if ( lightShader == NULL || lightShader->IsFogLight() || lightShader->IsBlendLight() || lightShader->Spectrum() != 0 ) {
		return false;
	}
	if ( vLight->localInteractions == NULL && vLight->globalInteractions == NULL ) {
		return false;
	}
	if ( RB_GLES3_LightShadowMapped( vLight ) ) {
		// (the stencil holds the volumes of the casters its maps lack)
		return r_gles3LightInstancingShadowMaps.GetBool() && RB_GLES3_LightShadowInstanceable( vLight )
			&& ( !r_shadows.GetBool() || ( vLight->globalShadowMapStencilSupplements == NULL && vLight->localShadowMapStencilSupplements == NULL ) );
	}
	return !r_shadows.GetBool() || ( vLight->globalShadows == NULL && vLight->localShadows == NULL );
}

// the light's stages that light now
static int RB_GLES3_LightStagesOn( const viewLight_t *vLight ) {
	const idMaterial *lightShader = vLight->lightShader;
	int count = 0;
	for ( int i = 0; i < lightShader->GetNumStages(); i++ ) {
		if ( vLight->shaderRegisters[ lightShader->GetStage( i )->conditionRegister ] ) {
			count++;
		}
	}
	return count;
}

// The slots of the light's stages for the receivers of one of its maps (or all, without maps of their own): each its
// origin (w: 1 with a map), its S, T, Q and falloff planes, the world's, its texture matrix baked in, its colour (w: its
// images' layers, the projection's + 256 the falloff's) and its scissor, then the map's parms
static void RB_GLES3_AddLightSlots( const viewLight_t *vLight, bool local, bool mapped ) {
	float shadowData[GLES3_LIGHT_SHADOW_DATA_MAX * 4];
	int shadowVec4s = 0;
	gles3LightShadowTextures_t textures;
	memset( &textures, 0, sizeof( textures ) );
	const int shadow = mapped ? RB_GLES3_LightShadowData( vLight, local, shadowData, shadowVec4s, textures ) : 0;
	const idMaterial *lightShader = vLight->lightShader;
	for ( int s = 0; s < lightShader->GetNumStages(); s++ ) {
		const shaderStage_t *stage = lightShader->GetStage( s );
		if ( !vLight->shaderRegisters[ stage->conditionRegister ] ) {
			continue;
		}
		gles3LightSlot_t &slot = gles3LightSlots[ gles3NumLightSlots++ ];
		slot.vLight = vLight;
		slot.stage = stage;
		slot.local = local;
		slot.first = gles3NumLightData;
		slot.shadow = shadow;
		slot.textures = textures;
		if ( !RB_GLES3_LightImageLayer( stage->texture.image, slot.arrays[0], slot.layers[0] )
				|| !RB_GLES3_LightImageLayer( vLight->falloffImage, slot.arrays[1], slot.layers[1] ) ) {
			slot.arrays[0] = slot.arrays[1] = 0;
			slot.layers[0] = slot.layers[1] = 0;
		}
		idPlane planes[4];
		for ( int i = 0; i < 4; i++ ) {
			planes[i] = vLight->lightProject[i];
		}
		if ( stage->texture.hasMatrix ) {
			float matrix[16];
			RB_GetShaderTextureMatrix( vLight->shaderRegisters, &stage->texture, matrix );
			RB_GLES3_BakeTextureMatrixIntoTexgen( planes, matrix );
		}
		float *data = &gles3LightData[ gles3NumLightData * 4 ];
		data[0] = vLight->globalLightOrigin.x;
		data[1] = vLight->globalLightOrigin.y;
		data[2] = vLight->globalLightOrigin.z;
		data[3] = shadow != 0 ? 1.0f : 0.0f;
		for ( int i = 0; i < 4; i++ ) {
			memcpy( &data[ 4 + i * 4 ], planes[i].ToFloatPtr(), 4 * sizeof( float ) );
		}
		for ( int i = 0; i < 3; i++ ) {
			data[ 20 + i ] = backEnd.lightScale * vLight->shaderRegisters[ stage->color.registers[i] ];
		}
		data[23] = static_cast<float>( slot.layers[0] + 256 * slot.layers[1] );
		RB_GLES3_LightScissorRect( vLight->scissorRect, &data[24] );
		memcpy( &data[ GLES3_LIGHT_SHADOW_DATA * 4 ], shadowData, shadowVec4s * 4 * sizeof( float ) );
		gles3NumLightData += GLES3_LIGHT_SHADOW_DATA + shadowVec4s;
	}
}

// The positions in source's triangles of geo's: R_CreateLightTris keeps a light's triangles in the surface's order,
// so one walk finds them. False if they are not source's.
static bool RB_GLES3_PairTriangles( const srfTriangles_t *geo, gles3LightPair_t &pair ) {
	const srfTriangles_t *source = pair.source;
	const int sourceTris = source->numIndexes / 3;
	const int geoTris = geo->numIndexes / 3;
	pair.firstTri = -1;
	pair.numTris = sourceTris;
	if ( geo == source || ( geo->indexes == source->indexes && geo->numIndexes == source->numIndexes ) ) {
		return sourceTris > 0;
	}
	if ( geoTris <= 0 || geoTris > sourceTris || geo->indexes == NULL || source->indexes == NULL ) {
		return false;
	}
	R_GLES3_GrowArray( gles3LightPairTris, gles3LightPairTriCapacity, gles3NumLightPairTris, gles3NumLightPairTris + geoTris );
	int *out = gles3LightPairTris + gles3NumLightPairTris;
	const glIndex_t *s = source->indexes;
	int t = 0;
	for ( int k = 0; k < geoTris; k++ ) {
		const glIndex_t *g = geo->indexes + k * 3;
		while ( t < sourceTris && ( s[ t * 3 ] != g[0] || s[ t * 3 + 1 ] != g[1] || s[ t * 3 + 2 ] != g[2] ) ) {
			t++;
		}
		if ( t == sourceTris ) {
			return false;
		}
		out[k] = t++;
	}
	if ( geoTris < sourceTris ) {
		pair.firstTri = gles3NumLightPairTris;
		pair.numTris = geoTris;
		gles3NumLightPairTris += geoTris;
	}
	return true;
}

// the light / surface pair, if a light instance can draw it: its vertices in a vertex buffer of the cache (or the merged
// world's buffer), its triangles its source's
static bool RB_GLES3_AddLightPair( const drawSurf_t *surf, const viewLight_t *vLight, bool local, bool worldMerge ) {
	if ( !RB_GLES3_GroupableSurf( surf, true ) || ( !gles3LightsMixed && surf->geo->indexes == NULL )
			|| RB_GLES3_MaterialHasInteractionPrograms( surf->material ) || R_CelShadingSurfaceActive( surf ) ) {
		return false;
	}
	const srfTriangles_t *geo = surf->geo;
	gles3LightPair_t pair;
	memset( &pair, 0, sizeof( pair ) );
	pair.surf = surf;
	pair.vLight = vLight;
	pair.local = local;
	pair.worldBase = -1;
	pair.firstTri = -1;
	if ( gles3LightsMixed ) {
		pair.source = geo;
		if ( !RB_GLES3_GeoPlace( geo, pair.place ) ) {
			return false;
		}
	} else {
		const srfTriangles_t *worldTri = NULL;
		int base = 0;
		int firstIndex = 0;
		if ( worldMerge && RB_GLES3_WorldSurfPlace( geo, worldTri, base, firstIndex ) && worldTri->indexes != NULL ) {
			pair.source = worldTri;
			pair.worldBase = base;
			pair.firstId = firstIndex / 3;
		} else if ( RB_GLES3_GeometryInstanceable( geo ) ) {
			const srfTriangles_t *ambient = geo->ambientSurface;
			pair.source = ambient != NULL && ambient != geo && ambient->numVerts == geo->numVerts
				&& ambient->ambientCache == geo->ambientCache && ambient->indexes != NULL ? ambient : geo;
		} else {
			return false;
		}
		const int pairTris = gles3NumLightPairTris;
		if ( !RB_GLES3_PairTriangles( geo, pair ) ) {
			gles3NumLightPairTris = pairTris;
			return false;
		}
		gles3LightMaxId = Max( gles3LightMaxId, pair.firstId + pair.source->numIndexes / 3 );
	}
	R_GLES3_GrowArray( gles3LightPairs, gles3LightPairCapacity, gles3NumLightPairs, gles3NumLightPairs + 1 );
	gles3LightPairs[ gles3NumLightPairs++ ] = pair;
	return true;
}

/*
====================
The records
====================
*/
static int	gles3LightRecordingPair = -1;
static bool	gles3LightRecordingFailed = false;

static void RB_GLES3_RecordLightInteraction( const drawInteraction_t *din ) {
	const gles3LightPair_t &pair = gles3LightPairs[ gles3LightRecordingPair ];
	int slot = -1;
	for ( int i = 0; i < gles3NumLightSlots; i++ ) {
		if ( gles3LightSlots[i].vLight == pair.vLight && gles3LightSlots[i].stage == gles3DecomposedLightStage
				&& gles3LightSlots[i].local == pair.local ) {
			slot = i;
			break;
		}
	}
	if ( slot < 0 ) {
		gles3LightRecordingFailed = true;
		return;
	}
	R_GLES3_GrowArray( gles3LightRecords, gles3LightRecordCapacity, gles3NumLightRecords, gles3NumLightRecords + 1 );
	gles3LightRecord_t &record = gles3LightRecords[ gles3NumLightRecords++ ];
	record.din = *din;
	memcpy( record.stageDiffuse, gles3DecomposedDiffuse, sizeof( record.stageDiffuse ) );
	memcpy( record.stageSpecular, gles3DecomposedSpecular, sizeof( record.stageSpecular ) );
	record.pair = gles3LightRecordingPair;
	record.slot = slot;
	record.variant = ( din->alphaTestThreshold > 0.0f ? GLES3_VAR_ALPHA_TEST : 0 ) | ( gles3LightSlots[slot].arrays[0] != 0 ? GLES3_VAR_LIGHT_ARRAY : 0 )
		| gles3LightSlots[slot].shadow | R_GLES3_NormalMapVariant( din->bumpImage );
}

// the light's shadow map program and atlas
static int RB_GLES3_LightShadowKey( const gles3LightSlot_t &a, const gles3LightSlot_t &b ) {
	int c = R_GLES3_CompareInts( a.shadow, b.shadow );
	if ( c == 0 ) {
		c = a.textures.atlas != b.textures.atlas ? ( a.textures.atlas < b.textures.atlas ? -1 : 1 )
			: R_GLES3_CompareInts( a.textures.raw, b.textures.raw );
	}
	return c;
}

// what the draws of a surface state share: the vertices, the winding, the polygon offset, the interaction's images,
// matrices and specular, the arrays of the light's images
static int RB_GLES3_LightMaterialKey( const gles3LightRecord_t &a, const gles3LightRecord_t &b ) {
	const gles3LightPair_t &pa = gles3LightPairs[ a.pair ];
	const gles3LightPair_t &pb = gles3LightPairs[ b.pair ];
	int c;
	if ( gles3LightsMixed ) {
		c = R_GLES3_ComparePlaceBuffers( pa.place, pb.place );
	} else {
		c = R_GLES3_CompareInts( pa.worldBase >= 0 ? 0 : 1, pb.worldBase >= 0 ? 0 : 1 );
		if ( c == 0 && pa.worldBase < 0 ) {
			// a model surface (the render thread's copies of it known by what they copy)
			c = RB_GLES3_ComparePointers( pa.source->ambientCache, pb.source->ambientCache );
			if ( c == 0 ) {
				c = RB_GLES3_ComparePointers( R_GLES3_SourceTri( pa.source ), R_GLES3_SourceTri( pb.source ) );
			}
			if ( c == 0 ) {
				c = R_GLES3_CompareInts( pa.source->numIndexes, pb.source->numIndexes );
			}
		}
	}
	if ( c == 0 ) {
		const bool ra = R_SpaceWindsReflected( pa.surf->space );
		const bool rb = R_SpaceWindsReflected( pb.surf->space );
		c = ra == rb ? 0 : ( ra ? 1 : -1 );
	}
	if ( c == 0 && pa.surf->material != pb.surf->material ) {
		const bool oa = pa.surf->material->TestMaterialFlag( MF_POLYGONOFFSET );
		const bool ob = pb.surf->material->TestMaterialFlag( MF_POLYGONOFFSET );
		c = oa != ob ? ( oa ? 1 : -1 ) : oa ? R_GLES3_CompareFloats( pa.surf->material->GetPolygonOffset(), pb.surf->material->GetPolygonOffset() ) : 0;
	}
	if ( c == 0 && a.slot != b.slot ) {
		const gles3LightSlot_t &sa = gles3LightSlots[ a.slot ];
		const gles3LightSlot_t &sb = gles3LightSlots[ b.slot ];
		for ( int i = 0; i < 2 && c == 0; i++ ) {
			c = sa.arrays[i] != sb.arrays[i] ? ( sa.arrays[i] < sb.arrays[i] ? -1 : 1 ) : 0;
		}
	}
	const drawInteraction_t &da = a.din;
	const drawInteraction_t &db = b.din;
	const void *const ia[5] = { da.bumpImage, da.diffuseImage, da.specularImage, da.lightFalloffImage, da.lightImage };
	const void *const ib[5] = { db.bumpImage, db.diffuseImage, db.specularImage, db.lightFalloffImage, db.lightImage };
	// (the lights' images as layers of the same arrays: each instance names its own)
	const int images = gles3LightSlots[ a.slot ].arrays[0] != 0 ? 3 : 5;
	for ( int i = 0; i < images && c == 0; i++ ) {
		c = RB_GLES3_ComparePointers( ia[i], ib[i] );
	}
	if ( c == 0 ) {
		c = memcmp( da.bumpMatrix, db.bumpMatrix, sizeof( da.bumpMatrix ) );
	}
	if ( c == 0 ) {
		c = memcmp( da.diffuseMatrix, db.diffuseMatrix, sizeof( da.diffuseMatrix ) );
	}
	if ( c == 0 ) {
		c = memcmp( da.specularMatrix, db.specularMatrix, sizeof( da.specularMatrix ) );
	}
	if ( c == 0 ) {
		c = R_GLES3_CompareFloats( da.specularExponent, db.specularExponent );
	}
	if ( c == 0 ) {
		c = R_GLES3_CompareFloats( da.specularBrightness, db.specularBrightness );
	}
	if ( c == 0 ) {
		c = R_GLES3_CompareFloats( da.alphaTestThreshold, db.alphaTestThreshold );
	}
	return c;
}

// and what one draw does: the light's shadow too
static int RB_GLES3_LightDrawKey( const gles3LightRecord_t &a, const gles3LightRecord_t &b ) {
	const int c = RB_GLES3_LightMaterialKey( a, b );
	return c != 0 || a.slot == b.slot ? c : RB_GLES3_LightShadowKey( gles3LightSlots[ a.slot ], gles3LightSlots[ b.slot ] );
}

// an instance: the light stage, the space, the colours, the vertex colour, the scissor
static int RB_GLES3_LightInstanceKey( const gles3LightRecord_t &a, const gles3LightRecord_t &b ) {
	const drawSurf_t *sa = gles3LightPairs[ a.pair ].surf;
	const drawSurf_t *sb = gles3LightPairs[ b.pair ].surf;
	int c = R_GLES3_CompareInts( a.slot, b.slot );
	if ( c == 0 ) {
		c = R_GLES3_CompareInts( a.din.vertexColor, b.din.vertexColor );
	}
	if ( c == 0 && sa->space != sb->space ) {
		c = memcmp( sa->space->modelMatrix, sb->space->modelMatrix, sizeof( sa->space->modelMatrix ) );
	}
	if ( c == 0 ) {
		c = memcmp( a.din.diffuseColor.ToFloatPtr(), b.din.diffuseColor.ToFloatPtr(), 4 * sizeof( float ) );
	}
	if ( c == 0 ) {
		c = memcmp( a.din.specularColor.ToFloatPtr(), b.din.specularColor.ToFloatPtr(), 4 * sizeof( float ) );
	}
	if ( c == 0 ) {
		const int ra[4] = { sa->scissorRect.x1, sa->scissorRect.y1, sa->scissorRect.x2, sa->scissorRect.y2 };
		const int rb[4] = { sb->scissorRect.x1, sb->scissorRect.y1, sb->scissorRect.x2, sb->scissorRect.y2 };
		for ( int k = 0; k < 4 && c == 0; k++ ) {
			c = R_GLES3_CompareInts( ra[k], rb[k] );
		}
	}
	return c;
}

static int RB_GLES3_CompareLightRecords( const void *x, const void *y ) {
	const int ia = *static_cast<const int *>( x );
	const int ib = *static_cast<const int *>( y );
	const gles3LightRecord_t &a = gles3LightRecords[ia];
	const gles3LightRecord_t &b = gles3LightRecords[ib];
	// The program first: its draws together, whatever their materials. A surface state lit by lights with a shadow map
	// and without is two programs, and in the states' order the driver changed program at every other draw.
	int c = gles3LightProgramOrder ? R_GLES3_CompareInts( a.variant, b.variant ) : 0;
	if ( c == 0 ) {
		c = RB_GLES3_LightDrawKey( a, b );
	}
	if ( c == 0 && gles3LightsMixed ) {
		// the interactions of the same triangles together: one command's instances
		const gles3LightPair_t &pa = gles3LightPairs[ a.pair ];
		const gles3LightPair_t &pb = gles3LightPairs[ b.pair ];
		c = R_GLES3_ComparePlaces( pa.place, pb.place );
		if ( c == 0 ) {
			c = R_GLES3_CompareInts( pa.surf->geo->numIndexes, pb.surf->geo->numIndexes );
		}
	}
	if ( c == 0 ) {
		c = RB_GLES3_LightInstanceKey( a, b );
	}
	return c != 0 ? c : ia - ib;
}

/*
====================
A draw
====================
*/

// the pair's k-th triangle's id: its place in its source, past the source's first
static ID_INLINE int RB_GLES3_LightTriId( const gles3LightPair_t &pair, int k ) {
	return pair.firstId + ( pair.firstTri < 0 ? k : gles3LightPairTris[ pair.firstTri + k ] );
}

// whether the instance has a triangle of the record already (a stage set drawn twice: an instance of its own)
static bool RB_GLES3_LightRecordOverlaps( int record, int instance ) {
	const gles3LightPair_t &pair = gles3LightPairs[ gles3LightRecords[record].pair ];
	const unsigned int bit = 1u << instance;
	for ( int k = 0; k < pair.numTris; k++ ) {
		if ( gles3LightTriMasks[ RB_GLES3_LightTriId( pair, k ) ] & bit ) {
			return true;
		}
	}
	return false;
}

static void RB_GLES3_AddLightRecordTriangles( int record, int instance ) {
	const gles3LightPair_t &pair = gles3LightPairs[ gles3LightRecords[record].pair ];
	const unsigned int bit = 1u << instance;
	R_GLES3_GrowArray( gles3LightTris, gles3LightTriCapacity, gles3NumLightTris, gles3NumLightTris + pair.numTris );
	const int base = Max( pair.worldBase, 0 );
	for ( int k = 0; k < pair.numTris; k++ ) {
		const int t = pair.firstTri < 0 ? k : gles3LightPairTris[ pair.firstTri + k ];
		const int id = pair.firstId + t;
		if ( gles3LightTriMasks[id] == 0 ) {
			gles3LightTri_t &tri = gles3LightTris[ gles3NumLightTris++ ];
			tri.id = id;
			tri.indexes = pair.source->indexes + t * 3;
			tri.base = base;
		}
		gles3LightTriMasks[id] |= bit;
	}
}

static int RB_GLES3_LightTriOrder( const void *x, const void *y ) {
	return R_GLES3_CompareInts( static_cast<const gles3LightTri_t *>( x )->id, static_cast<const gles3LightTri_t *>( y )->id );
}

static void RB_GLES3_SetLightPolygonOffset( const idMaterial *material, bool on ) {
	if ( !material->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		return;
	}
	if ( on ) {
		glEnable( GL_POLYGON_OFFSET_FILL );
		glPolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * material->GetPolygonOffset() );
	} else {
		glDisable( GL_POLYGON_OFFSET_FILL );
	}
}

// the draw's records one at a time, as the per light draws would have drawn them
static void RB_GLES3_DrawLightRecordsAlone( const int *records, int count ) {
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | backEnd.depthFunc );
	for ( int i = 0; i < count; i++ ) {
		const gles3LightRecord_t &record = gles3LightRecords[ records[i] ];
		const gles3LightPair_t &pair = gles3LightPairs[ record.pair ];
		if ( !RB_GLES3_BindDrawVerts( pair.surf->geo, true ) ) {
			continue;
		}
		backEnd.vLight = const_cast<viewLight_t *>( pair.vLight );
		RB_GLES3_SetInteractionShadows( pair.vLight, pair.local, gles3LightSlots[ record.slot ].shadow != 0, 3.0f );
		RB_GLES3_SetSurfaceSpace( pair.surf );
		RB_GLES3_SetScissor( pair.surf->scissorRect );
		RB_GLES3_SetLightPolygonOffset( pair.surf->material, true );
		RB_GLES3_DrawInteraction( &record.din );
		RB_GLES3_SetLightPolygonOffset( pair.surf->material, false );
	}
	RB_GLES3_SetScissor( backEnd.viewDef->scissor );
}

// how a surface's vertex colour counts: 0 not at all, 1 modulating, -1 modulating inversely
static float RB_GLES3_VertexColorWeight( stageVertexColor_t vertexColor ) {
	return vertexColor == SVC_MODULATE ? 1.0f : vertexColor == SVC_INVERSE_MODULATE ? -1.0f : 0.0f;
}

// an instance: its model rows, its colours (the specular doubled, as RB_GLES3_DrawInteraction has it), its scissor, its
// light stage's place in the lights' data
static void RB_GLES3_LightInstanceRow( const gles3LightRecord_t &record, float *row ) {
	const drawSurf_t *surf = gles3LightPairs[ record.pair ].surf;
	R_GLES3_InstanceRows( surf->space->modelMatrix, row );
	memcpy( &row[12], record.din.diffuseColor.ToFloatPtr(), 4 * sizeof( float ) );
	for ( int k = 0; k < 4; k++ ) {
		row[ 16 + k ] = record.din.specularColor[k] * 2.0f;
	}
	RB_GLES3_LightScissorRect( surf->scissorRect, &row[20] );
	row[24] = static_cast<float>( gles3LightSlots[ record.slot ].first );
	row[25] = static_cast<float>( gles3LightSlots[ record.slot ].layers[0] );
	row[26] = static_cast<float>( gles3LightSlots[ record.slot ].layers[1] );
	row[27] = RB_GLES3_VertexColorWeight( record.din.vertexColor );
}

// the draw's program: shadowSlot's map program (NULL: none), slots the variant bits of a multi light draw's
static gles3Program_t *RB_GLES3_LightProgram( const gles3LightRecord_t &head, const gles3LightSlot_t *shadowSlot, bool masked, int slots ) {
	return R_GLES3_Program( GLES3_PROG_INTERACTION, GLES3_VAR_INSTANCED | GLES3_VAR_LIGHT_INSTANCES
		| ( masked ? GLES3_VAR_TRIANGLE_MASK : 0 ) | ( head.din.alphaTestThreshold > 0.0f ? GLES3_VAR_ALPHA_TEST : 0 )
		| ( gles3LightSlots[ head.slot ].arrays[0] != 0 ? GLES3_VAR_LIGHT_ARRAY : 0 )
		| ( shadowSlot != NULL ? shadowSlot->shadow : 0 ) | slots | R_GLES3_NormalMapVariant( head.din.bumpImage ) | RB_GLES3_EnhancedVariant() );
}

static void RB_GLES3_BindLightArray( int unit, GLuint array ) {
	GL_SelectTexture( unit );
	if ( backEnd.glState.tmu[unit].current2DArrayMap != static_cast<int>( array ) ) {
		R_BindTextureForDirectAccess( GL_TEXTURE_2D_ARRAY, array );
	}
}

// the world's space, the interaction's parms and images, the shadow atlas
static void RB_GLES3_SetLightDrawState( const gles3LightRecord_t &head, const gles3LightSlot_t *shadowSlot, gles3Program_t *program ) {
	const drawInteraction_t &din = head.din;
	const drawSurf_t *surf = gles3LightPairs[ head.pair ].surf;
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | backEnd.depthFunc );
	RB_SetSurfaceWinding( surf->space );
	RB_GLES3_SetInstancesSpace();
	backEnd.currentSpace = NULL;
	const idVec3 &viewOrigin = backEnd.viewDef->renderView.vieworg;
	R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, viewOrigin.x, viewOrigin.y, viewOrigin.z, 1.0f );
	R_GLES3_SetParm( RP_BUMP_MATRIX_S, din.bumpMatrix[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_BUMP_MATRIX_T, din.bumpMatrix[1].ToFloatPtr() );
	R_GLES3_SetParm( RP_DIFFUSE_MATRIX_S, din.diffuseMatrix[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_DIFFUSE_MATRIX_T, din.diffuseMatrix[1].ToFloatPtr() );
	R_GLES3_SetParm( RP_SPECULAR_MATRIX_S, din.specularMatrix[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_SPECULAR_MATRIX_T, din.specularMatrix[1].ToFloatPtr() );
	float specularParms[4];
	R_InteractionSpecularParms( din.specularExponent, din.specularBrightness, specularParms );
	R_GLES3_SetParm( RP_SPECULAR_PARMS, specularParms );
	R_GLES3_SetParm( RP_ALPHA_TEST, din.alphaTestThreshold, 0.0f, 0.0f, 0.0f );
	RB_GLES3_BindInteractionImage( 1, din.bumpImage );
	if ( gles3LightSlots[ head.slot ].arrays[0] != 0 ) {
		RB_GLES3_BindLightArray( 2, gles3LightSlots[ head.slot ].arrays[1] );
		RB_GLES3_BindLightArray( 3, gles3LightSlots[ head.slot ].arrays[0] );
	} else {
		RB_GLES3_BindInteractionImage( 2, din.lightFalloffImage );
		RB_GLES3_BindInteractionImage( 3, din.lightImage );
	}
	RB_GLES3_BindInteractionImage( 4, din.diffuseImage );
	RB_GLES3_BindInteractionImage( 5, din.specularImage );
	RB_GLES3_BindInteractionImage( 6, globalImages->specularTableImage );
	if ( shadowSlot != NULL ) {
		RB_GLES3_BindLightShadowTextures( shadowSlot->textures );
	}
	RB_GLES3_SetLightPolygonOffset( surf->material, true );
	R_GLES3_UseProgram( program );
	// (no glScissor of an instance's own: each keeps to its scissor in the fragment program, RB_GLES3_LightScissorRect)
}

// the instances of the draw being built in one draw (their triangles, the masks where an instance lacks some);
// false: nothing drawn
static bool RB_GLES3_DrawLightInstanceSet( void ) {
	const int instances = gles3NumLightInstances;
	const gles3LightRecord_t &head = gles3LightRecords[ gles3LightInstanceRecord[0] ];
	const gles3LightPair_t &headPair = gles3LightPairs[ head.pair ];
	const unsigned int full = instances >= 32 ? 0xffffffffu : ( 1u << instances ) - 1u;
	bool masked = false;
	for ( int i = 0; i < gles3NumLightTris && !masked; i++ ) {
		masked = gles3LightTriMasks[ gles3LightTris[i].id ] != full;
	}
	const bool world = headPair.worldBase >= 0;
	const gles3LightSlot_t *shadowSlot = gles3LightSlots[ head.slot ].shadow != 0 ? &gles3LightSlots[ head.slot ] : NULL;
	gles3Program_t *program = RB_GLES3_LightProgram( head, shadowSlot, masked, 0 );
	if ( program == NULL ) {
		return false;
	}
	if ( world ? !RB_GLES3_BindWorldVerts() : !RB_GLES3_BindDrawVerts( headPair.source, true ) ) {
		return false;
	}
	for ( int i = 0; i < instances; i++ ) {
		RB_GLES3_LightInstanceRow( gles3LightRecords[ gles3LightInstanceRecord[i] ], &gles3LightInstanceRows[ i * GLES3_LIGHT_INSTANCE_VEC4S * 4 ] );
	}
	RB_GLES3_SetLightDrawState( head, shadowSlot, program );

	// a model surface every instance lights whole: its own indexes
	const int sourceTris = headPair.source->numIndexes / 3;
	if ( !world && !masked && gles3NumLightTris == sourceTris ) {
		RB_GLES3_DrawElementsInstanced( headPair.source, gles3LightInstanceRows, instances, -1, GLES3_LIGHT_INSTANCE_VEC4S );
		gles3FrameStats.lightInstanceDraws++;
		RB_GLES3_SetLightPolygonOffset( headPair.surf->material, false );
		return true;
	}
	// the triangles in their source's order (a model surface's, or the world's index buffer's), in draws of at most
	// GLES3_LIGHT_MASK_TEXELS (gl_PrimitiveID counts each draw's from 0)
	qsort( gles3LightTris, gles3NumLightTris, sizeof( gles3LightTri_t ), RB_GLES3_LightTriOrder );
	for ( int first = 0; first < gles3NumLightTris; first += GLES3_LIGHT_MASK_TEXELS ) {
		const int count = Min( GLES3_LIGHT_MASK_TEXELS, gles3NumLightTris - first );
		R_GLES3_GrowArray( gles3LightIndexes, gles3LightIndexCapacity, 0, count * 3 );
		for ( int i = 0; i < count; i++ ) {
			const gles3LightTri_t &tri = gles3LightTris[ first + i ];
			const glIndex_t base = static_cast<glIndex_t>( tri.base );
			gles3LightIndexes[ i * 3 + 0 ] = tri.indexes[0] + base;
			gles3LightIndexes[ i * 3 + 1 ] = tri.indexes[1] + base;
			gles3LightIndexes[ i * 3 + 2 ] = tri.indexes[2] + base;
		}
		if ( masked ) {
			R_GLES3_GrowArray( gles3LightMasks, gles3LightMaskCapacity, 0, count );
			for ( int i = 0; i < count; i++ ) {
				gles3LightMasks[i] = gles3LightTriMasks[ gles3LightTris[ first + i ].id ];
			}
			const int texel = RB_GLES3_StreamLightMasks( gles3LightMasks, count );
			if ( texel < 0 ) {
				continue;	// (cannot be: count is at most the buffer)
			}
			R_GLES3_SetParm( RP_USER_0, static_cast<float>( texel ), 0.0f, 0.0f, 0.0f );
			gles3FrameStats.lightInstanceMasked++;
		}
		RB_GLES3_DrawIndexesInstanced( gles3LightIndexes, count * 3, gles3LightInstanceRows, instances, GLES3_LIGHT_INSTANCE_VEC4S );
		gles3FrameStats.lightInstanceDraws++;
	}
	RB_GLES3_SetLightPolygonOffset( headPair.surf->material, false );
	return true;
}

// the draw being built: drawn, then emptied
static void RB_GLES3_FlushLightInstanceSet( void ) {
	if ( gles3NumLightInstances > 0 && !RB_GLES3_DrawLightInstanceSet() ) {
		RB_GLES3_DrawLightRecordsAlone( gles3LightDrawRecords, gles3NumLightDrawRecords );
	}
	for ( int i = 0; i < gles3NumLightTris; i++ ) {
		gles3LightTriMasks[ gles3LightTris[i].id ] = 0;
	}
	gles3NumLightTris = 0;
	gles3NumLightDrawRecords = 0;
	gles3NumLightInstances = 0;
}

// the records order[first, last) of one draw key, one geometry's: their instances, 32 a draw
static void RB_GLES3_DrawLightGroup( int first, int last ) {
	for ( int i = first; i < last; i++ ) {
		const int record = gles3LightOrder[i];
		// the instance of the record before, unless the record's own differs or that one has triangles of it
		const bool joins = i > first && gles3NumLightInstances > 0
			&& RB_GLES3_LightInstanceKey( gles3LightRecords[ gles3LightOrder[ i - 1 ] ], gles3LightRecords[record] ) == 0
			&& !RB_GLES3_LightRecordOverlaps( record, gles3NumLightInstances - 1 );
		if ( !joins ) {
			if ( gles3NumLightInstances == GLES3_LIGHT_DRAW_INSTANCES ) {
				RB_GLES3_FlushLightInstanceSet();
			}
			gles3LightInstanceRecord[ gles3NumLightInstances++ ] = record;
		}
		RB_GLES3_AddLightRecordTriangles( record, gles3NumLightInstances - 1 );
		R_GLES3_GrowArray( gles3LightDrawRecords, gles3LightDrawRecordCapacity, gles3NumLightDrawRecords, gles3NumLightDrawRecords + 1 );
		gles3LightDrawRecords[ gles3NumLightDrawRecords++ ] = record;
	}
	RB_GLES3_FlushLightInstanceSet();
}

// the records order[first, last) of one draw key, any geometry's: a command the triangles of an interaction, an instance a
// light stage and space of those of the same triangles
static void RB_GLES3_DrawMixedLightGroup( int first, int last ) {
	const gles3LightRecord_t &head = gles3LightRecords[ gles3LightOrder[first] ];
	const gles3LightPair_t &headPair = gles3LightPairs[ head.pair ];
	const gles3LightSlot_t *shadowSlot = gles3LightSlots[ head.slot ].shadow != 0 ? &gles3LightSlots[ head.slot ] : NULL;
	gles3Program_t *program = RB_GLES3_LightProgram( head, shadowSlot, false, 0 );
	if ( program == NULL ) {
		RB_GLES3_DrawLightRecordsAlone( gles3LightOrder + first, last - first );
		return;
	}
	RB_GLES3_SetLightDrawState( head, shadowSlot, program );
	RB_GLES3_BeginBatch( headPair.place, GLES3_LIGHT_INSTANCE_VEC4S );
	for ( int i = first; i < last; ) {
		const gles3LightPair_t &pair = gles3LightPairs[ gles3LightRecords[ gles3LightOrder[i] ].pair ];
		int run = 0;
		do {
			RB_GLES3_LightInstanceRow( gles3LightRecords[ gles3LightOrder[ i + run ] ], RB_GLES3_BatchInstances( 1 ) );
			run++;
		} while ( i + run < last && R_GLES3_SameTriangles( pair.surf->geo, pair.place,
			gles3LightPairs[ gles3LightRecords[ gles3LightOrder[ i + run ] ].pair ].surf->geo,
			gles3LightPairs[ gles3LightRecords[ gles3LightOrder[ i + run ] ].pair ].place ) );
		RB_GLES3_BatchCommand( pair.surf->geo, pair.place );
		i += run;
	}
	const int drawn = gles3FrameStats.mixedDraws;
	RB_GLES3_EndBatch();
	gles3FrameStats.lightInstanceDraws += gles3FrameStats.mixedDraws - drawn;
	RB_GLES3_SetLightPolygonOffset( headPair.surf->material, false );
}

/*
===============================================================================

	Multi light draws (r_gles3LightBatching)

	A surface in reach of four lights is drawn four times, each time with its
	normal, diffuse and specular maps read again and blended again. Here it is
	drawn once: a command's instance names up to four light stages (the
	program's LIGHT_SLOTS variants), and the fragment program adds them up.

	Every triangle is lit by exactly the lights that light it one at a time
	(R_CreateLightTris leaves out those facing away and those out of reach): one
	walk over a surface's triangles gives each the lights that have it, and the
	triangles of the same lights are one command, whose lights go four to an
	instance. What the walk finds is kept while the lights' lists last
	(gles3Partitions), the lists it makes in the pool: a still light costs no
	walk and no stream. One with a shadow map goes with others of its kind and atlas
	(one map program, one atlas a draw); those without fill the places left.

	What it may not do is cost draws, as it did before (2026-12-12: 1613 a
	frame against 1490, each surface and set of lights a draw of its own, out
	of reach of the world's merge and the instances). The commands of a surface
	state's draws differ in their program alone: how many slots it has (a
	program pays for its slots in registers whether they are used or not, so
	not every draw gets four) and its shadow kind. Where that makes more draws
	than the state has one light at a time, the cheapest to join is drawn with
	a larger program, its empty slots the page's first light, which lights
	nothing. So a state never has more draws with it than without, and one
	whose surfaces no two lights share is drawn without.

	The old multi light draws lost whole triangles on an Adreno 830 (its own
	driver) when the world was merged and the lights had shadow maps; why was
	never found. They drew from each surface's own buffers over a depth pass
	from the merged world's, with a program and uniforms of their own for every
	draw. Here the depth pass, the single light draws and these read the same
	buffers (the pool), these through the single light draws' program, their
	lights out of the same block, written once.

	A page's draws are planned a surface state at a time and drawn a program at
	a time (2026-12-31): in the states' order the slot counts and shadow kinds
	had the driver change program at nearly every draw. Lists that do not last
	(an animated model's, made anew each frame) are not walked any more: they
	are lit one light at a time, as without this.

===============================================================================
*/
// Off by default. It gives the GPU a fifth fewer lit triangles (stand, shadow maps, 48 views: 393 thousand to 309) and
// costs the back end's thread a fifth more for the lights, 7 % of its whole frame there: every surface state planned,
// a fifth more commands. Which side wins is the device's; one whose frames wait for its CPU loses with it.
idCVar r_gles3LightBatching( "r_gles3LightBatching", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: a surface lit by several lights without stencil shadows is drawn once for up to four of them "
	"(with r_gles3LightInstancing, where multi draws take different geometry: r_gles3GeometryPool)" );

static const int GLES3_MULTI_SLOTS = 4;
static const int GLES3_MULTI_INSTANCE_VEC4S = 6;	// model rows, diffuse and vertex colour, specular, the slots' lights

struct gles3MultiItem_t {
	int		records[GLES3_MULTI_SLOTS];
	int		count;			// the slots it fills
	int		shadowRecord;	// one of them whose light has a shadow map: the draw's shadow program and atlas; -1: none
	int		firstIndex;		// its own index list's in gles3MultiIndexes or (kept) gles3PartitionIndexes; -1: its first record's surface's
	int		numIndexes;
	bool	kept;
	int		poolFirst;		// its list's first in the pool; -1: streamed
	int		draw;			// into gles3MultiDraws
};

struct gles3MultiDraw_t {
	int		slots;
	int		shadowRecord;
	int		indexes;		// what its items draw
	int		mergedInto;		// another draw; -1: it draws
	gles3Program_t *program;	// what it draws with (RB_GLES3_PlanMultiLights)
};

static gles3MultiItem_t *	gles3MultiItems = NULL;		// grown, never freed
static int					gles3MultiItemCapacity = 0;
static int					gles3NumMultiItems = 0;
static glIndex_t *			gles3MultiIndexes = NULL;
static int					gles3MultiIndexCapacity = 0;
static int					gles3NumMultiIndexes = 0;
static unsigned int *		gles3MultiMasks = NULL;		// a surface's triangles: the records that light each
static int					gles3MultiMaskCapacity = 0;
static int *				gles3MultiOrder = NULL;
static int					gles3MultiOrderCapacity = 0;
static gles3MultiDraw_t		gles3MultiDraws[256];
static int					gles3NumMultiDraws = 0;

// a page's draws: planned a surface state at a time (RB_GLES3_PlanMultiLights), drawn a program at a time
// (RB_GLES3_DrawMultiPage)
struct gles3MultiPageDraw_t {
	gles3Program_t *	program;
	int				record;			// what its state is set up with
	bool			shadowed;		// record's light has the draw's shadow map
	int				slots;
	int				firstOrder;		// its items, in gles3MultiOrder
	int				numOrder;
};
static gles3MultiPageDraw_t *	gles3MultiPageDraws = NULL;	// grown, never freed
static int							gles3MultiPageDrawCapacity = 0;
static int							gles3NumMultiPageDraws = 0;
static int *						gles3MultiDrawOrder = NULL;
static int							gles3MultiDrawOrderCapacity = 0;
static int							gles3NumMultiOrder = 0;			// the page's items in gles3MultiOrder
static int							gles3MultiGroupFirst = 0;		// the first item of the surface state being planned
static int *						gles3MultiEnds = NULL;			// where each of its surfaces' records end
static int							gles3MultiEndCapacity = 0;

// the records of one surface where it stands: the same vertexes, space and stage colours
static int RB_GLES3_MultiSurfaceKey( const gles3LightRecord_t &a, const gles3LightRecord_t &b ) {
	const gles3LightPair_t &pa = gles3LightPairs[ a.pair ];
	const gles3LightPair_t &pb = gles3LightPairs[ b.pair ];
	int c = R_GLES3_CompareInts( pa.place.baseVertex, pb.place.baseVertex );
	if ( c == 0 && pa.surf->space != pb.surf->space ) {
		c = memcmp( pa.surf->space->modelMatrix, pb.surf->space->modelMatrix, sizeof( pa.surf->space->modelMatrix ) );
	}
	if ( c == 0 ) {
		c = R_GLES3_CompareInts( a.din.vertexColor, b.din.vertexColor );
	}
	if ( c == 0 ) {
		c = memcmp( a.stageDiffuse, b.stageDiffuse, sizeof( a.stageDiffuse ) );
	}
	if ( c == 0 ) {
		c = memcmp( a.stageSpecular, b.stageSpecular, sizeof( a.stageSpecular ) );
	}
	return c;
}

static int RB_GLES3_CompareMultiRecords( const void *x, const void *y ) {
	const int ia = *static_cast<const int *>( x );
	const int ib = *static_cast<const int *>( y );
	int c = RB_GLES3_LightMaterialKey( gles3LightRecords[ia], gles3LightRecords[ib] );
	if ( c == 0 ) {
		c = RB_GLES3_MultiSurfaceKey( gles3LightRecords[ia], gles3LightRecords[ib] );
	}
	if ( c == 0 ) {
		// the lights of one shadow kind and atlas together, those without a map last: they fill the places left
		const gles3LightSlot_t &sa = gles3LightSlots[ gles3LightRecords[ia].slot ];
		const gles3LightSlot_t &sb = gles3LightSlots[ gles3LightRecords[ib].slot ];
		c = R_GLES3_CompareInts( sa.shadow == 0 ? 1 : 0, sb.shadow == 0 ? 1 : 0 );
		if ( c == 0 ) {
			c = RB_GLES3_LightShadowKey( sa, sb );
		}
	}
	return c != 0 ? c : ia - ib;
}

// triangles of the same lights: the records of a surface (a bit each) and their list
struct gles3LightRun_t {
	unsigned int	mask;
	int				firstIndex;		// as gles3MultiItem_t's
	int				numIndexes;
	bool			kept;
	int				poolFirst;
};

/*
====================
The partitions kept from frame to frame: what lights which of a surface's
triangles, known by the lights' index blocks in their order (their serials,
which no other block ever has). All of them go when the pool starts over, and
when there are too many: lights that moved on leave theirs behind.
====================
*/
struct gles3Partition_t {
	uint64		key;			// 0: free
	int			firstRun;
	int			numRuns;
};
static const int			GLES3_PARTITIONS = 16384;				// half full at most
static const int			GLES3_PARTITION_INDEXES = 1024 * 1024;
static gles3Partition_t *	gles3Partitions = NULL;					// grown, never freed
static int					gles3NumPartitions = 0;
static gles3LightRun_t *	gles3PartitionRuns = NULL;
static int					gles3PartitionRunCapacity = 0;
static int					gles3NumPartitionRuns = 0;
static glIndex_t *			gles3PartitionIndexes = NULL;
static int					gles3PartitionIndexCapacity = 0;
static int					gles3NumPartitionIndexes = 0;
static int					gles3PartitionEpoch = -1;

// before a page's: no partition goes while its items are being drawn
static void RB_GLES3_BeginPartitions( void ) {
	if ( gles3Partitions == NULL ) {
		gles3Partitions = static_cast<gles3Partition_t *>( Mem_Alloc( GLES3_PARTITIONS * sizeof( gles3Partition_t ), MA_RENDER ) );
		gles3PartitionEpoch = -1;
	}
	if ( gles3PartitionEpoch != RB_GLES3_PoolEpoch() || gles3NumPartitions > GLES3_PARTITIONS / 2 || gles3NumPartitionIndexes > GLES3_PARTITION_INDEXES ) {
		memset( gles3Partitions, 0, GLES3_PARTITIONS * sizeof( gles3Partition_t ) );
		gles3NumPartitions = 0;
		gles3NumPartitionRuns = 0;
		gles3NumPartitionIndexes = 0;
		gles3PartitionEpoch = RB_GLES3_PoolEpoch();
	}
}

// the records' partition, or the free place for it; NULL: a list of theirs does not last, or there is no place left
static gles3Partition_t *RB_GLES3_FindPartition( const int *order, int count, uint64 &key ) {
	key = 0x9E3779B97F4A7C15ull ^ static_cast<uint64>( count );
	for ( int i = 0; i < count; i++ ) {
		const gles3LightPair_t &pair = gles3LightPairs[ gles3LightRecords[ order[i] ].pair ];
		if ( pair.place.ibo == 0 || pair.place.ibo != RB_GLES3_PoolIndexBuffer() || pair.surf->geo->indexCache == NULL ) {
			return NULL;
		}
		key ^= pair.surf->geo->indexCache->serial;
		key *= 0xD6E8FEB86659FD93ull;
		key ^= key >> 32;
	}
	key |= 1;
	if ( gles3NumPartitions >= GLES3_PARTITIONS - 1024 ) {
		return NULL;
	}
	int slot = static_cast<int>( key >> 40 ) & ( GLES3_PARTITIONS - 1 );
	while ( gles3Partitions[slot].key != 0 && gles3Partitions[slot].key != key ) {
		slot = ( slot + 1 ) & ( GLES3_PARTITIONS - 1 );
	}
	return &gles3Partitions[slot];
}

static void RB_GLES3_KeepPartition( gles3Partition_t &partition, uint64 key, const gles3LightRun_t *runs, int numRuns ) {
	partition.key = key;
	partition.firstRun = gles3NumPartitionRuns;
	partition.numRuns = numRuns;
	gles3NumPartitions++;
	R_GLES3_GrowArray( gles3PartitionRuns, gles3PartitionRunCapacity, gles3NumPartitionRuns, gles3NumPartitionRuns + numRuns );
	for ( int r = 0; r < numRuns; r++ ) {
		gles3LightRun_t &run = gles3PartitionRuns[ gles3NumPartitionRuns++ ];
		run = runs[r];
		if ( run.firstIndex >= 0 ) {
			R_GLES3_GrowArray( gles3PartitionIndexes, gles3PartitionIndexCapacity, gles3NumPartitionIndexes, gles3NumPartitionIndexes + run.numIndexes );
			memcpy( gles3PartitionIndexes + gles3NumPartitionIndexes, gles3MultiIndexes + run.firstIndex, run.numIndexes * sizeof( glIndex_t ) );
			run.firstIndex = gles3NumPartitionIndexes;
			run.kept = true;
			gles3NumPartitionIndexes += run.numIndexes;
		}
	}
}

static void RB_GLES3_AddMultiItem( const int *records, int count, int shadowRecord, const gles3LightRun_t &run ) {
	R_GLES3_GrowArray( gles3MultiItems, gles3MultiItemCapacity, gles3NumMultiItems, gles3NumMultiItems + 1 );
	gles3MultiItem_t &item = gles3MultiItems[ gles3NumMultiItems++ ];
	for ( int i = 0; i < GLES3_MULTI_SLOTS; i++ ) {
		item.records[i] = i < count ? records[i] : -1;
	}
	item.count = count;
	item.shadowRecord = shadowRecord;
	item.firstIndex = run.firstIndex;
	item.numIndexes = run.numIndexes;
	item.kept = run.kept;
	item.poolFirst = run.poolFirst;
	item.draw = -1;
}

// the run's triangles lit by the records order[its mask's bits], four lights an instance
static void RB_GLES3_AddMultiItems( const int *order, int count, const gles3LightRun_t &run ) {
	int mapped[32];
	int numMapped = 0;
	int unmapped[32];
	int numUnmapped = 0;
	for ( int i = 0; i < count; i++ ) {
		if ( run.mask & ( 1u << i ) ) {
			if ( gles3LightSlots[ gles3LightRecords[ order[i] ].slot ].shadow != 0 ) {
				mapped[ numMapped++ ] = order[i];
			} else {
				unmapped[ numUnmapped++ ] = order[i];
			}
		}
	}
	int nextUnmapped = 0;
	for ( int first = 0; first < numMapped; ) {
		int records[GLES3_MULTI_SLOTS];
		int n = 0;
		const gles3LightSlot_t &head = gles3LightSlots[ gles3LightRecords[ mapped[first] ].slot ];
		const int shadowRecord = mapped[first];
		while ( n < GLES3_MULTI_SLOTS && first < numMapped
				&& RB_GLES3_LightShadowKey( head, gles3LightSlots[ gles3LightRecords[ mapped[first] ].slot ] ) == 0 ) {
			records[ n++ ] = mapped[ first++ ];
		}
		while ( n < GLES3_MULTI_SLOTS && nextUnmapped < numUnmapped ) {
			records[ n++ ] = unmapped[ nextUnmapped++ ];
		}
		RB_GLES3_AddMultiItem( records, n, shadowRecord, run );
	}
	while ( nextUnmapped < numUnmapped ) {
		const int n = Min( GLES3_MULTI_SLOTS, numUnmapped - nextUnmapped );
		RB_GLES3_AddMultiItem( unmapped + nextUnmapped, n, -1, run );
		nextUnmapped += n;
	}
}

/*
====================
RB_GLES3_PartitionSurface

The surface's triangles by the lights that light them: a run for the triangles
of the same records, in the surface's order. A record whose triangles are not
the surface's keeps its own list. The runs; 0: more sets of lights than that.
====================
*/
static const int GLES3_LIGHT_RUNS = 256;

static int RB_GLES3_PartitionSurface( const int *order, int count, gles3LightRun_t *runs ) {
	// the triangles of the surface the lights' lists are of
	const srfTriangles_t *geo = gles3LightPairs[ gles3LightRecords[ order[0] ].pair ].surf->geo;
	const srfTriangles_t *source = geo->ambientSurface != NULL && geo->ambientSurface->indexes != NULL
		&& geo->ambientSurface->numVerts == geo->numVerts ? geo->ambientSurface : NULL;
	const int sourceTris = source != NULL ? source->numIndexes / 3 : 0;
	int numRuns = 0;
	if ( sourceTris > 0 ) {
		R_GLES3_GrowArray( gles3MultiMasks, gles3MultiMaskCapacity, 0, sourceTris );
		memset( gles3MultiMasks, 0, sourceTris * sizeof( unsigned int ) );
	}
	for ( int i = 0; i < count; i++ ) {
		gles3LightPair_t pair = gles3LightPairs[ gles3LightRecords[ order[i] ].pair ];
		pair.source = source;
		gles3NumLightPairTris = 0;
		if ( sourceTris == 0 || pair.surf->geo->indexes == NULL || !RB_GLES3_PairTriangles( pair.surf->geo, pair ) ) {
			gles3LightRun_t &run = runs[ numRuns++ ];		// a list that is none of the surface's
			run.mask = 1u << i;
			run.firstIndex = -1;
			run.numIndexes = pair.surf->geo->numIndexes;
			run.kept = false;
			run.poolFirst = -1;
			continue;
		}
		for ( int k = 0; k < pair.numTris; k++ ) {
			gles3MultiMasks[ pair.firstTri < 0 ? k : gles3LightPairTris[ pair.firstTri + k ] ] |= 1u << i;
		}
	}
	const int firstOfMasks = numRuns;
	int last = -1;
	int total = 0;
	for ( int t = 0; t < sourceTris; t++ ) {
		const unsigned int mask = gles3MultiMasks[t];
		if ( mask == 0 ) {
			continue;
		}
		if ( last < 0 || runs[last].mask != mask ) {
			for ( last = firstOfMasks; last < numRuns && runs[last].mask != mask; last++ ) {
			}
			if ( last == numRuns ) {
				if ( numRuns == GLES3_LIGHT_RUNS ) {
					return 0;
				}
				runs[ numRuns ].mask = mask;
				runs[ numRuns ].numIndexes = 0;
				runs[ numRuns ].kept = false;
				runs[ numRuns ].poolFirst = -1;
				numRuns++;
			}
		}
		runs[last].numIndexes += 3;
		total += 3;
	}
	R_GLES3_GrowArray( gles3MultiIndexes, gles3MultiIndexCapacity, gles3NumMultiIndexes, gles3NumMultiIndexes + total );
	static int next[GLES3_LIGHT_RUNS];
	for ( int r = firstOfMasks; r < numRuns; r++ ) {
		runs[r].firstIndex = next[r] = gles3NumMultiIndexes;
		gles3NumMultiIndexes += runs[r].numIndexes;
	}
	last = -1;
	for ( int t = 0; t < sourceTris; t++ ) {
		const unsigned int mask = gles3MultiMasks[t];
		if ( mask == 0 ) {
			continue;
		}
		if ( last < 0 || runs[last].mask != mask ) {
			for ( last = firstOfMasks; runs[last].mask != mask; last++ ) {
			}
		}
		memcpy( &gles3MultiIndexes[ next[last] ], &source->indexes[ t * 3 ], 3 * sizeof( glIndex_t ) );
		next[last] += 3;
	}
	return numRuns;
}

// one surface's records: each of its triangles with the lights that light it
static void RB_GLES3_AddMultiSurface( const int *order, int count ) {
	if ( count > 32 ) {
		RB_GLES3_AddMultiSurface( order, 32 );		// (a bit a record: the others on their own)
		RB_GLES3_AddMultiSurface( order + 32, count - 32 );
		return;
	}
	const gles3LightPair_t &head = gles3LightPairs[ gles3LightRecords[ order[0] ].pair ];
	bool same = true;
	for ( int i = 1; i < count && same; i++ ) {
		const gles3LightPair_t &pair = gles3LightPairs[ gles3LightRecords[ order[i] ].pair ];
		same = R_GLES3_SameTriangles( head.surf->geo, head.place, pair.surf->geo, pair.place );
	}
	if ( same ) {
		gles3LightRun_t whole;
		whole.mask = count >= 32 ? 0xffffffffu : ( 1u << count ) - 1u;
		whole.firstIndex = -1;
		whole.numIndexes = head.surf->geo->numIndexes;
		whole.kept = false;
		whole.poolFirst = -1;
		RB_GLES3_AddMultiItems( order, count, whole );
		return;
	}
	uint64 key = 0;
	gles3Partition_t *partition = RB_GLES3_FindPartition( order, count, key );
	if ( partition != NULL && partition->key == 0 ) {
		// walked once while its lights' lists last (no runs: more sets of lights than a walk takes, and kept as that)
		static gles3LightRun_t runs[GLES3_LIGHT_RUNS + 32];
		gles3NumMultiIndexes = 0;
		const int numRuns = RB_GLES3_PartitionSurface( order, count, runs );
		RB_GLES3_KeepPartition( *partition, key, runs, numRuns );
	}
	if ( partition == NULL || partition->numRuns == 0 ) {
		// Each light by itself. Lists that do not last (an animated model's, made anew every frame) are not walked: the
		// walk and its lists streamed again every frame were 14 us a surface on the stand, 40 % of what the planning
		// of a view cost, for a few surfaces of it.
		for ( int i = 0; i < count; i++ ) {
			RB_GLES3_AddMultiSurface( order + i, 1 );
		}
		return;
	}
	for ( int r = 0; r < partition->numRuns; r++ ) {
		gles3LightRun_t &run = gles3PartitionRuns[ partition->firstRun + r ];
		if ( run.kept && run.poolFirst < 0 ) {
			run.poolFirst = RB_GLES3_PoolIndexes( gles3PartitionIndexes + run.firstIndex, run.numIndexes );
		}
		RB_GLES3_AddMultiItems( order, count, run );
	}
}

static bool RB_GLES3_SameMultiShadow( int recordA, int recordB ) {
	return RB_GLES3_LightShadowKey( gles3LightSlots[ gles3LightRecords[recordA].slot ], gles3LightSlots[ gles3LightRecords[recordB].slot ] ) == 0;
}

// what a pixel costs with the draw's program, roughly: its slots, a slot with a shadow map several times one without
static float RB_GLES3_MultiDrawCost( int slots, bool shadow ) {
	return 1.0f + static_cast<float>( slots ) * ( shadow ? 3.0f : 1.0f );
}

/*
====================
RB_GLES3_PlanMultiDraws

The draws of a surface state's items: one for each slot count and shadow
kind, then joined while there are more of them than limit. A draw joins one
whose program can draw it: its shadow kind, or any for items without maps;
the slots the larger's. Items without maps in a draw with them need two slots
at least: the program of one light reads a map for every instance, the slots'
only where the light has one.
====================
*/
static int RB_GLES3_JoinedMultiSlots( const gles3MultiDraw_t &from, const gles3MultiDraw_t &into ) {
	const int slots = Max( from.slots, into.slots );
	return from.shadowRecord < 0 && into.shadowRecord >= 0 ? Max( slots, 2 ) : slots;
}

static void RB_GLES3_PlanMultiDraws( int limit ) {
	gles3NumMultiDraws = 0;
	const int maxDraws = static_cast<int>( sizeof( gles3MultiDraws ) / sizeof( gles3MultiDraws[0] ) );
	for ( int i = gles3MultiGroupFirst; i < gles3NumMultiItems; i++ ) {
		gles3MultiItem_t &item = gles3MultiItems[i];
		int d = 0;
		for ( ; d < gles3NumMultiDraws; d++ ) {
			const gles3MultiDraw_t &draw = gles3MultiDraws[d];
			if ( draw.slots == item.count && ( draw.shadowRecord < 0 ) == ( item.shadowRecord < 0 )
					&& ( item.shadowRecord < 0 || RB_GLES3_SameMultiShadow( draw.shadowRecord, item.shadowRecord ) ) ) {
				break;
			}
		}
		if ( d == gles3NumMultiDraws ) {
			if ( gles3NumMultiDraws == maxDraws ) {
				d = maxDraws - 1;	// (cannot be: four slot counts of a few atlases)
			} else {
				gles3MultiDraw_t &draw = gles3MultiDraws[ gles3NumMultiDraws++ ];
				draw.slots = item.count;
				draw.shadowRecord = item.shadowRecord;
				draw.indexes = 0;
				draw.mergedInto = -1;
			}
		}
		item.draw = d;
		gles3MultiDraws[d].indexes += item.numIndexes;
	}
	for ( int live = gles3NumMultiDraws; live > limit; live-- ) {
		int bestFrom = -1;
		int bestInto = -1;
		float bestCost = 0.0f;
		for ( int a = 0; a < gles3NumMultiDraws; a++ ) {
			for ( int b = 0; b < gles3NumMultiDraws; b++ ) {
				const gles3MultiDraw_t &from = gles3MultiDraws[a];
				const gles3MultiDraw_t &into = gles3MultiDraws[b];
				if ( a == b || from.mergedInto >= 0 || into.mergedInto >= 0
						|| ( from.shadowRecord >= 0 && ( into.shadowRecord < 0 || !RB_GLES3_SameMultiShadow( from.shadowRecord, into.shadowRecord ) ) ) ) {
					continue;
				}
				const int slots = RB_GLES3_JoinedMultiSlots( from, into );
				const float program = RB_GLES3_MultiDrawCost( slots, into.shadowRecord >= 0 );
				const float cost = from.indexes * ( program - RB_GLES3_MultiDrawCost( from.slots, from.shadowRecord >= 0 ) )
					+ into.indexes * ( program - RB_GLES3_MultiDrawCost( into.slots, into.shadowRecord >= 0 ) );
				if ( bestFrom < 0 || cost < bestCost ) {
					bestFrom = a;
					bestInto = b;
					bestCost = cost;
				}
			}
		}
		if ( bestFrom < 0 ) {
			break;
		}
		gles3MultiDraws[bestFrom].mergedInto = bestInto;
		gles3MultiDraws[bestInto].slots = RB_GLES3_JoinedMultiSlots( gles3MultiDraws[bestFrom], gles3MultiDraws[bestInto] );
		gles3MultiDraws[bestInto].indexes += gles3MultiDraws[bestFrom].indexes;
	}
	for ( int i = gles3MultiGroupFirst; i < gles3NumMultiItems; i++ ) {
		while ( gles3MultiDraws[ gles3MultiItems[i].draw ].mergedInto >= 0 ) {
			gles3MultiItems[i].draw = gles3MultiDraws[ gles3MultiItems[i].draw ].mergedInto;
		}
	}
}

static int RB_GLES3_CompareMultiItems( const void *x, const void *y ) {
	const int ia = *static_cast<const int *>( x );
	const int ib = *static_cast<const int *>( y );
	const gles3MultiItem_t &a = gles3MultiItems[ia];
	const gles3MultiItem_t &b = gles3MultiItems[ib];
	int c = R_GLES3_CompareInts( a.draw, b.draw );
	if ( c == 0 ) {
		// the whole surfaces of the same triangles together: one command's instances
		c = R_GLES3_CompareInts( a.kept, b.kept );
	}
	if ( c == 0 ) {
		c = R_GLES3_CompareInts( a.firstIndex, b.firstIndex );
	}
	if ( c == 0 ) {
		const gles3LightPair_t &pa = gles3LightPairs[ gles3LightRecords[ a.records[0] ].pair ];
		const gles3LightPair_t &pb = gles3LightPairs[ gles3LightRecords[ b.records[0] ].pair ];
		c = R_GLES3_ComparePlaces( pa.place, pb.place );
		if ( c == 0 ) {
			c = R_GLES3_CompareInts( pa.surf->geo->numIndexes, pb.surf->geo->numIndexes );
		}
	}
	return c != 0 ? c : ia - ib;
}

static void RB_GLES3_MultiInstanceRow( const gles3MultiItem_t &item, bool single, float *row ) {
	const gles3LightRecord_t &record = gles3LightRecords[ item.records[0] ];
	if ( single ) {
		RB_GLES3_LightInstanceRow( record, row );
		return;
	}
	R_GLES3_InstanceRows( gles3LightPairs[ record.pair ].surf->space->modelMatrix, row );
	for ( int k = 0; k < 3; k++ ) {
		row[ 12 + k ] = record.stageDiffuse[k];
		row[ 16 + k ] = record.stageSpecular[k] * 2.0f;		// doubled, as RB_GLES3_DrawInteraction has it
	}
	row[15] = RB_GLES3_VertexColorWeight( record.din.vertexColor );
	row[19] = 0.0f;
	for ( int k = 0; k < GLES3_MULTI_SLOTS; k++ ) {
		// (an empty slot: the page's first light, which lights nothing)
		row[ 20 + k ] = k < item.count ? static_cast<float>( gles3LightSlots[ gles3LightRecords[ item.records[k] ].slot ].first ) : 0.0f;
	}
}

static int RB_GLES3_SlotsVariant( int slots ) {
	return slots >= 4 ? GLES3_VAR_PROGRAM_C | GLES3_VAR_PROGRAM_D : slots == 3 ? GLES3_VAR_PROGRAM_D : slots == 2 ? GLES3_VAR_PROGRAM_C : 0;
}

// the record a draw is set up with, any of its state's but one with its shadow map where it has any
static const gles3LightRecord_t &RB_GLES3_MultiDrawRecord( const gles3MultiDraw_t &draw, int record, const gles3LightSlot_t *&shadowSlot ) {
	const gles3LightRecord_t &head = gles3LightRecords[ draw.shadowRecord >= 0 ? draw.shadowRecord : record ];
	shadowSlot = draw.shadowRecord >= 0 ? &gles3LightSlots[ head.slot ] : NULL;
	return head;
}

// (a draw of one light an instance is the single light draws')
static gles3Program_t *RB_GLES3_MultiProgram( const gles3MultiDraw_t &draw, int record ) {
	const gles3LightSlot_t *shadowSlot;
	const gles3LightRecord_t &head = RB_GLES3_MultiDrawRecord( draw, record, shadowSlot );
	return RB_GLES3_LightProgram( head, shadowSlot, false, RB_GLES3_SlotsVariant( draw.slots ) );
}

/*
====================
RB_GLES3_PlanMultiLights

The records of one surface state, order[0, count) sorted by surface: its draws
with several lights at a time planned (RB_GLES3_DrawMultiPage draws the
page's). False: no two lights share a triangle of it, or its lights are not all
layers of the images' arrays; nothing planned.
====================
*/
static bool RB_GLES3_PlanMultiLights( const int *order, int count ) {
	if ( count < 2 || gles3LightSlots[ gles3LightRecords[ order[0] ].slot ].arrays[0] == 0 ) {
		return false;
	}
	// its surfaces: a state none of whose surfaces has two lights has nothing to share
	R_GLES3_GrowArray( gles3MultiEnds, gles3MultiEndCapacity, 0, count );
	int numSurfaces = 0;
	bool two = false;
	for ( int first = 0; first < count; ) {
		int last = first + 1;
		while ( last < count && RB_GLES3_MultiSurfaceKey( gles3LightRecords[ order[first] ], gles3LightRecords[ order[last] ] ) == 0 ) {
			last++;
		}
		two |= last - first > 1;
		gles3MultiEnds[ numSurfaces++ ] = last;
		first = last;
	}
	if ( !two ) {
		return false;
	}
	const int firstItem = gles3NumMultiItems;
	gles3MultiGroupFirst = firstItem;
	for ( int s = 0, first = 0; s < numSurfaces; first = gles3MultiEnds[s], s++ ) {
		RB_GLES3_AddMultiSurface( order + first, gles3MultiEnds[s] - first );
	}
	bool shared = false;
	for ( int i = firstItem; i < gles3NumMultiItems && !shared; i++ ) {
		shared = gles3MultiItems[i].count > 1;
	}
	if ( !shared ) {
		gles3NumMultiItems = firstItem;
		return false;
	}
	// the draws the state has one light at a time: a shadow kind and atlas each
	int limit = 0;
	const gles3LightSlot_t *kinds[16];
	for ( int i = 0; i < count; i++ ) {
		const gles3LightSlot_t &slot = gles3LightSlots[ gles3LightRecords[ order[i] ].slot ];
		int k = 0;
		while ( k < limit && RB_GLES3_LightShadowKey( slot, *kinds[k] ) != 0 ) {
			k++;
		}
		if ( k == limit && limit < 16 ) {
			kinds[ limit++ ] = &slot;
		}
	}
	RB_GLES3_PlanMultiDraws( limit );
	for ( int d = 0; d < gles3NumMultiDraws; d++ ) {
		gles3MultiDraw_t &draw = gles3MultiDraws[d];
		draw.program = draw.mergedInto < 0 ? RB_GLES3_MultiProgram( draw, order[0] ) : NULL;
		if ( draw.mergedInto < 0 && draw.program == NULL ) {
			gles3NumMultiItems = firstItem;
			return false;
		}
	}
	// its items a draw at a time, into the page's order
	const int numItems = gles3NumMultiItems - firstItem;
	R_GLES3_GrowArray( gles3MultiOrder, gles3MultiOrderCapacity, gles3NumMultiOrder, gles3NumMultiOrder + numItems );
	int *itemOrder = gles3MultiOrder + gles3NumMultiOrder;
	for ( int i = 0; i < numItems; i++ ) {
		itemOrder[i] = firstItem + i;
	}
	qsort( itemOrder, numItems, sizeof( int ), RB_GLES3_CompareMultiItems );
	for ( int first = 0; first < numItems; ) {
		const int d = gles3MultiItems[ itemOrder[first] ].draw;
		int last = first + 1;
		while ( last < numItems && gles3MultiItems[ itemOrder[last] ].draw == d ) {
			last++;
		}
		const gles3MultiDraw_t &draw = gles3MultiDraws[d];
		R_GLES3_GrowArray( gles3MultiPageDraws, gles3MultiPageDrawCapacity, gles3NumMultiPageDraws, gles3NumMultiPageDraws + 1 );
		gles3MultiPageDraw_t &page = gles3MultiPageDraws[ gles3NumMultiPageDraws++ ];
		page.program = draw.program;
		page.record = draw.shadowRecord >= 0 ? draw.shadowRecord : order[0];
		page.shadowed = draw.shadowRecord >= 0;
		page.slots = draw.slots;
		page.firstOrder = gles3NumMultiOrder + first;
		page.numOrder = last - first;
		first = last;
	}
	gles3NumMultiOrder += numItems;
	gles3FrameStats.batchPairs += count;
	return true;
}

static int RB_GLES3_CompareMultiPageDraws( const void *x, const void *y ) {
	const int ia = *static_cast<const int *>( x );
	const int ib = *static_cast<const int *>( y );
	const gles3MultiPageDraw_t &a = gles3MultiPageDraws[ia];
	const gles3MultiPageDraw_t &b = gles3MultiPageDraws[ib];
	if ( !gles3LightProgramOrder ) {
		return ia - ib;
	}
	// those of one light an instance last: the single light draws that follow have their programs
	int c = R_GLES3_CompareInts( a.slots == 1 ? 1 : 0, b.slots == 1 ? 1 : 0 );
	if ( c == 0 ) {
		c = RB_GLES3_ComparePointers( a.program, b.program );
	}
	return c != 0 ? c : ia - ib;
}

/*
====================
RB_GLES3_DrawMultiPage

The page's planned draws, a program at a time. Drawn a surface state at a
time, as they were planned, every state went through its programs (a slot
count and shadow kind each) and the driver changed program for every draw:
on the stand a draw cost a half more than a single light one.
====================
*/
static void RB_GLES3_DrawMultiPage( void ) {
	if ( gles3NumMultiPageDraws == 0 ) {
		return;
	}
	R_GLES3_GrowArray( gles3MultiDrawOrder, gles3MultiDrawOrderCapacity, 0, gles3NumMultiPageDraws );
	for ( int i = 0; i < gles3NumMultiPageDraws; i++ ) {
		gles3MultiDrawOrder[i] = i;
	}
	qsort( gles3MultiDrawOrder, gles3NumMultiPageDraws, sizeof( int ), RB_GLES3_CompareMultiPageDraws );
	for ( int d = 0; d < gles3NumMultiPageDraws; d++ ) {
		const gles3MultiPageDraw_t &draw = gles3MultiPageDraws[ gles3MultiDrawOrder[d] ];
		const gles3LightRecord_t &headRecord = gles3LightRecords[ draw.record ];
		const gles3LightSlot_t *shadowSlot = draw.shadowed ? &gles3LightSlots[ headRecord.slot ] : NULL;
		const bool single = draw.slots == 1;
		RB_GLES3_SetLightDrawState( headRecord, shadowSlot, draw.program );
		RB_GLES3_BeginBatch( gles3LightPairs[ headRecord.pair ].place, single ? GLES3_LIGHT_INSTANCE_VEC4S : GLES3_MULTI_INSTANCE_VEC4S );
		const int *itemOrder = gles3MultiOrder + draw.firstOrder;
		for ( int i = 0; i < draw.numOrder; ) {
			const gles3MultiItem_t &item = gles3MultiItems[ itemOrder[i] ];
			const gles3LightPair_t &pair = gles3LightPairs[ gles3LightRecords[ item.records[0] ].pair ];
			RB_GLES3_MultiInstanceRow( item, single, RB_GLES3_BatchInstances( 1 ) );
			int run = 1;
			while ( i + run < draw.numOrder ) {
				const gles3MultiItem_t &next = gles3MultiItems[ itemOrder[ i + run ] ];
				const gles3LightPair_t &nextPair = gles3LightPairs[ gles3LightRecords[ next.records[0] ].pair ];
				if ( next.firstIndex != item.firstIndex || next.kept != item.kept
						|| ( item.firstIndex < 0 && !R_GLES3_SameTriangles( pair.surf->geo, pair.place, nextPair.surf->geo, nextPair.place ) ) ) {
					break;
				}
				RB_GLES3_MultiInstanceRow( next, single, RB_GLES3_BatchInstances( 1 ) );
				run++;
			}
			if ( item.firstIndex < 0 ) {
				RB_GLES3_BatchCommand( pair.surf->geo, pair.place );
			} else {
				// (a list of its own is a kept partition's)
				gles3GeoPlace_t place = pair.place;
				place.ibo = item.poolFirst >= 0 ? RB_GLES3_PoolIndexBuffer() : 0;
				place.firstIndex = Max( item.poolFirst, 0 );
				RB_GLES3_BatchList( place, gles3PartitionIndexes + item.firstIndex, item.numIndexes );
			}
			i += run;
		}
		const int drawn = gles3FrameStats.mixedDraws;
		RB_GLES3_EndBatch();
		gles3FrameStats.batchModelDraws += gles3FrameStats.mixedDraws - drawn;
		RB_GLES3_SetLightPolygonOffset( gles3LightPairs[ headRecord.pair ].surf->material, false );
	}
}

// a page of lights (their data fits u_lights): their pairs recorded, sorted and drawn
static void RB_GLES3_DrawLightPage( int firstPair ) {
	gles3NumLightRecords = 0;
	for ( int p = firstPair; p < gles3NumLightPairs; p++ ) {
		const int records = gles3NumLightRecords;
		gles3LightRecordingPair = p;
		gles3LightRecordingFailed = false;
		RB_GLES3_DecomposeInteractions( gles3LightPairs[p].surf, gles3LightPairs[p].vLight, RB_GLES3_RecordLightInteraction );
		if ( gles3LightRecordingFailed ) {
			// a light stage without a slot (cannot be): the per light draws draw the pair whole
			gles3NumLightRecords = records;
			gles3LightPairs[p].surf = NULL;
		}
	}
	if ( gles3NumLightRecords > 0 ) {
		if ( !RB_GLES3_BindLightData( gles3LightData, gles3NumLightData ) ) {
			return;		// (the stream refused it: the per light draws draw the page)
		}
		R_GLES3_GrowArray( gles3LightOrder, gles3LightOrderCapacity, 0, gles3NumLightRecords );
		for ( int i = 0; i < gles3NumLightRecords; i++ ) {
			gles3LightOrder[i] = i;
		}
		if ( !gles3LightsMixed && gles3LightTriMaskCapacity < gles3LightMaxId ) {
			// every flush leaves the masks 0: only grown ones need clearing
			R_GLES3_GrowArray( gles3LightTriMasks, gles3LightTriMaskCapacity, 0, gles3LightMaxId );
			memset( gles3LightTriMasks, 0, gles3LightTriMaskCapacity * sizeof( unsigned int ) );
		}
		int numRecords = gles3NumLightRecords;
		if ( gles3LightsMixed && r_gles3LightBatching.GetBool() ) {
			RB_GLES3_BeginPartitions();
			gles3NumMultiItems = 0;
			gles3NumMultiOrder = 0;
			gles3NumMultiPageDraws = 0;
			// the surface states some triangles of which several lights share, and of the others the records left
			qsort( gles3LightOrder, numRecords, sizeof( int ), RB_GLES3_CompareMultiRecords );
			int left = 0;
			for ( int first = 0; first < numRecords; ) {
				int last = first + 1;
				while ( last < numRecords
						&& RB_GLES3_LightMaterialKey( gles3LightRecords[ gles3LightOrder[first] ], gles3LightRecords[ gles3LightOrder[last] ] ) == 0 ) {
					last++;
				}
				if ( !RB_GLES3_PlanMultiLights( gles3LightOrder + first, last - first ) ) {
					memmove( gles3LightOrder + left, gles3LightOrder + first, ( last - first ) * sizeof( int ) );
					left += last - first;
				}
				first = last;
			}
			RB_GLES3_DrawMultiPage();
			numRecords = left;
		}
		qsort( gles3LightOrder, numRecords, sizeof( int ), RB_GLES3_CompareLightRecords );
		for ( int first = 0; first < numRecords; ) {
			int last = first + 1;
			while ( last < numRecords
					&& RB_GLES3_LightDrawKey( gles3LightRecords[ gles3LightOrder[first] ], gles3LightRecords[ gles3LightOrder[last] ] ) == 0 ) {
				last++;
			}
			if ( gles3LightsMixed ) {
				RB_GLES3_DrawMixedLightGroup( first, last );
			} else {
				RB_GLES3_DrawLightGroup( first, last );
			}
			first = last;
		}
	}
	// the pairs drawn, for the per light draws to leave
	for ( int p = firstPair; p < gles3NumLightPairs; p++ ) {
		if ( gles3LightPairs[p].surf != NULL ) {
			R_GLES3_GrowArray( gles3LightDrawn, gles3LightDrawnCapacity, gles3NumLightDrawn, gles3NumLightDrawn + 1 );
			gles3LightDrawn[ gles3NumLightDrawn++ ] = gles3LightPairs[p].surf;
		}
	}
}

// the page's data: first a light that lights nothing (no pixel is in its scissor), the empty slots' of the multi light draws
static void RB_GLES3_BeginLightPage( void ) {
	gles3NumLightSlots = 0;
	memset( gles3LightData, 0, GLES3_LIGHT_SHADOW_DATA * 4 * sizeof( float ) );
	gles3LightData[ 3 * 4 + 3 ] = 1.0f;		// its Q plane: no division by zero
	gles3NumLightData = GLES3_LIGHT_SHADOW_DATA;
}

static int RB_GLES3_CompareSurfPointers( const void *x, const void *y ) {
	return RB_GLES3_ComparePointers( *static_cast<const drawSurf_t *const *>( x ), *static_cast<const drawSurf_t *const *>( y ) );
}

/*
====================
RB_GLES3_DrawLightInstances

Before the per light interactions: what the lights without stencil shadows
light, as light instances (the per light draws leave those surfaces).
====================
*/
void RB_GLES3_DrawLightInstances( void ) {
	gles3NumLightDrawn = 0;
	gles3LightDrawnView = backEnd.viewDef;
	// (no clip distances needed: the instances' scissors are the fragment program's)
	if ( !r_gles3LightInstancing.GetBool() || r_skipInteractions.GetBool() || RB_GLES3_ShadowDebugMode() != 0 ) {
		return;
	}
	gles3LightsMixed = !RB_GLES3_OffscreenView() && RB_GLES3_MixedBatches();
	gles3LightProgramOrder = r_gles3LightProgramOrder.GetBool();
	const bool worldMerge = !gles3LightsMixed && RB_GLES3_BeginWorldMerge();
	gles3NumLightPairs = 0;
	gles3NumLightPairTris = 0;
	gles3LightMaxId = 0;
	RB_GLES3_BeginLightPage();
	glStencilFunc( GL_ALWAYS, 128, 255 );	// as for a light without shadows
	RB_GLES3_SetScissor( backEnd.viewDef->scissor );
	int pageFirstPair = 0;
	int lights = 0;
	for ( viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		if ( !RB_GLES3_LightInstanceable( vLight ) ) {
			continue;
		}
		const int stages = RB_GLES3_LightStagesOn( vLight );
		const bool mapped = RB_GLES3_LightShadowMapped( vLight );
		const int maps = mapped ? RB_GLES3_LightShadowMaps( vLight ) : 1;
		const int slots = stages * maps;
		const int data = slots * ( GLES3_LIGHT_SHADOW_DATA + ( mapped ? GLES3_LIGHT_SHADOW_DATA_MAX : 0 ) );
		if ( stages <= 0 || slots > GLES3_LIGHT_SLOTS || data > GLES3_LIGHT_DATA_VEC4S ) {
			continue;
		}
		if ( gles3NumLightSlots + slots > GLES3_LIGHT_SLOTS || gles3NumLightData + data > GLES3_LIGHT_DATA_VEC4S ) {
			// u_lights full: the page so far drawn, the next one begun
			RB_GLES3_DrawLightPage( pageFirstPair );
			pageFirstPair = gles3NumLightPairs;
			gles3LightMaxId = 0;
			RB_GLES3_BeginLightPage();
		}
		// the local receivers read a map of their own where the light has one, else the global ones'
		int pairs[2] = { 0, 0 };
		for ( int list = 0; list < 2; list++ ) {
			const bool local = list == 1 && maps == 2;
			for ( const drawSurf_t *surf = list == 0 ? vLight->globalInteractions : vLight->localInteractions; surf != NULL;
					surf = surf->nextOnLight ) {
				pairs[ local ? 1 : 0 ] += RB_GLES3_AddLightPair( surf, vLight, local, worldMerge ) ? 1 : 0;
			}
		}
		for ( int map = 0; map < 2; map++ ) {
			if ( pairs[map] > 0 ) {
				RB_GLES3_AddLightSlots( vLight, map == 1, mapped );
			}
		}
		lights += pairs[0] + pairs[1] > 0 ? 1 : 0;
	}
	if ( gles3NumLightPairs > pageFirstPair ) {
		RB_GLES3_DrawLightPage( pageFirstPair );
	}
	backEnd.currentSpace = NULL;	// the instances set the world's parms
	GL_SelectTexture( 0 );
	if ( gles3NumLightDrawn > 1 ) {
		qsort( gles3LightDrawn, gles3NumLightDrawn, sizeof( const drawSurf_t * ), RB_GLES3_CompareSurfPointers );
	}
	gles3FrameStats.lightInstanceLights += lights;
	gles3FrameStats.batchedLights += gles3LightsMixed && r_gles3LightBatching.GetBool() ? lights : 0;
	gles3FrameStats.lightInstancePairs += gles3NumLightDrawn;
}

// whether the light instances drew the surface (a light's surface: each pair's own)
bool RB_GLES3_SurfaceDrawnByLightInstances( const drawSurf_t *surf ) {
	if ( gles3LightDrawnView != backEnd.viewDef || gles3NumLightDrawn == 0 ) {
		return false;
	}
	int low = 0;
	int high = gles3NumLightDrawn - 1;
	while ( low <= high ) {
		const int mid = ( low + high ) >> 1;
		const int c = RB_GLES3_ComparePointers( gles3LightDrawn[mid], surf );
		if ( c == 0 ) {
			return true;
		}
		if ( c < 0 ) {
			low = mid + 1;
		} else {
			high = mid - 1;
		}
	}
	return false;
}

void R_GLES3_LightBatch_Shutdown( void ) {
	gles3NumLightDrawn = 0;
	gles3LightDrawnView = NULL;
}

#endif /* OPR06_GLES3 */
