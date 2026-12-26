// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	Render targets of a tile GPU, after the app's Doom 3 BFG port
	(RenderTargetPool, Framebuffer_GL.cpp: 39fa6721, bd55cdd7, 6e380ee8,
	f5bfe021).

	The pool: every texture and renderbuffer this backend renders into comes
	from it, made on first use, kept while held, and handed out again for the
	same description or deleted once nobody held it for r_gles3TargetAge
	frames (a resize or a feature turned off frees its memory by itself).

	The frame target: the whole frame (3D views, menus, the HUD) draws into a
	framebuffer of the window's size that stands in for the window
	(R_SetDefaultFramebufferStandIn), so captures read it back without
	touching the window, and MSAA lives on the tile:

	- EXT_multisampled_render_to_texture: the colour texture rendered with
	  samples that never leave tile memory, resolved as the tiles are written
	  out; depth and stencil a multisampled renderbuffer that is invalidated,
	  never stored, at the end of the frame.
	- without it, multisampled renderbuffers, resolved by a blit into the
	  colour texture where the frame is read (captures, present).
	- r_multiSamples 0: one sample, the colour a texture, depth and stencil a
	  renderbuffer.

	The frame starts with a clear of everything (the pass' clear, nothing is
	loaded from memory), made where its first pass begins (the surfaces'
	clears, below), and ends with the present: depth and stencil
	invalidated, the window's attachments invalidated and the frame drawn
	over it once, r_brightness / r_gamma applied in the same pass (the
	window gets one full-screen write and its alpha is 1). A subview copied
	into an image draws into a capture target of its own (below), not the
	frame.

	Reads of the frame (_currentRender, subview captures, depth for the heat
	haze) go through a second framebuffer holding the same colour texture
	single-sampled, as BFG's hdrResolveFBO: a blit out of it into the
	capture's own texture.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "../GLStateCache.h"
#include "../RenderTexture.h"

#include <SDL3/SDL_video.h>
#if defined( OPR06_ANDROID_RENDERER )
#include "AngleShaderCache.h"	// angle_enabled, angle_msrtss_native (AndroidGraphicsLayer)
#endif

idCVar r_gles3FrameTarget( "r_gles3FrameTarget", "1", CVAR_RENDERER | CVAR_BOOL,
	"the frame draws into a target of its own and is presented to the window at the swap (MSAA on the tile, captures without the window); 0 = straight into the window, without MSAA" );
idCVar r_gles3MsaaPath( "r_gles3MsaaPath", "0", CVAR_RENDERER | CVAR_INTEGER,
	"MSAA of the frame target (r_multiSamples): 0 = EXT_multisampled_render_to_texture where the driver has it, else multisampled renderbuffers resolved by blits; 1 = only the extension; 2 = only renderbuffers", 0, 2 );
idCVar r_gles3TargetAge( "r_gles3TargetAge", "10", CVAR_RENDERER | CVAR_INTEGER,
	"frames a render target nobody holds stays cached before it is deleted", 1, 600 );
idCVar r_gles3FramebufferFetch( "r_gles3FramebufferFetch", "1", CVAR_RENDERER | CVAR_BOOL,
	"the scene's composite (bloom, tone mapping) reads its pixel on the tile (EXT_shader_framebuffer_fetch) instead of a copy of the whole scene; 0 = the copy" );
idCVar r_gles3WindowFrames( "r_gles3WindowFrames", "1", CVAR_RENDERER | CVAR_BOOL,
	"a frame that needs nothing of the frame target (no MSAA, sampled HDR scene, SMAA, temporal AA, depth of field, motion blur, CRT, resolution scale, captures, depth copies or screenshot) draws straight into the window; standalone tone mapping uses framebuffer fetch when available: no frame target stored and drawn into the window again; 0 = every frame through the frame target" );
idCVar r_gles3ScreenSpaceInFrame( "r_gles3ScreenSpaceInFrame", "1", CVAR_RENDERER | CVAR_BOOL,
	"screen space reflections and GI without temporal AA: the main view draws into the frame itself and their resolve draws "
	"at its end into the window or a fresh frame, reading the frame's stored colour and depth in place; 0 = the temporal "
	"tail's own scene target, resolve target and present (two passes and a target of the window's size more)" );
idCVar r_gles3ScaledViewTarget( "r_gles3ScaledViewTarget", "1", CVAR_RENDERER | CVAR_BOOL,
	"a main view drawn below the display's size (r_screenFraction, dynamic resolution) without temporal AA or SMAA draws "
	"into a target of its own size: its captures (_currentRender, _currentDepth) end its pass and go on in fresh targets "
	"as a full size view's do, no copy of its corner; the upscale reads that target; 0 = the corner of the frame, the "
	"captures copied out of it" );
idCVar r_gles3LateWindow( "r_gles3LateWindow", "1", CVAR_RENDERER | CVAR_BOOL,
	"the last effect of the main view (SMAA, temporal AA, the resolution scale, depth of field, motion blur, bloom, tone mapping) draws straight into the window and the rest of the frame with it, the effects read the frame's own colour and depth; 0 = copies of them, the effect back into the frame target and a present" );
idCVar r_gles3GlowOnePass( "r_gles3GlowOnePass", "1", CVAR_RENDERER | CVAR_BOOL,
	"PREY's glow blurred along both axes in one pass (each vertical tap the horizontal blur at it, kept as an RGBA8 target would have kept it): one render pass a frame less; 0 = a pass per axis" );
idCVar r_gles3ExposurePasses( "r_gles3ExposurePasses", "1", CVAR_RENDERER | CVAR_BOOL,
	"the auto exposure's luminance in three passes (16 x 16 texels into one, then the last level's texels averaged into one): 0 = a pass for every quarter a side (six at 720p)" );
idCVar r_gles3DepthFreePasses( "r_gles3DepthFreePasses", "1", CVAR_RENDERER | CVAR_BOOL,
	"the frame's depth and stencil given up where no later pass reads them (the effects after the scene read no depth): neither stored at the scene's end nor loaded for the composite; 0 = kept" );
idCVar r_gles3CaptureTargets( "r_gles3CaptureTargets", "1", CVAR_RENDERER | CVAR_BOOL,
	"a subview copied into an image (remote cameras, render map portals and mirrors) draws into a target of its capture's size, its skybox and direct subviews with it, instead of a corner of the frame: the frame's pass is not broken by it; 0 = into the frame" );

/*
===============================================================================

	The pool

===============================================================================
*/

struct gles3Target_t {
	GLuint				name;
	gles3TargetDesc_t	desc;
	bool				held;
	int					lastUsedFrame;
	const char *		owner;
	int64				bytes;
};

// plain arrays: nothing here may run a destructor at exit()
static const int		GLES3_MAX_TARGETS = 64;
static gles3Target_t	gles3Targets[ GLES3_MAX_TARGETS ];
static int				gles3NumTargets = 0;
static int				gles3PoolFrame = 0;
static int				gles3PoolGeneration = -1;
static int				gles3PoolCreated = 0;
static int				gles3PoolDeleted = 0;

static bool R_GLES3_SameDesc( const gles3TargetDesc_t &a, const gles3TargetDesc_t &b ) {
	return a.renderbuffer == b.renderbuffer && a.width == b.width && a.height == b.height
		&& a.internalFormat == b.internalFormat && a.samples == b.samples && a.msrtt == b.msrtt && a.linear == b.linear
		&& a.tileSamples == b.tileSamples;
}

static int R_GLES3_FormatBytes( GLenum internalFormat ) {
	switch ( internalFormat ) {
		case GL_R8:					return 1;
		case GL_RG8:
		case GL_R16F:
		case GL_RGB565:
		case GL_DEPTH_COMPONENT16:	return 2;
		case GL_RG32F:
		case GL_RGBA16F:			return 8;
		// RGBA8, RG16F, R11F_G11F_B10F, DEPTH24_STENCIL8, DEPTH_COMPONENT24 (as the drivers store it)
		default:					return 4;
	}
}

static bool R_GLES3_IsDepthFormat( GLenum internalFormat ) {
	return internalFormat == GL_DEPTH24_STENCIL8 || internalFormat == GL_DEPTH_COMPONENT16
		|| internalFormat == GL_DEPTH_COMPONENT24 || internalFormat == GL_DEPTH_COMPONENT32F
		|| internalFormat == GL_DEPTH32F_STENCIL8;
}

// names of a context that is gone mean nothing: forget them without GL
static void R_GLES3_PoolCheckContext( void ) {
	if ( gles3PoolGeneration != tr.glContextGeneration ) {
		gles3NumTargets = 0;
		gles3PoolGeneration = tr.glContextGeneration;
	}
}

static void R_GLES3_DeleteTarget( gles3Target_t &target ) {
	if ( target.name != 0 && glConfig.isInitialized ) {
		if ( target.desc.renderbuffer ) {
			glDeleteRenderbuffers( 1, &target.name );
		} else {
			R_GLStateCache().NotifyTextureDeleted( target.name );
			for ( int unit = 0; unit < MAX_MULTITEXTURE_UNITS; unit++ ) {
				if ( backEnd.glState.tmu[unit].current2DMap == static_cast<int>( target.name ) ) {
					backEnd.glState.tmu[unit].current2DMap = -1;
				}
			}
			glDeleteTextures( 1, &target.name );
		}
		gles3PoolDeleted++;
	}
	target.name = 0;
}

static void R_GLES3_RemoveTarget( int index ) {
	R_GLES3_DeleteTarget( gles3Targets[index] );
	gles3Targets[index] = gles3Targets[ gles3NumTargets - 1 ];
	gles3NumTargets--;
}

static GLuint R_GLES3_CreateTarget( const gles3TargetDesc_t &desc ) {
	GLuint name = 0;
	while ( glGetError() != GL_NO_ERROR ) {
	}
	if ( desc.renderbuffer ) {
		glGenRenderbuffers( 1, &name );
		glBindRenderbuffer( GL_RENDERBUFFER, name );
		if ( desc.samples > 1 && desc.msrtt ) {
			glRenderbufferStorageMultisampleEXT( GL_RENDERBUFFER, desc.samples, desc.internalFormat, desc.width, desc.height );
		} else if ( desc.samples > 1 ) {
			glRenderbufferStorageMultisample( GL_RENDERBUFFER, desc.samples, desc.internalFormat, desc.width, desc.height );
		} else {
			glRenderbufferStorage( GL_RENDERBUFFER, desc.internalFormat, desc.width, desc.height );
		}
		glBindRenderbuffer( GL_RENDERBUFFER, 0 );
	} else {
		glGenTextures( 1, &name );
		GL_SelectTexture( 0 );
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, name );
		glTexStorage2D( GL_TEXTURE_2D, 1, desc.internalFormat, desc.width, desc.height );
		const GLint filter = desc.linear && !R_GLES3_IsDepthFormat( desc.internalFormat ) ? GL_LINEAR : GL_NEAREST;
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	}
	const GLenum error = glGetError();
	if ( error != GL_NO_ERROR ) {
		common->Warning( "GLES3: a %dx%d %s of format 0x%04x (%d samples) could not be made (0x%04x)", desc.width, desc.height,
			desc.renderbuffer ? "renderbuffer" : "texture", desc.internalFormat, desc.samples, error );
		if ( desc.renderbuffer ) {
			glDeleteRenderbuffers( 1, &name );
		} else {
			glDeleteTextures( 1, &name );
		}
		return 0;
	}
	gles3PoolCreated++;
	return name;
}

// a target's memory: its texels, every sample kept in memory counted
static int64 R_GLES3_TargetBytes( const gles3TargetDesc_t &desc ) {
	return static_cast<int64>( desc.width ) * desc.height * R_GLES3_FormatBytes( desc.internalFormat )
		* ( desc.samples > 1 && !desc.msrtt ? desc.samples : 1 );
}

// what the pool takes now, the targets nobody holds with it
int64 R_GLES3_TargetPoolBytes( void ) {
	int64 total = 0;
	for ( int i = 0; i < gles3NumTargets; i++ ) {
		total += gles3Targets[i].bytes;
	}
	return total;
}

// the device's renderer budget (DeviceMemoryClass.h's targetMB): while the pool, with `adding` bytes more, passes
// it, the target nobody held for longest is deleted; the held ones stay
static void R_GLES3_TrimTargetPool( int64 adding ) {
	const int limitMB = R_RendererMemoryLimits().targetMB;
	if ( limitMB <= 0 ) {
		return;
	}
	const int64 limit = static_cast<int64>( limitMB ) * 1024 * 1024;
	int64 total = adding;
	for ( int i = 0; i < gles3NumTargets; i++ ) {
		total += gles3Targets[i].bytes;
	}
	while ( total > limit ) {
		int oldest = -1;
		for ( int i = 0; i < gles3NumTargets; i++ ) {
			if ( !gles3Targets[i].held && ( oldest < 0 || gles3Targets[i].lastUsedFrame < gles3Targets[oldest].lastUsedFrame ) ) {
				oldest = i;
			}
		}
		if ( oldest < 0 ) {
			return;
		}
		total -= gles3Targets[oldest].bytes;
		R_GLES3_RemoveTarget( oldest );
	}
}

GLuint R_GLES3_AcquireTarget( const gles3TargetDesc_t &desc, const char *owner ) {
	R_GLES3_PoolCheckContext();
	for ( int i = 0; i < gles3NumTargets; i++ ) {
		gles3Target_t &target = gles3Targets[i];
		if ( !target.held && R_GLES3_SameDesc( target.desc, desc ) ) {
			target.held = true;
			target.owner = owner;
			target.lastUsedFrame = gles3PoolFrame;
			return target.name;
		}
	}
	if ( gles3NumTargets == GLES3_MAX_TARGETS ) {
		// room: the one nobody held for longest
		int oldest = -1;
		for ( int i = 0; i < gles3NumTargets; i++ ) {
			if ( !gles3Targets[i].held && ( oldest < 0 || gles3Targets[i].lastUsedFrame < gles3Targets[oldest].lastUsedFrame ) ) {
				oldest = i;
			}
		}
		if ( oldest < 0 ) {
			common->Warning( "GLES3: the render target pool is full (%d held)", GLES3_MAX_TARGETS );
			return 0;
		}
		R_GLES3_RemoveTarget( oldest );
	}
	R_GLES3_TrimTargetPool( R_GLES3_TargetBytes( desc ) );
	const GLuint name = R_GLES3_CreateTarget( desc );
	if ( name == 0 ) {
		return 0;
	}
	gles3Target_t &target = gles3Targets[ gles3NumTargets++ ];
	target.name = name;
	target.desc = desc;
	target.held = true;
	target.owner = owner;
	target.lastUsedFrame = gles3PoolFrame;
	target.bytes = R_GLES3_TargetBytes( desc );
	return name;
}

void R_GLES3_ReleaseTarget( GLuint name, bool renderbuffer ) {
	if ( name == 0 || gles3PoolGeneration != tr.glContextGeneration ) {
		return;
	}
	for ( int i = 0; i < gles3NumTargets; i++ ) {
		gles3Target_t &target = gles3Targets[i];
		if ( target.name == name && target.desc.renderbuffer == renderbuffer ) {
			target.held = false;
			target.lastUsedFrame = gles3PoolFrame;
			return;
		}
	}
}

// once a frame: the targets nobody held for r_gles3TargetAge frames are deleted
static void R_GLES3_TargetPoolBeginFrame( void ) {
	R_GLES3_PoolCheckContext();
	gles3PoolFrame++;
	const int age = r_gles3TargetAge.GetInteger();
	for ( int i = gles3NumTargets - 1; i >= 0; i-- ) {
		if ( !gles3Targets[i].held && gles3PoolFrame - gles3Targets[i].lastUsedFrame > age ) {
			R_GLES3_RemoveTarget( i );
		}
	}
	R_GLES3_TrimTargetPool( 0 );
}

static void R_GLES3_ListTargets_f( const idCmdArgs &args ) {
	( void )args;
	int64 held = 0;
	int64 idle = 0;
	for ( int i = 0; i < gles3NumTargets; i++ ) {
		const gles3Target_t &target = gles3Targets[i];
		common->Printf( "%4dx%-4d %-12s 0x%04x %2d samples%s %6.2f MB %s%s\n", target.desc.width, target.desc.height,
			target.desc.renderbuffer ? "renderbuffer" : "texture", target.desc.internalFormat, target.desc.samples,
			target.desc.msrtt ? " (on the tile)" : "", target.bytes / ( 1024.0f * 1024.0f ),
			target.held ? target.owner : "idle", target.held ? "" : va( " (%d frames)", gles3PoolFrame - target.lastUsedFrame ) );
		( target.held ? held : idle ) += target.bytes;
	}
	common->Printf( "%d targets: %.2f MB held, %.2f MB idle; %d made, %d deleted\n", gles3NumTargets,
		held / ( 1024.0f * 1024.0f ), idle / ( 1024.0f * 1024.0f ), gles3PoolCreated, gles3PoolDeleted );
}

/*
===============================================================================

	The frame target

===============================================================================
*/

enum gles3MsaaMode_t {
	GLES3_MSAA_NONE,
	GLES3_MSAA_ON_TILE,			// EXT_multisampled_render_to_texture
	GLES3_MSAA_RENDERBUFFERS	// multisampled renderbuffers, resolved by blits
};

struct gles3FrameTarget_t {
	int				generation;
	int				width;
	int				height;
	int				samples;
	GLenum			colorFormat;			// GL_RGBA8, the frame's and the scene's (R_GLES3_EnsureFrameTarget)
	gles3MsaaMode_t	mode;
	GLuint			colorTexture;
	GLuint			colorRenderbuffer;		// GLES3_MSAA_RENDERBUFFERS
	GLuint			depthStencil;
	bool			depthTexture;			// depthStencil is a texture: an effect reads it (RB_GLES3_FrameDepthTexture)
	bool			depthIsTexture;			// depthStencil is a texture (one sample, or EXT_multisampled_render_to_texture2's
											// samples on the tile): what a pass stores of it can be read (RB_GLES3_FrameRestart)
	GLuint			fbo;
	GLuint			readFbo;				// colorTexture single-sampled: where the frame is read
	bool			active;					// the frame draws into fbo
	bool			presented;				// the frame was drawn into the window with an alpha of 1
	bool			msaaRefused;			// the driver refused the samples: one sample until a restart
	bool			floatRefused;			// the driver refused the float colour: RGBA8 until a restart
	bool			clearPending;			// its clear waits for its first pass (RB_GLES3_ClearPendingSurface)
	float			clearColor[4];
};

static gles3FrameTarget_t	gles3Frame;
// gles3Frame.fbo while its clear waits, else 0: what a draw checks (RB_GLES3_ClearPendingForDraw)
GLuint						gles3PendingClearFbo = 0;

static int R_GLES3_FrameTileSamples( void );
static void R_GLES3_NotePendingClear( void ) {
	gles3PendingClearFbo = gles3Frame.clearPending ? gles3Frame.fbo : 0;
}

// A frame drawn straight into the window (RB_GLES3_BeginFrame: nothing of it needs the frame target): its clear waits
// for the window's first pass as the frame target's does (the shadow, glow and SSAO passes come first: a clear made at
// once was a pass of its own, stored, and the window read back in for the view), its brightness and gamma are applied
// at the end of that pass (RB_GLES3_ColorMapWindowInPlace)
static bool		gles3WindowFrame = false;
bool			gles3WindowClearPending = false;
static float	gles3WindowClearColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
static bool		gles3WindowOpaque = false;		// the colour mapping wrote the window's alpha 1
// The main 3D view's HDR scene target (r_hdrSceneTarget): while the view draws into it, its attachments are
// gles3Frame's and the frame's are here, so every read of "the frame" during the view (the post process stages'
// copies, subview captures, the resolution scale) reads the scene.
static gles3FrameTarget_t	gles3Scene;
static bool					gles3SceneActive = false;
static bool					gles3SceneSMAA = false;		// r_postAA: the end of the scene target is SMAA's blend
static bool					gles3SceneTemporal = false;	// temporal AA, SSR, SSGI: it ends through the temporal tail
static bool					gles3FrameTail = false;		// SSR / SSGI alone: the main view in the frame, resolved at its end (RB_GLES3_EndFrameTail)
static bool					gles3SceneScaled = false;	// the scene target is a scaled main view's own, of its size (RB_GLES3_EndScaledScene)
static bool					gles3SceneEarly = false;	// that target begun at the view's subviews, not yet taken by the view
static bool					gles3SceneDepthCopied = false;	// its end copied the depth to _currentDepth before the samples went
// the frame's region the subviews drew into before the scene target began (RB_GLES3_NoteFrameSubview)
static bool					gles3FrameSubviews = false;
static int					gles3FrameSubviewRect[4];
static int					gles3SceneLastFrame = 0;

// an effect of this frame reads the scene's depth: the targets made for it keep it in a texture
static bool					gles3FrameDepthRead = false;

static void R_GLES3_SwapSurfaces( void ) {
	const bool active = gles3Frame.active;
	const bool presented = gles3Frame.presented;
	const gles3FrameTarget_t frame = gles3Frame;
	gles3Frame = gles3Scene;
	gles3Scene = frame;
	gles3Frame.active = active;
	gles3Frame.presented = presented;
	R_GLES3_NotePendingClear();
}
static GLuint				gles3CopyFbo = 0;			// the captures' destination

static idCVar r_gles3FrameRestart( "r_gles3FrameRestart", "1", CVAR_RENDERER | CVAR_BOOL,
	"a view's _currentRender / _currentDepth capture ends the frame's pass and goes on in fresh targets started from the "
	"old ones by one draw (nothing loaded, no copy); 0 the copy out of the frame and its pass resumed" );

// RB_GLES3_FrameRestart: the colour and depth textures of the pass a capture ended, which _currentRender and
// _currentDepth read until the frame ends or the next restart; the images they stand for
static GLuint				gles3RestartColor = 0;
static GLuint				gles3RestartDepth = 0;
static const idImage *		gles3RestartRenderImage = NULL;
static const idImage *		gles3RestartDepthImage = NULL;
// nothing drawn since the restart: a capture now takes it as is. Every draw clears it (RB_GLES3_CountDraw): it had been
// cleared only by a draw that found a clear waiting, and a later capture of the view (the soft particles after the fog,
// the post process stages) read the textures of an earlier one, without what was drawn between
bool						gles3RestartUnused = false;
// the restart's textures are the pool's (fresh targets took their place) and go back to it; not so when the frame went
// on in the window (RB_GLES3_FrameRestartToWindow: they are the frame target's own)
static bool					gles3RestartOwned = true;
static bool					gles3RestartDepthOwned = false;	// the depth alone is the pool's (blitted: R_GLES3_EndPassDepth)
// _currentRender / _currentDepth read the restart's textures in place; not so for a view in a corner of the frame, whose
// region was copied into them (RB_GLES3_FrameRestartCopyingView)
static bool					gles3RestartAliased = false;
// the captures of a view's post process stages, its last (RB_GLES3_FrameFinalCaptures): only they move the frame into the
// window, a capture before them (the soft particles' depth) would leave a later one nothing but a copy out of the window
static bool					gles3FinalCaptures = false;
// the view's stencil is read on (the cel outline shells test the silhouettes the material passes wrote): no restart, which
// clears it (RB_GLES3_FrameStencilKept)
static bool					gles3StencilKept = false;
// the driver refused a depth texture with the samples on the tile: a renderbuffer, the copies at captures
static bool					gles3DepthTextureRefused = false;
static int					gles3CopyFboGeneration = -1;

// the retained interface's capture of the window while nothing was copied (RB_GLES3_TakeBackdrop): the image it was made
// for and the frame's colour texture that holds it
static const idImage *		gles3BackdropImage = NULL;
static GLuint				gles3BackdropTexture = 0;
// the texture of the frame's colour that a pass writing the whole frame read the capture from and went on without
// (RB_GLES3_BeginFrameOverwrite): it still holds the captured window, the backdrop's later reads of the frame read it.
// The pool's again when the frame ends or the next capture is taken (RB_GLES3_DropBackdrop)
static GLuint				gles3BackdropHeld = 0;

static void R_GLES3_FrameForgetNames( void ) {
	gles3Frame.colorTexture = 0;
	gles3Frame.colorRenderbuffer = 0;
	gles3Frame.depthStencil = 0;
	gles3Frame.depthTexture = false;
	gles3Frame.depthIsTexture = false;
	gles3Frame.fbo = 0;
	gles3Frame.readFbo = 0;
	gles3Frame.width = gles3Frame.height = gles3Frame.samples = 0;
	gles3Frame.colorFormat = 0;
	gles3Frame.mode = GLES3_MSAA_NONE;
	gles3Frame.active = false;
	gles3Frame.clearPending = false;
	gles3Frame.generation = tr.glContextGeneration;
	R_GLES3_NotePendingClear();
	// (a lost context took the restart's textures with it)
	gles3RestartColor = gles3RestartDepth = 0;
	gles3RestartRenderImage = gles3RestartDepthImage = NULL;
	gles3RestartUnused = false;
	gles3BackdropImage = NULL;
	gles3BackdropHeld = 0;
}

static void RB_GLES3_DropBackdrop( void ) {
	gles3BackdropImage = NULL;
	if ( gles3BackdropHeld != 0 ) {
		R_GLES3_ReleaseTarget( gles3BackdropHeld, false );
		gles3BackdropHeld = 0;
	}
}

static void R_GLES3_FrameReleaseAttachments( void ) {
	RB_GLES3_DropBackdrop();
	R_GLES3_ReleaseTarget( gles3Frame.colorTexture, false );
	R_GLES3_ReleaseTarget( gles3Frame.colorRenderbuffer, true );
	R_GLES3_ReleaseTarget( gles3Frame.depthStencil, !gles3Frame.depthIsTexture );
	gles3Frame.colorTexture = gles3Frame.colorRenderbuffer = gles3Frame.depthStencil = 0;
	gles3Frame.depthTexture = false;
	gles3Frame.depthIsTexture = false;
}

/*
====================
R_GLES3_OnTileMsaaAvailable

Whether this context multisamples textures on the tile (EXT_multisampled_render_to_texture), asked once per context
and logged: under ANGLE on the phone it answered no with the extension in the context's list (glad's flag or its
entry points missing), and the frame was drawn without MSAA while r_multiSamples said 4. The extension counts when
glad found it or the context lists it; an entry point glad left out comes from SDL's loader or EGL's.
====================
*/
static int	gles3OnTileGeneration = -1;
static bool	gles3OnTileAvailable = false;

static bool R_GLES3_ContextListsExtension( const char *name ) {
	GLint count = 0;
	glGetIntegerv( GL_NUM_EXTENSIONS, &count );
	for ( GLint i = 0; i < count; i++ ) {
		const char *extension = reinterpret_cast<const char *>( glGetStringi( GL_EXTENSIONS, i ) );
		if ( extension != NULL && strcmp( extension, name ) == 0 ) {
			return true;
		}
	}
	return false;
}

/*
====================
R_GLES3_FramebufferFetchMode

EXT_shader_framebuffer_fetch (1) or its non-coherent form (2, a glFramebufferFetchBarrierEXT before a read of what
the pass drew), 0 without either or with r_gles3FramebufferFetch 0. Asked once a context.

0 too under ANGLE where its first framebuffer fetch draw switches every render pass after it, for good, to its fetch
mode (permanentlySwitchToFramebufferFetchMode: render pass objects on a tile based GPU, angle_framebuffer_fetch_permanent).
On the vivo's Adreno 830 (driver 512.800) one tone mapping frame with the fetch left MSAA 2x at 45 fps instead of 62
until vid_restart, whatever the settings after it: the same render passes, loads and stores (ANGLE's counters), each
pass dearer. The copies the fetch saves cost far less there (tone mapping + MSAA 2x without it: 62 fps).
====================
*/
static int	gles3FetchGeneration = -1;
static int	gles3FetchMode = 0;

