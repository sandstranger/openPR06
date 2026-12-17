// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	PREY's glow (retail RB_DrawGlowOverlay, draw_common.cpp's
	RB_STD_GlowOverlay): the view drawn again with only its glowStage stages
	over black (the depth fill keeps them behind what is in front), reduced to
	at most 256 x 256, blurred along each axis with retail's taps, and added
	over the view times r_glowStrength.

	On a tile GPU every step is a render pass of its own into a small target
	of the pool, each fully overwritten (nothing loaded from memory) and the
	glow view's depth never stored: the glow view is drawn at twice the glow
	image's size at most, not at the view's, and the horizontal blur reads it
	straight (its taps on the corners of 2 x 2 texels: the box filter of the
	reduction, without that pass), both axes in one pass (r_gles3GlowOnePass); two passes in all; the view itself is never copied out and back (the GL
	module draws the glow view into the frame, so it saves the frame first and
	puts it back after).

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "../GLStateCache.h"
#include "../RenderTexture.h"

extern idCVar r_glowStrength;
extern idCVar r_glowSteps;
extern idCVar r_glowAlpha;
extern idCVar r_glowAlphaChange;
extern idCVar r_skipGlowOverlay;
extern idCVar r_gles3GlowOnePass;

// retail's glow image is 256: a phone's budget halves it a side (the glow view is drawn at twice it, 256, a quarter of
// the fragments, then reduced and blurred at 128); the glow is soft, its blur hides the difference
static const int GLES3_GLOW_IMAGE_SIZE = 128;

enum {
	GLES3_GLOW_VIEW,		// the glow view, up to twice the glow image's size
	GLES3_GLOW_A,			// the glow image, and the result
	GLES3_GLOW_B,			// the horizontal blur
	GLES3_GLOW_TARGETS
};

static GLuint				gles3GlowFbo[GLES3_GLOW_TARGETS];
static GLuint				gles3GlowColor[GLES3_GLOW_TARGETS];
static gles3TargetDesc_t	gles3GlowColorDesc[GLES3_GLOW_TARGETS];
static GLuint				gles3GlowDepth = 0;
static gles3TargetDesc_t	gles3GlowDepthDesc;
static int					gles3GlowGeneration = -1;

static bool RB_GLES3_GlowEnabled( void ) {
	return backEnd.viewDef != NULL && !backEnd.viewDef->isSubview && !backEnd.viewDef->isEditor
		&& !backEnd.viewDef->isGlowView && backEnd.viewDef->viewEntitys != NULL
		&& !r_skipGlowOverlay.GetBool() && r_glowStrength.GetFloat() > 0.0f;
}

static bool RB_GLES3_ViewHasGlowStages( const viewDef_t *viewDef ) {
	for ( int i = 0; viewDef->drawSurfs != NULL && i < viewDef->numDrawSurfs; i++ ) {
		const drawSurf_t *surf = viewDef->drawSurfs[i];
		const idMaterial *material = surf != NULL ? surf->material : NULL;
		if ( material == NULL ) {
			continue;
		}
		for ( int stage = 0; stage < material->GetNumStages(); stage++ ) {
			if ( material->GetStage( stage )->glowStage ) {
				return true;
			}
		}
	}
	return false;
}

// the skybox portal view drawn under the view, if it belongs to this view
static const viewDef_t *RB_GLES3_GlowSkyboxSubview( const viewDef_t *viewDef ) {
	const viewDef_t *sky = viewDef->skyboxSubview;
	if ( sky == NULL || sky->superView != viewDef || sky->drawSurfs == NULL || sky->numDrawSurfs <= 0 ) {
		return NULL;
	}
	return sky;
}

// the index'th direct portal or mirror view drawn over the view (tr_subview.cpp's directSubviews), if it belongs to
// this view and draws into its viewport
static const viewDef_t *RB_GLES3_GlowDirectSubview( const viewDef_t *viewDef, int index ) {
	const viewDef_t *sub = viewDef->directSubviews[ index ];
	if ( sub == NULL || sub->superView != viewDef || sub->drawSurfs == NULL || sub->numDrawSurfs <= 0
			|| !sub->viewport.Equals( viewDef->viewport ) ) {
		return NULL;
	}
	return sub;
}

// subview levels the glow view follows: a sky seen through a portal is two
static const int GLES3_GLOW_SUBVIEW_DEPTH = 4;

