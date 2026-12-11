// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	Shadow maps for a tile GPU (r_useShadowMap), after the app's Doom 3 BFG
	port's ShadowAtlasPass: every map of a view is drawn before the view, into
	two depth atlases (DEPTH_COMPONENT16, compared in hardware), each one render
	pass that starts cleared. The view's own pass then samples them and never
	leaves its tiles for a light (the GL module renders a light's map between
	its draws into the window, and the stencil volumes it falls back to fill
	the screen for every light).

	The front end decides what the GL and Vulkan back ends map (tr_light.cpp,
	Interaction.cpp, ShadowMap*.cpp), and the casters and their parameters are
	its: the shadow map caster lists of every light, the projected light state
	(R_BuildShadowMapProjectedLightState: rows, cascades, biases), the tile
	every atlas light is given (R_ShadowMapAssignAtlasTiles, fitted to the
	atlas by area in power of two blocks, which this pass packs in Morton
	order: they always fit), the point light settings. Two maps for a light
	whose noSelfShadow casters must not shadow its local receivers.

	- projected, parallel and distant point lights: the projected atlas
	  (r_shadowMapAtlasSize), a block per map, its cascades in it.
	- point lights: six faces each in the point atlas, all of the view's, the
	  faces made smaller until they fit (so the front end may leave a point
	  light's stencil volumes out: there is always room).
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

idCVar r_gles3ShadowFilter( "r_gles3ShadowFilter", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER,
	"OpenGL ES 3.0 renderer's shadow maps: 0 = one hardware filtered lookup (2 x 2), 1 = four (softer edges)", 0, 1 );
idCVar r_gles3PointShadowAtlasSize( "r_gles3PointShadowAtlasSize", "4096", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER,
	"edge of the point lights' shadow atlas: the view's faces shrink from r_shadowMapPointSize until they all fit", 1024, 8192 );

extern idCVar r_shadowMapPolygonOffset;
extern idCVar r_gles3Instancing;

static const int GLES3_MAX_SHADOW_LIGHTS = 64;
static const int GLES3_MIN_POINT_FACE = 32;

enum {
	GLES3_ATLAS_PROJECTED,
	GLES3_ATLAS_POINT,
	GLES3_NUM_ATLASES
};

struct gles3ShadowLight_t {
	const viewLight_t *	vLight;
	bool				point;
	bool				valid;
	int					numMaps;		// 1: every receiver's; 2: [0] the global receivers' (every caster), [1] the local ones'
	bool				localCasters[2];	// the map has the light's noSelfShadow casters
	// projected
	int					tileSize;
	int					blockEdge;
	int					blockX[2];
	int					blockY[2];
	// point
	float				pointFar;
	int					faceX[2][6];
	int					faceY[2][6];
	shadowMapPointReceiverSettings_t pointSettings;
};

// plain arrays: nothing here may run a destructor at exit()
static shadowMapProjectedLightState_t	gles3ShadowStates[GLES3_MAX_SHADOW_LIGHTS];
static gles3ShadowLight_t				gles3ShadowLights[GLES3_MAX_SHADOW_LIGHTS];
static int								gles3NumShadowLights = 0;
static const viewDef_t *				gles3ShadowViewDef = NULL;
static int								gles3PointFaceSize = 0;

static GLuint		gles3ShadowAtlas[GLES3_NUM_ATLASES];
static int			gles3ShadowAtlasSize[GLES3_NUM_ATLASES];
static GLuint		gles3ShadowFbo[GLES3_NUM_ATLASES];
static int			gles3ShadowGeneration = -1;
static int			gles3ShadowResourcesGoodRestart = -1;	// tr.videoRestartCount an atlas was made in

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

static void R_GLES3_ShadowCheckContext( void ) {
	if ( gles3ShadowGeneration != tr.glContextGeneration ) {
		memset( gles3ShadowAtlas, 0, sizeof( gles3ShadowAtlas ) );
		memset( gles3ShadowAtlasSize, 0, sizeof( gles3ShadowAtlasSize ) );
		memset( gles3ShadowFbo, 0, sizeof( gles3ShadowFbo ) );
		gles3ShadowGeneration = tr.glContextGeneration;
	}
}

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
		const gles3TargetDesc_t desc = { false, size, size, GL_DEPTH_COMPONENT16, 0, false, false };
		gles3ShadowAtlas[atlas] = R_GLES3_AcquireTarget( desc, atlas == GLES3_ATLAS_POINT ? "point shadow atlas" : "shadow atlas" );
		if ( gles3ShadowAtlas[atlas] == 0 ) {
			return false;
		}
		gles3ShadowAtlasSize[atlas] = size;
		GL_SelectTexture( 0 );
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, gles3ShadowAtlas[atlas] );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL );
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3ShadowFbo[atlas] );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, gles3ShadowAtlas[atlas], 0 );
		static const GLenum none[1] = { GL_NONE };
		glDrawBuffers( 1, none );
		glReadBuffer( GL_NONE );
		if ( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
			R_GLES3_ReleaseShadowAtlas( atlas );
			return false;
		}
		gles3ShadowResourcesGoodRestart = tr.videoRestartCount;
	}
	return true;
}

