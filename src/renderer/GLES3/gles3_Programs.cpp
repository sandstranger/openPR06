// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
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

#include "opr06_gpu.h"				// android/gpu: DriverIdentity, what a binary is good for
#include "opr06_texture_cache.h"	// android/gpu: the app's shader cache

#include <SDL3/SDL_system.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <pthread.h>

static idCVar r_gles3ProgramBinaries( "r_gles3ProgramBinaries", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: keep the driver's binaries of the compiled programs in the app's cache folder" );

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
	"rp_shadowFilter", "rp_shadowFilter2", "rp_shadowScalarBias", "rp_shadowBiasScale", "rp_shadowStep", "rp_shadowSun",
	"rp_shadowMoment", "rp_shadowMoment2", "rp_shadowMomentRect0", "rp_shadowMomentRect1", "rp_shadowMomentRect2",
	"rp_shadowMomentRect3", "rp_shadowMomentRect4", "rp_shadowMomentRect5", "rp_shadowDebug",
	"rp_post0", "rp_post1", "rp_post2", "rp_post3", "rp_post4", "rp_post5",
	"rp_post6", "rp_post7", "rp_post8", "rp_post9", "rp_post10", "rp_post11",
	"rp_post12", "rp_post13", "rp_post14", "rp_post15",
	"rp_celParams",
	"rp_enhancedParms",
	"rp_textureLodBias",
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
	std::vector<float>			slotsUploaded;	// what u_slots holds in this program object
};

GLint R_GLES3_ProgramSlotsLocation( gles3Program_t *program ) {
	return program != NULL ? program->slotsLocation : -1;
}

/*
====================
R_GLES3_UploadSlots

The multi light interactions' slots into u_slots of the program in use, unless it holds them already: the surfaces of
one space lit by the same lights have the same slots draw after draw, and each upload of up to 80 vec4s was a write
of the uniform data under ANGLE (with the light batching the back end took 9.2 ms a frame, 8.1 without it).
====================
*/
void R_GLES3_UploadSlots( gles3Program_t *program, const float *data, int vec4s ) {
	if ( program == NULL || program->slotsLocation < 0 || vec4s <= 0 ) {
		return;
	}
	const size_t floats = static_cast<size_t>( vec4s ) * 4;
	if ( program->slotsUploaded.size() == floats && memcmp( program->slotsUploaded.data(), data, floats * sizeof( float ) ) == 0 ) {
		return;
	}
	glUniform4fv( program->slotsLocation, vec4s, data );
	program->slotsUploaded.assign( data, data + floats );
}

static const char *const gles3ProgramNames[GLES3_NUM_BUILTIN_PROGRAMS] = {
	"color", "stage", "depth", "shadowVolume", "interaction", "fog", "blendLight", "blit", "colorMapping", "fill",
	"heatHaze", "distort", "refraction", "liquid", "membrane", "bumpyEnvironment", "depthSprite", "screenEffect",
	"radialBlur", "screenProcess",
	"skin", "interactionMasked", "cloth", "hair", "parallaxExp", "deformInteraction", "parallax", "interactionExp",
	"atmosphere", "interactionLiquid",
	"glowBlur", "shadowCaster", "shadowCacheCopy",
	"postBloomExtract", "postDownsample", "postBlur", "postComposite", "postLuminance", "postSSAO",
	"postDOF", "postMotionVectors", "postMotionBlur", "postCRT", "postSMAA",
	"postTemporal", "postTemporalPresent", "postUnderwater", "postOutline", "postRimlight", "postCelWorldOutline",
	"postResolutionScale", "postVolumetricInject", "postVolumetricComposite", "shadowTranslucent", "shadowOverlay",
	"debugView", "depthFill",
	"uiBlur", "uiStreak", "uiGlitch", "uiDeath", "uiWake", "uiLinearMask", "uiModelResolve", "uiShrink", "uiSoftResult"
};

// the programs by id and variant; on the heap, never deleted: nothing here may run a destructor at exit() (the engine
// quits through it with the render thread still there)
typedef std::unordered_map<uint64, gles3Program_t *> gles3ProgramMap_t;
static gles3ProgramMap_t &R_GLES3_ProgramMap( void ) {
	static gles3ProgramMap_t *programs = new gles3ProgramMap_t();
	return *programs;
}

