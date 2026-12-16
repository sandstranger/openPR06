// Copyright (C) 2026 DarkMatter Productions
//
// Regression test for idFrustum::ConstrainToBounds / ConstrainToBox /
// ConstrainToSphere / ConstrainToFrustum with valid, cleared, behind-near,
// non-finite (NaN / +-Inf), and overflow-prone inputs.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>

static int failures = 0;
static int assertionFailures = 0;

static void RecordAssertFailure( const char *file, int line, const char *expr ) {
	std::fprintf( stderr, "FrustumConstrainTest: unexpected assertion failure at %s:%d: %s\n", file, line, expr );
	++assertionFailures;
	++failures;
}

#ifdef assert
#undef assert
#endif
#define assert( x ) do { if ( !( x ) ) { RecordAssertFailure( __FILE__, __LINE__, #x ); } } while ( 0 )

#ifndef ID_INLINE
#define ID_INLINE inline
#endif

#ifndef ALIGN16
#define ALIGN16( x ) alignas( 16 ) x
#endif

#ifndef RESTRICT
#define RESTRICT
#endif

#ifndef NULL
#define NULL nullptr
#endif

using byte = unsigned char;
using dword = std::uint32_t;
using cpuid_t = int;
static constexpr cpuid_t CPUID_NONE = 0;

enum memTag_t {
	MA_MATH = 0,
};

static inline void *Mem_Alloc16( int size, byte = 0 ) {
	return ::operator new( static_cast<std::size_t>( size ), std::align_val_t( 16 ) );
}

static inline void Mem_Free16( void *ptr ) {
	::operator delete( ptr, std::align_val_t( 16 ) );
}

template<class T>
static inline void idSwap( T &a, T &b ) {
	T c = a;
	a = b;
	b = c;
}

class idStr {
public:
	static const char *FloatArrayToString( const float *, int, int ) { return ""; }
};

class idVec4;
class idVec5;
class idVec6;
class idVecX;
class idMatX;
class idDrawVert;
class idJointQuat;
class idJointMat;
struct dominantTri_s;
struct silTraceVertT;
class idWinding;

#include "src/idlib/math/Math.h"

const float idMath::PI = 3.14159265358979323846f;
const float idMath::TWO_PI = 2.0f * PI;
const float idMath::HALF_PI = 0.5f * PI;
const float idMath::ONEFOURTH_PI = 0.25f * PI;
const float idMath::E = 2.71828182845904523536f;
const float idMath::SQRT_TWO = 1.41421356237309504880f;
const float idMath::SQRT_THREE = 1.73205080756887729352f;
const float idMath::THREEFOURTHS_PI = 0.75f * PI;
const float idMath::SQRT_1OVER2 = 0.70710678118654752440f;
const float idMath::SQRT_1OVER3 = 0.57735026918962576450f;
const float idMath::M_DEG2RAD = PI / 180.0f;
const float idMath::M_RAD2DEG = 180.0f / PI;
const float idMath::M_SEC2MS = 1000.0f;
const float idMath::M_MS2SEC = 0.001f;
const float idMath::INFINITY = 1e30f;
const float idMath::FLOAT_EPSILON = 1.192092896e-07f;
const int idMath::INT_MIN = ( -2147483647 - 1 );
const int idMath::INT_MAX = 2147483647;
bool idMath::initialized = true;

#include "src/idlib/math/Simd.h"
#include "src/idlib/math/Random.h"
#include "src/idlib/math/Vector.h"
#include "src/idlib/math/Matrix.h"
#include "src/idlib/math/Rotation.h"
#include "src/idlib/math/Plane.h"
#include "src/idlib/bv/Sphere.h"
#include "src/idlib/bv/Bounds.h"
#include "src/idlib/bv/Box.h"
#include "src/idlib/bv/Frustum.h"

idSIMDProcessor *SIMDProcessor = nullptr;
idVec3 vec3_zero( 0.0f, 0.0f, 0.0f );
idMat3 mat3_identity( idVec3( 1.0f, 0.0f, 0.0f ), idVec3( 0.0f, 1.0f, 0.0f ), idVec3( 0.0f, 0.0f, 1.0f ) );

#include "FrustumUnderTest.inc"

static void Check( bool condition, const char *label ) {
	if ( !condition ) {
		std::fprintf( stderr, "FrustumConstrainTest: %s\n", label );
		++failures;
	}
}

static bool ApproxEqual( float a, float b, float eps = 1e-3f ) {
	return std::isfinite( a ) && std::isfinite( b ) && std::fabs( a - b ) <= eps;
}

static idFrustum MakeDefaultFrustum( float dNear = 3.0f, float dFar = 131072.0f, float fovScale = 1.0f ) {
	idFrustum f;
	f.SetOrigin( vec3_zero );
	f.SetAxis( mat3_identity );
	f.SetSize( dNear, dFar, dFar * fovScale, dFar * fovScale );
	return f;
}

static bool IsFrustumFiniteAndValid( const idFrustum &f ) {
	return f.IsValid()
		&& std::isfinite( f.GetNearDistance() )
		&& std::isfinite( f.GetFarDistance() )
		&& std::isfinite( f.GetLeft() )
		&& std::isfinite( f.GetUp() )
		&& f.GetFarDistance() > f.GetNearDistance();
}

