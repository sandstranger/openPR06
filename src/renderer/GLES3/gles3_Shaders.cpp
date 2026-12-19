// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	GLSL ES 3.20 of the GLES3 backend's built-in programs.

	Every program gets a prelude first (gles3_Programs.cpp): #version 320 es,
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

	Tile GPUs (Arm's GPU best practices 10.12): a discard costs where the
	program writes depth or stencil, which then waits for the late test. There
	it is only the alpha test itself (the depth pre-pass, which draws the alpha
	tested surfaces after every opaque one; the shadow casters, whose
	gl_FragDepth already takes the late test) and the stencil volume batches'
	scissor (off by default). Everywhere else the pass writes no depth or
	stencil and blends (the lights, fog, particles, the post process, the
	composites over the view): there a discard is the early out that leaves
	the maps unread and the blend undone, the depth and stencil tests still
	ahead of the program, so it stays; writing a neutral colour instead would
	cost the blend. The colour math in mediump, coordinates, depth and light
	vectors in highp.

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
	"#elif defined( VOLUME_BATCH )\n" \
	"vec4 g_modelX;\nvec4 g_modelY;\nvec4 g_modelZ;\n" \
	"#define MODEL_X g_modelX\n#define MODEL_Y g_modelY\n#define MODEL_Z g_modelZ\n" \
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
	// reflected per pixel (INSTANCED: the view origin the world's, brought into the instance's space)
	vec4 tc = vec4( a_normal, 1.0 );
#if defined( INSTANCED )
	v_toEye = LOCAL_VECTOR( rp_localViewOrigin.xyz - WORLD_POSITION( a_position ).xyz );
#else
	v_toEye = rp_localViewOrigin.xyz - a_position.xyz;
#endif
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
#if defined( SOFT_PARTICLE )
// soft_particle.fs: the particle faded where it nears the scene's depth (the view's copy)
uniform highp sampler2D u_tex1;
uniform vec4 rp_post0;		// xy depthProjection, zw the view's origin in the window
uniform vec4 rp_post1;		// xy one depth texel, z the fade distance, w the fade: 0 alpha, 1 colour and alpha, 2 toward white
float SoftViewZ( float depth ) {
	float denom = depth * 2.0 - 1.0 + rp_post0.x;
	if ( abs( denom ) < 0.00001 ) {
		denom = ( denom < 0.0 ) ? -0.00001 : 0.00001;
	}
	return -rp_post0.y / denom;
}
mediump vec4 SoftParticle( mediump vec4 particle ) {
	vec2 depthUv = ( gl_FragCoord.xy - rp_post0.zw ) * rp_post1.xy;
	float fade = 1.0;
	if ( depthUv.x >= 0.0 && depthUv.y >= 0.0 && depthUv.x <= 1.0 && depthUv.y <= 1.0 ) {
		float sceneDepth = texture( u_tex1, depthUv ).r;
		float rawSeparation = sceneDepth - gl_FragCoord.z;
		// only in front of the scene's depth: the sky must not erase smoke
		if ( sceneDepth < 0.99999 && rawSeparation > 0.0 ) {
			float sceneViewDepth = abs( SoftViewZ( sceneDepth ) );
			float particleViewDepth = abs( SoftViewZ( gl_FragCoord.z ) );
			float separation = max( sceneViewDepth - particleViewDepth, 0.0 );
			if ( separation <= 0.0001 ) {
				float depthToWorld = ( 2.0 * particleViewDepth * particleViewDepth ) / max( abs( rp_post0.y ), 0.0001 );
				separation = rawSeparation * max( depthToWorld, 1.0 );
			}
			fade = smoothstep( 0.0, max( rp_post1.z, 1.0 ), separation );
		}
	}
	if ( rp_post1.w > 1.5 ) {
		// a filter: white leaves the scene as it was
		particle.rgb = mix( vec3( 1.0 ), particle.rgb, fade );
		return particle;
	}
	if ( rp_post1.w > 0.5 ) {
		particle.rgb *= fade;
	}
	particle.a *= fade;
	return particle;
}
#endif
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
#if defined( SOFT_PARTICLE )
	// a clear black fragment changes nothing (but a filter's darkens the scene)
	if ( rp_post1.w < 1.5 && max( c.a, max( max( c.r, c.g ), c.b ) ) <= 0.00001 ) {
		discard;
	}
	c = SoftParticle( c );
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
#if defined( ALPHA_COVERAGE )
	// r_msaaAlphaToCoverage (GL_SAMPLE_ALPHA_TO_COVERAGE on): the alpha test's edge as the samples' coverage, sharpened
	// to a pixel wide so the cutout keeps its shape and only its edge is antialiased
	if ( mode < 2.5 ) {
		mediump float coverage = clamp( ( a - rp_alphaTest.x ) / max( fwidth( a ), 0.0001 ) + 0.5, 0.0, 1.0 );
		if ( coverage <= 0.0 ) {
			discard;
		}
		fragColor = vec4( rp_color.rgb, coverage );
		return;
	}
#endif
	bool pass = mode < 1.5 ? ( a > rp_alphaTest.x )
		: mode < 2.5 ? ( a >= rp_alphaTest.x )
		: mode < 3.5 ? ( a < rp_alphaTest.x )
		: ( abs( a - 1.0 ) <= 0.5 / 255.0 );
	if ( !pass ) {
		discard;
	}
#endif
	// the surfaces are drawn black (Doom 3's depth pass clears their colour), SS_SUBVIEW ones modulate by rp_color
#if defined( ALPHA_COVERAGE )
	fragColor = vec4( rp_color.rgb, 1.0 );
#else
	fragColor = rp_color;
#endif
}
)glsl";

/*
===============================================================================

	shadowVolume: shadowCache_t positions, w 0 the ones projected away from
	the light (to infinity: the projection's far plane is infinite)

	PROGRAM_B (VOLUME_BATCH): many volumes of a light in one draw over a
	buffer they share (RB_GLES3_DrawVolumeBatches). u_slots holds five vec4
	for each: its model rows, its local light origin with, in w, its first
	vertex in the buffer (ascending; the unused ones past every vertex), and
	its scissor in the target's pixels. A vertex's volume is the last whose
	first vertex is at most gl_VertexID (a draw from the buffer's start,
	base vertex 0). The rows and the origin are the values the volume's own
	draw has as uniforms, through the same expression (TRANSFORM_VOLUME):
	the same positions to the bit. PROGRAM_C: the volumes' scissors differ,
	the fragment program keeps each to its own (the pixels glScissor would
	keep) -- no clip distance: the triangles stay whole.

===============================================================================
*/
static const char *const gles3ShadowVolumeVS = "#if defined( PROGRAM_B )\n#define VOLUME_BATCH\n#endif\n" GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
uniform vec4 rp_localLightOrigin;	// INSTANCED: the world's
#if defined( VOLUME_BATCH )
uniform highp vec4 u_slots[160];	// 32 volumes: rows x, y, z, the local light origin and the first vertex, the scissor
#endif
#if defined( PROGRAM_C )
flat out highp vec4 v_scissor;
#endif
// TRANSFORM_POSITION for w 1 and 0: a point projected to infinity is a direction, the translations leave it alone
// (TRANSFORM_POSITION takes every w for 1: with it the volumes ended near the world's origin, not away from the light)
vec4 TRANSFORM_VOLUME( vec4 p ) {
	vec4 world = vec4( dot( p, MODEL_X ), dot( p, MODEL_Y ), dot( p, MODEL_Z ), p.w );
	return vec4( dot( world, rp_vpX ), dot( world, rp_vpY ), dot( world, rp_vpZ ), dot( world, rp_vpW ) );
}
void main() {
#if defined( VOLUME_BATCH )
	int k = 0;
	highp float vertex = float( gl_VertexID );
	for ( int step = 16; step > 0; step >>= 1 ) {
		if ( u_slots[ ( k + step ) * 5 + 3 ].w <= vertex ) {
			k += step;
		}
	}
	g_modelX = u_slots[ k * 5 ];
	g_modelY = u_slots[ k * 5 + 1 ];
	g_modelZ = u_slots[ k * 5 + 2 ];
	vec3 localLight = u_slots[ k * 5 + 3 ].xyz;
#if defined( PROGRAM_C )
	v_scissor = u_slots[ k * 5 + 4 ];
#endif
#elif defined( INSTANCED )
	vec3 localLight = LOCAL_VECTOR( rp_localLightOrigin.xyz - vec3( MODEL_X.w, MODEL_Y.w, MODEL_Z.w ) );
#else
	vec3 localLight = rp_localLightOrigin.xyz;
#endif
	vec4 p = a_position.w > 0.5 ? vec4( a_position.xyz, 1.0 ) : vec4( a_position.xyz - localLight, 0.0 );
	gl_Position = TRANSFORM_VOLUME( p );
}
)glsl";

// the volumes only count in the stencil (colour writes off): no colour output (the BFG port's depth only shadow.ps);
// PROGRAM_C: a batch's volume kept to its own scissor (gl_FragCoord: the pixel's centre, inside when its pixel is)
static const char *const gles3ShadowVolumeFS = R"glsl(
#if defined( PROGRAM_C )
flat in highp vec4 v_scissor;
#endif
void main() {
#if defined( PROGRAM_C )
	if ( gl_FragCoord.x < v_scissor.x || gl_FragCoord.x >= v_scissor.z || gl_FragCoord.y < v_scissor.y || gl_FragCoord.y >= v_scissor.w ) {
		discard;
	}
#endif
}
)glsl";

// depthFill: the viewport at the clip depth rp_user0.x, nothing but the depth test (RB_GLES3_StencilClearLight)
static const char *const gles3DepthFillVS = R"glsl(
uniform highp vec4 rp_user0;
void main() {
	vec2 p = vec2( float( ( gl_VertexID << 1 ) & 2 ), float( gl_VertexID & 2 ) );
	gl_Position = vec4( p * 2.0 - 1.0, rp_user0.x, 1.0 );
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
// LIGHT_SLOTS (gles3_LightBatch.cpp's multi light draws): two to four light stages an instance, each lit as the program
// lights one. What a light gives its vertices is interpolated for each slot (the vectors to it and the half angles in the
// tangent space: taken in the pixel from interpolated tangents the highlights move on curved surfaces); its projection,
// falloff and shadow come from the pixel's world position. Fifteen vectors are all an ES 3 fragment program must take:
// the odd components are packed.
static const char *const gles3InteractionVS = GLES3_GLSL_TRANSFORM GLES3_GLSL_SHADOW_VS R"glsl(
#if defined( LIGHT_SLOTS )
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_NORMAL vec3 a_normal;
ATTR_TANGENT0 vec3 a_tangent0;
ATTR_TANGENT1 vec3 a_tangent1;
ATTR_COLOR vec4 a_color;
ATTR_INSTANCE3 vec4 a_instanceDiffuse;		// the surface stage's, w how the vertex colour counts (LIGHT_INSTANCES below)
ATTR_INSTANCE4 vec4 a_instanceSpecular;
ATTR_INSTANCE5 vec4 a_instanceLights;		// where each slot's light starts in u_lights
layout(std140, binding = 0) uniform LightData { highp vec4 u_lights[1024]; };
uniform vec4 rp_localViewOrigin;
uniform vec4 rp_bumpMatrixS;
uniform vec4 rp_bumpMatrixT;
uniform vec4 rp_diffuseMatrixS;
uniform vec4 rp_diffuseMatrixT;
uniform vec4 rp_specularMatrixS;
uniform vec4 rp_specularMatrixT;
uniform vec4 rp_modelViewZ;
out vec4 v_lightVector0;			// w: the bump map's s
out vec4 v_lightVector1;			// the bump map's t
out mediump vec3 v_halfAngle0;
out mediump vec3 v_halfAngle1;
#if LIGHT_SLOTS > 2
out vec3 v_lightVector2;
out mediump vec3 v_halfAngle2;
#endif
#if LIGHT_SLOTS > 3
out vec3 v_lightVector3;
out mediump vec3 v_halfAngle3;
#endif
out vec4 v_worldPosition;			// w: the diffuse map's s
out vec4 v_viewVector;				// w: the diffuse map's t
out vec4 v_worldNormal;				// w: the view depth
out vec4 v_colorSpecular;			// the vertex colour's rg, the specular map's s, t
out mediump float v_colorBlue;
flat out highp vec4 v_diffuseLights;	// the stage's colour; w: slots 0 and 1 (+ 1024)
flat out highp vec4 v_specularLights;	// the stage's, doubled; w: slots 2 and 3
void SlotVectors( float slot, vec3 position, vec3 toViewUnit, out vec3 lightVector, out mediump vec3 halfAngle ) {
	vec3 toLight = LOCAL_VECTOR( u_lights[ int( slot + 0.5 ) ].xyz - position );
	lightVector = vec3( dot( a_tangent0, toLight ), dot( a_tangent1, toLight ), dot( a_normal, toLight ) );
	vec3 h = normalize( toLight ) + toViewUnit;
	halfAngle = vec3( dot( a_tangent0, h ), dot( a_tangent1, h ), dot( a_normal, h ) );
}
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
	vec4 position = WORLD_POSITION( a_position );
	vec3 toView = LOCAL_VECTOR( rp_localViewOrigin.xyz - position.xyz );
	vec3 toViewUnit = normalize( toView );
	vec4 st = vec4( a_texCoord.xy, 0.0, 1.0 );
	SlotVectors( a_instanceLights.x, position.xyz, toViewUnit, v_lightVector0.xyz, v_halfAngle0 );
	SlotVectors( a_instanceLights.y, position.xyz, toViewUnit, v_lightVector1.xyz, v_halfAngle1 );
	v_lightVector0.w = dot( st, rp_bumpMatrixS );
	v_lightVector1.w = dot( st, rp_bumpMatrixT );
#if LIGHT_SLOTS > 2
	SlotVectors( a_instanceLights.z, position.xyz, toViewUnit, v_lightVector2, v_halfAngle2 );
#endif
#if LIGHT_SLOTS > 3
	SlotVectors( a_instanceLights.w, position.xyz, toViewUnit, v_lightVector3, v_halfAngle3 );
#endif
	v_worldPosition = vec4( position.xyz, dot( st, rp_diffuseMatrixS ) );
	v_viewVector = vec4( dot( a_tangent0, toView ), dot( a_tangent1, toView ), dot( a_normal, toView ), dot( st, rp_diffuseMatrixT ) );
	v_worldNormal = vec4( WORLD_VECTOR( a_normal ), -dot( position, rp_modelViewZ ) );
	vec3 color = a_color.rgb * a_instanceDiffuse.w + ( a_instanceDiffuse.w > 0.5 ? 0.0 : 1.0 );
	v_colorSpecular = vec4( color.rg, dot( st, rp_specularMatrixS ), dot( st, rp_specularMatrixT ) );
	v_colorBlue = color.b;
	v_diffuseLights = vec4( a_instanceDiffuse.rgb, a_instanceLights.x + a_instanceLights.y * 1024.0 );
	v_specularLights = vec4( a_instanceSpecular.rgb, a_instanceLights.z + a_instanceLights.w * 1024.0 );
}
#else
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
out mediump vec3 v_halfAngle;	// two unit vectors' sum: mediump, half the varying's bytes
out vec3 v_viewVector;
out vec4 v_bumpDiffuse;			// xy bump, zw diffuse
out vec2 v_specular;
out vec3 v_lightProjection;		// s, t, q
out mediump vec2 v_lightFalloff;	// 0..1 into the falloff image
out mediump vec4 v_color;
#if defined( LIGHT_INSTANCES )
// The interactions of the lights without stencil shadows, every light and model of one surface state in one draw
// (gles3_Passes.cpp's RB_GLES3_DrawLightInstances): an instance a light stage and space. Past its model rows the
// instance holds the interaction's diffuse and specular colours, its scissor rectangle in the target's pixels (x0, y0,
// x1, y1: the fragment program leaves the rest, as the per light draw's glScissor; clip distances would cut the
// triangles, and the equal depth test fails on a cut triangle's depth) and where its light stage starts in u_lights: the
// light's origin and its S, T, Q and falloff planes, the world's (the light stage's texture matrix baked in), then its
// shadow map's parms (gles3_ShadowGLSL.h), which the fragment program reads from v_light on; then its images' layers
// (LIGHT_ARRAY) and how the surface's vertex colour counts.
// TRIANGLE_MASK: the draw's triangles are those of every instance; a triangle's mask (u_tex7, from rp_user0.x on)
// holds the instances that light it, and the others leave it.
ATTR_INSTANCE3 vec4 a_instanceDiffuse;
ATTR_INSTANCE4 vec4 a_instanceSpecular;
ATTR_INSTANCE5 vec4 a_instanceScissor;
ATTR_INSTANCE6 vec4 a_instanceSlot;
layout(std140, binding = 0) uniform LightData { highp vec4 u_lights[1024]; };
#if defined( PROGRAM_A ) || defined( PROGRAM_B )
flat out highp int v_light;
#endif
flat out mediump vec4 v_diffuseColor;
flat out mediump vec4 v_specularColor;
flat out highp vec4 v_scissor;
#if defined( LIGHT_ARRAY )
flat out highp vec2 v_layers;	// the light's projection and falloff images
#endif
#if defined( TRIANGLE_MASK )
flat out highp int v_instance;
#endif
#endif
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
#if defined( LIGHT_INSTANCES )
	int slot = int( a_instanceSlot.x + 0.5 );
	vec4 lightOrigin = u_lights[ slot ];
	vec4 lightProjectS = u_lights[ slot + 1 ];
	vec4 lightProjectT = u_lights[ slot + 2 ];
	vec4 lightProjectQ = u_lights[ slot + 3 ];
	vec4 lightFalloffS = u_lights[ slot + 4 ];
#if defined( PROGRAM_A ) || defined( PROGRAM_B )
	v_light = slot;
#endif
	v_scissor = a_instanceScissor;
	v_diffuseColor = a_instanceDiffuse;
	v_specularColor = a_instanceSpecular;
#if defined( LIGHT_ARRAY )
	v_layers = a_instanceSlot.yz;
#endif
#if defined( TRIANGLE_MASK )
	v_instance = gl_InstanceID;
#endif
#else
	vec4 lightOrigin = rp_localLightOrigin;
	vec4 lightProjectS = rp_lightProjectS;
	vec4 lightProjectT = rp_lightProjectT;
	vec4 lightProjectQ = rp_lightProjectQ;
	vec4 lightFalloffS = rp_lightFalloffS;
#endif

#if defined( INSTANCED )
	vec4 position = WORLD_POSITION( a_position );
	vec3 toLight = LOCAL_VECTOR( lightOrigin.xyz - position.xyz );
	vec3 toView = LOCAL_VECTOR( rp_localViewOrigin.xyz - position.xyz );
#else
	vec4 position = a_position;
	vec3 toLight = lightOrigin.xyz - a_position.xyz;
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

	v_lightProjection = vec3( dot( position, lightProjectS ), dot( position, lightProjectT ),
		dot( position, lightProjectQ ) );
	v_lightFalloff = vec2( dot( position, lightFalloffS ), 0.5 );

#if defined( LIGHT_INSTANCES )
	// the surface's vertex colour: 0 ignored, 1 modulating, -1 modulating inversely
	v_color = a_color * a_instanceSlot.w + ( a_instanceSlot.w > 0.5 ? 0.0 : 1.0 );
#else
	v_color = a_color * rp_vertexColorModulate + rp_vertexColorAdd;
#endif
#if defined( INSTANCED )
	// the shadow's rows and the light origin are the world's: the receiver in world space
	ShadowVertex( position, WORLD_VECTOR( a_normal ) );
#else
	ShadowVertex( a_position, a_normal );
#endif
}
#endif
)glsl";

static const char *const gles3InteractionFS = GLES3_GLSL_SHADOW_FS GLES3_GLSL_BUMP GLES3_GLSL_MATERIAL_TEXTURE R"glsl(
// _specularTable at ( nh, nh ) as arithmetic, no texture read on the lit pixel: Image_intrinsic.cpp's
// R_SpecularTableImage, max( ( f - 0.75 ) * 4, 0 )^2 over 256 texels of f = x / 255, linearly filtered where the
// lookup puts nh (texel x at ( x + 0.5 ) / 256)
mediump float SpecularTable( mediump float nh ) {
	mediump float t = max( clamp( nh * ( 256.0 / 255.0 ) - 0.5 / 255.0, 0.0, 1.0 ) * 4.0 - 3.0, 0.0 );
	return t * t;
}
#if defined( LIGHT_SLOTS )
uniform sampler2D u_tex1;		// bump
uniform lowp sampler2DArray u_tex2;	// the lights' falloff images
uniform lowp sampler2DArray u_tex3;	// their projection images
uniform sampler2D u_tex4;		// diffuse
uniform sampler2D u_tex5;		// specular
// (unit 6, the specular table: SpecularTable() computes it)
#if !defined( PROGRAM_A ) && !defined( PROGRAM_B )
// (with a shadow map these are GLES3_GLSL_SHADOW_FS's)
layout(std140, binding = 0) uniform LightData { highp vec4 u_lights[1024]; };
in vec4 v_worldPosition;
in vec4 v_worldNormal;
#endif
uniform mediump vec4 rp_specularParms;
uniform mediump vec4 rp_alphaTest;
in vec4 v_lightVector0;
in vec4 v_lightVector1;
in mediump vec3 v_halfAngle0;
in mediump vec3 v_halfAngle1;
#if LIGHT_SLOTS > 2
in vec3 v_lightVector2;
in mediump vec3 v_halfAngle2;
#endif
#if LIGHT_SLOTS > 3
in vec3 v_lightVector3;
in mediump vec3 v_halfAngle3;
#endif
in vec4 v_viewVector;
in vec4 v_colorSpecular;
in mediump float v_colorBlue;
flat in highp vec4 v_diffuseLights;
flat in highp vec4 v_specularLights;
layout(location = 0) out mediump vec4 fragColor;

// one slot's light on the pixel, as main() below lights its one: floored at zero, in its shadow. diffuse and specular
// have the stages' colours and the vertex colour in them, specularMap is the map's
mediump vec3 SlotLight( highp int light, vec3 lightVector, mediump vec3 halfAngle, mediump vec3 n, vec3 view, mediump vec3 diffuse,
		mediump vec3 specular, mediump vec3 specularMap ) {
	vec4 position = vec4( v_worldPosition.xyz, 1.0 );
	vec4 lightColor = u_lights[light + 5];		// w: its images' layers
	float falloffLayer = floor( lightColor.w / 256.0 );
	vec3 projection = vec3( dot( position, u_lights[light + 1] ), dot( position, u_lights[light + 2] ), dot( position, u_lights[light + 3] ) );
	mediump vec3 lightMap = texture( u_tex3, vec3( projection.xy / projection.z, lightColor.w - falloffLayer * 256.0 ) ).rgb
		* texture( u_tex2, vec3( dot( position, u_lights[light + 4] ), 0.5, falloffLayer ) ).rgb;
	// the light's scissor, as glScissor would keep it
	vec4 scissor = u_lights[light + 6];
	if ( gl_FragCoord.x < scissor.x || gl_FragCoord.x >= scissor.z || gl_FragCoord.y < scissor.y || gl_FragCoord.y >= scissor.w
			|| max( max( lightMap.r, lightMap.g ), lightMap.b ) <= 0.0 ) {
		return vec3( 0.0 );
	}
	vec3 l = normalize( lightVector );
#if defined( ENHANCED )
	mediump vec3 specularTerm = vec3( EnhancedSpecular( normalize( halfAngle ), view, n, specularMap ) );
#else
	mediump vec3 specularTerm;
	if ( rp_specularParms.z > 0.5 ) {
		vec3 h = normalize( view + l );
		specularTerm = vec3( pow( max( clamp( dot( h, n ), 0.0, 1.0 ), 0.000001 ), rp_specularParms.x ) * rp_specularParms.y );
	} else {
		mediump float nh = clamp( dot( normalize( halfAngle ), n ), 0.0, 1.0 );
		specularTerm = vec3( SpecularTable( nh ) );
	}
#endif
	vec3 lit = max( ( diffuse + specularTerm * specular ) * ( dot( l, n ) * lightMap ) * lightColor.rgb, vec3( 0.0 ) );
#if defined( PROGRAM_A ) || defined( PROGRAM_B )
	if ( u_lights[light].w > 0.5 && any( notEqual( lit, vec3( 0.0 ) ) ) ) {
		g_light = light;
		lit *= SHADOW_LIGHT();
	}
#endif
	return lit;
}

