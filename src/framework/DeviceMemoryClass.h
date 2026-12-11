// Copyright (C) 2026 openPR06 contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef OPENPR06_DEVICE_MEMORY_CLASS_H
#define OPENPR06_DEVICE_MEMORY_CLASS_H

// How much memory a device lets the game spend, decided here and nowhere else. The performance preset's
// detection (PerformancePreset.cpp), the audio budgets (SoundMemoryClass.h) and the texture formats the
// com.mobilerpgpack.phone build picks (Image_load.cpp) all ask this one function.
//
//   Full            a desktop, or a 64-bit phone with more than 4 GiB
//   Constrained     a 64-bit phone with 4 GiB or less, or whose memory is unknown: the line Low Power draws
//   AddressSpace32  any 32-bit process (armeabi-v7a), whatever the RAM: the game, the GPU driver's mappings,
//                   ART and every library share 3-4 GiB of addresses there, and the phones that run such a
//                   build have 1-4 GiB of memory besides
enum class DeviceMemoryClass { Full, Constrained, AddressSpace32 };

// System memory at or below which a phone is constrained (and a PC gets the Low preset).
constexpr int DEVICE_MEMORY_CONSTRAINED_RAM_MB = 4096;

constexpr DeviceMemoryClass DeviceMemoryClassify( bool mobile, int systemRamMB,
	int pointerBytes = static_cast<int>( sizeof( void * ) ) )
{
	return pointerBytes < 8 ? DeviceMemoryClass::AddressSpace32
		: mobile && systemRamMB <= DEVICE_MEMORY_CONSTRAINED_RAM_MB ? DeviceMemoryClass::Constrained
		: DeviceMemoryClass::Full;
}

// The renderer's memory budget in MiB (textures, render targets, shadow maps, upload buffers), decided here and
// nowhere else (Image_load.cpp's R_InitRendererMemoryBudget asks it once the GL context names its renderer); 0 is
// no budget, a 64-bit desktop's, left to its cvars:
//   a quarter of the device's memory (Sys_GetVideoRam's share), unknown memory counting as 4 GiB;
//   at most DEVICE_RENDERER_BUDGET_32BIT_MB in a 32-bit process whatever the memory: its 3-4 GiB of addresses
//     also hold the game's heap, the code, the sound, ART and the GPU driver's own mappings;
//   two thirds of that under ANGLE: its Vulkan back end keeps staging copies and pools of its own beside the
//     resources (a 32-bit ANGLE run died with EGL_BAD_ALLOC in the UI's swap on 2026-12-11).
constexpr int DEVICE_RENDERER_BUDGET_32BIT_MB = 768;

constexpr int DeviceRendererBudgetMB( bool mobile, int systemRamMB, bool angle,
	int pointerBytes = static_cast<int>( sizeof( void * ) ) )
{
	if ( !mobile && pointerBytes >= 8 ) {
		return 0;
	}
	int budget = ( systemRamMB > 0 ? systemRamMB : DEVICE_MEMORY_CONSTRAINED_RAM_MB ) / 4;
	if ( pointerBytes < 8 && budget > DEVICE_RENDERER_BUDGET_32BIT_MB ) {
		budget = DEVICE_RENDERER_BUDGET_32BIT_MB;
	}
	if ( angle ) {
		budget = budget * 2 / 3;
	}
	return budget < 256 ? 256 : budget;
}

// What a budget lets the renderer keep; 0 is no limit. Applied in one place each: the image sizes in
// R_ReadImageDownsizeInputs, the shadow atlas and upload cvars in R_CheckCvars (R_ApplyRendererMemoryLimits), the
// GLES3 render target pool, point shadow atlas and shadow cache in their own files. The shadow map sizes
// (r_shadowMapSize, r_shadowMapPointSize) stay the player's: they are tiles of the atlases, which hold the memory.
struct DeviceRendererLimits {
	int budgetMB;
	int textureSize;		// image_downSizeLimit at most
	int bumpSize;			// image_downSizeBumpLimit at most
	int specularSize;		// image_downSizeSpecularLimit at most
	int shadowAtlasSize;	// r_shadowMapAtlasSize, the GLES3 point shadow atlas and shadow cache at most
	int targetMB;			// past this the render targets nobody holds are deleted, oldest first
	int uploadMegs;			// r_rendererUploadMegs at most
	int uploadBuffers;		// r_rendererUploadFrameBuffers at most
};

constexpr DeviceRendererLimits DeviceRendererLimitsFor( int budgetMB )
{
	return budgetMB <= 0 || budgetMB >= 2048 ? DeviceRendererLimits{ budgetMB, 0, 0, 0, 0, 0, 0, 0 }
		: budgetMB >= 1024 ? DeviceRendererLimits{ budgetMB, 2048, 1024, 512, 4096, 512, 16, 4 }
		: budgetMB >= 640 ? DeviceRendererLimits{ budgetMB, 1024, 512, 256, 2048, 256, 8, 3 }
		: DeviceRendererLimits{ budgetMB, 1024, 256, 128, 2048, 160, 4, 3 };
}

static_assert( DeviceRendererBudgetMB( false, 32768, false, 8 ) == 0, "a 64-bit desktop keeps its cvars" );
static_assert( DeviceRendererBudgetMB( true, 16384, false, 4 ) == 768, "a 32-bit process is held to its addresses" );
static_assert( DeviceRendererBudgetMB( true, 16384, true, 4 ) == 512, "ANGLE takes a third more" );
static_assert( DeviceRendererBudgetMB( true, 4096, true, 8 ) == 682, "a 4 GiB phone under ANGLE" );
static_assert( DeviceRendererBudgetMB( true, 12288, false, 8 ) == 3072, "a 12 GiB phone keeps everything" );
static_assert( DeviceRendererLimitsFor( 512 ).targetMB == 160, "the smallest budget's render targets" );

constexpr const char *DeviceMemoryClassName( DeviceMemoryClass memoryClass )
{
	return memoryClass == DeviceMemoryClass::AddressSpace32 ? "32-bit"
		: memoryClass == DeviceMemoryClass::Constrained ? "constrained" : "full";
}

static_assert( DeviceMemoryClassify( true, 8192, 4 ) == DeviceMemoryClass::AddressSpace32, "a 32-bit process is always short of addresses" );
static_assert( DeviceMemoryClassify( false, 32768, 4 ) == DeviceMemoryClass::AddressSpace32, "a 32-bit process is always short of addresses" );
static_assert( DeviceMemoryClassify( true, 0, 8 ) == DeviceMemoryClass::Constrained, "unknown memory on a phone counts as constrained" );
static_assert( DeviceMemoryClassify( true, 4096, 8 ) == DeviceMemoryClass::Constrained, "4 GiB phones are constrained" );
static_assert( DeviceMemoryClassify( true, 6144, 8 ) == DeviceMemoryClass::Full, "larger 64-bit phones keep everything" );
static_assert( DeviceMemoryClassify( false, 2048, 8 ) == DeviceMemoryClass::Full, "a 64-bit desktop is left to its preset" );

#endif
