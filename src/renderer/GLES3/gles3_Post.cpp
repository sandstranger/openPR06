// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The main scene's post process: the GL module's scene effects
	(draw_common.cpp's RB_STD_Bloom and its programs in glprogs/) for a tile
	GPU, at the same point of the view: after the fog and the post fog
	stages, before the post process stages and the glow.

	Bloom and tone mapping (r_bloom, r_hdrToneMap, r_hdrDebugView):

	- the view's region of the frame is copied once (_currentRender, as a
	  post process stage takes it);
	- the bloom levels start at half the view's size (the GL module's first
	  level is the view's own size: two full screen blur passes and a full
	  screen extract on a phone) and halve down to r_bloomMipCount levels;
	  each level is extracted or reduced from the one above, then blurred
	  along each axis, every pass into a small target of the pool that it
	  overwrites whole (nothing loaded from memory);
	- one pass over the view adds the weighted levels to the scene and tone
	  maps the sum (bloom.fs): the frame's tiles are loaded once, for this
	  pass, and written once.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "../GLStateCache.h"
#include "../RenderTexture.h"

extern idCVar r_skipPostProcess;
extern idCVar r_bloom;
extern idCVar r_bloomThreshold;
extern idCVar r_bloomSoftKnee;
extern idCVar r_bloomIntensity;
extern idCVar r_bloomRadius;
extern idCVar r_bloomMipCount;
extern idCVar r_hdrToneMap;
extern idCVar r_hdrExposure;
extern idCVar r_hdrWhitePoint;
extern idCVar r_hdrLift;
extern idCVar r_hdrPostGamma;
extern idCVar r_hdrGain;
extern idCVar r_hdrVibrance;
extern idCVar r_hdrSaturation;
extern idCVar r_hdrContrast;
extern idCVar r_hdrHighlightDesaturation;
extern idCVar r_hdrGamutCompression;
extern idCVar r_hdrDebugView;

static const int GLES3_BLOOM_LEVELS = 5;
// draw_common.cpp's RB_BLOOM_BASE_WEIGHTS
static const float gles3BloomBaseWeights[GLES3_BLOOM_LEVELS] = { 0.34f, 0.24f, 0.17f, 0.14f, 0.11f };

struct gles3PostTarget_t {
	GLuint				fbo;
	GLuint				color;
	gles3TargetDesc_t	desc;
	int					width;
	int					height;
};

static gles3PostTarget_t	gles3BloomTargets[GLES3_BLOOM_LEVELS][2];
static int					gles3PostGeneration = -1;

static void RB_GLES3_PostCheckContext( void ) {
	if ( gles3PostGeneration != tr.glContextGeneration ) {
		memset( gles3BloomTargets, 0, sizeof( gles3BloomTargets ) );
		gles3PostGeneration = tr.glContextGeneration;
	}
}

// a colour target of the pool attached to its framebuffer, bound
static bool RB_GLES3_PostTarget( gles3PostTarget_t &target, int width, int height, const char *owner ) {
	if ( target.fbo == 0 ) {
		glGenFramebuffers( 1, &target.fbo );
	}
	const gles3TargetDesc_t color = { false, width, height, GL_RGBA8, 0, false, true };
	if ( target.color == 0 || memcmp( &color, &target.desc, sizeof( color ) ) != 0 ) {
		R_GLES3_ReleaseTarget( target.color, false );
		target.color = R_GLES3_AcquireTarget( color, owner );
		target.desc = color;
	}
	target.width = width;
	target.height = height;
	if ( target.color == 0 ) {
		return false;
	}
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, target.fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.color, 0 );
	return glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
}

// held for one frame's post process: the pool hands the same ones out again next frame, and frees them once the
// effects are off for r_gles3TargetAge frames
static void RB_GLES3_PostReleaseTargets( void ) {
	for ( int level = 0; level < GLES3_BLOOM_LEVELS; level++ ) {
		for ( int ping = 0; ping < 2; ping++ ) {
			R_GLES3_ReleaseTarget( gles3BloomTargets[level][ping].color, false );
			gles3BloomTargets[level][ping].color = 0;
		}
	}
}

// a pass that overwrites the whole bound target: nothing of it is loaded
static void RB_GLES3_PostBeginPass( const gles3PostTarget_t &target ) {
	static const GLenum color[1] = { GL_COLOR_ATTACHMENT0 };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, color );
	glViewport( 0, 0, target.width, target.height );
}

static void RB_GLES3_PostBindTexture( int unit, GLuint texture ) {
	GL_SelectTexture( unit );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, texture );
}

