#ifndef __SYS_SSE2NEON_H__
#define __SYS_SSE2NEON_H__

/*
===============================================================================

	The SSE paths on ARM

	In the com.mobilerpgpack.phone build (OPR06_APP_LAUNCHER) arm64-v8a and
	armeabi-v7a (NEON) compile the engine's SSE / SSE2 intrinsics through
	sse2neon (the app's third_party/sse2neon), as its Doom 3 BFG port does:
	idSIMD_SSE2, the particle math, the interaction cull bits and the PNG
	filters run their SSE code as NEON there instead of their scalar fallbacks.
	ID_SSE2NEON is defined then, and the SSE intrinsics are declared.

	Free of engine types: the headers that include it are too.

	Results as on x86 where the code counts on them:
	- min and max (SSE2NEON_PRECISE_MINMAX): MINPS / MAXPS return the second
	  operand when either is not a number, which the bounds code relies on (a
	  position that is not a number leaves the bounds alone); NEON's vmin and
	  vmax propagate it.
	- ARMv7 NEON has no division and no square root: sse2neon's default is one
	  Newton step of the estimate, about 3 digits, which the joint and plane
	  code would feel. SSE2NEON_PRECISE_DIV and SSE2NEON_PRECISE_SQRT take the
	  steps to full float precision. AArch64 has the instructions.

===============================================================================
*/

// OPR06_SSE2NEON: the same on an ARM Linux build of the engine (the ARMv7 sanitizer runs under qemu run the
// phone's SIMD code); the sse2neon directory then goes on the include path by hand
#if ( defined( OPR06_APP_LAUNCHER ) || defined( OPR06_SSE2NEON ) ) && \
	( defined( __aarch64__ ) || defined( __ARM_NEON ) || defined( __ARM_NEON__ ) )

#define ID_SSE2NEON 1

#ifndef SSE2NEON_PRECISE_MINMAX
#define SSE2NEON_PRECISE_MINMAX 1
#endif

#if !defined( __aarch64__ )
#ifndef SSE2NEON_PRECISE_DIV
#define SSE2NEON_PRECISE_DIV 1
#endif
#ifndef SSE2NEON_PRECISE_SQRT
#define SSE2NEON_PRECISE_SQRT 1
#endif
#endif

#include "sse2neon.h"

#endif

#endif /* !__SYS_SSE2NEON_H__ */
