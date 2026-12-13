// Copyright (C) 2026 DarkMatter Productions
//

#include "ImageTools.h"
#include "../renderer/Image.h"		// textureFormat_t for BitsForFormat
#if defined( OPR06_APP_LAUNCHER )
#include "AstcTextures.h"				// the launcher's ASTC footprint (FMT_ASTC)
#endif

/*
===============================================================================

	Library-owned state for the shared image utilities: static allocation
	(relocated from the renderer's tr_main.cpp) plus the renderer-pushed
	compression capabilities and allocation-counter hooks.

===============================================================================
*/

static imageToolsCompressionCaps_t it_compressionCaps;
static imageToolsAllocHooks_t it_allocHooks;

void ImageTools_SetCompressionCaps( const imageToolsCompressionCaps_t &caps ) {
	it_compressionCaps = caps;
}

const imageToolsCompressionCaps_t &ImageTools_GetCompressionCaps( void ) {
	return it_compressionCaps;
}

void ImageTools_SetStaticAllocHooks( const imageToolsAllocHooks_t &hooks ) {
	it_allocHooks = hooks;
}

/*
=================
R_StaticAlloc
=================
*/
void *R_StaticAlloc( size_t bytes ) {
	void	*buf;

	if ( it_allocHooks.onStaticAlloc != NULL ) {
		it_allocHooks.onStaticAlloc( bytes );
	}

	buf = Mem_Alloc( bytes );

	// don't exit on failure on zero length allocations since the old code didn't
	if ( !buf && ( bytes != 0 ) ) {
		common->FatalError( "R_StaticAlloc failed on %zu bytes", bytes );
	}
	return buf;
}

/*
=================
R_ClearedStaticAlloc
=================
*/
void *R_ClearedStaticAlloc( size_t bytes ) {
	void	*buf;

	buf = R_StaticAlloc( bytes );
	if ( buf != NULL ) {
		// Mem_Alloc rejects values above the legacy heap's signed 32-bit limit.
		SIMDProcessor->Memset( buf, 0, static_cast<int>( bytes ) );
	}
	return buf;
}

/*
=================
R_StaticFree
=================
*/
void R_StaticFree( void *data ) {
	if ( it_allocHooks.onStaticFree != NULL ) {
		it_allocHooks.onStaticFree();
	}
	Mem_Free( data );
}

/*
================
BitsForFormat

Relocated from the renderer in the Phase B closure: pure format math shared
by the binary-image codecs and the renderer modules.
================
*/
int BitsForFormat( textureFormat_t format ) {
	switch ( format ) {
		case FMT_NONE:		return 0;
		case FMT_RGBA8:		return 32;
		case FMT_SRGBA8:		return 32;
		case FMT_XRGB8:		return 32;
		case FMT_RGBA16F:	return 64;
		case FMT_RGB565:	return 16;
		case FMT_L8A8:		return 16;
		case FMT_ALPHA:		return 8;
		case FMT_LUM8:		return 8;
		case FMT_INT8:		return 8;
		case FMT_DXT1:		return 4;
		case FMT_DXT5:		return 8;
		case FMT_BC7:		return 8;
		case FMT_BC6H_UF16:	return 8;
		case FMT_BC6H_SF16:	return 8;
		case FMT_ASTC: {
			// 128 bits a block, rounded up to whole bits a texel: 8 for 4x4, 4 for 6x6, 2 for 8x8, 1 for 12x12
			int blockWidth, blockHeight;
			BlockFootprintForFormat( format, blockWidth, blockHeight );
			const int texels = blockWidth * blockHeight;
			return ( 128 + texels - 1 ) / texels;
		}
		case FMT_ASTC_4x4:	return 8;
		case FMT_ASTC_NORMAL:	return 8;
		case FMT_DEPTH:		return 32;
		case FMT_DEPTH_STENCIL:	return 32;
		case FMT_X16:		return 16;
		case FMT_Y16_X16:	return 32;
		default:
			assert( 0 );
			return 0;
	}
}

/*
================
BytesPerBlockForFormat

The bytes per block of the block-compressed formats: DXT and BPTC in 4x4
blocks, ASTC in blocks of its footprint (BlockFootprintForFormat), 16 bytes
each. Shared so the cache-file validator and the GL and Vulkan upload paths
cannot disagree about how big a compressed level is -- they each used to carry
their own copy of this table; CompressedLevelSize is the one size of a level.

Returns 0 for uncompressed formats, which is the caller's cue to use
BitsForFormat instead.
================
*/
int BytesPerBlockForFormat( textureFormat_t format ) {
	switch ( format ) {
		case FMT_DXT1:			return 8;
		case FMT_DXT5:			return 16;
		case FMT_BC7:			return 16;
		case FMT_BC6H_UF16:		return 16;
		case FMT_BC6H_SF16:		return 16;
		case FMT_ASTC:			return 16;
		case FMT_ASTC_4x4:		return 16;
		case FMT_ASTC_NORMAL:	return 16;
		default:				return 0;
	}
}

/*
================
BlockFootprintForFormat / CompressedLevelSize
================
*/
void BlockFootprintForFormat( textureFormat_t format, int &blockWidth, int &blockHeight ) {
	blockWidth = 4;
	blockHeight = 4;
#if defined( OPR06_APP_LAUNCHER )
	if ( format == FMT_ASTC ) {
		const astctex::Footprint footprint = astctex::WorldFootprint();
		blockWidth = footprint.x;
		blockHeight = footprint.y;
	}
#else
	(void)format;
#endif
}

long long CompressedLevelSize( textureFormat_t format, int width, int height ) {
	const int bytesPerBlock = BytesPerBlockForFormat( format );
	if ( bytesPerBlock <= 0 || width <= 0 || height <= 0 ) {
		return 0;
	}
	int blockWidth, blockHeight;
	BlockFootprintForFormat( format, blockWidth, blockHeight );
	const int64 blocksWide = Max( (int64)1, ( (int64)width + blockWidth - 1 ) / blockWidth );
	const int64 blocksHigh = Max( (int64)1, ( (int64)height + blockHeight - 1 ) / blockHeight );
	return blocksWide * blocksHigh * bytesPerBlock;
}