// the front end's atlas edge (tr_light.cpp's R_ShadowMapAtlasSizeValue): its tile fit is made for it
static int R_GLES3_ProjectedAtlasSize( void ) {
	const int size = Min( idMath::ClampInt( 2048, 16384, r_shadowMapAtlasSize.GetInteger() ),
		glConfig.maxTextureSize > 0 ? glConfig.maxTextureSize : 4096 );
	return R_ShadowMapAtlasRootEdge( size );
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

static void R_GLES3_ShadowFallBackToStencil( gles3ShadowLight_t &light ) {
	light.valid = false;
	// the volumes the front end may have left out are built from the next frame on
	if ( light.vLight != NULL && light.vLight->lightDef != NULL ) {
		light.vLight->lightDef->shadowMapStencilFallbackSticky = true;
		light.vLight->lightDef->shadowMapStencilFallbackFrame = backEnd.frameCount;
	}
}

/*
===============================================================================

	Which lights, which maps

===============================================================================
*/

static bool RB_GLES3_LightWantsShadowMap( const viewLight_t *vLight ) {
	const idMaterial *lightShader = vLight->lightShader;
	if ( vLight->lightDef == NULL || lightShader == NULL || lightShader->IsFogLight() || lightShader->IsBlendLight()
			|| lightShader->IsAmbientLight() || !lightShader->LightCastsShadows() ) {
		return false;
	}
	if ( vLight->localInteractions == NULL && vLight->globalInteractions == NULL ) {
		return false;
	}
	// the front end's word on whether the light is mapped at all (point light policy, noShadows, ...)
	return R_ShadowMapsNeedPerSurfaceStencilVolumes( vLight->lightDef );
}

static void RB_GLES3_GatherShadowLights( void ) {
	gles3NumShadowLights = 0;
	for ( viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		if ( gles3NumShadowLights >= GLES3_MAX_SHADOW_LIGHTS ) {
			break;
		}
		if ( !RB_GLES3_LightWantsShadowMap( vLight ) ) {
			continue;
		}
		gles3ShadowLight_t &light = gles3ShadowLights[ gles3NumShadowLights ];
		memset( &light, 0, sizeof( light ) );
		light.vLight = vLight;
		const bool localReceivers = vLight->localInteractions != NULL;
		const bool globalReceivers = vLight->globalInteractions != NULL;
		const bool localCasters = vLight->localShadowMapCasters != NULL || vLight->localShadowMapDynamicCasters != NULL;
		if ( localReceivers && globalReceivers && localCasters ) {
			light.numMaps = 2;
			light.localCasters[0] = true;		// the global receivers': every caster
			light.localCasters[1] = false;		// the local receivers': the global casters
		} else {
			light.numMaps = 1;
			// the local receivers alone never see the noSelfShadow casters
			light.localCasters[0] = globalReceivers && localCasters;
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
		}
		light.valid = true;
		gles3NumShadowLights++;
	}
}

// the projected blocks, largest first, in Morton order; what does not fit falls back to stencil
static void RB_GLES3_PackProjectedBlocks( void ) {
	const int rootEdge = R_GLES3_ProjectedAtlasSize();
	const long long capacity = static_cast<long long>( rootEdge ) * rootEdge;
	long long area = 0;
	for ( int edge = rootEdge; edge >= 1; edge >>= 1 ) {
		for ( int i = 0; i < gles3NumShadowLights; i++ ) {
			gles3ShadowLight_t &light = gles3ShadowLights[i];
			if ( !light.valid || light.point || light.blockEdge != edge ) {
				continue;
			}
			const long long blockArea = static_cast<long long>( edge ) * edge;
			if ( area + blockArea * light.numMaps > capacity ) {
				R_GLES3_ShadowFallBackToStencil( light );
				continue;
			}
			for ( int map = 0; map < light.numMaps; map++ ) {
				R_GLES3_MortonPlace( area, edge, light.blockX[map], light.blockY[map] );
				area += blockArea;
			}
		}
	}
}

// the point faces in a grid, the largest power of two edge up to r_shadowMapPointSize at which all fit
static void RB_GLES3_PackPointFaces( void ) {
	int faces = 0;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		if ( gles3ShadowLights[i].valid && gles3ShadowLights[i].point ) {
			faces += 6 * gles3ShadowLights[i].numMaps;
		}
	}
	gles3PointFaceSize = 0;
	if ( faces == 0 ) {
		return;
	}
	const int atlasSize = Min( R_ShadowMapAtlasRootEdge( r_gles3PointShadowAtlasSize.GetInteger() ),
		glConfig.maxTextureSize > 0 ? glConfig.maxTextureSize : 4096 );
	int faceSize = 1;
	while ( faceSize * 2 <= idMath::ClampInt( GLES3_MIN_POINT_FACE, 4096, r_shadowMapPointSize.GetInteger() ) ) {
		faceSize *= 2;
	}
	while ( faceSize > GLES3_MIN_POINT_FACE && ( atlasSize / faceSize ) * ( atlasSize / faceSize ) < faces ) {
		faceSize /= 2;
	}
	gles3PointFaceSize = faceSize;
	const int perRow = atlasSize / faceSize;
	int slot = 0;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid || !light.point ) {
			continue;
		}
		if ( slot + 6 * light.numMaps > perRow * perRow ) {
			R_GLES3_ShadowFallBackToStencil( light );
			continue;
		}
		for ( int map = 0; map < light.numMaps; map++ ) {
			for ( int face = 0; face < 6; face++, slot++ ) {
				light.faceX[map][face] = ( slot % perRow ) * faceSize;
				light.faceY[map][face] = ( slot / perRow ) * faceSize;
			}
		}
		light.pointSettings = R_ShadowMapPointReceiverSettings( light.pointFar, faceSize );
	}
}

