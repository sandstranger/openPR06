// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	GLSL ES 3.00 of the GLES3 backend's built-in programs.

	Every program gets a prelude first (gles3_Programs.cpp): #version 300 es,
	its variant's #defines (TEXGEN, TEXMATRIX, VERTEX_COLOR, ALPHA_TEST, ...),
	the texgen_t values as TG_*, precisions, and the ATTR_* attribute
	locations of gles3_local.h.

	Every vertex shader computes gl_Position with the same expression
	(TRANSFORM_POSITION: model rows, then the view's projection) and declares
	it invariant: the interaction and
	material passes draw with GL_EQUAL against the depth pre-pass, so their
	positions must match it bit for bit whatever program drew them.

	INSTANCED variants (gles3_Passes.cpp's groups): the model rows are the
	instance's attributes, and the programs whose parms live in the surface's
	space (the lights' planes and origins) get them in world space instead,
	bringing them into each instance's space as the CPU does for one surface
	(a plane in the model's space is the world plane over the rows; a vector
	is the world vector over their transpose).

	Tile GPUs: discard only in the ALPHA_TEST variants (a fragment shader
	that may discard keeps the GPU from culling hidden fragments early), the
	colour math in mediump, coordinates and light vectors in highp.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "gles3_ShadowGLSL.h"

// The transform every vertex shader draws with: the model's rows (rp_model*, or with INSTANCED the instance's) to
// world space, then the view's projection (rp_vp*). One expression everywhere, so a draw of instances and a draw of
// one surface give the same depth to the bit (the passes after the depth pre-pass test GL_EQUAL).
#define GLES3_GLSL_TRANSFORM \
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

/*
===============================================================================

	color: flat colour

===============================================================================
*/
static const char *const gles3ColorVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
}
)glsl";

static const char *const gles3ColorFS = R"glsl(
uniform mediump vec4 rp_color;
layout(location = 0) out mediump vec4 fragColor;
void main() {
	fragColor = rp_color;
}
)glsl";

/*
===============================================================================

	stage: a material stage without a program of its own (the fixed function
	path of the ARB2 backend: texgens, texture matrix, vertex colour, stage
	colour, alpha test)

	RP_VERTEX_COLOR_MODULATE / _ADD: vertex colour * modulate + add, so
	inverse modulate is (-1, -1, -1, 1) / (1, 1, 1, 0); the decal colour
	stream (DECAL_COLOR) is the stage's baked colours, read the same way.
	The screen texgens are clip x, y, w as S, T, Q (rows 0, 1, 3 of the MVP,
	as the object-plane texgen of the GL path), the texture matrix applied to
	(S, T, 0, Q): its translation multiplies Q.

===============================================================================
*/
static const char *const gles3StageVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_NORMAL vec3 a_normal;
ATTR_COLOR vec4 a_color;
uniform vec4 rp_texMatrixS;
uniform vec4 rp_texMatrixT;
uniform vec4 rp_localViewOrigin;
uniform mediump vec4 rp_vertexColorModulate;
uniform mediump vec4 rp_vertexColorAdd;
uniform mediump vec4 rp_color;
out vec4 v_texCoord;
out mediump vec4 v_color;
#if defined( TEXGEN ) && TEXGEN == TG_REFLECT_CUBE
out vec3 v_toEye;
#endif
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
#if defined( TEXGEN ) && ( TEXGEN == TG_SCREEN || TEXGEN == TG_SCREEN2 || TEXGEN == TG_GLASSWARP )
	vec4 tc = vec4( gl_Position.x, gl_Position.y, 0.0, gl_Position.w );
#elif defined( TEXGEN ) && TEXGEN == TG_DIFFUSE_CUBE
	vec4 tc = vec4( a_normal, 1.0 );
#elif defined( TEXGEN ) && TEXGEN == TG_REFLECT_CUBE
	// environment.vfp, the ARB2 path's reflection: the normal and the vector to the eye in the surface's own space,
	// reflected per pixel
	vec4 tc = vec4( a_normal, 1.0 );
	v_toEye = rp_localViewOrigin.xyz - a_position.xyz;
#elif defined( TEXGEN ) && ( TEXGEN == TG_SKYBOX_CUBE || TEXGEN == TG_WOBBLESKY_CUBE )
	vec4 tc = vec4( a_texCoord.xyz, 1.0 );
#else
	vec4 tc = vec4( a_texCoord.xy, 0.0, 1.0 );
#endif
#if defined( TEXMATRIX )
	tc = vec4( dot( tc, rp_texMatrixS ), dot( tc, rp_texMatrixT ), tc.z, tc.w );
#endif
	v_texCoord = tc;
#if defined( VERTEX_COLOR )
	v_color = ( a_color * rp_vertexColorModulate + rp_vertexColorAdd ) * rp_color;
#else
	v_color = rp_color;
#endif
}
)glsl";

static const char *const gles3StageFS = R"glsl(
#if defined( CUBE_SAMPLER )
uniform samplerCube u_tex0;
#else
uniform sampler2D u_tex0;
#endif
// x: the reference, y: 1 greater, 2 greater or equal, 3 less, 4 equal (to 255)
uniform mediump vec4 rp_alphaTest;
in vec4 v_texCoord;
in mediump vec4 v_color;
#if defined( TEXGEN ) && TEXGEN == TG_REFLECT_CUBE
in vec3 v_toEye;
#endif
layout(location = 0) out mediump vec4 fragColor;
void main() {
#if !defined( TEXGEN )
	mediump vec4 t = vec4( 1.0 );
#elif defined( CUBE_SAMPLER ) && TEXGEN == TG_REFLECT_CUBE
	vec3 normal = normalize( v_texCoord.xyz );
	vec3 toEye = normalize( v_toEye );
	mediump vec4 t = texture( u_tex0, dot( toEye, normal ) * normal * 2.0 - toEye );
#elif defined( CUBE_SAMPLER )
	mediump vec4 t = texture( u_tex0, v_texCoord.xyz );
#elif TEXGEN == TG_SCREEN || TEXGEN == TG_SCREEN2 || TEXGEN == TG_GLASSWARP
	mediump vec4 t = textureProj( u_tex0, v_texCoord.xyw );
#else
	mediump vec4 t = texture( u_tex0, v_texCoord.xy );
#endif
	mediump vec4 c = t * v_color;
#if defined( ALPHA_TEST )
	mediump float mode = rp_alphaTest.y;
	bool pass = mode < 1.5 ? ( c.a > rp_alphaTest.x )
		: mode < 2.5 ? ( c.a >= rp_alphaTest.x )
		: mode < 3.5 ? ( c.a < rp_alphaTest.x )
		: ( abs( c.a - 1.0 ) <= 0.5 / 255.0 );
	if ( !pass ) {
		discard;
	}
#endif
	fragColor = c;
}
)glsl";

/*
===============================================================================

	depth: the depth pre-pass, colour black (SS_SUBVIEW surfaces: modulating
	the colour by 1 / overbright), alpha tested surfaces sampling their alpha

===============================================================================
*/
static const char *const gles3DepthVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
uniform vec4 rp_texMatrixS;
uniform vec4 rp_texMatrixT;
out vec2 v_texCoord;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
#if defined( ALPHA_TEST )
	vec4 tc = vec4( a_texCoord.xy, 0.0, 1.0 );
