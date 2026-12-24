// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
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

	- the view's region is copied once, in the scene's own format; with the
	  composite alone and EXT_shader_framebuffer_fetch on a target without
	  samples, not at all: the bloom and the exposure read the scene's own
	  texture and the composite its pixel on the tile (RB_GLES3_PostSceneInPlace);
	- dual filtered for a phone (RB_GLES3_DrawBloomLevels): the bright part
	  straight into an eighth of the view's size, r_bloomMipCount - 1 levels each
	  half the one above, then back up, each the tent of the one below plus its
	  own weighted: 2 x levels - 1 passes at a sixty-fourth of the view or less,
	  each into a small target of the pool it overwrites whole (nothing loaded
	  from memory), R11F_G11F_B10F with an HDR scene;
	- one pass over the view adds the weighted levels to the scene and tone
	  maps the sum (bloom.fs).

	Auto exposure (r_hdrAutoExposure, with tone mapping): the log luminance of
	the copy quartered a side a pass down to one R16F texel, read back through a ring of pixel
	pack buffers whose fences are only polled (a reading from a few frames
	ago, never a stall), and adapted as the GL module does.

	Ambient occlusion (r_ssao, every r_ssaoMethod; draw_common.cpp's
	RB_CaptureSSAOWorldDepthImage, RB_DrawSSAOOcclusion and RB_STD_SSAO):

	- before the view's pass, in passes of their own as the shadow maps (the
	  view's pass then stays on its tiles): the world's depth (the GL
	  module's filter: no view weapon, depth hacked model, translucent,
	  sky, GUI or effect) into a DEPTH_COMPONENT16 texture of the occlusion's
	  size (a quarter of the view's a side with r_ssaoResolution's half, half
	  with its full; shared with the volumetric lighting when it asks the
	  same), the occlusion target (R8,
	  r_ssaoSamples samples a pixel) from it and its separable filter, which
	  weighs by that depth (as Doom 3 BFG's tile SSAO);
	- after the fog, the resolve over the view: a DST_COLOR, ZERO blend on
	  the view's own tiles, the fragment's depth the world's one unit nearer
	  and a LEQUAL test against the view's depth, which leaves what the view
	  drew in front of the world (the GL module's copy of the final depth and
	  its PixelIsForeground) untouched without a copy of the depth.

	The post chain: what reads the scene's colour (the depth of field, then
	the bloom and the tone mapping) copies the view once; each effect but the
	last writes a target of the view's size the next one reads, the last one
	the view.

	Depth of field (r_dof, the game's requests; draw_common.cpp's
	RB_STD_DepthOfField, DepthOfFieldCore.h's settings and block): the focus
	pass into one of two persistent 1x1 targets (the autofocus eases over
	frames), the prefilter, tile max, tile dilate, gather and postfilter
	passes into RGBA16F targets of the pool, the composite into the chain or
	over the view (its in-focus pixels discarded there).

	Motion blur (r_motionBlur*; draw_common.cpp's RB_STD_MotionBlur and
	RB_RenderMotionVectorBuffer, MotionBlurCore.h's history and shutter): the
	camera's reprojection from the view's depth, and with
	r_motionBlurObjectVectors the moving entities' own motion (rigid, posed
	through their previous positions, the view weapon held still) drawn into
	an RGBA16F target of the view's size first; the blur into the chain or
	over the view.

	CRT (r_crt*; draw_common.cpp's RB_ApplyCRTToBackBuffer): crt.fs in the
	frame target's present itself, its colour mapping after it, so it costs
	no copy of the frame.

	Temporal AA and the presentation tail (r_temporalAA*, r_rendererSSR,
	r_rendererSSGI; draw_common.cpp's RB_PresentBackendTemporalScene and
	RB_ResolveTemporalPresentation): at the scene target's end, the scene's
	depth copied out, the moving entities' vectors with the per pixel
	reactive channel, the resolve into one of two persistent RGBA16F
	histories of the view's size (or, temporal AA off, a target of the
	pool), then presented into the frame with contrast adaptive sharpening.
	A scene drawn below the view's size (r_screenFraction) is upscaled by
	the resolve itself.

	Volumetric lighting (r_rendererFroxelVolumetrics, r_volumetric*;
	draw_volumetric.cpp, VolumetricLighting.h's policy): the GL module
	marches each light while the view draws, switching to its target per
	light; here every march runs before the view's pass instead, as the
	shadow maps do, with the view's world depth (the SSAO's, drawn once a
	view) and every light's map in the frame atlases: the haze into one
	target, the light in fog volumes into another. The composites draw on
	the view's tiles: the haze before the fog (scene * transmittance +
	scattering), the fog's after it, both tested with the world's depth
	one unit nearer against the view's.

	The cel world outline (r_celShadingWorld*; draw_common.cpp's
	RB_CaptureCelWorldDepthImage and RB_STD_CelWorldOutline): the world's
	depth alone in a pass of its own before the view's, celoutline.fs over
	the view after the bloom, blended (no copy of the scene) and tested with
	the world's depth one unit nearer against the view's.

	SMAA (r_postAA 1-4; RenderSystem.cpp's ApplyScenePostAA, which the GL
	module draws through materials after a full window game view): the
	view draws into the scene target (RGBA8 when nothing reads its range),
	the edges and blend weights are found from its colour in targets of the
	pool, and the blend pass is what draws the view into the frame at the
	view's end, after its glow and every effect, before the HUD.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include <atomic>

#include "gles3_local.h"
#include "../GLStateCache.h"
#include "../RenderTexture.h"
#include "../DepthOfFieldCore.h"
#include "../MotionBlurCore.h"
#include "../ScenePackets.h"
#include "../TemporalPresentation.h"
#include "../CelShading.h"
#include "../VolumetricLighting.h"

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
extern idCVar r_ssao;
extern idCVar r_ssaoRadius;
extern idCVar r_ssaoBias;
extern idCVar r_ssaoIntensity;
extern idCVar r_ssaoPower;
extern idCVar r_ssaoMaxDistance;
extern idCVar r_ssaoSamples;
extern idCVar r_ssaoDebug;
extern idCVar r_motionBlur;
extern idCVar r_motionBlurStrength;
extern idCVar r_motionBlurMaxPixels;
extern idCVar r_motionBlurSamples;
extern idCVar r_motionBlurDebug;
extern idCVar r_motionBlurObjectVectors;
extern idCVar r_jitter;
extern idCVar r_crt;
extern idCVar r_crtAmount;
extern idCVar r_gles3LateWindow;
extern idCVar r_gles3WindowFrames;
extern idCVar r_gles3ExposurePasses;
extern idCVar r_crtScanlineStrength;
extern idCVar r_crtMaskStrength;
extern idCVar r_crtCurvature;
extern idCVar r_crtChromatic;
extern idCVar r_postAA;
extern idCVar r_celShadingWorldDebug;
extern idCVar r_underwater;
extern idCVar r_underwaterWarp;
extern idCVar r_underwaterBlur;
extern idCVar r_underwaterEdgeSoften;
extern idCVar r_underwaterCaustics;
extern idCVar r_underwaterBloom;
extern idCVar r_underwaterAberration;
extern idCVar r_underwaterParticles;
extern idCVar r_underwaterVisibility;

static const int GLES3_BLOOM_LEVELS = 5;
// draw_common.cpp's RB_BLOOM_BASE_WEIGHTS
static const float gles3BloomBaseWeights[GLES3_BLOOM_LEVELS] = { 0.34f, 0.24f, 0.17f, 0.14f, 0.11f };
static const int GLES3_LUMINANCE_LEVELS = 16;		// halvings down to one texel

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

// ambient occlusion, from before the view's pass to its resolve
static gles3PostTarget_t	gles3SSAODepth;			// the world's depth: color is the depth texture
static gles3PostTarget_t	gles3CelWorldDepth;		// the world alone, for the cel world outline
static const viewDef_t *	gles3WorldDepthView = NULL;	// the view gles3SSAODepth holds the world depth of
static int					gles3WorldDepthFrame = -1;
static const viewDef_t *	gles3CelWorldView = NULL;
static int					gles3CelWorldFrame = -1;
static gles3PostTarget_t	gles3SSAOOcclusion;
static gles3PostTarget_t	gles3SSAOFilter;
// the world depth at the occlusion's size (half the view's a side with r_ssaoResolution's half, as Doom 3 BFG's tile
// SSAO), one pass for the SSAO and the volumetric lighting when they ask the same size (RB_GLES3_EnsureWorldDepth)
static GLuint				gles3SSAODepthTexture = 0;	// the depth the occlusion, its filter and the resolve read
static float				gles3SSAODepthStep = 1.0f;	// view pixels per texel of that depth
static const viewDef_t *	gles3SSAOView = NULL;	// the view the occlusion target holds
static int					gles3SSAOFrame = -1;
static float				gles3SSAOHalfInfo[4];
static drawSurf_t **		gles3SSAOSurfs = NULL;	// the world's surfaces (heap, never freed)
static int					gles3SSAOSurfCapacity = 0;

// the post chain: the targets of the view's size effects write for the next one
static gles3PostTarget_t	gles3PostChain[2];

// depth of field: prefilter, tile max, dilated tiles, gather, postfilter; the focus targets persist across frames
enum { GLES3_DOF_PREFILTER, GLES3_DOF_TILES, GLES3_DOF_TILES_DILATED, GLES3_DOF_GATHER, GLES3_DOF_POSTFILTER, GLES3_DOF_TARGETS };
static gles3PostTarget_t			gles3DofTargets[GLES3_DOF_TARGETS];
static GLuint						gles3DofFocusTexture[2];
static GLuint						gles3DofFocusFbo[2];
static int							gles3DofFocusCurrent = 0;
static bool							gles3DofFocusValid = false;
static int							gles3DofFocusMsec = 0;
static const idRenderWorld *		gles3DofFocusWorld = NULL;
static int							gles3DofFocusRestart = -1;
static int							gles3DofFocusLastFrame = 0;	// backEnd.frameCount when the focus pass last ran

// motion blur: the previous main view and the entities' model matrices then (draw_common.cpp's rbMotionBlur*); plain
// data and heap arrays, nothing for exit() to destroy
struct gles3MotionViewState_t {
	const idRenderWorldLocal *	renderWorld;
	char						mapName[MAX_OSPATH];
	int							videoRestartCount;
	int							viewportWidth;
	int							viewportHeight;
	int							renderTime;
	float						fovX;
	float						fovY;
	idVec3						viewOrigin;
	idVec3						viewAxis[3];
	float						reconstructInfo[4];
	float						projectInfo[4];
	float						depthProjection[2];
	float						projectionMatrix[16];
	float						worldModelViewMatrix[16];
	float						neutralProjectOffset[2];
	bool						forceUpdate;
};
struct gles3MotionEntity_t {
	int		entityIndex;
	float	modelMatrix[16];
};
struct gles3MotionEntities_t {
	gles3MotionEntity_t *	entries;
	int						num;
	int						capacity;
};
static gles3MotionViewState_t		gles3MotionHistory;
static bool							gles3MotionHistoryValid = false;
static gles3MotionEntities_t		gles3MotionEntities[2];		// the previous frame's, the one being collected
static int							gles3MotionEntitiesCurrent = 0;
static motionBlurShutterState_t		gles3MotionShutter = { false, 0.0f };
static gles3PostTarget_t			gles3MotionVectors;
static gles3PostTarget_t			gles3SMAAEdges;
static gles3PostTarget_t			gles3TemporalSpatial;		// the resolve's output with temporal AA off

// temporal AA's history (draw_common.cpp's rbBackendTemporalHistory*): two RGBA16F textures of the view's size
struct gles3TemporalHistory_t {
	GLuint				texture[2];
	GLuint				fbo[2];
	int					width;
	int					height;
	int					readIndex;
	int					frame;
	int					contextGeneration;
	unsigned int		generation;
	unsigned long long	viewIdentity;
	bool				valid;
	int					lastFrame;			// backEnd.frameCount when the resolve last used it
};
static gles3TemporalHistory_t		gles3TemporalHistory = { { 0, 0 }, { 0, 0 }, 0, 0, 0, -1, -1, 0, 0, false, 0 };
static bool							gles3TemporalNeedsReprime = false;
static unsigned int					gles3TemporalRejectedGeneration = 0;
static gles3MotionEntities_t		gles3TemporalEntities[2];
static int							gles3TemporalEntitiesCurrent = 0;
static unsigned int					gles3TemporalEntitiesGeneration = 0;
static unsigned long long			gles3TemporalEntitiesViewIdentity = 0;
static int							gles3TemporalEntitiesFrame = -1;
static gles3PostTarget_t			gles3SMAAWeightsTarget;
static bool							gles3MotionVectorsValid = false;

// what the scene post process found for this frame's blur
struct gles3MotionFrame_t {
	gles3MotionViewState_t	current;
	gles3MotionViewState_t	previous;
	gles3MotionViewState_t	alignedPrevious;
	bool					cameraMovedEnough;
	bool					jitterAligned;
	bool					objectVectors;
};

// auto exposure (draw_common.cpp's rbHDR*) on the GPU alone: the luminance pyramid's last level eases the exposure
// from one of these 1x1 R16F targets into the other and the composite reads
// it in its vertex shader. No readback, no fence, no mapped buffer: the CPU never waits for nor polls the GPU for it.
// Held across frames like the depth of field focus (RB_GLES3_PostAgeHeldTargets)
static GLuint					gles3ExposureTexture[2];
static GLuint					gles3ExposureFbo[2];
static int						gles3ExposureCurrent = 0;
static bool						gles3ExposureValid = false;	// gles3ExposureTexture[gles3ExposureCurrent] holds an exposure
static bool						gles3ExposureBroken = false;	// the context renders into no RG32F target
static float					gles3ExposureLastTime = 0.0f;
static int						gles3ExposureLastFrame = 0;	// backEnd.frameCount when the adaptation last ran
static std::atomic<bool>		gles3ExposurePrintRequest( false );	// gfxInfo (the game's thread): read the values back once

static void RB_GLES3_PostCheckContext( void ) {
	if ( gles3PostGeneration != tr.glContextGeneration ) {
		memset( &gles3SceneCopy, 0, sizeof( gles3SceneCopy ) );
		memset( gles3BloomTargets, 0, sizeof( gles3BloomTargets ) );
		memset( gles3LuminanceTargets, 0, sizeof( gles3LuminanceTargets ) );
		memset( gles3ExposureTexture, 0, sizeof( gles3ExposureTexture ) );
		memset( gles3ExposureFbo, 0, sizeof( gles3ExposureFbo ) );
		gles3ExposureValid = false;
		gles3ExposureBroken = false;
		memset( &gles3SSAODepth, 0, sizeof( gles3SSAODepth ) );
		memset( &gles3SSAOOcclusion, 0, sizeof( gles3SSAOOcclusion ) );
		memset( &gles3SSAOFilter, 0, sizeof( gles3SSAOFilter ) );
		gles3SSAODepthTexture = 0;
		gles3SSAOView = NULL;
		memset( gles3PostChain, 0, sizeof( gles3PostChain ) );
		memset( gles3DofTargets, 0, sizeof( gles3DofTargets ) );
		memset( gles3DofFocusTexture, 0, sizeof( gles3DofFocusTexture ) );
		memset( gles3DofFocusFbo, 0, sizeof( gles3DofFocusFbo ) );
		gles3DofFocusValid = false;
		memset( &gles3MotionVectors, 0, sizeof( gles3MotionVectors ) );
		memset( &gles3SMAAEdges, 0, sizeof( gles3SMAAEdges ) );
		memset( &gles3TemporalSpatial, 0, sizeof( gles3TemporalSpatial ) );
		memset( &gles3SMAAWeightsTarget, 0, sizeof( gles3SMAAWeightsTarget ) );
		gles3MotionVectorsValid = false;
		memset( &gles3CelWorldDepth, 0, sizeof( gles3CelWorldDepth ) );
		gles3CelWorldView = NULL;
		gles3PostGeneration = tr.glContextGeneration;
	}
}

static bool RB_GLES3_PostSameDesc( const gles3TargetDesc_t &a, const gles3TargetDesc_t &b ) {
	return a.renderbuffer == b.renderbuffer && a.width == b.width && a.height == b.height
		&& a.internalFormat == b.internalFormat && a.samples == b.samples && a.msrtt == b.msrtt && a.linear == b.linear;
}

