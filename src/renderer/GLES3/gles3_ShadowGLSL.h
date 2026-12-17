// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The shadow maps' GLSL every interaction program shares (gles3_Shadows.cpp
	draws the maps): PROGRAM_A a projected light's map (its cascades), PROGRAM_B
	a point light's six faces, both in one depth atlas on unit 8 compared in
	hardware (sampler2DShadow, a 2 x 2 filter per lookup).

	The filters are the GL module's (r_shadowMapFilterMode, r_shadowMapFilterTaps,
	r_shadowMapFilterRadius, r_shadowMapPCSS*, r_shadowMapSunAngle,
	r_shadowMapCascadeBlend, r_shadowMapReceiverPlaneBias, r_shadowMapPoint*),
	made for the tile: every PCF tap one hardware 2 x 2 compare instead of the
	desktop's raw read and test, PCSS's blocker search alone reading the raw
	depth (unit 15: the same atlas through a sampler object without the
	compare), the kernel turned by an ALU hash instead of a noise texture.
	r_shadowMapFilterMode 3 and r_shadowMapPointFilterMode 2 (upstream's
	blue noise Vogel disc) are a variant of their own (SHADOW_VOGEL: the other
	filters' code is not in it): as many lookups as taps, the disc turned at
	every pixel by an interleaved gradient noise, upstream's substitute where
	no unit is left for its 64 x 64 noise texture -- here always: an ALU
	expression, no unit and no fetch. r_shadowMapDistanceFade fades a small far
	light's shadows out (a lerp), one faded out draws no map at all. Also
	the receiver plane from the derivatives once before any branch; a point
	light's tap compares its own point of the receiver plane in one lookup.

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
	"#if ( defined( PROGRAM_A ) || defined( PROGRAM_B ) ) && !defined( LIGHT_SLOTS )\n" \
	"out vec4 v_shadowPosition;\n" \
	"out vec3 v_shadowNormal;\n" \
	"out float v_viewDepth;\n" \
	"uniform vec4 rp_modelViewZ;\n" \
	"#endif\n" \
	"void ShadowVertex( vec4 position, vec3 normal ) {\n" \
	"#if ( defined( PROGRAM_A ) || defined( PROGRAM_B ) ) && !defined( LIGHT_SLOTS )\n" \
	"	v_shadowPosition = position;\n" \
	"	v_shadowNormal = normal;\n" \
	"	v_viewDepth = -dot( position, rp_modelViewZ );\n" \
	"#endif\n" \
	"}\n"

// the filters every receiver shares (the single light's below, the multi light slots in gles3_Shaders.cpp)
#define GLES3_GLSL_SHADOW_FILTER \
	"// the filters' kernels (shadow_interaction.fs): a ring of four for five taps, the Poisson set's first eight or twelve\n" \
	"const vec2 kShadowRing0 = vec2( 0.670820, 0.223607 );\n" \
	"const vec2 kShadowRing1 = vec2( -0.223607, 0.670820 );\n" \
	"const vec2 kShadowPoisson[12] = vec2[12](\n" \
	"	vec2( -0.326212, -0.405805 ), vec2( -0.840144, -0.073580 ), vec2( -0.695914, 0.457137 ), vec2( -0.203345, 0.620716 ),\n" \
	"	vec2( 0.962340, -0.194983 ), vec2( 0.473434, -0.480026 ), vec2( 0.519456, 0.767022 ), vec2( 0.185461, -0.893124 ),\n" \
	"	vec2( 0.507431, 0.064425 ), vec2( 0.896420, 0.412458 ), vec2( -0.321940, -0.932615 ), vec2( -0.791559, -0.597705 ) );\n" \
	"const float kShadowPoissonLength[12] = float[12]( 0.5206649, 0.8433599, 0.8326287, 0.6531750, 0.9818944, 0.6742141,\n" \
	"	0.9263678, 0.9121767, 0.5115044, 0.9867575, 0.9866185, 0.9918755 );\n" \
	"// mode 0 keeps the kernel still; 1 and 2 turn it by a hash of the key, ALU rather than a noise texture's fetch\n" \
	"mat2 ShadowKernelRotation( float mode, vec3 key ) {\n" \
	"	if ( mode < 0.5 ) {\n" \
	"		return mat2( 1.0 );\n" \
	"	}\n" \
	"	float angle = fract( sin( dot( key, vec3( 12.9898, 78.233, 37.719 ) ) ) * 43758.5453 ) * 6.2831853;\n" \
	"	float s = sin( angle );\n" \
	"	float c = cos( angle );\n" \
	"	return mat2( c, s, -s, c );\n" \
	"}\n" \
	"#if defined( SHADOW_VOGEL )\n" \
	"// shadow_interaction.fs' blue noise Vogel disc (r_shadowMapFilterMode 3, r_shadowMapPointFilterMode 2): taps of equal\n" \
	"// area along the golden angle, turned at every pixel; phase turns it once more each frame while the temporal AA jitters\n" \
	"const mat2 kShadowGolden = mat2( -0.73736888, 0.67549029, -0.67549029, -0.73736888 );\n" \
	"vec2 ShadowVogelStart( float phase ) {\n" \
	"	float noise = fract( 52.9829189 * fract( dot( gl_FragCoord.xy, vec2( 0.06711056, 0.00583715 ) ) ) );\n" \
	"	float angle = fract( noise + phase ) * 6.2831853;\n" \
	"	return vec2( cos( angle ), sin( angle ) );\n" \
	"}\n" \
	"float ShadowVogelPCF( highp sampler2DShadow map, vec2 uv, float depth, vec4 box, float texel, float radius, float taps,\n" \
	"		float phase, float tapBias ) {\n" \
	"	if ( taps < 1.5 || radius <= 0.0 ) {\n" \
	"		return textureLod( map, vec3( clamp( uv, box.xy, box.zw ), depth ), 0.0 );\n" \
	"	}\n" \
	"	int count = int( min( taps + 0.5, 13.0 ) );\n" \
	"	float share = 1.0 / float( count );\n" \
	"	float reach = texel * radius;\n" \
	"	vec2 dir = ShadowVogelStart( phase );\n" \
	"	float lit = 0.0;\n" \
	"	for ( int i = 0; i < 13; i++ ) {\n" \
	"		if ( i >= count ) {\n" \
	"			break;\n" \
	"		}\n" \
	"		float r = sqrt( ( float( i ) + 0.5 ) * share );\n" \
	"		lit += textureLod( map, vec3( clamp( uv + dir * ( r * reach ), box.xy, box.zw ), depth - r * tapBias ), 0.0 );\n" \
	"		dir = kShadowGolden * dir;\n" \
	"	}\n" \
	"	return lit * share;\n" \
	"}\n" \
	"#endif\n" \
	"// the PCF: the centre and the kernel's taps, each a hardware 2 x 2 compare (the sampler's LINEAR compare), each tap's\n" \
	"// depth lowered by its distance from the centre times tapBias (the receiver's footprint over the kernel)\n" \
	"float ShadowPCF( highp sampler2DShadow map, vec2 uv, float depth, vec4 box, float texel, float radius, float taps,\n" \
	"		mat2 rot, float tapBias ) {\n" \
	"	float lit = textureLod( map, vec3( clamp( uv, box.xy, box.zw ), depth ), 0.0 );\n" \
	"	if ( taps < 1.5 || radius <= 0.0 ) {\n" \
	"		return lit;\n" \
	"	}\n" \
	"	float reach = texel * radius;\n" \
	"	if ( taps < 5.5 ) {\n" \
	"		vec2 o1 = rot * kShadowRing0 * reach;\n" \
	"		vec2 o2 = rot * kShadowRing1 * reach;\n" \
	"		float ring = depth - 0.7071065 * tapBias;\n" \
	"		lit += textureLod( map, vec3( clamp( uv + o1, box.xy, box.zw ), ring ), 0.0 );\n" \
	"		lit += textureLod( map, vec3( clamp( uv + o2, box.xy, box.zw ), ring ), 0.0 );\n" \
	"		lit += textureLod( map, vec3( clamp( uv - o1, box.xy, box.zw ), ring ), 0.0 );\n" \
	"		lit += textureLod( map, vec3( clamp( uv - o2, box.xy, box.zw ), ring ), 0.0 );\n" \
	"		return lit * 0.2;\n" \
	"	}\n" \
	"	int count = taps < 9.5 ? 8 : 12;\n" \
	"	for ( int i = 0; i < 12; i++ ) {\n" \
	"		if ( i >= count ) {\n" \
	"			break;\n" \
	"		}\n" \
	"		lit += textureLod( map, vec3( clamp( uv + rot * kShadowPoisson[i] * reach, box.xy, box.zw ),\n" \
	"			depth - kShadowPoissonLength[i] * tapBias ), 0.0 );\n" \
	"	}\n" \
	"	return lit / float( count + 1 );\n" \
	"}\n" \
	"// a direction from a point light into its face of the atlas (gles3_Shadows.cpp's face axes): the atlas coordinate,\n" \
	"// the face's rectangle\n" \
	"vec2 PointFaceUv( vec3 v, vec4 faces[6], out vec4 rect ) {\n" \
	"	vec3 a = abs( v );\n" \
	"	vec2 st;\n" \
	"	vec4 f;\n" \
	"	if ( a.x >= a.y && a.x >= a.z ) {\n" \
	"		if ( v.x > 0.0 ) { st = vec2( v.z, v.y ) / a.x; f = faces[0]; }\n" \
	"		else { st = vec2( -v.z, v.y ) / a.x; f = faces[1]; }\n" \
	"	} else if ( a.y >= a.z ) {\n" \
	"		if ( v.y > 0.0 ) { st = vec2( v.x, v.z ) / a.y; f = faces[2]; }\n" \
	"		else { st = vec2( v.x, -v.z ) / a.y; f = faces[3]; }\n" \
	"	} else {\n" \
	"		if ( v.z > 0.0 ) { st = vec2( -v.x, v.y ) / a.z; f = faces[4]; }\n" \
	"		else { st = vec2( v.x, v.y ) / a.z; f = faces[5]; }\n" \
	"	}\n" \
	"	rect = vec4( f.xy, f.xy + f.zw );\n" \
	"	return f.xy + ( st * 0.5 + 0.5 ) * f.zw;\n" \
	"}\n" \
	"// one hardware compare along a direction: a tap across a face's edge takes the face it falls in, as a cube would\n" \
	"float PointTap( highp sampler2DShadow map, vec4 faces[6], float texel, vec3 dir, float depth ) {\n" \
	"	vec4 rect;\n" \
	"	vec2 uv = PointFaceUv( dir, faces, rect );\n" \
	"	vec4 inner = rect + vec4( 0.5, 0.5, -0.5, -0.5 ) * texel;\n" \
	"	return textureLod( map, vec3( clamp( uv, inner.xy, inner.zw ), depth ), 0.0 );\n" \
	"}\n" \
	"// the receiver plane's depth along a tap's ray (shadow_point_interaction.fs' PointShadowPlaneDepth): a tap compares\n" \
	"// its own point of the receiver, not the centre's; near the plane's horizon the centre's depth\n" \
	"float PointPlaneDepth( vec4 plane, vec3 dir, float depth ) {\n" \
	"	if ( dot( plane.xyz, plane.xyz ) < 0.5 ) {\n" \
	"		return depth;\n" \
	"	}\n" \
	"	float denominator = dot( plane.xyz, normalize( dir ) );\n" \
	"	float distance = plane.w / ( abs( denominator ) > 1.0e-5 ? denominator : 1.0 );\n" \
	"	return abs( denominator ) > 1.0e-5 && distance > 0.0 && distance < 1.0 ? distance : depth;\n" \
	"}\n" \
	"// a point light's filter (shadow_point_interaction.fs' SamplePointShadow): filter x mode (0 still, 1 turned), y taps,\n" \
	"// z radius in texels, w one face texel in face coordinates (2 / face size). Mode 0 with nine taps a texel apart is the\n" \
	"// face's own 3 x 3 grid; else the ring or the Poisson set in the plane across the ray. Every tap one hardware compare\n" \
	"// against its own point on the receiver plane: the desktop's four lookups per tap for steep receivers stay off the tile.\n" \
	"float PointShadowFilter( highp sampler2DShadow map, vec4 faces[6], float texel, vec3 v, float depth, float bias,\n" \
	"		vec4 plane, vec4 kernel, float phase ) {\n" \
	"	vec3 dir = normalize( v );\n" \
	"#if defined( SHADOW_VOGEL )\n" \
	"	if ( kernel.y < 1.5 || kernel.z <= 0.0 || kernel.w <= 0.0 ) {\n" \
	"		return PointTap( map, faces, texel, dir, depth - bias );\n" \
	"	}\n" \
	"	vec3 vogelUp = abs( dir.z ) < 0.99 ? vec3( 0.0, 0.0, 1.0 ) : vec3( 0.0, 1.0, 0.0 );\n" \
	"	vec3 vogelS = normalize( cross( vogelUp, dir ) );\n" \
	"	vec3 vogelT = cross( dir, vogelS );\n" \
	"	int vogelCount = int( min( kernel.y + 0.5, 13.0 ) );\n" \
	"	float share = 1.0 / float( vogelCount );\n" \
	"	vec2 vogelDir = ShadowVogelStart( phase );\n" \
	"	float vogelLit = 0.0;\n" \
	"	for ( int i = 0; i < 13; i++ ) {\n" \
	"		if ( i >= vogelCount ) {\n" \
	"			break;\n" \
	"		}\n" \
	"		vec2 o = vogelDir * ( sqrt( ( float( i ) + 0.5 ) * share ) * kernel.w * kernel.z );\n" \
	"		vec3 tapDir = dir + vogelS * o.x + vogelT * o.y;\n" \
	"		vogelLit += PointTap( map, faces, texel, tapDir, PointPlaneDepth( plane, tapDir, depth ) - bias );\n" \
	"		vogelDir = kShadowGolden * vogelDir;\n" \
	"	}\n" \
	"	return vogelLit * share;\n" \
	"#else\n" \
	"	float lit = PointTap( map, faces, texel, dir, depth - bias );\n" \
	"	if ( kernel.y < 1.5 || kernel.z <= 0.0 || kernel.w <= 0.0 ) {\n" \
	"		return lit;\n" \
	"	}\n" \
	"	if ( kernel.x < 0.5 && kernel.y > 5.5 && kernel.y < 9.5 && abs( kernel.z - 1.0 ) < 0.01 ) {\n" \
	"		vec3 a = abs( dir );\n" \
	"		vec3 face;\n" \
	"		vec3 axisS;\n" \
	"		vec3 axisT;\n" \
	"		if ( a.x >= a.y && a.x >= a.z ) {\n" \
	"			float side = dir.x >= 0.0 ? 1.0 : -1.0;\n" \
	"			face = vec3( side, 0.0, 0.0 ); axisS = vec3( 0.0, 0.0, -side ); axisT = vec3( 0.0, -1.0, 0.0 );\n" \
	"		} else if ( a.y >= a.z ) {\n" \
	"			float side = dir.y >= 0.0 ? 1.0 : -1.0;\n" \
	"			face = vec3( 0.0, side, 0.0 ); axisS = vec3( 1.0, 0.0, 0.0 ); axisT = vec3( 0.0, 0.0, side );\n" \
	"		} else {\n" \
	"			float side = dir.z >= 0.0 ? 1.0 : -1.0;\n" \
	"			face = vec3( 0.0, 0.0, side ); axisS = vec3( side, 0.0, 0.0 ); axisT = vec3( 0.0, -1.0, 0.0 );\n" \
	"		}\n" \
	"		vec2 st = vec2( dot( dir, axisS ), dot( dir, axisT ) ) / dot( dir, face );\n" \
	"		lit = 0.0;\n" \
	"		for ( int j = -1; j <= 1; j++ ) {\n" \
	"			for ( int i = -1; i <= 1; i++ ) {\n" \
	"				vec2 tapSt = st + vec2( float( i ), float( j ) ) * kernel.w;\n" \
	"				vec3 tapDir = face + axisS * tapSt.x + axisT * tapSt.y;\n" \
	"				lit += PointTap( map, faces, texel, tapDir, PointPlaneDepth( plane, tapDir, depth ) - bias );\n" \
	"			}\n" \
	"		}\n" \
	"		return lit * ( 1.0 / 9.0 );\n" \
	"	}\n" \
	"	vec3 up = abs( dir.z ) < 0.99 ? vec3( 0.0, 0.0, 1.0 ) : vec3( 0.0, 1.0, 0.0 );\n" \
	"	vec3 tangent = normalize( cross( up, dir ) );\n" \
	"	vec3 bitangent = cross( dir, tangent );\n" \
	"	float reach = kernel.w * kernel.z;\n" \
	"	mat2 rot = ShadowKernelRotation( kernel.x, floor( dir * 37.0 ) );\n" \
	"	if ( kernel.y < 5.5 ) {\n" \
	"		vec2 o1 = rot * kShadowRing0 * reach;\n" \
	"		vec2 o2 = rot * kShadowRing1 * reach;\n" \
	"		vec3 d1 = dir + tangent * o1.x + bitangent * o1.y;\n" \
	"		vec3 d2 = dir + tangent * o2.x + bitangent * o2.y;\n" \
	"		vec3 d3 = dir - tangent * o1.x - bitangent * o1.y;\n" \
	"		vec3 d4 = dir - tangent * o2.x - bitangent * o2.y;\n" \
	"		lit += PointTap( map, faces, texel, d1, PointPlaneDepth( plane, d1, depth ) - bias );\n" \
	"		lit += PointTap( map, faces, texel, d2, PointPlaneDepth( plane, d2, depth ) - bias );\n" \
	"		lit += PointTap( map, faces, texel, d3, PointPlaneDepth( plane, d3, depth ) - bias );\n" \
	"		lit += PointTap( map, faces, texel, d4, PointPlaneDepth( plane, d4, depth ) - bias );\n" \
	"		return lit * 0.2;\n" \
	"	}\n" \
	"	int count = kernel.y < 9.5 ? 8 : 12;\n" \
	"	for ( int i = 0; i < 12; i++ ) {\n" \
	"		if ( i >= count ) {\n" \
	"			break;\n" \
	"		}\n" \
	"		vec2 o = rot * kShadowPoisson[i] * reach;\n" \
	"		vec3 tapDir = dir + tangent * o.x + bitangent * o.y;\n" \
	"		lit += PointTap( map, faces, texel, tapDir, PointPlaneDepth( plane, tapDir, depth ) - bias );\n" \
	"	}\n" \
	"	return lit / float( count + 1 );\n" \
	"#endif\n" \
	"}\n"

// the fragment shader's part: ShadowVisibility() is the colour of the light that reaches the receiver (1 without a map)
#define GLES3_GLSL_SHADOW_FS \
	"#if defined( SHADOW_DEBUG )\n" \
	"uniform vec4 rp_shadowDebug;		// x r_shadowMapDebugMode, y the receiver's reason: 0 the map, 2 stencil volumes, 3 no shadow, 4 an unshadowed translucent\n" \
	"vec4 g_shadowDebugColor = vec4( 0.0 );\n" \
	"bool ShadowDebugIs( float mode ) {\n" \
	"	return abs( rp_shadowDebug.x - mode ) < 0.5;\n" \
	"}\n" \
	"// shadow_interaction.fs' ShadowReceiverDebugOutput: 13 the receiver's eligibility, 14 why it is not on the map\n" \
	"vec3 ShadowReasonColor() {\n" \
	"	float reason = floor( rp_shadowDebug.y + 0.5 );\n" \
	"	if ( ShadowDebugIs( 13.0 ) ) {\n" \
	"		return reason < 0.5 ? vec3( 0.0, 0.95, 0.18 ) : reason < 1.5 ? vec3( 0.0, 0.85, 1.0 ) : vec3( 1.0, 0.18, 0.08 );\n" \
	"	}\n" \
	"	return reason < 0.5 ? vec3( 0.0, 0.85, 0.16 ) : reason < 1.5 ? vec3( 0.0, 0.82, 1.0 ) : reason < 2.5 ? vec3( 1.0, 0.08, 0.08 )\n" \
	"		: reason < 3.5 ? vec3( 0.95, 0.12, 1.0 ) : reason < 4.5 ? vec3( 1.0, 0.86, 0.08 ) : vec3( 1.0, 0.45, 0.0 );\n" \
	"}\n" \
	"#define SHADOW_DEBUG_OFF( mode ) ShadowDebugIs( mode )\n" \
	"#else\n" \
	"#define SHADOW_DEBUG_OFF( mode ) false\n" \
	"#endif\n" \
	"// r_shadowMapDebugMode's colour in place of the light's: every receiver program's last statement\n" \
	"void ShadowDebugApply( inout vec4 color ) {\n" \
	"#if defined( SHADOW_DEBUG )\n" \
	"	if ( g_shadowDebugColor.a > 0.0 ) {\n" \
	"		color = vec4( g_shadowDebugColor.rgb, 1.0 );\n" \
	"	}\n" \
	"#endif\n" \
	"}\n" \
	"#if defined( LIGHT_INSTANCES ) && ( defined( PROGRAM_A ) || defined( PROGRAM_B ) )\n" \
	"// the light instances (RB_GLES3_DrawLightInstances): each light's shadow map out of the view's lights' data, from the\n" \
	"// instance's light on (GLES3_LIGHT_DATA_*, gles3_local.h; RB_GLES3_LightShadowData fills it) -- what its own draw has as\n" \
	"// uniforms. A light with translucent moments draws alone.\n" \
	"layout(std140, binding = 0) uniform LightData { highp vec4 u_lights[1024]; };\n" \
	"#if defined( LIGHT_SLOTS )\n" \
	"// the multi light draws: the light of the slot being lit, the receiver out of the program's packed varyings\n" \
	"highp int g_light;\n" \
	"#define v_light g_light\n" \
	"in vec4 v_worldPosition;\n" \
	"in vec4 v_worldNormal;\n" \
	"#define v_shadowPosition vec4( v_worldPosition.xyz, 1.0 )\n" \
	"#define v_shadowNormal v_worldNormal.xyz\n" \
	"#define v_viewDepth v_worldNormal.w\n" \
	"#else\n" \
	"flat in highp int v_light;\n" \
	"#endif\n" \
	"#define rp_localLightOrigin u_lights[v_light]\n" \
	"#define rp_shadowParms u_lights[v_light + 7]\n" \
	"#define rp_shadowFilter u_lights[v_light + 8]\n" \
	"#define rp_shadowMoment vec4( 0.0 )\n" \
	"#define rp_shadowMoment2 vec4( 0.0 )\n" \
	"#define rp_shadowMomentRect0 vec4( 0.0 )\n" \
	"#define rp_shadowMomentRect1 vec4( 0.0 )\n" \
	"#define rp_shadowMomentRect2 vec4( 0.0 )\n" \
	"#define rp_shadowMomentRect3 vec4( 0.0 )\n" \
	"#define rp_shadowMomentRect4 vec4( 0.0 )\n" \
	"#define rp_shadowMomentRect5 vec4( 0.0 )\n" \
	"#if defined( PROGRAM_A )\n" \
	"#define rp_shadowSplits u_lights[v_light + 9]\n" \
	"#define rp_shadowBias u_lights[v_light + 10]\n" \
	"#define rp_shadowNormalOffset u_lights[v_light + 11]\n" \
	"#define rp_shadowFilter2 u_lights[v_light + 12]\n" \
	"#define rp_shadowScalarBias u_lights[v_light + 13]\n" \
	"#define rp_shadowBiasScale u_lights[v_light + 14]\n" \
	"#define rp_shadowStep u_lights[v_light + 15]\n" \
	"#define rp_shadowSun u_lights[v_light + 16]\n" \
	"#define rp_shadowRect0 u_lights[v_light + 17]\n" \
	"#define rp_shadowRect1 u_lights[v_light + 18]\n" \
	"#define rp_shadowRect2 u_lights[v_light + 19]\n" \
	"#define rp_shadowRect3 u_lights[v_light + 20]\n" \
	"#define rp_shadowProj0 u_lights[v_light + 21]\n" \
	"#define rp_shadowProj1 u_lights[v_light + 22]\n" \
	"#define rp_shadowProj2 u_lights[v_light + 23]\n" \
	"#define rp_shadowProj3 u_lights[v_light + 24]\n" \
	"#define rp_shadowProj4 u_lights[v_light + 25]\n" \
	"#define rp_shadowProj5 u_lights[v_light + 26]\n" \
	"#define rp_shadowProj6 u_lights[v_light + 27]\n" \
	"#define rp_shadowProj7 u_lights[v_light + 28]\n" \
	"#define rp_shadowProj8 u_lights[v_light + 29]\n" \
	"#define rp_shadowProj9 u_lights[v_light + 30]\n" \
	"#define rp_shadowProj10 u_lights[v_light + 31]\n" \
	"#define rp_shadowProj11 u_lights[v_light + 32]\n" \
	"#define rp_shadowProj12 u_lights[v_light + 33]\n" \
	"#define rp_shadowProj13 u_lights[v_light + 34]\n" \
	"#define rp_shadowProj14 u_lights[v_light + 35]\n" \
	"#define rp_shadowProj15 u_lights[v_light + 36]\n" \
	"#else\n" \
	"#define rp_shadowPoint u_lights[v_light + 9]\n" \
	"#define rp_shadowFace0 u_lights[v_light + 10]\n" \
	"#define rp_shadowFace1 u_lights[v_light + 11]\n" \
	"#define rp_shadowFace2 u_lights[v_light + 12]\n" \
	"#define rp_shadowFace3 u_lights[v_light + 13]\n" \
	"#define rp_shadowFace4 u_lights[v_light + 14]\n" \
	"#define rp_shadowFace5 u_lights[v_light + 15]\n" \
	"#endif\n" \
	"#endif\n" \
	"#if defined( PROGRAM_A ) || defined( PROGRAM_B )\n" \
	"uniform highp sampler2DShadow u_tex8;\n" \
	"uniform highp sampler2D u_tex15;	// the same atlas without the compare (a sampler object): PCSS's blocker search, the debug views\n" \
	"#if !defined( LIGHT_SLOTS )\n" \
	"in vec4 v_shadowPosition;\n" \
	"in vec3 v_shadowNormal;\n" \
	"in float v_viewDepth;\n" \
	"#endif\n" \
	"#if !defined( LIGHT_INSTANCES )\n" \
	"uniform vec4 rp_localLightOrigin;\n" \
	"uniform vec4 rp_shadowParms;		// y one atlas texel (uv); projected: x cascades, z 1 when unit 15 reads the atlas raw (PCSS);\n" \
	"									// point: x the distance fade, z the Vogel disc's phase, w the constant bias\n" \
	"uniform vec4 rp_shadowFilter;		// projected: x mode, y taps, z radius in texels, w PCSS light radius; point: x mode, y taps, z radius, w one face texel (2 / face size)\n" \
	"#endif\n" \
	"uniform highp sampler2D u_tex9;		// r_shadowMapTranslucentMoments: the red channel's moments (tau, tau z, tau z^2, tau z^3)\n" \
	"uniform highp sampler2D u_tex10;	// the green channel's\n" \
	"uniform highp sampler2D u_tex11;	// the blue channel's\n" \
	"#if !defined( LIGHT_INSTANCES )\n" \
	"uniform vec4 rp_shadowMoment;		// x 1 with moments, y density, z the filter's reach in moment uv (0 one fetch), w the least variance\n" \
	"uniform vec4 rp_shadowMoment2;		// x bleed reduction, y one moment texel (uv)\n" \
	"uniform vec4 rp_shadowMomentRect0;	// projected: each cascade's rectangle of the moments atlas; point: each face's\n" \
	"uniform vec4 rp_shadowMomentRect1;\n" \
	"uniform vec4 rp_shadowMomentRect2;\n" \
	"uniform vec4 rp_shadowMomentRect3;\n" \
	"uniform vec4 rp_shadowMomentRect4;\n" \
	"uniform vec4 rp_shadowMomentRect5;\n" \
	"#endif\n" \
	GLES3_GLSL_SHADOW_FILTER \
	"float ApproxErf( float x ) {\n" \
	"	float ax = abs( x );\n" \
	"	float t = 1.0 / ( 1.0 + 0.3275911 * ax );\n" \
	"	float y = 1.0 - ( ( ( ( ( 1.061405429 * t - 1.453152027 ) * t ) + 1.421413741 ) * t - 0.284496736 ) * t + 0.254829592 ) * t * exp( -ax * ax );\n" \
	"	return sign( x ) * y;\n" \
	"}\n" \
	"// shadow_interaction.fs' ResolveTranslucentShadowMoments: the light the translucent casters in front of the receiver\n" \
	"// let through, the share of their optical depth before it from the moments' mean and variance\n" \
	"float ResolveMoments( vec4 moments, float depth ) {\n" \
	"	float totalTau = max( moments.x, 0.0 );\n" \
	"	if ( totalTau <= 1.0e-4 ) {\n" \
	"		return 1.0;\n" \
	"	}\n" \
	"	float mean = moments.y / totalTau;\n" \
	"	float variance = max( moments.z / totalTau - mean * mean, max( rp_shadowMoment.w, 1.0e-6 ) );\n" \
	"	float fraction = clamp( 0.5 * ( 1.0 + ApproxErf( ( depth - mean ) / sqrt( variance ) * 0.70710678 ) ), 0.0, 1.0 );\n" \
	"	float bleed = clamp( rp_shadowMoment2.x, 0.0, 0.95 );\n" \
	"	fraction = clamp( ( fraction - bleed ) / max( 1.0 - bleed, 1.0e-4 ), 0.0, 1.0 );\n" \
	"	return exp( -min( totalTau * fraction * max( rp_shadowMoment.y, 0.0 ), 16.0 ) );\n" \
	"}\n" \
	"vec4 FilteredMoments( highp sampler2D map, vec2 uv, vec4 box ) {\n" \
	"	vec4 m = textureLod( map, uv, 0.0 );\n" \
	"	if ( rp_shadowMoment.z <= 0.0 ) {\n" \
	"		return m;\n" \
	"	}\n" \
	"	float h = 0.5 * rp_shadowMoment.z;\n" \
	"	m += textureLod( map, clamp( uv + vec2( -h, -h ), box.xy, box.zw ), 0.0 );\n" \
	"	m += textureLod( map, clamp( uv + vec2( h, -h ), box.xy, box.zw ), 0.0 );\n" \
	"	m += textureLod( map, clamp( uv + vec2( -h, h ), box.xy, box.zw ), 0.0 );\n" \
	"	m += textureLod( map, clamp( uv + vec2( h, h ), box.xy, box.zw ), 0.0 );\n" \
	"	return m * 0.2;\n" \
	"}\n" \
	"// the colour the translucent casters let through to a receiver at depth, its moments at uv inside rect\n" \
	"vec3 TranslucentTransmittance( vec2 uv, vec4 rect, float depth ) {\n" \
	"	if ( rp_shadowMoment.x < 0.5 ) {\n" \
	"		return vec3( 1.0 );\n" \
	"	}\n" \
	"	float guard = 0.5 * ( rp_shadowMoment.z + rp_shadowMoment2.y );\n" \
	"	vec4 box = vec4( rect.xy + guard, rect.zw - guard );\n" \
	"	box.xy = min( box.xy, box.zw );\n" \
	"	uv = clamp( uv, box.xy, box.zw );\n" \
	"	return vec3( ResolveMoments( FilteredMoments( u_tex9, uv, box ), depth ),\n" \
	"		ResolveMoments( FilteredMoments( u_tex10, uv, box ), depth ),\n" \
	"		ResolveMoments( FilteredMoments( u_tex11, uv, box ), depth ) );\n" \
	"}\n" \
	"#endif\n" \
	"#if defined( PROGRAM_A )\n" \
	"#if !defined( LIGHT_INSTANCES )\n" \
	"uniform vec4 rp_shadowProj0;\n" \
	"uniform vec4 rp_shadowProj1;\n" \
	"uniform vec4 rp_shadowProj2;\n" \
	"uniform vec4 rp_shadowProj3;\n" \
	"uniform vec4 rp_shadowProj4;\n" \
	"uniform vec4 rp_shadowProj5;\n" \
	"uniform vec4 rp_shadowProj6;\n" \
	"uniform vec4 rp_shadowProj7;\n" \
	"uniform vec4 rp_shadowProj8;\n" \
	"uniform vec4 rp_shadowProj9;\n" \
	"uniform vec4 rp_shadowProj10;\n" \
	"uniform vec4 rp_shadowProj11;\n" \
	"uniform vec4 rp_shadowProj12;\n" \
	"uniform vec4 rp_shadowProj13;\n" \
	"uniform vec4 rp_shadowProj14;\n" \
	"uniform vec4 rp_shadowProj15;\n" \
	"uniform vec4 rp_shadowRect0;\n" \
	"uniform vec4 rp_shadowRect1;\n" \
	"uniform vec4 rp_shadowRect2;\n" \
	"uniform vec4 rp_shadowRect3;\n" \
	"uniform vec4 rp_shadowSplits;		// the view depths the cascades change at\n" \
	"uniform vec4 rp_shadowBias;			// each cascade's texel depth bias\n" \
	"uniform vec4 rp_shadowNormalOffset;	// each cascade's normal offset: world units, or per unit of light depth when negative\n" \
	"uniform vec4 rp_shadowFilter2;		// x PCSS max radius, y the cascades' blend band, z receiver plane bias, w the whole light cascade + 1 (0 none)\n" \
	"uniform vec4 rp_shadowScalarBias;	// x r_shadowMapBias, y r_shadowMapNormalBias, z the Vogel disc's phase, w the distance fade\n" \
	"uniform vec4 rp_shadowBiasScale;	// each cascade's scale of the scalar bias\n" \
	"uniform vec4 rp_shadowStep;			// each cascade's texel depth step: the taps' footprint bias per unit of slope\n" \
	"uniform vec4 rp_shadowSun;			// each cascade's sun penumbra scale (PCSS of a sun-like light), 0 for a point source\n" \
	"#endif\n" \
	"vec4 g_shadowDx;\n" \
	"vec4 g_shadowDy;\n" \
	"// the receiver plane's gradients, before any branch: SHADOW_APPLY skips the lookups of a receiver the light leaves dark\n" \
	"void ShadowPrepare() {\n" \
	"	g_shadowDx = dFdx( v_shadowPosition );\n" \
	"	g_shadowDy = dFdy( v_shadowPosition );\n" \
	"}\n" \
	"// PCSS-lite's blocker search on the raw depth (shadow_interaction.fs' ProjectedPCSSRadius): the radius in texels\n" \
	"float ShadowPenumbraRadius( vec2 uv, float depth, float footprintBias, float receiverW, float sun, vec4 box, float texel,\n" \
	"		mat2 rot ) {\n" \
	"	float baseRadius = rp_shadowFilter.z;\n" \
	"	float lightRadius = rp_shadowFilter.w;\n" \
	"	float maxRadius = rp_shadowFilter2.x;\n" \
	"	if ( lightRadius <= 0.0 || maxRadius <= 0.0 ) {\n" \
	"		return baseRadius;\n" \
	"	}\n" \
	"	// a sun's penumbra reaches the maximum from a blocker that far aside: its search looks that far\n" \
	"	float searchRadius = max( sun > 0.0 ? maxRadius : lightRadius, 0.5 );\n" \
	"	float reach = texel * searchRadius;\n" \
	"	float searchBias = footprintBias * searchRadius;\n" \
	"	float blockers = 0.0;\n" \
	"	float count = 0.0;\n" \
	"	float d0 = textureLod( u_tex15, clamp( uv, box.xy, box.zw ), 0.0 ).r;\n" \
	"	if ( d0 < depth ) {\n" \
	"		blockers += d0;\n" \
	"		count += 1.0;\n" \
	"	}\n" \
	"	// a phone's budget: four of the Poisson set, one a quadrant, instead of eight\n" \
	"	const int kBlockerTaps[4] = int[4]( 0, 4, 6, 2 );\n" \
	"	for ( int t = 0; t < 4; t++ ) {\n" \
	"		int i = kBlockerTaps[t];\n" \
	"		float d = textureLod( u_tex15, clamp( uv + rot * kShadowPoisson[i] * reach, box.xy, box.zw ), 0.0 ).r;\n" \
	"		if ( d < depth - kShadowPoissonLength[i] * searchBias ) {\n" \
	"			blockers += d;\n" \
	"			count += 1.0;\n" \
	"		}\n" \
	"	}\n" \
	"	if ( count <= 0.0 ) {\n" \
	"		return 0.0;	// no blocker: the centre's compare is the answer\n" \
	"	}\n" \
	"	float average = blockers / count;\n" \
	"	float separation = max( depth - average, 0.0 );\n" \
	"	// a point source's penumbra grows with the gap over the blocker's distance; a sun's with the gap times its size\n" \
	"	float penumbra = sun > 0.0 ? separation * sun / max( receiverW, 1.0e-4 )\n" \
	"		: separation / max( average, 1.0e-4 ) * lightRadius;\n" \
	"	return clamp( max( baseRadius, penumbra ), baseRadius, max( baseRadius, maxRadius ) );\n" \
	"}\n" \
	"float ShadowEffectiveRadius() {\n" \
	"	if ( SHADOW_DEBUG_OFF( 9.0 ) ) {\n" \
	"		return 0.0;\n" \
	"	}\n" \
	"	return abs( rp_shadowFilter.x - 2.0 ) < 0.5 ? max( rp_shadowFilter.z, max( rp_shadowFilter.w, rp_shadowFilter2.x ) ) : rp_shadowFilter.z;\n" \
	"}\n" \
	"vec4 ShadowMomentRect( int c ) {\n" \
	"	return c <= 0 ? rp_shadowMomentRect0 : c == 1 ? rp_shadowMomentRect1 : c == 2 ? rp_shadowMomentRect2 : rp_shadowMomentRect3;\n" \
	"}\n" \
	"void ShadowCascadeRows( int c, out vec4 r0, out vec4 r1, out vec4 r2, out vec4 r3, out vec4 rect ) {\n" \
	"	if ( c <= 0 ) {\n" \
	"		r0 = rp_shadowProj0; r1 = rp_shadowProj1; r2 = rp_shadowProj2; r3 = rp_shadowProj3; rect = rp_shadowRect0;\n" \
	"	} else if ( c == 1 ) {\n" \
	"		r0 = rp_shadowProj4; r1 = rp_shadowProj5; r2 = rp_shadowProj6; r3 = rp_shadowProj7; rect = rp_shadowRect1;\n" \
	"	} else if ( c == 2 ) {\n" \
	"		r0 = rp_shadowProj8; r1 = rp_shadowProj9; r2 = rp_shadowProj10; r3 = rp_shadowProj11; rect = rp_shadowRect2;\n" \
	"	} else {\n" \
	"		r0 = rp_shadowProj12; r1 = rp_shadowProj13; r2 = rp_shadowProj14; r3 = rp_shadowProj15; rect = rp_shadowRect3;\n" \
	"	}\n" \
	"}\n" \
	"// the receiver pushed along its normal into cascade c: its map coordinate, w the light depth\n" \
	"vec4 ShadowCascadeSc( int c, vec3 n, float sinT ) {\n" \
	"	vec4 r0, r1, r2, r3, rect;\n" \
	"	ShadowCascadeRows( c, r0, r1, r2, r3, rect );\n" \
	"	float normalOffset = rp_shadowNormalOffset[c];\n" \
	"	vec4 p = v_shadowPosition;\n" \
	"	float offset = normalOffset < 0.0 ? -normalOffset * max( dot( p, r3 ), 0.0 ) : normalOffset;\n" \
	"	p = vec4( p.xyz + n * ( offset * sinT ), 1.0 );\n" \
	"	return vec4( dot( p, r0 ), dot( p, r1 ), dot( p, r2 ), dot( p, r3 ) );\n" \
	"}\n" \
	"// shadow_interaction.fs' ShadowBiases: the receiver's bias, and its footprint's per tap distance\n" \
	"float ShadowReceiverBias( int c, vec4 r2, float sinT, float slope, float radius, out float footprintBias ) {\n" \
	"	footprintBias = 0.0;\n" \
	"	if ( SHADOW_DEBUG_OFF( 8.0 ) ) {\n" \
	"		return 0.0;\n" \
	"	}\n" \
	"	bool planeOff = SHADOW_DEBUG_OFF( 11.0 );\n" \
	"	float scalarBias = ( rp_shadowScalarBias.x + ( planeOff ? 0.0 : rp_shadowScalarBias.y ) * sinT ) * rp_shadowBiasScale[c];\n" \
	"	float texelBias = rp_shadowBias[c] * ( 1.0 + slope );\n" \
	"	float planeBias = rp_shadowFilter2.z > 0.5 && !planeOff\n" \
	"		? ( abs( dot( g_shadowDx, r2 ) ) + abs( dot( g_shadowDy, r2 ) ) ) * max( radius, 1.0 ) : 0.0;\n" \
	"	footprintBias = max( rp_shadowStep[c], 0.0 ) * slope;\n" \
	"	return max( max( scalarBias, 0.0 ), max( texelBias, planeBias ) );\n" \
	"}\n" \
	"// the receiver in cascade c: its map coordinate (w the light depth), its place in the tile, how far inside the guard\n" \
	"// band (< 0 outside); false where the map says nothing (lit)\n" \
	"bool ShadowCascadeCoord( int c, vec3 n, float sinT, out vec4 sc, out vec2 local, out float margin ) {\n" \
	"	vec4 r0, r1, r2, r3, rect;\n" \
	"	ShadowCascadeRows( c, r0, r1, r2, r3, rect );\n" \
	"	sc = ShadowCascadeSc( c, n, sinT );\n" \
	"	local = vec2( 0.0 );\n" \
	"	margin = -1.0;\n" \
	"	if ( !( sc.w > 0.00001 ) || sc.z <= 0.0 || sc.z >= 1.0 ) {\n" \
	"		return false;\n" \
	"	}\n" \
	"	local = sc.xy / sc.w * 0.5 + 0.5;\n" \
	"	vec2 guard = vec2( max( 0.5, ShadowEffectiveRadius() + 0.75 ) * rp_shadowParms.y ) / max( abs( rect.zw - rect.xy ), vec2( 1.0e-6 ) );\n" \
	"	vec2 edge = min( local, vec2( 1.0 ) - local ) - guard;\n" \
	"	margin = min( edge.x, edge.y );\n" \
	"	return all( greaterThan( local, vec2( 0.0 ) ) ) && all( lessThan( local, vec2( 1.0 ) ) );\n" \
	"}\n" \
	"// shadow_interaction.fs' SampleShadowCascade: the biases, the kernel turned by the tile's texel, PCSS, the PCF; times\n" \
	"// the translucent casters' colour (SampleTranslucentShadowCascade)\n" \
	"vec3 ShadowCascadeFilter( int c, vec4 sc, vec2 local, float sinT, float slope ) {\n" \
	"	vec4 r0, r1, r2, r3, rect;\n" \
	"	ShadowCascadeRows( c, r0, r1, r2, r3, rect );\n" \
	"	float texel = rp_shadowParms.y;\n" \
	"	float radius = ShadowEffectiveRadius();\n" \
	"	float guard = max( 0.5, radius + 0.75 ) * texel;\n" \
	"	vec4 box = vec4( rect.xy + guard, rect.zw - guard );\n" \
	"	box.xy = min( box.xy, box.zw );\n" \
	"	vec2 uv = clamp( mix( rect.xy, rect.zw, local ), box.xy, box.zw );\n" \
	"	float footprintBias;\n" \
	"	float depth = sc.z - ShadowReceiverBias( c, r2, sinT, slope, radius, footprintBias );\n" \
	"#if defined( SHADOW_VOGEL )\n" \
	"	float vogelRadius = SHADOW_DEBUG_OFF( 9.0 ) ? 0.0 : rp_shadowFilter.z;\n" \
	"	float lit = ShadowVogelPCF( u_tex8, uv, depth, box, texel, vogelRadius, rp_shadowFilter.y, rp_shadowScalarBias.z, footprintBias * vogelRadius );\n" \
	"#else\n" \
	"	// turned by the tile's texel, not the atlas's: a cached tile placed elsewhere keeps its grain\n" \
	"	vec2 tileTexels = floor( abs( rect.zw - rect.xy ) / texel + 0.5 );\n" \
	"	vec2 guardTexels = vec2( guard / texel );\n" \
	"	vec2 tileTexel = clamp( local * tileTexels, guardTexels, max( tileTexels - guardTexels, guardTexels ) );\n" \
	"	mat2 rot = ShadowKernelRotation( rp_shadowFilter.x, vec3( floor( tileTexel ), floor( sc.z * 1024.0 ) ) );\n" \
	"	float filterRadius = SHADOW_DEBUG_OFF( 9.0 ) ? 0.0 : rp_shadowFilter.z;\n" \
	"	if ( rp_shadowFilter.x > 1.5 && rp_shadowParms.z > 0.5 && !SHADOW_DEBUG_OFF( 9.0 ) ) {\n" \
	"		filterRadius = ShadowPenumbraRadius( uv, depth, footprintBias, sc.w, rp_shadowSun[c], box, texel, rot );\n" \
	"	}\n" \
	"	float lit = ShadowPCF( u_tex8, uv, depth, box, texel, filterRadius, rp_shadowFilter.y, rot, footprintBias * filterRadius );\n" \
	"#endif\n" \
	"	vec4 momentRect = ShadowMomentRect( c );\n" \
	"	return lit * TranslucentTransmittance( mix( momentRect.xy, momentRect.zw, local ), momentRect, sc.z );\n" \
	"}\n" \
	"vec3 ShadowCascadeLit( int c, vec3 n, float sinT, float slope ) {\n" \
	"	vec4 sc;\n" \
	"	vec2 local;\n" \
	"	float margin;\n" \
	"	if ( !ShadowCascadeCoord( c, n, sinT, sc, local, margin ) ) {\n" \
	"		return vec3( 1.0 );\n" \
	"	}\n" \
	"	return ShadowCascadeFilter( c, sc, local, sinT, slope );\n" \
	"}\n" \
	"#if defined( SHADOW_DEBUG )\n" \
	"vec3 CascadeDebugColor( int c ) {\n" \
	"	return c <= 0 ? vec3( 1.0, 0.2, 0.2 ) : c == 1 ? vec3( 0.2, 1.0, 0.2 ) : c == 2 ? vec3( 0.2, 0.5, 1.0 ) : vec3( 1.0, 0.85, 0.2 );\n" \
	"}\n" \
	"// shadow_interaction.fs' ShadowDebugOutput for the cascade the receiver reads: 1 atlas uv and depth, 2 the cascade\n" \
	"// (blending into the next), 3 its uv, 4 its depth, 5 its w, 6 the invalid mask, 7 the bias, 12 the compare's delta\n" \
	"void ShadowDebugProjected( int c, int count, vec3 n, float sinT, float slope ) {\n" \
	"	if ( ShadowDebugIs( 13.0 ) || ShadowDebugIs( 14.0 ) ) {\n" \
	"		g_shadowDebugColor = vec4( ShadowReasonColor(), 1.0 );\n" \
	"		return;\n" \
	"	}\n" \
	"	if ( !( rp_shadowDebug.x > 0.5 && rp_shadowDebug.x < 7.5 ) && !ShadowDebugIs( 12.0 ) ) {\n" \
	"		return;\n" \
	"	}\n" \
	"	vec4 r0, r1, r2, r3, rect;\n" \
	"	ShadowCascadeRows( c, r0, r1, r2, r3, rect );\n" \
	"	vec4 sc = ShadowCascadeSc( c, n, sinT );\n" \
	"	bool wValid = sc.w == sc.w && sc.w >= 1.0e-5 && sc.w <= 1.0e8;\n" \
	"	vec2 local = wValid ? sc.xy / sc.w * 0.5 + 0.5 : vec2( 0.0 );\n" \
	"	bool inside = wValid && all( greaterThan( local, vec2( 0.0 ) ) ) && all( lessThan( local, vec2( 1.0 ) ) ) && sc.z > 0.0 && sc.z < 1.0;\n" \
	"	vec2 atlasUv = mix( rect.xy, rect.zw, clamp( local, 0.0, 1.0 ) );\n" \
	"	vec3 magenta = vec3( 1.0, 0.0, 1.0 );\n" \
	"	vec3 color = vec3( 0.0 );\n" \
	"	if ( ShadowDebugIs( 1.0 ) ) {\n" \
	"		color = wValid ? vec3( atlasUv, textureLod( u_tex15, atlasUv, 0.0 ).r ) : magenta;\n" \
	"	} else if ( ShadowDebugIs( 2.0 ) ) {\n" \
	"		color = CascadeDebugColor( c );\n" \
	"		if ( c < count - 1 && rp_shadowFilter2.y > 0.0 ) {\n" \
	"			float previous = c == 0 ? 0.0 : rp_shadowSplits[c - 1];\n" \
	"			float current = rp_shadowSplits[c];\n" \
	"			float width = max( 1.0, ( current - previous ) * rp_shadowFilter2.y );\n" \
	"			color = mix( color, CascadeDebugColor( c + 1 ), clamp( ( v_viewDepth - ( current - width ) ) / width, 0.0, 1.0 ) );\n" \
	"		}\n" \
	"	} else if ( ShadowDebugIs( 3.0 ) ) {\n" \
	"		color = wValid ? vec3( local, 1.0 - local.x ) : magenta;\n" \
	"	} else if ( ShadowDebugIs( 4.0 ) ) {\n" \
	"		color = wValid ? vec3( sc.z ) : magenta;\n" \
	"	} else if ( ShadowDebugIs( 5.0 ) ) {\n" \
	"		float absW = abs( sc.w );\n" \
	"		float danger = 1.0 - clamp( absW / 0.25, 0.0, 1.0 );\n" \
	"		vec3 signColor = sc.w < 0.0 ? vec3( 1.0, 0.2, 0.2 ) : vec3( 0.2, 0.6, 1.0 );\n" \
	"		color = sc.w != sc.w ? magenta : mix( signColor, vec3( 1.0, 1.0, 0.0 ), danger ) * ( 0.3 + 0.7 * clamp( absW / 4.0, 0.0, 1.0 ) );\n" \
	"	} else if ( ShadowDebugIs( 6.0 ) ) {\n" \
	"		color = !wValid ? vec3( 1.0, 0.0, 0.0 ) : !inside ? vec3( 1.0, 1.0, 0.0 ) : vec3( 0.0 );\n" \
	"	} else {\n" \
	"		float footprintBias;\n" \
	"		float bias = ShadowReceiverBias( c, r2, sinT, slope, ShadowEffectiveRadius(), footprintBias );\n" \
	"		if ( ShadowDebugIs( 7.0 ) ) {\n" \
	"			float heat = clamp( bias * 400.0, 0.0, 1.0 );\n" \
	"			color = wValid ? vec3( heat, 1.0 - abs( heat - 0.5 ) * 2.0, 1.0 - heat ) : magenta;\n" \
	"		} else if ( !wValid ) {\n" \
	"			color = magenta;\n" \
	"		} else if ( !inside ) {\n" \
	"			color = vec3( 1.0, 1.0, 0.0 );\n" \
	"		} else {\n" \
	"			float delta = ( sc.z - bias ) - textureLod( u_tex15, atlasUv, 0.0 ).r;\n" \
	"			color = mix( vec3( 0.0, 1.0, 0.22 ), delta > 0.0 ? vec3( 1.0, 0.16, 0.08 ) : vec3( 0.1, 0.35, 1.0 ),\n" \
	"				clamp( abs( delta ) * 64.0, 0.0, 1.0 ) );\n" \
	"		}\n" \
	"	}\n" \
	"	g_shadowDebugColor = vec4( color, 1.0 );\n" \
	"}\n" \
	"#endif\n" \
	"// shadow_interaction.fs' SampleShadow: the cascade by the view depth, the band where it blends into the next, the\n" \
	"// fitted cascades fading into the whole light map past their reach; the colour of the light that reaches the receiver\n" \
	"vec3 ShadowVisibility() {\n" \
	"	// (the receiver plane's gradients: ShadowPrepare)\n" \
	"	vec3 n = normalize( v_shadowNormal );\n" \
	"	vec3 l = normalize( rp_localLightOrigin.xyz - v_shadowPosition.xyz );\n" \
	"	float cosT = clamp( dot( n, l ), 0.2, 1.0 );\n" \
	"	float sinT = sqrt( 1.0 - cosT * cosT );\n" \
	"	float slope = min( sinT / cosT, 4.0 );\n" \
	"	int count = int( rp_shadowParms.x + 0.5 );\n" \
	"	int c = 0;\n" \
	"	if ( count > 1 && v_viewDepth >= rp_shadowSplits.x ) {\n" \
	"		c = 1;\n" \
	"		if ( count > 2 && v_viewDepth >= rp_shadowSplits.y ) {\n" \
	"			c = 2;\n" \
	"			if ( count > 3 && v_viewDepth >= rp_shadowSplits.z ) {\n" \
	"				c = 3;\n" \
	"			}\n" \
	"		}\n" \
	"	}\n" \
	"#if defined( SHADOW_DEBUG )\n" \
	"	ShadowDebugProjected( c, count, n, sinT, slope );\n" \
	"#endif\n" \
	"	int whole = int( rp_shadowFilter2.w + 0.5 ) - 1;\n" \
	"	if ( whole > 0 && c >= whole ) {\n" \
	"		vec4 sc;\n" \
	"		vec2 local;\n" \
	"		float margin;\n" \
	"		bool fitted = ShadowCascadeCoord( whole - 1, n, sinT, sc, local, margin );\n" \
	"		float held = fitted ? clamp( margin / 0.05, 0.0, 1.0 ) : 0.0;\n" \
	"		if ( held >= 1.0 ) {\n" \
	"			return ShadowCascadeFilter( whole - 1, sc, local, sinT, slope );\n" \
	"		}\n" \
	"		vec3 wholeLit = ShadowCascadeLit( whole, n, sinT, slope );\n" \
	"		if ( held <= 0.0 ) {\n" \
	"			return wholeLit;\n" \
	"		}\n" \
	"		return mix( wholeLit, ShadowCascadeFilter( whole - 1, sc, local, sinT, slope ), held );\n" \
	"	}\n" \
	"	vec3 lit = ShadowCascadeLit( c, n, sinT, slope );\n" \
	"	if ( c > count - 2 || rp_shadowFilter2.y <= 0.0 || c + 1 == whole ) {\n" \
	"		return lit;\n" \
	"	}\n" \
	"	float previous = c == 0 ? 0.0 : rp_shadowSplits[c - 1];\n" \
	"	float current = rp_shadowSplits[c];\n" \
	"	float width = max( 1.0, ( current - previous ) * rp_shadowFilter2.y );\n" \
	"	float t = clamp( ( v_viewDepth - ( current - width ) ) / width, 0.0, 1.0 );\n" \
	"	if ( t <= 0.02 ) {\n" \
	"		return lit;	// entering the band: the next cascade's share is invisible, its kernel is skipped\n" \
	"	}\n" \
	"	return mix( lit, ShadowCascadeLit( c + 1, n, sinT, slope ), t );\n" \
	"}\n" \
	"#elif defined( PROGRAM_B )\n" \
	"uniform vec4 rp_modelX;\n" \
	"uniform vec4 rp_modelY;\n" \
	"uniform vec4 rp_modelZ;\n" \
	"#if !defined( LIGHT_INSTANCES )\n" \
	"uniform vec4 rp_shadowPoint;		// x one over the far distance, y the texel depth bias, z the normal offset per distance, w the normal bias\n" \
	"uniform vec4 rp_shadowFace0;\n" \
	"uniform vec4 rp_shadowFace1;\n" \
	"uniform vec4 rp_shadowFace2;\n" \
	"uniform vec4 rp_shadowFace3;\n" \
	"uniform vec4 rp_shadowFace4;\n" \
	"uniform vec4 rp_shadowFace5;\n" \
	"#endif\n" \
	"vec3 g_shadowPlaneNormal;\n" \
	"// the receiver's own plane, the triangle's (not the smooth normal's), from the ray's gradients before any branch:\n" \
	"// SHADOW_APPLY skips the lookups of a receiver the light leaves dark\n" \
	"void ShadowPrepare() {\n" \
	"	vec3 lv = v_shadowPosition.xyz - rp_localLightOrigin.xyz;\n" \
	"	vec3 v = vec3( dot( rp_modelX.xyz, lv ), dot( rp_modelY.xyz, lv ), dot( rp_modelZ.xyz, lv ) );\n" \
	"	g_shadowPlaneNormal = cross( dFdx( v ), dFdy( v ) );\n" \
	"}\n" \
	"vec3 ShadowVisibility() {\n" \
	"	vec3 n = normalize( v_shadowNormal );\n" \
	"	vec3 toLight = rp_localLightOrigin.xyz - v_shadowPosition.xyz;\n" \
	"	vec3 lv = -toLight;\n" \
	"	vec3 v = vec3( dot( rp_modelX.xyz, lv ), dot( rp_modelY.xyz, lv ), dot( rp_modelZ.xyz, lv ) );\n" \
	"	vec3 planeNormal = g_shadowPlaneNormal;\n" \
	"	planeNormal *= inversesqrt( max( dot( planeNormal, planeNormal ), 1.0e-20 ) );\n" \
	"	vec4 plane = vec4( planeNormal, dot( planeNormal, v ) * rp_shadowPoint.x );\n" \
	"	if ( SHADOW_DEBUG_OFF( 8.0 ) || SHADOW_DEBUG_OFF( 11.0 ) ) {\n" \
	"		plane = vec4( 0.0 );\n" \
	"	}\n" \
	"	float cosT = clamp( dot( n, normalize( toLight ) ), 0.2, 1.0 );\n" \
	"	float sinT = sqrt( 1.0 - cosT * cosT );\n" \
	"	float slope = min( sinT / cosT, 4.0 );\n" \
	"	vec3 wn = vec3( dot( rp_modelX.xyz, n ), dot( rp_modelY.xyz, n ), dot( rp_modelZ.xyz, n ) );\n" \
	"	v += wn * ( rp_shadowPoint.z * length( v ) * sinT );\n" \
	"	float depth = length( v ) * rp_shadowPoint.x;\n" \
	"	if ( depth >= 1.0 ) {\n" \
	"		return vec3( 1.0 );\n" \
	"	}\n" \
	"	vec4 faces[6] = vec4[6]( rp_shadowFace0, rp_shadowFace1, rp_shadowFace2, rp_shadowFace3, rp_shadowFace4, rp_shadowFace5 );\n" \
	"	float normalBias = SHADOW_DEBUG_OFF( 11.0 ) ? 0.0 : rp_shadowPoint.w;\n" \
	"	float bias = SHADOW_DEBUG_OFF( 8.0 ) ? 0.0 : max( rp_shadowParms.w + normalBias * sinT, rp_shadowPoint.y * ( 1.0 + slope ) );\n" \
	"	vec4 kernel = SHADOW_DEBUG_OFF( 9.0 ) ? vec4( rp_shadowFilter.x, 1.0, 0.0, rp_shadowFilter.w ) : rp_shadowFilter;\n" \
	"#if defined( SHADOW_DEBUG )\n" \
	"	// shadow_point_interaction.fs' debug views: 4 the depth, 12 the compare's delta, 13 and 14 the reason\n" \
	"	if ( ShadowDebugIs( 13.0 ) || ShadowDebugIs( 14.0 ) ) {\n" \
	"		g_shadowDebugColor = vec4( ShadowReasonColor(), 1.0 );\n" \
	"	} else if ( ShadowDebugIs( 4.0 ) ) {\n" \
	"		g_shadowDebugColor = vec4( vec3( depth ), 1.0 );\n" \
	"	} else if ( ShadowDebugIs( 12.0 ) ) {\n" \
	"		vec4 faceRect;\n" \
	"		float delta = ( depth - bias ) - textureLod( u_tex15, PointFaceUv( v, faces, faceRect ), 0.0 ).r;\n" \
	"		g_shadowDebugColor = vec4( mix( vec3( 0.0, 1.0, 0.22 ), delta > 0.0 ? vec3( 1.0, 0.16, 0.08 ) : vec3( 0.1, 0.35, 1.0 ),\n" \
	"			clamp( abs( delta ) * 64.0, 0.0, 1.0 ) ), 1.0 );\n" \
	"	}\n" \
	"#endif\n" \
	"	float lit = PointShadowFilter( u_tex8, faces, rp_shadowParms.y, v, depth, bias, plane, kernel, rp_shadowParms.z );\n" \
	"	if ( rp_shadowMoment.x < 0.5 ) {\n" \
	"		return vec3( lit );\n" \
	"	}\n" \
	"	vec4 momentFaces[6] = vec4[6]( rp_shadowMomentRect0, rp_shadowMomentRect1, rp_shadowMomentRect2, rp_shadowMomentRect3,\n" \
	"		rp_shadowMomentRect4, rp_shadowMomentRect5 );\n" \
	"	vec4 momentRect;\n" \
	"	vec2 momentUv = PointFaceUv( v, momentFaces, momentRect );\n" \
	"	return lit * TranslucentTransmittance( momentUv, momentRect, depth );\n" \
	"}\n" \
	"#else\n" \
	"void ShadowPrepare() {\n" \
	"}\n" \
	"vec3 ShadowVisibility() {\n" \
	"#if defined( SHADOW_DEBUG )\n" \
	"	if ( ShadowDebugIs( 13.0 ) || ShadowDebugIs( 14.0 ) ) {\n" \
	"		g_shadowDebugColor = vec4( ShadowReasonColor(), 1.0 );\n" \
	"	}\n" \
	"#endif\n" \
	"	return vec3( 1.0 );\n" \
	"}\n" \
	"#endif\n" \
	"// the light that reaches the receiver, r_shadowMapDistanceFade's share of its shadow taken off\n" \
	"// (functions, not macros: Qualcomm's own GLES driver leaves the brackets of a macro without arguments behind when\n" \
	"// another macro calls it, 'ShadowVisibility()()', and no light compiled)\n" \
	"vec3 SHADOW_LIGHT() {\n" \
	"#if defined( PROGRAM_A )\n" \
	"	return mix( ShadowVisibility(), vec3( 1.0 ), rp_shadowScalarBias.w );\n" \
	"#elif defined( PROGRAM_B )\n" \
	"	return mix( ShadowVisibility(), vec3( 1.0 ), rp_shadowParms.x );\n" \
	"#else\n" \
	"	return ShadowVisibility();\n" \
	"#endif\n" \
	"}\n" \
	"// the receiver's light times the light that reaches it: a receiver the light leaves dark (facing away, past the\n" \
	"// falloff or the projection) is black whatever the map says, its lookups are skipped. The debug views look at every one.\n" \
	"void SHADOW_APPLY( inout vec3 c ) {\n" \
	"	ShadowPrepare();\n" \
	"#if ( defined( PROGRAM_A ) || defined( PROGRAM_B ) ) && !defined( SHADOW_DEBUG ) && !defined( SHADOW_EVERY )\n" \
	"	if ( any( notEqual( c, vec3( 0.0 ) ) ) ) {\n" \
	"		c *= SHADOW_LIGHT();\n" \
	"	}\n" \
	"#else\n" \
	"	c *= SHADOW_LIGHT();\n" \
	"#endif\n" \
	"}\n"

// a normal map texel in the RXGB layout every program reads (X in alpha and red, Y in green, Z in blue): an
// ASTC X+Y map (FMT_ASTC_NORMAL, NORMAL_RG: its swizzle gives X, Y and X) stores no Z, rebuilt here as sqrt( 1 - x^2 - y^2 )
#define GLES3_GLSL_BUMP \
	"mediump vec4 BumpTexel( mediump vec4 t ) {\n" \
	"#if defined( NORMAL_RG )\n" \
	"	mediump vec2 xy = t.rg * 2.0 - 1.0;\n" \
	"	t.b = sqrt( max( 1.0 - dot( xy, xy ), 0.0 ) ) * 0.5 + 0.5;\n" \
	"	t.a = t.r;\n" \
	"#endif\n" \
	"	return t;\n" \
	"}\n"

// a material map of a lit program (bump, diffuse, specular and the maps PREY's interaction programs add), read with
// RP_TEXTURE_LOD_BIAS as the texture()'s bias: OpenGL ES has no GL_TEXTURE_LOD_BIAS (the app's Doom 3 BFG port's
// uTextureLodBias, 4e48a70d). Light images, lookup tables and everything unlit read as before.
#define GLES3_GLSL_MATERIAL_TEXTURE \
	"uniform mediump vec4 rp_textureLodBias;\n" \
	"vec4 MaterialTexture( sampler2D s, vec2 uv ) {\n" \
	"	return texture( s, uv, rp_textureLodBias.x );\n" \
	"}\n"

#endif /* !__GLES3_SHADOW_GLSL_H__ */