/*
===============================================================================

	The casters

===============================================================================
*/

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
		gles3CasterWindingMirrored, tri != NULL, tri != NULL && tri->perfectHull, surf->space->modelMatrix,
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

/*
====================
The casters of one map

Gathered once for the map (its culling and whether it can be an instance), then
drawn into each of its tiles: the casters of one geometry and culling as
instances (the same mesh of a model's entities, r_gles3Instancing), the
others one at a time. The light's clip planes and its world falloff plane are
the tile's; a caster gives its model rows.
====================
*/
struct gles3Caster_t {
	const drawSurf_t *	surf;
	int					cull;
	bool				instanceable;
	bool				world;			// a static world surface: merged (gles3_WorldMerge.cpp)
};

static bool gles3CasterWorldMerge = false;	// the view's world positions are ready

// grown, never freed: nothing here may run a destructor at exit()
static gles3Caster_t *	gles3Casters = NULL;
static int				gles3NumCasters = 0;
static int				gles3CasterCapacity = 0;
static float *			gles3CasterRows = NULL;
static int				gles3CasterRowsCapacity = 0;
static const drawSurf_t **gles3CasterMerge = NULL;
static int				gles3CasterMergeCapacity = 0;

static int RB_GLES3_CompareCasters( const void *a, const void *b ) {
	const gles3Caster_t *ca = static_cast<const gles3Caster_t *>( a );
	const gles3Caster_t *cb = static_cast<const gles3Caster_t *>( b );
	const int kindA = ca->world ? 2 : ca->instanceable ? 1 : 0;
	const int kindB = cb->world ? 2 : cb->instanceable ? 1 : 0;
	if ( kindA != kindB ) {
		return kindA - kindB;
	}
	if ( ca->world ) {
		if ( ca->surf->space != cb->surf->space ) {
			return reinterpret_cast<uintptr_t>( ca->surf->space ) < reinterpret_cast<uintptr_t>( cb->surf->space ) ? -1 : 1;
		}
		return ca->cull - cb->cull;
	}
	if ( ca->surf->geo != cb->surf->geo ) {
		return reinterpret_cast<uintptr_t>( ca->surf->geo ) < reinterpret_cast<uintptr_t>( cb->surf->geo ) ? -1 : 1;
	}
	return ca->cull - cb->cull;
}