int R_GLES3_FramebufferFetchMode( void ) {
	if ( gles3FetchGeneration != tr.glContextGeneration ) {
		gles3FetchGeneration = tr.glContextGeneration;
		gles3FetchMode = R_GLES3_ContextListsExtension( "GL_EXT_shader_framebuffer_fetch" ) ? 1
			: R_GLES3_ContextListsExtension( "GL_EXT_shader_framebuffer_fetch_non_coherent" ) && glFramebufferFetchBarrierEXT != NULL ? 2 : 0;
		const char *why = "";
#if defined( OPR06_ANDROID_RENDERER )
		if ( gles3FetchMode != 0 && angle_enabled() && angle_framebuffer_fetch_permanent() ) {
			gles3FetchMode = 0;
			why = " (ANGLE would switch every later render pass to its fetch mode for good)";
		}
#endif
		common->Printf( "GLES3: framebuffer fetch %s%s\n", gles3FetchMode == 1 ? "coherent" : gles3FetchMode == 2 ? "non-coherent" : "unavailable", why );
	}
	return r_gles3FramebufferFetch.GetBool() ? gles3FetchMode : 0;
}

template<class T> static void R_GLES3_ResolveMissingEntryPoint( T &pointer, const char *name ) {
	if ( pointer == NULL ) {
		pointer = reinterpret_cast<T>( SDL_GL_GetProcAddress( name ) );
	}
	if ( pointer == NULL ) {
		pointer = reinterpret_cast<T>( SDL_EGL_GetProcAddress( name ) );
	}
}

static bool R_GLES3_OnTileMsaaAvailable( void ) {
	if ( gles3OnTileGeneration == tr.glContextGeneration ) {
		return gles3OnTileAvailable;
	}
	gles3OnTileGeneration = tr.glContextGeneration;
	const bool flagged = GLAD_GL_EXT_multisampled_render_to_texture != 0;
	const bool listed = R_GLES3_ContextListsExtension( "GL_EXT_multisampled_render_to_texture" );
	const bool gladTexture = glFramebufferTexture2DMultisampleEXT != NULL;
	const bool gladStorage = glRenderbufferStorageMultisampleEXT != NULL;
	GLint maxSamples = 0;
	if ( flagged || listed ) {
		R_GLES3_ResolveMissingEntryPoint( glad_glFramebufferTexture2DMultisampleEXT, "glFramebufferTexture2DMultisampleEXT" );
		R_GLES3_ResolveMissingEntryPoint( glad_glRenderbufferStorageMultisampleEXT, "glRenderbufferStorageMultisampleEXT" );
		glGetIntegerv( GL_MAX_SAMPLES_EXT, &maxSamples );
	}
	gles3OnTileAvailable = ( flagged || listed ) && glFramebufferTexture2DMultisampleEXT != NULL
		&& glRenderbufferStorageMultisampleEXT != NULL && maxSamples > 1;
	common->Printf( "GLES3: MSAA on the tile %s: EXT_multisampled_render_to_texture glad %s, context %s; "
		"entry points %s/%s from glad, %s/%s now; GL_MAX_SAMPLES_EXT %d\n",
		gles3OnTileAvailable ? "available" : "unavailable", flagged ? "yes" : "no", listed ? "yes" : "no",
		gladTexture ? "yes" : "no", gladStorage ? "yes" : "no",
		glFramebufferTexture2DMultisampleEXT != NULL ? "yes" : "no", glRenderbufferStorageMultisampleEXT != NULL ? "yes" : "no",
		static_cast<int>( maxSamples ) );
	return gles3OnTileAvailable;
}

// r_multiSamples as the driver can take it: a power of two up to its maximum, 0 for none
static int R_GLES3_FrameSamples( gles3MsaaMode_t &mode ) {
	mode = GLES3_MSAA_NONE;
	int requested = r_multiSamples.GetInteger();
	if ( requested <= 1 || gles3Frame.msaaRefused ) {
		return 0;
	}
	const int path = r_gles3MsaaPath.GetInteger();
	// the drivers' limits asked once a context (this runs every frame: RB_GLES3_BeginFrame)
	static int gles3MaxSamplesGeneration = -1;
	static GLint gles3MaxSamplesOnTile = 0;
	static GLint gles3MaxSamplesRenderbuffers = 0;
	if ( gles3MaxSamplesGeneration != tr.glContextGeneration ) {
		gles3MaxSamplesGeneration = tr.glContextGeneration;
		gles3MaxSamplesOnTile = 0;
		if ( R_GLES3_OnTileMsaaAvailable() ) {
			glGetIntegerv( GL_MAX_SAMPLES_EXT, &gles3MaxSamplesOnTile );
		}
		glGetIntegerv( GL_MAX_SAMPLES, &gles3MaxSamplesRenderbuffers );
	}
	GLint maxSamples = 0;
	if ( path != 2 && R_GLES3_OnTileMsaaAvailable() ) {
		mode = GLES3_MSAA_ON_TILE;
		maxSamples = gles3MaxSamplesOnTile;
	} else if ( path != 1 ) {
		mode = GLES3_MSAA_RENDERBUFFERS;
		maxSamples = gles3MaxSamplesRenderbuffers;
	}
	int samples = 1;
	while ( samples * 2 <= requested && samples * 2 <= maxSamples ) {
		samples *= 2;
	}
	if ( samples <= 1 ) {
		mode = GLES3_MSAA_NONE;
		samples = 0;
	}
	// The setting says what is drawn: a count the driver does not take comes down to the most it takes (none
	// without multisampling), so the menu shows the samples paid for, as R_NormalizeMultiSamplesValue does for steps.
	if ( samples != requested ) {
		common->Printf( "GLES3: r_multiSamples %d is more than the driver takes (%d samples at most); using %d\n",
			requested, static_cast<int>( maxSamples ), samples );
		r_multiSamples.SetInteger( samples );
		r_multiSamples.ClearModified();
	}
	return samples;
}

/*
====================
R_GLES3_TileDepthTextureLost

Qualcomm's own GLES driver does not store the depth of a texture drawn with its samples on the tile
(EXT_multisampled_render_to_texture2): what the next pass reads of it, a copy or a blit of it too, is whatever the memory
held. Measured on an Adreno 830 (V@0800.80.2), every texel against what was drawn, 2 and 4 samples: wrong in nearly every
frame ended by eglSwapBuffers, right only when a glReadPixels follows the read at once; the colour beside it is right, and
so is the same depth in a renderbuffer of the samples on the tile taken into a texture by a blit - which UBWC compresses,
the lost one not. The frame's depth is that renderbuffer there and a pass that ends for a capture blits it
(R_GLES3_EndPassDepth). ANGLE on the same phone stores the texture right.
====================
*/
static bool R_GLES3_TileDepthTextureLost( void ) {
	return glConfig.renderer_string != NULL && idStr::FindText( glConfig.renderer_string, "Adreno", false ) != -1
		&& idStr::FindText( glConfig.renderer_string, "ANGLE", false ) == -1;
}

// the frame's depth stencil on the bound framebuffer, as it is stored
static void R_GLES3_AttachFrameDepth( void ) {
	if ( !gles3Frame.depthIsTexture ) {
		glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, gles3Frame.depthStencil );
	} else if ( gles3Frame.mode == GLES3_MSAA_ON_TILE && gles3Frame.samples > 1 ) {
		// EXT_multisampled_render_to_texture2: the samples on the tile, the texture holds what the pass stores
		glFramebufferTexture2DMultisampleEXT( GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, gles3Frame.depthStencil,
			0, gles3Frame.samples );
	} else {
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, gles3Frame.depthStencil, 0 );
	}
}

static bool R_GLES3_AttachFrame( void ) {
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	switch ( gles3Frame.mode ) {
		case GLES3_MSAA_ON_TILE:
			glFramebufferTexture2DMultisampleEXT( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gles3Frame.colorTexture,
				0, gles3Frame.samples );
			break;
		case GLES3_MSAA_RENDERBUFFERS:
			glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, gles3Frame.colorRenderbuffer );
			break;
		default:
			glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gles3Frame.colorTexture, 0 );
			break;
	}
	R_GLES3_AttachFrameDepth();
	const GLenum status = glCheckFramebufferStatus( GL_FRAMEBUFFER );
	if ( status != GL_FRAMEBUFFER_COMPLETE ) {
		common->Warning( "GLES3: the %dx%d frame target with %d samples is incomplete (0x%04x)", gles3Frame.width,
			gles3Frame.height, gles3Frame.samples, status );
		return false;
	}
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.readFbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gles3Frame.colorTexture, 0 );
	return glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
}

/*
====================
R_GLES3_FloatFrameAvailable

Whether the context renders into RGBA16F (r_hdrSceneTarget's scene target): OpenGL ES 3.2, or
EXT_color_buffer_half_float / EXT_color_buffer_float.
====================
*/
static int	gles3FloatGeneration = -1;
static bool	gles3FloatAvailable = false;

bool R_GLES3_FloatFrameAvailable( void ) {
	if ( gles3FloatGeneration != tr.glContextGeneration ) {
		gles3FloatGeneration = tr.glContextGeneration;
		GLint major = 0, minor = 0;
		glGetIntegerv( GL_MAJOR_VERSION, &major );
		glGetIntegerv( GL_MINOR_VERSION, &minor );
		gles3FloatAvailable = major > 3 || ( major == 3 && minor >= 2 )
			|| R_GLES3_ContextListsExtension( "GL_EXT_color_buffer_half_float" )
			|| R_GLES3_ContextListsExtension( "GL_EXT_color_buffer_float" );
		common->Printf( "GLES3: float colour targets %s (OpenGL ES %d.%d)\n", gles3FloatAvailable ? "available" : "unavailable",
			static_cast<int>( major ), static_cast<int>( minor ) );
	}
	return gles3FloatAvailable;
}

/*
====================
R_GLES3_PackedFloatTargetAvailable

Whether the context renders into R11F_G11F_B10F (OpenGL ES 3.2, or EXT_color_buffer_float; EXT_color_buffer_half_float
alone does not): the colour-only float targets (the bloom) at half the bytes of RGBA16F. A driver that leaves such a
target incomplete turns it off for the context (R_GLES3_RefusePackedFloatTarget).
====================
*/
static int	gles3PackedFloatGeneration = -1;
static bool	gles3PackedFloatAvailable = false;

bool R_GLES3_PackedFloatTargetAvailable( void ) {
	if ( gles3PackedFloatGeneration != tr.glContextGeneration ) {
		gles3PackedFloatGeneration = tr.glContextGeneration;
		GLint major = 0, minor = 0;
		glGetIntegerv( GL_MAJOR_VERSION, &major );
		glGetIntegerv( GL_MINOR_VERSION, &minor );
		gles3PackedFloatAvailable = major > 3 || ( major == 3 && minor >= 2 )
			|| R_GLES3_ContextListsExtension( "GL_EXT_color_buffer_float" );
		common->Printf( "GLES3: R11F_G11F_B10F colour targets %s\n", gles3PackedFloatAvailable ? "available" : "unavailable" );
	}
	return gles3PackedFloatAvailable;
}

void R_GLES3_RefusePackedFloatTarget( void ) {
	if ( gles3PackedFloatAvailable ) {
		common->Warning( "GLES3: the driver does not complete an R11F_G11F_B10F target: RGBA16F in its place" );
	}
	gles3PackedFloatGeneration = tr.glContextGeneration;
	gles3PackedFloatAvailable = false;
}

// what R_GLES3_FloatFrameAvailable found on the render thread, without GL: false until it ran for this context
bool R_GLES3_FloatFrameKnownAvailable( void ) {
	return gles3FloatGeneration == tr.glContextGeneration && gles3FloatAvailable;
}

/*
====================
R_GLES3_EnsureFrameTarget

The frame target as r_multiSamples and r_hdrSceneTarget ask, made again when either changes. A target the driver
does not complete gives up what it can, in order: the float colour (the scene stays in RGBA8, with its samples), then
the samples (one sample until a restart).
====================
*/
static bool R_GLES3_EnsureFrameTarget( int width, int height, bool scene, bool hdr ) {
	( void )R_GLES3_FloatFrameAvailable();		// known from the first frame on (RB_DepthOfFieldAvailable asks off the render thread)
	if ( gles3Frame.generation != tr.glContextGeneration ) {
		R_GLES3_FrameForgetNames();
		gles3Frame.msaaRefused = false;
		gles3Frame.floatRefused = false;
	}
	gles3MsaaMode_t mode;
	int samples = R_GLES3_FrameSamples( mode );
	// RGBA8, the scene too (2026-12-18, the owner's call): an RGBA16F scene doubled every byte the tiles moved for it --
	// each store of the pass, each copy of _currentRender, every effect reading the scene, its copy into the frame at
	// the view's end -- and the phone throttled within half a minute of r_hdrToneMap 1. The bloom and the tone mapping
	// read the scene's 0..1, as PREY's 8-bit back buffer held it (its destination alpha saturating at one included).
	( void )hdr;
	GLenum colorFormat = GL_RGBA8;
	// the depth in a texture while an effect reads it (no copy of it then): of one sample, as it is stored
	const bool depthTexture = samples == 0 && gles3FrameDepthRead;
	// the depth in a texture wherever the driver takes one, so a capture can end the pass and read what it stored
	// (RB_GLES3_FrameRestart): of one sample, or with the samples on the tile (EXT_multisampled_render_to_texture2)
	auto depthIsTextureFor = [depthTexture]( int samples, gles3MsaaMode_t mode ) -> bool {
		return depthTexture || ( !gles3DepthTextureRefused && ( samples == 0 || ( mode == GLES3_MSAA_ON_TILE
			&& !R_GLES3_TileDepthTextureLost() && GLAD_GL_EXT_multisampled_render_to_texture2 && glFramebufferTexture2DMultisampleEXT != NULL ) ) );
	};
	if ( gles3Frame.fbo != 0 && gles3Frame.width == width && gles3Frame.height == height
			&& gles3Frame.samples == samples && gles3Frame.mode == mode && gles3Frame.colorFormat == colorFormat
			&& gles3Frame.depthTexture == depthTexture && gles3Frame.depthIsTexture == depthIsTextureFor( samples, mode ) ) {
		return true;
	}
	if ( gles3Frame.fbo == 0 ) {
		glGenFramebuffers( 1, &gles3Frame.fbo );
		glGenFramebuffers( 1, &gles3Frame.readFbo );
	}
	for ( int attempt = 0; attempt < 4; attempt++ ) {
		R_GLES3_FrameReleaseAttachments();
		gles3Frame.width = width;
		gles3Frame.height = height;
		gles3Frame.samples = samples;
		gles3Frame.mode = mode;
		gles3Frame.colorFormat = colorFormat;
		const int tileSamples = mode == GLES3_MSAA_ON_TILE ? samples : 0;
		gles3TargetDesc_t color = { false, width, height, colorFormat, 0, false, true, tileSamples };
		const bool depthIsTexture = depthIsTextureFor( samples, mode );
		gles3TargetDesc_t depth = { !depthIsTexture, width, height, GL_DEPTH24_STENCIL8, depthIsTexture ? 0 : samples,
			!depthIsTexture && mode == GLES3_MSAA_ON_TILE, false, depthIsTexture ? tileSamples : 0 };
		gles3Frame.depthTexture = depthTexture;
		gles3Frame.depthIsTexture = depthIsTexture;
		gles3Frame.colorTexture = R_GLES3_AcquireTarget( color, scene ? "scene colour" : "frame colour" );
		gles3Frame.depthStencil = R_GLES3_AcquireTarget( depth, scene ? "scene depth stencil" : "frame depth stencil" );
		if ( mode == GLES3_MSAA_RENDERBUFFERS ) {
			gles3TargetDesc_t msaaColor = { true, width, height, colorFormat, samples, false, false };
			gles3Frame.colorRenderbuffer = R_GLES3_AcquireTarget( msaaColor, scene ? "scene colour samples" : "frame colour samples" );
		}
		const bool made = gles3Frame.colorTexture != 0 && gles3Frame.depthStencil != 0
			&& ( mode != GLES3_MSAA_RENDERBUFFERS || gles3Frame.colorRenderbuffer != 0 );
		if ( made && R_GLES3_AttachFrame() ) {
			common->Printf( "GLES3: %s target %dx%d %s, %s\n", scene ? "scene" : "frame", width, height,
				colorFormat == GL_RGBA16F ? "RGBA16F" : "RGBA8",
				mode == GLES3_MSAA_ON_TILE ? va( "%d samples on the tile", samples )
				: mode == GLES3_MSAA_RENDERBUFFERS ? va( "%d samples in renderbuffers", samples ) : "no MSAA" );
			if ( !scene ) {
				R_PublishMainSceneSamples( samples );
			}
			return true;
		}
		if ( depthIsTexture && !depthTexture && samples > 0 ) {
			// the samples' depth in a texture refused: a renderbuffer from now on, the captures copy
			common->Warning( "GLES3: the driver refused a depth texture with %d samples on the tile: captures copy the frame", samples );
			gles3DepthTextureRefused = true;
			continue;
		}
		if ( colorFormat != GL_RGBA8 ) {
			// the float colour refused: the scene in RGBA8 from now on, its samples kept
			common->Warning( "GLES3: the driver refused an RGBA16F scene target with %d samples: no HDR scene", samples );
			gles3Frame.floatRefused = true;
			colorFormat = GL_RGBA8;
			continue;
		}
		if ( samples == 0 ) {
			break;
		}
		// the samples refused: one sample from now on
		gles3Frame.msaaRefused = true;
		samples = 0;
		mode = GLES3_MSAA_NONE;
	}
	R_GLES3_FrameReleaseAttachments();
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
	glDeleteFramebuffers( 1, &gles3Frame.fbo );
	glDeleteFramebuffers( 1, &gles3Frame.readFbo );
	R_GLStateCache().NotifyFramebufferDeleted( gles3Frame.fbo );
	R_GLStateCache().NotifyFramebufferDeleted( gles3Frame.readFbo );
	gles3Frame.fbo = gles3Frame.readFbo = 0;
	return false;
}

bool RB_GLES3_FrameTargetActive( void ) {
	return gles3Frame.active;
}

static int R_GLES3_WindowSamples( void );
// the samples the frame draws with: the frame target's, the window's for a frame drawn straight into it
int RB_GLES3_FrameSamples( void ) {
	if ( gles3Frame.active ) {
		return gles3Frame.samples;
	}
	return gles3WindowFrame && backEnd.renderTexture == NULL ? R_GLES3_WindowSamples() : 0;
}

// the colour format the view draws into (GL_RGBA8 since 2026-12-18), 0 without the frame target
GLenum RB_GLES3_FrameColorFormat( void ) {
	return gles3Frame.active ? gles3Frame.colorFormat : 0;
}

// the view's colour texture where it is the attachment itself (no samples: a framebuffer fetch reads the pixel, not a
// sample of it), so the post process reads it without a copy; 0 for samples, a render texture of the game's, no frame
GLuint RB_GLES3_FrameColorInPlace( int &width, int &height ) {
	if ( !gles3Frame.active || backEnd.renderTexture != NULL || gles3Frame.mode != GLES3_MSAA_NONE || gles3Frame.samples > 1 ) {
		return 0;
	}
	width = gles3Frame.width;
	height = gles3Frame.height;
	return gles3Frame.colorTexture;
}

GLuint RB_GLES3_FrameFramebuffer( void ) {
	return gles3Frame.active ? gles3Frame.fbo : 0;
}

/*
===============================================================================

	The surfaces' clears

	The frame and a capture (below) begin with a clear of everything, made where
	their first pass begins: at the first draw, clear, copy or read of them, not
	where they are bound. Bound and cleared at the start of the frame, the frame's
	pass was ended by the shadow, SSAO and capture passes that run before the first
	view draws into it, and the tile GPU wrote the cleared frame out and read it
	back in for the view.

===============================================================================
*/

static int R_GLES3_StencilClearValue( void ) {
	return 1 << ( idMath::ClampInt( 1, 8, glConfig.stencilBits > 0 ? glConfig.stencilBits : 8 ) - 1 );
}

static GLuint RB_GLES3_FrameReadFramebuffer( int x, int y, int width, int height );
static void RB_GLES3_DiscardFrameSamples( bool depthStencil );
static void RB_GLES3_RestoreFrameSamples( void );
static void RB_GLES3_ReleaseRestart( void );

static GLuint R_GLES3_BoundDrawFramebuffer( void ) {
	GLuint drawFbo = 0;
	if ( !R_GLStateCache().TryGetDrawFramebuffer( drawFbo ) ) {
		GLint bound = 0;
		glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &bound );
		drawFbo = static_cast<GLuint>( bound );
	}
	return drawFbo;
}

// the current surface cleared now where its pass begins (a view's start, a read, the composite, the present): bound,
// unscissored and unmasked, leaving what RB_SetBuffer's clear always left (every mask on, the frame's clear values,
// the scissor test on, GL_State forced), which the code after it sets again. No state is asked for.
static void RB_GLES3_ClearSurfaceAtPassStart( void ) {
	gles3Frame.clearPending = false;
	R_GLES3_NotePendingClear();
	R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, gles3Frame.fbo );
	glDisable( GL_SCISSOR_TEST );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glDepthMask( GL_TRUE );
	glStencilMask( 0xff );
	glClearColor( gles3Frame.clearColor[0], gles3Frame.clearColor[1], gles3Frame.clearColor[2], gles3Frame.clearColor[3] );
	glClearDepthf( 1.0f );
	glClearStencil( R_GLES3_StencilClearValue() );
	glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT );
	glEnable( GL_SCISSOR_TEST );
	backEnd.glState.forceGlState = true;
}

// the same clear inside a draw that reached the surface first (RB_GLES3_CountDraw), which none of the paths above
// leaves to it: that draw's masks, scissor test, clear values and draw framebuffer are asked for and put back. Said
// once, as a path that should have cleared it was missed.
static void RB_GLES3_ClearSurfaceNow( GLuint surfaceFbo, const float surfaceClearColor[4] ) {
	static bool reported = false;
	if ( !reported ) {
		reported = true;
		common->Printf( "GLES3: a draw reached the frame before its pass began (its clear made inside the draw)\n" );
	}
	GLboolean colorMask[4] = { GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE };
	GLboolean depthMask = GL_TRUE;
	GLint stencilMask = 0xff;
	GLint stencilBackMask = 0xff;
	GLint clearStencil = 0;
	GLfloat clearColor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	GLfloat clearDepth = 1.0f;
	glGetBooleanv( GL_COLOR_WRITEMASK, colorMask );
	glGetBooleanv( GL_DEPTH_WRITEMASK, &depthMask );
	glGetIntegerv( GL_STENCIL_WRITEMASK, &stencilMask );
	glGetIntegerv( GL_STENCIL_BACK_WRITEMASK, &stencilBackMask );
	glGetFloatv( GL_COLOR_CLEAR_VALUE, clearColor );
	glGetFloatv( GL_DEPTH_CLEAR_VALUE, &clearDepth );
	glGetIntegerv( GL_STENCIL_CLEAR_VALUE, &clearStencil );
	const GLboolean scissor = glIsEnabled( GL_SCISSOR_TEST );
	const GLuint drawFbo = R_GLES3_BoundDrawFramebuffer();

	R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, surfaceFbo );
	glDisable( GL_SCISSOR_TEST );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glDepthMask( GL_TRUE );
	glStencilMask( 0xff );
	glClearColor( surfaceClearColor[0], surfaceClearColor[1], surfaceClearColor[2], surfaceClearColor[3] );
	glClearDepthf( 1.0f );
	glClearStencil( R_GLES3_StencilClearValue() );
	glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT );

	glClearColor( clearColor[0], clearColor[1], clearColor[2], clearColor[3] );
	glClearDepthf( clearDepth );
	glClearStencil( clearStencil );
	glColorMask( colorMask[0], colorMask[1], colorMask[2], colorMask[3] );
	glDepthMask( depthMask );
	glStencilMaskSeparate( GL_FRONT, static_cast<GLuint>( stencilMask ) );
	glStencilMaskSeparate( GL_BACK, static_cast<GLuint>( stencilBackMask ) );
	if ( scissor ) {
		glEnable( GL_SCISSOR_TEST );
	}
	R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, drawFbo );
}

// the current surface's first pass begins (a view's start, a read of it, the composite, the present): its clear
// first, if it still waits
// the window's clear where its pass begins (a frame drawn straight into it), as RB_GLES3_ClearSurfaceAtPassStart's
static void RB_GLES3_ClearWindowAtPassStart( void ) {
	gles3WindowClearPending = false;
	R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
	glDisable( GL_SCISSOR_TEST );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glDepthMask( GL_TRUE );
	glStencilMask( 0xff );
	glClearColor( gles3WindowClearColor[0], gles3WindowClearColor[1], gles3WindowClearColor[2], gles3WindowClearColor[3] );
	glClearDepthf( 1.0f );
	glClearStencil( R_GLES3_StencilClearValue() );
	glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT );
	glEnable( GL_SCISSOR_TEST );
	backEnd.glState.forceGlState = true;
}

void RB_GLES3_ClearPendingSurface( void ) {
	if ( gles3Frame.clearPending && gles3Frame.fbo != 0 ) {
		RB_GLES3_ClearSurfaceAtPassStart();
	} else if ( gles3WindowClearPending ) {
		RB_GLES3_ClearWindowAtPassStart();
	}
}

// a view's start or RC_CLEAR_RENDERTARGET: the pending clear first when the bound draw framebuffer is the surface
// waiting for it
void RB_GLES3_ClearPendingForPass( void ) {
	if ( gles3PendingClearFbo != 0 && R_GLES3_BoundDrawFramebuffer() == gles3PendingClearFbo ) {
		RB_GLES3_ClearPendingSurface();
	} else if ( gles3WindowClearPending && R_GLES3_BoundDrawFramebuffer() == 0 ) {
		RB_GLES3_ClearWindowAtPassStart();
	}
}

// a draw (RB_GLES3_CountDraw): the same, its state kept
void RB_GLES3_ClearPendingForDraw( void ) {
	gles3RestartUnused = false;
	if ( gles3PendingClearFbo != 0 && R_GLES3_BoundDrawFramebuffer() == gles3PendingClearFbo
			&& gles3Frame.clearPending && gles3Frame.fbo != 0 ) {
		gles3Frame.clearPending = false;
		R_GLES3_NotePendingClear();
		RB_GLES3_ClearSurfaceNow( gles3Frame.fbo, gles3Frame.clearColor );
	} else if ( gles3WindowClearPending && R_GLES3_BoundDrawFramebuffer() == 0 ) {
		gles3WindowClearPending = false;
		RB_GLES3_ClearSurfaceNow( 0, gles3WindowClearColor );
	}
}

/*
===============================================================================

	Capture targets

	A subview copied into an image (R_GenerateSubViews' first pass: remote
	cameras, the render map mirrors and portals, PREY's portal render maps) is
	drawn in the frame's corner and copied out by the RC_COPY_RENDERs after it.
	Drawn into the frame, it ended the frame's pass and the next view read the
	whole frame back in. Here it draws into a surface of its own, just big enough
	for its viewport and its copies, from the first view drawn under it (its
	skybox, its direct portals and mirrors) to the last of its copies: that
	surface's pass clears and stores the capture's corner alone, and its
	attachments go back to the pool after the copies, never stored again.
	The surface stands in for the frame meanwhile (as the scene target does), so
	everything that reads "the frame" during those views reads it. Captures nest:
	one met inside another's views covers it until its own copies are done.

===============================================================================
*/