/*
	Program warm-up. A program is built the first time something draws with it: on the render thread, in the middle
	of a frame, a binary read from the disk and glProgramBinary, or a compile when the cache has none (a new build, a
	driver update). The game remembers every program it has built, by name and variant, in the app's cache folder
	(openpr06_gles3_programs.txt); when the shader cache starts a thread reads their binaries from the disk, and a
	level load builds whatever is not built yet behind the loading screen (R_PrecacheLevelMaterialPrograms), so no
	effect stalls the frame that first shows it.
*/
struct gles3Warmup_t {
	std::string						listPath;
	std::vector<uint64>				known;			// id << 32 | variant, in the order first built
	std::unordered_set<uint64>		knownSet;
	std::thread						reader;
	std::atomic<bool>				read{ false };	// the reader is done: blobs belongs to the thread with the context
	std::unordered_map<uint64, std::vector<uint8_t>> blobs;	// binary key -> the cached binary
};
// never deleted, as the program map
static gles3Warmup_t &R_GLES3_Warmup( void ) {
	static gles3Warmup_t *warmup = new gles3Warmup_t();
	return *warmup;
}

static gles3Program_t *								gles3CurrentProgram = NULL;
static bool											gles3CacheStarted = false;
static int											gles3Compiled = 0;
static int											gles3FromBinaries = 0;

const char *R_GLES3_ProgramName( gles3ProgramId_t id ) {
	return ( id >= 0 && id < GLES3_NUM_BUILTIN_PROGRAMS ) ? gles3ProgramNames[id] : "?";
}

static int R_GLES3_ProgramIdByName( const char *name ) {
	for ( int i = 0; i < GLES3_NUM_BUILTIN_PROGRAMS; i++ ) {
		if ( strcmp( gles3ProgramNames[i], name ) == 0 ) {
			return i;
		}
	}
	return -1;
}