// a colour target of the pool attached to its framebuffer, bound
static bool RB_GLES3_PostTarget( gles3PostTarget_t &target, int width, int height, GLenum format, const char *owner ) {
	if ( target.fbo == 0 ) {
		glGenFramebuffers( 1, &target.fbo );
	}
	const gles3TargetDesc_t color = { false, width, height, format, 0, false, true };
	if ( target.color == 0 || !RB_GLES3_PostSameDesc( color, target.desc ) ) {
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
	RB_GLES3_PostReleaseTarget( gles3PostChain[0] );
	RB_GLES3_PostReleaseTarget( gles3PostChain[1] );
	for ( int i = 0; i < GLES3_DOF_TARGETS; i++ ) {
		RB_GLES3_PostReleaseTarget( gles3DofTargets[i] );
	}
	RB_GLES3_PostReleaseTarget( gles3MotionVectors );
	RB_GLES3_PostReleaseTarget( gles3TemporalSpatial );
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

// draw_common.cpp's RB_IsMainScenePostProcessView: the root 3D view of a loaded map
static bool RB_GLES3_PostSceneView( const viewDef_t *view ) {
	if ( view == NULL || view->viewEntitys == NULL || ( view->renderFlags & RF_PORTAL_SKY ) != 0 ) {
		return false;
	}
	if ( view->isSubview || view->superView != NULL || view->subviewSurface != NULL || view->renderView.viewID < 0 ) {
		return false;
	}
	// a GUI's renderDef preview: its own world, no map, over the menu
	if ( view->renderWorld != NULL && view->renderWorld->mapName.Length() == 0 ) {
		return false;
	}
	return !view->isGlowView && !view->isEditor && !view->isXraySubview;
}

static bool RB_GLES3_BloomRequested( void ) {
	return r_bloom.GetBool() && r_bloomIntensity.GetFloat() > 0.0001f;
}

static bool RB_GLES3_ToneMapRequested( void ) {
	return r_hdrToneMap.GetBool() || r_hdrDebugView.GetInteger() != 0;
}

// A standalone filmic pass needs only the current pixel. Keep it on the window's tile
// through framebuffer fetch instead of creating, storing and sampling a full-screen target.
static bool RB_GLES3_ToneMapCanUseWindowFetch( void ) {
	return r_hdrToneMap.GetBool()
		&& r_hdrDebugView.GetInteger() == 0
		&& !RB_GLES3_BloomRequested()
		&& !r_hdrAutoExposure.GetBool()
		&& r_gles3WindowFrames.GetBool()
		&& R_GLES3_FramebufferFetchMode() != 0;
}

// the scene's range read: the scene target in RGBA16F
bool RB_GLES3_SceneHDRWanted( void ) {
	return r_hdrSceneTarget.GetBool() && !r_skipPostProcess.GetBool() && ( RB_GLES3_BloomRequested() || RB_GLES3_ToneMapRequested() );
}

/*
====================
RB_GLES3_SMAAWanted

RenderSystem.cpp's ScenePostAAWanted for the back end: a full window game view, no render texture of the game's, no
independent view, no capture of another size, no temporal AA (it owns every frame it resolves).
====================
*/
bool RB_GLES3_SMAAWanted( const viewDef_t *view ) {
	const int mode = r_postAA.GetInteger();
	if ( mode < 1 || mode > 4 || r_skipPostProcess.GetBool() || !RB_GLES3_PostSceneView( view ) ) {
		return false;
	}
	if ( ( view->renderFlags & RF_INDEPENDENT_VIEW ) != 0 || backEnd.renderTexture != NULL || tr.vrFrame.active ) {
		return false;
	}
	if ( tr.tiledViewport[0] != 0 && ( tr.tiledViewport[0] != tr.tiledWindow[0] || tr.tiledViewport[1] != tr.tiledWindow[1] ) ) {
		return false;
	}
	if ( R_TemporalPresentation_TemporalAARequested() ) {
		return false;
	}
	return view->viewport.x1 <= 0 && view->viewport.y1 <= 0 && view->viewport.x2 >= glConfig.vidWidth - 1
		&& view->viewport.y2 >= glConfig.vidHeight - 1;
}

bool RB_GLES3_TemporalWanted( const viewDef_t *view );

bool RB_GLES3_SceneTargetWanted( void ) {
	return RB_GLES3_SceneHDRWanted() || RB_GLES3_SMAAWanted( backEnd.viewDef ) || RB_GLES3_TemporalWanted( backEnd.viewDef )
		|| RB_GLES3_ScaledSceneTargetWanted( backEnd.viewDef );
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
RB_GLES3_PostNeedsFrameTarget / RB_GLES3_PostViewNeedsFrameTarget

What of the post process needs the frame target (RB_GLES3_BeginFrame draws a frame without it straight into the
window): the HDR scene target (bloom, tone mapping), SMAA, temporal AA, motion blur and the CRT, as their settings ask;
depth of field as a view asks for it (the game's soft focus too), and screen space reflections and GI over the view
they are drawn for.
====================
*/
bool RB_GLES3_PostNeedsFrameTarget( void ) {
	if ( r_skipPostProcess.GetBool() ) {
		return false;
	}
	const int postAA = r_postAA.GetInteger();
	// Bloom and auto exposure read neighbouring pixels, and unsupported fetch paths
	// need a sampled scene. A tone-map-only composite can stay on the window's tile.
	const bool toneMapNeedsScene = RB_GLES3_ToneMapRequested() && !RB_GLES3_ToneMapCanUseWindowFetch();
	return RB_GLES3_BloomRequested() || toneMapNeedsScene || ( postAA >= 1 && postAA <= 4 ) || R_TemporalPresentation_TemporalAARequested()
		|| r_motionBlur.GetBool() || ( r_crt.GetBool() && r_crtAmount.GetFloat() > 0.001f );
}

// the effects of the settings that read the scene's depth (depth of field: RB_GLES3_PostViewNeedsFrameTarget)
bool RB_GLES3_PostDepthReadWanted( void ) {
	return !r_skipPostProcess.GetBool() && ( r_motionBlur.GetBool() || R_TemporalPresentation_TemporalAARequested()
		|| R_TemporalPresentation_ScreenSpaceEffectsRequested() );
}

/*
====================
RB_GLES3_PostReadDepthFrom / RB_GLES3_PostBindDepth

The scene's depth for the effects: the depth texture of the surface itself (named while it is read), or the copy of it in
_currentDepth.
====================
*/
static GLuint	gles3PostDepth = 0;

void RB_GLES3_PostReadDepthFrom( GLuint texture ) {
	gles3PostDepth = texture;
}

static void RB_GLES3_PostBindDepth( int unit ) {
	if ( gles3PostDepth != 0 ) {
		RB_GLES3_PostBindTexture( unit, gles3PostDepth );
		return;
	}
	GL_SelectTexture( unit );
	globalImages->currentDepthImage->Bind();
}

bool RB_GLES3_PostViewNeedsFrameTarget( const viewDef_t *view ) {
	if ( r_skipPostProcess.GetBool() || !RB_GLES3_PostSceneView( view ) ) {
		return false;
	}
	// screen space reflections and GI (r_rendererSSR, r_rendererSSGI): the temporal tail's resolve draws them from the
	// view's colour and depth (RB_GLES3_TemporalWanted), which a frame drawn straight into the window does not keep -
	// such a frame showed the view without either effect
	if ( R_TemporalPresentation_ScreenSpaceEffectsRequested() && !tr.vrFrame.active && R_GLES3_FloatFrameAvailable()
			&& view->viewport.x1 <= 0 && view->viewport.y1 <= 0 && view->viewport.x2 >= glConfig.vidWidth - 1
			&& view->viewport.y2 >= glConfig.vidHeight - 1 ) {
		return true;
	}
	depthOfFieldSettings_t settings;
	const int width = view->viewport.x2 - view->viewport.x1 + 1;
	const int height = view->viewport.y2 - view->viewport.y1 + 1;
	return width > 0 && height > 0 && R_DepthOfField_ResolveView( view, width, height, settings );
}

/*
====================
RB_GLES3_PostSceneInPlace

No-copy composite: framebuffer fetch reads the pixel being shaded. This works both on a
single-sample frame target and when the main scene was drawn directly into the window.
The latter is used for tone mapping alone, so the scene never leaves the tile.
====================
*/
static bool RB_GLES3_PostSceneInPlace( const viewDef_t *view, int viewWidth, int viewHeight, gles3PostScene_t &scene ) {
	memset( &scene, 0, sizeof( scene ) );
	if ( R_GLES3_FramebufferFetchMode() == 0 || view->viewport.x1 != 0 || view->viewport.y1 != 0
			|| RB_TileOffsetX() != 0 || RB_TileOffsetY() != 0 ) {
		return false;
	}
	int width = 0;
	int height = 0;
	const GLuint texture = RB_GLES3_FrameColorInPlace( width, height );
	if ( texture == 0 ) {
		// No frame target: only the direct-window path can provide the current pixel for fetch.
		if ( !RB_GLES3_WindowFrameActive() || backEnd.renderTexture != NULL ) {
			return false;
		}
		width = viewWidth;
		height = viewHeight;
	} else if ( width < viewWidth || height < viewHeight ) {
		return false;
	}
	RB_GLES3_ClearPendingSurface();
	scene.texture = texture; // zero for the direct-window framebuffer-fetch path
	scene.textureWidth = width;
	scene.textureHeight = height;
	scene.scaleS = static_cast<float>( viewWidth ) / static_cast<float>( width );
	scene.scaleT = static_cast<float>( viewHeight ) / static_cast<float>( height );
	scene.hdr = texture != 0 && RB_GLES3_FrameColorFormat() == GL_RGBA16F;
	if ( texture == 0 ) {
		static bool loggedWindowFetch = false;
		if ( !loggedWindowFetch ) {
			loggedWindowFetch = true;
			common->Printf( "GLES3: standalone tone mapping uses window framebuffer fetch; no scene copy or frame target\n" );
		}
	}
	return true;
}

// a bloom target; a packed float one the driver does not complete turns that format off for the context
static bool RB_GLES3_BloomTarget( gles3PostTarget_t &target, int width, int height, GLenum format, const char *owner ) {
	if ( RB_GLES3_PostTarget( target, width, height, format, owner ) ) {
		return true;
	}
	if ( format == GL_R11F_G11F_B10F ) {
		R_GLES3_RefusePackedFloatTarget();
		RB_GLES3_PostReleaseTarget( target );
	}
	return false;
}

/*
====================
RB_GLES3_DrawBloomLevels

The view's bloom, dual filtered for a phone (Bandwidth-Efficient Rendering, Bjørge 2015): the scene's bright part
straight into an eighth of the view's size (sixteen bilinear taps over each 8 x 8 block: every pixel of the scene read
once), r_bloomMipCount - 1 levels each half the one above (one downsample pass each; the quarter level the setting
counts first is not drawn, its weight is the eighth's), then back up the levels, each the tent of the one below plus
its own weighted (postBlur): 2 x levels - 1 passes, all at a sixty-fourth of the view or less. The GL module's chain
started at half the view's size and blurred every level along each axis (three passes a level). levels[0] holds the
bloom with every level in it, weights[0] its weight 1; false when a target could not be made (the composite then adds
none).
====================
*/
static bool RB_GLES3_DrawBloomLevels( const gles3PostScene_t &scene, int viewWidth, int viewHeight,
		GLuint levels[GLES3_BLOOM_LEVELS], float weights[GLES3_BLOOM_LEVELS] ) {
	gles3Program_t *extract = R_GLES3_Program( GLES3_PROG_POST_BLOOM_EXTRACT, 0 );
	gles3Program_t *downsample = R_GLES3_Program( GLES3_PROG_POST_DOWNSAMPLE, 0 );
	gles3Program_t *upsample = R_GLES3_Program( GLES3_PROG_POST_BLUR, 0 );
	if ( extract == NULL || downsample == NULL || upsample == NULL ) {
		return false;
	}
	// RGBA8, as the scene they come from (R_GLES3_EnsureFrameTarget)
	const GLenum format = GL_RGBA8;
	// a phone's budget: r_bloomMipCount's chain begins at a quarter of the view's size a side, here at an eighth. The
	// quarter level is not drawn and its weight goes to the eighth: the levels below are the sizes they were, the bloom
	// reaches as far, only its finest detail is the eighth's
	const int requested = idMath::ClampInt( 1, GLES3_BLOOM_LEVELS, r_bloomMipCount.GetInteger() );
	const int count = Max( 1, requested - 1 );
	const float radius = Max( r_bloomRadius.GetFloat(), 0.1f );
	float weightSum = 0.0f;
	for ( int level = 0; level < requested; level++ ) {
		weightSum += gles3BloomBaseWeights[level];
	}
	float levelWeights[GLES3_BLOOM_LEVELS] = {};
	for ( int level = 0; level < requested; level++ ) {
		levelWeights[ Max( 0, level - 1 ) ] += gles3BloomBaseWeights[level] / weightSum;
	}

	// down: the bright part at an eighth of the view's size, then each level half the one above
	int width = Max( 1, ( viewWidth + 7 ) / 8 );
	int height = Max( 1, ( viewHeight + 7 ) / 8 );
	for ( int level = 0; level < count; level++ ) {
		if ( level > 0 ) {
			width = Max( 1, ( width + 1 ) / 2 );
			height = Max( 1, ( height + 1 ) / 2 );
		}
		gles3PostTarget_t &main = gles3BloomTargets[level][0];
		if ( !RB_GLES3_BloomTarget( main, width, height, format, "bloom level" ) ) {
			return false;
		}
		RB_GLES3_PostBeginPass( main );
		if ( level == 0 ) {
			// the extract's 4 x 4 taps are 1 and 3 texels of the scene (rp_user0.xy) from the centre, each bilinear tap the
			// average of a 2 x 2 quad, the sixteen of them the 8 x 8 block; none past the view's region (rp_user1.xy: the
			// centre of its last texel)
			R_GLES3_SetParm( RP_USER_0, 1.0f / scene.textureWidth, 1.0f / scene.textureHeight,
				r_bloomThreshold.GetFloat(), r_bloomSoftKnee.GetFloat() );
			R_GLES3_SetParm( RP_USER_1, scene.scaleS - 0.5f / scene.textureWidth, scene.scaleT - 0.5f / scene.textureHeight, 0.0f, 0.0f );
			R_GLES3_UseProgram( extract );
			RB_GLES3_PostBindScene( scene, 0 );
			R_GLES3_SetParm( RP_TEXMATRIX_S, scene.scaleS, scene.scaleT, 0.0f, 0.0f );
			RB_GLES3_DrawFullscreenTriangle();
		} else {
			const gles3PostTarget_t &above = gles3BloomTargets[level - 1][0];
			const bool even = ( above.width & 1 ) == 0 && ( above.height & 1 ) == 0;
			R_GLES3_SetParm( RP_USER_0, 1.0f / above.width, 1.0f / above.height, even ? 1.0f : 0.0f, 0.0f );
			R_GLES3_UseProgram( downsample );
			RB_GLES3_PostDraw( above.color, 1.0f, 1.0f );
		}
	}

	// up: each level plus the tent of the one below, which already carries every level under it
	GLuint result = gles3BloomTargets[0][0].color;
	float resultWeight = levelWeights[0];
	if ( count > 1 ) {
		R_GLES3_UseProgram( upsample );
		for ( int level = count - 2; level >= 0; level-- ) {
			const bool deepest = level == count - 2;
			const gles3PostTarget_t &below = deepest ? gles3BloomTargets[level + 1][0] : gles3BloomTargets[level + 1][1];
			const gles3PostTarget_t &own = gles3BloomTargets[level][0];
			gles3PostTarget_t &sum = gles3BloomTargets[level][1];
			if ( !RB_GLES3_BloomTarget( sum, own.width, own.height, format, "bloom sum" ) ) {
				return false;
			}
			RB_GLES3_PostBeginPass( sum );
			RB_GLES3_PostBindTexture( 1, own.color );
			R_GLES3_SetParm( RP_USER_0, 1.0f / below.width, 1.0f / below.height, radius, deepest ? levelWeights[level + 1] : 1.0f );
			R_GLES3_SetParm( RP_USER_1, levelWeights[level], 0.0f, 0.0f, 0.0f );
			RB_GLES3_PostDraw( below.color, 1.0f, 1.0f );
		}
		RB_GLES3_PostBindTexture( 1, 0 );
		result = gles3BloomTargets[0][1].color;
		resultWeight = 1.0f;
	}
	levels[0] = result;
	weights[0] = resultWeight;
	return true;
}

/*
====================
RB_GLES3_UpdateAutoExposure

draw_common.cpp's RB_UpdateHDRAutoExposure on the tile, all of it on the GPU: the log luminance pyramid (R16F), and
its last level, the one texel, eases the exposure from the last frame's into the other of the two R16F targets
(postLuminance's PROGRAM_B). Returns the texture whose r is the adapted exposure, for the composite to read; 0: none,
the exposure is r_hdrExposure alone. Nothing is read back to the CPU: no fence to poll, no buffer to map, and the
exposure is this frame's luminance instead of one a frame or more old.
====================
*/
static bool RB_GLES3_AutoExposureEnabled( void ) {
	return r_hdrAutoExposure.GetBool() && r_hdrToneMap.GetBool();
}

// one of the two 1x1 exposure targets, bound, its texel overwritten: held from the pool while auto exposure runs, back
// to it once it is off for r_gles3TargetAge frames (RB_GLES3_PostAgeHeldTargets); its completeness checked once, when
// the texture is attached
static bool RB_GLES3_ExposureTarget( int index ) {
	if ( gles3ExposureFbo[index] == 0 ) {
		glGenFramebuffers( 1, &gles3ExposureFbo[index] );
	}
	if ( gles3ExposureTexture[index] == 0 ) {
		// R16F: the adaptation takes at least a half float's step a frame (postLuminance), so it never sticks short of
		// its target
		const gles3TargetDesc_t desc = { false, 1, 1, GL_R16F, 0, false, false };
		gles3ExposureTexture[index] = R_GLES3_AcquireTarget( desc, "auto exposure" );
		if ( gles3ExposureTexture[index] == 0 ) {
			return false;
		}
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3ExposureFbo[index] );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gles3ExposureTexture[index], 0 );
		if ( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
			common->Warning( "GLES3: no auto exposure: the context renders into no R16F target" );
			R_GLES3_ReleaseTarget( gles3ExposureTexture[index], false );
			gles3ExposureTexture[index] = 0;
			gles3ExposureBroken = true;
			return false;
		}
	} else {
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3ExposureFbo[index] );
	}
	gles3ExposureLastFrame = backEnd.frameCount;
	static const GLenum color[1] = { GL_COLOR_ATTACHMENT0 };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, color );
	glViewport( 0, 0, 1, 1 );
	return true;
}

static GLuint RB_GLES3_UpdateAutoExposure( const gles3PostScene_t &scene, int viewWidth, int viewHeight ) {
	if ( !RB_GLES3_AutoExposureEnabled() || gles3ExposureBroken ) {
		gles3ExposureValid = false;
		return 0;
	}
	const GLuint previous = gles3ExposureValid ? gles3ExposureTexture[gles3ExposureCurrent] : 0;

	// the pyramid, a quarter a side each level (4 x 4 texels into one): half the passes of halving, the first at a
	// sixteenth of the view's pixels. r_gles3ExposurePasses: 16 x 16 into one a level (8 x 8 bilinear quads, the same
	// average of the quads' log luminance), and once at most 16 x 16 are left their average one by one into the texel:
	// three passes at 720p instead of six. A phone's budget: the first level half that size a side, its taps twice as
	// far apart (rp_user0.z 2: each still the average of a 2 x 2 quad, every other quad a side of the scene read, a
	// quarter of its pixels for the log average). The levels' sizes first: the last one, the texel, is the adaptation's
	// pass
	const bool fewPasses = r_gles3ExposurePasses.GetBool();
	const int reduction = fewPasses ? 16 : 4;
	const float quads = fewPasses ? 8.0f : 0.0f;
	const float firstTapSpacing = 2.0f;
	int levelWidth[GLES3_LUMINANCE_LEVELS];
	int levelHeight[GLES3_LUMINANCE_LEVELS];
	int levels = 0;
	for ( int width = viewWidth, height = viewHeight; levels < GLES3_LUMINANCE_LEVELS; ) {
		const bool everyTexel = fewPasses && levels > 0 && width <= 16 && height <= 16;
		const int step = levels == 0 ? reduction * 2 : reduction;
		width = everyTexel ? 1 : Max( 1, ( width + step - 1 ) / step );
		height = everyTexel ? 1 : Max( 1, ( height + step - 1 ) / step );
		levelWidth[levels] = width;
		levelHeight[levels] = height;
		levels++;
		if ( width == 1 && height == 1 ) {
			break;
		}
	}

	// the adaptation's parms, as the GL module's: the target exposure as it is on the first frame and after a pause
	// past a second, else eased from the last frame's at the speed of its direction
	const float now = backEnd.viewDef->floatTime;
	const bool restart = previous == 0 || now < gles3ExposureLastTime || now - gles3ExposureLastTime > 1.0f;
	const float deltaSeconds = restart ? 0.0f : now - gles3ExposureLastTime;
	const float minExposure = Min( r_hdrMinExposure.GetFloat(), r_hdrMaxExposure.GetFloat() );
	const float maxExposure = Max( r_hdrMinExposure.GetFloat(), r_hdrMaxExposure.GetFloat() );
	const float easeUp = idMath::ClampFloat( 0.0f, 1.0f, 1.0f - idMath::Exp( -r_hdrAdaptUpSpeed.GetFloat() * deltaSeconds ) );
	const float easeDown = idMath::ClampFloat( 0.0f, 1.0f, 1.0f - idMath::Exp( -r_hdrAdaptDownSpeed.GetFloat() * deltaSeconds ) );

	const int next = gles3ExposureCurrent ^ 1;
	const gles3PostTarget_t *source = NULL;
	for ( int level = 0; level < levels; level++ ) {
		const bool last = level == levels - 1;
		const bool everyTexel = fewPasses && source != NULL && source->width <= 16 && source->height <= 16;
		gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_LUMINANCE,
			( source == NULL ? GLES3_VAR_PROGRAM_A : 0 ) | ( last ? GLES3_VAR_PROGRAM_B : 0 ) );
		if ( program == NULL ) {
			return previous;
		}
		gles3PostTarget_t &target = gles3LuminanceTargets[level];
		if ( last ) {
			if ( !RB_GLES3_ExposureTarget( next ) ) {
				return previous;
			}
			RB_GLES3_PostBindTexture( 1, previous );
			R_GLES3_SetParm( RP_USER_1, r_hdrKeyValue.GetFloat(), minExposure, maxExposure, easeUp );
			R_GLES3_SetParm( RP_USER_2, easeDown, restart ? 1.0f : 0.0f, 0.0f, 0.0f );
		} else {
			if ( !RB_GLES3_PostTarget( target, levelWidth[level], levelHeight[level], GL_R16F, "auto exposure" ) ) {
				return previous;
			}
			RB_GLES3_PostBeginPass( target );
		}
		R_GLES3_UseProgram( program );
		if ( source == NULL ) {
			R_GLES3_SetParm( RP_USER_0, 1.0f / scene.textureWidth, 1.0f / scene.textureHeight, firstTapSpacing, quads );
			RB_GLES3_PostBindScene( scene, 0 );
			R_GLES3_SetParm( RP_TEXMATRIX_S, scene.scaleS, scene.scaleT, 0.0f, 0.0f );
			RB_GLES3_DrawFullscreenTriangle();
		} else if ( everyTexel ) {
			// every texel of the level before, one by one
			R_GLES3_SetParm( RP_USER_0, static_cast<float>( source->width ), static_cast<float>( source->height ), 1.0f, -1.0f );
			RB_GLES3_PostDraw( source->color, 1.0f, 1.0f );
		} else {
			R_GLES3_SetParm( RP_USER_0, 1.0f / source->width, 1.0f / source->height, 1.0f, quads );
			RB_GLES3_PostDraw( source->color, 1.0f, 1.0f );
		}
		source = &target;
	}
	gles3ExposureCurrent = next;
	gles3ExposureValid = true;
	gles3ExposureLastTime = now;

	if ( gles3ExposurePrintRequest.exchange( false ) ) {
		// gfxInfo's values, once: the texel read back from the exposure target still bound (waits for the GPU, on
		// request only)
		float texel[4] = {};
		glReadPixels( 0, 0, 1, 1, GL_RGBA, GL_FLOAT, texel );
		common->Printf( "GLES3 HDR: adapted=%.7f effective=%.7f\n", texel[0], r_hdrExposure.GetFloat() * texel[0] );
	}
	return gles3ExposureTexture[next];
}

// the chain's target the scene is not read from
static gles3PostTarget_t &RB_GLES3_PostChainTarget( const gles3PostScene_t &scene ) {
	return scene.texture != 0 && scene.texture == gles3PostChain[0].color ? gles3PostChain[1] : gles3PostChain[0];
}

// what the next effect reads: the chain's target an effect wrote
static void RB_GLES3_PostSceneFrom( gles3PostScene_t &scene, const gles3PostTarget_t &target ) {
	scene.texture = target.color;
	scene.image = NULL;
	scene.textureWidth = target.width;
	scene.textureHeight = target.height;
	scene.scaleS = scene.scaleT = 1.0f;
}

static void RB_GLES3_BindViewTarget( void ) {
	if ( backEnd.renderTexture != NULL ) {
		backEnd.renderTexture->MakeCurrent();
	} else {
		idRenderTexture::BindNull();
	}
}

// the view's target, its viewport and scissor: an effect's last pass
static void RB_GLES3_PostBeginView( const viewDef_t *view, int viewWidth, int viewHeight ) {
	RB_GLES3_BindViewTarget();
	glViewport( RB_TileOffsetX() + view->viewport.x1, RB_TileOffsetY() + view->viewport.y1, viewWidth, viewHeight );
	glScissor( RB_TileOffsetX() + view->viewport.x1 + view->scissor.x1, RB_TileOffsetY() + view->viewport.y1 + view->scissor.y1,
		view->scissor.x2 - view->scissor.x1 + 1, view->scissor.y2 - view->scissor.y1 + 1 );
	backEnd.currentScissor = view->scissor;
	glEnable( GL_SCISSOR_TEST );
}

/*
====================
RB_GLES3_PostBeginOutput

The last pass of the chain. Over a view that is the whole surface nothing is copied or loaded: the window where the view
ends with it (RB_GLES3_MoveFrameToWindow), else the surface with a fresh colour where the effect reads the old one.
====================
*/
struct gles3PostOutput_t {
	bool	whole;			// the effect writes every pixel of the surface, the scene is its own colour texture
	bool	ownsFrame;		// not whole, but a scaled main view whose upscale covers the frame: the effect writes every
							// pixel of its corner and the frame outside it is read by nothing (RB_GLES3_ScaledViewOwnsFrame)
	bool	toWindow;
	bool	toCurrentRender;	// post process stages follow that begin with a copy of the view: the effect draws the copy, the surface takes it
	bool	currentRenderDrawn;
	bool	depthRead;		// the effect may read the surface's own depth texture
	bool	depthFree;		// nothing after the chain reads the surface's depth or stencil (RB_GLES3_DiscardFrameDepth)
	GLuint	sceneColor;
	GLuint	replaced;		// the colour the surface had, for the pool after the draw
	GLuint	replacedDepth;	// and its depth, where the surface went on in a fresh one (RB_GLES3_FrameFreshColorDepth)
};
static gles3PostOutput_t	gles3PostOutput;

static void RB_GLES3_PostBeginOutput( const viewDef_t *view, int viewWidth, int viewHeight, gles3PostScene_t &scene ) {
	gles3PostOutput_t &output = gles3PostOutput;
	if ( output.toCurrentRender ) {
		if ( RB_GLES3_BeginCurrentRenderTarget( viewWidth, viewHeight ) ) {
			output.currentRenderDrawn = true;
			return;
		}
		output.toCurrentRender = false;
		if ( output.depthRead ) {
			// back over the surface, whose depth the effect reads: the copy of it
			RB_GLES3_PostReadDepthFrom( 0 );
			RB_GLES3_CaptureCurrentDepth();
			output.depthRead = false;
		}
	}
	// (a scaled view's corner like a whole surface: its scene is a copy, the fresh colour reads nothing of the old)
	const bool fresh = output.whole || output.ownsFrame;
	if ( output.toWindow ) {
		RB_GLES3_MoveFrameToWindow( output.depthRead );
	} else if ( fresh && !output.depthFree && RB_GLES3_FrameFreshColorDepth( output.replaced, output.replacedDepth, output.ownsFrame ) ) {
		// the depth that what follows tests drawn into a fresh one, not loaded (the chain read the old textures)
	} else if ( fresh && !RB_GLES3_FrameFreshColor( output.replaced, scene.texture == output.sceneColor ) ) {
		// no second colour texture: the copy
		if ( output.whole && scene.texture == output.sceneColor ) {
			( void )RB_GLES3_PostCopyScene( view, viewWidth, viewHeight, scene );
		}
	} else if ( fresh && output.depthFree ) {
		// a fresh colour, and nothing after the composite tests depth: the pass loads none (its draws test ALWAYS)
		RB_GLES3_DiscardFrameDepth();
	}
	RB_GLES3_PostBeginView( view, viewWidth, viewHeight );
}

/*
===============================================================================

	Depth of field

===============================================================================
*/

static void RB_GLES3_ForgetDepthOfFieldFocus( void ) {
	gles3DofFocusValid = false;
	gles3DofFocusMsec = 0;
}

/*
====================
RB_DepthOfFieldAvailable

Asked from the game's thread (idRenderSystemLocal::SetViewDepthOfField, the weapon wheel keeps its own soft focus
when false): no GL, what the render thread found about float targets.
====================
*/
bool RB_DepthOfFieldAvailable( void ) {
	return !r_skipPostProcess.GetBool() && R_GLES3_FloatFrameKnownAvailable();
}

static bool RB_GLES3_DepthOfFieldWanted( const viewDef_t *view, int viewWidth, int viewHeight, depthOfFieldSettings_t &settings ) {
	if ( !R_DepthOfField_ResolveView( view, viewWidth, viewHeight, settings ) ) {
		RB_GLES3_ForgetDepthOfFieldFocus();
		return false;
	}
	if ( !R_GLES3_FloatFrameAvailable() ) {
		static bool warned = false;
		if ( !warned ) {
			warned = true;
			common->Printf( "GLES3: no depth of field: the context renders into no RGBA16F target\n" );
		}
		return false;
	}
	return true;
}

// one of the two 1x1 focus targets, bound: held from the pool while depth of field runs (the focus eases from the
// last frame's), back to it once the pass is off for r_gles3TargetAge frames (RB_GLES3_PostAgeHeldTargets)
static bool RB_GLES3_DofFocusTarget( int index ) {
	if ( gles3DofFocusFbo[index] == 0 ) {
		glGenFramebuffers( 1, &gles3DofFocusFbo[index] );
	}
	if ( gles3DofFocusTexture[index] == 0 ) {
		// FocusPass writes the log2 focus distance in .r, every reader takes .r alone (FocusDistance, the history)
		const gles3TargetDesc_t desc = { false, 1, 1, GL_R16F, 0, false, false };
		gles3DofFocusTexture[index] = R_GLES3_AcquireTarget( desc, "depth of field focus" );
		if ( gles3DofFocusTexture[index] == 0 ) {
			return false;
		}
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3DofFocusFbo[index] );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gles3DofFocusTexture[index], 0 );
	}
	gles3DofFocusLastFrame = backEnd.frameCount;
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3DofFocusFbo[index] );
	glViewport( 0, 0, 1, 1 );
	return glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
}

