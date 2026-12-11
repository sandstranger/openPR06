// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The GLES3 backend's programs: see gles3_local.h.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"

#include "opr06_etc2.h"				// android/etc2: DriverIdentity, what a binary is good for
#include "opr06_texture_cache.h"	// android/etc2: the app's shader cache

#include <SDL3/SDL_system.h>

#include <unordered_map>
#include <vector>

static idCVar r_gles3ProgramBinaries( "r_gles3ProgramBinaries", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.0 renderer: keep the driver's binaries of the compiled programs in the app's cache folder" );

/*
===============================================================================

	Render parms

===============================================================================
*/

static const char *const rp_names[RP_COUNT] = {
	"rp_mvpX", "rp_mvpY", "rp_mvpZ", "rp_mvpW",
	"rp_modelViewX", "rp_modelViewY", "rp_modelViewZ", "rp_modelViewW",
	"rp_projectionX", "rp_projectionY", "rp_projectionZ", "rp_projectionW",
	"rp_modelX", "rp_modelY", "rp_modelZ",
	"rp_vpX", "rp_vpY", "rp_vpZ", "rp_vpW",
	"rp_color",
	"rp_vertexColorModulate",
	"rp_vertexColorAdd",
	"rp_texMatrixS", "rp_texMatrixT",
	"rp_texGenS", "rp_texGenT", "rp_texGenQ",
	"rp_wobbleSkyX", "rp_wobbleSkyY", "rp_wobbleSkyZ",
	"rp_alphaTest",
	"rp_localViewOrigin",
	"rp_localLightOrigin",
	"rp_screenScale",
	"rp_overbright",
	"rp_lightProjectS", "rp_lightProjectT", "rp_lightProjectQ", "rp_lightFalloffS",
	"rp_bumpMatrixS", "rp_bumpMatrixT",
	"rp_diffuseMatrixS", "rp_diffuseMatrixT",
	"rp_specularMatrixS", "rp_specularMatrixT",
	"rp_diffuseColor", "rp_specularColor",
	"rp_specularParms",
	"rp_flatDiffuse",
	"rp_fogColor",
	"rp_texGen0S", "rp_texGen0T", "rp_texGen0Q",
	"rp_texGen1S", "rp_texGen1T",
	"rp_user0", "rp_user1", "rp_user2", "rp_user3", "rp_user4", "rp_user5", "rp_user6", "rp_user7",
	"rp_env0", "rp_env1", "rp_env2", "rp_env3", "rp_env4", "rp_env5", "rp_env6", "rp_env7",
	"rp_env8", "rp_env9", "rp_env10", "rp_env11", "rp_env12", "rp_env13", "rp_env14", "rp_env15",
	"rp_vertexParm0", "rp_vertexParm1",
	"rp_hazeDepth",
	"rp_shadowProj0", "rp_shadowProj1", "rp_shadowProj2", "rp_shadowProj3",
	"rp_shadowProj4", "rp_shadowProj5", "rp_shadowProj6", "rp_shadowProj7",
	"rp_shadowProj8", "rp_shadowProj9", "rp_shadowProj10", "rp_shadowProj11",
	"rp_shadowProj12", "rp_shadowProj13", "rp_shadowProj14", "rp_shadowProj15",
	"rp_shadowRect0", "rp_shadowRect1", "rp_shadowRect2", "rp_shadowRect3",
	"rp_shadowSplits", "rp_shadowBias", "rp_shadowNormalOffset",
	"rp_shadowParms",
	"rp_shadowPoint",
	"rp_shadowFace0", "rp_shadowFace1", "rp_shadowFace2", "rp_shadowFace3", "rp_shadowFace4", "rp_shadowFace5",
	"rp_shadowDepthRow",
	"rp_shadowCasterOffset",
	"rp_shadowLightOrigin",
};

static float		rp_values[RP_COUNT][4];
static uint64		rp_serials[RP_COUNT];		// the serial of each parm's last change
static uint64		rp_serial = 1;				// never reused

void R_GLES3_SetParm( gles3RenderParm_t parm, const float value[4] ) {
	float *v = rp_values[parm];
	if ( v[0] == value[0] && v[1] == value[1] && v[2] == value[2] && v[3] == value[3] && rp_serials[parm] != 0 ) {
		return;
	}
	v[0] = value[0];
	v[1] = value[1];
	v[2] = value[2];
	v[3] = value[3];
	rp_serials[parm] = ++rp_serial;
}

void R_GLES3_SetParm( gles3RenderParm_t parm, float x, float y, float z, float w ) {
	const float value[4] = { x, y, z, w };
	R_GLES3_SetParm( parm, value );
}

void R_GLES3_SetMatrixRows( gles3RenderParm_t firstRow, const float m[16], int numRows ) {
	for ( int row = 0; row < numRows; row++ ) {
		const float value[4] = { m[0 * 4 + row], m[1 * 4 + row], m[2 * 4 + row], m[3 * 4 + row] };
		R_GLES3_SetParm( static_cast<gles3RenderParm_t>( firstRow + row ), value );
	}
}

const float *R_GLES3_GetParm( gles3RenderParm_t parm ) {
	return rp_values[parm];
}

/*
===============================================================================

	Programs

===============================================================================
*/

struct gles3Uniform_t {
	int			parm;
	GLint		location;
	uint64		committed;		// the parm's serial the program has
};

struct gles3Program_t {
	gles3ProgramId_t			id;
	int							variant;
	GLuint						program;
	bool						failed;
	std::vector<gles3Uniform_t>	uniforms;
	uint64						committedAt;	// rp_serial when every uniform was last brought up to date
	GLint						slotsLocation;	// u_slots, the multi light interactions' light slots
};

GLint R_GLES3_ProgramSlotsLocation( gles3Program_t *program ) {
	return program != NULL ? program->slotsLocation : -1;
}

static const char *const gles3ProgramNames[GLES3_NUM_BUILTIN_PROGRAMS] = {
	"color", "stage", "depth", "shadowVolume", "interaction", "fog", "blendLight", "blit", "colorMapping", "fill",
	"heatHaze", "distort", "refraction", "liquid", "membrane", "bumpyEnvironment", "depthSprite", "screenEffect",
	"radialBlur", "screenProcess",
	"skin", "interactionMasked", "cloth", "hair", "parallaxExp", "deformInteraction", "parallax", "interactionExp",
	"atmosphere", "interactionLiquid",
	"glowBlur", "shadowCaster", "interactionMulti", "shadowCacheCopy"
};

// the programs by id and variant; on the heap, never deleted: nothing here may run a destructor at exit() (the engine
// quits through it with the render thread still there)
typedef std::unordered_map<uint64, gles3Program_t *> gles3ProgramMap_t;
static gles3ProgramMap_t &R_GLES3_ProgramMap( void ) {
	static gles3ProgramMap_t *programs = new gles3ProgramMap_t();
	return *programs;
}
static gles3Program_t *								gles3CurrentProgram = NULL;
static bool											gles3CacheStarted = false;
static int											gles3Compiled = 0;
static int											gles3FromBinaries = 0;

const char *R_GLES3_ProgramName( gles3ProgramId_t id ) {
	return ( id >= 0 && id < GLES3_NUM_BUILTIN_PROGRAMS ) ? gles3ProgramNames[id] : "?";
}

// What every program starts with: the version, its variant's defines, precisions, the attribute locations.
static idStr R_GLES3_ProgramPrelude( int variant, bool fragment ) {
	idStr prelude = "#version 300 es\n";
	const int texgen = ( variant >> GLES3_VAR_TEXGEN_SHIFT ) & GLES3_VAR_TEXGEN_MASK;
	if ( texgen != 0 ) {
		prelude += va( "#define TEXGEN %d\n", texgen - 1 );
	}
	if ( variant & GLES3_VAR_TEXMATRIX ) {
		prelude += "#define TEXMATRIX 1\n";
	}
	if ( variant & GLES3_VAR_VERTEX_COLOR ) {
		prelude += "#define VERTEX_COLOR 1\n";
	}
	if ( variant & GLES3_VAR_ALPHA_TEST ) {
		prelude += "#define ALPHA_TEST 1\n";
	}
	if ( variant & GLES3_VAR_INSTANCED ) {
		prelude += "#define INSTANCED 1\n";
	}
	if ( variant & GLES3_VAR_CUBE_SAMPLER ) {
		prelude += "#define CUBE_SAMPLER 1\n";
	}
	if ( variant & GLES3_VAR_DECAL_COLOR ) {
		prelude += "#define DECAL_COLOR 1\n";
	}
	if ( variant & GLES3_VAR_NORMAL_RG ) {
		prelude += "#define NORMAL_RG 1\n";
	}
	if ( variant & GLES3_VAR_DEPTH_EXPLICIT_ST ) {
		prelude += "#define DEPTH_EXPLICIT_ST 1\n";
	}
	static const char *const programSwitches[4] = { "PROGRAM_A", "PROGRAM_B", "PROGRAM_C", "PROGRAM_D" };
	for ( int i = 0; i < 4; i++ ) {
		if ( variant & ( GLES3_VAR_PROGRAM_A << i ) ) {
			prelude += va( "#define %s 1\n", programSwitches[i] );
		}
	}
	// the texgen_t values (Material.h) the stage program tests
	prelude += va( "#define TG_EXPLICIT %d\n#define TG_DIFFUSE_CUBE %d\n#define TG_REFLECT_CUBE %d\n"
		"#define TG_SKYBOX_CUBE %d\n#define TG_WOBBLESKY_CUBE %d\n#define TG_POT_CORRECTION %d\n#define TG_SCREEN %d\n"
		"#define TG_SCREEN2 %d\n#define TG_GLASSWARP %d\n", TG_EXPLICIT, TG_DIFFUSE_CUBE, TG_REFLECT_CUBE,
		TG_SKYBOX_CUBE, TG_WOBBLESKY_CUBE, TG_POT_CORRECTION, TG_SCREEN, TG_SCREEN2, TG_GLASSWARP );
	if ( fragment ) {
		// highp where the GPU has it (every ES 3.0 one does): texture coordinates and light vectors need it,
		// the colour math is mediump in the programs themselves
		prelude += "precision highp float;\nprecision highp int;\nprecision lowp sampler2D;\nprecision lowp samplerCube;\n";
	} else {
		prelude += "precision highp float;\nprecision highp int;\n";
		prelude += va( "#define ATTR_POSITION layout(location = %d) in\n#define ATTR_TEXCOORD layout(location = %d) in\n"
			"#define ATTR_NORMAL layout(location = %d) in\n#define ATTR_TANGENT0 layout(location = %d) in\n"
			"#define ATTR_TANGENT1 layout(location = %d) in\n#define ATTR_COLOR layout(location = %d) in\n"
			"#define ATTR_COLOR2 layout(location = %d) in\n#define ATTR_INSTANCE0 layout(location = %d) in\n"
			"#define ATTR_INSTANCE1 layout(location = %d) in\n#define ATTR_INSTANCE2 layout(location = %d) in\n"
			"#define ATTR_INSTANCE3 layout(location = %d) in\n",
			GLES3_ATTRIB_POSITION, GLES3_ATTRIB_TEXCOORD, GLES3_ATTRIB_NORMAL, GLES3_ATTRIB_TANGENT0,
			GLES3_ATTRIB_TANGENT1, GLES3_ATTRIB_COLOR, GLES3_ATTRIB_COLOR2, GLES3_ATTRIB_INSTANCE0,
			GLES3_ATTRIB_INSTANCE0 + 1, GLES3_ATTRIB_INSTANCE0 + 2, GLES3_ATTRIB_INSTANCE0 + 3 );
	}
	return prelude;
}

static void R_GLES3_StartCache( void ) {
	if ( gles3CacheStarted ) {
		return;
	}
	gles3CacheStarted = true;	// (tried once per GL init)
	const char *root = SDL_GetAndroidCachePath();
	if ( root != NULL && root[0] != '\0' ) {
		opr06BlobCache::Shaders().Init( std::string( root ) + "/openpr06_shaders", 64ull * 1024 * 1024,
			sizeof( void * ) >= 8 ? 8u * 1024 * 1024 : 2u * 1024 * 1024 );
	}
}

// the shader cache's entries of this backend: kind 16 in the width field
static const int GLES3_CACHE_KIND_BINARY = 16;
static const int GLES3_CACHE_VERSION = 1;	// bump when a program is made differently from the same sources

static uint64 R_GLES3_BinaryKey( const idStr &vs, const idStr &fs ) {
	const char *driver = opr06etc2::DriverIdentity();
	uint64 key = opr06Hash64( vs.c_str(), vs.Length(), 0x4F50523036455333ull );
	key = opr06Hash64( fs.c_str(), fs.Length(), key );
	return opr06Hash64( driver, strlen( driver ), key );
}

static bool R_GLES3_LoadBinary( GLuint program, uint64 key ) {
	opr06BlobCache &cache = opr06BlobCache::Shaders();
	std::vector<uint8_t> blob;
	size_t size = 0;
	if ( !cache.TryGetFromRam( key, blob, &size ) ) {
		if ( !cache.TryGetFromDisk( key, GLES3_CACHE_KIND_BINARY, GLES3_CACHE_VERSION, 0, blob, &size ) ) {
			return false;
		}
		cache.SaveToRam( key, blob.data(), size );
	}
	uint32_t format = 0;
	if ( size > sizeof( format ) ) {
		memcpy( &format, blob.data(), sizeof( format ) );
		glProgramBinary( program, format, blob.data() + sizeof( format ), static_cast<GLsizei>( size - sizeof( format ) ) );
		GLint linked = GL_FALSE;
		glGetProgramiv( program, GL_LINK_STATUS, &linked );
		if ( linked == GL_TRUE ) {
			return true;
		}
		// a binary this driver no longer takes (an update): its error is ours
		( void )glGetError();
	}
	cache.Remove( key );
	return false;
}

static void R_GLES3_SaveBinary( GLuint program, uint64 key ) {
	GLint length = 0;
	glGetProgramiv( program, GL_PROGRAM_BINARY_LENGTH, &length );
	if ( length <= 0 ) {
		return;
	}
	std::vector<uint8_t> blob( sizeof( uint32_t ) + static_cast<size_t>( length ) );
	GLsizei written = 0;
	GLenum format = 0;
	glGetProgramBinary( program, length, &written, &format, blob.data() + sizeof( uint32_t ) );
	if ( written <= 0 || written > length ) {
		return;
	}
	const uint32_t format32 = format;
	memcpy( blob.data(), &format32, sizeof( format32 ) );
	opr06BlobCache &cache = opr06BlobCache::Shaders();
	const size_t size = sizeof( uint32_t ) + static_cast<size_t>( written );
	cache.SaveToRam( key, blob.data(), size );
	cache.SaveToDiskAsync( key, GLES3_CACHE_KIND_BINARY, GLES3_CACHE_VERSION, 0, blob.data(), size );
}

static GLuint R_GLES3_CompileShader( GLenum type, const idStr &source, const char *name, int variant ) {
	const GLuint shader = glCreateShader( type );
	const GLchar *text = source.c_str();
	glShaderSource( shader, 1, &text, NULL );
	glCompileShader( shader );
	GLint compiled = GL_FALSE;
	glGetShaderiv( shader, GL_COMPILE_STATUS, &compiled );
	if ( compiled != GL_TRUE ) {
		char log[2048] = {};
		glGetShaderInfoLog( shader, sizeof( log ) - 1, NULL, log );
		common->Warning( "GLES3: the %s shader of program %s (variant 0x%x) did not compile:\n%s",
			type == GL_VERTEX_SHADER ? "vertex" : "fragment", name, variant, log );
		glDeleteShader( shader );
		return 0;
	}
	return shader;
}

static void R_GLES3_FindUniforms( gles3Program_t &prog ) {
	prog.uniforms.clear();
	for ( int parm = 0; parm < RP_COUNT; parm++ ) {
		const GLint location = glGetUniformLocation( prog.program, rp_names[parm] );
		if ( location >= 0 ) {
			gles3Uniform_t uniform = { parm, location, 0 };
			prog.uniforms.push_back( uniform );
		}
	}
	// the samplers' units, once: they are part of the program's state
	glUseProgram( prog.program );
	prog.slotsLocation = glGetUniformLocation( prog.program, "u_slots" );
	for ( int unit = 0; unit < 15; unit++ ) {	// 8 and up: untracked units (the shadow atlases and cache, the slots' falloffs)
		const GLint location = glGetUniformLocation( prog.program, va( "u_tex%d", unit ) );
		if ( location >= 0 ) {
			glUniform1i( location, unit );
		}
	}
	gles3CurrentProgram = &prog;
	prog.committedAt = 0;
}

static bool R_GLES3_BuildProgram( gles3Program_t &prog ) {
	const char *name = R_GLES3_ProgramName( prog.id );
	const char *vsBody = R_GLES3_ProgramSource( prog.id, false );
	const char *fsBody = R_GLES3_ProgramSource( prog.id, true );
	if ( vsBody == NULL || fsBody == NULL ) {
		common->Warning( "GLES3: program %s has no source", name );
		return false;
	}
	const idStr vs = R_GLES3_ProgramPrelude( prog.variant, false ) + vsBody;
	const idStr fs = R_GLES3_ProgramPrelude( prog.variant, true ) + fsBody;

	prog.program = glCreateProgram();
	const bool binaries = r_gles3ProgramBinaries.GetBool() && opr06etc2::DriverIdentity()[0] != '\0';
	uint64 key = 0;
	if ( binaries ) {
		R_GLES3_StartCache();
		if ( opr06BlobCache::Shaders().IsInitialized() ) {
			key = R_GLES3_BinaryKey( vs, fs );
			if ( R_GLES3_LoadBinary( prog.program, key ) ) {
				gles3FromBinaries++;
				R_GLES3_FindUniforms( prog );
				return true;
			}
		}
	}

	const GLuint vertexShader = R_GLES3_CompileShader( GL_VERTEX_SHADER, vs, name, prog.variant );
	const GLuint fragmentShader = vertexShader != 0 ? R_GLES3_CompileShader( GL_FRAGMENT_SHADER, fs, name, prog.variant ) : 0;
	if ( vertexShader == 0 || fragmentShader == 0 ) {
		if ( vertexShader != 0 ) {
			glDeleteShader( vertexShader );
		}
		glDeleteProgram( prog.program );
		prog.program = 0;
		return false;
	}
	glAttachShader( prog.program, vertexShader );
	glAttachShader( prog.program, fragmentShader );
	if ( key != 0 ) {
		glProgramParameteri( prog.program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE );
	}
	glLinkProgram( prog.program );
	GLint linked = GL_FALSE;
	glGetProgramiv( prog.program, GL_LINK_STATUS, &linked );
	glDetachShader( prog.program, vertexShader );
	glDetachShader( prog.program, fragmentShader );
	glDeleteShader( vertexShader );
	glDeleteShader( fragmentShader );
	if ( linked != GL_TRUE ) {
		char log[2048] = {};
		glGetProgramInfoLog( prog.program, sizeof( log ) - 1, NULL, log );
		common->Warning( "GLES3: program %s (variant 0x%x) did not link:\n%s", name, prog.variant, log );
		glDeleteProgram( prog.program );
		prog.program = 0;
		return false;
	}
	gles3Compiled++;
	if ( key != 0 ) {
		R_GLES3_SaveBinary( prog.program, key );
	}
	R_GLES3_FindUniforms( prog );
	return true;
}

gles3Program_t *R_GLES3_Program( gles3ProgramId_t id, int variant ) {
	const uint64 key = ( static_cast<uint64>( id ) << 32 ) | static_cast<uint32>( variant );
	gles3Program_t *&slot = R_GLES3_ProgramMap()[key];
	if ( slot == NULL ) {
		slot = new gles3Program_t;
		slot->id = id;
		slot->variant = variant;
		slot->program = 0;
		slot->committedAt = 0;
		slot->slotsLocation = -1;
		slot->failed = !R_GLES3_BuildProgram( *slot );
	}
	return slot->failed ? NULL : slot;
}

void R_GLES3_UseProgram( gles3Program_t *program ) {
	if ( program == NULL ) {
		return;
	}
	if ( gles3CurrentProgram != program ) {
		glUseProgram( program->program );
		gles3CurrentProgram = program;
		gles3FrameStats.programBinds++;
	}
	R_GLES3_CommitParms();
}

void R_GLES3_CommitParms( void ) {
	gles3Program_t *prog = gles3CurrentProgram;
	if ( prog == NULL || prog->committedAt == rp_serial ) {
		return;	// no parm changed since it last drew
	}
	for ( gles3Uniform_t &uniform : prog->uniforms ) {
		const uint64 serial = rp_serials[uniform.parm];
		if ( serial != uniform.committed ) {
			glUniform4fv( uniform.location, 1, rp_values[uniform.parm] );
			uniform.committed = serial;
		}
	}
	prog->committedAt = rp_serial;
}

void R_GLES3_UnbindProgram( void ) {
	if ( gles3CurrentProgram != NULL ) {
		glUseProgram( 0 );
		gles3CurrentProgram = NULL;
	}
}

void R_GLES3_Programs_Init( void ) {
	memset( rp_values, 0, sizeof( rp_values ) );
	memset( rp_serials, 0, sizeof( rp_serials ) );
	gles3CurrentProgram = NULL;
	gles3Compiled = 0;
	gles3FromBinaries = 0;
}

void R_GLES3_Programs_Shutdown( void ) {
	for ( auto &entry : R_GLES3_ProgramMap() ) {
		delete entry.second;
	}
	R_GLES3_ProgramMap().clear();
	gles3CurrentProgram = NULL;
	opr06BlobCache::Shaders().Shutdown();
	gles3CacheStarted = false;
}

void R_GLES3_Programs_PurgeGL( void ) {
	for ( auto &entry : R_GLES3_ProgramMap() ) {
		if ( entry.second->program != 0 ) {
			glDeleteProgram( entry.second->program );
		}
		delete entry.second;
	}
	R_GLES3_ProgramMap().clear();
	gles3CurrentProgram = NULL;
	glUseProgram( 0 );
}

void R_GLES3_ListPrograms_f( const idCmdArgs &args ) {
	( void )args;
	int count = 0;
	for ( const auto &entry : R_GLES3_ProgramMap() ) {
		const gles3Program_t &prog = *entry.second;
		common->Printf( "%-14s variant 0x%04x %s, %d uniforms\n", R_GLES3_ProgramName( prog.id ), prog.variant,
			prog.failed ? "FAILED" : "ok", static_cast<int>( prog.uniforms.size() ) );
		count++;
	}
	common->Printf( "%d programs, %d compiled, %d from the driver's binaries\n", count, gles3Compiled, gles3FromBinaries );
}

#endif /* OPR06_GLES3 */