#if defined( TEXMATRIX )
	v_texCoord = vec2( dot( tc, rp_texMatrixS ), dot( tc, rp_texMatrixT ) );
#else
	v_texCoord = tc.xy;
#endif
#else
	v_texCoord = vec2( 0.0 );
#endif
}
)glsl";

static const char *const gles3DepthFS = R"glsl(
uniform sampler2D u_tex0;
// x: the reference, y: the test as the stage program's (1 greater, 2 greater or equal, 3 less, 4 equal to 255)
uniform mediump vec4 rp_alphaTest;
uniform mediump vec4 rp_color;
in vec2 v_texCoord;
layout(location = 0) out mediump vec4 fragColor;
void main() {
#if defined( ALPHA_TEST )
	mediump float a = texture( u_tex0, v_texCoord ).a * rp_color.a;
	mediump float mode = rp_alphaTest.y;
	bool pass = mode < 1.5 ? ( a > rp_alphaTest.x )
		: mode < 2.5 ? ( a >= rp_alphaTest.x )
		: mode < 3.5 ? ( a < rp_alphaTest.x )
		: ( abs( a - 1.0 ) <= 0.5 / 255.0 );
	if ( !pass ) {
		discard;
	}
#endif
	// the surfaces are drawn black (Doom 3's depth pass clears their colour), SS_SUBVIEW ones modulate by rp_color
	fragColor = rp_color;
}
)glsl";

/*
===============================================================================

	shadowVolume: shadowCache_t positions, w 0 the ones projected away from
	the light (to infinity: the projection's far plane is infinite)

===============================================================================
*/
static const char *const gles3ShadowVolumeVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
uniform vec4 rp_localLightOrigin;	// INSTANCED: the world's
void main() {
#if defined( INSTANCED )
	vec3 localLight = LOCAL_VECTOR( rp_localLightOrigin.xyz - vec3( MODEL_X.w, MODEL_Y.w, MODEL_Z.w ) );
#else
	vec3 localLight = rp_localLightOrigin.xyz;
#endif
	vec4 p = a_position.w > 0.5 ? vec4( a_position.xyz, 1.0 ) : vec4( a_position.xyz - localLight, 0.0 );
	gl_Position = TRANSFORM_POSITION( p );
}
)glsl";

// the volumes only count in the stencil (colour writes off): no colour output (the BFG port's depth only shadow.ps)
static const char *const gles3ShadowVolumeFS = R"glsl(
void main() {
}
)glsl";

/*
===============================================================================

	interaction: the mod's glprogs/interaction.vfp (content/basepr/pak0, over
	retail's), with the engine's zero floor

	The light vector (texcoord 0), the half angle (6) and the view vector (7)
	in the surface's tangent space, the light vector normalised per fragment
	(retail looks it up in a normalisation cube map); the bump map's X in its
	alpha (PREY's normal maps, and the images the loader gives an X copy
	there), renormalised when rp_specularParms.w (r_normalizebumpmap); N.L
	unclamped times the light's projection and falloff images; the diffuse
	map times the diffuse colour, its alpha cut below rp_alphaTest.x
	(ALPHA_TEST variants only); the specular table at N.H, or with
	rp_specularParms.z (r_correctspecular) PREY's corrected specular,
	pow( N.H', exponent ) * brightness with H' from the view and light vectors
	of the fragment; times the specular colour (doubled by the backend, as
	the ARB2 path passes it) and the specular map; times the vertex colour,
	floored at zero.

===============================================================================
*/
static const char *const gles3InteractionVS = GLES3_GLSL_TRANSFORM GLES3_GLSL_SHADOW_VS R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_NORMAL vec3 a_normal;
ATTR_TANGENT0 vec3 a_tangent0;
ATTR_TANGENT1 vec3 a_tangent1;
ATTR_COLOR vec4 a_color;
uniform vec4 rp_localLightOrigin;	// INSTANCED: these and the light's planes are the world's
uniform vec4 rp_localViewOrigin;
uniform vec4 rp_lightProjectS;
uniform vec4 rp_lightProjectT;
uniform vec4 rp_lightProjectQ;
uniform vec4 rp_lightFalloffS;
uniform vec4 rp_bumpMatrixS;
uniform vec4 rp_bumpMatrixT;
uniform vec4 rp_diffuseMatrixS;
uniform vec4 rp_diffuseMatrixT;
uniform vec4 rp_specularMatrixS;
uniform vec4 rp_specularMatrixT;
uniform mediump vec4 rp_vertexColorModulate;
uniform mediump vec4 rp_vertexColorAdd;
out vec3 v_lightVector;
out vec3 v_halfAngle;
out vec3 v_viewVector;
out vec4 v_bumpDiffuse;			// xy bump, zw diffuse
out vec2 v_specular;
out vec3 v_lightProjection;		// s, t, q
out vec2 v_lightFalloff;
out mediump vec4 v_color;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );

#if defined( INSTANCED )
	vec4 position = WORLD_POSITION( a_position );
	vec3 toLight = LOCAL_VECTOR( rp_localLightOrigin.xyz - position.xyz );
	vec3 toView = LOCAL_VECTOR( rp_localViewOrigin.xyz - position.xyz );
#else
	vec4 position = a_position;
	vec3 toLight = rp_localLightOrigin.xyz - a_position.xyz;
	vec3 toView = rp_localViewOrigin.xyz - a_position.xyz;
#endif
	v_lightVector = vec3( dot( a_tangent0, toLight ), dot( a_tangent1, toLight ), dot( a_normal, toLight ) );
	v_viewVector = vec3( dot( a_tangent0, toView ), dot( a_tangent1, toView ), dot( a_normal, toView ) );
	vec3 h = normalize( toLight ) + normalize( toView );
	v_halfAngle = vec3( dot( a_tangent0, h ), dot( a_tangent1, h ), dot( a_normal, h ) );

	vec4 st = vec4( a_texCoord.xy, 0.0, 1.0 );
	v_bumpDiffuse = vec4( dot( st, rp_bumpMatrixS ), dot( st, rp_bumpMatrixT ),
		dot( st, rp_diffuseMatrixS ), dot( st, rp_diffuseMatrixT ) );
	v_specular = vec2( dot( st, rp_specularMatrixS ), dot( st, rp_specularMatrixT ) );

	v_lightProjection = vec3( dot( position, rp_lightProjectS ), dot( position, rp_lightProjectT ),
		dot( position, rp_lightProjectQ ) );
	v_lightFalloff = vec2( dot( position, rp_lightFalloffS ), 0.5 );

	v_color = a_color * rp_vertexColorModulate + rp_vertexColorAdd;
#if defined( INSTANCED )
	// the shadow's rows and the light origin are the world's: the receiver in world space
	ShadowVertex( position, WORLD_VECTOR( a_normal ) );
#else
	ShadowVertex( a_position, a_normal );
#endif
}
)glsl";