// dof.fs' block for a pass (DepthOfFieldCore_FillBlock), the depth image the view's size
static void RB_GLES3_DofBlock( const viewDef_t *view, const depthOfFieldSettings_t &settings, depthOfFieldPass_t pass,
		int viewWidth, int viewHeight, const gles3PostScene_t &scene, float focusBlend, bool focusHistory, bool toView ) {
	depthOfFieldBlock_t block;
	const float depthProjection[2] = { view->projectionMatrix[10], view->projectionMatrix[14] };
	const float sceneUVScale[2] = { scene.scaleS, scene.scaleT };
	const float depthUVScale[2] = { 1.0f, 1.0f };
	DepthOfFieldCore_FillBlock( block, settings, pass, viewWidth, viewHeight, depthProjection, sceneUVScale, depthUVScale,
		focusBlend, focusHistory );
	for ( int i = 0; i < DOF_BLOCK_VECTORS; i++ ) {
		R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_POST_0 + i ), block.v[i] );
	}
	R_GLES3_SetParm( RP_POST_10, toView ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
}

static void RB_GLES3_DofBindDepth( void ) {
	RB_GLES3_PostBindDepth( 1 );
}

/*
====================
RB_GLES3_DrawDepthOfField

The scene's depth of field into the chain (the scene then reads it) or, last, over the view. False: nothing drawn.
====================
*/
static bool RB_GLES3_DrawDepthOfField( const viewDef_t *view, int viewWidth, int viewHeight, const depthOfFieldSettings_t &settings,
		gles3PostScene_t &scene, bool toView ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_DOF, 0 );
	if ( program == NULL || !backEnd.currentDepthCopied || globalImages->currentDepthImage == NULL ) {
		return false;
	}
	if ( gles3DofFocusWorld != view->renderWorld || gles3DofFocusRestart != tr.videoRestartCount ) {
		RB_GLES3_ForgetDepthOfFieldFocus();
		gles3DofFocusWorld = view->renderWorld;
		gles3DofFocusRestart = tr.videoRestartCount;
	}

	// the autofocus: the next focus target from the current one
	GLuint focus = 0;
	if ( settings.autoFocus ) {
		const float elapsed = R_DepthOfField_FocusElapsed( gles3DofFocusMsec );
		const float blend = DepthOfFieldCore_FocusBlend( R_DepthOfField_FocusSpeed(), elapsed );
		const int next = gles3DofFocusCurrent ^ 1;
		if ( RB_GLES3_DofFocusTarget( next ) ) {
			RB_GLES3_DofBindDepth();
			RB_GLES3_PostBindTexture( 2, gles3DofFocusValid ? gles3DofFocusTexture[gles3DofFocusCurrent] : 0 );
			RB_GLES3_DofBlock( view, settings, DOF_PASS_FOCUS, viewWidth, viewHeight, scene, blend, gles3DofFocusValid, false );
			R_GLES3_UseProgram( program );
			RB_GLES3_DrawFullscreenTriangle();
			gles3DofFocusCurrent = next;
			gles3DofFocusValid = true;
			focus = gles3DofFocusTexture[next];
		}
	} else {
		RB_GLES3_ForgetDepthOfFieldFocus();
	}

	struct dofPass_t {
		int					target;		// GLES3_DOF_*
		depthOfFieldPass_t	pass;
		bool				tiles;		// the tile size, else the gather's
		int					primary;	// what it reads on unit 0: a target, or -1 for the scene
		int					auxA;		// on unit 2: a target, -1 the focus, -2 none
	};
	static const dofPass_t passes[] = {
		{ GLES3_DOF_PREFILTER,		DOF_PASS_PREFILTER,		false,	-1,						-1 },
		{ GLES3_DOF_TILES,			DOF_PASS_TILE_MAX,		true,	GLES3_DOF_PREFILTER,	-2 },
		{ GLES3_DOF_TILES_DILATED,	DOF_PASS_TILE_DILATE,	true,	GLES3_DOF_TILES,		-2 },
		{ GLES3_DOF_GATHER,			DOF_PASS_GATHER,		false,	GLES3_DOF_PREFILTER,	GLES3_DOF_TILES_DILATED },
		{ GLES3_DOF_POSTFILTER,		DOF_PASS_POSTFILTER,	false,	GLES3_DOF_GATHER,		-2 },
	};
	static const char *const names[GLES3_DOF_TARGETS] = { "dof prefilter", "dof tiles", "dof dilated tiles", "dof gather", "dof postfilter" };
	for ( int i = 0; i < static_cast<int>( sizeof( passes ) / sizeof( passes[0] ) ); i++ ) {
		const dofPass_t &pass = passes[i];
		gles3PostTarget_t &target = gles3DofTargets[pass.target];
		// the tile passes write ( near CoC max, CoC max ) over maxRadius and their readers (TileDilatePass, the gather's
		// near reach) take .r and .g: RG8. The prefilter, gather and postfilter keep colour (0..1, as the RGBA8 scene)
		// and the signed CoC (postDOF's EncodeCoc) or the near cover in .a: RGBA8
		const GLenum format = pass.tiles ? GL_RG8 : GL_RGBA8;
		if ( !RB_GLES3_PostTarget( target, pass.tiles ? settings.tileWidth : settings.gatherWidth,
				pass.tiles ? settings.tileHeight : settings.gatherHeight, format, names[pass.target] ) ) {
			return false;
		}
		RB_GLES3_PostBeginPass( target );
		if ( pass.primary < 0 ) {
			RB_GLES3_PostBindScene( scene, 0 );
		} else {
			RB_GLES3_PostBindTexture( 0, gles3DofTargets[pass.primary].color );
		}
		RB_GLES3_DofBindDepth();
		RB_GLES3_PostBindTexture( 2, pass.auxA == -1 ? focus : pass.auxA >= 0 ? gles3DofTargets[pass.auxA].color : 0 );
		RB_GLES3_DofBlock( view, settings, pass.pass, viewWidth, viewHeight, scene, 1.0f, false, false );
		R_GLES3_UseProgram( program );
		RB_GLES3_DrawFullscreenTriangle();
	}

	// the composite
	gles3PostTarget_t &chain = RB_GLES3_PostChainTarget( scene );
	if ( toView ) {
		RB_GLES3_PostBeginOutput( view, viewWidth, viewHeight, scene );
		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
		GL_Cull( CT_TWO_SIDED );
		glDisable( GL_STENCIL_TEST );
	} else {
		if ( !RB_GLES3_PostTarget( chain, viewWidth, viewHeight, GL_RGBA8, "post chain" ) ) {
			return false;
		}
		RB_GLES3_PostBeginPass( chain );
	}
	RB_GLES3_PostBindScene( scene, 0 );
	RB_GLES3_DofBindDepth();
	RB_GLES3_PostBindTexture( 2, focus );
	RB_GLES3_PostBindTexture( 3, gles3DofTargets[GLES3_DOF_POSTFILTER].color );
	// (over the view as it was, the pixels in focus are left alone; a target of its own gets every pixel)
	RB_GLES3_DofBlock( view, settings, DOF_PASS_COMPOSITE, viewWidth, viewHeight, scene, 1.0f, false,
		toView && !gles3PostOutput.whole && !gles3PostOutput.ownsFrame );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	for ( int unit = 3; unit >= 1; unit-- ) {
		RB_GLES3_PostBindTexture( unit, 0 );
	}
	GL_SelectTexture( 0 );
	if ( !toView ) {
		RB_GLES3_PostSceneFrom( scene, chain );
	}
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: first depth of field pass drew (%s, %d samples, %dx%d gather)\n",
			settings.weaponFocus ? "view weapon focus" : ( settings.autoFocus ? "autofocus" : "manual focus" ),
			settings.samples, settings.gatherWidth, settings.gatherHeight );
	}
	return true;
}

/*
===============================================================================

	Motion blur

===============================================================================
*/

static void RB_GLES3_ResetMotionBlurHistory( void ) {
	gles3MotionHistoryValid = false;
	gles3MotionVectorsValid = false;
	gles3MotionEntities[0].num = 0;
	gles3MotionEntities[1].num = 0;
	MotionBlurCore_ResetShutter( gles3MotionShutter );
}

static void RB_GLES3_MotionBlurRecordDisabled( const char *reason ) {
	motionBlurStats_t &stats = R_TemporalPresentation_MotionBlurStats();
	stats.disabledViews++;
	stats.lastDisabledReason = reason;
}

static bool RB_GLES3_BuildMotionViewState( const viewDef_t *view, int viewWidth, int viewHeight, gles3MotionViewState_t &state ) {
	const float *projection = view->projectionMatrix;
	if ( idMath::Fabs( projection[0] ) <= 0.00001f || idMath::Fabs( projection[5] ) <= 0.00001f ) {
		return false;
	}
	memset( &state, 0, sizeof( state ) );
	state.renderWorld = view->renderWorld;
	if ( state.renderWorld != NULL ) {
		idStr::Copynz( state.mapName, state.renderWorld->mapName.c_str(), sizeof( state.mapName ) );
	}
	state.videoRestartCount = tr.videoRestartCount;
	state.viewportWidth = viewWidth;
	state.viewportHeight = viewHeight;
	state.renderTime = view->renderView.time;
	state.fovX = view->renderView.fov_x;
	state.fovY = view->renderView.fov_y;
	state.viewOrigin = view->renderView.vieworg;
	for ( int i = 0; i < 3; i++ ) {
		state.viewAxis[i] = view->renderView.viewaxis[i];
	}
	state.reconstructInfo[0] = 1.0f / projection[0];
	state.reconstructInfo[1] = 1.0f / projection[5];
	state.reconstructInfo[2] = projection[8];
	state.reconstructInfo[3] = projection[9];
	state.projectInfo[0] = projection[0];
	state.projectInfo[1] = projection[5];
	state.projectInfo[2] = projection[8];
	state.projectInfo[3] = projection[9];
	state.depthProjection[0] = projection[10];
	state.depthProjection[1] = projection[14];
	memcpy( state.projectionMatrix, projection, sizeof( state.projectionMatrix ) );
	memcpy( state.worldModelViewMatrix, view->worldSpace.modelViewMatrix, sizeof( state.worldModelViewMatrix ) );
	if ( view->temporalNeutralProjectionValid ) {
		state.neutralProjectOffset[0] = view->temporalNeutralProjectionOffset.x;
		state.neutralProjectOffset[1] = view->temporalNeutralProjectionOffset.y;
	} else {
		state.neutralProjectOffset[0] = state.projectInfo[2];
		state.neutralProjectOffset[1] = state.projectInfo[3];
	}
	state.forceUpdate = view->renderView.forceUpdate && !view->temporalCaptureFrame;
	return true;
}

static void RB_GLES3_MotionCameraSample( const gles3MotionViewState_t &state, motionBlurCameraSample_t &sample ) {
	sample.timeMsec = state.renderTime;
	for ( int i = 0; i < 3; i++ ) {
		sample.origin[i] = state.viewOrigin[i];
		for ( int j = 0; j < 3; j++ ) {
			sample.axis[i][j] = state.viewAxis[i][j];
		}
	}
	sample.fov[0] = state.fovX;
	sample.fov[1] = state.fovY;
	sample.projectionNeutral[0] = state.projectInfo[0];
	sample.projectionNeutral[1] = state.projectInfo[1];
	sample.projectionNeutral[2] = state.neutralProjectOffset[0];
	sample.projectionNeutral[3] = state.neutralProjectOffset[1];
	sample.depthProjection[0] = state.depthProjection[0];
	sample.depthProjection[1] = state.depthProjection[1];
}

static bool RB_GLES3_MotionAlignPrevious( const gles3MotionViewState_t &current, const gles3MotionViewState_t &previous,
		gles3MotionViewState_t &aligned ) {
	aligned = previous;
	const float currentApplied[2] = { current.projectInfo[2], current.projectInfo[3] };
	float offsets[2];
	MotionBlurCore_AlignPreviousOffsets( currentApplied, current.neutralProjectOffset, previous.neutralProjectOffset, offsets );
	aligned.projectInfo[2] = aligned.projectionMatrix[8] = offsets[0];
	aligned.projectInfo[3] = aligned.projectionMatrix[9] = offsets[1];
	return currentApplied[0] != current.neutralProjectOffset[0] || currentApplied[1] != current.neutralProjectOffset[1];
}

// draw_common.cpp's RB_CollectMovingEntityHistory: the moving entities' model matrices, sorted by entity index
static int RB_GLES3_CompareMotionEntities( const void *a, const void *b ) {
	return static_cast<const gles3MotionEntity_t *>( a )->entityIndex - static_cast<const gles3MotionEntity_t *>( b )->entityIndex;
}

static void RB_GLES3_CollectMotionEntities( const viewDef_t *view, gles3MotionEntities_t &next ) {
	next.num = 0;
	for ( int i = 0; i < view->numDrawSurfs; i++ ) {
		const drawSurf_t *surf = view->drawSurfs[i];
		if ( surf == NULL || surf->space == NULL || surf->space->entityDef == NULL || surf->space->entityDef->index < 0
				|| ( surf->space->entityDef->parms.hModel != NULL && surf->space->entityDef->parms.hModel->IsStaticWorldModel() ) ) {
			continue;
		}
		if ( next.num == next.capacity ) {
			const int capacity = Max( 256, next.capacity * 2 );
			gles3MotionEntity_t *entries = static_cast<gles3MotionEntity_t *>( Mem_Alloc( capacity * sizeof( gles3MotionEntity_t ), MA_RENDER ) );
			if ( next.entries != NULL ) {
				memcpy( entries, next.entries, next.num * sizeof( gles3MotionEntity_t ) );
				Mem_Free( next.entries );
			}
			next.entries = entries;
			next.capacity = capacity;
		}
		gles3MotionEntity_t &entry = next.entries[ next.num++ ];
		entry.entityIndex = surf->space->entityDef->index;
		memcpy( entry.modelMatrix, surf->space->modelMatrix, sizeof( entry.modelMatrix ) );
	}
	if ( next.num > 1 ) {
		qsort( next.entries, next.num, sizeof( gles3MotionEntity_t ), RB_GLES3_CompareMotionEntities );
		int unique = 1;
		for ( int i = 1; i < next.num; i++ ) {
			if ( next.entries[i].entityIndex != next.entries[ unique - 1 ].entityIndex ) {
				next.entries[ unique++ ] = next.entries[i];
			}
		}
		next.num = unique;
	}
}

static void RB_GLES3_UpdateMotionEntities( const viewDef_t *view ) {
	RB_GLES3_CollectMotionEntities( view, gles3MotionEntities[ gles3MotionEntitiesCurrent ^ 1 ] );
	gles3MotionEntitiesCurrent ^= 1;
}

static bool RB_GLES3_FindMotionEntity( const gles3MotionEntities_t &history, int entityIndex, float previousModelMatrix[16] ) {
	int low = 0;
	int high = history.num - 1;
	while ( low <= high ) {
		const int middle = ( low + high ) >> 1;
		const int key = history.entries[middle].entityIndex;
		if ( key == entityIndex ) {
			memcpy( previousModelMatrix, history.entries[middle].modelMatrix, sizeof( float ) * 16 );
			return true;
		}
		if ( key < entityIndex ) {
			low = middle + 1;
		} else {
			high = middle - 1;
		}
	}
	return false;
}

static bool RB_GLES3_MotionObjectVectorsRequested( void ) {
	return r_motionBlur.GetBool() && r_motionBlurObjectVectors.GetBool();
}

/*
====================
RB_GLES3_MotionBlurBegin

Once for the main view of a frame (draw_common.cpp's RB_STD_MotionBlur up to its draw): the history checked against
this view and replaced by it. True: the blur draws this frame (RB_GLES3_DrawMotionBlur, which takes the entities'
matrices after their vectors); false: it does not, the entities' matrices already taken.
====================
*/
static bool RB_GLES3_MotionBlurBegin( const viewDef_t *view, int viewWidth, int viewHeight, gles3MotionFrame_t &frame ) {
	if ( !r_motionBlur.GetBool() || view->renderView.asymmetricFov ) {
		RB_GLES3_ResetMotionBlurHistory();
		return false;
	}
	motionBlurStats_t &stats = R_TemporalPresentation_MotionBlurStats();
	stats.mainViews++;
	stats.lastFrame = backEnd.frameCount;
	if ( !r_motionBlurDebug.GetBool() && ( r_motionBlurStrength.GetFloat() <= 0.0f || r_motionBlurMaxPixels.GetFloat() <= 0.0f
			|| r_motionBlurSamples.GetInteger() <= 0 ) ) {
		RB_GLES3_MotionBlurRecordDisabled( "zero strength, radius or samples" );
		RB_GLES3_ResetMotionBlurHistory();
		return false;
	}
	if ( r_jitter.GetBool() ) {
		RB_GLES3_MotionBlurRecordDisabled( "r_jitter" );
		RB_GLES3_ResetMotionBlurHistory();
		return false;
	}
	if ( !R_GLES3_FloatFrameAvailable() || R_GLES3_Program( GLES3_PROG_POST_MOTION_BLUR, 0 ) == NULL ) {
		RB_GLES3_MotionBlurRecordDisabled( "motion blur program or float targets unavailable" );
		RB_GLES3_ResetMotionBlurHistory();
		return false;
	}
	if ( !RB_GLES3_BuildMotionViewState( view, viewWidth, viewHeight, frame.current ) ) {
		RB_GLES3_MotionBlurRecordDisabled( "degenerate projection" );
		RB_GLES3_ResetMotionBlurHistory();
		return false;
	}
	frame.previous = gles3MotionHistory;
	frame.objectVectors = RB_GLES3_MotionObjectVectorsRequested();
	motionBlurCameraSample_t currentSample;
	motionBlurCameraSample_t previousSample;
	RB_GLES3_MotionCameraSample( frame.current, currentSample );
	RB_GLES3_MotionCameraSample( frame.previous, previousSample );
	frame.cameraMovedEnough = gles3MotionHistoryValid && MotionBlurCore_CameraMovedEnough( currentSample, previousSample );
	motionBlurHistoryContext_t context;
	context.historyValid = gles3MotionHistoryValid;
	context.videoRestarted = frame.current.videoRestartCount != frame.previous.videoRestartCount;
	context.worldChanged = frame.current.renderWorld != frame.previous.renderWorld
		|| idStr::Icmp( frame.current.mapName, frame.previous.mapName ) != 0;
	context.viewportChanged = MotionBlurCore_ViewportChanged( frame.current.viewportWidth, frame.current.viewportHeight,
		frame.previous.viewportWidth, frame.previous.viewportHeight );
	context.explicitCut = frame.current.forceUpdate;
	context.allowStillCamera = frame.objectVectors;
	const motionBlurHistoryResult_t result = MotionBlurCore_ValidateHistory( context, currentSample, previousSample );
	stats.history[result]++;
	const bool usable = result == MOTION_BLUR_HISTORY_USABLE;
	if ( usable ) {
		MotionBlurCore_UpdateShutter( gles3MotionShutter, frame.current.renderTime - frame.previous.renderTime );
	} else if ( result != MOTION_BLUR_HISTORY_CAMERA_STILL ) {
		MotionBlurCore_ResetShutter( gles3MotionShutter );
	}
	gles3MotionHistory = frame.current;
	gles3MotionHistoryValid = true;
	if ( !usable ) {
		gles3MotionVectorsValid = false;
		RB_GLES3_UpdateMotionEntities( view );
		return false;
	}
	frame.jitterAligned = RB_GLES3_MotionAlignPrevious( frame.current, frame.previous, frame.alignedPrevious );
	return true;
}

// draw_common.cpp's RB_MotionVectorPreviousProjection
static void RB_GLES3_MotionPreviousProjection( const viewDef_t *view, const float previousProjection[16], bool weaponDepthHack,
		float out[16] ) {
	memcpy( out, previousProjection, sizeof( float ) * 16 );
	if ( !weaponDepthHack ) {
		return;
	}
	float current[16];
	R_GetDepthHackProjectionMatrix( view, true, 0.0f, current );
	if ( current[0] != view->projectionMatrix[0] || current[5] != view->projectionMatrix[5] ) {
		out[0] = current[0];
		out[5] = current[5];
	}
	out[14] *= 0.25f;
}

/*
====================
The rigid surfaces of one geometry as instances (r_gles3Instancing): their model
rows and previous model view projections, a draw. Each writes only where it is the
view's visible surface, so those of a run of surfaces in the depth buffer go in any
order; they are drawn before any surface out of it (a translucent, effect or GUI
surface's reactive mark stays over them, as in the list's order).
====================
*/
struct gles3MotionInstance_t {
	const drawSurf_t *	surf;
	int					order;
	float				previous[16];	// its previous model view projection
};

// grown, never freed
static gles3MotionInstance_t *	gles3MotionInstances = NULL;
static int						gles3MotionInstanceCapacity = 0;
static int						gles3NumMotionInstances = 0;
static float *					gles3MotionRows = NULL;
static int						gles3MotionRowCapacity = 0;
static const int				GLES3_MOTION_INSTANCE_VEC4S = 7;	// model rows, previous model view projection rows

extern idCVar r_gles3Instancing;

static bool RB_GLES3_MotionInstanceable( const drawSurf_t *surf ) {
	return r_gles3Instancing.GetBool() && surf->geo != NULL && surf->geo->indexes != NULL
		&& RB_GLES3_GeometryInstanceable( surf->geo ) && surf->space->modelDepthHack == 0.0f;
}

// a surface the depth buffer has whole: its marks only where it is the visible one (a perforated one's reactive mark
// also falls through its holes, over what is behind)
static bool RB_GLES3_MotionInDepth( const drawSurf_t *surf ) {
	const idMaterial *material = surf->material;
	return material->Coverage() == MC_OPAQUE && material->GetSort() < SS_POST_PROCESS
		&& ( surf->dsFlags & ( DSF_BSE_EFFECT | DSF_IN_WORLD_GUI ) ) == 0 && surf->space->modelDepthHack == 0.0f;
}

// the same triangles drawn alike: the instances' key
static int RB_GLES3_MotionKey( const gles3MotionInstance_t &a, const gles3MotionInstance_t &b ) {
	const srfTriangles_t *ta = a.surf->geo;
	const srfTriangles_t *tb = b.surf->geo;
	const void *const pa[3] = { ta->ambientCache, ta->indexCache, ta->indexCache != NULL ? NULL : ta->indexes };
	const void *const pb[3] = { tb->ambientCache, tb->indexCache, tb->indexCache != NULL ? NULL : tb->indexes };
	for ( int i = 0; i < 3; i++ ) {
		if ( pa[i] != pb[i] ) {
			return reinterpret_cast<uintptr_t>( pa[i] ) < reinterpret_cast<uintptr_t>( pb[i] ) ? -1 : 1;
		}
	}
	if ( ta->numIndexes != tb->numIndexes ) {
		return ta->numIndexes < tb->numIndexes ? -1 : 1;
	}
	const int ca = a.surf->material->GetCullType();
	const int cb = b.surf->material->GetCullType();
	if ( ca != cb ) {
		return ca < cb ? -1 : 1;
	}
	const bool ra = R_SpaceWindsReflected( a.surf->space );
	const bool rb = R_SpaceWindsReflected( b.surf->space );
	return ra == rb ? 0 : ( ra ? 1 : -1 );
}

static int RB_GLES3_CompareMotionInstances( const void *x, const void *y ) {
	const gles3MotionInstance_t &a = *static_cast<const gles3MotionInstance_t *>( x );
	const gles3MotionInstance_t &b = *static_cast<const gles3MotionInstance_t *>( y );
	const int c = RB_GLES3_MotionKey( a, b );
	return c != 0 ? c : a.order - b.order;
}

