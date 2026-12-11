// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The GLES3 backend's seam into the renderer: what the kept front end and
	tr_backend.cpp (the frame driver: RB_ExecuteBackEndCommands, RB_SetBuffer,
	RB_SwapBuffers) call in the translation units this module leaves out
	(draw_arb2.cpp, draw_common.cpp, draw_pbr.cpp, draw_volumetric.cpp,
	tr_render.cpp, tr_rendertools.cpp), as upstream's GLES module does it
	(GLES/gles_Backend.cpp):

	- the view draw (RB_DrawView), with the bookkeeping of tr_render.cpp's;
	- the back buffer passes: resolution scale, colour mapping;
	- the CPU helpers of tr_render.cpp (texture matrices, light scale);
	- the debug lines, polygons and text of tr_rendertools.cpp;
	- "not taken" for the modern executor's, the ARB2 shadow map cache's
	  and the temporal presentation's calls, which never run on ES.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include <cstdint>

#include "gles3_local.h"
#include "../ShadowMapArb2Parity.h"
#include "../ModernShadowMaps.h"
#include "../GLStateCache.h"
#include "../simplex.h"	// the debug text's line font

#include "opr06_texture_cache.h"

/*
===============================================================================

	Init and shutdown

===============================================================================
*/

void R_ARB2_Init( void ) {
	glConfig.allowARB2Path = false;
	R_GLES3_Programs_Init();
	R_GLES3_Geometry_Init();
	common->Printf( "GLES3: PREY's OpenGL ES 3.0 tile renderer, GLSL ES 3.00 programs\n" );
}

static void RB_GLES3_DestroyResolutionScaleTarget( void );

// the context is still there: its objects are deleted
void RB_ShutdownScenePostProcess( void ) {
	RB_GLES3_DestroyResolutionScaleTarget();
	if ( glConfig.isInitialized ) {
		R_GLES3_Programs_PurgeGL();
	}
}

// GLimp_Shutdown: the context goes, its objects with it; the shader cache's writer stopped
void R_GLES3_ContextShutdown( void ) {
	R_GLES3_Programs_Shutdown();
	R_GLES3_Geometry_Shutdown();
}

/*
===============================================================================

	CPU helpers of tr_render.cpp

===============================================================================
*/

void RB_GetShaderTextureMatrix( const float *shaderRegisters, const textureStage_t *texture, float matrix[16] ) {
	matrix[0] = shaderRegisters[ texture->matrix[0][0] ];
	matrix[4] = shaderRegisters[ texture->matrix[0][1] ];
	matrix[8] = 0;
	matrix[12] = shaderRegisters[ texture->matrix[0][2] ];
	// scrolls kept from making huge texture values; center rotations and scales may still need more than 1
	if ( matrix[12] < -40 || matrix[12] > 40 ) {
		matrix[12] -= (int)matrix[12];
	}
	matrix[1] = shaderRegisters[ texture->matrix[1][0] ];
	matrix[5] = shaderRegisters[ texture->matrix[1][1] ];
	matrix[9] = 0;
	matrix[13] = shaderRegisters[ texture->matrix[1][2] ];
	if ( matrix[13] < -40 || matrix[13] > 40 ) {
		matrix[13] -= (int)matrix[13];
	}
	matrix[2] = 0;
	matrix[6] = 0;
	matrix[10] = 1;
	matrix[14] = 0;
	matrix[3] = 0;
	matrix[7] = 0;
	matrix[11] = 0;
	matrix[15] = 1;
}

/*
====================
RB_DetermineLightScale

How much the lighting must be scaled down to fit and multiplied back after
(backEnd.lightScale, backEnd.overBright).
====================
*/
void RB_DetermineLightScale( void ) {
	float max = 1.0f;
	for ( viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		if ( !vLight->localInteractions && !vLight->globalInteractions && !vLight->translucentInteractions ) {
			continue;
		}
		const idMaterial *shader = vLight->lightShader;
		const int numStages = shader->GetNumStages();
		for ( int i = 0; i < numStages; i++ ) {
			const shaderStage_t *stage = shader->GetStage( i );
			for ( int j = 0; j < 3; j++ ) {
				const float v = r_lightScale.GetFloat() * vLight->shaderRegisters[ stage->color.registers[j] ];
				if ( v > max ) {
					max = v;
				}
			}
		}
	}
	backEnd.pc.maxLightValue = max;
	if ( max <= tr.backEndRendererMaxLight ) {
		backEnd.lightScale = r_lightScale.GetFloat();
		backEnd.overBright = 1.0f;
	} else {
		backEnd.lightScale = r_lightScale.GetFloat() * tr.backEndRendererMaxLight / max;
		backEnd.overBright = max / tr.backEndRendererMaxLight;
	}
}

/*
======================
RB_BindVariableStageImage

A cinematic's frame decoded and uploaded once per frame serial (tr_render.cpp's)
======================
*/
static const idCinematic *	rb_lastCinematic = NULL;
static int					rb_lastCinematicSerial = 0;
static uint64_t				rb_lastCinematicStorageGeneration = 0;

