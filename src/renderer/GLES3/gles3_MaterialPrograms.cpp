// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	Material programs: the ARB vertex / fragment programs materials name
	("program heatHaze.vfp", PREY's interaction stages), drawn through their
	GLSL ES 3.20 rewrites (gles3_MaterialShaders.cpp), bound as the ARB2 path
	binds the originals (draw_common.cpp's RB_STD_T_RenderShaderPasses for
	material stages, draw_arb2.cpp's RB_ARB2_DrawShaderInteraction for
	interaction stages).

	The registry follows upstream's GLES module (GLES/gles_Backend.cpp): a
	name gets a non-zero handle whether or not a rewrite exists -- idMaterial
	keeps a stage's newShaderStage_t only for a non-zero handle, and a stage
	that lost it would be drawn as an ordinary textured stage (opaque black
	quads where a heat haze samples _currentRender). A fragment program that
	samples the light's falloff and projection (texture[2] and texture[3]) is
	an interaction program (SL_INTERACTION), as draw_arb2.cpp classifies it.

	The programs PREY's packs have and its materials name are all rewritten;
	a name without one (colorMatrix.vfp, screenBlur.vfp: in no pack, so no
	retail renderer drew them either) is skipped and named once in the log.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"

/*
===============================================================================

	The names

===============================================================================
*/

static const int GLES3_MAX_MATERIAL_PROGRAMS = 256;
static char gles3MaterialProgramNames[ GLES3_MAX_MATERIAL_PROGRAMS ][ MAX_OSPATH ];
static bool gles3MaterialProgramInteractionScanned[ GLES3_MAX_MATERIAL_PROGRAMS ];
static bool gles3MaterialProgramInteraction[ GLES3_MAX_MATERIAL_PROGRAMS ];
static bool gles3MaterialProgramReported[ GLES3_MAX_MATERIAL_PROGRAMS ];
static int gles3NumMaterialPrograms = 0;

int R_FindARBProgram( unsigned int target, const char *program ) {
	( void )target;
	if ( program == NULL || program[0] == '\0' ) {
		return 0;
	}
	for ( int i = 0; i < gles3NumMaterialPrograms; i++ ) {
		if ( idStr::Icmp( gles3MaterialProgramNames[i], program ) == 0 ) {
			return i + 1;	// 1-based: 0 is "no program" to the material parser
		}
	}
	if ( gles3NumMaterialPrograms >= GLES3_MAX_MATERIAL_PROGRAMS ) {
		return 0;
	}
	idStr::Copynz( gles3MaterialProgramNames[ gles3NumMaterialPrograms ], program, sizeof( gles3MaterialProgramNames[0] ) );
	gles3NumMaterialPrograms++;
	return gles3NumMaterialPrograms;
}

static const char *R_GLES3_MaterialProgramName( int ident ) {
	if ( ident <= 0 || ident > gles3NumMaterialPrograms ) {
		return NULL;
	}
	return gles3MaterialProgramNames[ ident - 1 ];
}

/*
===============================================================================

	The rewrites

===============================================================================
*/

enum gles3MaterialProgramKind_t {
	GLES3_MATERIAL_STAGE,			// a vertex and fragment program of a material stage
	GLES3_INTERACTION_STAGE,		// a fragment program of an interaction stage (texture[2] and texture[3])
	GLES3_INTERACTION_VERTEX		// a vertex program for interaction fragment programs
};

struct gles3MaterialProgramDef_t {
	const char *				name;
	gles3MaterialProgramKind_t	kind;
	gles3ProgramId_t			program;
	int							variant;
	bool						depthReject;	// the heat haze's scene depth test applies
};

static const gles3MaterialProgramDef_t gles3MaterialProgramDefs[] = {
	{ "heatHaze.vfp",					GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_HEATHAZE,			0, true },
	{ "heatHazeWithMask.vfp",			GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_HEATHAZE,			GLES3_VAR_PROGRAM_A, true },
	{ "heatHazeWithMaskAndVertex.vfp",	GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_HEATHAZE,			GLES3_VAR_PROGRAM_A | GLES3_VAR_PROGRAM_B, true },
	{ "distort.vfp",					GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_DISTORT,				0, true },
	{ "refraction.vfp",					GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_REFRACTION,			0, false },
	{ "liquid.vfp",						GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_LIQUID,				0, false },
	{ "membrane.vfp",					GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_MEMBRANE,			0, false },
	{ "bumpyEnvironment.vfp",			GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_BUMPY_ENVIRONMENT,	0, false },
	{ "depthSprite.vfp",				GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_DEPTH_SPRITE,		0, false },
	{ "screenEffect.vfp",				GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_SCREEN_EFFECT,		0, false },
	{ "radialBlur.vfp",					GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_RADIAL_BLUR,			0, false },
	{ "screenProcess.vfp",				GLES3_MATERIAL_STAGE,		GLES3_PROG_MAT_SCREEN_PROCESS,		0, false },
	{ "skin.vfp",						GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_SKIN,				0, false },
	{ "interactionMasked.vfp",			GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_MASKED,				0, false },
	{ "cloth.vfp",						GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_CLOTH,				0, false },
	{ "hair.vfp",						GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_HAIR,				0, false },
	{ "parallaxExp.vfp",				GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_PARALLAX_EXP,		0, false },
	{ "deformInteraction.vfp",			GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_DEFORM,				0, false },
	{ "parallax.vfp",					GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_PARALLAX,			0, false },
	{ "interactionexp.vfp",				GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_EXP,					0, false },
	{ "atmosphere.vfp",					GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_ATMOSPHERE,			0, false },
	{ "interactionLiquid.vfp",			GLES3_INTERACTION_STAGE,	GLES3_PROG_INT_LIQUID,				0, false },
	{ "vertexScale.vp",					GLES3_INTERACTION_VERTEX,	GLES3_PROG_INT_SKIN,				GLES3_VAR_PROGRAM_D, false },
};

static const gles3MaterialProgramDef_t *R_GLES3_FindMaterialProgramDef( const char *name ) {
	if ( name == NULL ) {
		return NULL;
	}
	idStr file = name;
	file.BackSlashesToSlashes();
	file.StripPath();
	for ( int i = 0; i < static_cast<int>( sizeof( gles3MaterialProgramDefs ) / sizeof( gles3MaterialProgramDefs[0] ) ); i++ ) {
		if ( file.Icmp( gles3MaterialProgramDefs[i].name ) == 0 ) {
			return &gles3MaterialProgramDefs[i];
		}
	}
	return NULL;
}

// whether this backend draws the program: a GLSL rewrite of it exists
static bool R_GLES3_MaterialProgramImplemented( const char *name ) {
	return R_GLES3_FindMaterialProgramDef( name ) != NULL;
}

bool R_IsARBProgramValid( unsigned int target, unsigned int ident ) {
	( void )target;
	const char *name = R_GLES3_MaterialProgramName( static_cast<int>( ident ) );
	return name != NULL && R_GLES3_MaterialProgramImplemented( name );
}

// draw_arb2.cpp's classification, from the source: a fragment program reading texture[2] and texture[3]
static bool R_GLES3_ProgramSourceUsesInteractionInputs( const char *program ) {
	idStr fullPath = "glprogs/";
	fullPath += program;
	fullPath.BackSlashesToSlashes();
	char *fileBuffer = NULL;
	if ( fileSystem->ReadFile( fullPath.c_str(), reinterpret_cast<void **>( &fileBuffer ), NULL ) < 0 || fileBuffer == NULL ) {
		// no file: the rewrite's own kind
		const gles3MaterialProgramDef_t *def = R_GLES3_FindMaterialProgramDef( program );
		return def != NULL && def->kind == GLES3_INTERACTION_STAGE;
	}
	const char *start = strstr( fileBuffer, "!!ARBfp" );
	const char *end = start != NULL ? strstr( start, "END" ) : NULL;
	idStr normalized;
	if ( start != NULL && end != NULL ) {
		bool inComment = false;
		for ( const char *cursor = start; cursor < end + 3; cursor++ ) {
			const char c = *cursor;
			if ( c == '\r' || c == '\n' ) {
				inComment = false;
				continue;
			}
			if ( inComment ) {
				continue;
			}
			if ( c == '#' ) {
				inComment = true;
				continue;
			}
			if ( c == ' ' || c == '\t' ) {
				continue;
			}
			normalized.Append( static_cast<char>( tolower( static_cast<unsigned char>( c ) ) ) );
		}
	}
	fileSystem->FreeFile( fileBuffer );
	return strstr( normalized.c_str(), "texture[2]" ) != NULL && strstr( normalized.c_str(), "texture[3]" ) != NULL;
}

bool R_ARBProgramUsesInteractionInputs( unsigned int target, const char *program ) {
	if ( target != GL_FRAGMENT_PROGRAM_ARB || program == NULL || program[0] == '\0' ) {
		return false;
	}
	const int handle = R_FindARBProgram( target, program );
	if ( handle <= 0 || handle > gles3NumMaterialPrograms ) {
		return false;
	}
	const int slot = handle - 1;
	if ( !gles3MaterialProgramInteractionScanned[slot] ) {
		gles3MaterialProgramInteraction[slot] = R_GLES3_ProgramSourceUsesInteractionInputs( program );
		gles3MaterialProgramInteractionScanned[slot] = true;
	}
	return gles3MaterialProgramInteraction[slot];
}

static void R_GLES3_ReportMissingProgram( int ident ) {
	const char *name = R_GLES3_MaterialProgramName( ident );
	if ( name == NULL || gles3MaterialProgramReported[ ident - 1 ] ) {
		return;
	}
	gles3MaterialProgramReported[ ident - 1 ] = true;
	common->Printf( "GLES3: material program %s has no GLSL rewrite: its stages are not drawn\n", name );
}

/*
===============================================================================

	Material stages

===============================================================================
*/

static void R_GLES3_SetLocals( gles3RenderParm_t first, int count, const int ( *parms )[4], int numParms, const float *regs ) {
	for ( int i = 0; i < count; i++ ) {
		if ( i < numParms ) {
			R_GLES3_SetParm( static_cast<gles3RenderParm_t>( first + i ), regs[ parms[i][0] ], regs[ parms[i][1] ],
				regs[ parms[i][2] ], regs[ parms[i][3] ] );
		} else {
			R_GLES3_SetParm( static_cast<gles3RenderParm_t>( first + i ), 0.0f, 0.0f, 0.0f, 0.0f );
		}
	}
}

// RB_SetProgramEnvironment's: the view's share of _currentRender, fragment positions to 0..1
static void RB_GLES3_SetScreenEnvironment( void ) {
	const int width = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
	const int height = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
	const idImage *currentRender = globalImages->currentRenderImage;
	const float imageWidth = currentRender != NULL && currentRender->GetOpts().width > 0
		? static_cast<float>( currentRender->GetOpts().width ) : static_cast<float>( width );
	const float imageHeight = currentRender != NULL && currentRender->GetOpts().height > 0
		? static_cast<float>( currentRender->GetOpts().height ) : static_cast<float>( height );
	R_GLES3_SetParm( RP_ENV_0, width / imageWidth, height / imageHeight, 0.0f, 1.0f );
	R_GLES3_SetParm( RP_ENV_1, 1.0f / width, 1.0f / height, 0.0f, 1.0f );
}

static void RB_GLES3_SetLocalViewOrigin( const viewEntity_t *space ) {
	idVec3 local;
	R_GlobalPointToLocal( space->modelMatrix, backEnd.viewDef->renderView.vieworg, local );
	R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, local.x, local.y, local.z, 1.0f );
}