// What every program starts with: the version, its variant's defines, precisions, the attribute locations.
static idStr R_GLES3_ProgramPrelude( int variant, bool fragment ) {
	idStr prelude = "#version 320 es\n";
	if ( !fragment && ( variant & GLES3_VAR_SHADOW_FACES ) != 0 ) {
		// before any other token: the context lists it (R_GLES3_ClipDistancesAvailable)
		prelude += "#extension GL_EXT_clip_cull_distance : require\n";
	}
	if ( variant & GLES3_VAR_SHADOW_FACES ) {
		prelude += "#define SHADOW_FACES 1\n";
	}
	if ( variant & GLES3_VAR_LIGHT_INSTANCES ) {
		prelude += "#define LIGHT_INSTANCES 1\n";
		// the multi light draws' slots (gles3_LightBatch.cpp)
		const int slots = variant & ( GLES3_VAR_PROGRAM_C | GLES3_VAR_PROGRAM_D );
		if ( slots != 0 ) {
			prelude += va( "#define LIGHT_SLOTS %d\n", slots == GLES3_VAR_PROGRAM_C ? 2 : slots == GLES3_VAR_PROGRAM_D ? 3 : 4 );
		}
	}
	if ( variant & GLES3_VAR_LIGHT_ARRAY ) {
		prelude += "#define LIGHT_ARRAY 1\n";
	}
	if ( variant & GLES3_VAR_TRIANGLE_MASK ) {
		prelude += "#define TRIANGLE_MASK 1\n";
	}
	if ( fragment && ( variant & GLES3_VAR_FRAMEBUFFER_FETCH ) != 0 ) {
		// before any other token: the extension the context has (R_GLES3_FramebufferFetchMode)
		prelude += R_GLES3_FramebufferFetchMode() == 2
			? "#extension GL_EXT_shader_framebuffer_fetch_non_coherent : require\n#define FRAMEBUFFER_FETCH 1\n#define FETCH_NONCOHERENT 1\n"
			: "#extension GL_EXT_shader_framebuffer_fetch : require\n#define FRAMEBUFFER_FETCH 1\n";
	}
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
	if ( variant & GLES3_VAR_SOFT_PARTICLE ) {
		prelude += "#define SOFT_PARTICLE 1\n";
	}
	if ( variant & GLES3_VAR_ALPHA_COVERAGE ) {
		prelude += "#define ALPHA_COVERAGE 1\n";
	}
	if ( variant & GLES3_VAR_ENHANCED ) {
		prelude += "#define ENHANCED 1\n";
	}
	if ( variant & GLES3_VAR_SHADOW_EVERY ) {
		prelude += "#define SHADOW_EVERY 1\n";
	}
	if ( variant & GLES3_VAR_SHADOW_VOGEL ) {
		prelude += "#define SHADOW_VOGEL 1\n";
	}
	if ( variant & GLES3_VAR_SHADOW_DEBUG ) {
		prelude += "#define SHADOW_DEBUG 1\n";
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
		if ( variant & GLES3_VAR_ENHANCED ) {
			// material_interaction.fs' DecodeLocalNormal and EnhancedSpecularTerm
			prelude += "uniform mediump vec4 rp_enhancedParms;\n"
				"vec3 EnhancedNormal( vec4 bump ) {\n"
				"	vec2 xy = vec2( bump.a, bump.g ) * 2.0 - 1.0;\n"
				"	xy *= max( rp_enhancedParms.x, 0.0 );\n"
				"	float lengthSq = dot( xy, xy );\n"
				"	if ( lengthSq > 1.0 ) {\n"
				"		xy *= inversesqrt( lengthSq );\n"
				"		lengthSq = 1.0;\n"
				"	}\n"
				"	float encodedZ = max( bump.b * 2.0 - 1.0, 0.0 );\n"
				"	float rebuiltZ = sqrt( max( 1.0 - lengthSq, 0.0 ) );\n"
				"	vec3 n = vec3( xy, mix( encodedZ, rebuiltZ, 0.75 ) );\n"
				"	return n * inversesqrt( max( dot( n, n ), 1.0e-8 ) );\n"
				"}\n"
				"float EnhancedSpecular( vec3 h, vec3 v, vec3 n, vec3 specularSample ) {\n"
				"	float ndoth = max( dot( h, n ), 0.0 );\n"
				"	float ndotv = max( dot( v, n ), 0.0 );\n"
				"	float gloss = clamp( max( max( specularSample.r, specularSample.g ), specularSample.b ), 0.0, 1.0 );\n"
				"	float fresnel = 1.0 + pow( 1.0 - ndotv, 5.0 ) * 2.0 * clamp( rp_enhancedParms.z, 0.0, 1.0 );\n"
				"	return pow( ndoth, mix( 10.0, 40.0, gloss ) ) * max( rp_enhancedParms.y, 0.0 ) * fresnel;\n"
				"}\n";
		}
		if ( variant & GLES3_VAR_CEL ) {
			// material_interaction.fs' cel ladder (CelShading.cpp's R_CelQuantizeUnitValue on the CPU side)
			prelude += "#define CEL 1\n"
				"uniform mediump vec4 rp_celParams;\n"
				"float CelLadder( float value ) {\n"
				"	float steps = max( rp_celParams.y - 1.0, 1.0 );\n"
				"	float scaled = value * steps;\n"
				"	float softness = clamp( rp_celParams.w, 0.0, 1.0 );\n"
				"	if ( softness <= 0.0 ) {\n"
				"		return floor( scaled + 0.5 ) / steps;\n"
				"	}\n"
				"	float lower = floor( scaled );\n"
				"	float halfWidth = softness * 0.5;\n"
				"	return ( lower + smoothstep( 0.5 - halfWidth, 0.5 + halfWidth, scaled - lower ) ) / steps;\n"
				"}\n"
				"vec3 CelQuantizeLight( vec3 light ) {\n"
				"	light = max( light, vec3( 0.0 ) );\n"
				"	if ( rp_celParams.x <= 0.5 ) {\n"
				"		return light;\n"
				"	}\n"
				"	float peak = max( max( light.r, light.g ), light.b );\n"
				"	if ( peak <= 0.0 || peak >= 1.0 ) {\n"
				"		return light;\n"
				"	}\n"
				"	return light * ( CelLadder( peak ) / peak );\n"
				"}\n"
				"vec3 CelSpecularTerm( vec3 term ) {\n"
				"	if ( rp_celParams.x <= 0.5 || rp_celParams.z <= 0.5 ) {\n"
				"		return term;\n"
				"	}\n"
				"	term = clamp( term, 0.0, 1.0 );\n"
				"	return vec3( CelLadder( term.r ), CelLadder( term.g ), CelLadder( term.b ) );\n"
				"}\n";
		}
	} else {
		prelude += "precision highp float;\nprecision highp int;\n";
		prelude += va( "#define ATTR_POSITION layout(location = %d) in\n#define ATTR_TEXCOORD layout(location = %d) in\n"
			"#define ATTR_NORMAL layout(location = %d) in\n#define ATTR_TANGENT0 layout(location = %d) in\n"
			"#define ATTR_TANGENT1 layout(location = %d) in\n#define ATTR_COLOR layout(location = %d) in\n"
			"#define ATTR_COLOR2 layout(location = %d) in\n#define ATTR_INSTANCE0 layout(location = %d) in\n"
			"#define ATTR_INSTANCE1 layout(location = %d) in\n#define ATTR_INSTANCE2 layout(location = %d) in\n"
			"#define ATTR_INSTANCE3 layout(location = %d) in\n#define ATTR_INSTANCE4 layout(location = %d) in\n"
			"#define ATTR_INSTANCE5 layout(location = %d) in\n#define ATTR_INSTANCE6 layout(location = %d) in\n"
			"#define ATTR_INSTANCE7 layout(location = %d) in\n",
			GLES3_ATTRIB_POSITION, GLES3_ATTRIB_TEXCOORD, GLES3_ATTRIB_NORMAL, GLES3_ATTRIB_TANGENT0,
			GLES3_ATTRIB_TANGENT1, GLES3_ATTRIB_COLOR, GLES3_ATTRIB_COLOR2, GLES3_ATTRIB_INSTANCE0,
			GLES3_ATTRIB_INSTANCE0 + 1, GLES3_ATTRIB_INSTANCE0 + 2, GLES3_ATTRIB_INSTANCE0 + 3, GLES3_ATTRIB_INSTANCE0 + 4,
			GLES3_ATTRIB_INSTANCE0 + 5, GLES3_ATTRIB_INSTANCE0 + 6, GLES3_ATTRIB_INSTANCE0 + 7 );
	}
	return prelude;
}