static void RB_GLES3_GatherCasters( const viewLight_t *vLight, bool localCasters ) {
	gles3NumCasters = 0;
	const drawSurf_t *lists[4] = {
		vLight->globalShadowMapCasters, vLight->globalShadowMapDynamicCasters,
		localCasters ? vLight->localShadowMapCasters : NULL, localCasters ? vLight->localShadowMapDynamicCasters : NULL
	};
	const bool instancing = r_gles3Instancing.GetBool();
	for ( int list = 0; list < 4; list++ ) {
		for ( const drawSurf_t *surf = lists[list]; surf != NULL; surf = surf->nextOnLight ) {
			if ( surf->geo == NULL || surf->geo->numIndexes <= 0 || surf->space == NULL
					|| ( surf->material != NULL && !surf->material->IsDrawn() ) ) {
				continue;
			}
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
			caster.cull = RB_GLES3_CasterCullFace( surf );
			const bool solid = RB_GLES3_CasterAlphaStage( surf ) == NULL;
			caster.world = gles3CasterWorldMerge && solid && RB_GLES3_WorldBase( surf->geo ) >= 0;
			caster.instanceable = !caster.world && instancing && solid && RB_GLES3_GeometryInstanceable( surf->geo );
		}
	}
	if ( gles3NumCasters > 1 ) {
		qsort( gles3Casters, gles3NumCasters, sizeof( gles3Caster_t ), RB_GLES3_CompareCasters );
	}
}

// one caster: alpha tested where perforated
static void RB_GLES3_DrawCaster( const gles3Caster_t &caster, bool point ) {
	const drawSurf_t *surf = caster.surf;
	const srfTriangles_t *tri = surf->geo;
	if ( !RB_GLES3_BindDrawVerts( tri, false ) ) {
		return;
	}
	const shaderStage_t *alphaStage = RB_GLES3_CasterAlphaStage( surf );
	int variant = point ? GLES3_VAR_PROGRAM_B : 0;
	if ( alphaStage != NULL ) {
		variant |= GLES3_VAR_ALPHA_TEST;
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
		R_GLES3_SetParm( RP_ALPHA_TEST, surf->shaderRegisters[ alphaStage->alphaTestRegister ], mode, 0.0f, 0.0f );
		GL_SelectTexture( 0 );
		alphaStage->texture.image->Bind();
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_CASTER, variant );
	if ( program == NULL ) {
		return;
	}
	R_GLES3_SetMatrixRows( RP_MODEL_X, surf->space->modelMatrix, 3 );
	RB_GLES3_SetCasterCull( caster.cull );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( tri );
}

