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
	dot products (the framebuffer clamps), TXP is textureProj, KIL kills when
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
	"	return textureProj( image, v_lightProjection ) * textureProj( falloff, v_falloff );\n" \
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
	color *= LightFalloffAndImage( u_tex2, u_tex3 );
	color *= dot( MaterialTexture( u_tex7, v_texCoord1.xy ), rp_user0 );
	fragColor = color * rp_env0;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor.rgb *= ShadowVisibility();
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
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	mediump vec4 localNormal = RxgbNormal( v_texCoord1.xy );
	mediump vec4 light = dot( toLight.xyz, localNormal.xyz ) * LightFalloffAndImage( u_tex2, u_tex3 );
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
	fragColor.rgb *= ShadowVisibility();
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
	color *= LightFalloffAndImage( u_tex2, u_tex3 );
	color *= dot( MaterialTexture( u_tex6, v_texCoord1.xy ), rp_user0 );
	fragColor = vec4( color.xyz * rp_env0.xyz, color.w );
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor.rgb *= ShadowVisibility();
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
	color *= LightFalloffAndImage( u_tex2, u_tex3 );
	color *= dot( MaterialTexture( u_tex7, v_texCoord1.xy ), rp_user0 );
	fragColor = color * rp_env0 * 0.75;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor.rgb *= ShadowVisibility();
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
	mediump vec3 toLight = v_toLight.xyz * inversesqrt( dot( v_toLight.xyz, v_toLight.xyz ) );
	mediump float viewerScale = inversesqrt( dot( v_toViewer.xyz, v_toViewer.xyz ) );
	mediump vec4 toViewer = vec4( v_toViewer.xyz * viewerScale, viewerScale );
	mediump vec4 height = MaterialTexture( u_tex7, v_texCoord1.xy ) * rp_user0.x + rp_user0.y;
	vec4 newTexCoord = height * toViewer + v_texCoord1;
	mediump vec4 localNormal = RxgbNormal( newTexCoord.xy );
	mediump float lightDot = dot( toLight, localNormal.xyz );
	mediump vec4 light = vec4( lightDot * LightFalloffAndImage( u_tex2, u_tex3 ).rgb, lightDot );
	mediump vec4 color = MaterialTexture( u_tex4, newTexCoord.xy );
	mediump vec3 halfAngle = toLight + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float spec = pow( clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ), rp_user1.x );
	color = spec * MaterialTexture( u_tex5, newTexCoord.xy ) * 2.0 + color;
	color = light * color * rp_env0;
	fragColor = vec4( color.xyz * v_color.xyz, color.w * v_color.w );
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor.rgb *= ShadowVisibility();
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
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	vec4 newTexCoord = v_texCoord1 * rp_user0.xyxy + rp_user0.zwzw;
	mediump vec4 deform = MaterialTexture( u_tex7, newTexCoord.xy ).wyzx * 2.0 - 1.0;
	newTexCoord = deform * rp_user1 + v_texCoord1;
	mediump vec4 localNormal = BumpTexel( MaterialTexture( u_tex1, newTexCoord.xy ) );
	localNormal.xyz = localNormal.wyz * 2.0 - 1.0;
	localNormal.xyz *= inversesqrt( dot( localNormal.xyz, localNormal.xyz ) );
	mediump vec4 light = dot( toLight.xyz, localNormal.xyz ) * LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 color = MaterialTexture( u_tex4, newTexCoord.xy );
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float spec = pow( clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ), rp_user2.x );
	color = spec * MaterialTexture( u_tex5, newTexCoord.xy ) * 2.0 + color;
	fragColor = light * color * rp_env0 * v_color;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor.rgb *= ShadowVisibility();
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
	mediump vec4 toLight = texture( u_tex0, v_toLight.xyz ) * 2.0 - 1.0;
	mediump float viewerScale = inversesqrt( dot( v_toViewer.xyz, v_toViewer.xyz ) );
	mediump vec4 toViewer = viewerScale * v_toViewer;
	mediump vec4 height = MaterialTexture( u_tex7, v_texCoord1.xy ) * rp_user0.x + rp_user0.y;
	vec4 newTexCoord = height * toViewer + v_texCoord1;
	mediump vec4 localNormal = RxgbNormal( newTexCoord.xy );
	mediump float lightDot = dot( toLight.xyz, localNormal.xyz );
	mediump vec4 light = vec4( lightDot * LightFalloffAndImage( u_tex2, u_tex3 ).rgb, lightDot );
	mediump vec4 color = MaterialTexture( u_tex4, newTexCoord.xy );
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float spec = pow( clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ), 12.0 );
	color = spec * MaterialTexture( u_tex5, newTexCoord.xy ) * 2.0 + color;
	color = light * color;
	fragColor = vec4( color.xyz * rp_env0.xyz, color.w );
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor.rgb *= ShadowVisibility();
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
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	mediump vec4 localNormal = RxgbNormal( v_texCoord1.xy );
	mediump vec4 light = dot( toLight.xyz, localNormal.xyz ) * LightFalloffAndImage( u_tex2, u_tex3 );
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
	fragColor.rgb *= ShadowVisibility();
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
	mediump vec4 toLight = NormalizeAll( v_toLight );
	mediump vec4 toViewer = NormalizeAll( v_toViewer );
	mediump float light = clamp( 1.25 * toLight.z + 0.25, 0.0, 1.0 );
	light *= clamp( dot( toLight.xyz, toViewer.xyz ) * -1.0 + 1.4, 0.0, 1.0 );
	mediump float fresnel = pow( 1.0 - toViewer.z, rp_user0.x );
	mediump vec4 color = texture( u_tex4, vec2( fresnel ) ) * rp_user1 * light;
	color = toViewer.z * toLight.z * rp_user2 + color;
	color *= LightFalloffAndImage( u_tex2, u_tex3 );
	fragColor = color * rp_env0;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor.rgb *= ShadowVisibility();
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
	mediump vec4 light = dot( toLight.xyz, localNormal.xyz ) * LightFalloffAndImage( u_tex2, u_tex3 );
	mediump vec4 color = MaterialTexture( u_tex4, v_texCoord1.xy );
	mediump vec3 halfAngle = toLight.xyz + toViewer.xyz;
	halfAngle *= inversesqrt( dot( halfAngle, halfAngle ) );
	mediump float spec = pow( clamp( dot( halfAngle, localNormal.xyz ), 0.0, 1.0 ), rp_user0.x );
	color = spec * MaterialTexture( u_tex5, v_texCoord1.xy ) * 2.0 + color;
	fragColor = light * color * rp_env0 * v_color;
	// the light's shadow map, where it has one (stencil shadows test before the program runs)
	fragColor.rgb *= ShadowVisibility();
	ShadowDebugApply( fragColor );
}
)glsl";

const char *R_GLES3_MaterialProgramSource( gles3ProgramId_t id, bool fragment ) {
	switch ( id ) {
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
