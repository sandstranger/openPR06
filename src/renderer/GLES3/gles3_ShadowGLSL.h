// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The shadow maps' GLSL every interaction program shares (gles3_Shadows.cpp
	draws the maps): PROGRAM_A a projected light's map (its cascades), PROGRAM_B
	a point light's six faces, both in one depth atlas on unit 8 compared in
	hardware (sampler2DShadow, a 2 x 2 filter per lookup).

	The conventions are the GL module's (content/basepr/pak0/glprogs/
	shadow_interaction.*, shadow_point_*): a projected map stores the light's
	falloff coordinate (linear depth along the light) and its rows are planes
	localized to the surface, so the receiver projects its own position; a
	point face stores the distance from the light over the far distance.
	The receiver bias is the larger of the constant one (plus the slope's) and
	the texel one scaled by the slope; the receiver is first pushed along its
	normal by a texel's world size times the sine of its angle to the light.

	Point faces (the caster pass draws them with the same axes): face f looks
	along F, its texture S and T axes are those below, s = v.S / v.F,
	t = v.T / v.F, S x T = -F as a camera's.

===============================================================================
*/

#ifndef __GLES3_SHADOW_GLSL_H__
#define __GLES3_SHADOW_GLSL_H__

// the vertex shader's part: ShadowVertex( position, normal ) once in main()
#define GLES3_GLSL_SHADOW_VS \
	"#if defined( PROGRAM_A ) || defined( PROGRAM_B )\n" \
	"out vec4 v_shadowPosition;\n" \
	"out vec3 v_shadowNormal;\n" \
	"out float v_viewDepth;\n" \
	"uniform vec4 rp_modelViewZ;\n" \
	"#endif\n" \
	"void ShadowVertex( vec4 position, vec3 normal ) {\n" \
	"#if defined( PROGRAM_A ) || defined( PROGRAM_B )\n" \
	"	v_shadowPosition = position;\n" \
	"	v_shadowNormal = normal;\n" \
	"	v_viewDepth = -dot( position, rp_modelViewZ );\n" \
	"#endif\n" \
	"}\n"

// the fragment shader's part: ShadowVisibility() is 1 when lit, 0 in shadow (1 without a map)
#define GLES3_GLSL_SHADOW_FS \
	"#if defined( PROGRAM_A ) || defined( PROGRAM_B )\n" \
	"uniform highp sampler2DShadow u_tex8;\n" \
	"in vec4 v_shadowPosition;\n" \
	"in vec3 v_shadowNormal;\n" \
	"in float v_viewDepth;\n" \
	"uniform vec4 rp_localLightOrigin;\n" \
	"uniform vec4 rp_shadowParms;		// x cascades, y one atlas texel (uv), z lookups (1 or 4), w constant bias\n" \
	"float ShadowCompare( vec2 uv, float depth, vec4 rect ) {\n" \
	"	vec4 inner = rect + vec4( 0.5, 0.5, -0.5, -0.5 ) * rp_shadowParms.y;\n" \
	"	if ( rp_shadowParms.z < 2.0 ) {\n" \
	"		return texture( u_tex8, vec3( clamp( uv, inner.xy, inner.zw ), depth ) );\n" \
	"	}\n" \
	"	float o = 0.5 * rp_shadowParms.y;\n" \
	"	float s = texture( u_tex8, vec3( clamp( uv + vec2( -o, -o ), inner.xy, inner.zw ), depth ) );\n" \
	"	s += texture( u_tex8, vec3( clamp( uv + vec2( o, -o ), inner.xy, inner.zw ), depth ) );\n" \
	"	s += texture( u_tex8, vec3( clamp( uv + vec2( -o, o ), inner.xy, inner.zw ), depth ) );\n" \
	"	s += texture( u_tex8, vec3( clamp( uv + vec2( o, o ), inner.xy, inner.zw ), depth ) );\n" \
	"	return s * 0.25;\n" \
	"}\n" \
	"#endif\n" \
	"#if defined( PROGRAM_A )\n" \
	"uniform vec4 rp_shadowProj0;\nuniform vec4 rp_shadowProj1;\nuniform vec4 rp_shadowProj2;\nuniform vec4 rp_shadowProj3;\n" \
	"uniform vec4 rp_shadowProj4;\nuniform vec4 rp_shadowProj5;\nuniform vec4 rp_shadowProj6;\nuniform vec4 rp_shadowProj7;\n" \
	"uniform vec4 rp_shadowProj8;\nuniform vec4 rp_shadowProj9;\nuniform vec4 rp_shadowProj10;\nuniform vec4 rp_shadowProj11;\n" \
	"uniform vec4 rp_shadowProj12;\nuniform vec4 rp_shadowProj13;\nuniform vec4 rp_shadowProj14;\nuniform vec4 rp_shadowProj15;\n" \
	"uniform vec4 rp_shadowRect0;\nuniform vec4 rp_shadowRect1;\nuniform vec4 rp_shadowRect2;\nuniform vec4 rp_shadowRect3;\n" \
	"uniform vec4 rp_shadowSplits;		// the view depths the cascades change at\n" \
	"uniform vec4 rp_shadowBias;		// each cascade's texel depth bias\n" \
	"uniform vec4 rp_shadowNormalOffset;	// each cascade's normal offset: world units, or per unit of light depth when negative\n" \
	"float ShadowVisibility() {\n" \
	"	vec3 n = normalize( v_shadowNormal );\n" \
	"	vec3 l = normalize( rp_localLightOrigin.xyz - v_shadowPosition.xyz );\n" \
	"	float cosT = clamp( dot( n, l ), 0.05, 1.0 );\n" \
	"	float sinT = sqrt( 1.0 - cosT * cosT );\n" \
	"	float slope = min( sinT / cosT, 4.0 );\n" \
	"	vec4 r0 = rp_shadowProj0; vec4 r1 = rp_shadowProj1; vec4 r2 = rp_shadowProj2; vec4 r3 = rp_shadowProj3;\n" \
	"	vec4 rect = rp_shadowRect0;\n" \
	"	float texelBias = rp_shadowBias.x;\n" \
	"	float normalOffset = rp_shadowNormalOffset.x;\n" \
	"	if ( rp_shadowParms.x > 1.5 && v_viewDepth >= rp_shadowSplits.x ) {\n" \
	"		r0 = rp_shadowProj4; r1 = rp_shadowProj5; r2 = rp_shadowProj6; r3 = rp_shadowProj7;\n" \
	"		rect = rp_shadowRect1; texelBias = rp_shadowBias.y; normalOffset = rp_shadowNormalOffset.y;\n" \
	"		if ( rp_shadowParms.x > 2.5 && v_viewDepth >= rp_shadowSplits.y ) {\n" \
	"			r0 = rp_shadowProj8; r1 = rp_shadowProj9; r2 = rp_shadowProj10; r3 = rp_shadowProj11;\n" \
	"			rect = rp_shadowRect2; texelBias = rp_shadowBias.z; normalOffset = rp_shadowNormalOffset.z;\n" \
	"			if ( rp_shadowParms.x > 3.5 && v_viewDepth >= rp_shadowSplits.z ) {\n" \
	"				r0 = rp_shadowProj12; r1 = rp_shadowProj13; r2 = rp_shadowProj14; r3 = rp_shadowProj15;\n" \
	"				rect = rp_shadowRect3; texelBias = rp_shadowBias.w; normalOffset = rp_shadowNormalOffset.w;\n" \
	"			}\n" \
	"		}\n" \
	"	}\n" \
	"	vec4 p = v_shadowPosition;\n" \
	"	float offset = normalOffset < 0.0 ? -normalOffset * max( dot( p, r3 ), 0.0 ) : normalOffset;\n" \
	"	p = vec4( p.xyz + n * ( offset * sinT ), 1.0 );\n" \
	"	vec4 sc = vec4( dot( p, r0 ), dot( p, r1 ), dot( p, r2 ), dot( p, r3 ) );\n" \
	"	if ( sc.w <= 0.00001 || sc.z >= 1.0 ) {\n" \
	"		return 1.0;\n" \
	"	}\n" \
	"	vec2 local = sc.xy / sc.w * 0.5 + 0.5;\n" \
	"	if ( any( lessThan( local, vec2( 0.0 ) ) ) || any( greaterThan( local, vec2( 1.0 ) ) ) ) {\n" \
	"		return 1.0;\n" \
	"	}\n" \
	"	float bias = max( rp_shadowParms.w, texelBias * ( 1.0 + slope ) );\n" \
	"	return ShadowCompare( mix( rect.xy, rect.zw, local ), sc.z - bias, rect );\n" \
	"}\n" \
	"#elif defined( PROGRAM_B )\n" \
	"uniform vec4 rp_modelX;\nuniform vec4 rp_modelY;\nuniform vec4 rp_modelZ;\n" \
	"uniform vec4 rp_shadowPoint;		// x one over the far distance, y the texel depth bias, z the normal offset per distance, w the normal bias\n" \
	"uniform vec4 rp_shadowFace0;\nuniform vec4 rp_shadowFace1;\nuniform vec4 rp_shadowFace2;\n" \
	"uniform vec4 rp_shadowFace3;\nuniform vec4 rp_shadowFace4;\nuniform vec4 rp_shadowFace5;\n" \
	"float ShadowVisibility() {\n" \
	"	vec3 n = normalize( v_shadowNormal );\n" \
	"	vec3 toLight = rp_localLightOrigin.xyz - v_shadowPosition.xyz;\n" \
	"	float cosT = clamp( dot( n, normalize( toLight ) ), 0.05, 1.0 );\n" \
	"	float sinT = sqrt( 1.0 - cosT * cosT );\n" \
	"	float slope = min( sinT / cosT, 4.0 );\n" \
	"	vec3 lv = -toLight;\n" \
	"	vec3 v = vec3( dot( rp_modelX.xyz, lv ), dot( rp_modelY.xyz, lv ), dot( rp_modelZ.xyz, lv ) );\n" \
	"	vec3 wn = vec3( dot( rp_modelX.xyz, n ), dot( rp_modelY.xyz, n ), dot( rp_modelZ.xyz, n ) );\n" \
	"	v += wn * ( rp_shadowPoint.z * length( v ) * sinT );\n" \
	"	float depth = length( v ) * rp_shadowPoint.x;\n" \
	"	if ( depth >= 1.0 ) {\n" \
	"		return 1.0;\n" \
	"	}\n" \
	"	vec3 a = abs( v );\n" \
	"	vec2 st;\n" \
	"	vec4 face;\n" \
	"	if ( a.x >= a.y && a.x >= a.z ) {\n" \
	"		if ( v.x > 0.0 ) { st = vec2( v.z, v.y ) / a.x; face = rp_shadowFace0; }\n" \
	"		else { st = vec2( -v.z, v.y ) / a.x; face = rp_shadowFace1; }\n" \
	"	} else if ( a.y >= a.z ) {\n" \
	"		if ( v.y > 0.0 ) { st = vec2( v.x, v.z ) / a.y; face = rp_shadowFace2; }\n" \
	"		else { st = vec2( v.x, -v.z ) / a.y; face = rp_shadowFace3; }\n" \
	"	} else {\n" \
	"		if ( v.z > 0.0 ) { st = vec2( -v.x, v.y ) / a.z; face = rp_shadowFace4; }\n" \
	"		else { st = vec2( v.x, v.y ) / a.z; face = rp_shadowFace5; }\n" \
	"	}\n" \
	"	vec4 rect = vec4( face.xy, face.xy + face.zw );\n" \
	"	float bias = max( rp_shadowParms.w + rp_shadowPoint.w * sinT, rp_shadowPoint.y * ( 1.0 + slope ) );\n" \
	"	return ShadowCompare( face.xy + ( st * 0.5 + 0.5 ) * face.zw, depth - bias, rect );\n" \
	"}\n" \
	"#else\n" \
	"float ShadowVisibility() {\n" \
	"	return 1.0;\n" \
	"}\n" \
	"#endif\n"

// a normal map texel in the RXGB layout every program reads (X in alpha and red, Y in green, Z in blue): an
// EAC_RG11 map (NORMAL_RG: its swizzle gives X, Y and X) stores no Z, rebuilt here as sqrt( 1 - x^2 - y^2 )
#define GLES3_GLSL_BUMP \
	"mediump vec4 BumpTexel( mediump vec4 t ) {\n" \
	"#if defined( NORMAL_RG )\n" \
	"	mediump vec2 xy = t.rg * 2.0 - 1.0;\n" \
	"	t.b = sqrt( max( 1.0 - dot( xy, xy ), 0.0 ) ) * 0.5 + 0.5;\n" \
	"	t.a = t.r;\n" \
	"#endif\n" \
	"	return t;\n" \
	"}\n"

#endif /* !__GLES3_SHADOW_GLSL_H__ */
