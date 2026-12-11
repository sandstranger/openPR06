// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	Cel shading and the multiplayer player visibility effects, as the GL
	module draws them (CelShading.cpp's policy, draw_common.cpp's
	RB_STD_DrawPlayerVisibilityEffects and RB_STD_DrawCelOutlines):

	- r_celShading's bands: the stock interactions' CEL variant
	  (gles3_Programs.cpp's ladder), rp_celParams per surface;
	- after the material passes, before the fog: the player visibility
	  effects (bright skin, rim light, outline shells; a game sets them on its
	  entities, PREY's never does) and the cel outline shells of the model
	  entities and the view weapon, each kept off its own silhouette by a
	  stencil bit, on the view's own tiles.

	The world's cel edges are a screen pass after the bloom (gles3_Post.cpp).

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "../CelShading.h"

extern idCVar r_celShadingSpecular;
extern idCVar r_enhancedMaterials;
extern idCVar r_enhancedMaterialNormalScale;
extern idCVar r_enhancedMaterialSpecularBoost;
extern idCVar r_enhancedMaterialFresnel;
extern idCVar r_skipPlayerVisibilityEffects;
extern idCVar r_playerRimlightPower;
extern idCVar r_playerRimlightFloor;

static const GLuint GLES3_OUTLINE_STENCIL_BIT = 1;	// draw_common.cpp's RB_PLAYER_OUTLINE_STENCIL_BIT
static const float GLES3_PLAYER_OUTLINE_MIN_WIDTH = 0.5f;
static const float GLES3_PLAYER_OUTLINE_MAX_WIDTH = 6.0f;

/*
====================
RB_GLES3_SetCelParms

draw_arb2.cpp's RB_SetCelInteractionUniform: whether the surface's interaction takes the bands (the CEL variant),
rp_celParams set when it does.
====================
*/
bool RB_GLES3_SetCelParms( const drawSurf_t *surf ) {
	if ( surf == NULL || !R_CelShadingSurfaceActive( surf ) ) {
		return false;
	}
	R_GLES3_SetParm( RP_CEL_PARAMS, 1.0f, static_cast<float>( R_CelBandCount() ), r_celShadingSpecular.GetBool() ? 1.0f : 0.0f,
		R_CelBandSoftness() );
	return true;
}

/*
====================
RB_GLES3_EnhancedVariant

r_enhancedMaterials: draw_arb2.cpp's enhanced GLSL interaction shading of the stock materials (the normal's XY scale,
a gloss driven specular with its boost and fresnel), the stock interactions' ENHANCED variant.
====================
*/
int RB_GLES3_EnhancedVariant( void ) {
	if ( !r_enhancedMaterials.GetBool() ) {
		return 0;
	}
	R_GLES3_SetParm( RP_ENHANCED_PARAMS, idMath::ClampFloat( 0.5f, 2.0f, r_enhancedMaterialNormalScale.GetFloat() ),
		r_enhancedMaterialSpecularBoost.GetFloat(), r_enhancedMaterialFresnel.GetFloat(), 0.0f );
	return GLES3_VAR_ENHANCED;
}

/*
===============================================================================

	The outline shells and the player visibility passes

===============================================================================
*/

// the view's stencil clear value (the shadows' 128)
static GLint RB_GLES3_SafeStencilClear( void ) {
	return 1 << ( idMath::ClampInt( 1, 8, glConfig.stencilBits > 0 ? glConfig.stencilBits : 8 ) - 1 );
}

// draw_common.cpp's RB_PlayerVisibilityEffectsSurfaceAllowed
static bool RB_GLES3_VisibilitySurfaceAllowed( const drawSurf_t *surf ) {
	if ( surf == NULL || surf->space == NULL || surf->space->entityDef == NULL || surf->geo == NULL || surf->material == NULL ) {
		return false;
	}
	if ( ( surf->dsFlags & DSF_BSE_EFFECT ) != 0 || surf->geo->numIndexes <= 0 ) {
		return false;
	}
	if ( surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f ) {
		return false;
	}
	const idMaterial *shader = surf->material;
	if ( !shader->IsDrawn() || shader->Coverage() == MC_TRANSLUCENT ) {
		return false;
	}
	return !shader->IsPortalSky() && !shader->SuppressInSubview() && shader->GetSort() < SS_POST_PROCESS && !shader->HasGui();
}

static bool RB_GLES3_HasOutline( const renderEntity_t &parms ) {
	return parms.outlineColor[3] > 0.0f && parms.outlineWidth > 0.0f;
}

static bool RB_GLES3_OutlineSeeThrough( const renderEntity_t &parms ) {
	return ( parms.outlineFlags & ( REF_OUTLINE_NODEPTH | REF_OUTLINE_THROUGH_WORLD ) ) != 0;
}

// a surface's triangles in its own space, the weapon's depth hack with it; the scissor the view's or the surface's
static bool RB_GLES3_BeginShellSurface( const drawSurf_t *surf, bool surfaceScissor ) {
	if ( !RB_GLES3_BindDrawVerts( surf->geo, false ) ) {
		return false;
	}
	RB_GLES3_SetSurfaceSpace( surf );
	RB_GLES3_SetScissor( surfaceScissor ? surf->scissorRect : backEnd.viewDef->scissor );
	RB_GLES3_EnterDepthHack( surf->space );
	return true;
}

static void RB_GLES3_EndShellSurface( const drawSurf_t *surf ) {
	RB_GLES3_LeaveDepthHack( surf->space );
}

// the silhouette into the stencil bit: where the surface is the view's visible one (or everywhere it covers)
static void RB_GLES3_MaskSilhouette( const drawSurf_t *surf, bool seeThrough ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_COLOR, 0 );
	if ( program == NULL || !RB_GLES3_BeginShellSurface( surf, false ) ) {
		return;
	}
	GL_State( GLS_DEPTHMASK | GLS_COLORMASK | GLS_ALPHAMASK | ( seeThrough ? GLS_DEPTHFUNC_ALWAYS : GLS_DEPTHFUNC_EQUAL ) );
	GL_Cull( surf->material->GetCullType() );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( surf->geo );
	RB_GLES3_EndShellSurface( surf );
}

// the shell: the back faces pushed out along their screen normals by width pixels, blended in colour
static void RB_GLES3_DrawShell( const drawSurf_t *surf, const idVec4 &color, float width, bool ignoreDepth ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_OUTLINE, 0 );
	if ( program == NULL || !RB_GLES3_BeginShellSurface( surf, false ) ) {
		return;
	}
	const viewDef_t *view = backEnd.viewDef;
	const int viewWidth = Max( 1, view->viewport.x2 - view->viewport.x1 + 1 );
	const int viewHeight = Max( 1, view->viewport.y2 - view->viewport.y1 + 1 );
	GL_State( GLS_DEPTHMASK | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA
		| ( ignoreDepth ? GLS_DEPTHFUNC_ALWAYS : GLS_DEPTHFUNC_LESS ) );
	GL_Cull( CT_BACK_SIDED );
	R_GLES3_SetParm( RP_COLOR, color.ToFloatPtr() );
	R_GLES3_SetParm( RP_POST_0, width, 2.0f / viewWidth, 2.0f / viewHeight, 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( surf->geo );
	RB_GLES3_EndShellSurface( surf );
}

// the outline stencil bit cleared, the masks to draw into it
static void RB_GLES3_BeginSilhouetteMask( void ) {
	RB_GLES3_SetScissor( backEnd.viewDef->scissor );
	glEnable( GL_STENCIL_TEST );
	glStencilMask( GLES3_OUTLINE_STENCIL_BIT );
	glClearStencil( 0 );
	glClear( GL_STENCIL_BUFFER_BIT );
	glStencilFunc( GL_ALWAYS, GLES3_OUTLINE_STENCIL_BIT, GLES3_OUTLINE_STENCIL_BIT );
	glStencilOp( GL_KEEP, GL_KEEP, GL_REPLACE );
}

// the shells drawn only off the masked silhouettes
static void RB_GLES3_UseSilhouetteMask( void ) {
	glStencilFunc( GL_NOTEQUAL, GLES3_OUTLINE_STENCIL_BIT, GLES3_OUTLINE_STENCIL_BIT );
	glStencilOp( GL_KEEP, GL_KEEP, GL_KEEP );
}

static void RB_GLES3_EndShellPasses( void ) {
	glStencilMask( 0xff );
	glClearStencil( RB_GLES3_SafeStencilClear() );
	glEnable( GL_STENCIL_TEST );
	glStencilFunc( GL_ALWAYS, 128, 255 );
	glStencilOp( GL_KEEP, GL_KEEP, GL_KEEP );
	glDepthRangef( 0.0f, 1.0f );
	GL_Cull( CT_FRONT_SIDED );
	backEnd.currentSpace = NULL;
	backEnd.glState.forceGlState = true;
	RB_GLES3_InvalidateGeometryState();
	backEnd.currentRenderCopied = false;
}

/*
====================
RB_GLES3_DrawPlayerVisibilityEffects

draw_common.cpp's RB_STD_DrawPlayerVisibilityEffects: the bright skin (added flat colour), the rim light and the
outline shells (depth tested, then see through with the outline-only surfaces) of the entities a game marks.
====================
*/
static void RB_GLES3_DrawOutlineGroup( drawSurf_t **drawSurfs, int numDrawSurfs, bool seeThrough ) {
	int numOutlineOnly = 0;
	drawSurf_t **outlineOnly = NULL;
	if ( seeThrough && backEnd.viewDef->outlineDrawSurfs != NULL ) {
		outlineOnly = backEnd.viewDef->outlineDrawSurfs;
		numOutlineOnly = backEnd.viewDef->numOutlineDrawSurfs;
	}
	RB_GLES3_BeginSilhouetteMask();
	for ( int list = 0; list < 2; list++ ) {
		drawSurf_t **surfs = list == 0 ? drawSurfs : outlineOnly;
		const int count = list == 0 ? numDrawSurfs : numOutlineOnly;
		for ( int i = 0; i < count; i++ ) {
			const drawSurf_t *surf = surfs[i];
			if ( !RB_GLES3_VisibilitySurfaceAllowed( surf ) ) {
				continue;
			}
			const renderEntity_t &parms = surf->space->entityDef->parms;
			if ( !RB_GLES3_HasOutline( parms ) || ( !seeThrough && RB_GLES3_OutlineSeeThrough( parms ) ) ) {
				continue;
			}
			RB_GLES3_MaskSilhouette( surf, RB_GLES3_OutlineSeeThrough( parms ) );
		}
	}
	RB_GLES3_UseSilhouetteMask();
	for ( int list = 0; list < 2; list++ ) {
		drawSurf_t **surfs = list == 0 ? drawSurfs : outlineOnly;
		const int count = list == 0 ? numDrawSurfs : numOutlineOnly;
		for ( int i = 0; i < count; i++ ) {
			const drawSurf_t *surf = surfs[i];
			if ( !RB_GLES3_VisibilitySurfaceAllowed( surf ) ) {
				continue;
			}
			const renderEntity_t &parms = surf->space->entityDef->parms;
			if ( !RB_GLES3_HasOutline( parms ) || RB_GLES3_OutlineSeeThrough( parms ) != seeThrough
					|| surf->material->Coverage() == MC_TRANSLUCENT ) {
				continue;
			}
			RB_GLES3_DrawShell( surf, parms.outlineColor,
				idMath::ClampFloat( GLES3_PLAYER_OUTLINE_MIN_WIDTH, GLES3_PLAYER_OUTLINE_MAX_WIDTH, parms.outlineWidth ), seeThrough );
		}
	}
}

static void RB_GLES3_DrawPlayerVisibilityEffects( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	bool brightSkin = false;
	bool rimlight = false;
	bool outlineDepthTested = false;
	bool outlineSeeThrough = backEnd.viewDef->numOutlineDrawSurfs > 0 && backEnd.viewDef->outlineDrawSurfs != NULL;
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		const drawSurf_t *surf = drawSurfs[i];
		if ( !RB_GLES3_VisibilitySurfaceAllowed( surf ) ) {
			continue;
		}
		const renderEntity_t &parms = surf->space->entityDef->parms;
		brightSkin |= parms.brightSkinColor[3] > 0.0f;
		rimlight |= parms.rimlightColor[3] > 0.0f;
		if ( RB_GLES3_HasOutline( parms ) ) {
			if ( RB_GLES3_OutlineSeeThrough( parms ) ) {
				outlineSeeThrough = true;
			} else {
				outlineDepthTested = true;
			}
		}
	}
	if ( !brightSkin && !rimlight && !outlineDepthTested && !outlineSeeThrough ) {
		return;
	}
	glDisable( GL_STENCIL_TEST );
	backEnd.currentSpace = NULL;
	if ( brightSkin ) {
		gles3Program_t *program = R_GLES3_Program( GLES3_PROG_COLOR, 0 );
		for ( int i = 0; i < numDrawSurfs && program != NULL; i++ ) {
			const drawSurf_t *surf = drawSurfs[i];
			if ( !RB_GLES3_VisibilitySurfaceAllowed( surf ) || surf->space->entityDef->parms.brightSkinColor[3] <= 0.0f
					|| !RB_GLES3_BeginShellSurface( surf, true ) ) {
				continue;
			}
			idVec4 color = surf->space->entityDef->parms.brightSkinColor;
			color[0] *= color[3];
			color[1] *= color[3];
			color[2] *= color[3];
			GL_State( GLS_DEPTHMASK | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
			GL_Cull( surf->material->GetCullType() );
			R_GLES3_SetParm( RP_COLOR, color.ToFloatPtr() );
			R_GLES3_UseProgram( program );
			RB_GLES3_DrawElements( surf->geo );
			RB_GLES3_EndShellSurface( surf );
		}
	}
	if ( rimlight ) {
		gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_RIMLIGHT, 0 );
		const idVec3 &viewOrigin = backEnd.viewDef->renderView.vieworg;
		R_GLES3_SetParm( RP_POST_0, viewOrigin.x, viewOrigin.y, viewOrigin.z, 1.0f );
		R_GLES3_SetParm( RP_POST_1, idMath::ClampFloat( RB_PLAYER_RIMLIGHT_MIN_POWER, RB_PLAYER_RIMLIGHT_MAX_POWER, r_playerRimlightPower.GetFloat() ),
			1.0f, idMath::ClampFloat( RB_PLAYER_RIMLIGHT_MIN_FLOOR, RB_PLAYER_RIMLIGHT_MAX_FLOOR, r_playerRimlightFloor.GetFloat() ), 0.0f );
		for ( int i = 0; i < numDrawSurfs && program != NULL; i++ ) {
			const drawSurf_t *surf = drawSurfs[i];
			if ( !RB_GLES3_VisibilitySurfaceAllowed( surf ) || surf->space->entityDef->parms.rimlightColor[3] <= 0.0f
					|| !RB_GLES3_BeginShellSurface( surf, true ) ) {
				continue;
			}
			GL_State( GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
			GL_Cull( surf->material->GetCullType() );
			R_GLES3_SetParm( RP_COLOR, surf->space->entityDef->parms.rimlightColor.ToFloatPtr() );
			R_GLES3_UseProgram( program );
			RB_GLES3_DrawElements( surf->geo );
			RB_GLES3_EndShellSurface( surf );
		}
	}
	if ( outlineDepthTested ) {
		RB_GLES3_DrawOutlineGroup( drawSurfs, numDrawSurfs, false );
	}
	if ( outlineSeeThrough ) {
		RB_GLES3_DrawOutlineGroup( drawSurfs, numDrawSurfs, true );
	}
	RB_GLES3_EndShellPasses();
}

/*
====================
RB_GLES3_DrawCelOutlines

draw_common.cpp's RB_STD_DrawCelOutlines: the silhouette shells of the cel shaded model entities (and the view
weapon, its depth hack kept), off their own silhouettes.
====================
*/
static void RB_GLES3_DrawCelOutlines( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	if ( !R_CelOutlineEnabled() ) {
		return;
	}
	bool any = false;
	for ( int i = 0; i < numDrawSurfs && !any; i++ ) {
		any = R_CelOutlineSurfaceActive( drawSurfs[i] );
	}
	if ( !any ) {
		return;
	}
	backEnd.currentSpace = NULL;
	RB_GLES3_BeginSilhouetteMask();
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		if ( R_CelOutlineSurfaceActive( drawSurfs[i] ) ) {
			RB_GLES3_MaskSilhouette( drawSurfs[i], false );
		}
	}
	RB_GLES3_UseSilhouetteMask();
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		const drawSurf_t *surf = drawSurfs[i];
		if ( !R_CelOutlineSurfaceActive( surf ) || surf->material->Coverage() == MC_TRANSLUCENT ) {
			continue;
		}
		idVec4 color;
		R_CelOutlineColorForSurface( surf, color );
		if ( color.w <= 0.0f ) {
			continue;
		}
		RB_GLES3_DrawShell( surf, color, R_CelOutlineWidthForSurface( surf ), false );
	}
	RB_GLES3_EndShellPasses();
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: first cel outline pass drew\n" );
	}
}

/*
====================
RB_GLES3_DrawShellEffects

After the material passes, before the fog (the GL module's order): the player visibility effects, then the cel
outlines over every lighting contribution.
====================
*/
void RB_GLES3_DrawShellEffects( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	if ( backEnd.viewDef->viewEntitys == NULL || drawSurfs == NULL || numDrawSurfs <= 0 ) {
		return;
	}
	if ( !r_skipPlayerVisibilityEffects.GetBool() ) {
		RB_GLES3_DrawPlayerVisibilityEffects( drawSurfs, numDrawSurfs );
	}
	RB_GLES3_DrawCelOutlines( drawSurfs, numDrawSurfs );
}

#endif /* OPR06_GLES3 */
