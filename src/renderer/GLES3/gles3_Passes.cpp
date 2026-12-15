// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The passes of a view: the classic Doom 3 order the ARB2 backend draws in
	(draw_common.cpp, draw_arb2.cpp, tr_render.cpp), on GLSL ES 3.20.

	depth pre-pass -> per light: stencil shadows, interactions -> light scale
	-> material stages -> fog and blend lights -> material stages after fog
	-> post process stages (on a copy of the frame)

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "../CelShading.h"

/*
===============================================================================

	Spaces, scissors, depth hacks

===============================================================================
*/

static float gles3Projection[16];			// the projection the MVP parms were made with
static bool gles3ProjectionHacked = false;
static bool gles3OffscreenView = false;		// a view drawn into a target of its own: no view scissors
static bool gles3OffscreenBatched = false;	// and its depth fill takes the instances and the merged world

// A 2D view (idGuiModel::EmitFullScreen: menus, HUD, console, text, the retained interface) sets only its world
// space's model view matrix, an identity; the model matrices of its spaces stay zero (R_ClearedFrameAlloc). Its
// vertices are in view space already: the projection alone is its view projection, and a space's model view
// matrix stands for its model matrix, i.e. the classic projection x model view.
static bool RB_GLES3_ViewIs2D( void ) {
	return backEnd.viewDef != NULL && backEnd.viewDef->viewEntitys == NULL;
}

// the view's projection of world space (TRANSFORM_POSITION's rp_vp*), after the projection changed
static void RB_GLES3_UpdateViewProjection( void ) {
	if ( RB_GLES3_ViewIs2D() ) {
		R_GLES3_SetMatrixRows( RP_VP_X, gles3Projection );
	} else {
		float vp[16];
		myGlMultMatrix( backEnd.viewDef->worldSpace.modelViewMatrix, gles3Projection, vp );
		R_GLES3_SetMatrixRows( RP_VP_X, vp );
	}
	R_GLES3_SetMatrixRows( RP_PROJECTION_X, gles3Projection );
}

// after a pass that drew in a space of its own (the shadow overlay's screen): the view's again
void RB_GLES3_RestoreViewProjection( void ) {
	RB_GLES3_UpdateViewProjection();
	backEnd.currentSpace = NULL;
}

void RB_GLES3_SetSpaceMatrices( const viewEntity_t *space ) {
	R_GLES3_SetMatrixRows( RP_MODELVIEW_X, space->modelViewMatrix );
	R_GLES3_SetMatrixRows( RP_MODEL_X, RB_GLES3_ViewIs2D() ? space->modelViewMatrix : space->modelMatrix, 3 );
}

void RB_GLES3_SetSurfaceSpace( const drawSurf_t *surf ) {
	if ( surf->space != backEnd.currentSpace ) {
		backEnd.currentSpace = surf->space;
		RB_SetSurfaceWinding( backEnd.currentSpace );
		RB_GLES3_SetSpaceMatrices( surf->space );
	}
}

void RB_GLES3_SetScissor( const idScreenRect &rect ) {
	if ( gles3OffscreenView ) {
		return;
	}
	if ( r_useScissor.GetBool() && !backEnd.currentScissor.Equals( rect ) ) {
		backEnd.currentScissor = rect;
		glScissor( RB_TileOffsetX() + backEnd.viewDef->viewport.x1 + rect.x1,
			RB_TileOffsetY() + backEnd.viewDef->viewport.y1 + rect.y1,
			rect.x2 + 1 - rect.x1, rect.y2 + 1 - rect.y1 );
	}
}

void RB_GLES3_EnterDepthHack( const viewEntity_t *space ) {
	if ( space->weaponDepthHack ) {
		glDepthRangef( 0.0f, 0.5f );
		R_GetDepthHackProjectionMatrix( backEnd.viewDef, true, 0.0f, gles3Projection );
	} else if ( space->modelDepthHack != 0.0f ) {
		glDepthRangef( 0.0f, 1.0f );
		R_GetDepthHackProjectionMatrix( backEnd.viewDef, false, space->modelDepthHack, gles3Projection );
	} else {
		return;
	}
	gles3ProjectionHacked = true;
	RB_GLES3_UpdateViewProjection();
	RB_GLES3_SetSpaceMatrices( space );
}

void RB_GLES3_LeaveDepthHack( const viewEntity_t *space ) {
	if ( !gles3ProjectionHacked ) {
		return;
	}
	gles3ProjectionHacked = false;
	glDepthRangef( 0.0f, 1.0f );
	memcpy( gles3Projection, backEnd.viewDef->projectionMatrix, sizeof( gles3Projection ) );
	RB_GLES3_UpdateViewProjection();
	RB_GLES3_SetSpaceMatrices( space );
}

static void RB_GLES3_LocalViewOrigin( const viewEntity_t *space, float out[4] ) {
	idVec3 local;
	R_GlobalPointToLocal( space->modelMatrix, backEnd.viewDef->renderView.vieworg, local );
	out[0] = local.x;
	out[1] = local.y;
	out[2] = local.z;
	out[3] = 1.0f;
}

/*
====================
RB_GLES3_BeginDrawingView

Any mirrored or portaled views have already been drawn: the viewport, the
scissor, a depth and stencil clear for a 3D view.
====================
*/
void RB_GLES3_BeginDrawingView( void ) {
	// the view's pass begins: the surface's own clear first where it still waits (gles3_Targets.cpp)
	RB_GLES3_ClearPendingForPass();
	memcpy( gles3Projection, backEnd.viewDef->projectionMatrix, sizeof( gles3Projection ) );
	gles3ProjectionHacked = false;
	RB_GLES3_UpdateViewProjection();

	glViewport( RB_TileOffsetX() + backEnd.viewDef->viewport.x1, RB_TileOffsetY() + backEnd.viewDef->viewport.y1,
		backEnd.viewDef->viewport.x2 + 1 - backEnd.viewDef->viewport.x1,
		backEnd.viewDef->viewport.y2 + 1 - backEnd.viewDef->viewport.y1 );
	glScissor( RB_TileOffsetX() + backEnd.viewDef->viewport.x1 + backEnd.viewDef->scissor.x1,
		RB_TileOffsetY() + backEnd.viewDef->viewport.y1 + backEnd.viewDef->scissor.y1,
		backEnd.viewDef->scissor.x2 + 1 - backEnd.viewDef->scissor.x1,
		backEnd.viewDef->scissor.y2 + 1 - backEnd.viewDef->scissor.y1 );
	backEnd.currentScissor = backEnd.viewDef->scissor;
	backEnd.currentSpace = NULL;

	GL_State( GLS_DEFAULT );
	if ( backEnd.viewDef->viewEntitys ) {
		glStencilMask( 0xff );
		const int stencilBits = idMath::ClampInt( 1, 8, glConfig.stencilBits > 0 ? glConfig.stencilBits : 8 );
		glClearStencil( 1 << ( stencilBits - 1 ) );
		glClear( GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT );
		glEnable( GL_DEPTH_TEST );
	} else {
		glDisable( GL_DEPTH_TEST );
		glDisable( GL_STENCIL_TEST );
	}
	backEnd.glState.faceCulling = -1;	// set again on the next GL_Cull
	GL_Cull( CT_FRONT_SIDED );
}

/*
====================
RB_GLES3_BeginOffscreenView

The current view drawn into the bound target of width x height (the glow's):
its projection, the whole target, depth and stencil cleared (the colour too
with clearColor, black), no view or surface scissors.
====================
*/
void RB_GLES3_BeginOffscreenView( int width, int height, bool clearColor, bool batched ) {
	memcpy( gles3Projection, backEnd.viewDef->projectionMatrix, sizeof( gles3Projection ) );
	gles3ProjectionHacked = false;
	gles3OffscreenView = true;
	gles3OffscreenBatched = batched;
	RB_GLES3_UpdateViewProjection();
	glViewport( 0, 0, width, height );
	glDisable( GL_SCISSOR_TEST );
	backEnd.currentSpace = NULL;
	GL_State( GLS_DEFAULT );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glDepthMask( GL_TRUE );
	glStencilMask( 0xff );
	glClearColor( 0.0f, 0.0f, 0.0f, 1.0f );
	glClearStencil( 1 << ( idMath::ClampInt( 1, 8, glConfig.stencilBits > 0 ? glConfig.stencilBits : 8 ) - 1 ) );
	glClear( GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | ( clearColor ? GL_COLOR_BUFFER_BIT : 0 ) );
	backEnd.glState.forceGlState = true;
	glEnable( GL_DEPTH_TEST );
	backEnd.glState.faceCulling = -1;
	GL_Cull( CT_FRONT_SIDED );
}

void RB_GLES3_EndOffscreenView( void ) {
	gles3OffscreenView = false;
	gles3OffscreenBatched = false;
	glEnable( GL_SCISSOR_TEST );
	backEnd.currentScissor.Clear();
	backEnd.currentSpace = NULL;
}

/*
===============================================================================

	Stage textures

===============================================================================
*/

// the stage's texture matrix as the TEXMATRIX rows
static void RB_GLES3_SetStageTextureMatrix( const float *regs, const textureStage_t *texture ) {
	float matrix[16];
	RB_GetShaderTextureMatrix( regs, texture, matrix );
	R_GLES3_SetMatrixRows( RP_TEXMATRIX_S, matrix, 2 );
}

// the alpha test of the state bits (GLS_ATEST_*) as rp_alphaTest; false when there is none
static bool RB_GLES3_StateAlphaTest( int stateBits ) {
	switch ( stateBits & GLS_ATEST_BITS ) {
		case GLS_ATEST_EQ_255:	R_GLES3_SetParm( RP_ALPHA_TEST, 1.0f, 4.0f, 0.0f, 0.0f ); return true;
		case GLS_ATEST_LT_128:	R_GLES3_SetParm( RP_ALPHA_TEST, 0.5f, 3.0f, 0.0f, 0.0f ); return true;
		case GLS_ATEST_GE_128:	R_GLES3_SetParm( RP_ALPHA_TEST, 0.5f, 2.0f, 0.0f, 0.0f ); return true;
		default:				return false;
	}
}

// a material stage's alphaTest (GL_GREATER & co. against its register) as rp_alphaTest
static void RB_GLES3_StageAlphaTest( const shaderStage_t *pStage, const float *regs ) {
	float mode = 1.0f;
	switch ( pStage->alphaTestMode ) {
		case GL_GEQUAL:		mode = 2.0f; break;
		case GL_LESS:		mode = 3.0f; break;
		case GL_LEQUAL:		mode = 3.0f; break;
		default:			mode = 1.0f; break;
	}
	R_GLES3_SetParm( RP_ALPHA_TEST, regs[ pStage->alphaTestRegister ], mode, 0.0f, 0.0f );
}

static bool RB_GLES3_ImageIsCube( const idImage *image ) {
	return image != NULL && image->GetOpts().textureType == TT_CUBIC;
}

// the view's region of the frame into _currentRender / _currentDepth (gles3_Targets.cpp)
void RB_GLES3_CaptureCurrentRender( void ) {
	const int width = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
	const int height = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
	RB_GLES3_CopyFrameToImage( globalImages->currentRenderImage, RB_TileOffsetX() + backEnd.viewDef->viewport.x1,
		RB_TileOffsetY() + backEnd.viewDef->viewport.y1, width, height, 0 );
	backEnd.currentRenderCopied = true;
}

void RB_GLES3_CaptureCurrentDepth( void ) {
	const int width = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
	const int height = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
	backEnd.currentDepthCopied = RB_GLES3_CopyFrameDepthToImage( globalImages->currentDepthImage,
		RB_TileOffsetX() + backEnd.viewDef->viewport.x1, RB_TileOffsetY() + backEnd.viewDef->viewport.y1, width, height );
}

static bool RB_GLES3_StageUsesImage( const shaderStage_t *pStage, const idImage *image ) {
	if ( pStage->texture.image == image ) {
		return true;
	}
	const newShaderStage_t *newStage = pStage->newStage;
	if ( newStage != NULL ) {
		for ( int i = 0; i < newStage->numFragmentProgramImages; i++ ) {
			if ( newStage->fragmentProgramImages[i] == image ) {
				return true;
			}
		}
	}
	return false;
}

static bool RB_GLES3_MaterialUsesImage( const idMaterial *material, const idImage *image ) {
	for ( int i = 0; i < material->GetNumStages(); i++ ) {
		if ( RB_GLES3_StageUsesImage( material->GetStage( i ), image ) ) {
			return true;
		}
	}
	return false;
}

/*
===============================================================================

	Groups of a pass

	The app's Doom 3 BFG port's WorldMergePass and GPU instancing: the
	surfaces of a pass that draw alike are drawn by the first of them, in one
	draw (RB_GLES3_BeginMergedGroup / RB_GLES3_BeginInstancedGroup): the world
	surfaces of one material merged over the world's vertexes, the surfaces
	of one geometry and material as instances. Only surfaces whose order in
	the pass does not matter join -- opaque and perforated materials (a pixel
	keeps the nearest fragment), the lights' additive interactions, the fog
	and blend lights over the depth they test GL_EQUAL, the stencil volumes'
	counts -- so a group drawn at its first surface changes nothing.

===============================================================================
*/
extern idCVar r_gles3Instancing;
extern idCVar r_softParticleFadeDistance;
extern idCVar r_msaaAlphaToCoverage;
extern idCVar r_gles3InstancingMin;
idCVar r_gles3ShowGroups( "r_gles3ShowGroups", "0", CVAR_RENDERER | CVAR_BOOL,
	"print for every view the merged and instanced draws of the OpenGL ES 3.2 renderer's passes" );

enum gles3PassKind_t {
	GLES3_PASS_DEPTH_PERFORATED,	// the depth pre-pass's alpha tested surfaces
	GLES3_PASS_STAGES,				// material stages
	GLES3_PASS_INTERACTIONS,		// a light's interactions
	GLES3_PASS_FOG,					// a fog or blend light
	GLES3_PASS_SHADOW_VOLUMES		// a light's stencil volumes
};

static const int GLES3_MAX_GROUP_INSTANCES = 256;

struct gles3PassGroup_t {
	bool			merged;			// world surfaces over the world's vertexes; else instances
	bool			drawn;
	int				count;
	int				firstMember;	// into gles3PassMembers, and its rows (instances)
	idScreenRect	scissor;		// the union of its surfaces'
};

// grown, never freed: nothing here may run a destructor at exit()
static gles3PassGroup_t *		gles3PassGroups = NULL;
static int						gles3NumPassGroups = 0;
static int						gles3PassGroupCapacity = 0;
static int *					gles3PassGroupOf = NULL;	// per surface of the list: its group, -1 none
static int *					gles3PassOrder = NULL;
static int *					gles3PassAux = NULL;		// per surface: the stencil volume's indexes and caps
static int						gles3PassSurfCapacity = 0;
static const drawSurf_t **		gles3PassMembers = NULL;
static float *					gles3PassRows = NULL;
static int						gles3NumPassMembers = 0;
static int						gles3PassMemberCapacity = 0;
static const drawSurf_t **		gles3PassList = NULL;		// a light's chain as a list
static int						gles3PassListCapacity = 0;
static const drawSurf_t *const *gles3PassSurfs = NULL;		// the list being grouped, for the sorts
static gles3PassKind_t			gles3PassKind = GLES3_PASS_STAGES;

struct gles3GroupStats_t {
	int		mergedGroups;
	int		mergedSurfaces;
	int		instancedGroups;
	int		instances;
};
static gles3GroupStats_t gles3GroupStats;

static void RB_GLES3_ReservePassSurfs( int count ) {
	if ( gles3PassSurfCapacity >= count ) {
		return;
	}
	if ( gles3PassGroupOf != NULL ) {
		Mem_Free( gles3PassGroupOf );
		Mem_Free( gles3PassOrder );
		Mem_Free( gles3PassAux );
	}
	gles3PassSurfCapacity = Max( count, Max( 1024, gles3PassSurfCapacity * 2 ) );
	gles3PassGroupOf = static_cast<int *>( Mem_Alloc( gles3PassSurfCapacity * sizeof( int ), MA_RENDER ) );
	gles3PassOrder = static_cast<int *>( Mem_Alloc( gles3PassSurfCapacity * sizeof( int ), MA_RENDER ) );
	gles3PassAux = static_cast<int *>( Mem_Alloc( gles3PassSurfCapacity * sizeof( int ), MA_RENDER ) );
}

// a light's chain as a list (gles3PassList)
static int RB_GLES3_ChainToList( const drawSurf_t *chain, const drawSurf_t *chain2 ) {
	int count = 0;
	for ( int c = 0; c < 2; c++ ) {
		for ( const drawSurf_t *surf = c == 0 ? chain : chain2; surf != NULL; surf = surf->nextOnLight ) {
			if ( count == gles3PassListCapacity ) {
				const int capacity = Max( 1024, gles3PassListCapacity * 2 );
				const drawSurf_t **list = static_cast<const drawSurf_t **>( Mem_Alloc( capacity * sizeof( drawSurf_t * ), MA_RENDER ) );
				if ( gles3PassList != NULL ) {
					memcpy( list, gles3PassList, count * sizeof( drawSurf_t * ) );
					Mem_Free( gles3PassList );
				}
				gles3PassList = list;
				gles3PassListCapacity = capacity;
			}
			gles3PassList[ count++ ] = surf;
		}
	}
	return count;
}

static bool R_GLES3_ModelMirrored( const float m[16] );

static bool RB_GLES3_MaterialHasInteractionPrograms( const idMaterial *material ) {
	for ( int stage = 0; stage < material->GetNumStages(); stage++ ) {
		const shaderStage_t *pStage = material->GetStage( stage );
		if ( pStage->lighting == SL_INTERACTION || pStage->newStage != NULL ) {
			return true;
		}
	}
	return false;
}

// The BFG port's R_GPUShaderPassMaterialInstanceable, wider: every stage the stage program's (no program of its own, no
// cinematic or dynamic image), its coordinates its own or a texgen the instances keep (the screen's from the clip
// position, a cube's from the normal, the reflection's from the view brought into each instance's space; not the bump
// mapped reflection's program, the glass warp's, the sky's or the potential correction's streams), blended only
// against the depth: an opaque or perforated material's stages reach a pixel for the nearest surface alone, so
// drawing them stage by stage for all the instances changes nothing (but where a stage ignores the depth)
static bool RB_GLES3_StagesInstanceable( const idMaterial *material ) {
	if ( material->GetSort() >= SS_POST_PROCESS || material->HasSubview()
			|| ( material->Coverage() != MC_OPAQUE && material->Coverage() != MC_PERFORATED ) ) {
		return false;
	}
	for ( int stage = 0; stage < material->GetNumStages(); stage++ ) {
		const shaderStage_t *pStage = material->GetStage( stage );
		if ( pStage->newStage != NULL || pStage->texture.cinematic != NULL || pStage->texture.dynamic != DI_STATIC
				|| ( pStage->drawStateBits & GLS_DEPTHFUNC_ALWAYS ) != 0 ) {
			return false;
		}
		switch ( pStage->texture.texgen ) {
			case TG_EXPLICIT:
			case TG_SCREEN:
			case TG_SCREEN2:
			case TG_DIFFUSE_CUBE:
				break;
			case TG_REFLECT_CUBE:
				if ( material->GetBumpStage() != NULL ) {
					return false;	// bumpyEnvironment.vfp's
				}
				break;
			default:
				return false;
		}
	}
	return material->GetNumStages() > 0;
}

static bool RB_GLES3_MaterialUsesImage( const idMaterial *material, const idImage *image );

// what every surface of a group must be: drawn as it is, no depth hack, no stream of its own
static bool RB_GLES3_GroupableSurf( const drawSurf_t *surf ) {
	const idMaterial *material = surf->material;
	return surf->geo != NULL && surf->geo->numIndexes > 0 && surf->space != NULL && material != NULL
		&& !surf->space->weaponDepthHack && surf->space->modelDepthHack == 0.0f
		&& !material->TestMaterialFlag( MF_POLYGONOFFSET ) && material->Deform() == DFRM_NONE
		&& surf->decalColorCache == NULL && surf->dynamicTexCoords == NULL;
}

