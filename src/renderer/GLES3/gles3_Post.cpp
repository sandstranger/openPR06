// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The main scene's post process: the GL module's scene effects
	(draw_common.cpp's RB_STD_Bloom, RB_UpdateHDRAutoExposure and their
	programs in glprogs/) for a tile GPU, at the same point of the view: after
	the fog and the post fog stages, before the post process stages and the
	glow.

	The HDR scene (r_hdrSceneTarget): while an effect reads the scene's range
	(bloom, tone mapping, the HDR debug view), the main 3D view draws into an
	RGBA16F target of the frame's size and samples (gles3_Targets.cpp's scene
	target) and its region goes into the RGBA8 frame at the view's end.

	Bloom and tone mapping (r_bloom, r_hdrToneMap, r_hdrDebugView):

	- the view's region is copied once, in the scene's own format;
	- the bloom levels start at half the view's size (the GL module's first
	  level is the view's own: two full screen blur passes and a full screen
	  extract on a phone) and halve down to r_bloomMipCount levels; each level
	  is extracted or reduced from the one above, then blurred along each axis,
	  every pass into a small target of the pool that it overwrites whole
	  (nothing loaded from memory), RGBA16F with an HDR scene;
	- one pass over the view adds the weighted levels to the scene and tone
	  maps the sum (bloom.fs).

	Auto exposure (r_hdrAutoExposure, with tone mapping): the log luminance of
	the copy halved down to one R16F texel, read back through a ring of pixel
	pack buffers whose fences are only polled (a reading from a few frames
	ago, never a stall), and adapted as the GL module does.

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
extern idCVar r_hdrSceneTarget;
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
extern idCVar r_hdrAutoExposure;
extern idCVar r_hdrKeyValue;
extern idCVar r_hdrMinExposure;
extern idCVar r_hdrMaxExposure;
extern idCVar r_hdrAdaptUpSpeed;
extern idCVar r_hdrAdaptDownSpeed;

static const int GLES3_BLOOM_LEVELS = 5;
// draw_common.cpp's RB_BLOOM_BASE_WEIGHTS
static const float gles3BloomBaseWeights[GLES3_BLOOM_LEVELS] = { 0.34f, 0.24f, 0.17f, 0.14f, 0.11f };
static const int GLES3_LUMINANCE_LEVELS = 16;		// halvings down to one texel
static const int GLES3_LUMINANCE_READBACKS = 3;

struct gles3PostTarget_t {
	GLuint				fbo;
	GLuint				color;
	gles3TargetDesc_t	desc;
	int					width;
	int					height;
};

static gles3PostTarget_t	gles3SceneCopy;
static gles3PostTarget_t	gles3BloomTargets[GLES3_BLOOM_LEVELS][2];
static gles3PostTarget_t	gles3LuminanceTargets[GLES3_LUMINANCE_LEVELS];
static int					gles3PostGeneration = -1;

// auto exposure: the readback ring and the adaptation (draw_common.cpp's rbHDR*)
struct gles3ExposureReadback_t {
	GLuint		buffer;
	GLsync		fence;
};
static gles3ExposureReadback_t	gles3ExposureReadbacks[GLES3_LUMINANCE_READBACKS];
static int						gles3ExposureNext = 0;
static bool						gles3ExposureInitialized = false;
static float					gles3ExposureAdapted = 1.0f;
static float					gles3ExposureLastTime = 0.0f;
static float					gles3ExposureLastLuminance = 1.0f;

static void RB_GLES3_PostCheckContext( void ) {
	if ( gles3PostGeneration != tr.glContextGeneration ) {
		memset( &gles3SceneCopy, 0, sizeof( gles3SceneCopy ) );
		memset( gles3BloomTargets, 0, sizeof( gles3BloomTargets ) );
		memset( gles3LuminanceTargets, 0, sizeof( gles3LuminanceTargets ) );
		memset( gles3ExposureReadbacks, 0, sizeof( gles3ExposureReadbacks ) );
		gles3ExposureNext = 0;
		gles3PostGeneration = tr.glContextGeneration;
	}
}