// the gathered casters into the bound tile
static void RB_GLES3_DrawCasters( const float worldClip[16], const idPlane *depthPlane, bool point ) {
	// TRANSFORM_POSITION: the caster's model rows, then the light's clip planes
	R_GLES3_SetMatrixRows( RP_VP_X, worldClip );
	if ( depthPlane != NULL ) {
		R_GLES3_SetParm( RP_SHADOW_DEPTH_ROW, depthPlane->ToFloatPtr() );
	}
	for ( int i = 0; i < gles3NumCasters; ) {
		const gles3Caster_t &first = gles3Casters[i];
		int count = 1;
		if ( first.world ) {
			// the world's casters of one space and culling, merged
			while ( i + count < gles3NumCasters && gles3Casters[ i + count ].world
					&& gles3Casters[ i + count ].surf->space == first.surf->space && gles3Casters[ i + count ].cull == first.cull ) {
				count++;
			}
			gles3Program_t *program = count > 1 ? R_GLES3_Program( GLES3_PROG_SHADOW_CASTER, point ? GLES3_VAR_PROGRAM_B : 0 ) : NULL;
			bool drawn = false;
			if ( program != NULL ) {
				if ( gles3CasterMergeCapacity < count ) {
					if ( gles3CasterMerge != NULL ) {
						Mem_Free( gles3CasterMerge );
					}
					gles3CasterMergeCapacity = Max( count, Max( 512, gles3CasterMergeCapacity * 2 ) );
					gles3CasterMerge = static_cast<const drawSurf_t **>( Mem_Alloc( gles3CasterMergeCapacity * sizeof( drawSurf_t * ), MA_RENDER ) );
				}
				for ( int k = 0; k < count; k++ ) {
					gles3CasterMerge[k] = gles3Casters[ i + k ].surf;
				}
				R_GLES3_SetMatrixRows( RP_MODEL_X, first.surf->space->modelMatrix, 3 );
				RB_GLES3_SetCasterCull( first.cull );
				R_GLES3_UseProgram( program );
				drawn = RB_GLES3_DrawMergedWorld( gles3CasterMerge, count );
			}
			if ( !drawn ) {
				for ( int k = 0; k < count; k++ ) {
					RB_GLES3_DrawCaster( gles3Casters[ i + k ], point );
				}
			}
			i += count;
			continue;
		}
		if ( first.instanceable ) {
			while ( i + count < gles3NumCasters && gles3Casters[ i + count ].instanceable
					&& gles3Casters[ i + count ].surf->geo == first.surf->geo && gles3Casters[ i + count ].cull == first.cull ) {
				count++;
			}
		}
		gles3Program_t *program = count > 1
			? R_GLES3_Program( GLES3_PROG_SHADOW_CASTER, GLES3_VAR_INSTANCED | ( point ? GLES3_VAR_PROGRAM_B : 0 ) ) : NULL;
		bool drawn = false;
		if ( program != NULL && RB_GLES3_BindDrawVerts( first.surf->geo, false ) ) {
			if ( gles3CasterRowsCapacity < count ) {
				if ( gles3CasterRows != NULL ) {
					Mem_Free( gles3CasterRows );
				}
				gles3CasterRowsCapacity = Max( count, Max( 256, gles3CasterRowsCapacity * 2 ) );
				gles3CasterRows = static_cast<float *>( Mem_Alloc( gles3CasterRowsCapacity * 12 * sizeof( float ), MA_RENDER ) );
			}
			for ( int k = 0; k < count; k++ ) {
				R_GLES3_InstanceRows( gles3Casters[ i + k ].surf->space->modelMatrix, &gles3CasterRows[ k * 12 ] );
			}
			RB_GLES3_SetCasterCull( first.cull );
			R_GLES3_UseProgram( program );
			drawn = RB_GLES3_DrawElementsInstanced( first.surf->geo, gles3CasterRows, count );
		}
		if ( !drawn ) {
			for ( int k = 0; k < count; k++ ) {
				RB_GLES3_DrawCaster( gles3Casters[ i + k ], point );
			}
		}
		i += count;
	}
}

static void RB_GLES3_BeginCasterPass( int atlas ) {
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3ShadowFbo[atlas] );
	glDisable( GL_SCISSOR_TEST );
	glDepthMask( GL_TRUE );
	glClearDepthf( 1.0f );
	glClear( GL_DEPTH_BUFFER_BIT );		// the pass' clear: nothing loaded
	glEnable( GL_SCISSOR_TEST );
	backEnd.glState.forceGlState = true;
	GL_State( GLS_DEPTHFUNC_LESS | GLS_COLORMASK | GLS_ALPHAMASK );
	glDisable( GL_STENCIL_TEST );
	glFrontFace( GL_CCW );
	gles3CasterCullApplied = -1;
	const float factor = r_shadowMapPolygonFactor.GetFloat();
	const float units = r_shadowMapPolygonOffset.GetFloat() / 65536.0f;		// one step of DEPTH_COMPONENT16
	R_GLES3_SetParm( RP_SHADOW_CASTER_OFFSET, factor, units, 0.0f, 0.0f );
}

