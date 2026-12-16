// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	PREY's ARB programs (glprogs/*.vfp of its packs) rewritten as GLSL ES
	3.00, statement for statement: what the materials name ("program skin.vfp",
	"vertexProgram vertexScale.vp" with "fragmentProgram parallaxExp.vfp") is
	drawn by these (gles3_MaterialPrograms.cpp binds them as the ARB2 path
	does).

	ARB semantics kept: DP3 / DP4 broadcast to every component, unsaturated
	dot products (the framebuffer clamps; the interactions end in a floor of 0,
	as draw_arb2.cpp gives them one for its float target: light never darkens,
	and a pixel facing away skips its shadow lookups), TXP is textureProj, KIL kills when
	any component is negative, a missing result.color component reads the
	texture's. The programs' environment:

	material stages (draw_common.cpp's RB_SetProgramEnvironment / Space):
	  fragment env[0]  rp_env0: the view's share of _currentRender (w / image w, h / image h)
	  fragment env[1]  rp_env1: fragment position to 0..1 (1 / w, 1 / h)
	  vertex env[5]    rp_localViewOrigin, env[6..8] rp_modelX..Z (the model matrix rows)
	  vertex locals    rp_vertexParm0, 1 (vertexParm 0, 1)
	  fragment locals  rp_user0..7 (fragmentParm n, or vertexParm n when the stage has none)
	interactions (draw_arb2.cpp's RB_ARB2_DrawShaderInteraction, PP_* of tr_local.h):
	  vertex env[4] rp_localLightOrigin, [5] rp_localViewOrigin, [6..8] rp_lightProjectS..Q, [9] rp_lightFalloffS,
	  [16] rp_vertexColorModulate / rp_vertexColorAdd (the packed colour mode: colour * modulate + add)
	  fragment env[0]  rp_env0: the stage colour times the light's
	  vertex local[0]  rp_vertexParm0, fragment locals rp_user0..7 (fragmentParm n)

	The distortion programs scale their deform by projection row 0's scale term
	alone over the view distance (openPR06's off-axis safe form of retail's dot
	with the whole row, draw_arb2.cpp). The heat haze family and distort may
	test the scene depth before their final screen read (PROGRAM_C,
	ARBHeatHazeDepthReject.h's rewrite): a refracted sample nearer than the
	surface falls back to the pixel straight behind it.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "gles3_ShadowGLSL.h"

// gles3_Shaders.cpp's GLES3_GLSL_TRANSFORM: one expression for every program
#define GLES3_MAT_TRANSFORM \
	"uniform vec4 rp_vpX;\nuniform vec4 rp_vpY;\nuniform vec4 rp_vpZ;\nuniform vec4 rp_vpW;\n" \
	"#if defined( INSTANCED )\n" \
	"ATTR_INSTANCE0 vec4 a_instanceX;\nATTR_INSTANCE1 vec4 a_instanceY;\nATTR_INSTANCE2 vec4 a_instanceZ;\n" \
	"#define MODEL_X a_instanceX\n#define MODEL_Y a_instanceY\n#define MODEL_Z a_instanceZ\n" \
	"#else\n" \
	"uniform vec4 rp_modelX;\nuniform vec4 rp_modelY;\nuniform vec4 rp_modelZ;\n" \
	"#define MODEL_X rp_modelX\n#define MODEL_Y rp_modelY\n#define MODEL_Z rp_modelZ\n" \
	"#endif\n" \
	"invariant gl_Position;\n" \
	"vec4 TRANSFORM_POSITION( vec4 p ) {\n" \
	"	vec4 world = vec4( dot( p, MODEL_X ), dot( p, MODEL_Y ), dot( p, MODEL_Z ), 1.0 );\n" \
	"	return vec4( dot( world, rp_vpX ), dot( world, rp_vpY ), dot( world, rp_vpZ ), dot( world, rp_vpW ) );\n" \
	"}\n" \
	"vec4 WORLD_POSITION( vec4 p ) {\n" \
	"	return vec4( dot( p, MODEL_X ), dot( p, MODEL_Y ), dot( p, MODEL_Z ), 1.0 );\n" \
	"}\n" \
	"vec3 WORLD_VECTOR( vec3 v ) {\n" \
	"	return vec3( dot( v, MODEL_X.xyz ), dot( v, MODEL_Y.xyz ), dot( v, MODEL_Z.xyz ) );\n" \
	"}\n" \
	"vec3 LOCAL_VECTOR( vec3 v ) {	// a world vector in the model's space: the rows' transpose, R_GlobalPointToLocal's\n" \
	"	return v.x * MODEL_X.xyz + v.y * MODEL_Y.xyz + v.z * MODEL_Z.xyz;\n" \
	"}\n"

// the deform magnitude of the distortion programs: projection row 0's scale term over the view distance, at most 0.02
#define GLES3_MAT_DEFORM \
	"uniform vec4 rp_modelViewZ;\nuniform vec4 rp_projectionX;\nuniform vec4 rp_projectionW;\n" \
	"float DeformScale( vec4 position ) {\n" \
	"	float viewZ = dot( position, rp_modelViewZ );\n" \
	"	float w = max( dot( vec4( 1.0, 0.0, viewZ, 1.0 ), rp_projectionW ), 1.0 );\n" \
	"	return min( rp_projectionX.x / w, 0.02 );\n" \
	"}\n"

// the scene depth test of the haze family's final screen read: c is the _currentRender coordinate
#define GLES3_MAT_DEPTH_REJECT \
	"#if defined( PROGRAM_C )\n" \
	"uniform highp sampler2D u_tex7;\n" \
	"uniform vec4 rp_hazeDepth;\n" \
	"vec4 DepthReject( vec4 c ) {\n" \
	"	vec2 depthCoord = c.xy / rp_env0.xy * rp_hazeDepth.xy;\n" \
	"	float nearer = texture( u_tex7, depthCoord ).x - gl_FragCoord.z + rp_hazeDepth.z;\n" \
	"	return nearer < 0.0 ? gl_FragCoord * rp_env1 * rp_env0 : c;\n" \
	"}\n" \
	"#else\n" \
	"vec4 DepthReject( vec4 c ) { return c; }\n" \
	"#endif\n"

/*
===============================================================================

	heatHaze.vfp, heatHazeWithMask.vfp (PROGRAM_A), heatHazeWithMaskAndVertex.vfp
	(PROGRAM_A and PROGRAM_B): _currentRender (0) refracted by a normal map (1),
	a mask (2) killing where it is faint

===============================================================================
*/
static const char *const gles3HeatHazeVS = GLES3_MAT_TRANSFORM GLES3_MAT_DEFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_COLOR vec4 a_color;
uniform vec4 rp_vertexParm0;	// scroll
uniform vec4 rp_vertexParm1;	// deform magnitude
out vec4 v_texCoord0;
out vec4 v_texCoord1;
out vec4 v_deform;
out mediump vec4 v_color;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
	vec4 st = vec4( a_texCoord.xy, 0.0, 1.0 );
	v_texCoord0 = st;
	v_texCoord1 = st + rp_vertexParm0;
	v_deform = vec4( DeformScale( a_position ) ) * rp_vertexParm1;
	v_color = a_color;
}
)glsl";

static const char *const gles3HeatHazeFS = R"glsl(
uniform sampler2D u_tex0;
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
#if defined( PROGRAM_A )
uniform sampler2D u_tex2;
#endif
uniform vec4 rp_env0;
uniform vec4 rp_env1;
)glsl" GLES3_MAT_DEPTH_REJECT R"glsl(
in vec4 v_texCoord0;
in vec4 v_texCoord1;
in vec4 v_deform;
in mediump vec4 v_color;
layout(location = 0) out vec4 fragColor;
void main() {
#if defined( PROGRAM_A )
	vec4 mask = texture( u_tex2, v_texCoord0.xy );
#if defined( PROGRAM_B )
	mask.xy *= v_color.xy;
#endif
	mask.xy -= 0.01;
	if ( any( lessThan( mask, vec4( 0.0 ) ) ) ) {
		discard;
	}
#endif
	vec4 localNormal = BumpTexel( texture( u_tex1, v_texCoord1.xy ) );
	localNormal.x = localNormal.a;
	localNormal = localNormal * 2.0 - 1.0;
#if defined( PROGRAM_A )
	localNormal *= mask;
#endif
	vec4 r0 = clamp( localNormal * v_deform + gl_FragCoord * rp_env1, 0.0, 1.0 );
	r0 = DepthReject( r0 * rp_env0 );
	fragColor = texture( u_tex0, r0.xy );
}
)glsl";

