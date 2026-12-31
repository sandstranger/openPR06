// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The GLES3 backend's own declarations.

	Programs: GLSL ES 3.20 written for this backend (gles3_Shaders.cpp), each
	compiled per variant (a bit mask of #defines) on first use, its driver
	binary kept in the shader cache (opr06BlobCache::Shaders, keyed on the
	sources and the driver). Their uniforms are "render parms": vec4 values
	the backend sets by name (rp_*); a program gets only the parms it reads,
	and only those changed since it last drew (change serials, as the app's
	Doom 3 BFG port does).

	Vertex attributes sit at fixed locations (layout(location) in every
	program), samplers at fixed units (u_tex0 .. u_tex7).

===============================================================================
*/

#ifndef __GLES3_LOCAL_H__
#define __GLES3_LOCAL_H__

#if defined( OPR06_GLES3 )

#include "../tr_local.h"

/*
===============================================================================

	Vertex attributes

===============================================================================
*/
enum gles3Attrib_t {
	GLES3_ATTRIB_POSITION = 0,		// idDrawVert::xyz, or shadowCache_t's xyzw
	GLES3_ATTRIB_TEXCOORD = 1,		// idDrawVert::st, or a texgen's own coordinates
	GLES3_ATTRIB_NORMAL = 2,
	GLES3_ATTRIB_TANGENT0 = 3,
	GLES3_ATTRIB_TANGENT1 = 4,
	GLES3_ATTRIB_COLOR = 5,			// idDrawVert::color, or a decal's stage colours
	GLES3_ATTRIB_COLOR2 = 6,
	GLES3_ATTRIB_INSTANCE0 = 7,		// per-instance data: GLES3_INSTANCE_VEC4S vec4s from here
	GLES3_NUM_ATTRIBS = 16			// the least an ES 3.0 driver offers
};

static const int GLES3_INSTANCE_VEC4S = 8;

/*
===============================================================================

	Render parms: the uniforms of every program, by name

===============================================================================
*/
enum gles3RenderParm_t {
	// transforms (rows)
	RP_MVP_X, RP_MVP_Y, RP_MVP_Z, RP_MVP_W,
	RP_MODELVIEW_X, RP_MODELVIEW_Y, RP_MODELVIEW_Z, RP_MODELVIEW_W,
	RP_PROJECTION_X, RP_PROJECTION_Y, RP_PROJECTION_Z, RP_PROJECTION_W,
	RP_MODEL_X, RP_MODEL_Y, RP_MODEL_Z,				// local to world (3 rows)
	RP_VP_X, RP_VP_Y, RP_VP_Z, RP_VP_W,				// world to clip: the view's projection (TRANSFORM_POSITION)

	// material stages
	RP_COLOR,						// the stage colour
	RP_VERTEX_COLOR_MODULATE,		// vertex colour weights: colour = vertexColor * modulate + add
	RP_VERTEX_COLOR_ADD,
	RP_TEXMATRIX_S, RP_TEXMATRIX_T,	// the stage's texture matrix rows
	RP_TEXGEN_S, RP_TEXGEN_T, RP_TEXGEN_Q,	// object planes of the screen texgens
	RP_WOBBLESKY_X, RP_WOBBLESKY_Y, RP_WOBBLESKY_Z,
	RP_ALPHA_TEST,					// x: the reference, as GL_GREATER
	RP_LOCAL_VIEW_ORIGIN,
	RP_LOCAL_LIGHT_ORIGIN,
	RP_SCREEN_SCALE,				// fragment coordinates to the 0..1 of the current render images
	RP_OVERBRIGHT,

	// interactions
	RP_LIGHT_PROJECT_S, RP_LIGHT_PROJECT_T, RP_LIGHT_PROJECT_Q, RP_LIGHT_FALLOFF_S,
	RP_BUMP_MATRIX_S, RP_BUMP_MATRIX_T,
	RP_DIFFUSE_MATRIX_S, RP_DIFFUSE_MATRIX_T,
	RP_SPECULAR_MATRIX_S, RP_SPECULAR_MATRIX_T,
	RP_DIFFUSE_COLOR, RP_SPECULAR_COLOR,
	RP_SPECULAR_PARMS,				// x: exponent, y: brightness
	RP_FLAT_DIFFUSE,

	// fog and blend lights
	RP_FOG_COLOR,
	RP_TEXGEN_0_S, RP_TEXGEN_0_T, RP_TEXGEN_0_Q,
	RP_TEXGEN_1_S, RP_TEXGEN_1_T,

	// a material's program: its local parameters (vertex / fragment parms)
	RP_USER_0, RP_USER_1, RP_USER_2, RP_USER_3, RP_USER_4, RP_USER_5, RP_USER_6, RP_USER_7,
	// and environment parameters the ARB programs read (program.env[n]: n 0..15)
	RP_ENV_0, RP_ENV_1, RP_ENV_2, RP_ENV_3, RP_ENV_4, RP_ENV_5, RP_ENV_6, RP_ENV_7,
	RP_ENV_8, RP_ENV_9, RP_ENV_10, RP_ENV_11, RP_ENV_12, RP_ENV_13, RP_ENV_14, RP_ENV_15,
	// a material's vertex program's own locals (vertexParm 0, 1) where its fragment program has others
	RP_VERTEX_PARM_0, RP_VERTEX_PARM_1,
	// the heat haze's scene depth test: xy the depth image's share of the view, z the bias
	RP_HAZE_DEPTH,

	// shadow maps (gles3_Shadows.cpp, gles3_ShadowGLSL.h): a projected light's four rows per cascade, localized
	RP_SHADOW_PROJ_0, RP_SHADOW_PROJ_1, RP_SHADOW_PROJ_2, RP_SHADOW_PROJ_3,
	RP_SHADOW_PROJ_4, RP_SHADOW_PROJ_5, RP_SHADOW_PROJ_6, RP_SHADOW_PROJ_7,
	RP_SHADOW_PROJ_8, RP_SHADOW_PROJ_9, RP_SHADOW_PROJ_10, RP_SHADOW_PROJ_11,
	RP_SHADOW_PROJ_12, RP_SHADOW_PROJ_13, RP_SHADOW_PROJ_14, RP_SHADOW_PROJ_15,
	RP_SHADOW_RECT_0, RP_SHADOW_RECT_1, RP_SHADOW_RECT_2, RP_SHADOW_RECT_3,	// each cascade's atlas rectangle (min, max)
	RP_SHADOW_SPLITS, RP_SHADOW_BIAS, RP_SHADOW_NORMAL_OFFSET,
	RP_SHADOW_PARMS,			// y one atlas texel; projected: x cascades, z 1 when unit 15 reads the atlas raw (PCSS); point: x the
								// distance fade, z the Vogel disc's phase, w constant bias
	RP_SHADOW_POINT,			// x 1 / far, y texel depth bias, z normal offset per distance, w normal bias
	RP_SHADOW_FACE_0, RP_SHADOW_FACE_1, RP_SHADOW_FACE_2, RP_SHADOW_FACE_3, RP_SHADOW_FACE_4, RP_SHADOW_FACE_5,
	RP_SHADOW_DEPTH_ROW,		// a projected caster's falloff plane, localized
	RP_SHADOW_CASTER_OFFSET,	// x the slope factor, y one depth step
	RP_SHADOW_LIGHT_ORIGIN,		// a point caster's light, in world space
	// the receivers' filters (gles3_ShadowGLSL.h): the GL module's r_shadowMapFilter*, r_shadowMapPCSS*, r_shadowMapPoint*
	RP_SHADOW_FILTER,			// projected: x mode, y taps, z radius in texels, w PCSS light radius; point: w one face texel
	RP_SHADOW_FILTER2,			// x PCSS max radius, y the cascades' blend band, z receiver plane bias, w the whole light cascade + 1
	RP_SHADOW_SCALAR_BIAS,		// x r_shadowMapBias, y r_shadowMapNormalBias, z the Vogel disc's phase, w the distance fade
	RP_SHADOW_BIAS_SCALE,		// each cascade's scale of the scalar bias
	RP_SHADOW_STEP,				// each cascade's texel depth step (the taps' footprint bias)
	RP_SHADOW_SUN,				// each cascade's sun penumbra scale
	// r_shadowMapTranslucentMoments' receivers
	RP_SHADOW_MOMENT,			// x 1 with moments, y density, z the filter's reach in moment uv, w the least variance
	RP_SHADOW_MOMENT2,			// x bleed reduction, y one moment texel
	RP_SHADOW_MOMENT_RECT_0, RP_SHADOW_MOMENT_RECT_1, RP_SHADOW_MOMENT_RECT_2,	// projected: each cascade's rectangle (min,
	RP_SHADOW_MOMENT_RECT_3, RP_SHADOW_MOMENT_RECT_4, RP_SHADOW_MOMENT_RECT_5,	// max); point: each face's (corner, size)
	RP_SHADOW_DEBUG,			// x r_shadowMapDebugMode, y the receiver's reason (0 the map, 2 stencil, 3 no shadow, 4 translucent)

	// the scene's post process (gles3_Post.cpp): an effect's uniform block (the GL module's dofParams[10], ...)
	RP_POST_0, RP_POST_1, RP_POST_2, RP_POST_3, RP_POST_4, RP_POST_5,
	RP_POST_6, RP_POST_7, RP_POST_8, RP_POST_9, RP_POST_10, RP_POST_11,
	RP_POST_12, RP_POST_13, RP_POST_14, RP_POST_15,
	// r_celShading: x bands on, y the band count, z the hard specular, w the softness (material_interaction.fs' uCelParams)
	RP_CEL_PARAMS,
	// r_enhancedMaterials: x the normal's XY scale, y the specular boost, z the fresnel
	RP_ENHANCED_PARAMS,
	// x image_lodbias and the temporal upscaling's bias, in mips: the lit programs' material maps
	// (GLES3_GLSL_MATERIAL_TEXTURE; OpenGL ES has no GL_TEXTURE_LOD_BIAS)
	RP_TEXTURE_LOD_BIAS,

	RP_COUNT
};

void			R_GLES3_SetParm( gles3RenderParm_t parm, const float value[4] );
void			R_GLES3_SetParm( gles3RenderParm_t parm, float x, float y, float z, float w );
// four rows from a column-major GL matrix (m[ col * 4 + row ])
void			R_GLES3_SetMatrixRows( gles3RenderParm_t firstRow, const float glMatrix[16], int numRows = 4 );
const float *	R_GLES3_GetParm( gles3RenderParm_t parm );

/*
===============================================================================

	Programs

===============================================================================
*/
enum gles3ProgramId_t {
	GLES3_PROG_COLOR,				// flat colour (debug geometry, clears of a region)
	GLES3_PROG_STAGE,				// a material stage without a program of its own
	GLES3_PROG_DEPTH,				// depth fill, alpha tested or not
	GLES3_PROG_SHADOW_VOLUME,		// stencil shadow volumes (shadowCache_t, w 0 = projected to the light)
	GLES3_PROG_INTERACTION,
	GLES3_PROG_FOG,
	GLES3_PROG_BLENDLIGHT,
	GLES3_PROG_BLIT,				// a texture over the viewport (resolution scale, captures)
	GLES3_PROG_COLOR_MAPPING,		// gamma / brightness over the finished frame
	GLES3_PROG_FILL,				// a colour over the viewport (the light scale's multiply)

	// PREY's ARB programs rewritten (gles3_MaterialShaders.cpp): material stages
	GLES3_PROG_MAT_HEATHAZE,		// heatHaze, heatHazeWithMask (PROGRAM_A), ...AndVertex (PROGRAM_B); PROGRAM_C: scene depth test
	GLES3_PROG_MAT_DISTORT,			// PROGRAM_C: scene depth test
	GLES3_PROG_MAT_REFRACTION,
	GLES3_PROG_MAT_LIQUID,
	GLES3_PROG_MAT_MEMBRANE,
	GLES3_PROG_MAT_BUMPY_ENVIRONMENT,
	GLES3_PROG_MAT_DEPTH_SPRITE,
	GLES3_PROG_MAT_SCREEN_EFFECT,
	GLES3_PROG_MAT_RADIAL_BLUR,
	GLES3_PROG_MAT_SCREEN_PROCESS,
	// and interaction stages (one vertex shader, PROGRAM_D: vertexScale.vp's texture coordinates)
	GLES3_PROG_INT_SKIN,
	GLES3_PROG_INT_MASKED,
	GLES3_PROG_INT_CLOTH,
	GLES3_PROG_INT_HAIR,
	GLES3_PROG_INT_PARALLAX_EXP,
	GLES3_PROG_INT_DEFORM,
	GLES3_PROG_INT_PARALLAX,
	GLES3_PROG_INT_EXP,
	GLES3_PROG_INT_ATMOSPHERE,
	GLES3_PROG_INT_LIQUID,
	GLES3_PROG_GLOW_BLUR,			// PREY's glow blur along one axis (gles3_Glow.cpp)
	GLES3_PROG_SHADOW_CASTER,		// a shadow map's caster; PROGRAM_B a point light's (gles3_Shadows.cpp)
	GLES3_PROG_SHADOW_CACHE_COPY,	// the shadow cache's depth into a frame atlas tile (gles3_Shadows.cpp)
	// the scene's post process (gles3_Post.cpp)
	GLES3_PROG_POST_BLOOM_EXTRACT,	// the scene into the first bloom level
	GLES3_PROG_POST_DOWNSAMPLE,		// a bloom level into the next
	GLES3_PROG_POST_BLUR,			// a bloom level blurred along one axis
	GLES3_PROG_POST_COMPOSITE,		// the scene, its bloom, its tone mapping over the view
	GLES3_PROG_POST_LUMINANCE,		// auto exposure: the scene's log luminance, halved down to one texel
	GLES3_PROG_POST_SSAO,			// ssao.fs: the occlusion target, its filter, the resolve
	GLES3_PROG_POST_DOF,			// dof.fs: the depth of field's seven passes
	GLES3_PROG_POST_MOTION_VECTORS,	// motionvectors.vs / .fs: the moving entities' screen motion
	GLES3_PROG_POST_MOTION_BLUR,	// motionblur.fs
	GLES3_PROG_POST_CRT,			// crt.fs, in the present (PROGRAM_A: with the colour mapping)
	GLES3_PROG_POST_SMAA,			// r_postAA: the edges, PROGRAM_A the weights, PROGRAM_B the blend
	GLES3_PROG_POST_TEMPORAL,		// temporal AA, its upscale, SSR and SSGI: the GL module's builtin/temporal_resolve
	GLES3_PROG_POST_TEMPORAL_PRESENT,	// its present, with contrast adaptive sharpening
	GLES3_PROG_POST_UNDERWATER,		// underwater.fs
	GLES3_PROG_POST_OUTLINE,		// player_outline: the cel and multiplayer outline shells
	GLES3_PROG_POST_RIMLIGHT,		// player_rimlight
	GLES3_PROG_POST_CEL_WORLD_OUTLINE,	// celoutline.fs
	GLES3_PROG_POST_RESOLUTION_SCALE,	// resolutionscale.fs: r_resolutionScaleMode 2's sharpened upscale
	GLES3_PROG_POST_VOLUMETRIC_INJECT,	// draw_volumetric.cpp's march (PROGRAM_A projected, PROGRAM_B point shadow)
	GLES3_PROG_POST_VOLUMETRIC_COMPOSITE,	// and its composite
	GLES3_PROG_SHADOW_TRANSLUCENT,	// r_shadowMapTranslucentMoments' casters into the moments atlas; PROGRAM_B a point light's
	GLES3_PROG_SHADOW_OVERLAY,		// r_shadowMapDebugOverlay: a tile of a shadow atlas, its depth as grey
	GLES3_PROG_DEBUG_VIEW,			// r_showDepth's grey, PROGRAM_A r_showIntensity's ramp, of a copy (gles3_DebugTools.cpp)
	GLES3_PROG_DEPTH_FILL,			// the viewport at a window depth (rp_user0.x, clip z), no colour: a light's depth bounds in the stencil
	// the retained interface's material programs (glprogs/glsl/retained_*.glsl*, gles3_MaterialPrograms.cpp)
	GLES3_PROG_UI_BLUR,				// soft focus: one axis of a Gaussian
	GLES3_PROG_UI_STREAK,			// the speed streak
	GLES3_PROG_UI_GLITCH,			// the signal fault behind a menu
	GLES3_PROG_UI_DEATH,			// the death screen's optics
	GLES3_PROG_UI_WAKE,				// the wake sequence's eyelids and defocus
	GLES3_PROG_UI_LINEAR_MASK,		// a moving linear mask over a layer
	GLES3_PROG_UI_MODEL_RESOLVE,	// a model preview's coverage from its depth
	GLES3_PROG_UI_SHRINK,			// soft focus on the tile: the window into a small target
	GLES3_PROG_UI_SOFT_RESULT,		// and that target back over the view
	GLES3_NUM_BUILTIN_PROGRAMS
};

// Variant bits of GLES3_PROG_STAGE (and those of the others that share them)
enum {
	GLES3_VAR_TEXGEN_SHIFT = 0,		// 4 bits: texgen_t + 1, 0 = no texture
	GLES3_VAR_TEXGEN_MASK = 0xF,
	GLES3_VAR_TEXMATRIX = 1 << 4,
	GLES3_VAR_VERTEX_COLOR = 1 << 5,	// vertex colour weighted by RP_VERTEX_COLOR_MODULATE / _ADD
	GLES3_VAR_ALPHA_TEST = 1 << 6,		// discard below RP_ALPHA_TEST.x
	GLES3_VAR_INSTANCED = 1 << 7,		// the model matrix per instance
	GLES3_VAR_CUBE_SAMPLER = 1 << 8,	// u_tex0 is a cube map (the cube texgens)
	GLES3_VAR_DECAL_COLOR = 1 << 9,		// the vertex colour attribute is the decal's stage colour stream
	GLES3_VAR_DEPTH_EXPLICIT_ST = 1 << 10,
	// a program's own switches (PROGRAM_A .. PROGRAM_D in its GLSL)
	GLES3_VAR_PROGRAM_A = 1 << 11,
	GLES3_VAR_PROGRAM_B = 1 << 12,
	GLES3_VAR_PROGRAM_C = 1 << 13,
	GLES3_VAR_PROGRAM_D = 1 << 14,
	GLES3_VAR_NORMAL_RG = 1 << 15,		// the normal map on unit 1 is ASTC X+Y (FMT_ASTC_NORMAL): Z rebuilt (BumpTexel)
	GLES3_VAR_CEL = 1 << 16,			// r_celShading's bands in the stock interactions (CelShading.cpp, rp_celParams)
	GLES3_VAR_SOFT_PARTICLE = 1 << 17,	// r_softParticles: the stage faded against the scene's depth (u_tex1)
	GLES3_VAR_ALPHA_COVERAGE = 1 << 18,	// r_msaaAlphaToCoverage: a perforated depth fill's alpha as its samples' coverage
	GLES3_VAR_ENHANCED = 1 << 19,		// r_enhancedMaterials: material_interaction.fs' enhanced normal and specular (rp_enhancedParms)
	GLES3_VAR_SHADOW_DEBUG = 1 << 20,	// r_shadowMapDebugMode's views in the receivers (gles3_ShadowGLSL.h, rp_shadowDebug)
	GLES3_VAR_FRAMEBUFFER_FETCH = 1 << 21,	// fragColor inout: the pixel under it read on the tile (R_GLES3_FramebufferFetchMode)
	GLES3_VAR_SHADOW_FACES = 1 << 22,	// INSTANCED shadow casters: an instance a caster, light and tile (a point face, a
										// projected cascade), mapped into the tile and clipped to it (gl_ClipDistance,
										// EXT_clip_cull_distance; gles3_Shadows.cpp's RB_GLES3_DrawInstancedCasters)
	GLES3_VAR_LIGHT_INSTANCES = 1 << 23,	// INSTANCED interactions: an instance a light stage and space, the light and its
											// shadow map from u_lights (gles3_Passes.cpp's RB_GLES3_DrawLightInstances)
	GLES3_VAR_TRIANGLE_MASK = 1 << 24,		// LIGHT_INSTANCES: each triangle drawn for the instances its mask holds (u_tex7)
	GLES3_VAR_LIGHT_ARRAY = 1 << 26,		// LIGHT_INSTANCES: the light's images layers of the arrays on units 2 and 3
											// (gles3_LightImages.cpp), the instance names them
	GLES3_VAR_SHADOW_EVERY = 1 << 25,		// r_gles3ShadowSkipDark 0: the receivers look their map up where the light leaves them dark too
	GLES3_VAR_SHADOW_VOGEL = 1 << 27,		// r_shadowMapFilterMode 3 / r_shadowMapPointFilterMode 2: the Vogel disc in place of the other filters
};

// the NORMAL_RG bit for the normal map an interaction or material program reads on unit 1
ID_INLINE int R_GLES3_NormalMapVariant( const idImage *image ) {
	return image != NULL && image->GetOpts().format == FMT_ASTC_NORMAL ? GLES3_VAR_NORMAL_RG : 0;
}

struct gles3Program_t;

// the program for the id and variant, compiled (or loaded from the shader cache) on first use; NULL if it failed
gles3Program_t *R_GLES3_Program( gles3ProgramId_t id, int variant );
// A level load, with the context: builds the programs the game built before and has not built yet (gles3_Programs.cpp).
void			R_GLES3_WarmPrograms( void );
// in use, its samplers set, its changed parms uploaded
void			R_GLES3_UseProgram( gles3Program_t *program );
// the multi light interactions' slots into the program in use's u_slots, skipped when it holds them already
void			R_GLES3_UploadSlots( gles3Program_t *program, const float *data, int vec4s );
void			R_GLES3_CommitParms( void );
void			R_GLES3_UnbindProgram( void );
int				R_GLES3_StreamStorage( const void *data, int bytes, GLuint &buffer );	// gles3_Geometry.cpp: GPU skinning's palettes
const char *	R_GLES3_ProgramName( gles3ProgramId_t id );
void			R_GLES3_Programs_Init( void );
void			R_GLES3_Programs_Shutdown( void );		// the context is gone: nothing is deleted through GL
void			R_GLES3_Programs_PurgeGL( void );		// deletes every program (renderer restart with the context)
void			R_GLES3_ListPrograms_f( const idCmdArgs &args );

// the GLSL of a built-in program (gles3_Shaders.cpp), of a rewritten ARB program (gles3_MaterialShaders.cpp)
const char *	R_GLES3_ProgramSource( gles3ProgramId_t id, bool fragment );
const char *	R_GLES3_MaterialProgramSource( gles3ProgramId_t id, bool fragment );

/*
===============================================================================

	Geometry

===============================================================================
*/
void			R_GLES3_Geometry_Init( void );
void			R_GLES3_Geometry_Shutdown( void );
void			R_GLES3_StreamsBeginFrame( void );
void			R_GLES3_StreamsPresented( void );
// the backend's writes on GL_EXT_buffer_storage (gles3_Geometry.cpp): a frame's segment each of GLES3_STREAM_FRAMES;
// four as RendererUpload's ring (RENDERER_UPLOAD_GLES3_FRAME_BUFFERS): with the render thread and a triple buffered
// swap chain the GPU can still read a frame three frames back, a third segment waited for its fence then
static const int GLES3_STREAM_FRAMES = 4;
bool			R_GLES3_PersistentStreams( void );
int				R_GLES3_StreamSlot( int &frameId, bool &busy );
byte *			R_GLES3_PersistentStorage( GLenum target, GLsizeiptr bytes );
// the idDrawVert arrays of the triangle's ambient cache; false: nothing to draw
bool			RB_GLES3_BindDrawVerts( const srfTriangles_t *tri, bool needsLighting );
// a texgen's coordinates (dynamicTexCoords) as the texcoord attribute, 3 floats a vertex
void			RB_GLES3_BindTexCoordStream( vertCache_t *cache, int components );
void			RB_GLES3_RestoreTexCoordStream( void );
// the decal stage colours of drawSurf_t::decalColorCache as the colour attribute
bool			RB_GLES3_BindDecalColors( const drawSurf_t *surf, int stage );
void			RB_GLES3_RestoreColorStream( void );
// the shadow volume (shadowCache_t xyzw) of the surface
bool			RB_GLES3_BindShadowVerts( const srfTriangles_t *tri );
void			RB_GLES3_DrawElements( const srfTriangles_t *tri, int numIndexes = -1 );
void			RB_GLES3_DrawShadowElements( const drawSurf_t *surf, int numIndexes );
// the stencil volumes' batches (RB_GLES3_StencilShadowPass): before a view's pass (RB_GLES3_PoolShadowVolumes) their
// shared buffer and the static volumes' vertexes into it; in the pass where a volume's are (false: drawn alone), a
// batch's draw
void			RB_GLES3_PoolShadowVolumes( void );
void			RB_GLES3_BeginShadowBatches( void );
void			RB_GLES3_PoolShadowVerts( const srfTriangles_t *tri );
bool			RB_GLES3_ShadowBatchVerts( const srfTriangles_t *tri, GLuint &vbo, int &base );
bool			RB_GLES3_DrawShadowBatch( GLuint vbo, const glIndex_t *indexes, int numIndexes );
void			R_GLES3_ShadowBatches_PurgeGL( void );
// instances of the triangles, three model rows each (attributes 7..9, INSTANCED programs)
bool			RB_GLES3_DrawElementsInstanced( const srfTriangles_t *tri, const float *rows, int instances, int numIndexes = -1,
					int vec4s = 3 );
bool			RB_GLES3_GeometryInstanceable( const srfTriangles_t *tri );
// vertices without a vertex array, once for every instance, each instance's three vec4 rows read as INSTANCED programs
// read their model rows (attributes 7..9); false: nothing drawn
bool			RB_GLES3_DrawArraysInstanced( int vertices, const float *rows, int instances );
// indexes of the bound vertices once for every instance, both through the stream, rows as RB_GLES3_DrawElementsInstanced's
bool			RB_GLES3_DrawIndexesInstanced( const glIndex_t *indexes, int numIndexes, const float *rows, int instances, int vec4s );
// the context lists EXT_clip_cull_distance with four clip distances or more (asked once a context, gles3_Shadows.cpp)
bool			R_GLES3_ClipDistancesAvailable( void );
// a buffer of idDrawVerts from its start as the vertex attributes (the merged world)
void			RB_GLES3_PointDrawVertsBuffer( GLuint vbo, int phase = 0 );
bool			RB_GLES3_DrawStreamIndexes( const glIndex_t *indexes, int numIndexes );
// ranges of an index buffer over the bound vertices: one multi draw where the context has one
void			RB_GLES3_DrawIndexRanges( GLuint ibo, const GLsizei *counts, const void *const *offsets, int numRanges );
// glMultiDrawElementsIndirectEXT's command (DrawElementsIndirectCommand)
struct gles3DrawCommand_t {
	GLuint	count;
	GLuint	instanceCount;
	GLuint	firstIndex;
	GLint	baseVertex;
	GLuint	baseInstance;			// GL_EXT_base_instance's: 0 without it
};
// GL_EXT_multi_draw_indirect listed, loaded and drawn right by its test when the context was made (r_gles3MultiDrawIndirect)
bool			RB_GLES3_MultiDrawIndirect( void );
// and its commands' base instances drew their own instances by their test (GL_EXT_base_instance)
bool			RB_GLES3_MultiDrawBaseInstances( void );
// whether RB_GLES3_DrawIndexRanges draws several ranges in one call: indirect, or EXT_multi_draw_arrays
bool			RB_GLES3_MultiDrawRanges( void );
// the batches' pieces (gles3_GeometryPool.cpp): instances' rows, indexes through the streams (their offset, -1 if they do
// not fit; ibo: the stream's buffer), and commands over the bound vertices, each its instances by its base instance
int				RB_GLES3_StreamInstances( const float *rows, int bytes );
int				RB_GLES3_StreamIndexes( const glIndex_t *indexes, int numIndexes, GLuint &ibo );
// the light instances' lights (u_lights, uniform block binding 0): GLES3_LIGHT_DATA_VEC4S vec4 at most, the block's 16 KB,
// what every ES 3 driver takes
static const int GLES3_LIGHT_DATA_VEC4S = 1024;
bool			RB_GLES3_BindLightData( const float *data, int vec4s );
void			RB_GLES3_DrawInstanceCommands( GLuint ibo, const gles3DrawCommand_t *commands, int numCommands, int rowsOffset, int vec4s );

/*
A group draw (gles3_Passes.cpp, gles3_LightBatch.cpp): while one is begun, a draw of the group's triangles (its first
surface's: RB_GLES3_DrawElements, RB_GLES3_DrawShadowElements) draws the whole group instead -- the merged world
surfaces' indexes over the world's vertexes, or the instances' model rows -- so every program of every stage a
surface draws with draws the group. The programs take their INSTANCED variant while RB_GLES3_GroupInstanced().
*/
void			RB_GLES3_BeginMergedGroup( const srfTriangles_t *tri, const drawSurf_t *const *surfs, int count );
void			RB_GLES3_BeginInstancedGroup( const srfTriangles_t *tri, const float *rows, int count );
// surfaces of different geometry over one vertex buffer (gles3_GeometryPool.cpp): INSTANCED programs as for instances;
// ordered: drawn in their order
struct gles3GeoPlace_t;
void			RB_GLES3_BeginMixedGroup( const srfTriangles_t *tri, const drawSurf_t *const *surfs, const gles3GeoPlace_t *places,
					const float *rows, int count, bool ordered );
void			RB_GLES3_EndGroup( void );
// r_gles3ShowGroups: the view's merged and instanced draws (gles3_Passes.cpp)
void			RB_GLES3_ShowGroups( void );
bool			RB_GLES3_GroupInstanced( void );
// GLES3_VAR_INSTANCED while an instanced group is drawn
ID_INLINE int	RB_GLES3_GroupVariant( void ) { return RB_GLES3_GroupInstanced() ? GLES3_VAR_INSTANCED : 0; }

// the geometry pool and the batches of different geometry (gles3_GeometryPool.cpp): where a surface's vertexes and indexes
// are for a command of a multi draw
struct gles3GeoPlace_t {
	GLuint	vbo;
	int		phase;			// the binding's offset
	int		baseVertex;
	GLuint	ibo;			// 0: in CPU memory alone
	int		firstIndex;
};
// multi draws of different geometry can be made here (the driver's test, r_gles3GeometryPool, r_gles3Instancing)
bool			RB_GLES3_MixedBatches( void );
// before a view's first pass: its static geometry into the pool
void			RB_GLES3_PoolView( const viewDef_t *view );
bool			R_GLES3_PoolBlockLasts( unsigned long long serial, int frames );
bool			RB_GLES3_GeoPlace( const srfTriangles_t *tri, gles3GeoPlace_t &place );
// lists of the back end's own in the pool, till the epoch is another: the first index, -1 when there is no room yet
int				RB_GLES3_PoolIndexes( const glIndex_t *indexes, int numIndexes );
GLuint			RB_GLES3_PoolIndexBuffer( void );
int				RB_GLES3_PoolEpoch( void );
void			RB_GLES3_BeginBatch( const gles3GeoPlace_t &place, int vec4s, bool ordered = false );
float *			RB_GLES3_BatchInstances( int count );
void			RB_GLES3_BatchCommand( const srfTriangles_t *tri, const gles3GeoPlace_t &place );
void			RB_GLES3_BatchList( const gles3GeoPlace_t &place, const glIndex_t *indexes, int numIndexes );
void			RB_GLES3_EndBatch( void );
// the lights' images as layers of arrays (gles3_LightImages.cpp): the view's before its first pass, where one is
void			RB_GLES3_PoolLightImages( const viewDef_t *view );
bool			RB_GLES3_LightImageLayer( const idImage *image, GLuint &array, int &layer );
void			R_GLES3_LightImages_PurgeGL( void );
void			R_GLES3_LightImages_Shutdown( void );
void			R_GLES3_GeometryPool_PurgeGL( void );
void			R_GLES3_GeometryPool_Shutdown( void );
// surfaces over the same vertex buffer: one batch's
ID_INLINE int	R_GLES3_ComparePlaceBuffers( const gles3GeoPlace_t &a, const gles3GeoPlace_t &b ) {
	return a.vbo != b.vbo ? ( a.vbo < b.vbo ? -1 : 1 ) : a.phase - b.phase;
}
// the same vertexes and indexes: one command's instances
ID_INLINE int	R_GLES3_ComparePlaces( const gles3GeoPlace_t &a, const gles3GeoPlace_t &b ) {
	const int c = R_GLES3_ComparePlaceBuffers( a, b );
	return c != 0 ? c : a.baseVertex != b.baseVertex ? ( a.baseVertex < b.baseVertex ? -1 : 1 )
		: a.ibo != b.ibo ? ( a.ibo < b.ibo ? -1 : 1 ) : a.firstIndex != b.firstIndex ? ( a.firstIndex < b.firstIndex ? -1 : 1 ) : 0;
}
// and as many of them: what a command draws once for every instance
ID_INLINE bool	R_GLES3_SameTriangles( const srfTriangles_t *ta, const gles3GeoPlace_t &a, const srfTriangles_t *tb, const gles3GeoPlace_t &b ) {
	return ta->numIndexes == tb->numIndexes && R_GLES3_ComparePlaces( a, b ) == 0 && ( a.ibo != 0 || ta->indexes == tb->indexes );
}

// what the back end knows triangles by from frame to frame: the render thread's snapshot copies them anew every frame
ID_INLINE const srfTriangles_t *R_GLES3_SourceTri( const srfTriangles_t *tri ) {
	return tri != NULL && tri->snapshotSource != NULL ? tri->snapshotSource : tri;
}

// the merged world (gles3_WorldMerge.cpp): the visible world surfaces of a pass in a few draws, over one buffer of
// every static world surface's idDrawVerts
bool			RB_GLES3_BeginWorldMerge( void );
int				RB_GLES3_WorldBase( const srfTriangles_t *tri );
// for the draws that read normals and tangents: -1 while the world's buffer lacks the surface's (derived when the
// front end first lights it)
int				RB_GLES3_WorldBaseLit( const srfTriangles_t *tri );
bool			RB_GLES3_DrawMergedWorld( const drawSurf_t *const *surfs, int count );
// for the draws that read normals and tangents: the world surface whose indexes the world's index buffer holds (a light's
// triangles index it), its first vertex and first index there; false while the buffer lacks it or its tangents
bool			RB_GLES3_WorldSurfPlace( const srfTriangles_t *tri, const srfTriangles_t *&worldTri, int &base, int &firstIndex );
// the world's vertexes bound from their start, base vertex 0; false: there are none
bool			RB_GLES3_BindWorldVerts( void );
// indexes of the bound vertexes through the stream, the parms committed first (the multi light draws' triangles)
void			RB_GLES3_DrawIndexList( const glIndex_t *indexes, int numIndexes );
void			R_GLES3_WorldMerge_PurgeGL( void );
void			R_GLES3_WorldMerge_Shutdown( void );
// a model matrix's three rows as an instance's
ID_INLINE void	R_GLES3_InstanceRows( const float modelMatrix[16], float rows[12] ) {
	for ( int row = 0; row < 3; row++ ) {
		rows[ row * 4 + 0 ] = modelMatrix[ 0 * 4 + row ];
		rows[ row * 4 + 1 ] = modelMatrix[ 1 * 4 + row ];
		rows[ row * 4 + 2 ] = modelMatrix[ 2 * 4 + row ];
		rows[ row * 4 + 3 ] = modelMatrix[ 3 * 4 + row ];
	}
}
void			RB_GLES3_InvalidateGeometryState( void );
// vertices of the backend's own (debug geometry, immediate draws) through its stream
struct gles3StreamVert_t {
	float	xyz[3];
	byte	color[4];
	float	st[2];
};
void			RB_GLES3_DrawStreamVerts( const gles3StreamVert_t *verts, int numVerts, GLenum mode );
// the debug tools (gles3_DebugTools.cpp, gles3_Backend.cpp): a coloured vertex, the simplex strokes of a world text
void			RB_GLES3_AppendDebugVert( idList<gles3StreamVert_t> &verts, const idVec3 &p, const idVec4 &color );
void			RB_GLES3_AppendDebugText( idList<gles3StreamVert_t> &verts, const char *text, const idVec3 &origin, float scale,
					const idVec4 &color, const idMat3 &viewAxis, int align );
void			RB_GLES3_ClassicDebugTools( bool afterDebugGeometry );
void			RB_GLES3_ShowOverdraw( void );
void			RB_GLES3_DebugShadowVolume( const drawSurf_t *surf, const viewLight_t *vLight );
bool			RB_GLES3_ReadFrameColor( int x, int y, int width, int height, float *rgba );
// the triangle over the whole viewport of the screen programs (gl_VertexID, no attributes), the parms set since
// R_GLES3_UseProgram committed first
void			RB_GLES3_DrawFullscreenTriangle( void );

/*
===============================================================================

	What a frame cost (gles3_Backend.cpp): r_gles3ShowStats prints it once a
	frame, as the BFG port's r_showRenderStats -- the draw calls by what they
	were drawn for, the binds, the multi light draws, the shadows

===============================================================================
*/
enum gles3DrawCategory_t {
	GLES3_DRAW_SCENE,		// depth, material stages, fog and blend lights
	GLES3_DRAW_LIGHTING,	// interactions
	GLES3_DRAW_SHADOW,		// shadow maps, stencil shadow volumes
	GLES3_DRAW_POST,		// light scale, post process stages, glow, the 2D views
	GLES3_DRAW_CATEGORIES
};
struct gles3FrameStats_t {
	int		category;		// what the draws are for now
	int		draws[GLES3_DRAW_CATEGORIES];
	int		indexes[GLES3_DRAW_CATEGORIES];
	int		instancedDraws;
	int		instances;
	int		mergedDraws;	// merged world draws (pass groups)
	int		mergedSurfaces;
	int		programBinds;
	int		views;
	int		lights;			// lights with surfaces to light
	int		batchedLights;	// lights the multi light draws might take (gles3_LightBatch.cpp)
	int		batchModelDraws;	// the multi light draws
	int		batchPairs;		// light stage / surface pairs they lit
	int		multiDrawCommands;	// ranges drawn by glMultiDrawElementsIndirectEXT
	int		mixedDraws;		// multi draws of different geometry (gles3_GeometryPool.cpp), their geometries and instances
	int		mixedCommands;
	int		mixedInstances;
	// the blended surfaces of the 3D views' stage passes: drawn, groupable (one stage, gles3_Passes.cpp's
	// RB_GLES3_OrderedCandidate), drawn in groups, the groups (surfaces of one material whose registers differ - an
	// effect's start time, an entity's colour - do not group)
	int		blendedSurfaces;
	int		blendedCandidates;
	int		blendedGrouped;
	int		blendedGroups;
	int		poolCopies;		// static blocks copied into the pool
	int		shadowLights;
	int		shadowMaps;
	int		shadowCasterDraws;
	int		shadowCacheDirect;
	int		shadowCacheCopies;
	int		shadowCacheRebuilds;
	// the maps the cache did not take, by why (RB_GLES3_PlanCache): no cache, a moving light, a parallel or cascaded
	// one, no static caster counted, none gathered, the cache full, an entry another view of the frame reads
	int		shadowCacheSkips[7];
	int		shadowFaceCulls;
	int		stencilLights;
	int		lightDepthBounds;		// of them those whose depth bounds went into the stencil (RB_GLES3_StencilClearLight)
	int		lightInstanceLights;	// lights the light instances drew (gles3_LightBatch.cpp)
	int		lightInstancePairs;		// their light / surface pairs
	int		lightInstanceDraws;
	int		lightInstanceMasked;	// draws with triangle masks
	// the shadow draws by kind: stencil volumes (each light's, its draws, those in the world's space, the shadow
	// vertex buffers they read); shadow map casters merged (the world's), instanced (a geometry), one at a time
	int		shadowVolumes;
	int		shadowVolumeDraws;
	int		shadowVolumesWorld;
	int		shadowVolumeBuffers;
	int		casterMergedDraws;
	int		casterInstancedDraws;
	int		casterSingleDraws;
	int		shadowVolumesBatched;	// volumes drawn in batches (RB_GLES3_DrawVolumeBatches)
	int		shadowVolumeCopies;		// static volumes copied into the batches' buffer (RB_GLES3_PoolShadowVolumes)
	int		interactionMicroSec;	// r_gles3ShowStats: what the views' lights took the back end's thread
};
extern gles3FrameStats_t gles3FrameStats;
extern gles3FrameStats_t gles3LastFrameStats;	// the last finished frame's (RB_GLES3_EndFrameStats)
// what the following draws are for; the category before
ID_INLINE int	RB_GLES3_DrawCategory( int category ) {
	const int previous = gles3FrameStats.category;
	gles3FrameStats.category = category;
	return previous;
}
// gles3_Targets.cpp: the surface whose clear waits for its first pass, and that clear made if the bound draw
// framebuffer is it
extern GLuint	gles3PendingClearFbo;
extern bool		gles3WindowClearPending;	// a frame drawn straight into the window: its clear waits too
extern bool		gles3RestartUnused;			// a capture's restart that nothing drew after yet (RB_GLES3_FrameRestart)
void			RB_GLES3_ClearPendingForDraw( void );
// before every draw (gles3_Geometry.cpp)
ID_INLINE void	RB_GLES3_CountDraw( int numIndexes ) {
	gles3RestartUnused = false;
	if ( gles3PendingClearFbo != 0 || gles3WindowClearPending ) {
		RB_GLES3_ClearPendingForDraw();
	}
	gles3FrameStats.draws[ gles3FrameStats.category ]++;
	gles3FrameStats.indexes[ gles3FrameStats.category ] += numIndexes;
}
// tr_backend.cpp's RB_SwapBuffers: the frame's line, then the counters start again
void			RB_GLES3_EndFrameStats( void );
void			RB_GLES3_EndFrameTrace( void );	// r_gles3PassTrace's frame, cut after the swap

/*
===============================================================================

	View helpers (gles3_Backend.cpp)

===============================================================================
*/
// the surface's space and scissor in GL; the MVP and modelview parms follow the space
void			RB_GLES3_SetSurfaceSpace( const drawSurf_t *surf );
void			RB_GLES3_SetScissor( const idScreenRect &rect );
void			RB_GLES3_EnterDepthHack( const viewEntity_t *space );
void			RB_GLES3_StageAlphaTest( const shaderStage_t *pStage, const float *regs );	// a stage's alphaTest as RP_ALPHA_TEST
void			RB_GLES3_LeaveDepthHack( const viewEntity_t *space );
void			RB_GLES3_SetSpaceMatrices( const viewEntity_t *space );

// the passes (gles3_Passes.cpp)
typedef bool ( *gles3SurfFilter_t )( const drawSurf_t *surf );
void			RB_GLES3_BeginDrawingView( void );
void			RB_GLES3_FillDepthBuffer( drawSurf_t **drawSurfs, int numDrawSurfs );
int				RB_GLES3_DrawShaderPasses( drawSurf_t **drawSurfs, int numDrawSurfs, gles3SurfFilter_t filter );
void			RB_GLES3_DrawInteractions( void );
void			RB_GLES3_LightScale( void );
void			RB_GLES3_FogAllLights( void );
void			RB_GLES3_RenderShaderPassesForSurf( const drawSurf_t *surf );
void			RB_GLES3_CaptureCurrentRender( void );
// the main scene's post process after the fog, before the post process stages (gles3_Post.cpp)
void			RB_GLES3_ScenePostProcess( bool endsView, bool currentRenderNext );
bool			RB_GLES3_PostStagesReadRender( drawSurf_t *const *drawSurfs, int numDrawSurfs );
bool			RB_GLES3_TakeCurrentRenderDrawn( void );
bool			RB_GLES3_CelWorldOutlineWaits( void );
bool			RB_GLES3_DebugToolsWanted( void );
bool			RB_GLES3_PostDepthReadWanted( void );
extern const emptyCommand_t *	gles3ViewNextCommand;		// what follows the view being drawn (gles3_Backend.cpp)
// whether the main 3D view draws into the HDR scene target: r_hdrSceneTarget with an effect that reads its range
bool			RB_GLES3_SceneTargetWanted( void );
void			RB_GLES3_PrepareSSAO( void );		// gles3_Post.cpp: the world depth and the occlusion, before the view's pass
// gles3_Post.cpp: the CRT program for a pass over the whole screen of a texture whose share of it is scaleS x scaleT,
// its parms set; NULL when r_crt draws nothing
gles3Program_t *RB_GLES3_CRTProgram( bool colorMapping, bool present, float scaleS, float scaleT );
// gles3_Post.cpp: r_postAA for the view drawing into the scene target, and its passes at the scene target's end
bool			RB_GLES3_SMAAWanted( const viewDef_t *view );
bool			RB_GLES3_SceneHDRWanted( void );
bool			RB_GLES3_SMAAWeights( GLuint sceneColor, const float transform[4], int width, int height );
void			RB_GLES3_SMAABlend( GLuint sceneColor, const float transform[4], int width, int height );
// gles3_Post.cpp: temporal AA and the presentation tail (SSR, SSGI) at the scene target's end
struct gles3TemporalImage_t {
	GLuint	texture;		// what the frame shows
	float	transform[4];	// its coordinates of view uv: xy scale, zw offset
	float	texelWidth;		// one texel of it in view uv
	float	texelHeight;
	float	sharpness;		// r_temporalAASharpness when it is temporal AA's history
	float	jitter[2];		// the view's jitter, taken back by a present of the unresolved scene
	bool	resolved;
};
bool			RB_GLES3_TemporalWanted( const viewDef_t *view );
bool			RB_GLES3_TemporalResolve( GLuint sceneColor, const float sceneTransform[4], int x, int y, int sceneWidth, int sceneHeight,
					int outputWidth, int outputHeight, gles3TemporalImage_t &out );
void			RB_GLES3_TemporalPresent( const gles3TemporalImage_t &image );
void			RB_GLES3_TemporalRelease( void );
void			RB_GLES3_Underwater( void );		// gles3_Post.cpp: the underwater view, after the glow
bool			RB_GLES3_SetCelParms( const drawSurf_t *surf );	// gles3_Cel.cpp: r_celShading's bands for a stock interaction
int				RB_GLES3_EnhancedVariant( void );		// gles3_Cel.cpp: r_enhancedMaterials' variant bit, its parms set
void			RB_GLES3_DrawShellEffects( drawSurf_t **drawSurfs, int numDrawSurfs );	// gles3_Cel.cpp: outlines, rim light, bright skin
void			RB_GLES3_PrepareCelWorldDepth( void );	// gles3_Post.cpp: the world alone, before the view's pass
void			RB_GLES3_CelWorldOutline( void );		// gles3_Post.cpp: the world's cel edges, after the bloom
int				RB_GLES3_LightShadowKind( const viewLight_t *vLight );	// gles3_Shadows.cpp: 0 none, 1 projected, 2 point
// gles3_Post.cpp: the volumetric lighting's marches before the view's pass, its composites before and after the fog
void			RB_GLES3_PrepareVolumetric( void );
void			RB_GLES3_VolumetricComposite( void );
void			RB_GLES3_VolumetricCompositeFog( void );
void			RB_GLES3_EndViewTargets( void );		// gles3_Post.cpp: the view's shared world depth back to the pool
bool			RB_GLES3_SceneTemporalActive( void );		// gles3_Targets.cpp: the scene target ends through the temporal tail
bool			R_GLES3_FloatFrameAvailable( void );
bool			R_GLES3_PackedFloatTargetAvailable( void );
void			R_GLES3_RefusePackedFloatTarget( void );
void			RB_GLES3_PostAgeHeldTargets( void );	// gles3_Post.cpp, once a frame
void			RB_GLES3_AgeShadowAtlases( void );		// gles3_Shadows.cpp, once a frame
bool			R_GLES3_FloatFrameKnownAvailable( void );	// no GL: any thread
// the HDR scene target (gles3_Targets.cpp): the main 3D view into it, its region into the frame at the view's end
bool			RB_GLES3_BeginSceneTarget( void );
void			RB_GLES3_EndSceneTarget( void );
void			RB_GLES3_EndFrameTail( void );
bool			RB_GLES3_ScaledSceneTargetWanted( const viewDef_t *view );
void			RB_GLES3_BeginScaledSubviewScene( void );	// gles3_Targets.cpp: a scaled view's target begun at its subviews	// gles3_Targets.cpp: a scaled main view's own target				// gles3_Targets.cpp: SSR / SSGI without temporal AA, resolved in the frame
void			RB_GLES3_TemporalResolveInto( GLuint sceneColor, const float sceneTransform[4], int width, int height );	// gles3_Post.cpp
bool			RB_GLES3_SceneTargetActive( void );
// the colour format the view draws into, 0 without the frame target; a region of it into a texture at its corner
GLenum			RB_GLES3_FrameColorFormat( void );
// the colour texture the view draws into when it is the attachment itself (no samples): read in place, 0 otherwise
GLuint			RB_GLES3_FrameColorInPlace( int &width, int &height );
// the last draws of a frame go straight into the window (gles3_Targets.cpp's "The frame in the window")
bool			RB_GLES3_FrameCanMoveToWindow( void );
void			RB_GLES3_MoveFrameToWindow( bool depthRead );
bool			RB_GLES3_FrameCanResolveToWindowFetch( void );
bool			RB_GLES3_ResolveFrameToWindowFetch( void );
void			RB_GLES3_DiscardFrameDepth( void );
bool			RB_GLES3_ViewCoversFrame( const viewDef_t *view );
GLuint			RB_GLES3_FrameColorResolved( int &width, int &height );
GLuint			RB_GLES3_FrameDepthTexture( void );
bool			RB_GLES3_FrameFreshColor( GLuint &replaced, bool read );
bool			RB_GLES3_BeginCurrentRenderTarget( int width, int height );
void			RB_GLES3_EndCurrentRenderTarget( void );
void			RB_GLES3_PostReadDepthFrom( GLuint texture );
// EXT_shader_framebuffer_fetch: 1 coherent, 2 the non-coherent one (glFramebufferFetchBarrierEXT before a read), 0 none
int				R_GLES3_FramebufferFetchMode( void );
bool			RB_GLES3_CopyFrameToTexture( GLuint texture, int x, int y, int width, int height );
void			RB_GLES3_CaptureCurrentDepth( void );
// a colour over the viewport, the current GL_State's blend
void			RB_GLES3_FillViewport( const float color[4] );

// PREY's ARB programs through their GLSL rewrites (gles3_MaterialPrograms.cpp); false: not drawn
bool			RB_GLES3_DrawProgramStage( const drawSurf_t *surf, const shaderStage_t *pStage, int stageNum );
bool			RB_GLES3_DrawBumpyReflectionStage( const drawSurf_t *surf, const shaderStage_t *pStage );
bool			RB_GLES3_DrawInteractionProgramStage( const drawInteraction_t *din, const shaderStage_t *surfaceStage,
					const float *surfaceRegs, const float lightColor[4] );

/*
===============================================================================

	Render targets (gles3_Targets.cpp)

===============================================================================
*/
struct gles3TargetDesc_t {
	bool	renderbuffer;		// else a 2D texture of one level
	int		width;
	int		height;
	GLenum	internalFormat;
	int		samples;			// renderbuffers: multisampled storage
	bool	msrtt;				// renderbuffers: EXT_multisampled_render_to_texture's storage (samples on the tile)
	bool	linear;				// textures: linear filtering (depth formats are always nearest)
	int		tileSamples;		// textures: the samples on the tile they are drawn with (EXT_multisampled_render_to_texture),
								// 0 none. Part of the pool's key: a texture drawn with 4 samples on the tile came back for
								// 2 (r_multiSamples changed in the menu) and the vivo's Adreno 830 under ANGLE (the
								// driver's VK_EXT_multisampled_render_to_single_sampled) drew the whole screen into garbage
};
// a texture or renderbuffer of the description, made on first use, held until released
GLuint			R_GLES3_AcquireTarget( const gles3TargetDesc_t &desc, const char *owner );
void			R_GLES3_ReleaseTarget( GLuint name, bool renderbuffer );
// the retained interface's capture of the whole window, read from the frame itself instead of a copy (gles3_Targets.cpp)
GLuint			RB_GLES3_BackdropTexture( const idImage *image );
void			RB_GLES3_CopyBackdrop( void );
GLuint			RB_GLES3_BeginFrameOverwrite( bool readsBackdrop );
void			RB_GLES3_EndFrameOverwrite( GLuint replaced );
bool			RB_GLES3_SurfaceCoversFrame( const drawSurf_t *surf );
int64			R_GLES3_TargetPoolBytes( void );	// what the pool takes now (gles3_Targets.cpp)
void			R_GLES3_Targets_Init( void );
void			R_GLES3_Targets_PurgeGL( void );
void			R_GLES3_Targets_Shutdown( void );

// the frame target that stands in for the window, or the window itself when the frame needs nothing of it
bool			RB_GLES3_BeginFrame( GLenum drawBuffer, const emptyCommand_t *frameCommands );
bool			RB_GLES3_WindowFrameActive( void );
bool			RB_GLES3_ColorMapWindowInPlace( float brightness, float gamma );
// gles3_Post.cpp: what of the post process needs the frame target, for every view / for this one
bool			RB_GLES3_PostNeedsFrameTarget( void );
bool			RB_GLES3_PostViewNeedsFrameTarget( const viewDef_t *view );
bool			RB_GLES3_PresentFrame( void );
bool			RB_GLES3_FramePresentedOpaque( void );
bool			RB_GLES3_FrameTargetActive( void );
void			RB_GLES3_NoteFrameSubview( int x1, int y1, int x2, int y2 );	// a subview drawn into the frame (a mirror)
int				RB_GLES3_FrameSamples( void );
GLuint			RB_GLES3_FrameFramebuffer( void );
// the frame's and a capture's clear wait for their first pass: a draw, clear, copy or read of them (RB_GLES3_CountDraw
// runs before every draw)
void			RB_GLES3_ClearPendingSurface( void );
void			RB_GLES3_ClearPendingForPass( void );		// a view's start, RC_CLEAR_RENDERTARGET
// tr_backend.cpp's command loop: the capture targets begun and ended; a view's end: its depth given up
void			RB_GLES3_BeforeBackEndCommand( const emptyCommand_t *cmd );
void			RB_GLES3_DiscardViewDepth( const emptyCommand_t *next );
void			RB_GLES3_BeforeRenderTexture( const emptyCommand_t *next );	// RC_SET_RENDERTEXTURE away from the frame
// the view whose surface (the frame, a capture) a view draws into: through its skybox and direct subview links
const viewDef_t *R_GLES3_SurfaceRoot( const viewDef_t *view );
// gles3_Backend.cpp: the views drawn into one surface run their own passes before the first of them draws
void			RB_GLES3_PrepareViewGroup( const emptyCommand_t *cmd );
// reads of the frame
bool			RB_GLES3_CopyFrameToImage( idImage *image, int x, int y, int width, int height, int cubeFace );
bool			RB_GLES3_CopyFrameDepthToImage( idImage *image, int x, int y, int width, int height );
// _currentRender / _currentDepth as the frame's pass stored them at this point, its pass going on in fresh targets
// (no copy, nothing loaded); false: copy them
bool			RB_GLES3_FrameRestartForCapture( void );
// the view's surface goes on from that texture (the post chain's _currentRender) and its stored depth: nothing loaded
bool			RB_GLES3_FrameRestartFrom( GLuint texture );
// a fresh colour and depth of the surface for the post chain's last effect, the old depth drawn in: nothing loaded
bool			RB_GLES3_FrameFreshColorDepth( GLuint &replaced, GLuint &replacedDepth, bool scaledView = false );
bool			RB_GLES3_ScaledViewOwnsFrame( const viewDef_t *view );
// around the captures of a view's post process stages (its last): they may move the frame into the window
void			RB_GLES3_FrameFinalCaptures( bool final );
// between the material passes and the cel outline shells the stencil they wrote is read on: no restart there
void			RB_GLES3_FrameStencilKept( bool kept );
// the texture that stands for an image this frame (the restart's _currentRender / _currentDepth), else 0
GLuint			RB_GLES3_ImageAlias( const idImage *image );
void			RB_GLES3_FrameSamplesEndAtCapture( void );
bool			RB_GLES3_SceneDepthCopied( void );	// the scene's end copied its depth out before discarding its samples
void			RB_GLES3_CopyRender( const copyRenderCommand_t *cmd );
void			RB_GLES3_ResolveSceneResolutionScale( void );

// shadow maps (gles3_Shadows.cpp): every map of the view drawn before it, in one atlas pass
void			RB_GLES3_ShadowAtlasPass( void );
// a view's maps put aside after its atlas pass and put back before it draws (RB_GLES3_PrepareViewGroup)
int				RB_GLES3_ShadowStashCapacity( void );
bool			RB_GLES3_ShadowStashView( void );
void			RB_GLES3_ShadowRestoreView( const viewDef_t *view );
void			RB_GLES3_ShadowStashesEnd( void );
// the light has a map this view; false: its shadows are the stencil volumes'
bool			RB_GLES3_LightShadowMapped( const viewLight_t *vLight );
// the map of the light's receivers of that ownership bound (unit 8) and its parms set; the program variant bits
int				RB_GLES3_BindLightShadowMap( const viewLight_t *vLight, bool localReceivers );
// the light instances' (gles3_Passes.cpp): a mapped light whose receivers they can draw, its maps (2: the local receivers
// have one of their own), and what RB_GLES3_BindLightShadowMap sets as parms, as vec4s after the light's own in u_lights
// (gles3_ShadowGLSL.h's order), the world's rows among them; its variant bits, its atlas
static const int GLES3_LIGHT_SHADOW_DATA_MAX = 30;
struct gles3LightShadowTextures_t {
	GLuint	atlas;			// unit 8, compared
	int		raw;			// unit 15 the same atlas without the compare (PCSS)
};
bool			RB_GLES3_LightShadowInstanceable( const viewLight_t *vLight );
int				RB_GLES3_LightShadowMaps( const viewLight_t *vLight );
int				RB_GLES3_LightShadowData( const viewLight_t *vLight, bool localReceivers, float *data, int &vec4s,
					gles3LightShadowTextures_t &textures );
void			RB_GLES3_BindLightShadowTextures( const gles3LightShadowTextures_t &textures );
int				RB_GLES3_ShadowDebugMode( void );
// r_shadowMapDebugOverlay (draw_arb2.cpp's RB_ShadowMapDebugOverlayDraw): the light the overlay shows, r_singleLight's
// or the view's largest mapped one, its tiles in its atlas and the stats lines
struct gles3ShadowOverlay_t {
	bool		valid;
	bool		point;
	GLuint		atlas;
	int			tiles;				// the cascades, or the six faces
	int			atlasDiv;			// tiles per row of the panel
	float		rect[6][4];			// each tile's rectangle of the atlas (min, max)
	char		lines[4][96];
};
void			RB_GLES3_ShadowOverlayInfo( gles3ShadowOverlay_t &overlay );
GLuint			RB_GLES3_ShadowRawSamplerObject( void );
void			RB_GLES3_RestoreViewProjection( void );
int				RB_GLES3_ShadowDebugReason( float reason );
// the surface's localized shadow rows, after RB_GLES3_BindLightShadowMap
void			RB_GLES3_SetSurfaceShadowRows( const viewEntity_t *space );
// the shadow variant bits of the interaction being drawn, its rows set for the space (gles3_Passes.cpp)
int				RB_GLES3_InteractionShadowVariant( const viewEntity_t *space );
// the projected rows of the bound map unlocalized (an instanced interaction draw's)
void			RB_GLES3_SetWorldShadowRows( void );
// an instanced interaction's light and view parms, the world's (gles3_Passes.cpp)
void			RB_GLES3_SetInstancedInteractionParms( const drawInteraction_t *din );
void			R_GLES3_Shadows_PurgeGL( void );
void			R_GLES3_Shadows_Shutdown( void );

// the interactions of the lights without stencil shadows, many lights and surfaces a draw (gles3_LightBatch.cpp), and
// whether one of a light's surfaces was drawn there
void			RB_GLES3_DrawLightInstances( void );
bool			RB_GLES3_SurfaceDrawnByLightInstances( const drawSurf_t *surf );
void			R_GLES3_LightBatch_Shutdown( void );
// what they share with the per light draws (gles3_Passes.cpp)
bool			RB_GLES3_OffscreenView( void );
void			RB_GLES3_LightScissorRect( const idScreenRect &rect, float out[4] );
bool			RB_GLES3_GroupableSurf( const drawSurf_t *surf, bool polygonOffset = false );
bool			RB_GLES3_MaterialHasInteractionPrograms( const idMaterial *material );
int				RB_GLES3_ComparePointers( const void *a, const void *b );
void			RB_GLES3_SetInstancesSpace( void );
void			RB_GLES3_SetInteractionShadows( const viewLight_t *vLight, bool localReceivers, bool mapped, float reason );
void			RB_GLES3_BindInteractionImage( int unit, idImage *image );
void			RB_GLES3_DrawInteraction( const drawInteraction_t *din );
extern const shaderStage_t *	gles3DecomposedLightStage;
extern float	gles3DecomposedDiffuse[3];
extern float	gles3DecomposedSpecular[3];
void			RB_GLES3_DecomposeInteractions( const drawSurf_t *surf, const viewLight_t *vLight,
					void ( *DrawInteraction )( const drawInteraction_t * ) );
void			RB_GLES3_BakeTextureMatrixIntoTexgen( idPlane lightProject[3], const float *textureMatrix );
// the location of a program's u_slots array, -1 without one
GLint			R_GLES3_ProgramSlotsLocation( gles3Program_t *program );

// PREY's glow (gles3_Glow.cpp): the glow view drawn small and blurred before the view's pass, added over the view
// after its post process stages
void			RB_GLES3_GlowPrepare( void );
void			RB_GLES3_GlowOverlay( void );
// a view drawn into a target of its own of width x height (the glow's): no view scissors
void			RB_GLES3_BeginOffscreenView( int width, int height, bool clearColor, bool batched = false );
void			RB_GLES3_EndOffscreenView( void );

// RenderSystem_init.cpp
void			R_PublishMainSceneSamples( int samples );
void			R_CountMSAAResolve( bool depth );

#endif /* OPR06_GLES3 */

#endif /* __GLES3_LOCAL_H__ */