static const char *const gles3InteractionFS = GLES3_GLSL_SHADOW_FS GLES3_GLSL_BUMP R"glsl(
uniform sampler2D u_tex1;		// bump
uniform sampler2D u_tex2;		// light falloff
uniform sampler2D u_tex3;		// light projection
uniform sampler2D u_tex4;		// diffuse
uniform sampler2D u_tex5;		// specular
uniform sampler2D u_tex6;		// specular table
uniform mediump vec4 rp_diffuseColor;
uniform mediump vec4 rp_specularColor;
uniform mediump vec4 rp_specularParms;	// x exponent, y brightness, z corrected specular, w renormalise the bump
uniform mediump vec4 rp_alphaTest;		// x: the diffuse alpha below which the fragment is cut
in vec3 v_lightVector;
in vec3 v_halfAngle;
in vec3 v_viewVector;
in vec4 v_bumpDiffuse;
in vec2 v_specular;
in vec3 v_lightProjection;
in vec2 v_lightFalloff;
in mediump vec4 v_color;
layout(location = 0) out mediump vec4 fragColor;
void main() {
	mediump vec4 diffuseMap = texture( u_tex4, v_bumpDiffuse.zw );
#if defined( ALPHA_TEST )
	if ( diffuseMap.a < rp_alphaTest.x ) {
		discard;
	}
#endif
	mediump vec4 bump = BumpTexel( texture( u_tex1, v_bumpDiffuse.xy ) );
	mediump vec3 n = vec3( bump.a, bump.g, bump.b ) * 2.0 - 1.0;
	n = mix( n, n * inversesqrt( max( dot( n, n ), 0.00000001 ) ), rp_specularParms.w );
	vec3 l = normalize( v_lightVector );

	// N.L unclamped, as retail's DP3: the zero floor at the end keeps the result from going negative
	mediump vec3 light = dot( l, n ) * textureProj( u_tex3, v_lightProjection ).rgb
		* texture( u_tex2, v_lightFalloff ).rgb;

	mediump float nh = clamp( dot( normalize( v_halfAngle ), n ), 0.0, 1.0 );
	mediump vec3 specularTable = texture( u_tex6, vec2( nh, nh ) ).rgb;
	vec3 h = normalize( normalize( v_viewVector ) + l );
	mediump float corrected = pow( max( clamp( dot( h, n ), 0.0, 1.0 ), 0.000001 ), rp_specularParms.x ) * rp_specularParms.y;
	mediump vec3 specular = mix( specularTable, vec3( corrected ), rp_specularParms.z ) * rp_specularColor.rgb
		* texture( u_tex5, v_specular ).rgb;

	mediump vec3 color = ( diffuseMap.rgb * rp_diffuseColor.rgb + specular ) * light * v_color.rgb;
	fragColor = vec4( max( color, vec3( 0.0 ) ) * ShadowVisibility(), 1.0 );
}
)glsl";

/*
===============================================================================

	fog: the fog image (distance) times the fog enter image (the fog plane),
	the fog colour's alpha the result

===============================================================================
*/
static const char *const gles3FogVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
uniform vec4 rp_texGen0S;
uniform vec4 rp_texGen0T;
uniform vec4 rp_texGen1S;
uniform vec4 rp_texGen1T;
out vec2 v_fog;
out vec2 v_fogEnter;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
#if defined( INSTANCED )
	vec4 position = WORLD_POSITION( a_position );	// the planes are the world's
#else
	vec4 position = a_position;
#endif
	v_fog = vec2( dot( position, rp_texGen0S ), dot( position, rp_texGen0T ) );
	v_fogEnter = vec2( dot( position, rp_texGen1S ), dot( position, rp_texGen1T ) );
}
)glsl";

static const char *const gles3FogFS = R"glsl(
uniform sampler2D u_tex0;
uniform sampler2D u_tex1;
uniform mediump vec4 rp_fogColor;
in vec2 v_fog;
in vec2 v_fogEnter;
layout(location = 0) out mediump vec4 fragColor;
void main() {
	fragColor = rp_fogColor * texture( u_tex0, v_fog ) * texture( u_tex1, v_fogEnter );
}
)glsl";

/*
===============================================================================

	blendLight: the light's projected image (the stage's texture matrix
	applied to the projective coordinates, as GL's texture matrix after the
	texgen) times its falloff, the stage colour

===============================================================================
*/
static const char *const gles3BlendLightVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
uniform vec4 rp_texGen0S;
uniform vec4 rp_texGen0T;
uniform vec4 rp_texGen0Q;
uniform vec4 rp_texGen1S;
uniform vec4 rp_texMatrixS;
uniform vec4 rp_texMatrixT;
out vec3 v_projection;
out vec2 v_falloff;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
#if defined( INSTANCED )
	vec4 position = WORLD_POSITION( a_position );	// the planes are the world's
#else
	vec4 position = a_position;
#endif
	vec4 p = vec4( dot( position, rp_texGen0S ), dot( position, rp_texGen0T ), 0.0, dot( position, rp_texGen0Q ) );
#if defined( TEXMATRIX )
	p = vec4( dot( p, rp_texMatrixS ), dot( p, rp_texMatrixT ), 0.0, p.w );
#endif
	v_projection = p.xyw;
	v_falloff = vec2( dot( position, rp_texGen1S ), 0.5 );
}
)glsl";

static const char *const gles3BlendLightFS = R"glsl(
uniform sampler2D u_tex0;
uniform sampler2D u_tex1;
uniform mediump vec4 rp_color;
in vec3 v_projection;
in vec2 v_falloff;
layout(location = 0) out mediump vec4 fragColor;
void main() {
	fragColor = rp_color * textureProj( u_tex0, v_projection ) * texture( u_tex1, v_falloff );
}
)glsl";

/*
===============================================================================

	blit: a texture over the viewport (a full screen triangle from
	gl_VertexID), rp_texMatrixS / T scale and offset its coordinates

===============================================================================
*/
static const char *const gles3BlitVS = R"glsl(
uniform vec4 rp_texMatrixS;		// xy scale, zw offset of the texture coordinates
out vec2 v_texCoord;
void main() {
	vec2 p = vec2( float( ( gl_VertexID << 1 ) & 2 ), float( gl_VertexID & 2 ) );
	gl_Position = vec4( p * 2.0 - 1.0, 0.0, 1.0 );
	v_texCoord = p * rp_texMatrixS.xy + rp_texMatrixS.zw;
}
)glsl";

static const char *const gles3BlitFS = R"glsl(
uniform sampler2D u_tex0;
#if defined( PROGRAM_A )
uniform mediump vec4 rp_color;		// the texture modulated (the glow's strength)
#endif
in vec2 v_texCoord;
layout(location = 0) out mediump vec4 fragColor;
void main() {
#if defined( PROGRAM_A )
	fragColor = texture( u_tex0, v_texCoord ) * rp_color;
#else
	fragColor = texture( u_tex0, v_texCoord );
#endif
}
)glsl";