static const int			GLES3_MAX_CAPTURES = 4;
struct gles3Capture_t {
	const viewDef_t *		root;		// the captured view: the views drawn under it lead to it by their direct links
	const emptyCommand_t *	end;		// the first command after its copies
};
static gles3FrameTarget_t	gles3CaptureSurface[ GLES3_MAX_CAPTURES ];	// each depth's framebuffers, kept for the next
static gles3FrameTarget_t	gles3CaptureUnder[ GLES3_MAX_CAPTURES ];	// the surface a capture covers
static gles3Capture_t		gles3Captures[ GLES3_MAX_CAPTURES ];
static int					gles3NumCaptures = 0;

// tr_subview.cpp's direct links: the skybox and the direct portals and mirrors are drawn into their parent's surface
static bool R_GLES3_DrawnUnderParent( const viewDef_t *view ) {
	const viewDef_t *parent = view->superView;
	if ( !view->isSubview || parent == NULL ) {
		return false;
	}
	if ( parent->skyboxSubview == view ) {
		return true;
	}
	for ( int i = 0; i < parent->numDirectSubviews; i++ ) {
		if ( parent->directSubviews[i] == view ) {
			return true;
		}
	}
	return false;
}

// the view whose surface the view draws into
const viewDef_t *R_GLES3_SurfaceRoot( const viewDef_t *view ) {
	for ( int depth = 0; depth < 16 && view != NULL && R_GLES3_DrawnUnderParent( view ); depth++ ) {
		view = view->superView;
	}
	return view;
}

static const emptyCommand_t *R_GLES3_NextCommand( const emptyCommand_t *cmd ) {
	return reinterpret_cast<const emptyCommand_t *>( cmd->next );
}

static void RB_GLES3_PopCapture( void ) {
	const int index = --gles3NumCaptures;
	// nothing of the capture is read again: given up, never stored
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum everything[2] = { GL_COLOR_ATTACHMENT0, GL_DEPTH_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 2, everything );
	// the pool may delete the attachments once nobody holds them: the framebuffers let go of them first
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0 );
	glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0 );
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.readFbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0 );
	R_GLES3_FrameReleaseAttachments();
	gles3CaptureSurface[index].fbo = gles3Frame.fbo;
	gles3CaptureSurface[index].readFbo = gles3Frame.readFbo;
	gles3CaptureSurface[index].generation = gles3Frame.generation;
	gles3Frame = gles3CaptureUnder[index];
	R_GLES3_NotePendingClear();
	R_SetDefaultFramebufferStandIn( gles3Frame.fbo );
	if ( backEnd.renderTexture != NULL ) {
		backEnd.renderTexture->MakeCurrent();
	} else {
		idRenderTexture::BindNull();
	}
	RB_GLES3_InvalidateGeometryState();
	backEnd.glState.forceGlState = true;
}

static void RB_GLES3_PopAllCaptures( void ) {
	while ( gles3NumCaptures > 0 ) {
		RB_GLES3_PopCapture();
	}
}

static void RB_GLES3_RebindDrawTarget( void );

static bool RB_GLES3_PushCapture( const viewDef_t *root, const emptyCommand_t *end, int width, int height ) {
	if ( gles3NumCaptures >= GLES3_MAX_CAPTURES ) {
		return false;
	}
	const int index = gles3NumCaptures;
	gles3FrameTarget_t &kept = gles3CaptureSurface[index];
	if ( kept.generation != tr.glContextGeneration ) {
		kept.fbo = kept.readFbo = 0;
		kept.generation = tr.glContextGeneration;
	}
	if ( kept.fbo == 0 ) {
		glGenFramebuffers( 1, &kept.fbo );
		glGenFramebuffers( 1, &kept.readFbo );
	}
	gles3CaptureUnder[index] = gles3Frame;
	const gles3FrameTarget_t &under = gles3CaptureUnder[index];
	// the frame's samples and MSAA path, RGBA8
	gles3Frame.fbo = kept.fbo;
	gles3Frame.readFbo = kept.readFbo;
	gles3Frame.generation = tr.glContextGeneration;
	gles3Frame.width = width;
	gles3Frame.height = height;
	gles3Frame.colorFormat = GL_RGBA8;
	gles3Frame.colorTexture = gles3Frame.colorRenderbuffer = gles3Frame.depthStencil = 0;
	gles3Frame.depthTexture = false;		// (the surface under it may keep its depth in one)
	gles3Frame.depthIsTexture = false;		// its depth a renderbuffer of the surface's samples (released as one)
	const gles3TargetDesc_t color = { false, width, height, GL_RGBA8, 0, false, true,
		under.mode == GLES3_MSAA_ON_TILE ? under.samples : 0 };
	const gles3TargetDesc_t depth = { true, width, height, GL_DEPTH24_STENCIL8, under.samples, under.mode == GLES3_MSAA_ON_TILE, false };
	gles3Frame.colorTexture = R_GLES3_AcquireTarget( color, "capture colour" );
	gles3Frame.depthStencil = R_GLES3_AcquireTarget( depth, "capture depth stencil" );
	if ( under.mode == GLES3_MSAA_RENDERBUFFERS ) {
		const gles3TargetDesc_t samples = { true, width, height, GL_RGBA8, under.samples, false, false };
		gles3Frame.colorRenderbuffer = R_GLES3_AcquireTarget( samples, "capture colour samples" );
	}
	const bool made = gles3Frame.colorTexture != 0 && gles3Frame.depthStencil != 0
		&& ( under.mode != GLES3_MSAA_RENDERBUFFERS || gles3Frame.colorRenderbuffer != 0 );
	if ( !made || !R_GLES3_AttachFrame() ) {
		R_GLES3_FrameReleaseAttachments();
		gles3Frame = gles3CaptureUnder[index];
		R_GLES3_NotePendingClear();
		RB_GLES3_RebindDrawTarget();
		return false;
	}
	// cleared where its first pass begins, in the frame's clear colour (the corner of the frame it stands in for)
	gles3Frame.clearPending = true;
	memcpy( gles3Frame.clearColor, under.clearColor, sizeof( gles3Frame.clearColor ) );
	gles3Captures[index].root = root;
	gles3Captures[index].end = end;
	gles3NumCaptures++;
	R_GLES3_NotePendingClear();
	R_SetDefaultFramebufferStandIn( gles3Frame.fbo );
	idRenderTexture::BindNull();
	RB_GLES3_InvalidateGeometryState();
	backEnd.glState.forceGlState = true;
	return true;
}

static void RB_GLES3_BeginCaptureFor( const emptyCommand_t *cmd );

/*
====================
RB_GLES3_BeforeBackEndCommand

tr_backend.cpp's command loop, before each command: the captures that command is past end, and the first view drawn
into a capture's surface begins it.
====================
*/
void RB_GLES3_BeforeBackEndCommand( const emptyCommand_t *cmd ) {
	while ( gles3NumCaptures > 0 && gles3Captures[ gles3NumCaptures - 1 ].end == cmd ) {
		RB_GLES3_PopCapture();
	}
	RB_GLES3_BeginCaptureFor( cmd );
	// the passes of the views drawn into one surface, before the first of them draws (into the capture just begun)
	if ( cmd != NULL ) {
		RB_GLES3_PrepareViewGroup( cmd );
	}
}

static void RB_GLES3_BeginCaptureFor( const emptyCommand_t *cmd ) {
	if ( cmd == NULL || cmd->commandId != RC_DRAW_VIEW || !r_gles3CaptureTargets.GetBool() || !gles3Frame.active
			|| gles3SceneActive || backEnd.renderTexture != NULL || tr.viewportOffset[0] != 0 || tr.viewportOffset[1] != 0
			|| gles3NumCaptures >= GLES3_MAX_CAPTURES ) {
		return;
	}
	const viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
	const viewDef_t *root = view != NULL ? R_GLES3_SurfaceRoot( view ) : NULL;
	if ( root == NULL || !root->isSubview || ( gles3NumCaptures > 0 && gles3Captures[ gles3NumCaptures - 1 ].root == root ) ) {
		return;
	}
	// the captured view's command ahead, the extent of every view drawn under it and of its copies
	int width = 0;
	int height = 0;
	const emptyCommand_t *rootCmd = cmd;
	for ( int scanned = 0; rootCmd != NULL && scanned < 4096; rootCmd = R_GLES3_NextCommand( rootCmd ), scanned++ ) {
		if ( rootCmd->commandId != RC_DRAW_VIEW ) {
			continue;
		}
		const viewDef_t *drawn = reinterpret_cast<const drawSurfsCommand_t *>( rootCmd )->viewDef;
		if ( drawn != NULL && R_GLES3_SurfaceRoot( drawn ) == root ) {
			width = Max( width, drawn->viewport.x2 + 1 );
			height = Max( height, drawn->viewport.y2 + 1 );
			if ( drawn->viewport.x1 < 0 || drawn->viewport.y1 < 0 ) {
				return;
			}
		}
		if ( drawn == root ) {
			break;
		}
	}
	if ( rootCmd == NULL || rootCmd->commandId != RC_DRAW_VIEW
			|| reinterpret_cast<const drawSurfsCommand_t *>( rootCmd )->viewDef != root ) {
		return;
	}
	int copies = 0;
	const emptyCommand_t *end = R_GLES3_NextCommand( rootCmd );
	for ( ; end != NULL && end->commandId == RC_COPY_RENDER; end = R_GLES3_NextCommand( end ) ) {
		const copyRenderCommand_t *copy = reinterpret_cast<const copyRenderCommand_t *>( end );
		if ( copy->x < 0 || copy->y < 0 ) {
			return;
		}
		width = Max( width, copy->x + copy->imageWidth );
		height = Max( height, copy->y + copy->imageHeight );
		copies++;
	}
	// not captured (the view stays in the frame), or the copies end the list (nothing would end the capture)
	if ( copies == 0 || end == NULL || width <= 0 || height <= 0 || width > glConfig.vidWidth || height > glConfig.vidHeight ) {
		return;
	}
	( void )RB_GLES3_PushCapture( root, end, width, height );
}

/*
====================
R_GLES3_SurfaceDepthReadAhead

Whether the depth and stencil of the surface the view drew into (the frame, a capture) may be read after cmd before
a 3D view drawn into it, or a clear of it, overwrites them: a depth copy, a command this does not know, or the end of
the list (a frame can go on in the next one). Views and copies while a render texture of the game's is bound (a
retained menu layer) are not the surface's.
====================
*/
static bool R_GLES3_SurfaceDepthReadAhead( const emptyCommand_t *cmd, bool intoRenderTexture ) {
	for ( ; cmd != NULL; cmd = R_GLES3_NextCommand( cmd ) ) {
		switch ( cmd->commandId ) {
			case RC_DRAW_VIEW: {
				const viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
				if ( !intoRenderTexture && view != NULL && view->viewEntitys != NULL && view->numDrawSurfs > 0 ) {
					return false;		// a 3D view that draws: it clears them
				}
				break;
			}
			case RC_COPY_RENDER:
				if ( !intoRenderTexture && reinterpret_cast<const copyRenderCommand_t *>( cmd )->copyDepth ) {
					return true;
				}
				break;
			case RC_SET_RENDERTEXTURE:
				intoRenderTexture = reinterpret_cast<const setRenderTargetCommand_t *>( cmd )->renderTexture != NULL;
				break;
			case RC_CLEAR_RENDERTARGET:
				if ( !intoRenderTexture && reinterpret_cast<const renderClearBufferCommand_t *>( cmd )->clearDepth ) {
					return false;
				}
				break;
			case RC_SWAP_BUFFERS:
			case RC_SET_BUFFER:
				return false;
			case RC_NOP:
			case RC_SET_POSTPROCESS_SOURCE_SIZE:
			case RC_SET_POSTPROCESS_SOURCE_COLOR_SPACE:
			case RC_SET_POSTPROCESS_SMAA_QUALITY:
			case RC_DRAW_SPECIAL_EFFECTS:
			case RC_UPLOAD_IMAGE_REGION:
				break;
			default:
				return true;	// resolves, VR targets, the temporal presentation: kept
		}
	}
	return true;
}

static void R_GLES3_InvalidateSurfaceDepth( void ) {
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum depthStencil[1] = { GL_DEPTH_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, depthStencil );
}

/*
====================
RB_GLES3_DiscardViewDepth

The end of a subview drawn into the frame or a capture: the next view's own passes (its shadow maps) or the capture's
copy end the surface's pass right after it, and its depth and stencil are not stored when nothing reads them before
the next 3D view clears them (every 3D view clears its own, a 2D view leaves them alone). The other views' depth goes
at the present, the same pass.
====================
*/
void RB_GLES3_DiscardViewDepth( const emptyCommand_t *next ) {
	if ( !gles3Frame.active || gles3SceneActive || backEnd.renderTexture != NULL || backEnd.viewDef == NULL
			|| !backEnd.viewDef->isSubview || R_GLES3_SurfaceDepthReadAhead( next, false ) ) {
		return;
	}
	R_GLES3_InvalidateSurfaceDepth();
}

/*
====================
RB_GLES3_BeforeRenderTexture

RC_SET_RENDERTEXTURE from the frame to a render texture of the game's (a retained menu layer drawn again): the
frame's pass ends there and goes on after it, its depth and stencil not stored and read back when nothing reads them
before a 3D view or a clear overwrites them (the menus' 2D draws never do).
====================
*/
void RB_GLES3_BeforeRenderTexture( const emptyCommand_t *next ) {
	if ( !gles3Frame.active || gles3SceneActive || backEnd.renderTexture != NULL || gles3Frame.clearPending
			|| R_GLES3_SurfaceDepthReadAhead( next, true ) ) {
		return;
	}
	R_GLES3_InvalidateSurfaceDepth();
}

/*
====================
RB_GLES3_PlanLayersAhead / RB_GLES3_NextBackEndCommand

A retained interface layer (RC_SET_RENDERTEXTURE to a render texture of the game's, its clear and its 2D views: a group
of the pause menu or the console drawn at a fraction of its opacity) drawn where it stands ended the frame's pass, and
the frame's colour was loaded back for the composite after it: two a frame in the pause menu and under the console
(the phone, ANGLE's counters: 2 colour loads, 5 render passes for 3). Its draws read nothing the frame drew, so the
backend draws it ahead of the frame's first pass instead, right after the frame's RC_SET_BUFFER (whose clear waits for
the frame's first draw: RB_GLES3_ClearPendingForPass / ForDraw clear only the bound surface), and binds the frame again
after the layers: the frame stays one pass, the composite reads a finished layer.

The same pixels, so only a layer that nothing before it touches: its target named by no command before it (no layer
drawn into it, no 2D draw reading it), its commands 2D views, clears and no-ops, its views' materials reading no image
a command before it wrote (a render texture's, a copy's, _currentRender, _currentDepth, the retained backdrop the soft
focus reads) and no dynamic image, subview or post process. Planned again for every command list (a tiled screenshot
runs one several times); r_gles3LayersAhead 0 draws them in place.
====================
*/
static idCVar r_gles3LayersAhead( "r_gles3LayersAhead", "1", CVAR_RENDERER | CVAR_BOOL,
	"draw the interface's layers (render textures drawn and composited by the retained menus) ahead of the frame's first "
	"render pass when nothing before them in the frame touches them, so the frame's pass is not ended and loaded again "
	"around each" );

static const int GLES3_MAX_LAYERS_AHEAD = 16;
struct gles3LayerAhead_t {
	const emptyCommand_t	*first;		// its RC_SET_RENDERTEXTURE
	const emptyCommand_t	*last;		// its last command
	const emptyCommand_t	*end;		// the RC_SET_RENDERTEXTURE after it, where the commands go on
};
static gles3LayerAhead_t			gles3LayersAhead[GLES3_MAX_LAYERS_AHEAD];
static int							gles3NumLayersAhead = 0;
static const emptyCommand_t			*gles3LayersAnchor = NULL;	// the RC_SET_BUFFER they are drawn after
static int							gles3LayerAheadIndex = -1;	// the layer being drawn ahead; -1 not yet, -2 done
static setRenderTargetCommand_t		gles3LayersAheadRestore;	// the frame bound again after them

static void R_GLES3_AddRenderTextureImages( idList<const idImage *> &images, const idRenderTexture *target ) {
	for ( int i = 0; i < target->GetNumColorImages(); i++ ) {
		images.AddUnique( target->GetColorImage( i ) );
	}
	if ( target->GetDepthImage() != NULL ) {
		images.AddUnique( target->GetDepthImage() );
	}
}

// the images a 2D view's surfaces read, added; false for one a layer drawn ahead cannot vouch for (a dynamic image, a
// subview, a post process stage)
static bool R_GLES3_ViewImages( const viewDef_t *view, idList<const idImage *> &images ) {
	bool plain = true;
	for ( int i = 0; i < view->numDrawSurfs; i++ ) {
		const drawSurf_t *surf = view->drawSurfs[i];
		const idMaterial *material = surf != NULL ? surf->material : NULL;
		if ( material == NULL ) {
			continue;
		}
		if ( material->GetSort() >= SS_POST_PROCESS || material->HasSubview() ) {
			plain = false;
		}
		for ( int s = 0; s < material->GetNumStages(); s++ ) {
			const shaderStage_t *stage = material->GetStage( s );
			if ( stage->texture.dynamic != DI_STATIC ) {
				plain = false;
			}
			if ( stage->texture.image != NULL ) {
				images.AddUnique( stage->texture.image );
			}
			const newShaderStage_t *newStage = stage->newStage;
			for ( int f = 0; newStage != NULL && f < newStage->numFragmentProgramImages; f++ ) {
				if ( newStage->fragmentProgramImages[f] != NULL ) {
					images.AddUnique( newStage->fragmentProgramImages[f] );
				}
			}
			// a GLSL stage's images (the retained interface's: the soft focus under a menu reads the window's capture and
			// its blur's targets through them; unseen, its layer went ahead of the menu it blurs and read a black frame)
			for ( int t = 0; newStage != NULL && t < newStage->numShaderTextures; t++ ) {
				if ( newStage->shaderTextureImages[t] != NULL ) {
					images.AddUnique( newStage->shaderTextureImages[t] );
				} else {
					plain = false;
				}
			}
		}
	}
	return plain;
}

static bool R_GLES3_AnyOf( const idList<const idImage *> &images, const idList<const idImage *> &among ) {
	for ( int i = 0; i < images.Num(); i++ ) {
		if ( among.FindIndex( images[i] ) >= 0 ) {
			return true;
		}
	}
	return false;
}

void RB_GLES3_PlanLayersAhead( const emptyCommand_t *cmds ) {
	gles3NumLayersAhead = 0;
	gles3LayersAnchor = NULL;
	gles3LayerAheadIndex = -1;
	if ( !r_gles3LayersAhead.GetBool() ) {
		return;
	}
	// the frame's RC_SET_BUFFER, nothing drawn before it
	const emptyCommand_t *anchor = cmds;
	for ( ; anchor != NULL && anchor->commandId != RC_SET_BUFFER; anchor = R_GLES3_NextCommand( anchor ) ) {
		if ( anchor->commandId != RC_NOP && anchor->commandId != RC_UPLOAD_IMAGE_REGION ) {
			return;
		}
	}
	if ( anchor == NULL ) {
		return;
	}
	// (a frame without a layer, the game's: nothing more to look at)
	bool layers = false;
	for ( const emptyCommand_t *cmd = anchor; cmd != NULL && !layers; cmd = R_GLES3_NextCommand( cmd ) ) {
		layers = cmd->commandId == RC_SET_RENDERTEXTURE && reinterpret_cast<const setRenderTargetCommand_t *>( cmd )->renderTexture != NULL;
	}
	if ( !layers ) {
		return;
	}
	idList<const idImage *> written;	// what the commands so far write
	idList<const idImage *> read;		// what their 2D views read
	written.AddUnique( globalImages->currentRenderImage );
	written.AddUnique( globalImages->currentDepthImage );
	const idImage *backdrop = globalImages->GetImage( "_retainedBackdrop" );
	if ( backdrop != NULL ) {
		written.AddUnique( backdrop );
	}
	idList<const idImage *> images;
	const emptyCommand_t *cmd = R_GLES3_NextCommand( anchor );
	while ( cmd != NULL ) {
		switch ( cmd->commandId ) {
			case RC_SET_RENDERTEXTURE: {
				const setRenderTargetCommand_t *set = reinterpret_cast<const setRenderTargetCommand_t *>( cmd );
				const idRenderTexture *target = set->renderTexture;
				bool ahead = target != NULL && set->feedbackRenderTexture == NULL && target->GetNumColorImages() > 0
					&& gles3NumLayersAhead < GLES3_MAX_LAYERS_AHEAD;
				idList<const idImage *> targetImages;
				if ( target != NULL ) {
					R_GLES3_AddRenderTextureImages( targetImages, target );
					ahead = ahead && !R_GLES3_AnyOf( targetImages, written ) && !R_GLES3_AnyOf( targetImages, read );
				}
				// its commands, to the next RC_SET_RENDERTEXTURE
				const emptyCommand_t *last = cmd;
				const emptyCommand_t *end = NULL;
				for ( const emptyCommand_t *inside = R_GLES3_NextCommand( cmd ); inside != NULL; inside = R_GLES3_NextCommand( inside ) ) {
					if ( inside->commandId == RC_SET_RENDERTEXTURE ) {
						end = inside;
						break;
					}
					if ( inside->commandId == RC_DRAW_VIEW ) {
						const viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( inside )->viewDef;
						images.SetNum( 0 );
						if ( view == NULL || view->viewEntitys != NULL || !R_GLES3_ViewImages( view, images ) ) {
							ahead = false;		// a 3D view, or a 2D one that reads what can't be told
						}
						ahead = ahead && !R_GLES3_AnyOf( images, written );
						for ( int i = 0; i < images.Num(); i++ ) {
							read.AddUnique( images[i] );
						}
					} else if ( inside->commandId != RC_CLEAR_RENDERTARGET && inside->commandId != RC_NOP
							&& inside->commandId != RC_UPLOAD_IMAGE_REGION ) {
						ahead = false;
						if ( inside->commandId == RC_SET_BUFFER || inside->commandId == RC_SWAP_BUFFERS || inside->commandId == RC_VR_TARGET
								|| inside->commandId == RC_COPY_RENDER || inside->commandId == RC_RESOLVE_MSAA ) {
							end = NULL;		// (what it writes is told below, at the walk's own pace)
							break;
						}
					}
					last = inside;
				}
				if ( ahead && end != NULL ) {
					gles3LayersAhead[ gles3NumLayersAhead++ ] = { cmd, last, end };
				}
				for ( int i = 0; i < targetImages.Num(); i++ ) {
					written.AddUnique( targetImages[i] );
				}
				if ( end == NULL ) {
					// the list ends in it, or a command in it the walk must see: on from its first command
					cmd = R_GLES3_NextCommand( cmd );
				} else {
					cmd = end;
				}
				continue;
			}
			case RC_DRAW_VIEW: {
				const viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
				if ( view != NULL && view->viewEntitys == NULL ) {
					( void )R_GLES3_ViewImages( view, read );
				}
				break;
			}
			case RC_COPY_RENDER:
				written.AddUnique( reinterpret_cast<const copyRenderCommand_t *>( cmd )->image );
				break;
			case RC_RESOLVE_MSAA: {
				const resolveRenderTargetCommand_t *resolve = reinterpret_cast<const resolveRenderTargetCommand_t *>( cmd );
				if ( resolve->destRenderTexture != NULL ) {
					R_GLES3_AddRenderTextureImages( written, resolve->destRenderTexture );
				}
				break;
			}
			case RC_NOP:
			case RC_UPLOAD_IMAGE_REGION:
			case RC_CLEAR_RENDERTARGET:
			case RC_DRAW_SPECIAL_EFFECTS:
			case RC_SET_POSTPROCESS_SOURCE_SIZE:
			case RC_SET_POSTPROCESS_SOURCE_COLOR_SPACE:
			case RC_SET_POSTPROCESS_SMAA_QUALITY:
				break;
			default:
				cmd = NULL;		// the swap, another buffer, a VR target, the temporal presentation...: no layer after it
				continue;
		}
		cmd = R_GLES3_NextCommand( cmd );
	}
	if ( gles3NumLayersAhead > 0 ) {
		gles3LayersAnchor = anchor;
		memset( &gles3LayersAheadRestore, 0, sizeof( gles3LayersAheadRestore ) );
		gles3LayersAheadRestore.commandId = RC_SET_RENDERTEXTURE;
	}
}

// the command the backend runs after cmd: the layers drawn ahead right after the frame's RC_SET_BUFFER, then the frame
// bound again, then the list on without them
const emptyCommand_t *RB_GLES3_NextBackEndCommand( const emptyCommand_t *cmd ) {
	const emptyCommand_t *restore = reinterpret_cast<const emptyCommand_t *>( &gles3LayersAheadRestore );
	if ( gles3NumLayersAhead > 0 ) {
		if ( cmd == gles3LayersAnchor && gles3LayerAheadIndex == -1 ) {
			gles3LayerAheadIndex = 0;
			return gles3LayersAhead[0].first;
		}
		if ( cmd == restore ) {
			gles3LayerAheadIndex = -2;
			cmd = gles3LayersAnchor;
		} else if ( gles3LayerAheadIndex >= 0 ) {
			if ( cmd != gles3LayersAhead[ gles3LayerAheadIndex ].last ) {
				return R_GLES3_NextCommand( cmd );
			}
			if ( ++gles3LayerAheadIndex < gles3NumLayersAhead ) {
				return gles3LayersAhead[ gles3LayerAheadIndex ].first;
			}
			return restore;
		}
	}
	const emptyCommand_t *next = R_GLES3_NextCommand( cmd );
	for ( int i = 0; next != NULL && i < gles3NumLayersAhead; i++ ) {
		if ( next != gles3LayersAhead[i].first ) {
			continue;
		}
		// past a layer drawn ahead; a capture or a view group that ended at one of its commands ends here
		extern void RB_GLES3_CommandSkipped( const emptyCommand_t *cmd );
		for ( const emptyCommand_t *skipped = next; skipped != gles3LayersAhead[i].end; skipped = R_GLES3_NextCommand( skipped ) ) {
			while ( gles3NumCaptures > 0 && gles3Captures[ gles3NumCaptures - 1 ].end == skipped ) {
				RB_GLES3_PopCapture();
			}
			RB_GLES3_CommandSkipped( skipped );
		}
		next = gles3LayersAhead[i].end;
		i = -1;		// (the next one may be a layer drawn ahead too)
	}
	return next;
}

/*
====================
RB_GLES3_BeginFrame

RB_SetBuffer's: the frame target stands in for the window and starts cleared.
False leaves the frame to the window (r_frontBuffer, a target the driver
refused, r_gles3FrameTarget 0).
====================
*/
// the scene target nobody drew into for r_gles3TargetAge frames (HDR turned off): its memory goes back
static void R_GLES3_AgeSceneTarget( void ) {
	if ( gles3Scene.fbo == 0 || gles3Scene.generation != tr.glContextGeneration
			|| backEnd.frameCount - gles3SceneLastFrame <= r_gles3TargetAge.GetInteger() ) {
		return;
	}
	R_GLES3_SwapSurfaces();
	R_GLES3_FrameReleaseAttachments();
	glDeleteFramebuffers( 1, &gles3Frame.fbo );
	glDeleteFramebuffers( 1, &gles3Frame.readFbo );
	R_GLStateCache().NotifyFramebufferDeleted( gles3Frame.fbo );
	R_GLStateCache().NotifyFramebufferDeleted( gles3Frame.readFbo );
	gles3Frame.fbo = gles3Frame.readFbo = 0;
	R_GLES3_SwapSurfaces();
}

