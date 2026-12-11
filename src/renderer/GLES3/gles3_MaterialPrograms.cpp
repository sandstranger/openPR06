// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	Material programs: the ARB vertex / fragment programs materials name
	("program heatHaze.vfp", PREY's interaction stages), drawn through GLSL
	ES 3.00 rewritten by hand for each of them.

	The registry follows upstream's GLES module (GLES/gles_Backend.cpp): a
	name gets a non-zero handle whether or not a rewrite exists -- idMaterial
	keeps a stage's newShaderStage_t only for a non-zero handle, and a stage
	that lost it would be drawn as an ordinary textured stage (opaque black
	quads where a heat haze samples _currentRender). A fragment program that
	samples the light's falloff and projection (texture[2] and texture[3]) is
	an interaction program (SL_INTERACTION), as draw_arb2.cpp classifies it.

	A program with no rewrite yet is skipped, and named once in the log.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"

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

// whether this backend draws the program: a GLSL rewrite of it exists
static bool R_GLES3_MaterialProgramImplemented( const char *name ) {
	( void )name;
	return false;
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
		return false;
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
	common->Printf( "GLES3: material program %s has no GLSL rewrite yet: its stages are not drawn\n", name );
}

bool RB_GLES3_DrawProgramStage( const drawSurf_t *surf, const shaderStage_t *pStage, int stageNum ) {
	( void )surf;
	( void )stageNum;
	const newShaderStage_t *newStage = pStage->newStage;
	if ( newStage == NULL || newStage->glslProgram ) {
		return false;	// Quake 4's material GLSL: no PREY material has it
	}
	const int ident = newStage->fragmentProgram != 0 ? newStage->fragmentProgram : newStage->vertexProgram;
	const char *name = R_GLES3_MaterialProgramName( ident );
	if ( name == NULL || !R_GLES3_MaterialProgramImplemented( name ) ) {
		R_GLES3_ReportMissingProgram( ident );
		return false;
	}
	return false;
}

bool RB_GLES3_DrawInteractionProgramStage( const drawInteraction_t *din, const shaderStage_t *surfaceStage,
		const float *surfaceRegs, const float lightColor[4] ) {
	( void )din;
	( void )surfaceRegs;
	( void )lightColor;
	const newShaderStage_t *newStage = surfaceStage->newStage;
	if ( newStage == NULL || !newStage->interactionProgram || newStage->fragmentProgram == 0 ) {
		return false;
	}
	const char *name = R_GLES3_MaterialProgramName( newStage->fragmentProgram );
	if ( name == NULL || !R_GLES3_MaterialProgramImplemented( name ) ) {
		R_GLES3_ReportMissingProgram( newStage->fragmentProgram );
		return false;
	}
	return false;
}

void R_LoadARBProgramsForStartup( void ) {
}

void R_PrecacheLevelMaterialPrograms( void ) {
}

void R_ReloadARBPrograms_f( const idCmdArgs &args ) {
	( void )args;
	common->Printf( "reloadARBprograms: the OpenGL ES 3.0 renderer draws the ARB programs through GLSL rewrites\n" );
}

void R_ReportShaderPrograms_f( const idCmdArgs &args ) {
	( void )args;
	for ( int i = 0; i < gles3NumMaterialPrograms; i++ ) {
		common->Printf( "%-32s %s%s\n", gles3MaterialProgramNames[i],
			R_GLES3_MaterialProgramImplemented( gles3MaterialProgramNames[i] ) ? "GLSL rewrite" : "not drawn",
			gles3MaterialProgramInteractionScanned[i] && gles3MaterialProgramInteraction[i] ? ", interaction" : "" );
	}
	R_GLES3_ListPrograms_f( args );
}

// Quake 4's material GLSL programs (glsl/*.glsl): no PREY material has them
bool R_ValidateGLSLProgram( newShaderStage_t *stage ) {
	( void )stage;
	return false;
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