// the heat haze's test against the scene depth (ARBHeatHazeDepthReject.h): PROGRAM_C, the depth on unit 7
static int RB_GLES3_PrepareDepthReject( void ) {
	if ( R_HeatHazeDepthRejectCaptures() && !backEnd.currentDepthCopied ) {
		RB_GLES3_CaptureCurrentDepth();
	}
	idImage *depth = globalImages->currentDepthImage;
	if ( !R_HeatHazeDepthRejectEnabled() || !backEnd.currentDepthCopied || depth == NULL || !depth->IsLoaded()
			|| depth->GetOpts().format != FMT_DEPTH_STENCIL || depth->GetOpts().width <= 0 || depth->GetOpts().height <= 0 ) {
		return 0;
	}
	const int width = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
	const int height = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
	GL_SelectTexture( 7 );
	depth->Bind();
	R_GLES3_SetParm( RP_HAZE_DEPTH, static_cast<float>( width ) / depth->GetOpts().width,
		static_cast<float>( height ) / depth->GetOpts().height, 0.0f, 0.0f );
	return GLES3_VAR_PROGRAM_C;
}

/*
===============================================================================

	The retained interface's GLSL stages

	Its materials (idMaterial::SetDefaultText's _retained*) name GLSL programs of
	the desktop GL; these are their rewrites (gles3_MaterialShaders.cpp). No
	other material of PREY's names one the backend needs: the mod's post process
	stages (materials/postprocess_openq4.mtr) are passes of gles3_Post.cpp.

===============================================================================
*/