void main() {
	highp int lights01 = int( v_diffuseLights.w + 0.5 );
	highp int lights23 = int( v_specularLights.w + 0.5 );
	highp int light0 = lights01 & 1023;
#if defined( PROGRAM_A ) || defined( PROGRAM_B )
	// the receiver plane's gradients, before any branch: the same for every light (the point lights' ray to the pixel
	// moves with the pixel)
	g_light = light0;
	ShadowPrepare();
#endif
	vec2 diffuseUv = vec2( v_worldPosition.w, v_viewVector.w );
#if defined( ALPHA_TEST )
	mediump vec4 diffuseMap = texture( u_tex4, diffuseUv );
	if ( diffuseMap.a < rp_alphaTest.x ) {
		discard;
	}
#else
	mediump vec4 diffuseMap = MaterialTexture( u_tex4, diffuseUv );
#endif
	mediump vec4 bump = BumpTexel( MaterialTexture( u_tex1, vec2( v_lightVector0.w, v_lightVector1.w ) ) );
#if defined( ENHANCED )
	mediump vec3 n = EnhancedNormal( bump );
#else
	mediump vec3 n = vec3( bump.a, bump.g, bump.b ) * 2.0 - 1.0;
	if ( rp_specularParms.w > 0.5 ) {
		n *= inversesqrt( max( dot( n, n ), 0.00000001 ) );
	}
#endif
	mediump vec3 specularMap = MaterialTexture( u_tex5, v_colorSpecular.zw ).rgb;
	vec3 view = normalize( v_viewVector.xyz );
	mediump vec3 vertexColor = vec3( v_colorSpecular.xy, v_colorBlue );
	mediump vec3 diffuse = diffuseMap.rgb * v_diffuseLights.rgb * vertexColor;
	mediump vec3 specular = specularMap * v_specularLights.rgb * vertexColor;
	vec3 color = SlotLight( light0, v_lightVector0.xyz, v_halfAngle0, n, view, diffuse, specular, specularMap );
	color += SlotLight( lights01 >> 10, v_lightVector1.xyz, v_halfAngle1, n, view, diffuse, specular, specularMap );
#if LIGHT_SLOTS > 2
	color += SlotLight( lights23 & 1023, v_lightVector2, v_halfAngle2, n, view, diffuse, specular, specularMap );
#endif
#if LIGHT_SLOTS > 3
	color += SlotLight( lights23 >> 10, v_lightVector3, v_halfAngle3, n, view, diffuse, specular, specularMap );
#endif
	fragColor = vec4( color, 1.0 );
}
#else
uniform sampler2D u_tex1;		// bump
#if defined( LIGHT_ARRAY )
uniform lowp sampler2DArray u_tex2;	// the lights' falloff images (gles3_LightImages.cpp)
uniform lowp sampler2DArray u_tex3;	// their projection images
flat in highp vec2 v_layers;
#define LIGHT_PROJECTION( p ) texture( u_tex3, vec3( ( p ).xy / ( p ).z, v_layers.x ) )
#define LIGHT_FALLOFF( p ) texture( u_tex2, vec3( p, v_layers.y ) )
#else
uniform sampler2D u_tex2;		// light falloff
uniform sampler2D u_tex3;		// light projection
#define LIGHT_PROJECTION( p ) textureProj( u_tex3, p )
#define LIGHT_FALLOFF( p ) texture( u_tex2, p )
#endif
uniform sampler2D u_tex4;		// diffuse
uniform sampler2D u_tex5;		// specular
// (unit 6, the specular table: SpecularTable() computes it)
#if defined( LIGHT_INSTANCES )
flat in mediump vec4 v_diffuseColor;	// the instance's (RB_GLES3_DrawLightInstances)
flat in mediump vec4 v_specularColor;
flat in highp vec4 v_scissor;			// its scissor in the target's pixels
#define rp_diffuseColor v_diffuseColor
#define rp_specularColor v_specularColor
#if defined( TRIANGLE_MASK )
uniform highp usamplerBuffer u_tex7;	// a uint a triangle of the draws: the instances that light it
uniform vec4 rp_user0;					// x the draw's first triangle in it
flat in highp int v_instance;
#endif
#else
uniform mediump vec4 rp_diffuseColor;
uniform mediump vec4 rp_specularColor;
#endif
uniform mediump vec4 rp_specularParms;	// x exponent, y brightness, z corrected specular, w renormalise the bump
uniform mediump vec4 rp_alphaTest;		// x: the diffuse alpha below which the fragment is cut
in vec3 v_lightVector;
in mediump vec3 v_halfAngle;
in vec3 v_viewVector;
in vec4 v_bumpDiffuse;
in vec2 v_specular;
in vec3 v_lightProjection;
in mediump vec2 v_lightFalloff;
in mediump vec4 v_color;
layout(location = 0) out mediump vec4 fragColor;
void main() {
#if defined( LIGHT_INSTANCES )
	// the instance's scissor (gl_FragCoord: the pixel's centre, inside when its pixel is)
	if ( gl_FragCoord.x < v_scissor.x || gl_FragCoord.x >= v_scissor.z || gl_FragCoord.y < v_scissor.y || gl_FragCoord.y >= v_scissor.w ) {
		discard;
	}
#endif
#if defined( LIGHT_INSTANCES ) && defined( TRIANGLE_MASK )
	// a triangle of another instance's light (gl_PrimitiveID counts the triangles of each instance from 0)
	if ( ( texelFetch( u_tex7, int( rp_user0.x ) + gl_PrimitiveID ).r & ( 1u << uint( v_instance ) ) ) == 0u ) {
		discard;
	}
#endif
	// What the light cannot light stops here, before the maps of the surface are read: a quarter of the light's pixels
	// are where its own images are black (the corners of its box, the dark of a projected picture), a fifth on
	// surfaces that face away from it. The lights are added and write no depth: the discard changes nothing but the
	// work, the depth and stencil tests stay before the program
#if !defined( CEL ) && !defined( SHADOW_DEBUG ) && !defined( SHADOW_EVERY )
#define LIGHT_SKIPS_DARK 1
#endif
	mediump vec3 lightMap = LIGHT_PROJECTION( v_lightProjection ).rgb * LIGHT_FALLOFF( v_lightFalloff ).rgb;
#if defined( LIGHT_SKIPS_DARK )
	if ( max( max( lightMap.r, lightMap.g ), lightMap.b ) < 0.0002 ) {
		discard;
	}
#endif
#if defined( ALPHA_TEST )
	// unbiased where it is cut: the cut-out is the depth pass's
	mediump vec4 diffuseMap = texture( u_tex4, v_bumpDiffuse.zw );
	if ( diffuseMap.a < rp_alphaTest.x ) {
		discard;
	}
#endif
	mediump vec4 bump = BumpTexel( MaterialTexture( u_tex1, v_bumpDiffuse.xy ) );
#if defined( ENHANCED )
	mediump vec3 n = EnhancedNormal( bump );
#else
	mediump vec3 n = vec3( bump.a, bump.g, bump.b ) * 2.0 - 1.0;
	// r_normalizebumpmap and r_correctspecular are 0 or 1 for every draw: a uniform branch runs one side only
	if ( rp_specularParms.w > 0.5 ) {
		n *= inversesqrt( max( dot( n, n ), 0.00000001 ) );
	}
#endif
	vec3 l = normalize( v_lightVector );
#if defined( LIGHT_SKIPS_DARK )
	if ( dot( l, n ) <= 0.0 ) {
		discard;		// the zero floor at the end
	}
#endif
#if !defined( ALPHA_TEST )
	mediump vec4 diffuseMap = MaterialTexture( u_tex4, v_bumpDiffuse.zw );
#endif

	// N.L unclamped, as retail's DP3: the zero floor at the end keeps the result from going negative
	mediump vec3 light = dot( l, n ) * lightMap;
#if defined( CEL )
	light = CelQuantizeLight( light );
#endif

	mediump vec3 specularMap = MaterialTexture( u_tex5, v_specular ).rgb;
#if defined( ENHANCED )
	mediump vec3 specularTerm = vec3( EnhancedSpecular( normalize( v_halfAngle ), normalize( v_viewVector ), n, specularMap ) );
#else
	mediump vec3 specularTerm;
	if ( rp_specularParms.z > 0.5 ) {
		vec3 h = normalize( normalize( v_viewVector ) + l );
		specularTerm = vec3( pow( max( clamp( dot( h, n ), 0.0, 1.0 ), 0.000001 ), rp_specularParms.x ) * rp_specularParms.y );
	} else {
		mediump float nh = clamp( dot( normalize( v_halfAngle ), n ), 0.0, 1.0 );
		specularTerm = vec3( SpecularTable( nh ) );
	}
#endif
#if defined( CEL )
	specularTerm = CelSpecularTerm( specularTerm );
#endif
	mediump vec3 specular = specularTerm * rp_specularColor.rgb * specularMap;

	mediump vec3 color = ( diffuseMap.rgb * rp_diffuseColor.rgb + specular ) * light * v_color.rgb;
	// the light's shadow map: its lookups only where the light leaves something (SHADOW_APPLY)
	vec3 lit = max( color, vec3( 0.0 ) );
	SHADOW_APPLY( lit );
	fragColor = vec4( lit, 1.0 );
	ShadowDebugApply( fragColor );
}
#endif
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
#if defined( PROGRAM_B )
uniform vec4 rp_user0;				// x: a level of it, texel for texel (gles3_LightImages.cpp)
#endif
#if defined( PROGRAM_C )
uniform highp vec4 rp_user0;		// the region of the texture that is read, half a texel inside its edges (r_screenFraction)
#endif
in vec2 v_texCoord;
layout(location = 0) out mediump vec4 fragColor;
void main() {
#if defined( PROGRAM_A )
	fragColor = texture( u_tex0, v_texCoord ) * rp_color;
#elif defined( PROGRAM_B )
	fragColor = texelFetch( u_tex0, ivec2( gl_FragCoord.xy ), int( rp_user0.x ) );
#elif defined( PROGRAM_C )
	fragColor = texture( u_tex0, clamp( v_texCoord, rp_user0.xy, rp_user0.zw ) );
#else
	fragColor = texture( u_tex0, v_texCoord );
#endif
}
)glsl";

/*
===============================================================================

	shadowCaster: a shadow map's caster (gles3_Shadows.cpp), the GL module's
	shadow_proj_caster / shadow_point_caster: a projected light's falloff
	coordinate (rp_shadowDepthRow, the world plane), or with PROGRAM_B a
	point light's distance over its far distance, written as the depth with the
	slope scaled caster offset (rp_shadowCasterOffset: x the slope factor, y one
	depth step); ALPHA_TEST cuts perforated casters as their stage does, or with
	r_shadowMapHashedAlpha (rp_alphaTest.z: 1 by the pixel, 2 stable by the
	world position) keeps their coverage above the reference against a hash,
	which reaches only the texels the shadow map minifies (rp_alphaTest.w: 1
	for an alpha map with mips, 0 for one without, the stage's own test)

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
#if defined( ALPHA_TEST )
out vec3 v_hashCoord;
#endif
#if defined( SHADOW_FACES )
// Every caster of one geometry of the pass in one draw (gles3_Shadows.cpp's RB_GLES3_DrawInstancedCasters), whatever
// light and tile it is in: an instance a caster, light and tile. Past its model rows the instance holds, for a point
// light, the light (xyz the origin, w 1 / far), the tile (xy its share of the target, zw its centre in the target's clip
// space) and the face (x); for a projected light the cascade's clip planes (x, y, w), its depth plane and the tile.
// The clip position is the one RB_GLES3_DrawPointFace / RB_GLES3_DrawProjectedTiles draws, mapped into the tile and
// clipped to it: nothing reaches another tile.
#if defined( PROGRAM_B )
ATTR_INSTANCE3 vec4 a_instanceLight;
ATTR_INSTANCE4 vec4 a_instanceTile;
ATTR_INSTANCE5 vec4 a_instanceFace;
flat out float v_invFar;
#else
ATTR_INSTANCE3 vec4 a_instanceClipX;
ATTR_INSTANCE4 vec4 a_instanceClipY;
ATTR_INSTANCE5 vec4 a_instanceClipW;
ATTR_INSTANCE6 vec4 a_instanceDepthRow;
ATTR_INSTANCE7 vec4 a_instanceTile;
#endif
#endif
#if defined( SHADOW_FACES ) && defined( PROGRAM_B )
const vec3 kFaceF[6] = vec3[6]( vec3( 1.0, 0.0, 0.0 ), vec3( -1.0, 0.0, 0.0 ), vec3( 0.0, 1.0, 0.0 ), vec3( 0.0, -1.0, 0.0 ),
	vec3( 0.0, 0.0, 1.0 ), vec3( 0.0, 0.0, -1.0 ) );
const vec3 kFaceS[6] = vec3[6]( vec3( 0.0, 0.0, 1.0 ), vec3( 0.0, 0.0, -1.0 ), vec3( 1.0, 0.0, 0.0 ), vec3( 1.0, 0.0, 0.0 ),
	vec3( -1.0, 0.0, 0.0 ), vec3( 1.0, 0.0, 0.0 ) );
const vec3 kFaceT[6] = vec3[6]( vec3( 0.0, 1.0, 0.0 ), vec3( 0.0, 1.0, 0.0 ), vec3( 0.0, 0.0, 1.0 ), vec3( 0.0, 0.0, -1.0 ),
	vec3( 0.0, 1.0, 0.0 ), vec3( 0.0, 1.0, 0.0 ) );
#endif
void main() {
#if defined( SHADOW_FACES ) && defined( PROGRAM_B )
	vec3 lightVector = WORLD_POSITION( a_position ).xyz - a_instanceLight.xyz;
	int face = clamp( int( a_instanceFace.x + 0.5 ), 0, 5 );
	vec4 faceClip = vec4( dot( kFaceS[face], lightVector ), dot( kFaceT[face], lightVector ), 0.0, dot( kFaceF[face], lightVector ) );
	gl_ClipDistance[0] = faceClip.w + faceClip.x;
	gl_ClipDistance[1] = faceClip.w - faceClip.x;
	gl_ClipDistance[2] = faceClip.w + faceClip.y;
	gl_ClipDistance[3] = faceClip.w - faceClip.y;
	gl_Position = vec4( faceClip.xy * a_instanceTile.xy + a_instanceTile.zw * faceClip.w, 0.0, faceClip.w );
	v_invFar = a_instanceLight.w;
#elif defined( SHADOW_FACES )
	vec4 worldPosition = WORLD_POSITION( a_position );
	vec4 tileClip = vec4( dot( worldPosition, a_instanceClipX ), dot( worldPosition, a_instanceClipY ), 0.0,
		dot( worldPosition, a_instanceClipW ) );
	gl_ClipDistance[0] = tileClip.w + tileClip.x;
	gl_ClipDistance[1] = tileClip.w - tileClip.x;
	gl_ClipDistance[2] = tileClip.w + tileClip.y;
	gl_ClipDistance[3] = tileClip.w - tileClip.y;
	gl_Position = vec4( tileClip.xy * a_instanceTile.xy + a_instanceTile.zw * tileClip.w, 0.0, tileClip.w );
#else
	gl_Position = TRANSFORM_POSITION( a_position );
#endif
#if defined( ALPHA_TEST )
	v_hashCoord = vec3( dot( a_position, MODEL_X ), dot( a_position, MODEL_Y ), dot( a_position, MODEL_Z ) );
#endif
#if defined( PROGRAM_B ) && defined( SHADOW_FACES )
	v_lightVector = lightVector;
#elif defined( PROGRAM_B )
	v_lightVector = vec3( dot( a_position, MODEL_X ), dot( a_position, MODEL_Y ), dot( a_position, MODEL_Z ) )
		- rp_shadowLightOrigin.xyz;
#elif defined( SHADOW_FACES )
	v_depth = dot( worldPosition, a_instanceDepthRow );	// the instance's light and cascade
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
	INSTANCED: every tile of the frame atlas pass in one draw, a quad an
	instance (RB_GLES3_DrawFrameCopies): the instance's first row its tile in
	the viewport's clip space (x0, y0, x1, y1), its second row rp_user0's.

===============================================================================
*/
static const char *const gles3ShadowCacheCopyVS = R"glsl(
#if defined( INSTANCED )
ATTR_INSTANCE0 vec4 a_instanceX;
ATTR_INSTANCE1 vec4 a_instanceY;
flat out highp vec4 v_copy;
const vec2 kCorners[6] = vec2[6]( vec2( 0.0, 0.0 ), vec2( 1.0, 0.0 ), vec2( 0.0, 1.0 ), vec2( 0.0, 1.0 ), vec2( 1.0, 0.0 ),
	vec2( 1.0, 1.0 ) );
void main() {
	gl_Position = vec4( mix( a_instanceX.xy, a_instanceX.zw, kCorners[ gl_VertexID ] ), 0.0, 1.0 );
	v_copy = a_instanceY;
}
#else
void main() {
	vec2 p = vec2( float( ( gl_VertexID << 1 ) & 2 ), float( gl_VertexID & 2 ) );
	gl_Position = vec4( p * 2.0 - 1.0, 0.0, 1.0 );
}
#endif
)glsl";

static const char *const gles3ShadowCacheCopyFS = R"glsl(
uniform highp sampler2D u_tex0;
#if defined( INSTANCED )
flat in highp vec4 v_copy;
#define COPY_PARMS v_copy
#else
uniform highp vec4 rp_user0;	// xy the cache block's corner less the frame tile's times z, z the cache texels per tile texel
#define COPY_PARMS rp_user0
#endif
void main() {
	// a tile smaller than the block (point faces shrunk to fit the frame atlas) takes the texel of the block at its own
	// texel's centre: the face's projection does not depend on its size, the depth is the one drawn at that point
	gl_FragDepth = texelFetch( u_tex0, ivec2( gl_FragCoord.xy * COPY_PARMS.z + COPY_PARMS.xy ), 0 ).r;
}
)glsl";

static const char *const gles3ShadowCasterFS = R"glsl(
uniform sampler2D u_tex0;
uniform mediump vec4 rp_alphaTest;	// x the reference, y the test as the stage program's, z the hash, w mips
uniform vec4 rp_shadowCasterOffset;
#if defined( PROGRAM_B )
uniform vec4 rp_shadowPoint;
in vec3 v_lightVector;
#if defined( SHADOW_FACES )
flat in float v_invFar;
#endif
#else
in float v_depth;
#endif
in vec2 v_texCoord;
#if defined( ALPHA_TEST )
in vec3 v_hashCoord;
#endif
void main() {
#if defined( ALPHA_TEST )
	mediump float alpha = texture( u_tex0, v_texCoord ).a;
	mediump float mode = rp_alphaTest.y;
	bool pass;
	if ( rp_alphaTest.z > 0.5 && mode < 2.5 ) {
		// shadow_proj_caster.fs' hashed alpha: the coverage past the reference against a hash of the pixel or, stable,
		// of the world position, so the filter turns a soft edge into a partial shadow
		float reference = clamp( rp_alphaTest.x, 0.0, 0.9999 );
		float coverage = clamp( ( clamp( alpha, 0.0, 1.0 ) - reference ) / max( 1.0 - reference, 1.0e-4 ), 0.0, 1.0 );
		vec3 key = rp_alphaTest.z > 1.5 ? floor( v_hashCoord * 0.5 ) : vec3( floor( gl_FragCoord.xy ), 0.0 );
		float threshold = fract( 52.9829189 * fract( key.x * 0.06711056 + key.y * 0.00583715 + key.z * 0.01327111 ) );
		// shadow_proj_caster.fs' AlphaHashReach: the alpha map's mip level, 0 at native or magnified size, 1 once a
		// sample spans two texels across. Where one sample is one texel the stage's own test is exact: an authored
		// gradient (the Roadhouse bar lamps' dissolve ramp behind alphaTest 0) is no coverage fraction, and hashing
		// it there cut holes in a solid caster
		vec2 mapSize = vec2( textureSize( u_tex0, 0 ) ) * rp_alphaTest.w;
		vec2 dx = dFdx( v_texCoord ) * mapSize;
		vec2 dy = dFdy( v_texCoord ) * mapSize;
		float footprint = max( dot( dx, dx ), dot( dy, dy ) );
		float reach = footprint <= 1.0 ? 0.0 : clamp( 0.5 * log2( footprint ), 0.0, 1.0 );
		pass = coverage > 0.0 && coverage > threshold * reach;
	} else {
		pass = mode < 1.5 ? ( alpha > rp_alphaTest.x )
			: mode < 2.5 ? ( alpha >= rp_alphaTest.x )
			: mode < 3.5 ? ( alpha < rp_alphaTest.x )
			: ( abs( alpha - 1.0 ) <= 0.5 / 255.0 );
	}
	if ( !pass ) {
		discard;
	}
#endif
#if defined( PROGRAM_B ) && defined( SHADOW_FACES )
	float depth = length( v_lightVector ) * v_invFar;	// the instance's light (RB_GLES3_DrawPointCastersInstanced)
#elif defined( PROGRAM_B )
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

	shadowTranslucent: r_shadowMapTranslucentMoments' casters, the GL module's
	shadow_proj_translucent_caster / shadow_point_translucent_caster: a
	blended surface's optical depth by colour and its moments over the light's
	depth, all three channels in one pass into the moments atlas' three
	targets (additive, on the tile); PROGRAM_B a point light's face
	u_tex0 the stage's image, u_tex1 the coverage stage's
	rp_texMatrixS/T the stage's texture matrix, rp_user0/1 the coverage stage's
	rp_user2: xy the stage's vertex alpha (scale, bias), zw the coverage stage's
	rp_user3: the stage colour; rp_user4: the coverage stage colour
	rp_user5: x the opacity's source (0 the texture's alpha blend, 1 additive,
	2 the colour alone), y the vertex colour (0 none, 1, 2 inverse), z the
	coverage (0 none, 1 alpha, 2 alpha or luma), w its vertex colour
	rp_user6: x the coverage's alpha test reference, y its test (as
	rp_alphaTest.y), z 1 with the test, w the least absorption

===============================================================================
*/
static const char *const gles3ShadowTranslucentVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;
ATTR_COLOR vec4 a_color;
uniform vec4 rp_texMatrixS;
uniform vec4 rp_texMatrixT;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
#if defined( PROGRAM_B )
uniform vec4 rp_shadowLightOrigin;
out vec3 v_lightVector;
#else
uniform vec4 rp_shadowDepthRow;
out float v_depth;
#endif
out vec4 v_texCoord;
out mediump vec4 v_color;
out vec2 v_alpha;
void main() {
	gl_Position = TRANSFORM_POSITION( a_position );
	vec3 world = vec3( dot( a_position, MODEL_X ), dot( a_position, MODEL_Y ), dot( a_position, MODEL_Z ) );
#if defined( PROGRAM_B )
	v_lightVector = world - rp_shadowLightOrigin.xyz;
#else
	v_depth = dot( vec4( world, 1.0 ), rp_shadowDepthRow );
#endif
	vec4 st = vec4( a_texCoord.xy, 0.0, 1.0 );
	v_texCoord = vec4( dot( st, rp_texMatrixS ), dot( st, rp_texMatrixT ), dot( st, rp_user0 ), dot( st, rp_user1 ) );
	v_color = a_color;
	v_alpha = clamp( vec2( a_color.a ) * rp_user2.xz + rp_user2.yw, 0.0, 1.0 );
}
)glsl";

static const char *const gles3ShadowTranslucentFS = R"glsl(
uniform sampler2D u_tex0;
uniform sampler2D u_tex1;
uniform vec4 rp_user3;
uniform vec4 rp_user4;
uniform vec4 rp_user5;
uniform vec4 rp_user6;
#if defined( PROGRAM_B )
uniform vec4 rp_shadowPoint;
in vec3 v_lightVector;
#else
in float v_depth;
#endif
in vec4 v_texCoord;
in mediump vec4 v_color;
in vec2 v_alpha;
layout(location = 0) out vec4 o_red;
layout(location = 1) out vec4 o_green;
layout(location = 2) out vec4 o_blue;
vec3 VertexRgb( float mode ) {
	return mode > 1.5 ? vec3( 1.0 ) - v_color.rgb : mode > 0.5 ? v_color.rgb : vec3( 1.0 );
}
void main() {
#if defined( PROGRAM_B )
	float depth = length( v_lightVector ) * rp_shadowPoint.x;
#else
	float depth = v_depth;
#endif
	if ( depth <= 0.0 || depth >= 1.0 ) {
		discard;
	}
	// CoverageAmount
	float coverage = 1.0;
	if ( rp_user5.z > 0.5 ) {
		vec4 c = texture( u_tex1, v_texCoord.zw );
		vec3 tint = clamp( c.rgb * rp_user4.rgb * VertexRgb( rp_user5.w ), 0.0, 1.0 );
		float a = c.a * rp_user4.a * v_alpha.y;
		if ( rp_user6.z > 0.5 ) {
			float mode = rp_user6.y;
			bool pass = mode < 1.5 ? ( a > rp_user6.x ) : mode < 2.5 ? ( a >= rp_user6.x )
				: mode < 3.5 ? ( a < rp_user6.x ) : ( abs( a - 1.0 ) <= 0.5 / 255.0 );
			if ( !pass ) {
				discard;
			}
		}
		if ( rp_user5.z > 1.5 ) {
			a = max( a, dot( tint, vec3( 0.2126, 0.7152, 0.0722 ) ) * v_alpha.y );
		}
		coverage = clamp( a, 0.0, 1.0 );
	}
	// StageAbsorption: what the stage's colour does not let through
	vec3 transmission = rp_user3.rgb * VertexRgb( rp_user5.y );
	if ( rp_user5.x < 1.5 ) {
		transmission *= texture( u_tex0, v_texCoord.xy ).rgb;
	}
	vec3 absorption = clamp( ( vec3( 1.0 ) - clamp( transmission, 0.0, 1.0 ) ) * coverage * v_alpha.x, 0.0, 0.999 );
	if ( max( absorption.r, max( absorption.g, absorption.b ) ) <= rp_user6.w ) {
		discard;
	}
	vec3 tau = -log( max( vec3( 1.0 ) - absorption, vec3( 1.0e-4 ) ) );
	float depth2 = depth * depth;
	vec4 powers = vec4( 1.0, depth, depth2, depth2 * depth );
	o_red = tau.r * powers;
	o_green = tau.g * powers;
	o_blue = tau.b * powers;
}
)glsl";

// debugView (gles3_DebugTools.cpp): a copy of the view on u_tex0; tr_rendertools.cpp's RB_ShowDepthBuffer's grey, or with
// PROGRAM_A RB_ShowIntensity's ramp of the brightest channel (red, green, blue as it brightens)
static const char *const gles3DebugViewFS = R"glsl(
uniform highp sampler2D u_tex0;
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
void main() {
#if defined( PROGRAM_A )
	vec3 c = texture( u_tex0, v_texCoord ).rgb;
	float j = clamp( max( c.r, max( c.g, c.b ) ), 0.0, 1.0 );
	fragColor = vec4( j < 0.5 ? vec3( 1.0 - 2.0 * j, 2.0 * j, 0.0 ) : vec3( 0.0, 2.0 - 2.0 * j, 2.0 * j - 1.0 ), 1.0 );
#else
	fragColor = vec4( vec3( texture( u_tex0, v_texCoord ).r ), 1.0 );
#endif
}
)glsl";

// shadowOverlay: r_shadowMapDebugOverlay's tile of a shadow atlas (read raw, a sampler object without the compare), its
// depth as grey; rp_user0 the tile's rectangle (min, max)
static const char *const gles3ShadowOverlayFS = R"glsl(
uniform highp sampler2D u_tex0;
uniform vec4 rp_user0;
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
void main() {
	float depth = texture( u_tex0, mix( rp_user0.xy, rp_user0.zw, v_texCoord ) ).r;
	fragColor = vec4( vec3( depth ), 1.0 );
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
	PROGRAM_A (r_gles3GlowOnePass): both axes in one pass, rp_user0.xy one texel of the image on each axis: the
	vertical blur of the horizontal one, each of its taps the horizontal blur at that texel computed here and kept as
	the horizontal pass' RGBA8 target kept it (clamped, rounded to 8 bits): the two passes' picture, one pass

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
vec4 Blur( vec2 at, vec2 texel ) {
	vec4 color = texture( u_tex0, at );
	float a = rp_user0.w;
	int taps = int( rp_user0.z );
	for ( int k = 1; k < taps && a > 0.001; k++ ) {
		vec2 offset = texel * float( k );
		vec2 behind = at - offset;
		vec2 ahead = at + offset;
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
	return color;
}
#if defined( PROGRAM_A )
vec4 Horizontal( vec2 at ) {
	return floor( clamp( Blur( at, vec2( rp_user0.x, 0.0 ) ), 0.0, 1.0 ) * 255.0 + 0.5 ) * ( 1.0 / 255.0 );
}
void main() {
	vec4 color = Horizontal( v_texCoord );
	float a = rp_user0.w;
	int taps = int( rp_user0.z );
	for ( int k = 1; k < taps && a > 0.001; k++ ) {
		vec2 offset = vec2( 0.0, rp_user0.y * float( k ) );
		vec2 behind = v_texCoord - offset;
		vec2 ahead = v_texCoord + offset;
		if ( Inside( behind ) ) {
			vec4 s = Horizontal( behind ) * a;
			color += s * s.a;
		}
		if ( Inside( ahead ) ) {
			vec4 s = Horizontal( ahead ) * a;
			color += s * s.a;
		}
		a *= rp_user1.x;
	}
	fragColor = color;
}
#else
void main() {
	fragColor = Blur( v_texCoord, rp_user0.xy );
}
#endif
)glsl";

/*
===============================================================================

	colorMapping: the frame into the window (gles3_Targets.cpp), r_brightness
	and r_gamma as the GL module's program (draw_common.cpp) applies them:
	pow( clamp( c * brightness ), 1 / gamma ); rp_color: x brightness, y 1 /
	gamma; PROGRAM_A: both neutral; FRAMEBUFFER_FETCH: a frame drawn straight
	into the window, mapped in place at the end of its pass. The window's alpha is written 1 (an alpha
	the compositor would honour is the frame's business, not the window's).

===============================================================================
*/
static const char *const gles3ColorMappingFS = R"glsl(
uniform mediump vec4 rp_color;
in vec2 v_texCoord;
#if defined( FETCH_NONCOHERENT )
layout(location = 0, noncoherent) inout mediump vec4 fragColor;	// a frame drawn straight into the window: its pixel
#elif defined( FRAMEBUFFER_FETCH )
layout(location = 0) inout mediump vec4 fragColor;	// a frame drawn straight into the window: its pixel on the tile
#else
uniform sampler2D u_tex0;
layout(location = 0) out mediump vec4 fragColor;
#endif
void main() {
#if defined( FRAMEBUFFER_FETCH )
	mediump vec4 c = fragColor;
#else
	mediump vec4 c = texture( u_tex0, v_texCoord );
#endif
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

	postBloomExtract: the scene into the first bloom level, at an eighth of the
	view's size: the 8 x 8 block under the texel, 4 x 4 linear taps 1 and 3
	texels from its centre (each the average of a 2 x 2 quad: every pixel of
	the scene read once), then bloom_extract.fs's soft knee threshold.
	rp_user0: xy one texel of the scene image, z r_bloomThreshold, w r_bloomSoftKnee
	rp_user1: xy the centre of the last texel of the view's region (no tap past it)

===============================================================================
*/
static const char *const gles3PostBloomExtractFS = R"glsl(
uniform highp sampler2D u_tex0;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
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
	vec3 color = vec3( 0.0 );
	for ( int j = 0; j < 4; j++ ) {
		for ( int i = 0; i < 4; i++ ) {
			vec2 uv = v_texCoord + vec2( float( 2 * i - 3 ), float( 2 * j - 3 ) ) * rp_user0.xy;
			color += texture( u_tex0, min( uv, rp_user1.xy ) ).rgb;
		}
	}
	color = max( color * ( 1.0 / 16.0 ), vec3( 0.0 ) );
	fragColor = vec4( color * BrightContribution( color ), 1.0 );
}
)glsl";

/*
	postDownsample: bloom_downsample.fs, one level into the next (half its size)
	rp_user0: xy one texel of the source, z 1 for even source dimensions
*/
static const char *const gles3PostDownsampleFS = R"glsl(
uniform highp sampler2D u_tex0;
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
	postBlur: the bloom's upsample (dual filtering, Bandwidth-Efficient Rendering, Bjørge 2015): the level below, already
	carrying every level under it, read with a 3 x 3 tent of bilinear taps a radius apart and scaled, plus this level
	weighted. It replaces bloom_blur.fs' two 7 tap Gaussian passes a level.
	u_tex0 the level below, u_tex1 this level
	rp_user0: xy one texel of the level below, z the radius (r_bloomRadius), w the level below's scale
	rp_user1: x this level's weight