static bool RB_GLES3_MergeCandidate( const drawSurf_t *surf, gles3PassKind_t kind ) {
	if ( !RB_GLES3_GroupableSurf( surf ) || surf->geo->indexes == NULL || RB_GLES3_WorldBase( surf->geo ) < 0 ) {
		return false;
	}
	// the stages and the interactions read the normals and tangents too (reflections, bump maps): the world's buffer
	// has them once the front end derived them for the surface's own (R_CreateAmbientCache, for a lit material)
	if ( ( kind == GLES3_PASS_INTERACTIONS || ( kind == GLES3_PASS_STAGES && surf->material->ReceivesLighting() ) )
			&& RB_GLES3_WorldBaseLit( surf->geo ) < 0 ) {
		return false;
	}
	const idMaterial *material = surf->material;
	switch ( kind ) {
		case GLES3_PASS_DEPTH_PERFORATED:
			// the alpha tested world (grates, fences, foliage): one draw a material state, its alpha stages as each
			// member's (the key compares the material and its registers)
			return material->Coverage() == MC_PERFORATED && material->GetSort() != SS_SUBVIEW;
		case GLES3_PASS_STAGES:
			if ( ( material->Coverage() != MC_OPAQUE && material->Coverage() != MC_PERFORATED )
					|| material->GetSort() == SS_SUBVIEW || material->GetSort() >= SS_POST_PROCESS
					|| material->HasSubview() || material->TestMaterialFlag( MF_NEED_CURRENT_RENDER )
					|| RB_GLES3_MaterialUsesImage( material, globalImages->currentRenderImage )
					|| RB_GLES3_MaterialUsesImage( material, globalImages->currentDepthImage ) ) {
				return false;
			}
			for ( int stage = 0; stage < material->GetNumStages(); stage++ ) {
				const texgen_t texgen = material->GetStage( stage )->texture.texgen;
				if ( texgen == TG_SKYBOX_CUBE || texgen == TG_WOBBLESKY_CUBE || texgen == TG_GLASSWARP || texgen == TG_POT_CORRECTION ) {
					return false;
				}
			}
			return true;
		case GLES3_PASS_INTERACTIONS:
			return true;
		case GLES3_PASS_FOG:
			return !surf->scissorRect.IsEmpty();
		default:
			return false;
	}
}

static bool RB_GLES3_InstanceCandidate( const drawSurf_t *surf, gles3PassKind_t kind ) {
	if ( !r_gles3Instancing.GetBool() || !RB_GLES3_GroupableSurf( surf ) ) {
		return false;
	}
	const idMaterial *material = surf->material;
	if ( kind == GLES3_PASS_SHADOW_VOLUMES ) {
		const srfTriangles_t *tri = surf->geo;
		return tri->shadowCache != NULL && tri->shadowCache->vbo != 0;
	}
	if ( !RB_GLES3_GeometryInstanceable( surf->geo ) ) {
		return false;
	}
	switch ( kind ) {
		case GLES3_PASS_DEPTH_PERFORATED:
			return material->Coverage() == MC_PERFORATED && material->GetSort() != SS_SUBVIEW;
		case GLES3_PASS_STAGES:
			return RB_GLES3_StagesInstanceable( material );
		case GLES3_PASS_INTERACTIONS:
			// the interaction stages' own programs have their INSTANCED variant too (gles3PreyInteractionVS)
			return true;
		case GLES3_PASS_FOG:
			return !surf->scissorRect.IsEmpty();
		default:
			return false;
	}
}

static int RB_GLES3_ComparePointers( const void *a, const void *b ) {
	return a == b ? 0 : ( reinterpret_cast<uintptr_t>( a ) < reinterpret_cast<uintptr_t>( b ) ? -1 : 1 );
}

// the material and its registers: what a group's stages draw with
static int RB_GLES3_CompareMaterialState( const drawSurf_t *a, const drawSurf_t *b ) {
	int c = RB_GLES3_ComparePointers( a->material, b->material );
	if ( c != 0 || a->shaderRegisters == b->shaderRegisters ) {
		return c;
	}
	if ( a->shaderRegisters == NULL || b->shaderRegisters == NULL ) {
		return a->shaderRegisters == NULL ? -1 : 1;
	}
	return memcmp( a->shaderRegisters, b->shaderRegisters, a->material->GetNumRegisters() * sizeof( float ) );
}

// the merged world's key: what a group's stages draw with, and its space
static int RB_GLES3_MergeKey( int ia, int ib ) {
	const drawSurf_t *a = gles3PassSurfs[ia];
	const drawSurf_t *b = gles3PassSurfs[ib];
	int c = 0;
	if ( gles3PassKind != GLES3_PASS_FOG ) {
		c = RB_GLES3_CompareMaterialState( a, b );
	}
	if ( c == 0 ) {
		c = memcmp( a->space->modelMatrix, b->space->modelMatrix, sizeof( a->space->modelMatrix ) );
	}
	return c;
}

// the instances' key: the same triangles drawn alike, the same winding and scissor
static int RB_GLES3_InstanceKey( int ia, int ib ) {
	const drawSurf_t *a = gles3PassSurfs[ia];
	const drawSurf_t *b = gles3PassSurfs[ib];
	const srfTriangles_t *ta = a->geo;
	const srfTriangles_t *tb = b->geo;
	int c = 0;
	if ( gles3PassKind == GLES3_PASS_SHADOW_VOLUMES ) {
		c = RB_GLES3_ComparePointers( ta->shadowCache, tb->shadowCache );
		if ( c == 0 ) {
			c = gles3PassAux[ia] < gles3PassAux[ib] ? -1 : ( gles3PassAux[ia] > gles3PassAux[ib] ? 1 : 0 );
		}
	} else {
		c = RB_GLES3_ComparePointers( ta->ambientCache, tb->ambientCache );
	}
	if ( c == 0 ) {
		c = RB_GLES3_ComparePointers( ta->indexCache, tb->indexCache );
	}
	if ( c == 0 && ta->indexCache == NULL ) {
		c = RB_GLES3_ComparePointers( ta->indexes, tb->indexes );
	}
	if ( c == 0 ) {
		c = ta->numIndexes < tb->numIndexes ? -1 : ( ta->numIndexes > tb->numIndexes ? 1 : 0 );
	}
	if ( c == 0 && gles3PassKind != GLES3_PASS_FOG && gles3PassKind != GLES3_PASS_SHADOW_VOLUMES ) {
		c = RB_GLES3_CompareMaterialState( a, b );
	}
	if ( c == 0 ) {
		const bool ma = R_GLES3_ModelMirrored( a->space->modelMatrix );
		const bool mb = R_GLES3_ModelMirrored( b->space->modelMatrix );
		c = ma == mb ? 0 : ( ma ? 1 : -1 );
	}
	if ( c == 0 ) {
		const int ra[4] = { a->scissorRect.x1, a->scissorRect.y1, a->scissorRect.x2, a->scissorRect.y2 };
		const int rb[4] = { b->scissorRect.x1, b->scissorRect.y1, b->scissorRect.x2, b->scissorRect.y2 };
		for ( int k = 0; k < 4 && c == 0; k++ ) {
			c = ra[k] < rb[k] ? -1 : ( ra[k] > rb[k] ? 1 : 0 );
		}
	}
	return c;
}

static int RB_GLES3_CompareMerge( const void *pa, const void *pb ) {
	const int ia = *static_cast<const int *>( pa );
	const int ib = *static_cast<const int *>( pb );
	const int c = RB_GLES3_MergeKey( ia, ib );
	return c != 0 ? c : ia - ib;
}

static int RB_GLES3_CompareInstance( const void *pa, const void *pb ) {
	const int ia = *static_cast<const int *>( pa );
	const int ib = *static_cast<const int *>( pb );
	const int c = RB_GLES3_InstanceKey( ia, ib );
	return c != 0 ? c : ia - ib;
}

// equal but for the list order: one group
static bool RB_GLES3_SameGroupKey( int ia, int ib, bool merged ) {
	return ( merged ? RB_GLES3_MergeKey( ia, ib ) : RB_GLES3_InstanceKey( ia, ib ) ) == 0;
}

static void RB_GLES3_ReserveMembers( int count ) {
	if ( gles3PassMemberCapacity >= count ) {
		return;
	}
	const int capacity = Max( count, Max( 1024, gles3PassMemberCapacity * 2 ) );
	const drawSurf_t **members = static_cast<const drawSurf_t **>( Mem_Alloc( capacity * sizeof( drawSurf_t * ), MA_RENDER ) );
	float *rows = static_cast<float *>( Mem_Alloc( capacity * 12 * sizeof( float ), MA_RENDER ) );
	if ( gles3PassMembers != NULL ) {
		memcpy( members, gles3PassMembers, gles3NumPassMembers * sizeof( drawSurf_t * ) );
		memcpy( rows, gles3PassRows, gles3NumPassMembers * 12 * sizeof( float ) );
		Mem_Free( gles3PassMembers );
		Mem_Free( gles3PassRows );
	}
	gles3PassMembers = members;
	gles3PassRows = rows;
	gles3PassMemberCapacity = capacity;
}

static void RB_GLES3_AddPassGroup( const int *indexes, int count, bool merged ) {
	if ( gles3NumPassGroups == gles3PassGroupCapacity ) {
		const int capacity = Max( 256, gles3PassGroupCapacity * 2 );
		gles3PassGroup_t *groups = static_cast<gles3PassGroup_t *>( Mem_Alloc( capacity * sizeof( gles3PassGroup_t ), MA_RENDER ) );
		if ( gles3PassGroups != NULL ) {
			memcpy( groups, gles3PassGroups, gles3NumPassGroups * sizeof( gles3PassGroup_t ) );
			Mem_Free( gles3PassGroups );
		}
		gles3PassGroups = groups;
		gles3PassGroupCapacity = capacity;
	}
	RB_GLES3_ReserveMembers( gles3NumPassMembers + count );
	gles3PassGroup_t &group = gles3PassGroups[ gles3NumPassGroups ];
	group.merged = merged;
	group.drawn = false;
	group.count = count;
	group.firstMember = gles3NumPassMembers;
	group.scissor.Clear();
	// the members in the list's order: the first is the one the pass meets first
	int sorted[GLES3_MAX_GROUP_INSTANCES];
	const int n = Min( count, GLES3_MAX_GROUP_INSTANCES );
	memcpy( sorted, indexes, n * sizeof( int ) );
	for ( int i = 1; i < n; i++ ) {
		const int value = sorted[i];
		int j = i - 1;
		for ( ; j >= 0 && sorted[j] > value; j-- ) {
			sorted[j + 1] = sorted[j];
		}
		sorted[j + 1] = value;
	}
	for ( int k = 0; k < n; k++ ) {
		const drawSurf_t *surf = gles3PassSurfs[ sorted[k] ];
		gles3PassMembers[ gles3NumPassMembers + k ] = surf;
		R_GLES3_InstanceRows( surf->space->modelMatrix, &gles3PassRows[ ( gles3NumPassMembers + k ) * 12 ] );
		group.scissor.Union( surf->scissorRect );
		gles3PassGroupOf[ sorted[k] ] = gles3NumPassGroups;
	}
	group.count = n;
	gles3NumPassMembers += n;
	gles3NumPassGroups++;
	if ( merged ) {
		gles3GroupStats.mergedGroups++;
		gles3GroupStats.mergedSurfaces += n;
	} else {
		gles3GroupStats.instancedGroups++;
		gles3GroupStats.instances += n;
	}
}

/*
====================
RB_GLES3_BuildPassGroups

The groups of the list's surfaces for the pass (those skip[] leaves): the
world's first, then the instances of what is left. gles3PassGroupOf holds
every surface's group.
====================
*/
static void RB_GLES3_BuildPassGroups( const drawSurf_t *const *surfs, int count, gles3PassKind_t kind, const bool *skip ) {
	gles3NumPassGroups = 0;
	gles3NumPassMembers = 0;
	RB_GLES3_ReservePassSurfs( count );
	for ( int i = 0; i < count; i++ ) {
		gles3PassGroupOf[i] = -1;
	}
	if ( count < 2 ) {
		return;
	}
	gles3PassSurfs = surfs;
	gles3PassKind = kind;
	// the world surfaces, merged
	if ( kind != GLES3_PASS_SHADOW_VOLUMES && !gles3OffscreenView && RB_GLES3_BeginWorldMerge() ) {
		int candidates = 0;
		for ( int i = 0; i < count; i++ ) {
			if ( ( skip == NULL || !skip[i] ) && RB_GLES3_MergeCandidate( surfs[i], kind ) ) {
				gles3PassOrder[ candidates++ ] = i;
			}
		}
		if ( candidates > 1 ) {
			qsort( gles3PassOrder, candidates, sizeof( int ), RB_GLES3_CompareMerge );
			for ( int first = 0; first < candidates; ) {
				int run = 1;
				while ( first + run < candidates && run < GLES3_MAX_GROUP_INSTANCES
						&& RB_GLES3_SameGroupKey( gles3PassOrder[first], gles3PassOrder[ first + run ], true ) ) {
					run++;
				}
				if ( run > 1 ) {
					RB_GLES3_AddPassGroup( gles3PassOrder + first, run, true );
				}
				first += run;
			}
		}
	}
	// the instances of the others
	if ( r_gles3Instancing.GetBool() && !gles3OffscreenView ) {
		int candidates = 0;
		for ( int i = 0; i < count; i++ ) {
			if ( gles3PassGroupOf[i] < 0 && ( skip == NULL || !skip[i] ) && RB_GLES3_InstanceCandidate( surfs[i], kind ) ) {
				gles3PassOrder[ candidates++ ] = i;
			}
		}
		const int minimum = Max( 2, r_gles3InstancingMin.GetInteger() );
		if ( candidates >= minimum ) {
			qsort( gles3PassOrder, candidates, sizeof( int ), RB_GLES3_CompareInstance );
			for ( int first = 0; first < candidates; ) {
				int run = 1;
				while ( first + run < candidates && run < GLES3_MAX_GROUP_INSTANCES
						&& RB_GLES3_SameGroupKey( gles3PassOrder[first], gles3PassOrder[ first + run ], false ) ) {
					run++;
				}
				if ( run >= minimum ) {
					RB_GLES3_AddPassGroup( gles3PassOrder + first, run, false );
				}
				first += run;
			}
		}
	}
}

/*
====================
RB_GLES3_PassGroupBegin

Whether the list's surface i is drawn by the pass: false for a group's surface
another drew. A group's first surface begins the group's draws; surf is then a
copy of it with the group's scissor.
====================
*/
static bool RB_GLES3_PassGroupBegin( int i, const drawSurf_t *&surf, drawSurf_t &copy, bool &began ) {
	began = false;
	const int g = gles3PassGroupOf != NULL && i < gles3PassSurfCapacity ? gles3PassGroupOf[i] : -1;
	if ( g < 0 || g >= gles3NumPassGroups ) {
		return true;
	}
	gles3PassGroup_t &group = gles3PassGroups[g];
	if ( group.drawn ) {
		return false;
	}
	group.drawn = true;
	copy = *surf;
	copy.scissorRect = group.scissor;
	surf = &copy;
	if ( group.merged ) {
		RB_GLES3_BeginMergedGroup( copy.geo, gles3PassMembers + group.firstMember, group.count );
	} else {
		RB_GLES3_BeginInstancedGroup( copy.geo, gles3PassRows + group.firstMember * 12, group.count );
	}
	began = true;
	return true;
}

static void RB_GLES3_PassGroupEnd( bool began ) {
	if ( began ) {
		RB_GLES3_EndGroup();
		backEnd.currentSpace = NULL;	// an instanced draw set the world's parms
	}
}

// the parms of the space every instanced program works in: the world's (the instances bring them into theirs)
static void RB_GLES3_SetInstancesSpace( void ) {
	static const float identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	R_GLES3_SetMatrixRows( RP_MODEL_X, identity, 3 );
	R_GLES3_SetMatrixRows( RP_MODELVIEW_X, backEnd.viewDef->worldSpace.modelViewMatrix );
}

void RB_GLES3_ShowGroups( void ) {
	gles3FrameStats.mergedDraws += gles3GroupStats.mergedGroups;
	gles3FrameStats.mergedSurfaces += gles3GroupStats.mergedSurfaces;
	if ( r_gles3ShowGroups.GetBool() && backEnd.viewDef->viewEntitys != NULL ) {
		common->Printf( "GLES3 groups: %d merged world draws of %d surfaces, %d instanced draws of %d instances\n",
			gles3GroupStats.mergedGroups, gles3GroupStats.mergedSurfaces, gles3GroupStats.instancedGroups, gles3GroupStats.instances );
	}
	memset( &gles3GroupStats, 0, sizeof( gles3GroupStats ) );
}

/*
===============================================================================

	Depth pre-pass

===============================================================================
*/