// The sources of a program's variant: the prelude and the program's own text.
static bool R_GLES3_ProgramSources( gles3ProgramId_t id, int variant, idStr &vs, idStr &fs ) {
	const char *vsBody = R_GLES3_ProgramSource( id, false );
	const char *fsBody = R_GLES3_ProgramSource( id, true );
	if ( vsBody == NULL || fsBody == NULL ) {
		return false;
	}
	vs = R_GLES3_ProgramPrelude( variant, false ) + vsBody;
	fs = R_GLES3_ProgramPrelude( variant, true );
	if ( ( variant & GLES3_VAR_ALPHA_TEST ) != 0 && id >= GLES3_PROG_MAT_HEATHAZE && id <= GLES3_PROG_MAT_SCREEN_PROCESS ) {
		// a program stage with an alphaTest of its own: the test after the program (only these variants discard)
		fs += "#define main ProgramMain\n";
		fs += fsBody;
		fs += "\n#undef main\nuniform mediump vec4 rp_alphaTest;\nvoid main() {\n	ProgramMain();\n"
			"	if ( rp_alphaTest.y < 1.5 ? !( fragColor.a > rp_alphaTest.x ) : rp_alphaTest.y < 2.5 ? fragColor.a < rp_alphaTest.x\n"
			"			: !( fragColor.a < rp_alphaTest.x ) ) {\n		discard;\n	}\n}\n";
		return true;
	}
	fs += fsBody;
	return true;
}

// the shader cache's entries of this backend: kind 16 in the width field
static const int GLES3_CACHE_KIND_BINARY = 16;
static const int GLES3_CACHE_VERSION = 1;	// bump when a program is made differently from the same sources