*/
static const char *const gles3PostBlurFS = R"glsl(
uniform highp sampler2D u_tex0;
uniform highp sampler2D u_tex1;
uniform vec4 rp_user0;
uniform vec4 rp_user1;
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
void main() {
	vec2 o = rp_user0.xy * clamp( rp_user0.z, 0.5, 3.0 );
	vec3 below = texture( u_tex0, v_texCoord ).rgb * 4.0;
	below += texture( u_tex0, v_texCoord + vec2( o.x, 0.0 ) ).rgb * 2.0;
	below += texture( u_tex0, v_texCoord - vec2( o.x, 0.0 ) ).rgb * 2.0;
	below += texture( u_tex0, v_texCoord + vec2( 0.0, o.y ) ).rgb * 2.0;
	below += texture( u_tex0, v_texCoord - vec2( 0.0, o.y ) ).rgb * 2.0;
	below += texture( u_tex0, v_texCoord + o ).rgb;
	below += texture( u_tex0, v_texCoord - o ).rgb;
	below += texture( u_tex0, v_texCoord + vec2( o.x, -o.y ) ).rgb;
	below += texture( u_tex0, v_texCoord + vec2( -o.x, o.y ) ).rgb;
	vec3 color = below * ( rp_user0.w / 16.0 ) + texture( u_tex1, v_texCoord ).rgb * rp_user1.x;
	fragColor = vec4( max( color, vec3( 0.0 ) ), 1.0 );
}
)glsl";

/*
	postComposite: bloom.fs over the view: the scene plus the weighted bloom
	levels, then r_hdrToneMap's shoulder and the colour adjustments (the
	perceptual scene path: no PBR linear scene here), or r_hdrDebugView.
	u_tex0 the scene (_currentRender; FRAMEBUFFER_FETCH: none, the scene's pixel read on the tile as fragColor),
	u_tex1 the bloom (every level, weighted, upsampled into the first: postBlur)
	PROGRAM_A: u_tex2 the auto exposure (log2 exposure encoded into the 1x1 R8 target by postLuminance, decoded once at
	vertex: nothing of it comes back to the CPU), the exposure rp_user1.w times it
	rp_user0: x the bloom's weight
	rp_user1: y the bloom's intensity (0: none), z tone mapping, w the exposure (r_hdrExposure)
	rp_user2: x white point, y lift, z post gamma, w gain
	rp_user3: x vibrance, y saturation, z contrast, w highlight desaturation
	rp_user4: x gamut compression, y the debug view, zw the scene texture coordinates' scale (the bloom's are 0..1)
*/
static const char *const gles3PostCompositeVS = R"glsl(
uniform vec4 rp_texMatrixS;		// xy scale, zw offset of the texture coordinates
out vec2 v_texCoord;
#if defined( PROGRAM_A )
uniform highp sampler2D u_tex2;
flat out highp float v_autoExposure;
float DecodeAutoExposure( float encoded ) { return exp2( encoded * 12.0 - 7.0 ); }
#endif
void main() {
	vec2 p = vec2( float( ( gl_VertexID << 1 ) & 2 ), float( gl_VertexID & 2 ) );
	gl_Position = vec4( p * 2.0 - 1.0, 0.0, 1.0 );
	v_texCoord = p * rp_texMatrixS.xy + rp_texMatrixS.zw;
#if defined( PROGRAM_A )
	v_autoExposure = DecodeAutoExposure( texelFetch( u_tex2, ivec2( 0 ), 0 ).r );
#endif
}
)glsl";

static const char *const gles3PostCompositeFS = R"glsl(
#if !defined( FRAMEBUFFER_FETCH )
uniform highp sampler2D u_tex0;
#endif
uniform highp sampler2D u_tex1;
// the colour math in mediump (the fragment's halves on a phone's GPU: twice the ALU rate, half the registers): the
// scene RGBA8, the bloom a few times that, the result 8 bits; rp_user4.zw and the coordinates stay highp
uniform mediump vec4 rp_user0;
uniform mediump vec4 rp_user1;
uniform mediump vec4 rp_user2;
uniform mediump vec4 rp_user3;
uniform highp vec4 rp_user4;
in vec2 v_texCoord;
#if defined( PROGRAM_A )
flat in highp float v_autoExposure;
#endif
#if defined( FETCH_NONCOHERENT )
layout(location = 0, noncoherent) inout vec4 fragColor;	// the scene's pixel on the tile, then the result
#elif defined( FRAMEBUFFER_FETCH )
layout(location = 0) inout vec4 fragColor;	// the scene's pixel on the tile, then the result
#else
layout(location = 0) out vec4 fragColor;
#endif
mediump vec3 SampleBloom( highp vec2 uv ) {
	return max( texture( u_tex1, uv ).rgb, vec3( 0.0 ) ) * rp_user0.x;
}
mediump vec3 HighlightCompress( mediump vec3 color ) {
	mediump float luma = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	mediump float peak = max( max( color.r, color.g ), color.b );
	mediump float highlight = smoothstep( 0.98, 1.0, peak );
	color = mix( color, vec3( luma ), clamp( highlight * rp_user3.w, 0.0, 1.0 ) );
	peak = max( max( color.r, color.g ), color.b );
	if ( peak > 1.0 && rp_user4.x > 0.0 ) {
		mediump float compressedPeak = 1.0 + ( peak - 1.0 ) / ( 1.0 + rp_user4.x * ( peak - 1.0 ) );
		color *= compressedPeak / peak;
	}
	return color;
}
mediump vec3 ToneMapHDR( mediump vec3 color ) {
	color = max( color, vec3( 0.0 ) );
#if defined( PROGRAM_A )
	mediump float safeExposure = max( rp_user1.w * v_autoExposure, 0.001 );
#else
	mediump float safeExposure = max( rp_user1.w, 0.001 );
#endif
	mediump vec3 exposedColor = color * safeExposure;
	mediump float safeWhitePoint = max( rp_user2.x, 1.0 );
	const mediump float shoulderStart = 0.5;
	mediump float exposedWhitePoint = max( safeWhitePoint * safeExposure, 1.0 );
	mediump float shoulderRange = exposedWhitePoint - shoulderStart;
	mediump float curvature = 1.0 / ( 1.0 - shoulderStart ) - 1.0 / shoulderRange;
	mediump vec3 shoulderT = max( exposedColor - vec3( shoulderStart ), vec3( 0.0 ) );
	mediump vec3 shoulderColor = vec3( shoulderStart ) + shoulderT / ( vec3( 1.0 ) + curvature * shoulderT );
	mediump vec3 mappedColor = mix( exposedColor, shoulderColor, step( vec3( shoulderStart ), exposedColor ) );
	return clamp( HighlightCompress( mappedColor ), 0.0, 1.0 );
}
mediump vec3 ApplyColorAdjustments( mediump vec3 color ) {
	color = max( color + vec3( rp_user2.y ), vec3( 0.0 ) );
	if ( abs( rp_user2.z - 1.0 ) > 1.0e-4 ) {
		color = pow( color, vec3( 1.0 / max( rp_user2.z, 0.001 ) ) );
	}
	color *= rp_user2.w;
	mediump float luma = dot( color, vec3( 0.2126, 0.7152, 0.0722 ) );
	mediump float maxChannel = max( max( color.r, color.g ), color.b );
	mediump float minChannel = min( min( color.r, color.g ), color.b );
	mediump float vibranceMix = clamp( 1.0 + rp_user3.x * ( 1.0 - ( maxChannel - minChannel ) ), 0.0, 2.0 );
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
#if defined( FRAMEBUFFER_FETCH )
	mediump vec4 sceneSample = fragColor;
#else
	mediump vec4 sceneSample = texture( u_tex0, v_texCoord );
#endif
	mediump vec3 sceneColor = max( sceneSample.rgb, vec3( 0.0 ) );
	mediump vec3 color = sceneColor;
	if ( rp_user1.y > 0.0001 ) {
		color += SampleBloom( v_texCoord / rp_user4.zw ) * rp_user1.y;
	}
	if ( rp_user4.y > 0.5 ) {
		mediump float scenePeak = max( max( sceneColor.r, sceneColor.g ), sceneColor.b );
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
	postLuminance: hdr_luminance.fs, the auto exposure's pyramid, a quarter of the source a side each level: four
	bilinear taps one texel of the source from the centre (each the average of a 2 x 2 quad, the four of them the
	4 x 4 block), log luminance mapped from [-10, 0] to [0, 1] on the first level (PROGRAM_A), their average on the others; into R8.
	r_gles3ExposurePasses: n x n quads (a 2n x 2n block) in one fragment, and the last level every texel of the source
	rp_user0: xy one texel of the source (the last level: its size), z the taps' distance in its texels, w the quads
	a side (0 or 2: the four taps; -1: every texel of the source, at most 16 x 16, one by one)
	PROGRAM_B, the last level (one texel, R8): the GL module's adaptation, with log2(exposure) mapped from [-7, 5] to [0, 1]
	on the GPU, the exposure eased from the one before it (u_tex1, r) into r
	rp_user1: x key value, y min exposure, z max exposure, w the ease towards a higher exposure this frame
	rp_user2: x the ease towards a lower one, y 1: the target exposure as it is (the first frame, a pause past a second)
*/
static const char *const gles3PostLuminanceFS = R"glsl(
uniform highp sampler2D u_tex0;
uniform vec4 rp_user0;
#if defined( PROGRAM_B )
uniform highp sampler2D u_tex1;
uniform vec4 rp_user1;
uniform vec4 rp_user2;
#endif
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
// R8 encodings preserve the scalar ranges that a normalized attachment cannot store directly.
const float kLogLuminanceMin = -10.0;
const float kLogLuminanceRange = 10.0;
const float kExposureLog2Min = -7.0;
const float kExposureLog2Range = 12.0;
float EncodeLogLuminance( float value ) {
	return clamp( ( value - kLogLuminanceMin ) / kLogLuminanceRange, 0.0, 1.0 );
}
float DecodeLogLuminance( float encoded ) {
	return encoded * kLogLuminanceRange + kLogLuminanceMin;
}
float EncodeExposure( float exposure ) {
	return clamp( ( log2( max( exposure, exp2( kExposureLog2Min ) ) ) - kExposureLog2Min ) / kExposureLog2Range, 0.0, 1.0 );
}
float DecodeExposure( float encoded ) {
	return exp2( encoded * kExposureLog2Range + kExposureLog2Min );
}
float SampleValue( vec2 uv ) {
	vec3 sampleColor = texture( u_tex0, uv ).rgb;
#if defined( PROGRAM_A )
	sampleColor = max( sampleColor, vec3( 0.0 ) );
	return EncodeLogLuminance( log( max( dot( sampleColor, vec3( 0.2126, 0.7152, 0.0722 ) ), 0.0001 ) ) );
#else
	return sampleColor.r;
#endif
}
void main() {
	float value = 0.0;
	if ( rp_user0.w < -0.5 ) {
		ivec2 size = ivec2( rp_user0.xy + 0.5 );
		for ( int y = 0; y < size.y && y < 16; y++ ) {
			for ( int x = 0; x < size.x && x < 16; x++ ) {
				value += texelFetch( u_tex0, ivec2( x, y ), 0 ).r;
			}
		}
		value /= float( max( 1, min( size.x, 16 ) * min( size.y, 16 ) ) );
	} else if ( rp_user0.w > 2.5 ) {
		int n = int( rp_user0.w + 0.5 );
		vec2 texel = rp_user0.xy * rp_user0.z;
		for ( int j = 0; j < n; j++ ) {
			for ( int i = 0; i < n; i++ ) {
				value += SampleValue( v_texCoord + vec2( float( 2 * i - ( n - 1 ) ), float( 2 * j - ( n - 1 ) ) ) * texel );
			}
		}
		value /= float( n * n );
	} else {
		vec2 halfTexel = rp_user0.xy * rp_user0.z;
		value = SampleValue( v_texCoord + vec2( -halfTexel.x, -halfTexel.y ) );
		value += SampleValue( v_texCoord + vec2( halfTexel.x, -halfTexel.y ) );
		value += SampleValue( v_texCoord + vec2( -halfTexel.x, halfTexel.y ) );
		value += SampleValue( v_texCoord + vec2( halfTexel.x, halfTexel.y ) );
		value *= 0.25;
	}
#if defined( PROGRAM_B )
	if ( isnan( value ) ) {
		value = EncodeLogLuminance( 0.0 );
	}
	float logAverageLuminance = DecodeLogLuminance( value );
	float averageLuminance = max( exp( clamp( logAverageLuminance, -16.0, 16.0 ) ), 0.0001 );
	float targetExposure = clamp( rp_user1.x / averageLuminance, rp_user1.y, rp_user1.z );
	float previousEncoded = texelFetch( u_tex1, ivec2( 0 ), 0 ).r;
	float previousExposure = DecodeExposure( previousEncoded );
	float ease = targetExposure > previousExposure ? rp_user1.w : rp_user2.x;
	bool restart = rp_user2.y > 0.5 || isnan( previousExposure ) || isinf( previousExposure ) || previousEncoded <= 0.0;
	// Preserve the linear exposure adaptation; enforce the relative delta of one R8 log2 code value so it cannot stick.
	float delta = targetExposure - previousExposure;
	float stepSize = delta * ease;
	float minStep = previousExposure * ( kExposureLog2Range * 0.69314718056 / 255.0 );
	if ( ease > 0.0 && abs( stepSize ) < minStep ) {
		stepSize = sign( delta ) * min( abs( delta ), minStep );
	}
	float adapted = restart ? targetExposure : previousExposure + stepSize;
	fragColor = vec4( EncodeExposure( adapted ), 0.0, 0.0, 1.0 );
#else
	fragColor = vec4( value, value, value, 1.0 );
#endif
}
)glsl";

/*
===============================================================================

	postSSAO: the GL module's ssao.fs (r_ssao, r_ssaoMethod 0 SSAO, 1 HBAO, 2 GTAO, 3 the reference), its modes the
	tile renderer draws (gles3_Post.cpp): 3 the occlusion target (R8, a quarter of the view's size a side, half with
	r_ssaoResolution's full, from the world depth of that size) and 5 one axis of its separable filter (weighed by that
	depth), both before the view's pass;
	PROGRAM_A, mode 4, the resolve, one bilinear fetch multiplied into the view on its tiles (or the debug view). The scene is never read: the resolve writes the factor under a DST_COLOR, ZERO blend
	and discards where it is 1.

===============================================================================
*/
static const char *const gles3PostSSAOFS = R"glsl(
// highp: the prelude's samplers are lowp, a half float depth would put every pixel on a few planes
uniform highp sampler2D u_tex1;	// DepthBuffer: the world's depth at the occlusion target's size (gles3_Post.cpp)
uniform highp sampler2D u_tex4;	// AOField: the occlusion target, R8
uniform vec4 rp_user0;			// projectionInfo
uniform vec4 rp_user1;			// xy depthProjection, z projectionScale, w the mode (3 occlusion, 5 filter)
uniform vec4 rp_user2;			// xy invTexSize (one texel of the depth images), zw blurAxis
uniform vec4 rp_user3;			// halfInfo: xy the occlusion target's size, zw the view's
uniform vec4 rp_user4;			// x ssaoRadius, y ssaoBias, z ssaoIntensity, w ssaoPower
uniform vec4 rp_user5;			// x ssaoMaxDistance, y ssaoSampleCount, z ssaoDebugView, w 1 to multiply
uniform vec4 rp_user6;			// aoInfo: x the method, y the pattern turn, z the multi-bounce albedo, w depthStep
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
#define projectionInfo rp_user0
#define depthProjection rp_user1.xy
#define projectionScale rp_user1.z
#define ssaoMode rp_user1.w
#define invTexSize rp_user2.xy
#define blurAxis rp_user2.zw
#define halfInfo rp_user3
#define ssaoRadius rp_user4.x
#define ssaoBias rp_user4.y
#define ssaoIntensity rp_user4.z
#define ssaoPower rp_user4.w
#define ssaoMaxDistance rp_user5.x
#define ssaoSampleCount rp_user5.y
#define ssaoDebugView rp_user5.z
#define ssaoMultiply rp_user5.w
#define aoInfo rp_user6
// view pixels per texel of the depth (4 for the quarter size depth of the occlusion target, 2 with r_ssaoResolution's full)
#define depthStep max( aoInfo.w, 1.0 )
const float kGoldenAngle = 2.39996323;
const float kTwoPi = 6.28318531;
const int kMaxSamples = 32;

float SampleDepth( vec2 uv ) {
	return texture( u_tex1, uv ).x;
}

float ViewSpaceZFromDepth( float depth ) {
	float ndcDepth = depth * 2.0 - 1.0;
	float denom = ndcDepth + depthProjection.x;
	if ( abs( denom ) < 0.00001 ) {
		denom = ( denom < 0.0 ) ? -0.00001 : 0.00001;
	}
	return ( -depthProjection.y ) / denom;
}

vec3 ReconstructViewPosition( vec2 uv, float depth ) {
	float viewZ = ViewSpaceZFromDepth( depth );
	vec2 ndc = uv * 2.0 - 1.0;

	return vec3(
		-viewZ * ( ndc.x + projectionInfo.z ) * projectionInfo.x,
		-viewZ * ( ndc.y + projectionInfo.w ) * projectionInfo.y,
		viewZ );
}

vec3 PickBestDerivative( vec3 centerPos, vec3 negativePos, vec3 positivePos ) {
	vec3 negativeDelta = centerPos - negativePos;
	vec3 positiveDelta = positivePos - centerPos;
	return ( abs( negativeDelta.z ) < abs( positiveDelta.z ) ) ? negativeDelta : positiveDelta;
}

// The surface normal, and in slope the change of view depth across one view
// pixel to the right and one up, from the same differences.
vec3 ReconstructNormal( vec2 uv, vec3 centerPos, out vec2 slope ) {
	// the neighbours one texel of the depth away (invTexSize is one view pixel)
	vec2 offsetX = vec2( invTexSize.x * depthStep, 0.0 );
	vec2 offsetY = vec2( 0.0, invTexSize.y * depthStep );

	vec3 leftPos = ReconstructViewPosition( uv - offsetX, SampleDepth( uv - offsetX ) );
	vec3 rightPos = ReconstructViewPosition( uv + offsetX, SampleDepth( uv + offsetX ) );
	vec3 downPos = ReconstructViewPosition( uv - offsetY, SampleDepth( uv - offsetY ) );
	vec3 upPos = ReconstructViewPosition( uv + offsetY, SampleDepth( uv + offsetY ) );

	vec3 tangent = PickBestDerivative( centerPos, leftPos, rightPos );
	vec3 bitangent = PickBestDerivative( centerPos, downPos, upPos );
	// two parallel differences (the depth's precision far away) have no cross product: the surface faces the viewer then
	vec3 rawNormal = cross( tangent, bitangent );
	float rawLength = dot( rawNormal, rawNormal );
	vec3 normal = rawLength > 1.0e-12 ? rawNormal * inversesqrt( rawLength ) : vec3( 0.0, 0.0, 1.0 );
	slope = vec2( -tangent.z, -bitangent.z ) / depthStep;

	if ( dot( normal, centerPos ) > 0.0 ) {
		normal = -normal;
	}

	return normal;
}

// The ordered-dither index (0..15) of a texel. Neighbours differ as much as
// possible and every 4x4 window holds each index once, so the separable tent
// of the filter (FilterMain) weighs all sixteen sample patterns equally and
// the pattern cancels instead of showing as dither.
float Bayer2( vec2 cell ) {
	return 2.0 * abs( cell.x - cell.y ) + cell.y;
}

float PatternIndex( vec2 texel ) {
	return 4.0 * Bayer2( mod( texel, 2.0 ) ) + Bayer2( mod( floor( texel * 0.5 ), 2.0 ) );
}

// ---- r_ssaoMethod 1 to 3 (REN-10): 1 HBAO, 2 GTAO, 3 the brute-force
// reference. aoInfo.x selects the kernel, aoInfo.y turns the sample patterns
// by a fraction of one pattern per frame under temporal AA (HBAO and GTAO),
// aoInfo.z is the grey albedo classic surfaces bounce light with (GTAO; 0 off).

const float kPi = 3.14159265;
const float kHalfPi = 1.57079633;

float FastAcos( float x ) {
	float ax = min( abs( x ), 1.0 );
	float r = ( -0.156583 * ax + kHalfPi ) * sqrt( 1.0 - ax );
	return x >= 0.0 ? r : kPi - r;
}

// The cosine-weighted visible arc of one side of a slice, from the view
// direction out to horizon angle h, with the normal at angle n in the slice
// (Jimenez et al. 2016, "Practical Real-Time Strategies for Accurate Indirect
// Occlusion").
float IntegrateArc( float h, float n, float cosN, float sinN ) {
	return 0.25 * ( -cos( 2.0 * h - n ) + cosN + 2.0 * h * sinN );
}

vec2 ProjectViewPosition( vec3 position ) {
	vec2 ndc = vec2( position.x / ( -position.z * projectionInfo.x ) - projectionInfo.z,
		position.y / ( -position.z * projectionInfo.y ) - projectionInfo.w );
	return ndc * 0.5 + 0.5;
}

// Horizon-based ambient occlusion (Bavoil, Sainz and Dimitrov 2008,
// "Image-Space Horizon-Based Ambient Occlusion"): per screen direction, march
// outward and, each time a sample rises above the highest horizon so far
// (its elevation measured above the pixel's tangent plane), add the rise in
// the horizon's sine, attenuated by 1 - (distance / radius)^2. The result is
// one minus the mean over directions. Directions are weighted evenly, not by
// cosine, so a raised horizon darkens more than GTAO's (sin h against
// sin^2 h for a horizon at elevation h all round), while the angle bias and
// the attenuation discount near and far occluders; r_ssaoIntensity and
// r_ssaoPower set the strength, as for SSAO. r_ssaoSamples is the depth budget: four directions of up to
// eight steps below 24 samples (Quality's 12 is four of three), eight at 24
// and above (Ultra's 32 is eight of four). The sixteen patterns turn the
// directions by a sixteenth of the angle between them and offset the steps,
// so the filter averages 64 (Quality) or 128 (Ultra) directions. The tangent
// plane is biased up by a sine of 0.1 so a surface never occludes itself.
const float kHBAOAngleBias = 0.1;

float HorizonBasedOcclusion( vec2 uv, vec3 centerPos, vec3 normal, float radiusPixels, float patternIndex ) {
	float directionCount = ssaoSampleCount >= 24.0 ? 8.0 : 4.0;
	float stepCount = clamp( floor( ssaoSampleCount / directionCount ), 2.0, 8.0 );
	float stepOffset = fract( ( mod( patternIndex * 7.0, 16.0 ) + 0.5 ) / 16.0 + aoInfo.y * 0.618034 );
	float radiusSq = ssaoRadius * ssaoRadius;
	float occlusion = 0.0;
	for ( int d = 0; d < 8; ++d ) {
		if ( float( d ) >= directionCount ) {
			break;
		}
		float phi = ( float( d ) + ( patternIndex + 0.5 + aoInfo.y ) / 16.0 ) / directionCount * kTwoPi;
		vec2 direction = vec2( cos( phi ), sin( phi ) );
		float horizon = kHBAOAngleBias;
		float directional = 0.0;
		for ( int i = 0; i < 8; ++i ) {
			if ( float( i ) >= stepCount ) {
				break;
			}
			// Even spacing out to the radius; whole-pixel offsets keep each
			// reconstructed position on the texel its depth came from.
			float t = ( float( i ) + stepOffset ) / stepCount;
			vec2 sampleUv = uv + floor( direction * ( t * radiusPixels + 1.0 ) + 0.5 ) * invTexSize;
			if ( sampleUv.x < 0.0 || sampleUv.y < 0.0 || sampleUv.x > 1.0 || sampleUv.y > 1.0 ) {
				break;
			}
			float sampleDepth = SampleDepth( sampleUv );
			if ( sampleDepth >= 0.99999 ) {
				continue;
			}
			vec3 delta = ReconstructViewPosition( sampleUv, sampleDepth ) - centerPos;
			float distanceSq = dot( delta, delta );
			if ( distanceSq > radiusSq || distanceSq < 0.0001 ) {
				continue;
			}
			float elevation = dot( normal, delta ) * inversesqrt( distanceSq );
			if ( elevation > horizon ) {
				directional += ( elevation - horizon ) * ( 1.0 - distanceSq / radiusSq );
				horizon = elevation;
			}
		}
		occlusion += directional;
	}
	// Like SSAO, and unlike GTAO, HBAO is an estimate rather than a
	// visibility: r_ssaoIntensity and r_ssaoPower set its strength.
	float ao = clamp( 1.0 - occlusion / directionCount * ssaoIntensity, 0.0, 1.0 );
	return pow( ao, max( ssaoPower, 0.001 ) );
}

// Ground-truth ambient occlusion: per slice through the view direction, the
// highest horizon on each side out to the radius, then the cosine-weighted
// visibility between the two horizons, integrated analytically. r_ssaoSamples
// is the depth budget: one slice of up to eight steps a side below 24 samples,
// two slices at 24 and above. The sixteen patterns turn the slices by a
// sixteenth of a half turn and offset the steps, so the filter averages
// sixteen slice directions. Slices turn evenly about the view direction in view
// space and are walked along their own line on the screen: even turns of the
// screen direction are uneven about an off-centre pixel's view direction and
// would darken open surfaces toward the screen's edges. Horizons fade to the surface's own over the last
// fifth of the radius, so the result follows the radius as the brute-force
// reference does.
float GroundTruthOcclusion( vec2 uv, vec3 centerPos, vec3 normal, float radiusPixels, float patternIndex ) {
	vec3 viewDir = normalize( -centerPos );
	vec3 sliceX = normalize( vec3( viewDir.z, 0.0, -viewDir.x ) );
	vec3 sliceY = cross( viewDir, sliceX );
	float sliceCount = ssaoSampleCount >= 24.0 ? 2.0 : 1.0;
	float stepCount = clamp( floor( ssaoSampleCount / ( 2.0 * sliceCount ) ), 2.0, 8.0 );
	float stepOffset = fract( ( mod( patternIndex * 7.0, 16.0 ) + 0.5 ) / 16.0 + aoInfo.y * 0.618034 );
	float falloff = 1.0 / ( ssaoRadius * 0.2 );
	float visibility = 0.0;
	for ( int slice = 0; slice < 2; ++slice ) {
		if ( float( slice ) >= sliceCount ) {
			break;
		}
		float phi = ( ( patternIndex + 0.5 + aoInfo.y ) / 16.0 + float( slice ) ) / sliceCount * kPi;
		vec3 ortho = cos( phi ) * sliceX + sin( phi ) * sliceY;
		vec2 direction = normalize( ( ProjectViewPosition( centerPos + ortho * ( 0.01 * -centerPos.z ) ) - uv ) / invTexSize );
		vec3 axis = cross( ortho, viewDir );
		vec3 projected = normal - axis * dot( normal, axis );
		float projectedLength = length( projected );
		float cosN = clamp( dot( projected, viewDir ) / max( projectedLength, 0.00001 ), -1.0, 1.0 );
		float n = ( dot( projected, ortho ) >= 0.0 ? 1.0 : -1.0 ) * FastAcos( cosN );
		float lowPositive = cos( n + kHalfPi );
		float lowNegative = cos( n - kHalfPi );
		float horizonPositive = lowPositive;
		float horizonNegative = lowNegative;
		for ( int i = 0; i < 8; ++i ) {
			if ( float( i ) >= stepCount ) {
				break;
			}
			float t = ( float( i ) + stepOffset ) / stepCount;
			// Quadratic spacing: dense near the pixel, where occluders matter most;
			// the first step clears the pixel itself. Whole-pixel offsets keep each
			// reconstructed position on the texel its depth came from.
			vec2 offset = floor( direction * ( t * t * radiusPixels + 1.0 ) + 0.5 ) * invTexSize;
			for ( int side = 0; side < 2; ++side ) {
				vec2 sampleUv = side == 0 ? uv + offset : uv - offset;
				// Off the view there is nothing to see; a clamped edge texel would
				// stand in as a false wall along the screen's border.
				if ( sampleUv.x < 0.0 || sampleUv.y < 0.0 || sampleUv.x > 1.0 || sampleUv.y > 1.0 ) {
					continue;
				}
				float sampleDepth = SampleDepth( sampleUv );
				if ( sampleDepth >= 0.99999 ) {
					continue;
				}
				vec3 delta = ReconstructViewPosition( sampleUv, sampleDepth ) - centerPos;
				float distanceToSample = length( delta );
				float cosH = dot( delta, viewDir ) / max( distanceToSample, 0.0001 );
				float weight = clamp( ( ssaoRadius - distanceToSample ) * falloff, 0.0, 1.0 );
				if ( side == 0 ) {
					horizonPositive = max( horizonPositive, mix( lowPositive, cosH, weight ) );
				} else {
					horizonNegative = max( horizonNegative, mix( lowNegative, cosH, weight ) );
				}
			}
		}
		float h1 = n + clamp( FastAcos( horizonPositive ) - n, -kHalfPi, kHalfPi );
		float h0 = n + clamp( -FastAcos( horizonNegative ) - n, -kHalfPi, kHalfPi );
		float cn = cos( n );
		float sn = sin( n );
		visibility += projectedLength * ( IntegrateArc( h0, n, cn, sn ) + IntegrateArc( h1, n, cn, sn ) );
	}
	// One slice of an open surface the view meets at an angle can exceed 1;
	// only the average over slice directions is 1. Keep it for the filter to
	// average and clamp the resolved value (PixelOcclusion), or the clamp would
	// darken every tilted surface.
	return clamp( visibility / sliceCount, 0.0, 2.0 );
}

// The brute-force reference (developer comparison only, many times GTAO's
// cost): 256 cosine-weighted rays per pixel marched in 24 steps out to the
// radius through the depth buffer. A ray is occluded where it passes behind a
// visible surface within the radius of the pixel, every such surface taken as
// solid behind it. That is the scene GTAO's horizons describe, sampled directly
// instead of through horizons; a surface farther away, such as a cable well in
// front of a wall, occludes neither.
float ReferenceOcclusion( vec3 centerPos, vec3 normal, float patternIndex ) {
	vec3 helper = abs( normal.z ) < 0.999 ? vec3( 0.0, 0.0, 1.0 ) : vec3( 1.0, 0.0, 0.0 );
	vec3 tangent = normalize( cross( normal, helper ) );
	vec3 bitangent = cross( normal, tangent );
	float rotation = ( patternIndex + 0.5 ) / 16.0;
	float visible = 0.0;
	for ( int ray = 0; ray < 256; ++ray ) {
		float u = ( float( ray ) + 0.5 ) / 256.0;
		float phi = fract( float( ray ) * 0.618033989 + rotation ) * 2.0 * kPi;
		float r = sqrt( u );
		vec3 direction = tangent * ( r * cos( phi ) ) + bitangent * ( r * sin( phi ) ) + normal * sqrt( max( 0.0, 1.0 - u ) );
		float hit = 0.0;
		for ( int i = 0; i < 24; ++i ) {
			vec3 position = centerPos + direction * ( ssaoRadius * ( float( i ) + 0.5 ) / 24.0 );
			vec2 sampleUv = ProjectViewPosition( position );
			if ( sampleUv.x < 0.0 || sampleUv.y < 0.0 || sampleUv.x > 1.0 || sampleUv.y > 1.0 ) {
				break;
			}
			float sampleDepth = SampleDepth( sampleUv );
			if ( sampleDepth >= 0.99999 ) {
				continue;
			}
			float surfaceDepth = -ViewSpaceZFromDepth( sampleDepth );
			if ( -position.z > surfaceDepth * 1.002 + 0.05
					&& length( ReconstructViewPosition( sampleUv, sampleDepth ) - centerPos ) < ssaoRadius ) {
				hit = 1.0;
				break;
			}
		}
		visible += 1.0 - hit;
	}
	return visible / 256.0;
}

// Classic surfaces bounce the light their occluders trap: GTAO's multi-bounce
// fit (PBRMath.h PBRMultiBounceAO) with one grey albedo. Native PBR applies it
// per channel with its own albedo, and specular occlusion, to the field.
float ClassicOcclusionFactor( float ao ) {
	if ( aoInfo.z <= 0.0 ) {
		return ao;
	}
	float v = clamp( ao, 0.0, 1.0 );
	float x = aoInfo.z;
	float bounced = ( ( v * ( 2.0404 * x - 0.3324 ) + ( 0.6417 - 4.7951 * x ) ) * v + ( 2.7552 * x + 0.6903 ) ) * v;
	return clamp( bounced, v, 1.0 );
}

// r: AO, gb: the view depth's slope (zero where the distance fade leaves no
// AO). The pattern index rotates the golden-angle spiral by one sixteenth of a
// turn per index and moves its radii by a permuted sixteenth, so the sixteen
// patterns a resolve averages cover the disk evenly. The normal is
// reconstructed only once the distance fade has kept the pixel.
vec3 ComputeAmbientOcclusion( vec2 uv, vec3 centerPos, float patternIndex ) {
	float viewDepth = -centerPos.z;
	float fade = 1.0 - smoothstep( ssaoMaxDistance * 0.5, ssaoMaxDistance, viewDepth );
	if ( fade <= 0.0 ) {
		return vec3( 1.0, 0.0, 0.0 );
	}
	vec2 slope;
	vec3 centerNormal = ReconstructNormal( uv, centerPos, slope );

	float radiusPixels = clamp( ssaoRadius * projectionScale / max( viewDepth, 1.0 ), 2.0, 96.0 );

	if ( aoInfo.x > 0.5 ) {
		float visibility = aoInfo.x > 2.5 ? ReferenceOcclusion( centerPos, centerNormal, patternIndex )
			: aoInfo.x > 1.5 ? GroundTruthOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex )
			: HorizonBasedOcclusion( uv, centerPos, centerNormal, radiusPixels, patternIndex );
		return vec3( mix( 1.0, visibility, fade ), slope );
	}
	float rotation = ( patternIndex + 0.5 ) * ( kTwoPi / 16.0 );
	const float kCosGolden = -0.73736888;
	const float kSinGolden =  0.67549029;
	vec2 dir = vec2( cos( rotation ), sin( rotation ) );
	float radialOffset = ( mod( patternIndex * 7.0, 16.0 ) + 0.5 ) / 16.0;
	float invSampleCount = 1.0 / max( ssaoSampleCount, 1.0 );
	float radiusSq = ssaoRadius * ssaoRadius;
	vec2 uvScale = radiusPixels * invTexSize;
	float accumulatedOcclusion = 0.0;
	float accumulatedWeight = 0.0;

	for ( int i = 0; i < kMaxSamples; ++i ) {
		if ( float( i ) >= ssaoSampleCount ) {
			break;
		}

		float spiralRadius = sqrt( ( float( i ) + radialOffset ) * invSampleCount );
		vec2 sampleUv = uv + dir * ( spiralRadius * uvScale );
		dir = vec2( dir.x * kCosGolden - dir.y * kSinGolden,
			dir.x * kSinGolden + dir.y * kCosGolden );
		float sampleDepth = SampleDepth( sampleUv );

		if ( sampleDepth >= 0.99999 ) {
			continue;
		}

		float sampleZ = ViewSpaceZFromDepth( sampleDepth );
		float absDz = abs( sampleZ - centerPos.z );
		if ( absDz > ssaoRadius ) {
			continue;
		}

		vec2 sampleNdc = sampleUv * 2.0 - 1.0;
		vec3 samplePos = vec3(
			-sampleZ * ( sampleNdc.x + projectionInfo.z ) * projectionInfo.x,
			-sampleZ * ( sampleNdc.y + projectionInfo.w ) * projectionInfo.y,
			sampleZ );
		vec3 toSample = samplePos - centerPos;
		float distanceSq = dot( toSample, toSample );

		if ( distanceSq <= 0.0001 || distanceSq > radiusSq ) {
			continue;
		}

		float invDist = inversesqrt( distanceSq );
		float distanceToSample = distanceSq * invDist;
		float horizon = dot( centerNormal, toSample ) - ssaoBias;
		float angularWeight = clamp( horizon * invDist, 0.0, 1.0 );
		float rangeWeight = 1.0 - smoothstep( ssaoRadius * 0.35, ssaoRadius, distanceToSample );
		float depthWeight = 1.0 - smoothstep( ssaoRadius * 0.5, ssaoRadius * 1.5, absDz );
		float sampleWeight = rangeWeight * depthWeight;

		accumulatedOcclusion += angularWeight * sampleWeight;
		accumulatedWeight += sampleWeight;
	}

	float obscurance = ( accumulatedWeight > 0.0 ) ? ( accumulatedOcclusion / accumulatedWeight ) : 0.0;
	float ao = 1.0 - obscurance * ssaoIntensity;
	ao = clamp( pow( clamp( ao, 0.0, 1.0 ), max( ssaoPower, 0.001 ) ), 0.0, 1.0 );
	return vec3( mix( 1.0, ao, fade ), slope );
}