/*
===============================================================================

	interactionMulti: up to four light stages of lights without stencil shadows
	on a surface in one draw (gles3_LightBatch.cpp, the app's Doom 3 BFG port's
	forward multi light interactions), each lit as the interaction program
	lights one and its sum clamped at zero as each of those draws is.

	Per pixel from the surface's own position and tangent frame: the slots'
	light vectors, projections and falloffs never pass through varyings.
	u_slots: GLES3_LIGHT_SLOT_VEC4S vec4s a slot: 0..3 the light's S, T, Q and
	falloff planes (localized, the light stage's texture matrix baked in), 4 the
	light's local origin (w: its shadow, 0 none, 1 projected, 2 point in the frame
	atlases, 3 projected, 4 point in the shadow cache), 5 its
	colour, 6 the projected map's atlas rectangle or the point light's
	constant bias, 7 the map's parms (projected: texel bias, normal offset,
	constant bias; point: 1 / far, texel bias, normal offset per distance,
	normal bias), 8..11 the projected rows (localized), 12..17 the point faces.
	Units: 0 bump, 1 diffuse, 2 specular, 3 specular table, 4..7 the slots'
	light images, 8..11 their falloffs, 12 the projected atlas, 13 the point
	atlas, 14 the shadow cache. rp_user0: x slots, y a projected atlas texel, z
	a point atlas texel, w lookups; rp_user1.x a shadow cache texel.

===============================================================================
*/
static const char *const gles3InteractionMultiVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_NORMAL vec3 a_normal;
ATTR_TANGENT0 vec3 a_tangent0;
ATTR_TANGENT1 vec3 a_tangent1;
ATTR_COLOR vec4 a_color;
uniform vec4 rp_localViewOrigin;
uniform vec4 rp_bumpMatrixS;
uniform vec4 rp_bumpMatrixT;
uniform vec4 rp_diffuseMatrixS;
uniform vec4 rp_diffuseMatrixT;
uniform vec4 rp_specularMatrixS;
uniform vec4 rp_specularMatrixT;
uniform mediump vec4 rp_vertexColorModulate;
uniform mediump vec4 rp_vertexColorAdd;
out vec4 v_position;
out vec3 v_tangent0;
out vec3 v_tangent1;
out vec3 v_normal;
out vec3 v_viewVector;
out vec4 v_bumpDiffuse;
out vec2 v_specular;
out mediump vec4 v_color;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
	v_position = vec4( a_position.xyz, 1.0 );
	v_tangent0 = a_tangent0;
	v_tangent1 = a_tangent1;
	v_normal = a_normal;
	vec3 toView = rp_localViewOrigin.xyz - a_position.xyz;
	v_viewVector = vec3( dot( a_tangent0, toView ), dot( a_tangent1, toView ), dot( a_normal, toView ) );
	vec4 st = vec4( a_texCoord.xy, 0.0, 1.0 );
	v_bumpDiffuse = vec4( dot( st, rp_bumpMatrixS ), dot( st, rp_bumpMatrixT ),
		dot( st, rp_diffuseMatrixS ), dot( st, rp_diffuseMatrixT ) );
	v_specular = vec2( dot( st, rp_specularMatrixS ), dot( st, rp_specularMatrixT ) );
	v_color = a_color * rp_vertexColorModulate + rp_vertexColorAdd;
}
)glsl";

static const char *const gles3InteractionMultiFS = GLES3_GLSL_BUMP R"glsl(
#define SLOT_VEC4S 20
uniform sampler2D u_tex0;		// bump
uniform sampler2D u_tex1;		// diffuse
uniform sampler2D u_tex2;		// specular
uniform sampler2D u_tex3;		// specular table
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform sampler2D u_tex6;
uniform sampler2D u_tex7;
uniform sampler2D u_tex8;
uniform sampler2D u_tex9;
uniform sampler2D u_tex10;
uniform sampler2D u_tex11;
uniform highp sampler2DShadow u_tex12;
uniform highp sampler2DShadow u_tex13;
uniform highp sampler2DShadow u_tex14;
uniform mediump vec4 rp_diffuseColor;		// the stage's: each slot's light colour multiplies it
uniform mediump vec4 rp_specularColor;		// the stage's, doubled
uniform mediump vec4 rp_specularParms;
uniform mediump vec4 rp_alphaTest;
uniform vec4 rp_modelX;
uniform vec4 rp_modelY;
uniform vec4 rp_modelZ;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 u_slots[80];
in vec4 v_position;
in vec3 v_tangent0;
in vec3 v_tangent1;
in vec3 v_normal;
in vec3 v_viewVector;
in vec4 v_bumpDiffuse;
in vec2 v_specular;
in mediump vec4 v_color;
layout(location = 0) out mediump vec4 fragColor;

float ShadowLookups( highp sampler2DShadow atlas, vec2 uv, float depth, vec4 rect, float texel ) {
	vec4 inner = rect + vec4( 0.5, 0.5, -0.5, -0.5 ) * texel;
	if ( rp_user0.w < 2.0 ) {
		return texture( atlas, vec3( clamp( uv, inner.xy, inner.zw ), depth ) );
	}
	float o = 0.5 * texel;
	float s = texture( atlas, vec3( clamp( uv + vec2( -o, -o ), inner.xy, inner.zw ), depth ) );
	s += texture( atlas, vec3( clamp( uv + vec2( o, -o ), inner.xy, inner.zw ), depth ) );
	s += texture( atlas, vec3( clamp( uv + vec2( -o, o ), inner.xy, inner.zw ), depth ) );
	s += texture( atlas, vec3( clamp( uv + vec2( o, o ), inner.xy, inner.zw ), depth ) );
	return s * 0.25;
}

// a projected map (one cascade): gles3_ShadowGLSL.h's; in the frame atlas or the cache
float ProjectedShadow( int base, vec3 n, vec3 toLight, bool cached ) {
	float cosT = clamp( dot( n, normalize( toLight ) ), 0.05, 1.0 );
	float sinT = sqrt( 1.0 - cosT * cosT );
	float slope = min( sinT / cosT, 4.0 );
	vec4 parms = u_slots[base + 7];
	vec4 r3 = u_slots[base + 11];
	float offset = parms.y < 0.0 ? -parms.y * max( dot( v_position, r3 ), 0.0 ) : parms.y;
	vec4 p = vec4( v_position.xyz + n * ( offset * sinT ), 1.0 );
	vec4 sc = vec4( dot( p, u_slots[base + 8] ), dot( p, u_slots[base + 9] ), dot( p, u_slots[base + 10] ), dot( p, r3 ) );
	if ( sc.w <= 0.00001 || sc.z >= 1.0 ) {
		return 1.0;
	}
	vec2 local = sc.xy / sc.w * 0.5 + 0.5;
	if ( any( lessThan( local, vec2( 0.0 ) ) ) || any( greaterThan( local, vec2( 1.0 ) ) ) ) {
		return 1.0;
	}
	vec4 rect = u_slots[base + 6];
	float bias = max( parms.z, parms.x * ( 1.0 + slope ) );
	vec2 uv = mix( rect.xy, rect.zw, local );
	return cached ? ShadowLookups( u_tex14, uv, sc.z - bias, rect, rp_user1.x )
		: ShadowLookups( u_tex12, uv, sc.z - bias, rect, rp_user0.y );
}