static uint64 R_GLES3_BinaryKey( const idStr &vs, const idStr &fs ) {
	const char *driver = opr06gpu::DriverIdentity();
	uint64 key = opr06Hash64( vs.c_str(), vs.Length(), 0x4F50523036455333ull );
	key = opr06Hash64( fs.c_str(), fs.Length(), key );
	return opr06Hash64( driver, strlen( driver ), key );
}

// The list, written whole through a temporary file: a write cut short leaves the previous list.
static void R_GLES3_SaveKnownPrograms( void ) {
	gles3Warmup_t &warmup = R_GLES3_Warmup();
	if ( warmup.listPath.empty() ) {
		return;
	}
	const std::string temporary = warmup.listPath + ".new";
	FILE *file = fopen( temporary.c_str(), "w" );
	if ( file == NULL ) {
		return;
	}
	bool written = true;
	for ( const uint64 key : warmup.known ) {
		written = fprintf( file, "%s %x\n", R_GLES3_ProgramName( static_cast<gles3ProgramId_t>( key >> 32 ) ),
			static_cast<unsigned int>( key & 0xffffffffu ) ) > 0 && written;
	}
	written = fclose( file ) == 0 && written;
	if ( !written || rename( temporary.c_str(), warmup.listPath.c_str() ) != 0 ) {
		remove( temporary.c_str() );
	}
}

// A program built for the first time: onto the list at once (the app can be killed any time). The build that
// found it already stalled its frame far longer than this write.
static void R_GLES3_RememberProgram( uint64 key ) {
	gles3Warmup_t &warmup = R_GLES3_Warmup();
	if ( warmup.listPath.empty() || !warmup.knownSet.insert( key ).second ) {
		return;
	}
	warmup.known.push_back( key );
	R_GLES3_SaveKnownPrograms();
}

// With the context, when the shader cache starts: reads the list and has a thread read the binaries of its programs.
static void R_GLES3_StartWarmupReader( const char *root ) {
	gles3Warmup_t &warmup = R_GLES3_Warmup();
	if ( warmup.reader.joinable() ) {
		warmup.reader.join();
	}
	warmup.listPath = std::string( root ) + "/openpr06_gles3_programs.txt";
	warmup.known.clear();
	warmup.knownSet.clear();
	warmup.blobs.clear();
	warmup.read.store( false, std::memory_order_relaxed );
	bool unknown = false;
	if ( FILE *file = fopen( warmup.listPath.c_str(), "r" ) ) {
		char name[64];
		unsigned int variant = 0;
		while ( fscanf( file, "%63s %x", name, &variant ) == 2 ) {
			const int id = R_GLES3_ProgramIdByName( name );
			if ( id < 0 ) {
				unknown = true;		// a program this build does not have
				continue;
			}
			const uint64 key = ( static_cast<uint64>( id ) << 32 ) | variant;
			if ( warmup.knownSet.insert( key ).second ) {
				warmup.known.push_back( key );
			}
		}
		fclose( file );
	}
	if ( unknown ) {
		R_GLES3_SaveKnownPrograms();
	}
	std::vector<uint64> keys;
	if ( r_gles3ProgramBinaries.GetBool() && opr06gpu::DriverIdentity()[0] != '\0' && opr06BlobCache::Shaders().IsInitialized() ) {
		for ( const uint64 program : warmup.known ) {
			idStr vs, fs;
			if ( R_GLES3_ProgramSources( static_cast<gles3ProgramId_t>( program >> 32 ), static_cast<int>( program & 0xffffffffu ), vs, fs ) ) {
				keys.push_back( R_GLES3_BinaryKey( vs, fs ) );
			}
		}
	}
	if ( keys.empty() ) {
		warmup.read.store( true, std::memory_order_release );
		return;
	}
	warmup.reader = std::thread( []( std::vector<uint64> wanted ) {
		pthread_setname_np( pthread_self(), "R_ProgramRead" );
		gles3Warmup_t &warmup = R_GLES3_Warmup();
		opr06BlobCache &cache = opr06BlobCache::Shaders();
		for ( const uint64 key : wanted ) {
			std::vector<uint8_t> blob;
			size_t size = 0;
			if ( cache.TryGetFromDisk( key, GLES3_CACHE_KIND_BINARY, GLES3_CACHE_VERSION, 0, blob, &size ) ) {
				blob.resize( size );
				warmup.blobs[key].swap( blob );
			}
		}
		warmup.read.store( true, std::memory_order_release );
	}, std::move( keys ) );
}