// View pixels per occlusion texel a side: 1, 2 or 4 (gles3_Post.cpp: the view's
// size divided, rounded up).
float OcclusionScale() {
	return floor( halfInfo.z / halfInfo.x + 0.5 );
}

// The view pixel whose AO an occlusion texel holds: the one at the middle of
// the scale x scale block it covers, where the resolve's bilinear fetch finds
// the texel's centre (the block's corner put the AO 1.5 pixels off at a quarter).
vec2 OcclusionPixel( vec2 texel, float scale ) {
	return min( texel * scale + floor( scale * 0.5 ), halfInfo.zw - 1.0 );
}

// Mode 3, drawn over the occlusion target with unit texture coordinates.
void OcclusionMain( vec2 uv ) {
	vec2 texel = min( floor( uv * halfInfo.xy ), halfInfo.xy - 1.0 );
	vec2 fullPixel = OcclusionPixel( texel, OcclusionScale() );
	vec2 fullUv = ( fullPixel + 0.5 ) * invTexSize;
	float depth = SampleDepth( fullUv );
	if ( depth >= 0.99999 ) {
		fragColor = vec4( 1.0 );
		return;
	}
	float viewDepth = -ViewSpaceZFromDepth( depth );
	if ( viewDepth >= ssaoMaxDistance * 1.04 + 2.0 ) {
		fragColor = vec4( 1.0 );
		return;
	}
	// A model in front of the world (the GL module's PixelIsForeground) is left to the resolve's depth test: its
	// texel keeps the AO of the world behind it, which its neighbours' filter may read.
	vec2 ndc = fullUv * 2.0 - 1.0;
	vec3 centerPos = vec3(
		viewDepth * ( ndc.x + projectionInfo.z ) * projectionInfo.x,
		viewDepth * ( ndc.y + projectionInfo.w ) * projectionInfo.y,
		-viewDepth );
	vec3 occlusion = ComputeAmbientOcclusion( fullUv, centerPos, PatternIndex( texel ) );
	fragColor = vec4( occlusion.x );		// the R8 target keeps the AO alone: the depth is the depth texture's
}

// The view depth of a texel of the depth (the occlusion target's size), -1 for the sky.
float TexelViewDepth( vec2 texel ) {
	float depth = texelFetch( u_tex1, ivec2( texel ), 0 ).x;
	return depth >= 0.99999 ? -1.0 : -ViewSpaceZFromDepth( depth );
}

// Mode 5, drawn over a second target of the occlusion target's size (R8): one axis (blurAxis) of a tent over five
// occlusion texels, weights 1/2, 1, 1, 1, 1/2. The sixteen sample patterns repeat every four texels, so the two halves
// weigh one pattern together and each pattern counts exactly once along the axis; the horizontal and then the vertical
// pass cancel the pattern. Each tap counts by how well this texel's plane along the axis (its depth and the slope to
// its nearer neighbour, from the depth texture: none across an edge) predicts the tap's depth, within 3% of the depth
// or one unit, so occlusion keeps to its surface across silhouettes and grazing floors alike.
void FilterMain( vec2 uv ) {
	vec2 last = halfInfo.xy - 1.0;
	vec2 texel = min( floor( uv * halfInfo.xy ), last );
	float centreAo = texelFetch( u_tex4, ivec2( texel ), 0 ).r;
	float z0 = TexelViewDepth( texel );
	if ( z0 < 0.0 || z0 >= ssaoMaxDistance * 1.04 + 2.0 ) {
		fragColor = vec4( centreAo );
		return;
	}
	float z[5];
	float ao[5];
	for ( int i = -2; i <= 2; ++i ) {
		vec2 position = clamp( texel + blurAxis * float( i ), vec2( 0.0 ), last );
		z[i + 2] = TexelViewDepth( position );
		ao[i + 2] = texelFetch( u_tex4, ivec2( position ), 0 ).r;
	}
	float back = z0 - z[1];
	float ahead = z[3] - z0;
	float slope = z[1] < 0.0 ? ahead : z[3] < 0.0 ? back : ( abs( back ) < abs( ahead ) ? back : ahead );
	float invTolerance = 1.0 / max( z0 * 0.03, 1.0 );
	float weighted = centreAo;
	float weight = 1.0;
	for ( int i = -2; i <= 2; ++i ) {
		if ( i == 0 || z[i + 2] < 0.0 ) {
			continue;
		}
		float predicted = z0 + slope * float( i );
		float w = ( abs( float( i ) ) > 1.5 ? 0.5 : 1.0 ) * max( 0.0, 1.0 - abs( predicted - z[i + 2] ) * invTolerance );
		weighted += ao[i + 2] * w;
		weight += w;
	}
	fragColor = vec4( weighted / weight );
}

#ifdef PROGRAM_A
// Mode 4, the resolve, drawn over the view with a DST_COLOR, ZERO blend and a LEQUAL depth test against the view's own
// depth: the fragment's depth is the world's, one unit nearer, so a pixel the view drew in front of the world by more
// than that (the GL module's PixelIsForeground: the view weapon, a depth hacked model) fails and keeps its colour.
// The sky (no world depth) is discarded. The debug view writes the AO (white is filled under it first).
void ResolveMain( vec2 uv ) {
	float depth = SampleDepth( uv );
	if ( depth >= 0.99999 ) {
		discard;
	}
	float viewDepth = -ViewSpaceZFromDepth( depth );
	float nearer = max( viewDepth - 1.0, 0.01 );
	gl_FragDepth = clamp( ( depthProjection.y / nearer - depthProjection.x ) * 0.5 + 0.5, 0.0, 1.0 );
	// the filtered occlusion at the target's size, one bilinear fetch (Doom 3 BFG's tile SSAO apply)
	float ao = viewDepth >= ssaoMaxDistance ? 1.0 : min( texture( u_tex4, uv ).r, 1.0 );
	if ( ssaoDebugView > 0.5 ) {
		fragColor = vec4( ao, ao, ao, 1.0 );
		return;
	}
	ao = ClassicOcclusionFactor( ao );
	if ( ao >= 1.0 ) {
		discard;
	}
	fragColor = vec4( ao, ao, ao, 1.0 );
}
#endif

void main() {
	vec2 uv = v_texCoord;
#ifdef PROGRAM_A
	ResolveMain( uv );
#else
	if ( ssaoMode > 4.5 ) {
		FilterMain( uv );
	} else {
		OcclusionMain( uv );
	}
#endif
}
)glsl";

/*
===============================================================================

	postDOF: the GL module's dof.fs (r_dof, the game's depth of field requests), its seven passes chosen by
	dofParams[2].z (rp_post2.z): 0 focus, 1 prefilter, 2 tile max, 3 tile dilate, 4 gather, 5 postfilter,
	6 composite (rp_post10.x 1: over the view, the in-focus pixels discarded; 0: the post chain's next target).

===============================================================================
*/
static const char *const gles3PostDOFFS = R"glsl(
// highp: CoC, focus distances and depth (the prelude's samplers are lowp)
uniform highp sampler2D u_tex0;		// Scene: the pass' primary input
uniform highp sampler2D u_tex1;		// DepthBuffer: the view's depth
uniform highp sampler2D u_tex2;		// AuxA: the focus target, or the dilated tiles (gather)
uniform highp sampler2D u_tex3;		// AuxB: the filtered gather (composite)
uniform vec4 rp_post0, rp_post1, rp_post2, rp_post3, rp_post4, rp_post5, rp_post6, rp_post7, rp_post8, rp_post9, rp_post10;
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
#define outInvSize			rp_post0.xy
#define srcInvSize			rp_post0.zw
#define sceneUVScale		rp_post1.xy
#define depthUVScale		rp_post1.zw
#define depthProjection		rp_post2.xy
#define dofPass				rp_post2.z
#define dofDebug			rp_post2.w
#define manualFocus			rp_post3.x
#define lensScale			rp_post3.y
#define focalMm				rp_post3.z
#define fixedScale			rp_post3.w
#define focusRange			rp_post4.x
#define nearScale			rp_post4.y
#define farScale			rp_post4.z
#define maxRadius			rp_post4.w
#define sampleCount			rp_post5.x
#define bladeCount			rp_post5.y
#define bladeRotation		rp_post5.z
#define bladeRoundness		rp_post5.w
#define highlightBoost		rp_post6.x
#define highlightThreshold	rp_post6.y
#define weaponFocus			rp_post6.z
#define gatherScale			rp_post6.w
#define focusUV				rp_post7.xy
#define focusBlend			rp_post7.z
#define focusHistory		rp_post7.w
#define tileSize			rp_post8.x
#define dilateTiles			rp_post8.y
#define viewInvSize			rp_post8.zw
#define tileUVScale			rp_post9.xy
#define minSamples			rp_post9.z

#define compositeToView		rp_post10.x
const float kUnitsToMm = 25.4;
const float kGoldenAngle = 2.39996323;
const float kTwoPi = 6.28318531;
const int kMaxSamples = 192;
const int kTileSize = 8;
const int kMaxDilate = 4;
const vec3 kLuma = vec3( 0.2126, 0.7152, 0.0722 );

float RawDepth( vec2 uv ) {
	return texture( u_tex1, uv * depthUVScale ).x;
}

// RGBA8 and RG8 targets (gles3_Post.cpp): the prefilter's signed CoC in its alpha, -maxRadius..maxRadius onto 0..254
// (in focus exactly 127), the tiles' CoC over maxRadius. Linear: a bilinear tap of them is a tap of the CoC
float CocRange() {
	return max( maxRadius, 0.001 );
}
float EncodeCoc( float coc ) {
	return clamp( coc / CocRange(), -1.0, 1.0 ) * ( 127.0 / 255.0 ) + 127.0 / 255.0;
}
float DecodeCoc( float a ) {
	return ( a * 255.0 - 127.0 ) / 127.0 * CocRange();
}
vec4 EncodeTile( float nearMax, float absMax ) {
	return vec4( clamp( nearMax / CocRange(), 0.0, 1.0 ), clamp( absMax / CocRange(), 0.0, 1.0 ), 0.0, 1.0 );
}

// The view weapon draws into the depth range [0, 0.5].
bool IsWeaponDepth( float depth ) {
	return depth < 0.5;
}

// Distance along the view axis, in world units.
float ViewDistance( float depth ) {
	if ( IsWeaponDepth( depth ) ) {
		depth *= 2.0;
	}
	float denom = depth * 2.0 - 1.0 + depthProjection.x;
	if ( denom > -0.000001 ) {
		return 1000000.0;
	}
	return clamp( depthProjection.y / denom, 0.01, 1000000.0 );
}

float FocusDistance() {
	if ( manualFocus > 0.0 ) {
		return manualFocus;
	}
	return exp2( texture( u_tex2, vec2( 0.5, 0.5 ) ).r * 16.0 );
}

// DepthOfFieldCore_CircleOfConfusion
float CircleOfConfusion( float depth, float focus ) {
	if ( weaponFocus > 0.5 && IsWeaponDepth( depth ) ) {
		return 0.0;
	}
	float dist = ViewDistance( depth );
	float delta = dist - focus;
	float outside = abs( delta ) - focusRange;
	if ( outside <= 0.0 ) {
		return 0.0;
	}
	float d = focus + ( delta < 0.0 ? -outside : outside );
	float k = fixedScale > 0.0 ? fixedScale : lensScale / max( focus * kUnitsToMm - focalMm, 1.0 );
	float coc = k * ( 1.0 - focus / max( d, 0.01 ) );
	coc *= coc < 0.0 ? nearScale : farScale;
	return clamp( coc, -maxRadius, maxRadius );
}

void Order( inout float a, inout float b ) {
	float low = min( a, b );
	b = max( a, b );
	a = low;
}

// 1x1 R8: autofocus log2 distance normalized to [0, 1], eased toward the median
// depth of five taps around the focus point so one thin edge cannot grab it.
vec4 FocusPass() {
	vec2 offset = vec2( 0.012, 0.012 * viewInvSize.y / viewInvSize.x );
	float d0 = ViewDistance( RawDepth( focusUV ) );
	float d1 = ViewDistance( RawDepth( focusUV + vec2( offset.x, 0.0 ) ) );
	float d2 = ViewDistance( RawDepth( focusUV - vec2( offset.x, 0.0 ) ) );
	float d3 = ViewDistance( RawDepth( focusUV + vec2( 0.0, offset.y ) ) );
	float d4 = ViewDistance( RawDepth( focusUV - vec2( 0.0, offset.y ) ) );
	Order( d0, d1 ); Order( d3, d4 ); Order( d2, d4 ); Order( d2, d3 ); Order( d0, d3 );
	Order( d0, d2 ); Order( d1, d4 ); Order( d1, d3 ); Order( d1, d2 );
	float measured = log2( clamp( d2, 1.0, 65536.0 ) );
	if ( focusHistory > 0.5 ) {
		// The R8 history stores log2(distance) normalized to [0, 1]. Keep easing moving across its quantization steps.
		float previous = texture( u_tex2, vec2( 0.5, 0.5 ) ).r;
		float target = measured * ( 1.0 / 16.0 );
		float delta = target - previous;
		float stepSize = delta * focusBlend;
		const float minStep = 1.0 / 255.0;
		if ( focusBlend > 0.0 && abs( stepSize ) < minStep ) {
			stepSize = sign( delta ) * min( abs( delta ), minStep );
		}
		measured = clamp( previous + stepSize, 0.0, 1.0 ) * 16.0;
	}
	return vec4( measured * ( 1.0 / 16.0 ), 0.0, 0.0, 1.0 );
}

// Colour and CoC at the gather resolution. At half resolution the four view
// pixels under a texel merge, the nearest CoC winning so the foreground keeps
// its silhouette, and each colour weighted by how close its CoC is.
vec4 PrefilterPass( vec2 uv ) {
	float focus = FocusDistance();
	if ( gatherScale > 0.99 ) {
		vec3 color = max( texture( u_tex0, uv * sceneUVScale ).rgb, vec3( 0.0 ) );
		return vec4( color, EncodeCoc( CircleOfConfusion( RawDepth( uv ), focus ) ) );
	}
	// four bilinear taps over the view pixels a gather texel covers: 2 x 2 at half size, 4 x 4 at a quarter (GLES3)
	vec2 h = ( 0.25 / max( gatherScale, 0.25 ) ) * viewInvSize;
	vec2 uv0 = uv + vec2( -h.x, -h.y );
	vec2 uv1 = uv + vec2( h.x, -h.y );
	vec2 uv2 = uv + vec2( -h.x, h.y );
	vec2 uv3 = uv + h;
	vec3 c0 = max( texture( u_tex0, uv0 * sceneUVScale ).rgb, vec3( 0.0 ) );
	vec3 c1 = max( texture( u_tex0, uv1 * sceneUVScale ).rgb, vec3( 0.0 ) );
	vec3 c2 = max( texture( u_tex0, uv2 * sceneUVScale ).rgb, vec3( 0.0 ) );
	vec3 c3 = max( texture( u_tex0, uv3 * sceneUVScale ).rgb, vec3( 0.0 ) );
	float k0 = CircleOfConfusion( RawDepth( uv0 ), focus );
	float k1 = CircleOfConfusion( RawDepth( uv1 ), focus );
	float k2 = CircleOfConfusion( RawDepth( uv2 ), focus );
	float k3 = CircleOfConfusion( RawDepth( uv3 ), focus );
	float nearest = min( min( k0, k1 ), min( k2, k3 ) );
	float coc = nearest < 0.0 ? nearest : 0.25 * ( k0 + k1 + k2 + k3 );
	float scale = max( abs( coc ), 1.0 );
	float w0 = 1.0 - 0.9 * clamp( abs( k0 - coc ) / scale, 0.0, 1.0 );
	float w1 = 1.0 - 0.9 * clamp( abs( k1 - coc ) / scale, 0.0, 1.0 );
	float w2 = 1.0 - 0.9 * clamp( abs( k2 - coc ) / scale, 0.0, 1.0 );
	float w3 = 1.0 - 0.9 * clamp( abs( k3 - coc ) / scale, 0.0, 1.0 );
	vec3 color = ( c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3 ) / ( w0 + w1 + w2 + w3 );
	return vec4( color, EncodeCoc( coc ) );
}

// Per 8x8 tile of the gather: the largest near CoC and the largest of all.
vec4 TileMaxPass( vec2 uv ) {
	vec2 origin = floor( uv / outInvSize ) * tileSize;
	float nearMax = 0.0;
	float absMax = 0.0;
	for ( int y = 0; y < kTileSize; y++ ) {
		for ( int x = 0; x < kTileSize; x++ ) {
			vec2 sampleUV = ( origin + vec2( float( x ), float( y ) ) + 0.5 ) * srcInvSize;
			float coc = DecodeCoc( texture( u_tex0, sampleUV ).a );
			nearMax = max( nearMax, -coc );
			absMax = max( absMax, abs( coc ) );
		}
	}
	return EncodeTile( nearMax, absMax );
}

// A near tile's blur reaches the tiles within its own radius.
vec4 TileDilatePass( vec2 uv ) {
	int reach = int( dilateTiles + 0.5 );
	float nearMax = 0.0;
	float absMax = 0.0;
	for ( int y = -kMaxDilate; y <= kMaxDilate; y++ ) {
		if ( y < -reach || y > reach ) {
			continue;
		}
		for ( int x = -kMaxDilate; x <= kMaxDilate; x++ ) {
			if ( x < -reach || x > reach ) {
				continue;
			}
			vec2 tile = texture( u_tex0, uv + vec2( float( x ), float( y ) ) * srcInvSize ).rg * CocRange();
			float gap = ( max( abs( float( x ) ), abs( float( y ) ) ) - 1.0 ) * tileSize;
			if ( tile.r * gatherScale >= gap ) {
				nearMax = max( nearMax, tile.r );
			}
			absMax = max( absMax, tile.g );
		}
	}
	return EncodeTile( nearMax, absMax );
}

// Scales a disc sample out to the aperture polygon's edge at this angle.
float ApertureScale( float angle ) {
	if ( bladeCount < 2.5 ) {
		return 1.0;
	}
	float segment = kTwoPi / bladeCount;
	float local = mod( angle - bladeRotation, segment ) - 0.5 * segment;
	float polygon = cos( 0.5 * segment ) / cos( local );
	return mix( polygon, 1.0, bladeRoundness );
}

// The samples a disc of this radius (gather texels) takes: the full count at
// the largest blur, and for a smaller disc the same spacing between samples,
// so a disc of half the radius takes a quarter of them, never fewer than
// minSamples. The r_dof camera sends minSamples = sampleCount: every blurred
// pixel takes them all.
int GatherCount( float radius ) {
	float share = radius / max( maxRadius * gatherScale, 0.5 );
	return int( clamp( ceil( sampleCount * share * share ), minSamples, sampleCount ) + 0.5 );
}

vec4 GatherPass( vec2 uv ) {
	vec4 center = texture( u_tex0, uv );
	float centerCoc = DecodeCoc( center.a );
	float nearReach = texture( u_tex2, uv * tileUVScale ).r * CocRange();
	float radius = min( max( abs( centerCoc ), nearReach ), maxRadius ) * gatherScale;
	if ( radius < 0.5 ) {
		return vec4( center.rgb, 0.0 );
	}
	float centerSize = abs( centerCoc ) * gatherScale;
	int count = GatherCount( radius );
	float invCount = 1.0 / float( count );
	// sample i lies at sqrt( ( i + 0.5 ) / count ) of the radius
	float spiralScale = radius * sqrt( invCount );
	float highlightRange = 1.0 / max( 1.0 - highlightThreshold, 0.05 );
	float turnCos = cos( kGoldenAngle );
	float turnSin = sin( kGoldenAngle );
	vec2 dir = vec2( 1.0, 0.0 );
	vec3 accum = center.rgb;
	float total = 1.0;
	float nearCover = 0.0;
	for ( int i = 0; i < kMaxSamples; i++ ) {
		if ( i >= count ) {
			break;
		}
		float r = sqrt( float( i ) + 0.5 ) * spiralScale;
		vec4 s = texture( u_tex0, uv + dir * ( r * ApertureScale( float( i ) * kGoldenAngle ) ) * srcInvSize );
		s.a = DecodeCoc( s.a );
		float sampleSize = abs( s.a ) * gatherScale;
		if ( s.a > centerCoc ) {
			sampleSize = min( sampleSize, centerSize * 2.0 );
		}
		// smoothstep( r - 0.5, r + 0.5, sampleSize ), its unit width folded in
		float m = clamp( sampleSize - r + 0.5, 0.0, 1.0 );
		m = m * m * ( 3.0 - 2.0 * m );
		float highlight = clamp( ( dot( s.rgb, kLuma ) - highlightThreshold ) * highlightRange, 0.0, 4.0 );
		float w = 1.0 + m * highlightBoost * highlight;
		accum += mix( accum / total, s.rgb, m ) * w;
		total += w;
		if ( s.a < centerCoc - 0.5 ) {
			nearCover += m;
		}
		dir = vec2( dir.x * turnCos - dir.y * turnSin, dir.x * turnSin + dir.y * turnCos );
	}
	return vec4( accum / total, clamp( nearCover * invCount * 2.0, 0.0, 1.0 ) );
}

// A tent over the gather settles the spiral's sampling: the 3x3 [1 2 1]
// tent, as four bilinear taps half a texel off the centre.
vec4 PostfilterPass( vec2 uv ) {
	vec2 h = 0.5 * srcInvSize;
	return 0.25 * ( texture( u_tex0, uv - h ) + texture( u_tex0, uv + h )
		+ texture( u_tex0, uv + vec2( h.x, -h.y ) ) + texture( u_tex0, uv + vec2( -h.x, h.y ) ) );
}