struct gles3InterfaceProgramDef_t {
	const char *		name;
	gles3ProgramId_t	program;
	bool				covers;		// reading the window's capture into the frame, it writes the whole of it (RetainedUI.cpp's direct passes)
	bool				fills;		// into a render texture of the interface's, it writes the whole of that: nothing of it is loaded
};

static const gles3InterfaceProgramDef_t gles3InterfaceProgramDefs[] = {
	{ "glsl/retained_blur.glsl",		GLES3_PROG_UI_BLUR,				false,	false },
	{ "glsl/retained_streak.glsl",		GLES3_PROG_UI_STREAK,			false,	false },
	{ "glsl/retained_glitch.glsl",		GLES3_PROG_UI_GLITCH,			true,	false },
	{ "glsl/retained_death.glsl",		GLES3_PROG_UI_DEATH,			true,	false },
	{ "glsl/retained_wake.glsl",		GLES3_PROG_UI_WAKE,				true,	false },
	{ "glsl/retained_linear_mask.glsl",	GLES3_PROG_UI_LINEAR_MASK,		false,	false },
	{ "_retained/modelResolve",			GLES3_PROG_UI_MODEL_RESOLVE,	false,	true },
	// the soft focus made for the tile (DrawTiledSoftBackdrop)
	{ "glsl/retained_tile_shrink.glsl",	GLES3_PROG_UI_SHRINK,			false,	true },
	{ "glsl/retained_tile_blur.glsl",	GLES3_PROG_UI_BLUR,				false,	true },
	{ "glsl/retained_tile_result.glsl",	GLES3_PROG_UI_SOFT_RESULT,		false,	false },
};