// the view's skybox subview, then its direct subviews: child 0 is the sky
static const viewDef_t *RB_GLES3_GlowChildView( const viewDef_t *viewDef, int child ) {
	return child == 0 ? RB_GLES3_GlowSkyboxSubview( viewDef ) : RB_GLES3_GlowDirectSubview( viewDef, child - 1 );
}

// whether a subview drawn under the view in its glow view has glow stages
static bool RB_GLES3_GlowSubviewsHaveGlowStages( const viewDef_t *viewDef, int depth ) {
	if ( depth >= GLES3_GLOW_SUBVIEW_DEPTH ) {
		return false;
	}
	for ( int child = 0; child <= viewDef->numDirectSubviews; child++ ) {
		const viewDef_t *sub = RB_GLES3_GlowChildView( viewDef, child );
		if ( sub != NULL && ( RB_GLES3_ViewHasGlowStages( sub ) || RB_GLES3_GlowSubviewsHaveGlowStages( sub, depth + 1 ) ) ) {
			return true;
		}
	}
	return false;
}

// a rectangle of the view (its scissor's coordinates) on the glow view's target of width x height
static void RB_GLES3_GlowScissor( const idScreenRect &rect, const viewDef_t *view, int width, int height ) {
	const int viewWidth = Max( 1, view->viewport.x2 - view->viewport.x1 + 1 );
	const int viewHeight = Max( 1, view->viewport.y2 - view->viewport.y1 + 1 );
	const int x1 = Max( 0, static_cast<int>( rect.x1 ) ) * width / viewWidth;
	const int y1 = Max( 0, static_cast<int>( rect.y1 ) ) * height / viewHeight;
	const int x2 = Min( width, ( ( rect.x2 + 1 ) * width + viewWidth - 1 ) / viewWidth );
	const int y2 = Min( height, ( ( rect.y2 + 1 ) * height + viewHeight - 1 ) / viewHeight );
	glEnable( GL_SCISSOR_TEST );
	glScissor( x1, y1, Max( 0, x2 - x1 ), Max( 0, y2 - y1 ) );
}

/*
====================
RB_GLES3_GlowDrawSubviews

draw_common.cpp's RB_GlowDrawSubviews: retail renders every view's glow into one image before it draws any view,
subviews first (the skybox, then the direct portals and mirrors), and a view's depth fill paints its surfaces black
but keeps the colour behind its subview surfaces, so a portal's far side glows through the portal. Each subview is
drawn inside its own scissor, deepest first; one whose glow stages and subviews' have none is left out. The first
draw clears the target's colour.
====================
*/
static void RB_GLES3_GlowDrawSubviews( const viewDef_t *viewDef, const viewDef_t *mainView, const idScreenRect &scissor,
		int depth, int width, int height, bool &cleared ) {
	if ( depth >= GLES3_GLOW_SUBVIEW_DEPTH ) {
		return;
	}
	for ( int child = 0; child <= viewDef->numDirectSubviews; child++ ) {
		const viewDef_t *sub = RB_GLES3_GlowChildView( viewDef, child );
		if ( sub == NULL ) {
			continue;
		}
		idScreenRect subScissor = sub->scissor;
		subScissor.Intersect( scissor );
		if ( subScissor.IsEmpty() ) {
			continue;
		}
		const bool deeper = RB_GLES3_GlowSubviewsHaveGlowStages( sub, depth + 1 );
		if ( !deeper && !RB_GLES3_ViewHasGlowStages( sub ) ) {
			continue;
		}
		if ( deeper ) {
			RB_GLES3_GlowDrawSubviews( sub, mainView, subScissor, depth + 1, width, height, cleared );
		}
		viewDef_t subGlowView = *sub;
		subGlowView.isGlowView = true;
		backEnd.viewDef = &subGlowView;
		RB_GLES3_BeginOffscreenView( width, height, !cleared );
		cleared = true;
		RB_GLES3_GlowScissor( subScissor, mainView, width, height );
		RB_GLES3_FillDepthBuffer( (drawSurf_t **)sub->drawSurfs, sub->numDrawSurfs );
		glStencilFunc( GL_ALWAYS, 128, 255 );
		RB_GLES3_DrawShaderPasses( (drawSurf_t **)sub->drawSurfs, sub->numDrawSurfs, NULL );
	}
}

