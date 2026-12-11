// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The passes of a view: the classic Doom 3 order the ARB2 backend draws in
	(draw_common.cpp, draw_arb2.cpp, tr_render.cpp), on GLSL ES 3.00.

	depth pre-pass -> per light: stencil shadows, interactions -> light scale
	-> material stages -> fog and blend lights -> material stages after fog
	-> post process stages (on a copy of the frame)

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"

/*
===============================================================================

	Spaces, scissors, depth hacks

===============================================================================
*/

static float gles3Projection[16];			// the projection the MVP parms were made with
static bool gles3ProjectionHacked = false;
static bool gles3OffscreenView = false;		// a view drawn into a target of its own: no view scissors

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
void RB_GLES3_BeginOffscreenView( int width, int height, bool clearColor ) {
	memcpy( gles3Projection, backEnd.viewDef->projectionMatrix, sizeof( gles3Projection ) );
	gles3ProjectionHacked = false;
	gles3OffscreenView = true;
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
			int variant = GLES3_VAR_ALPHA_TEST;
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
		if ( !didDraw ) {
			drawSolid = true;
		}
	}
	if ( drawSolid ) {
		gles3Program_t *program = R_GLES3_Program( GLES3_PROG_DEPTH, 0 );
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
	"OpenGL ES 3.0 renderer: the depth pre-pass and the shadow map casters draw the entities of one model as instances of one draw" );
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
	if ( r_gles3Instancing.GetBool() && !gles3OffscreenView ) {
		RB_GLES3_FillDepthInstances( drawSurfs, numDrawSurfs, gles3DepthHandled );
	}
	if ( !gles3OffscreenView && RB_GLES3_BeginWorldMerge() ) {
		RB_GLES3_FillDepthWorld( drawSurfs, numDrawSurfs, gles3DepthHandled );
	}
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		if ( !gles3DepthHandled[i] ) {
			RB_GLES3_T_FillDepthBuffer( drawSurfs[i] );
		}
	}
	GL_Cull( CT_FRONT_SIDED );
}

/*
===============================================================================

	Material stages

===============================================================================
*/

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

	int variant = ( static_cast<int>( texgen ) + 1 ) << GLES3_VAR_TEXGEN_SHIFT;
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
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, variant );
	if ( program == NULL ) {
		return;
	}

	// the stage colour, already in the decal's colour stream when it has one
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	R_GLES3_SetParm( RP_COLOR, pStage->vertexColor != SVC_IGNORE && bakedDecalColor ? white : color );
	if ( texgen == TG_REFLECT_CUBE ) {
		float localViewOrigin[4];
		RB_GLES3_LocalViewOrigin( surf->space, localViewOrigin );
		R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, localViewOrigin );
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
		RB_GLES3_RenderShaderPassesForSurf( surf );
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
void RB_CreateSingleDrawInteractions( const drawSurf_t *surf, void ( *DrawInteraction )( const drawInteraction_t * ) ) {
	const idMaterial *surfaceShader = surf->material;
	const float *surfaceRegs = surf->shaderRegisters;
	const viewLight_t *vLight = backEnd.vLight;
	const idMaterial *lightShader = vLight->lightShader;
	const float *lightRegs = vLight->shaderRegisters;
	drawInteraction_t inter;

	if ( r_skipInteractions.GetBool() || surf->geo == NULL ) {
		return;
	}
	if ( !RB_GLES3_BindDrawVerts( surf->geo, true ) ) {
		return;
	}
	RB_GLES3_SetSurfaceSpace( surf );
	RB_GLES3_SetScissor( surf->scissorRect );
	if ( surfaceShader->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glEnable( GL_POLYGON_OFFSET_FILL );
		glPolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * surfaceShader->GetPolygonOffset() );
	}
	RB_GLES3_EnterDepthHack( surf->space );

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
	if ( gles3InteractionShadowVariant == GLES3_VAR_PROGRAM_A && space != gles3ShadowRowsSpace ) {
		RB_GLES3_SetSurfaceShadowRows( space );
		gles3ShadowRowsSpace = space;
	}
	return gles3InteractionShadowVariant;
}