static void RB_GLES3_SetTile( int x, int y, int size ) {
	glViewport( x, y, size, size );
	glScissor( x, y, size, size );
}

static void RB_GLES3_DrawProjectedMaps( void ) {
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid || light.point ) {
			continue;
		}
		const shadowMapProjectedLightState_t &state = gles3ShadowStates[i];
		gles3CasterLight = light.vLight;
		gles3CasterWindingMirrored = R_ShadowMapLightMirrorsCasterWinding( light.vLight );
		gles3CasterCullApplied = -1;
		for ( int map = 0; map < light.numMaps; map++ ) {
			RB_GLES3_GatherCasters( light.vLight, light.localCasters[map] );
			for ( int cascade = 0; cascade < state.cascadeCount; cascade++ ) {
				const idVec4 &rect = state.atlasRect[cascade];
				const int x = light.blockX[map] + idMath::Ftoi( rect.x * light.blockEdge );
				const int y = light.blockY[map] + idMath::Ftoi( rect.y * light.blockEdge );
				const int size = idMath::Ftoi( ( rect.z - rect.x ) * light.blockEdge );
				RB_GLES3_SetTile( x, y, size );
				float worldClip[16];
				RB_GLES3_PlanesToMatrix( state.clipPlanes[cascade][0], state.clipPlanes[cascade][1],
					state.clipPlanes[cascade][3], worldClip );
				RB_GLES3_DrawCasters( worldClip, &state.clipPlanes[cascade][2], false );
			}
		}
	}
}