/*
====================
RB_GLES3_FrameTargetNeeded

Whether the frame whose commands follow needs the frame target: its samples (MSAA on the tile), a sampled
HDR scene (bloom, auto exposure or debug; standalone tone mapping uses framebuffer fetch on the window when available),
SMAA, temporal AA, depth of field, motion blur, the CRT, a scene drawn below the screen's size (the resolution scale's
copy), the subviews copied into images (the capture targets stand in for the frame), the depth copies (soft particles,
the heat haze's test: a blit out of the frame), a screenshot, or brightness and gamma where the context fetches no
framebuffer. Without any, the frame draws straight into the window: no frame target stored, and no present reading it
back and writing the window.
====================
*/
/*
====================
R_GLES3_WindowHasStencil

Whether the window has the stencil PREY's shadow volumes, the lights' depth bounds and the depth pass need: asked of the
window itself once a context. glConfig cannot tell (RenderSystem_init.cpp takes 8 bits where the context reports none);
a window without one (a D16 window, 2026-12-18) drew every frame without a target with no stencil shadow at all. Then
every frame goes through the frame target, whose depth stencil is its own.
====================
*/
static int	gles3WindowStencilBits = -1;
static int	gles3WindowStencilGeneration = -1;

static bool R_GLES3_WindowHasStencil( void ) {
	if ( gles3WindowStencilGeneration != tr.glContextGeneration ) {
		gles3WindowStencilGeneration = tr.glContextGeneration;
		GLint previous = 0;
		glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &previous );
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
		GLint bits = 0;
		glGetFramebufferAttachmentParameteriv( GL_DRAW_FRAMEBUFFER, GL_STENCIL, GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &bits );
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, static_cast<GLuint>( previous ) );
		gles3WindowStencilBits = bits;
		if ( bits <= 0 ) {
			common->Printf( "GLES3: the window has no stencil: every frame draws into the frame target (stencil shadows)\n" );
		}
	}
	return gles3WindowStencilBits > 0;
}

/*
====================
R_GLES3_WindowSamples / RB_GLES3_BeginWindowRead / RB_GLES3_EndWindowRead

The window's own samples, asked of the window once a context. The window carries r_multiSamples
(R_WindowMultiSamplesForNewDevice): the frame is drawn straight into it, its samples resolved on the tile where its
pass ends, one pass and no frame target nor present (the Arx, Doom 3 BFG, FTEQW way). Under ANGLE the multisampled window
is an image of its own, resolved into the swapchain by the frame's pass while that is still open at the swap: nothing may
end it before (an EGL fence does: Swappy's is made after the swap for such a window, the app's SwappyController.cpp; a
glFenceSync does not, ContextVk::onSyncObjectInit defers it).

A multisampled window cannot be read (glReadPixels, the copies: GL_INVALID_OPERATION): its readers (the save preview,
the video capture, the screenshots) resolve the region they read into a single sampled renderbuffer, which is bound
for reading until RB_GLES3_EndWindowRead lets it go. False: the window is read as it is.
====================
*/
static int	gles3WindowSamples = 0;
static int	gles3WindowSamplesGeneration = -1;

static int R_GLES3_WindowSamples( void ) {
	if ( gles3WindowSamplesGeneration != tr.glContextGeneration ) {
		gles3WindowSamplesGeneration = tr.glContextGeneration;
		GLint previous = 0;
		glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &previous );
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
		GLint buffers = 0, samples = 0;
		glGetIntegerv( GL_SAMPLE_BUFFERS, &buffers );
		glGetIntegerv( GL_SAMPLES, &samples );
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, static_cast<GLuint>( previous ) );
		gles3WindowSamples = buffers > 0 && samples > 1 ? samples : 0;
		if ( gles3WindowSamples > 1 ) {
			common->Printf( "GLES3: the window has %d samples: MSAA drawn straight into it, resolved on the tile\n", gles3WindowSamples );
		}
	}
	return gles3WindowSamples;
}

static GLuint	gles3WindowReadFbo = 0;
static GLuint	gles3WindowReadColor = 0;
static GLint	gles3WindowReadPrevious = 0;

bool RB_GLES3_BeginWindowRead( int x, int y, int width, int height ) {
	RB_GLES3_EndWindowRead();
	if ( !glConfig.isInitialized || R_GLES3_WindowSamples() <= 1 || width <= 0 || height <= 0 || x < 0 || y < 0 ) {
		return false;
	}
	// of the window's size: a resolve takes the same rectangle in both
	const int targetWidth = Max( glConfig.vidWidth, x + width );
	const int targetHeight = Max( glConfig.vidHeight, y + height );
	GLint previousDraw = 0;
	glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &gles3WindowReadPrevious );
	glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &previousDraw );
	glGenRenderbuffers( 1, &gles3WindowReadColor );
	glBindRenderbuffer( GL_RENDERBUFFER, gles3WindowReadColor );
	glRenderbufferStorage( GL_RENDERBUFFER, GL_RGBA8, targetWidth, targetHeight );
	glBindRenderbuffer( GL_RENDERBUFFER, 0 );
	glGenFramebuffers( 1, &gles3WindowReadFbo );
	glBindFramebuffer( GL_DRAW_FRAMEBUFFER, gles3WindowReadFbo );
	glFramebufferRenderbuffer( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, gles3WindowReadColor );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, 0 );
	const GLboolean scissor = glIsEnabled( GL_SCISSOR_TEST );
	glDisable( GL_SCISSOR_TEST );
	glBlitFramebuffer( x, y, x + width, y + height, x, y, x + width, y + height, GL_COLOR_BUFFER_BIT, GL_NEAREST );
	if ( scissor ) {
		glEnable( GL_SCISSOR_TEST );
	}
	glBindFramebuffer( GL_DRAW_FRAMEBUFFER, static_cast<GLuint>( previousDraw ) );
	glBindFramebuffer( GL_READ_FRAMEBUFFER, gles3WindowReadFbo );
	glReadBuffer( GL_COLOR_ATTACHMENT0 );
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: the multisampled window read through its samples resolved (save preview, screenshot)\n" );
	}
	return true;
}

void RB_GLES3_EndWindowRead( void ) {
	if ( gles3WindowReadFbo == 0 && gles3WindowReadColor == 0 ) {
		return;
	}
	glBindFramebuffer( GL_READ_FRAMEBUFFER, static_cast<GLuint>( gles3WindowReadPrevious ) );
	if ( gles3WindowReadFbo != 0 ) {
		glDeleteFramebuffers( 1, &gles3WindowReadFbo );
	}
	if ( gles3WindowReadColor != 0 ) {
		glDeleteRenderbuffers( 1, &gles3WindowReadColor );
	}
	gles3WindowReadFbo = gles3WindowReadColor = 0;
	gles3WindowReadPrevious = 0;
}

// whether the window carries a frame of these samples: none and none, or the count the window was made for (the driver
// may have given it more: Mali has no 2x, its window and its frame target of 2 both have 4)
int GLimp_WindowSamplesAsked( void );	// OpenGL/gl_ContextSDL3.cpp

static bool R_GLES3_WindowTakesSamples( int samples ) {
	const int window = R_GLES3_WindowSamples();
	return samples <= 1 ? window <= 1 : window > 1 && samples == GLimp_WindowSamplesAsked();
}

static bool R_GLES3_WindowTakesFrameSamples( void ) {
	gles3MsaaMode_t mode;
	return R_GLES3_WindowTakesSamples( R_GLES3_FrameSamples( mode ) );
}

// a 3D view whose post process stages read _currentRender (glass, the heat haze): with the frame target its capture ends
// the frame's pass and the frame goes on in the window or in fresh targets (RB_GLES3_FrameRestartForCapture); in the
// window the copy out of it broke the window's pass
static bool R_GLES3_ViewCapturesRender( const viewDef_t *view ) {
	if ( !r_gles3FrameRestart.GetBool() || view == NULL || view->viewEntitys == NULL || view->numDrawSurfs <= 0
			|| view->drawSurfs == NULL || r_skipPostProcess.GetBool() ) {
		return false;
	}
	const drawSurf_t *last = view->drawSurfs[view->numDrawSurfs - 1];
	return last != NULL && last->material != NULL && last->material->GetSort() >= SS_POST_PROCESS;
}

// whether r_brightness and r_gamma can be applied to the window at the end of its own pass (RB_GLES3_ColorMapWindowInPlace):
// the brightness is a multiply the blending does, the gamma has to read the finished pixel (framebuffer fetch)
static bool R_GLES3_ColorMapsInPlace( void ) {
	const float gamma = Max( r_gamma.GetFloat(), 0.001f );
	return idMath::Fabs( gamma - 1.0f ) <= 0.0001f || R_GLES3_FramebufferFetchMode() != 0;
}

static bool RB_GLES3_FrameTargetNeeded( const emptyCommand_t *cmds ) {
	if ( !R_GLES3_WindowHasStencil() ) {
		return true;
	}
	// MSAA in a window that carries the frame's samples needs no target of its own
	if ( !R_GLES3_WindowTakesFrameSamples() || tr.takingScreenshot || RB_GLES3_PostNeedsFrameTarget()
			|| R_SoftParticlesEnabled() || R_HeatHazeDepthRejectCaptures() ) {
		return true;
	}
	if ( !R_GLES3_ColorMapsInPlace() ) {
		return true;
	}
	int scanned = 0;
	for ( const emptyCommand_t *cmd = cmds; cmd != NULL; cmd = R_GLES3_NextCommand( cmd ) ) {
		if ( ++scanned > 4096 || cmd->commandId == RC_COPY_RENDER ) {
			return true;
		}
		if ( cmd->commandId == RC_DRAW_VIEW ) {
			const viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
			if ( view != NULL && ( view->sceneResolutionScaled || RB_GLES3_PostViewNeedsFrameTarget( view ) || R_GLES3_ViewCapturesRender( view ) ) ) {
				return true;
			}
		}
	}
	return false;
}

// motion blur, temporal AA and its screen space effects read the scene's depth, depth of field where a view asks for it
static bool RB_GLES3_FrameDepthReadWanted( const emptyCommand_t *cmds ) {
	if ( RB_GLES3_PostDepthReadWanted() ) {
		return true;
	}
	int scanned = 0;
	for ( const emptyCommand_t *cmd = cmds; cmd != NULL && ++scanned <= 4096; cmd = R_GLES3_NextCommand( cmd ) ) {
		if ( cmd->commandId == RC_DRAW_VIEW ) {
			const viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
			if ( view != NULL && RB_GLES3_PostViewNeedsFrameTarget( view ) ) {
				return true;
			}
		}
	}
	return false;
}

bool RB_GLES3_WindowFrameActive( void ) {
	return gles3WindowFrame;
}

/*
===============================================================================

	The frame in the window

	A frame that needs its target (an effect reads the scene) needs it only as far
	as that effect: the last one drew its image back into the frame target, over
	which the glow and the HUD were drawn, and the present took all of it into the
	window in one more pass - the frame stored and read once for nothing, with
	MSAA in all its samples. The last effect of the main view draws into the
	window instead and the frame goes on there, as a frame that never had a
	target (r_gles3WindowFrames): brightness and gamma at the end of that pass.

===============================================================================
*/

/*
====================
RB_GLES3_FrameCanMoveToWindow

Whether what follows the view being drawn can be drawn into the window: nothing of it reads the frame (captures, a
second view of the world with effects, the CRT, a screenshot), and the frame ends in this list.
====================
*/
bool RB_GLES3_FrameCanMoveToWindow( void ) {
	if ( !r_gles3LateWindow.GetBool() || !r_gles3WindowFrames.GetBool() || !R_GLES3_WindowHasStencil() || backEnd.renderTexture != NULL || gles3NumCaptures > 0
			|| ( gles3SceneActive && ( gles3SceneSMAA || gles3SceneTemporal || gles3SceneScaled ) ) || gles3FrameTail || tr.takingScreenshot || ( !gles3Frame.active && !gles3SceneActive ) || RB_TileOffsetX() != 0 || RB_TileOffsetY() != 0
			|| ( r_crt.GetBool() && r_crtAmount.GetFloat() > 0.001f && !r_skipPostProcess.GetBool() ) ) {
		return false;
	}
	if ( !R_GLES3_ColorMapsInPlace() ) {
		return false;
	}
	int scanned = 0;
	for ( const emptyCommand_t *cmd = gles3ViewNextCommand; cmd != NULL && ++scanned <= 4096; cmd = R_GLES3_NextCommand( cmd ) ) {
		switch ( cmd->commandId ) {
			case RC_DRAW_VIEW: {
				const viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
				if ( view != NULL && view->viewEntitys != NULL && ( view->sceneResolutionScaled || RB_GLES3_PostViewNeedsFrameTarget( view )
						|| view->renderWorld == NULL || view->renderWorld->mapName.Length() > 0 ) ) {
					return false;
				}
				break;
			}
			case RC_SWAP_BUFFERS:
				return true;
			case RC_NOP:
			case RC_SET_RENDERTEXTURE:
			case RC_SET_POSTPROCESS_SOURCE_SIZE:
			case RC_SET_POSTPROCESS_SOURCE_COLOR_SPACE:
			case RC_SET_POSTPROCESS_SMAA_QUALITY:
			case RC_UPLOAD_IMAGE_REGION:
				break;
			default:
				return false;
		}
	}
	return false;
}

/*
====================
RB_GLES3_MoveFrameToWindow

The window is the frame from here on; the draw after this writes every pixel of it (its clear starts the pass). What
that draw reads of the scene and the frame stays in their textures: their colour, and with depthRead their depth.
====================
*/
void RB_GLES3_MoveFrameToWindow( bool depthRead ) {
	if ( gles3SceneActive ) {
		RB_GLES3_DiscardFrameSamples( !depthRead );
		R_GLES3_SwapSurfaces();
		gles3SceneActive = false;
		gles3SceneSMAA = gles3SceneTemporal = gles3SceneScaled = gles3SceneEarly = false;
		// nothing of the frame under the scene is wanted
		if ( !gles3Frame.clearPending ) {
			R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
			static const GLenum everything[2] = { GL_COLOR_ATTACHMENT0, GL_DEPTH_STENCIL_ATTACHMENT };
			glInvalidateFramebuffer( GL_FRAMEBUFFER, 2, everything );
		}
	} else {
		RB_GLES3_DiscardFrameSamples( !depthRead );
	}
	gles3Frame.active = false;
	gles3Frame.clearPending = false;
	RB_GLES3_DropBackdrop();
	R_GLES3_NotePendingClear();
	R_SetDefaultFramebufferStandIn( 0 );
	idRenderTexture::BindNull();
	RB_GLES3_InvalidateGeometryState();
	gles3WindowFrame = true;
	gles3WindowOpaque = false;
	gles3WindowClearColor[0] = gles3WindowClearColor[1] = gles3WindowClearColor[2] = 0.0f;
	gles3WindowClearColor[3] = 1.0f;
	gles3WindowClearPending = true;
	RB_GLES3_ClearPendingSurface();
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: the last effect of the view draws into the window, no present of the frame target\n" );
	}
}

// the view's viewport and scissor are the whole surface it draws into
bool RB_GLES3_ViewCoversFrame( const viewDef_t *view ) {
	if ( !gles3Frame.active || backEnd.renderTexture != NULL || RB_TileOffsetX() != 0 || RB_TileOffsetY() != 0 ) {
		return false;
	}
	const int width = view->viewport.x2 - view->viewport.x1 + 1;
	const int height = view->viewport.y2 - view->viewport.y1 + 1;
	return view->viewport.x1 == 0 && view->viewport.y1 == 0 && width == gles3Frame.width && height == gles3Frame.height
		&& view->scissor.x1 <= 0 && view->scissor.y1 <= 0 && view->scissor.x2 >= width - 1 && view->scissor.y2 >= height - 1;
}

/*
====================
RB_GLES3_BeginCurrentRenderTarget / RB_GLES3_EndCurrentRenderTarget

_currentRender as the target of an effect that writes the whole view, for the post process stages that begin with a copy
of it. False where the copy is not the view's size (g_lowresFullscreenFX) or the image can't be made.
====================
*/
static GLuint R_GLES3_CopyFramebuffer( void );

bool RB_GLES3_BeginCurrentRenderTarget( int width, int height ) {
	idImage *image = globalImages->currentRenderImage;
	if ( image == NULL || ( cvarSystem->GetCVarBool( "g_lowresFullscreenFX" ) && ( width > 512 || height > 512 ) ) ) {
		return false;
	}
	const idImageOpts &opts = image->GetOpts();
	if ( !image->IsLoaded() || opts.format != FMT_RGBA8 || opts.numLevels != 1 || opts.width != width || opts.height != height ) {
		image->RespecifyColorCopyTarget( width, height );
		if ( !image->IsLoaded() || image->GetOpts().width != width || image->GetOpts().height != height ) {
			return false;
		}
	}
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, R_GLES3_CopyFramebuffer() );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->GetDeviceHandle(), 0 );
	static const GLenum color[1] = { GL_COLOR_ATTACHMENT0 };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, color );
	glViewport( 0, 0, width, height );
	return true;
}

void RB_GLES3_EndCurrentRenderTarget( void ) {
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, R_GLES3_CopyFramebuffer() );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0 );
	RB_GLES3_RebindDrawTarget();
	backEnd.c_copyFrameBuffer++;
}

/*
====================
RB_GLES3_FrameColorResolved / RB_GLES3_FrameDepthTexture / RB_GLES3_FrameFreshColor

The surface's own colour and depth for an effect that writes every pixel: its colour texture (the renderbuffers'
samples resolved into it), its depth where it is in a texture (0 otherwise), and a fresh colour texture in its place
for an effect that draws into the same surface: the old one, where the effect reads it, is handed back for
R_GLES3_ReleaseTarget after the draw. With renderbuffers nothing is replaced: the surface does not draw into the texture.
====================
*/
GLuint RB_GLES3_FrameColorResolved( int &width, int &height ) {
	if ( !r_gles3LateWindow.GetBool() || !gles3Frame.active || backEnd.renderTexture != NULL ) {
		return 0;
	}
	( void )RB_GLES3_FrameReadFramebuffer( 0, 0, gles3Frame.width, gles3Frame.height );
	width = gles3Frame.width;
	height = gles3Frame.height;
	return gles3Frame.colorTexture;
}

static void RB_GLES3_ResolveBlit( int x, int y, int width, int height, int dstX, int dstY, GLbitfield mask );

/*
====================
RB_GLES3_FrameCanResolveToWindowFetch / RB_GLES3_ResolveFrameToWindowFetch

Standalone tone mapping with the multisampled-renderbuffer path: resolve the samples directly into the default
framebuffer, then read the resolved pixel with EXT_shader_framebuffer_fetch. This avoids resolving into the
intermediate colour texture only to sample it immediately in the composite. The EXT_multisampled_render_to_texture
path is deliberately left alone: its colour is already a resolved texture and the sampled composite is one pass.
====================
*/
bool RB_GLES3_FrameCanResolveToWindowFetch( void ) {
#if defined( OPR06_ANDROID_RENDERER )
	// Not under ANGLE: it pre-rotates the window of a landscape game on a phone, and its glBlitFramebuffer() becomes
	// a resolve attachment of the open pass only into an unrotated target (FramebufferVk::blit) - into the window
	// every sample is stored and resolved by a pass of its own. The frame target's resolve stays in the pass.
	if ( angle_enabled() ) {
		return false;
	}
#endif
	return gles3Frame.active && backEnd.renderTexture == NULL && !gles3SceneActive && gles3NumCaptures == 0 && R_GLES3_WindowHasStencil()
		&& gles3Frame.mode == GLES3_MSAA_RENDERBUFFERS && gles3Frame.samples > 1
		&& R_GLES3_FramebufferFetchMode() != 0;
}

bool RB_GLES3_ResolveFrameToWindowFetch( void ) {
	if ( !RB_GLES3_FrameCanResolveToWindowFetch() ) {
		return false;
	}
	RB_GLES3_ClearPendingSurface();
	idRenderTexture::BindNull();
	glDisable( GL_SCISSOR_TEST );
	R_GLStateCache().BindFramebuffer( GL_READ_FRAMEBUFFER, gles3Frame.fbo );
	R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
	RB_GLES3_ResolveBlit( 0, 0, gles3Frame.width, gles3Frame.height, 0, 0, GL_COLOR_BUFFER_BIT );
	R_CountMSAAResolve( false );

	// Match MoveFrameToWindow's depth/stencil clear without clearing the resolved colour we just blitted.
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
	glDisable( GL_SCISSOR_TEST );
	glColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE );
	glDepthMask( GL_TRUE );
	glStencilMask( 0xff );
	glClearDepthf( 1.0f );
	glClearStencil( R_GLES3_StencilClearValue() );
	glClear( GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glEnable( GL_SCISSOR_TEST );

	// The resolve is now the window's colour. The MSAA attachments are dead; the composite only needs its pixel.
	RB_GLES3_DiscardFrameSamples( true );
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
	gles3Frame.active = false;
	gles3Frame.clearPending = false;
	RB_GLES3_DropBackdrop();
	R_GLES3_NotePendingClear();
	R_SetDefaultFramebufferStandIn( 0 );
	idRenderTexture::BindNull();
	gles3WindowFrame = true;
	gles3WindowClearPending = false;	// do not clear the resolved image
	gles3WindowOpaque = true;			// the frame's RGBA8 alpha is one
	RB_GLES3_InvalidateGeometryState();
	backEnd.glState.forceGlState = true;

	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: MSAA samples resolved directly into the window (no intermediate colour texture)\n" );
	}
	return true;
}

GLuint RB_GLES3_FrameDepthTexture( void ) {
	return gles3Frame.active && backEnd.renderTexture == NULL && gles3Frame.depthTexture ? gles3Frame.depthStencil : 0;
}

// the frame's depth texture as its pass stores it, to be read once the pass has ended (RB_GLES3_FrameRestart's
// condition): of one sample, or EXT_multisampled_render_to_texture2's samples resolved into it
static GLuint R_GLES3_FrameDepthStored( void ) {
	return gles3Frame.active && backEnd.renderTexture == NULL && gles3Frame.depthIsTexture && gles3Frame.depthStencil != 0
		&& gles3Frame.mode != GLES3_MSAA_RENDERBUFFERS ? gles3Frame.depthStencil : 0;
}

bool RB_GLES3_FrameFreshColor( GLuint &replaced, bool read ) {
	replaced = 0;
	if ( read && gles3Frame.mode != GLES3_MSAA_RENDERBUFFERS ) {
		const gles3TargetDesc_t desc = { false, gles3Frame.width, gles3Frame.height, gles3Frame.colorFormat, 0, false, true,
			R_GLES3_FrameTileSamples() };
		const GLuint fresh = R_GLES3_AcquireTarget( desc, gles3SceneActive ? "scene colour" : "frame colour" );
		if ( fresh == 0 ) {
			return false;
		}
		replaced = gles3Frame.colorTexture;
		gles3Frame.colorTexture = fresh;
		if ( !R_GLES3_AttachFrame() ) {
			gles3Frame.colorTexture = replaced;
			replaced = 0;
			( void )R_GLES3_AttachFrame();
			R_GLES3_ReleaseTarget( fresh, false );
			return false;
		}
	}
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum color[1] = { GL_COLOR_ATTACHMENT0 };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, color );
	return true;
}

/*
====================
RB_GLES3_ColorMapWindowInPlace

r_brightness and r_gamma over a frame drawn straight into the window, at the end of the window's pass. The brightness
alone is a multiply by the blending, as RB_GLES3_LightScale's (at most twice a draw, the alpha kept): no pixel read, no
framebuffer fetch needed. With a gamma one draw reads each pixel on the tile (framebuffer fetch) and writes it mapped,
its alpha 1. False when it drew nothing (no window frame, both neutral, no program): the caller's path then.
====================
*/
bool RB_GLES3_ColorMapWindowInPlace( float brightness, float gamma ) {
	if ( !gles3WindowFrame || glConfig.vidWidth <= 0 || glConfig.vidHeight <= 0 ) {
		return false;
	}
	if ( idMath::Fabs( gamma - 1.0f ) <= 0.0001f ) {
		RB_GLES3_ClearPendingSurface();		// (a frame that drew nothing: its clear multiplied)
		idRenderTexture::BindNull();
		backEnd.renderTexture = NULL;
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
		glViewport( 0, 0, glConfig.vidWidth, glConfig.vidHeight );
		glDisable( GL_SCISSOR_TEST );
		glDisable( GL_STENCIL_TEST );
		GL_State( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_SRC_COLOR | GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_ALPHAMASK );
		GL_Cull( CT_TWO_SIDED );
		float left = brightness;
		do {
			const float half = Min( left * 0.5f, 1.0f );	// (pixel * color + color * pixel)
			const float color[4] = { half, half, half, 1.0f };
			RB_GLES3_FillViewport( color );
			left *= 0.5f;
		} while ( left > 1.0001f );
		GL_Cull( CT_FRONT_SIDED );
		glEnable( GL_SCISSOR_TEST );
		return true;
	}
	if ( R_GLES3_FramebufferFetchMode() == 0 ) {
		return false;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_COLOR_MAPPING, GLES3_VAR_FRAMEBUFFER_FETCH );
	if ( program == NULL ) {
		return false;
	}
	RB_GLES3_ClearPendingSurface();		// (a frame that drew nothing: its clear colour mapped)
	idRenderTexture::BindNull();
	backEnd.renderTexture = NULL;
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
	glViewport( 0, 0, glConfig.vidWidth, glConfig.vidHeight );
	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_COLOR, brightness, 1.0f / gamma, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	if ( R_GLES3_FramebufferFetchMode() == 2 ) {
		glFramebufferFetchBarrierEXT();		// the non-coherent fetch: what the frame drew, visible to the read
	}
	RB_GLES3_DrawFullscreenTriangle();
	GL_Cull( CT_FRONT_SIDED );
	glEnable( GL_SCISSOR_TEST );
	gles3WindowOpaque = true;
	return true;
}