static void RB_GLES3_DrawMotionSurface( const drawSurf_t *surf, const float previous[16], gles3Program_t *program ) {
	if ( !RB_GLES3_BindDrawVerts( surf->geo, false ) ) {
		return;
	}
	RB_GLES3_SetSurfaceSpace( surf );
	GL_Cull( surf->material->GetCullType() );
	R_GLES3_SetMatrixRows( RP_POST_0, previous );
	R_GLES3_SetParm( RP_POST_4, 0.0f, 0.0f, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( surf->geo );
}

// the deferred rigid surfaces: a draw a geometry (one alone as before)
static void RB_GLES3_FlushMotionInstances( gles3Program_t *program ) {
	const int count = gles3NumMotionInstances;
	gles3NumMotionInstances = 0;
	if ( count == 0 ) {
		return;
	}
	qsort( gles3MotionInstances, count, sizeof( gles3MotionInstance_t ), RB_GLES3_CompareMotionInstances );
	gles3Program_t *instanced = R_GLES3_Program( GLES3_PROG_POST_MOTION_VECTORS, GLES3_VAR_INSTANCED );
	for ( int first = 0; first < count; ) {
		int last = first + 1;
		while ( last < count && RB_GLES3_MotionKey( gles3MotionInstances[first], gles3MotionInstances[last] ) == 0 ) {
			last++;
		}
		const int members = last - first;
		const drawSurf_t *head = gles3MotionInstances[first].surf;
		if ( members < 2 || instanced == NULL || !RB_GLES3_BindDrawVerts( head->geo, false ) ) {
			for ( int k = first; k < last; k++ ) {
				RB_GLES3_DrawMotionSurface( gles3MotionInstances[k].surf, gles3MotionInstances[k].previous, program );
			}
			first = last;
			continue;
		}
		const int floats = members * GLES3_MOTION_INSTANCE_VEC4S * 4;
		if ( gles3MotionRowCapacity < floats ) {
			if ( gles3MotionRows != NULL ) {
				Mem_Free( gles3MotionRows );
			}
			gles3MotionRowCapacity = Max( floats, Max( 4096, gles3MotionRowCapacity * 2 ) );
			gles3MotionRows = static_cast<float *>( Mem_Alloc( gles3MotionRowCapacity * sizeof( float ), MA_RENDER ) );
		}
		for ( int k = 0; k < members; k++ ) {
			const gles3MotionInstance_t &instance = gles3MotionInstances[ first + k ];
			float *rows = &gles3MotionRows[ k * GLES3_MOTION_INSTANCE_VEC4S * 4 ];
			R_GLES3_InstanceRows( instance.surf->space->modelMatrix, rows );
			for ( int row = 0; row < 4; row++ ) {
				rows[ 12 + row * 4 + 0 ] = instance.previous[ 0 * 4 + row ];
				rows[ 12 + row * 4 + 1 ] = instance.previous[ 1 * 4 + row ];
				rows[ 12 + row * 4 + 2 ] = instance.previous[ 2 * 4 + row ];
				rows[ 12 + row * 4 + 3 ] = instance.previous[ 3 * 4 + row ];
			}
		}
		RB_SetSurfaceWinding( head->space );
		backEnd.currentSpace = NULL;
		GL_Cull( head->material->GetCullType() );
		R_GLES3_SetParm( RP_POST_4, 0.0f, 0.0f, 0.0f, 0.0f );
		R_GLES3_UseProgram( instanced );
		RB_GLES3_DrawElementsInstanced( head->geo, gles3MotionRows, members, -1, GLES3_MOTION_INSTANCE_VEC4S );
		first = last;
	}
	R_GLES3_UseProgram( program );
}

/*
====================
RB_GLES3_DrawMotionVectors

draw_common.cpp's RB_RenderMotionVectorBuffer: every moving entity's surface into the vector target (the scene's
size), its own motion where it is the view's visible surface (the depth image is the scene's). For the blur a surface
with no history falls back to the camera's, but the view weapon is held still; for temporal AA (per pixel ownership)
such a surface and every reactive one (effects, translucent, deformed, subview) mark their pixels' reactive channel
instead, and *complete tells whether every one was drawn. True: the target holds the pass.
====================
*/
static bool RB_GLES3_DrawMotionVectors( const viewDef_t *view, int viewWidth, int viewHeight, const gles3MotionViewState_t &previous,
		const gles3MotionEntities_t &history, bool temporal, bool *complete ) {
	gles3MotionVectorsValid = false;
	if ( complete != NULL ) {
		*complete = false;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_MOTION_VECTORS, 0 );
	// the motion blur's vectors at half the view's size a side (the blur reads them filtered, in view pixels: the
	// vertex stage's clip positions and viewportSize make them so at any size); the temporal resolve reprojects each
	// pixel by its own and keeps them at the view's size
	const int vectorsWidth = temporal ? viewWidth : Max( 1, ( viewWidth + 1 ) / 2 );
	const int vectorsHeight = temporal ? viewHeight : Max( 1, ( viewHeight + 1 ) / 2 );
	// RGB10_A2: the velocity encoded (postMotionVectors' EncodeVelocity), the reactive mark, a 2 bit flag
	if ( program == NULL || !RB_GLES3_PostTarget( gles3MotionVectors, vectorsWidth, vectorsHeight, GL_RGB10_A2, "motion vectors" ) ) {
		return false;
	}
	motionBlurStats_t &stats = R_TemporalPresentation_MotionBlurStats();
	temporalOwnershipStats_t ownership;
	memset( &ownership, 0, sizeof( ownership ) );
	ownership.frameNumber = backEnd.frameCount;
	bool missed = false;
	RB_GLES3_InvalidateGeometryState();
	RB_GLES3_BeginOffscreenView( vectorsWidth, vectorsHeight, false );
	glClearColor( 0.5f, 0.5f, 0.0f, 0.0f );	// no motion, no mark, no vector (EncodeVelocity's zero is 0.5)
	glClear( GL_COLOR_BUFFER_BIT );
	glDisable( GL_STENCIL_TEST );
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS );
	RB_GLES3_PostBindDepth( 0 );
	R_GLES3_SetParm( RP_POST_5, static_cast<float>( viewWidth ), static_cast<float>( viewHeight ), 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	bool drew = false;
	gles3NumMotionInstances = 0;
	for ( int i = 0; i < view->numDrawSurfs; i++ ) {
		const drawSurf_t *surf = view->drawSurfs[i];
		temporalSurfaceMotion_t motion = R_ScenePackets_TemporalSurfaceMotion( surf );
		if ( motion == TEMPORAL_SURFACE_MOTION_NONE ) {
			continue;
		}
		if ( gles3NumMotionInstances > 0 && !RB_GLES3_MotionInDepth( surf ) ) {
			RB_GLES3_FlushMotionInstances( program );	// its reactive mark over them, as in the list's order
		}
		const bool weaponDepthHack = surf->space->weaponDepthHack;
		float previousModelMatrix[16];
		bool noHistory = false;
		if ( motion != TEMPORAL_SURFACE_MOTION_REACTIVE && !RB_GLES3_FindMotionEntity( history, surf->space->entityDef->index, previousModelMatrix ) ) {
			motion = TEMPORAL_SURFACE_MOTION_REACTIVE;
			noHistory = true;
		}
		bool weaponStill = false;
		if ( !temporal && motion == TEMPORAL_SURFACE_MOTION_REACTIVE ) {
			if ( !weaponDepthHack ) {
				stats.cameraFallback++;
				continue;
			}
			weaponStill = true;
			motion = TEMPORAL_SURFACE_MOTION_RIGID;
		}
		const srfTriangles_t *tri = surf->geo;
		if ( !RB_GLES3_BindDrawVerts( tri, false ) ) {
			missed = true;
			if ( temporal ) {
				ownership.missed++;
			} else {
				stats.cameraFallback++;
			}
			continue;
		}
		if ( temporal ) {
			if ( motion == TEMPORAL_SURFACE_MOTION_REACTIVE ) {
				ownership.reactive++;
			} else {
				if ( motion == TEMPORAL_SURFACE_MOTION_PREVIOUS_POSITIONS ) {
					ownership.posed++;
				} else {
					ownership.rigid++;
				}
				if ( weaponDepthHack ) {
					ownership.weapon++;
				}
			}
		} else {
			if ( weaponStill ) {
				stats.weaponStill++;
			} else if ( motion == TEMPORAL_SURFACE_MOTION_PREVIOUS_POSITIONS ) {
				stats.posed++;
			} else {
				stats.rigid++;
			}
			if ( weaponDepthHack && !weaponStill ) {
				stats.weapon++;
			}
		}
		const bool previousPositions = motion == TEMPORAL_SURFACE_MOTION_PREVIOUS_POSITIONS;
		RB_GLES3_SetSurfaceSpace( surf );
		RB_GLES3_EnterDepthHack( surf->space );
		GL_Cull( surf->material->GetCullType() );
		if ( motion == TEMPORAL_SURFACE_MOTION_REACTIVE ) {
			// its pixels' history rejected: only the reactive channel
			R_GLES3_SetParm( RP_POST_4, 2.0f, noHistory ? 1.0f : R_ScenePackets_TemporalSurfaceReactiveStrength( surf ), 0.0f, 0.0f );
			glColorMask( GL_FALSE, GL_FALSE, GL_TRUE, GL_FALSE );
			RB_GLES3_DrawElements( tri );
			glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
			RB_GLES3_LeaveDepthHack( surf->space );
			drew = true;
			continue;
		}
		float previousModelViewProjection[16];
		if ( weaponStill ) {
			float projection[16];
			R_GetDepthHackProjectionMatrix( view, true, 0.0f, projection );
			myGlMultMatrix( surf->space->modelViewMatrix, projection, previousModelViewProjection );
		} else {
			float previousProjection[16];
			float previousModelView[16];
			RB_GLES3_MotionPreviousProjection( view, previous.projectionMatrix, weaponDepthHack, previousProjection );
			myGlMultMatrix( previousModelMatrix, previous.worldModelViewMatrix, previousModelView );
			myGlMultMatrix( previousModelView, previousProjection, previousModelViewProjection );
		}
		if ( !previousPositions && !weaponDepthHack && RB_GLES3_MotionInstanceable( surf ) ) {
			// a rigid surface: with the others of its geometry, a draw
			if ( gles3NumMotionInstances == gles3MotionInstanceCapacity ) {
				const int capacity = Max( 256, gles3MotionInstanceCapacity * 2 );
				gles3MotionInstance_t *grown = static_cast<gles3MotionInstance_t *>( Mem_Alloc( capacity * sizeof( gles3MotionInstance_t ), MA_RENDER ) );
				if ( gles3MotionInstances != NULL ) {
					memcpy( grown, gles3MotionInstances, gles3NumMotionInstances * sizeof( gles3MotionInstance_t ) );
					Mem_Free( gles3MotionInstances );
				}
				gles3MotionInstances = grown;
				gles3MotionInstanceCapacity = capacity;
			}
			gles3MotionInstance_t &instance = gles3MotionInstances[ gles3NumMotionInstances++ ];
			instance.surf = surf;
			instance.order = i;
			memcpy( instance.previous, previousModelViewProjection, sizeof( instance.previous ) );
			RB_GLES3_LeaveDepthHack( surf->space );
			drew = true;
			continue;
		}
		R_GLES3_SetMatrixRows( RP_POST_0, previousModelViewProjection );
		R_GLES3_SetParm( RP_POST_4, previousPositions ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f );
		if ( previousPositions ) {
			RB_GLES3_BindTexCoordStream( surf->previousPositionCache, 3 );
		}
		RB_GLES3_DrawElements( tri );
		if ( previousPositions ) {
			RB_GLES3_RestoreTexCoordStream();
		}
		RB_GLES3_LeaveDepthHack( surf->space );
		drew = true;
	}
	RB_GLES3_FlushMotionInstances( program );
	GL_Cull( CT_TWO_SIDED );
	glDepthRangef( 0.0f, 1.0f );
	RB_GLES3_EndOffscreenView();
	glDisable( GL_SCISSOR_TEST );
	backEnd.currentSpace = NULL;
	RB_GLES3_InvalidateGeometryState();
	if ( temporal ) {
		// per pixel ownership: the target holds the pass even when nothing in view moves
		ownership.complete = !missed;
		R_TemporalPresentation_RecordOwnership( ownership );
		if ( complete != NULL ) {
			*complete = !missed;
		}
		gles3MotionVectorsValid = true;
		return true;
	}
	gles3MotionVectorsValid = drew;
	return drew;
}

/*
====================
RB_GLES3_DrawMotionBlur

The blur of a frame RB_GLES3_MotionBlurBegin let draw: the object vectors, then motionblur.fs into the chain (the
scene then reads it) or, last, over the view.
====================
*/
static bool RB_GLES3_DrawMotionBlur( const viewDef_t *view, int viewWidth, int viewHeight, const gles3MotionFrame_t &frame,
		gles3PostScene_t &scene, bool toView ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_MOTION_BLUR, 0 );
	if ( program == NULL || !backEnd.currentDepthCopied || globalImages->currentDepthImage == NULL ) {
		RB_GLES3_MotionBlurRecordDisabled( "scene or depth capture unavailable" );
		RB_GLES3_UpdateMotionEntities( view );
		return false;
	}
	motionBlurStats_t &stats = R_TemporalPresentation_MotionBlurStats();
	if ( frame.objectVectors ) {
		RB_GLES3_DrawMotionVectors( view, viewWidth, viewHeight, frame.alignedPrevious, gles3MotionEntities[ gles3MotionEntitiesCurrent ],
			false, NULL );
	} else {
		gles3MotionVectorsValid = false;
	}
	RB_GLES3_UpdateMotionEntities( view );
	const float shutterScale = MotionBlurCore_ShutterScale( gles3MotionShutter, R_TemporalPresentation_MotionBlurShutterMsec() );

	gles3PostTarget_t &chain = RB_GLES3_PostChainTarget( scene );
	if ( toView ) {
		RB_GLES3_PostBeginOutput( view, viewWidth, viewHeight, scene );
		glDisable( GL_STENCIL_TEST );
	} else {
		if ( !RB_GLES3_PostTarget( chain, viewWidth, viewHeight, GL_RGBA8, "post chain" ) ) {
			return false;
		}
		RB_GLES3_PostBeginPass( chain );
	}
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	GL_Cull( CT_TWO_SIDED );
	RB_GLES3_PostBindScene( scene, 0 );
	RB_GLES3_PostBindDepth( 1 );
	RB_GLES3_PostBindTexture( 2, gles3MotionVectorsValid ? gles3MotionVectors.color : 0 );
	const gles3MotionViewState_t &current = frame.current;
	const gles3MotionViewState_t &previous = frame.previous;
	const float params[4] = {
		idMath::ClampFloat( 0.0f, 2.0f, r_motionBlurStrength.GetFloat() ),
		idMath::ClampFloat( 0.0f, 64.0f, r_motionBlurMaxPixels.GetFloat() ),
		static_cast<float>( idMath::ClampInt( 1, 16, r_motionBlurSamples.GetInteger() ) ),
		r_motionBlurDebug.GetBool() ? 1.0f : 0.0f
	};
	// uv over the view: the depth and the vectors are the view's size, the scene's samples scaled
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_POST_0, 1.0f / viewWidth, 1.0f / viewHeight, static_cast<float>( viewWidth ), static_cast<float>( viewHeight ) );
	R_GLES3_SetParm( RP_POST_1, current.reconstructInfo );
	R_GLES3_SetParm( RP_POST_2, frame.alignedPrevious.projectInfo );
	R_GLES3_SetParm( RP_POST_3, current.depthProjection[0], current.depthProjection[1], scene.scaleS, scene.scaleT );
	R_GLES3_SetParm( RP_POST_4, current.viewOrigin.x, current.viewOrigin.y, current.viewOrigin.z, 0.0f );
	R_GLES3_SetParm( RP_POST_8, previous.viewOrigin.x, previous.viewOrigin.y, previous.viewOrigin.z, 0.0f );
	for ( int i = 0; i < 3; i++ ) {
		R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_POST_5 + i ), current.viewAxis[i].x, current.viewAxis[i].y, current.viewAxis[i].z, 0.0f );
		R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_POST_9 + i ), previous.viewAxis[i].x, previous.viewAxis[i].y, previous.viewAxis[i].z, 0.0f );
	}
	R_GLES3_SetParm( RP_POST_12, params );
	R_GLES3_SetParm( RP_POST_13, gles3MotionVectorsValid ? 1.0f : 0.0f, frame.cameraMovedEnough ? 1.0f : 0.0f, shutterScale, 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	RB_GLES3_PostBindTexture( 2, 0 );
	RB_GLES3_PostBindTexture( 1, 0 );
	GL_SelectTexture( 0 );
	if ( !toView ) {
		RB_GLES3_PostSceneFrom( scene, chain );
	}

	stats.drawnViews++;
	if ( gles3MotionVectorsValid ) {
		stats.objectVectorViews++;
	}
	if ( frame.jitterAligned ) {
		stats.jitterAlignedViews++;
	}
	motionBlurCameraSample_t currentSample;
	motionBlurCameraSample_t previousSample;
	RB_GLES3_MotionCameraSample( current, currentSample );
	RB_GLES3_MotionCameraSample( previous, previousSample );
	const float centerPixels = MotionBlurCore_CenterRotationPixels( currentSample, previousSample,
		static_cast<float>( viewWidth ), static_cast<float>( viewHeight ) );
	stats.centerSamples++;
	stats.centerPixelsSum += centerPixels;
	stats.scaledCenterPixelsSum += centerPixels * shutterScale;
	stats.lastShutterScale = shutterScale;
	stats.lastFrameMsec = gles3MotionShutter.valid ? gles3MotionShutter.smoothedFrameMsec : 0.0f;
	stats.lastStrength = params[0];
	stats.lastMaxPixels = params[1];
	stats.lastSamples = static_cast<int>( params[2] );
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: first motion blur pass drew%s\n", gles3MotionVectorsValid ? " (with object vectors)" : " (camera only)" );
	}
	return true;
}

/*
===============================================================================

	Ambient occlusion

===============================================================================
*/

// draw_common.cpp's RB_SSAORequestedForCurrentView
static bool RB_GLES3_SSAORequested( const viewDef_t *view ) {
	if ( r_skipPostProcess.GetBool() || !r_ssao.GetBool() || r_ssaoRadius.GetFloat() <= 0.0f || r_ssaoIntensity.GetFloat() <= 0.0f ) {
		return false;
	}
	if ( !RB_GLES3_PostSceneView( view ) || view->numDrawSurfs <= 0 ) {
		return false;
	}
	return idMath::Fabs( view->projectionMatrix[0] ) > 0.00001f && idMath::Fabs( view->projectionMatrix[5] ) > 0.00001f;
}

// draw_common.cpp's RB_MaterialIsSkyForSSAODepth
static bool RB_GLES3_SSAOSkyMaterial( const idMaterial *material ) {
	if ( material->IsPortalSky() || material->GetSort() == SS_PORTAL_SKY ) {
		return true;
	}
	// Prey's skies can carry the cube texgen on any stage, not just the first
	return material->HasTexgen( TG_SKYBOX_CUBE ) || material->HasTexgen( TG_WOBBLESKY_CUBE );
}

// draw_common.cpp's RB_SSAOWorldDepthSurfFilter: what the occlusion sees
static bool RB_GLES3_SSAOWorldSurf( const drawSurf_t *surf ) {
	if ( surf == NULL || surf->space == NULL || surf->geo == NULL || surf->material == NULL ) {
		return false;
	}
	if ( ( surf->dsFlags & DSF_BSE_EFFECT ) != 0 || surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f ) {
		return false;
	}
	const idMaterial *material = surf->material;
	if ( !material->IsDrawn() || material->Coverage() == MC_TRANSLUCENT ) {
		return false;
	}
	if ( material->GetSort() >= SS_POST_PROCESS || material->GetSort() == SS_SUBVIEW ) {
		return false;
	}
	if ( material->HasGui() || material->SuppressInSubview() || RB_GLES3_SSAOSkyMaterial( material ) ) {
		return false;
	}
	const idRenderEntityLocal *entityDef = surf->space->entityDef;
	if ( entityDef == NULL ) {
		return true;
	}
	const renderEntity_t &parms = entityDef->parms;
	return parms.remoteRenderView == NULL && parms.allowSurfaceInViewID == 0 && parms.weaponDepthHackInViewID == 0
		&& parms.modelDepthHack == 0.0f;
}

// a depth texture of the pool alone on its framebuffer, bound
static bool RB_GLES3_DepthOnlyTarget( gles3PostTarget_t &target, int width, int height, const char *owner ) {
	bool created = false;
	if ( target.fbo == 0 ) {
		glGenFramebuffers( 1, &target.fbo );
		created = true;
	}
	// 24 bits: the volumetric lighting and the cel outline read it over the whole view, not only the SSAO's 220 units;
	// 16 bits stepped by tens of units in the distance (r_znear 3: a step grows with z squared) and the outline's test
	// saw its steps as edges (two bytes more a texel: the SSAO's and the outline's depths are a quarter and half a side)
	const gles3TargetDesc_t depth = { false, width, height, GL_DEPTH_COMPONENT24, 0, false, false };
	if ( target.color == 0 || !RB_GLES3_PostSameDesc( depth, target.desc ) ) {
		R_GLES3_ReleaseTarget( target.color, false );
		target.color = R_GLES3_AcquireTarget( depth, owner );
		target.desc = depth;
	}
	target.width = width;
	target.height = height;
	if ( target.color == 0 ) {
		return false;
	}
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, target.fbo );
	if ( created ) {
		const GLenum none = GL_NONE;
		glDrawBuffers( 1, &none );
		glReadBuffer( GL_NONE );
	}
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, target.color, 0 );
	return glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
}

/*
====================
RB_GLES3_FilteredDepthPass

The view's surfaces the filter keeps, depth only, into a depth target of the view's size in a pass of its own (the
instances and the merged world batched): how many it drew, 0 for none (nothing bound), -1 when the target failed.
====================
*/
static int RB_GLES3_FilteredDepthPass( const viewDef_t *view, gles3PostTarget_t &target, bool ( *filter )( const drawSurf_t * ),
		int width, int height, const char *owner ) {
	if ( gles3SSAOSurfCapacity < view->numDrawSurfs ) {
		if ( gles3SSAOSurfs != NULL ) {
			Mem_Free( gles3SSAOSurfs );
		}
		gles3SSAOSurfCapacity = Max( view->numDrawSurfs, Max( 1024, gles3SSAOSurfCapacity * 2 ) );
		gles3SSAOSurfs = static_cast<drawSurf_t **>( Mem_Alloc( gles3SSAOSurfCapacity * sizeof( drawSurf_t * ), MA_RENDER ) );
	}
	int count = 0;
	for ( int i = 0; i < view->numDrawSurfs; i++ ) {
		if ( filter( view->drawSurfs[i] ) ) {
			gles3SSAOSurfs[ count++ ] = view->drawSurfs[i];
		}
	}
	if ( count == 0 ) {
		return 0;
	}
	if ( !RB_GLES3_DepthOnlyTarget( target, width, height, owner ) ) {
		return -1;
	}
	RB_GLES3_InvalidateGeometryState();
	RB_GLES3_BeginOffscreenView( width, height, false, true );
	RB_GLES3_FillDepthBuffer( gles3SSAOSurfs, count );
	RB_GLES3_EndOffscreenView();
	return count;
}