/*
===============================================================================

	distort.vfp: _currentRender (0) refracted by a normal map (1) turned to eye
	space, weighted by how much the surface faces the viewer

===============================================================================
*/
static const char *const gles3DistortVS = GLES3_MAT_TRANSFORM GLES3_MAT_DEFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_NORMAL vec3 a_normal;
ATTR_TANGENT0 vec3 a_tangent0;
ATTR_TANGENT1 vec3 a_tangent1;
uniform vec4 rp_vertexParm0;	// scroll
uniform vec4 rp_vertexParm1;	// deform magnitude
uniform vec4 rp_modelViewX;
uniform vec4 rp_modelViewY;
uniform vec4 rp_localViewOrigin;
out vec4 v_texCoord0;
out vec4 v_deform;
out vec3 v_tangentToEyeX;
out vec3 v_tangentToEyeY;
out vec3 v_tangentToEyeZ;
out vec3 v_toViewer;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
	vec4 st = vec4( a_texCoord.xy, 0.0, 1.0 );
	v_texCoord0 = st * rp_vertexParm0 + rp_vertexParm0.zwxy;
	v_deform = vec4( DeformScale( a_position ) ) * rp_vertexParm1;
	v_tangentToEyeX = vec3( dot( a_tangent0, rp_modelViewX.xyz ), dot( a_tangent1, rp_modelViewX.xyz ), dot( a_normal, rp_modelViewX.xyz ) );
	v_tangentToEyeY = vec3( dot( a_tangent0, rp_modelViewY.xyz ), dot( a_tangent1, rp_modelViewY.xyz ), dot( a_normal, rp_modelViewY.xyz ) );
	v_tangentToEyeZ = vec3( dot( a_tangent0, rp_modelViewZ.xyz ), dot( a_tangent1, rp_modelViewZ.xyz ), dot( a_normal, rp_modelViewZ.xyz ) );
	vec3 toViewer = rp_localViewOrigin.xyz - a_position.xyz;
	v_toViewer = vec3( dot( a_tangent0, toViewer ), dot( a_tangent1, toViewer ), dot( a_normal, toViewer ) );
}
)glsl";

static const char *const gles3DistortFS = R"glsl(
uniform sampler2D u_tex0;
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform vec4 rp_env0;
uniform vec4 rp_env1;
)glsl" GLES3_MAT_DEPTH_REJECT R"glsl(
in vec4 v_texCoord0;
in vec4 v_deform;
in vec3 v_tangentToEyeX;
in vec3 v_tangentToEyeY;
in vec3 v_tangentToEyeZ;
in vec3 v_toViewer;
layout(location = 0) out vec4 fragColor;
void main() {
	vec4 localNormal = BumpTexel( texture( u_tex1, v_texCoord0.xy ) );
	localNormal.x = localNormal.a;
	localNormal = localNormal * 2.0 - 1.0;
	localNormal.z = 0.0;
	vec3 toViewer = v_toViewer * inversesqrt( dot( v_toViewer, v_toViewer ) );
	vec4 globalNormal = vec4( dot( localNormal.xyz, v_tangentToEyeX ), dot( localNormal.xyz, v_tangentToEyeY ),
		dot( localNormal.xyz, v_tangentToEyeZ ), 0.0 );
	globalNormal *= toViewer.z;
	vec4 r0 = clamp( globalNormal * v_deform + gl_FragCoord * rp_env1, 0.0, 1.0 );
	r0 = DepthReject( r0 * rp_env0 );
	fragColor = texture( u_tex0, r0.xy );
}
)glsl";

/*
===============================================================================

	refraction.vfp, liquid.vfp, membrane.vfp, bumpyEnvironment.vfp share a
	vertex shader: the vector to the eye and the tangent frame in world space
	(the model matrix rows), the texture coordinates, the deform magnitude

===============================================================================
*/
static const char *const gles3WorldFrameVS = GLES3_MAT_TRANSFORM GLES3_MAT_DEFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_NORMAL vec3 a_normal;
ATTR_TANGENT0 vec3 a_tangent0;
ATTR_TANGENT1 vec3 a_tangent1;
uniform vec4 rp_vertexParm1;	// deform magnitude
uniform vec4 rp_localViewOrigin;
out vec4 v_texCoord0;
out vec3 v_globalEye;
out vec3 v_tangentToWorldX;
out vec3 v_tangentToWorldY;
out vec3 v_tangentToWorldZ;
out vec4 v_deform;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
	v_texCoord0 = vec4( a_texCoord.xy, 0.0, 1.0 );
	vec3 toEye = rp_localViewOrigin.xyz - a_position.xyz;
	v_globalEye = vec3( dot( toEye, MODEL_X.xyz ), dot( toEye, MODEL_Y.xyz ), dot( toEye, MODEL_Z.xyz ) );
	v_tangentToWorldX = vec3( dot( a_tangent0, MODEL_X.xyz ), dot( a_tangent1, MODEL_X.xyz ), dot( a_normal, MODEL_X.xyz ) );
	v_tangentToWorldY = vec3( dot( a_tangent0, MODEL_Y.xyz ), dot( a_tangent1, MODEL_Y.xyz ), dot( a_normal, MODEL_Y.xyz ) );
	v_tangentToWorldZ = vec3( dot( a_tangent0, MODEL_Z.xyz ), dot( a_tangent1, MODEL_Z.xyz ), dot( a_normal, MODEL_Z.xyz ) );
	v_deform = vec4( DeformScale( a_position ) ) * rp_vertexParm1;
}
)glsl";

#define GLES3_MAT_WORLD_FRAME_IN \
	"in vec4 v_texCoord0;\nin vec3 v_globalEye;\nin vec3 v_tangentToWorldX;\nin vec3 v_tangentToWorldY;\n" \
	"in vec3 v_tangentToWorldZ;\nin vec4 v_deform;\nlayout(location = 0) out vec4 fragColor;\n" \
	"vec3 ToWorld( vec4 n ) {\n" \
	"	return vec3( dot( n.xyz, v_tangentToWorldX ), dot( n.xyz, v_tangentToWorldY ), dot( n.xyz, v_tangentToWorldZ ) );\n" \
	"}\n"

// refraction.vfp: _currentRender (2) refracted by a normal map (1), a fresnel term of local[2].x
static const char *const gles3RefractionFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform vec4 rp_env0;
uniform vec4 rp_env1;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
)glsl" GLES3_MAT_WORLD_FRAME_IN R"glsl(
void main() {
	vec4 localNormal = BumpTexel( texture( u_tex1, v_texCoord0.xy ) ).wyzx * 2.0 - 1.0;
	vec3 globalNormal = normalize( ToWorld( localNormal ) );
	vec3 globalEye = v_globalEye * inversesqrt( dot( v_globalEye, v_globalEye ) );
	float vDotN = dot( globalEye, globalNormal );
	float fresnel = pow( 1.0 - vDotN, rp_user2.x );
	vec4 r1 = clamp( vec4( globalNormal, 0.0 ) * v_deform + gl_FragCoord * rp_env1, 0.0, 1.0 ) * rp_env0;
	vec4 screen = texture( u_tex2, r1.xy );
	vec4 color = screen * rp_user0 + vec4( fresnel * 0.3 ) * rp_user1;
	fragColor = vec4( color.xyz, screen.a );
}
)glsl";

// liquid.vfp: four scrolled samples of a normal map (1), the environment cube (0) reflected, _currentRender (2) refracted
static const char *const gles3LiquidFS = R"glsl(
uniform samplerCube u_tex0;
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform vec4 rp_env0;
uniform vec4 rp_env1;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
uniform vec4 rp_user3;		// scroll
)glsl" GLES3_MAT_WORLD_FRAME_IN R"glsl(
void main() {
	vec4 scroll = rp_user3;
	vec4 localNormal = BumpTexel( texture( u_tex1, ( ( scroll * 0.02 + v_texCoord0 ) * 0.9 ).xy ) );
	localNormal += BumpTexel( texture( u_tex1, ( ( scroll.zyxy * 0.1 + v_texCoord0 ) * 0.125 ).xy ) );
	localNormal += BumpTexel( texture( u_tex1, ( ( scroll.wxxy * -0.17 + v_texCoord0 ) * 0.5 ).xy ) );
	localNormal += BumpTexel( texture( u_tex1, ( ( scroll.wwxy * 0.2 + v_texCoord0 ) * 0.25 ).xy ) );
	localNormal = localNormal.agbr * 2.0 - 4.0;
	localNormal.xy *= 1.5;
	vec3 globalNormal = normalize( ToWorld( localNormal ) );
	vec3 globalEye = v_globalEye * inversesqrt( dot( v_globalEye, v_globalEye ) );
	float vDotN = dot( globalEye, globalNormal );
	vec4 reflection = texture( u_tex0, vDotN * globalNormal * 2.0 - globalEye );
	float fresnel = pow( 1.0 - vDotN, rp_user0.x ) * rp_user0.y + rp_user0.z;
	vec4 r1 = clamp( vec4( globalNormal, 0.0 ) * v_deform + gl_FragCoord * rp_env1, 0.0, 1.0 ) * rp_env0;
	vec4 refraction = texture( u_tex2, r1.xy ) * rp_user1;
	reflection *= rp_user2;
	fragColor = vec4( mix( refraction.xyz, reflection.xyz, fresnel ), refraction.a );
}
)glsl";

// membrane.vfp: _currentRender (2) refracted, two colour maps (3, 4) mixed by fresnel, then over the screen by alpha
static const char *const gles3MembraneFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform vec4 rp_env0;
uniform vec4 rp_env1;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
)glsl" GLES3_MAT_WORLD_FRAME_IN R"glsl(
void main() {
	vec4 localNormal = BumpTexel( texture( u_tex1, v_texCoord0.xy ) ).wyzx * 2.0 - 1.0;
	vec3 globalNormal = normalize( ToWorld( localNormal ) );
	vec3 globalEye = v_globalEye * inversesqrt( dot( v_globalEye, v_globalEye ) );
	float fresnel = pow( 1.0 - dot( globalEye, globalNormal ), rp_user2.x );
	vec4 r1 = clamp( vec4( globalNormal, 0.0 ) * v_deform + gl_FragCoord * rp_env1, 0.0, 1.0 ) * rp_env0;
	vec4 screen = texture( u_tex2, r1.xy );
	vec4 c0 = texture( u_tex3, v_texCoord0.xy ) * rp_user0;
	vec4 c1 = texture( u_tex4, v_texCoord0.xy ) * rp_user1;
	vec4 c = mix( c0, c1, fresnel );
	fragColor = mix( screen, c, c.w );
}
)glsl";