vec3 DebugColor( vec3 scene, float coc, vec2 uv ) {
	float grey = dot( scene, kLuma ) * 0.4;
	float amount = clamp( abs( coc ) / max( maxRadius, 1.0 ), 0.0, 1.0 );
	vec3 tint = coc < 0.0 ? vec3( 1.0, 0.5, 0.1 ) : vec3( 0.15, 0.45, 1.0 );
	vec3 color = abs( coc ) < 0.5 ? vec3( grey ) + vec3( 0.0, 0.18, 0.0 )
		: mix( vec3( grey ), tint, 0.35 + 0.65 * sqrt( amount ) );
	if ( manualFocus <= 0.0 ) {
		float ring = length( ( uv - focusUV ) / viewInvSize );
		if ( ring > 7.0 && ring < 9.0 ) {
			color = vec3( 1.0 );
		}
	}
	return color;
}

vec4 CompositePass( vec2 uv ) {
	float coc = CircleOfConfusion( RawDepth( uv ), FocusDistance() );
	if ( dofDebug > 0.5 ) {
		vec4 scene = texture( u_tex0, uv * sceneUVScale );
		return vec4( DebugColor( scene.rgb, coc, uv ), scene.a );
	}
	vec4 blurred = texture( u_tex3, uv );
	float blend = smoothstep( 0.5, 0.5 + 1.0 / max( gatherScale, 0.25 ), abs( coc ) );
	blend = max( blend, blurred.a );
	if ( blend <= 0.0 ) {
		// in focus: the scene under this pass already holds the pixel (over the view); into the post chain's next
		// target, the sharp scene
		if ( compositeToView > 0.5 ) {
			discard;
		}
		return texture( u_tex0, uv * sceneUVScale );
	}
	vec4 sharp = texture( u_tex0, uv * sceneUVScale );
	return vec4( mix( sharp.rgb, blurred.rgb, blend ), sharp.a );
}

void main() {
	vec2 uv = v_texCoord;
	vec4 result;
	if ( dofPass < 0.5 ) {
		result = FocusPass();
	} else if ( dofPass < 1.5 ) {
		result = PrefilterPass( uv );
	} else if ( dofPass < 2.5 ) {
		result = TileMaxPass( uv );
	} else if ( dofPass < 3.5 ) {
		result = TileDilatePass( uv );
	} else if ( dofPass < 4.5 ) {
		result = GatherPass( uv );
	} else if ( dofPass < 5.5 ) {
		result = PostfilterPass( uv );
	} else {
		result = CompositePass( uv );
	}
	fragColor = result;
}
)glsl";

/*
===============================================================================

	postMotionVectors: the GL module's motionvectors.vs / .fs (r_motionBlurObjectVectors, temporal AA): the
	moving entities' screen motion in pixels into an RGBA16F target of the view's size, kept where the surface
	is the view's visible one (its depth against the view's). postMotionBlur: motionblur.fs, the camera's
	reprojection or the object vector, gathered along the motion (gles3_Post.cpp).

===============================================================================
*/
static const char *const gles3PostMotionVectorsVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_TEXCOORD vec4 a_texCoord;		// the previous model space positions (xyz), with motionMode.x 1
#if defined( INSTANCED )
// the rigid surfaces of one geometry (gles3_Post.cpp's RB_GLES3_FlushMotionInstances): each one's previous model view
// projection past its model rows
ATTR_INSTANCE3 vec4 a_instancePrevious0;
ATTR_INSTANCE4 vec4 a_instancePrevious1;
ATTR_INSTANCE5 vec4 a_instancePrevious2;
ATTR_INSTANCE6 vec4 a_instancePrevious3;
#define PREVIOUS_0 a_instancePrevious0
#define PREVIOUS_1 a_instancePrevious1
#define PREVIOUS_2 a_instancePrevious2
#define PREVIOUS_3 a_instancePrevious3
#else
uniform vec4 rp_post0, rp_post1, rp_post2, rp_post3;		// previousModelViewProjection's rows
#define PREVIOUS_0 rp_post0
#define PREVIOUS_1 rp_post1
#define PREVIOUS_2 rp_post2
#define PREVIOUS_3 rp_post3
#endif
uniform vec4 rp_post4;		// motionMode
out highp vec4 v_currentClip;
out highp vec4 v_previousClip;
void main() {
	vec4 previousPosition = a_position;
	if ( rp_post4.x > 0.5 && rp_post4.x < 1.5 ) {
		previousPosition = vec4( a_texCoord.xyz, 1.0 );
	}
	v_currentClip = TRANSFORM_POSITION( a_position );
	v_previousClip = vec4( dot( previousPosition, PREVIOUS_0 ), dot( previousPosition, PREVIOUS_1 ),
		dot( previousPosition, PREVIOUS_2 ), dot( previousPosition, PREVIOUS_3 ) );
	gl_Position = v_currentClip;
}
)glsl";

static const char *const gles3PostMotionVectorsFS = R"glsl(
uniform highp sampler2D u_tex0;		// DepthBuffer: the view's depth
uniform vec4 rp_post4;		// motionMode: x 0 rigid, 1 previous positions, 2 reactive coverage; y the reactive strength
uniform vec4 rp_post5;		// xy viewportSize
in highp vec4 v_currentClip;
in highp vec4 v_previousClip;
layout(location = 0) out vec4 fragColor;
#define motionMode rp_post4
#define viewportSize rp_post5.xy
// RGB10_A2 (gles3_Post.cpp): xy the velocity in pixels as 0.5 + 0.5 * sign * sqrt( |v| / 256 ) (a tenth of a pixel
// near standstill, the readers' DecodeVelocity), z the reactive mark, a 1 where a vector was written. 0.5 is no motion
vec2 EncodeVelocity( vec2 v ) {
	return sign( v ) * sqrt( clamp( abs( v ) / 256.0, 0.0, 1.0 ) ) * 0.5 + 0.5;
}
void main() {
	if ( v_currentClip.w <= 0.00001 ) {
		discard;
	}

	vec2 currentUV = v_currentClip.xy / v_currentClip.w * 0.5 + 0.5;
	if ( currentUV.x < 0.0 || currentUV.y < 0.0 || currentUV.x > 1.0 || currentUV.y > 1.0 ) {
		discard;
	}

	float sceneDepth = texture( u_tex0, currentUV ).x;
	float depthTolerance = max( 0.00008, sceneDepth * 0.00005 );

	if ( motionMode.x > 1.5 ) {
		// Reactive coverage: any fragment not hidden behind the finished opaque
		// depth (particles and glass in front of it, or the visible surface
		// itself) marks its pixel; only the blue channel is written.
		if ( gl_FragCoord.z > sceneDepth + depthTolerance ) {
			discard;
		}
		fragColor = vec4( 0.0, 0.0, motionMode.y, 0.0 );
		return;
	}

	if ( sceneDepth >= 0.99999 ) {
		discard;
	}
	if ( abs( sceneDepth - gl_FragCoord.z ) > depthTolerance ) {
		discard;
	}
	if ( v_previousClip.w <= 0.00001 ) {
		// visible, but with no previous clip position: reject its history
		fragColor = vec4( 0.5, 0.5, 1.0, 0.0 );
		return;
	}

	vec2 previousUV = v_previousClip.xy / v_previousClip.w * 0.5 + 0.5;
	vec2 velocityPixels = ( currentUV - previousUV ) * viewportSize;
	fragColor = vec4( EncodeVelocity( velocityPixels ), 0.0, 1.0 );
}
)glsl";

static const char *const gles3PostMotionBlurFS = R"glsl(
uniform highp sampler2D u_tex0;		// Scene
uniform highp sampler2D u_tex1;		// DepthBuffer: the view's depth
uniform highp sampler2D u_tex2;		// VelocityBuffer: the object vectors (a 1 where one was written)
uniform vec4 rp_post0;		// xy invTexSize (one view pixel), zw viewportSize
uniform vec4 rp_post1;		// currentReconstructInfo
uniform vec4 rp_post2;		// previousProjectInfo
uniform vec4 rp_post3;		// xy depthProjection, zw the scene texture's share of the view (uv is the view's)
uniform vec4 rp_post4, rp_post5, rp_post6, rp_post7;		// the current view's origin and axes
uniform vec4 rp_post8, rp_post9, rp_post10, rp_post11;		// the previous view's
uniform vec4 rp_post12;		// motionBlurParams: x strength, y max pixels, z samples, w debug
uniform vec4 rp_post13;		// motionBlurObjectParams: x object vectors, y camera moved, z shutter scale
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
#define invTexSize rp_post0.xy
#define viewportSize rp_post0.zw
#define currentReconstructInfo rp_post1
#define previousProjectInfo rp_post2
#define depthProjection rp_post3.xy
#define sceneUVScale rp_post3.zw
#define currentViewOrigin rp_post4
#define currentViewAxis0 rp_post5
#define currentViewAxis1 rp_post6
#define currentViewAxis2 rp_post7
#define previousViewOrigin rp_post8
#define previousViewAxis0 rp_post9
#define previousViewAxis1 rp_post10
#define previousViewAxis2 rp_post11
#define motionBlurParams rp_post12
#define motionBlurObjectParams rp_post13
const int kMaxSamples = 16;
const float kFarFadeStart = 2048.0;
const float kFarFadeEnd = 8192.0;
const float kFarDepthFadeStart = 0.9985;
const float kFarDepthFadeEnd = 0.9998;

float SampleDepth( vec2 uv ) {
	return texture( u_tex1, uv ).x;
}

float ViewSpaceZFromDepth( float depth ) {
	float ndcDepth = depth * 2.0 - 1.0;
	float denom = ndcDepth + depthProjection.x;
	if ( abs( denom ) < 0.00001 ) {
		denom = ( denom < 0.0 ) ? -0.00001 : 0.00001;
	}
	return ( -depthProjection.y ) / denom;
}

vec3 ReconstructCurrentViewPosition( vec2 uv, float depth ) {
	float viewZ = ViewSpaceZFromDepth( depth );
	vec2 ndc = uv * 2.0 - 1.0;

	return vec3(
		-viewZ * ( ndc.x + currentReconstructInfo.z ) * currentReconstructInfo.x,
		-viewZ * ( ndc.y + currentReconstructInfo.w ) * currentReconstructInfo.y,
		viewZ );
}

vec3 CurrentViewToWorld( vec3 viewPos ) {
	return currentViewOrigin.xyz
		+ currentViewAxis0.xyz * ( -viewPos.z )
		+ currentViewAxis1.xyz * ( -viewPos.x )
		+ currentViewAxis2.xyz * viewPos.y;
}

vec3 WorldToPreviousView( vec3 worldPos ) {
	vec3 delta = worldPos - previousViewOrigin.xyz;
	float forward = dot( delta, previousViewAxis0.xyz );
	float left = dot( delta, previousViewAxis1.xyz );
	float up = dot( delta, previousViewAxis2.xyz );
	return vec3( -left, up, -forward );
}

vec2 ProjectPreviousViewToUV( vec3 previousViewPos ) {
	float w = -previousViewPos.z;
	if ( abs( w ) < 0.00001 ) {
		return vec2( -1000.0 );
	}

	vec2 clipXY = previousProjectInfo.xy * previousViewPos.xy + previousProjectInfo.zw * previousViewPos.z;
	vec2 ndc = clipXY / w;
	return ndc * 0.5 + 0.5;
}

// the motion vectors' RGB10_A2 (postMotionVectors' EncodeVelocity)
vec2 DecodeVelocity( vec2 e ) {
	vec2 s = e * 2.0 - 1.0;
	return sign( s ) * s * s * 256.0;
}
vec3 MotionDebugColor( vec2 velocityPixels, float speedPixels ) {
	float maxPixels = max( motionBlurParams.y, 1.0 );
	float magnitude = clamp( speedPixels / maxPixels, 0.0, 1.0 );
	if ( magnitude <= 0.001 ) {
		return vec3( 0.0 );
	}

	vec2 direction = clamp( velocityPixels / maxPixels, vec2( -1.0 ), vec2( 1.0 ) );
	return vec3( direction * 0.5 + 0.5, 1.0 ) * magnitude;
}

void main() {
	vec2 uv = v_texCoord;
	vec4 scene = texture( u_tex0, ( uv ) * sceneUVScale );
	float centerDepth = SampleDepth( uv );
	bool debugView = motionBlurParams.w > 0.5;

	if ( centerDepth >= 0.99999 ) {
		fragColor = debugView ? vec4( 0.0, 0.0, 0.0, scene.a ) : scene;
		return;
	}

	float centerViewZ = ViewSpaceZFromDepth( centerDepth );
	float centerViewDepth = max( -centerViewZ, 1.0 );
	vec3 currentViewPos = ReconstructCurrentViewPosition( uv, centerDepth );
	vec3 worldPos = CurrentViewToWorld( currentViewPos );
	vec3 previousViewPos = WorldToPreviousView( worldPos );
	vec2 previousUV = ProjectPreviousViewToUV( previousViewPos );
	vec2 cameraVelocityPixels = ( uv - previousUV ) * viewportSize;
	vec4 objectVelocity = texture( u_tex2, uv );
	bool objectVectorValid = motionBlurObjectParams.x > 0.5 && objectVelocity.a > 0.5;
	bool cameraVectorValid = motionBlurObjectParams.y > 0.5;
	vec2 velocityPixels = objectVectorValid ? DecodeVelocity( objectVelocity.xy ) : ( cameraVectorValid ? cameraVelocityPixels : vec2( 0.0 ) );
	// z: shutter / smoothed frame interval, so the blur length follows the
	// camera's speed rather than the frame rate (1 = per-frame, as before).
	velocityPixels *= ( motionBlurObjectParams.z > 0.0 ) ? motionBlurObjectParams.z : 1.0;
	float speedPixels = length( velocityPixels );

	if ( debugView ) {
		fragColor = vec4( MotionDebugColor( velocityPixels, speedPixels ), scene.a );
		return;
	}

	if ( speedPixels < 0.5 ) {
		fragColor = scene;
		return;
	}

	// Very distant depth values are quantized heavily by the infinite projection.
	// Fade them out so sky-adjacent silhouettes do not swim after camera stops.
	float farViewFade = 1.0 - smoothstep( kFarFadeStart, kFarFadeEnd, centerViewDepth );
	float farDepthFade = 1.0 - smoothstep( kFarDepthFadeStart, kFarDepthFadeEnd, centerDepth );
	float farFade = clamp( min( farViewFade, farDepthFade ), 0.0, 1.0 );

	float vectorFade = objectVectorValid ? 1.0 : farFade;
	float radiusPixels = clamp( speedPixels * motionBlurParams.x * vectorFade, 0.0, motionBlurParams.y );
	if ( radiusPixels < 0.5 ) {
		fragColor = scene;
		return;
	}

	vec2 dirPixels = velocityPixels / max( speedPixels, 0.0001 );
	vec2 sampleDeltaUV = dirPixels * radiusPixels * invTexSize;
	float sampleCount = clamp( floor( motionBlurParams.z + 0.5 ), 1.0, float( kMaxSamples ) );
	float depthTolerance = clamp( centerViewDepth * 0.015, 4.0, 96.0 );

	vec4 sum = scene;
	float weightSum = 1.0;

	for ( int i = 1; i <= kMaxSamples; ++i ) {
		if ( float( i ) > sampleCount ) {
			break;
		}

		float t = float( i ) / sampleCount;
		vec2 sampleUV = uv - sampleDeltaUV * t;
		if ( sampleUV.x < 0.0 || sampleUV.y < 0.0 || sampleUV.x > 1.0 || sampleUV.y > 1.0 ) {
			continue;
		}

		float sampleDepth = SampleDepth( sampleUV );
		if ( sampleDepth >= 0.99999 ) {
			continue;
		}

		float sampleViewZ = ViewSpaceZFromDepth( sampleDepth );
		float depthWeight = 1.0 - smoothstep( depthTolerance, depthTolerance * 4.0, abs( sampleViewZ - centerViewZ ) );
		if ( depthWeight <= 0.001 ) {
			continue;
		}

		float sampleWeight = ( 1.0 - t * 0.45 ) * depthWeight;
		sum += texture( u_tex0, ( sampleUV ) * sceneUVScale ) * sampleWeight;
		weightSum += sampleWeight;
	}

	fragColor = sum / max( weightSum, 0.0001 );
}
)glsl";

/*
===============================================================================

	postCRT: the GL module's crt.fs (r_crt*): in the frame target's present (gles3_Targets.cpp), with its colour
	mapping (PROGRAM_A), so the CRT costs no copy of the frame; drawn back over a copy of the window without a
	frame target (RB_ApplyCRTToBackBuffer).

===============================================================================
*/
static const char *const gles3PostCRTFS = R"glsl(
uniform sampler2D u_tex0;		// the frame
uniform vec4 rp_post0;			// xy invTexSize (one screen pixel of uv), zw the frame texture's share of the screen
uniform vec4 rp_post1;			// x crtAmount, y scanlineStrength, z maskStrength, w curvature
uniform vec4 rp_post2;			// x chromaticAberration, y timeSeconds, z 1: the present (an alpha of 1)
uniform mediump vec4 rp_color;	// PROGRAM_A: x r_brightness, y 1 / r_gamma
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
#define invTexSize rp_post0.xy
#define texScale rp_post0.zw
#define crtAmount rp_post1.x
#define scanlineStrength rp_post1.y
#define maskStrength rp_post1.z
#define curvature rp_post1.w
#define chromaticAberration rp_post2.x
#define timeSeconds rp_post2.y
#define PRESENT_ALPHA ( rp_post2.z > 0.5 ? 1.0 : originalSample.a )
vec2 WarpUV( vec2 uv ) {
	vec2 centered = uv * 2.0 - 1.0;
	vec2 squared = centered * centered;
	centered *= 1.0 + squared.yx * ( curvature * 1.6 );
	centered.x *= 1.0 + squared.y * ( curvature * 0.25 );
	centered.y *= 1.0 + squared.x * ( curvature * 0.20 );
	return centered * 0.5 + 0.5;
}

float ScreenMask( vec2 uv ) {
	vec2 edge = min( uv, 1.0 - uv );
	float maskX = smoothstep( 0.0, 0.018, edge.x );
	float maskY = smoothstep( 0.0, 0.018, edge.y );
	return maskX * maskY;
}

vec3 SampleHorizontalBeam( vec2 uv ) {
	vec2 texel = vec2( invTexSize.x, 0.0 );
	vec3 sample0 = texture( u_tex0, ( uv - texel * 2.0 ) * texScale ).rgb;
	vec3 sample1 = texture( u_tex0, ( uv - texel ) * texScale ).rgb;
	vec3 sample2 = texture( u_tex0, ( uv ) * texScale ).rgb;
	vec3 sample3 = texture( u_tex0, ( uv + texel ) * texScale ).rgb;
	vec3 sample4 = texture( u_tex0, ( uv + texel * 2.0 ) * texScale ).rgb;
	return sample0 * 0.08 + sample1 * 0.22 + sample2 * 0.40 + sample3 * 0.22 + sample4 * 0.08;
}

vec3 SampleCRTColor( vec2 uv ) {
	vec3 beam = SampleHorizontalBeam( uv );
	vec2 radial = uv - 0.5;
	float spread = 1.0 + length( radial ) * 2.25;
	vec2 chroma = vec2(
		chromaticAberration * invTexSize.x * spread,
		chromaticAberration * invTexSize.y * 0.35 * spread );

	vec3 chromaColor;
	chromaColor.r = texture( u_tex0, ( uv + chroma ) * texScale ).r;
	chromaColor.g = beam.g;
	chromaColor.b = texture( u_tex0, ( uv - chroma ) * texScale ).b;

	float mixFactor = clamp( chromaticAberration * 0.35, 0.0, 0.35 );
	return mix( beam, chromaColor, mixFactor );
}

float ScanlineFactor( float luma ) {
	float phase = gl_FragCoord.y * 3.14159265 + sin( timeSeconds * 7.0 ) * 0.35;
	float wave = 0.5 + 0.5 * cos( phase );
	wave *= wave;

	float darkFloor = 0.22 + luma * 0.35;
	float lineValue = mix( darkFloor, 1.0, wave );
	return mix( 1.0, lineValue, scanlineStrength );
}

vec3 PhosphorMask( void ) {
	float column = mod( floor( gl_FragCoord.x ), 3.0 );
	vec3 triad;
	if ( column < 0.5 ) {
		triad = vec3( 1.18, 0.80, 0.80 );
	} else if ( column < 1.5 ) {
		triad = vec3( 0.80, 1.18, 0.80 );
	} else {
		triad = vec3( 0.80, 0.80, 1.18 );
	}

	float slot = ( mod( floor( gl_FragCoord.y ), 2.0 ) < 0.5 ) ? 1.0 : 0.94;
	return mix( vec3( 1.0 ), triad * slot, maskStrength );
}

void main() {
	vec2 baseUV = v_texCoord;
	vec4 originalSample = texture( u_tex0, ( baseUV ) * texScale );
	vec2 warpedUV = WarpUV( baseUV );
	float screenMask = ScreenMask( warpedUV );

	if ( screenMask <= 0.0 ) {
		fragColor = vec4( 0.0, 0.0, 0.0, PRESENT_ALPHA );
		return;
	}

	vec3 crtColor = SampleCRTColor( warpedUV );
	float luma = dot( crtColor, vec3( 0.2126, 0.7152, 0.0722 ) );
	crtColor *= ScanlineFactor( luma );
	crtColor *= PhosphorMask();

	float edge = dot( warpedUV * 2.0 - 1.0, warpedUV * 2.0 - 1.0 );
	float vignette = clamp( 1.0 - edge * 0.22, 0.0, 1.0 );
	float shimmer = 0.985 + 0.015 * sin( gl_FragCoord.y * 0.35 + timeSeconds * 11.0 );
	crtColor *= mix( 1.0, vignette * shimmer, 0.85 );
	crtColor *= screenMask;

	vec3 finalColor = clamp( mix( originalSample.rgb, crtColor, crtAmount ), 0.0, 1.0 );
#if defined( PROGRAM_A )
	// the present's colour mapping (r_brightness, r_gamma) after it, as the GL module's back buffer passes
	finalColor = pow( clamp( finalColor * rp_color.x, 0.0, 1.0 ), vec3( rp_color.y ) );
#endif
	fragColor = vec4( finalColor, PRESENT_ALPHA );
}
)glsl";

/*
===============================================================================

	postSMAA: the GL module's r_postAA passes (glprogs/smaa_edge.fs, smaa_weights.fs, smaa_blend.fs, the
	materials RenderSystem.cpp's ApplyScenePostAA draws): 0 the edges, PROGRAM_A the blend weights, PROGRAM_B the
	blend. The scene target's colour is the source, and the blend is what draws the view into the frame
	(gles3_Targets.cpp's RB_GLES3_EndSceneTarget): no copy of the view.

===============================================================================
*/
static const char *const gles3PostSMAAFS = R"glsl(
uniform mediump sampler2D u_tex0;	// edge: the scene; weights: the edges; blend: the scene
uniform mediump sampler2D u_tex1;	// weights: _smaaArea; blend: the weights
uniform mediump sampler2D u_tex2;	// weights: _smaaSearch
uniform vec4 rp_post0;		// xy invTexSize (one view pixel), zw texSize (the view's)
uniform vec4 rp_post1;		// the scene texture's coordinates of view uv: xy scale, zw offset
uniform vec4 rp_post2;		// quality: x edge mode (0 luma, 1 colour), y threshold, z search steps, w local contrast adaptation
uniform vec4 rp_post3;		// sourceColorSpace
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
#define invTexSize rp_post0.xy
#define texSize rp_post0.zw
#define colorTransform rp_post1
#define quality rp_post2
#define sourceColorSpace rp_post3
#if defined( PROGRAM_A )
const float kAreaMaxDistance = 16.0;
const vec2 kAreaTexPixelSize = vec2( 1.0 / 160.0, 1.0 / 560.0 );
const float kAreaTexSubtexSize = 1.0 / 7.0;
const vec2 kSearchTexSize = vec2( 66.0, 33.0 );
const vec2 kSearchTexPackedSize = vec2( 64.0, 16.0 );

float MaxSearchSteps() {
	return clamp( quality.z, 1.0, 32.0 );
}

vec2 RoundVec2( vec2 value ) {
	return floor( value + vec2( 0.5, 0.5 ) );
}

float SampleSearchLength( vec2 e, float offsetValue ) {
	vec2 scale = kSearchTexSize * vec2( 0.5, -1.0 );
	vec2 bias = kSearchTexSize * vec2( offsetValue, 1.0 );

	scale += vec2( -1.0, 1.0 );
	bias += vec2( 0.5, -0.5 );

	scale /= kSearchTexPackedSize;
	bias /= kSearchTexPackedSize;

	return textureLod( u_tex2, scale * e + bias, 0.0 ).r;
}

float SearchXLeft( vec2 texcoord, float endValue ) {
	vec2 e = vec2( 0.0, 1.0 );
	float stepX = 2.0 * invTexSize.x;
	while ( texcoord.x > endValue && e.g > 0.8281 && e.r == 0.0 ) {
		e = textureLod( u_tex0, texcoord, 0.0 ).rg;
		texcoord.x -= stepX;
	}

	float offsetValue = -( 255.0 / 127.0 ) * SampleSearchLength( e, 0.0 ) + 3.25;
	return invTexSize.x * offsetValue + texcoord.x;
}

float SearchXRight( vec2 texcoord, float endValue ) {
	vec2 e = vec2( 0.0, 1.0 );
	float stepX = 2.0 * invTexSize.x;
	while ( texcoord.x < endValue && e.g > 0.8281 && e.r == 0.0 ) {
		e = textureLod( u_tex0, texcoord, 0.0 ).rg;
		texcoord.x += stepX;
	}

	float offsetValue = -( 255.0 / 127.0 ) * SampleSearchLength( e, 0.5 ) + 3.25;
	return -invTexSize.x * offsetValue + texcoord.x;
}

float SearchYUp( vec2 texcoord, float endValue ) {
	vec2 e = vec2( 1.0, 0.0 );
	float stepY = 2.0 * invTexSize.y;
	while ( texcoord.y > endValue && e.r > 0.8281 && e.g == 0.0 ) {
		e = textureLod( u_tex0, texcoord, 0.0 ).rg;
		texcoord.y -= stepY;
	}

	float offsetValue = -( 255.0 / 127.0 ) * SampleSearchLength( e.gr, 0.0 ) + 3.25;
	return invTexSize.y * offsetValue + texcoord.y;
}

float SearchYDown( vec2 texcoord, float endValue ) {
	vec2 e = vec2( 1.0, 0.0 );
	float stepY = 2.0 * invTexSize.y;
	while ( texcoord.y < endValue && e.r > 0.8281 && e.g == 0.0 ) {
		e = textureLod( u_tex0, texcoord, 0.0 ).rg;
		texcoord.y += stepY;
	}

	float offsetValue = -( 255.0 / 127.0 ) * SampleSearchLength( e.gr, 0.5 ) + 3.25;
	return -invTexSize.y * offsetValue + texcoord.y;
}

vec2 SampleArea( vec2 dist, float e1, float e2, float offsetValue ) {
	vec2 texcoord = vec2( kAreaMaxDistance, kAreaMaxDistance ) * RoundVec2( 4.0 * vec2( e1, e2 ) ) + dist;
	texcoord = kAreaTexPixelSize * texcoord + 0.5 * kAreaTexPixelSize;
	texcoord.y = kAreaTexSubtexSize * offsetValue + texcoord.y;
	return textureLod( u_tex1, texcoord, 0.0 ).rg;
}