static void RB_GLES3_DrawPointMaps( void ) {
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		const gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( !light.valid || !light.point ) {
			continue;
		}
		const idVec3 &origin = light.vLight->globalLightOrigin;
		gles3CasterLight = light.vLight;
		gles3CasterWindingMirrored = false;		// a cube face is a camera at the light: it never mirrors
		gles3CasterCullApplied = -1;
		R_GLES3_SetParm( RP_SHADOW_LIGHT_ORIGIN, origin.x, origin.y, origin.z, 1.0f );
		R_GLES3_SetParm( RP_SHADOW_POINT, 1.0f / light.pointFar, 0.0f, 0.0f, 0.0f );
		for ( int map = 0; map < light.numMaps; map++ ) {
			RB_GLES3_GatherCasters( light.vLight, light.localCasters[map] );
			for ( int face = 0; face < 6; face++ ) {
				RB_GLES3_SetTile( light.faceX[map][face], light.faceY[map][face], gles3PointFaceSize );
				const idPlane s( gles3PointFaceS[face].x, gles3PointFaceS[face].y, gles3PointFaceS[face].z, -( gles3PointFaceS[face] * origin ) );
				const idPlane t( gles3PointFaceT[face].x, gles3PointFaceT[face].y, gles3PointFaceT[face].z, -( gles3PointFaceT[face] * origin ) );
				const idPlane f( gles3PointFaceF[face].x, gles3PointFaceF[face].y, gles3PointFaceF[face].z, -( gles3PointFaceF[face] * origin ) );
				float worldClip[16];
				RB_GLES3_PlanesToMatrix( s, t, f, worldClip );
				RB_GLES3_DrawCasters( worldClip, NULL, true );
			}
		}
	}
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
	if ( !r_shadows.GetBool() || !r_useShadowMap.GetBool() || backEnd.viewDef->viewEntitys == NULL
			|| backEnd.viewDef->viewLights == NULL ) {
		return;
	}
	RB_GLES3_GatherShadowLights();
	if ( gles3NumShadowLights == 0 ) {
		return;
	}
	RB_GLES3_PackProjectedBlocks();
	RB_GLES3_PackPointFaces();

	bool projected = false;
	bool point = false;
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		projected |= gles3ShadowLights[i].valid && !gles3ShadowLights[i].point;
		point |= gles3ShadowLights[i].valid && gles3ShadowLights[i].point;
	}
	if ( projected && !R_GLES3_EnsureShadowAtlas( GLES3_ATLAS_PROJECTED, R_GLES3_ProjectedAtlasSize() ) ) {
		projected = false;
	}
	if ( point && !R_GLES3_EnsureShadowAtlas( GLES3_ATLAS_POINT, Min( R_ShadowMapAtlasRootEdge( r_gles3PointShadowAtlasSize.GetInteger() ),
			glConfig.maxTextureSize > 0 ? glConfig.maxTextureSize : 4096 ) ) ) {
		point = false;
	}
	for ( int i = 0; i < gles3NumShadowLights; i++ ) {
		gles3ShadowLight_t &light = gles3ShadowLights[i];
		if ( light.valid && ( light.point ? !point : !projected ) ) {
			R_GLES3_ShadowFallBackToStencil( light );
		}
	}
	if ( !projected && !point ) {
		return;
	}

	gles3CasterWorldMerge = RB_GLES3_BeginWorldMerge();
	RB_GLES3_InvalidateGeometryState();
	if ( projected ) {
		RB_GLES3_BeginCasterPass( GLES3_ATLAS_PROJECTED );
		RB_GLES3_DrawProjectedMaps();
	}
	if ( point ) {
		RB_GLES3_BeginCasterPass( GLES3_ATLAS_POINT );
		RB_GLES3_DrawPointMaps();
	}

	// back to the view's target
	if ( backEnd.renderTexture != NULL ) {
		backEnd.renderTexture->MakeCurrent();
	} else {
		idRenderTexture::BindNull();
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

int RB_GLES3_BindLightShadowMap( const viewLight_t *vLight, bool localReceivers ) {
	const gles3ShadowLight_t *light = RB_GLES3_FindShadowLight( vLight );
	gles3BoundShadowLight = light;
	if ( light == NULL ) {
		return 0;
	}
	const int map = ( localReceivers && light->numMaps == 2 ) ? 1 : 0;
	gles3BoundShadowMap = map;
	const int atlas = light->point ? GLES3_ATLAS_POINT : GLES3_ATLAS_PROJECTED;
	const float texel = 1.0f / gles3ShadowAtlasSize[atlas];
	R_BindUntrackedTextureUnit( 8, GL_TEXTURE_2D, gles3ShadowAtlas[atlas] );
	const float lookups = r_gles3ShadowFilter.GetInteger() > 0 ? 4.0f : 1.0f;
	if ( light->point ) {
		const shadowMapPointReceiverSettings_t &settings = light->pointSettings;
		R_GLES3_SetParm( RP_SHADOW_PARMS, 0.0f, texel, lookups, settings.constantBias );
		// per distance: a face spans twice the distance across its texels
		R_GLES3_SetParm( RP_SHADOW_POINT, 1.0f / light->pointFar, settings.texelBiasScale / gles3PointFaceSize,
			2.0f * settings.normalOffsetScale / gles3PointFaceSize, settings.normalBias );
		const float faceUv = gles3PointFaceSize * texel;
		for ( int face = 0; face < 6; face++ ) {
			R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_SHADOW_FACE_0 + face ), light->faceX[map][face] * texel,
				light->faceY[map][face] * texel, faceUv, faceUv );
		}
		return GLES3_VAR_PROGRAM_B;
	}
	const int index = static_cast<int>( light - gles3ShadowLights );
	const shadowMapProjectedLightState_t &state = gles3ShadowStates[index];
	R_GLES3_SetParm( RP_SHADOW_PARMS, static_cast<float>( state.cascadeCount ), texel, lookups, 0.0f );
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
			( light->blockX[map] + rect.x * light->blockEdge ) * texel, ( light->blockY[map] + rect.y * light->blockEdge ) * texel,
			( light->blockX[map] + rect.z * light->blockEdge ) * texel, ( light->blockY[map] + rect.w * light->blockEdge ) * texel );
	}
	R_GLES3_SetParm( RP_SHADOW_SPLITS, splits );
	R_GLES3_SetParm( RP_SHADOW_BIAS, bias );
	R_GLES3_SetParm( RP_SHADOW_NORMAL_OFFSET, normalOffset );
	return GLES3_VAR_PROGRAM_A;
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

/*
===============================================================================

	The multi light interactions' slots (gles3_LightBatch.cpp)

===============================================================================
*/