// bumpyEnvironment.vfp: the environment cube (0) reflected by a normal map (1) in world space
static const char *const gles3BumpyEnvironmentFS = R"glsl(
uniform samplerCube u_tex0;
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
)glsl" GLES3_MAT_WORLD_FRAME_IN R"glsl(
void main() {
	vec4 localNormal = BumpTexel( texture( u_tex1, v_texCoord0.xy ) );
	localNormal.x = localNormal.a;
	localNormal = localNormal * 2.0 - 1.0;
	localNormal.xyz *= inversesqrt( dot( localNormal.xyz, localNormal.xyz ) );
	vec3 globalNormal = ToWorld( localNormal );
	vec3 globalEye = v_globalEye * inversesqrt( dot( v_globalEye, v_globalEye ) );
	fragColor = texture( u_tex0, dot( globalEye, globalNormal ) * globalNormal * 2.0 - globalEye );
}
)glsl";

/*
===============================================================================

	depthSprite.vfp: a sprite pushed back into the scene by a depth map (2)

===============================================================================
*/
static const char *const gles3DepthSpriteVS = GLES3_MAT_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_COLOR vec4 a_color;
out vec2 v_texCoord;
out mediump vec4 v_color;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
	v_texCoord = a_texCoord.xy;
	v_color = a_color;
}
)glsl";

static const char *const gles3DepthSpriteFS = R"glsl(
uniform sampler2D u_tex0;
uniform sampler2D u_tex2;
in vec2 v_texCoord;
in mediump vec4 v_color;
layout(location = 0) out mediump vec4 fragColor;
void main() {
	fragColor = texture( u_tex0, v_texCoord ) * v_color;
	gl_FragDepth = gl_FragCoord.z - texture( u_tex2, v_texCoord ).r * 0.003;
}
)glsl";

/*
===============================================================================

	screenEffect.vfp, radialBlur.vfp, screenProcess.vfp: the game's full
	screen effects over _currentRender / _scratch (0)

===============================================================================
*/
static const char *const gles3ScreenVS = GLES3_MAT_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
out vec4 v_texCoord0;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
	v_texCoord0 = vec4( a_texCoord.xy, 0.0, 1.0 );
}
)glsl";

// the common grading of screenEffect and radialBlur: blurred colour, the screen's, desaturation, contrast, tint, offset
#define GLES3_MAT_SCREEN_GRADE \
	"uniform vec4 rp_user0;\nuniform vec4 rp_user1;\nuniform vec4 rp_user2;\nuniform vec4 rp_user3;\nuniform vec4 rp_user4;\n" \
	"uniform vec4 rp_user5;\n" \
	"vec4 Grade( vec4 color, vec4 screen ) {\n" \
	"	color = clamp( rp_user1.x * color + rp_user1.y, 0.0, 1.0 );\n" \
	"	color = mix( color, screen, rp_user0.z );\n" \
	"	float gray = dot( color.xyz, vec3( 0.3, 0.5, 0.1 ) );\n" \
	"	color = mix( vec4( gray ), color, rp_user2.x );\n" \
	"	color = mix( vec4( rp_user3.y ), color, rp_user3.x );\n" \
	"	color = mix( color, rp_user4, gray * rp_user4.a );\n" \
	"	return color * 0.95 + rp_user5;\n" \
	"}\n"

static const char *const gles3ScreenEffectFS = R"glsl(
uniform sampler2D u_tex0;
uniform sampler2D u_tex2;
uniform vec4 rp_env0;
)glsl" GLES3_MAT_SCREEN_GRADE R"glsl(
in vec4 v_texCoord0;
layout(location = 0) out vec4 fragColor;
const vec2 taps[12] = vec2[12](
	vec2( -0.326212, -0.405805 ), vec2( -0.840144, -0.073580 ), vec2( -0.695914, 0.457137 ), vec2( -0.203345, 0.620716 ),
	vec2( 0.962340, -0.194983 ), vec2( 0.473434, -0.480026 ), vec2( 0.519456, 0.767022 ), vec2( 0.185461, -0.893124 ),
	vec2( 0.507431, 0.064425 ), vec2( 0.896420, 0.412458 ), vec2( -0.321940, -0.932615 ), vec2( -0.791559, -0.597705 ) );
void main() {
	vec4 pos = v_texCoord0 * rp_env0;
	vec4 color = vec4( 0.0 );
	for ( int i = 0; i < 12; i++ ) {
		color += texture( u_tex0, taps[i] * rp_user0.x + pos.xy ) * rp_user0.y;
	}
	vec4 screen = texture( u_tex0, pos.xy );
	color = Grade( color, screen );
	vec4 mask = texture( u_tex2, v_texCoord0.xy );
	color = mix( screen, color, mask );
	fragColor = vec4( color.xyz, screen.a );
}
)glsl";

static const char *const gles3RadialBlurFS = R"glsl(
uniform sampler2D u_tex0;
uniform vec4 rp_env0;
)glsl" GLES3_MAT_SCREEN_GRADE R"glsl(
in vec4 v_texCoord0;
layout(location = 0) out vec4 fragColor;
void main() {
	vec4 pos = v_texCoord0 * rp_env0;
	vec4 half_ = rp_env0 * 0.5;
	vec4 r1 = pos - half_;
	vec4 color = vec4( 0.0 );
	float displace = 1.0;
	for ( int i = 0; i < 8; i++ ) {
		color += texture( u_tex0, ( r1 * displace + half_ ).xy ) * rp_user0.y;
		displace -= rp_user0.x;
	}
	fragColor = Grade( color, texture( u_tex0, pos.xy ) );
}
)glsl";

static const char *const gles3ScreenProcessFS = R"glsl(
uniform sampler2D u_tex0;
uniform vec4 rp_env0;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
uniform vec4 rp_user3;
in vec4 v_texCoord0;
layout(location = 0) out vec4 fragColor;
void main() {
	vec4 color = texture( u_tex0, ( v_texCoord0 * rp_env0 ).xy );
	float gray = dot( color.xyz, vec3( 0.3, 0.5, 0.1 ) );
	color = mix( vec4( gray ), color, rp_user0 );
	color = mix( vec4( rp_user1.y ), color, rp_user1.x );
	color = color * rp_user2 + rp_user3;
	color.a = 0.2;
	fragColor = color;
}
)glsl";

/*
===============================================================================

	Interaction programs: one vertex shader (every PREY interaction vertex
	program writes the same: the light and the viewer in tangent space, the
	texture coordinates, the falloff and projection coordinates, the vertex
	colour), PROGRAM_D for vertexScale.vp's scaled texture coordinates

	units: 0 the normalization cube (the ambient one for ambient lights), 1
	the stage's normal map, 2 the light's falloff, 3 the light's image, 4..7
	the stage's fragment maps (black where it names none; 6 the specular
	table)

===============================================================================
*/
static const char *const gles3PreyInteractionVS = GLES3_MAT_TRANSFORM GLES3_GLSL_SHADOW_VS R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_NORMAL vec3 a_normal;
ATTR_TANGENT0 vec3 a_tangent0;
ATTR_TANGENT1 vec3 a_tangent1;
ATTR_COLOR vec4 a_color;
uniform vec4 rp_localLightOrigin;	// INSTANCED: these and the light's planes are the world's (the instances of one
uniform vec4 rp_localViewOrigin;	// geometry, gles3_MaterialPrograms.cpp's RB_GLES3_DrawInteractionProgramStage)
uniform vec4 rp_lightProjectS;
uniform vec4 rp_lightProjectT;
uniform vec4 rp_lightProjectQ;
uniform vec4 rp_lightFalloffS;
uniform mediump vec4 rp_vertexColorModulate;
uniform mediump vec4 rp_vertexColorAdd;
uniform vec4 rp_vertexParm0;
out vec4 v_toLight;
out vec4 v_texCoord1;
out vec4 v_falloff;
out vec4 v_lightProjection;
out vec4 v_toViewer;
out mediump vec4 v_color;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
#if defined( INSTANCED )
	vec4 position = WORLD_POSITION( a_position );
	vec3 toLight = LOCAL_VECTOR( rp_localLightOrigin.xyz - position.xyz );
	vec3 toViewer = LOCAL_VECTOR( rp_localViewOrigin.xyz - position.xyz );
#else
	vec4 position = a_position;
	vec3 toLight = rp_localLightOrigin.xyz - a_position.xyz;
	vec3 toViewer = rp_localViewOrigin.xyz - a_position.xyz;
#endif
	v_toLight = vec4( dot( a_tangent0, toLight ), dot( a_tangent1, toLight ), dot( a_normal, toLight ), 1.0 );
#if defined( PROGRAM_D )
	v_texCoord1 = vec4( a_texCoord.xy * rp_vertexParm0.xy + rp_vertexParm0.zw, 0.0, 1.0 );
#else
	v_texCoord1 = vec4( a_texCoord.xy, 0.0, 1.0 );