void RB_BindVariableStageImage( const textureStage_t *texture, const float *shaderRegisters ) {
	( void )shaderRegisters;
	if ( !texture->cinematic ) {
		if ( texture->image ) {
			texture->image->Bind();
		}
		return;
	}
	if ( r_skipDynamicTextures.GetBool() ) {
		globalImages->defaultImage->Bind();
		return;
	}
	// offset by shaderParm[11]: no attempt to share identical cinematics in view or to skip frames
	const cinData_t cin = texture->cinematic->ImageForTime( (int)( 1000 * ( backEnd.viewDef->floatTime + backEnd.viewDef->renderView.shaderParms[11] ) ) );
	if ( !cin.image ) {
		globalImages->blackImage->Bind();
		return;
	}
	idImage *cinImage = globalImages->cinematicImage;
	const bool sameFrameResident = cin.frameSerial != 0
		&& texture->cinematic == rb_lastCinematic
		&& cin.frameSerial == rb_lastCinematicSerial
		&& cinImage->IsLoaded()
		&& cinImage->GetStorageGeneration() == rb_lastCinematicStorageGeneration
		&& cinImage->GetOpts().textureType == TT_2D
		&& cin.imageHeight != cin.imageWidth * 6;
	if ( !sameFrameResident ) {
		cinImage->UploadScratch( cin.image, cin.imageWidth, cin.imageHeight );
		rb_lastCinematic = texture->cinematic;
		rb_lastCinematicSerial = cin.frameSerial;
		rb_lastCinematicStorageGeneration = cinImage->GetStorageGeneration();
	}
	cinImage->Bind();
}

void GL_SelectTextureNoClient( int unit ) {
	GL_SelectTexture( unit );
}

/*
===============================================================================

	The view

===============================================================================
*/

static bool RB_GLES3_DrawSurfIsPreFog( const drawSurf_t *surf ) {
	return surf->material != NULL && surf->material->GetSort() < SS_MEDIUM;
}

static bool RB_GLES3_DrawSurfIsPostFog( const drawSurf_t *surf ) {
	return surf->material != NULL && surf->material->GetSort() >= SS_MEDIUM && surf->material->GetSort() < SS_POST_PROCESS;
}

static bool RB_GLES3_DrawSurfIsOrdered2D( const drawSurf_t *surf ) {
	return surf->material != NULL && surf->material->GetSort() < SS_POST_PROCESS;
}

static void RB_GLES3_RenderDebugTools( void );
void RB_GLES3_ResolveSceneResolutionScale( void );

// the root 3D view of a loaded map: the one gfxInfo's MSAA report describes
static bool RB_GLES3_IsMainSceneView( const viewDef_t *viewDef ) {
	if ( viewDef == NULL || viewDef->viewEntitys == NULL || ( viewDef->renderFlags & RF_PORTAL_SKY ) != 0 ) {
		return false;
	}
	if ( viewDef->isSubview || viewDef->superView != NULL || viewDef->subviewSurface != NULL || viewDef->renderView.viewID < 0 ) {
		return false;
	}
	if ( viewDef->renderWorld != NULL && viewDef->renderWorld->mapName.Length() == 0 ) {
		return false;
	}
	return !viewDef->isXraySubview;
}

static void RB_GLES3_DrawView( void ) {
	drawSurf_t **drawSurfs = (drawSurf_t **)&backEnd.viewDef->drawSurfs[0];
	const int numDrawSurfs = backEnd.viewDef->numDrawSurfs;
	backEnd.depthFunc = GLS_DEPTHFUNC_EQUAL;

	if ( RB_GLES3_IsMainSceneView( backEnd.viewDef ) && !tr.takingScreenshot && tr.tiledViewport[0] == 0 ) {
		idRenderTexture *sceneTarget = backEnd.renderTexture != NULL ? backEnd.renderTexture : R_GetDefaultRenderTarget();
		const idImage *sceneColor = sceneTarget != NULL && sceneTarget->GetNumColorImages() > 0
			? sceneTarget->GetColorImage( 0 ) : NULL;
		backEnd.mainSceneTargetContext = tr.glContextGeneration;
		backEnd.mainSceneTargetIsWindow = ( sceneTarget == NULL );
		backEnd.mainSceneTargetSamples = sceneColor != NULL ? Max( 0, sceneColor->GetOpts().numMSAASamples ) : 0;
	}

	RB_GLES3_InvalidateGeometryState();
	RB_GLES3_BeginDrawingView();
	RB_DetermineLightScale();

	// the depth pre-pass, then the lights
	RB_GLES3_FillDepthBuffer( drawSurfs, numDrawSurfs );
	RB_GLES3_DrawInteractions();
	glStencilFunc( GL_ALWAYS, 128, 255 );
	RB_GLES3_LightScale();

	if ( r_portalsDistanceCull.GetBool() && backEnd.viewDef->viewEntitys && backEnd.viewDef->renderWorld != NULL ) {
		backEnd.viewDef->renderWorld->RenderPortalFades();
	}

	// the material stages, the fog and blend lights between those under SS_MEDIUM and the others
	int processed = 0;
	while ( processed < numDrawSurfs && drawSurfs[processed]->material->GetSort() < SS_POST_PROCESS ) {
		processed++;
	}
	const bool ordered2DView = backEnd.viewDef->viewEntitys == NULL;
	if ( processed > 0 ) {
		RB_GLES3_DrawShaderPasses( drawSurfs, processed, ordered2DView ? RB_GLES3_DrawSurfIsOrdered2D : RB_GLES3_DrawSurfIsPreFog );
	}
	RB_GLES3_FogAllLights();
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
	if ( processed > 0 && !ordered2DView ) {
		RB_GLES3_DrawShaderPasses( drawSurfs, processed, RB_GLES3_DrawSurfIsPostFog );
	}

	// the post process stages, on a copy of the frame
	if ( processed < numDrawSurfs ) {
		RB_GLES3_DrawShaderPasses( drawSurfs + processed, numDrawSurfs - processed, NULL );
	}

	RB_GLES3_RenderDebugTools();
	RB_GLES3_ResolveSceneResolutionScale();
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	GL_Cull( CT_FRONT_SIDED );
}