/*
====================
RB_GLES3_EnsureWorldDepth

The view's world depth (the SSAO's filter: no view weapon, depth hacked model, sky, translucent) in gles3SSAODepth,
drawn once a view for the SSAO and the volumetric lighting: 1 drawn now (its target bound), 2 drawn before, 0 no
world surface, -1 failed.
====================
*/
static int RB_GLES3_EnsureWorldDepth( const viewDef_t *view, int width, int height ) {
	if ( gles3WorldDepthView == view && gles3WorldDepthFrame == backEnd.frameCount && gles3SSAODepth.color != 0
			&& gles3SSAODepth.width == width && gles3SSAODepth.height == height ) {
		return 2;
	}
	const int count = RB_GLES3_FilteredDepthPass( view, gles3SSAODepth, RB_GLES3_SSAOWorldSurf, width, height, "world depth" );
	if ( count > 0 ) {
		gles3WorldDepthView = view;
		gles3WorldDepthFrame = backEnd.frameCount;
		return 1;
	}
	gles3WorldDepthView = NULL;
	return count;
}

static void RB_GLES3_SSAOReleaseTargets( void ) {
	gles3WorldDepthView = NULL;
	RB_GLES3_PostReleaseTarget( gles3SSAODepth );
	RB_GLES3_PostReleaseTarget( gles3SSAOOcclusion );
	RB_GLES3_PostReleaseTarget( gles3SSAOFilter );
	gles3SSAODepthTexture = 0;
	gles3SSAODepthStep = 1.0f;
	gles3SSAOView = NULL;
}

// ssao.fs' uniforms (draw_common.cpp's RB_DrawSSAOPass) for a view of width x height
static void RB_GLES3_SSAOParms( const viewDef_t *view, int width, int height, float mode, float axisX, float axisY ) {
	const float *projection = view->projectionMatrix;
	float aoInfo[4];
	R_SSAOMethodInfo( view, aoInfo );
	aoInfo[3] = gles3SSAODepthStep;		// the shader's depthStep: its neighbours one texel of the depth apart
	R_GLES3_SetParm( RP_USER_0, 1.0f / projection[0], 1.0f / projection[5], projection[8], projection[9] );
	R_GLES3_SetParm( RP_USER_1, projection[10], projection[14], 0.5f * static_cast<float>( height ) * idMath::Fabs( projection[5] ), mode );
	R_GLES3_SetParm( RP_USER_2, 1.0f / width, 1.0f / height, axisX, axisY );
	R_GLES3_SetParm( RP_USER_3, gles3SSAOHalfInfo[0], gles3SSAOHalfInfo[1], gles3SSAOHalfInfo[2], gles3SSAOHalfInfo[3] );
	R_GLES3_SetParm( RP_USER_4, r_ssaoRadius.GetFloat(), r_ssaoBias.GetFloat(), r_ssaoIntensity.GetFloat(), r_ssaoPower.GetFloat() );
	R_GLES3_SetParm( RP_USER_5, r_ssaoMaxDistance.GetFloat(), static_cast<float>( idMath::ClampInt( 4, 32, r_ssaoSamples.GetInteger() ) ),
		r_ssaoDebug.GetBool() ? 1.0f : 0.0f, 1.0f );
	R_GLES3_SetParm( RP_USER_6, aoInfo );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
}

static void RB_GLES3_SSAOBindDepth( void ) {
	RB_GLES3_PostBindTexture( 1, gles3SSAODepthTexture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE );
}

/*
====================
RB_GLES3_PrepareSSAO

Before the view's pass (gles3_Backend.cpp, after the shadow maps): the world's depth, the occlusion target and its
filter. The resolve (RB_GLES3_ResolveSSAO) reads them after the fog.
====================
*/
void RB_GLES3_PrepareSSAO( void ) {
	// a view that never reached its resolve
	RB_GLES3_PostCheckContext();
	RB_GLES3_SSAOReleaseTargets();
	const viewDef_t *view = backEnd.viewDef;
	if ( !RB_GLES3_SSAORequested( view ) ) {
		return;
	}
	const int width = view->viewport.x2 - view->viewport.x1 + 1;
	const int height = view->viewport.y2 - view->viewport.y1 + 1;
	gles3Program_t *occlusion = R_GLES3_Program( GLES3_PROG_POST_SSAO, 0 );
	if ( width <= 0 || height <= 0 || occlusion == NULL || R_GLES3_Program( GLES3_PROG_POST_SSAO, GLES3_VAR_PROGRAM_A ) == NULL ) {
		return;
	}

	// the world's depth: its own pass, the depth stored for the passes below, at the occlusion target's size (the
	// filter and the resolve read it texel for texel). A phone's budget: half the size r_ssaoResolution asks a side, a
	// quarter of the view's for its half (a sixteenth of the fragments and of the depth stored and read), half for its
	// full
	const bool half = R_SSAOHalfResolution();
	const int divisor = half ? 4 : 2;
	const int targetWidth = Max( 1, ( width + divisor - 1 ) / divisor );
	const int targetHeight = Max( 1, ( height + divisor - 1 ) / divisor );
	const int count = RB_GLES3_EnsureWorldDepth( view, targetWidth, targetHeight );
	gles3SSAODepthTexture = gles3SSAODepth.color;
	gles3SSAODepthStep = static_cast<float>( width ) / static_cast<float>( targetWidth );
	if ( count == 0 ) {
		RB_GLES3_BindViewTarget();
		RB_GLES3_SSAOReleaseTargets();
		return;
	}
	bool ok = count > 0;

	// the occlusion target and its filter, each pass overwriting its target whole
	gles3SSAOHalfInfo[0] = static_cast<float>( targetWidth );
	gles3SSAOHalfInfo[1] = static_cast<float>( targetHeight );
	gles3SSAOHalfInfo[2] = static_cast<float>( width );
	gles3SSAOHalfInfo[3] = static_cast<float>( height );
	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	// R8: the AO alone (the depth the filter and the resolve weigh by is the depth texture's): an eighth of RGBA16F
	ok = ok && RB_GLES3_PostTarget( gles3SSAOOcclusion, targetWidth, targetHeight, GL_R8, "ssao occlusion" );
	if ( ok ) {
		RB_GLES3_PostBeginPass( gles3SSAOOcclusion );
		RB_GLES3_SSAOBindDepth();
		RB_GLES3_SSAOParms( view, width, height, 3.0f, 0.0f, 0.0f );
		R_GLES3_UseProgram( occlusion );
		RB_GLES3_DrawFullscreenTriangle();
	}
	if ( ok && R_SSAOFiltered() ) {
		ok = RB_GLES3_PostTarget( gles3SSAOFilter, targetWidth, targetHeight, GL_R8, "ssao filter" );
		if ( ok ) {
			RB_GLES3_PostBeginPass( gles3SSAOFilter );
			RB_GLES3_PostBindTexture( 4, gles3SSAOOcclusion.color );
			RB_GLES3_SSAOParms( view, width, height, 5.0f, 1.0f, 0.0f );
			R_GLES3_UseProgram( occlusion );
			RB_GLES3_DrawFullscreenTriangle();
			ok = RB_GLES3_PostTarget( gles3SSAOOcclusion, targetWidth, targetHeight, GL_R8, "ssao occlusion" );
		}
		if ( ok ) {
			RB_GLES3_PostBeginPass( gles3SSAOOcclusion );
			RB_GLES3_PostBindTexture( 4, gles3SSAOFilter.color );
			RB_GLES3_SSAOParms( view, width, height, 5.0f, 0.0f, 1.0f );
			R_GLES3_UseProgram( occlusion );
			RB_GLES3_DrawFullscreenTriangle();
		}
		RB_GLES3_PostReleaseTarget( gles3SSAOFilter );
	}
	RB_GLES3_PostBindTexture( 4, 0 );
	RB_GLES3_PostBindTexture( 1, 0 );
	GL_SelectTexture( 0 );

	// back to the view's target
	glEnable( GL_STENCIL_TEST );
	glEnable( GL_SCISSOR_TEST );
	GL_Cull( CT_FRONT_SIDED );
	RB_GLES3_BindViewTarget();
	backEnd.currentSpace = NULL;
	backEnd.currentScissor.Clear();
	backEnd.glState.faceCulling = -1;
	backEnd.glState.forceGlState = true;
	RB_GLES3_InvalidateGeometryState();
	if ( !ok ) {
		RB_GLES3_SSAOReleaseTargets();
		return;
	}
	gles3SSAOView = view;
	gles3SSAOFrame = backEnd.frameCount;
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		static const char *const methods[SSAO_METHOD_COUNT] = { "SSAO", "HBAO", "GTAO", "reference" };
		common->Printf( "GLES3: first SSAO pass drew (%s, 1/%d resolution, %dx%d, %s, %d world surfaces)\n", methods[R_SSAOMethod()],
			divisor, targetWidth, targetHeight, R_SSAOFiltered() ? "filtered" : "unfiltered", count );
	}
}

/*
====================
RB_GLES3_ResolveSSAO

After the fog: the view darkened by the occlusion on its own tiles (r_ssaoDebug: the occlusion alone, white where
none applies).
====================
*/
static void RB_GLES3_ResolveSSAO( const viewDef_t *view, int viewWidth, int viewHeight ) {
	if ( gles3SSAOView != view || gles3SSAOFrame != backEnd.frameCount ) {
		return;
	}
	gles3Program_t *resolve = R_GLES3_Program( GLES3_PROG_POST_SSAO, GLES3_VAR_PROGRAM_A );
	if ( resolve != NULL ) {
		RB_GLES3_PostBeginView( view, viewWidth, viewHeight );
		glDisable( GL_STENCIL_TEST );
		GL_Cull( CT_TWO_SIDED );
		glDepthRangef( 0.0f, 1.0f );
		const bool debug = r_ssaoDebug.GetBool();
		if ( debug ) {
			static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
			RB_GLES3_FillViewport( white );
			GL_State( GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
		} else {
			GL_State( GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO );
		}
		RB_GLES3_SSAOBindDepth();
		RB_GLES3_PostBindTexture( 4, gles3SSAOOcclusion.color );
		RB_GLES3_SSAOParms( view, viewWidth, viewHeight, 4.0f, 0.0f, 0.0f );
		R_GLES3_UseProgram( resolve );
		RB_GLES3_DrawFullscreenTriangle();
		RB_GLES3_PostBindTexture( 4, 0 );
		RB_GLES3_PostBindTexture( 1, 0 );
		GL_SelectTexture( 0 );
		glEnable( GL_STENCIL_TEST );
		GL_Cull( CT_FRONT_SIDED );
		RB_GLES3_InvalidateGeometryState();
		backEnd.currentRenderCopied = false;
	}
	RB_GLES3_SSAOReleaseTargets();
}

// the last effect drew _currentRender, the surface holds the same: the stages' copy is made
static bool		gles3CurrentRenderDrawn = false;

bool RB_GLES3_TakeCurrentRenderDrawn( void ) {
	const bool drawn = gles3CurrentRenderDrawn;
	gles3CurrentRenderDrawn = false;
	return drawn;
}

// the chain drawn: the view's state back, the targets to the pool
static void RB_GLES3_PostEndChain( void ) {
	GL_SelectTexture( 0 );
	gles3CurrentRenderDrawn = false;
	bool restarted = false;
	if ( gles3PostOutput.currentRenderDrawn ) {
		RB_GLES3_EndCurrentRenderTarget();
		// the surface restarts from it and from its stored depth: nothing of it is loaded (gles3_Targets.cpp)
		restarted = RB_GLES3_FrameRestartFrom( globalImages->currentRenderImage->GetDeviceHandle() );
		gles3CurrentRenderDrawn = restarted;
	}
	if ( gles3PostOutput.currentRenderDrawn && !restarted ) {
		// the surface from it: the pass its stages are drawn in begins with this draw, its colour is not loaded (its
		// depth is: the frame keeps its depth in a renderbuffer)
		gles3Program_t *program = R_GLES3_Program( GLES3_PROG_BLIT, 0 );
		GLuint none = 0;
		( void )RB_GLES3_FrameFreshColor( none, false );
		const viewDef_t *view = backEnd.viewDef;
		RB_GLES3_PostBeginView( view, view->viewport.x2 - view->viewport.x1 + 1, view->viewport.y2 - view->viewport.y1 + 1 );
		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
		GL_Cull( CT_TWO_SIDED );
		glDisable( GL_STENCIL_TEST );
		if ( program != NULL ) {
			GL_SelectTexture( 0 );
			globalImages->currentRenderImage->Bind();
			R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
			R_GLES3_UseProgram( program );
			RB_GLES3_DrawFullscreenTriangle();
			gles3CurrentRenderDrawn = true;
		}
	}
	RB_GLES3_BindViewTarget();
	glEnable( GL_SCISSOR_TEST );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
	RB_GLES3_PostReleaseTargets();
	R_GLES3_ReleaseTarget( gles3PostOutput.replaced, false );
	R_GLES3_ReleaseTarget( gles3PostOutput.replacedDepth, false );
	memset( &gles3PostOutput, 0, sizeof( gles3PostOutput ) );
	RB_GLES3_PostReadDepthFrom( 0 );
	RB_GLES3_InvalidateGeometryState();
	// the scene changed: a post process stage takes its own copy
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
}

/*
====================
RB_GLES3_ScenePostProcess

The GL module's order (draw_common.cpp): the ambient occlusion, then the bloom and the tone mapping. endsView: only the
glow is drawn over the view after this, the last effect may end the view's target (RB_GLES3_PostBeginOutput).
currentRenderNext: the view's post process stages follow and begin with a copy of it.
====================
*/
void RB_GLES3_ScenePostProcess( bool endsView, bool currentRenderNext ) {
	const viewDef_t *view = backEnd.viewDef;
	const int viewWidth = view->viewport.x2 - view->viewport.x1 + 1;
	const int viewHeight = view->viewport.y2 - view->viewport.y1 + 1;
	if ( gles3SSAOView != NULL ) {
		RB_GLES3_ResolveSSAO( view, viewWidth, viewHeight );
	}
	if ( r_skipPostProcess.GetBool() ) {
		return;
	}
	if ( !RB_GLES3_PostSceneView( view ) || viewWidth <= 0 || viewHeight <= 0 ) {
		return;
	}
	RB_GLES3_PostCheckContext();
	const bool bloomRequested = RB_GLES3_BloomRequested();
	const bool toneMap = r_hdrToneMap.GetBool();
	const int debugView = r_hdrDebugView.GetInteger();
	gles3Program_t *composite = bloomRequested || toneMap || debugView != 0 ? R_GLES3_Program( GLES3_PROG_POST_COMPOSITE, 0 ) : NULL;
	depthOfFieldSettings_t dofSettings;
	const bool depthOfField = RB_GLES3_DepthOfFieldWanted( view, viewWidth, viewHeight, dofSettings );
	gles3MotionFrame_t motionFrame;
	const bool motionBlur = RB_GLES3_MotionBlurBegin( view, viewWidth, viewHeight, motionFrame );
	if ( !depthOfField && !motionBlur && composite == NULL ) {
		return;
	}
	// a view that is the whole surface: the effects read the surface's own colour, the last one draws into the window or
	// over a fresh colour of the surface
	gles3PostOutput_t &output = gles3PostOutput;
	memset( &output, 0, sizeof( output ) );
	output.whole = RB_GLES3_ViewCoversFrame( view );
	output.ownsFrame = !output.whole && RB_GLES3_ScaledViewOwnsFrame( view );
	output.toWindow = output.whole && endsView && RB_GLES3_FrameCanMoveToWindow();
	// (the copy is RGBA8: a scene past 1 that no tone mapping brings back keeps its own)
	output.toCurrentRender = output.whole && !output.toWindow && currentRenderNext && r_gles3LateWindow.GetBool()
		&& R_GLES3_Program( GLES3_PROG_BLIT, 0 ) != NULL && ( toneMap || RB_GLES3_FrameColorFormat() != GL_RGBA16F );
	if ( ( depthOfField || motionBlur ) && !backEnd.currentDepthCopied ) {
		// its own depth too, where the effect that reads it does not draw into the surface it is attached to
		const GLuint depthInPlace = output.whole && ( output.toWindow || output.toCurrentRender || composite != NULL )
			? RB_GLES3_FrameDepthTexture() : 0;
		if ( depthInPlace != 0 ) {
			RB_GLES3_PostReadDepthFrom( depthInPlace );
			backEnd.currentDepthCopied = true;
			output.depthRead = true;
		} else {
			RB_GLES3_CaptureCurrentDepth();
		}
	}

	// the scene, once: in place for the composite alone where the context fetches the framebuffer, else the surface's
	// colour texture, else a copy
	gles3PostScene_t scene;
	// With MSAA renderbuffers, resolve straight into the window first, then tone-map the resolved pixel
	// through framebuffer fetch. The on-tile MSRTT path already exposes its resolved colour texture and keeps
	// its single sampled composite pass.
	const bool resolveMsaaToWindow = output.toWindow && toneMap && !bloomRequested
		&& !r_hdrAutoExposure.GetBool() && debugView == 0 && RB_GLES3_FrameCanResolveToWindowFetch();
	gles3Program_t *fetchComposite = composite != NULL && !depthOfField && !motionBlur
		&& ( !output.toWindow || resolveMsaaToWindow ) && !output.toCurrentRender
		&& R_GLES3_FramebufferFetchMode() != 0
		? R_GLES3_Program( GLES3_PROG_POST_COMPOSITE, GLES3_VAR_FRAMEBUFFER_FETCH ) : NULL;
	bool inPlace = false;
	if ( fetchComposite != NULL && resolveMsaaToWindow ) {
		if ( RB_GLES3_ResolveFrameToWindowFetch() ) {
			memset( &scene, 0, sizeof( scene ) );
			scene.textureWidth = viewWidth;
			scene.textureHeight = viewHeight;
			scene.scaleS = scene.scaleT = 1.0f;
			output.toWindow = false;	// the resolve already put the scene into the window
			inPlace = true;
			static bool loggedMsaaFetch = false;
			if ( !loggedMsaaFetch ) {
				loggedMsaaFetch = true;
				common->Printf( "GLES3: MSAA renderbuffer resolve goes straight to the window; tone mapping uses framebuffer fetch\n" );
			}
		}
	} else {
		inPlace = fetchComposite != NULL && RB_GLES3_PostSceneInPlace( view, viewWidth, viewHeight, scene );
	}
	bool sceneRead = inPlace;
	if ( inPlace ) {
		output.whole = false;		// the composite over the surface as it is
		output.ownsFrame = false;
	} else if ( output.whole ) {
		memset( &scene, 0, sizeof( scene ) );
		scene.texture = RB_GLES3_FrameColorResolved( scene.textureWidth, scene.textureHeight );
		scene.scaleS = scene.scaleT = 1.0f;
		scene.hdr = RB_GLES3_FrameColorFormat() == GL_RGBA16F;
		output.sceneColor = scene.texture;
		sceneRead = scene.texture != 0;
		output.whole = sceneRead;
		output.toWindow = output.toWindow && sceneRead;
		output.toCurrentRender = output.toCurrentRender && sceneRead;
	}
	if ( inPlace ) {
		composite = fetchComposite;
		static bool logged = false;
		if ( !logged ) {
			logged = true;
			common->Printf( "GLES3: the scene's composite reads it in place (framebuffer fetch), no copy\n" );
		}
	} else if ( !sceneRead && !RB_GLES3_PostCopyScene( view, viewWidth, viewHeight, scene ) ) {
		RB_GLES3_PostReadDepthFrom( 0 );
		backEnd.currentDepthCopied = backEnd.currentDepthCopied && !output.depthRead;
		if ( motionBlur ) {
			RB_GLES3_UpdateMotionEntities( view );
		}
		return;
	}

	// the surface's depth and stencil: past the SSAO's resolve (drawn above) nothing of the chain reads them, and where it
	// ends in the window (no SMAA, temporal AA or depth readers after it) or nothing after the composite tests depth they
	// are given up now, before the next target ends the scene's pass: not stored (nor loaded again for the composite)
	output.depthFree = endsView && !currentRenderNext && !depthOfField && !motionBlur && !inPlace && !RB_GLES3_SceneTemporalActive();
	if ( output.depthFree && output.toWindow ) {
		RB_GLES3_DiscardFrameDepth();
	}

	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );

	// the chain: each effect into the next target, the last one over the view
	if ( depthOfField ) {
		RB_GLES3_DrawDepthOfField( view, viewWidth, viewHeight, dofSettings, scene, !motionBlur && composite == NULL );
		glDisable( GL_SCISSOR_TEST );
	}
	if ( motionBlur ) {
		RB_GLES3_DrawMotionBlur( view, viewWidth, viewHeight, motionFrame, scene, composite == NULL );
		glDisable( GL_SCISSOR_TEST );
		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
		GL_Cull( CT_TWO_SIDED );
	}
	if ( composite == NULL ) {
		RB_GLES3_PostEndChain();
		return;
	}

	// the auto exposure: the composite's vertex shader reads it from the GPU's own target (PROGRAM_A)
	GLuint autoExposure = RB_GLES3_UpdateAutoExposure( scene, viewWidth, viewHeight );
	if ( autoExposure != 0 ) {
		gles3Program_t *exposed = R_GLES3_Program( GLES3_PROG_POST_COMPOSITE,
			( inPlace ? GLES3_VAR_FRAMEBUFFER_FETCH : 0 ) | GLES3_VAR_PROGRAM_A );
		if ( exposed != NULL ) {
			composite = exposed;
		} else {
			autoExposure = 0;
		}
	}
	GLuint levels[GLES3_BLOOM_LEVELS] = {};
	float weights[GLES3_BLOOM_LEVELS] = {};
	const bool bloom = bloomRequested && RB_GLES3_DrawBloomLevels( scene, viewWidth, viewHeight, levels, weights );
	if ( !bloom ) {
		memset( weights, 0, sizeof( weights ) );
	}

	// over the view
	RB_GLES3_PostBeginOutput( view, viewWidth, viewHeight, scene );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	// the bloom (every level in the first: RB_GLES3_DrawBloomLevels); none read with no weight: the scene will do, or
	// nothing when the scene is the target itself (no texture of it bound while it is drawn into)
	if ( levels[0] != 0 ) {
		RB_GLES3_PostBindTexture( 1, levels[0] );
	} else if ( inPlace ) {
		RB_GLES3_PostBindTexture( 1, 0 );
	} else {
		RB_GLES3_PostBindScene( scene, 1 );
	}
	if ( inPlace ) {
		RB_GLES3_PostBindTexture( 0, 0 );
	} else {
		RB_GLES3_PostBindScene( scene, 0 );
	}
	if ( autoExposure != 0 ) {
		RB_GLES3_PostBindTexture( 2, autoExposure );
	}
	R_GLES3_SetParm( RP_TEXMATRIX_S, scene.scaleS, scene.scaleT, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_USER_0, weights[0], 0.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_USER_1, 0.0f, bloom ? r_bloomIntensity.GetFloat() : 0.0f, toneMap ? 1.0f : 0.0f, r_hdrExposure.GetFloat() );
	R_GLES3_SetParm( RP_USER_2, r_hdrWhitePoint.GetFloat(), r_hdrLift.GetFloat(), r_hdrPostGamma.GetFloat(), r_hdrGain.GetFloat() );
	R_GLES3_SetParm( RP_USER_3, r_hdrVibrance.GetFloat(), r_hdrSaturation.GetFloat(), r_hdrContrast.GetFloat(),
		r_hdrHighlightDesaturation.GetFloat() );
	R_GLES3_SetParm( RP_USER_4, r_hdrGamutCompression.GetFloat(), static_cast<float>( debugView ), scene.scaleS, scene.scaleT );
	R_GLES3_UseProgram( composite );
	if ( inPlace && R_GLES3_FramebufferFetchMode() == 2 ) {
		glFramebufferFetchBarrierEXT();		// the non-coherent fetch: what the view drew, visible to the read
	}
	RB_GLES3_DrawFullscreenTriangle();

	RB_GLES3_PostBindTexture( 1, 0 );
	if ( autoExposure != 0 ) {
		RB_GLES3_PostBindTexture( 2, 0 );
	}
	RB_GLES3_PostEndChain();
}

