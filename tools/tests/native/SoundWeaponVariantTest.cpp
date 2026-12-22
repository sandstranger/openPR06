// Copyright (C) 2026 openPR06 contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests for load-time 5-variant weapon shot DSP synthesis and shader/name
// classification (src/sound/SoundWeaponVariant.h).
#include "src/sound/SoundWeaponVariant.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static int checks = 0;
static void Check( bool ok, const char* message ) {
	++checks;
	if ( !ok ) {
		std::fprintf( stderr, "FAILED: %s\n", message );
		std::exit( 1 );
	}
}

static double ActiveRms( const std::vector<int16_t>& pcm, int channels, int maxFrames ) {
	const int totalFrames = static_cast<int>( pcm.size() ) / channels;
	const int frames = totalFrames < maxFrames ? totalFrames : maxFrames;
	if ( frames <= 0 ) return 0.0;
	double sumSq = 0.0;
	for ( int i = 0; i < frames * channels; ++i ) {
		const double v = static_cast<double>( pcm[static_cast<size_t>( i )] ) / 32768.0;
		sumSq += v * v;
	}
	return std::sqrt( sumSq / static_cast<double>( frames * channels ) );
}

static double DiffRms( const std::vector<int16_t>& a, const std::vector<int16_t>& b ) {
	const size_t n = a.size() < b.size() ? a.size() : b.size();
	if ( n == 0 ) return 0.0;
	double sumSq = 0.0;
	for ( size_t i = 0; i < n; ++i ) {
		const double d = ( static_cast<double>( a[i] ) - static_cast<double>( b[i] ) ) / 32768.0;
		sumSq += d * d;
	}
	return std::sqrt( sumSq / static_cast<double>( n ) );
}