static void RB_GLES3_T_FillDepthBuffer( const drawSurf_t *surf ) {
	const idMaterial *shader = surf->material;
	const srfTriangles_t *tri = surf->geo;
	if ( !shader->IsDrawn() || tri == NULL || !tri->numIndexes || shader->Coverage() == MC_TRANSLUCENT ) {
		return;
	}
	const float *regs = surf->shaderRegisters;
	const int stageCount = shader->GetNumStages();
	int stage = 0;
	for ( ; stage < stageCount; stage++ ) {
		if ( regs[ shader->GetStage( stage )->conditionRegister ] != 0 ) {
			break;
		}
	}
	if ( stage == stageCount ) {
		return;	// no stage of it is on
	}
	if ( !RB_GLES3_BindDrawVerts( tri, false ) ) {
		return;
	}
	RB_GLES3_SetSurfaceSpace( surf );
	RB_GLES3_SetScissor( surf->scissorRect );
	RB_GLES3_EnterDepthHack( surf->space );

	if ( shader->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glEnable( GL_POLYGON_OFFSET_FILL );
		glPolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
	}
	GL_Cull( shader->GetCullType() );

	float color[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	if ( shader->GetSort() == SS_SUBVIEW ) {
		// subviews down-modulate the colour buffer by the overbright
		GL_State( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS );
		color[0] = color[1] = color[2] = 1.0f / backEnd.overBright;
	}

	bool drawSolid = shader->Coverage() == MC_OPAQUE;
	if ( shader->Coverage() == MC_PERFORATED ) {
		// r_msaaAlphaToCoverage: the GL module's RB_UseAlphaToCoverage, a perforated surface into a multisampled target
		const bool alphaCoverage = r_msaaAlphaToCoverage.GetBool() && !gles3OffscreenView && backEnd.renderTexture == NULL
			&& RB_GLES3_FrameSamples() > 1;
		if ( alphaCoverage ) {
			glEnable( GL_SAMPLE_ALPHA_TO_COVERAGE );
		}
		bool didDraw = false;
		for ( stage = 0; stage < stageCount; stage++ ) {
			const shaderStage_t *pStage = shader->GetStage( stage );
			if ( !pStage->hasAlphaTest || regs[ pStage->conditionRegister ] == 0 ) {
				continue;
			}
			didDraw = true;
			color[3] = regs[ pStage->color.registers[3] ];
			if ( color[3] <= 0 || pStage->texture.image == NULL || RB_GLES3_ImageIsCube( pStage->texture.image ) ) {
				continue;
			}
			int variant = GLES3_VAR_ALPHA_TEST | RB_GLES3_GroupVariant() | ( alphaCoverage ? GLES3_VAR_ALPHA_COVERAGE : 0 );
			if ( pStage->texture.hasMatrix ) {
				variant |= GLES3_VAR_TEXMATRIX;
				RB_GLES3_SetStageTextureMatrix( regs, &pStage->texture );
			}
			gles3Program_t *program = R_GLES3_Program( GLES3_PROG_DEPTH, variant );
			if ( program == NULL ) {
				continue;
			}
			RB_GLES3_StageAlphaTest( pStage, regs );
			R_GLES3_SetParm( RP_COLOR, color );
			GL_SelectTexture( 0 );
			pStage->texture.image->Bind();
			R_GLES3_UseProgram( program );
			RB_GLES3_DrawElements( tri );
		}
		if ( alphaCoverage ) {
			glDisable( GL_SAMPLE_ALPHA_TO_COVERAGE );
		}
		if ( !didDraw ) {
			drawSolid = true;
		}
	}
	if ( drawSolid ) {
		gles3Program_t *program = R_GLES3_Program( GLES3_PROG_DEPTH, RB_GLES3_GroupVariant() );
		if ( program != NULL ) {
			color[3] = 1.0f;
			R_GLES3_SetParm( RP_COLOR, color );
			R_GLES3_UseProgram( program );
			RB_GLES3_DrawElements( tri );
		}
	}

	if ( shader->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glDisable( GL_POLYGON_OFFSET_FILL );
	}
	if ( shader->GetSort() == SS_SUBVIEW ) {
		GL_State( GLS_DEPTHFUNC_LESS );
	}
	RB_GLES3_LeaveDepthHack( surf->space );
}

/*
====================
The depth pre-pass's instances

The opaque surfaces of one geometry and material (the same mesh of a model's
entities) fill the depth as instances of one draw (r_gles3Instancing): their
model rows per instance, the view's projection the same, TRANSFORM_POSITION the
same expression as every later pass's, so their depth is the one GL_EQUAL
finds. Not instances: perforated and translucent surfaces, polygon offset,
subviews' modulation, depth hacked spaces (the weapon), packed and streamed
geometry.
====================
*/
idCVar r_gles3Instancing( "r_gles3Instancing", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: the depth pre-pass and the shadow map casters draw the entities of one model as instances of one draw" );
idCVar r_gles3InstancingMin( "r_gles3InstancingMin", "2", CVAR_RENDERER | CVAR_INTEGER,
	"the fewest surfaces of one geometry drawn as instances", 2, 64 );

struct gles3DepthInstance_t {
	const drawSurf_t *	surf;
	int					index;
	bool				mirrored;
};

// grown, never freed: nothing here may run a destructor at exit()
static gles3DepthInstance_t *	gles3DepthInstances = NULL;
static int						gles3DepthInstanceCapacity = 0;
static bool *					gles3DepthHandled = NULL;
static int						gles3DepthHandledCapacity = 0;
static float *					gles3DepthRows = NULL;
static int						gles3DepthRowsCapacity = 0;

static bool RB_GLES3_DepthInstanceable( const drawSurf_t *surf ) {
	const idMaterial *shader = surf->material;
	if ( shader == NULL || !shader->IsDrawn() || shader->Coverage() != MC_OPAQUE || shader->TestMaterialFlag( MF_POLYGONOFFSET )
			|| shader->GetSort() == SS_SUBVIEW ) {
		return false;
	}
	if ( surf->space == NULL || surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f
			|| !RB_GLES3_GeometryInstanceable( surf->geo ) ) {
		return false;
	}
	// T_FillDepthBuffer's test: a stage of it is on
	const float *regs = surf->shaderRegisters;
	for ( int stage = 0; stage < shader->GetNumStages(); stage++ ) {
		if ( regs[ shader->GetStage( stage )->conditionRegister ] != 0 ) {
			return true;
		}
	}
	return false;
}

static bool R_GLES3_ModelMirrored( const float m[16] ) {
	const float det = m[0] * ( m[5] * m[10] - m[6] * m[9] ) - m[4] * ( m[1] * m[10] - m[2] * m[9] ) + m[8] * ( m[1] * m[6] - m[2] * m[5] );
	return det < 0.0f;
}

static int RB_GLES3_CompareDepthInstances( const void *a, const void *b ) {
	const gles3DepthInstance_t *ia = static_cast<const gles3DepthInstance_t *>( a );
	const gles3DepthInstance_t *ib = static_cast<const gles3DepthInstance_t *>( b );
	if ( ia->surf->geo != ib->surf->geo ) {
		return reinterpret_cast<uintptr_t>( ia->surf->geo ) < reinterpret_cast<uintptr_t>( ib->surf->geo ) ? -1 : 1;
	}
	if ( ia->surf->material != ib->surf->material ) {
		return reinterpret_cast<uintptr_t>( ia->surf->material ) < reinterpret_cast<uintptr_t>( ib->surf->material ) ? -1 : 1;
	}
	if ( ia->mirrored != ib->mirrored ) {
		return ia->mirrored ? 1 : -1;
	}
	return ia->index - ib->index;
}

// the instanced draws; handled[i] set for every surface they drew
static void RB_GLES3_FillDepthInstances( drawSurf_t **drawSurfs, int numDrawSurfs, bool *handled ) {
	if ( gles3DepthInstanceCapacity < numDrawSurfs ) {
		if ( gles3DepthInstances != NULL ) {
			Mem_Free( gles3DepthInstances );
		}
		gles3DepthInstanceCapacity = Max( numDrawSurfs, Max( 1024, gles3DepthInstanceCapacity * 2 ) );
		gles3DepthInstances = static_cast<gles3DepthInstance_t *>( Mem_Alloc( gles3DepthInstanceCapacity * sizeof( gles3DepthInstance_t ), MA_RENDER ) );
	}
	int count = 0;
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		if ( RB_GLES3_DepthInstanceable( drawSurfs[i] ) ) {
			gles3DepthInstance_t &instance = gles3DepthInstances[ count++ ];
			instance.surf = drawSurfs[i];
			instance.index = i;
			instance.mirrored = R_GLES3_ModelMirrored( drawSurfs[i]->space->modelMatrix );
		}
	}
	if ( count < r_gles3InstancingMin.GetInteger() ) {
		return;
	}
	qsort( gles3DepthInstances, count, sizeof( gles3DepthInstance_t ), RB_GLES3_CompareDepthInstances );
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_DEPTH, GLES3_VAR_INSTANCED );
	if ( program == NULL ) {
		return;
	}
	const int minimum = r_gles3InstancingMin.GetInteger();
	for ( int first = 0; first < count; ) {
		const gles3DepthInstance_t &head = gles3DepthInstances[first];
		int run = 1;
		while ( first + run < count && gles3DepthInstances[ first + run ].surf->geo == head.surf->geo
				&& gles3DepthInstances[ first + run ].surf->material == head.surf->material
				&& gles3DepthInstances[ first + run ].mirrored == head.mirrored ) {
			run++;
		}
		if ( run >= minimum && RB_GLES3_BindDrawVerts( head.surf->geo, false ) ) {
			if ( gles3DepthRowsCapacity < run ) {
				if ( gles3DepthRows != NULL ) {
					Mem_Free( gles3DepthRows );
				}
				gles3DepthRowsCapacity = Max( run, Max( 256, gles3DepthRowsCapacity * 2 ) );
				gles3DepthRows = static_cast<float *>( Mem_Alloc( gles3DepthRowsCapacity * 12 * sizeof( float ), MA_RENDER ) );
			}
			for ( int k = 0; k < run; k++ ) {
				R_GLES3_InstanceRows( gles3DepthInstances[ first + k ].surf->space->modelMatrix, &gles3DepthRows[ k * 12 ] );
			}
			RB_GLES3_SetSurfaceSpace( head.surf );		// the winding of the run
			RB_GLES3_SetScissor( backEnd.viewDef->scissor );
			GL_Cull( head.surf->material->GetCullType() );
			R_GLES3_SetParm( RP_COLOR, 0.0f, 0.0f, 0.0f, 1.0f );
			R_GLES3_UseProgram( program );
			if ( RB_GLES3_DrawElementsInstanced( head.surf->geo, gles3DepthRows, run ) ) {
				for ( int k = 0; k < run; k++ ) {
					handled[ gles3DepthInstances[ first + k ].index ] = true;
				}
			}
		}
		first += run;
	}
}

/*
====================
The depth pre-pass's merged world

The opaque world surfaces left after the instances, a few draws of the world's
positions (gles3_WorldMerge.cpp): one for each culling of each space.
====================
*/
static const drawSurf_t **	gles3MergeSurfs = NULL;
static int					gles3MergeSurfCapacity = 0;

static bool RB_GLES3_DepthMergeable( const drawSurf_t *surf ) {
	const idMaterial *shader = surf->material;
	if ( shader == NULL || !shader->IsDrawn() || shader->Coverage() != MC_OPAQUE || shader->TestMaterialFlag( MF_POLYGONOFFSET )
			|| shader->GetSort() == SS_SUBVIEW || surf->geo == NULL || surf->geo->numIndexes <= 0 ) {
		return false;
	}
	if ( surf->space == NULL || surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f
			|| RB_GLES3_WorldBase( surf->geo ) < 0 ) {
		return false;
	}
	const float *regs = surf->shaderRegisters;
	for ( int stage = 0; stage < shader->GetNumStages(); stage++ ) {
		if ( regs[ shader->GetStage( stage )->conditionRegister ] != 0 ) {
			return true;
		}
	}
	return false;
}

static int RB_GLES3_CompareMergeSurfs( const void *a, const void *b ) {
	const drawSurf_t *sa = *static_cast<const drawSurf_t *const *>( a );
	const drawSurf_t *sb = *static_cast<const drawSurf_t *const *>( b );
	if ( sa->space != sb->space ) {
		return reinterpret_cast<uintptr_t>( sa->space ) < reinterpret_cast<uintptr_t>( sb->space ) ? -1 : 1;
	}
	return static_cast<int>( sa->material->GetCullType() ) - static_cast<int>( sb->material->GetCullType() );
}

static void RB_GLES3_FillDepthWorld( drawSurf_t **drawSurfs, int numDrawSurfs, bool *handled ) {
	if ( gles3MergeSurfCapacity < numDrawSurfs ) {
		if ( gles3MergeSurfs != NULL ) {
			Mem_Free( gles3MergeSurfs );
		}
		gles3MergeSurfCapacity = Max( numDrawSurfs, Max( 1024, gles3MergeSurfCapacity * 2 ) );
		gles3MergeSurfs = static_cast<const drawSurf_t **>( Mem_Alloc( gles3MergeSurfCapacity * sizeof( drawSurf_t * ), MA_RENDER ) );
	}
	int count = 0;
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		if ( !handled[i] && RB_GLES3_DepthMergeable( drawSurfs[i] ) ) {
			gles3MergeSurfs[ count++ ] = drawSurfs[i];
			handled[i] = true;		// drawn below, merged or alone
		}
	}
	if ( count == 0 ) {
		return;
	}
	qsort( gles3MergeSurfs, count, sizeof( drawSurf_t * ), RB_GLES3_CompareMergeSurfs );
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_DEPTH, 0 );
	for ( int first = 0; first < count; ) {
		int run = 1;
		while ( first + run < count && gles3MergeSurfs[ first + run ]->space == gles3MergeSurfs[first]->space
				&& gles3MergeSurfs[ first + run ]->material->GetCullType() == gles3MergeSurfs[first]->material->GetCullType() ) {
			run++;
		}
		bool drawn = false;
		if ( run > 1 && program != NULL ) {
			RB_GLES3_SetSurfaceSpace( gles3MergeSurfs[first] );
			RB_GLES3_SetScissor( backEnd.viewDef->scissor );
			GL_Cull( gles3MergeSurfs[first]->material->GetCullType() );
			R_GLES3_SetParm( RP_COLOR, 0.0f, 0.0f, 0.0f, 1.0f );
			R_GLES3_UseProgram( program );
			drawn = RB_GLES3_DrawMergedWorld( gles3MergeSurfs + first, run );
		}
		if ( !drawn ) {
			for ( int k = 0; k < run; k++ ) {
				RB_GLES3_T_FillDepthBuffer( gles3MergeSurfs[ first + k ] );
			}
		}
		first += run;
	}
}

void RB_GLES3_FillDepthBuffer( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	if ( !backEnd.viewDef->viewEntitys ) {
		return;	// 2D
	}
	GL_State( GLS_DEPTHFUNC_LESS );
	// the stencil test on for the shadows: without it the ambient and light passes may z-fight
	glEnable( GL_STENCIL_TEST );
	glStencilFunc( GL_ALWAYS, 1, 255 );
	backEnd.currentSpace = NULL;
	if ( gles3DepthHandledCapacity < numDrawSurfs ) {
		if ( gles3DepthHandled != NULL ) {
			Mem_Free( gles3DepthHandled );
		}
		gles3DepthHandledCapacity = Max( numDrawSurfs, Max( 1024, gles3DepthHandledCapacity * 2 ) );
		gles3DepthHandled = static_cast<bool *>( Mem_Alloc( gles3DepthHandledCapacity * sizeof( bool ), MA_RENDER ) );
	}
	memset( gles3DepthHandled, 0, numDrawSurfs * sizeof( bool ) );
	// the surfaces sorted before the opaque ones first, in their order, as retail draws them: a subview's surface
	// (a mirror, a portal, the sky) keeps the subview drawn under it, modulated, and writes the depth that keeps the
	// black every surface behind it writes off it. The instances and the merged world below are drawn before every
	// other surface: first, they blacked the mirrors out.
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		const idMaterial *material = drawSurfs[i]->material;
		if ( material == NULL || material->GetSort() >= SS_OPAQUE ) {
			continue;
		}
		RB_GLES3_T_FillDepthBuffer( drawSurfs[i] );
		gles3DepthHandled[i] = true;
	}
	if ( r_gles3Instancing.GetBool() && ( !gles3OffscreenView || gles3OffscreenBatched ) ) {
		RB_GLES3_FillDepthInstances( drawSurfs, numDrawSurfs, gles3DepthHandled );
	}
	if ( ( !gles3OffscreenView || gles3OffscreenBatched ) && RB_GLES3_BeginWorldMerge() ) {
		RB_GLES3_FillDepthWorld( drawSurfs, numDrawSurfs, gles3DepthHandled );
	}
	// the alpha tested surfaces of one geometry and material as instances
	RB_GLES3_BuildPassGroups( drawSurfs, numDrawSurfs, GLES3_PASS_DEPTH_PERFORATED, gles3DepthHandled );
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		if ( gles3DepthHandled[i] ) {
			continue;
		}
		const drawSurf_t *surf = drawSurfs[i];
		drawSurf_t copy;
		bool began;
		if ( RB_GLES3_PassGroupBegin( i, surf, copy, began ) ) {
			RB_GLES3_T_FillDepthBuffer( surf );
			RB_GLES3_PassGroupEnd( began );
		}
	}
	GL_Cull( CT_FRONT_SIDED );
}

/*
===============================================================================

	Material stages

===============================================================================
*/

/*
====================
RB_GLES3_SoftParticleFade

How a stage's blend fades a particle out (soft_particle.fs' rp_post1.w), or -1 for a blend it cannot. The GL module's
BSE effects blend or add (its two blends: the alpha, the colour); PREY's particles blend in ten ways
(materials/particles.mtr): each fades toward the colour that leaves the scene as it was. The alpha where the source
is weighed by it, black and clear where the destination's factor goes to one with them (add, screen, inverse, the
premultiplied blend), white for a filter.
====================
*/
static const int GLES3_SOFT_FADE_ALPHA = 0;
static const int GLES3_SOFT_FADE_COLOR = 1;
static const int GLES3_SOFT_FADE_WHITE = 2;

static int RB_GLES3_SoftParticleFade( int drawStateBits ) {
	const int src = drawStateBits & GLS_SRCBLEND_BITS;
	const int dst = drawStateBits & GLS_DSTBLEND_BITS;
	if ( src == GLS_SRCBLEND_SRC_ALPHA && ( dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA || dst == GLS_DSTBLEND_ONE ) ) {
		return GLES3_SOFT_FADE_ALPHA;
	}
	if ( ( src == GLS_SRCBLEND_DST_COLOR && dst == GLS_DSTBLEND_ZERO ) || ( src == GLS_SRCBLEND_ZERO && dst == GLS_DSTBLEND_SRC_COLOR ) ) {
		return GLES3_SOFT_FADE_WHITE;
	}
	if ( dst == GLS_DSTBLEND_ONE || dst == GLS_DSTBLEND_ONE_MINUS_SRC_COLOR || dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) {
		return GLES3_SOFT_FADE_COLOR;
	}
	return -1;
}

/*
====================
RB_GLES3_SoftParticleStage

draw_common.cpp's soft particle contract (RB_SoftParticleStageContractSupported), for the BSE effects and PREY's own
particles (both mark STF_SOFT_PARTICLE_CANDIDATE): a blended ambient stage of a particle surface between SS_FAR and the
post process whose blend can fade it (RB_GLES3_SoftParticleFade). The view's depth is copied the first time one is
drawn.
====================
*/
static bool RB_GLES3_SoftParticleContract( const drawSurf_t *surf, const shaderStage_t *pStage ) {
	if ( surf == NULL || pStage == NULL || surf->geo == NULL || ( surf->geo->surfaceFlags & STF_SOFT_PARTICLE_CANDIDATE ) == 0 ) {
		return false;
	}
	if ( surf->space == NULL || surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f ) {
		return false;
	}
	if ( R_TriHasPrimBatchMesh( surf->geo ) || pStage->newStage != NULL || pStage->lighting != SL_AMBIENT || pStage->hasAlphaTest ) {
		return false;
	}
	if ( pStage->texture.image == NULL && pStage->texture.cinematic == NULL ) {
		return false;
	}
	if ( pStage->texture.texgen != TG_EXPLICIT && pStage->texture.texgen != TG_POT_CORRECTION ) {
		return false;
	}
	if ( RB_GLES3_SoftParticleFade( pStage->drawStateBits ) < 0 ) {
		return false;
	}
	const idMaterial *shader = surf->material;
	return shader != NULL && shader->GetSort() >= SS_FAR && shader->GetSort() < SS_POST_PROCESS;
}

bool RB_DrawSurfHasSoftParticleStage( const drawSurf_t *surf ) {
	if ( !R_SoftParticlesEnabled() || surf == NULL || surf->material == NULL || surf->geo == NULL || !surf->material->HasAmbient() ) {
		return false;
	}
	for ( int stage = 0; stage < surf->material->GetNumStages(); stage++ ) {
		if ( RB_GLES3_SoftParticleContract( surf, surf->material->GetStage( stage ) ) ) {
			return true;
		}
	}
	return false;
}

static bool RB_GLES3_SoftParticleStage( const drawSurf_t *surf, const shaderStage_t *pStage ) {
	if ( !R_SoftParticlesEnabled() || backEnd.viewDef == NULL || backEnd.viewDef->viewEntitys == NULL || backEnd.viewDef->obliqueNearPlane
			|| backEnd.viewDef->isGlowView || !RB_GLES3_SoftParticleContract( surf, pStage ) || globalImages->currentDepthImage == NULL ) {
		return false;
	}
	if ( !backEnd.currentDepthCopied ) {
		RB_GLES3_CaptureCurrentDepth();
	}
	if ( !backEnd.currentDepthCopied ) {
		return false;
	}
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: first soft particle stage drew (%s)\n", ( surf->dsFlags & DSF_BSE_EFFECT ) != 0 ? "effect" : "particle" );
	}
	return true;
}

// true when a stage's blend weights by the destination alpha
static bool RB_GLES3_StageReadsDestinationAlpha( int stateBits ) {
	const int src = stateBits & GLS_SRCBLEND_BITS;
	const int dst = stateBits & GLS_DSTBLEND_BITS;
	return src == GLS_SRCBLEND_DST_ALPHA || src == GLS_SRCBLEND_ONE_MINUS_DST_ALPHA
		|| src == GLS_SRCBLEND_ALPHA_SATURATE
		|| dst == GLS_DSTBLEND_DST_ALPHA || dst == GLS_DSTBLEND_ONE_MINUS_DST_ALPHA;
}

/*
====================
RB_GLES3_ClampDestinationAlpha

draw_common.cpp's RB_ClampDestinationAlpha: PREY drew into an 8-bit back buffer, whose alpha saturates at one. The
RGBA16F scene target does not, and the depth fill's one plus the additive passes over it piled the alpha behind the
alarm hologram in Feeding Tower A up to about seven: its static (`alarm_holo`, `blend gl_dst_alpha, gl_one`) drew as
white bars. Before such a stage the surface is drawn once with colour writes off and alpha = min( 1, destination ),
as the 8-bit buffer held it; on an RGBA8 target there is nothing to clamp and nothing is drawn.
====================
*/
static void RB_GLES3_ClampDestinationAlpha( const drawSurf_t *surf, int stageStateBits ) {
	if ( RB_GLES3_FrameColorFormat() != GL_RGBA16F ) {
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE,
		( ( static_cast<int>( TG_EXPLICIT ) + 1 ) << GLES3_VAR_TEXGEN_SHIFT ) | RB_GLES3_GroupVariant() );
	if ( program == NULL ) {
		return;
	}
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	R_GLES3_SetParm( RP_COLOR, white );
	GL_SelectTexture( 0 );
	globalImages->whiteImage->Bind();
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_COLORMASK | GLS_DEPTHMASK
		| ( stageStateBits & ( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHFUNC_EQUAL | GLS_DEPTHFUNC_LESS ) ) );
	R_GLES3_UseProgram( program );
	// GL_MIN ignores the factors: alpha = min( 1, destination alpha )
	glBlendEquationSeparate( GL_FUNC_ADD, GL_MIN );
	RB_GLES3_DrawElements( surf->geo );
	glBlendEquation( GL_FUNC_ADD );
}