#endif
	v_falloff = vec4( dot( position, rp_lightFalloffS ), 0.5, 0.0, 1.0 );
	v_lightProjection = vec4( dot( position, rp_lightProjectS ), dot( position, rp_lightProjectT ), 0.0,
		dot( position, rp_lightProjectQ ) );
	v_toViewer = vec4( dot( a_tangent0, toViewer ), dot( a_tangent1, toViewer ), dot( a_normal, toViewer ), 1.0 );
	v_color = a_color * rp_vertexColorModulate + rp_vertexColorAdd;
#if defined( INSTANCED )
	// the shadow's rows and the light origin are the world's: the receiver in world space
	ShadowVertex( position, WORLD_VECTOR( a_normal ) );
#else
	ShadowVertex( a_position, a_normal );
#endif
}
)glsl";

#define GLES3_PREY_INTERACTION_IN GLES3_GLSL_SHADOW_FS GLES3_GLSL_MATERIAL_TEXTURE \
	"in vec4 v_toLight;\nin vec4 v_texCoord1;\nin vec4 v_falloff;\nin vec4 v_lightProjection;\nin vec4 v_toViewer;\n" \
	"in mediump vec4 v_color;\nuniform mediump vec4 rp_env0;\nlayout(location = 0) out mediump vec4 fragColor;\n" \
	"vec4 NormalizeAll( vec4 v ) { return v * inversesqrt( dot( v.xyz, v.xyz ) ); }\n" \
	"vec4 LightFalloffAndImage( sampler2D falloff, sampler2D image ) {\n" \
	"	vec4 light = textureProj( image, v_lightProjection ) * textureProj( falloff, v_falloff );\n" \
	"#if !defined( SHADOW_DEBUG ) && !defined( SHADOW_EVERY )\n" \
	"	if ( max( max( light.r, light.g ), light.b ) < 0.0002 ) { discard; }	// black whatever the surface: its maps are not read\n" \
	"#endif\n" \
	"	return light;\n" \
	"}\n"

// the rxgb normal of unit 1 at the coordinate, normalized
#define GLES3_PREY_RXGB_NORMAL \
	"mediump vec4 RxgbNormal( vec2 tc ) {\n" \
	"	mediump vec4 n = BumpTexel( MaterialTexture( u_tex1, tc ) );\n" \
	"	n.x = n.a;\n" \
	"	n.xyz = n.xyz * 2.0 - 1.0;\n" \
	"	n.xyz *= inversesqrt( dot( n.xyz, n.xyz ) );\n" \
	"	return n;\n" \
	"}\n"

static const char *const gles3SkinFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform sampler2D u_tex6;
uniform sampler2D u_tex7;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
uniform vec4 rp_user3;
uniform vec4 rp_user4;
uniform vec4 rp_user5;
uniform vec4 rp_user6;
)glsl" GLES3_PREY_INTERACTION_IN R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	mediump vec4 localNormal = BumpTexel( MaterialTexture( u_tex1, v_texCoord1.xy ) );
	localNormal.x = localNormal.a;
	localNormal.xyz = localNormal.xyz * 2.0 - 1.0;
	localNormal = mix( localNormal, toViewer, rp_user6.x );
	localNormal.xyz *= inversesqrt( dot( localNormal.xyz, localNormal.xyz ) );
	mediump float light = dot( toLight.xyz, localNormal.xyz );
	mediump vec4 color = MaterialTexture( u_tex4, v_texCoord1.xy ) * light;
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float s = clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 );
	mediump float specX = clamp( pow( s, rp_user4.w ), 0.0, 1.0 );
	mediump float specY = pow( s, rp_user5.w );
	mediump float rim = clamp( pow( 1.0 - dot( localNormal.xyz, toViewer.xyz ), rp_user3.x ), 0.0, 1.0 );
	specY *= rim;
	mediump vec4 r1 = specY * rp_user5;
	mediump vec4 spec = specX * rp_user4;
	color += spec * MaterialTexture( u_tex5, v_texCoord1.xy );
	color += r1 * MaterialTexture( u_tex6, v_texCoord1.xy );
	mediump vec4 sss = vec4( clamp( light * rp_user2.x + rp_user2.y, 0.0, 1.0 ) );
	sss = sss * -sss + sss;
	sss *= rp_user1;
	sss = -( light * light ) * sss + sss;
	color += sss;
	color *= clamp( 1.5 * dot( toLight.xyz, localNormal.xyz ) + 0.25, 0.0, 1.0 );
	color *= lightImage;
	color *= dot( MaterialTexture( u_tex7, v_texCoord1.xy ), rp_user0 );
	fragColor = color * rp_env0;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

static const char *const gles3InteractionMaskedFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform sampler2D u_tex7;
uniform vec4 rp_user0;
)glsl" GLES3_PREY_INTERACTION_IN GLES3_PREY_RXGB_NORMAL R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	mediump vec4 localNormal = RxgbNormal( v_texCoord1.xy );
	mediump vec4 light = dot( toLight.xyz, localNormal.xyz ) * lightImage;
	mediump vec4 color = MaterialTexture( u_tex4, v_texCoord1.xy );
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float r1 = pow( clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ), 22.0 ) * 1.4;
	mediump vec4 r2 = MaterialTexture( u_tex5, v_texCoord1.xy ) * 2.0;
	color = r1 * r2 + color;
	color = light * color * rp_env0;
	color *= dot( MaterialTexture( u_tex7, v_texCoord1.xy ), rp_user0 );
	fragColor = vec4( color.xyz * v_color.xyz, color.w * v_color.w );
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

static const char *const gles3ClothFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex6;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
uniform vec4 rp_user3;
)glsl" GLES3_PREY_INTERACTION_IN GLES3_PREY_RXGB_NORMAL R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	mediump vec4 localNormal = RxgbNormal( v_texCoord1.xy );
	mediump float light = clamp( dot( toLight.xyz, localNormal.xyz ), 0.0, 1.0 );
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float r1 = clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ) * rp_user1.x + light;
	light = clamp( light * 0.5 + 0.5, 0.0, 1.0 );
	light = clamp( light * 8.0, 0.0, 1.0 );
	light = r1 * light * rp_user1.y;
	mediump vec4 color = MaterialTexture( u_tex4, v_texCoord1.xy ) * light;
	light = clamp( dot( localNormal.xyz, toLight.xyz ) * 0.6 + 0.4, 0.0, 1.0 );
	light = ( light * -light + light ) * rp_user2.x + light;
	r1 = pow( 1.0 - clamp( dot( localNormal.xyz, toViewer.xyz ), 0.0, 1.0 ), rp_user2.y ) * rp_user2.z;
	light = pow( r1 * light, rp_user2.w );
	color = light * rp_user3.x + color;
	color *= lightImage;
	color *= dot( MaterialTexture( u_tex6, v_texCoord1.xy ), rp_user0 );
	fragColor = vec4( color.xyz * rp_env0.xyz, color.w );
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

static const char *const gles3HairFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform sampler2D u_tex6;
uniform sampler2D u_tex7;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
uniform vec4 rp_user3;
uniform vec4 rp_user4;
uniform vec4 rp_user5;
)glsl" GLES3_PREY_INTERACTION_IN GLES3_PREY_RXGB_NORMAL R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	mediump vec4 localNormal = RxgbNormal( v_texCoord1.xy );
	mediump float light = clamp( 0.75 * dot( toLight.xyz, localNormal.xyz ) + 0.25, 0.0, 1.0 );
	mediump vec4 tangent = MaterialTexture( u_tex6, v_texCoord1.xy );
	tangent.xyz = tangent.xyz * 2.0 - 1.0;
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	localNormal = mix( vec4( 0.0, 0.0, 1.0, 0.0 ), localNormal, rp_user1.x );
	localNormal.xyz *= inversesqrt( dot( localNormal.xyz, localNormal.xyz ) );
	tangent = dot( localNormal.xyz, tangent.xyz ) * -localNormal + tangent;
	tangent.xyz *= inversesqrt( dot( tangent.xyz, tangent.xyz ) );
	mediump float t1 = dot( ( localNormal * rp_user2.x + tangent ).xyz, halfAngle );
	mediump vec4 color = pow( clamp( t1 * -t1 + 1.0, 0.0, 1.0 ), rp_user3.w ) * rp_user3;
	t1 = dot( ( localNormal * rp_user2.y + tangent ).xyz, halfAngle );
	color = pow( clamp( t1 * -t1 + 1.0, 0.0, 1.0 ), rp_user4.w ) * rp_user4 + color;
	color = MaterialTexture( u_tex4, v_texCoord1.xy ) * rp_user5 * light + color;
	color *= clamp( 1.75 * dot( localNormal.xyz, toLight.xyz ) + 0.25, 0.0, 1.0 );
	color *= MaterialTexture( u_tex5, v_texCoord1.xy );
	color *= lightImage;
	color *= dot( MaterialTexture( u_tex7, v_texCoord1.xy ), rp_user0 );
	fragColor = color * rp_env0 * 0.75;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