// a colour target of the pool attached to its framebuffer
static bool RB_GLES3_GlowTarget( int index, int width, int height, bool withDepth ) {
	if ( gles3GlowGeneration != tr.glContextGeneration ) {
		memset( gles3GlowFbo, 0, sizeof( gles3GlowFbo ) );
		memset( gles3GlowColor, 0, sizeof( gles3GlowColor ) );
		gles3GlowDepth = 0;
		gles3GlowGeneration = tr.glContextGeneration;
	}
	if ( gles3GlowFbo[index] == 0 ) {
		glGenFramebuffers( 1, &gles3GlowFbo[index] );
	}
	// held for this overlay only: the pool hands the same ones out again next frame, and frees them once the glow
	// is off for r_gles3TargetAge frames
	const gles3TargetDesc_t color = { false, width, height, GL_RGBA8, 0, false, true };
	if ( gles3GlowColor[index] == 0 || memcmp( &color, &gles3GlowColorDesc[index], sizeof( color ) ) != 0 ) {
		R_GLES3_ReleaseTarget( gles3GlowColor[index], false );
		gles3GlowColor[index] = R_GLES3_AcquireTarget( color, "glow" );
		gles3GlowColorDesc[index] = color;
	}
	if ( withDepth ) {
		const gles3TargetDesc_t depth = { true, width, height, GL_DEPTH24_STENCIL8, 0, false, false };
		if ( gles3GlowDepth == 0 || memcmp( &depth, &gles3GlowDepthDesc, sizeof( depth ) ) != 0 ) {
			R_GLES3_ReleaseTarget( gles3GlowDepth, true );
			gles3GlowDepth = R_GLES3_AcquireTarget( depth, "glow view depth stencil" );
			gles3GlowDepthDesc = depth;
		}
	}
	if ( gles3GlowColor[index] == 0 || ( withDepth && gles3GlowDepth == 0 ) ) {
		return false;
	}
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3GlowFbo[index] );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gles3GlowColor[index], 0 );
	glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, withDepth ? gles3GlowDepth : 0 );
	return glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
}

static void RB_GLES3_GlowReleaseTargets( void ) {
	for ( int i = 0; i < GLES3_GLOW_TARGETS; i++ ) {
		R_GLES3_ReleaseTarget( gles3GlowColor[i], false );
		gles3GlowColor[i] = 0;
	}
	R_GLES3_ReleaseTarget( gles3GlowDepth, true );
	gles3GlowDepth = 0;
}

// a pass that overwrites the whole bound glow target: nothing of it is loaded
static void RB_GLES3_GlowBeginPass( int width, int height ) {
	static const GLenum color[1] = { GL_COLOR_ATTACHMENT0 };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, color );
	glViewport( 0, 0, width, height );
}

static void RB_GLES3_GlowDrawTexture( GLuint texture ) {
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, texture );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	RB_GLES3_DrawFullscreenTriangle();
}

// the glow image the view's pass adds at its end (RB_GLES3_GlowPrepare's), held from the pool until then
static bool					gles3GlowReady = false;
static GLuint				gles3GlowResult = 0;
static const viewDef_t *	gles3GlowFor = NULL;

// back to the view's target, the state the view's passes expect
static void RB_GLES3_GlowBackToView( void ) {
	if ( backEnd.renderTexture != NULL ) {
		backEnd.renderTexture->MakeCurrent();
	} else {
		idRenderTexture::BindNull();
	}
}