void main() {
	vec2 texcoord = v_texCoord;
	vec2 e = textureLod( u_tex0, texcoord, 0.0 ).rg;
	if ( e.r == 0.0 && e.g == 0.0 ) {
		discard;
	}

	vec2 rtSize = max( texSize, vec2( 1.0, 1.0 ) );
	vec2 pixcoord = texcoord * rtSize;
	float maxSearchSteps = MaxSearchSteps();

	vec4 offset0 = invTexSize.xyxy * vec4( -0.25, -0.125, 1.25, -0.125 ) + texcoord.xyxy;
	vec4 offset1 = invTexSize.xyxy * vec4( -0.125, -0.25, -0.125, 1.25 ) + texcoord.xyxy;
	vec4 offset2 = vec4( invTexSize.x, invTexSize.x, invTexSize.y, invTexSize.y ) *
		( vec4( -2.0, 2.0, -2.0, 2.0 ) * maxSearchSteps ) +
		vec4( offset0.x, offset0.z, offset1.y, offset1.w );

	vec4 weights = vec4( 0.0, 0.0, 0.0, 0.0 );

	if ( e.g > 0.0 ) {
		vec3 coords;
		coords.x = SearchXLeft( offset0.xy, offset2.x );
		coords.y = offset1.y;
		float leftEdge = textureLod( u_tex0, coords.xy, 0.0 ).r;

		coords.z = SearchXRight( offset0.zw, offset2.y );
		vec2 d = abs( RoundVec2( rtSize.xx * vec2( coords.x, coords.z ) - pixcoord.xx ) );
		vec2 sqrtD = sqrt( d );
		float rightEdge = textureLod( u_tex0, coords.zy + vec2( invTexSize.x, 0.0 ), 0.0 ).r;

		weights.rg = SampleArea( sqrtD, leftEdge, rightEdge, 0.0 );
	}

	if ( e.r > 0.0 ) {
		vec3 coords;
		coords.y = SearchYUp( offset1.xy, offset2.z );
		coords.x = offset0.x;
		float topEdge = textureLod( u_tex0, coords.xy, 0.0 ).g;

		coords.z = SearchYDown( offset1.zw, offset2.w );
		vec2 d = abs( RoundVec2( rtSize.yy * vec2( coords.y, coords.z ) - pixcoord.yy ) );
		vec2 sqrtD = sqrt( d );
		float bottomEdge = textureLod( u_tex0, coords.xz + vec2( 0.0, invTexSize.y ), 0.0 ).g;

		weights.ba = SampleArea( sqrtD, topEdge, bottomEdge, 0.0 );
	}

	fragColor = weights;
}
#elif defined( PROGRAM_B )
void main() {
	vec2 texcoord = v_texCoord;

	vec4 a;
	a.x = textureLod( u_tex1, texcoord + vec2( invTexSize.x, 0.0 ), 0.0 ).a;
	a.y = textureLod( u_tex1, texcoord + vec2( 0.0, invTexSize.y ), 0.0 ).g;
	a.wz = textureLod( u_tex1, texcoord, 0.0 ).xz;

	if ( dot( a, vec4( 1.0, 1.0, 1.0, 1.0 ) ) < 0.00001 ) {
		fragColor = textureLod( u_tex0, texcoord * colorTransform.xy + colorTransform.zw, 0.0 );
		return;
	}

	bool horizontal = max( a.x, a.z ) > max( a.y, a.w );
	vec4 blendingOffset = vec4( 0.0, a.y, 0.0, a.w );
	vec2 blendingWeight = a.yw;

	if ( horizontal ) {
		blendingOffset = vec4( a.x, 0.0, a.z, 0.0 );
		blendingWeight = a.xz;
	}

	blendingWeight /= max( dot( blendingWeight, vec2( 1.0, 1.0 ) ), 0.00001 );

	vec4 blendingCoord = blendingOffset * vec4( invTexSize.xy, -invTexSize.xy ) + texcoord.xyxy;
	vec4 color = blendingWeight.x * textureLod( u_tex0, blendingCoord.xy * colorTransform.xy + colorTransform.zw, 0.0 );
	color += blendingWeight.y * textureLod( u_tex0, blendingCoord.zw * colorTransform.xy + colorTransform.zw, 0.0 );

	fragColor = color;
}
#else
const vec3 kLumaWeights = vec3( 0.2126, 0.7152, 0.0722 );
const float kSourceColorSpaceLegacyPerceptualLDR = 0.0;
const float kSourceColorSpaceLinearLDR = 1.0;
const float kEdgeModeColor = 1.0;

float EdgeThreshold() {
	return max( quality.y, 0.0001 );
}

float LocalContrastAdaptationFactor() {
	return max( quality.w, 0.0 );
}

vec3 ToSMAAPerceptualColor( vec3 color ) {
	color = clamp( color, vec3( 0.0, 0.0, 0.0 ), vec3( 1.0, 1.0, 1.0 ) );

	if ( abs( sourceColorSpace.x - kSourceColorSpaceLegacyPerceptualLDR ) < 0.5 ) {
		return color;
	}

	if ( abs( sourceColorSpace.x - kSourceColorSpaceLinearLDR ) < 0.5 ) {
		float gamma = max( sourceColorSpace.y, 0.0001 );
		return pow( color, vec3( 1.0 / gamma ) );
	}

	return color;
}

vec3 SamplePerceptualColor( vec2 uv ) {
	return ToSMAAPerceptualColor( textureLod( u_tex0, uv * colorTransform.xy + colorTransform.zw, 0.0 ).rgb );
}

float ColorDelta( vec3 a, vec3 b ) {
	vec3 delta = abs( a - b );
	return max( max( delta.r, delta.g ), delta.b );
}

void main() {
	vec2 texcoord = v_texCoord;
	vec4 offset0 = invTexSize.xyxy * vec4( -1.0, 0.0, 0.0, -1.0 ) + texcoord.xyxy;
	float threshold = EdgeThreshold();
	bool colorMode = abs( quality.x - kEdgeModeColor ) < 0.5;

	vec3 color = SamplePerceptualColor( texcoord );
	vec3 colorLeft = SamplePerceptualColor( offset0.xy );
	vec3 colorTop = SamplePerceptualColor( offset0.zw );

	vec4 delta;
	if ( colorMode ) {
		delta.xy = vec2(
			ColorDelta( color, colorLeft ),
			ColorDelta( color, colorTop ) );
	} else {
		float luma = dot( color, kLumaWeights );
		delta.xy = abs( luma - vec2(
			dot( colorLeft, kLumaWeights ),
			dot( colorTop, kLumaWeights ) ) );
	}

	vec2 edges = step( vec2( threshold, threshold ), delta.xy );
	if ( dot( edges, vec2( 1.0, 1.0 ) ) == 0.0 ) {
		discard;
	}

	vec4 offset1 = invTexSize.xyxy * vec4( 1.0, 0.0, 0.0, 1.0 ) + texcoord.xyxy;
	vec4 offset2 = invTexSize.xyxy * vec4( -2.0, 0.0, 0.0, -2.0 ) + texcoord.xyxy;
	float localContrastAdaptationFactor = LocalContrastAdaptationFactor();

	vec3 colorRight = SamplePerceptualColor( offset1.xy );
	vec3 colorBottom = SamplePerceptualColor( offset1.zw );
	if ( colorMode ) {
		delta.zw = vec2(
			ColorDelta( color, colorRight ),
			ColorDelta( color, colorBottom ) );
	} else {
		float luma = dot( color, kLumaWeights );
		delta.zw = abs( luma - vec2(
			dot( colorRight, kLumaWeights ),
			dot( colorBottom, kLumaWeights ) ) );
	}

	vec2 maxDelta = max( delta.xy, delta.zw );

	vec3 colorLeftLeft = SamplePerceptualColor( offset2.xy );
	vec3 colorTopTop = SamplePerceptualColor( offset2.zw );
	if ( colorMode ) {
		delta.zw = vec2(
			ColorDelta( colorLeft, colorLeftLeft ),
			ColorDelta( colorTop, colorTopTop ) );
	} else {
		delta.zw = abs( vec2(
			dot( colorLeft, kLumaWeights ),
			dot( colorTop, kLumaWeights ) ) - vec2(
			dot( colorLeftLeft, kLumaWeights ),
			dot( colorTopTop, kLumaWeights ) ) );
	}

	maxDelta = max( maxDelta, delta.zw );
	float finalDelta = max( maxDelta.x, maxDelta.y );

	edges *= step( vec2( finalDelta, finalDelta ), vec2( localContrastAdaptationFactor, localContrastAdaptationFactor ) * delta.xy );
	fragColor = vec4( edges, 0.0, 0.0 );
}
#endif
)glsl";

/*
===============================================================================

	postTemporal: the GL module's builtin/temporal_resolve (draw_common.cpp's RB_EnsureTemporalResolveProgram):
	temporal AA and its upscale, and the screen space reflections and diffuse GI of the presentation tail
	(r_rendererSSR, r_rendererSSGI). postTemporalPresent: its scene depth-aware present, with contrast adaptive
	sharpening (r_temporalAASharpness). gles3_Post.cpp draws both at the scene target's end.

===============================================================================
*/
static const char *const gles3PostTemporalFS = R"glsl(
uniform highp sampler2D u_tex0;		// Scene: the scene target's colour (its scene region: sceneTransform)
uniform highp sampler2D u_tex1;		// DepthBuffer: the scene's depth, the scene's size
uniform highp sampler2D u_tex2;		// History: the output's size
uniform highp sampler2D u_tex3;		// VelocityBuffer: the scene's size
uniform vec4 rp_post0;		// xy InvSceneSize, zw OutputSize
uniform vec4 rp_post1;		// CurrentReconstructInfo
uniform vec4 rp_post2;		// PreviousProjectInfo
uniform vec4 rp_post3;		// xy DepthProjection, zw CurrentJitter
uniform vec4 rp_post4, rp_post5, rp_post6, rp_post7;		// the current view's origin and axes
uniform vec4 rp_post8, rp_post9, rp_post10, rp_post11;		// the previous view's
uniform vec4 rp_post12;		// TemporalParams
uniform vec4 rp_post13;		// MotionParams
uniform vec4 rp_post14;		// ReactiveRegion0
uniform vec4 rp_post15;		// ReactiveRegion1
uniform vec4 rp_user0;		// ScreenEffects0
uniform vec4 rp_user1;		// ScreenEffects1
uniform vec4 rp_user2;		// x PreserveFarDepth
uniform vec4 rp_user3;		// the scene texture's coordinates of scene uv: xy scale, zw offset
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
#define InvSceneSize rp_post0.xy
#define OutputSize rp_post0.zw
#define CurrentReconstructInfo rp_post1
#define PreviousProjectInfo rp_post2
#define DepthProjection rp_post3.xy
#define CurrentJitter rp_post3.zw
#define CurrentViewOrigin rp_post4
#define CurrentViewAxis0 rp_post5
#define CurrentViewAxis1 rp_post6
#define CurrentViewAxis2 rp_post7
#define PreviousViewOrigin rp_post8
#define PreviousViewAxis0 rp_post9
#define PreviousViewAxis1 rp_post10
#define PreviousViewAxis2 rp_post11
#define TemporalParams rp_post12
#define MotionParams rp_post13
#define ReactiveRegion0 rp_post14
#define ReactiveRegion1 rp_post15
#define ScreenEffects0 rp_user0
#define ScreenEffects1 rp_user1
#define PreserveFarDepth rp_user2.x
// the scene region of the scene target, kept off the texels around it
// the motion vectors' RGB10_A2 (postMotionVectors' EncodeVelocity)
vec2 DecodeVelocity( vec2 e ) {
	vec2 s = e * 2.0 - 1.0;
	return sign( s ) * s * s * 256.0;
}
vec4 SceneTex( vec2 uv ) {
	uv = clamp( uv, 0.5 * InvSceneSize, vec2( 1.0 ) - 0.5 * InvSceneSize );
	return texture( u_tex0, uv * rp_user3.xy + rp_user3.zw );
}
float ViewZFromDepth( float depth ) {
	float denom = depth * 2.0 - 1.0 + DepthProjection.x;
	if ( abs( denom ) < 0.00001 ) denom = denom < 0.0 ? -0.00001 : 0.00001;
	return -DepthProjection.y / denom;
}
vec3 CurrentViewToWorldDirection( vec3 viewPos ) {
	return CurrentViewAxis0.xyz * ( -viewPos.z )
		+ CurrentViewAxis1.xyz * ( -viewPos.x )
		+ CurrentViewAxis2.xyz * viewPos.y;
}
vec3 WorldToPreviousViewDirection( vec3 worldDirection ) {
	return vec3( -dot( worldDirection, PreviousViewAxis1.xyz ),
		dot( worldDirection, PreviousViewAxis2.xyz ),
		-dot( worldDirection, PreviousViewAxis0.xyz ) );
}
vec2 ProjectPreviousView( vec3 previousViewPosition ) {
	float w = -previousViewPosition.z;
	if ( abs( w ) < 0.00001 ) return vec2( -1000.0 );
	vec2 clipXY = PreviousProjectInfo.xy * previousViewPosition.xy
		+ PreviousProjectInfo.zw * previousViewPosition.z;
	return clipXY / w * 0.5 + 0.5;
}
vec2 CameraPreviousUV( vec2 uv, float depth ) {
	vec2 ndc = uv * 2.0 - 1.0;
	if ( depth >= 0.99999 ) {
		vec3 ray = vec3( -( ndc.x + CurrentReconstructInfo.z ) * CurrentReconstructInfo.x,
			-( ndc.y + CurrentReconstructInfo.w ) * CurrentReconstructInfo.y, -1.0 );
		return ProjectPreviousView( WorldToPreviousViewDirection( CurrentViewToWorldDirection( ray ) ) );
	}
	float viewZ = ViewZFromDepth( depth );
	vec3 viewPosition = vec3( -viewZ * ( ndc.x + CurrentReconstructInfo.z ) * CurrentReconstructInfo.x,
		-viewZ * ( ndc.y + CurrentReconstructInfo.w ) * CurrentReconstructInfo.y, viewZ );
	vec3 delta = CurrentViewToWorldDirection( viewPosition )
		+ ( CurrentViewOrigin.xyz - PreviousViewOrigin.xyz );
	return ProjectPreviousView( vec3( -dot( delta, PreviousViewAxis1.xyz ),
		dot( delta, PreviousViewAxis2.xyz ), -dot( delta, PreviousViewAxis0.xyz ) ) );
}
float MaxComponent( vec3 value ) { return max( value.x, max( value.y, value.z ) ); }
float Luma( vec3 c ) { return dot( c, vec3( 0.25, 0.5, 0.25 ) ); }
vec3 RGBToYCoCg( vec3 c ) {
	return vec3( 0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b );
}
vec3 YCoCgToRGB( vec3 c ) { return vec3( c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z ); }
vec3 SampleHistory( vec2 uv ) {
	vec2 position = uv * OutputSize;
	vec2 center = floor( position - 0.5 ) + 0.5;
	vec2 f = position - center;
	vec2 f2 = f * f;
	vec2 f3 = f2 * f;
	vec2 w0 = -0.5 * f3 + f2 - 0.5 * f;
	vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
	vec2 w2 = -1.5 * f3 + 2.0 * f2 + 0.5 * f;
	vec2 w3 = 0.5 * f3 - 0.5 * f2;
	vec2 w12 = w1 + w2;
	vec2 invSize = 1.0 / OutputSize;
	vec2 tc12 = ( center + w2 / w12 ) * invSize;
	vec2 tc0 = ( center - 1.0 ) * invSize;
	vec2 tc3 = ( center + 2.0 ) * invSize;
	vec3 sum = texture( u_tex2, vec2( tc12.x, tc0.y ) ).rgb * ( w12.x * w0.y )
		+ texture( u_tex2, vec2( tc0.x, tc12.y ) ).rgb * ( w0.x * w12.y )
		+ texture( u_tex2, tc12 ).rgb * ( w12.x * w12.y )
		+ texture( u_tex2, vec2( tc3.x, tc12.y ) ).rgb * ( w3.x * w12.y )
		+ texture( u_tex2, vec2( tc12.x, tc3.y ) ).rgb * ( w12.x * w3.y );
	float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
	return max( sum / max( weight, 0.0001 ), vec3( 0.0 ) );
}
vec3 ClipToBox( vec3 value, vec3 boxMin, vec3 boxMax ) {
	vec3 center = 0.5 * ( boxMax + boxMin );
	vec3 extents = 0.5 * ( boxMax - boxMin ) + vec3( 0.0001 );
	vec3 offset = value - center;
	vec3 units = abs( offset / extents );
	float largest = MaxComponent( units );
	return largest > 1.0 ? center + offset / largest : value;
}
bool InsideReactiveRegion( vec2 uv, vec4 region ) {
	return region.z > region.x && region.w > region.y
		&& uv.x >= region.x && uv.y >= region.y
		&& uv.x < region.z && uv.y < region.w;
}
bool ScreenEffectEnabled( float bitValue ) {
	return mod( floor( ScreenEffects0.x / bitValue ), 2.0 ) > 0.5;
}
vec3 CurrentViewPosition( vec2 uv, float depth ) {
	vec2 ndc = uv * 2.0 - 1.0;
	float viewZ = ViewZFromDepth( depth );
	return vec3( -viewZ * ( ndc.x + CurrentReconstructInfo.z ) * CurrentReconstructInfo.x,
		-viewZ * ( ndc.y + CurrentReconstructInfo.w ) * CurrentReconstructInfo.y, viewZ );
}
vec2 ProjectCurrentView( vec3 viewPosition ) {
	float w = -viewPosition.z;
	if ( w <= 0.00001 ) return vec2( -1000.0 );
	vec2 clipXY = vec2( viewPosition.x / CurrentReconstructInfo.x,
		viewPosition.y / CurrentReconstructInfo.y )
		+ CurrentReconstructInfo.zw * viewPosition.z;
	return clipXY / w * 0.5 + 0.5;
}
vec3 DepthNormal( vec2 uv, vec3 centerPosition ) {
	vec2 dx = vec2( InvSceneSize.x, 0.0 );
	vec2 dy = vec2( 0.0, InvSceneSize.y );
	vec2 leftUV = clamp( uv - dx, vec2( 0.0 ), vec2( 1.0 ) );
	vec2 rightUV = clamp( uv + dx, vec2( 0.0 ), vec2( 1.0 ) );
	vec2 downUV = clamp( uv - dy, vec2( 0.0 ), vec2( 1.0 ) );
	vec2 upUV = clamp( uv + dy, vec2( 0.0 ), vec2( 1.0 ) );
	vec3 tangentX = CurrentViewPosition( rightUV, texture( u_tex1, rightUV ).r )
		- CurrentViewPosition( leftUV, texture( u_tex1, leftUV ).r );
	vec3 tangentY = CurrentViewPosition( upUV, texture( u_tex1, upUV ).r )
		- CurrentViewPosition( downUV, texture( u_tex1, downUV ).r );
	vec3 normalCross = cross( tangentX, tangentY );
	float normalLengthSquared = dot( normalCross, normalCross );
	vec3 normal = normalLengthSquared > 1.0e-12 ? normalCross * inversesqrt( normalLengthSquared ) : vec3( 0.0, 0.0, 1.0 );
	if ( dot( normal, -centerPosition ) < 0.0 ) normal = -normal;
	return normal;
}
float Luminance( vec3 color ) { return dot( color, vec3( 0.2126, 0.7152, 0.0722 ) ); }
vec3 ApplyScreenSpaceGI( vec3 baseColor, vec2 uv, float depth, vec3 position, vec3 normal ) {
	if ( !ScreenEffectEnabled( 4.0 ) || MotionParams.z < 0.5 || depth >= 0.99999 ) return baseColor;
	vec3 indirect = vec3( 0.0 );
	float totalWeight = 0.0;
	// a phone's budget: four taps over the same reach as the eight of the GL module
	for ( int i = 0; i < 4; ++i ) {
		float fi = float( i ) * 2.0;
		float angle = fi * 2.39996323;
		vec2 offset = vec2( cos( angle ), sin( angle ) ) * ( 2.0 + fi * 1.5 ) * InvSceneSize;
		vec2 sampleUV = clamp( uv + offset, vec2( 0.0 ), vec2( 1.0 ) );
		float sampleDepth = texture( u_tex1, sampleUV ).r;
		if ( sampleDepth >= 0.99999 ) continue;
		vec3 samplePosition = CurrentViewPosition( sampleUV, sampleDepth );
		vec3 delta = samplePosition - position;
		float deltaLength = length( delta );
		if ( deltaLength <= 0.0001 ) continue;
		float distanceWeight = 1.0 - smoothstep( 0.0, max( 24.0, abs( position.z ) * 0.18 ), deltaLength );
		float facing = max( dot( normal, delta / deltaLength ), 0.0 );
		float weight = distanceWeight * ( 0.20 + 0.80 * facing );
		indirect += SceneTex( sampleUV ).rgb * weight;
		totalWeight += weight;
	}
	indirect /= max( totalWeight, 0.0001 );
	float receive = 0.08 + 0.12 * ( 1.0 - clamp( Luminance( baseColor ), 0.0, 1.0 ) );
	return baseColor + indirect * ScreenEffects1.w * receive;
}
vec3 ApplyScreenSpaceReflection( vec3 baseColor, vec2 uv, float depth, vec3 position, vec3 normal ) {
	if ( !ScreenEffectEnabled( 2.0 ) || MotionParams.z < 0.5 || depth >= 0.99999 ) return baseColor;
	vec3 incident = normalize( position );
	vec3 rayDirection = normalize( reflect( incident, normal ) );
	float stepCount = clamp( floor( ScreenEffects1.z + 0.5 ), 4.0, 16.0 );
	float stepLength = ScreenEffects1.y / stepCount;
	vec3 rayPosition = position + normal * max( 1.0, abs( position.z ) * 0.002 );
	vec3 hitColor = baseColor;
	float hitWeight = 0.0;
	for ( int i = 0; i < 16; ++i ) {
		if ( float( i ) >= stepCount ) break;
		rayPosition += rayDirection * stepLength;
		if ( rayPosition.z >= -0.5 ) break;
		vec2 rayUV = ProjectCurrentView( rayPosition );
		if ( rayUV.x <= 0.0 || rayUV.y <= 0.0 || rayUV.x >= 1.0 || rayUV.y >= 1.0 ) break;
		float rayDepth = texture( u_tex1, rayUV ).r;
		if ( rayDepth >= 0.99999 ) continue;
		float sceneZ = ViewZFromDepth( rayDepth );
		float thickness = max( 4.0, abs( rayPosition.z ) * 0.02 );
		float crossing = sceneZ - rayPosition.z;
		if ( i > 0 && crossing >= 0.0 && crossing < thickness ) {
			vec2 edge = smoothstep( vec2( 0.0 ), vec2( 0.08 ), rayUV )
				* smoothstep( vec2( 0.0 ), vec2( 0.08 ), vec2( 1.0 ) - rayUV );
			hitColor = SceneTex( rayUV ).rgb;
			hitWeight = edge.x * edge.y;
			break;
		}
	}
	float facing = clamp( dot( -incident, normal ), 0.0, 1.0 );
	float fresnel = 0.04 + 0.96 * pow( 1.0 - facing, 5.0 );
	return mix( baseColor, hitColor, hitWeight * fresnel * ScreenEffects1.x );
}
void main() {
	vec2 outputUV = v_texCoord;
	vec2 sceneUV = clamp( outputUV - CurrentJitter * MotionParams.w, vec2( 0.0 ), vec2( 1.0 ) );
	float centerDepth = texture( u_tex1, sceneUV ).r;
	if ( MotionParams.w > 0.5 && MotionParams.z > 0.5 && centerDepth >= 0.99999
			&& texture( u_tex1, outputUV ).r >= 0.99999
			&& ( MotionParams.x < 0.5 || texture( u_tex3, sceneUV ).b <= 0.0 ) ) {
		sceneUV = outputUV;
	}
	vec4 current = SceneTex( sceneUV );
	if ( ScreenEffects0.x > 0.5 ) {
		vec3 centerPosition = centerDepth < 0.99999 ? CurrentViewPosition( sceneUV, centerDepth ) : vec3( 0.0, 0.0, -ScreenEffects0.z );
		vec3 centerNormal = centerDepth < 0.99999 ? DepthNormal( sceneUV, centerPosition ) : vec3( 0.0, 0.0, 1.0 );
		current.rgb = ApplyScreenSpaceGI( current.rgb, sceneUV, centerDepth, centerPosition, centerNormal );
		current.rgb = ApplyScreenSpaceReflection( current.rgb, sceneUV, centerDepth, centerPosition, centerNormal );
	}
	vec3 moment1 = vec3( 0.0 );
	vec3 moment2 = vec3( 0.0 );
	vec3 sampleMin = vec3( 1.0e20 );
	vec3 sampleMax = vec3( -1.0e20 );
	float depthMin = centerDepth;
	float depthMax = centerDepth;
	vec2 closestUV = sceneUV;
	for ( int y = -1; y <= 1; ++y ) {
		for ( int x = -1; x <= 1; ++x ) {
			vec2 sampleUV = clamp( sceneUV + vec2( float( x ), float( y ) ) * InvSceneSize, vec2( 0.0 ), vec2( 1.0 ) );
			vec3 sampleColor = ( x == 0 && y == 0 ) ? current.rgb : SceneTex( sampleUV ).rgb;
			vec3 sampleYCoCg = RGBToYCoCg( sampleColor );
			moment1 += sampleYCoCg;
			moment2 += sampleYCoCg * sampleYCoCg;
			sampleMin = min( sampleMin, sampleYCoCg );
			sampleMax = max( sampleMax, sampleYCoCg );
			float sampleDepth = texture( u_tex1, sampleUV ).r;
			if ( sampleDepth < depthMin ) closestUV = sampleUV;
			depthMin = min( depthMin, sampleDepth );
			depthMax = max( depthMax, sampleDepth );
		}
	}
	vec3 mean = moment1 / 9.0;
	vec3 sigma = sqrt( max( moment2 / 9.0 - mean * mean, vec3( 0.0 ) ) );
	float clipSigma = 1.25 * clamp( OutputSize.x * InvSceneSize.x, 1.0, 3.0 );
	vec3 neighborhoodMin = max( mean - sigma * clipSigma, sampleMin );
	vec3 neighborhoodMax = min( mean + sigma * clipSigma, sampleMax );
	vec4 closestVelocity = MotionParams.x > 0.5 ? texture( u_tex3, closestUV ) : vec4( 0.0 );
	vec4 centerVelocity = MotionParams.x > 0.5 ? texture( u_tex3, sceneUV ) : vec4( 0.0 );
	vec4 objectVelocity = closestVelocity.a > 0.5 ? closestVelocity : centerVelocity;
	float reactiveMask = max( closestVelocity.b, centerVelocity.b );
	bool objectValid = objectVelocity.a > 0.5;
	bool cameraValid = MotionParams.y > 0.5 && MotionParams.z > 0.5;
	vec2 previousUV = cameraValid ? outputUV + ( CameraPreviousUV( sceneUV, depthMin ) - sceneUV ) : outputUV;
	if ( objectValid ) previousUV = outputUV - DecodeVelocity( objectVelocity.xy ) * InvSceneSize;
	bool inside = previousUV.x >= 0.0 && previousUV.y >= 0.0 && previousUV.x <= 1.0 && previousUV.y <= 1.0;
	bool historyUsable = TemporalParams.z > 0.5 && inside && ( objectValid || cameraValid );
	vec3 historyRaw = historyUsable ? SampleHistory( previousUV ) : current.rgb;
	vec3 historyClamped = YCoCgToRGB( ClipToBox( RGBToYCoCg( historyRaw ), neighborhoodMin, neighborhoodMax ) );
	vec2 velocityPixels = ( outputUV - previousUV ) * OutputSize;
	float speed = length( velocityPixels );
	float depthReactive = MotionParams.z > 0.5
		? smoothstep( 0.001, 0.02, depthMax - depthMin ) * smoothstep( 0.5, 4.0, speed ) * 0.5 : 0.0;
	float packetReactive = ( InsideReactiveRegion( outputUV, ReactiveRegion0 )
		|| InsideReactiveRegion( outputUV, ReactiveRegion1 ) ) ? 1.0 : 0.0;
	float reactive = clamp( max( max( reactiveMask * TemporalParams.y, packetReactive ), depthReactive ), 0.0, 1.0 );
	if ( !historyUsable || reactiveMask >= 0.999 ) reactive = 1.0;
	if ( MotionParams.w < 0.5 && reactive > 0.0 && ScreenEffects0.x < 0.5 ) {
		vec3 steady = SceneTex( clamp( outputUV - CurrentJitter, vec2( 0.0 ), vec2( 1.0 ) ) ).rgb;
		current.rgb = mix( current.rgb, steady, reactive );
	}
	float feedback = TemporalParams.x * ( 1.0 - 0.3 * smoothstep( 16.0, 96.0, speed ) );
	float sceneShare = min( 1.0, 1.0 / ( OutputSize.x * InvSceneSize.x ) );
	feedback += ( 1.0 - feedback ) * feedback * ( 1.0 - 0.5 * sceneShare ) * ( 1.0 - smoothstep( 0.05, 0.5, speed ) );
	float historyWeight = historyUsable ? feedback * ( 1.0 - reactive ) : 0.0;
	float currentWeight = ( 1.0 - historyWeight ) / ( 1.0 + Luma( current.rgb ) );
	float historyBlend = historyWeight / ( 1.0 + Luma( historyClamped ) );
	vec3 resolved = ( current.rgb * currentWeight + historyClamped * historyBlend )
		/ max( currentWeight + historyBlend, 0.0001 );
	if ( TemporalParams.w > 0.5 && TemporalParams.w < 1.5 ) {
		float magnitude = clamp( length( velocityPixels ) / 32.0, 0.0, 1.0 );
		vec2 direction = clamp( velocityPixels / 32.0, vec2( -1.0 ), vec2( 1.0 ) );
		resolved = vec3( direction * 0.5 + 0.5, 1.0 ) * magnitude;
	} else if ( TemporalParams.w > 1.5 && TemporalParams.w < 2.5 ) {
		resolved = vec3( reactive, reactive * 0.25, 0.0 );
	} else if ( TemporalParams.w > 2.5 ) {
		resolved = vec3( historyWeight );
	}
	if ( PreserveFarDepth > 0.5 && centerDepth >= 0.99999 ) discard;
	fragColor = vec4( resolved, current.a );
}
)glsl";