/*
====================
RB_GLES3_CRTProgram

The CRT over the whole screen (glConfig's size) from a texture whose share of the screen is scaleS x scaleT: the
program (with the present's colour mapping, or alone), its parms set as the GL module's; NULL when r_crt draws
nothing.
====================
*/
gles3Program_t *RB_GLES3_CRTProgram( bool colorMapping, bool present, float scaleS, float scaleT ) {
	if ( r_skipPostProcess.GetBool() || !r_crt.GetBool() ) {
		return NULL;
	}
	const float amount = idMath::ClampFloat( 0.0f, 1.0f, r_crtAmount.GetFloat() );
	if ( amount <= 0.001f || glConfig.vidWidth <= 0 || glConfig.vidHeight <= 0 ) {
		return NULL;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_CRT, colorMapping ? GLES3_VAR_PROGRAM_A : 0 );
	if ( program == NULL ) {
		return NULL;
	}
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_POST_0, 1.0f / glConfig.vidWidth, 1.0f / glConfig.vidHeight, scaleS, scaleT );
	R_GLES3_SetParm( RP_POST_1, amount, idMath::ClampFloat( 0.0f, 1.0f, r_crtScanlineStrength.GetFloat() ),
		idMath::ClampFloat( 0.0f, 1.0f, r_crtMaskStrength.GetFloat() ), idMath::ClampFloat( 0.0f, 0.25f, r_crtCurvature.GetFloat() ) );
	R_GLES3_SetParm( RP_POST_2, idMath::ClampFloat( 0.0f, 0.35f, r_crtChromatic.GetFloat() ),
		static_cast<float>( backEnd.frameCount ) * ( 1.0f / 60.0f ), present ? 1.0f : 0.0f, 0.0f );
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: first CRT pass drew (%s)\n", present ? "in the present" : "over a copy of the window" );
	}
	return program;
}

/*
===============================================================================

	Temporal AA and the presentation tail

===============================================================================
*/

/*
====================
RB_GLES3_TemporalWanted

Whether the view's end resolves through the temporal tail: a view the front end jittered for temporal AA
(R_TemporalPresentation_PrepareView), or the main scene view with screen space reflections or GI, drawing the whole
window into the scene target.
====================
*/
bool RB_GLES3_TemporalWanted( const viewDef_t *view ) {
	if ( view == NULL || view->viewEntitys == NULL || view->isSubview || backEnd.renderTexture != NULL || tr.vrFrame.active ) {
		return false;
	}
	const bool jittered = view->temporalJitterEnabled;
	const bool screenSpace = R_TemporalPresentation_ScreenSpaceEffectsRequested() && RB_GLES3_PostSceneView( view )
		&& !r_skipPostProcess.GetBool();
	if ( !jittered && !screenSpace ) {
		return false;
	}
	if ( !R_GLES3_FloatFrameAvailable() ) {
		return false;
	}
	return view->viewport.x1 <= 0 && view->viewport.y1 <= 0 && view->viewport.x2 >= glConfig.vidWidth - 1
		&& view->viewport.y2 >= glConfig.vidHeight - 1;
}

static void RB_GLES3_ClearTemporalEntities( void ) {
	gles3TemporalEntities[0].num = 0;
	gles3TemporalEntities[1].num = 0;
	gles3TemporalEntitiesGeneration = 0;
	gles3TemporalEntitiesViewIdentity = 0;
	gles3TemporalEntitiesFrame = -1;
}

static void RB_GLES3_UpdateTemporalEntities( const viewDef_t *view, unsigned int generation ) {
	RB_GLES3_CollectMotionEntities( view, gles3TemporalEntities[ gles3TemporalEntitiesCurrent ^ 1 ] );
	gles3TemporalEntitiesCurrent ^= 1;
	gles3TemporalEntitiesGeneration = generation;
	gles3TemporalEntitiesViewIdentity = view->temporalViewIdentity;
	gles3TemporalEntitiesFrame = backEnd.frameCount;
}

static void RB_GLES3_RejectTemporalHistoryWrite( unsigned int generation, bool captureFrame ) {
	RB_GLES3_ClearTemporalEntities();
	if ( captureFrame ) {
		return;
	}
	gles3TemporalNeedsReprime = true;
	gles3TemporalRejectedGeneration = generation;
}

// draw_common.cpp's RB_BuildTemporalWorldModelView
static void RB_GLES3_TemporalWorldModelView( const idVec3 &origin, const idMat3 &axis, float matrix[16] ) {
	float viewer[16];
	memset( viewer, 0, sizeof( viewer ) );
	for ( int row = 0; row < 3; row++ ) {
		viewer[row + 0] = axis[row][0];
		viewer[row + 4] = axis[row][1];
		viewer[row + 8] = axis[row][2];
		viewer[row + 12] = -origin[0] * viewer[row + 0] - origin[1] * viewer[row + 4] - origin[2] * viewer[row + 8];
	}
	viewer[15] = 1.0f;
	static const float flip[16] = {
		0, 0, -1, 0,
		-1, 0, 0, 0,
		0, 1, 0, 0,
		0, 0, 0, 1
	};
	myGlMultMatrix( viewer, flip, matrix );
}

// draw_common.cpp's RB_BuildTemporalPreviousMotionState: the previous camera as the vector pass reads it
static bool RB_GLES3_TemporalPreviousState( const viewDef_t *view, int sceneWidth, int sceneHeight, gles3MotionViewState_t &previous ) {
	if ( !view->temporalPreviousProjectionValid || !RB_GLES3_BuildMotionViewState( view, sceneWidth, sceneHeight, previous ) ) {
		return false;
	}
	previous.viewOrigin = view->temporalPreviousViewOrigin;
	for ( int i = 0; i < 3; i++ ) {
		previous.viewAxis[i] = view->temporalPreviousViewAxis[i];
	}
	previous.projectInfo[0] = previous.projectionMatrix[0] = view->temporalPreviousProjectInfo.x;
	previous.projectInfo[1] = previous.projectionMatrix[5] = view->temporalPreviousProjectInfo.y;
	previous.projectInfo[2] = previous.projectionMatrix[8] = view->temporalPreviousProjectInfo.z;
	previous.projectInfo[3] = previous.projectionMatrix[9] = view->temporalPreviousProjectInfo.w;
	RB_GLES3_TemporalWorldModelView( previous.viewOrigin, view->temporalPreviousViewAxis, previous.worldModelViewMatrix );
	return true;
}

static void RB_GLES3_ResetTemporalHistory( void ) {
	gles3TemporalHistory.readIndex = 0;
	gles3TemporalHistory.frame = -1;
	gles3TemporalHistory.generation = 0;
	gles3TemporalHistory.viewIdentity = 0;
	gles3TemporalHistory.valid = false;
}

// the two history textures of the output's size, made again with it or the context; continuity kept only for the same
// size, generation and view
static bool RB_GLES3_EnsureTemporalHistory( int width, int height, unsigned int generation, unsigned long long viewIdentity ) {
	gles3TemporalHistory_t &h = gles3TemporalHistory;
	if ( h.contextGeneration != tr.glContextGeneration ) {
		memset( h.texture, 0, sizeof( h.texture ) );
		memset( h.fbo, 0, sizeof( h.fbo ) );
		h.width = h.height = 0;
		h.contextGeneration = tr.glContextGeneration;
	}
	if ( h.width != width || h.height != height || h.generation != generation || h.viewIdentity != viewIdentity ) {
		RB_GLES3_ResetTemporalHistory();
	}
	h.lastFrame = backEnd.frameCount;
	if ( h.texture[0] == 0 || h.texture[1] == 0 || h.width != width || h.height != height ) {
		// held from the pool while temporal AA runs, back to it once it is off for r_gles3TargetAge frames
		// (RB_GLES3_PostAgeHeldTargets); the history starts again in whatever the pool hands out
		// the resolve reads the history's colour alone (its alpha is the scene's, read by nothing), 0..1 as the RGBA8
		// scene: RGB10_A2, ten bits a channel in the bytes of RGBA8
		const gles3TargetDesc_t desc = { false, width, height, GL_RGB10_A2, 0, false, true };
		for ( int i = 0; i < 2; i++ ) {
			R_GLES3_ReleaseTarget( h.texture[i], false );
			h.texture[i] = 0;
		}
		for ( int i = 0; i < 2; i++ ) {
			h.texture[i] = R_GLES3_AcquireTarget( desc, "temporal AA history" );
			if ( h.fbo[i] == 0 ) {
				glGenFramebuffers( 1, &h.fbo[i] );
			}
			R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, h.fbo[i] );
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, h.texture[i], 0 );
			if ( h.texture[i] == 0 || glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
				common->Warning( "GLES3: the %dx%d temporal AA history could not be made", width, height );
				for ( int k = 0; k < 2; k++ ) {
					R_GLES3_ReleaseTarget( h.texture[k], false );
					h.texture[k] = 0;
				}
				h.width = h.height = 0;
				return false;
			}
		}
		h.width = width;
		h.height = height;
		RB_GLES3_ResetTemporalHistory();
		common->Printf( "GLES3: temporal AA history %dx%d RGB10_A2\n", width, height );
	}
	return true;
}

extern idCVar r_gles3TargetAge;

/*
====================
RB_GLES3_PostAgeHeldTargets

Once a frame (RB_GLES3_BeginFrame): the targets the post process holds across frames, the temporal AA history, the
depth of field focus and the auto exposure, go back to the pool once their pass did not run for r_gles3TargetAge
frames (the effect turned off, a menu without a 3D view); the pool frees them after as many more. They are taken
again, empty, when the pass runs.
====================
*/
void RB_GLES3_PostAgeHeldTargets( void ) {
	RB_GLES3_PostCheckContext();
	const int age = r_gles3TargetAge.GetInteger();
	gles3TemporalHistory_t &h = gles3TemporalHistory;
	if ( h.contextGeneration == tr.glContextGeneration && ( h.texture[0] != 0 || h.texture[1] != 0 )
			&& backEnd.frameCount - h.lastFrame > age ) {
		for ( int i = 0; i < 2; i++ ) {
			R_GLES3_ReleaseTarget( h.texture[i], false );
			h.texture[i] = 0;
		}
		h.width = h.height = 0;
		RB_GLES3_ResetTemporalHistory();
	}
	if ( ( gles3DofFocusTexture[0] != 0 || gles3DofFocusTexture[1] != 0 ) && backEnd.frameCount - gles3DofFocusLastFrame > age ) {
		for ( int i = 0; i < 2; i++ ) {
			R_GLES3_ReleaseTarget( gles3DofFocusTexture[i], false );
			gles3DofFocusTexture[i] = 0;
		}
		gles3DofFocusValid = false;
	}
	if ( ( gles3ExposureTexture[0] != 0 || gles3ExposureTexture[1] != 0 ) && backEnd.frameCount - gles3ExposureLastFrame > age ) {
		for ( int i = 0; i < 2; i++ ) {
			R_GLES3_ReleaseTarget( gles3ExposureTexture[i], false );
			gles3ExposureTexture[i] = 0;
		}
		gles3ExposureValid = false;
	}
}

// the resolve pass (draw_common.cpp's RB_DrawTemporalResolvePass) into the bound target of the output's size
static void RB_GLES3_DrawTemporalResolve( const viewDef_t *view, GLuint sceneColor, const float sceneTransform[4], int sceneWidth,
		int sceneHeight, int outputWidth, int outputHeight, GLuint history, bool useHistory, bool useVelocity, bool captureRecenter,
		const temporalViewMotionPolicy_t *motionPolicy, const temporalPresentationFrameState_t &frame, int debugMode ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_TEMPORAL, 0 );
	if ( program == NULL ) {
		return;
	}
	const bool depthValid = backEnd.currentDepthCopied;
	const bool cameraValid = useHistory && depthValid && view->temporalPreviousProjectionValid;
	RB_GLES3_PostBindTexture( 0, sceneColor );
	GL_SelectTexture( 1 );
	if ( depthValid ) {
		RB_GLES3_PostBindDepth( 1 );
	} else {
		globalImages->whiteImage->Bind();
	}
	RB_GLES3_PostBindTexture( 2, useHistory ? history : 0 );
	RB_GLES3_PostBindTexture( 3, useVelocity ? gles3MotionVectors.color : 0 );
	const float *projection = view->projectionMatrix;
	float jitter[2];
	R_TemporalPresentation_AppliedJitterUV( view, jitter );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_POST_0, 1.0f / Max( 1, sceneWidth ), 1.0f / Max( 1, sceneHeight ), static_cast<float>( outputWidth ),
		static_cast<float>( outputHeight ) );
	R_GLES3_SetParm( RP_POST_1, 1.0f / projection[0], 1.0f / projection[5], projection[8], projection[9] );
	R_GLES3_SetParm( RP_POST_2, view->temporalPreviousProjectInfo.x, view->temporalPreviousProjectInfo.y,
		view->temporalPreviousProjectInfo.z, view->temporalPreviousProjectInfo.w );
	R_GLES3_SetParm( RP_POST_3, projection[10], projection[14], jitter[0], jitter[1] );
	R_GLES3_SetParm( RP_POST_4, view->renderView.vieworg.x, view->renderView.vieworg.y, view->renderView.vieworg.z, 0.0f );
	R_GLES3_SetParm( RP_POST_8, view->temporalPreviousViewOrigin.x, view->temporalPreviousViewOrigin.y, view->temporalPreviousViewOrigin.z, 0.0f );
	for ( int i = 0; i < 3; i++ ) {
		const idVec3 &axis = view->renderView.viewaxis[i];
		const idVec3 &previousAxis = view->temporalPreviousViewAxis[i];
		R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_POST_5 + i ), axis.x, axis.y, axis.z, 0.0f );
		R_GLES3_SetParm( static_cast<gles3RenderParm_t>( RP_POST_9 + i ), previousAxis.x, previousAxis.y, previousAxis.z, 0.0f );
	}
	R_GLES3_SetParm( RP_POST_12, idMath::ClampFloat( 0.0f, 0.98f, frame.temporalFeedback ), idMath::ClampFloat( 0.0f, 2.0f, frame.temporalReactiveScale ),
		useHistory ? 1.0f : 0.0f, static_cast<float>( idMath::ClampInt( 0, 3, debugMode ) ) );
	R_GLES3_SetParm( RP_POST_13, useVelocity ? 1.0f : 0.0f, cameraValid ? 1.0f : 0.0f, depthValid ? 1.0f : 0.0f, captureRecenter ? 1.0f : 0.0f );
	float regions[TEMPORAL_MAX_REACTIVE_REGIONS][4];
	memset( regions, 0, sizeof( regions ) );
	if ( motionPolicy != NULL ) {
		const int count = idMath::ClampInt( 0, TEMPORAL_MAX_REACTIVE_REGIONS, motionPolicy->reactiveRegionCount );
		for ( int i = 0; i < count; i++ ) {
			const temporalReactiveRegion_t &region = motionPolicy->reactiveRegions[i];
			regions[i][0] = idMath::ClampFloat( 0.0f, 1.0f, region.x1 );
			regions[i][1] = idMath::ClampFloat( 0.0f, 1.0f, region.y1 );
			regions[i][2] = idMath::ClampFloat( 0.0f, 1.0f, region.x2 );
			regions[i][3] = idMath::ClampFloat( 0.0f, 1.0f, region.y2 );
		}
	}
	R_GLES3_SetParm( RP_POST_14, regions[0] );
	R_GLES3_SetParm( RP_POST_15, regions[1] );
	float screenEffects[8];
	AdvancedScreenSpaceCore_Pack( frame.advancedScreenSpace, screenEffects );
	R_GLES3_SetParm( RP_USER_0, screenEffects );
	R_GLES3_SetParm( RP_USER_1, screenEffects + 4 );
	R_GLES3_SetParm( RP_USER_2, 0.0f, 0.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_USER_3, sceneTransform );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	for ( int unit = 3; unit >= 1; unit-- ) {
		RB_GLES3_PostBindTexture( unit, 0 );
	}
	RB_GLES3_PostBindTexture( 0, 0 );
}

/*
====================
RB_GLES3_TemporalResolve

At the scene target's end, the scene still bound and its colour resolved into sceneColor (the scene's region of it:
sceneTransform, sceneWidth x sceneHeight at x, y): draw_common.cpp's RB_PresentBackendTemporalScene up to its
present. The image the frame shows is left in out (its texture, transform, the sharpening and the jitter a spatial
present takes back); false: the scene's region as it is, upscaled (r_screenFraction) by the present.
====================
*/
bool RB_GLES3_TemporalResolve( GLuint sceneColor, const float sceneTransform[4], int x, int y, int sceneWidth, int sceneHeight,
		int outputWidth, int outputHeight, gles3TemporalImage_t &out ) {
	const viewDef_t *view = backEnd.viewDef;
	memset( &out, 0, sizeof( out ) );
	const temporalPresentationFrameState_t &frame = R_TemporalPresentation_GetFrameState();
	const unsigned int generation = R_TemporalPresentation_HistoryGeneration();
	const bool captureFrame = tr.takingScreenshot || view->temporalCaptureFrame || frame.captureFrozen || frame.captureForcedNative;
	float jitter[2];
	R_TemporalPresentation_AppliedJitterUV( view, jitter );
	out.jitter[0] = jitter[0];
	out.jitter[1] = jitter[1];
	if ( R_GLES3_Program( GLES3_PROG_POST_TEMPORAL, 0 ) == NULL || R_GLES3_Program( GLES3_PROG_POST_TEMPORAL_PRESENT, 0 ) == NULL ) {
		RB_GLES3_RejectTemporalHistoryWrite( generation, captureFrame );
		R_TemporalPresentation_RecordResolve( TEMPORAL_RESOLVE_FALLBACK, "resolve program unavailable", -1 );
		return false;
	}
	RB_GLES3_PostCheckContext();

	// the scene's depth, the scene's size (the vector pass and the resolve read it): copied by the scene's end already,
	// before its samples were given up (RB_GLES3_EndSceneTarget)
	backEnd.currentDepthCopied = RB_GLES3_SceneDepthCopied()
		|| RB_GLES3_CopyFrameDepthToImage( globalImages->currentDepthImage, x, y, sceneWidth, sceneHeight );
	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	const int debugMode = idMath::ClampInt( 0, 3, frame.temporalDebugMode );

	// a capture, or temporal AA off with the screen space effects: a spatial resolve, no history
	const bool temporal = frame.temporalAARequested && view->temporalJitterEnabled && !captureFrame;
	if ( !temporal ) {
		RB_GLES3_ClearTemporalEntities();
		if ( !backEnd.currentDepthCopied || !RB_GLES3_PostTarget( gles3TemporalSpatial, outputWidth, outputHeight,
				GL_RGBA8, "temporal spatial" ) ) {
			R_TemporalPresentation_RecordResolve( TEMPORAL_RESOLVE_FALLBACK, "scene depth not current", -1 );
			return false;
		}
		RB_GLES3_PostBeginPass( gles3TemporalSpatial );
		RB_GLES3_DrawTemporalResolve( view, sceneColor, sceneTransform, sceneWidth, sceneHeight, outputWidth, outputHeight, 0, false,
			false, true, NULL, frame, 0 );
		out.texture = gles3TemporalSpatial.color;
		out.transform[0] = out.transform[1] = 1.0f;
		out.texelWidth = 1.0f / outputWidth;
		out.texelHeight = 1.0f / outputHeight;
		out.resolved = true;
		R_TemporalPresentation_RecordResolve( captureFrame ? TEMPORAL_RESOLVE_CAPTURE : TEMPORAL_RESOLVE_SPATIAL, NULL, -1 );
		return true;
	}
	if ( !backEnd.currentDepthCopied ) {
		RB_GLES3_RejectTemporalHistoryWrite( generation, false );
		R_TemporalPresentation_RecordResolve( TEMPORAL_RESOLVE_FALLBACK, "scene depth not current", -1 );
		return false;
	}

	// the history: read the one written last frame, write the other
	gles3TemporalHistory_t &h = gles3TemporalHistory;
	bool historyContinuous = h.valid && h.generation == generation && h.viewIdentity == view->temporalViewIdentity
		&& h.frame == backEnd.frameCount - 1 && view->temporalHistoryValid;
	if ( !RB_GLES3_EnsureTemporalHistory( outputWidth, outputHeight, generation, view->temporalViewIdentity ) ) {
		RB_GLES3_ClearTemporalEntities();
		R_TemporalPresentation_RecordResolve( TEMPORAL_RESOLVE_FALLBACK, "history target unavailable", -1 );
		return false;
	}
	if ( !h.valid ) {
		historyContinuous = false;
	}
	bool useHistory = historyContinuous && view->temporalPreviousProjectionValid && view->temporalHistoryGeneration == generation;
	if ( gles3TemporalNeedsReprime && gles3TemporalRejectedGeneration == generation ) {
		useHistory = false;
	} else if ( gles3TemporalNeedsReprime ) {
		gles3TemporalNeedsReprime = false;
		gles3TemporalRejectedGeneration = 0;
	}
	const int writeIndex = h.readIndex ^ 1;

	// the moving entities' vectors and the reactive channel, against last frame's matrices
	const bool transformHistoryMatches = useHistory && gles3TemporalEntitiesGeneration == generation
		&& gles3TemporalEntitiesViewIdentity == view->temporalViewIdentity && gles3TemporalEntitiesFrame == backEnd.frameCount - 1;
	if ( !transformHistoryMatches ) {
		gles3TemporalEntities[ gles3TemporalEntitiesCurrent ].num = 0;
	}
	bool velocityValid = false;
	bool velocityComplete = false;
	const bool velocityAttempted = useHistory && transformHistoryMatches;
	if ( velocityAttempted ) {
		gles3MotionViewState_t previous;
		if ( RB_GLES3_TemporalPreviousState( view, sceneWidth, sceneHeight, previous ) ) {
			velocityValid = RB_GLES3_DrawMotionVectors( view, sceneWidth, sceneHeight, previous,
				gles3TemporalEntities[ gles3TemporalEntitiesCurrent ], true, &velocityComplete );
		}
	}
	RB_GLES3_UpdateTemporalEntities( view, generation );
	temporalViewMotionPolicy_t motionPolicy = TemporalHistoryCore_BeginViewMotionPolicy();
	const bool perPixelOwnership = velocityValid && velocityComplete;
	const unsigned int exactDomains = perPixelOwnership
		? ( TemporalHistoryCore_MotionDomainBit( TEMPORAL_MOTION_DOMAIN_RIGID ) | TemporalHistoryCore_MotionDomainBit( TEMPORAL_MOTION_DOMAIN_SKINNED )
			| TemporalHistoryCore_MotionDomainBit( TEMPORAL_MOTION_DOMAIN_DEFORM ) | TemporalHistoryCore_MotionDomainBit( TEMPORAL_MOTION_DOMAIN_VIEW_MODEL ) )
		: 0u;
	if ( !R_ScenePackets_BuildTemporalViewMotionPolicy( view, exactDomains, motionPolicy, perPixelOwnership ) && useHistory ) {
		TemporalHistoryCore_AddReactiveRegion( motionPolicy, ~0u, 0.0f, 0.0f, 1.0f, 1.0f );
	}

	// the resolve into the history written this frame
	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, h.fbo[writeIndex] );
	static const GLenum color[1] = { GL_COLOR_ATTACHMENT0 };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, color );
	glViewport( 0, 0, outputWidth, outputHeight );
	const bool registerScene = sceneWidth != outputWidth || sceneHeight != outputHeight;
	RB_GLES3_DrawTemporalResolve( view, sceneColor, sceneTransform, sceneWidth, sceneHeight, outputWidth, outputHeight,
		h.texture[h.readIndex], useHistory, velocityValid, registerScene, &motionPolicy, frame, 0 );
	h.readIndex = writeIndex;
	h.frame = backEnd.frameCount;
	h.generation = generation;
	h.viewIdentity = view->temporalViewIdentity;
	h.valid = true;
	gles3TemporalNeedsReprime = false;
	gles3TemporalRejectedGeneration = 0;
	R_TemporalPresentation_RecordResolve( useHistory ? TEMPORAL_RESOLVE_HISTORY : TEMPORAL_RESOLVE_SEEDED, NULL,
		!velocityAttempted ? -1 : ( !velocityValid ? 0 : ( velocityComplete ? 2 : 1 ) ) );

	// r_temporalAADebug: the resolve's diagnostic drawn instead, from the same inputs
	if ( debugMode > 0 && RB_GLES3_PostTarget( gles3TemporalSpatial, outputWidth, outputHeight, GL_RGBA8, "temporal debug" ) ) {
		RB_GLES3_PostBeginPass( gles3TemporalSpatial );
		RB_GLES3_DrawTemporalResolve( view, sceneColor, sceneTransform, sceneWidth, sceneHeight, outputWidth, outputHeight,
			h.texture[writeIndex ^ 1], useHistory, velocityValid, registerScene, &motionPolicy, frame, debugMode );
		out.texture = gles3TemporalSpatial.color;
	} else {
		out.texture = h.texture[writeIndex];
		out.sharpness = R_TemporalPresentation_PresentSharpness();
	}
	out.transform[0] = out.transform[1] = 1.0f;
	out.texelWidth = 1.0f / outputWidth;
	out.texelHeight = 1.0f / outputHeight;
	out.resolved = true;
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: first temporal AA resolve drew (scene %dx%d, output %dx%d, %s)\n", sceneWidth, sceneHeight,
			outputWidth, outputHeight, velocityValid ? "with object vectors" : "camera only" );
	}
	return true;
}