// a point light's faces: gles3_ShadowGLSL.h's; in the frame atlas or the cache
float PointShadow( int base, vec3 n, vec3 toLight, bool cached ) {
	float cosT = clamp( dot( n, normalize( toLight ) ), 0.05, 1.0 );
	float sinT = sqrt( 1.0 - cosT * cosT );
	float slope = min( sinT / cosT, 4.0 );
	vec4 parms = u_slots[base + 7];
	vec3 lv = -toLight;
	vec3 v = vec3( dot( rp_modelX.xyz, lv ), dot( rp_modelY.xyz, lv ), dot( rp_modelZ.xyz, lv ) );
	vec3 wn = vec3( dot( rp_modelX.xyz, n ), dot( rp_modelY.xyz, n ), dot( rp_modelZ.xyz, n ) );
	v += wn * ( parms.z * length( v ) * sinT );
	float depth = length( v ) * parms.x;
	if ( depth >= 1.0 ) {
		return 1.0;
	}
	vec3 a = abs( v );
	vec2 st;
	int face;
	if ( a.x >= a.y && a.x >= a.z ) {
		if ( v.x > 0.0 ) { st = vec2( v.z, v.y ) / a.x; face = 0; }
		else { st = vec2( -v.z, v.y ) / a.x; face = 1; }
	} else if ( a.y >= a.z ) {
		if ( v.y > 0.0 ) { st = vec2( v.x, v.z ) / a.y; face = 2; }
		else { st = vec2( v.x, -v.z ) / a.y; face = 3; }
	} else {
		if ( v.z > 0.0 ) { st = vec2( -v.x, v.y ) / a.z; face = 4; }
		else { st = vec2( v.x, v.y ) / a.z; face = 5; }
	}
	vec4 f = u_slots[base + 12 + face];
	float bias = max( u_slots[base + 6].x + parms.w * sinT, parms.y * ( 1.0 + slope ) );
	vec2 uv = f.xy + ( st * 0.5 + 0.5 ) * f.zw;
	return cached ? ShadowLookups( u_tex14, uv, depth - bias, vec4( f.xy, f.xy + f.zw ), rp_user1.x )
		: ShadowLookups( u_tex13, uv, depth - bias, vec4( f.xy, f.xy + f.zw ), rp_user0.z );
}

// one slot's light on the pixel: the interaction program's, clamped at zero
mediump vec3 SlotLight( int base, sampler2D lightImage, sampler2D lightFalloff, mediump vec3 n, mediump vec3 diffuse,
		mediump vec3 specularMap, vec3 view ) {
	vec4 pos = v_position;
	vec3 projection = vec3( dot( pos, u_slots[base] ), dot( pos, u_slots[base + 1] ), dot( pos, u_slots[base + 2] ) );
	mediump vec3 lightTex = textureProj( lightImage, projection ).rgb
		* texture( lightFalloff, vec2( dot( pos, u_slots[base + 3] ), 0.5 ) ).rgb;
	if ( max( max( lightTex.r, lightTex.g ), lightTex.b ) <= 0.0 ) {
		return vec3( 0.0 );
	}
	vec4 origin = u_slots[base + 4];
	vec3 toLight = origin.xyz - pos.xyz;
	vec3 l = normalize( vec3( dot( v_tangent0, toLight ), dot( v_tangent1, toLight ), dot( v_normal, toLight ) ) );
	vec3 h = normalize( view + l );
	mediump float nh = clamp( dot( h, n ), 0.0, 1.0 );
	mediump vec3 specularTable = texture( u_tex3, vec2( nh, nh ) ).rgb;
	mediump float corrected = pow( max( nh, 0.000001 ), rp_specularParms.x ) * rp_specularParms.y;
	mediump vec3 specular = mix( specularTable, vec3( corrected ), rp_specularParms.z ) * rp_specularColor.rgb * specularMap;
	mediump vec3 color = ( diffuse * rp_diffuseColor.rgb + specular ) * lightTex * dot( l, n ) * u_slots[base + 5].rgb;
	color = max( color, vec3( 0.0 ) );
	if ( origin.w > 3.5 ) {
		color *= PointShadow( base, normalize( v_normal ), toLight, true );
	} else if ( origin.w > 2.5 ) {
		color *= ProjectedShadow( base, normalize( v_normal ), toLight, true );
	} else if ( origin.w > 1.5 ) {
		color *= PointShadow( base, normalize( v_normal ), toLight, false );
	} else if ( origin.w > 0.5 ) {
		color *= ProjectedShadow( base, normalize( v_normal ), toLight, false );
	}
	return color;
}

void main() {
	mediump vec4 diffuseMap = texture( u_tex1, v_bumpDiffuse.zw );
#if defined( ALPHA_TEST )
	if ( diffuseMap.a < rp_alphaTest.x ) {
		discard;
	}
#endif
	mediump vec4 bump = BumpTexel( texture( u_tex0, v_bumpDiffuse.xy ) );
	mediump vec3 n = vec3( bump.a, bump.g, bump.b ) * 2.0 - 1.0;
	n = mix( n, n * inversesqrt( max( dot( n, n ), 0.00000001 ) ), rp_specularParms.w );
	mediump vec3 specularMap = texture( u_tex2, v_specular ).rgb;
	vec3 view = normalize( v_viewVector );
	mediump vec3 color = SlotLight( 0, u_tex4, u_tex8, n, diffuseMap.rgb, specularMap, view );
	if ( rp_user0.x > 1.5 ) {
		color += SlotLight( SLOT_VEC4S, u_tex5, u_tex9, n, diffuseMap.rgb, specularMap, view );
	}
	if ( rp_user0.x > 2.5 ) {
		color += SlotLight( SLOT_VEC4S * 2, u_tex6, u_tex10, n, diffuseMap.rgb, specularMap, view );
	}
	if ( rp_user0.x > 3.5 ) {
		color += SlotLight( SLOT_VEC4S * 3, u_tex7, u_tex11, n, diffuseMap.rgb, specularMap, view );
	}
	fragColor = vec4( color * v_color.rgb, 1.0 );
}
)glsl";

/*
===============================================================================

	shadowCaster: a shadow map's caster (gles3_Shadows.cpp), the GL module's
	shadow_proj_caster / shadow_point_caster: a projected light's falloff
	coordinate (rp_shadowDepthRow, the world plane), or with PROGRAM_B a
	point light's distance over its far distance, written as the depth with the
	slope scaled caster offset (rp_shadowCasterOffset: x the slope factor, y one
	depth step); ALPHA_TEST cuts perforated casters as their stage does

===============================================================================
*/
static const char *const gles3ShadowCasterVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
uniform vec4 rp_texMatrixS;
uniform vec4 rp_texMatrixT;
#if defined( PROGRAM_B )
uniform vec4 rp_shadowLightOrigin;
out vec3 v_lightVector;
#else
uniform vec4 rp_shadowDepthRow;
out float v_depth;
#endif
out vec2 v_texCoord;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
#if defined( PROGRAM_B )
	v_lightVector = vec3( dot( a_position, MODEL_X ), dot( a_position, MODEL_Y ), dot( a_position, MODEL_Z ) )
		- rp_shadowLightOrigin.xyz;
#else
	// the light's falloff plane in world space: the same for every instance
	v_depth = dot( vec4( dot( a_position, MODEL_X ), dot( a_position, MODEL_Y ), dot( a_position, MODEL_Z ), 1.0 ),
		rp_shadowDepthRow );