static void RB_GLES3_DrawStage( const drawSurf_t *surf, const shaderStage_t *pStage, int stageNum, const float color[4] ) {
	const float *regs = surf->shaderRegisters;
	const textureStage_t &texture = pStage->texture;
	const texgen_t texgen = texture.texgen;

	idImage *image = texture.image;
	const bool cubeTexgen = texgen == TG_DIFFUSE_CUBE || texgen == TG_REFLECT_CUBE || texgen == TG_SKYBOX_CUBE
		|| texgen == TG_WOBBLESKY_CUBE;
	if ( texgen == TG_GLASSWARP ) {
		return;	// the glass warp program's (gles3_MaterialPrograms.cpp)
	}
	if ( texture.cinematic == NULL && image != NULL && RB_GLES3_ImageIsCube( image ) != cubeTexgen ) {
		return;	// a cube map without a cube texgen, or the other way round
	}
	if ( texgen == TG_REFLECT_CUBE && surf->material->GetBumpStage() != NULL ) {
		// bumpyEnvironment.vfp, as draw_common.cpp draws a reflection of a bump mapped material
		float localViewOrigin[4];
		RB_GLES3_LocalViewOrigin( surf->space, localViewOrigin );
		R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, localViewOrigin );
		if ( RB_GLES3_DrawBumpyReflectionStage( surf, pStage ) ) {
			return;
		}
	}

	int variant = ( ( static_cast<int>( texgen ) + 1 ) << GLES3_VAR_TEXGEN_SHIFT ) | RB_GLES3_GroupVariant();
	if ( cubeTexgen ) {
		variant |= GLES3_VAR_CUBE_SAMPLER;
	}
	if ( texture.hasMatrix ) {
		variant |= GLES3_VAR_TEXMATRIX;
		RB_GLES3_SetStageTextureMatrix( regs, &texture );
	}
	const bool bakedDecalColor = surf->decalColorCache != NULL && stageNum >= 0 && stageNum < surf->decalColorStageCount
		&& surf->decalColorStride > 0;
	if ( pStage->vertexColor != SVC_IGNORE ) {
		variant |= GLES3_VAR_VERTEX_COLOR;
		if ( pStage->vertexColor == SVC_INVERSE_MODULATE ) {
			// GL's combiner inverts the RGB and keeps modulating the alpha
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, -1.0f, -1.0f, -1.0f, 1.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 1.0f, 1.0f, 1.0f, 0.0f );
		} else {
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
		}
	}
	if ( RB_GLES3_StateAlphaTest( pStage->drawStateBits ) ) {
		variant |= GLES3_VAR_ALPHA_TEST;
	}
	// r_softParticles: the scene's depth copied once for the view, the stage faded against it
	const bool softParticle = RB_GLES3_SoftParticleStage( surf, pStage );
	if ( softParticle ) {
		variant |= GLES3_VAR_SOFT_PARTICLE;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, variant );
	if ( program == NULL ) {
		return;
	}
	if ( softParticle ) {
		const int viewWidth = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
		const int viewHeight = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
		R_GLES3_SetParm( RP_POST_0, backEnd.viewDef->projectionMatrix[10], backEnd.viewDef->projectionMatrix[14],
			static_cast<float>( RB_TileOffsetX() + backEnd.viewDef->viewport.x1 ), static_cast<float>( RB_TileOffsetY() + backEnd.viewDef->viewport.y1 ) );
		R_GLES3_SetParm( RP_POST_1, 1.0f / Max( 1, viewWidth ), 1.0f / Max( 1, viewHeight ),
			idMath::ClampFloat( 1.0f, 512.0f, r_softParticleFadeDistance.GetFloat() ),
			static_cast<float>( RB_GLES3_SoftParticleFade( pStage->drawStateBits ) ) );
		GL_SelectTexture( 1 );
		globalImages->currentDepthImage->Bind();
	}

	// the stage colour, already in the decal's colour stream when it has one
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	R_GLES3_SetParm( RP_COLOR, pStage->vertexColor != SVC_IGNORE && bakedDecalColor ? white : color );
	if ( texgen == TG_REFLECT_CUBE ) {
		if ( RB_GLES3_GroupInstanced() ) {
			// the world's: every instance brings it into its own space
			const idVec3 &viewOrigin = backEnd.viewDef->renderView.vieworg;
			R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, viewOrigin.x, viewOrigin.y, viewOrigin.z, 1.0f );
		} else {
			float localViewOrigin[4];
			RB_GLES3_LocalViewOrigin( surf->space, localViewOrigin );
			R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, localViewOrigin );
		}
	}

	// the texgen's own coordinates and the decal's colours in place of the vertices'
	bool texCoordStream = false;
	if ( ( texgen == TG_SKYBOX_CUBE || texgen == TG_WOBBLESKY_CUBE ) ) {
		if ( surf->dynamicTexCoords == NULL ) {
			return;
		}
		RB_GLES3_BindTexCoordStream( surf->dynamicTexCoords, 3 );
		texCoordStream = true;
	} else if ( texgen == TG_POT_CORRECTION && surf->dynamicTexCoords != NULL ) {
		RB_GLES3_BindTexCoordStream( surf->dynamicTexCoords, 2 );
		texCoordStream = true;
	}
	const bool decalStream = pStage->vertexColor != SVC_IGNORE && bakedDecalColor
		&& RB_GLES3_BindDecalColors( surf, stageNum );

	GL_SelectTexture( 0 );
	RB_BindVariableStageImage( &texture, regs );
	GL_State( pStage->drawStateBits );
	if ( pStage->privatePolygonOffset ) {
		glEnable( GL_POLYGON_OFFSET_FILL );
		glPolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * pStage->privatePolygonOffset );
	}
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( surf->geo );

	if ( pStage->privatePolygonOffset && !surf->material->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glDisable( GL_POLYGON_OFFSET_FILL );
	}
	if ( texCoordStream ) {
		RB_GLES3_RestoreTexCoordStream();
	}
	if ( decalStream ) {
		RB_GLES3_RestoreColorStream();
	}
}

void RB_GLES3_RenderShaderPassesForSurf( const drawSurf_t *surf ) {
	const idMaterial *shader = surf->material;
	const srfTriangles_t *tri = surf->geo;
	if ( !shader->HasAmbient() || shader->IsPortalSky() || tri == NULL || !tri->numIndexes ) {
		return;
	}
	// the tangent frame for the lights and for the stages with programs (packed MD5R surfaces derive it on demand)
	bool needsTangents = shader->ReceivesLighting();
	for ( int stage = 0; stage < shader->GetNumStages() && !needsTangents; stage++ ) {
		needsTangents = shader->GetStage( stage )->newStage != NULL;
	}
	if ( !RB_GLES3_BindDrawVerts( tri, needsTangents ) ) {
		return;
	}
	RB_GLES3_SetSurfaceSpace( surf );
	RB_GLES3_SetScissor( surf->scissorRect );
	const float *regs = surf->shaderRegisters;

	GL_Cull( shader->GetCullType() );
	if ( shader->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glEnable( GL_POLYGON_OFFSET_FILL );
		glPolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
	}
	RB_GLES3_EnterDepthHack( surf->space );

	const int stageCount = shader->GetNumStages();
	for ( int stage = 0; stage < stageCount; stage++ ) {
		const shaderStage_t *pStage = shader->GetStage( stage );
		if ( backEnd.viewDef->isGlowView && !pStage->glowStage ) {
			continue;
		}
		if ( regs[ pStage->conditionRegister ] == 0 || pStage->lighting != SL_AMBIENT ) {
			continue;
		}
		// ( GL_ZERO, GL_ONE ): some alpha masks
		if ( ( pStage->drawStateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) ) {
			continue;
		}
		// the scene as it is so far, for a stage that reads it but was not sorted as post process
		if ( !backEnd.currentRenderCopied && RB_GLES3_StageUsesImage( pStage, globalImages->currentRenderImage ) ) {
			RB_GLES3_CaptureCurrentRender();
		}
		if ( !backEnd.currentDepthCopied && RB_GLES3_StageUsesImage( pStage, globalImages->currentDepthImage ) ) {
			RB_GLES3_CaptureCurrentDepth();
		}
		// the float scene target lets destination alpha pass one
		if ( RB_GLES3_StageReadsDestinationAlpha( pStage->drawStateBits ) ) {
			RB_GLES3_ClampDestinationAlpha( surf, pStage->drawStateBits );
		}
		if ( pStage->newStage != NULL ) {
			if ( pStage->newStage->customLighting ) {
				continue;
			}
			if ( r_skipNewAmbient.GetBool() && shader->GetSort() < SS_POST_PROCESS ) {
				continue;
			}
			RB_GLES3_DrawProgramStage( surf, pStage, stage );
			continue;
		}
		if ( pStage->texture.dynamic == DI_REFLECTION_RENDER || pStage->texture.dynamic == DI_REFRACTION_RENDER ) {
			continue;
		}

		float color[4];
		color[0] = regs[ pStage->color.registers[0] ];
		color[1] = regs[ pStage->color.registers[1] ];
		color[2] = regs[ pStage->color.registers[2] ];
		color[3] = regs[ pStage->color.registers[3] ];
		// nothing an additive stage of no colour or a blended one of no alpha would add
		if ( ( pStage->drawStateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE )
				&& color[0] <= 0 && color[1] <= 0 && color[2] <= 0 ) {
			continue;
		}
		if ( ( pStage->drawStateBits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) )
				== ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) && color[3] <= 0 ) {
			continue;
		}
		RB_GLES3_DrawStage( surf, pStage, stage, color );
	}

	if ( shader->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glDisable( GL_POLYGON_OFFSET_FILL );
	}
	RB_GLES3_LeaveDepthHack( surf->space );
}

int RB_GLES3_DrawShaderPasses( drawSurf_t **drawSurfs, int numDrawSurfs, gles3SurfFilter_t filter ) {
	if ( drawSurfs == NULL || numDrawSurfs <= 0 ) {
		return 0;
	}
	if ( backEnd.viewDef->viewEntitys && r_skipAmbient.GetBool() ) {
		return numDrawSurfs;
	}
	if ( drawSurfs[0]->material->GetSort() >= SS_POST_PROCESS ) {
		if ( r_skipPostProcess.GetBool() ) {
			return 0;
		}
		// a copy of the frame for the post process stages that read it (3D views only)
		bool needsRender = false;
		bool needsDepth = false;
		for ( int i = 0; i < numDrawSurfs; i++ ) {
			const idMaterial *material = drawSurfs[i]->material;
			needsRender = needsRender || material->TestMaterialFlag( MF_NEED_CURRENT_RENDER )
				|| RB_GLES3_MaterialUsesImage( material, globalImages->currentRenderImage );
			needsDepth = needsDepth || RB_GLES3_MaterialUsesImage( material, globalImages->currentDepthImage );
		}
		if ( backEnd.viewDef->viewEntitys != NULL ) {
			if ( needsRender ) {
				RB_GLES3_CaptureCurrentRender();
			}
			if ( needsDepth ) {
				RB_GLES3_CaptureCurrentDepth();
			}
		}
		backEnd.currentRenderCopied = true;
	}

	backEnd.currentSpace = NULL;
	RB_SetSurfaceWinding( NULL );
	// draw_common.cpp's RB_STD_DrawShaderPasses: retail clips a mirror or portal view only in its depth fill, and
	// these passes are not clipped. The oblique near plane (R_SetupObliqueNearPlane) clips every pass, and a
	// translucent surface on the plane, such as a particle in the slot a portal moves through, was cut into hard
	// pieces. Depth clamp (EXT_depth_clamp, where the context has it) gives what lies on the camera side the
	// nearest depth instead; an opaque stage tests EQUAL against the clipped depth fill and still draws nothing.
	const bool clampObliqueDepth = backEnd.viewDef->obliqueNearPlane && GLAD_GL_EXT_depth_clamp != 0;
	if ( clampObliqueDepth ) {
		glEnable( GL_DEPTH_CLAMP_EXT );
	}
	// the world's surfaces of a material merged, the plain stages of one geometry as instances
	RB_GLES3_BuildPassGroups( drawSurfs, numDrawSurfs, GLES3_PASS_STAGES, NULL );
	int i = 0;
	for ( ; i < numDrawSurfs; i++ ) {
		const drawSurf_t *surf = drawSurfs[i];
		if ( filter != NULL && !filter( surf ) ) {
			continue;
		}
		if ( surf->material->SuppressInSubview() ) {
			continue;
		}
		if ( surf->material->TestMaterialFlag( MF_NEED_CURRENT_RENDER ) && surf->material->GetSort() < SS_POST_PROCESS
				&& !backEnd.currentRenderCopied ) {
			RB_GLES3_CaptureCurrentRender();
		}
		// the post process stages wait for the fog lights
		if ( surf->material->GetSort() >= SS_POST_PROCESS && !backEnd.currentRenderCopied ) {
			break;
		}
		drawSurf_t copy;
		bool began;
		if ( RB_GLES3_PassGroupBegin( i, surf, copy, began ) ) {
			RB_GLES3_RenderShaderPassesForSurf( surf );
			RB_GLES3_PassGroupEnd( began );
		}
	}
	if ( clampObliqueDepth ) {
		glDisable( GL_DEPTH_CLAMP_EXT );
	}
	GL_Cull( CT_FRONT_SIDED );
	return i;
}

/*
===============================================================================

	Interactions

===============================================================================
*/

// RB_BakeTextureMatrixIntoTexgen of draw_common.cpp: the light stage's texture matrix into the projection planes
void RB_GLES3_BakeTextureMatrixIntoTexgen( idPlane lightProject[3], const float *textureMatrix ) {
	float genMatrix[16];
	float final[16];
	genMatrix[0] = lightProject[0][0];
	genMatrix[4] = lightProject[0][1];
	genMatrix[8] = lightProject[0][2];
	genMatrix[12] = lightProject[0][3];
	genMatrix[1] = lightProject[1][0];
	genMatrix[5] = lightProject[1][1];
	genMatrix[9] = lightProject[1][2];
	genMatrix[13] = lightProject[1][3];
	genMatrix[2] = 0;
	genMatrix[6] = 0;
	genMatrix[10] = 0;
	genMatrix[14] = 0;
	genMatrix[3] = lightProject[2][0];
	genMatrix[7] = lightProject[2][1];
	genMatrix[11] = lightProject[2][2];
	genMatrix[15] = lightProject[2][3];
	myGlMultMatrix( genMatrix, textureMatrix, final );
	lightProject[0][0] = final[0];
	lightProject[0][1] = final[4];
	lightProject[0][2] = final[8];
	lightProject[0][3] = final[12];
	lightProject[1][0] = final[1];
	lightProject[1][1] = final[5];
	lightProject[1][2] = final[9];
	lightProject[1][3] = final[13];
}

static void RB_GLES3_SubmitInteraction( drawInteraction_t *din, void ( *DrawInteraction )( const drawInteraction_t * ) ) {
	if ( !din->bumpImage ) {
		return;
	}
	if ( !din->diffuseImage || r_skipDiffuse.GetBool() ) {
		din->diffuseImage = globalImages->blackImage;
	}
	if ( !din->specularImage || r_skipSpecular.GetBool() || din->ambientLight ) {
		din->specularImage = globalImages->blackImage;
	}
	if ( r_skipBump.GetBool() ) {
		din->bumpImage = globalImages->flatNormalMap;
	}
	// nothing a black diffuse and a black specular would add
	if ( ( ( din->diffuseColor[0] > 0 || din->diffuseColor[1] > 0 || din->diffuseColor[2] > 0 )
			&& din->diffuseImage != globalImages->blackImage )
		|| ( ( din->specularColor[0] > 0 || din->specularColor[1] > 0 || din->specularColor[2] > 0 )
			&& din->specularImage != globalImages->blackImage ) ) {
		DrawInteraction( din );
	}
}

/*
====================
RB_CreateSingleDrawInteractions

tr_render.cpp's: decomposes a light / surface interaction into primitive
interactions for the callback. Material stages with interaction programs of
their own (SL_INTERACTION) draw through their GLSL rewrites
(gles3_MaterialPrograms.cpp).
====================
*/
// the light stage of the interaction RB_GLES3_DecomposeInteractions gives its callback
static const shaderStage_t *gles3DecomposedLightStage = NULL;

// RB_CreateSingleDrawInteractions' decomposition, no GL call of its own (but an interaction stage's own program's draw)
static void RB_GLES3_DecomposeInteractions( const drawSurf_t *surf, const viewLight_t *vLight,
		void ( *DrawInteraction )( const drawInteraction_t * ) ) {
	const idMaterial *surfaceShader = surf->material;
	const float *surfaceRegs = surf->shaderRegisters;
	const idMaterial *lightShader = vLight->lightShader;
	const float *lightRegs = vLight->shaderRegisters;
	drawInteraction_t inter;

	memset( &inter, 0, sizeof( inter ) );
	inter.surf = surf;
	inter.lightFalloffImage = vLight->falloffImage;
	inter.alphaTestThreshold = -1.0f;

	R_GlobalPointToLocal( surf->space->modelMatrix, vLight->globalLightOrigin, inter.localLightOrigin.ToVec3() );
	R_GlobalPointToLocal( surf->space->modelMatrix, backEnd.viewDef->renderView.vieworg, inter.localViewOrigin.ToVec3() );
	inter.localLightOrigin[3] = 0;
	inter.localViewOrigin[3] = 1;
	inter.ambientLight = lightShader->IsAmbientLight();
	idPlane lightProject[4];
	for ( int i = 0; i < 4; i++ ) {
		R_GlobalPlaneToLocal( surf->space->modelMatrix, vLight->lightProject[i], lightProject[i] );
	}

	const int lightStageCount = lightShader->GetNumStages();
	const int surfaceStageCount = surfaceShader->GetNumStages();
	for ( int lightStageNum = 0; lightStageNum < lightStageCount; lightStageNum++ ) {
		const shaderStage_t *lightStage = lightShader->GetStage( lightStageNum );
		if ( !lightRegs[ lightStage->conditionRegister ] ) {
			continue;
		}
		gles3DecomposedLightStage = lightStage;
		inter.lightImage = lightStage->texture.image;
		memcpy( inter.lightProjection, lightProject, sizeof( inter.lightProjection ) );
		if ( lightStage->texture.hasMatrix ) {
			RB_GetShaderTextureMatrix( lightRegs, &lightStage->texture, backEnd.lightTextureMatrix );
			RB_GLES3_BakeTextureMatrixIntoTexgen( reinterpret_cast<idPlane *>( inter.lightProjection ), backEnd.lightTextureMatrix );
		}
		inter.bumpImage = NULL;
		inter.specularImage = NULL;
		inter.diffuseImage = NULL;
		inter.alphaTestThreshold = -1.0f;
		inter.diffuseColor.Zero();
		inter.specularColor.Zero();
		inter.flatDiffuseParams.Zero();
		R_ResetInteractionSpecular( &inter );

		float lightColor[4];
		lightColor[0] = backEnd.lightScale * lightRegs[ lightStage->color.registers[0] ];
		lightColor[1] = backEnd.lightScale * lightRegs[ lightStage->color.registers[1] ];
		lightColor[2] = backEnd.lightScale * lightRegs[ lightStage->color.registers[2] ];
		lightColor[3] = lightRegs[ lightStage->color.registers[3] ];

		for ( int surfaceStageNum = 0; surfaceStageNum < surfaceStageCount; surfaceStageNum++ ) {
			const shaderStage_t *surfaceStage = surfaceShader->GetStage( surfaceStageNum );
			switch ( surfaceStage->lighting ) {
				case SL_AMBIENT:
					break;
				case SL_BUMP:
					if ( !surfaceRegs[ surfaceStage->conditionRegister ] ) {
						break;
					}
					// a new bump map: the interaction so far is drawn first
					RB_GLES3_SubmitInteraction( &inter, DrawInteraction );
					inter.diffuseImage = NULL;
					inter.specularImage = NULL;
					inter.alphaTestThreshold = -1.0f;
					R_SetDrawInteraction( surfaceStage, surfaceRegs, &inter.bumpImage, inter.bumpMatrix, NULL );
					break;
				case SL_DIFFUSE:
					if ( !surfaceRegs[ surfaceStage->conditionRegister ] ) {
						break;
					}
					if ( inter.diffuseImage ) {
						RB_GLES3_SubmitInteraction( &inter, DrawInteraction );
						inter.alphaTestThreshold = -1.0f;
					}
					R_SetDrawInteraction( surfaceStage, surfaceRegs, &inter.diffuseImage, inter.diffuseMatrix,
						inter.diffuseColor.ToFloatPtr() );
					RB_ApplyFlatDiffuseStage( surf, &inter.diffuseImage, inter.diffuseColor.ToFloatPtr(), inter.flatDiffuseParams );
					inter.diffuseColor[0] *= lightColor[0];
					inter.diffuseColor[1] *= lightColor[1];
					inter.diffuseColor[2] *= lightColor[2];
					inter.diffuseColor[3] *= lightColor[3];
					if ( surfaceStage->hasAlphaTest ) {
						inter.alphaTestThreshold = surfaceRegs[ surfaceStage->alphaTestRegister ] + ( 1.0f / 255.0f );
					}
					inter.vertexColor = surfaceStage->vertexColor;
					break;
				case SL_SPECULAR:
					if ( !surfaceRegs[ surfaceStage->conditionRegister ] ) {
						break;
					}
					if ( inter.specularImage ) {
						RB_GLES3_SubmitInteraction( &inter, DrawInteraction );
					}
					R_SetDrawInteraction( surfaceStage, surfaceRegs, &inter.specularImage, inter.specularMatrix,
						inter.specularColor.ToFloatPtr() );
					R_SetInteractionSpecularStage( &inter, surfaceStage );
					inter.specularColor[0] *= lightColor[0];
					inter.specularColor[1] *= lightColor[1];
					inter.specularColor[2] *= lightColor[2];
					inter.specularColor[3] *= lightColor[3];
					inter.vertexColor = surfaceStage->vertexColor;
					break;
				case SL_INTERACTION:
					if ( !surfaceRegs[ surfaceStage->conditionRegister ] ) {
						break;
					}
					RB_GLES3_SubmitInteraction( &inter, DrawInteraction );
					inter.bumpImage = NULL;
					inter.diffuseImage = NULL;
					inter.specularImage = NULL;
					inter.alphaTestThreshold = -1.0f;
					inter.diffuseColor.Zero();
					inter.specularColor.Zero();
					inter.flatDiffuseParams.Zero();
					R_ResetInteractionSpecular( &inter );
					if ( surfaceStage->newStage != NULL ) {
						RB_GLES3_DrawInteractionProgramStage( &inter, surfaceStage, surfaceRegs, lightColor );
					}
					break;
			}
		}
		// the last one
		RB_GLES3_SubmitInteraction( &inter, DrawInteraction );
	}
}