// the source over the whole bound target, its texture coordinates scaled
static void RB_GLES3_PostDraw( GLuint texture, float scaleS, float scaleT ) {
	RB_GLES3_PostBindTexture( 0, texture );
	R_GLES3_SetParm( RP_TEXMATRIX_S, scaleS, scaleT, 0.0f, 0.0f );
	RB_GLES3_DrawFullscreenTriangle();
}

static bool RB_GLES3_PostSceneView( const viewDef_t *view ) {
	if ( view == NULL || view->viewEntitys == NULL || ( view->renderFlags & RF_PORTAL_SKY ) != 0 ) {
		return false;
	}
	return !view->isSubview && view->superView == NULL && !view->isGlowView && !view->isEditor && !view->isXraySubview;
}

/*
====================
RB_GLES3_DrawBloomLevels

The view's bloom: r_bloomMipCount levels from half the view's size, each blurred. Fills the levels' textures and
weights; false when a target could not be made (the composite then adds none).
====================
*/
static bool RB_GLES3_DrawBloomLevels( const idImage *scene, int viewWidth, int viewHeight, float sceneS, float sceneT,
		GLuint levels[GLES3_BLOOM_LEVELS], float weights[GLES3_BLOOM_LEVELS] ) {
	gles3Program_t *extract = R_GLES3_Program( GLES3_PROG_POST_BLOOM_EXTRACT, 0 );
	gles3Program_t *downsample = R_GLES3_Program( GLES3_PROG_POST_DOWNSAMPLE, 0 );
	gles3Program_t *blur = R_GLES3_Program( GLES3_PROG_POST_BLUR, 0 );
	if ( extract == NULL || downsample == NULL || blur == NULL ) {
		return false;
	}
	const int count = idMath::ClampInt( 1, GLES3_BLOOM_LEVELS, r_bloomMipCount.GetInteger() );
	const float radius = Max( r_bloomRadius.GetFloat(), 0.1f );
	float weightSum = 0.0f;
	for ( int level = 0; level < count; level++ ) {
		weightSum += gles3BloomBaseWeights[level];
	}
	int width = viewWidth;
	int height = viewHeight;
	for ( int level = 0; level < count; level++ ) {
		const int sourceWidth = width;
		const int sourceHeight = height;
		width = Max( 1, ( width + 1 ) / 2 );
		height = Max( 1, ( height + 1 ) / 2 );
		gles3PostTarget_t &main = gles3BloomTargets[level][0];
		gles3PostTarget_t &ping = gles3BloomTargets[level][1];

		// the level: the scene's bright part, or the level above reduced
		if ( !RB_GLES3_PostTarget( main, width, height, "bloom level" ) ) {
			return false;
		}
		RB_GLES3_PostBeginPass( main );
		if ( level == 0 ) {
			R_GLES3_SetParm( RP_USER_0, 1.0f / scene->GetOpts().width, 1.0f / scene->GetOpts().height,
				r_bloomThreshold.GetFloat(), r_bloomSoftKnee.GetFloat() );
			R_GLES3_UseProgram( extract );
			GL_SelectTexture( 0 );
			const_cast<idImage *>( scene )->Bind();
			R_GLES3_SetParm( RP_TEXMATRIX_S, sceneS, sceneT, 0.0f, 0.0f );
			RB_GLES3_DrawFullscreenTriangle();
		} else {
			const gles3PostTarget_t &above = gles3BloomTargets[level - 1][0];
			const bool even = ( sourceWidth & 1 ) == 0 && ( sourceHeight & 1 ) == 0;
			R_GLES3_SetParm( RP_USER_0, 1.0f / above.width, 1.0f / above.height, even ? 1.0f : 0.0f, 0.0f );
			R_GLES3_UseProgram( downsample );
			RB_GLES3_PostDraw( above.color, 1.0f, 1.0f );
		}

		// blurred along x into the ping target, along y back
		const float levelRadius = radius * ( 1.0f + static_cast<float>( level + 1 ) * 0.65f );
		if ( !RB_GLES3_PostTarget( ping, width, height, "bloom blur" ) ) {
			return false;
		}
		RB_GLES3_PostBeginPass( ping );
		R_GLES3_SetParm( RP_USER_0, 1.0f / width, 0.0f, levelRadius, 0.0f );
		R_GLES3_UseProgram( blur );
		RB_GLES3_PostDraw( main.color, 1.0f, 1.0f );
		if ( !RB_GLES3_PostTarget( main, width, height, "bloom level" ) ) {
			return false;
		}
		RB_GLES3_PostBeginPass( main );
		R_GLES3_SetParm( RP_USER_0, 0.0f, 1.0f / height, levelRadius, 0.0f );
		R_GLES3_UseProgram( blur );
		RB_GLES3_PostDraw( ping.color, 1.0f, 1.0f );

		levels[level] = main.color;
		weights[level] = gles3BloomBaseWeights[level] / weightSum;
	}
	return true;
}