/*
====================
RB_GLES3_GlowPrepare

The glow image, before the view's pass (gles3_Backend.cpp, after the shadow maps and the SSAO's targets): retail
draws every view's glow before it draws any view (RB_GlowDrawSubviews), and drawn at the end of the view the glow
view's passes ended the view's pass in the middle, the tile GPU writing the view's colour, depth and stencil out and
reading them back for the composite. The glow view reads no capture of this view (it never did: the copies the view's
own stages made were already there or not taken).
====================
*/
void RB_GLES3_GlowPrepare( void ) {
	// (a view without glow leaves the glow image of a view prepared ahead alone: RB_GLES3_PrepareViewGroup)
	if ( !RB_GLES3_GlowEnabled() ) {
		return;
	}
	if ( gles3GlowReady ) {
		// a view that never reached its composite
		RB_GLES3_GlowReleaseTargets();
		gles3GlowReady = false;
	}
	gles3GlowFor = NULL;
	const viewDef_t *view = backEnd.viewDef;
	const bool subviewsGlow = RB_GLES3_GlowSubviewsHaveGlowStages( view, 0 );
	if ( !RB_GLES3_ViewHasGlowStages( view ) && !subviewsGlow ) {
		return;
	}
	const int viewWidth = view->viewport.x2 - view->viewport.x1 + 1;
	const int viewHeight = view->viewport.y2 - view->viewport.y1 + 1;
	const int glowWidth = idMath::ClampInt( 1, GLES3_GLOW_IMAGE_SIZE, viewWidth );
	const int glowHeight = idMath::ClampInt( 1, GLES3_GLOW_IMAGE_SIZE, viewHeight );
	const int renderWidth = idMath::ClampInt( 1, GLES3_GLOW_IMAGE_SIZE * 2, viewWidth );
	const int renderHeight = idMath::ClampInt( 1, GLES3_GLOW_IMAGE_SIZE * 2, viewHeight );
	gles3Program_t *blur = R_GLES3_Program( GLES3_PROG_GLOW_BLUR, 0 );
	gles3Program_t *composite = R_GLES3_Program( GLES3_PROG_BLIT, GLES3_VAR_PROGRAM_A );
	if ( blur == NULL || composite == NULL ) {
		return;
	}

	// the glow view: black, the subviews' glow (the skybox's and the portals' and mirrors', as retail's glow image),
	// the view's depth fill, its glow stages
	if ( !RB_GLES3_GlowTarget( GLES3_GLOW_VIEW, renderWidth, renderHeight, true ) ) {
		RB_GLES3_GlowReleaseTargets();
		RB_GLES3_GlowBackToView();
		return;
	}
	const int savedDepthFunc = backEnd.depthFunc;
	viewDef_t glowView = *view;
	glowView.isGlowView = true;
	backEnd.depthFunc = GLS_DEPTHFUNC_EQUAL;
	backEnd.currentRenderCopied = true;		// no captures in the glow view
	backEnd.currentDepthCopied = true;
	RB_GLES3_InvalidateGeometryState();
	bool cleared = false;
	if ( subviewsGlow ) {
		RB_GLES3_GlowDrawSubviews( view, view, view->scissor, 0, renderWidth, renderHeight, cleared );
	}
	backEnd.viewDef = &glowView;
	// batched as the view's own passes (the depth fill, the stages' groups): the glow view drew the world and the
	// models one surface at a time, 39 of the default frame's 187 draws (stand, 2026-12-17)
	RB_GLES3_BeginOffscreenView( renderWidth, renderHeight, !cleared, true );
	RB_GLES3_FillDepthBuffer( (drawSurf_t **)view->drawSurfs, view->numDrawSurfs );
	glStencilFunc( GL_ALWAYS, 128, 255 );
	RB_GLES3_DrawShaderPasses( (drawSurf_t **)view->drawSurfs, view->numDrawSurfs, NULL );
	static const GLenum depthStencil[1] = { GL_DEPTH_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, depthStencil );
	RB_GLES3_EndOffscreenView();
	backEnd.viewDef = view;
	backEnd.depthFunc = savedDepthFunc;

	// screen passes
	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	// the horizontal blur reads the glow view itself: drawn at twice the glow image's size, every tap of the blur (at a
	// glow image texel's centre, a whole texel apart) falls on a corner of four of its texels, and the linear sample
	// there is the 2 x 2 box the reduction pass made (one pass less, its target never written)
	GLuint source = gles3GlowColor[GLES3_GLOW_VIEW];
	bool ok = true;
	// retail's taps are texels of its 256 image: one texel of the 128 one is two of them, so half the taps reach as far,
	// each with the pair's weight (a tap adds its colour times a squared: glow_blur's s * s.a), the alpha change
	// squared a tap
	const int retailSteps = idMath::ClampInt( 0, 256, r_glowSteps.GetInteger() );
	const int steps = retailSteps > 1 ? 1 + retailSteps / 2 : retailSteps;
	const float retailChange = idMath::ClampFloat( 0.0f, 8.0f, r_glowAlphaChange.GetFloat() );
	const float startAlpha = idMath::ClampFloat( 0.0f, 8.0f, r_glowAlpha.GetFloat() * idMath::Sqrt( 1.0f + retailChange * retailChange ) );
	const float alphaChange = idMath::ClampFloat( 0.0f, 8.0f, retailChange * retailChange );
	// both axes into A in one pass (r_gles3GlowOnePass: the shader takes each vertical tap's horizontal blur itself)
	gles3Program_t *blurBoth = r_gles3GlowOnePass.GetBool() ? R_GLES3_Program( GLES3_PROG_GLOW_BLUR, GLES3_VAR_PROGRAM_A ) : NULL;
	if ( blurBoth != NULL ) {
		ok = RB_GLES3_GlowTarget( GLES3_GLOW_A, glowWidth, glowHeight, false );
		if ( ok ) {
			RB_GLES3_GlowBeginPass( glowWidth, glowHeight );
			R_GLES3_SetParm( RP_USER_0, 1.0f / glowWidth, 1.0f / glowHeight, static_cast<float>( startAlpha > 0.0f ? steps : 0 ), startAlpha );
			R_GLES3_SetParm( RP_USER_1, alphaChange, 0.0f, 0.0f, 0.0f );
			R_GLES3_UseProgram( blurBoth );
			RB_GLES3_GlowDrawTexture( source );
			source = gles3GlowColor[GLES3_GLOW_A];
		}
	}
	// horizontal into B, vertical into A
	for ( int axis = 0; axis < 2 && ok && blurBoth == NULL; axis++ ) {
		const int target = axis == 0 ? GLES3_GLOW_B : GLES3_GLOW_A;
		ok = RB_GLES3_GlowTarget( target, glowWidth, glowHeight, false );
		if ( !ok ) {
			break;
		}
		RB_GLES3_GlowBeginPass( glowWidth, glowHeight );
		R_GLES3_SetParm( RP_USER_0, axis == 0 ? 1.0f / glowWidth : 0.0f, axis == 0 ? 0.0f : 1.0f / glowHeight,
			static_cast<float>( startAlpha > 0.0f ? steps : 0 ), startAlpha );
		R_GLES3_SetParm( RP_USER_1, alphaChange, 0.0f, 0.0f, 0.0f );
		R_GLES3_UseProgram( blur );
		RB_GLES3_GlowDrawTexture( source );
		source = gles3GlowColor[target];
	}
	if ( ok ) {
		gles3GlowReady = true;
		gles3GlowResult = source;
		gles3GlowFor = view;
	} else {
		RB_GLES3_GlowReleaseTargets();
	}

	// back to the view's target, before its pass begins
	RB_GLES3_GlowBackToView();
	glEnable( GL_SCISSOR_TEST );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
	RB_GLES3_InvalidateGeometryState();
	backEnd.currentScissor.Clear();
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
}