bool RB_GLES3_LightShadowSlotCompatible( const viewLight_t *vLight ) {
	const gles3ShadowLight_t *light = RB_GLES3_FindShadowLight( vLight );
	if ( light == NULL ) {
		return false;
	}
	return light->point || gles3ShadowStates[ light - gles3ShadowLights ].cascadeCount <= 1;
}

int RB_GLES3_ShadowSlot( const viewLight_t *vLight, bool localReceivers, const viewEntity_t *space, idVec4 *slot ) {
	const gles3ShadowLight_t *light = RB_GLES3_FindShadowLight( vLight );
	if ( light == NULL ) {
		return 0;
	}
	const int map = ( localReceivers && light->numMaps == 2 ) ? 1 : 0;
	if ( light->point ) {
		const float texel = 1.0f / Max( 1, gles3ShadowAtlasSize[GLES3_ATLAS_POINT] );
		const shadowMapPointReceiverSettings_t &settings = light->pointSettings;
		slot[0].Set( settings.constantBias, 0.0f, 0.0f, 0.0f );
		slot[1].Set( 1.0f / light->pointFar, settings.texelBiasScale / gles3PointFaceSize,
			2.0f * settings.normalOffsetScale / gles3PointFaceSize, settings.normalBias );
		const float faceUv = gles3PointFaceSize * texel;
		for ( int face = 0; face < 6; face++ ) {
			slot[6 + face].Set( light->faceX[map][face] * texel, light->faceY[map][face] * texel, faceUv, faceUv );
		}
		return 2;
	}
	const shadowMapProjectedLightState_t &state = gles3ShadowStates[ light - gles3ShadowLights ];
	const float texel = 1.0f / Max( 1, gles3ShadowAtlasSize[GLES3_ATLAS_PROJECTED] );
	const idVec4 &rect = state.atlasRect[0];
	slot[0].Set( ( light->blockX[map] + rect.x * light->blockEdge ) * texel, ( light->blockY[map] + rect.y * light->blockEdge ) * texel,
		( light->blockX[map] + rect.z * light->blockEdge ) * texel, ( light->blockY[map] + rect.w * light->blockEdge ) * texel );
	slot[1].Set( state.texelDepthBias[0] * state.receiverBiasScale,
		R_ShadowMapProjectedNormalOffsetWorld( state, 0, Max( 0.0f, r_shadowMapNormalOffsetScale.GetFloat() ),
			r_shadowMapDistantNormalOffsetDepth.GetBool() ), 0.0f, 0.0f );
	for ( int row = 0; row < 4; row++ ) {
		idPlane local;
		R_GlobalPlaneToLocal( space->modelMatrix, state.clipPlanes[0][row], local );
		slot[2 + row].Set( local[0], local[1], local[2], local[3] );
	}
	return 1;
}

GLuint RB_GLES3_ShadowAtlasTexture( bool point ) {
	return gles3ShadowAtlas[ point ? GLES3_ATLAS_POINT : GLES3_ATLAS_PROJECTED ];
}

float RB_GLES3_ShadowAtlasTexel( bool point ) {
	const int size = gles3ShadowAtlasSize[ point ? GLES3_ATLAS_POINT : GLES3_ATLAS_PROJECTED ];
	return size > 0 ? 1.0f / size : 0.0f;
}

float RB_GLES3_ShadowLookups( void ) {
	return r_gles3ShadowFilter.GetInteger() > 0 ? 4.0f : 1.0f;
}

/*
===============================================================================

	Init and shutdown

===============================================================================
*/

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
	}
	R_GLES3_Shadows_Shutdown();
}

void R_GLES3_Shadows_Shutdown( void ) {
	memset( gles3ShadowAtlas, 0, sizeof( gles3ShadowAtlas ) );
	memset( gles3ShadowAtlasSize, 0, sizeof( gles3ShadowAtlasSize ) );
	memset( gles3ShadowFbo, 0, sizeof( gles3ShadowFbo ) );
	gles3NumShadowLights = 0;
	gles3ShadowViewDef = NULL;
	gles3BoundShadowLight = NULL;
	gles3ShadowGeneration = -1;
}

#endif /* OPR06_GLES3 */