#endif
	vec4 tc = vec4( a_texCoord.xy, 0.0, 1.0 );
#if defined( TEXMATRIX )
	v_texCoord = vec2( dot( tc, rp_texMatrixS ), dot( tc, rp_texMatrixT ) );
#else
	v_texCoord = tc.xy;
#endif
}
)glsl";

/*
===============================================================================

	shadowCacheCopy: a block of the shadow cache into a frame atlas tile, its
	depth written as it is (gles3_Shadows.cpp: the dynamic casters are drawn
	over it). The cache is bound with a sampler object that turns its compare
	mode off, so texelFetch reads the depth.
	rp_user0: xy the cache texel of the tile's first, less the frame's

===============================================================================
*/
static const char *const gles3ShadowCacheCopyFS = R"glsl(
uniform highp sampler2D u_tex0;
uniform vec4 rp_user0;
void main() {
	gl_FragDepth = texelFetch( u_tex0, ivec2( gl_FragCoord.xy + rp_user0.xy ), 0 ).r;
}
)glsl";

static const char *const gles3ShadowCasterFS = R"glsl(
uniform sampler2D u_tex0;
uniform mediump vec4 rp_alphaTest;	// x the reference, y the test as the stage program's
uniform vec4 rp_shadowCasterOffset;
#if defined( PROGRAM_B )
uniform vec4 rp_shadowPoint;
in vec3 v_lightVector;
#else
in float v_depth;
#endif
in vec2 v_texCoord;
void main() {
#if defined( ALPHA_TEST )
	mediump float alpha = texture( u_tex0, v_texCoord ).a;
	mediump float mode = rp_alphaTest.y;
	bool pass = mode < 1.5 ? ( alpha > rp_alphaTest.x )
		: mode < 2.5 ? ( alpha >= rp_alphaTest.x )
		: mode < 3.5 ? ( alpha < rp_alphaTest.x )
		: ( abs( alpha - 1.0 ) <= 0.5 / 255.0 );
	if ( !pass ) {
		discard;
	}
#endif
#if defined( PROGRAM_B )
	float depth = length( v_lightVector ) * rp_shadowPoint.x;
#else
	float depth = v_depth;
	// apex side geometry cannot shadow anything inside the light
	if ( depth <= 0.0 ) {
		discard;
	}
#endif
	float slope = max( abs( dFdx( depth ) ), abs( dFdy( depth ) ) );
	gl_FragDepth = clamp( depth + rp_shadowCasterOffset.x * slope + rp_shadowCasterOffset.y, 0.0, 1.0 );
}
)glsl";

/*
===============================================================================

	glowBlur: retail PREY's glow blur along one axis (draw_common.cpp's
	RB_GlowBlurPass, its taps as one pass): the source at full weight, then
	each tap pair at +-k texels as the quad drawn with colour a under a
	SRC_ALPHA, ONE blend, a from r_glowAlpha times r_glowAlphaChange per tap;
	a shifted quad covers nothing past the image's edge
	rp_user0: xy one texel along the axis, z the taps (r_glowSteps), w r_glowAlpha
	rp_user1: x r_glowAlphaChange

===============================================================================
*/
static const char *const gles3GlowBlurFS = R"glsl(
uniform sampler2D u_tex0;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
in vec2 v_texCoord;
layout(location = 0) out mediump vec4 fragColor;
bool Inside( vec2 c ) {
	return all( greaterThanEqual( c, vec2( 0.0 ) ) ) && all( lessThanEqual( c, vec2( 1.0 ) ) );
}
void main() {
	vec4 color = texture( u_tex0, v_texCoord );
	float a = rp_user0.w;
	int taps = int( rp_user0.z );
	for ( int k = 1; k < taps && a > 0.001; k++ ) {
		vec2 offset = rp_user0.xy * float( k );
		vec2 behind = v_texCoord - offset;
		vec2 ahead = v_texCoord + offset;
		if ( Inside( behind ) ) {
			vec4 s = texture( u_tex0, behind ) * a;
			color += s * s.a;
		}
		if ( Inside( ahead ) ) {
			vec4 s = texture( u_tex0, ahead ) * a;
			color += s * s.a;
		}
		a *= rp_user1.x;
	}
	fragColor = color;
}
)glsl";

/*
===============================================================================

	colorMapping: the frame into the window (gles3_Targets.cpp), r_brightness
	and r_gamma as the GL module's program (draw_common.cpp) applies them:
	pow( clamp( c * brightness ), 1 / gamma ); rp_color: x brightness, y 1 /
	gamma; PROGRAM_A: both neutral. The window's alpha is written 1 (an alpha
	the compositor would honour is the frame's business, not the window's).

===============================================================================
*/
static const char *const gles3ColorMappingFS = R"glsl(
uniform sampler2D u_tex0;
uniform mediump vec4 rp_color;
in vec2 v_texCoord;
layout(location = 0) out mediump vec4 fragColor;
void main() {
	mediump vec4 c = texture( u_tex0, v_texCoord );
#if defined( PROGRAM_A )
	// neutral: the frame as it is
	fragColor = vec4( c.rgb, 1.0 );
#else
	fragColor = vec4( pow( clamp( c.rgb * rp_color.x, 0.0, 1.0 ), vec3( rp_color.y ) ), 1.0 );
#endif
}
)glsl";

/*
===============================================================================

	The scene's post process (gles3_Post.cpp): the GL module's bloom and tone
	mapping (glprogs/bloom_extract.fs, bloom_downsample.fs, bloom_blur.fs,
	bloom.fs) for a tile GPU. Every pass but the last is a small render target
	of the pool, overwritten whole; the last draws over the view once.

	postBloomExtract: the scene into the first bloom level, at half the view's
	size: the 4 x 4 kernel of bloom_downsample.fs's even path (four linear taps
	at +-0.75 texels), then bloom_extract.fs's soft knee threshold.
	rp_user0: xy one texel of the scene image, z r_bloomThreshold, w r_bloomSoftKnee

===============================================================================
*/
static const char *const gles3PostBloomExtractFS = R"glsl(
uniform sampler2D u_tex0;
uniform vec4 rp_user0;
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
float BloomBrightness( vec3 color ) {
	float luminance = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	float peak = max( max( color.r, color.g ), color.b );
	return mix( luminance, peak, 0.25 );
}
float BrightContribution( vec3 color ) {
	float threshold = rp_user0.z;
	float brightness = BloomBrightness( color );
	float knee = max( threshold * rp_user0.w, 0.0 );
	if ( brightness <= 0.0001 ) {
		return 0.0;
	}
	if ( threshold <= 0.0001 ) {
		return 1.0;
	}
	float soft = 0.0;
	if ( knee > 0.0001 ) {
		soft = clamp( brightness - threshold + knee, 0.0, 2.0 * knee );
		soft = ( soft * soft ) / max( 4.0 * knee, 0.0001 );
	}
	float hard = max( brightness - threshold, 0.0 );
	return max( hard, soft ) / brightness;
}
void main() {
	vec2 o = rp_user0.xy * 0.75;
	vec3 color = texture( u_tex0, v_texCoord + vec2( -o.x, -o.y ) ).rgb;
	color += texture( u_tex0, v_texCoord + vec2(  o.x, -o.y ) ).rgb;
	color += texture( u_tex0, v_texCoord + vec2( -o.x,  o.y ) ).rgb;
	color += texture( u_tex0, v_texCoord + vec2(  o.x,  o.y ) ).rgb;
	color = max( color * 0.25, vec3( 0.0 ) );
	fragColor = vec4( color * BrightContribution( color ), 1.0 );
}
)glsl";