// a colour target of the pool attached to its framebuffer, bound
static bool RB_GLES3_PostTarget( gles3PostTarget_t &target, int width, int height, GLenum format, const char *owner ) {
	if ( target.fbo == 0 ) {
		glGenFramebuffers( 1, &target.fbo );
	}
	const gles3TargetDesc_t color = { false, width, height, format, 0, false, true };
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

static void RB_GLES3_PostReleaseTarget( gles3PostTarget_t &target ) {
	R_GLES3_ReleaseTarget( target.color, false );
	target.color = 0;
}

// held for one frame's post process: the pool hands the same ones out again next frame, and frees them once the
// effects are off for r_gles3TargetAge frames
static void RB_GLES3_PostReleaseTargets( void ) {
	RB_GLES3_PostReleaseTarget( gles3SceneCopy );
	for ( int level = 0; level < GLES3_BLOOM_LEVELS; level++ ) {
		RB_GLES3_PostReleaseTarget( gles3BloomTargets[level][0] );
		RB_GLES3_PostReleaseTarget( gles3BloomTargets[level][1] );
	}
	for ( int level = 0; level < GLES3_LUMINANCE_LEVELS; level++ ) {
		RB_GLES3_PostReleaseTarget( gles3LuminanceTargets[level] );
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

static bool RB_GLES3_BloomRequested( void ) {
	return r_bloom.GetBool() && r_bloomIntensity.GetFloat() > 0.0001f;
}

static bool RB_GLES3_ToneMapRequested( void ) {
	return r_hdrToneMap.GetBool() || r_hdrDebugView.GetInteger() != 0;
}

bool RB_GLES3_SceneTargetWanted( void ) {
	return r_hdrSceneTarget.GetBool() && !r_skipPostProcess.GetBool() && ( RB_GLES3_BloomRequested() || RB_GLES3_ToneMapRequested() );
}

// the scene's view region, as the effects read it: a texture and the scale of its texture coordinates
struct gles3PostScene_t {
	GLuint		texture;	// a copy of the pool's, or 0 for _currentRender
	idImage *	image;		// _currentRender, when the frame could not be copied in its own format
	int			textureWidth;
	int			textureHeight;
	float		scaleS;
	float		scaleT;
	bool		hdr;
};

static void RB_GLES3_PostBindScene( const gles3PostScene_t &scene, int unit ) {
	if ( scene.texture != 0 ) {
		RB_GLES3_PostBindTexture( unit, scene.texture );
	} else {
		GL_SelectTexture( unit );
		scene.image->Bind();
	}
}

static bool RB_GLES3_PostCopyScene( const viewDef_t *view, int viewWidth, int viewHeight, gles3PostScene_t &scene ) {
	memset( &scene, 0, sizeof( scene ) );
	const GLenum format = RB_GLES3_FrameColorFormat();
	if ( format != 0 && RB_GLES3_PostTarget( gles3SceneCopy, viewWidth, viewHeight, format, "scene copy" )
			&& RB_GLES3_CopyFrameToTexture( gles3SceneCopy.color, RB_TileOffsetX() + view->viewport.x1,
				RB_TileOffsetY() + view->viewport.y1, viewWidth, viewHeight ) ) {
		scene.texture = gles3SceneCopy.color;
		scene.textureWidth = viewWidth;
		scene.textureHeight = viewHeight;
		scene.scaleS = scene.scaleT = 1.0f;
		scene.hdr = format == GL_RGBA16F;
		return true;
	}
	// a render texture of the game's: the stages' copy
	RB_GLES3_CaptureCurrentRender();
	scene.image = globalImages->currentRenderImage;
	if ( scene.image == NULL || scene.image->GetOpts().width <= 0 || scene.image->GetOpts().height <= 0 ) {
		return false;
	}
	scene.textureWidth = scene.image->GetOpts().width;
	scene.textureHeight = scene.image->GetOpts().height;
	scene.scaleS = static_cast<float>( viewWidth ) / scene.textureWidth;
	scene.scaleT = static_cast<float>( viewHeight ) / scene.textureHeight;
	return true;
}

/*
====================
RB_GLES3_DrawBloomLevels

The view's bloom: r_bloomMipCount levels from half the view's size, each blurred. Fills the levels' textures and
weights; false when a target could not be made (the composite then adds none).
====================
*/
static bool RB_GLES3_DrawBloomLevels( const gles3PostScene_t &scene, int viewWidth, int viewHeight,
		GLuint levels[GLES3_BLOOM_LEVELS], float weights[GLES3_BLOOM_LEVELS] ) {
	gles3Program_t *extract = R_GLES3_Program( GLES3_PROG_POST_BLOOM_EXTRACT, 0 );
	gles3Program_t *downsample = R_GLES3_Program( GLES3_PROG_POST_DOWNSAMPLE, 0 );
	gles3Program_t *blur = R_GLES3_Program( GLES3_PROG_POST_BLUR, 0 );
	if ( extract == NULL || downsample == NULL || blur == NULL ) {
		return false;
	}
	const GLenum format = scene.hdr ? GL_RGBA16F : GL_RGBA8;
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
		if ( !RB_GLES3_PostTarget( main, width, height, format, "bloom level" ) ) {
			return false;
		}
		RB_GLES3_PostBeginPass( main );
		if ( level == 0 ) {
			R_GLES3_SetParm( RP_USER_0, 1.0f / scene.textureWidth, 1.0f / scene.textureHeight,
				r_bloomThreshold.GetFloat(), r_bloomSoftKnee.GetFloat() );
			R_GLES3_UseProgram( extract );
			RB_GLES3_PostBindScene( scene, 0 );
			R_GLES3_SetParm( RP_TEXMATRIX_S, scene.scaleS, scene.scaleT, 0.0f, 0.0f );
			RB_GLES3_DrawFullscreenTriangle();
		} else {
			const gles3PostTarget_t &above = gles3BloomTargets[level - 1][0];
			const bool even = ( sourceWidth & 1 ) == 0 && ( sourceHeight & 1 ) == 0;
			R_GLES3_SetParm( RP_USER_0, 1.0f / above.width, 1.0f / above.height, even ? 1.0f : 0.0f, 0.0f );
			R_GLES3_UseProgram( downsample );
			RB_GLES3_PostDraw( above.color, 1.0f, 1.0f );
		}

		// blurred along x into the ping target, along y back (the GL module's radius of the level this one's size)
		const float levelRadius = radius * ( 1.0f + static_cast<float>( level + 1 ) * 0.65f );
		if ( !RB_GLES3_PostTarget( ping, width, height, format, "bloom blur" ) ) {
			return false;
		}
		RB_GLES3_PostBeginPass( ping );
		R_GLES3_SetParm( RP_USER_0, 1.0f / width, 0.0f, levelRadius, 0.0f );
		R_GLES3_UseProgram( blur );
		RB_GLES3_PostDraw( main.color, 1.0f, 1.0f );
		if ( !RB_GLES3_PostTarget( main, width, height, format, "bloom level" ) ) {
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
RB_GLES3_UpdateAutoExposure

draw_common.cpp's RB_UpdateHDRAutoExposure on the tile: the log luminance pyramid (R16F), its last texel into a
pixel pack buffer of the ring with a fence, the oldest finished reading mapped. Returns the adapted exposure.
====================
*/
static bool RB_GLES3_AutoExposureEnabled( void ) {
	return r_hdrAutoExposure.GetBool() && r_hdrToneMap.GetBool();
}

static float RB_GLES3_UpdateAutoExposure( const gles3PostScene_t &scene, int viewWidth, int viewHeight ) {
	if ( !RB_GLES3_AutoExposureEnabled() ) {
		gles3ExposureInitialized = false;
		return 1.0f;
	}
	gles3Program_t *colorPass = R_GLES3_Program( GLES3_PROG_POST_LUMINANCE, GLES3_VAR_PROGRAM_A );
	gles3Program_t *averagePass = R_GLES3_Program( GLES3_PROG_POST_LUMINANCE, 0 );
	if ( colorPass == NULL || averagePass == NULL ) {
		return gles3ExposureInitialized ? gles3ExposureAdapted : 1.0f;
	}

	// the pyramid
	int width = viewWidth;
	int height = viewHeight;
	const gles3PostTarget_t *source = NULL;
	int level = 0;
	for ( ; level < GLES3_LUMINANCE_LEVELS; level++ ) {
		width = Max( 1, ( width + 1 ) / 2 );
		height = Max( 1, ( height + 1 ) / 2 );
		gles3PostTarget_t &target = gles3LuminanceTargets[level];
		if ( !RB_GLES3_PostTarget( target, width, height, GL_R16F, "auto exposure" ) ) {
			return gles3ExposureInitialized ? gles3ExposureAdapted : 1.0f;
		}
		RB_GLES3_PostBeginPass( target );
		if ( source == NULL ) {
			R_GLES3_SetParm( RP_USER_0, 1.0f / scene.textureWidth, 1.0f / scene.textureHeight, 0.0f, 0.0f );
			R_GLES3_UseProgram( colorPass );
			RB_GLES3_PostBindScene( scene, 0 );
			R_GLES3_SetParm( RP_TEXMATRIX_S, scene.scaleS, scene.scaleT, 0.0f, 0.0f );
			RB_GLES3_DrawFullscreenTriangle();
		} else {
			R_GLES3_SetParm( RP_USER_0, 1.0f / source->width, 1.0f / source->height, 0.0f, 0.0f );
			R_GLES3_UseProgram( averagePass );
			RB_GLES3_PostDraw( source->color, 1.0f, 1.0f );
		}
		source = &target;
		if ( width == 1 && height == 1 ) {
			break;
		}
	}

	// the texel into the ring (the last level is still bound)
	gles3ExposureReadback_t &write = gles3ExposureReadbacks[gles3ExposureNext];
	if ( write.buffer == 0 ) {
		glGenBuffers( 1, &write.buffer );
		glBindBuffer( GL_PIXEL_PACK_BUFFER, write.buffer );
		glBufferData( GL_PIXEL_PACK_BUFFER, sizeof( float ) * 4, NULL, GL_STREAM_READ );
	} else {
		glBindBuffer( GL_PIXEL_PACK_BUFFER, write.buffer );
	}
	if ( write.fence == NULL ) {
		glReadPixels( 0, 0, 1, 1, GL_RGBA, GL_FLOAT, NULL );
		write.fence = glFenceSync( GL_SYNC_GPU_COMMANDS_COMPLETE, 0 );
		gles3ExposureNext = ( gles3ExposureNext + 1 ) % GLES3_LUMINANCE_READBACKS;
	}

	// the oldest reading that has finished
	bool haveSample = false;
	float averageLogLuminance = 0.0f;
	for ( int i = 1; i <= GLES3_LUMINANCE_READBACKS && !haveSample; i++ ) {
		gles3ExposureReadback_t &read = gles3ExposureReadbacks[( gles3ExposureNext + i - 1 ) % GLES3_LUMINANCE_READBACKS];
		if ( read.fence == NULL ) {
			continue;
		}
		const GLenum status = glClientWaitSync( read.fence, 0, 0 );
		if ( status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED ) {
			continue;
		}
		glDeleteSync( read.fence );
		read.fence = NULL;
		glBindBuffer( GL_PIXEL_PACK_BUFFER, read.buffer );
		const float *mapped = static_cast<const float *>( glMapBufferRange( GL_PIXEL_PACK_BUFFER, 0, sizeof( float ) * 4, GL_MAP_READ_BIT ) );
		if ( mapped != NULL ) {
			averageLogLuminance = mapped[0];
			haveSample = true;
			glUnmapBuffer( GL_PIXEL_PACK_BUFFER );
		}
	}
	glBindBuffer( GL_PIXEL_PACK_BUFFER, 0 );
	if ( !haveSample ) {
		return gles3ExposureInitialized ? gles3ExposureAdapted : 1.0f;
	}

	// the adaptation, as the GL module's
	if ( averageLogLuminance != averageLogLuminance ) {
		averageLogLuminance = 0.0f;
	}
	averageLogLuminance = idMath::ClampFloat( -16.0f, 16.0f, averageLogLuminance );
	const float averageLuminance = Max( idMath::Exp( averageLogLuminance ), 0.0001f );
	const float minExposure = Min( r_hdrMinExposure.GetFloat(), r_hdrMaxExposure.GetFloat() );
	const float maxExposure = Max( r_hdrMinExposure.GetFloat(), r_hdrMaxExposure.GetFloat() );
	const float targetExposure = idMath::ClampFloat( minExposure, maxExposure, r_hdrKeyValue.GetFloat() / averageLuminance );
	const float now = backEnd.viewDef->floatTime;
	if ( !gles3ExposureInitialized || now < gles3ExposureLastTime || now - gles3ExposureLastTime > 1.0f ) {
		gles3ExposureAdapted = targetExposure;
		gles3ExposureInitialized = true;
	} else {
		const float deltaSeconds = Max( 0.0f, now - gles3ExposureLastTime );
		const float speed = targetExposure > gles3ExposureAdapted ? r_hdrAdaptUpSpeed.GetFloat() : r_hdrAdaptDownSpeed.GetFloat();
		const float blend = idMath::ClampFloat( 0.0f, 1.0f, 1.0f - idMath::Exp( -speed * deltaSeconds ) );
		gles3ExposureAdapted += ( targetExposure - gles3ExposureAdapted ) * blend;
	}
	gles3ExposureLastTime = now;
	gles3ExposureLastLuminance = averageLuminance;
	return gles3ExposureAdapted;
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
	const bool bloomRequested = RB_GLES3_BloomRequested();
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
	gles3PostScene_t scene;
	if ( !RB_GLES3_PostCopyScene( view, viewWidth, viewHeight, scene ) ) {
		return;
	}

	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );

	const float exposure = r_hdrExposure.GetFloat() * RB_GLES3_UpdateAutoExposure( scene, viewWidth, viewHeight );
	GLuint levels[GLES3_BLOOM_LEVELS] = {};
	float weights[GLES3_BLOOM_LEVELS] = {};
	const bool bloom = bloomRequested && RB_GLES3_DrawBloomLevels( scene, viewWidth, viewHeight, levels, weights );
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
		// a level the bloom did not make is read with no weight: any texture will do, the scene's
		if ( levels[level] != 0 ) {
			RB_GLES3_PostBindTexture( 1 + level, levels[level] );
		} else {
			RB_GLES3_PostBindScene( scene, 1 + level );
		}
	}
	RB_GLES3_PostBindScene( scene, 0 );
	R_GLES3_SetParm( RP_TEXMATRIX_S, scene.scaleS, scene.scaleT, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_USER_0, weights[0], weights[1], weights[2], weights[3] );
	R_GLES3_SetParm( RP_USER_1, weights[4], bloom ? r_bloomIntensity.GetFloat() : 0.0f, toneMap ? 1.0f : 0.0f, exposure );
	R_GLES3_SetParm( RP_USER_2, r_hdrWhitePoint.GetFloat(), r_hdrLift.GetFloat(), r_hdrPostGamma.GetFloat(), r_hdrGain.GetFloat() );
	R_GLES3_SetParm( RP_USER_3, r_hdrVibrance.GetFloat(), r_hdrSaturation.GetFloat(), r_hdrContrast.GetFloat(),
		r_hdrHighlightDesaturation.GetFloat() );
	R_GLES3_SetParm( RP_USER_4, r_hdrGamutCompression.GetFloat(), static_cast<float>( debugView ), scene.scaleS, scene.scaleT );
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

/*
====================
R_GLES3_PrintHDRInfo

gfxInfo's line about the HDR path, as the GL module's RB_HDRPrintGfxInfo.
====================
*/
void R_GLES3_PrintHDRInfo( void ) {
	common->Printf( "GLES3 HDR: scene target=%d (%s) toneMap=%d auto=%d luminance=%.7f adapted=%.7f effective=%.7f\n",
		RB_GLES3_SceneTargetWanted() ? 1 : 0, RB_GLES3_SceneTargetActive() ? "drawing" : "idle", r_hdrToneMap.GetBool() ? 1 : 0,
		RB_GLES3_AutoExposureEnabled() ? 1 : 0, gles3ExposureLastLuminance, gles3ExposureAdapted,
		r_hdrExposure.GetFloat() * ( RB_GLES3_AutoExposureEnabled() ? gles3ExposureAdapted : 1.0f ) );
}

#endif /* OPR06_GLES3 */