static void R_GLES3_StartCache( void ) {
	if ( gles3CacheStarted ) {
		return;
	}
	gles3CacheStarted = true;	// (tried once per GL init)
	const char *root = SDL_GetAndroidCachePath();
	if ( root != NULL && root[0] != '\0' ) {
		// the RAM copies serve a context made again: as many as the BFG port keeps (64 MB, 16 MB on 32 bit), a
		// low memory notice empties them
		opr06BlobCache::Shaders().Init( std::string( root ) + "/openpr06_shaders", 64ull * 1024 * 1024,
			sizeof( void * ) >= 8 ? 64u * 1024 * 1024 : 16u * 1024 * 1024 );
		R_GLES3_StartWarmupReader( root );
	}
}


static bool R_GLES3_LoadBinary( GLuint program, uint64 key ) {
	opr06BlobCache &cache = opr06BlobCache::Shaders();
	std::vector<uint8_t> blob;
	size_t size = 0;
	gles3Warmup_t &warmup = R_GLES3_Warmup();
	const auto read = warmup.read.load( std::memory_order_acquire ) ? warmup.blobs.find( key ) : warmup.blobs.end();
	if ( read != warmup.blobs.end() ) {
		blob.swap( read->second );
		size = blob.size();
		warmup.blobs.erase( read );
	} else if ( !cache.TryGetFromRam( key, blob, &size ) ) {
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
	prog.slotsUploaded.clear();
	for ( int unit = 0; unit < 16; unit++ ) {	// 8 and up: untracked units (the shadow atlases and cache, the slots' falloffs, PCSS's raw depth)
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
	idStr vs, fs;
	if ( !R_GLES3_ProgramSources( prog.id, prog.variant, vs, fs ) ) {
		common->Warning( "GLES3: program %s has no source", name );
		return false;
	}

	prog.program = glCreateProgram();
	const bool binaries = r_gles3ProgramBinaries.GetBool() && opr06gpu::DriverIdentity()[0] != '\0';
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
		if ( !slot->failed ) {
			R_GLES3_RememberProgram( key );
		}
	}
	return slot->failed ? NULL : slot;
}

/*
==================
R_GLES3_WarmPrograms

A level load, with the context: builds every program the game has built before that is not built yet, from the
binaries the reader took off the disk meanwhile.
==================
*/
void R_GLES3_WarmPrograms( void ) {
	R_GLES3_StartCache();
	gles3Warmup_t &warmup = R_GLES3_Warmup();
	if ( warmup.reader.joinable() ) {
		warmup.reader.join();
	}
	const int start = Sys_Milliseconds();
	const int compiledBefore = gles3Compiled;
	const int binariesBefore = gles3FromBinaries;
	int built = 0, failed = 0;
	for ( size_t i = 0; i < warmup.known.size(); ) {
		const uint64 key = warmup.known[i];
		const gles3ProgramMap_t &programs = R_GLES3_ProgramMap();
		if ( programs.find( key ) != programs.end() ) {
			i++;
			continue;
		}
		built++;
		if ( R_GLES3_Program( static_cast<gles3ProgramId_t>( key >> 32 ), static_cast<int>( key & 0xffffffffu ) ) == NULL ) {
			// a variant this build no longer makes: off the list
			warmup.knownSet.erase( key );
			warmup.known.erase( warmup.known.begin() + i );
			R_GLES3_SaveKnownPrograms();
			failed++;
			continue;
		}
		i++;
	}
	warmup.blobs.clear();	// what no program took: a binary the driver refused, a program built already
	if ( built > 0 ) {
		common->Printf( "GLES3: %d programs built ahead in %d msec: %d from the driver's binaries, %d compiled, %d failed\n",
			built, Sys_Milliseconds() - start, gles3FromBinaries - binariesBefore, gles3Compiled - compiledBefore, failed );
	}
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
	gles3Warmup_t &warmup = R_GLES3_Warmup();
	if ( warmup.reader.joinable() ) {
		warmup.reader.join();
	}
	warmup.blobs.clear();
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