static void RB_GLES3_SetInteractionShadows( const viewLight_t *vLight, bool localReceivers, bool mapped ) {
	gles3InteractionShadowVariant = mapped ? RB_GLES3_BindLightShadowMap( vLight, localReceivers ) : 0;
	gles3ShadowRowsSpace = NULL;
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
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_INTERACTION, ( alphaTest ? GLES3_VAR_ALPHA_TEST : 0 )
		| RB_GLES3_InteractionShadowVariant( din->surf->space ) | R_GLES3_NormalMapVariant( din->bumpImage ) );
	if ( program == NULL ) {
		return;
	}
	R_GLES3_SetParm( RP_LOCAL_LIGHT_ORIGIN, din->localLightOrigin.ToFloatPtr() );
	R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, din->localViewOrigin.ToFloatPtr() );
	R_GLES3_SetParm( RP_LIGHT_PROJECT_S, din->lightProjection[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_LIGHT_PROJECT_T, din->lightProjection[1].ToFloatPtr() );
	R_GLES3_SetParm( RP_LIGHT_PROJECT_Q, din->lightProjection[2].ToFloatPtr() );
	R_GLES3_SetParm( RP_LIGHT_FALLOFF_S, din->lightProjection[3].ToFloatPtr() );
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

static void RB_GLES3_CreateDrawInteractions( const viewLight_t *vLight, const drawSurf_t *surf ) {
	if ( surf == NULL ) {
		return;
	}
	// blend the lighting over what is there, only where the depth pass put the nearest surface
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | backEnd.depthFunc );
	for ( ; surf != NULL; surf = surf->nextOnLight ) {
		// the multi light interactions drew it with the light (gles3_LightBatch.cpp)
		if ( vLight != NULL && RB_GLES3_SurfaceDrawnByBatch( vLight, surf ) ) {
			continue;
		}
		RB_CreateSingleDrawInteractions( surf, RB_GLES3_DrawInteraction );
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
	RB_GLES3_SetScissor( surf->scissorRect );
	if ( !RB_GLES3_BindShadowVerts( tri ) ) {
		return;
	}

	int numIndexes;
	bool external = false;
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

	R_GLES3_UseProgram( program );
	// the faces the classic path rasterizes with CT_FRONT_SIDED and CT_BACK_SIDED, a mirror swapping them
	const GLenum frontSidedFace = backEnd.viewDef->isMirror ? GL_FRONT : GL_BACK;
	const GLenum backSidedFace = backEnd.viewDef->isMirror ? GL_BACK : GL_FRONT;
	GL_Cull( CT_TWO_SIDED );
	if ( !external ) {
		// Doom 3's patent-free workaround: preload the stencil with the volumes the near or far plane clips
		glStencilOpSeparate( frontSidedFace, GL_KEEP, tr.stencilDecr, tr.stencilDecr );
		glStencilOpSeparate( backSidedFace, GL_KEEP, tr.stencilIncr, tr.stencilIncr );
		RB_GLES3_DrawShadowElements( surf, numIndexes );
	}
	// then traditional depth pass stencil shadows
	glStencilOpSeparate( frontSidedFace, GL_KEEP, GL_KEEP, tr.stencilIncr );
	glStencilOpSeparate( backSidedFace, GL_KEEP, GL_KEEP, tr.stencilDecr );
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
	GL_State( GLS_DEPTHMASK | GLS_COLORMASK | GLS_ALPHAMASK | GLS_DEPTHFUNC_LESS );
	if ( r_shadowPolygonFactor.GetFloat() || r_shadowPolygonOffset.GetFloat() ) {
		glPolygonOffset( r_shadowPolygonFactor.GetFloat(), -r_shadowPolygonOffset.GetFloat() );
		glEnable( GL_POLYGON_OFFSET_FILL );
	}
	glStencilFunc( GL_ALWAYS, 1, 255 );
	backEnd.currentSpace = NULL;
	for ( const drawSurf_t *surf = drawSurfs; surf != NULL; surf = surf->nextOnLight ) {
		RB_GLES3_T_Shadow( surf, program );
	}
	GL_Cull( CT_FRONT_SIDED );
	if ( r_shadowPolygonFactor.GetFloat() || r_shadowPolygonOffset.GetFloat() ) {
		glDisable( GL_POLYGON_OFFSET_FILL );
	}
	glStencilFunc( GL_GEQUAL, 128, 255 );
	glStencilOp( GL_KEEP, GL_KEEP, GL_KEEP );
	backEnd.currentSpace = NULL;	// the light origin parm belongs to the shadow pass
}

void RB_GLES3_DrawInteractions( void ) {
	GL_SelectTexture( 0 );
	// the lights without stencil shadows, several at a time; what they leave is drawn one light at a time below
	RB_GLES3_DrawLightBatches();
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

		// the stencil to 128 inside the light's scissor where shadows will be drawn
		if ( ( globalVolumes || localVolumes ) && r_shadows.GetBool() ) {
			backEnd.currentScissor = vLight->scissorRect;
			if ( r_useScissor.GetBool() ) {
				glScissor( RB_TileOffsetX() + backEnd.viewDef->viewport.x1 + backEnd.currentScissor.x1,
					RB_TileOffsetY() + backEnd.viewDef->viewport.y1 + backEnd.currentScissor.y1,
					backEnd.currentScissor.x2 + 1 - backEnd.currentScissor.x1,
					backEnd.currentScissor.y2 + 1 - backEnd.currentScissor.y1 );
			}
			glClear( GL_STENCIL_BUFFER_BIT );
		} else {
			// no shadows: every pixel passes
			glStencilFunc( GL_ALWAYS, 128, 255 );
		}

		RB_GLES3_StencilShadowPass( globalVolumes );
		RB_GLES3_SetInteractionShadows( vLight, true, mapped );
		RB_GLES3_CreateDrawInteractions( vLight, vLight->localInteractions );
		RB_GLES3_StencilShadowPass( localVolumes );
		RB_GLES3_SetInteractionShadows( vLight, false, mapped );
		RB_GLES3_CreateDrawInteractions( vLight, vLight->globalInteractions );

		// translucent surfaces never get stencil shadowed, and are not in the depth buffer
		RB_GLES3_SetInteractionShadows( vLight, false, false );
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
	glDrawArrays( GL_TRIANGLES, 0, 3 );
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
	if ( surf->space != backEnd.currentSpace ) {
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
	for ( const drawSurf_t *surf = drawSurfs; surf != NULL; surf = surf->nextOnLight ) {
		RB_GLES3_T_BasicFog( surf, program );
	}
	for ( const drawSurf_t *surf = drawSurfs2; surf != NULL; surf = surf->nextOnLight ) {
		RB_GLES3_T_BasicFog( surf, program );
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
	if ( surf->space != backEnd.currentSpace ) {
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
		for ( const drawSurf_t *surf = drawSurfs; surf != NULL; surf = surf->nextOnLight ) {
			RB_GLES3_T_BlendLight( surf, program );
		}
		for ( const drawSurf_t *surf = drawSurfs2; surf != NULL; surf = surf->nextOnLight ) {
			RB_GLES3_T_BlendLight( surf, program );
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