static const char *const gles3PostTemporalPresentFS = R"glsl(
uniform highp sampler2D u_tex0;		// the image presented
uniform vec4 rp_post0;		// xy UVOffset: the jitter a spatial present takes back
uniform vec4 rp_post1;		// PresentParams: x CAS sharpening (0 off), zw one texel of the image in output uv
uniform vec4 rp_post2;		// the image's coordinates of output uv: xy scale, zw offset
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
vec4 Image( vec2 uv ) {
	return texture( u_tex0, uv * rp_post2.xy + rp_post2.zw );
}
void main() {
	vec2 uv = clamp( v_texCoord - rp_post0.xy, vec2( 0.0 ), vec2( 1.0 ) );
	vec4 center = Image( uv );
	if ( rp_post1.x > 0.0 ) {
		// AMD CAS, cross pattern: sharpen less where the neighbourhood is already near black or white, so edges do
		// not ring
		vec3 north = Image( uv + vec2( 0.0, rp_post1.w ) ).rgb;
		vec3 south = Image( uv - vec2( 0.0, rp_post1.w ) ).rgb;
		vec3 east = Image( uv + vec2( rp_post1.z, 0.0 ) ).rgb;
		vec3 west = Image( uv - vec2( rp_post1.z, 0.0 ) ).rgb;
		vec3 lowest = min( center.rgb, min( min( north, south ), min( east, west ) ) );
		vec3 highest = max( center.rgb, max( max( north, south ), max( east, west ) ) );
		vec3 amount = sqrt( clamp( min( lowest, 2.0 - highest ) / max( highest, vec3( 0.0001 ) ), 0.0, 1.0 ) );
		vec3 weight = amount * ( -1.0 / mix( 8.0, 5.0, rp_post1.x ) );
		center.rgb = max( ( center.rgb + ( north + south + east + west ) * weight ) / ( 1.0 + 4.0 * weight ), vec3( 0.0 ) );
	}
	fragColor = center;
}
)glsl";

/*
===============================================================================

	postUnderwater: the GL module's underwater.fs (r_underwater*, idRenderSystem::SetUnderwaterView), over the main
	view after its glow (gles3_Post.cpp).

===============================================================================
*/
static const char *const gles3PostUnderwaterFS = R"glsl(
uniform highp sampler2D u_tex0;		// Scene
uniform highp sampler2D u_tex1;		// SceneDepth
uniform vec4 rp_post0;		// xy invTexSize, zw texScale (viewport size / scene texture size)
uniform vec4 rp_post1;		// xy depthProjection, z underwaterAmount, w timeSeconds
uniform vec4 rp_post2;		// xyz underwaterTint
uniform vec4 rp_post3;		// fogParams: x fogDistance, y hasDepth, z aspect
uniform vec4 rp_post4;		// effectParams0: x warp, y blur, z vignette, w caustics
uniform vec4 rp_post5;		// effectParams1: x bloom, y aberration, z particles
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
#define invTexSize rp_post0.xy
#define texScale rp_post0.zw
#define depthProjection rp_post1.xy
#define underwaterAmount rp_post1.z
#define timeSeconds rp_post1.w
#define underwaterTint rp_post2.xyz
#define fogParams rp_post3
#define effectParams0 rp_post4
#define effectParams1 rp_post5
const float PI = 3.14159265;

float ViewSpaceZFromDepth( float depth ) {
	float ndcDepth = depth * 2.0 - 1.0;
	float denom = ndcDepth + depthProjection.x;
	if ( abs( denom ) < 0.00001 ) {
		denom = ( denom < 0.0 ) ? -0.00001 : 0.00001;
	}
	return ( -depthProjection.y ) / denom;
}

// How far light travelled to reach the eye, as a fraction of this liquid's range. Without a depth
// buffer everything is treated as mid-range, which degrades to the old flat look rather than to
// nothing.
float TravelFraction( vec2 uv ) {
	if ( fogParams.y < 0.5 ) {
		return 0.5;
	}

	float depth = texture( u_tex1, uv ).x;
	if ( depth >= 0.9999 ) {
		return 1.0;		// sky, or nothing drawn: as far as this water goes
	}

	float viewZ = abs( ViewSpaceZFromDepth( depth ) );
	return clamp( viewZ / max( fogParams.x, 1.0 ), 0.0, 1.0 );
}

// Two crossed sine layers, in normalised view space. Deliberately low frequency: high frequency
// reads as noise on a moving image, not as water.
vec2 RefractionOffset( vec2 norm ) {
	float slow = timeSeconds * 0.9;
	float fast = timeSeconds * 1.7;

	float waveA = sin( norm.y * 11.0 + slow ) * 0.5 + sin( norm.y * 23.0 - fast * 0.6 ) * 0.5;
	float waveB = sin( norm.x *  8.0 - slow * 0.8 ) * 0.5 + sin( norm.x * 17.0 + fast * 0.4 ) * 0.5;

	// the horizontal wobble is the one the eye notices, so it gets the larger share
	return vec2( waveA, waveB * 0.55 ) * effectParams0.x;
}

float Hash( vec2 p ) {
	return fract( sin( dot( p, vec2( 12.9898, 78.233 ) ) ) * 43758.5453 );
}

// Six taps on a ring, rotated per pixel so the pattern does not line up with the view axes.
vec3 SoftFocus( vec2 uv, vec2 radius, vec2 uvMax ) {
	vec3 total = texture( u_tex0, uv ).rgb;
	if ( radius.x <= 0.0 ) {
		return total;
	}

	float angle = Hash( uv ) * PI * 2.0;

	for ( int i = 0; i < 6; i++ ) {
		float step = angle + float( i ) * ( PI / 3.0 );
		vec2 offset = vec2( cos( step ), sin( step ) ) * radius;
		total += texture( u_tex0, clamp( uv + offset, vec2( 0.0 ), uvMax ) ).rgb;
	}

	return total / 7.0;
}

// Bright-pass gathered over a widening spiral. Not a real mip chain - this is one pass - but two
// turns of twelve taps is enough for the soft halo that suspended particulate gives every light.
vec3 Bloom( vec2 uv, vec2 radius, vec2 uvMax ) {
	vec3 total = vec3( 0.0 );
	float angle = Hash( uv + vec2( 0.37, 0.11 ) ) * PI * 2.0;

	for ( int i = 0; i < 12; i++ ) {
		float t = ( float( i ) + 0.5 ) / 12.0;
		float step = angle + t * PI * 4.0;
		vec2 offset = vec2( cos( step ), sin( step ) ) * radius * sqrt( t );

		vec3 c = texture( u_tex0, clamp( uv + offset, vec2( 0.0 ), uvMax ) ).rgb;
		// keep only what is brighter than the scene's own mid tones, softly
		float bright = max( max( c.r, c.g ), c.b );
		total += c * smoothstep( 0.55, 1.0, bright ) * ( 1.0 - t * 0.5 );
	}

	return total / 12.0;
}

// A slow interference pattern standing in for light through a rippled surface. Additive and weak;
// it should be felt rather than seen.
float Caustics( vec2 norm ) {
	vec2 p = norm * 9.0;
	float t = timeSeconds * 0.6;
	float a = sin( p.x + t ) + sin( p.y * 1.3 - t * 0.8 );
	float b = sin( ( p.x + p.y ) * 0.7 - t * 1.1 );
	float pattern = ( a + b ) * 0.25 + 0.5;
	return pow( clamp( pattern, 0.0, 1.0 ), 3.0 );
}

// Marine snow: specks of suspended matter drifting up past the eye. Two sparse layers at different
// depths and speeds, so it has some parallax to it.
float Particles( vec2 norm ) {
	float total = 0.0;

	for ( int layer = 0; layer < 2; layer++ ) {
		float scale = 60.0 + float( layer ) * 45.0;
		float drift = timeSeconds * ( 0.02 + float( layer ) * 0.015 );

		vec2 p = norm * scale + vec2( sin( timeSeconds * 0.3 + float( layer ) ) * 0.5, -drift * scale );
		vec2 cell = floor( p );
		vec2 frac = fract( p ) - 0.5;

		float seed = Hash( cell + float( layer ) * 37.0 );
		if ( seed > 0.985 ) {
			float d = length( frac );
			total += ( 1.0 - smoothstep( 0.0, 0.35, d ) ) * ( 0.6 + 0.4 * seed );
		}
	}

	return total;
}

void main() {
	vec2 uv = v_texCoord;
	float amount = clamp( underwaterAmount, 0.0, 1.0 );

	if ( amount <= 0.0 ) {
		fragColor = vec4( texture( u_tex0, uv ).rgb, 1.0 );
		return;
	}

	// the last texel the view actually owns; sampling past it would drag in whatever else is
	// resident in the scene texture
	vec2 uvMax = texScale - invTexSize;
	vec2 norm = uv / max( texScale, vec2( 0.0001 ) );

	// Distance from the centre of the view, in normalised space so the mask tracks the frame
	// rather than the pixel aspect: 1 at the edge midpoints, ~1.41 in the corners.
	vec2 centred = norm * 2.0 - 1.0;
	float radius = length( centred );

	// The focus mask. This is a vignette in shape only - it never darkens anything. It picks out
	// where the view goes soft, which is what a dive mask and the water in front of it actually do:
	// the centre stays readable, the periphery loses its edges.
	float focusMask = smoothstep( 0.35, 1.15, radius );

	vec2 warped = uv + RefractionOffset( norm ) * amount * texScale;
	warped = clamp( warped, vec2( 0.0 ), uvMax );

	float travel = TravelFraction( warped );

	// Two reasons the image goes soft, kept separate so they can be tuned against each other:
	// distance through the water, and the focus mask toward the edges of the view.
	float blurTexels = amount * ( effectParams0.y * travel * 4.0 + effectParams0.z * focusMask * 7.0 );
	vec3 scene = SoftFocus( warped, invTexSize * blurTexels, uvMax );

	// Chromatic aberration, pulling the channels apart toward the edges the way a curved faceplate
	// does. Sampled from the already-blurred position so it does not fight the soft focus.
	float aberration = effectParams1.y * amount * focusMask;
	if ( aberration > 0.0 ) {
		vec2 dir = ( radius > 0.0001 ) ? normalize( centred ) : vec2( 0.0 );
		vec2 shift = dir * aberration * invTexSize * 6.0;
		scene.r = texture( u_tex0, clamp( warped + shift, vec2( 0.0 ), uvMax ) ).r;
		scene.b = texture( u_tex0, clamp( warped - shift, vec2( 0.0 ), uvMax ) ).b;
	}

	// 1. Absorption. underwaterTint is the transmittance at fogDistance, so raising it to the
	//    travelled fraction is Beer-Lambert with the extinction implied by the colour itself.
	vec3 transmittance = pow( max( underwaterTint, vec3( 0.004 ) ), vec3( travel ) );
	transmittance = mix( vec3( 1.0 ), transmittance, amount );

	// 2. In-scattering. What the water takes out it puts back as its own colour, which is what
	//    stops distance reading as simple darkness. How much it puts back is the light lost across
	//    all three channels: weighting each channel by its own loss put back the colours the liquid
	//    absorbs instead, so lava, which never absorbs red, filled with a teal haze.
	vec3 scatterColor = underwaterTint * ( 0.50 + 0.30 * ( 1.0 - radius * 0.5 ) );
	float extinction = 1.0 - dot( transmittance, vec3( 1.0 / 3.0 ) );
	vec3 lit = scene * transmittance + scatterColor * extinction * amount;

	// 3. Bloom. The halo grows with the water the light had to cross to reach the eye.
	float bloomAmount = effectParams1.x * amount * ( 0.45 + travel * 0.85 );
	if ( bloomAmount > 0.0 ) {
		vec2 bloomRadius = invTexSize * ( 14.0 + travel * 26.0 );
		lit += Bloom( warped, bloomRadius, uvMax ) * underwaterTint * bloomAmount;
	}

	// caustics from the surface overhead, strongest on what is close
	lit += underwaterTint * Caustics( norm ) * effectParams0.w * amount * ( 1.0 - travel * 0.7 );

	// marine snow, drifting between the eye and the world
	lit += vec3( 0.8, 0.9, 1.0 ) * underwaterTint * Particles( norm ) * effectParams1.z * amount;

	fragColor = vec4( lit, 1.0 );
}
)glsl";

/*
===============================================================================

	Cel shading and the player visibility effects (gles3_Cel.cpp, gles3_Post.cpp): postOutline, the GL module's
	player_outline.vs / .fs (the cel outline shells and the multiplayer outline); postRimlight, player_rimlight;
	postCelWorldOutline, celoutline.fs over the view after the bloom, blended over it with the world's depth one
	unit nearer tested against the view's.

===============================================================================
*/
static const char *const gles3PostOutlineVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_NORMAL vec3 a_normal;
uniform vec4 rp_modelViewX, rp_modelViewY, rp_modelViewZ;
uniform vec4 rp_projectionX, rp_projectionY;
uniform vec4 rp_post0;		// x outline width in viewport pixels, y 2 / viewport width, z 2 / viewport height
void main() {
	vec4 clipPosition = TRANSFORM_POSITION( a_position );
	// the eye space normal (the model view's rotation: the direction is all the push needs)
	vec3 eyeNormal = vec3( dot( rp_modelViewX.xyz, a_normal ), dot( rp_modelViewY.xyz, a_normal ), dot( rp_modelViewZ.xyz, a_normal ) );
	vec2 clipNormal = vec2( dot( rp_projectionX, vec4( eyeNormal, 0.0 ) ), dot( rp_projectionY, vec4( eyeNormal, 0.0 ) ) );
	// the direction in pixel space, scaled by w to cancel the perspective divide (player_outline.vs)
	vec2 pixelsPerClip = vec2( 1.0 / rp_post0.y, 1.0 / rp_post0.z );
	vec2 pixelNormal = clipNormal * pixelsPerClip;
	float pixelLength = length( pixelNormal );
	if ( pixelLength > 0.0001 ) {
		vec2 offset = ( pixelNormal / pixelLength ) * vec2( rp_post0.y, rp_post0.z );
		clipPosition.xy += offset * rp_post0.x * max( clipPosition.w, 0.001 );
	}
	gl_Position = clipPosition;
}
)glsl";

static const char *const gles3PostRimlightVS = GLES3_GLSL_TRANSFORM R"glsl(
ATTR_POSITION vec4 a_position;
ATTR_NORMAL vec3 a_normal;
out vec3 v_worldNormal;
out vec3 v_worldPosition;
void main() {
	v_worldNormal = normalize( vec3( dot( MODEL_X.xyz, a_normal ), dot( MODEL_Y.xyz, a_normal ), dot( MODEL_Z.xyz, a_normal ) ) );
	v_worldPosition = vec3( dot( a_position, MODEL_X ), dot( a_position, MODEL_Y ), dot( a_position, MODEL_Z ) );
	gl_Position = TRANSFORM_POSITION( a_position );
}
)glsl";

static const char *const gles3PostRimlightFS = R"glsl(
uniform vec4 rp_post0;		// the view origin
uniform vec4 rp_post1;		// x falloff exponent, y intensity, z floor
uniform mediump vec4 rp_color;
in vec3 v_worldNormal;
in vec3 v_worldPosition;
layout(location = 0) out vec4 fragColor;
void main() {
	vec3 normal = normalize( v_worldNormal );
	vec3 viewDir = normalize( rp_post0.xyz - v_worldPosition );
	float rim = 1.0 - max( dot( normal, viewDir ), 0.0 );
	rim = pow( max( rim, 0.0 ), max( rp_post1.x, 0.001 ) );
	rim = clamp( rim + rp_post1.z, 0.0, 1.0 );
	float contribution = clamp( rp_color.a * rim * rp_post1.y, 0.0, 1.0 );
	fragColor = vec4( rp_color.rgb * contribution, contribution );
}
)glsl";

static const char *const gles3PostCelWorldOutlineFS = R"glsl(
uniform highp sampler2D u_tex1;		// WorldDepthBuffer: the world alone (gles3_Post.cpp's world depth pass)
uniform vec4 rp_post0;		// xy invTexSize
uniform vec4 rp_post1;		// projectionInfo
uniform vec4 rp_post2;		// xy depthProjection
uniform vec4 rp_post3;		// celEdgeParams: x radius, y silhouette, z crease, w debug
uniform vec4 rp_post4;		// celOutlineColor
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
#define invTexSize rp_post0.xy
#define projectionInfo rp_post1
#define depthProjection rp_post2.xy
#define celEdgeParams rp_post3
#define celOutlineColor rp_post4
const float kSkyDepth = 0.99999;

float SampleDepth( vec2 uv ) {
	return texture( u_tex1, uv ).x;
}

// Identical to the SSAO reconstruction, so both passes agree on what a world
// unit of distance means.
float ViewSpaceZFromDepth( float depth ) {
	float ndcDepth = depth * 2.0 - 1.0;
	float denom = ndcDepth + depthProjection.x;
	if ( abs( denom ) < 0.00001 ) {
		denom = ( denom < 0.0 ) ? -0.00001 : 0.00001;
	}
	return ( -depthProjection.y ) / denom;
}

vec3 ReconstructViewPosition( vec2 uv, float depth ) {
	float viewZ = ViewSpaceZFromDepth( depth );
	vec2 ndc = uv * 2.0 - 1.0;

	return vec3(
		-viewZ * ( ndc.x + projectionInfo.z ) * projectionInfo.x,
		-viewZ * ( ndc.y + projectionInfo.w ) * projectionInfo.y,
		viewZ );
}

// The pixel's own distance from the reduced world depth, for the depth test: 1/z (linear across any plane in screen
// space) between the four texels round it. Its texel's distance steps by more than the test's one unit along a slanted
// wall, and the ink fell in stripes; next to the sky or across a step in depth, the texel's own as before.
float PixelViewDistance( vec2 uv, float texelDistance ) {
	vec2 size = 1.0 / invTexSize;
	vec2 p = uv * size - 0.5;
	vec2 base = floor( p );
	vec2 f = p - base;
	vec2 lo = clamp( base, vec2( 0.0 ), size - 1.0 );
	vec2 hi = clamp( base + 1.0, vec2( 0.0 ), size - 1.0 );
	vec4 d = vec4( texelFetch( u_tex1, ivec2( lo ), 0 ).x, texelFetch( u_tex1, ivec2( hi.x, lo.y ), 0 ).x,
		texelFetch( u_tex1, ivec2( lo.x, hi.y ), 0 ).x, texelFetch( u_tex1, ivec2( hi ), 0 ).x );
	if ( max( max( d.x, d.y ), max( d.z, d.w ) ) >= kSkyDepth ) {
		return texelDistance;
	}
	vec4 r = vec4( 1.0 / max( -ViewSpaceZFromDepth( d.x ), 0.01 ), 1.0 / max( -ViewSpaceZFromDepth( d.y ), 0.01 ),
		1.0 / max( -ViewSpaceZFromDepth( d.z ), 0.01 ), 1.0 / max( -ViewSpaceZFromDepth( d.w ), 0.01 ) );
	float rMin = min( min( r.x, r.y ), min( r.z, r.w ) );
	float rMax = max( max( r.x, r.y ), max( r.z, r.w ) );
	if ( rMax > rMin * 1.25 ) {
		return texelDistance;
	}
	return 1.0 / mix( mix( r.x, r.y, f.x ), mix( r.z, r.w, f.x ), f.y );
}

void main() {
	// The edges are found on the depth's own grid (half the view's size a side): this pixel's texel and its
	// neighbours, every tap at a texel's centre, where the depth read there belongs, so the points of a plane
	// reconstruct on the plane.
	vec2 uv = ( floor( v_texCoord / invTexSize ) + 0.5 ) * invTexSize;
	float centerDepth = SampleDepth( uv );

	// Nothing behind this pixel belongs to the world, so there is no world edge
	// to draw on it. Neighbouring sky still registers as a silhouette below.
	if ( centerDepth >= kSkyDepth ) {
		discard;
	}

	// A model entity, or the first-person weapon, owns this pixel (the GL module's PixelIsForeground): the depth
	// test against the view's depth, the world's one unit nearer, leaves it to the occluder's own outline shell.
	float worldViewDepth = PixelViewDistance( v_texCoord, -ViewSpaceZFromDepth( centerDepth ) );
	gl_FragDepth = clamp( ( depthProjection.y / max( worldViewDepth - 1.0, 0.01 ) - depthProjection.x ) * 0.5 + 0.5, 0.0, 1.0 );

	// whole texels: the taps stay on texel centres
	vec2 texel = invTexSize * max( floor( celEdgeParams.x + 0.5 ), 1.0 );
	vec2 offsetX = vec2( texel.x, 0.0 );
	vec2 offsetY = vec2( 0.0, texel.y );

	// Axial neighbours drive the depth step and, later, the plane fit.
	float leftDepth = SampleDepth( uv - offsetX );
	float rightDepth = SampleDepth( uv + offsetX );
	float downDepth = SampleDepth( uv - offsetY );
	float upDepth = SampleDepth( uv + offsetY );

	vec3 centerPos = ReconstructViewPosition( uv, centerDepth );
	vec3 leftPos = ReconstructViewPosition( uv - offsetX, leftDepth );
	vec3 rightPos = ReconstructViewPosition( uv + offsetX, rightDepth );
	vec3 downPos = ReconstructViewPosition( uv - offsetY, downDepth );
	vec3 upPos = ReconstructViewPosition( uv + offsetY, upDepth );

	float viewDistance = max( -centerPos.z, 1.0 );

	// A neighbour that is sky is the far side of a silhouette. Comparing against
	// its reconstructed distance would swamp the threshold, so it scores as a
	// full edge directly.
	float skyNeighbour = 0.0;
	skyNeighbour = max( skyNeighbour, step( kSkyDepth, leftDepth ) );
	skyNeighbour = max( skyNeighbour, step( kSkyDepth, rightDepth ) );
	skyNeighbour = max( skyNeighbour, step( kSkyDepth, downDepth ) );
	skyNeighbour = max( skyNeighbour, step( kSkyDepth, upDepth ) );

	// Second derivative of 1/z, which is linear across any plane in screen space: a flat surface or a ramp at any
	// slant is exactly 0 and only genuine steps survive (z itself curves along a slanted plane; with taps a quarter
	// size's texel apart, that curve read as an edge over every slanted wall). Times z squared it is back in world
	// units: a step of s units scores about s. Scaling the threshold by view distance keeps a line the same weight
	// near and far.
	float invCenter = 1.0 / viewDistance;
	float depthEdge = max(
		abs( 1.0 / max( -leftPos.z, 1.0 ) + 1.0 / max( -rightPos.z, 1.0 ) - 2.0 * invCenter ),
		abs( 1.0 / max( -downPos.z, 1.0 ) + 1.0 / max( -upPos.z, 1.0 ) - 2.0 * invCenter ) ) * viewDistance * viewDistance;
	float depthTolerance = max( celEdgeParams.y, 0.00001 ) * viewDistance;
	float silhouette = smoothstep( depthTolerance, depthTolerance * 2.0, depthEdge );
	silhouette = max( silhouette, skyNeighbour );

	float crease = 0.0;
	if ( celEdgeParams.z > 0.0 ) {
		// Fit the surface plane from the diagonal samples, then measure how far
		// the axial neighbours sit off it. Deriving the normal from a disjoint
		// set of taps is what makes this a real test: on a flat surface, and on
		// any smooth ramp, the axial neighbours lie in the fitted plane and the
		// deviation is zero. At a corner they lift off it.
		vec2 diagonal = offsetX + offsetY;
		vec2 antiDiagonal = offsetX - offsetY;
		vec3 upperRight = ReconstructViewPosition( uv + diagonal, SampleDepth( uv + diagonal ) );
		vec3 lowerLeft = ReconstructViewPosition( uv - diagonal, SampleDepth( uv - diagonal ) );
		vec3 lowerRight = ReconstructViewPosition( uv + antiDiagonal, SampleDepth( uv + antiDiagonal ) );
		vec3 upperLeft = ReconstructViewPosition( uv - antiDiagonal, SampleDepth( uv - antiDiagonal ) );

		vec3 planeNormal = cross( upperRight - lowerLeft, upperLeft - lowerRight );
		float planeLength = length( planeNormal );
		if ( planeLength > 0.000001 ) {
			planeNormal /= planeLength;

			float deviation = max(
				max( abs( dot( planeNormal, leftPos - centerPos ) ), abs( dot( planeNormal, rightPos - centerPos ) ) ),
				max( abs( dot( planeNormal, downPos - centerPos ) ), abs( dot( planeNormal, upPos - centerPos ) ) ) );

			// Express the lift as a slope so the test is independent of how far
			// apart the taps landed in world space.
			float span = max( length( rightPos - leftPos ), 0.0001 );
			float creaseTolerance = max( 1.0 - celEdgeParams.z, 0.02 ) * 0.5;
			crease = smoothstep( creaseTolerance * 0.5, creaseTolerance, deviation / span );
		}

		// A crease measured across a depth step is not a corner, it is the two
		// sides of a silhouette being compared, and that is already inked.
		crease *= 1.0 - silhouette;
	}

	float edge = clamp( max( silhouette, crease ), 0.0, 1.0 ) * celOutlineColor.a;

	if ( celEdgeParams.w > 0.5 ) {
		fragColor = vec4( vec3( edge ), 1.0 );
		return;
	}

	// blended SRC_ALPHA, ONE_MINUS_SRC_ALPHA: the GL module's mix( scene, colour, edge ) without reading the scene
	fragColor = vec4( celOutlineColor.rgb, edge );
}
)glsl";

/*
===============================================================================

	postResolutionScale: the GL module's resolutionscale.fs (r_resolutionScaleMode 2, r_resolutionScaleSharpness):
	the scene drawn below the view's size, upscaled bilinearly with a 3x3 unsharp mask (gles3_Targets.cpp).

===============================================================================
*/
static const char *const gles3PostResolutionScaleFS = R"glsl(
uniform mediump sampler2D u_tex0;		// Scene: the scene drawn below the view's size
uniform vec4 rp_post0;		// xy invTexSize, zw invLowResSize
uniform vec4 rp_post1;		// x sharpenAmount
uniform highp vec4 rp_post2;	// the scene's region of its texture: xy its size, zw its corner
in vec2 v_texCoord;
layout(location = 0) out vec4 fragColor;
#define invTexSize rp_post0.xy
#define invLowResSize rp_post0.zw
#define sharpenAmount rp_post1.x
// the scene's own edge where the copy of it clamped. Its region lies texel for texel in the texture (its corner a whole
// texel) and the texture filters linearly: one lookup is the scene's bilinear upsample at uv, its edge texels repeated
// past half a texel in (the hand-made four-tap bilinear this replaced read 4 x 9 texels a pixel, the same values)
vec4 Scene( vec2 uv ) {
	return texture( u_tex0, clamp( uv, 0.5 * invLowResSize, 1.0 - 0.5 * invLowResSize ) * rp_post2.xy + rp_post2.zw );
}

void main() {
	vec2 uv = v_texCoord;
	vec4 scene = Scene( uv );
	if ( sharpenAmount <= 0.0001 ) {
		fragColor = scene;
		return;
	}

	vec3 center = scene.rgb;
	vec3 north = Scene( uv + vec2( 0.0, invTexSize.y ) ).rgb;
	vec3 south = Scene( uv - vec2( 0.0, invTexSize.y ) ).rgb;
	vec3 east = Scene( uv + vec2( invTexSize.x, 0.0 ) ).rgb;
	vec3 west = Scene( uv - vec2( invTexSize.x, 0.0 ) ).rgb;
	vec3 northEast = Scene( uv + vec2( invTexSize.x, invTexSize.y ) ).rgb;
	vec3 northWest = Scene( uv + vec2( -invTexSize.x, invTexSize.y ) ).rgb;
	vec3 southEast = Scene( uv + vec2( invTexSize.x, -invTexSize.y ) ).rgb;
	vec3 southWest = Scene( uv + vec2( -invTexSize.x, -invTexSize.y ) ).rgb;

	vec3 blur = ( center * 4.0 +
		( north + south + east + west ) * 2.0 +
		( northEast + northWest + southEast + southWest ) ) * ( 1.0 / 16.0 );

	vec3 sharpened = center + ( center - blur ) * sharpenAmount;
	sharpened = clamp( sharpened, 0.0, 1.0 );
	fragColor = vec4( sharpened, scene.a );
}
)glsl";