/*
====================
RB_GLES3_TemporalResolveInto

The spatial resolve (screen space reflections and GI, no history, no vectors) drawn into the bound target over its
viewport, the scene's depth bound by the caller (RB_GLES3_PostReadDepthFrom): RB_GLES3_EndFrameTail's, the frame's own
colour and depth in place. What RB_GLES3_TemporalResolve's spatial branch draws into its target, which the present
then copied into the frame.
====================
*/
void RB_GLES3_TemporalResolveInto( GLuint sceneColor, const float sceneTransform[4], int width, int height ) {
	const viewDef_t *view = backEnd.viewDef;
	const temporalPresentationFrameState_t &frame = R_TemporalPresentation_GetFrameState();
	const bool captureFrame = tr.takingScreenshot || view->temporalCaptureFrame || frame.captureFrozen || frame.captureForcedNative;
	RB_GLES3_PostCheckContext();
	RB_GLES3_ClearTemporalEntities();
	RB_GLES3_DrawTemporalResolve( view, sceneColor, sceneTransform, width, height, width, height, 0, false, false, true, NULL, frame, 0 );
	R_TemporalPresentation_RecordResolve( captureFrame ? TEMPORAL_RESOLVE_CAPTURE : TEMPORAL_RESOLVE_SPATIAL, NULL, -1 );
}

/*
====================
RB_GLES3_TemporalPresent

The view's region of the frame (bound, its viewport and scissor set): the image with its sharpening, or the scene's
region (temporal AA's fallback: its jitter taken back).
====================
*/
// the scene target's end done: the tail's targets back to the pool
void RB_GLES3_TemporalRelease( void ) {
	RB_GLES3_PostReleaseTarget( gles3TemporalSpatial );
	RB_GLES3_PostReleaseTarget( gles3MotionVectors );
}

void RB_GLES3_TemporalPresent( const gles3TemporalImage_t &image ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_TEMPORAL_PRESENT, 0 );
	if ( program == NULL ) {
		return;
	}
	RB_GLES3_PostBindTexture( 0, image.texture );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_POST_0, image.resolved ? 0.0f : image.jitter[0], image.resolved ? 0.0f : image.jitter[1], 0.0f, 0.0f );
	R_GLES3_SetParm( RP_POST_1, idMath::ClampFloat( 0.0f, 1.0f, image.sharpness ), 0.0f, image.texelWidth, image.texelHeight );
	R_GLES3_SetParm( RP_POST_2, image.transform );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	RB_GLES3_PostBindTexture( 0, 0 );
}

/*
===============================================================================

	The underwater view

===============================================================================
*/

/*
====================
RB_UnderwaterViewAvailable

Asked from the game's thread (idRenderSystem::SetUnderwaterView): no GL. PREY's game library never asks; the
renderer draws the view when a game does.
====================
*/
bool RB_UnderwaterViewAvailable( void ) {
	return !r_skipPostProcess.GetBool() && r_underwater.GetBool();
}

/*
====================
RB_GLES3_Underwater

draw_common.cpp's RB_STD_Underwater: the last thing that touches the world, after its glow, before the HUD; the
view's colour and depth copied, underwater.fs over the view.
====================
*/
void RB_GLES3_Underwater( void ) {
	const viewDef_t *view = backEnd.viewDef;
	if ( view == NULL ) {
		return;
	}
	const float amount = idMath::ClampFloat( 0.0f, 1.0f, view->underwaterAmount );
	if ( amount <= 0.001f || !RB_UnderwaterViewAvailable() || !RB_GLES3_PostSceneView( view ) ) {
		return;
	}
	const int viewWidth = view->viewport.x2 - view->viewport.x1 + 1;
	const int viewHeight = view->viewport.y2 - view->viewport.y1 + 1;
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_UNDERWATER, 0 );
	if ( viewWidth <= 0 || viewHeight <= 0 || program == NULL ) {
		return;
	}
	RB_GLES3_PostCheckContext();
	if ( !backEnd.currentDepthCopied ) {
		RB_GLES3_CaptureCurrentDepth();
	}
	gles3PostScene_t scene;
	if ( !RB_GLES3_PostCopyScene( view, viewWidth, viewHeight, scene ) ) {
		return;
	}
	RB_GLES3_PostBeginView( view, viewWidth, viewHeight );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	RB_GLES3_PostBindScene( scene, 0 );
	const bool hasDepth = backEnd.currentDepthCopied;
	if ( hasDepth ) {
		GL_SelectTexture( 1 );
		globalImages->currentDepthImage->Bind();
	} else {
		RB_GLES3_PostBindScene( scene, 1 );
	}
	// uv over the scene texture as the GL module's (texScale its share of it); the depth image is the view's size, the
	// copy's scale 1 too
	R_GLES3_SetParm( RP_TEXMATRIX_S, scene.scaleS, scene.scaleT, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_POST_0, 1.0f / scene.textureWidth, 1.0f / scene.textureHeight, scene.scaleS, scene.scaleT );
	R_GLES3_SetParm( RP_POST_1, view->projectionMatrix[10], view->projectionMatrix[14], amount, view->floatTime );
	R_GLES3_SetParm( RP_POST_2, idMath::ClampFloat( 0.0f, 1.0f, view->underwaterTint.x ), idMath::ClampFloat( 0.0f, 1.0f, view->underwaterTint.y ),
		idMath::ClampFloat( 0.0f, 1.0f, view->underwaterTint.z ), 0.0f );
	R_GLES3_SetParm( RP_POST_3, Max( 1.0f, view->underwaterFogDistance * Max( 0.01f, r_underwaterVisibility.GetFloat() ) ),
		hasDepth && scene.scaleS == 1.0f && scene.scaleT == 1.0f ? 1.0f : 0.0f, static_cast<float>( viewWidth ) / viewHeight, 0.0f );
	R_GLES3_SetParm( RP_POST_4, idMath::ClampFloat( 0.0f, 4.0f, r_underwaterWarp.GetFloat() ) * 0.0035f,
		idMath::ClampFloat( 0.0f, 4.0f, r_underwaterBlur.GetFloat() ), idMath::ClampFloat( 0.0f, 2.0f, r_underwaterEdgeSoften.GetFloat() ),
		idMath::ClampFloat( 0.0f, 0.5f, r_underwaterCaustics.GetFloat() ) );
	R_GLES3_SetParm( RP_POST_5, idMath::ClampFloat( 0.0f, 4.0f, r_underwaterBloom.GetFloat() ),
		idMath::ClampFloat( 0.0f, 4.0f, r_underwaterAberration.GetFloat() ), idMath::ClampFloat( 0.0f, 2.0f, r_underwaterParticles.GetFloat() ), 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	RB_GLES3_PostBindTexture( 1, 0 );
	GL_SelectTexture( 0 );
	RB_GLES3_PostReleaseTarget( gles3SceneCopy );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
	RB_GLES3_InvalidateGeometryState();
	backEnd.currentRenderCopied = false;
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: first underwater view pass drew\n" );
	}
}

/*
===============================================================================

	Volumetric lighting

===============================================================================
*/

struct gles3VolumetricLight_t {
	const viewLight_t *			vLight;
	volumetricLightRecord_t		record;
	volumetricLightOutcome_t	outcome;
	int							shadowKind;		// RB_GLES3_LightShadowKind
	float						priority;
	int							scissor[4];
	bool						haze;
	bool						fog;
	bool						drawn;
};

// plain data and heap arrays: nothing for exit() to destroy
struct gles3VolumetricView_t {
	const viewDef_t *			view;
	int							frame;
	bool						active;
	bool						fogPending;
	volumetricViewSettings_t	settings;
	volumetricViewStats_t		stats;
	int							sceneX;			// the view in the bound target (tile offset included)
	int							sceneY;
	int							sceneWidth;
	int							sceneHeight;
	int							targetWidth;
	int							targetHeight;
	float						clipToWorld[16];
	float						eye[4];
	float						viewForward[4];
	float						depthRow[4];
	float						rayScale[4];
	volumetricFogVolume_t		fog[VOLUMETRIC_MAX_FOG_VOLUMES];
	int							fogCount;
	bool						scatterDrawn;
	bool						fogDrawn;
};
static gles3VolumetricView_t	gles3Vol;
static gles3PostTarget_t		gles3VolScatter;
static gles3PostTarget_t		gles3VolFog;
static gles3VolumetricLight_t *	gles3VolLights = NULL;
static int						gles3VolLightCapacity = 0;
static int *					gles3VolOrder = NULL;

static void RB_GLES3_VolumetricRelease( void ) {
	RB_GLES3_PostReleaseTarget( gles3VolScatter );
	RB_GLES3_PostReleaseTarget( gles3VolFog );
	gles3Vol.active = false;
	gles3Vol.fogPending = false;
}

// draw_volumetric.cpp's RB_Volumetric_TargetScissor: a view rectangle in the target's texels
static void RB_GLES3_VolumetricScissor( int x1, int y1, int x2, int y2 ) {
	const int divisor = Max( 1, gles3Vol.settings.resolutionDivisor );
	const int tx1 = x1 / divisor;
	const int ty1 = y1 / divisor;
	const int tx2 = Min( gles3Vol.targetWidth - 1, ( x2 + divisor - 1 ) / divisor );
	const int ty2 = Min( gles3Vol.targetHeight - 1, ( y2 + divisor - 1 ) / divisor );
	glScissor( tx1, ty1, Max( 0, tx2 - tx1 + 1 ), Max( 0, ty2 - ty1 + 1 ) );
}

// a light's march program and its shadow map bound (RB_GLES3_BindLightShadowMap: the atlas on unit 8, world rows)
static gles3Program_t *RB_GLES3_VolumetricLightProgram( const gles3VolumetricLight_t &light ) {
	int variant = 0;
	if ( light.shadowKind != 0 && gles3Vol.settings.debug != 2 ) {
		// the march shows no r_shadowMapDebugMode view: its bit off, one program per kind
		variant = RB_GLES3_BindLightShadowMap( light.vLight, false ) & ~GLES3_VAR_SHADOW_DEBUG;
		if ( variant == GLES3_VAR_PROGRAM_A ) {
			RB_GLES3_SetWorldShadowRows();
		}
		R_GLES3_SetParm( RP_LOCAL_LIGHT_ORIGIN, light.record.origin );
	}
	return R_GLES3_Program( GLES3_PROG_POST_VOLUMETRIC_INJECT, variant );
}

// draw_volumetric.cpp's RB_Volumetric_UploadViewUniforms
static void RB_GLES3_VolumetricViewParms( void ) {
	float params0[4], params1[4];
	R_Volumetric_PackViewParams( gles3Vol.settings, params0, params1 );
	R_GLES3_SetMatrixRows( RP_POST_0, gles3Vol.clipToWorld );
	R_GLES3_SetParm( RP_POST_4, gles3Vol.eye );
	R_GLES3_SetParm( RP_POST_5, gles3Vol.viewForward );
	R_GLES3_SetParm( RP_POST_6, 1.0f / gles3Vol.sceneWidth, 1.0f / gles3Vol.sceneHeight,
		static_cast<float>( gles3Vol.settings.resolutionDivisor ), 0.0f );
	R_GLES3_SetParm( RP_POST_8, params1 );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
}

// draw_volumetric.cpp's RB_Volumetric_DrawStages: one march a stage
static void RB_GLES3_VolumetricStages( gles3Program_t *program, const volumetricLightRecord_t &record, const float colorScale[4],
		float fogExtinction, int &passes ) {
	for ( int i = 0; i < record.stageCount; i++ ) {
		const volumetricLightStage_t &stage = record.stages[i];
		GL_SelectTexture( 1 );
		( stage.image != NULL ? stage.image : globalImages->whiteImage )->Bind();
		R_GLES3_SetParm( RP_USER_0, fogExtinction, stage.hasMatrix ? 1.0f : 0.0f, 0.0f, 0.0f );
		R_GLES3_SetParm( RP_USER_2, stage.projectS );
		R_GLES3_SetParm( RP_USER_3, stage.projectT );
		R_GLES3_SetParm( RP_USER_4, stage.projectQ );
		R_GLES3_SetParm( RP_USER_5, stage.falloff );
		R_GLES3_SetParm( RP_USER_6, stage.color[0] * colorScale[0], stage.color[1] * colorScale[1], stage.color[2] * colorScale[2], 1.0f );
		R_GLES3_UseProgram( program );
		RB_GLES3_DrawFullscreenTriangle();
		passes++;
	}
}

// the light's common march state: its program, depth, falloff, origin
static gles3Program_t *RB_GLES3_VolumetricBeginLight( const gles3VolumetricLight_t &light ) {
	gles3Program_t *program = RB_GLES3_VolumetricLightProgram( light );
	if ( program == NULL ) {
		return NULL;
	}
	RB_GLES3_PostBindTexture( 0, gles3SSAODepth.color );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE );
	GL_SelectTexture( 2 );
	( light.record.falloffImage != NULL ? light.record.falloffImage : globalImages->whiteImage )->Bind();
	R_GLES3_SetParm( RP_USER_1, light.record.origin );
	return program;
}

// a target of the march, bound and cleared on its first light
static bool RB_GLES3_VolumetricTarget( gles3PostTarget_t &target, const char *owner ) {
	// the composites read the colour alone, its light sums past 1: R11F_G11F_B10F (the bytes of RGBA8), RGBA8 where the
	// context does not render into it
	const bool packed = R_GLES3_PackedFloatTargetAvailable();
	if ( !RB_GLES3_PostTarget( target, gles3Vol.targetWidth, gles3Vol.targetHeight, packed ? GL_R11F_G11F_B10F : GL_RGBA8, owner ) ) {
		if ( packed ) {
			R_GLES3_RefusePackedFloatTarget();
			RB_GLES3_PostReleaseTarget( target );
			return RB_GLES3_VolumetricTarget( target, owner );
		}
		return false;
	}
	glViewport( 0, 0, gles3Vol.targetWidth, gles3Vol.targetHeight );
	glDisable( GL_SCISSOR_TEST );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	glClear( GL_COLOR_BUFFER_BIT );
	glEnable( GL_SCISSOR_TEST );
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS );
	return true;
}

static int RB_GLES3_CompareVolumetricPriority( const void *a, const void *b ) {
	const float pa = gles3VolLights[ *static_cast<const int *>( a ) ].priority;
	const float pb = gles3VolLights[ *static_cast<const int *>( b ) ].priority;
	return pa > pb ? -1 : pa < pb ? 1 : 0;
}

/*
====================
RB_GLES3_PrepareVolumetric

Before the view's pass, after its shadow maps (gles3_Backend.cpp): the view's settings and fog volumes, every
interaction light classified as draw_volumetric.cpp's RB_Volumetric_GL_InjectLight does (shadow mapped lights in order,
then the unshadowed by priority inside the r_volumetricMaxLights budget), the haze marches into one target, the
marches through fog volumes into the other.
====================
*/
void RB_GLES3_PrepareVolumetric( void ) {
	RB_GLES3_PostCheckContext();
	RB_GLES3_VolumetricRelease();
	const viewDef_t *view = backEnd.viewDef;
	if ( view == NULL || view->viewEntitys == NULL ) {
		return;
	}
	const char *decline = r_skipPostProcess.GetBool() ? "post-process-skipped"
		: view->viewport.x2 < view->viewport.x1 || view->viewport.y2 < view->viewport.y1 ? "empty-viewport"
		: backEnd.renderTexture != NULL ? "render-texture"
		: !R_GLES3_FloatFrameAvailable() ? "float-targets-unavailable"
		: R_GLES3_Program( GLES3_PROG_POST_VOLUMETRIC_COMPOSITE, 0 ) == NULL ? "program-unavailable" : NULL;
	gles3VolumetricView_t &state = gles3Vol;
	memset( &state, 0, sizeof( state ) );
	state.view = view;
	state.frame = backEnd.frameCount;
	R_Volumetric_BuildViewSettings( view, decline, state.settings );
	R_Volumetric_BeginViewStats( state.stats, state.settings, view );
	if ( !state.settings.active ) {
		if ( state.settings.requested ) {
			R_Volumetric_PublishViewStats( "GLES3", state.stats );
		}
		return;
	}
	state.sceneX = RB_TileOffsetX() + view->viewport.x1;
	state.sceneY = RB_TileOffsetY() + view->viewport.y1;
	state.sceneWidth = view->viewport.x2 - view->viewport.x1 + 1;
	state.sceneHeight = view->viewport.y2 - view->viewport.y1 + 1;
	R_Volumetric_TargetExtent( state.settings, state.sceneWidth, state.sceneHeight, state.targetWidth, state.targetHeight );
	if ( !R_Volumetric_ViewTransforms( view, state.clipToWorld, state.eye, state.viewForward, state.depthRow, state.rayScale ) ) {
		state.stats.declineReason = "singular-projection";
		R_Volumetric_PublishViewStats( "GLES3", state.stats );
		return;
	}
	state.fogCount = R_Volumetric_CollectFogVolumes( view, state.settings, state.fog, state.stats.fogVolumesDark );
	state.stats.fogVolumes = state.fogCount;

	// the view's world depth: the rays end there, and the composite takes each pixel's distance and its depth test from
	// it, so at the view's size whatever the march's (r_volumetricResolution). Smaller, on the hardware stand against the
	// full size: a half size depth left dark lines along every edge (pixels taking the fog of the surface across the
	// edge) and stepped thin rails; a quarter twice as wide. The SSAO's pass when it asks the same size
	const int depthDivisor = 1;
	const int depth = RB_GLES3_EnsureWorldDepth( view, Max( 1, ( state.sceneWidth + depthDivisor - 1 ) / depthDivisor ),
		Max( 1, ( state.sceneHeight + depthDivisor - 1 ) / depthDivisor ) );
	if ( depth <= 0 ) {
		if ( depth < 0 ) {
			RB_GLES3_BindViewTarget();
		}
		state.stats.declineReason = depth < 0 ? "depth-unavailable" : "no-world-depth";
		R_Volumetric_PublishViewStats( "GLES3", state.stats );
		return;
	}
	state.active = true;

	// the lights, classified
	RB_DetermineLightScale();
	int numLights = 0;
	for ( const viewLight_t *vLight = view->viewLights; vLight != NULL; vLight = vLight->next ) {
		numLights++;
	}
	if ( gles3VolLightCapacity < numLights ) {
		if ( gles3VolLights != NULL ) {
			Mem_Free( gles3VolLights );
			Mem_Free( gles3VolOrder );
		}
		gles3VolLightCapacity = Max( numLights, Max( 64, gles3VolLightCapacity * 2 ) );
		gles3VolLights = static_cast<gles3VolumetricLight_t *>( Mem_Alloc( gles3VolLightCapacity * sizeof( gles3VolumetricLight_t ), MA_RENDER ) );
		gles3VolOrder = static_cast<int *>( Mem_Alloc( gles3VolLightCapacity * sizeof( int ), MA_RENDER ) );
	}
	int count = 0;
	int budgetUsed = 0;
	int deferredCount = 0;
	for ( const viewLight_t *vLight = view->viewLights; vLight != NULL; vLight = vLight->next ) {
		if ( vLight->scissorRect.IsEmpty() ) {
			continue;
		}
		gles3VolumetricLight_t &light = gles3VolLights[count];
		memset( &light, 0, sizeof( light ) );
		light.vLight = vLight;
		if ( !R_Volumetric_BuildLightRecord( vLight, backEnd.lightScale, backEnd.overBright, light.record ) ) {
			if ( vLight->lightShader != NULL && !vLight->lightShader->IsAmbientLight() ) {
				R_Volumetric_CountOutcome( state.stats, VOLUMETRIC_LIGHT_SKIPPED_NO_STAGE );
			}
			continue;
		}
		light.shadowKind = RB_GLES3_LightShadowKind( vLight );
		const volumetricShadowKind_t kind = light.shadowKind == 1 ? VOLUMETRIC_SHADOW_PROJECTED
			: light.shadowKind == 2 ? VOLUMETRIC_SHADOW_POINT : VOLUMETRIC_SHADOW_NONE;
		const bool stencilShadowed = kind == VOLUMETRIC_SHADOW_NONE && r_shadows.GetBool()
			&& ( vLight->globalShadows != NULL || vLight->localShadows != NULL );
		const bool mapExpected = kind == VOLUMETRIC_SHADOW_NONE && !stencilShadowed && r_shadows.GetBool() && vLight->shadowMapFade < 0.999f
			&& vLight->lightShader->LightCastsShadows() && vLight->shadowMapCasterCount > 0;
		const bool deferred = kind == VOLUMETRIC_SHADOW_NONE || state.settings.debug == 2;
		light.outcome = R_Volumetric_ClassifyLight( state.settings, view, light.record, kind, stencilShadowed, mapExpected,
			deferred ? 0 : budgetUsed );
		if ( !R_Volumetric_OutcomeScatters( light.outcome ) ) {
			R_Volumetric_CountOutcome( state.stats, light.outcome );
			continue;
		}
		light.scissor[0] = vLight->scissorRect.x1;
		light.scissor[1] = vLight->scissorRect.y1;
		light.scissor[2] = vLight->scissorRect.x2;
		light.scissor[3] = vLight->scissorRect.y2;
		light.haze = state.settings.scattering > 0.0f && light.record.hazeScale > 0.0f;
		for ( int f = 0; f < state.fogCount && !light.fog; f++ ) {
			float bMin[4], bMax[4], cScale[4];
			int sc[4];
			light.fog = R_Volumetric_FogPass( state.settings, light.record, light.scissor, state.fog[f], bMin, bMax, sc, cScale );
		}
		if ( !light.haze && !light.fog ) {
			R_Volumetric_CountOutcome( state.stats, VOLUMETRIC_LIGHT_SKIPPED_NO_STAGE );
			continue;
		}
		light.priority = R_Volumetric_LightPriority( view, vLight, light.record,
			light.outcome == VOLUMETRIC_LIGHT_SHADOW_MAPPED ? VOLUMETRIC_SHADOW_PROJECTED : VOLUMETRIC_SHADOW_NONE );
		if ( deferred ) {
			light.drawn = false;
			deferredCount++;
		} else {
			light.drawn = true;		// admitted in light order, as the GL module marches it at once
			budgetUsed++;
		}
		count++;
	}
	// the unshadowed lights by priority inside what is left of the budget
	int numDeferred = 0;
	for ( int i = 0; i < count; i++ ) {
		if ( !gles3VolLights[i].drawn ) {
			gles3VolOrder[ numDeferred++ ] = i;
		}
	}
	const int remaining = state.settings.maxLights > 0 ? Max( 0, state.settings.maxLights - budgetUsed ) : numDeferred;
	if ( state.settings.maxLights > 0 && numDeferred > remaining ) {
		qsort( gles3VolOrder, numDeferred, sizeof( int ), RB_GLES3_CompareVolumetricPriority );
		for ( int i = remaining; i < numDeferred; i++ ) {
			R_Volumetric_CountOutcome( state.stats, VOLUMETRIC_LIGHT_SKIPPED_BUDGET );
		}
		numDeferred = remaining;
	}
	for ( int i = 0; i < numDeferred; i++ ) {
		gles3VolLights[ gles3VolOrder[i] ].drawn = true;
	}

	// the marches: every haze into the scattering target, then every fog volume's into the fog target
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	float params0[4], params1[4], params2[4];
	R_Volumetric_PackViewParams( state.settings, params0, params1 );
	bool any = false;
	bool marched[2] = { false, false };
	for ( int target = 0; target < 2; target++ ) {
		bool bound = false;
		for ( int i = 0; i < count; i++ ) {
			gles3VolumetricLight_t &light = gles3VolLights[i];
			if ( !light.drawn || ( target == 0 ? !light.haze : !light.fog ) ) {
				continue;
			}
			if ( !bound ) {
				if ( !RB_GLES3_VolumetricTarget( target == 0 ? gles3VolScatter : gles3VolFog, target == 0 ? "volumetric haze" : "volumetric fog" ) ) {
					break;
				}
				bound = true;
				any = true;
			}
			gles3Program_t *program = RB_GLES3_VolumetricBeginLight( light );
			if ( program == NULL ) {
				continue;
			}
			RB_GLES3_VolumetricViewParms();
			if ( target == 0 ) {
				float hazeParams0[4];
				memcpy( hazeParams0, params0, sizeof( hazeParams0 ) );
				R_Volumetric_PackMediumParams( state.settings, light.record, NULL, hazeParams0, params2 );
				R_GLES3_SetParm( RP_POST_7, hazeParams0 );
				R_GLES3_SetParm( RP_POST_9, params2 );
				R_GLES3_SetParm( RP_USER_7, light.record.boundsMin );
				R_GLES3_SetParm( RP_TEXGEN_0_S, light.record.boundsMax );
				RB_GLES3_VolumetricScissor( light.scissor[0], light.scissor[1], light.scissor[2], light.scissor[3] );
				static const float oneScale[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
				RB_GLES3_VolumetricStages( program, light.record, oneScale, 0.0f, state.stats.passes );
				marched[0] = true;
			} else {
				for ( int f = 0; f < state.fogCount; f++ ) {
					const volumetricFogVolume_t &fog = state.fog[f];
					float boundsMin[4], boundsMax[4], colorScale[4];
					int scissor[4];
					if ( !R_Volumetric_FogPass( state.settings, light.record, light.scissor, fog, boundsMin, boundsMax, scissor, colorScale ) ) {
						continue;
					}
					float fogParams0[4], fogParams2[4];
					memcpy( fogParams0, params0, sizeof( fogParams0 ) );
					R_Volumetric_PackMediumParams( state.settings, light.record, &fog, fogParams0, fogParams2 );
					R_GLES3_SetParm( RP_POST_7, fogParams0 );
					R_GLES3_SetParm( RP_POST_9, fogParams2 );
					R_GLES3_SetParm( RP_POST_10, fog.projectS );
					R_GLES3_SetParm( RP_POST_11, fog.projectT );
					R_GLES3_SetParm( RP_POST_12, fog.projectQ );
					R_GLES3_SetParm( RP_POST_13, fog.falloff );
					R_GLES3_SetParm( RP_POST_14, fog.fogPlane );
					R_GLES3_SetParm( RP_POST_15, fog.edgeFadeInv );
					R_GLES3_SetParm( RP_USER_7, boundsMin );
					R_GLES3_SetParm( RP_TEXGEN_0_S, boundsMax );
					RB_GLES3_VolumetricScissor( scissor[0], scissor[1], scissor[2], scissor[3] );
					RB_GLES3_VolumetricStages( program, light.record, colorScale, fog.extinction, state.stats.fogPasses );
					marched[1] = true;
				}
			}
		}
	}
	for ( int i = 0; i < count; i++ ) {
		if ( gles3VolLights[i].drawn ) {
			R_Volumetric_CountScattered( state.stats, gles3VolLights[i].outcome, gles3VolLights[i].record );
		}
	}
	state.scatterDrawn = marched[0];
	state.fogDrawn = marched[1];
	for ( int unit = 2; unit >= 0; unit-- ) {
		RB_GLES3_PostBindTexture( unit, 0 );
	}
	R_BindUntrackedTextureUnit( 8, GL_TEXTURE_2D, 0 );
	GL_SelectTexture( 0 );

	// back to the view's target
	if ( any || depth == 1 ) {
		RB_GLES3_BindViewTarget();
	}
	glEnable( GL_SCISSOR_TEST );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
	backEnd.currentSpace = NULL;
	backEnd.currentScissor.Clear();
	backEnd.glState.faceCulling = -1;
	backEnd.glState.forceGlState = true;
	RB_GLES3_InvalidateGeometryState();
}

// draw_volumetric.cpp's RB_Volumetric_DrawComposite over the view (bound): the haze or, additive, the fog's
static void RB_GLES3_VolumetricDrawComposite( const gles3PostTarget_t &scatter, bool hasScatter, bool additive ) {
	gles3VolumetricView_t &state = gles3Vol;
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_VOLUMETRIC_COMPOSITE, 0 );
	if ( program == NULL ) {
		return;
	}
	const viewDef_t *view = state.view;
	RB_GLES3_PostBeginView( view, state.sceneWidth, state.sceneHeight );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	glDepthRangef( 0.0f, 1.0f );
	if ( additive ) {
		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS );
	} else if ( state.settings.debug != 0 ) {
		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS );
	} else {
		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_SRC_ALPHA | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS );
	}
	float params0[4], params1[4];
	R_Volumetric_PackViewParams( state.settings, params0, params1 );
	const float compositeLimit = state.settings.totalLimit > 0.0f
		? ( additive ? Max( state.settings.totalLimit, 1.0f ) : state.settings.totalLimit ) : 0.0f;
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_POST_0, state.depthRow );
	R_GLES3_SetParm( RP_POST_1, state.rayScale );
	R_GLES3_SetParm( RP_POST_2, static_cast<float>( state.sceneWidth ), static_cast<float>( state.sceneHeight ),
		static_cast<float>( state.targetWidth ), static_cast<float>( state.targetHeight ) );
	R_GLES3_SetParm( RP_POST_3, static_cast<float>( state.sceneX ), static_cast<float>( state.sceneY ), 0.0f, 0.0f );
	R_GLES3_SetParm( RP_POST_4, params0 );
	R_GLES3_SetParm( RP_POST_5, hasScatter ? 1.0f : 0.0f, compositeLimit, ( additive || state.settings.debug != 0 ) ? 1.0f : 0.0f,
		static_cast<float>( state.settings.resolutionDivisor ) );
	R_GLES3_SetParm( RP_POST_6, view->projectionMatrix[10], view->projectionMatrix[14], 0.0f, 0.0f );
	RB_GLES3_PostBindTexture( 0, gles3SSAODepth.color );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE );
	RB_GLES3_PostBindTexture( 1, hasScatter ? scatter.color : 0 );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	RB_GLES3_PostBindTexture( 1, 0 );
	RB_GLES3_PostBindTexture( 0, 0 );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
	RB_GLES3_InvalidateGeometryState();
	backEnd.currentRenderCopied = false;
}