static const char *const gles3ParallaxExpFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform sampler2D u_tex7;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
)glsl" GLES3_PREY_INTERACTION_IN GLES3_PREY_RXGB_NORMAL R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec3 toLight = v_toLight.xyz * inversesqrt( dot( v_toLight.xyz, v_toLight.xyz ) );
	mediump float viewerScale = inversesqrt( dot( v_toViewer.xyz, v_toViewer.xyz ) );
	mediump vec4 toViewer = vec4( v_toViewer.xyz * viewerScale, viewerScale );
	mediump vec4 height = MaterialTexture( u_tex7, v_texCoord1.xy ) * rp_user0.x + rp_user0.y;
	vec4 newTexCoord = height * toViewer + v_texCoord1;
	mediump vec4 localNormal = RxgbNormal( newTexCoord.xy );
	mediump float lightDot = dot( toLight, localNormal.xyz );
	mediump vec4 light = vec4( lightDot * lightImage.rgb, lightDot );
	mediump vec4 color = MaterialTexture( u_tex4, newTexCoord.xy );
	mediump vec3 halfAngle = toLight + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float spec = pow( clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ), rp_user1.x );
	color = spec * MaterialTexture( u_tex5, newTexCoord.xy ) * 2.0 + color;
	color = light * color * rp_env0;
	fragColor = vec4( color.xyz * v_color.xyz, color.w * v_color.w );
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

static const char *const gles3DeformInteractionFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform sampler2D u_tex7;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
)glsl" GLES3_PREY_INTERACTION_IN R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	vec4 newTexCoord = v_texCoord1 * rp_user0.xyxy + rp_user0.zwzw;
	mediump vec4 deform = MaterialTexture( u_tex7, newTexCoord.xy ).wyzx * 2.0 - 1.0;
	newTexCoord = deform * rp_user1 + v_texCoord1;
	mediump vec4 localNormal = BumpTexel( MaterialTexture( u_tex1, newTexCoord.xy ) );
	localNormal.xyz = localNormal.wyz * 2.0 - 1.0;
	localNormal.xyz *= inversesqrt( dot( localNormal.xyz, localNormal.xyz ) );
	mediump vec4 light = dot( toLight.xyz, localNormal.xyz ) * lightImage;
	mediump vec4 color = MaterialTexture( u_tex4, newTexCoord.xy );
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float spec = pow( clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ), rp_user2.x );
	color = spec * MaterialTexture( u_tex5, newTexCoord.xy ) * 2.0 + color;
	fragColor = light * color * rp_env0 * v_color;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

static const char *const gles3ParallaxFS = R"glsl(
uniform samplerCube u_tex0;
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform sampler2D u_tex7;
uniform vec4 rp_user0;
)glsl" GLES3_PREY_INTERACTION_IN GLES3_PREY_RXGB_NORMAL R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 toLight = texture( u_tex0, v_toLight.xyz ) * 2.0 - 1.0;
	mediump float viewerScale = inversesqrt( dot( v_toViewer.xyz, v_toViewer.xyz ) );
	mediump vec4 toViewer = viewerScale * v_toViewer;
	mediump vec4 height = MaterialTexture( u_tex7, v_texCoord1.xy ) * rp_user0.x + rp_user0.y;
	vec4 newTexCoord = height * toViewer + v_texCoord1;
	mediump vec4 localNormal = RxgbNormal( newTexCoord.xy );
	mediump float lightDot = dot( toLight.xyz, localNormal.xyz );
	mediump vec4 light = vec4( lightDot * lightImage.rgb, lightDot );
	mediump vec4 color = MaterialTexture( u_tex4, newTexCoord.xy );
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float spec = pow( clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ), 12.0 );
	color = spec * MaterialTexture( u_tex5, newTexCoord.xy ) * 2.0 + color;
	color = light * color;
	fragColor = vec4( color.xyz * rp_env0.xyz, color.w );
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

static const char *const gles3InteractionExpFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform vec4 rp_user0;
)glsl" GLES3_PREY_INTERACTION_IN GLES3_PREY_RXGB_NORMAL R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	mediump vec4 localNormal = RxgbNormal( v_texCoord1.xy );
	mediump vec4 light = dot( toLight.xyz, localNormal.xyz ) * lightImage;
	mediump vec4 color = MaterialTexture( u_tex4, v_texCoord1.xy );
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float s = clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 );
	mediump vec4 specular = MaterialTexture( u_tex5, v_texCoord1.xy );
	specular.a = specular.a * rp_user0.x + rp_user0.y;
	mediump float spec = pow( s, specular.a );
	color = spec * ( specular + specular ) + color;
	color = light * color * rp_env0;
	fragColor = vec4( color.xyz * v_color.xyz, color.w * v_color.w );
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

static const char *const gles3AtmosphereFS = R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
)glsl" GLES3_PREY_INTERACTION_IN R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	mediump float light = clamp( 1.25 * toLight.z + 0.25, 0.0, 1.0 );
	light *= clamp( dot( toLight.xyz, toViewer.xyz ) * -1.0 + 1.4, 0.0, 1.0 );
	mediump float fresnel = pow( 1.0 - toViewer.z, rp_user0.x );
	mediump vec4 color = texture( u_tex4, vec2( fresnel ) ) * rp_user1 * light;
	color = toViewer.z * toLight.z * rp_user2 + color;
	color *= lightImage;
	fragColor = color * rp_env0;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

static const char *const gles3InteractionLiquidFS = R"glsl(
uniform sampler2D u_tex1;
)glsl" GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform vec4 rp_user0;
uniform vec4 rp_user1;		// scroll
)glsl" GLES3_PREY_INTERACTION_IN R"glsl(
void main() {
	vec4 lightImage = LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	vec4 scroll = rp_user1;
	mediump vec4 localNormal = BumpTexel( MaterialTexture( u_tex1, ( ( scroll * 0.02 + v_texCoord1 ) * 0.9 ).xy ) );
	localNormal += BumpTexel( MaterialTexture( u_tex1, ( ( scroll.zyxy * 0.1 + v_texCoord1 ) * 0.125 ).xy ) );
	localNormal += BumpTexel( MaterialTexture( u_tex1, ( ( scroll.wxxy * -0.17 + v_texCoord1 ) * 0.5 ).xy ) );
	localNormal += BumpTexel( MaterialTexture( u_tex1, ( ( scroll.wwxy * 0.2 + v_texCoord1 ) * 0.25 ).xy ) );
	localNormal = localNormal.agbr * 2.0 - 4.0;
	localNormal.xy *= 1.5;
	localNormal.xyz *= inversesqrt( dot( localNormal.xyz, localNormal.xyz ) );
	mediump vec4 light = dot( toLight.xyz, localNormal.xyz ) * lightImage;
	mediump vec4 color = MaterialTexture( u_tex4, v_texCoord1.xy );
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float spec = pow( clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ), rp_user0.x );
	color = spec * MaterialTexture( u_tex5, v_texCoord1.xy ) * 2.0 + color;
	fragColor = light * color * rp_env0 * v_color;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor = max( fragColor, vec4( 0.0 ) );
	SHADOW_APPLY( fragColor.rgb );
	ShadowDebugApply( fragColor );
}
)glsl";

/*
===============================================================================

	The retained interface's programs (content/basepr/pak0/glprogs/glsl/
	retained_*, renderer/BuiltinModelPreviewShader.h): fullscreen passes over
	what is under a menu or the HUD. The desktop's picture, the colours in
	mediump (half the registers on a phone's GPU), a pass' constants out of the
	quad's vertices as flat varyings. The soft focus alone is made anew for the
	tile: the window shrunk 2 to 16 times in one pass, the two Gaussian passes
	at that size, the result over the view with one fetch a pixel
	(src/ui/RetainedUI.cpp's DrawTiledSoftBackdrop), where the desktop takes 49
	fetches a pixel at the screen's size.

===============================================================================
*/
static const char *const gles3InterfaceVS = GLES3_MAT_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_TANGENT0 vec3 a_tangent0;
ATTR_TANGENT1 vec3 a_tangent1;
out vec2 v_texCoord;
flat out vec3 v_pass0;		// the pass' constants: the quad's tangent
flat out vec3 v_pass1;		// and bitangent
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
	v_texCoord = a_texCoord.xy;
	v_pass0 = a_tangent0;
	v_pass1 = a_tangent1;
}
)glsl";

#define GLES3_UI_FS \
	"uniform mediump sampler2D u_tex0;\n" \
	"uniform vec4 rp_user0;			// the stage's shaderParm\n" \
	"in vec2 v_texCoord;\n" \
	"flat in vec3 v_pass0;\n" \
	"flat in vec3 v_pass1;\n" \
	"layout(location = 0) out mediump vec4 fragColor;\n"

// retained_blur.glslfp: xy a source texel along the axis, z the sigma in source texels (under 8: the shrunk window's is
// under 4), 0 a plain copy, w the saturation
static const char *const gles3UiBlurFS = GLES3_UI_FS R"glsl(
void main() {
	float sigma = rp_user0.z;
	vec3 sum = texture( u_tex0, v_texCoord ).rgb;
	float total = 1.0;
	if ( sigma > 0.0 ) {
		// each weight from the last, w( n + 1 ) / w( n ) = q ^ ( 2n + 1 ); two texels a fetch
		float weight = exp( -0.5 / ( sigma * sigma ) );
		float ratioStep = weight * weight;
		float ratio = weight * ratioStep;
		for ( int i = 1; i <= 24; i += 2 ) {
			if ( weight < 0.0005 ) {
				break;
			}
			float a = weight;
			float b = a * ratio;
			ratio *= ratioStep;
			weight = b * ratio;
			ratio *= ratioStep;
			float combined = a + b;
			vec2 offset = rp_user0.xy * ( float( i ) + b / combined );
			sum += ( texture( u_tex0, v_texCoord + offset ).rgb + texture( u_tex0, v_texCoord - offset ).rgb ) * combined;
			total += 2.0 * combined;
		}
	}
	mediump vec3 colour = sum / total;
	mediump float luma = dot( colour, vec3( 0.2126, 0.7152, 0.0722 ) );
	fragColor = vec4( mix( vec3( luma ), colour, clamp( rp_user0.w, 0.0, 1.0 ) ), 1.0 );
}
)glsl";