bool RB_GLES3_BeginFrame( GLenum drawBuffer, const emptyCommand_t *frameCommands ) {
	// a capture an earlier backend run left open (its commands cut short)
	RB_GLES3_PopAllCaptures();
	// the samples the last frame gave up at its capture (RB_GLES3_FrameSamplesEndAtCapture)
	RB_GLES3_RestoreFrameSamples();
	// the textures a restart of the last frame's pass left to its captures
	RB_GLES3_ReleaseRestart();
	gles3StencilKept = false;
	R_GLES3_TargetPoolBeginFrame();
	R_GLES3_AgeSceneTarget();
	// the targets held across frames go back to the pool once their passes stop running
	RB_GLES3_PostAgeHeldTargets();
	RB_GLES3_AgeShadowAtlases();
	gles3Frame.active = false;
	gles3Frame.presented = false;
	gles3Frame.clearPending = false;
	RB_GLES3_DropBackdrop();
	R_GLES3_NotePendingClear();
	gles3WindowFrame = false;
	gles3WindowClearPending = false;
	gles3WindowOpaque = false;
	gles3FrameDepthRead = r_gles3LateWindow.GetBool() && RB_GLES3_FrameDepthReadWanted( frameCommands );
	R_SetDefaultFramebufferStandIn( 0 );
	if ( drawBuffer != GL_BACK || r_frontBuffer.GetBool() || !r_gles3FrameTarget.GetBool()
			|| glConfig.vidWidth <= 0 || glConfig.vidHeight <= 0 ) {
		return false;
	}
	if ( r_gles3WindowFrames.GetBool() && !RB_GLES3_FrameTargetNeeded( frameCommands ) ) {
		// straight into the window: its clear waits for its first pass (RB_GLES3_ClearPendingForPass / ForDraw)
		gles3WindowFrame = true;
		idRenderTexture::BindNull();
		RB_GLES3_InvalidateGeometryState();
		gles3WindowClearColor[0] = gles3WindowClearColor[1] = gles3WindowClearColor[2] = 0.0f;
		gles3WindowClearColor[3] = 1.0f;
		( void )RB_FrameClearColor( gles3WindowClearColor );
		gles3WindowClearPending = true;
		glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		glDepthMask( GL_TRUE );
		glStencilMask( 0xff );
		glClearColor( gles3WindowClearColor[0], gles3WindowClearColor[1], gles3WindowClearColor[2], gles3WindowClearColor[3] );
		glClearDepthf( 1.0f );
		glClearStencil( R_GLES3_StencilClearValue() );
		glEnable( GL_SCISSOR_TEST );
		backEnd.glState.forceGlState = true;
		static bool logged = false;
		if ( !logged ) {
			logged = true;
			common->Printf( "GLES3: a frame drawn straight into the window (no frame target, its colour mapping in the same pass)\n" );
		}
		return true;
	}
	if ( !R_GLES3_EnsureFrameTarget( glConfig.vidWidth, glConfig.vidHeight, false, false ) ) {
		return false;
	}
	gles3Frame.active = true;
	gles3FrameSubviews = false;
	gles3FrameTail = false;
	R_SetDefaultFramebufferStandIn( gles3Frame.fbo );
	idRenderTexture::BindNull();
	RB_GLES3_InvalidateGeometryState();

	// the pass' clear, unscissored and unmasked (nothing of the frame is loaded from memory), made where the frame's
	// first pass begins (RB_GLES3_ClearPendingForDraw); the state it leaves is set here as before
	float color[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	( void )RB_FrameClearColor( color );
	memcpy( gles3Frame.clearColor, color, sizeof( color ) );
	gles3Frame.clearPending = true;
	R_GLES3_NotePendingClear();
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glDepthMask( GL_TRUE );
	glStencilMask( 0xff );
	glClearColor( color[0], color[1], color[2], color[3] );
	glClearDepthf( 1.0f );
	glClearStencil( R_GLES3_StencilClearValue() );
	glEnable( GL_SCISSOR_TEST );
	backEnd.glState.forceGlState = true;
	return true;
}

/*
====================
RB_GLES3_BeginSceneTarget / RB_GLES3_EndSceneTarget

The main 3D view in a target of its own, of the frame's size and samples, for the SMAA or the temporal tail that
read the scene apart from the frame. RGBA8 like the frame since 2026-12-18 (R_GLES3_EnsureFrameTarget): without
those two the view draws straight into the frame and the bloom and the tone mapping read it there, no target of
the scene's and no copy of it into the frame. The view's region is drawn into the frame once at the end of the
view; the scene's depth and stencil are never stored. False: the view draws into the frame.
====================
*/
static void RB_GLES3_SceneTakeFrameSubviews( GLuint frameColor, float scaleS, float scaleT );
static bool RB_GLES3_FrameTailWanted( const viewDef_t *view );
static bool RB_GLES3_ScaledSceneWanted( const viewDef_t *view, const emptyCommand_t *next, bool subviewsInFrame );
static bool RB_GLES3_StartSceneTarget( const viewDef_t *view, bool smaa, bool temporal, bool scaled, bool hdr );

bool RB_GLES3_BeginSceneTarget( void ) {
	if ( gles3SceneActive && gles3SceneEarly ) {
		// begun at the view's subviews (RB_GLES3_BeginScaledSubviewScene): the view goes on in it, its subviews there
		// already (no clear, no blit of them)
		gles3SceneEarly = false;
		gles3FrameTail = false;
		const bool temporal = RB_GLES3_TemporalWanted( backEnd.viewDef );
		gles3SceneSMAA = false;
		gles3SceneTemporal = temporal;
		gles3SceneScaled = !temporal;
		return true;
	}
	gles3FrameTail = false;
	gles3SceneScaled = false;
	if ( !gles3Frame.active || gles3SceneActive || backEnd.renderTexture != NULL || gles3NumCaptures > 0 ) {
		return false;
	}
	const bool hdr = RB_GLES3_SceneHDRWanted();
	const bool smaa = RB_GLES3_SMAAWanted( backEnd.viewDef );
	const bool temporal = RB_GLES3_TemporalWanted( backEnd.viewDef );
	// a scaled main view without SMAA: a target of its own size (RB_GLES3_ScaledSceneWanted), its captures no copies; the
	// temporal tail's resolve upscales such a scene as it upscaled its corner (its region the whole texture now)
	const bool scaled = !smaa && RB_GLES3_ScaledSceneWanted( backEnd.viewDef, gles3ViewNextCommand, gles3FrameSubviews );
	if ( !smaa && !temporal && !scaled ) {
		return false;	// an RGBA8 scene would only add a copy (and hold a target of the view's size for it)
	}
	if ( temporal && !smaa && !hdr && RB_GLES3_FrameTailWanted( backEnd.viewDef ) ) {
		// screen space reflections or GI alone: nothing of the tail but its resolve is wanted, the view draws into the
		// frame (its subviews already there) and the resolve draws at its end (RB_GLES3_EndFrameTail)
		gles3FrameTail = true;
		return false;
	}
	return RB_GLES3_StartSceneTarget( backEnd.viewDef, smaa, temporal, scaled, hdr );
}

// the scene target begins: the frame's surfaces swapped for the scene's (of the window's size, or a scaled view's corner),
// cleared, the subviews drawn into the frame so far taken into it
static bool RB_GLES3_StartSceneTarget( const viewDef_t *view, bool smaa, bool temporal, bool scaled, bool hdr ) {
	const int frameWidth = gles3Frame.width;
	const int frameHeight = gles3Frame.height;
	const int sceneWidth = scaled ? view->viewport.x2 - view->viewport.x1 + 1 : glConfig.vidWidth;
	const int sceneHeight = scaled ? view->viewport.y2 - view->viewport.y1 + 1 : glConfig.vidHeight;
	R_GLES3_SwapSurfaces();
	if ( !R_GLES3_EnsureFrameTarget( sceneWidth, sceneHeight, true, hdr )
			|| ( gles3Frame.colorFormat != GL_RGBA16F && !smaa && !temporal && !scaled ) ) {
		// an RGBA8 scene would only add a copy, unless the SMAA or the temporal tail reads it
		R_GLES3_SwapSurfaces();
		return false;
	}
	// (the frame was active - checked above - and is the scene now: a target made the first time forgot its names and
	// with them that, and RB_GLES3_ResolveSceneResolutionScale took an inactive frame for a crop nothing resolves)
	gles3Frame.active = true;
	gles3SceneSMAA = smaa;
	gles3SceneTemporal = temporal;
	gles3SceneScaled = scaled && !temporal;	// (the temporal tail's end upscales its own)
	// the subviews drawn into the frame so far (mirrors): the frame's colour, resolved on the renderbuffer path
	GLuint frameSubviewColor = 0;
	if ( gles3FrameSubviews ) {
		R_GLES3_SwapSurfaces();
		( void )RB_GLES3_FrameReadFramebuffer( Max( 0, gles3FrameSubviewRect[0] ), Max( 0, gles3FrameSubviewRect[1] ),
			gles3FrameSubviewRect[2] - Max( 0, gles3FrameSubviewRect[0] ) + 1,
			gles3FrameSubviewRect[3] - Max( 0, gles3FrameSubviewRect[1] ) + 1 );
		frameSubviewColor = gles3Frame.colorTexture;
		R_GLES3_SwapSurfaces();
	}
	gles3SceneActive = true;
	gles3SceneLastFrame = backEnd.frameCount;
	R_SetDefaultFramebufferStandIn( gles3Frame.fbo );
	idRenderTexture::BindNull();
	RB_GLES3_InvalidateGeometryState();
	// the pass' clear: nothing of the scene target is loaded from memory
	glDisable( GL_SCISSOR_TEST );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glDepthMask( GL_TRUE );
	glStencilMask( 0xff );
	glClearColor( 0.0f, 0.0f, 0.0f, 1.0f );
	glClearDepthf( 1.0f );
	glClearStencil( 1 << ( idMath::ClampInt( 1, 8, glConfig.stencilBits > 0 ? glConfig.stencilBits : 8 ) - 1 ) );
	glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT );
	glEnable( GL_SCISSOR_TEST );
	if ( frameSubviewColor != 0 ) {
		// (a scaled scene's target is its corner of the frame: the frame's texture coordinates of its pixels scaled)
		RB_GLES3_SceneTakeFrameSubviews( frameSubviewColor, static_cast<float>( sceneWidth ) / Max( 1, frameWidth ),
			static_cast<float>( sceneHeight ) / Max( 1, frameHeight ) );
		gles3FrameSubviews = false;
	}
	backEnd.glState.forceGlState = true;
	return true;
}

bool RB_GLES3_SceneTargetActive( void ) {
	return gles3SceneActive;
}

/*
====================
RB_GLES3_NoteFrameSubview

A subview drawn straight into the frame: a mirror is such a direct subview, its picture left where it was drawn while
the main view only writes the mirror surface's depth over it. The scene target the main view draws into starts
cleared, so without its region the mirror came out black under temporal AA or SMAA.
====================
*/
void RB_GLES3_NoteFrameSubview( int x1, int y1, int x2, int y2 ) {
	// (a view drawn into a capture is not in the frame)
	if ( !gles3Frame.active || gles3SceneActive || gles3NumCaptures > 0 || x2 < x1 || y2 < y1 ) {
		return;
	}
	if ( !gles3FrameSubviews ) {
		gles3FrameSubviewRect[0] = x1;
		gles3FrameSubviewRect[1] = y1;
		gles3FrameSubviewRect[2] = x2;
		gles3FrameSubviewRect[3] = y2;
		gles3FrameSubviews = true;
		return;
	}
	gles3FrameSubviewRect[0] = Min( gles3FrameSubviewRect[0], x1 );
	gles3FrameSubviewRect[1] = Min( gles3FrameSubviewRect[1], y1 );
	gles3FrameSubviewRect[2] = Max( gles3FrameSubviewRect[2], x2 );
	gles3FrameSubviewRect[3] = Max( gles3FrameSubviewRect[3], y2 );
}

// the subviews' region of the frame drawn into the scene target just cleared (the frame's colour resolved before the
// swap: frameColor)
static void RB_GLES3_SceneTakeFrameSubviews( GLuint frameColor, float scaleS, float scaleT ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_BLIT, 0 );
	if ( program == NULL || frameColor == 0 ) {
		return;
	}
	const int x1 = Max( 0, gles3FrameSubviewRect[0] );
	const int y1 = Max( 0, gles3FrameSubviewRect[1] );
	const int x2 = Min( gles3Frame.width - 1, gles3FrameSubviewRect[2] );
	const int y2 = Min( gles3Frame.height - 1, gles3FrameSubviewRect[3] );
	if ( x2 < x1 || y2 < y1 ) {
		return;
	}
	glViewport( 0, 0, gles3Frame.width, gles3Frame.height );
	glScissor( x1, y1, x2 - x1 + 1, y2 - y1 + 1 );
	glEnable( GL_SCISSOR_TEST );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, frameColor );
	R_GLES3_SetParm( RP_TEXMATRIX_S, scaleS, scaleT, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
}

bool RB_GLES3_SceneDepthCopied( void ) {
	return gles3SceneDepthCopied;
}

bool RB_GLES3_SceneTemporalActive( void ) {
	// (or the frame's own tail: its resolve reads the frame's depth at the view's end)
	return ( gles3SceneActive && gles3SceneTemporal ) || gles3FrameTail;
}

/*
====================
RB_GLES3_ViewOutputRect

The rectangle a view's scene ends up on. r_screenFraction pushes its crop before RenderWorld.cpp makes the view's
viewport, so a scaled view's viewport is the corner it drew into, and the display (the view filled it: the push
refuses any other) is where it goes; any other view's is its viewport.
====================
*/
static bool RB_GLES3_ViewScaled( const viewDef_t *view ) {
	return view != NULL && view->sceneResolutionScaled && backEnd.resolutionScaleWidth > 0 && backEnd.resolutionScaleHeight > 0;
}

static void RB_GLES3_ViewOutputRect( const viewDef_t *view, int &x, int &y, int &width, int &height ) {
	if ( RB_GLES3_ViewScaled( view ) ) {
		x = RB_TileOffsetX();
		y = RB_TileOffsetY();
		width = glConfig.vidWidth;
		height = glConfig.vidHeight;
		return;
	}
	x = RB_TileOffsetX() + view->viewport.x1;
	y = RB_TileOffsetY() + view->viewport.y1;
	width = view->viewport.x2 - view->viewport.x1 + 1;
	height = view->viewport.y2 - view->viewport.y1 + 1;
}

/*
====================
RB_GLES3_ScaledViewOwnsFrame

The main view drawn scaled into a corner of the frame (r_screenFraction) whose upscale draws over the whole frame
(RB_GLES3_ResolveSceneResolutionScale): until then nothing reads the frame outside the corner (the upscale's lookups
clamp inside it), so an effect that writes every pixel of the corner may begin the frame's pass on a fresh colour and
depth (RB_GLES3_FrameFreshColorDepth) as over a view that is the whole frame, instead of loading the old ones back.
====================
*/
bool RB_GLES3_ScaledViewOwnsFrame( const viewDef_t *view ) {
	if ( view == NULL || view->viewEntitys == NULL || view->isSubview || view->superView != NULL
			|| ( view->renderFlags & RF_PORTAL_SKY ) != 0 || !RB_GLES3_ViewScaled( view ) || tr.resolutionScaleSuppressed
			|| !gles3Frame.active || backEnd.renderTexture != NULL || RB_TileOffsetX() != 0 || RB_TileOffsetY() != 0
			|| gles3Frame.width != glConfig.vidWidth || gles3Frame.height != glConfig.vidHeight ) {
		return false;
	}
	return view->viewport.x1 == 0 && view->viewport.y1 == 0 && view->viewport.x2 < gles3Frame.width
		&& view->viewport.y2 < gles3Frame.height;
}

static void RB_GLES3_EndScaledScene( void );

void RB_GLES3_EndSceneTarget( void ) {
	if ( !gles3SceneActive ) {
		return;
	}
	if ( gles3SceneScaled ) {
		RB_GLES3_EndScaledScene();
		return;
	}
	const viewDef_t *view = backEnd.viewDef;
	// the display a scaled scene goes to (RB_GLES3_ResolveSceneResolutionScale already stretched it there unless the
	// temporal tail upscales it below)
	int x, y, width, height;
	RB_GLES3_ViewOutputRect( view, x, y, width, height );
	// the scene's region of its target: a scene drawn below the view's size (r_screenFraction) sits in its corner, which
	// the temporal tail upscales
	int regionWidth = width;
	int regionHeight = height;
	if ( gles3SceneTemporal && RB_GLES3_ViewScaled( view ) ) {
		// the corner the scene drew into: the view's own viewport
		regionWidth = Min( view->viewport.x2 - view->viewport.x1 + 1, width );
		regionHeight = Min( view->viewport.y2 - view->viewport.y1 + 1, height );
	}
	// everything the scene's samples give, in one run right after its last draw: the colour resolved, the depth the
	// temporal tail reads copied out, then the samples given up (RB_GLES3_DiscardFrameSamples)
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	// (a scaled scene's target is its own corner's size: the display's rectangle clamped to it)
	( void )RB_GLES3_FrameReadFramebuffer( x, y, Min( width, gles3Frame.width - x ), Min( height, gles3Frame.height - y ) );
	// (a scene of the target's size in a texture: the temporal tail reads that, no copy)
	const bool wholeScene = x == 0 && y == 0 && regionWidth == gles3Frame.width && regionHeight == gles3Frame.height;
	// (what the scene's pass stores of its depth: one sample, or the samples on the tile resolved into its texture. The
	// temporal passes draw into targets of their own, so they read it where it is; the copy of it was the same texture
	// copied texel for texel, every frame)
	const GLuint depthInPlace = gles3SceneTemporal && wholeScene ? R_GLES3_FrameDepthStored() : 0;
	RB_GLES3_PostReadDepthFrom( depthInPlace );
	gles3SceneDepthCopied = gles3SceneTemporal && ( depthInPlace != 0
		|| RB_GLES3_CopyFrameDepthToImage( globalImages->currentDepthImage, x, y, regionWidth, regionHeight ) );
	RB_GLES3_DiscardFrameSamples( depthInPlace == 0 );
	const GLuint sceneColor = gles3Frame.colorTexture;
	const float sceneWidth = static_cast<float>( gles3Frame.width );
	const float sceneHeight = static_cast<float>( gles3Frame.height );
	const float sceneTransform[4] = { regionWidth / sceneWidth, regionHeight / sceneHeight, x / sceneWidth, y / sceneHeight };

	// temporal AA, SSR, SSGI: resolved while the scene is still bound (its depth is copied out)
	gles3TemporalImage_t temporalImage;
	const bool temporal = gles3SceneTemporal;
	if ( temporal && !RB_GLES3_TemporalResolve( sceneColor, sceneTransform, x, y, regionWidth, regionHeight, width, height, temporalImage ) ) {
		// the scene as it is, its jitter taken back
		temporalImage.texture = sceneColor;
		memcpy( temporalImage.transform, sceneTransform, sizeof( sceneTransform ) );
		temporalImage.sharpness = 0.0f;
		temporalImage.resolved = false;
	}
	gles3SceneTemporal = false;
	gles3SceneDepthCopied = false;
	RB_GLES3_PostReadDepthFrom( 0 );

	// r_postAA: the edges and their blend weights from what the frame shows, in targets of their own before the frame
	const GLuint smaaSource = temporal ? temporalImage.texture : sceneColor;
	const float *smaaTransform = temporal ? temporalImage.transform : sceneTransform;
	const bool smaa = gles3SceneSMAA && RB_GLES3_SMAAWeights( smaaSource, smaaTransform, width, height );
	gles3SceneSMAA = false;
	const bool wholeFrame = x == 0 && y == 0 && width >= glConfig.vidWidth && height >= glConfig.vidHeight;
	if ( wholeFrame && RB_GLES3_FrameCanMoveToWindow() ) {
		// this draw and all that follow it go into the window
		RB_GLES3_MoveFrameToWindow( depthInPlace != 0 );
	} else {
	R_GLES3_SwapSurfaces();
	gles3SceneActive = false;
	R_SetDefaultFramebufferStandIn( gles3Frame.fbo );
	idRenderTexture::BindNull();
	// the frame's pass resumes with the composite. Over the whole frame nothing under it is wanted (the subviews drawn
	// into the frame went into the scene at its start, the composite is opaque), so that pass starts with the frame's
	// clear instead of reading the frame back in
	if ( x == 0 && y == 0 && width >= gles3Frame.width && height >= gles3Frame.height ) {
		gles3Frame.clearPending = true;
		R_GLES3_NotePendingClear();
	}
	RB_GLES3_ClearPendingSurface();
	}

	// the view's region of the scene into the frame, its range clamped: SMAA's blend, the temporal tail's present, or
	// a blit
	gles3Program_t *program = smaa || temporal ? NULL : R_GLES3_Program( GLES3_PROG_BLIT, 0 );
	if ( smaa || temporal || program != NULL ) {
		glViewport( x, y, width, height );
		glScissor( x, y, width, height );
		glEnable( GL_SCISSOR_TEST );
		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
		GL_Cull( CT_TWO_SIDED );
		glDisable( GL_STENCIL_TEST );
		if ( smaa ) {
			RB_GLES3_SMAABlend( smaaSource, smaaTransform, width, height );
		} else if ( temporal ) {
			RB_GLES3_TemporalPresent( temporalImage );
		} else {
			GL_SelectTexture( 0 );
			R_BindTextureForDirectAccess( GL_TEXTURE_2D, sceneColor );
			R_GLES3_SetParm( RP_TEXMATRIX_S, width / sceneWidth, height / sceneHeight, x / sceneWidth, y / sceneHeight );
			R_GLES3_UseProgram( program );
			RB_GLES3_DrawFullscreenTriangle();
			R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
		}
		glEnable( GL_STENCIL_TEST );
		GL_Cull( CT_FRONT_SIDED );
	}
	if ( temporal ) {
		RB_GLES3_TemporalRelease();
	}
	RB_GLES3_InvalidateGeometryState();
	backEnd.glState.forceGlState = true;
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
}

/*
===============================================================================

	Reads of the frame

===============================================================================
*/

static GLuint R_GLES3_CopyFramebuffer( void ) {
	if ( gles3CopyFboGeneration != tr.glContextGeneration ) {
		gles3CopyFbo = 0;
		gles3CopyFboGeneration = tr.glContextGeneration;
	}
	if ( gles3CopyFbo == 0 ) {
		glGenFramebuffers( 1, &gles3CopyFbo );
	}
	return gles3CopyFbo;
}

/*
====================
RB_GLES3_ResolveBlit

A blit out of the frame's multisampled framebuffer (bound for read, the target for draw), as two blits of the
rectangle's halves: neither is the whole area of the render pass, so ANGLE (the renderbuffer path's context: it has no
EXT_multisampled_render_to_texture) never takes it as a resolve attachment of that pass (FramebufferVk::blit ->
resolveColorWithSubpass / resolveDepthStencilWithSubpass, ANGLE 2.1.29500 99a746a6e378) but stores the pass and
resolves with vkCmdResolveImage. The Mali phone's driver skipped the tiles that pass drew nothing into, and their
resolve with them: the frame came out black but for the tiles of the last pass' draws (the weapon, the HUD's text, in
blocks), since the resolves ran with the scissor test off (5e1efa352) and so were the pass' whole area; scissored, they
had never been. Measured on the phone: r_multiSamples 0 whole, r_screenFraction 99 (its upscale draws every tile in the
last pass) whole.
====================
*/
static void RB_GLES3_ResolveBlit( int x, int y, int width, int height, int dstX, int dstY, GLbitfield mask ) {
	if ( width < 2 ) {
		glBlitFramebuffer( x, y, x + width, y + height, dstX, dstY, dstX + width, dstY + height, mask, GL_NEAREST );
		return;
	}
	const int half = width / 2;
	glBlitFramebuffer( x, y, x + half, y + height, dstX, dstY, dstX + half, dstY + height, mask, GL_NEAREST );
	glBlitFramebuffer( x + half, y, x + width, y + height, dstX + half, dstY, dstX + width, dstY + height, mask, GL_NEAREST );
}

/*
====================
RB_GLES3_FrameReadFramebuffer

The framebuffer the region of the frame is read from: the frame's colour single-sampled, the renderbuffer path's
samples resolved into it first (RB_GLES3_ResolveBlit).
====================
*/
static GLuint RB_GLES3_FrameReadFramebuffer( int x, int y, int width, int height ) {
	RB_GLES3_ClearPendingSurface();		// read before anything was drawn into it
	if ( gles3Frame.mode == GLES3_MSAA_RENDERBUFFERS ) {
		// the samples resolved into the colour texture (a resolve blit takes the same rectangle on both sides). The
		// scissor test applies to a blit: under the last draw's scissor (a light's, a surface's) only that part was
		// resolved and the rest of the read target kept an older frame, so a heat haze read its own last frame and
		// the roadhouse's rain glass fed on itself to white (the renderbuffer path: ANGLE, r_gles3MsaaPath 2)
		// (the backend keeps the scissor test on between its passes: put back on, never asked for)
		glDisable( GL_SCISSOR_TEST );
		R_GLStateCache().BindFramebuffer( GL_READ_FRAMEBUFFER, gles3Frame.fbo );
		R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, gles3Frame.readFbo );
		RB_GLES3_ResolveBlit( x, y, width, height, x, y, GL_COLOR_BUFFER_BIT );
		glEnable( GL_SCISSOR_TEST );
		R_CountMSAAResolve( false );
	}
	return gles3Frame.readFbo;
}

/*
====================
RB_GLES3_DiscardFrameSamples

The frame's samples once nothing draws into them or reads them again, right after their last resolve. ANGLE (whose
MSAA is this renderbuffer path: it has no EXT_multisampled_render_to_texture) then makes the resolve blit the render
pass' own resolve and never stores the samples; without it every sample of colour and depth went to memory each
frame. The other paths' colour is the texture itself, so only their depth is given up.
====================
*/
static void RB_GLES3_DiscardFrameSamples( bool depthStencil ) {
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	GLenum attachments[2];
	int count = 0;
	if ( gles3Frame.mode == GLES3_MSAA_RENDERBUFFERS ) {
		attachments[count++] = GL_COLOR_ATTACHMENT0;
	}
	if ( depthStencil ) {
		attachments[count++] = GL_DEPTH_STENCIL_ATTACHMENT;
	}
	if ( count > 0 ) {
		glInvalidateFramebuffer( GL_FRAMEBUFFER, count, attachments );
	}
}

/*
====================
RB_GLES3_DiscardFrameDepth

The frame's depth and stencil given up before the pass drawing into it ends or right where it begins (r_gles3DepthFreePasses):
the tile GPU neither stores nor loads them. For the post chain when nothing after it reads them (gles3_Post.cpp).
====================
*/
void RB_GLES3_DiscardFrameDepth( void ) {
	if ( !r_gles3DepthFreePasses.GetBool() || !gles3Frame.active || backEnd.renderTexture != NULL ) {
		return;
	}
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum depthStencil[1] = { GL_DEPTH_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, depthStencil );
}

// the framebuffer the current draws go to: a render texture of the game's, or the frame
static void RB_GLES3_RebindDrawTarget( void ) {
	if ( backEnd.renderTexture != NULL ) {
		backEnd.renderTexture->MakeCurrent();
	} else {
		idRenderTexture::BindNull();
	}
}

// tr_rendertools.cpp's stencil counts (gles3_DebugTools.cpp): a region of the frame's colour read back as floats, in
// either of the frame's formats (RGBA8 as bytes, a float format as floats)
bool RB_GLES3_ReadFrameColor( int x, int y, int width, int height, float *rgba ) {
	if ( !gles3Frame.active || backEnd.renderTexture != NULL || width <= 0 || height <= 0 ) {
		return false;
	}
	const GLuint readFbo = RB_GLES3_FrameReadFramebuffer( x, y, width, height );
	R_GLStateCache().BindFramebuffer( GL_READ_FRAMEBUFFER, readFbo );
	glPixelStorei( GL_PACK_ALIGNMENT, 1 );
	if ( gles3Frame.colorFormat == GL_RGBA8 ) {
		byte *bytes = static_cast<byte *>( R_StaticAlloc( width * height * 4 ) );
		glReadPixels( x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, bytes );
		for ( int i = 0; i < width * height * 4; i++ ) {
			rgba[i] = bytes[i] / 255.0f;
		}
		R_StaticFree( bytes );
	} else {
		glReadPixels( x, y, width, height, GL_RGBA, GL_FLOAT, rgba );
	}
	RB_GLES3_RebindDrawTarget();
	return true;
}


