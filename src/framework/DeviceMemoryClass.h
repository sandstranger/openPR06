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