void RB_CreateSingleDrawInteractions( const drawSurf_t *surf, void ( *DrawInteraction )( const drawInteraction_t * ) ) {
	if ( r_skipInteractions.GetBool() || surf->geo == NULL ) {
		return;
	}
	if ( !RB_GLES3_BindDrawVerts( surf->geo, true ) ) {
		return;
	}
	const idMaterial *surfaceShader = surf->material;
	RB_GLES3_SetSurfaceSpace( surf );
	RB_GLES3_SetScissor( surf->scissorRect );
	if ( surfaceShader->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glEnable( GL_POLYGON_OFFSET_FILL );
		glPolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * surfaceShader->GetPolygonOffset() );
	}
	RB_GLES3_EnterDepthHack( surf->space );
	RB_GLES3_DecomposeInteractions( surf, backEnd.vLight, DrawInteraction );
	if ( surfaceShader->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glDisable( GL_POLYGON_OFFSET_FILL );
	}
	RB_GLES3_LeaveDepthHack( surf->space );
}

/*
====================
The shadow map of the interactions being drawn

RB_GLES3_DrawInteractions binds the light's map of the receivers it draws
(gles3_Shadows.cpp); every interaction program draws with its variant, its
rows localized to each surface's space.
====================
*/
static int					gles3InteractionShadowVariant = 0;
static const viewEntity_t *	gles3ShadowRowsSpace = NULL;

int RB_GLES3_InteractionShadowVariant( const viewEntity_t *space ) {
	// the projected rows by the program bit alone: r_shadowMapDebugMode adds its own bit to the variant, and the rows
	// then stayed another space's (the world's receivers read the map at the wrong place, unshadowed)
	if ( ( gles3InteractionShadowVariant & GLES3_VAR_PROGRAM_A ) != 0 && space != gles3ShadowRowsSpace ) {
		RB_GLES3_SetSurfaceShadowRows( space );
		gles3ShadowRowsSpace = space;
	}
	return gles3InteractionShadowVariant;
}

// unmapped: the reason r_shadowMapDebugMode 13 and 14 show (2 stencil volumes, 3 no shadow, 4 an unshadowed translucent)
static void RB_GLES3_SetInteractionShadows( const viewLight_t *vLight, bool localReceivers, bool mapped, float reason ) {
	gles3InteractionShadowVariant = mapped ? RB_GLES3_BindLightShadowMap( vLight, localReceivers )
		: ( RB_GLES3_ShadowDebugMode() >= SHADOWMAP_DEBUGMODE_RECEIVER_ELIGIBILITY ? RB_GLES3_ShadowDebugReason( reason ) : 0 );
	gles3ShadowRowsSpace = NULL;
}

// an instanced draw left the world's rows: the next surface localizes them again
static void RB_GLES3_ForgetShadowRows( void ) {
	gles3ShadowRowsSpace = NULL;
}

// an instanced interaction's light and view (the plain program's and the interaction stages' own): the world's, every
// instance brings them into its own space
void RB_GLES3_SetInstancedInteractionParms( const drawInteraction_t *din ) {
	const viewLight_t *vLight = backEnd.vLight;
	R_GLES3_SetParm( RP_LOCAL_LIGHT_ORIGIN, vLight->globalLightOrigin.x, vLight->globalLightOrigin.y, vLight->globalLightOrigin.z, 0.0f );
	const idVec3 &viewOrigin = backEnd.viewDef->renderView.vieworg;
	R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, viewOrigin.x, viewOrigin.y, viewOrigin.z, 1.0f );
	static const gles3RenderParm_t planes[4] = { RP_LIGHT_PROJECT_S, RP_LIGHT_PROJECT_T, RP_LIGHT_PROJECT_Q, RP_LIGHT_FALLOFF_S };
	for ( int i = 0; i < 4; i++ ) {
		const idPlane local( din->lightProjection[i][0], din->lightProjection[i][1], din->lightProjection[i][2],
			din->lightProjection[i][3] );
		idPlane world;
		R_LocalPlaneToGlobal( din->surf->space->modelMatrix, local, world );
		R_GLES3_SetParm( planes[i], world.ToFloatPtr() );
	}
	RB_GLES3_SetInstancesSpace();
	if ( ( gles3InteractionShadowVariant & GLES3_VAR_PROGRAM_A ) != 0 ) {
		RB_GLES3_SetWorldShadowRows();
	}
}

static void RB_GLES3_BindInteractionImage( int unit, idImage *image ) {
	GL_SelectTexture( unit );
	( image != NULL ? image : globalImages->blackImage )->Bind();
}

static void RB_GLES3_DrawInteraction( const drawInteraction_t *din ) {
	// blend the lighting over what is there, only where the depth pass put the nearest surface (an interaction
	// stage's own program may have drawn with its own blend before)
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | backEnd.depthFunc );
	const bool alphaTest = din->alphaTestThreshold > 0.0f;
	const bool instanced = RB_GLES3_GroupInstanced();
	const bool cel = RB_GLES3_SetCelParms( din->surf );
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_INTERACTION, ( alphaTest ? GLES3_VAR_ALPHA_TEST : 0 )
		| RB_GLES3_InteractionShadowVariant( din->surf->space ) | R_GLES3_NormalMapVariant( din->bumpImage )
		| ( instanced ? GLES3_VAR_INSTANCED : 0 ) | ( cel ? GLES3_VAR_CEL : 0 ) | RB_GLES3_EnhancedVariant() );
	if ( program == NULL ) {
		return;
	}
	if ( instanced ) {
		RB_GLES3_SetInstancedInteractionParms( din );
	} else {
		R_GLES3_SetParm( RP_LOCAL_LIGHT_ORIGIN, din->localLightOrigin.ToFloatPtr() );
		R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, din->localViewOrigin.ToFloatPtr() );
		R_GLES3_SetParm( RP_LIGHT_PROJECT_S, din->lightProjection[0].ToFloatPtr() );
		R_GLES3_SetParm( RP_LIGHT_PROJECT_T, din->lightProjection[1].ToFloatPtr() );
		R_GLES3_SetParm( RP_LIGHT_PROJECT_Q, din->lightProjection[2].ToFloatPtr() );
		R_GLES3_SetParm( RP_LIGHT_FALLOFF_S, din->lightProjection[3].ToFloatPtr() );
	}
	R_GLES3_SetParm( RP_BUMP_MATRIX_S, din->bumpMatrix[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_BUMP_MATRIX_T, din->bumpMatrix[1].ToFloatPtr() );
	R_GLES3_SetParm( RP_DIFFUSE_MATRIX_S, din->diffuseMatrix[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_DIFFUSE_MATRIX_T, din->diffuseMatrix[1].ToFloatPtr() );
	R_GLES3_SetParm( RP_SPECULAR_MATRIX_S, din->specularMatrix[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_SPECULAR_MATRIX_T, din->specularMatrix[1].ToFloatPtr() );
	float specularParms[4];
	R_InteractionSpecularParms( din->specularExponent, din->specularBrightness, specularParms );
	R_GLES3_SetParm( RP_SPECULAR_PARMS, specularParms );
	R_GLES3_SetParm( RP_DIFFUSE_COLOR, din->diffuseColor.ToFloatPtr() );
	// doubled, as the ARB2 path passes it to the mod's interaction program
	R_GLES3_SetParm( RP_SPECULAR_COLOR, din->specularColor[0] * 2.0f, din->specularColor[1] * 2.0f,
		din->specularColor[2] * 2.0f, din->specularColor[3] * 2.0f );
	R_GLES3_SetParm( RP_ALPHA_TEST, din->alphaTestThreshold, 0.0f, 0.0f, 0.0f );
	switch ( din->vertexColor ) {
		case SVC_MODULATE:
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
			break;
		case SVC_INVERSE_MODULATE:
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, -1.0f, -1.0f, -1.0f, -1.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 1.0f, 1.0f, 1.0f, 1.0f );
			break;
		default:
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 0.0f, 0.0f, 0.0f, 0.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 1.0f, 1.0f, 1.0f, 1.0f );
			break;
	}
	RB_GLES3_BindInteractionImage( 1, din->bumpImage );
	RB_GLES3_BindInteractionImage( 2, din->lightFalloffImage );
	RB_GLES3_BindInteractionImage( 3, din->lightImage );
	RB_GLES3_BindInteractionImage( 4, din->diffuseImage );
	RB_GLES3_BindInteractionImage( 5, din->specularImage );
	RB_GLES3_BindInteractionImage( 6, globalImages->specularTableImage );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( din->surf->geo );
}

/*
===============================================================================

	Light instances: the lights without shadows, a draw a surface state for
	all of them

	A light without shadows (no shadow map, no stencil volume) draws its
	surfaces one draw after the other (a model surface, the instances of one
	geometry, a merged world material): a model lit by five such lights is
	five draws. Here every interaction of those lights is recorded first
	(RB_GLES3_DecomposeInteractions, the per light draws' own), and those of
	one surface state -- the vertices (a model surface's, or the merged
	world's), the winding, the images, matrices, specular and vertex colour,
	the light's images -- are one draw, an instance a light stage and space
	(32 at most): its model rows, its colours, its scissor (the per light
	draw's glScissor rectangle in the target's pixels, which the fragment
	program keeps: clip distances would cut the triangles, and the equal
	depth test fails where a cut triangle's depth is not the depth pass's)
	and its light stage's slot of u_slots (its origin and planes, the
	world's).

	A light lights only its own triangles of a surface (R_CreateLightTris
	leaves out those facing away from it and those out of its volume, and
	keeps the others in the surface's order): a draw's triangles are those of
	all its instances, and when an instance lacks some of them, each
	triangle's mask (a uint of a texture buffer, read with gl_PrimitiveID:
	both core in ES 3.2) holds the instances that light it, and the others
	discard it. Every pixel gets the light it got one light at a time, added
	in another order. A draw that cannot be made draws its interactions one
	at a time, as the per light draws would have.

	One light at a time as before: lights with shadows, fog and blend
	lights, lights of an invisible ink spectrum, the multi light draws'
	lights, translucent surfaces, surfaces with interaction programs of
	their own, cel shaded ones, and those with a depth hack, polygon offset,
	a deform, decal colours or coordinates of their own.

===============================================================================
*/
static idCVar r_gles3LightInstancing( "r_gles3LightInstancing", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: the interactions of the lights without shadows drawn a draw a surface state for all of "
	"them, an instance a light stage and space" );

static const int GLES3_LIGHT_SLOTS = 32;			// u_slots: five vec4 a light stage
static const int GLES3_LIGHT_SLOT_FLOATS = 20;
static const int GLES3_LIGHT_INSTANCE_VEC4S = 7;	// model rows, diffuse, specular, scissor, slot
static const int GLES3_LIGHT_DRAW_INSTANCES = 32;	// a bit of a triangle's mask an instance
static const int GLES3_LIGHT_MASK_TEXELS = 65536;	// GL_MAX_TEXTURE_BUFFER_SIZE's floor in ES 3.2: a draw's triangles at most

struct gles3LightPair_t {
	const drawSurf_t *		surf;		// NULL: left to the per light draws
	const viewLight_t *		vLight;
	const srfTriangles_t *	source;		// what its triangles' indexes index: its model surface, or its world surface
	int						worldBase;	// a world surface's first vertex in the world's vertexes; -1: a model surface
	int						firstId;	// its source's first triangle among its group's: the world's index buffer's
	int						firstTri;	// its triangles' positions in source's (gles3LightPairTris); -1: all of them
	int						numTris;
};

struct gles3LightRecord_t {
	drawInteraction_t		din;		// as RB_GLES3_DrawInteraction would draw it
	int						pair;
	int						slot;
};

struct gles3LightSlot_t {
	const viewLight_t *		vLight;
	const shaderStage_t *	stage;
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
static float				gles3LightSlotData[GLES3_LIGHT_SLOTS * GLES3_LIGHT_SLOT_FLOATS];
static int					gles3NumLightSlots = 0;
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
	if ( RB_GLES3_LightIsBatched( vLight ) || RB_GLES3_LightShadowMapped( vLight ) ) {
		return false;
	}
	return !r_shadows.GetBool() || ( vLight->globalShadows == NULL && vLight->localShadows == NULL );
}

// the light's stages that light now: a slot each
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