/*
===============================================================================

	postVolumetricInject / postVolumetricComposite: the GL module's shadowed volumetric lighting (draw_volumetric.cpp,
	REN-09, r_rendererFroxelVolumetrics): the march of a light stage through the medium into the scattering target
	(PROGRAM_A a projected light's shadow map, PROGRAM_B a point light's, in the GLES3 atlases), and the depth aware
	composite of the target over the view. gles3_Post.cpp draws the marches before the view's pass.

===============================================================================
*/
static const char *const gles3PostVolumetricInjectFS = R"glsl(
uniform highp sampler2D u_tex0;		// uDepth: the view's world depth (gles3_Post.cpp's world depth pass)
uniform sampler2D u_tex1;			// uProjection: the light stage's image
uniform sampler2D u_tex2;			// uFalloff
#if defined( PROGRAM_A ) || defined( PROGRAM_B )
uniform highp sampler2DShadow u_tex8;	// the light's shadow atlas (RB_GLES3_BindLightShadowMap)
uniform vec4 rp_shadowParms;
uniform vec4 rp_localLightOrigin;
#endif
#if defined( PROGRAM_A )
uniform vec4 rp_shadowProj0, rp_shadowProj1, rp_shadowProj2, rp_shadowProj3, rp_shadowProj4, rp_shadowProj5, rp_shadowProj6, rp_shadowProj7;
uniform vec4 rp_shadowProj8, rp_shadowProj9, rp_shadowProj10, rp_shadowProj11, rp_shadowProj12, rp_shadowProj13, rp_shadowProj14, rp_shadowProj15;
uniform vec4 rp_shadowRect0, rp_shadowRect1, rp_shadowRect2, rp_shadowRect3;
uniform vec4 rp_shadowSplits;
uniform vec4 rp_shadowBias;
uniform vec4 rp_shadowScalarBias;
#elif defined( PROGRAM_B )
uniform vec4 rp_shadowPoint;
uniform vec4 rp_shadowFace0, rp_shadowFace1, rp_shadowFace2, rp_shadowFace3, rp_shadowFace4, rp_shadowFace5;
#endif
uniform vec4 rp_post0, rp_post1, rp_post2, rp_post3;	// uClipToWorld's rows
uniform vec4 rp_post4;		// uEye
uniform vec4 rp_post5;		// uViewForward
uniform vec4 rp_post6;		// uTargetInfo: xy 1 / scene size, z divisor
uniform vec4 rp_post7;		// uParams0: extinction, scattering, anisotropy, max distance
uniform vec4 rp_post8;		// uParams1: steps, noise offset, debug, divisor
uniform vec4 rp_post9;		// uParams2: light limit
uniform vec4 rp_post10, rp_post11, rp_post12, rp_post13;	// the fog volume's projection S, T, Q and falloff S
uniform vec4 rp_post14;		// uFogPlane
uniform vec4 rp_post15;		// uFogEdgeFade
uniform vec4 rp_user0;		// uFlags: x fog extinction (> 0: a fog pass), y the stage has a texture matrix
uniform vec4 rp_user1;		// uLightOrigin
uniform vec4 rp_user2, rp_user3, rp_user4, rp_user5;	// the stage's projection S, T, Q and falloff S
uniform vec4 rp_user6;		// uLightColor
uniform vec4 rp_user7;		// uBoundsMin
uniform vec4 rp_texGen0S;	// uBoundsMax
layout(location = 0) out vec4 fragColor;
#define uEye rp_post4
#define uViewForward rp_post5
#define uTargetInfo rp_post6
#define uParams0 rp_post7
#define uParams1 rp_post8
#define uParams2 rp_post9
#define uFogProjS rp_post10
#define uFogProjT rp_post11
#define uFogProjQ rp_post12
#define uFogFalloffS rp_post13
#define uFogPlane rp_post14
#define uFogEdgeFade rp_post15
#define uFlags rp_user0
#define uLightOrigin rp_user1
#define uProjS rp_user2
#define uProjT rp_user3
#define uProjQ rp_user4
#define uFalloffS rp_user5
#define uLightColor rp_user6
#define uBoundsMin rp_user7
#define uBoundsMax rp_texGen0S
float VolumeNoise( vec2 p ) {
	return fract( 52.9829189 * fract( dot( p, vec2( 0.06711056, 0.00583715 ) ) ) );
}
void ClipHalfSpace( float a0, float da, inout float tNear, inout float tFar ) {
	if ( abs( da ) < 1.0e-8 ) {
		if ( a0 < 0.0 ) tFar = -1.0;
		return;
	}
	float tHit = -a0 / da;
	if ( da > 0.0 ) tNear = max( tNear, tHit );
	else tFar = min( tFar, tHit );
}
float FogExitDistance( float fq, float fs, float ft, float ff, vec3 toLight, float maxDist ) {
	float dq = dot( toLight, uFogProjQ.xyz );
	float ds = dot( toLight, uFogProjS.xyz );
	float dt_ = dot( toLight, uFogProjT.xyz );
	float df = dot( toLight, uFogFalloffS.xyz );
	float d = maxDist;
	if ( ds < -1.0e-7 ) d = min( d, -fs / ds );
	if ( dq - ds < -1.0e-7 ) d = min( d, -( fq - fs ) / ( dq - ds ) );
	if ( dt_ < -1.0e-7 ) d = min( d, -ft / dt_ );
	if ( dq - dt_ < -1.0e-7 ) d = min( d, -( fq - ft ) / ( dq - dt_ ) );
	if ( df < -1.0e-7 ) d = min( d, -ff / df );
	if ( df > 1.0e-7 ) d = min( d, ( 1.0 - ff ) / df );
	return max( d, 0.0 );
}
#if defined( PROGRAM_A ) || defined( PROGRAM_B )
float VolumeShadowCompare( vec2 uv, float depth, vec4 rect ) {
	vec4 inner = rect + vec4( 0.5, 0.5, -0.5, -0.5 ) * rp_shadowParms.y;
	return texture( u_tex8, vec3( clamp( uv, inner.xy, inner.zw ), depth ) );
}
#endif
float ShadowVisibility( vec3 p, float viewDepth ) {
#if defined( PROGRAM_A )
	// a projected light's cascades (gles3_ShadowGLSL.h's, rows in world space, no receiver normal)
	vec4 r0 = rp_shadowProj0; vec4 r1 = rp_shadowProj1; vec4 r2 = rp_shadowProj2; vec4 r3 = rp_shadowProj3;
	vec4 rect = rp_shadowRect0;
	float texelBias = rp_shadowBias.x;
	if ( rp_shadowParms.x > 1.5 && viewDepth >= rp_shadowSplits.x ) {
		r0 = rp_shadowProj4; r1 = rp_shadowProj5; r2 = rp_shadowProj6; r3 = rp_shadowProj7;
		rect = rp_shadowRect1; texelBias = rp_shadowBias.y;
		if ( rp_shadowParms.x > 2.5 && viewDepth >= rp_shadowSplits.y ) {
			r0 = rp_shadowProj8; r1 = rp_shadowProj9; r2 = rp_shadowProj10; r3 = rp_shadowProj11;
			rect = rp_shadowRect2; texelBias = rp_shadowBias.z;
			if ( rp_shadowParms.x > 3.5 && viewDepth >= rp_shadowSplits.z ) {
				r0 = rp_shadowProj12; r1 = rp_shadowProj13; r2 = rp_shadowProj14; r3 = rp_shadowProj15;
				rect = rp_shadowRect3; texelBias = rp_shadowBias.w;
			}
		}
	}
	vec4 p4 = vec4( p, 1.0 );
	vec4 sc = vec4( dot( p4, r0 ), dot( p4, r1 ), dot( p4, r2 ), dot( p4, r3 ) );
	if ( sc.w <= 0.00001 || sc.z >= 1.0 || sc.z <= 0.0 ) {
		return 1.0;
	}
	vec2 local = sc.xy / sc.w * 0.5 + 0.5;
	if ( any( lessThan( local, vec2( 0.0 ) ) ) || any( greaterThan( local, vec2( 1.0 ) ) ) ) {
		return 1.0;
	}
	return VolumeShadowCompare( mix( rect.xy, rect.zw, local ), sc.z - max( rp_shadowParms.w, texelBias ), rect );
#elif defined( PROGRAM_B )
	// a point light's six faces in the atlas
	vec3 v = p - rp_localLightOrigin.xyz;
	float depth = length( v ) * rp_shadowPoint.x;
	if ( depth <= 0.0 || depth >= 1.0 ) {
		return 1.0;
	}
	vec3 a = abs( v );
	vec2 st;
	vec4 face;
	if ( a.x >= a.y && a.x >= a.z ) {
		if ( v.x > 0.0 ) { st = vec2( v.z, v.y ) / a.x; face = rp_shadowFace0; }
		else { st = vec2( -v.z, v.y ) / a.x; face = rp_shadowFace1; }
	} else if ( a.y >= a.z ) {
		if ( v.y > 0.0 ) { st = vec2( v.x, v.z ) / a.y; face = rp_shadowFace2; }
		else { st = vec2( v.x, -v.z ) / a.y; face = rp_shadowFace3; }
	} else {
		if ( v.z > 0.0 ) { st = vec2( -v.x, v.y ) / a.z; face = rp_shadowFace4; }
		else { st = vec2( v.x, v.y ) / a.z; face = rp_shadowFace5; }
	}
	vec4 rect = vec4( face.xy, face.xy + face.zw );
	return VolumeShadowCompare( face.xy + ( st * 0.5 + 0.5 ) * face.zw, depth - max( rp_shadowParms.w, rp_shadowPoint.y ), rect );
#else
	return 1.0;
#endif
}
void main() {
	vec2 sceneUV = clamp( ( floor( gl_FragCoord.xy ) * uTargetInfo.z + 0.5 ) * uTargetInfo.xy, vec2( 0.0 ), vec2( 1.0 ) );
	float sceneDepth = textureLod( u_tex0, sceneUV, 0.0 ).r;
	vec4 clip = vec4( sceneUV * 2.0 - 1.0, sceneDepth * 2.0 - 1.0, 1.0 );
	vec4 world = vec4( dot( clip, rp_post0 ), dot( clip, rp_post1 ), dot( clip, rp_post2 ), dot( clip, rp_post3 ) );
	vec3 ray = world.xyz / world.w - uEye.xyz;
	float sceneDistance = length( ray );
	vec3 dir = ray / max( sceneDistance, 1.0e-4 );
	if ( sceneDepth >= 0.99999 ) sceneDistance = uParams0.w;
	float tEnd = min( sceneDistance, uParams0.w );
	vec3 safeDir = dir + vec3( lessThan( abs( dir ), vec3( 1.0e-6 ) ) ) * 1.0e-6;
	vec3 inv = 1.0 / safeDir;
	vec3 t0 = ( uBoundsMin.xyz - uEye.xyz ) * inv;
	vec3 t1 = ( uBoundsMax.xyz - uEye.xyz ) * inv;
	vec3 tn = min( t0, t1 );
	vec3 tf = max( t0, t1 );
	float tNear = max( max( tn.x, tn.y ), max( tn.z, 0.0 ) );
	float tFar = min( min( tf.x, tf.y ), min( tf.z, tEnd ) );
	if ( tFar <= tNear ) discard;
	vec4 eye4 = vec4( uEye.xyz, 1.0 );
	float lq0 = dot( eye4, uProjQ );
	float ldq = dot( dir, uProjQ.xyz );
	float ls0 = dot( eye4, uProjS );
	float lds = dot( dir, uProjS.xyz );
	float lt0 = dot( eye4, uProjT );
	float ldt = dot( dir, uProjT.xyz );
	float lf0 = dot( eye4, uFalloffS );
	float ldf = dot( dir, uFalloffS.xyz );
	ClipHalfSpace( lq0 - 1.0e-5, ldq, tNear, tFar );
	ClipHalfSpace( lf0, ldf, tNear, tFar );
	ClipHalfSpace( 1.0 - lf0, -ldf, tNear, tFar );
	bool stageHasMatrix = uFlags.y > 0.5;
	if ( !stageHasMatrix ) {
		ClipHalfSpace( ls0, lds, tNear, tFar );
		ClipHalfSpace( lq0 - ls0, ldq - lds, tNear, tFar );
		ClipHalfSpace( lt0, ldt, tNear, tFar );
		ClipHalfSpace( lq0 - lt0, ldq - ldt, tNear, tFar );
	}
	if ( tFar <= tNear ) discard;
	float fogExtinction = uFlags.x;
	float tFogNear = 0.0;
	float fq0 = 0.0, fdq = 0.0;
	float fs0 = 0.0, fds = 0.0;
	float ft0 = 0.0, fdt = 0.0;
	float ff0 = 0.0, fdf = 0.0;
	float fp0 = 0.0, fdp = 0.0;
	if ( fogExtinction > 0.0 ) {
		fq0 = dot( eye4, uFogProjQ );
		fdq = dot( dir, uFogProjQ.xyz );
		fs0 = dot( eye4, uFogProjS );
		fds = dot( dir, uFogProjS.xyz );
		ft0 = dot( eye4, uFogProjT );
		fdt = dot( dir, uFogProjT.xyz );
		ff0 = dot( eye4, uFogFalloffS );
		fdf = dot( dir, uFogFalloffS.xyz );
		fp0 = -dot( eye4, uFogPlane );
		fdp = -dot( dir, uFogPlane.xyz );
		float fNear = 0.0;
		float fFar = tEnd;
		ClipHalfSpace( fq0 - 1.0e-5, fdq, fNear, fFar );
		ClipHalfSpace( fs0, fds, fNear, fFar );
		ClipHalfSpace( fq0 - fs0, fdq - fds, fNear, fFar );
		ClipHalfSpace( ft0, fdt, fNear, fFar );
		ClipHalfSpace( fq0 - ft0, fdq - fdt, fNear, fFar );
		ClipHalfSpace( ff0, fdf, fNear, fFar );
		ClipHalfSpace( 1.0 - ff0, -fdf, fNear, fFar );
		tFogNear = fNear;
		tNear = max( tNear, fNear );
		tFar = min( tFar, fFar );
		if ( tFar <= tNear ) discard;
	}
	float steps = uParams1.x;
	float dt = ( tFar - tNear ) / steps;
	float jitter = fract( VolumeNoise( gl_FragCoord.xy ) + uParams1.y );
	bool isLocal = uLightOrigin.w > 0.5;
	float g = uParams0.z;
	float g2 = g * g;
	float parallelPhase = 0.25 * ( 1.0 - g2 ) / pow( max( 1.0 + g2 - 2.0 * g * dot( uLightOrigin.xyz, dir ), 1.0e-4 ), 1.5 );
	float forward = dot( dir, uViewForward.xyz );
	vec3 sum = vec3( 0.0 );
	for ( int i = 0; i < 16; i++ ) {
		if ( float( i ) >= steps ) break;
		float t = tNear + ( float( i ) + jitter ) * dt;
		float q = lq0 + t * ldq;
		vec2 projUv = vec2( ls0 + t * lds, lt0 + t * ldt ) / q;
		float fall = lf0 + t * ldf;
		vec3 light = textureLod( u_tex1, projUv, 0.0 ).rgb * textureLod( u_tex2, vec2( fall, 0.5 ), 0.0 ).rgb;
		if ( light.r + light.g + light.b <= 0.0001 ) continue;
		vec3 p = uEye.xyz + dir * t;
		float visibility = ShadowVisibility( p, t * forward );
#if defined( PROGRAM_A )
		visibility = mix( visibility, 1.0, rp_shadowScalarBias.w );	// r_shadowMapDistanceFade
#elif defined( PROGRAM_B )
		visibility = mix( visibility, 1.0, rp_shadowParms.x );
#endif
		if ( visibility <= 0.0 ) continue;
		vec3 toLight;
		float lightDist;
		float phase;
		if ( isLocal ) {
			vec3 toL = uLightOrigin.xyz - p;
			float dist2 = dot( toL, toL );
			float invDist = inversesqrt( max( dist2, 1.0e-6 ) );
			toLight = toL * invDist;
			lightDist = dist2 * invDist;
			float c = dot( toLight, dir );
			phase = 0.25 * ( 1.0 - g2 ) / pow( max( 1.0 + g2 - 2.0 * g * c, 1.0e-4 ), 1.5 );
		} else {
			toLight = uLightOrigin.xyz;
			lightDist = 1.0e5;
			phase = parallelPhase;
		}
		float weight = visibility * phase * exp( -uParams0.x * t );
		if ( fogExtinction > 0.0 ) {
			float fq = fq0 + t * fdq;
			float fs = fs0 + t * fds;
			float ft = ft0 + t * fdt;
			float ff = ff0 + t * fdf;
			float lightInFog = FogExitDistance( fq, fs, ft, ff, toLight, lightDist );
			vec3 fuv = vec3( fs / fq, ft / fq, ff );
			vec3 edge = min( fuv, vec3( 1.0 ) - fuv ) * uFogEdgeFade.xyz;
			float sideFade = smoothstep( 0.0, 1.0, min( edge.x, min( edge.y, edge.z ) ) );
			float topFade = smoothstep( 0.0, 1.0, ( fp0 + t * fdp ) * uFogEdgeFade.w );
			float eyeInFog = max( t - tFogNear, 0.0 );
			float lightTrans = 0.65 * exp( -fogExtinction * lightInFog ) + 0.35 * exp( -0.25 * fogExtinction * lightInFog );
			weight *= exp( -fogExtinction * eyeInFog ) * lightTrans * min( sideFade, topFade );
		} else {
			weight *= smoothstep( 0.0, 48.0, t );
		}
		sum += light * weight;
	}
	vec3 amount = sum * ( dt * uParams0.y );
	float limit = uParams2.x;
	if ( limit > 0.0 ) amount = limit * ( vec3( 1.0 ) - exp( -amount / limit ) );
	fragColor = vec4( amount * uLightColor.rgb, 0.0 );
}
)glsl";

static const char *const gles3PostVolumetricCompositeFS = R"glsl(
uniform highp sampler2D u_tex0;		// uDepth: the view's world depth
uniform highp sampler2D u_tex1;		// uScatter
uniform vec4 rp_post0;		// uDepthRow
uniform vec4 rp_post1;		// uRayScale
uniform vec4 rp_post2;		// uSceneInfo: scene width/height, target width/height
uniform vec4 rp_post3;		// uTargetInfo: xy the scene viewport's origin in the bound target
uniform vec4 rp_post4;		// uParams0
uniform vec4 rp_post5;		// uParams1: x has scatter, y total limit, z debug/additive, w divisor
uniform vec4 rp_post6;		// xy depthProjection (projectionMatrix[10], [14])
layout(location = 0) out vec4 fragColor;
#define uDepthRow rp_post0
#define uRayScale rp_post1
#define uSceneInfo rp_post2
#define uTargetInfo rp_post3
#define uParams0 rp_post4
#define uParams1 rp_post5
float ViewZFromDepth( vec2 uv, float d ) {
	if ( d >= 0.99999 ) return uParams0.w;
	float denom = dot( uDepthRow, vec4( uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0 ) );
	if ( denom <= 1.0e-6 ) return uParams0.w;
	return min( 1.0 / denom, uParams0.w );
}
float ViewZ( vec2 uv ) {
	return ViewZFromDepth( uv, textureLod( u_tex0, uv, 0.0 ).r );
}
// The pixel's own view z from the reduced world depth: 1/z (linear across any plane in screen space) between the four
// texels round it, so the fog's distance and the depth written follow a slanted surface pixel by pixel. Its texel's z
// steps by more than the depth test's one unit along a slanted wall: half its pixels failed the test and the fog fell in
// stripes. Next to the sky or across a step in depth, the texel's own as before, and for the depth test (testZ) the
// nearest of the four: whichever side of the step the pixel is on, the world there is not nearer than that.
float PixelViewZ( vec2 uv, float texelZ, out float testZ ) {
	testZ = texelZ;
	vec2 size = vec2( textureSize( u_tex0, 0 ) );
	vec2 p = uv * size - 0.5;
	vec2 base = floor( p );
	vec2 f = p - base;
	vec2 lo = clamp( base, vec2( 0.0 ), size - 1.0 );
	vec2 hi = clamp( base + 1.0, vec2( 0.0 ), size - 1.0 );
	vec2 lohi = vec2( lo.x, hi.y ), hilo = vec2( hi.x, lo.y );
	vec4 d = vec4( texelFetch( u_tex0, ivec2( lo ), 0 ).r, texelFetch( u_tex0, ivec2( hilo ), 0 ).r,
		texelFetch( u_tex0, ivec2( lohi ), 0 ).r, texelFetch( u_tex0, ivec2( hi ), 0 ).r );
	if ( max( max( d.x, d.y ), max( d.z, d.w ) ) >= 0.99999 ) {
		return texelZ;
	}
	// 1/z itself, ViewZFromDepth's denominator at each texel's centre
	vec4 r = vec4( dot( uDepthRow, vec4( ( lo + 0.5 ) / size * 2.0 - 1.0, d.x * 2.0 - 1.0, 1.0 ) ),
		dot( uDepthRow, vec4( ( hilo + 0.5 ) / size * 2.0 - 1.0, d.y * 2.0 - 1.0, 1.0 ) ),
		dot( uDepthRow, vec4( ( lohi + 0.5 ) / size * 2.0 - 1.0, d.z * 2.0 - 1.0, 1.0 ) ),
		dot( uDepthRow, vec4( ( hi + 0.5 ) / size * 2.0 - 1.0, d.w * 2.0 - 1.0, 1.0 ) ) );
	float rMin = min( min( r.x, r.y ), min( r.z, r.w ) );
	float rMax = max( max( r.x, r.y ), max( r.z, r.w ) );
	if ( rMin <= 1.0e-6 ) {
		return texelZ;
	}
	if ( rMax > rMin * 1.25 ) {
		testZ = min( 1.0 / rMax, texelZ );
		return texelZ;
	}
	testZ = min( 1.0 / mix( mix( r.x, r.y, f.x ), mix( r.z, r.w, f.x ), f.y ), uParams0.w );
	return testZ;
}
void main() {
	vec2 pixel = gl_FragCoord.xy - uTargetInfo.xy;
	vec2 sceneUV = clamp( pixel / uSceneInfo.xy, vec2( 0.0 ), vec2( 1.0 ) );
	vec2 ndc = sceneUV * 2.0 - 1.0;
	vec2 rayXY = ndc * uRayScale.xz + uRayScale.yw;
	float rayLen = sqrt( dot( rayXY, rayXY ) + 1.0 );
	float centerDepth = textureLod( u_tex0, sceneUV, 0.0 ).r;
	bool isSky = centerDepth >= 0.99999;
	float testZ;
	float centerZ = isSky ? ViewZFromDepth( sceneUV, centerDepth ) : PixelViewZ( sceneUV, ViewZFromDepth( sceneUV, centerDepth ), testZ );
	float centerDist = min( centerZ * rayLen, uParams0.w );
	vec3 scatter = vec3( 0.0 );
	if ( uParams1.x > 0.5 ) {
		float divisor = uParams1.w;
		vec2 targetPos = pixel / divisor;
		float halfTexel = 0.5 / divisor;
		// the 2 x 2 texels around the pixel (a phone's budget: the GL module weighs the 3 x 3 around the nearest)
		vec2 base = floor( targetPos - halfTexel );
		vec3 sum = vec3( 0.0 );
		float weightSum = 0.0;
		vec3 fallbackSum = vec3( 0.0 );
		float fallbackWeight = 0.0;
		for ( int y = 0; y <= 1; y++ ) {
			for ( int x = 0; x <= 1; x++ ) {
				vec2 texel = clamp( base + vec2( float( x ), float( y ) ), vec2( 0.0 ), uSceneInfo.zw - 1.0 );
				vec3 sampleScatter = textureLod( u_tex1, ( texel + 0.5 ) / uSceneInfo.zw, 0.0 ).rgb;
				float sampleZ = ViewZ( clamp( ( texel * divisor + 0.5 ) / uSceneInfo.xy, vec2( 0.0 ), vec2( 1.0 ) ) );
				vec2 offset = texel + halfTexel - targetPos;
				float spatial = exp( -0.5 * dot( offset, offset ) );
				float range = exp( -abs( sampleZ - centerZ ) / ( 0.03 * centerZ + 2.0 ) );
				float weight = spatial * range;
				sum += sampleScatter * weight;
				weightSum += weight;
				float fgScale = min( 1.0, centerZ / max( sampleZ, 1.0 ) );
				fallbackSum += sampleScatter * ( spatial * fgScale );
				fallbackWeight += spatial;
			}
		}
		scatter = weightSum > 1.0e-3 ? ( sum / weightSum ) : ( fallbackSum / max( fallbackWeight, 1.0e-5 ) );
		float totalLimit = uParams1.y;
		if ( totalLimit > 0.0 ) scatter = totalLimit * ( vec3( 1.0 ) - exp( -scatter / totalLimit ) );
	}
	float transmittance = isSky ? 1.0 : exp( -uParams0.x * centerDist );
	if ( uParams1.z <= 0.5 ) {
		float scatterLuma = dot( scatter, vec3( 0.2126, 0.7152, 0.0722 ) );
		transmittance *= exp( -0.85 * scatterLuma );
	}
	// the view's own depth decides (the GL module reads it): the world's here, one unit nearer, LEQUAL against the
	// view's, leaves the view weapon and what the view drew in front of the world untouched
	gl_FragDepth = isSky ? centerDepth : clamp( ( rp_post6.y / max( testZ - 1.0, 0.01 ) - rp_post6.x ) * 0.5 + 0.5, 0.0, 1.0 );
	fragColor = vec4( scatter, uParams1.z > 0.5 ? 0.0 : transmittance );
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
		case GLES3_PROG_SHADOW_CACHE_COPY:	return fragment ? gles3ShadowCacheCopyFS : gles3ShadowCacheCopyVS;
		case GLES3_PROG_POST_BLOOM_EXTRACT:	return fragment ? gles3PostBloomExtractFS : gles3BlitVS;
		case GLES3_PROG_POST_DOWNSAMPLE:	return fragment ? gles3PostDownsampleFS : gles3BlitVS;
		case GLES3_PROG_POST_BLUR:			return fragment ? gles3PostBlurFS : gles3BlitVS;
		case GLES3_PROG_POST_COMPOSITE:		return fragment ? gles3PostCompositeFS : gles3PostCompositeVS;
		case GLES3_PROG_POST_LUMINANCE:		return fragment ? gles3PostLuminanceFS : gles3BlitVS;
		case GLES3_PROG_POST_SSAO:			return fragment ? gles3PostSSAOFS : gles3BlitVS;
		case GLES3_PROG_POST_DOF:			return fragment ? gles3PostDOFFS : gles3BlitVS;
		case GLES3_PROG_POST_MOTION_VECTORS:	return fragment ? gles3PostMotionVectorsFS : gles3PostMotionVectorsVS;
		case GLES3_PROG_POST_MOTION_BLUR:	return fragment ? gles3PostMotionBlurFS : gles3BlitVS;
		case GLES3_PROG_POST_CRT:			return fragment ? gles3PostCRTFS : gles3BlitVS;
		case GLES3_PROG_POST_SMAA:			return fragment ? gles3PostSMAAFS : gles3BlitVS;
		case GLES3_PROG_POST_TEMPORAL:		return fragment ? gles3PostTemporalFS : gles3BlitVS;
		case GLES3_PROG_POST_TEMPORAL_PRESENT:	return fragment ? gles3PostTemporalPresentFS : gles3BlitVS;
		case GLES3_PROG_POST_UNDERWATER:	return fragment ? gles3PostUnderwaterFS : gles3BlitVS;
		case GLES3_PROG_POST_OUTLINE:		return fragment ? gles3ColorFS : gles3PostOutlineVS;
		case GLES3_PROG_POST_RIMLIGHT:		return fragment ? gles3PostRimlightFS : gles3PostRimlightVS;
		case GLES3_PROG_POST_CEL_WORLD_OUTLINE:	return fragment ? gles3PostCelWorldOutlineFS : gles3BlitVS;
		case GLES3_PROG_POST_RESOLUTION_SCALE:	return fragment ? gles3PostResolutionScaleFS : gles3BlitVS;
		case GLES3_PROG_POST_VOLUMETRIC_INJECT:	return fragment ? gles3PostVolumetricInjectFS : gles3BlitVS;
		case GLES3_PROG_POST_VOLUMETRIC_COMPOSITE:	return fragment ? gles3PostVolumetricCompositeFS : gles3BlitVS;
		case GLES3_PROG_SHADOW_TRANSLUCENT:	return fragment ? gles3ShadowTranslucentFS : gles3ShadowTranslucentVS;
		case GLES3_PROG_SHADOW_OVERLAY:	return fragment ? gles3ShadowOverlayFS : gles3BlitVS;
		case GLES3_PROG_DEBUG_VIEW:		return fragment ? gles3DebugViewFS : gles3BlitVS;
		case GLES3_PROG_DEPTH_FILL:		return fragment ? gles3ShadowVolumeFS : gles3DepthFillVS;
		default:						return R_GLES3_MaterialProgramSource( id, fragment );
	}
}

#endif /* OPR06_GLES3 */