/*
====================
RB_GLES3_ScenePostProcess
====================
*/
void RB_GLES3_ScenePostProcess( void ) {
	if ( r_skipPostProcess.GetBool() ) {
		return;
	}
	const bool bloomRequested = r_bloom.GetBool() && r_bloomIntensity.GetFloat() > 0.0001f;
	const bool toneMap = r_hdrToneMap.GetBool();
	const int debugView = r_hdrDebugView.GetInteger();
	if ( !bloomRequested && !toneMap && debugView == 0 ) {
		return;
	}
	const viewDef_t *view = backEnd.viewDef;
	if ( !RB_GLES3_PostSceneView( view ) ) {
		return;
	}
	const int viewWidth = view->viewport.x2 - view->viewport.x1 + 1;
	const int viewHeight = view->viewport.y2 - view->viewport.y1 + 1;
	if ( viewWidth <= 0 || viewHeight <= 0 ) {
		return;
	}
	gles3Program_t *composite = R_GLES3_Program( GLES3_PROG_POST_COMPOSITE, 0 );
	if ( composite == NULL ) {
		return;
	}
	RB_GLES3_PostCheckContext();

	// the scene, once
	RB_GLES3_CaptureCurrentRender();
	idImage *scene = globalImages->currentRenderImage;
	if ( scene == NULL || scene->GetOpts().width <= 0 || scene->GetOpts().height <= 0 ) {
		return;
	}
	const float sceneS = static_cast<float>( viewWidth ) / scene->GetOpts().width;
	const float sceneT = static_cast<float>( viewHeight ) / scene->GetOpts().height;

	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );

	GLuint levels[GLES3_BLOOM_LEVELS] = {};
	float weights[GLES3_BLOOM_LEVELS] = {};
	bool bloom = bloomRequested && RB_GLES3_DrawBloomLevels( scene, viewWidth, viewHeight, sceneS, sceneT, levels, weights );
	if ( !bloom ) {
		memset( weights, 0, sizeof( weights ) );
	}

	// over the view
	if ( backEnd.renderTexture != NULL ) {
		backEnd.renderTexture->MakeCurrent();
	} else {
		idRenderTexture::BindNull();
	}
	glViewport( RB_TileOffsetX() + view->viewport.x1, RB_TileOffsetY() + view->viewport.y1, viewWidth, viewHeight );
	glScissor( RB_TileOffsetX() + view->viewport.x1 + view->scissor.x1, RB_TileOffsetY() + view->viewport.y1 + view->scissor.y1,
		view->scissor.x2 - view->scissor.x1 + 1, view->scissor.y2 - view->scissor.y1 + 1 );
	backEnd.currentScissor = view->scissor;
	glEnable( GL_SCISSOR_TEST );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	for ( int level = 0; level < GLES3_BLOOM_LEVELS; level++ ) {
		// a level the bloom did not make is read with no weight: any texture will do
		RB_GLES3_PostBindTexture( 1 + level, levels[level] != 0 ? levels[level] : levels[0] );
	}
	GL_SelectTexture( 0 );
	scene->Bind();
	R_GLES3_SetParm( RP_TEXMATRIX_S, sceneS, sceneT, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_USER_0, weights[0], weights[1], weights[2], weights[3] );
	R_GLES3_SetParm( RP_USER_1, weights[4], bloom ? r_bloomIntensity.GetFloat() : 0.0f, toneMap ? 1.0f : 0.0f,
		r_hdrExposure.GetFloat() );
	R_GLES3_SetParm( RP_USER_2, r_hdrWhitePoint.GetFloat(), r_hdrLift.GetFloat(), r_hdrPostGamma.GetFloat(), r_hdrGain.GetFloat() );
	R_GLES3_SetParm( RP_USER_3, r_hdrVibrance.GetFloat(), r_hdrSaturation.GetFloat(), r_hdrContrast.GetFloat(),
		r_hdrHighlightDesaturation.GetFloat() );
	R_GLES3_SetParm( RP_USER_4, r_hdrGamutCompression.GetFloat(), static_cast<float>( debugView ), sceneS, sceneT );
	R_GLES3_UseProgram( composite );
	RB_GLES3_DrawFullscreenTriangle();

	for ( int level = GLES3_BLOOM_LEVELS; level >= 1; level-- ) {
		RB_GLES3_PostBindTexture( level, 0 );
	}
	GL_SelectTexture( 0 );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
	RB_GLES3_PostReleaseTargets();
	RB_GLES3_InvalidateGeometryState();
	// the scene changed: a post process stage takes its own copy
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
}

#endif /* OPR06_GLES3 */