static const gles3InterfaceProgramDef_t *R_GLES3_FindInterfaceProgramDef( const newShaderStage_t *stage ) {
	if ( stage == NULL || !stage->glslProgram ) {
		return NULL;
	}
	for ( int i = 0; i < static_cast<int>( sizeof( gles3InterfaceProgramDefs ) / sizeof( gles3InterfaceProgramDefs[0] ) ); i++ ) {
		if ( idStr::Icmp( stage->glslProgramName, gles3InterfaceProgramDefs[i].name ) == 0 ) {
			return &gles3InterfaceProgramDefs[i];
		}
	}
	return NULL;
}

/*
====================
RB_GLES3_DrawInterfaceStage

One fullscreen pass of the interface: its shaderParm in rp_user0, its images on the units in order. A pass that reads the
window's capture reads the frame itself (RB_GLES3_BackdropTexture: nothing was copied). One that also writes the whole
window writes it into a fresh colour attachment, the one it reads taken off the frame: no copy of the screen, and the new
pass loads nothing.
====================
*/
static bool RB_GLES3_DrawInterfaceStage( const drawSurf_t *surf, const shaderStage_t *pStage ) {
	const newShaderStage_t *newStage = pStage->newStage;
	const gles3InterfaceProgramDef_t *def = R_GLES3_FindInterfaceProgramDef( newStage );
	gles3Program_t *program = def != NULL ? R_GLES3_Program( def->program, 0 ) : NULL;
	if ( program == NULL ) {
		return false;
	}
	const float *regs = surf->shaderRegisters;
	float parms[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	if ( newStage->numShaderParms > 0 ) {
		for ( int i = 0; i < newStage->shaderParmNumRegisters[0] && i < 4; i++ ) {
			parms[i] = regs[ newStage->shaderParmRegisters[0][i] ];
		}
	}
	const idImage *source = newStage->numShaderTextures > 0 ? newStage->shaderTextureImages[0] : NULL;
	const bool readsBackdrop = RB_GLES3_BackdropTexture( source ) != 0;
	const bool intoFrame = backEnd.renderTexture == NULL;
	// (the soft focus' result says itself that it covers the window; the view and the surface's scissor over all of the
	// frame as well: the pass goes into a fresh colour attachment, a pixel it leaves would show what the pool's texture
	// held, a frame of another time)
	const bool covers = intoFrame && ( def->program == GLES3_PROG_UI_SOFT_RESULT ? parms[3] > 0.5f : def->covers && readsBackdrop )
		&& RB_GLES3_SurfaceCoversFrame( surf );
	GLuint replaced = 0;
	if ( covers ) {
		replaced = RB_GLES3_BeginFrameOverwrite( readsBackdrop );
	} else if ( intoFrame && readsBackdrop ) {
		RB_GLES3_CopyBackdrop();		// a part of the frame drawn out of the frame: a copy after all
	}
	if ( !intoFrame && def->fills ) {
		static const GLenum color[1] = { GL_COLOR_ATTACHMENT0 };
		glInvalidateFramebuffer( GL_FRAMEBUFFER, 1, color );
	}
	const GLuint backdrop = RB_GLES3_BackdropTexture( source );
	for ( int i = newStage->numShaderTextures - 1; i >= 0; i-- ) {
		GL_SelectTexture( i );
		if ( i == 0 && backdrop != 0 ) {
			R_BindTextureForDirectAccess( GL_TEXTURE_2D, backdrop );
		} else if ( newStage->shaderTextureImages[i] != NULL ) {
			newStage->shaderTextureImages[i]->Bind();
		}
	}
	R_GLES3_SetParm( RP_USER_0, parms );
	GL_State( pStage->drawStateBits );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( surf->geo );
	GL_SelectTexture( 0 );
	if ( covers ) {
		RB_GLES3_EndFrameOverwrite( replaced );
	}
	return true;
}

/*
====================
RB_GLES3_DrawProgramStage

A material stage with programs of its own (RB_STD_T_RenderShaderPasses'
newStage path): the vertex parms are the vertex program's locals and, when the
stage has no fragment parms, the fragment program's too; fragment map n is on
unit n. False: the stage has no rewrite and was not drawn.
====================
*/
bool RB_GLES3_DrawProgramStage( const drawSurf_t *surf, const shaderStage_t *pStage, int stageNum ) {
	const newShaderStage_t *newStage = pStage->newStage;
	if ( newStage == NULL ) {
		return false;
	}
	if ( newStage->glslProgram ) {
		return RB_GLES3_DrawInterfaceStage( surf, pStage );
	}
	const int ident = newStage->fragmentProgram != 0 ? newStage->fragmentProgram : newStage->vertexProgram;
	const gles3MaterialProgramDef_t *def = R_GLES3_FindMaterialProgramDef( R_GLES3_MaterialProgramName( ident ) );
	if ( def == NULL || def->kind != GLES3_MATERIAL_STAGE ) {
		R_GLES3_ReportMissingProgram( ident );
		return false;
	}
	const float *regs = surf->shaderRegisters;
	int variant = def->variant;

	R_GLES3_SetLocals( RP_VERTEX_PARM_0, 2, newStage->vertexParms, newStage->numVertexParms, regs );
	if ( newStage->numFragmentParms > 0 ) {
		R_GLES3_SetLocals( RP_USER_0, 8, newStage->fragmentParms, newStage->numFragmentParms, regs );
	} else {
		R_GLES3_SetLocals( RP_USER_0, 8, newStage->vertexParms, newStage->numVertexParms, regs );
	}
	RB_GLES3_SetScreenEnvironment();
	RB_GLES3_SetLocalViewOrigin( surf->space );

	if ( def->depthReject ) {
		variant |= RB_GLES3_PrepareDepthReject();
	}
	if ( newStage->numFragmentProgramImages > 1 ) {
		variant |= R_GLES3_NormalMapVariant( newStage->fragmentProgramImages[1] );
	}
	if ( pStage->hasAlphaTest ) {
		variant |= GLES3_VAR_ALPHA_TEST;
		RB_GLES3_StageAlphaTest( pStage, regs );
	}
	gles3Program_t *program = R_GLES3_Program( def->program, variant );
	if ( program == NULL ) {
		return false;
	}

	for ( int i = 0; i < newStage->numFragmentProgramImages && i < MAX_MULTITEXTURE_UNITS; i++ ) {
		if ( newStage->fragmentProgramImages[i] != NULL ) {
			GL_SelectTexture( i );
			newStage->fragmentProgramImages[i]->Bind();
		}
	}

	// the decal's baked stage colours in place of the vertices'
	const bool decalStream = surf->decalColorCache != NULL && stageNum >= 0 && stageNum < surf->decalColorStageCount
		&& surf->decalColorStride > 0 && RB_GLES3_BindDecalColors( surf, stageNum );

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
	if ( decalStream ) {
		RB_GLES3_RestoreColorStream();
	}
	GL_SelectTexture( 0 );
	return true;
}

/*
====================
RB_GLES3_DrawBumpyReflectionStage

A "texgen reflect" stage of a material with a bump map: draw_common.cpp draws
those through bumpyEnvironment.vfp, the stage's cube map on unit 0 and the
material's bump map on unit 1. False: drawn the plain way.
====================
*/
bool RB_GLES3_DrawBumpyReflectionStage( const drawSurf_t *surf, const shaderStage_t *pStage ) {
	const shaderStage_t *bumpStage = surf->material->GetBumpStage();
	if ( bumpStage == NULL || bumpStage->texture.image == NULL || pStage->texture.image == NULL ) {
		return false;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_MAT_BUMPY_ENVIRONMENT, R_GLES3_NormalMapVariant( bumpStage->texture.image ) );
	if ( program == NULL ) {
		return false;
	}
	RB_GLES3_SetLocalViewOrigin( surf->space );
	R_GLES3_SetParm( RP_VERTEX_PARM_1, 0.0f, 0.0f, 0.0f, 0.0f );
	GL_SelectTexture( 1 );
	bumpStage->texture.image->Bind();
	GL_SelectTexture( 0 );
	RB_BindVariableStageImage( &pStage->texture, surf->shaderRegisters );
	GL_State( pStage->drawStateBits );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( surf->geo );
	return true;
}

/*
===============================================================================

	Interaction stages

===============================================================================
*/

/*
====================
RB_GLES3_DrawInteractionProgramStage

draw_arb2.cpp's RB_ARB2_DrawShaderInteraction: an interaction stage's own
programs for one light stage. Units: 0 the normalization cube (the ambient one
for an ambient light), 1 fragment map 1 or a flat normal map, 2 the light's
falloff, 3 its image, 4 and 5 black, 6 the specular table, 7 black, fragment
maps 4 and up over them; the stage's colour times the light's in env[0].
====================
*/
bool RB_GLES3_DrawInteractionProgramStage( const drawInteraction_t *din, const shaderStage_t *surfaceStage,
		const float *surfaceRegs, const float lightColor[4] ) {
	const newShaderStage_t *newStage = surfaceStage->newStage;
	if ( din == NULL || din->surf == NULL || newStage == NULL || !newStage->interactionProgram || newStage->fragmentProgram == 0 ) {
		return false;
	}
	const gles3MaterialProgramDef_t *fragmentDef = R_GLES3_FindMaterialProgramDef( R_GLES3_MaterialProgramName( newStage->fragmentProgram ) );
	if ( fragmentDef == NULL || fragmentDef->kind != GLES3_INTERACTION_STAGE ) {
		R_GLES3_ReportMissingProgram( newStage->fragmentProgram );
		return false;
	}
	// the instances of one geometry (gles3_Passes.cpp's pass groups): the light and view the world's
	const bool instanced = RB_GLES3_GroupInstanced();
	int variant = fragmentDef->variant | RB_GLES3_InteractionShadowVariant( din->surf->space ) | ( instanced ? GLES3_VAR_INSTANCED : 0 );
	if ( newStage->numFragmentProgramImages > 1 ) {
		variant |= R_GLES3_NormalMapVariant( newStage->fragmentProgramImages[1] );
	}
	if ( newStage->vertexProgram != 0 && newStage->vertexProgram != newStage->fragmentProgram ) {
		const gles3MaterialProgramDef_t *vertexDef = R_GLES3_FindMaterialProgramDef( R_GLES3_MaterialProgramName( newStage->vertexProgram ) );
		if ( vertexDef != NULL && vertexDef->kind == GLES3_INTERACTION_VERTEX ) {
			variant |= vertexDef->variant;
		}
	}
	gles3Program_t *program = R_GLES3_Program( fragmentDef->program, variant );
	if ( program == NULL ) {
		return false;
	}

	float interactionColor[4];
	for ( int i = 0; i < 4; i++ ) {
		interactionColor[i] = idMath::ClampFloat( 0.0f, 1.0f, surfaceRegs[ surfaceStage->color.registers[i] ] ) * lightColor[i];
	}
	R_GLES3_SetParm( RP_ENV_0, interactionColor );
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
	// the packed colour mode: colour * modulate + add
	float modulate = 0.0f;
	float add = 1.0f;
	if ( surfaceStage->vertexColor == SVC_MODULATE ) {
		modulate = 1.0f;
		add = 0.0f;
	} else if ( surfaceStage->vertexColor == SVC_INVERSE_MODULATE ) {
		modulate = -1.0f;
	}
	R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, modulate, modulate, modulate, modulate );
	R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, add, add, add, add );
	R_GLES3_SetLocals( RP_VERTEX_PARM_0, 2, newStage->vertexParms, newStage->numVertexParms, surfaceRegs );
	R_GLES3_SetLocals( RP_USER_0, 8, newStage->fragmentParms, newStage->numFragmentParms, surfaceRegs );

	GL_SelectTexture( 0 );
	( din->ambientLight ? globalImages->ambientNormalMap : globalImages->normalCubeMapImage )->Bind();
	GL_SelectTexture( 1 );
	if ( newStage->numFragmentProgramImages > 1 && newStage->fragmentProgramImages[1] != NULL ) {
		newStage->fragmentProgramImages[1]->Bind();
	} else {
		globalImages->flatNormalMap->Bind();
	}
	GL_SelectTexture( 2 );
	din->lightFalloffImage->Bind();
	GL_SelectTexture( 3 );
	din->lightImage->Bind();
	for ( int unit = 4; unit < MAX_MULTITEXTURE_UNITS; unit++ ) {
		idImage *image = unit == 6 ? globalImages->specularTableImage : globalImages->blackImage;
		if ( unit < newStage->numFragmentProgramImages && newStage->fragmentProgramImages[unit] != NULL ) {
			image = newStage->fragmentProgramImages[unit];
		}
		GL_SelectTexture( unit );
		image->Bind();
	}

	GL_State( surfaceStage->drawStateBits | GLS_DEPTHMASK | backEnd.depthFunc );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawElements( din->surf->geo );
	GL_SelectTexture( 0 );
	return true;
}