void RB_DrawView( const void *data ) {
	const drawSurfsCommand_t *cmd = ( const drawSurfsCommand_t * )data;
	backEnd.viewDef = cmd->viewDef;
	// a SS_POST_PROCESS material needs a new copy of the screen
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
	if ( !backEnd.viewDef->numDrawSurfs ) {
		return;
	}
	// skips everything with models, assumed 3D views, and leaves 2D rendering visible
	if ( r_skipRender.GetBool() && backEnd.viewDef->viewEntitys ) {
		return;
	}
	backEnd.pc.c_surfaces += backEnd.viewDef->numDrawSurfs;
	RB_GLES3_DrawView();
}

// Raven's (Quake 4) special effects frame: PREY has none
void RB_DrawSpecialEffects( const void *data ) {
	( void )data;
}

/*
===============================================================================

	r_screenFraction: the cropped scene put back over the view, as upstream's
	GLES module does it (two blits through a target of the cropped size: a blit
	between overlapping regions of one framebuffer is undefined in ES 3.0)

===============================================================================
*/

static const int RB_RESOLUTION_SCALE_MODE_NEAREST = 3;
static GLuint gles3ScaleFbo = 0;
static GLuint gles3ScaleColor = 0;
static int gles3ScaleWidth = 0;
static int gles3ScaleHeight = 0;
static int gles3ScaleContextGeneration = -1;
static bool gles3ScaleUnavailable = false;

static void RB_GLES3_DestroyResolutionScaleTarget( void ) {
	const bool canDelete = glConfig.isInitialized && gles3ScaleContextGeneration == tr.glContextGeneration;
	if ( gles3ScaleFbo != 0 && canDelete ) {
		glDeleteFramebuffers( 1, &gles3ScaleFbo );
	}
	if ( gles3ScaleColor != 0 && canDelete ) {
		glDeleteRenderbuffers( 1, &gles3ScaleColor );
	}
	gles3ScaleFbo = 0;
	gles3ScaleColor = 0;
	gles3ScaleWidth = 0;
	gles3ScaleHeight = 0;
	gles3ScaleContextGeneration = -1;
	gles3ScaleUnavailable = false;
}

// refusing to resolve the crop must stop the front end pushing it: the scene would stay in the corner
static void RB_GLES3_AbandonResolutionScale( void ) {
	gles3ScaleUnavailable = true;
	tr.resolutionScaleSuppressed = true;
}

static bool RB_GLES3_EnsureResolutionScaleTarget( int width, int height ) {
	if ( gles3ScaleContextGeneration != tr.glContextGeneration ) {
		gles3ScaleFbo = 0;
		gles3ScaleColor = 0;
		gles3ScaleWidth = 0;
		gles3ScaleHeight = 0;
		gles3ScaleContextGeneration = tr.glContextGeneration;
	}
	if ( gles3ScaleFbo != 0 && gles3ScaleWidth == width && gles3ScaleHeight == height ) {
		return true;
	}
	const bool unavailable = gles3ScaleUnavailable;
	RB_GLES3_DestroyResolutionScaleTarget();
	gles3ScaleUnavailable = unavailable;
	gles3ScaleContextGeneration = tr.glContextGeneration;
	glGenRenderbuffers( 1, &gles3ScaleColor );
	glBindRenderbuffer( GL_RENDERBUFFER, gles3ScaleColor );
	glRenderbufferStorage( GL_RENDERBUFFER, GL_RGBA8, width, height );
	glBindRenderbuffer( GL_RENDERBUFFER, 0 );
	glGenFramebuffers( 1, &gles3ScaleFbo );
	glBindFramebuffer( GL_FRAMEBUFFER, gles3ScaleFbo );
	glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, gles3ScaleColor );
	const GLenum status = glCheckFramebufferStatus( GL_FRAMEBUFFER );
	glBindFramebuffer( GL_FRAMEBUFFER, 0 );
	if ( status != GL_FRAMEBUFFER_COMPLETE ) {
		common->Warning( "r_screenFraction: %ix%i upscale target incomplete (0x%04x); scaling disabled.", width, height, status );
		RB_GLES3_DestroyResolutionScaleTarget();
		return false;
	}
	gles3ScaleWidth = width;
	gles3ScaleHeight = height;
	return true;
}