/*
====================
RB_GLES3_CopyFrameToTexture

A region of the frame into a texture of the pool at its corner (the scene's post process: a copy in the frame's own
format, so an HDR scene keeps its range), out of the single-sampled frame by ES 3.2's glCopyImageSubData: texture to
texture, no framebuffer bound or attached for it. False without the frame target or while the game draws into a
render texture of its own.
====================
*/
bool RB_GLES3_CopyFrameToTexture( GLuint texture, int x, int y, int width, int height ) {
	if ( !gles3Frame.active || backEnd.renderTexture != NULL || texture == 0 || width <= 0 || height <= 0 ) {
		return false;
	}
	// (the renderbuffer path resolves the region into the colour texture first)
	( void )RB_GLES3_FrameReadFramebuffer( x, y, width, height );
	glCopyImageSubData( gles3Frame.colorTexture, GL_TEXTURE_2D, 0, x, y, 0, texture, GL_TEXTURE_2D, 0, 0, 0, 0, width, height, 1 );
	RB_GLES3_RebindDrawTarget();
	return true;
}

// a copy was made into the image: what it holds is read, no more the textures of an earlier capture's pass it stood for
// (RB_GLES3_ImageAlias). SSR and GI resolved past a capture took the depth into _currentDepth and read the capture's, without
// what was drawn since, where the frame's depth is not in a texture (R_GLES3_TileDepthTextureLost)
static void R_GLES3_ImageCopied( const idImage *image ) {
	if ( image == gles3RestartRenderImage ) {
		gles3RestartRenderImage = NULL;
	}
	if ( image == gles3RestartDepthImage ) {
		gles3RestartDepthImage = NULL;
	}
}

/*
====================
RB_GLES3_CopyFrameToImage

A region of the frame into a 2D image, as idImage::CopyFramebuffer does it
(the image becomes one RGBA8 level of the copy's size; g_lowresFullscreenFX
copies at most 512 x 512), by a blit out of the single-sampled frame: no
glCopyTexImage of the window, which ES refuses for depth and multisampled
sources. Cube faces and render textures of the game's keep the image's own
copy.
====================
*/
bool RB_GLES3_CopyFrameToImage( idImage *image, int x, int y, int width, int height, int cubeFace ) {
	if ( image == NULL || width <= 0 || height <= 0 ) {
		return false;
	}
	if ( gles3Frame.active && backEnd.renderTexture == NULL ) {
		RB_GLES3_ClearPendingSurface();		// (the image's own copy below reads the bound frame too)
	}
	if ( !gles3Frame.active || backEnd.renderTexture != NULL || image->GetOpts().textureType != TT_2D || cubeFace != 0 ) {
		const bool copied = image->CopyFramebuffer( x, y, width, height, cubeFace );
		if ( copied ) {
			R_GLES3_ImageCopied( image );
		}
		// the copy binds framebuffers behind the state cache's back
		R_GLStateCache().InvalidateAll( "GLES3 image copy" );
		RB_GLES3_RebindDrawTarget();
		return copied;
	}
	int imageWidth = width;
	int imageHeight = height;
	if ( cvarSystem->GetCVarBool( "g_lowresFullscreenFX" ) ) {
		imageWidth = Min( imageWidth, 512 );
		imageHeight = Min( imageHeight, 512 );
	}
	const idImageOpts &opts = image->GetOpts();
	if ( !image->IsLoaded() || opts.format != FMT_RGBA8 || opts.numLevels != 1 || opts.width != imageWidth
			|| opts.height != imageHeight ) {
		image->RespecifyColorCopyTarget( imageWidth, imageHeight );
		if ( !image->IsLoaded() || image->GetOpts().width != imageWidth || image->GetOpts().height != imageHeight ) {
			return false;
		}
	}
	R_GLES3_ImageCopied( image );
	const GLuint readFbo = RB_GLES3_FrameReadFramebuffer( x, y, width, height );
	if ( imageWidth == width && imageHeight == height && gles3Frame.colorFormat == GL_RGBA8 ) {
		// the same size and format (the image is RGBA8): ES 3.2's texture to texture copy, no framebuffer
		glCopyImageSubData( gles3Frame.colorTexture, GL_TEXTURE_2D, 0, x, y, 0, image->GetDeviceHandle(), GL_TEXTURE_2D, 0,
			0, 0, 0, width, height, 1 );
	} else {
		// scaled (g_lowresFullscreenFX) or out of an HDR frame: a blit converts
		const GLuint copyFbo = R_GLES3_CopyFramebuffer();
		glDisable( GL_SCISSOR_TEST );
		R_GLStateCache().BindFramebuffer( GL_READ_FRAMEBUFFER, readFbo );
		R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, copyFbo );
		glFramebufferTexture2D( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->GetDeviceHandle(), 0 );
		glBlitFramebuffer( x, y, x + width, y + height, 0, 0, imageWidth, imageHeight, GL_COLOR_BUFFER_BIT,
			imageWidth == width && imageHeight == height ? GL_NEAREST : GL_LINEAR );
		glFramebufferTexture2D( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0 );
		glEnable( GL_SCISSOR_TEST );
	}
	RB_GLES3_RebindDrawTarget();
	backEnd.c_copyFrameBuffer++;
	return true;
}

/*
====================
RB_GLES3_CopyFrameDepthToImage

The frame's depth into a 2D image of DEPTH24_STENCIL8 (the frame's format, as
a depth blit wants), sampled nearest: the heat haze's scene depth and the
front end's depth captures.
====================
*/
// a 2D image of DEPTH24_STENCIL8 of that size, sampled nearest (_currentDepth): made once, kept
static bool R_GLES3_EnsureDepthImage( idImage *image, int width, int height ) {
	const idImageOpts &current = image->GetOpts();
	if ( !image->IsLoaded() || current.textureType != TT_2D || current.format != FMT_DEPTH_STENCIL
			|| current.numLevels != 1 || current.width != width || current.height != height ) {
		idImageOpts opts;
		opts.textureType = TT_2D;
		opts.format = FMT_DEPTH_STENCIL;
		opts.width = width;
		opts.height = height;
		opts.numLevels = 1;
		opts.isPersistant = true;
		image->AllocImage( opts, TF_NEAREST, TR_CLAMP );
		if ( !image->IsLoaded() || image->GetOpts().format != FMT_DEPTH_STENCIL || image->GetOpts().width != width ) {
			return false;
		}
	}
	return true;
}

bool RB_GLES3_CopyFrameDepthToImage( idImage *image, int x, int y, int width, int height ) {
	if ( image == NULL || width <= 0 || height <= 0 || !gles3Frame.active || backEnd.renderTexture != NULL ) {
		return false;
	}
	RB_GLES3_ClearPendingSurface();
	if ( !R_GLES3_EnsureDepthImage( image, width, height ) ) {
		return false;
	}
	R_GLES3_ImageCopied( image );
	if ( gles3Frame.depthIsTexture && gles3Frame.depthStencil != 0 && gles3Frame.mode != GLES3_MSAA_RENDERBUFFERS
			&& glCopyImageSubData != NULL && x >= 0 && y >= 0 && x + width <= gles3Frame.width && y + height <= gles3Frame.height ) {
		// the frame's depth texture holds what its pass stored (one sample: the samples on the tile resolved into it as
		// they were written): a copy, no render pass. The two half blits below were two render passes of the image's
		// framebuffer under ANGLE, the second loading the depth the first had written (ANGLE's counters: 2 depth loads a
		// frame, 4 with temporal AA)
		glCopyImageSubData( gles3Frame.depthStencil, GL_TEXTURE_2D, 0, x, y, 0, image->GetDeviceHandle(), GL_TEXTURE_2D, 0, 0, 0, 0,
			width, height, 1 );
		RB_GLES3_RebindDrawTarget();
		backEnd.c_copyDepthBuffer++;
		return true;
	}
	const GLuint copyFbo = R_GLES3_CopyFramebuffer();
	glDisable( GL_SCISSOR_TEST );
	// out of the multisampled frame a blit is the resolve: the same rectangle on both sides
	R_GLStateCache().BindFramebuffer( GL_READ_FRAMEBUFFER, gles3Frame.fbo );
	R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, copyFbo );
	glFramebufferTexture2D( GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, image->GetDeviceHandle(), 0 );
	RB_GLES3_ResolveBlit( x, y, width, height, 0, 0, GL_DEPTH_BUFFER_BIT );
	glFramebufferTexture2D( GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0 );
	glEnable( GL_SCISSOR_TEST );
	if ( gles3Frame.samples > 1 ) {
		R_CountMSAAResolve( true );
	}
	RB_GLES3_RebindDrawTarget();
	backEnd.c_copyDepthBuffer++;
	return true;
}

/*
====================
RB_GLES3_FrameSamplesEndAtCapture / RB_GLES3_RestoreFrameSamples

MSAA on the tile (EXT_multisampled_render_to_texture): the main view's samples end at its first capture of the frame
(_currentRender, _currentDepth: the heat haze, the glass, the depth reject). The capture ends the pass, and the pass
after it, drawing into the samples again, began by writing the resolved colour, depth and stencil back into every
sample of the whole frame (ANGLE's unresolve: full screen draws at 4 samples) every frame, at any r_screenFraction.
What is drawn after the capture (the translucent and post process surfaces, the glow, the interface) goes into the
resolved colour and a single sampled copy of the depth, as in a frame without MSAA: those blended edges lose the
samples, every opaque surface keeps them. The stencil is cleared, not copied: the lights, which test it, are drawn.
r_gles3SamplesToCapture 0: the samples to the frame's end.

Only where that write back is ANGLE's emulation of EXT_multisampled_render_to_texture. A native GLES driver, and ANGLE
on the driver's VK_EXT_multisampled_render_to_single_sampled (ARM, Qualcomm from 512.822, the older Qualcomm drivers
whose feature AngleFeatures.cpp turns on), load the resolved image into the samples on the tile as any resumed pass
loads its target: there the full screen depth blit and the stencil clear below were work the frame did not need,
and what followed the capture lost its samples (RB_GLES3_MsaaResumeEmulated).
====================
*/
static idCVar r_gles3SamplesToCapture( "r_gles3SamplesToCapture", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"MSAA on the tile: the main view's samples end at its first capture of the frame (_currentRender, _currentDepth), "
	"what follows single sampled, so its pass never writes the resolved frame back into every sample" );
// whether a pass resumed over the frame's samples has them written back by ANGLE's emulation (full screen draws), the
// case the samples end at the capture for; asked once
static bool RB_GLES3_MsaaResumeEmulated( void ) {
#if defined( OPR06_ANDROID_RENDERER )
	static int emulated = -1;
	if ( emulated < 0 ) {
		emulated = ( angle_enabled() && !angle_msrtss_native() ) ? 1 : 0;
		common->Printf( "GLES3: MSAA on the tile %s\n", emulated
			? "emulated by ANGLE: the main view's samples end at its first capture"
			: "the driver's: the main view keeps its samples past its captures" );
	}
	return emulated != 0;
#else
	return true;
#endif
}

static bool		gles3FrameSingle = false;		// the frame's samples given up for the rest of the frame
static GLuint	gles3FrameSingleDepth = 0;		// the single sampled depth stencil renderbuffer the frame draws into then
static int		gles3FrameSingleSamples = 0;	// the frame's samples before
// the samples on the tile the frame's textures are drawn with (a texture given up to one sample for the rest of a frame
// gets them back at the next: r_gles3SamplesToCapture): the pool's key for them (gles3TargetDesc_t::tileSamples)
static int R_GLES3_FrameTileSamples( void ) {
	if ( gles3Frame.mode != GLES3_MSAA_ON_TILE ) {
		return 0;
	}
	return gles3FrameSingle ? gles3FrameSingleSamples : gles3Frame.samples;
}

/*
====================
RB_GLES3_FrameRestart / RB_GLES3_ImageAlias

A view that reads what it drew (_currentRender, _currentDepth: the glass, the heat haze, its depth reject, the soft
particles) copied it out of the frame, which ended the frame's pass, and went on in that pass resumed: the frame's colour
and depth loaded back into the tiles (with MSAA into every sample) - a break of the frame's pass, with ANGLE too.

Here the frame's pass ends there for good: its colour and depth textures leave the frame as the pass stored them, and
_currentRender and _currentDepth read them (no copy: idImage::Bind takes RB_GLES3_ImageAlias); fresh ones of the pool
take their place, and the pass that follows begins with one draw writing the old colour and depth into them, its
stencil cleared (the lights that test it are drawn). Nothing of the frame is loaded; one copy of the frame less than
before. A second capture at the same point (nothing drawn since) takes the same; a later one restarts again, the
textures of the first going back to the pool. Needs the frame's depth in a texture (gles3Frame.depthIsTexture) and the
view over all of the frame; else the copy as before. r_gles3FrameRestart 0: the copies.
====================
*/

static void RB_GLES3_ReleaseRestart( void ) {
	if ( gles3RestartOwned ) {
		R_GLES3_ReleaseTarget( gles3RestartColor, false );
	}
	if ( gles3RestartOwned || gles3RestartDepthOwned ) {
		R_GLES3_ReleaseTarget( gles3RestartDepth, false );
	}
	gles3RestartDepthOwned = false;
	gles3RestartColor = gles3RestartDepth = 0;
	gles3RestartRenderImage = gles3RestartDepthImage = NULL;
	gles3RestartUnused = false;
	gles3RestartOwned = true;
	gles3RestartAliased = false;
}

void RB_GLES3_FrameStencilKept( bool kept ) {
	gles3StencilKept = kept;
}

GLuint RB_GLES3_ImageAlias( const idImage *image ) {
	if ( image == NULL ) {
		return 0;
	}
	if ( image == gles3RestartRenderImage ) {
		return gles3RestartColor;
	}
	if ( image == gles3RestartDepthImage ) {
		return gles3RestartDepth;
	}
	return 0;
}

// the view's viewport is the whole frame, whatever its scissor (a mirror's or a portal's subview draws in its rectangle of
// a viewport of the frame's size): _currentRender and _currentDepth of the frame's size are its screen as the programs
// read it, the view's own copy of its viewport would copy the whole frame
static bool R_GLES3_ViewportCoversFrame( const viewDef_t *view ) {
	if ( view == NULL || !gles3Frame.active || backEnd.renderTexture != NULL || RB_TileOffsetX() != 0 || RB_TileOffsetY() != 0 ) {
		return false;
	}
	return view->viewport.x1 == 0 && view->viewport.y1 == 0 && view->viewport.x2 - view->viewport.x1 + 1 == gles3Frame.width
		&& view->viewport.y2 - view->viewport.y1 + 1 == gles3Frame.height;
}

// The depth of a pass that ends for good. The frame's depth in a texture: the texture leaves the frame and the fresh one
// takes its place. In a renderbuffer of the samples on the tile (R_GLES3_TileDepthTextureLost): the fresh texture, of one
// sample, takes the depth by a blit, and the renderbuffer goes on in the frame (the pass that follows invalidates it).
static bool R_GLES3_FrameDepthBlitted( void ) {
	return !gles3Frame.depthIsTexture && gles3Frame.mode == GLES3_MSAA_ON_TILE && gles3Frame.samples > 1
		&& R_GLES3_TileDepthTextureLost();
}

static GLuint R_GLES3_AcquirePassDepth( const char *owner ) {
	const gles3TargetDesc_t desc = { false, gles3Frame.width, gles3Frame.height, GL_DEPTH24_STENCIL8, 0, false, false,
		R_GLES3_FrameDepthBlitted() ? 0 : R_GLES3_FrameTileSamples() };
	return R_GLES3_AcquireTarget( desc, owner );
}

// before the frame's other attachments change; the texture that holds the ended pass' depth
static GLuint R_GLES3_EndPassDepth( GLuint fresh ) {
	if ( !R_GLES3_FrameDepthBlitted() ) {
		const GLuint old = gles3Frame.depthStencil;
		gles3Frame.depthStencil = fresh;
		return old;
	}
	glDisable( GL_SCISSOR_TEST );		// (a blit obeys it; the callers' draws set it)
	R_GLStateCache().BindFramebuffer( GL_READ_FRAMEBUFFER, gles3Frame.fbo );
	R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, R_GLES3_CopyFramebuffer() );
	glFramebufferTexture2D( GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, fresh, 0 );
	glBlitFramebuffer( 0, 0, gles3Frame.width, gles3Frame.height, 0, 0, gles3Frame.width, gles3Frame.height,
		GL_DEPTH_BUFFER_BIT, GL_NEAREST );
	glFramebufferTexture2D( GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0 );
	glEnable( GL_SCISSOR_TEST );
	R_CountMSAAResolve( true );
	backEnd.c_copyDepthBuffer++;
	return fresh;
}

// the fresh targets could not be attached: the frame's own depth again
static void R_GLES3_RevertPassDepth( GLuint old ) {
	if ( !R_GLES3_FrameDepthBlitted() ) {
		gles3Frame.depthStencil = old;
	}
}

// colorSource 0: the old pass' colour starts the new pass and stays for _currentRender; else that texture (the chain's
// _currentRender, not the pool's) starts it, the old colour going back to the pool
// the frame's pass can end and go on in fresh targets started by a draw (RB_GLES3_FrameRestart, RB_GLES3_FrameFreshColorDepth);
// a view short of the frame (r_screenFraction's corner) where 'cover' is false (the draw covers the whole frame anyway).
// 'scissored': the restart draws every pixel of the old colour and depth, so a view whose scissor is short of its frame's
// viewport (a subview's) restarts too; an effect that writes the colour itself (RB_GLES3_FrameFreshColorDepth) wants the
// view's scissor to cover the frame (the pixels outside it would stay the fresh target's)
static bool R_GLES3_FrameRestartable( bool cover = true, bool scissored = false ) {
	const viewDef_t *view = backEnd.viewDef;
	// (not over a backdrop the interface reads in place: its texture would go back to the pool at the next restart)
	return r_gles3FrameRestart.GetBool() && gles3Frame.active && ( gles3Frame.depthIsTexture || R_GLES3_FrameDepthBlitted() )
		&& !gles3FrameSingle && !gles3StencilKept && gles3BackdropImage == NULL && gles3Frame.colorTexture != 0 && gles3Frame.depthStencil != 0
		&& gles3Frame.mode != GLES3_MSAA_RENDERBUFFERS && gles3NumCaptures == 0 && backEnd.renderTexture == NULL
		&& gles3Frame.generation == tr.glContextGeneration && view != NULL
		&& ( !cover || ( scissored ? R_GLES3_ViewportCoversFrame( view ) : RB_GLES3_ViewCoversFrame( view ) ) )
		&& RB_TileOffsetX() == 0 && RB_TileOffsetY() == 0;
}

static bool RB_GLES3_FrameRestart( GLuint colorSource, bool cover = true ) {
	if ( !R_GLES3_FrameRestartable( cover, true ) ) {
		return false;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_BLIT, GLES3_VAR_PROGRAM_D );
	if ( program == NULL ) {
		return false;
	}
	// a pending clear lands in the pass that ends here (a capture before anything was drawn)
	RB_GLES3_ClearPendingSurface();
	// the textures of a restart earlier in this frame are read no more: the captures move to this one's
	RB_GLES3_ReleaseRestart();
	const gles3TargetDesc_t colorDesc = { false, gles3Frame.width, gles3Frame.height, gles3Frame.colorFormat, 0, false, true,
		R_GLES3_FrameTileSamples() };
	const GLuint freshColor = R_GLES3_AcquireTarget( colorDesc, gles3SceneActive ? "scene colour" : "frame colour" );
	const GLuint freshDepth = freshColor != 0
		? R_GLES3_AcquirePassDepth( gles3SceneActive ? "scene depth stencil" : "frame depth stencil" ) : 0;
	if ( freshDepth == 0 ) {
		R_GLES3_ReleaseTarget( freshColor, false );
		return false;
	}
	// the pass ends: its colour and depth stay stored (read below and by the captures), its stencil goes
	const GLuint oldDepth = R_GLES3_EndPassDepth( freshDepth );
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum stencil[1] = { GL_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, stencil );
	const GLuint oldColor = gles3Frame.colorTexture;
	gles3Frame.colorTexture = freshColor;
	if ( !R_GLES3_AttachFrame() ) {
		gles3Frame.colorTexture = oldColor;
		R_GLES3_RevertPassDepth( oldDepth );
		( void )R_GLES3_AttachFrame();
		R_GLES3_ReleaseTarget( freshColor, false );
		R_GLES3_ReleaseTarget( freshDepth, false );
		RB_GLES3_RebindDrawTarget();
		return false;
	}
	// the new pass loads nothing: one draw writes the old colour and depth, texel for texel (all the samples alike)
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum all[3] = { GL_COLOR_ATTACHMENT0, GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 3, all );
	glDisable( GL_SCISSOR_TEST );
	glViewport( 0, 0, gles3Frame.width, gles3Frame.height );
	glStencilMask( 0xff );
	glClearStencil( R_GLES3_StencilClearValue() );
	glClear( GL_STENCIL_BUFFER_BIT );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	GL_SelectTexture( 1 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, oldDepth );
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, colorSource != 0 ? colorSource : oldColor );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	GL_SelectTexture( 1 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
	glEnable( GL_STENCIL_TEST );
	glEnable( GL_SCISSOR_TEST );
	GL_Cull( CT_FRONT_SIDED );
	RB_GLES3_InvalidateGeometryState();
	backEnd.glState.forceGlState = true;
	RB_GLES3_RebindDrawTarget();
	if ( colorSource != 0 ) {
		// what the frame held before the chain is read no more; _currentRender is its own image's texture (the pool
		// does not know it: releasing it there is no-op)
		R_GLES3_ReleaseTarget( oldColor, false );
		gles3RestartColor = colorSource;
	} else {
		gles3RestartColor = oldColor;
	}
	gles3RestartDepth = oldDepth;
	gles3RestartUnused = true;
	gles3RestartOwned = true;
	gles3RestartAliased = true;
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: a capture ends the frame's pass and the frame goes on in fresh targets (no copy, nothing loaded)\n" );
	}
	return true;
}

/*
====================
RB_GLES3_FrameRestartToWindow

A frame that took its target for a view's capture of _currentRender alone (RB_GLES3_FrameTargetNeeded; without one it
drew into the window and copied out of it, the window's pass loaded again after the copy): at the capture its pass ends,
the window takes over as for the last effect of a view (RB_GLES3_MoveFrameToWindow, no present of the frame target) and
begins - cleared - with one draw of the frame's colour and depth. _currentRender and _currentDepth read the frame
target's textures, which stay its own. Only with the window's samples (none, or an MSAA window of as many): else the
restart in fresh targets keeps the frame's.
====================
*/
void RB_GLES3_FrameFinalCaptures( bool final ) {
	gles3FinalCaptures = final;
}

static bool RB_GLES3_FrameRestartToWindow( void ) {
	if ( !gles3FinalCaptures || !R_GLES3_FrameRestartable( true, true ) || gles3SceneActive
			|| !R_GLES3_WindowTakesSamples( gles3Frame.samples ) || !RB_GLES3_FrameCanMoveToWindow()
			|| gles3Frame.width != glConfig.vidWidth || gles3Frame.height != glConfig.vidHeight ) {
		return false;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_BLIT, GLES3_VAR_PROGRAM_D );
	if ( program == NULL ) {
		return false;
	}
	RB_GLES3_ClearPendingSurface();
	RB_GLES3_ReleaseRestart();
	const bool blitted = R_GLES3_FrameDepthBlitted();
	const GLuint passDepth = blitted ? R_GLES3_AcquirePassDepth( "frame depth stencil" ) : 0;
	if ( blitted && passDepth == 0 ) {
		return false;
	}
	// the frame's pass ends: its colour and depth stored (read by the draw below and the captures), its stencil not
	const GLuint frameDepth = blitted ? R_GLES3_EndPassDepth( passDepth ) : gles3Frame.depthStencil;
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum stencil[1] = { GL_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, stencil );
	const GLuint frameColor = gles3Frame.colorTexture;
	// the window is the frame from here on (RB_GLES3_MoveFrameToWindow's), cleared where its pass starts
	gles3Frame.active = false;
	gles3Frame.clearPending = false;
	RB_GLES3_DropBackdrop();
	R_GLES3_NotePendingClear();
	R_SetDefaultFramebufferStandIn( 0 );
	idRenderTexture::BindNull();
	RB_GLES3_InvalidateGeometryState();
	gles3WindowFrame = true;
	gles3WindowOpaque = false;
	gles3WindowClearColor[0] = gles3WindowClearColor[1] = gles3WindowClearColor[2] = 0.0f;
	gles3WindowClearColor[3] = 1.0f;
	gles3WindowClearPending = true;
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
	RB_GLES3_ClearPendingSurface();
	glDisable( GL_SCISSOR_TEST );
	glViewport( 0, 0, glConfig.vidWidth, glConfig.vidHeight );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	GL_SelectTexture( 1 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, frameDepth );
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, frameColor );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	GL_SelectTexture( 1 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
	glEnable( GL_STENCIL_TEST );
	glEnable( GL_SCISSOR_TEST );
	GL_Cull( CT_FRONT_SIDED );
	backEnd.glState.forceGlState = true;
	RB_GLES3_RebindDrawTarget();
	gles3RestartColor = frameColor;
	gles3RestartDepth = frameDepth;
	gles3RestartUnused = true;
	gles3RestartOwned = false;
	gles3RestartDepthOwned = blitted;
	gles3RestartAliased = true;
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: a capture moves the frame into the window, which starts from its colour and depth (nothing loaded, no present)\n" );
	}
	return true;
}

/*
====================
RB_GLES3_FrameRestartCopyingView

A capture in a view short of the frame (r_screenFraction draws the scene in a corner of it): _currentRender and
_currentDepth hold the view's region alone, as the programs' screen coordinates take them (RB_GLES3_SetScreenEnvironment)
and as their edges clamp. The pass ends, the region of what it stored is copied into them (no framebuffer of the frame
is drawn: nothing loaded), and the frame goes on in fresh targets started from the old ones (RB_GLES3_FrameRestart).
====================
*/
static bool RB_GLES3_FrameRestartCopyingView( idImage *render, idImage *depth ) {
	const viewDef_t *view = backEnd.viewDef;
	if ( view == NULL || !R_GLES3_FrameRestartable( false ) ) {
		return false;
	}
	const int x = view->viewport.x1;
	const int y = view->viewport.y1;
	const int width = view->viewport.x2 - view->viewport.x1 + 1;
	const int height = view->viewport.y2 - view->viewport.y1 + 1;
	if ( x < 0 || y < 0 || width <= 0 || height <= 0 || x + width > gles3Frame.width || y + height > gles3Frame.height
			|| R_GLES3_Program( GLES3_PROG_BLIT, GLES3_VAR_PROGRAM_D ) == NULL ) {
		return false;
	}
	RB_GLES3_ClearPendingSurface();
	// the pass ends: its stencil goes, its colour and depth are stored for the copies and the restart's draw
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum stencil[1] = { GL_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, stencil );
	if ( !RB_GLES3_CopyFrameToImage( render, x, y, width, height, 0 ) ) {
		return false;
	}
	( void )RB_GLES3_CopyFrameDepthToImage( depth, x, y, width, height );
	if ( !RB_GLES3_FrameRestart( 0, false ) ) {
		RB_GLES3_RebindDrawTarget();
		return false;	// (the copies stand: the pass resumes over them, as with a copy)
	}
	// the restart's draw set the whole frame's viewport: the view's corner again for what it draws next
	glViewport( x, y, width, height );
	glScissor( x, y, width, height );
	gles3RestartAliased = false;
	backEnd.currentDepthCopied = true;
	return true;
}