// the window shrunk: xy one of its texels, z the bilinear fetches a side (each the mean of 2 x 2 texels)
static const char *const gles3UiShrinkFS = GLES3_UI_FS R"glsl(
void main() {
	int side = int( rp_user0.z + 0.5 );
	vec2 corner = v_texCoord - rp_user0.xy * ( rp_user0.z - 1.0 );
	vec3 sum = vec3( 0.0 );
	for ( int y = 0; y < side; y++ ) {
		for ( int x = 0; x < side; x++ ) {
			sum += texture( u_tex0, corner + rp_user0.xy * ( 2.0 * vec2( float( x ), float( y ) ) ) ).rgb;
		}
	}
	fragColor = vec4( sum / float( side * side ), 1.0 );
}
)glsl";

// the soft focus over the view: x the saturation
static const char *const gles3UiSoftResultFS = GLES3_UI_FS R"glsl(
void main() {
	mediump vec3 colour = texture( u_tex0, v_texCoord ).rgb;
	mediump float luma = dot( colour, vec3( 0.2126, 0.7152, 0.0722 ) );
	fragColor = vec4( mix( vec3( luma ), colour, clamp( rp_user0.x, 0.0, 1.0 ) ), 1.0 );
}
)glsl";

// retained_streak.glslfp: x the strength
static const char *const gles3UiStreakFS = GLES3_UI_FS R"glsl(
void main() {
	vec2 uv = v_texCoord;
	float edge = min( min( uv.x, 1.0 - uv.x ), min( uv.y, 1.0 - uv.y ) );
	float t = clamp( edge * 4.0, 0.0, 1.0 );
	float frame = pow( max( 1.0 - pow( t, 1.2 ), 0.0 ), 1.6 );
	float strength = clamp( rp_user0.x, 0.0, 1.0 ) * frame;
	vec2 away = uv - vec2( 0.5 );
	mediump vec3 colour;
	if ( strength > 0.0 && dot( away, away ) > 0.0 ) {
		vec2 reach = normalize( away ) * ( strength * 0.05 );
		colour = vec3( 0.0 );
		for ( int i = 0; i < 6; i++ ) {
			colour += texture( u_tex0, uv - reach * ( 1.0 + 0.1 * float( i ) ) ).rgb;
		}
		colour /= 6.0;
	} else {
		colour = texture( u_tex0, uv ).rgb;
	}
	fragColor = vec4( colour, 1.0 );
}
)glsl";

// retained_glitch.glslfp: x the dither, y the fault's strength, z its arrangement, w the dither's cell; v_pass0.xy the view's size
static const char *const gles3UiGlitchFS = GLES3_UI_FS R"glsl(
float Hash1( float n ) { return fract( sin( n ) * 43758.5453 ); }
float Hash2( vec2 p ) { return fract( sin( dot( p, vec2( 12.9898, 78.233 ) ) ) * 43758.5453 ); }
float Bayer2( vec2 a ) { a = floor( a ); return fract( a.x * 0.5 + a.y * a.y * 0.75 ); }
float Bayer4( vec2 a ) { return Bayer2( 0.5 * a ) * 0.25 + Bayer2( a ); }
float Bayer8( vec2 a ) { return Bayer4( 0.5 * a ) * 0.25 + Bayer2( a ); }
void main() {
	vec2 uv = v_texCoord;
	vec2 view = v_pass0.xy;
	float dither = clamp( rp_user0.x, 0.0, 1.0 );
	float strength = clamp( rp_user0.y, 0.0, 1.0 );
	mediump vec3 colour;
	if ( strength > 0.0 ) {
		float seed = mod( floor( rp_user0.z ), 251.0 ) + 1.0;
		float wide = floor( uv.y * ( 5.0 + floor( Hash1( seed * 1.7 ) * 9.0 ) ) );
		float thin = floor( uv.y * ( 38.0 + floor( Hash1( seed * 3.1 ) * 40.0 ) ) );
		float wideTorn = step( 1.0 - 0.45 * strength, Hash2( vec2( wide, seed ) ) );
		float thinTorn = step( 1.0 - 0.30 * strength, Hash2( vec2( thin, seed + 17.0 ) ) );
		float shift = wideTorn * ( Hash2( vec2( wide, seed + 5.0 ) ) - 0.5 ) * 0.08 * strength
			+ thinTorn * ( Hash2( vec2( thin, seed + 9.0 ) ) - 0.5 ) * 0.16 * strength;
		vec2 at = vec2( uv.x + shift, uv.y );
		vec2 blocks = vec2( 24.0, max( 1.0, floor( 24.0 * view.y / max( view.x, 1.0 ) + 0.5 ) ) );
		float held = step( 1.0 - 0.12 * strength, Hash2( floor( at * blocks ) + vec2( seed, seed * 0.37 ) ) );
		at = mix( at, ( floor( at * blocks * 3.0 ) + 0.5 ) / ( blocks * 3.0 ), held );
		float torn = max( wideTorn, thinTorn );
		float split = ( 0.0012 + 0.0040 * torn ) * strength;
		colour.r = texture( u_tex0, at + vec2( split, 0.0 ) ).r;
		colour.g = texture( u_tex0, at ).g;
		colour.b = texture( u_tex0, at - vec2( split, 0.0 ) ).b;
		colour *= 1.0 + strength * ( 0.15 * thinTorn + 0.08 * held );
	} else {
		colour = texture( u_tex0, uv ).rgb;
	}
	if ( dither > 0.0 ) {
		float threshold = Bayer8( floor( v_texCoord * view / max( rp_user0.w, 1.0 ) ) );
		float luma = clamp( dot( colour, vec3( 0.299, 0.587, 0.114 ) ), 0.0, 1.0 );
		float below = floor( sqrt( luma ) * 5.0 ) / 5.0;
		float above = below + 0.2;
		below *= below;
		above = min( above * above, 1.0 );
		float stepped = ( luma - below ) > threshold * ( above - below ) ? above : below;
		colour = mix( colour, min( colour * ( stepped / max( luma, 0.0001 ) ), vec3( 1.0 ) ), dither );
	}
	fragColor = vec4( colour, 1.0 );
}
)glsl";