/*
====================
RB_GLES3_VolumetricComposite

After the opaque scene, its material passes and outlines, before the fog (draw_volumetric.cpp's
RB_Volumetric_GL_Composite): scene * transmittance + scattering on the view's tiles.
====================
*/
void RB_GLES3_VolumetricComposite( void ) {
	gles3VolumetricView_t &state = gles3Vol;
	if ( !state.active || state.view != backEnd.viewDef || state.frame != backEnd.frameCount ) {
		return;
	}
	if ( gles3WorldDepthView != state.view ) {
		state.stats.declineReason = "composite-unavailable";
		R_Volumetric_PublishViewStats( "GLES3", state.stats );
		RB_GLES3_VolumetricRelease();
		return;
	}
	RB_GLES3_VolumetricDrawComposite( gles3VolScatter, state.scatterDrawn && state.stats.passes > 0, false );
	state.stats.composited = true;
	state.stats.width = state.targetWidth;
	state.stats.height = state.targetHeight;
	RB_GLES3_PostReleaseTarget( gles3VolScatter );
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: first volumetric lighting composite drew (%d passes, %dx%d target)\n", state.stats.passes,
			state.targetWidth, state.targetHeight );
	}
	if ( state.fogDrawn && state.stats.fogPasses > 0 ) {
		state.fogPending = true;
		return;
	}
	R_Volumetric_PublishViewStats( "GLES3", state.stats );
	RB_GLES3_VolumetricRelease();
}

/*
====================
RB_GLES3_VolumetricCompositeFog

After the fog and the blend lights: the light scattered in the fog volumes, added.
====================
*/
void RB_GLES3_VolumetricCompositeFog( void ) {
	gles3VolumetricView_t &state = gles3Vol;
	if ( !state.fogPending || state.view != backEnd.viewDef ) {
		return;
	}
	state.fogPending = false;
	if ( gles3WorldDepthView == state.view ) {
		RB_GLES3_VolumetricDrawComposite( gles3VolFog, true, true );
		state.stats.fogComposited = true;
	}
	R_Volumetric_PublishViewStats( "GLES3", state.stats );
	RB_GLES3_VolumetricRelease();
}

// the view's end: its shared world depth and what the volumetric lighting held back to the pool
// (only the view's own: a view prepared ahead of its subviews keeps its targets through theirs, RB_GLES3_PrepareViewGroup)
void RB_GLES3_EndViewTargets( void ) {
	if ( ( gles3Vol.active || gles3Vol.fogPending ) && gles3Vol.view == backEnd.viewDef ) {
		RB_GLES3_VolumetricRelease();
	}
	if ( gles3WorldDepthView != NULL && gles3WorldDepthView == backEnd.viewDef ) {
		gles3WorldDepthView = NULL;
		RB_GLES3_PostReleaseTarget( gles3SSAODepth );
	}
}

/*
===============================================================================

	The cel world outline

===============================================================================
*/

// draw_common.cpp's RB_CelWorldDepthSurfFilter: world geometry only (model entities have their outline shells)
static bool RB_GLES3_CelWorldSurf( const drawSurf_t *surf ) {
	if ( surf == NULL || surf->space == NULL || surf->geo == NULL || surf->material == NULL ) {
		return false;
	}
	if ( ( surf->dsFlags & DSF_BSE_EFFECT ) != 0 || !R_CelSurfaceIsWorld( surf ) ) {
		return false;
	}
	const idMaterial *material = surf->material;
	if ( !material->IsDrawn() || material->Coverage() == MC_TRANSLUCENT ) {
		return false;
	}
	if ( material->GetSort() >= SS_POST_PROCESS || material->GetSort() == SS_SUBVIEW ) {
		return false;
	}
	return !material->HasGui() && !material->SuppressInSubview() && !RB_GLES3_SSAOSkyMaterial( material );
}

static bool RB_GLES3_CelWorldOutlineRequested( const viewDef_t *view ) {
	return !r_skipPostProcess.GetBool() && R_CelWorldOutlineEnabled() && RB_GLES3_PostSceneView( view )
		&& idMath::Fabs( view->projectionMatrix[0] ) > 0.00001f && idMath::Fabs( view->projectionMatrix[5] ) > 0.00001f;
}

/*
====================
RB_GLES3_PrepareCelWorldDepth

Before the view's pass (gles3_Backend.cpp, with the SSAO's): the world's depth alone, which the outline reads after the
bloom.
====================
*/
void RB_GLES3_PrepareCelWorldDepth( void ) {
	RB_GLES3_PostCheckContext();
	RB_GLES3_PostReleaseTarget( gles3CelWorldDepth );
	gles3CelWorldView = NULL;
	const viewDef_t *view = backEnd.viewDef;
	if ( !RB_GLES3_CelWorldOutlineRequested( view ) || R_GLES3_Program( GLES3_PROG_POST_CEL_WORLD_OUTLINE, 0 ) == NULL ) {
		return;
	}
	const int width = view->viewport.x2 - view->viewport.x1 + 1;
	const int height = view->viewport.y2 - view->viewport.y1 + 1;
	if ( width <= 0 || height <= 0 ) {
		return;
	}
	// at half the view's size a side: a quarter of the fragments and the depth stored (the ink keeps its width in view
	// pixels, at least one texel: RB_GLES3_CelWorldOutline reads it in its texels). Not a quarter: compared with the GL
	// module's outline on the hardware stand, its ink came out twice as thick, stepped on diagonals, and a floor seen
	// at a grazing angle got bars across it; at half it matches the full size's
	const int count = RB_GLES3_FilteredDepthPass( view, gles3CelWorldDepth, RB_GLES3_CelWorldSurf, Max( 1, ( width + 1 ) / 2 ),
		Max( 1, ( height + 1 ) / 2 ), "cel world depth" );
	if ( count == 0 ) {
		return;
	}
	// back to the view's target
	RB_GLES3_BindViewTarget();
	glEnable( GL_SCISSOR_TEST );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
	backEnd.currentSpace = NULL;
	backEnd.currentScissor.Clear();
	backEnd.glState.faceCulling = -1;
	backEnd.glState.forceGlState = true;
	RB_GLES3_InvalidateGeometryState();
	if ( count < 0 ) {
		RB_GLES3_PostReleaseTarget( gles3CelWorldDepth );
		return;
	}
	gles3CelWorldView = view;
	gles3CelWorldFrame = backEnd.frameCount;
}

/*
====================
RB_GLES3_CelWorldOutline

After the bloom and the tone mapping, before the post process stages: celoutline.fs over the view
(r_celShadingWorldDebug: the edge mask over black).
====================
*/
// the world's outlines are drawn over the view being drawn, by its depth
bool RB_GLES3_CelWorldOutlineWaits( void ) {
	return gles3CelWorldView != NULL && gles3CelWorldView == backEnd.viewDef && gles3CelWorldFrame == backEnd.frameCount;
}

void RB_GLES3_CelWorldOutline( void ) {
	const viewDef_t *view = backEnd.viewDef;
	if ( gles3CelWorldView == NULL || gles3CelWorldView != view || gles3CelWorldFrame != backEnd.frameCount ) {
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_POST_CEL_WORLD_OUTLINE, 0 );
	if ( program != NULL ) {
		const int width = view->viewport.x2 - view->viewport.x1 + 1;
		const int height = view->viewport.y2 - view->viewport.y1 + 1;
		RB_GLES3_PostBeginView( view, width, height );
		glDisable( GL_STENCIL_TEST );
		GL_Cull( CT_TWO_SIDED );
		glDepthRangef( 0.0f, 1.0f );
		const bool debug = r_celShadingWorldDebug.GetBool();
		if ( debug ) {
			static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
			RB_GLES3_FillViewport( black );
			GL_State( GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
		} else {
			GL_State( GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA );
		}
		RB_GLES3_PostBindTexture( 1, gles3CelWorldDepth.color );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE );
		const float *projection = view->projectionMatrix;
		idVec4 color;
		R_CelWorldOutlineColor( color );
		R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
		// the half size world depth (RB_GLES3_PrepareCelWorldDepth): its texels, the ink's radius in them
		R_GLES3_SetParm( RP_POST_0, 1.0f / gles3CelWorldDepth.width, 1.0f / gles3CelWorldDepth.height, 0.0f, 0.0f );
		R_GLES3_SetParm( RP_POST_1, 1.0f / projection[0], 1.0f / projection[5], projection[8], projection[9] );
		R_GLES3_SetParm( RP_POST_2, projection[10], projection[14], 0.0f, 0.0f );
		const float texelsPerPixel = static_cast<float>( gles3CelWorldDepth.width ) / static_cast<float>( width );
		R_GLES3_SetParm( RP_POST_3, Max( 1.0f, R_CelWorldOutlineWidth() * texelsPerPixel ), R_CelWorldOutlineDepthThreshold(),
			R_CelWorldOutlineNormalThreshold(), debug ? 1.0f : 0.0f );
		R_GLES3_SetParm( RP_POST_4, color.ToFloatPtr() );
		R_GLES3_UseProgram( program );
		RB_GLES3_DrawFullscreenTriangle();
		RB_GLES3_PostBindTexture( 1, 0 );
		GL_SelectTexture( 0 );
		glEnable( GL_STENCIL_TEST );
		GL_Cull( CT_FRONT_SIDED );
		RB_GLES3_InvalidateGeometryState();
		backEnd.currentRenderCopied = false;
		static bool logged = false;
		if ( !logged ) {
			logged = true;
			common->Printf( "GLES3: first cel world outline pass drew\n" );
		}
	}
	RB_GLES3_PostReleaseTarget( gles3CelWorldDepth );
	gles3CelWorldView = NULL;
}

/*
===============================================================================

	SMAA

===============================================================================
*/

// RenderSystem.cpp's R_ScenePostAAQuality: x edge mode (0 luma, 1 colour), y threshold, z search steps, w local
// contrast adaptation
static void RB_GLES3_SMAAQuality( float quality[4] ) {
	quality[0] = 0.0f;
	quality[1] = 0.10f;
	quality[2] = 8.0f;
	quality[3] = 2.0f;
	switch ( r_postAA.GetInteger() ) {
		case 2:	quality[2] = 16.0f; break;								// high
		case 3:	quality[1] = 0.05f; quality[2] = 32.0f; break;			// ultra
		case 4:	quality[0] = 1.0f; quality[2] = 16.0f; break;			// colour edges
		default: break;													// medium
	}
}

// the view's passes: view uv, and the source texture's coordinates of it (transform: xy scale, zw offset)
static void RB_GLES3_SMAAParms( const float transform[4], int width, int height ) {
	float quality[4];
	RB_GLES3_SMAAQuality( quality );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_POST_0, 1.0f / width, 1.0f / height, static_cast<float>( width ), static_cast<float>( height ) );
	R_GLES3_SetParm( RP_POST_1, transform );
	R_GLES3_SetParm( RP_POST_2, quality );
	// the scene holds display referred pixels: openQ4's "legacy perceptual LDR" source
	R_GLES3_SetParm( RP_POST_3, 0.0f, 2.2f, 0.0f, 0.0f );
}

// a pass whose program discards what it does not write: its target cleared, on the tile
static void RB_GLES3_PostBeginClearedPass( const gles3PostTarget_t &target ) {
	glViewport( 0, 0, target.width, target.height );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	glClear( GL_COLOR_BUFFER_BIT );
}

/*
====================
RB_GLES3_SMAAWeights

At the scene target's end, its colour resolved: the edges, then the blend weights, each into a target of the view's
size. False: no SMAA this frame (the view is blitted into the frame).
====================
*/
bool RB_GLES3_SMAAWeights( GLuint sceneColor, const float transform[4], int width, int height ) {
	gles3Program_t *edges = R_GLES3_Program( GLES3_PROG_POST_SMAA, 0 );
	gles3Program_t *weights = R_GLES3_Program( GLES3_PROG_POST_SMAA, GLES3_VAR_PROGRAM_A );
	idImage *area = globalImages->GetImage( "_smaaArea" );
	idImage *search = globalImages->GetImage( "_smaaSearch" );
	if ( edges == NULL || weights == NULL || R_GLES3_Program( GLES3_PROG_POST_SMAA, GLES3_VAR_PROGRAM_B ) == NULL
			|| area == NULL || search == NULL || width <= 0 || height <= 0 ) {
		static bool warned = false;
		if ( !warned ) {
			warned = true;
			common->Warning( "GLES3: r_postAA: the SMAA programs or lookup textures are unavailable; post AA is off" );
		}
		return false;
	}
	RB_GLES3_PostCheckContext();
	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	// the edges are .rg alone (written as ( edges, 0, 0 ), read as .rg)
	if ( !RB_GLES3_PostTarget( gles3SMAAEdges, width, height, GL_RG8, "smaa edges" ) ) {
		return false;
	}
	RB_GLES3_PostBeginClearedPass( gles3SMAAEdges );
	RB_GLES3_PostBindTexture( 0, sceneColor );
	RB_GLES3_SMAAParms( transform, width, height );
	R_GLES3_UseProgram( edges );
	RB_GLES3_DrawFullscreenTriangle();

	if ( !RB_GLES3_PostTarget( gles3SMAAWeightsTarget, width, height, GL_RGBA8, "smaa weights" ) ) {
		RB_GLES3_PostReleaseTarget( gles3SMAAEdges );
		return false;
	}
	RB_GLES3_PostBeginClearedPass( gles3SMAAWeightsTarget );
	RB_GLES3_PostBindTexture( 0, gles3SMAAEdges.color );
	GL_SelectTexture( 1 );
	area->Bind();
	GL_SelectTexture( 2 );
	search->Bind();
	R_GLES3_UseProgram( weights );
	RB_GLES3_DrawFullscreenTriangle();
	RB_GLES3_PostBindTexture( 2, 0 );
	RB_GLES3_PostBindTexture( 1, 0 );
	RB_GLES3_PostBindTexture( 0, 0 );
	RB_GLES3_PostReleaseTarget( gles3SMAAEdges );
	return true;
}

/*
====================
RB_GLES3_SMAABlend

The view's region of the frame (bound, its viewport and scissor set): the scene blended along its edges.
====================
*/
void RB_GLES3_SMAABlend( GLuint sceneColor, const float transform[4], int width, int height ) {
	gles3Program_t *blend = R_GLES3_Program( GLES3_PROG_POST_SMAA, GLES3_VAR_PROGRAM_B );
	if ( blend != NULL ) {
		RB_GLES3_PostBindTexture( 0, sceneColor );
		RB_GLES3_PostBindTexture( 1, gles3SMAAWeightsTarget.color );
		RB_GLES3_SMAAParms( transform, width, height );
		R_GLES3_UseProgram( blend );
		RB_GLES3_DrawFullscreenTriangle();
		RB_GLES3_PostBindTexture( 1, 0 );
		RB_GLES3_PostBindTexture( 0, 0 );
	}
	RB_GLES3_PostReleaseTarget( gles3SMAAWeightsTarget );
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		float quality[4];
		RB_GLES3_SMAAQuality( quality );
		common->Printf( "GLES3: first SMAA pass drew (r_postAA %d: %s edges, threshold %.2f, %d search steps)\n", r_postAA.GetInteger(),
			quality[0] > 0.5f ? "colour" : "luma", quality[1], static_cast<int>( quality[2] ) );
	}
}

/*
====================
R_GLES3_PrintHDRInfo

gfxInfo's line about the HDR path, as the GL module's RB_HDRPrintGfxInfo. The auto exposure lives on the GPU alone:
its luminance and adapted exposure are read back once, by the next frame's adaptation, and printed then.
====================
*/
void R_GLES3_PrintHDRInfo( void ) {
	const bool automatic = RB_GLES3_AutoExposureEnabled();
	common->Printf( "GLES3 HDR: scene target=%d (%s) toneMap=%d auto=%d exposure=%.7f%s\n",
		RB_GLES3_SceneTargetWanted() ? 1 : 0, RB_GLES3_SceneTargetActive() ? "drawing" : "idle", r_hdrToneMap.GetBool() ? 1 : 0,
		automatic ? 1 : 0, r_hdrExposure.GetFloat(), automatic ? " (times the adapted one: printed after the next frame)" : "" );
	if ( automatic ) {
		gles3ExposurePrintRequest = true;
	}
}

#endif /* OPR06_GLES3 */