// the slot of a light stage: its origin and its S, T, Q and falloff planes, the world's, its texture matrix baked in
static void RB_GLES3_AddLightSlot( const viewLight_t *vLight, const shaderStage_t *stage ) {
	gles3LightSlot_t &slot = gles3LightSlots[ gles3NumLightSlots ];
	slot.vLight = vLight;
	slot.stage = stage;
	idPlane planes[4];
	for ( int i = 0; i < 4; i++ ) {
		planes[i] = vLight->lightProject[i];
	}
	if ( stage->texture.hasMatrix ) {
		float matrix[16];
		RB_GetShaderTextureMatrix( vLight->shaderRegisters, &stage->texture, matrix );
		RB_GLES3_BakeTextureMatrixIntoTexgen( planes, matrix );
	}
	float *data = &gles3LightSlotData[ gles3NumLightSlots * GLES3_LIGHT_SLOT_FLOATS ];
	data[0] = vLight->globalLightOrigin.x;
	data[1] = vLight->globalLightOrigin.y;
	data[2] = vLight->globalLightOrigin.z;
	data[3] = 0.0f;
	for ( int i = 0; i < 4; i++ ) {
		memcpy( &data[ 4 + i * 4 ], planes[i].ToFloatPtr(), 4 * sizeof( float ) );
	}
	gles3NumLightSlots++;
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

// the light / surface pair, if a light instance can draw it: its vertices in the merged world's buffer or in a
// vertex buffer of the cache, its triangles its source's
static bool RB_GLES3_AddLightPair( const drawSurf_t *surf, const viewLight_t *vLight, bool worldMerge ) {
	if ( !RB_GLES3_GroupableSurf( surf ) || surf->geo->indexes == NULL
			|| RB_GLES3_MaterialHasInteractionPrograms( surf->material ) || R_CelShadingSurfaceActive( surf ) ) {
		return false;
	}
	const srfTriangles_t *geo = surf->geo;
	gles3LightPair_t pair;
	pair.surf = surf;
	pair.vLight = vLight;
	pair.worldBase = -1;
	pair.firstId = 0;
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
	R_GLES3_GrowArray( gles3LightPairs, gles3LightPairCapacity, gles3NumLightPairs, gles3NumLightPairs + 1 );
	gles3LightPairs[ gles3NumLightPairs++ ] = pair;
	gles3LightMaxId = Max( gles3LightMaxId, pair.firstId + pair.source->numIndexes / 3 );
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
		if ( gles3LightSlots[i].vLight == pair.vLight && gles3LightSlots[i].stage == gles3DecomposedLightStage ) {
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
	record.pair = gles3LightRecordingPair;
	record.slot = slot;
}

// what a draw draws with: the vertices, the winding, the interaction's images, matrices, specular and vertex colour
static int RB_GLES3_LightDrawKey( const gles3LightRecord_t &a, const gles3LightRecord_t &b ) {
	const gles3LightPair_t &pa = gles3LightPairs[ a.pair ];
	const gles3LightPair_t &pb = gles3LightPairs[ b.pair ];
	int c = R_GLES3_CompareInts( pa.worldBase >= 0 ? 0 : 1, pb.worldBase >= 0 ? 0 : 1 );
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
	if ( c == 0 ) {
		const bool ra = R_SpaceWindsReflected( pa.surf->space );
		const bool rb = R_SpaceWindsReflected( pb.surf->space );
		c = ra == rb ? 0 : ( ra ? 1 : -1 );
	}
	const drawInteraction_t &da = a.din;
	const drawInteraction_t &db = b.din;
	const void *const ia[5] = { da.bumpImage, da.lightFalloffImage, da.lightImage, da.diffuseImage, da.specularImage };
	const void *const ib[5] = { db.bumpImage, db.lightFalloffImage, db.lightImage, db.diffuseImage, db.specularImage };
	for ( int i = 0; i < 5 && c == 0; i++ ) {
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
		c = R_GLES3_CompareInts( da.vertexColor, db.vertexColor );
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

// an instance: the light stage, the space, the colours, the scissor
static int RB_GLES3_LightInstanceKey( const gles3LightRecord_t &a, const gles3LightRecord_t &b ) {
	const drawSurf_t *sa = gles3LightPairs[ a.pair ].surf;
	const drawSurf_t *sb = gles3LightPairs[ b.pair ].surf;
	int c = R_GLES3_CompareInts( a.slot, b.slot );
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
	int c = RB_GLES3_LightDrawKey( gles3LightRecords[ia], gles3LightRecords[ib] );
	if ( c == 0 ) {
		c = RB_GLES3_LightInstanceKey( gles3LightRecords[ia], gles3LightRecords[ib] );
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

// The surface's scissor in the target's pixels, as RB_GLES3_SetScissor's glScissor (x0, y0, x1, y1: the pixels from
// x0 up to x1, not x1); none where no scissor is (an offscreen view, r_useScissor 0). The fragment program tests
// gl_FragCoord against it. Clip distances cut the triangles, and a cut triangle's depth, interpolated from the new
// vertices, is not the depth pass's to the last bit: the equal depth test failed in stripes over the lit surfaces.
static void RB_GLES3_LightScissorRect( const idScreenRect &rect, float out[4] ) {
	if ( gles3OffscreenView || !r_useScissor.GetBool() ) {
		out[0] = out[1] = -1.0e9f;
		out[2] = out[3] = 1.0e9f;
		return;
	}
	const idScreenRect &viewport = backEnd.viewDef->viewport;
	out[0] = static_cast<float>( RB_TileOffsetX() + viewport.x1 + rect.x1 );
	out[1] = static_cast<float>( RB_TileOffsetY() + viewport.y1 + rect.y1 );
	out[2] = static_cast<float>( RB_TileOffsetX() + viewport.x1 + rect.x2 + 1 );
	out[3] = static_cast<float>( RB_TileOffsetY() + viewport.y1 + rect.y2 + 1 );
}

static int RB_GLES3_LightTriOrder( const void *x, const void *y ) {
	return R_GLES3_CompareInts( static_cast<const gles3LightTri_t *>( x )->id, static_cast<const gles3LightTri_t *>( y )->id );
}

// the draw's records one at a time, as the per light draws would have drawn them
static void RB_GLES3_DrawLightRecordsAlone( void ) {
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | backEnd.depthFunc );
	for ( int i = 0; i < gles3NumLightDrawRecords; i++ ) {
		const gles3LightRecord_t &record = gles3LightRecords[ gles3LightDrawRecords[i] ];
		const gles3LightPair_t &pair = gles3LightPairs[ record.pair ];
		if ( !RB_GLES3_BindDrawVerts( pair.surf->geo, true ) ) {
			continue;
		}
		backEnd.vLight = const_cast<viewLight_t *>( pair.vLight );
		RB_GLES3_SetSurfaceSpace( pair.surf );
		RB_GLES3_SetScissor( pair.surf->scissorRect );
		RB_GLES3_DrawInteraction( &record.din );
	}
	RB_GLES3_SetScissor( backEnd.viewDef->scissor );
}

// the instances of the draw being built in one draw (their triangles, the masks where an instance lacks some);
// false: nothing drawn
static bool RB_GLES3_DrawLightInstanceSet( void ) {
	const int instances = gles3NumLightInstances;
	const gles3LightRecord_t &head = gles3LightRecords[ gles3LightInstanceRecord[0] ];
	const gles3LightPair_t &headPair = gles3LightPairs[ head.pair ];
	const drawInteraction_t &din = head.din;
	const unsigned int full = instances >= 32 ? 0xffffffffu : ( 1u << instances ) - 1u;
	bool masked = false;
	for ( int i = 0; i < gles3NumLightTris && !masked; i++ ) {
		masked = gles3LightTriMasks[ gles3LightTris[i].id ] != full;
	}
	const bool world = headPair.worldBase >= 0;
	const bool alphaTest = din.alphaTestThreshold > 0.0f;
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_INTERACTION, GLES3_VAR_INSTANCED | GLES3_VAR_LIGHT_INSTANCES
		| ( masked ? GLES3_VAR_TRIANGLE_MASK : 0 ) | ( alphaTest ? GLES3_VAR_ALPHA_TEST : 0 )
		| R_GLES3_NormalMapVariant( din.bumpImage ) | RB_GLES3_EnhancedVariant() );
	if ( program == NULL ) {
		return false;
	}
	if ( world ? !RB_GLES3_BindWorldVerts() : !RB_GLES3_BindDrawVerts( headPair.source, true ) ) {
		return false;
	}

	// every instance: its model rows, its colours (the specular doubled, as RB_GLES3_DrawInteraction has it), its
	// scissor, its light stage's slot
	for ( int i = 0; i < instances; i++ ) {
		const gles3LightRecord_t &record = gles3LightRecords[ gles3LightInstanceRecord[i] ];
		const drawSurf_t *surf = gles3LightPairs[ record.pair ].surf;
		float *row = &gles3LightInstanceRows[ i * GLES3_LIGHT_INSTANCE_VEC4S * 4 ];
		R_GLES3_InstanceRows( surf->space->modelMatrix, row );
		memcpy( &row[12], record.din.diffuseColor.ToFloatPtr(), 4 * sizeof( float ) );
		for ( int k = 0; k < 4; k++ ) {
			row[ 16 + k ] = record.din.specularColor[k] * 2.0f;
		}
		RB_GLES3_LightScissorRect( surf->scissorRect, &row[20] );
		row[24] = static_cast<float>( record.slot );
		row[25] = row[26] = row[27] = 0.0f;
	}

	// the world's space, the interaction's parms and images
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | backEnd.depthFunc );
	RB_SetSurfaceWinding( headPair.surf->space );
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
	switch ( din.vertexColor ) {
		case SVC_MODULATE:
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
			break;
		case SVC_INVERSE_MODULATE:
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, -1.0f, -1.0f, -1.0f, -1.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 1.0f, 1.0f, 1.0f, 1.0f );
			break;
		default:
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 0.0f, 0.0f, 0.0f, 0.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 1.0f, 1.0f, 1.0f, 1.0f );
			break;
	}
	RB_GLES3_BindInteractionImage( 1, din.bumpImage );
	RB_GLES3_BindInteractionImage( 2, din.lightFalloffImage );
	RB_GLES3_BindInteractionImage( 3, din.lightImage );
	RB_GLES3_BindInteractionImage( 4, din.diffuseImage );
	RB_GLES3_BindInteractionImage( 5, din.specularImage );
	RB_GLES3_BindInteractionImage( 6, globalImages->specularTableImage );
	R_GLES3_UseProgram( program );
	R_GLES3_UploadSlots( program, gles3LightSlotData, gles3NumLightSlots * ( GLES3_LIGHT_SLOT_FLOATS / 4 ) );
	// (no glScissor: each instance's scissor is the fragment program's, RB_GLES3_LightScissorRect)

	// a model surface every instance lights whole: its own indexes
	const int sourceTris = headPair.source->numIndexes / 3;
	if ( !world && !masked && gles3NumLightTris == sourceTris ) {
		RB_GLES3_DrawElementsInstanced( headPair.source, gles3LightInstanceRows, instances, -1, GLES3_LIGHT_INSTANCE_VEC4S );
		gles3FrameStats.lightInstanceDraws++;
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
	return true;
}

// the draw being built: drawn, then emptied
static void RB_GLES3_FlushLightInstanceSet( void ) {
	if ( gles3NumLightInstances > 0 && !RB_GLES3_DrawLightInstanceSet() ) {
		RB_GLES3_DrawLightRecordsAlone();
	}
	for ( int i = 0; i < gles3NumLightTris; i++ ) {
		gles3LightTriMasks[ gles3LightTris[i].id ] = 0;
	}
	gles3NumLightTris = 0;
	gles3NumLightDrawRecords = 0;
	gles3NumLightInstances = 0;
}

// the records order[first, last) of one draw key: their instances, 32 a draw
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

// a page of lights (their stages' slots fit u_slots): their pairs recorded, sorted and drawn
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
		R_GLES3_GrowArray( gles3LightOrder, gles3LightOrderCapacity, 0, gles3NumLightRecords );
		for ( int i = 0; i < gles3NumLightRecords; i++ ) {
			gles3LightOrder[i] = i;
		}
		qsort( gles3LightOrder, gles3NumLightRecords, sizeof( int ), RB_GLES3_CompareLightRecords );
		if ( gles3LightTriMaskCapacity < gles3LightMaxId ) {
			// every flush leaves the masks 0: only grown ones need clearing
			R_GLES3_GrowArray( gles3LightTriMasks, gles3LightTriMaskCapacity, 0, gles3LightMaxId );
			memset( gles3LightTriMasks, 0, gles3LightTriMaskCapacity * sizeof( unsigned int ) );
		}
		for ( int first = 0; first < gles3NumLightRecords; ) {
			int last = first + 1;
			while ( last < gles3NumLightRecords
					&& RB_GLES3_LightDrawKey( gles3LightRecords[ gles3LightOrder[first] ], gles3LightRecords[ gles3LightOrder[last] ] ) == 0 ) {
				last++;
			}
			RB_GLES3_DrawLightGroup( first, last );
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

static int RB_GLES3_CompareSurfPointers( const void *x, const void *y ) {
	return RB_GLES3_ComparePointers( *static_cast<const drawSurf_t *const *>( x ), *static_cast<const drawSurf_t *const *>( y ) );
}

/*
====================
RB_GLES3_DrawLightInstances

Before the per light interactions: what the lights without shadows light,
as light instances (the per light draws leave those surfaces).
====================
*/
static void RB_GLES3_DrawLightInstances( void ) {
	gles3NumLightDrawn = 0;
	gles3LightDrawnView = backEnd.viewDef;
	// (no clip distances needed: the instances' scissors are the fragment program's)
	if ( !r_gles3LightInstancing.GetBool() || r_skipInteractions.GetBool() || RB_GLES3_ShadowDebugMode() != 0 ) {
		return;
	}
	const bool worldMerge = RB_GLES3_BeginWorldMerge();
	gles3NumLightPairs = 0;
	gles3NumLightPairTris = 0;
	gles3NumLightSlots = 0;
	gles3LightMaxId = 0;
	gles3InteractionShadowVariant = 0;		// no shadow: what RB_GLES3_DrawLightRecordsAlone draws reads no map
	glStencilFunc( GL_ALWAYS, 128, 255 );	// as for a light without shadows
	RB_GLES3_SetScissor( backEnd.viewDef->scissor );
	int pageFirstPair = 0;
	int lights = 0;
	for ( viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		if ( !RB_GLES3_LightInstanceable( vLight ) ) {
			continue;
		}
		const int stages = RB_GLES3_LightStagesOn( vLight );
		if ( stages <= 0 || stages > GLES3_LIGHT_SLOTS ) {
			continue;
		}
		if ( gles3NumLightSlots + stages > GLES3_LIGHT_SLOTS ) {
			// u_slots full: the page so far drawn, the next one begun
			RB_GLES3_DrawLightPage( pageFirstPair );
			pageFirstPair = gles3NumLightPairs;
			gles3NumLightSlots = 0;
			gles3LightMaxId = 0;
		}
		const int pairs = gles3NumLightPairs;
		for ( int list = 0; list < 2; list++ ) {
			for ( const drawSurf_t *surf = list == 0 ? vLight->localInteractions : vLight->globalInteractions; surf != NULL;
					surf = surf->nextOnLight ) {
				RB_GLES3_AddLightPair( surf, vLight, worldMerge );
			}
		}
		if ( gles3NumLightPairs == pairs ) {
			continue;
		}
		const idMaterial *lightShader = vLight->lightShader;
		for ( int i = 0; i < lightShader->GetNumStages(); i++ ) {
			const shaderStage_t *stage = lightShader->GetStage( i );
			if ( vLight->shaderRegisters[ stage->conditionRegister ] ) {
				RB_GLES3_AddLightSlot( vLight, stage );
			}
		}
		lights++;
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
	gles3FrameStats.lightInstancePairs += gles3NumLightDrawn;
}

// whether the light instances drew the surface (a light's surface: each pair's own)
static bool RB_GLES3_SurfaceDrawnByLightInstances( const drawSurf_t *surf ) {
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

// grown, never freed
static bool *	gles3InteractionSkip = NULL;
static int		gles3InteractionSkipCapacity = 0;

static void RB_GLES3_CreateDrawInteractions( const viewLight_t *vLight, const drawSurf_t *chain ) {
	if ( chain == NULL ) {
		return;
	}
	// blend the lighting over what is there, only where the depth pass put the nearest surface
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | backEnd.depthFunc );
	const int count = RB_GLES3_ChainToList( chain, NULL );
	if ( gles3InteractionSkipCapacity < count ) {
		if ( gles3InteractionSkip != NULL ) {
			Mem_Free( gles3InteractionSkip );
		}
		gles3InteractionSkipCapacity = Max( count, Max( 1024, gles3InteractionSkipCapacity * 2 ) );
		gles3InteractionSkip = static_cast<bool *>( Mem_Alloc( gles3InteractionSkipCapacity * sizeof( bool ), MA_RENDER ) );
	}
	for ( int i = 0; i < count; i++ ) {
		// the multi light interactions drew it with the light (gles3_LightBatch.cpp), or the light instances did
		gles3InteractionSkip[i] = vLight != NULL && ( RB_GLES3_SurfaceDrawnByBatch( vLight, gles3PassList[i] )
			|| RB_GLES3_SurfaceDrawnByLightInstances( gles3PassList[i] ) );
	}
	// the world's surfaces of a material merged, the surfaces of one geometry and material as instances
	RB_GLES3_BuildPassGroups( gles3PassList, count, GLES3_PASS_INTERACTIONS, gles3InteractionSkip );
	for ( int i = 0; i < count; i++ ) {
		if ( gles3InteractionSkip[i] ) {
			continue;
		}
		const drawSurf_t *surf = gles3PassList[i];
		drawSurf_t copy;
		bool began;
		if ( RB_GLES3_PassGroupBegin( i, surf, copy, began ) ) {
			RB_CreateSingleDrawInteractions( surf, RB_GLES3_DrawInteraction );
			RB_GLES3_PassGroupEnd( began );
			if ( began ) {
				RB_GLES3_ForgetShadowRows();
			}
		}
	}
	GL_SelectTexture( 0 );
}

/*
===============================================================================

	Stencil shadows

	Two-sided stencil (core in ES 3.0), the ARB2 path's RB_T_Shadow: depth
	pass for the volumes the view is outside of (their caps left out where
	it can), for the others Doom 3's patent-free workaround first (the
	stencil preloaded with the volumes the near or far plane clips).

===============================================================================
*/

// the volume's indexes the view needs (its caps left out where it can) and whether it is drawn as an external volume
static int RB_GLES3_ShadowVolumeIndexes( const drawSurf_t *surf, bool &external ) {
	const srfTriangles_t *tri = surf->geo;
	int numIndexes;
	external = false;
	if ( !r_useExternalShadows.GetInteger() ) {
		numIndexes = tri->numIndexes;
	} else if ( r_useExternalShadows.GetInteger() == 2 ) {
		numIndexes = tri->numShadowIndexesNoCaps;
	} else if ( !( surf->dsFlags & DSF_VIEW_INSIDE_SHADOW ) ) {
		// the view is outside the shadow: no caps at all
		numIndexes = tri->numShadowIndexesNoCaps;
		external = true;
	} else if ( !backEnd.vLight->viewInsideLight && !( surf->geo->shadowCapPlaneBits & SHADOW_CAP_INFINITE ) ) {
		// the view is inside the shadow but outside the light: maybe no front caps
		if ( backEnd.vLight->viewSeesShadowPlaneBits & surf->geo->shadowCapPlaneBits ) {
			numIndexes = tri->numShadowIndexesNoFrontCaps;
		} else {
			numIndexes = tri->numShadowIndexesNoCaps;
		}
		external = true;
	} else {
		numIndexes = tri->numIndexes;
	}
	if ( numIndexes == tri->numIndexes ) {
		external = false;
	}
	return numIndexes;
}

// the stencil operations the volumes are drawn with (RB_GLES3_T_Shadow): 0 depth pass, 1 z-fail, + 2 in a mirror;
// -1 when something else may have set them
static int gles3VolumeStencilOps = -1;

static idCVar r_gles3StencilPreload( "r_gles3StencilPreload", "0", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: a shadow volume with caps drawn twice, Doom 3's preload and depth pass, instead of once z-fail "
	"(the same stencil; comparisons)" );

// the stencil operations of a volume drawn once: depth pass when the view is outside it, else z-fail with its caps
static void RB_GLES3_SetVolumeStencilOps( bool external ) {
	// the faces the classic path rasterizes with CT_FRONT_SIDED and CT_BACK_SIDED, a mirror swapping them
	const GLenum frontSidedFace = backEnd.viewDef->isMirror ? GL_FRONT : GL_BACK;
	const GLenum backSidedFace = backEnd.viewDef->isMirror ? GL_BACK : GL_FRONT;
	const int ops = ( external ? 0 : 1 ) + ( backEnd.viewDef->isMirror ? 2 : 0 );
	if ( ops != gles3VolumeStencilOps ) {
		gles3VolumeStencilOps = ops;
		if ( external ) {
			glStencilOpSeparate( frontSidedFace, GL_KEEP, GL_KEEP, tr.stencilIncr );
			glStencilOpSeparate( backSidedFace, GL_KEEP, GL_KEEP, tr.stencilDecr );
		} else {
			glStencilOpSeparate( frontSidedFace, GL_KEEP, tr.stencilDecr, GL_KEEP );
			glStencilOpSeparate( backSidedFace, GL_KEEP, tr.stencilIncr, GL_KEEP );
		}
	}
}

static void RB_GLES3_T_Shadow( const drawSurf_t *surf, gles3Program_t *program ) {
	const srfTriangles_t *tri = surf->geo;
	if ( tri == NULL || tri->shadowCache == NULL ) {
		return;
	}
	if ( surf->space != backEnd.currentSpace ) {
		RB_GLES3_SetSurfaceSpace( surf );
		idVec3 localLight;
		R_GlobalPointToLocal( surf->space->modelMatrix, backEnd.vLight->globalLightOrigin, localLight );
		R_GLES3_SetParm( RP_LOCAL_LIGHT_ORIGIN, localLight.x, localLight.y, localLight.z, 0.0f );
	}
	if ( RB_GLES3_GroupInstanced() ) {
		// the world's: every instance brings it into its own space
		const idVec3 &origin = backEnd.vLight->globalLightOrigin;
		R_GLES3_SetParm( RP_LOCAL_LIGHT_ORIGIN, origin.x, origin.y, origin.z, 0.0f );
	}
	RB_GLES3_SetScissor( surf->scissorRect );
	if ( !RB_GLES3_BindShadowVerts( tri ) ) {
		return;
	}
	bool external;
	const int numIndexes = RB_GLES3_ShadowVolumeIndexes( surf, external );

	R_GLES3_UseProgram( program );
	// the faces the classic path rasterizes with CT_FRONT_SIDED and CT_BACK_SIDED, a mirror swapping them
	const GLenum frontSidedFace = backEnd.viewDef->isMirror ? GL_FRONT : GL_BACK;
	const GLenum backSidedFace = backEnd.viewDef->isMirror ? GL_BACK : GL_FRONT;
	GL_Cull( CT_TWO_SIDED );
	// A volume with its caps (the view inside it, the near or far plane through it) counts in one draw the faces behind
	// the receiver (z-fail): Doom 3's patent-free preload drew it twice, once counting every face either way and once
	// taking back the faces in front (depth pass), which leaves the same count with the wrapping operations (ES has
	// them: tr.stencilIncr / Decr). Half the vertices and the binning of the volumes that have caps.
	if ( !external && r_gles3StencilPreload.GetBool() ) {
		// Doom 3's patent-free workaround: preload the stencil with the volumes the near or far plane clips, then depth pass
		gles3VolumeStencilOps = -1;
		glStencilOpSeparate( frontSidedFace, GL_KEEP, tr.stencilDecr, tr.stencilDecr );
		glStencilOpSeparate( backSidedFace, GL_KEEP, tr.stencilIncr, tr.stencilIncr );
		RB_GLES3_DrawShadowElements( surf, numIndexes );
		glStencilOpSeparate( frontSidedFace, GL_KEEP, GL_KEEP, tr.stencilIncr );
		glStencilOpSeparate( backSidedFace, GL_KEEP, GL_KEEP, tr.stencilDecr );
		RB_GLES3_DrawShadowElements( surf, numIndexes );
		return;
	}
	RB_GLES3_SetVolumeStencilOps( external );
	RB_GLES3_DrawShadowElements( surf, numIndexes );
}

/*
====================
RB_GLES3_DrawVolumeBatches

A light's stencil volumes, many in one draw. Instances do not fit them: each volume has its own silhouette, its own
indexes (568 volumes in 24 views of six maps, none instanced). Those whose shadow vertexes share a buffer
(RB_GLES3_ShadowBatchVerts: the frame's temporary ones as they are, the static ones copied once into a buffer of the
batches' own) go into one draw for each buffer, stencil operations and winding, 32 at most: their indexes shifted to
their vertexes' place in the buffer through the backend's stream (one draw on every GPU, Mali's driver has no multi
draw), each volume's model rows and local light origin in u_slots, found by gl_VertexID (the shadowVolume program's
PROGRAM_B). The same positions to the bit as each volume's own draw, the stencil counts the same in any order (the
wrapping increments and decrements add up).

Each volume keeps its own scissor: PREY's volumes are not all closed (casters that are not closed meshes), and a
volume's scissor hides where it leaks -- drawn under the union of their rects, batches put black wedges on the floors
of harvesterb that neither the volumes drawn alone nor the shadow maps have. The batch's glScissor is the union, and
where its volumes' rects differ the fragment program keeps each to its own (PROGRAM_C, the pixels glScissor keeps;
the triangles stay whole). A volume joins a batch only while its rect is half of the union or more: the pixels the
fragment program throws away stay under the volume's own. A shadow vertex block twice in one batch (two entities of
one model) would be two volumes in one range: the second goes into another batch. The others, and every volume with
r_gles3StencilPreload, are drawn one at a time as before. gles3VolumeDone marks those drawn here.
====================
*/
static idCVar r_gles3VolumeBatching( "r_gles3VolumeBatching", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: a light's stencil volumes whose shadow vertexes share a buffer (the frame's, or the static "
	"ones copied once into one of the batches' own) drawn a draw for up to 32 of them" );

static const int GLES3_VOLUME_BATCH = 32;
static const int GLES3_VOLUME_SLOT_VEC4S = 5;
// the backend's stream takes an allocation of 2 MB at most
static const int GLES3_VOLUME_BATCH_INDEXES = ( 2 * 1024 * 1024 ) / static_cast<int>( sizeof( glIndex_t ) ) - 64;

struct gles3VolumeMember_t {
	int					index;		// into gles3PassList
	GLuint				vbo;
	int					base;		// its first vertex in vbo
	int					numIndexes;
	bool				external;
	bool				mirrored;
	int					area;		// its scissor's pixels
};

// grown, never freed: nothing here may run a destructor at exit()
static gles3VolumeMember_t *	gles3VolumeMembers = NULL;
static gles3VolumeMember_t *	gles3VolumeLeft = NULL;
static int						gles3VolumeMemberCapacity = 0;
static bool *					gles3VolumeDone = NULL;
static int						gles3VolumeDoneCapacity = 0;
static glIndex_t *				gles3VolumeIndexes = NULL;
static int						gles3VolumeIndexCapacity = 0;
static float					gles3VolumeSlots[ GLES3_VOLUME_BATCH * GLES3_VOLUME_SLOT_VEC4S * 4 ];

static int RB_GLES3_RectArea( const idScreenRect &rect ) {
	return rect.IsEmpty() ? 0 : ( rect.x2 - rect.x1 + 1 ) * ( rect.y2 - rect.y1 + 1 );
}

// a run's order: buffer, operations, winding, then the largest scissors first
static int RB_GLES3_CompareVolumeMembers( const void *a, const void *b ) {
	const gles3VolumeMember_t *ma = static_cast<const gles3VolumeMember_t *>( a );
	const gles3VolumeMember_t *mb = static_cast<const gles3VolumeMember_t *>( b );
	if ( ma->vbo != mb->vbo ) {
		return ma->vbo < mb->vbo ? -1 : 1;
	}
	if ( ma->external != mb->external ) {
		return ma->external ? -1 : 1;
	}
	if ( ma->mirrored != mb->mirrored ) {
		return ma->mirrored ? 1 : -1;
	}
	if ( ma->area != mb->area ) {
		return ma->area > mb->area ? -1 : 1;
	}
	return ma->index - mb->index;
}

static int RB_GLES3_CompareVolumeBases( const void *a, const void *b ) {
	const gles3VolumeMember_t *ma = static_cast<const gles3VolumeMember_t *>( a );
	const gles3VolumeMember_t *mb = static_cast<const gles3VolumeMember_t *>( b );
	return ma->base < mb->base ? -1 : ( ma->base > mb->base ? 1 : 0 );
}

// one batch: its volumes in ascending order of their first vertex (all distinct), the union of their scissors
static void RB_GLES3_DrawVolumeBatch( const gles3VolumeMember_t *members, int n, const idScreenRect &scissor ) {
	bool sameScissor = true;
	const idScreenRect &headRect = gles3PassList[ members[0].index ]->scissorRect;
	for ( int k = 1; k < n && sameScissor; k++ ) {
		sameScissor = gles3PassList[ members[k].index ]->scissorRect.Equals( headRect );
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_VOLUME,
		GLES3_VAR_PROGRAM_B | ( sameScissor ? 0 : GLES3_VAR_PROGRAM_C ) );
	if ( program == NULL || R_GLES3_ProgramSlotsLocation( program ) < 0 ) {
		return;
	}
	int numIndexes = 0;
	for ( int k = 0; k < n; k++ ) {
		numIndexes += members[k].numIndexes;
	}
	if ( gles3VolumeIndexCapacity < numIndexes ) {
		if ( gles3VolumeIndexes != NULL ) {
			Mem_Free( gles3VolumeIndexes );
		}
		gles3VolumeIndexCapacity = Max( numIndexes, Max( 65536, gles3VolumeIndexCapacity * 2 ) );
		gles3VolumeIndexes = static_cast<glIndex_t *>( Mem_Alloc( gles3VolumeIndexCapacity * sizeof( glIndex_t ), MA_RENDER ) );
	}
	int written = 0;
	for ( int k = 0; k < GLES3_VOLUME_BATCH; k++ ) {
		float *slot = &gles3VolumeSlots[ k * GLES3_VOLUME_SLOT_VEC4S * 4 ];
		if ( k >= n ) {
			memset( slot, 0, GLES3_VOLUME_SLOT_VEC4S * 4 * sizeof( float ) );
			slot[15] = 1.0e30f;		// past every vertex
			continue;
		}
		const drawSurf_t *surf = gles3PassList[ members[k].index ];
		R_GLES3_InstanceRows( surf->space->modelMatrix, slot );
		idVec3 localLight;
		R_GlobalPointToLocal( surf->space->modelMatrix, backEnd.vLight->globalLightOrigin, localLight );
		slot[12] = localLight.x;
		slot[13] = localLight.y;
		slot[14] = localLight.z;
		slot[15] = static_cast<float>( members[k].base );
		RB_GLES3_LightScissorRect( surf->scissorRect, &slot[16] );
		const glIndex_t *source = surf->geo->indexes;
		const glIndex_t base = static_cast<glIndex_t>( members[k].base );
		for ( int j = 0; j < members[k].numIndexes; j++ ) {
			gles3VolumeIndexes[ written + j ] = source[j] + base;
		}
		written += members[k].numIndexes;
	}
	// the winding of their spaces (all mirrored or none), their stencil operations
	RB_GLES3_SetSurfaceSpace( gles3PassList[ members[0].index ] );
	RB_GLES3_SetScissor( scissor );
	GL_Cull( CT_TWO_SIDED );
	RB_GLES3_SetVolumeStencilOps( members[0].external );
	R_GLES3_UseProgram( program );
	R_GLES3_UploadSlots( program, gles3VolumeSlots, GLES3_VOLUME_BATCH * GLES3_VOLUME_SLOT_VEC4S );
	if ( RB_GLES3_DrawShadowBatch( members[0].vbo, gles3VolumeIndexes, written ) ) {
		for ( int k = 0; k < n; k++ ) {
			gles3VolumeDone[ members[k].index ] = true;
		}
		gles3FrameStats.shadowVolumesBatched += n;
	}
}

static void RB_GLES3_DrawVolumeBatches( int count ) {
	if ( gles3VolumeDoneCapacity < count ) {
		if ( gles3VolumeDone != NULL ) {
			Mem_Free( gles3VolumeDone );
		}
		gles3VolumeDoneCapacity = Max( count, Max( 1024, gles3VolumeDoneCapacity * 2 ) );
		gles3VolumeDone = static_cast<bool *>( Mem_Alloc( gles3VolumeDoneCapacity * sizeof( bool ), MA_RENDER ) );
	}
	memset( gles3VolumeDone, 0, count * sizeof( bool ) );
	if ( !r_gles3VolumeBatching.GetBool() || r_gles3StencilPreload.GetBool() || count < 2 ) {
		return;
	}
	if ( gles3VolumeMemberCapacity < count ) {
		if ( gles3VolumeMembers != NULL ) {
			Mem_Free( gles3VolumeMembers );
			Mem_Free( gles3VolumeLeft );
		}
		gles3VolumeMemberCapacity = Max( count, Max( 256, gles3VolumeMemberCapacity * 2 ) );
		gles3VolumeMembers = static_cast<gles3VolumeMember_t *>( Mem_Alloc( gles3VolumeMemberCapacity * sizeof( gles3VolumeMember_t ), MA_RENDER ) );
		gles3VolumeLeft = static_cast<gles3VolumeMember_t *>( Mem_Alloc( gles3VolumeMemberCapacity * sizeof( gles3VolumeMember_t ), MA_RENDER ) );
	}
	RB_GLES3_BeginShadowBatches();
	int numMembers = 0;
	for ( int i = 0; i < count; i++ ) {
		const drawSurf_t *surf = gles3PassList[i];
		const int numIndexes = gles3PassAux[i] >> 1;
		// an instance group's volumes are drawn by it; the indexes must be at hand to be shifted; an empty scissor
		// draws nothing
		if ( gles3PassGroupOf[i] >= 0 || numIndexes <= 0 || numIndexes > GLES3_VOLUME_BATCH_INDEXES || surf->space == NULL
				|| surf->geo->indexes == NULL || surf->scissorRect.IsEmpty() ) {
			continue;
		}
		gles3VolumeMember_t &member = gles3VolumeMembers[ numMembers ];
		if ( !RB_GLES3_ShadowBatchVerts( surf->geo, member.vbo, member.base ) ) {
			continue;
		}
		member.index = i;
		member.numIndexes = numIndexes;
		member.external = ( gles3PassAux[i] & 1 ) != 0;
		member.mirrored = R_GLES3_ModelMirrored( surf->space->modelMatrix );
		member.area = RB_GLES3_RectArea( surf->scissorRect );
		numMembers++;
	}
	if ( numMembers < 2 ) {
		return;
	}
	qsort( gles3VolumeMembers, numMembers, sizeof( gles3VolumeMember_t ), RB_GLES3_CompareVolumeMembers );
	for ( int first = 0; first < numMembers; ) {
		const gles3VolumeMember_t &head = gles3VolumeMembers[first];
		int run = 1;
		while ( first + run < numMembers && gles3VolumeMembers[ first + run ].vbo == head.vbo
				&& gles3VolumeMembers[ first + run ].external == head.external
				&& gles3VolumeMembers[ first + run ].mirrored == head.mirrored ) {
			run++;
		}
		// one buffer, operations and winding, the largest scissors first; each batch from the largest left: those whose
		// rect stays half of the union or more, 32 at most, within the stream's allocation, each block of vertexes
		// once; a volume no other joins is drawn alone
		gles3VolumeMember_t *pending = gles3VolumeMembers + first;
		int numPending = run;
		while ( numPending > 1 ) {
			gles3VolumeMember_t batch[ GLES3_VOLUME_BATCH ];
			int n = 0;
			int indexes = 0;
			int numLeft = 0;
			idScreenRect scissor;
			for ( int k = 0; k < numPending; k++ ) {
				const gles3VolumeMember_t &member = pending[k];
				const idScreenRect &rect = gles3PassList[ member.index ]->scissorRect;
				bool joins = n == 0;
				if ( !joins && n < GLES3_VOLUME_BATCH && indexes + member.numIndexes <= GLES3_VOLUME_BATCH_INDEXES ) {
					idScreenRect grown = scissor;
					grown.Union( rect );
					joins = member.area * 2 >= RB_GLES3_RectArea( grown );
					for ( int m = 0; m < n && joins; m++ ) {
						joins = batch[m].base != member.base;
					}
					if ( joins ) {
						scissor = grown;
					}
				} else if ( joins ) {
					scissor = rect;
				}
				if ( joins ) {
					batch[ n++ ] = member;
					indexes += member.numIndexes;
				} else {
					gles3VolumeLeft[ numLeft++ ] = member;
				}
			}
			if ( n >= 2 ) {
				qsort( batch, n, sizeof( gles3VolumeMember_t ), RB_GLES3_CompareVolumeBases );
				RB_GLES3_DrawVolumeBatch( batch, n, scissor );
			}
			// the rest, the largest first still (the head alone is drawn alone)
			memcpy( pending, gles3VolumeLeft, numLeft * sizeof( gles3VolumeMember_t ) );
			numPending = numLeft;
		}
		first += run;
	}
	backEnd.currentSpace = NULL;	// the volumes drawn one at a time set their own parms
}

// r_showShadowCount (gles3_DebugTools.cpp): a shadow volume as it is, the stencil and cull state the caller's
void RB_GLES3_DebugShadowVolume( const drawSurf_t *surf, const viewLight_t *vLight ) {
	const srfTriangles_t *tri = surf->geo;
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_VOLUME, 0 );
	if ( tri == NULL || tri->shadowCache == NULL || surf->space == NULL || program == NULL ) {
		return;
	}
	RB_GLES3_SetSurfaceSpace( surf );
	idVec3 localLight;
	R_GlobalPointToLocal( surf->space->modelMatrix, vLight->globalLightOrigin, localLight );
	R_GLES3_SetParm( RP_LOCAL_LIGHT_ORIGIN, localLight.x, localLight.y, localLight.z, 0.0f );
	if ( !RB_GLES3_BindShadowVerts( tri ) ) {
		return;
	}
	bool external;
	const int numIndexes = RB_GLES3_ShadowVolumeIndexes( surf, external );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawShadowElements( surf, numIndexes );
}

static void RB_GLES3_StencilShadowPass( const drawSurf_t *drawSurfs ) {
	if ( !r_shadows.GetBool() || drawSurfs == NULL ) {
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_SHADOW_VOLUME, 0 );
	if ( program == NULL ) {
		return;
	}
	const int category = RB_GLES3_DrawCategory( GLES3_DRAW_SHADOW );
	GL_State( GLS_DEPTHMASK | GLS_COLORMASK | GLS_ALPHAMASK | GLS_DEPTHFUNC_LESS );
	if ( r_shadowPolygonFactor.GetFloat() || r_shadowPolygonOffset.GetFloat() ) {
		glPolygonOffset( r_shadowPolygonFactor.GetFloat(), -r_shadowPolygonOffset.GetFloat() );
		glEnable( GL_POLYGON_OFFSET_FILL );
	}
	// the pixels RB_GLES3_StencilClearLight left at 255 (outside the light's depth bounds) fail before the depth test:
	// the volumes leave them alone (the counts of the other pixels stay near 128, never 255)
	glStencilFunc( GL_NOTEQUAL, 255, 255 );
	gles3VolumeStencilOps = -1;
	backEnd.currentSpace = NULL;
	// the volumes of one shadow geometry (the same indexes and caps) as instances
	const int count = RB_GLES3_ChainToList( drawSurfs, NULL );
	RB_GLES3_ReservePassSurfs( count );
	GLuint buffers[8];
	int numBuffers = 0;
	for ( int i = 0; i < count; i++ ) {
		const drawSurf_t *surf = gles3PassList[i];
		bool external = false;
		const int numIndexes = surf->geo != NULL && surf->geo->shadowCache != NULL ? RB_GLES3_ShadowVolumeIndexes( surf, external ) : 0;
		gles3PassAux[i] = numIndexes * 2 + ( external ? 1 : 0 );
		if ( numIndexes > 0 ) {
			gles3FrameStats.shadowVolumes++;
			gles3FrameStats.shadowVolumesWorld += surf->space == &backEnd.viewDef->worldSpace
				|| ( surf->space != NULL && surf->space->entityDef != NULL && surf->space->entityDef->index == 0 ) ? 1 : 0;
			const GLuint vbo = surf->geo->shadowCache->vbo;
			int b = 0;
			while ( b < numBuffers && buffers[b] != vbo ) {
				b++;
			}
			if ( b == numBuffers && numBuffers < 8 ) {
				buffers[ numBuffers++ ] = vbo;
			}
		}
	}
	gles3FrameStats.shadowVolumeBuffers += numBuffers;
	RB_GLES3_BuildPassGroups( gles3PassList, count, GLES3_PASS_SHADOW_VOLUMES, NULL );
	// many volumes a draw where their vertexes share a buffer; then the others one at a time (or as instances)
	RB_GLES3_DrawVolumeBatches( count );
	for ( int i = 0; i < count; i++ ) {
		if ( gles3VolumeDone[i] ) {
			continue;
		}
		const drawSurf_t *surf = gles3PassList[i];
		drawSurf_t copy;
		bool began;
		if ( RB_GLES3_PassGroupBegin( i, surf, copy, began ) ) {
			gles3Program_t *drawProgram = program;
			if ( RB_GLES3_GroupInstanced() ) {
				drawProgram = R_GLES3_Program( GLES3_PROG_SHADOW_VOLUME, GLES3_VAR_INSTANCED );
			}
			if ( drawProgram != NULL ) {
				RB_GLES3_T_Shadow( surf, drawProgram );
			}
			RB_GLES3_PassGroupEnd( began );
		}
	}
	GL_Cull( CT_FRONT_SIDED );
	if ( r_shadowPolygonFactor.GetFloat() || r_shadowPolygonOffset.GetFloat() ) {
		glDisable( GL_POLYGON_OFFSET_FILL );
	}
	glStencilFunc( GL_GEQUAL, 128, 255 );
	glStencilOp( GL_KEEP, GL_KEEP, GL_KEEP );
	backEnd.currentSpace = NULL;	// the light origin parm belongs to the shadow pass
	RB_GLES3_DrawCategory( category );
}

/*
==================
RB_GLES3_StencilClearLight

The stencil of a light with shadow volumes, in its scissor rect. OpenGL ES has no depth bounds test (the front end's
vLight->scissorRect.zmin / zmax for glDepthBoundsEXT, r_useDepthBoundsTest): the light's depth bounds go into the
stencil instead. Pixels whose depth is in front of the light's volume or behind it get 255, the others 128: the
volumes skip the 255 pixels (RB_GLES3_StencilShadowPass) and the interactions (stencil 128 or more fails them) too, in
the early stencil test before their fragment programs, as the depth bounds test did. The clear, then a quad that only
tests the depth at each bound that cuts something (zmin: the pixels behind it back to 128; zmax: those behind it 255).
A light without volumes (shadow maps, no shadows) drawn one light at a time gets the bounds too when they cut
something (volumes: false): the stencil is free while it is drawn. Returns whether the stencil holds the light's bounds.
==================
*/
static bool RB_GLES3_StencilClearLight( const viewLight_t *vLight, bool volumes ) {
	// a few steps of a 24 bit depth buffer outward: the bounds are rounded to it, they keep what the test kept
	const float depthStep = 4.0f / 16777215.0f;
	const float zmin = vLight->scissorRect.zmin - depthStep;
	const float zmax = vLight->scissorRect.zmax + depthStep;
	bool nearBound = r_useDepthBoundsTest.GetBool() && zmin > 0.0f;
	bool farBound = r_useDepthBoundsTest.GetBool() && zmax < 1.0f;

	// surfaces drawn with a depth hack (the view weapon) sit in front of their real depth: the GL module turns the
	// depth bounds off for them, so does this for their lights
	const drawSurf_t *const chains[2] = { vLight->localInteractions, vLight->globalInteractions };
	for ( int i = 0; i < 2 && ( nearBound || farBound ); i++ ) {
		for ( const drawSurf_t *surf = chains[i]; surf != NULL; surf = surf->nextOnLight ) {
			if ( surf->space != NULL && ( surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f ) ) {
				nearBound = farBound = false;
				break;
			}
		}
	}
	gles3Program_t *program = ( nearBound || farBound ) ? R_GLES3_Program( GLES3_PROG_DEPTH_FILL, 0 ) : NULL;
	if ( program == NULL ) {
		nearBound = farBound = false;
	}
	if ( !volumes && !nearBound && !farBound ) {
		// no shadows and nothing to cut: every pixel passes
		glStencilFunc( GL_ALWAYS, 128, 255 );
		return false;
	}
	if ( r_useScissor.GetBool() ) {
		backEnd.currentScissor = vLight->scissorRect;
		glScissor( RB_TileOffsetX() + backEnd.viewDef->viewport.x1 + backEnd.currentScissor.x1,
			RB_TileOffsetY() + backEnd.viewDef->viewport.y1 + backEnd.currentScissor.y1,
			backEnd.currentScissor.x2 + 1 - backEnd.currentScissor.x1,
			backEnd.currentScissor.y2 + 1 - backEnd.currentScissor.y1 );
	}

	glClearStencil( nearBound ? 255 : 128 );
	glClear( GL_STENCIL_BUFFER_BIT );
	glClearStencil( 128 );
	if ( nearBound || farBound ) {
		GL_State( GLS_DEPTHMASK | GLS_COLORMASK | GLS_ALPHAMASK | GLS_DEPTHFUNC_LESS );
		GL_Cull( CT_TWO_SIDED );
		R_GLES3_UseProgram( program );
		glStencilOp( GL_KEEP, GL_KEEP, GL_REPLACE );
		if ( nearBound ) {
			// the depth behind zmin: in the light's reach again
			glStencilFunc( GL_ALWAYS, 128, 255 );
			R_GLES3_SetParm( RP_USER_0, zmin * 2.0f - 1.0f, 0.0f, 0.0f, 0.0f );
			RB_GLES3_DrawFullscreenTriangle();
		}
		if ( farBound ) {
			// the depth behind zmax: past it
			glStencilFunc( GL_ALWAYS, 255, 255 );
			R_GLES3_SetParm( RP_USER_0, zmax * 2.0f - 1.0f, 0.0f, 0.0f, 0.0f );
			RB_GLES3_DrawFullscreenTriangle();
		}
		glStencilOp( GL_KEEP, GL_KEEP, GL_KEEP );
		GL_Cull( CT_FRONT_SIDED );
		backEnd.currentSpace = NULL;
		gles3FrameStats.lightDepthBounds++;
	}
	// the interactions drawn before any volume (a light with local volumes only) test it too
	glStencilFunc( GL_GEQUAL, 128, 255 );
	return nearBound || farBound;
}

// some interaction of the light is left for the one light at a time draws (not the multi light draws', not the light
// instances')
static bool RB_GLES3_LightDrawnAlone( const viewLight_t *vLight ) {
	const drawSurf_t *const chains[2] = { vLight->localInteractions, vLight->globalInteractions };
	for ( int i = 0; i < 2; i++ ) {
		for ( const drawSurf_t *surf = chains[i]; surf != NULL; surf = surf->nextOnLight ) {
			if ( !RB_GLES3_SurfaceDrawnByBatch( vLight, surf ) && !RB_GLES3_SurfaceDrawnByLightInstances( surf ) ) {
				return true;
			}
		}
	}
	return false;
}

void RB_GLES3_DrawInteractions( void ) {
	const int category = RB_GLES3_DrawCategory( GLES3_DRAW_LIGHTING );
	GL_SelectTexture( 0 );
	// the lights without stencil shadows, several at a time; what they leave is drawn one light at a time below
	RB_GLES3_DrawLightBatches();
	// the lights without shadows, a draw a surface state for all of them
	RB_GLES3_DrawLightInstances();
	for ( viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		backEnd.vLight = vLight;
		if ( vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() ) {
			continue;
		}
		if ( !vLight->localInteractions && !vLight->globalInteractions && !vLight->translucentInteractions ) {
			continue;
		}
		// a light with shadow maps (gles3_Shadows.cpp): the stencil holds only the volumes of the casters its maps
		// lack (the front end's supplements)
		const bool mapped = RB_GLES3_LightShadowMapped( vLight );
		const drawSurf_t *globalVolumes = mapped ? vLight->globalShadowMapStencilSupplements : vLight->globalShadows;
		const drawSurf_t *localVolumes = mapped ? vLight->localShadowMapStencilSupplements : vLight->localShadows;
		gles3FrameStats.lights++;
		if ( ( globalVolumes != NULL || localVolumes != NULL ) && r_shadows.GetBool() ) {
			gles3FrameStats.stencilLights++;
		}

		// the stencil to 128 inside the light's scissor where shadows will be drawn, its depth bounds in it
		if ( ( globalVolumes || localVolumes ) && r_shadows.GetBool() ) {
			RB_GLES3_StencilClearLight( vLight, true );
		} else if ( RB_GLES3_LightDrawnAlone( vLight ) ) {
			RB_GLES3_StencilClearLight( vLight, false );
		} else {
			// no shadows: every pixel passes
			glStencilFunc( GL_ALWAYS, 128, 255 );
		}

		RB_GLES3_StencilShadowPass( globalVolumes );
		const float unmappedReason = ( globalVolumes != NULL || localVolumes != NULL ) && r_shadows.GetBool() ? 2.0f : 3.0f;
		RB_GLES3_SetInteractionShadows( vLight, true, mapped, unmappedReason );
		RB_GLES3_CreateDrawInteractions( vLight, vLight->localInteractions );
		RB_GLES3_StencilShadowPass( localVolumes );
		RB_GLES3_SetInteractionShadows( vLight, false, mapped, unmappedReason );
		RB_GLES3_CreateDrawInteractions( vLight, vLight->globalInteractions );

		// translucent surfaces never get stencil shadowed, and are not in the depth buffer; with
		// r_shadowMapTranslucentReceivers they read the global receivers' map
		RB_GLES3_SetInteractionShadows( vLight, false, mapped && r_shadowMapTranslucentReceivers.GetBool(), 4.0f );
		if ( r_skipTranslucent.GetBool() ) {
			continue;
		}
		glStencilFunc( GL_ALWAYS, 128, 255 );
		backEnd.depthFunc = GLS_DEPTHFUNC_LESS;
		RB_GLES3_CreateDrawInteractions( NULL, vLight->translucentInteractions );
		backEnd.depthFunc = GLS_DEPTHFUNC_EQUAL;
	}
	glStencilFunc( GL_ALWAYS, 128, 255 );
	GL_SelectTexture( 0 );
	RB_GLES3_DrawCategory( category );
}

/*
===============================================================================

	Light scale: the frame multiplied by the overbright the lights were
	scaled down by, at most twice per pass

===============================================================================
*/

void RB_GLES3_FillViewport( const float color[4] ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_FILL, 0 );
	if ( program == NULL ) {
		return;
	}
	R_GLES3_SetParm( RP_COLOR, color );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
}

void RB_GLES3_LightScale( void ) {
	if ( backEnd.overBright == 1.0f || r_skipLightScale.GetBool() ) {
		return;
	}
	if ( r_useScissor.GetBool() ) {
		glScissor( RB_TileOffsetX() + backEnd.viewDef->viewport.x1 + backEnd.viewDef->scissor.x1,
			RB_TileOffsetY() + backEnd.viewDef->viewport.y1 + backEnd.viewDef->scissor.y1,
			backEnd.viewDef->scissor.x2 - backEnd.viewDef->scissor.x1 + 1,
			backEnd.viewDef->scissor.y2 - backEnd.viewDef->scissor.y1 + 1 );
		backEnd.currentScissor = backEnd.viewDef->scissor;
	}
	GL_State( GLS_DSTBLEND_SRC_COLOR | GLS_SRCBLEND_DST_COLOR );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	float v = 1.0f;
	while ( idMath::Fabs( v - backEnd.overBright ) > 0.01f ) {
		float f = backEnd.overBright / v;
		f /= 2.0f;
		if ( f > 1.0f ) {
			f = 1.0f;
		}
		const float color[4] = { f, f, f, 1.0f };
		v = v * f * 2.0f;
		RB_GLES3_FillViewport( color );
	}
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
}

/*
===============================================================================

	Fog and blend lights

===============================================================================
*/

static float RB_GLES3_FogDistanceScale( float alpha ) {
	return alpha <= 1.0f ? -0.5f / DEFAULT_FOG_DISTANCE : -0.5f / alpha;
}

static idPlane gles3FogPlanes[4];	// FOG_DISTANCE_PLANE_S/T, FOG_ENTER_PLANE_S/T in world space

static void RB_GLES3_T_BasicFog( const drawSurf_t *surf, gles3Program_t *program ) {
	if ( surf->geo == NULL || !RB_GLES3_BindDrawVerts( surf->geo, false ) ) {
		return;
	}
	if ( RB_GLES3_GroupInstanced() ) {
		// the world's planes: every instance brings them into its own space
		idPlane plane = gles3FogPlanes[FOG_DISTANCE_PLANE_S];
		plane[3] += 0.5f;
		R_GLES3_SetParm( RP_TEXGEN_0_S, plane.ToFloatPtr() );
		R_GLES3_SetParm( RP_TEXGEN_0_T, 0.0f, 0.0f, 0.0f, 0.5f );
		plane = gles3FogPlanes[FOG_ENTER_PLANE_T];
		plane[3] += FOG_ENTER;
		R_GLES3_SetParm( RP_TEXGEN_1_T, plane.ToFloatPtr() );
		R_GLES3_SetParm( RP_TEXGEN_1_S, gles3FogPlanes[FOG_ENTER_PLANE_S].ToFloatPtr() );
		RB_GLES3_SetSurfaceSpace( surf );
		backEnd.currentSpace = NULL;
		program = R_GLES3_Program( GLES3_PROG_FOG, GLES3_VAR_INSTANCED );
		if ( program == NULL ) {
			return;
		}
	} else if ( surf->space != backEnd.currentSpace ) {
		RB_GLES3_SetSurfaceSpace( surf );
		idPlane local;
		R_GlobalPlaneToLocal( surf->space->modelMatrix, gles3FogPlanes[FOG_DISTANCE_PLANE_S], local );
		local[3] += 0.5f;
		R_GLES3_SetParm( RP_TEXGEN_0_S, local.ToFloatPtr() );
		R_GLES3_SetParm( RP_TEXGEN_0_T, 0.0f, 0.0f, 0.0f, 0.5f );
		R_GlobalPlaneToLocal( surf->space->modelMatrix, gles3FogPlanes[FOG_ENTER_PLANE_T], local );
		local[3] += FOG_ENTER;
		R_GLES3_SetParm( RP_TEXGEN_1_T, local.ToFloatPtr() );
		R_GlobalPlaneToLocal( surf->space->modelMatrix, gles3FogPlanes[FOG_ENTER_PLANE_S], local );
		R_GLES3_SetParm( RP_TEXGEN_1_S, local.ToFloatPtr() );
	}
	RB_GLES3_SetScissor( surf->scissorRect );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( surf->geo );
}

static void RB_GLES3_FogPass( const drawSurf_t *drawSurfs, const drawSurf_t *drawSurfs2 ) {
	const viewLight_t *vLight = backEnd.vLight;
	const srfTriangles_t *frustumTris = vLight->frustumTris;
	if ( frustumTris == NULL || !frustumTris->ambientCache ) {
		return;
	}
	const idMaterial *lightShader = vLight->lightShader;
	const float *regs = vLight->shaderRegisters;
	if ( lightShader->GetNumStages() < 1 ) {
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_FOG, 0 );
	if ( program == NULL ) {
		return;
	}
	const shaderStage_t *stage = lightShader->GetStage( 0 );
	backEnd.lightColor[0] = regs[ stage->color.registers[0] ];
	backEnd.lightColor[1] = regs[ stage->color.registers[1] ];
	backEnd.lightColor[2] = regs[ stage->color.registers[2] ];
	backEnd.lightColor[3] = regs[ stage->color.registers[3] ];
	R_GLES3_SetParm( RP_FOG_COLOR, backEnd.lightColor[0], backEnd.lightColor[1], backEnd.lightColor[2], 1.0f );

	// the fog's distance planes from the view, its enter plane from the fog's plane
	const float a = RB_GLES3_FogDistanceScale( backEnd.lightColor[3] );
	const float *mv = backEnd.viewDef->worldSpace.modelViewMatrix;
	gles3FogPlanes[FOG_DISTANCE_PLANE_S] = idPlane( a * mv[2], a * mv[6], a * mv[10], a * mv[14] );
	gles3FogPlanes[FOG_DISTANCE_PLANE_T] = idPlane( a * mv[0], a * mv[4], a * mv[8], a * mv[12] );
	gles3FogPlanes[FOG_ENTER_PLANE_T] = idPlane( 0.001f * vLight->fogPlane[0], 0.001f * vLight->fogPlane[1],
		0.001f * vLight->fogPlane[2], 0.001f * vLight->fogPlane[3] );
	const float s = backEnd.viewDef->renderView.vieworg * gles3FogPlanes[FOG_ENTER_PLANE_T].Normal()
		+ gles3FogPlanes[FOG_ENTER_PLANE_T][3];
	gles3FogPlanes[FOG_ENTER_PLANE_S] = idPlane( 0.0f, 0.0f, 0.0f, FOG_ENTER + s );

	GL_SelectTexture( 0 );
	globalImages->fogImage->Bind();
	GL_SelectTexture( 1 );
	globalImages->fogEnterImage->Bind();
	GL_SelectTexture( 0 );

	GL_State( GLS_DEPTHMASK | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_EQUAL );
	backEnd.currentSpace = NULL;
	// every world surface of both chains merged (the material plays no part in fog), one geometry as instances
	const int count = RB_GLES3_ChainToList( drawSurfs, drawSurfs2 );
	RB_GLES3_BuildPassGroups( gles3PassList, count, GLES3_PASS_FOG, NULL );
	for ( int i = 0; i < count; i++ ) {
		const drawSurf_t *surf = gles3PassList[i];
		drawSurf_t copy;
		bool began;
		if ( RB_GLES3_PassGroupBegin( i, surf, copy, began ) ) {
			RB_GLES3_T_BasicFog( surf, program );
			RB_GLES3_PassGroupEnd( began );
		}
	}

	// the light frustum's bounding planes are not in the depth buffer: LESS, their back faces
	drawSurf_t ds;
	memset( &ds, 0, sizeof( ds ) );
	ds.space = &backEnd.viewDef->worldSpace;
	ds.geo = frustumTris;
	ds.scissorRect = backEnd.viewDef->scissor;
	GL_State( GLS_DEPTHMASK | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_LESS );
	GL_Cull( CT_BACK_SIDED );
	backEnd.currentSpace = NULL;
	RB_GLES3_T_BasicFog( &ds, program );
	GL_Cull( CT_FRONT_SIDED );
	backEnd.currentSpace = NULL;
}

static int gles3BlendLightVariant = 0;	// the light stage's (TEXMATRIX)

static void RB_GLES3_T_BlendLight( const drawSurf_t *surf, gles3Program_t *program ) {
	const srfTriangles_t *tri = surf->geo;
	if ( tri == NULL ) {
		return;
	}
#if defined( _MD5R_SUPPORT ) || defined( Q4SDK_MD5R )
	const bool drawVerts = tri->ambientCache != NULL || tri->primBatchMesh != NULL;
#else
	const bool drawVerts = tri->ambientCache != NULL;
#endif
	if ( drawVerts ) {
		if ( !RB_GLES3_BindDrawVerts( tri, false ) ) {
			return;
		}
	} else if ( !RB_GLES3_BindShadowVerts( tri ) ) {
		return;
	}
	if ( RB_GLES3_GroupInstanced() ) {
		// the world's planes: every instance brings them into its own space
		RB_GLES3_SetSurfaceSpace( surf );
		backEnd.currentSpace = NULL;
		R_GLES3_SetParm( RP_TEXGEN_0_S, backEnd.vLight->lightProject[0].ToFloatPtr() );
		R_GLES3_SetParm( RP_TEXGEN_0_T, backEnd.vLight->lightProject[1].ToFloatPtr() );
		R_GLES3_SetParm( RP_TEXGEN_0_Q, backEnd.vLight->lightProject[2].ToFloatPtr() );
		R_GLES3_SetParm( RP_TEXGEN_1_S, backEnd.vLight->lightProject[3].ToFloatPtr() );
		program = R_GLES3_Program( GLES3_PROG_BLENDLIGHT, gles3BlendLightVariant | GLES3_VAR_INSTANCED );
		if ( program == NULL ) {
			return;
		}
	} else if ( surf->space != backEnd.currentSpace ) {
		RB_GLES3_SetSurfaceSpace( surf );
		idPlane lightProject[4];
		for ( int i = 0; i < 4; i++ ) {
			R_GlobalPlaneToLocal( surf->space->modelMatrix, backEnd.vLight->lightProject[i], lightProject[i] );
		}
		R_GLES3_SetParm( RP_TEXGEN_0_S, lightProject[0].ToFloatPtr() );
		R_GLES3_SetParm( RP_TEXGEN_0_T, lightProject[1].ToFloatPtr() );
		R_GLES3_SetParm( RP_TEXGEN_0_Q, lightProject[2].ToFloatPtr() );
		R_GLES3_SetParm( RP_TEXGEN_1_S, lightProject[3].ToFloatPtr() );
	}
	RB_GLES3_SetScissor( surf->scissorRect );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( tri );
}

static void RB_GLES3_BlendLight( const drawSurf_t *drawSurfs, const drawSurf_t *drawSurfs2 ) {
	if ( drawSurfs == NULL || r_skipBlendLights.GetBool() ) {
		return;
	}
	const idMaterial *lightShader = backEnd.vLight->lightShader;
	const float *regs = backEnd.vLight->shaderRegisters;
	GL_SelectTexture( 1 );
	backEnd.vLight->falloffImage->Bind();
	// every world surface of both chains merged (the surfaces' materials play no part), one geometry as instances
	const int count = RB_GLES3_ChainToList( drawSurfs, drawSurfs2 );
	RB_GLES3_BuildPassGroups( gles3PassList, count, GLES3_PASS_FOG, NULL );
	const int stageCount = lightShader->GetNumStages();
	for ( int i = 0; i < stageCount; i++ ) {
		const shaderStage_t *stage = lightShader->GetStage( i );
		if ( !regs[ stage->conditionRegister ] || stage->texture.image == NULL ) {
			continue;
		}
		int variant = 0;
		if ( stage->texture.hasMatrix ) {
			variant |= GLES3_VAR_TEXMATRIX;
			RB_GLES3_SetStageTextureMatrix( regs, &stage->texture );
		}
		gles3Program_t *program = R_GLES3_Program( GLES3_PROG_BLENDLIGHT, variant );
		if ( program == NULL ) {
			continue;
		}
		GL_State( GLS_DEPTHMASK | stage->drawStateBits | GLS_DEPTHFUNC_EQUAL );
		GL_SelectTexture( 0 );
		stage->texture.image->Bind();
		backEnd.lightColor[0] = regs[ stage->color.registers[0] ];
		backEnd.lightColor[1] = regs[ stage->color.registers[1] ];
		backEnd.lightColor[2] = regs[ stage->color.registers[2] ];
		backEnd.lightColor[3] = regs[ stage->color.registers[3] ];
		R_GLES3_SetParm( RP_COLOR, backEnd.lightColor );
		backEnd.currentSpace = NULL;
		gles3BlendLightVariant = variant;
		for ( int g = 0; g < gles3NumPassGroups; g++ ) {
			gles3PassGroups[g].drawn = false;	// every stage draws every group
		}
		for ( int k = 0; k < count; k++ ) {
			const drawSurf_t *surf = gles3PassList[k];
			drawSurf_t copy;
			bool began;
			if ( RB_GLES3_PassGroupBegin( k, surf, copy, began ) ) {
				RB_GLES3_T_BlendLight( surf, program );
				RB_GLES3_PassGroupEnd( began );
			}
		}
	}
	GL_SelectTexture( 0 );
	backEnd.currentSpace = NULL;
}

void RB_GLES3_FogAllLights( void ) {
	if ( r_skipFogLights.GetBool() || r_showOverDraw.GetInteger() != 0 || backEnd.viewDef->isXraySubview ) {
		return;
	}
	glDisable( GL_STENCIL_TEST );
	for ( viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		backEnd.vLight = vLight;
		if ( vLight->lightShader->IsFogLight() ) {
			RB_GLES3_FogPass( vLight->globalInteractions, vLight->localInteractions );
		} else if ( vLight->lightShader->IsBlendLight() ) {
			RB_GLES3_BlendLight( vLight->globalInteractions, vLight->localInteractions );
		}
	}
	glEnable( GL_STENCIL_TEST );
}

#endif /* OPR06_GLES3 */