// retained_death.glslfp: the grade, the trauma, the tunnel and the pulse; v_pass0 the view's aspect, one over the
// scanlines' cell and the focus' x, v_pass1 the focus' y, Strogg, the defocus
static const char *const gles3UiDeathFS = GLES3_UI_FS R"glsl(
float Hash2( vec2 p ) { return fract( sin( dot( p, vec2( 12.9898, 78.233 ) ) ) * 43758.5453 ); }
vec2 InView( vec2 uv ) { return clamp( uv, vec2( 0.0 ), vec2( 1.0 ) ); }
void main() {
	vec2 uv = v_texCoord;
	float aspect = max( v_pass0.x, 0.1 );
	float invCell = max( v_pass0.y, 0.001 );
	float grade = clamp( rp_user0.x, 0.0, 1.0 );
	float trauma = clamp( rp_user0.y, 0.0, 1.0 );
	float tunnel = clamp( rp_user0.z, 0.0, 1.0 );
	float pulse = clamp( rp_user0.w, 0.0, 1.0 );
	vec2 focus = clamp( vec2( v_pass0.z, v_pass1.x ), vec2( 0.12 ), vec2( 0.88 ) );
	mediump float strogg = clamp( v_pass1.y, 0.0, 1.0 );
	float defocus = clamp( v_pass1.z, 0.0, 1.0 );

	vec2 pFocus = ( uv - focus ) * 2.0;
	float f2 = dot( pFocus, pFocus );
	float invF = inversesqrt( max( f2, 0.000001 ) );
	vec2 radialDir = pFocus * invF;
	float periph = smoothstep( 0.18, 1.12, f2 * invF );

	// the vignette's distance, varied around the centre by low harmonics of the direction
	vec2 pVig = mix( ( uv - vec2( 0.5 ) ) * 2.0, pFocus, 0.35 );
	float v2 = dot( pVig, pVig );
	float invV = inversesqrt( max( v2, 0.000001 ) );
	float rVig = v2 * invV;
	vec2 vigDir = pVig * invV;
	float c2 = vigDir.x * vigDir.x - vigDir.y * vigDir.y;
	float s2 = 2.0 * vigDir.x * vigDir.y;
	float c3 = c2 * vigDir.x - s2 * vigDir.y;
	float s3 = s2 * vigDir.x + c2 * vigDir.y;
	float organic = 0.88 + 0.07 * c3 + 0.05 * s2 * ( c3 * c2 - s3 * s2 );

	float blurRadius = ( 0.0036 * trauma
		+ ( 0.0074 * grade + 0.0110 * tunnel + 0.0135 * trauma + 0.0034 * pulse ) * periph ) * defocus;
	float streak = ( 0.022 * trauma + 0.004 * pulse ) * periph;
	mediump vec3 colour;
	if ( blurRadius > 0.0004 || streak > 0.0004 ) {
		vec2 b = vec2( aspect, 1.0 ) * blurRadius;
		vec2 s = radialDir * streak;
		mediump vec3 sum = texture( u_tex0, uv ).rgb * 1.5;
		sum += texture( u_tex0, InView( uv + vec2( 0.408, 0.000 ) * b - s * 0.25 ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( -0.453, 0.415 ) * b - s * 0.45 ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( 0.064, -0.739 ) * b - s * 0.65 ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( 0.548, 0.654 ) * b - s * 0.85 ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( -0.927, -0.181 ) * b - s * 1.05 ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( 0.793, -0.609 ) * b - s * 1.25 ) ).rgb;
		colour = sum * ( 1.0 / 7.5 );
	} else {
		colour = texture( u_tex0, uv ).rgb;
	}
	float caMag = ( 0.0020 * grade * defocus + 0.0095 * trauma + 0.0040 * pulse ) * periph;
	if ( caMag > 0.0004 ) {
		vec2 ca = radialDir * caMag;
		mediump float caMix = clamp( 0.48 + 0.52 * trauma, 0.0, 1.0 );
		colour.r = mix( colour.r, texture( u_tex0, InView( uv + ca ) ).r, caMix );
		colour.b = mix( colour.b, texture( u_tex0, InView( uv - ca ) ).b, caMix );
	}

	mediump float g = grade;
	mediump float luma = dot( colour, vec3( 0.2126, 0.7152, 0.0722 ) );
	mediump float scurve = luma * luma * ( 3.0 - 2.0 * luma );
	mediump float contrastWeight = 0.28 * smoothstep( 0.04, 0.22, luma );
	mediump float gradedLuma = clamp( mix( luma, mix( luma, scurve, contrastWeight ), g ) * ( 1.0 + 0.05 * g ), 0.0, 1.0 );
	mediump vec3 shadowTint = mix( vec3( 0.72, 0.84, 0.98 ), vec3( 0.68, 0.91, 0.95 ), strogg );
	mediump vec3 highTint = mix( vec3( 0.96, 0.98, 1.02 ), vec3( 0.95, 0.99, 0.98 ), strogg );
	mediump vec3 mono = gradedLuma * mix( shadowTint, highTint, smoothstep( 0.08, 0.78, luma ) );
	mediump float redKeep = smoothstep( 0.05, 0.32, colour.r - max( colour.g, colour.b ) );
	mediump float emberKeep = smoothstep( 0.08, 0.38, min( colour.r, colour.g * 1.25 ) - colour.b ) * smoothstep( 0.16, 0.60, colour.r );
	mediump float keep = clamp( mix( max( 0.64 * redKeep, 0.38 * emberKeep ), max( 0.42 * redKeep, 0.66 * emberKeep ), strogg ), 0.0, 0.72 );
	mediump vec3 contrastCol = clamp( colour * ( gradedLuma / max( luma, 0.001 ) ), 0.0, 1.0 );
	colour = mix( mono, contrastCol, mix( 1.0, 0.06 + keep * 0.78, g ) );

	mediump float ring = rVig * organic;
	mediump float bloodRing = smoothstep( 0.26, 1.16, ring );
	mediump float innerRim = smoothstep( 0.30, 0.78, ring ) * ( 1.0 - smoothstep( 0.86, 1.38, ring ) );
	mediump float surge = clamp( trauma * 0.92 + pulse * 0.56, 0.0, 1.0 );
	mediump vec3 mulBlood = mix( vec3( 0.46, 0.04, 0.05 ), vec3( 0.54, 0.13, 0.03 ), strogg );
	mediump vec3 glowBlood = mix( vec3( 0.42, 0.04, 0.04 ), vec3( 0.48, 0.14, 0.03 ), strogg );
	colour = mix( colour, colour * mulBlood, bloodRing * surge * 0.80 );
	colour += glowBlood * ( bloodRing * 0.26 + innerRim * 0.14 ) * surge;
	colour = mix( colour, colour * mix( vec3( 0.86, 0.62, 0.64 ), vec3( 0.88, 0.70, 0.58 ), strogg ), bloodRing * g * 0.26 );

	mediump float innerStop = 0.54 - 0.14 * tunnel - 0.04 * pulse;
	mediump float outerStop = 1.38 - 0.10 * tunnel;
	mediump float iris = smoothstep( innerStop, outerStop, rVig * mix( 1.0, organic, 0.45 ) );
	mediump float vigStrength = clamp( 0.54 * grade + 0.34 * tunnel + 0.12 * trauma, 0.0, 0.92 );
	mediump vec3 vigFloor = mix( vec3( 0.015, 0.018, 0.024 ), vec3( 0.012, 0.020, 0.022 ), strogg );
	colour = mix( colour, vigFloor, iris * vigStrength );

	vec2 fragCell = floor( gl_FragCoord.xy * invCell );
	colour *= 1.0 - mod( fragCell.y, 2.0 ) * ( 0.022 + 0.044 * periph ) * grade;
	colour += vec3( ( Hash2( fragCell ) - 0.5 ) * ( 0.024 * grade ) );
	fragColor = vec4( clamp( colour, 0.0, 1.0 ), 1.0 );
}
)glsl";

// retained_wake.glslfp: the defocus, the lids, the drift and the warmth; v_pass0.x the view's aspect
static const char *const gles3UiWakeFS = GLES3_UI_FS R"glsl(
vec2 InView( vec2 uv ) { return clamp( uv, vec2( 0.0 ), vec2( 1.0 ) ); }
void main() {
	vec2 uv = v_texCoord;
	float aspect = max( v_pass0.x, 0.1 );
	float focus = clamp( rp_user0.x, 0.0, 1.0 );
	float lids = clamp( rp_user0.y, 0.0, 1.0 );
	float drift = clamp( rp_user0.z, 0.0, 1.0 );
	mediump float warmth = clamp( rp_user0.w, 0.0, 1.0 );

	float lidOpen = 1.0;
	if ( lids > 0.001 ) {
		float x = uv.x * 2.0 - 1.0;
		float arch = x * x;
		float upperEdge = mix( 1.16, 0.47, lids ) - arch * ( 0.07 + 0.09 * lids );
		float lowerEdge = mix( -0.16, 0.47, lids ) + arch * ( 0.04 + 0.06 * lids );
		float penumbra = 0.05 + 0.14 * ( 1.0 - 0.55 * lids ) * ( 0.40 + 0.60 * focus );
		// (the desktop's smoothstep has these edges the other way round, which GLSL ES leaves undefined)
		float openUpper = 1.0 - smoothstep( upperEdge - penumbra, upperEdge + penumbra, uv.y );
		float openLower = smoothstep( lowerEdge - penumbra, lowerEdge + penumbra, uv.y );
		lidOpen = openUpper * openLower;
		if ( lidOpen < 0.001 ) {
			fragColor = vec4( 0.007, 0.005, 0.004, 1.0 );	// closed: nothing is read
			return;
		}
	}

	float periph = smoothstep( 0.14, 1.14, length( uv * 2.0 - 1.0 ) );
	float blurRadius = 0.0110 * focus + 0.0095 * focus * periph + 0.0050 * lids * ( 1.0 - lidOpen );
	mediump vec3 colour;
	if ( blurRadius > 0.0004 ) {
		vec2 b = vec2( aspect, 1.0 ) * blurRadius;
		mediump vec3 sum = texture( u_tex0, uv ).rgb * 1.5;
		sum += texture( u_tex0, InView( uv + vec2( 0.408, 0.000 ) * b ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( -0.453, 0.415 ) * b ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( 0.064, -0.739 ) * b ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( 0.548, 0.654 ) * b ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( -0.927, -0.181 ) * b ) ).rgb;
		sum += texture( u_tex0, InView( uv + vec2( 0.793, -0.609 ) * b ) ).rgb;
		colour = sum * ( 1.0 / 7.5 );
	} else {
		colour = texture( u_tex0, uv ).rgb;
	}
	if ( drift > 0.005 ) {
		vec2 ghostOffset = vec2( 0.022 * aspect, 0.0045 ) * drift;
		mediump vec3 gA = texture( u_tex0, InView( uv + ghostOffset ) ).rgb;
		mediump vec3 gB = texture( u_tex0, InView( uv - ghostOffset ) ).rgb;
		colour = mix( colour, 0.5 * ( gA + gB ), 0.42 * drift );
	}

	mediump float luma = dot( colour, vec3( 0.2126, 0.7152, 0.0722 ) );
	mediump vec3 warmMono = luma * mix( vec3( 0.94, 0.84, 0.72 ), vec3( 1.04, 0.98, 0.90 ), smoothstep( 0.10, 0.80, luma ) );
	colour = mix( colour, warmMono, 0.36 * focus );
	colour += vec3( 0.20, 0.16, 0.11 ) * ( smoothstep( 0.38, 0.92, luma ) * focus * warmth );
	colour = mix( colour, colour * vec3( 0.52, 0.42, 0.34 ), periph * focus * 0.46 );
	if ( lids > 0.001 ) {
		mediump float lidRim = ( 1.0 - lidOpen ) * smoothstep( 0.0, 0.55, lidOpen ) * lids;
		colour += vec3( 0.30, 0.10, 0.045 ) * ( 0.35 + 0.65 * luma ) * lidRim * warmth;
		colour = mix( vec3( 0.007, 0.005, 0.004 ), colour, lidOpen );
	}
	fragColor = vec4( clamp( colour, 0.0, 1.0 ), 1.0 );
}
)glsl";