int main() {
	const float kNaN = std::numeric_limits<float>::quiet_NaN();
	const float kInf = std::numeric_limits<float>::infinity();

	// 1. Valid bounds ahead of near plane
	{
		idFrustum f = MakeDefaultFrustum();
		idBounds b( idVec3( 10.0f, -20.0f, -20.0f ), idVec3( 512.0f, 20.0f, 20.0f ) );
		const bool ok = f.ConstrainToBounds( b );
		Check( ok, "valid bounds ahead should return true" );
		Check( IsFrustumFiniteAndValid( f ), "valid bounds ahead should leave frustum valid" );
		Check( ApproxEqual( f.GetFarDistance(), 512.0f ), "valid bounds ahead should set dFar to 512" );
		Check( ApproxEqual( f.GetLeft(), 512.0f ), "valid bounds ahead should scale dLeft proportionally" );
	}

	// 2. Valid bounds completely behind near plane
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 131072.0f );
		idBounds b( idVec3( -100.0f, -10.0f, -10.0f ), idVec3( -10.0f, 10.0f, 10.0f ) );
		const bool ok = f.ConstrainToBounds( b );
		Check( !ok, "bounds behind near plane should return false" );
		Check( IsFrustumFiniteAndValid( f ), "bounds behind near plane should leave frustum valid" );
		Check( ApproxEqual( f.GetFarDistance(), 4.0f ), "bounds behind near plane should clamp dFar to dNear + 1" );
	}

	// 3. Cleared bounds must not expand dFar to 1e30 or mutate the frustum
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 1024.0f );
		idBounds b;
		b.Clear();
		const bool ok = f.ConstrainToBounds( b );
		Check( !ok, "cleared bounds should return false" );
		Check( ApproxEqual( f.GetFarDistance(), 1024.0f ), "cleared bounds must preserve dFar" );
	}

	// 4. Partially inverted bounds (where IsCleared() on axis 0 alone returns false)
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 1024.0f );
		idBounds b( idVec3( 0.0f, 50.0f, 0.0f ), idVec3( 100.0f, -50.0f, 100.0f ) );
		const bool ok = f.ConstrainToBounds( b );
		Check( !ok, "partially inverted bounds should return false" );
		Check( ApproxEqual( f.GetFarDistance(), 1024.0f ), "partially inverted bounds must preserve dFar" );
	}

	// 5. NaN bounds must never assert or corrupt the frustum
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 1024.0f );
		idBounds b( idVec3( kNaN, 0.0f, 0.0f ), idVec3( 100.0f, 10.0f, 10.0f ) );
		const bool ok = f.ConstrainToBounds( b );
		Check( !ok, "NaN bounds should return false" );
		Check( IsFrustumFiniteAndValid( f ), "NaN bounds must preserve valid frustum" );
		Check( ApproxEqual( f.GetFarDistance(), 1024.0f ), "NaN bounds must preserve dFar" );
	}

	// 6. Exact R_ConstrainViewFrustum crash path: FromTransformedBounds with +-Inf origin/bounds
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 131072.0f );
		idBounds accumulated;
		accumulated.Clear();
		accumulated.AddBounds( idBounds( idVec3( 10.0f, -10.0f, -10.0f ), idVec3( 200.0f, 10.0f, 10.0f ) ) );

		idBounds worldBounds;
		worldBounds.FromTransformedBounds(
			idBounds( idVec3( -16.0f, -16.0f, -16.0f ), idVec3( 16.0f, 16.0f, 16.0f ) ),
			idVec3( kInf, 0.0f, 0.0f ),
			mat3_identity );
		accumulated.AddBounds( worldBounds );

		const bool ok = f.ConstrainToBounds( accumulated );
		Check( !ok, "infinite accumulated bounds should return false" );
		Check( IsFrustumFiniteAndValid( f ), "infinite accumulated bounds must not assert or corrupt frustum" );
		Check( ApproxEqual( f.GetFarDistance(), 131072.0f ), "infinite accumulated bounds must preserve dFar" );
	}

	// 7. Symmetric -Inf/+Inf bounds (which turned center into NaN in AxisProjection)
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 131072.0f );
		idBounds b( idVec3( -kInf, -kInf, -kInf ), idVec3( kInf, kInf, kInf ) );
		const bool ok = f.ConstrainToBounds( b );
		Check( !ok, "+-Inf bounds should return false" );
		Check( IsFrustumFiniteAndValid( f ), "+-Inf bounds must keep frustum valid" );
	}

	// 8. Finite coordinates whose sum or frustum scale overflows float to +Inf
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 131072.0f, 2.0f );
		idBounds sumOverflow( idVec3( 2.0e38f, 0.0f, 0.0f ), idVec3( 3.0e38f, 10.0f, 10.0f ) );
		Check( !f.ConstrainToBounds( sumOverflow ), "sum-overflow bounds should return false" );
		Check( IsFrustumFiniteAndValid( f ), "sum-overflow bounds must keep frustum valid" );

		idBounds scaleOverflow( idVec3( 0.0f, 0.0f, 0.0f ), idVec3( 3.0e38f, 10.0f, 10.0f ) );
		Check( !f.ConstrainToBounds( scaleOverflow ), "scale-overflow bounds should return false" );
		Check( IsFrustumFiniteAndValid( f ), "scale-overflow bounds must keep frustum finite" );
	}

	// 9. Non-finite frustum origin / axis
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 1024.0f );
		f.SetOrigin( idVec3( kNaN, 0.0f, 0.0f ) );
		idBounds valid( idVec3( 10.0f, -10.0f, -10.0f ), idVec3( 50.0f, 10.0f, 10.0f ) );
		Check( !f.ConstrainToBounds( valid ), "NaN frustum origin should return false without asserting" );
		Check( ApproxEqual( f.GetFarDistance(), 1024.0f ), "NaN frustum origin must preserve dFar" );
	}

	// 10. ConstrainToBox (valid, cleared, partially negative extent, NaN/Inf)
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 1024.0f );
		idBox validBox( idVec3( 100.0f, 0.0f, 0.0f ), idVec3( 25.0f, 10.0f, 10.0f ), mat3_identity );
		Check( f.ConstrainToBox( validBox ) && ApproxEqual( f.GetFarDistance(), 125.0f ), "valid box should set dFar to 125" );

		idBox clearedBox;
		clearedBox.Clear();
		Check( !f.ConstrainToBox( clearedBox ) && ApproxEqual( f.GetFarDistance(), 125.0f ), "cleared box must preserve dFar" );

		idBox negExtentBox( idVec3( 100.0f, 0.0f, 0.0f ), idVec3( 10.0f, -5.0f, 10.0f ), mat3_identity );
		Check( !f.ConstrainToBox( negExtentBox ) && ApproxEqual( f.GetFarDistance(), 125.0f ), "negative extent box must return false" );

		idBox infBox( idVec3( kInf, 0.0f, 0.0f ), idVec3( 10.0f, 10.0f, 10.0f ), mat3_identity );
		Check( !f.ConstrainToBox( infBox ) && IsFrustumFiniteAndValid( f ), "Inf box must not assert or corrupt frustum" );

		idBox nanBox( idVec3( kNaN, 0.0f, 0.0f ), idVec3( 10.0f, 10.0f, 10.0f ), mat3_identity );
		Check( !f.ConstrainToBox( nanBox ) && IsFrustumFiniteAndValid( f ), "NaN box must not assert or corrupt frustum" );
	}

	// 11. ConstrainToSphere (valid, behind, cleared, NaN/Inf)
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 1024.0f );
		Check( f.ConstrainToSphere( idSphere( idVec3( 200.0f, 0.0f, 0.0f ), 50.0f ) ) && ApproxEqual( f.GetFarDistance(), 250.0f ),
			"valid sphere should set dFar to 250" );

		idSphere clearedSphere;
		clearedSphere.Clear();
		Check( !f.ConstrainToSphere( clearedSphere ) && ApproxEqual( f.GetFarDistance(), 250.0f ), "cleared sphere must preserve dFar" );
		Check( !f.ConstrainToSphere( idSphere( idVec3( kNaN, 0.0f, 0.0f ), 10.0f ) ) && IsFrustumFiniteAndValid( f ), "NaN sphere must return false" );
		Check( !f.ConstrainToSphere( idSphere( idVec3( 10.0f, 0.0f, 0.0f ), kInf ) ) && IsFrustumFiniteAndValid( f ), "Inf radius sphere must return false" );

		Check( !f.ConstrainToSphere( idSphere( idVec3( -50.0f, 0.0f, 0.0f ), 5.0f ) ) && ApproxEqual( f.GetFarDistance(), 4.0f ),
			"behind-near sphere should clamp dFar to dNear + 1" );
	}

	// 12. ConstrainToFrustum (valid, invalid/default, NaN/Inf)
	{
		idFrustum f = MakeDefaultFrustum( 3.0f, 1024.0f );
		idFrustum target = MakeDefaultFrustum( 10.0f, 300.0f );
		Check( f.ConstrainToFrustum( target ) && ApproxEqual( f.GetFarDistance(), 300.0f ), "valid target frustum should set dFar to 300" );

		idFrustum invalidTarget;
		Check( !f.ConstrainToFrustum( invalidTarget ) && ApproxEqual( f.GetFarDistance(), 300.0f ), "invalid target frustum must preserve dFar" );

		idFrustum nanTarget = MakeDefaultFrustum( 10.0f, 300.0f );
		nanTarget.SetOrigin( idVec3( kNaN, 0.0f, 0.0f ) );
		Check( !f.ConstrainToFrustum( nanTarget ) && IsFrustumFiniteAndValid( f ), "NaN target frustum must return false" );
	}

	Check( assertionFailures == 0, "no idFrustum assertions should have fired" );

	if ( failures == 0 ) {
		std::puts( "idFrustum ConstrainTo* regression tests passed" );
	}
	return failures ? 1 : 0;
}