/*
====================
RB_GLES3_GlowOverlay

After the view's post process stages, before the HUD: the glow image RB_GLES3_GlowPrepare drew, added over the view.
====================
*/
void RB_GLES3_GlowOverlay( void ) {
	if ( !gles3GlowReady ) {
		return;
	}
	const viewDef_t *view = backEnd.viewDef;
	if ( gles3GlowFor != view ) {
		return;		// another view's (RB_GLES3_GlowPrepare gives it up)
	}
	gles3GlowReady = false;
	gles3GlowFor = NULL;
	gles3Program_t *composite = R_GLES3_Program( GLES3_PROG_BLIT, GLES3_VAR_PROGRAM_A );
	const int viewWidth = view->viewport.x2 - view->viewport.x1 + 1;
	const int viewHeight = view->viewport.y2 - view->viewport.y1 + 1;
	if ( composite != NULL && RB_GLES3_GlowEnabled() ) {
		RB_GLES3_GlowBackToView();
		glViewport( RB_TileOffsetX() + view->viewport.x1, RB_TileOffsetY() + view->viewport.y1, viewWidth, viewHeight );
		glScissor( RB_TileOffsetX() + view->viewport.x1 + view->scissor.x1, RB_TileOffsetY() + view->viewport.y1 + view->scissor.y1,
			view->scissor.x2 - view->scissor.x1 + 1, view->scissor.y2 - view->scissor.y1 + 1 );
		backEnd.currentScissor = view->scissor;
		glEnable( GL_SCISSOR_TEST );
		glDisable( GL_STENCIL_TEST );
		GL_Cull( CT_TWO_SIDED );
		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE );
		const float strength = r_glowStrength.GetFloat();
		R_GLES3_SetParm( RP_COLOR, strength, strength, strength, strength );
		R_GLES3_UseProgram( composite );
		RB_GLES3_GlowDrawTexture( gles3GlowResult );
		glEnable( GL_STENCIL_TEST );
		GL_Cull( CT_FRONT_SIDED );
	}
	RB_GLES3_GlowReleaseTargets();
	gles3GlowResult = 0;
	RB_GLES3_InvalidateGeometryState();
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
}

#endif /* OPR06_GLES3 */