/*
====================
RB_GLES3_ScaledSceneWanted / RB_GLES3_EndScaledScene

r_screenFraction (and dynamic resolution) draws the main view in a corner of the frame and upscales the corner over the
display at its end. A view that reads what it drew (_currentRender, _currentDepth: glass, heat haze, soft particles)
could not end the frame's pass and go on in fresh targets there (RB_GLES3_FrameRestart wants the view to be its
surface): its captures copied the corner's colour and depth out (RB_GLES3_FrameRestartCopyingView), 5 copies of 9.8 MB
a frame on the phone with every effect at 75%. The corner's copies were taken so the programs' screen coordinates and
the edges' clamp see the view's region alone; a whole texture of the frame would show the frame outside the corner at
the view's edges. Here the view draws into a scene target of its own size (RB_GLES3_BeginSceneTarget), which is that
region exactly: its captures restart as a full size view's do, no copy; at its end the upscale reads that target (the
same texels the corner held, its edge clamped by the texture as the corner's lookups clamped) and draws the display
into the frame, the window if the frame can move there. Not when something after the view reads the frame's depth
(R_GLES3_SurfaceDepthReadAhead: it held the corner's), nor with temporal AA or SMAA (their own scene target).
====================
*/
static bool RB_GLES3_ScaledSceneWanted( const viewDef_t *view, const emptyCommand_t *next, bool subviewsInFrame ) {
	if ( !r_gles3ScaledViewTarget.GetBool() || view == NULL || !RB_GLES3_ViewScaled( view ) || view->isSubview
			|| view->superView != NULL || ( view->renderFlags & RF_PORTAL_SKY ) != 0 || tr.resolutionScaleSuppressed
			|| !gles3Frame.active || backEnd.renderTexture != NULL || RB_TileOffsetX() != 0 || RB_TileOffsetY() != 0
			|| gles3Frame.width != glConfig.vidWidth || gles3Frame.height != glConfig.vidHeight ) {
		return false;
	}
	const int width = view->viewport.x2 - view->viewport.x1 + 1;
	const int height = view->viewport.y2 - view->viewport.y1 + 1;
	if ( view->viewport.x1 != 0 || view->viewport.y1 != 0 || width <= 0 || height <= 0 || width >= gles3Frame.width
			|| height >= gles3Frame.height ) {
		return false;
	}
	// subviews already in the frame (a portal, a mirror): the scene target takes them with a blit, a pass of the frame
	// more; worth it only where the view captures (else nothing is copied to save)
	if ( subviewsInFrame && !R_GLES3_ViewCapturesRender( view ) && !R_SoftParticlesEnabled() && !R_HeatHazeDepthRejectCaptures() ) {
		return false;
	}
	return !R_GLES3_SurfaceDepthReadAhead( next, false );
}

/*
====================
RB_GLES3_BeginScaledSubviewScene

A scaled main view's direct subviews (its mirrors, its portals: drawn under it into the frame, on the same corner)
came before it: drawn into the frame, their captures copied the corner out (RB_GLES3_FrameRestartCopyingView), and the
view's own target took their region with a blit. When the view will take a target of its own size
(RB_GLES3_ScaledSceneWanted), it begins at the first of them instead: they draw into it (their viewport is all of it:
their captures restart, no copies) and the view goes on in it (RB_GLES3_BeginSceneTarget: no clear, no blit). Only when
nothing but such subviews comes between (a 2D view, a capture, another command: the frame as before).
====================
*/
static bool RB_GLES3_SameViewport( const viewDef_t *a, const viewDef_t *b ) {
	return a->viewport.x1 == b->viewport.x1 && a->viewport.y1 == b->viewport.y1 && a->viewport.x2 == b->viewport.x2
		&& a->viewport.y2 == b->viewport.y2;
}

void RB_GLES3_BeginScaledSubviewScene( void ) {
	const viewDef_t *view = backEnd.viewDef;
	if ( !r_gles3ScaledViewTarget.GetBool() || gles3SceneActive || view == NULL || view->viewEntitys == NULL
			|| !view->isSubview || !view->sceneResolutionScaled || backEnd.renderTexture != NULL || !gles3Frame.active
			|| gles3NumCaptures > 0 || gles3FrameSubviews ) {
		return;
	}
	const drawSurfsCommand_t *mainCmd = NULL;
	int scanned = 0;
	for ( const emptyCommand_t *cmd = gles3ViewNextCommand; cmd != NULL && ++scanned <= 64; cmd = reinterpret_cast<const emptyCommand_t *>( cmd->next ) ) {
		if ( cmd->commandId == RC_DRAW_VIEW ) {
			const viewDef_t *next = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
			if ( next == NULL || next->viewEntitys == NULL || !RB_GLES3_SameViewport( next, view ) ) {
				return;
			}
			if ( next->isSubview || next->superView != NULL ) {
				continue;	// another subview of the same view
			}
			mainCmd = reinterpret_cast<const drawSurfsCommand_t *>( cmd );
			break;
		}
		if ( cmd->commandId != RC_NOP && cmd->commandId != RC_UPLOAD_IMAGE_REGION ) {
			return;
		}
	}
	if ( mainCmd == NULL ) {
		return;
	}
	const viewDef_t *main = mainCmd->viewDef;
	// (RB_GLES3_IsMainSceneView's: the world's main view)
	if ( ( main->renderFlags & RF_PORTAL_SKY ) != 0 || main->subviewSurface != NULL || main->renderView.viewID < 0
			|| main->isXraySubview || ( main->renderWorld != NULL && main->renderWorld->mapName.Length() == 0 )
			|| RB_GLES3_SMAAWanted( main )
			|| !RB_GLES3_ScaledSceneWanted( main, reinterpret_cast<const emptyCommand_t *>( mainCmd->next ), false ) ) {
		return;
	}
	if ( RB_GLES3_StartSceneTarget( main, false, false, true, false ) ) {
		gles3SceneEarly = true;
	}
}

// a scene target begun at subviews that no view took (the list went otherwise than looked ahead): ended as the scaled
// view's would be, its picture upscaled into the frame
static void RB_GLES3_EndScaledScene( void );
static void RB_GLES3_EndEarlyScene( void ) {
	if ( gles3SceneActive && gles3SceneEarly ) {
		gles3SceneEarly = false;
		gles3SceneScaled = true;
		RB_GLES3_EndScaledScene();
	}
}

// gles3_Post.cpp's RB_GLES3_SceneTargetWanted: a scaled main view alone takes a scene target too
bool RB_GLES3_ScaledSceneTargetWanted( const viewDef_t *view ) {
	if ( gles3SceneActive && gles3SceneEarly ) {
		return true;	// begun at its subviews (RB_GLES3_BeginScaledSubviewScene)
	}
	return RB_GLES3_ScaledSceneWanted( view, gles3ViewNextCommand, gles3FrameSubviews );
}

static void RB_GLES3_EndScaledScene( void ) {
	const viewDef_t *view = backEnd.viewDef;
	gles3SceneScaled = false;
	int outX = 0, outY = 0, outWidth = glConfig.vidWidth, outHeight = glConfig.vidHeight;
	if ( RB_GLES3_ViewScaled( view ) ) {
		RB_GLES3_ViewOutputRect( view, outX, outY, outWidth, outHeight );
	}	// (else a target begun at subviews that no view took: the display)
	const int sceneWidth = gles3Frame.width;
	const int sceneHeight = gles3Frame.height;
	// the scene's pass ends: its colour stored for the upscale, its depth and samples given up
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	( void )RB_GLES3_FrameReadFramebuffer( 0, 0, sceneWidth, sceneHeight );
	RB_GLES3_DiscardFrameSamples( true );
	const GLuint sceneColor = gles3Frame.colorTexture;
	// back into the frame, which the upscale covers: into the window, or its pass begins with its clear
	R_GLES3_SwapSurfaces();
	gles3SceneActive = false;
	R_SetDefaultFramebufferStandIn( gles3Frame.fbo );
	idRenderTexture::BindNull();
	const bool wholeFrame = outX == 0 && outY == 0 && outWidth >= glConfig.vidWidth && outHeight >= glConfig.vidHeight;
	if ( wholeFrame && RB_GLES3_FrameCanMoveToWindow() ) {
		RB_GLES3_MoveFrameToWindow( false );
	} else {
		if ( wholeFrame && outWidth >= gles3Frame.width && outHeight >= gles3Frame.height ) {
			gles3Frame.clearPending = true;
			R_GLES3_NotePendingClear();
		}
		RB_GLES3_ClearPendingSurface();
	}
	// RB_GLES3_ResolveSceneResolutionScale's upscale from a texture of the scene's own (as its copy of the corner)
	const int scaleMode = r_resolutionScaleMode.GetInteger();
	const bool nearest = scaleMode == 3;	// (RB_RESOLUTION_SCALE_MODE_NEAREST)
	const bool sharpen = scaleMode == 2;	// (RB_RESOLUTION_SCALE_MODE_SHARPEN)
	static const float region[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
	gles3Program_t *program = sharpen ? R_GLES3_Program( GLES3_PROG_POST_RESOLUTION_SCALE, 0 ) : NULL;
	if ( program != NULL ) {
		R_GLES3_SetParm( RP_POST_0, 1.0f / sceneWidth, 1.0f / sceneHeight, 1.0f / sceneWidth, 1.0f / sceneHeight );
		R_GLES3_SetParm( RP_POST_1, idMath::ClampFloat( 0.0f, 1.5f, r_resolutionScaleSharpness.GetFloat() ), 0.0f, 0.0f, 0.0f );
		R_GLES3_SetParm( RP_POST_2, region );
		R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	} else {
		program = R_GLES3_Program( GLES3_PROG_BLIT, 0 );
		R_GLES3_SetParm( RP_TEXMATRIX_S, region );
	}
	if ( program != NULL ) {
		glDisable( GL_SCISSOR_TEST );
		glViewport( outX, outY, outWidth, outHeight );
		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
		GL_Cull( CT_TWO_SIDED );
		glDisable( GL_STENCIL_TEST );
		GL_SelectTexture( 0 );
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, sceneColor );
		if ( nearest ) {
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		}
		R_GLES3_UseProgram( program );
		RB_GLES3_DrawFullscreenTriangle();
		if ( nearest ) {
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		}
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
		glEnable( GL_STENCIL_TEST );
		GL_Cull( CT_FRONT_SIDED );
	}
	glScissor( outX, outY, outWidth, outHeight );
	glEnable( GL_SCISSOR_TEST );
	RB_GLES3_InvalidateGeometryState();
	backEnd.glState.forceGlState = true;
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: a scaled view draws into a target of its own size (%dx%d), upscaled at its end\n", sceneWidth, sceneHeight );
	}
}

/*
====================
RB_GLES3_EndFrameTail

Screen space reflections and GI without temporal AA (RB_GLES3_TemporalWanted's screenSpace alone): the temporal tail drew
the main view into a scene target of its own (after the subviews' region was drawn into it from the frame), resolved
it into a target of the window's size and presented that into the frame with no sharpening - a copy. Two passes, a
target and a copy of the window a frame only to read the scene's colour and depth. Here the view draws into the frame
(RB_GLES3_BeginSceneTarget: gles3FrameTail), and at its end the frame's pass ends as the scene target's did, its colour
and depth stored; the frame goes on in the window (RB_GLES3_MoveFrameToWindow) or in a fresh colour and depth of the
pool, cleared as the frame was after a scene target, and the spatial resolve draws there, reading the stored colour and
depth in place. The same pixels: the resolve's output is the present's input texel for texel (an RGBA8 target of the
window's size, sampled at its texel centres, no sharpening, no jitter).
====================
*/
static bool RB_GLES3_FrameTailWanted( const viewDef_t *view ) {
	return r_gles3ScreenSpaceInFrame.GetBool() && view != NULL && !view->temporalJitterEnabled && !RB_GLES3_ViewScaled( view )
		&& gles3Frame.active && ( gles3Frame.depthIsTexture || R_GLES3_FrameDepthBlitted() )
		&& !gles3FrameSingle && gles3Frame.mode != GLES3_MSAA_RENDERBUFFERS
		&& gles3Frame.colorFormat == GL_RGBA8 && gles3Frame.width == glConfig.vidWidth && gles3Frame.height == glConfig.vidHeight
		&& gles3Frame.colorTexture != 0 && gles3Frame.depthStencil != 0 && gles3Frame.generation == tr.glContextGeneration
		&& backEnd.renderTexture == NULL && RB_TileOffsetX() == 0 && RB_TileOffsetY() == 0
		&& R_GLES3_Program( GLES3_PROG_POST_TEMPORAL, 0 ) != NULL;
}

// the frame goes on in a fresh colour and depth of the pool, cleared at its pass' start (nothing loaded); the old ones,
// stored, for the draw that reads them, then the pool
static bool RB_GLES3_FrameFreshCleared( GLuint &replaced, GLuint &replacedDepth ) {
	replaced = replacedDepth = 0;
	if ( !R_GLES3_FrameRestartable( false ) ) {
		return false;
	}
	RB_GLES3_ClearPendingSurface();
	const gles3TargetDesc_t colorDesc = { false, gles3Frame.width, gles3Frame.height, gles3Frame.colorFormat, 0, false, true,
		R_GLES3_FrameTileSamples() };
	const GLuint freshColor = R_GLES3_AcquireTarget( colorDesc, "frame colour" );
	const GLuint freshDepth = freshColor != 0 ? R_GLES3_AcquirePassDepth( "frame depth stencil" ) : 0;
	if ( freshDepth == 0 ) {
		R_GLES3_ReleaseTarget( freshColor, false );
		return false;
	}
	// the pass ends: its colour and depth stay stored for the resolve, its stencil goes
	const GLuint oldDepth = R_GLES3_EndPassDepth( freshDepth );
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum stencil[1] = { GL_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, stencil );
	const GLuint oldColor = gles3Frame.colorTexture;
	gles3Frame.colorTexture = freshColor;
	if ( !R_GLES3_AttachFrame() ) {
		gles3Frame.colorTexture = oldColor;
		R_GLES3_RevertPassDepth( oldDepth );
		( void )R_GLES3_AttachFrame();
		R_GLES3_ReleaseTarget( freshColor, false );
		R_GLES3_ReleaseTarget( freshDepth, false );
		RB_GLES3_RebindDrawTarget();
		return false;
	}
	// as the frame after a scene target: its clear starts the pass
	gles3Frame.clearPending = true;
	R_GLES3_NotePendingClear();
	RB_GLES3_ClearPendingSurface();
	replaced = oldColor;
	replacedDepth = oldDepth;
	return true;
}

void RB_GLES3_EndFrameTail( void ) {
	if ( !gles3FrameTail ) {
		return;
	}
	gles3FrameTail = false;
	const viewDef_t *view = backEnd.viewDef;
	if ( view == NULL || !gles3Frame.active || gles3SceneActive ) {
		return;
	}
	int x, y, width, height;
	RB_GLES3_ViewOutputRect( view, x, y, width, height );
	RB_GLES3_ClearPendingSurface();
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	( void )RB_GLES3_FrameReadFramebuffer( x, y, width, height );
	const GLuint sceneColor = gles3Frame.colorTexture;
	GLuint sceneDepth = R_GLES3_FrameDepthStored();
	const float frameWidth = static_cast<float>( gles3Frame.width );
	const float frameHeight = static_cast<float>( gles3Frame.height );
	const float sceneTransform[4] = { width / frameWidth, height / frameHeight, x / frameWidth, y / frameHeight };
	const bool wholeFrame = x == 0 && y == 0 && width == gles3Frame.width && height == gles3Frame.height;
	GLuint replaced = 0, replacedDepth = 0;
	bool inPlace = false;
	const bool blitted = R_GLES3_FrameDepthBlitted();	// (the depth taken as the pass ends: R_GLES3_EndPassDepth)
	if ( ( sceneDepth != 0 || blitted ) && wholeFrame ) {
		if ( RB_GLES3_FrameCanMoveToWindow() ) {
			if ( blitted ) {
				const GLuint passDepth = R_GLES3_AcquirePassDepth( "frame depth stencil" );
				sceneDepth = replacedDepth = passDepth != 0 ? R_GLES3_EndPassDepth( passDepth ) : 0;
			}
			if ( sceneDepth != 0 ) {
				RB_GLES3_MoveFrameToWindow( !blitted );
				inPlace = true;
			}
		} else {
			inPlace = RB_GLES3_FrameFreshCleared( replaced, replacedDepth );
			if ( blitted ) {
				sceneDepth = replacedDepth;
			}
		}
	}
	if ( !inPlace ) {
		// (no fresh target or the depth not in a texture: the tail's own resolve target and present, the frame resumed)
		gles3TemporalImage_t image;
		if ( RB_GLES3_TemporalResolve( sceneColor, sceneTransform, x, y, width, height, width, height, image ) ) {
			RB_GLES3_RebindDrawTarget();
			glViewport( x, y, width, height );
			glScissor( x, y, width, height );
			glEnable( GL_SCISSOR_TEST );
			GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
			GL_Cull( CT_TWO_SIDED );
			glDisable( GL_STENCIL_TEST );
			RB_GLES3_TemporalPresent( image );
			glEnable( GL_STENCIL_TEST );
			GL_Cull( CT_FRONT_SIDED );
		}
		RB_GLES3_TemporalRelease();
	} else {
		RB_GLES3_PostReadDepthFrom( sceneDepth );
		backEnd.currentDepthCopied = true;
		glViewport( x, y, width, height );
		glScissor( x, y, width, height );
		glEnable( GL_SCISSOR_TEST );
		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
		GL_Cull( CT_TWO_SIDED );
		glDisable( GL_STENCIL_TEST );
		RB_GLES3_TemporalResolveInto( sceneColor, sceneTransform, width, height );
		glEnable( GL_STENCIL_TEST );
		GL_Cull( CT_FRONT_SIDED );
		RB_GLES3_PostReadDepthFrom( 0 );
		R_GLES3_ReleaseTarget( replaced, false );
		R_GLES3_ReleaseTarget( replacedDepth, false );
		static bool logged = false;
		if ( !logged ) {
			logged = true;
			common->Printf( "GLES3: screen space reflections / GI without temporal AA resolve in the frame (no scene target, no present)\n" );
		}
	}
	RB_GLES3_InvalidateGeometryState();
	backEnd.glState.forceGlState = true;
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
}

/*
====================
RB_GLES3_FrameFreshColorDepth

The post chain's last effect writes every pixel of the surface's colour, and what follows it tests the depth (the world's
cel outline, the post process stages, the glow): RB_GLES3_FrameFreshColor gave the surface a fresh colour and kept its
depth, which the pass then loaded back into the tiles. Here the depth is fresh too: the pass begins with one draw that
writes the old depth into it (the colour masked: the effect writes it), its stencil cleared (nothing after the chain
tests it). 'replaced' and 'replacedDepth' hold the old textures (the chain reads them, the colour and the depth in place)
for the pool after the effect's draw. False: RB_GLES3_FrameFreshColor's way.
====================
*/
bool RB_GLES3_FrameFreshColorDepth( GLuint &replaced, GLuint &replacedDepth, bool scaledView ) {
	replaced = replacedDepth = 0;
	// (a scaled view in its corner: RB_GLES3_ScaledViewOwnsFrame said the frame outside it is read by nothing)
	if ( !R_GLES3_FrameRestartable( !scaledView ) ) {
		return false;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_BLIT, GLES3_VAR_PROGRAM_D );
	if ( program == NULL ) {
		return false;
	}
	RB_GLES3_ClearPendingSurface();
	const gles3TargetDesc_t colorDesc = { false, gles3Frame.width, gles3Frame.height, gles3Frame.colorFormat, 0, false, true,
		R_GLES3_FrameTileSamples() };
	const GLuint freshColor = R_GLES3_AcquireTarget( colorDesc, gles3SceneActive ? "scene colour" : "frame colour" );
	const GLuint freshDepth = freshColor != 0
		? R_GLES3_AcquirePassDepth( gles3SceneActive ? "scene depth stencil" : "frame depth stencil" ) : 0;
	if ( freshDepth == 0 ) {
		R_GLES3_ReleaseTarget( freshColor, false );
		return false;
	}
	// the pass ends: its colour (the chain's input) and depth stay stored, its stencil goes
	const GLuint oldDepth = R_GLES3_EndPassDepth( freshDepth );
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum stencil[1] = { GL_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, stencil );
	const GLuint oldColor = gles3Frame.colorTexture;
	gles3Frame.colorTexture = freshColor;
	if ( !R_GLES3_AttachFrame() ) {
		gles3Frame.colorTexture = oldColor;
		R_GLES3_RevertPassDepth( oldDepth );
		( void )R_GLES3_AttachFrame();
		R_GLES3_ReleaseTarget( freshColor, false );
		R_GLES3_ReleaseTarget( freshDepth, false );
		RB_GLES3_RebindDrawTarget();
		return false;
	}
	// nothing loaded: the old depth drawn in, texel for texel (the colour masked, written by the effect next)
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum all[3] = { GL_COLOR_ATTACHMENT0, GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 3, all );
	glDisable( GL_SCISSOR_TEST );
	glViewport( 0, 0, gles3Frame.width, gles3Frame.height );
	glStencilMask( 0xff );
	glClearStencil( R_GLES3_StencilClearValue() );
	glClear( GL_STENCIL_BUFFER_BIT );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_COLORMASK | GLS_ALPHAMASK );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	GL_SelectTexture( 1 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, oldDepth );
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, oldColor );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	GL_SelectTexture( 1 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
	glEnable( GL_STENCIL_TEST );
	glEnable( GL_SCISSOR_TEST );
	GL_Cull( CT_FRONT_SIDED );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	RB_GLES3_InvalidateGeometryState();
	backEnd.glState.forceGlState = true;
	RB_GLES3_RebindDrawTarget();
	replaced = oldColor;
	replacedDepth = oldDepth;
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: the post chain's last effect goes on in a fresh colour and depth (the depth drawn in, nothing loaded)\n" );
	}
	return true;
}

/*
====================
RB_GLES3_FrameRestartForCapture

_currentRender and _currentDepth of the view, as the frame's pass stored them at this point (RB_GLES3_FrameRestart);
the images of the copy are made (once, of the view's size and format) so what their size and format tell the programs
holds, but nothing is copied into them. False: the caller copies.
====================
*/
bool RB_GLES3_FrameRestartForCapture( void ) {
	if ( !gles3Frame.active || backEnd.viewDef == NULL ) {
		return false;
	}
	idImage *render = globalImages->currentRenderImage;
	idImage *depth = globalImages->currentDepthImage;
	if ( render == NULL || depth == NULL ) {
		return false;
	}
	if ( !gles3RestartUnused || gles3RestartColor == 0 ) {
		if ( gles3Frame.colorFormat != GL_RGBA8 ) {
			return false;	// (the copy converts an HDR frame into the RGBA8 image)
		}
		// the images of the copy: of the frame's size where the restart's textures stand for them, of the view's where its
		// region is copied into them (a view in a corner of the frame)
		// (a subview's scissor short of the frame: its viewport's copy would be the whole frame, the old textures are it)
		const bool cover = R_GLES3_ViewportCoversFrame( backEnd.viewDef );
		const int width = cover ? gles3Frame.width : backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
		const int height = cover ? gles3Frame.height : backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
		const idImageOpts &opts = render->GetOpts();
		if ( !render->IsLoaded() || opts.format != FMT_RGBA8 || opts.numLevels != 1 || opts.width != width || opts.height != height ) {
			render->RespecifyColorCopyTarget( width, height );
			if ( !render->IsLoaded() || render->GetOpts().width != width || render->GetOpts().height != height ) {
				return false;
			}
		}
		if ( !R_GLES3_EnsureDepthImage( depth, width, height ) ) {
			return false;
		}
		if ( cover ? !RB_GLES3_FrameRestartToWindow() && !RB_GLES3_FrameRestart( 0 ) : !RB_GLES3_FrameRestartCopyingView( render, depth ) ) {
			return false;
		}
	}
	if ( gles3RestartAliased ) {
		gles3RestartRenderImage = render;
		gles3RestartDepthImage = depth;
	}
	return true;
}

/*
====================
RB_GLES3_FrameRestartFrom

RB_GLES3_PostEndChain: the chain's last effect drew _currentRender (texture), the view goes on over it with its post
process stages. That surface started from it with a fresh colour but its depth loaded back in; here it restarts like a
capture (RB_GLES3_FrameRestart), its colour from that texture, its depth from what the pass stored. False: the caller's
fresh colour and the depth loaded.
====================
*/
bool RB_GLES3_FrameRestartFrom( GLuint texture ) {
	idImage *depth = globalImages->currentDepthImage;
	if ( texture == 0 || depth == NULL || !gles3Frame.active || !R_GLES3_EnsureDepthImage( depth, gles3Frame.width, gles3Frame.height )
			|| !RB_GLES3_FrameRestart( texture ) ) {
		return false;
	}
	// _currentRender reads its own image's texture, _currentDepth what the pass stored
	gles3RestartRenderImage = NULL;
	gles3RestartDepthImage = depth;
	return true;
}

void RB_GLES3_FrameSamplesEndAtCapture( void ) {
	const viewDef_t *view = backEnd.viewDef;
	if ( gles3FrameSingle || !r_gles3SamplesToCapture.GetBool() || !gles3Frame.active || gles3Frame.mode != GLES3_MSAA_ON_TILE
			|| !RB_GLES3_MsaaResumeEmulated()
			|| gles3Frame.samples <= 1 || gles3Frame.depthTexture || gles3Frame.depthStencil == 0 || gles3Frame.colorTexture == 0
			|| gles3SceneActive || gles3NumCaptures > 0 || backEnd.renderTexture != NULL
			|| gles3Frame.generation != tr.glContextGeneration || view == NULL || view->viewEntitys == NULL
			|| view->isSubview || view->superView != NULL || view->subviewSurface != NULL
			|| ( view->renderFlags & RF_PORTAL_SKY ) != 0 || !RB_GLES3_ViewCoversFrame( view )
			|| RB_TileOffsetX() != 0 || RB_TileOffsetY() != 0 ) {
		return;
	}
	const gles3TargetDesc_t desc = { true, gles3Frame.width, gles3Frame.height, GL_DEPTH24_STENCIL8, 0, false, false };
	const GLuint depth = R_GLES3_AcquireTarget( desc, "frame depth stencil after its capture" );
	if ( depth == 0 ) {
		return;
	}
	RB_GLES3_ClearPendingSurface();
	// the depth out of the samples (the capture ended their pass)
	const GLuint copyFbo = R_GLES3_CopyFramebuffer();
	glDisable( GL_SCISSOR_TEST );
	R_GLStateCache().BindFramebuffer( GL_READ_FRAMEBUFFER, gles3Frame.fbo );
	R_GLStateCache().BindFramebuffer( GL_DRAW_FRAMEBUFFER, copyFbo );
	glFramebufferRenderbuffer( GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth );
	glBlitFramebuffer( 0, 0, gles3Frame.width, gles3Frame.height, 0, 0, gles3Frame.width, gles3Frame.height,
		GL_DEPTH_BUFFER_BIT, GL_NEAREST );
	glFramebufferRenderbuffer( GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0 );
	R_CountMSAAResolve( true );
	// the frame's resolved colour over that depth; the stencil's clear starts the pass
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gles3Frame.colorTexture, 0 );
	glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth );
	glStencilMask( 0xff );
	glClearStencil( R_GLES3_StencilClearValue() );
	glClear( GL_STENCIL_BUFFER_BIT );
	glEnable( GL_SCISSOR_TEST );
	gles3FrameSingle = true;
	gles3FrameSingleSamples = gles3Frame.samples;
	gles3FrameSingleDepth = depth;
	gles3Frame.samples = 0;
	RB_GLES3_RebindDrawTarget();
	backEnd.glState.forceGlState = true;
	static bool logged = false;
	if ( !logged ) {
		logged = true;
		common->Printf( "GLES3: the frame's samples end at the main view's first capture (r_gles3SamplesToCapture)\n" );
	}
}