/*
	postDownsample: bloom_downsample.fs, one level into the next (half its size)
	rp_user0: xy one texel of the source, z 1 for even source dimensions
*/
static const char *const gles3PostDownsampleFS = R"glsl(
uniform sampler2D u_tex0;
uniform vec4 rp_user0;
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
void main() {
	vec2 texel = rp_user0.xy;
	vec3 color;
	if ( rp_user0.z > 0.5 ) {
		vec2 o = texel * 0.75;
		color = texture( u_tex0, v_texCoord + vec2( -o.x, -o.y ) ).rgb;
		color += texture( u_tex0, v_texCoord + vec2(  o.x, -o.y ) ).rgb;
		color += texture( u_tex0, v_texCoord + vec2( -o.x,  o.y ) ).rgb;
		color += texture( u_tex0, v_texCoord + vec2(  o.x,  o.y ) ).rgb;
		color *= 0.25;
	} else {
		color = texture( u_tex0, v_texCoord ).rgb * 0.25;
		color += texture( u_tex0, v_texCoord + vec2( texel.x, 0.0 ) ).rgb * 0.125;
		color += texture( u_tex0, v_texCoord - vec2( texel.x, 0.0 ) ).rgb * 0.125;
		color += texture( u_tex0, v_texCoord + vec2( 0.0, texel.y ) ).rgb * 0.125;
		color += texture( u_tex0, v_texCoord - vec2( 0.0, texel.y ) ).rgb * 0.125;
		color += texture( u_tex0, v_texCoord + vec2( texel.x, texel.y ) ).rgb * 0.0625;
		color += texture( u_tex0, v_texCoord + vec2( -texel.x, texel.y ) ).rgb * 0.0625;
		color += texture( u_tex0, v_texCoord + vec2( texel.x, -texel.y ) ).rgb * 0.0625;
		color += texture( u_tex0, v_texCoord - vec2( texel.x, texel.y ) ).rgb * 0.0625;
	}
	fragColor = vec4( max( color, vec3( 0.0 ) ), 1.0 );
}
)glsl";

/*
	postBlur: bloom_blur.fs, a 7 tap Gaussian along one axis
	rp_user0: xy one texel along the axis, z the radius (r_bloomRadius per level)
*/
static const char *const gles3PostBlurFS = R"glsl(
uniform sampler2D u_tex0;
uniform vec4 rp_user0;
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
void main() {
	vec2 stepSize = rp_user0.xy * max( rp_user0.z, 0.1 );
	vec3 color = texture( u_tex0, v_texCoord ).rgb * 0.19648255;
	color += texture( u_tex0, v_texCoord + stepSize * 1.4117647 ).rgb * 0.29690696;
	color += texture( u_tex0, v_texCoord - stepSize * 1.4117647 ).rgb * 0.29690696;
	color += texture( u_tex0, v_texCoord + stepSize * 3.2941176 ).rgb * 0.0944704;
	color += texture( u_tex0, v_texCoord - stepSize * 3.2941176 ).rgb * 0.0944704;
	color += texture( u_tex0, v_texCoord + stepSize * 5.1764706 ).rgb * 0.01038136;
	color += texture( u_tex0, v_texCoord - stepSize * 5.1764706 ).rgb * 0.01038136;
	fragColor = vec4( max( color, vec3( 0.0 ) ), 1.0 );
}
)glsl";

/*
	postComposite: bloom.fs over the view: the scene plus the weighted bloom
	levels, then r_hdrToneMap's shoulder and the colour adjustments (the
	perceptual scene path: no PBR linear scene here), or r_hdrDebugView.
	u_tex0 the scene (_currentRender), u_tex1..5 the bloom levels
	rp_user0: the weights of levels 0..3
	rp_user1: x level 4's weight, y the bloom's intensity (0: none), z tone mapping, w the exposure
	rp_user2: x white point, y lift, z post gamma, w gain
	rp_user3: x vibrance, y saturation, z contrast, w highlight desaturation
	rp_user4: x gamut compression, y the debug view, zw the scene texture coordinates' scale (the bloom's are 0..1)
*/
static const char *const gles3PostCompositeFS = R"glsl(
uniform sampler2D u_tex0;
uniform sampler2D u_tex1;
uniform sampler2D u_tex2;
uniform sampler2D u_tex3;
uniform sampler2D u_tex4;
uniform sampler2D u_tex5;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
uniform vec4 rp_user3;
uniform vec4 rp_user4;
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
vec3 SampleBloom( vec2 uv ) {
	vec3 bloom = max( texture( u_tex1, uv ).rgb, vec3( 0.0 ) ) * rp_user0.x;
	bloom += max( texture( u_tex2, uv ).rgb, vec3( 0.0 ) ) * rp_user0.y;
	bloom += max( texture( u_tex3, uv ).rgb, vec3( 0.0 ) ) * rp_user0.z;
	bloom += max( texture( u_tex4, uv ).rgb, vec3( 0.0 ) ) * rp_user0.w;
	bloom += max( texture( u_tex5, uv ).rgb, vec3( 0.0 ) ) * rp_user1.x;
	return max( bloom, vec3( 0.0 ) );
}
vec3 HighlightCompress( vec3 color ) {
	float luma = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	float peak = max( max( color.r, color.g ), color.b );
	float highlight = smoothstep( 0.98, 1.0, peak );
	color = mix( color, vec3( luma ), clamp( highlight * rp_user3.w, 0.0, 1.0 ) );
	peak = max( max( color.r, color.g ), color.b );
	if ( peak > 1.0 && rp_user4.x > 0.0 ) {
		float compressedPeak = 1.0 + ( peak - 1.0 ) / ( 1.0 + rp_user4.x * ( peak - 1.0 ) );
		color *= compressedPeak / peak;
	}
	return color;
}
vec3 ToneMapHDR( vec3 color ) {
	color = max( color, vec3( 0.0 ) );
	float safeExposure = max( rp_user1.w, 0.001 );
	vec3 exposedColor = color * safeExposure;
	float safeWhitePoint = max( rp_user2.x, 1.0 );
	float shoulderStart = 0.5;
	float exposedWhitePoint = max( safeWhitePoint * safeExposure, 1.0 );
	float shoulderRange = exposedWhitePoint - shoulderStart;
	float curvature = 1.0 / ( 1.0 - shoulderStart ) - 1.0 / shoulderRange;
	vec3 shoulderT = max( exposedColor - vec3( shoulderStart ), vec3( 0.0 ) );
	vec3 shoulderColor = vec3( shoulderStart ) + shoulderT / ( vec3( 1.0 ) + curvature * shoulderT );
	vec3 mappedColor = mix( exposedColor, shoulderColor, step( vec3( shoulderStart ), exposedColor ) );
	return clamp( HighlightCompress( mappedColor ), 0.0, 1.0 );
}
vec3 ApplyColorAdjustments( vec3 color ) {
	color = max( color + vec3( rp_user2.y ), vec3( 0.0 ) );
	if ( abs( rp_user2.z - 1.0 ) > 1.0e-4 ) {
		color = pow( color, vec3( 1.0 / max( rp_user2.z, 0.001 ) ) );
	}
	color *= rp_user2.w;
	float luma = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	float maxChannel = max( max( color.r, color.g ), color.b );
	float minChannel = min( min( color.r, color.g ), color.b );
	float vibranceMix = clamp( 1.0 + rp_user3.x * ( 1.0 - ( maxChannel - minChannel ) ), 0.0, 2.0 );
	color = mix( vec3( luma ), color, vibranceMix );
	luma = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	color = mix( vec3( luma ), color, rp_user3.y );
	color = ( color - 0.5 ) * rp_user3.z + 0.5;
	return clamp( color, 0.0, 1.0 );
}
vec3 DebugHeatmap( float scenePeak ) {
	float mapped = clamp( ( log2( max( scenePeak, 0.0001 ) ) + 8.0 ) / 8.0, 0.0, 1.0 );
	vec3 c0 = vec3( 0.02, 0.05, 0.16 );
	vec3 c1 = vec3( 0.00, 0.55, 0.95 );
	vec3 c2 = vec3( 0.18, 0.84, 0.18 );
	vec3 c3 = vec3( 0.98, 0.78, 0.08 );
	vec3 c4 = vec3( 0.95, 0.14, 0.05 );
	if ( mapped < 0.25 ) {
		return mix( c0, c1, mapped / 0.25 );
	}
	if ( mapped < 0.5 ) {
		return mix( c1, c2, ( mapped - 0.25 ) / 0.25 );
	}
	if ( mapped < 0.75 ) {
		return mix( c2, c3, ( mapped - 0.5 ) / 0.25 );
	}
	return mix( c3, c4, ( mapped - 0.75 ) / 0.25 );
}
void main() {
	vec4 sceneSample = texture( u_tex0, v_texCoord );
	vec3 sceneColor = max( sceneSample.rgb, vec3( 0.0 ) );
	vec3 color = sceneColor;
	if ( rp_user1.y > 0.0001 ) {
		color += SampleBloom( v_texCoord / rp_user4.zw ) * rp_user1.y;
	}
	if ( rp_user4.y > 0.5 ) {
		float scenePeak = max( max( sceneColor.r, sceneColor.g ), sceneColor.b );
		if ( rp_user4.y > 1.5 ) {
			fragColor = vec4( vec3( clamp( ( log2( max( scenePeak, 0.0001 ) ) + 10.0 ) / 10.0, 0.0, 1.0 ) ), sceneSample.a );
		} else {
			fragColor = vec4( DebugHeatmap( scenePeak ), sceneSample.a );
		}
		return;
	}
	if ( rp_user1.z > 0.5 ) {
		color = ApplyColorAdjustments( ToneMapHDR( color ) );
	}
	fragColor = vec4( color, sceneSample.a );
}
)glsl";