/*
===============================================================================

	Commands and the rest of the ARB2 registry's interface

===============================================================================
*/

void R_LoadARBProgramsForStartup( void ) {
}

bool GLimp_EnsureActiveContext( const char *operation );	// gl_ContextSDL3.cpp

// Level load, the main thread: the programs the game has built before, built behind the loading screen rather than
// in the frame that first draws with them (gles3_Programs.cpp). The context comes to this thread the way the level
// load's uploads take it: the frame in flight completes and the render thread hands it over.
void R_PrecacheLevelMaterialPrograms( void ) {
	if ( !glConfig.isInitialized ) {
		return;
	}
	R_RenderThread_Sync( "program warm-up" );
	if ( !GLimp_EnsureActiveContext( "program warm-up" ) ) {
		return;
	}
	R_GLES3_WarmPrograms();
	// what the level before drew and lit with leaves the shared buffers and arrays
	R_GLES3_GeometryPool_PurgeGL();
	R_GLES3_LightImages_PurgeGL();
}

void R_ReloadARBPrograms_f( const idCmdArgs &args ) {
	( void )args;
	common->Printf( "reloadARBprograms: the OpenGL ES 3.2 renderer draws the ARB programs through GLSL rewrites\n" );
}

void R_ReportShaderPrograms_f( const idCmdArgs &args ) {
	for ( int i = 0; i < gles3NumMaterialPrograms; i++ ) {
		common->Printf( "%-32s %s%s\n", gles3MaterialProgramNames[i],
			R_GLES3_MaterialProgramImplemented( gles3MaterialProgramNames[i] ) ? "GLSL rewrite" : "not drawn",
			gles3MaterialProgramInteractionScanned[i] && gles3MaterialProgramInteraction[i] ? ", interaction" : "" );
	}
	R_GLES3_ListPrograms_f( args );
}

// the retained interface's GLSL stages have rewrites (any thread asks: the front end's snapshots, the interface itself)
bool R_ValidateGLSLProgram( newShaderStage_t *stage ) {
	return R_GLES3_FindInterfaceProgramDef( stage ) != NULL;
}

void R_FreeGLSLProgram( newShaderStage_t *stage ) {
	( void )stage;
}

void R_ListGLSLPrograms_f( const idCmdArgs &args ) {
	R_GLES3_ListPrograms_f( args );
}

void R_ReloadGLSLPrograms_f( const idCmdArgs &args ) {
	( void )args;
	R_GLES3_Programs_PurgeGL();
	common->Printf( "reloadGLSLprograms: the GLES3 programs are made again as they are used\n" );
}

#endif /* OPR06_GLES3 */