static void RB_GLES3_RestoreFrameSamples( void ) {
	if ( !gles3FrameSingle ) {
		return;
	}
	gles3FrameSingle = false;
	gles3Frame.samples = gles3FrameSingleSamples;
	if ( gles3Frame.fbo != 0 && gles3Frame.generation == tr.glContextGeneration ) {
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
		glFramebufferTexture2DMultisampleEXT( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gles3Frame.colorTexture,
			0, gles3Frame.samples );
		R_GLES3_AttachFrameDepth();
		R_GLES3_ReleaseTarget( gles3FrameSingleDepth, true );
	}
	gles3FrameSingleDepth = 0;
}

/*
===============================================================================

	The interface's backdrop

	The retained interface captures the window ("_retainedBackdrop") right
	before the passes that read it: the soft focus under a menu, the signal
	fault, the death and the wake optics. A copy of the screen for it was a
	store of the frame, a copy of all of it and the frame read back in. The
	frame's colour is a texture: the passes into other targets read it as it
	is, and the one pass that writes the whole window gets a fresh attachment
	(RB_GLES3_BeginFrameOverwrite), the texture it reads going back to the pool
	after its draw. The multisampled renderbuffers' path reads its resolved
	colour, which the frame does not draw into.

===============================================================================
*/

static bool RB_GLES3_TakeBackdrop( const copyRenderCommand_t *cmd ) {
	RB_GLES3_DropBackdrop();
	if ( cmd->copyDepth || cmd->cubeFace != 0 || !gles3Frame.active || gles3SceneActive || gles3NumCaptures > 0 || backEnd.renderTexture != NULL
			|| cmd->x != 0 || cmd->y != 0 || cmd->imageWidth != gles3Frame.width || cmd->imageHeight != gles3Frame.height
			|| gles3Frame.colorFormat != GL_RGBA8 || idStr::Icmp( cmd->image->GetName(), "_retainedBackdrop" ) != 0 ) {
		return false;
	}
	// the frame's pass ends here: its depth goes unless something reads it on
	if ( !R_GLES3_SurfaceDepthReadAhead( reinterpret_cast<const emptyCommand_t *>( cmd->next ), false ) ) {
		R_GLES3_InvalidateSurfaceDepth();
	}
	( void )RB_GLES3_FrameReadFramebuffer( 0, 0, gles3Frame.width, gles3Frame.height );
	gles3BackdropImage = cmd->image;
	gles3BackdropTexture = gles3Frame.colorTexture;
	RB_GLES3_RebindDrawTarget();
	return true;
}

// the texture that holds the captured window while the image has no copy of it, else 0
GLuint RB_GLES3_BackdropTexture( const idImage *image ) {
	return image != NULL && image == gles3BackdropImage && gles3Frame.active ? gles3BackdropTexture : 0;
}

// a pass draws a part of the frame and reads the capture: while the capture is the frame's colour itself (the texture
// drawn into), it is copied into the image after all; a capture held apart (gles3BackdropHeld) is read where it is
void RB_GLES3_CopyBackdrop( void ) {
	if ( gles3BackdropImage != NULL && gles3BackdropTexture != gles3Frame.colorTexture ) {
		return;
	}
	idImage *image = const_cast<idImage *>( gles3BackdropImage );
	RB_GLES3_DropBackdrop();
	if ( image != NULL && gles3Frame.active ) {
		( void )RB_GLES3_CopyFrameToImage( image, 0, 0, gles3Frame.width, gles3Frame.height, 0 );
	}
}

// the surface's draw writes every pixel of the frame: the view over all of it and the surface's scissor over all of
// the view (a pass over a fresh colour attachment leaves whatever the pool's texture held where it does not draw)
bool RB_GLES3_SurfaceCoversFrame( const drawSurf_t *surf ) {
	const viewDef_t *view = backEnd.viewDef;
	if ( surf == NULL || !R_GLES3_ViewportCoversFrame( view ) ) {
		return false;
	}
	const int width = view->viewport.x2 - view->viewport.x1 + 1;
	const int height = view->viewport.y2 - view->viewport.y1 + 1;
	const idScreenRect &scissor = surf->scissorRect;
	return scissor.x1 <= 0 && scissor.y1 <= 0 && scissor.x2 >= width - 1 && scissor.y2 >= height - 1;
}

/*
====================
RB_GLES3_BeginFrameOverwrite / RB_GLES3_EndFrameOverwrite

Around a draw that writes every pixel of the frame: what the frame holds is not loaded. With readsBackdrop the draw reads
the frame as it was: its texture leaves the frame (RB_GLES3_BackdropTexture keeps naming it) and a fresh one of the pool
takes its place; End gives it back to the pool.
====================
*/
GLuint RB_GLES3_BeginFrameOverwrite( bool readsBackdrop ) {
	if ( !gles3Frame.active || gles3SceneActive || gles3NumCaptures > 0 || backEnd.renderTexture != NULL ) {
		return 0;
	}
	GLuint replaced = 0;
	if ( readsBackdrop && gles3Frame.mode != GLES3_MSAA_RENDERBUFFERS ) {
		const gles3TargetDesc_t desc = { false, gles3Frame.width, gles3Frame.height, gles3Frame.colorFormat, 0, false, true,
			R_GLES3_FrameTileSamples() };
		const GLuint fresh = R_GLES3_AcquireTarget( desc, "frame colour" );
		if ( fresh == 0 ) {
			RB_GLES3_CopyBackdrop();
			return 0;
		}
		replaced = gles3Frame.colorTexture;
		gles3Frame.colorTexture = fresh;
		if ( !R_GLES3_AttachFrame() ) {
			gles3Frame.colorTexture = replaced;
			( void )R_GLES3_AttachFrame();
			R_GLES3_ReleaseTarget( fresh, false );
			RB_GLES3_CopyBackdrop();
			return 0;
		}
	}
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum color[1] = { GL_COLOR_ATTACHMENT0 };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, color );
	RB_GLES3_RebindDrawTarget();
	return replaced;
}

void RB_GLES3_EndFrameOverwrite( GLuint replaced ) {
	// the frame no longer holds what was captured, the texture the pass read still does: the backdrop's later reads
	// in this frame read it (they read the image's own texture before: the last copy into it, a frame of whatever level
	// had it, a menu's backdrop of the first chapter showing up in the second)
	if ( replaced != 0 && gles3BackdropImage != NULL && gles3BackdropTexture == replaced ) {
		if ( gles3BackdropHeld != 0 && gles3BackdropHeld != replaced ) {
			R_GLES3_ReleaseTarget( gles3BackdropHeld, false );
		}
		gles3BackdropHeld = replaced;
		return;
	}
	RB_GLES3_DropBackdrop();
	R_GLES3_ReleaseTarget( replaced, false );
}

/*
====================
R_GLES3_ImageReadAhead

Whether a material of the views after cmd reads the image before the frame ends or a new copy into it is made. The
game's _scratch of the whole frame under a view overlay (hhPlayerView::DrawViewOverlays' requiresScratch: the Land of
the Ancients transitions, the Sphere's voice, the scan burn) is read by none of PREY's overlays: they read
_currentRender, which the frame's colour serves as it is. The copy for nothing ended the frame's pass and the overlay
read the frame back in, every frame of those scenes.
====================
*/
static idCVar r_gles3ScratchReadAhead( "r_gles3ScratchReadAhead", "1", CVAR_RENDERER | CVAR_BOOL,
	"the game's capture of the whole frame into _scratch is not copied when no material reads _scratch before the frame "
	"ends (the view overlays read _currentRender): no copy, the frame's pass goes on; 0: always copied" );

static bool R_GLES3_StageReadsImage( const shaderStage_t *stage, const idImage *image ) {
	if ( stage->texture.image == image ) {
		return true;
	}
	const newShaderStage_t *program = stage->newStage;
	if ( program != NULL ) {
		for ( int i = 0; i < program->numFragmentProgramImages; i++ ) {
			if ( program->fragmentProgramImages[i] == image ) {
				return true;
			}
		}
		for ( int i = 0; i < program->numShaderTextures; i++ ) {
			if ( program->shaderTextureImages[i] == image ) {
				return true;
			}
		}
	}
	return false;
}

static bool R_GLES3_MaterialReadsImage( const idMaterial *material, const idImage *image ) {
	if ( material == NULL ) {
		return false;
	}
	for ( int i = 0; i < material->GetNumStages(); i++ ) {
		if ( R_GLES3_StageReadsImage( material->GetStage( i ), image ) ) {
			return true;
		}
	}
	return false;
}

static bool R_GLES3_ImageReadAhead( const emptyCommand_t *cmd, const idImage *image ) {
	int scanned = 0;
	for ( ; cmd != NULL; cmd = R_GLES3_NextCommand( cmd ) ) {
		if ( ++scanned > 4096 ) {
			return true;
		}
		switch ( cmd->commandId ) {
			case RC_DRAW_VIEW: {
				const viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
				if ( view == NULL ) {
					break;
				}
				for ( int i = 0; i < view->numDrawSurfs; i++ ) {
					if ( view->drawSurfs[i] != NULL && R_GLES3_MaterialReadsImage( view->drawSurfs[i]->material, image ) ) {
						return true;
					}
				}
				for ( const viewLight_t *vLight = view->viewLights; vLight != NULL; vLight = vLight->next ) {
					if ( R_GLES3_MaterialReadsImage( vLight->lightShader, image ) ) {
						return true;
					}
				}
				break;
			}
			case RC_COPY_RENDER:
				if ( reinterpret_cast<const copyRenderCommand_t *>( cmd )->image == image ) {
					return false;		// copied anew before any read
				}
				break;
			case RC_DRAW_SPECIAL_EFFECTS:
				return true;			// (its images are not the materials')
			case RC_SWAP_BUFFERS:
				return false;
			default:
				break;
		}
	}
	return true;	// the list ended before the frame (it can go on in the next one): kept
}

/*
====================
RB_GLES3_CopyRender

RC_COPY_RENDER (tr_backend.cpp): the subview captures, remote cameras,
mirrors, PREY's portals and the game's _scratch.
====================
*/
void RB_GLES3_CopyRender( const copyRenderCommand_t *cmd ) {
	if ( cmd->image == NULL ) {
		return;
	}
	// the game's _scratch of the whole frame that nothing reads this frame (R_GLES3_ImageReadAhead)
	if ( r_gles3ScratchReadAhead.GetBool() && !cmd->copyDepth && cmd->cubeFace == 0 && gles3Frame.active
			&& backEnd.renderTexture == NULL && gles3NumCaptures == 0 && cmd->x == 0 && cmd->y == 0
			&& cmd->imageWidth == gles3Frame.width && cmd->imageHeight == gles3Frame.height
			&& idStr::Icmp( cmd->image->GetName(), "_scratch" ) == 0
			&& !R_GLES3_ImageReadAhead( reinterpret_cast<const emptyCommand_t *>( cmd->next ), cmd->image ) ) {
		return;
	}
	if ( gles3Frame.active && backEnd.renderTexture == NULL ) {
		RB_GLES3_ClearPendingSurface();		// (the images' own copies read the bound frame)
	}
	if ( RB_GLES3_TakeBackdrop( cmd ) ) {
		return;
	}
	if ( cmd->copyDepth ) {
		if ( !RB_GLES3_CopyFrameDepthToImage( cmd->image, cmd->x, cmd->y, cmd->imageWidth, cmd->imageHeight ) ) {
			cmd->image->CopyDepthbuffer( cmd->x, cmd->y, cmd->imageWidth, cmd->imageHeight, cmd->cubeFace );
			R_GLStateCache().InvalidateAll( "GLES3 depth copy" );
			RB_GLES3_RebindDrawTarget();
		}
		return;
	}
	if ( RB_GLES3_CopyFrameToImage( cmd->image, cmd->x, cmd->y, cmd->imageWidth, cmd->imageHeight, cmd->cubeFace )
			&& cmd->image->GetOpts().textureType == TT_2D
			&& ( cmd->image->GetRepeat() == TR_REPEAT || cmd->image->GetRepeat() == TR_MIRRORED_REPEAT ) ) {
		// the capture keeps the wrap its material declared (a mirror's screen texgen runs past 0..1)
		const GLint wrap = cmd->image->GetRepeat() == TR_MIRRORED_REPEAT ? GL_MIRRORED_REPEAT : GL_REPEAT;
		GL_SelectTexture( 0 );
		cmd->image->Bind();
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap );
	}
}

/*
===============================================================================

	r_screenFraction: the scene drawn in a corner of its view is put back over
	the view: the corner copied out of the frame and drawn scaled (a blit
	cannot write into a multisampled frame)

===============================================================================
*/

static const int RB_RESOLUTION_SCALE_MODE_SHARPEN = 2;
static const int RB_RESOLUTION_SCALE_MODE_NEAREST = 3;
static GLuint gles3ScaleTexture = 0;	// held for the pass alone: the pool hands it out again next frame

void RB_GLES3_ResolveSceneResolutionScale( void ) {
	if ( backEnd.viewDef == NULL || backEnd.viewDef->viewEntitys == NULL || backEnd.viewDef->isSubview
			|| !backEnd.viewDef->sceneResolutionScaled || ( backEnd.viewDef->renderFlags & RF_PORTAL_SKY ) != 0 ) {
		return;
	}
	if ( !gles3Frame.active || backEnd.renderTexture != NULL ) {
		// the crop is resolved by nothing else: it stops for the frames to come
		tr.resolutionScaleSuppressed = true;
		return;
	}
	if ( RB_GLES3_SceneTemporalActive() ) {
		return;	// the temporal tail's resolve upscales it at the scene target's end
	}
	if ( gles3SceneActive && gles3SceneScaled ) {
		return;	// drawn into a target of its own size: its end upscales it (RB_GLES3_EndScaledScene)
	}
	const viewDef_t *view = backEnd.viewDef;
	// the source: the corner the view drew into, its own viewport (the crop was pushed before the viewport was made);
	// the destination: the display (RB_GLES3_ViewOutputRect). Comparing the crop with the view's viewport found them
	// equal every time, and the scene stayed in its corner.
	const int viewX = RB_TileOffsetX() + view->viewport.x1;
	const int viewY = RB_TileOffsetY() + view->viewport.y1;
	const int sourceWidth = view->viewport.x2 - view->viewport.x1 + 1;
	const int sourceHeight = view->viewport.y2 - view->viewport.y1 + 1;
	int outX, outY, viewWidth, viewHeight;
	RB_GLES3_ViewOutputRect( view, outX, outY, viewWidth, viewHeight );
	if ( sourceWidth <= 0 || sourceHeight <= 0 || ( sourceWidth == viewWidth && sourceHeight == viewHeight ) ) {
		return;
	}
	// the frame's own colour read in its corner, the display all of the window or of a fresh colour of the frame: nothing
	// copied, nothing loaded. (Nearest needs a texture with that filter: the copy)
	const bool nearest = r_resolutionScaleMode.GetInteger() == RB_RESOLUTION_SCALE_MODE_NEAREST;
	int frameWidth = 0;
	int frameHeight = 0;
	const bool wholeFrame = outX == 0 && outY == 0 && viewWidth == glConfig.vidWidth && viewHeight == glConfig.vidHeight
		&& gles3Frame.width == glConfig.vidWidth && gles3Frame.height == glConfig.vidHeight;
	const GLuint frameColor = !nearest && wholeFrame ? RB_GLES3_FrameColorResolved( frameWidth, frameHeight ) : 0;
	GLuint replaced = 0;
	bool inPlace = false;
	if ( frameColor != 0 ) {
		// (inside the HDR scene target SMAA still reads the display it fills)
		if ( RB_GLES3_FrameCanMoveToWindow() ) {
			RB_GLES3_MoveFrameToWindow( false );
			inPlace = true;
		} else if ( RB_GLES3_FrameFreshColor( replaced, true ) ) {
			inPlace = true;
			// the upscale tests no depth and the frame's depth holds the scene's corner: what follows (the interface, the
			// CRT) reads it only where a depth copy asks for it before a 3D view clears it. Else given up here: the pass
			// the upscale begins loads none (it was loaded back for the upscale and the CRT)
			if ( !R_GLES3_SurfaceDepthReadAhead( gles3ViewNextCommand, false ) ) {
				RB_GLES3_DiscardFrameDepth();
			}
		}
	}
	const gles3TargetDesc_t desc = { false, sourceWidth, sourceHeight, gles3Frame.colorFormat, 0, false, !nearest };
	if ( !inPlace ) {
	gles3ScaleTexture = R_GLES3_AcquireTarget( desc, "r_screenFraction" );
	if ( gles3ScaleTexture == 0 ) {
		tr.resolutionScaleSuppressed = true;
		return;
	}
	// the corner out of the frame: the same size and format, ES 3.2's texture to texture copy (no framebuffer)
	( void )RB_GLES3_FrameReadFramebuffer( viewX, viewY, sourceWidth, sourceHeight );
	glDisable( GL_SCISSOR_TEST );
	glCopyImageSubData( gles3Frame.colorTexture, GL_TEXTURE_2D, 0, viewX, viewY, 0, gles3ScaleTexture, GL_TEXTURE_2D, 0,
		0, 0, 0, sourceWidth, sourceHeight, 1 );
	}
	idRenderTexture::BindNull();
	glDisable( GL_SCISSOR_TEST );
	const GLuint source = inPlace ? frameColor : gles3ScaleTexture;
	// the scene's region of the source: its size, its corner
	const float region[4] = {
		inPlace ? static_cast<float>( sourceWidth ) / frameWidth : 1.0f, inPlace ? static_cast<float>( sourceHeight ) / frameHeight : 1.0f,
		inPlace ? static_cast<float>( viewX ) / frameWidth : 0.0f, inPlace ? static_cast<float>( viewY ) / frameHeight : 0.0f };

	// drawn over the whole view: bilinear, nearest, or (r_resolutionScaleMode 2) with resolutionscale.fs' unsharp mask
	const bool sharpen = r_resolutionScaleMode.GetInteger() == RB_RESOLUTION_SCALE_MODE_SHARPEN;
	gles3Program_t *program = sharpen ? R_GLES3_Program( GLES3_PROG_POST_RESOLUTION_SCALE, 0 ) : NULL;
	if ( program != NULL ) {
		R_GLES3_SetParm( RP_POST_0, 1.0f / sourceWidth, 1.0f / sourceHeight, 1.0f / sourceWidth, 1.0f / sourceHeight );
		R_GLES3_SetParm( RP_POST_1, idMath::ClampFloat( 0.0f, 1.5f, r_resolutionScaleSharpness.GetFloat() ), 0.0f, 0.0f, 0.0f );
		R_GLES3_SetParm( RP_POST_2, region );
		R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	} else {
		program = R_GLES3_Program( GLES3_PROG_BLIT, inPlace ? GLES3_VAR_PROGRAM_C : 0 );
		R_GLES3_SetParm( RP_TEXMATRIX_S, region );
		if ( inPlace ) {
			R_GLES3_SetParm( RP_USER_0, region[2] + 0.5f / frameWidth, region[3] + 0.5f / frameHeight,
				region[2] + region[0] - 0.5f / frameWidth, region[3] + region[1] - 0.5f / frameHeight );
		}
	}
	if ( program != NULL ) {
		glViewport( outX, outY, viewWidth, viewHeight );
		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
		GL_Cull( CT_TWO_SIDED );
		glDisable( GL_STENCIL_TEST );
		GL_SelectTexture( 0 );
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, source );
		R_GLES3_UseProgram( program );
		RB_GLES3_DrawFullscreenTriangle();
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
		GL_Cull( CT_FRONT_SIDED );
	}
	R_GLES3_ReleaseTarget( replaced, false );
	R_GLES3_ReleaseTarget( gles3ScaleTexture, false );
	gles3ScaleTexture = 0;
	glScissor( outX, outY, viewWidth, viewHeight );
	glEnable( GL_SCISSOR_TEST );
	backEnd.glState.forceGlState = true;
}

/*
===============================================================================

	The present

===============================================================================
*/

/*
====================
RB_GLES3_PresentFrame

RB_SwapBuffers' last post pass: the frame into the window, r_brightness and
r_gamma with it. The frame's depth and stencil are never stored, the window's
attachments never loaded.
====================
*/
bool RB_GLES3_PresentFrame( void ) {
	RB_GLES3_EndEarlyScene();
	RB_GLES3_PopAllCaptures();
	if ( !gles3Frame.active ) {
		return false;
	}
	RB_GLES3_ClearPendingSurface();		// a frame nothing was drawn into
	gles3Frame.active = false;
	R_SetDefaultFramebufferStandIn( 0 );

	// nothing reads the frame's depth and stencil any more
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, gles3Frame.fbo );
	static const GLenum frameDepthStencil[1] = { GL_DEPTH_STENCIL_ATTACHMENT };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, frameDepthStencil );
	const GLuint readFbo = RB_GLES3_FrameReadFramebuffer( 0, 0, gles3Frame.width, gles3Frame.height );
	( void )readFbo;
	RB_GLES3_DiscardFrameSamples( false );	// the colour's samples, right after their last resolve

	// the window: everything in it is overwritten
	idRenderTexture::BindNull();
	static const GLenum window[3] = { GL_COLOR, GL_DEPTH, GL_STENCIL };
	glInvalidateFramebuffer( GL_FRAMEBUFFER, 3, window );

	const float brightness = idMath::ClampFloat( 0.0f, 16.0f, r_brightness.GetFloat() );
	const float gamma = Max( r_gamma.GetFloat(), 0.001f );
	const bool neutral = idMath::Fabs( brightness - 1.0f ) <= 0.0001f && idMath::Fabs( gamma - 1.0f ) <= 0.0001f;
	const float scaleS = static_cast<float>( glConfig.vidWidth ) / gles3Frame.width;
	const float scaleT = static_cast<float>( glConfig.vidHeight ) / gles3Frame.height;
	// r_crt: drawn by the present itself, the colour mapping after it
	gles3Program_t *crt = RB_GLES3_CRTProgram( !neutral, true, scaleS, scaleT );
	gles3Program_t *program = crt != NULL ? crt : R_GLES3_Program( GLES3_PROG_COLOR_MAPPING, neutral ? GLES3_VAR_PROGRAM_A : 0 );
	glDisable( GL_SCISSOR_TEST );
	glViewport( 0, 0, glConfig.vidWidth, glConfig.vidHeight );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	if ( program != NULL ) {
		GL_SelectTexture( 0 );
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, gles3Frame.colorTexture );
		if ( crt == NULL ) {
			R_GLES3_SetParm( RP_TEXMATRIX_S, scaleS, scaleT, 0.0f, 0.0f );
		}
		R_GLES3_SetParm( RP_COLOR, brightness, 1.0f / gamma, 0.0f, 0.0f );
		R_GLES3_UseProgram( program );
		RB_GLES3_DrawFullscreenTriangle();
		gles3Frame.presented = true;
	}
	glEnable( GL_SCISSOR_TEST );
	GL_Cull( CT_FRONT_SIDED );
	backEnd.glState.forceGlState = true;
	// the frame is done: what its captures read goes back to the pool
	RB_GLES3_ReleaseRestart();
	return true;
}

// RB_ForceOpaquePresentAlpha's question: the present already wrote an alpha of 1
bool RB_GLES3_FramePresentedOpaque( void ) {
	return gles3Frame.presented || gles3WindowOpaque;
}

/*
===============================================================================

	Init and shutdown

===============================================================================
*/

void R_GLES3_Targets_Init( void ) {
	static bool commandAdded = false;
	if ( !commandAdded ) {
		cmdSystem->AddCommand( "listGLES3Targets", R_GLES3_ListTargets_f, CMD_FL_RENDERER,
			"lists the render targets of the OpenGL ES 3.2 tile renderer's pool" );
		commandAdded = true;
	}
}

// the context is still there: every name is deleted
void R_GLES3_Targets_PurgeGL( void ) {
	if ( gles3PoolGeneration == tr.glContextGeneration && glConfig.isInitialized ) {
		R_SetDefaultFramebufferStandIn( 0 );
		R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, 0 );
		if ( gles3NumCaptures > 0 ) {
			gles3Frame = gles3CaptureUnder[0];		// the attachments are the pool's, deleted below
			gles3NumCaptures = 0;
		}
		for ( int i = 0; i < GLES3_MAX_CAPTURES; i++ ) {
			gles3FrameTarget_t &kept = gles3CaptureSurface[i];
			if ( kept.generation == tr.glContextGeneration && kept.fbo != 0 ) {
				glDeleteFramebuffers( 1, &kept.fbo );
				glDeleteFramebuffers( 1, &kept.readFbo );
				R_GLStateCache().NotifyFramebufferDeleted( kept.fbo );
				R_GLStateCache().NotifyFramebufferDeleted( kept.readFbo );
			}
			kept.fbo = kept.readFbo = 0;
		}
		if ( gles3SceneActive ) {
			R_GLES3_SwapSurfaces();
			gles3SceneActive = false;
			gles3SceneEarly = false;
		}
		for ( gles3FrameTarget_t *surface : { &gles3Frame, &gles3Scene } ) {
			if ( surface->generation == tr.glContextGeneration && surface->fbo != 0 ) {
				glDeleteFramebuffers( 1, &surface->fbo );
				glDeleteFramebuffers( 1, &surface->readFbo );
				R_GLStateCache().NotifyFramebufferDeleted( surface->fbo );
				R_GLStateCache().NotifyFramebufferDeleted( surface->readFbo );
			}
		}
		if ( gles3CopyFboGeneration == tr.glContextGeneration && gles3CopyFbo != 0 ) {
			glDeleteFramebuffers( 1, &gles3CopyFbo );
			R_GLStateCache().NotifyFramebufferDeleted( gles3CopyFbo );
		}
		for ( int i = 0; i < gles3NumTargets; i++ ) {
			R_GLES3_DeleteTarget( gles3Targets[i] );
		}
	}
	gles3NumTargets = 0;
	gles3CopyFbo = 0;
	gles3ScaleTexture = 0;
	R_GLES3_FrameForgetNames();
	gles3Scene = gles3Frame;
	gles3Scene.generation = -1;
}

// the context is gone: the names with it
void R_GLES3_Targets_Shutdown( void ) {
	gles3NumTargets = 0;
	gles3CopyFbo = 0;
	gles3ScaleTexture = 0;
	if ( gles3NumCaptures > 0 ) {
		gles3Frame = gles3CaptureUnder[0];
		gles3NumCaptures = 0;
	}
	for ( int i = 0; i < GLES3_MAX_CAPTURES; i++ ) {
		gles3CaptureSurface[i].fbo = gles3CaptureSurface[i].readFbo = 0;
		gles3CaptureSurface[i].generation = -1;
	}
	if ( gles3SceneActive ) {
		R_GLES3_SwapSurfaces();
		gles3SceneActive = false;
		gles3SceneEarly = false;
	}
	R_GLES3_FrameForgetNames();
	gles3Frame.generation = -1;
	gles3Scene = gles3Frame;
	gles3PoolGeneration = -1;
}

#endif /* OPR06_GLES3 */