void RB_GLES3_ResolveSceneResolutionScale( void ) {
	if ( gles3ScaleUnavailable || backEnd.viewDef == NULL || backEnd.viewDef->viewEntitys == NULL
			|| backEnd.viewDef->isSubview || !backEnd.viewDef->sceneResolutionScaled
			|| ( backEnd.viewDef->renderFlags & RF_PORTAL_SKY ) != 0 ) {
		return;
	}
	const int displayWidth = glConfig.vidWidth;
	const int displayHeight = glConfig.vidHeight;
	const int sourceWidth = Min( backEnd.resolutionScaleWidth, displayWidth );
	const int sourceHeight = Min( backEnd.resolutionScaleHeight, displayHeight );
	if ( sourceWidth <= 0 || sourceHeight <= 0 || ( sourceWidth == displayWidth && sourceHeight == displayHeight ) ) {
		return;
	}
	GLint previousFbo = 0;
	glGetIntegerv( GL_FRAMEBUFFER_BINDING, &previousFbo );
	GLint sampleBuffers = 0;
	glGetIntegerv( GL_SAMPLE_BUFFERS, &sampleBuffers );
	if ( sampleBuffers > 0 ) {
		common->Warning( "r_screenFraction: the scene target is multisampled, which cannot receive a blit on ES; scaling disabled." );
		RB_GLES3_AbandonResolutionScale();
		return;
	}
	if ( !RB_GLES3_EnsureResolutionScaleTarget( sourceWidth, sourceHeight ) ) {
		RB_GLES3_AbandonResolutionScale();
		glBindFramebuffer( GL_FRAMEBUFFER, (GLuint)previousFbo );
		return;
	}
	glDisable( GL_SCISSOR_TEST );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	const GLenum sourceReadBuffer = previousFbo == 0 ? GL_BACK : GL_COLOR_ATTACHMENT0;
	glBindFramebuffer( GL_READ_FRAMEBUFFER, (GLuint)previousFbo );
	glReadBuffer( sourceReadBuffer );
	glBindFramebuffer( GL_DRAW_FRAMEBUFFER, gles3ScaleFbo );
	glBlitFramebuffer( 0, 0, sourceWidth, sourceHeight, 0, 0, sourceWidth, sourceHeight, GL_COLOR_BUFFER_BIT, GL_NEAREST );
	const GLenum upscaleFilter = r_resolutionScaleMode.GetInteger() == RB_RESOLUTION_SCALE_MODE_NEAREST ? GL_NEAREST : GL_LINEAR;
	glBindFramebuffer( GL_READ_FRAMEBUFFER, gles3ScaleFbo );
	glReadBuffer( GL_COLOR_ATTACHMENT0 );
	glBindFramebuffer( GL_DRAW_FRAMEBUFFER, (GLuint)previousFbo );
	glBlitFramebuffer( 0, 0, sourceWidth, sourceHeight, 0, 0, displayWidth, displayHeight, GL_COLOR_BUFFER_BIT, upscaleFilter );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, (GLuint)previousFbo );
	glReadBuffer( sourceReadBuffer );
	glEnable( GL_SCISSOR_TEST );
	glBindFramebuffer( GL_FRAMEBUFFER, (GLuint)previousFbo );
	backEnd.glState.forceGlState = true;
}

// the scene view resolves its own crop (above), ahead of the HUD
void RB_ApplyResolutionScaleToBackBuffer( void ) {
}