/*
	postLuminance: hdr_luminance.fs, the auto exposure's pyramid: four taps at +-0.5 texels of the source, the log
	of their luminance on the first level (PROGRAM_A), their average on the others; into an R16F target
	rp_user0: xy one texel of the source
*/
static const char *const gles3PostLuminanceFS = R"glsl(
uniform sampler2D u_tex0;
uniform vec4 rp_user0;
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
float SampleValue( vec2 uv ) {
	vec3 sampleColor = texture( u_tex0, uv ).rgb;
#if defined( PROGRAM_A )
	sampleColor = max( sampleColor, vec3( 0.0 ) );
	return log( max( dot( sampleColor, vec3( 0.2126, 0.7152, 0.0722 ) ), 0.0001 ) );
#else
	return sampleColor.r;
#endif
}
void main() {
	vec2 halfTexel = rp_user0.xy * 0.5;
	float value = SampleValue( v_texCoord + vec2( -halfTexel.x, -halfTexel.y ) );
	value += SampleValue( v_texCoord + vec2( halfTexel.x, -halfTexel.y ) );
	value += SampleValue( v_texCoord + vec2( -halfTexel.x, halfTexel.y ) );
	value += SampleValue( v_texCoord + vec2( halfTexel.x, halfTexel.y ) );
	value *= 0.25;
	fragColor = vec4( value, value, value, 1.0 );
}
)glsl";

const char *R_GLES3_ProgramSource( gles3ProgramId_t id, bool fragment ) {
	switch ( id ) {
		case GLES3_PROG_COLOR:			return fragment ? gles3ColorFS : gles3ColorVS;
		case GLES3_PROG_STAGE:			return fragment ? gles3StageFS : gles3StageVS;
		case GLES3_PROG_DEPTH:			return fragment ? gles3DepthFS : gles3DepthVS;
		case GLES3_PROG_SHADOW_VOLUME:	return fragment ? gles3ShadowVolumeFS : gles3ShadowVolumeVS;
		case GLES3_PROG_INTERACTION:	return fragment ? gles3InteractionFS : gles3InteractionVS;
		case GLES3_PROG_FOG:			return fragment ? gles3FogFS : gles3FogVS;
		case GLES3_PROG_BLENDLIGHT:		return fragment ? gles3BlendLightFS : gles3BlendLightVS;
		case GLES3_PROG_BLIT:			return fragment ? gles3BlitFS : gles3BlitVS;
		case GLES3_PROG_COLOR_MAPPING:	return fragment ? gles3ColorMappingFS : gles3BlitVS;
		case GLES3_PROG_FILL:			return fragment ? gles3ColorFS : gles3BlitVS;
		case GLES3_PROG_GLOW_BLUR:		return fragment ? gles3GlowBlurFS : gles3BlitVS;
		case GLES3_PROG_SHADOW_CASTER:	return fragment ? gles3ShadowCasterFS : gles3ShadowCasterVS;
		case GLES3_PROG_INTERACTION_MULTI:	return fragment ? gles3InteractionMultiFS : gles3InteractionMultiVS;
		case GLES3_PROG_SHADOW_CACHE_COPY:	return fragment ? gles3ShadowCacheCopyFS : gles3BlitVS;
		case GLES3_PROG_POST_BLOOM_EXTRACT:	return fragment ? gles3PostBloomExtractFS : gles3BlitVS;
		case GLES3_PROG_POST_DOWNSAMPLE:	return fragment ? gles3PostDownsampleFS : gles3BlitVS;
		case GLES3_PROG_POST_BLUR:			return fragment ? gles3PostBlurFS : gles3BlitVS;
		case GLES3_PROG_POST_COMPOSITE:		return fragment ? gles3PostCompositeFS : gles3BlitVS;
		case GLES3_PROG_POST_LUMINANCE:		return fragment ? gles3PostLuminanceFS : gles3BlitVS;
		default:						return R_GLES3_MaterialProgramSource( id, fragment );
	}
}

#endif /* OPR06_GLES3 */