int main() {
	// 1. Target shader matching (case-insensitive, single-sample Rifle & Auto-Cannon shaders only).
	Check( SoundWeaponVariant_IsTargetShader( "weapon_rifle_fire" ), "weapon_rifle_fire is targeted" );
	Check( SoundWeaponVariant_IsTargetShader( "WEAPON_RIFLE_SNIPER_FIRE" ), "case-insensitive sniper fire" );
	Check( SoundWeaponVariant_IsTargetShader( "monster_hunter_missileattack" ), "enemy hunter primary is targeted" );
	Check( SoundWeaponVariant_IsTargetShader( "monster_hunter_snipe_1" ), "enemy hunter sniper is targeted" );
	Check( SoundWeaponVariant_IsTargetShader( "weapon_autocannon_fire" ), "autocannon primary is targeted" );
	Check( SoundWeaponVariant_IsTargetShader( "weapon_autocannon_altfire" ), "autocannon altfire is targeted" );
	Check( SoundWeaponVariant_IsTargetShader( "weapon_plasma_fire" ), "leech gun plasma fire is targeted" );
	Check( SoundWeaponVariant_IsTargetShader( "monster_creaturex_plasma_attack" ), "creaturex plasma attack is targeted" );
	Check( !SoundWeaponVariant_IsTargetShader( "weapon_soulcannon_fire" ), "looping leech suck beam is not targeted" );
	Check( !SoundWeaponVariant_IsTargetShader( "monsters_asplode" ), "unrelated explosion shader is not targeted" );
	Check( !SoundWeaponVariant_IsTargetShader( "guisounds_menu_volumetick" ), "menu volume tick is not targeted" );
	Check( !SoundWeaponVariant_IsTargetShader( "weapon_wrench_fire" ), "multi-sample wrench shader is not targeted" );
	Check( !SoundWeaponVariant_IsTargetShader( "" ) && !SoundWeaponVariant_IsTargetShader( nullptr ), "empty/null shader rejected" );

	// 2. Synthetic sample name parsing (#var1..#var4).
	char base[128];
	int idx = 0;
	Check( SoundWeaponVariant_ParseSampleName( "sound/weapons/rifle/rifle_pri_firev8#var1", base, sizeof( base ), idx ) &&
		idx == 1 && std::strcmp( base, "sound/weapons/rifle/rifle_pri_firev8" ) == 0, "parses #var1" );
	Check( SoundWeaponVariant_ParseSampleName( "sound/weapons/autocannon/auto_alt_firev2#VAR4", base, sizeof( base ), idx ) &&
		idx == 4 && std::strcmp( base, "sound/weapons/autocannon/auto_alt_firev2" ) == 0, "parses uppercase #VAR4" );
	Check( SoundWeaponVariant_IsVariantSampleName( "a#var2" ), "short base name parses" );
	Check( !SoundWeaponVariant_ParseSampleName( "sound/weapons/rifle/rifle_pri_firev8", base, sizeof( base ), idx ), "plain sample name rejected" );
	Check( !SoundWeaponVariant_ParseSampleName( "sound/weapons/rifle/rifle_pri_firev8#var0", base, sizeof( base ), idx ), "#var0 rejected" );
	Check( !SoundWeaponVariant_ParseSampleName( "sound/weapons/rifle/rifle_pri_firev8#var5", base, sizeof( base ), idx ), "#var5 rejected" );
	Check( !SoundWeaponVariant_ParseSampleName( "#var1", base, sizeof( base ), idx ), "missing base rejected" );
	Check( !SoundWeaponVariant_ParseSampleName( "sound/weapons/rifle/rifle_pri_firev8#var1", base, 8, idx ), "small output buffer rejected" );
	Check( !SoundWeaponVariant_ParseSampleName( nullptr, base, sizeof( base ), idx ), "null sample name rejected" );

	// 3. Invalid DSP arguments are cleanly rejected.
	std::vector<int16_t> out;
	const int16_t tiny[4] = { 1000, -1000, 500, -500 };
	Check( !SoundWeaponVariant_SynthesizePcm16( nullptr, 4, 1, 22050, 1, out ), "null source rejected" );
	Check( !SoundWeaponVariant_SynthesizePcm16( tiny, 0, 1, 22050, 1, out ), "zero frames rejected" );
	Check( !SoundWeaponVariant_SynthesizePcm16( tiny, 4, 0, 22050, 1, out ), "0 channels rejected" );
	Check( !SoundWeaponVariant_SynthesizePcm16( tiny, 4, 3, 22050, 1, out ), "3 channels rejected" );
	Check( !SoundWeaponVariant_SynthesizePcm16( tiny, 4, 1, 0, 1, out ), "0 sample rate rejected" );
	Check( !SoundWeaponVariant_SynthesizePcm16( tiny, 4, 1, 22050, 0, out ), "variant 0 rejected" );
	Check( !SoundWeaponVariant_SynthesizePcm16( tiny, 4, 1, 22050, SOUND_WEAPON_VARIANT_COUNT + 1, out ), "out-of-range variant rejected" );

	// 4. Deterministic synthesis, duration spread, RMS match, distinct waveforms, clean tail fade (22.05 kHz mono).
	const int sr = 22050;
	const int frames = sr / 2; // 0.5 s broadband gunshot-like burst
	std::vector<int16_t> src( static_cast<size_t>( frames ) );
	uint32_t rng = 0x13579BDFu;
	for ( int i = 0; i < frames; ++i ) {
		rng = rng * 1664525u + 1013904223u;
		const double noise = ( static_cast<double>( rng >> 16 ) / 32768.0 ) - 1.0;
		const double t = static_cast<double>( i ) / static_cast<double>( sr );
		const double body = std::sin( 2.0 * 3.141592653589793 * 135.0 * t ) * 0.55 +
							std::sin( 2.0 * 3.141592653589793 * 940.0 * t ) * 0.25 +
							noise * 0.45;
		const double env = std::exp( -t * 7.5 );
		const long long s = std::llround( body * env * 28000.0 );
		src[static_cast<size_t>( i )] = static_cast<int16_t>( s > 32767 ? 32767 : ( s < -32768 ? -32768 : s ) );
	}

	const double srcRms = ActiveRms( src, 1, static_cast<int>( 0.30 * sr ) );
	std::vector<std::vector<int16_t>> variants( SOUND_WEAPON_VARIANT_COUNT );
	for ( int v = 1; v <= SOUND_WEAPON_VARIANT_COUNT; ++v ) {
		const soundWeaponVariantRecipe_t* rec = SoundWeaponVariant_GetRecipe( v );
		Check( rec != nullptr, "recipe exists" );
		Check( SoundWeaponVariant_SynthesizePcm16( src.data(), frames, 1, sr, v, variants[static_cast<size_t>( v - 1 )] ),
			"mono variant synthesis succeeds" );
		const auto& pcm = variants[static_cast<size_t>( v - 1 )];
		const int expectedFrames = static_cast<int>( std::llround( static_cast<double>( frames ) / rec->speed ) );
		Check( static_cast<int>( pcm.size() ) == expectedFrames, "variant frame count matches speed ratio" );

		// Bit-for-bit determinism (required for EnsureCpuPayload reload verification).
		std::vector<int16_t> repeat;
		Check( SoundWeaponVariant_SynthesizePcm16( src.data(), frames, 1, sr, v, repeat ) && repeat == pcm,
			"variant synthesis is bit-for-bit deterministic" );

		// Active-window RMS matches retail loudness tightly (within +-1.0 dB).
		const double vRms = ActiveRms( pcm, 1, static_cast<int>( 0.30 * sr ) );
		const double dbDiff = 20.0 * std::log10( ( vRms + 1e-12 ) / ( srcRms + 1e-12 ) );
		Check( std::fabs( dbDiff ) < 1.0, "active-window RMS loudness stays matched within 1 dB" );

		// Distinct from original retail waveform and clean 0-terminated tail.
		Check( DiffRms( src, pcm ) > 0.03, "variant waveform differs meaningfully from retail original" );
		Check( pcm.back() == 0, "tail fade ends cleanly at zero" );
	}

	// All 4 variants are mutually distinct, and durations decrease monotonically from heavy -> crisp.
	for ( int a = 0; a < SOUND_WEAPON_VARIANT_COUNT; ++a ) {
		for ( int b = a + 1; b < SOUND_WEAPON_VARIANT_COUNT; ++b ) {
			Check( variants[static_cast<size_t>( a )].size() > variants[static_cast<size_t>( b )].size(),
				"variant lengths follow heavy > midbark > tight > crisp" );
			Check( DiffRms( variants[static_cast<size_t>( a )], variants[static_cast<size_t>( b )] ) > 0.03,
				"each pair of synthesized variants is distinct" );
		}
	}

	// 5. Stereo 44.1 kHz synthesis preserves interleaved channel layout.
	const int stereoFrames = 4410;
	std::vector<int16_t> stereoSrc( static_cast<size_t>( stereoFrames ) * 2 );
	for ( int i = 0; i < stereoFrames; ++i ) {
		const double t = static_cast<double>( i ) / 44100.0;
		const double env = std::exp( -t * 14.0 );
		stereoSrc[static_cast<size_t>( i ) * 2 + 0] = static_cast<int16_t>( std::llround( std::sin( 2.0 * 3.141592653589793 * 220.0 * t ) * env * 22000.0 ) );
		stereoSrc[static_cast<size_t>( i ) * 2 + 1] = static_cast<int16_t>( std::llround( std::sin( 2.0 * 3.141592653589793 * 660.0 * t ) * env * 18000.0 ) );
	}
	std::vector<int16_t> stereoOut;
	Check( SoundWeaponVariant_SynthesizePcm16( stereoSrc.data(), stereoFrames, 2, 44100, 2, stereoOut ), "stereo synthesis succeeds" );
	Check( stereoOut.size() % 2 == 0 && stereoOut.size() > 0, "stereo output remains frame-aligned" );
	Check( stereoOut[stereoOut.size() - 2] == 0 && stereoOut[stereoOut.size() - 1] == 0, "both stereo channels fade cleanly to zero" );

	std::printf( "SoundWeaponVariantTest: %d checks passed\n", checks );
	return 0;
}