/*
====================
RB_ApplyColorMappingsToBackBuffer

r_brightness and r_gamma (ES has no gamma ramps): the frame copied and drawn
back through the colour mapping program, as the GL module does.
====================
*/
void RB_ApplyColorMappingsToBackBuffer( void ) {
	const float brightness = idMath::ClampFloat( 0.0f, 16.0f, r_brightness.GetFloat() );
	const float gamma = Max( r_gamma.GetFloat(), 0.001f );
	if ( idMath::Fabs( brightness - 1.0f ) <= 0.0001f && idMath::Fabs( gamma - 1.0f ) <= 0.0001f ) {
		return;
	}
	const int width = glConfig.vidWidth;
	const int height = glConfig.vidHeight;
	idImage *sceneImage = globalImages->currentRenderImage;
	if ( width <= 0 || height <= 0 || sceneImage == NULL ) {
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_COLOR_MAPPING, 0 );
	if ( program == NULL ) {
		return;
	}
	idRenderTexture::BindNull();
	backEnd.renderTexture = NULL;
	glViewport( 0, 0, width, height );
	glScissor( 0, 0, width, height );
	GL_SelectTexture( 0 );
	if ( !sceneImage->CopyFramebuffer( 0, 0, width, height ) ) {
		return;
	}
	const float textureWidth = static_cast<float>( sceneImage->GetOpts().width );
	const float textureHeight = static_cast<float>( sceneImage->GetOpts().height );
	if ( textureWidth <= 0.0f || textureHeight <= 0.0f ) {
		return;
	}
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	sceneImage->Bind();
	R_GLES3_SetParm( RP_TEXMATRIX_S, width / textureWidth, height / textureHeight, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_COLOR, brightness, 1.0f / gamma, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	glDrawArrays( GL_TRIANGLES, 0, 3 );
	GL_Cull( CT_FRONT_SIDED );
}

// the CRT emulation is off in every tile GPU preset (PerformancePreset.cpp)
void RB_ApplyCRTToBackBuffer( void ) {
}

/*
===============================================================================

	Debug lines, polygons and text (tr_rendertools.cpp's), drawn at the end
	of each 3D view

===============================================================================
*/

static const int MAX_DEBUG_LINES = 16384;
static const int MAX_DEBUG_TEXT = 512;
static const int MAX_DEBUG_POLYGONS = 8192;

struct gles3DebugLine_t {
	idVec4	rgb;
	idVec3	start;
	idVec3	end;
	bool	depthTest;
	int		lifeTime;
};

struct gles3DebugText_t {
	idStr	text;
	idVec3	origin;
	float	scale;
	idVec4	color;
	idMat3	viewAxis;
	int		align;
	int		lifeTime;
	bool	depthTest;
};

struct gles3DebugPolygon_t {
	idVec4		rgb;
	idWinding	winding;
	bool		depthTest;
	int			lifeTime;
};

static gles3DebugLine_t *	rb_debugLines = NULL;
static int					rb_numDebugLines = 0;
static int					rb_debugLineTime = 0;
static gles3DebugText_t *	rb_debugText = NULL;
static int					rb_numDebugText = 0;
static int					rb_debugTextTime = 0;
static gles3DebugPolygon_t *rb_debugPolygons = NULL;
static int					rb_numDebugPolygons = 0;
static int					rb_debugPolygonTime = 0;

static void RB_GLES3_AllocDebugTools( void ) {
	if ( rb_debugLines == NULL ) {
		rb_debugLines = new gles3DebugLine_t[ MAX_DEBUG_LINES ];
		rb_debugText = new gles3DebugText_t[ MAX_DEBUG_TEXT ];
		rb_debugPolygons = new gles3DebugPolygon_t[ MAX_DEBUG_POLYGONS ];
	}
}

void RB_ClearDebugText( int time ) {
	if ( rb_numDebugText == 0 && time != 0 ) {
		rb_debugTextTime = time;
		return;
	}
	if ( rb_numDebugText != 0 ) {
		R_RenderThread_Sync( "debug text" );
	}
	rb_debugTextTime = time;
	if ( !time ) {
		for ( int i = 0; i < rb_numDebugText; i++ ) {
			rb_debugText[i].text.Clear();
		}
		rb_numDebugText = 0;
		return;
	}
	int num = 0;
	for ( int i = 0; i < rb_numDebugText; i++ ) {
		if ( rb_debugText[i].lifeTime > time ) {
			if ( num != i ) {
				rb_debugText[num] = rb_debugText[i];
			}
			num++;
		}
	}
	rb_numDebugText = num;
}

void RB_AddDebugText( const char *text, const idVec3 &origin, float scale, const idVec4 &color, const idMat3 &viewAxis,
		const int align, const int lifetime, const bool depthTest ) {
	R_RenderThread_Sync( "debug text" );
	RB_GLES3_AllocDebugTools();
	if ( rb_numDebugText < MAX_DEBUG_TEXT ) {
		gles3DebugText_t &debugText = rb_debugText[ rb_numDebugText++ ];
		debugText.text = text;
		debugText.origin = origin;
		debugText.scale = scale;
		debugText.color = color;
		debugText.viewAxis = viewAxis;
		debugText.align = align;
		debugText.lifeTime = rb_debugTextTime + lifetime;
		debugText.depthTest = depthTest;
	}
}

float RB_DrawTextLength( const char *text, float scale, int len ) {
	float textLen = 0.0f;
	if ( text && *text ) {
		if ( !len ) {
			len = idLib::SizeToInt( strlen( text ), "RB_DrawTextLength" );
		}
		for ( int i = 0; i < len; i++ ) {
			const int charIndex = text[i] - 32;
			if ( charIndex < 0 || charIndex >= NUM_SIMPLEX_CHARS ) {
				continue;
			}
			textLen += simplex[charIndex][1] * scale;
		}
	}
	return textLen;
}

void RB_ClearDebugLines( int time ) {
	if ( rb_numDebugLines == 0 ) {
		rb_debugLineTime = time;
		return;
	}
	R_RenderThread_Sync( "debug lines" );
	rb_debugLineTime = time;
	if ( !time ) {
		rb_numDebugLines = 0;
		return;
	}
	int num = 0;
	for ( int i = 0; i < rb_numDebugLines; i++ ) {
		if ( rb_debugLines[i].lifeTime > time ) {
			if ( num != i ) {
				rb_debugLines[num] = rb_debugLines[i];
			}
			num++;
		}
	}
	rb_numDebugLines = num;
}

void RB_AddDebugLine( const idVec4 &color, const idVec3 &start, const idVec3 &end, const int lifeTime, const bool depthTest ) {
	R_RenderThread_Sync( "debug lines" );
	RB_GLES3_AllocDebugTools();
	if ( rb_numDebugLines < MAX_DEBUG_LINES ) {
		gles3DebugLine_t &line = rb_debugLines[ rb_numDebugLines++ ];
		line.rgb = color;
		line.start = start;
		line.end = end;
		line.depthTest = depthTest;
		line.lifeTime = rb_debugLineTime + lifeTime;
	}
}

void RB_ClearDebugPolygons( int time ) {
	if ( rb_numDebugPolygons == 0 ) {
		rb_debugPolygonTime = time;
		return;
	}
	R_RenderThread_Sync( "debug polygons" );
	rb_debugPolygonTime = time;
	if ( !time ) {
		rb_numDebugPolygons = 0;
		return;
	}
	int num = 0;
	for ( int i = 0; i < rb_numDebugPolygons; i++ ) {
		if ( rb_debugPolygons[i].lifeTime > time ) {
			if ( num != i ) {
				rb_debugPolygons[num] = rb_debugPolygons[i];
			}
			num++;
		}
	}
	rb_numDebugPolygons = num;
}

void RB_AddDebugPolygon( const idVec4 &color, const idWinding &winding, const int lifeTime, const bool depthTest ) {
	R_RenderThread_Sync( "debug polygons" );
	RB_GLES3_AllocDebugTools();
	if ( rb_numDebugPolygons < MAX_DEBUG_POLYGONS ) {
		gles3DebugPolygon_t &poly = rb_debugPolygons[ rb_numDebugPolygons++ ];
		poly.rgb = color;
		poly.winding = winding;
		poly.depthTest = depthTest;
		poly.lifeTime = rb_debugPolygonTime + lifeTime;
	}
}

void RB_ShutdownDebugTools( void ) {
	for ( int i = 0; rb_debugPolygons != NULL && i < MAX_DEBUG_POLYGONS; i++ ) {
		rb_debugPolygons[i].winding.Clear();
	}
	rb_numDebugLines = rb_numDebugText = rb_numDebugPolygons = 0;
}

static void RB_GLES3_DebugVert( idList<gles3StreamVert_t> &verts, const idVec3 &p, const idVec4 &color ) {
	gles3StreamVert_t v;
	v.xyz[0] = p.x;
	v.xyz[1] = p.y;
	v.xyz[2] = p.z;
	for ( int i = 0; i < 4; i++ ) {
		v.color[i] = static_cast<byte>( idMath::ClampInt( 0, 255, idMath::FtoiFast( color[i] * 255.0f ) ) );
	}
	v.st[0] = v.st[1] = 0.0f;
	verts.Append( v );
}

// tr_rendertools.cpp's RB_DrawText: the simplex font's strokes, oriented on the view axis
static void RB_GLES3_DebugText( idList<gles3StreamVert_t> &verts, const gles3DebugText_t &t ) {
	const char *text = t.text.c_str();
	if ( text == NULL || !*text ) {
		return;
	}
	const idVec4 color( t.color.x, t.color.y, t.color.z, 1.0f );
	int line = text[0] == '\n' ? 1 : 0;
	const int len = t.text.Length();
	idVec3 org;
	for ( int i = 0; i < len; i++ ) {
		if ( i == 0 || text[i] == '\n' ) {
			org = t.origin - t.viewAxis[2] * ( line * 36.0f * t.scale );
			if ( t.align != 0 ) {
				float textLen = 0.0f;
				for ( int j = 1; i + j <= len; j++ ) {
					if ( i + j == len || text[i + j] == '\n' ) {
						textLen = RB_DrawTextLength( text + i, t.scale, j );
						break;
					}
				}
				org += t.viewAxis[1] * ( t.align == 2 ? textLen : textLen * 0.5f );
			}
			line++;
		}
		const int charIndex = text[i] - 32;
		if ( charIndex < 0 || charIndex >= NUM_SIMPLEX_CHARS ) {
			continue;
		}
		const int num = simplex[charIndex][0] * 2;
		const float spacing = simplex[charIndex][1];
		int index = 2;
		while ( index - 2 < num ) {
			if ( simplex[charIndex][index] < 0 ) {
				index++;
				continue;
			}
			const idVec3 p1 = org + t.scale * simplex[charIndex][index] * -t.viewAxis[1] + t.scale * simplex[charIndex][index + 1] * t.viewAxis[2];
			index += 2;
			if ( simplex[charIndex][index] < 0 ) {
				index++;
				continue;
			}
			const idVec3 p2 = org + t.scale * simplex[charIndex][index] * -t.viewAxis[1] + t.scale * simplex[charIndex][index + 1] * t.viewAxis[2];
			RB_GLES3_DebugVert( verts, p1, color );
			RB_GLES3_DebugVert( verts, p2, color );
		}
		org -= t.viewAxis[1] * ( spacing * t.scale );
	}
}

static void RB_GLES3_RenderDebugTools( void ) {
	if ( backEnd.viewDef->viewEntitys == NULL
			|| ( rb_numDebugLines == 0 && rb_numDebugText == 0 && rb_numDebugPolygons == 0 ) ) {
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, GLES3_VAR_VERTEX_COLOR );
	if ( program == NULL ) {
		return;
	}
	// world space
	backEnd.currentSpace = &backEnd.viewDef->worldSpace;
	RB_GLES3_SetSpaceMatrices( backEnd.currentSpace );
	R_GLES3_SetParm( RP_COLOR, 1.0f, 1.0f, 1.0f, 1.0f );
	R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
	R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	R_GLES3_UseProgram( program );

	idList<gles3StreamVert_t> verts;
	for ( int pass = 0; pass < 2; pass++ ) {
		const bool depthTested = pass == 1;
		verts.SetNum( 0, false );
		for ( int i = 0; i < rb_numDebugLines; i++ ) {
			if ( rb_debugLines[i].depthTest == depthTested ) {
				RB_GLES3_DebugVert( verts, rb_debugLines[i].start, rb_debugLines[i].rgb );
				RB_GLES3_DebugVert( verts, rb_debugLines[i].end, rb_debugLines[i].rgb );
			}
		}
		for ( int i = 0; i < rb_numDebugText; i++ ) {
			if ( rb_debugText[i].depthTest == depthTested ) {
				RB_GLES3_DebugText( verts, rb_debugText[i] );
			}
		}
		GL_State( depthTested ? GLS_DEPTHFUNC_LESS : GLS_DEPTHFUNC_ALWAYS );
		RB_GLES3_DrawStreamVerts( verts.Ptr(), verts.Num(), GL_LINES );
	}

	// the polygons as fans of triangles, blended over what is there
	GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHMASK );
	glPolygonOffset( -1, -2 );
	glEnable( GL_POLYGON_OFFSET_FILL );
	for ( int i = 0; i < rb_numDebugPolygons; i++ ) {
		const gles3DebugPolygon_t &poly = rb_debugPolygons[i];
		const int numPoints = poly.winding.GetNumPoints();
		if ( numPoints < 3 ) {
			continue;
		}
		verts.SetNum( 0, false );
		for ( int j = 0; j < numPoints; j++ ) {
			RB_GLES3_DebugVert( verts, poly.winding[j].ToVec3(), poly.rgb );
		}
		RB_GLES3_DrawStreamVerts( verts.Ptr(), verts.Num(), GL_TRIANGLE_FAN );
	}
	glDisable( GL_POLYGON_OFFSET_FILL );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
	backEnd.currentSpace = NULL;
}