// retained_linear_mask.glslvp / .glslfp: a box of whole pixels; the other attributes carry the mask's four corners, its
// gradient and alphas. xy the view's size, z the opacity, w the gradient's middle.
static const char *const gles3UiLinearMaskVS = GLES3_MAT_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_NORMAL vec3 a_normal;
ATTR_TANGENT0 vec3 a_tangent0;
ATTR_TANGENT1 vec3 a_tangent1;
ATTR_COLOR vec4 a_color;
uniform vec4 rp_user0;
out vec2 v_point;
flat out vec4 v_mask01;
flat out vec4 v_mask23;
flat out vec3 v_gradient;
flat out vec3 v_alpha;
void main() {
	v_point = a_position.xy * rp_user0.xy / vec2( 640.0, 480.0 );
	v_mask01 = vec4( a_tangent0, a_tangent1.x );
	v_mask23 = vec4( a_tangent1.yz, a_texCoord.xy );
	v_gradient = a_normal;
	v_alpha = a_color.rgb;
	gl_Position = TRANSFORM_POSITION( a_position );
}
)glsl";

static const char *const gles3UiLinearMaskFS = R"glsl(
uniform mediump sampler2D u_tex0;
uniform vec4 rp_user0;
in vec2 v_point;
flat in vec4 v_mask01;
flat in vec4 v_mask23;
flat in vec3 v_gradient;
flat in vec3 v_alpha;
layout(location = 0) out mediump vec4 fragColor;
float Cross2( vec2 a, vec2 b ) { return a.x * b.y - a.y * b.x; }
// the share of the pixel at origin inside the clockwise convex mask
float Coverage( vec2 origin ) {
	vec2 p[4] = vec2[4]( v_mask01.xy, v_mask01.zw, v_mask23.xy, v_mask23.zw );
	vec2 v[8];
	vec2 next[8];
	v[0] = vec2( 0.0 );
	v[1] = vec2( 1.0, 0.0 );
	v[2] = vec2( 1.0 );
	v[3] = vec2( 0.0, 1.0 );
	int count = 4;
	for ( int e = 0; e < 4; e++ ) {
		vec2 a = p[e] - origin;
		vec2 edge = p[( e + 1 ) & 3] - p[e];
		// most pixels are wholly inside or outside an edge: only a pixel on it is clipped
		vec2 low = vec2( edge.y > 0.0 ? 1.0 : 0.0, edge.x < 0.0 ? 1.0 : 0.0 );
		if ( Cross2( edge, low - a ) >= 0.0 ) {
			continue;
		}
		if ( Cross2( edge, ( vec2( 1.0 ) - low ) - a ) <= 0.0 ) {
			return 0.0;
		}
		int n = 0;
		vec2 before = v[count - 1];
		float bd = Cross2( edge, before - a );
		for ( int j = 0; j < count; j++ ) {
			vec2 here = v[j];
			float d = Cross2( edge, here - a );
			if ( n < 8 && ( ( d > 0.0 && bd < 0.0 ) || ( d < 0.0 && bd > 0.0 ) ) ) {
				next[n++] = mix( before, here, bd / ( bd - d ) );
			}
			if ( n < 8 && d >= 0.0 ) {
				next[n++] = here;
			}
			before = here;
			bd = d;
		}
		if ( n < 3 ) {
			return 0.0;
		}
		for ( int j = 0; j < n; j++ ) {
			v[j] = next[j];
		}
		count = n;
	}
	float area = 0.0;
	vec2 last = v[count - 1];
	for ( int j = 0; j < count; j++ ) {
		area += Cross2( last, v[j] );
		last = v[j];
	}
	return clamp( area * 0.5, 0.0, 1.0 );
}
void main() {
	vec2 cell = floor( v_point );
	float t = clamp( dot( vec3( cell + vec2( 0.5 ), 1.0 ), v_gradient ), 0.0, 1.0 );
	float alpha = t <= rp_user0.w ? mix( v_alpha.x, v_alpha.y, t / rp_user0.w )
		: mix( v_alpha.y, v_alpha.z, ( t - rp_user0.w ) / ( 1.0 - rp_user0.w ) );
	if ( alpha <= 0.0 ) {
		fragColor = vec4( 0.0 );
		return;
	}
	alpha = floor( alpha * Coverage( cell ) * 255.0 + 0.5 ) / 255.0;
	fragColor = textureLod( u_tex0, vec2( v_point.x / rp_user0.x, 1.0 - v_point.y / rp_user0.y ), 0.0 ) * ( alpha * rp_user0.z );
}
)glsl";

// a model preview: opaque where its depth was written, the translucent stages' alpha elsewhere
static const char *const gles3UiModelResolveFS = R"glsl(
uniform mediump sampler2D u_tex0;
uniform highp sampler2D u_tex1;
in vec2 v_texCoord;
flat in vec3 v_pass0;
flat in vec3 v_pass1;
layout(location = 0) out mediump vec4 fragColor;
void main() {
	mediump vec4 colour = texture( u_tex0, v_texCoord );
	mediump float coverage = texture( u_tex1, v_texCoord ).r < 1.0 ? 1.0 : 0.0;
	fragColor = vec4( colour.rgb, max( coverage, clamp( colour.a, 0.0, 1.0 ) ) );
}
)glsl";

const char *R_GLES3_MaterialProgramSource( gles3ProgramId_t id, bool fragment ) {
	switch ( id ) {
		case GLES3_PROG_UI_BLUR:				return fragment ? gles3UiBlurFS : gles3InterfaceVS;
		case GLES3_PROG_UI_STREAK:				return fragment ? gles3UiStreakFS : gles3InterfaceVS;
		case GLES3_PROG_UI_GLITCH:				return fragment ? gles3UiGlitchFS : gles3InterfaceVS;
		case GLES3_PROG_UI_DEATH:				return fragment ? gles3UiDeathFS : gles3InterfaceVS;
		case GLES3_PROG_UI_WAKE:				return fragment ? gles3UiWakeFS : gles3InterfaceVS;
		case GLES3_PROG_UI_LINEAR_MASK:			return fragment ? gles3UiLinearMaskFS : gles3UiLinearMaskVS;
		case GLES3_PROG_UI_MODEL_RESOLVE:		return fragment ? gles3UiModelResolveFS : gles3InterfaceVS;
		case GLES3_PROG_UI_SHRINK:				return fragment ? gles3UiShrinkFS : gles3InterfaceVS;
		case GLES3_PROG_UI_SOFT_RESULT:			return fragment ? gles3UiSoftResultFS : gles3InterfaceVS;
		case GLES3_PROG_MAT_HEATHAZE:			return fragment ? gles3HeatHazeFS : gles3HeatHazeVS;
		case GLES3_PROG_MAT_DISTORT:			return fragment ? gles3DistortFS : gles3DistortVS;
		case GLES3_PROG_MAT_REFRACTION:			return fragment ? gles3RefractionFS : gles3WorldFrameVS;
		case GLES3_PROG_MAT_LIQUID:				return fragment ? gles3LiquidFS : gles3WorldFrameVS;
		case GLES3_PROG_MAT_MEMBRANE:			return fragment ? gles3MembraneFS : gles3WorldFrameVS;
		case GLES3_PROG_MAT_BUMPY_ENVIRONMENT:	return fragment ? gles3BumpyEnvironmentFS : gles3WorldFrameVS;
		case GLES3_PROG_MAT_DEPTH_SPRITE:		return fragment ? gles3DepthSpriteFS : gles3DepthSpriteVS;
		case GLES3_PROG_MAT_SCREEN_EFFECT:		return fragment ? gles3ScreenEffectFS : gles3ScreenVS;
		case GLES3_PROG_MAT_RADIAL_BLUR:		return fragment ? gles3RadialBlurFS : gles3ScreenVS;
		case GLES3_PROG_MAT_SCREEN_PROCESS:		return fragment ? gles3ScreenProcessFS : gles3ScreenVS;
		case GLES3_PROG_INT_SKIN:				return fragment ? gles3SkinFS : gles3PreyInteractionVS;
		case GLES3_PROG_INT_MASKED:				return fragment ? gles3InteractionMaskedFS : gles3PreyInteractionVS;
		case GLES3_PROG_INT_CLOTH:				return fragment ? gles3ClothFS : gles3PreyInteractionVS;
		case GLES3_PROG_INT_HAIR:				return fragment ? gles3HairFS : gles3PreyInteractionVS;
		case GLES3_PROG_INT_PARALLAX_EXP:		return fragment ? gles3ParallaxExpFS : gles3PreyInteractionVS;
		case GLES3_PROG_INT_DEFORM:				return fragment ? gles3DeformInteractionFS : gles3PreyInteractionVS;
		case GLES3_PROG_INT_PARALLAX:			return fragment ? gles3ParallaxFS : gles3PreyInteractionVS;
		case GLES3_PROG_INT_EXP:				return fragment ? gles3InteractionExpFS : gles3PreyInteractionVS;
		case GLES3_PROG_INT_ATMOSPHERE:			return fragment ? gles3AtmosphereFS : gles3PreyInteractionVS;
		case GLES3_PROG_INT_LIQUID:				return fragment ? gles3InteractionLiquidFS : gles3PreyInteractionVS;
		default:								return NULL;
	}
}

#endif /* OPR06_GLES3 */