void RB_DrawBounds( const idBounds &bounds ) {
	if ( bounds.IsCleared() ) {
		return;
	}
	const idVec4 white( 1.0f, 1.0f, 1.0f, 1.0f );
	idVec3 corners[8];
	bounds.ToPoints( corners );
	static const int edges[12][2] = {
		{ 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
	};
	idList<gles3StreamVert_t> verts;
	for ( int i = 0; i < 12; i++ ) {
		RB_GLES3_DebugVert( verts, corners[ edges[i][0] ], white );
		RB_GLES3_DebugVert( verts, corners[ edges[i][1] ], white );
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, GLES3_VAR_VERTEX_COLOR );
	if ( program != NULL ) {
		R_GLES3_SetParm( RP_COLOR, 1.0f, 1.0f, 1.0f, 1.0f );
		R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
		R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
		R_GLES3_UseProgram( program );
		RB_GLES3_DrawStreamVerts( verts.Ptr(), verts.Num(), GL_LINES );
	}
}

// a triangle surface without caches (tr_trace.cpp's debug drawing): through the stream
void RB_DrawElementsImmediate( const srfTriangles_t *tri ) {
	if ( tri == NULL || tri->verts == NULL || tri->indexes == NULL || tri->numIndexes <= 0 ) {
		return;
	}
	idList<gles3StreamVert_t> verts;
	verts.SetNum( tri->numIndexes );
	for ( int i = 0; i < tri->numIndexes; i++ ) {
		const idDrawVert &v = tri->verts[ tri->indexes[i] ];
		gles3StreamVert_t &out = verts[i];
		out.xyz[0] = v.xyz.x;
		out.xyz[1] = v.xyz.y;
		out.xyz[2] = v.xyz.z;
		out.color[0] = out.color[1] = out.color[2] = out.color[3] = 255;
		out.st[0] = v.st.x;
		out.st[1] = v.st.y;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, GLES3_VAR_VERTEX_COLOR );
	if ( program == NULL ) {
		return;
	}
	R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
	R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	backEnd.pc.c_drawElements++;
	backEnd.pc.c_drawIndexes += tri->numIndexes;
	backEnd.pc.c_drawVertexes += tri->numVerts;
	RB_GLES3_DrawStreamVerts( verts.Ptr(), verts.Num(), GL_TRIANGLES );
}

/*
====================
RB_GLES3_DrawPortalFade

PREY's distance faded portals (r_portalsDistanceCull): a portal's image over its
winding, alpha blended, in world space (RenderWorld_portals.cpp)
====================
*/
void RB_GLES3_DrawPortalFade( idImage *image, const idVec3 *points, const idVec2 *st, int numPoints, float alpha ) {
	if ( image == NULL || numPoints < 3 ) {
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, ( TG_EXPLICIT + 1 ) << GLES3_VAR_TEXGEN_SHIFT );
	if ( program == NULL ) {
		return;
	}
	idList<gles3StreamVert_t> verts;
	verts.SetNum( numPoints );
	for ( int i = 0; i < numPoints; i++ ) {
		gles3StreamVert_t &v = verts[i];
		v.xyz[0] = points[i].x;
		v.xyz[1] = points[i].y;
		v.xyz[2] = points[i].z;
		v.color[0] = v.color[1] = v.color[2] = v.color[3] = 255;
		v.st[0] = st[i].x;
		v.st[1] = st[i].y;
	}
	RB_GLES3_SetSpaceMatrices( &backEnd.viewDef->worldSpace );
	R_GLES3_SetParm( RP_COLOR, 1.0f, 1.0f, 1.0f, alpha );
	GL_SelectTexture( 0 );
	image->Bind();
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawStreamVerts( verts.Ptr(), numPoints, GL_TRIANGLE_FAN );
}

/*
===============================================================================

	The host app's overlay draws inside SDL_GL_SwapWindow, behind the
	renderer's back: everything its caches remember is set again

===============================================================================
*/
void RB_GLES_RestoreStateAfterOverlay( void ) {
	glBindFramebuffer( GL_FRAMEBUFFER, 0 );
	glBindBuffer( GL_UNIFORM_BUFFER, 0 );
	glActiveTexture( GL_TEXTURE0 );
	glBindSampler( 0, 0 );
	glUseProgram( 0 );
	R_GLES3_UnbindProgram();
	glEnable( GL_DEPTH_TEST );
	glEnable( GL_BLEND );
	glEnable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	glDepthMask( GL_TRUE );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glViewport( 0, 0, glConfig.vidWidth, glConfig.vidHeight );
	glScissor( 0, 0, glConfig.vidWidth, glConfig.vidHeight );
	backEnd.currentScissor.x1 = 0;
	backEnd.currentScissor.y1 = 0;
	backEnd.currentScissor.x2 = glConfig.vidWidth - 1;
	backEnd.currentScissor.y2 = glConfig.vidHeight - 1;
	glDisable( GL_CULL_FACE );
	backEnd.glState.faceCulling = CT_TWO_SIDED;
	memset( backEnd.glState.tmu, 0, sizeof( backEnd.glState.tmu ) );
	backEnd.glState.currenttmu = 0;
	backEnd.glState.forceGlState = true;
	R_GLStateCache_InvalidateAll( "android overlay" );
	R_GLShadow_Forget();
	RB_GLES3_InvalidateGeometryState();
}

// gl_VRPresentation.cpp's name for it
void R_GLESD3_InvalidateProgramState( void ) {
	R_GLES3_UnbindProgram();
	RB_GLES3_InvalidateGeometryState();
}

/*
===============================================================================

	Not taken: the modern executor, the ARB2 shadow map cache, temporal
	presentation, scene scaling and the shared domain owners never run on an
	OpenGL ES context; the callers keep their classic path

===============================================================================
*/

bool RB_DrawSurfHasSoftParticleStage( const drawSurf_t *surf ) { ( void )surf; return false; }
void RB_ResetAppleGL21RouteCounters( void ) { }
void RB_ResetARB2InteractionHandoffBreadcrumb( void ) { }
void RB_HDRPrintGfxInfo( void ) {
	common->Printf( "HDR scene target: not used by the OpenGL ES 3.0 tile renderer\n" );
}
bool RB_DepthOfFieldAvailable( void ) { return false; }
bool RB_UnderwaterViewAvailable( void ) { return false; }
bool RB_ShadowMapBuildArb2ParityState( const viewLight_t *, const viewDef_t *, int, shadowMapArb2ParityState_t & ) { return false; }
bool RB_ShadowMapResourcesKnownGood( bool ) { return false; }
bool RB_ShadowMapPointPoolHasRoom( void ) { return false; }
bool RB_ShadowMapTextureBindings( rendererShadowTextureBindings_t & ) { return false; }
void RB_ShutdownShadowMapResources( void ) { }
bool RB_ShadowMapArb2ReceiverFallbackSelfTest( void ) { return false; }
bool RB_ShadowMapEstimateArb2CacheOwnership( const viewLight_t *, const viewDef_t *, shadowMapArb2CacheEstimate_t & ) { return false; }
bool RB_ShadowMapProjectedAtlasSlotForLight( const viewLight_t *, const viewDef_t *, shadowMapArb2AtlasSlot_t & ) { return false; }
bool RB_ShadowMapProjectedAtlasSlotMarkUsed( int, int, std::uint64_t, int, int, int ) { return false; }
bool RB_ShadowMapPointCubeForLight( const viewLight_t *, const viewDef_t *, shadowMapArb2PointCube_t & ) { return false; }
void RB_ShadowMapPointCubeMarkUsed( int lightDefIndex ) { ( void )lightDefIndex; }
bool RB_ShadowMapPrepareCacheView( const viewDef_t * ) { return false; }
bool RB_DrawSharedGuiView( const viewDef_t * ) { return false; }
bool RB_DrawSharedCinematicRootView( const viewDef_t * ) { return false; }
bool RB_ResolveTemporalPresentation( const resolveTemporalPresentationCommand_t & ) { return false; }
bool RB_PresentScaledScene( const presentScaledSceneCommand_t & ) { return false; }
void RB_InvalidateTemporalDepthStamp( idRenderTexture *target ) { ( void )target; }
void RB_StampTemporalDepthResolved( idRenderTexture *target, int frameNumber, unsigned int historyGeneration ) {
	( void )target;
	( void )frameNumber;
	( void )historyGeneration;
}
bool RB_BeginModernSceneScaling( const emptyCommand_t *cmds, int &sceneWidth, int &sceneHeight ) {
	( void )cmds;
	sceneWidth = glConfig.vidWidth;
	sceneHeight = glConfig.vidHeight;
	return false;
}
void RB_EndModernSceneScaling( void ) { }
bool RB_ModernShadowMapsBegin( const viewDef_t *, int, int, int, int ) { return false; }
bool RB_ModernShadowMapRender( const viewDef_t *, struct modernShadowLightDescriptor_s & ) { return false; }
bool RB_ModernShadowMapBindings( rendererShadowTextureBindings_t & ) { return false; }
bool RB_PrepareModernLightGrid( const drawSurf_t *, const viewDef_t *, const LightGrid *&grid ) {
	grid = NULL;
	return false;
}
int RB_LightGridClassicAlbedoStages( const drawSurf_t *, idImage **, idVec4 [2], idImage **, idVec4 [2], float [4], float [2] ) {
	return 0;
}
bool RB_LightGridSurfaceModernRepresentable( const drawSurf_t *, const viewDef_t *, const char **reason ) {
	if ( reason != NULL ) {
		*reason = "OpenGL ES 3.0 tile renderer";
	}
	return false;
}
bool RB_ARB2_LightShadowsByStencilPolicy( const viewLight_t * ) { return true; }
void RB_ARB2_StencilShadowPassForLight( const viewDef_t *, viewLight_t *, const drawSurf_t * ) { }
bool RB_ClassicFogBlend_PreflightLinearView( const viewDef_t * ) { return false; }
bool RB_ClassicFogBlend_DrawLinearView( const viewDef_t *, GLuint, GLint, GLint ) { return false; }

#endif /* OPR06_GLES3 */
