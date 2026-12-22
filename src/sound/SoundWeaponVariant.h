// Copyright (C) 2026 openPR06 contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef OPENPR06_SOUND_WEAPON_VARIANT_H
#define OPENPR06_SOUND_WEAPON_VARIANT_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// Load-time 5-variant standalone buffer bank for single-sample retail Prey
// weapon fire shaders. Entry 0 remains the untouched retail sample; entries
// 1..4 are synthesized in memory from the retail PCM using cubic pitch/speed
// resampling, all-pass wavefront phase dispersion, RBJ biquad chamber EQ,
// smooth attack transient shaping, damped micro-reflections, gentle peak
// warmth, active-window RMS loudness matching, and soft ceiling limiting.
//
// Each shot plays a single complete buffer with no_dups rotation (no layered
// or overlapping second audio clips), and no retail audio assets are stored
// in the repository.

static const int SOUND_WEAPON_VARIANT_COUNT = 4;

enum soundWeaponBiquadKind_t {
	SWV_BIQUAD_PEAKING = 0,
	SWV_BIQUAD_LOWSHELF,
	SWV_BIQUAD_HIGHSHELF
};

struct soundWeaponEqStage_t {
	soundWeaponBiquadKind_t	kind;
	double					freqHz;
	double					q;
	double					gainDb;
};

struct soundWeaponAllpassStage_t {
	double					freqHz;
	double					q;
};

struct soundWeaponMicroTap_t {
	double					delayMs;
	double					gain;
};

struct soundWeaponVariantRecipe_t {
	const char*					name;
	double						speed;
	int							numEq;
	soundWeaponEqStage_t		eq[3];
	int							numAllpass;
	soundWeaponAllpassStage_t	allpass[3];
	double						transientBoostDb;
	double						drive;
	int							numTaps;
	soundWeaponMicroTap_t		taps[2];
};

inline bool SoundWeaponVariant_StrIcmp( const char* a, const char* b ) {
	if ( a == nullptr || b == nullptr ) {
		return false;
	}
	while ( *a != '\0' && *b != '\0' ) {
		unsigned char ca = static_cast<unsigned char>( *a++ );
		unsigned char cb = static_cast<unsigned char>( *b++ );
		if ( ca >= 'A' && ca <= 'Z' ) ca = static_cast<unsigned char>( ca - 'A' + 'a' );
		if ( cb >= 'A' && cb <= 'Z' ) cb = static_cast<unsigned char>( cb - 'A' + 'a' );
		if ( ca != cb ) {
			return false;
		}
	}
	return *a == '\0' && *b == '\0';
}

// Single-sample retail Prey weapon firing shaders eligible for load-time
// 5-variant expansion (only expanded when the parsed shader lists 1 entry,
// 0 leadins, and is non-looping, so user mods authoring multiple samples are
// left untouched).
inline bool SoundWeaponVariant_IsTargetShader( const char* shaderName ) {
	if ( shaderName == nullptr || shaderName[0] == '\0' ) {
		return false;
	}
	static const char* const TARGET_SHADERS[] = {
		"weapon_rifle_fire",
		"weapon_rifle_sniper_fire",
		"monster_hunter_missileattack",
		"monster_hunter_snipe_1",
		"weapon_autocannon_fire",
		"weapon_autocannon_altfire",
		"weapon_plasma_fire",
		"monster_creaturex_plasma_attack",
	};
	for ( const char* target : TARGET_SHADERS ) {
		if ( SoundWeaponVariant_StrIcmp( shaderName, target ) ) {
			return true;
		}
	}
	return false;
}

// Parses synthetic variant names of the form "<base>#var<1..4>".
// Returns true and writes <base> into outBase (when non-null) and 1..4 into
// outVariantIndex. Returns false for ordinary sample names.
inline bool SoundWeaponVariant_ParseSampleName(
	const char* sampleName,
	char* outBase,
	size_t outBaseSize,
	int& outVariantIndex ) {
	outVariantIndex = 0;
	if ( sampleName == nullptr || sampleName[0] == '\0' ) {
		return false;
	}
	const size_t len = std::strlen( sampleName );
	// Minimum suffix is "#var1" (5 chars) and base must be non-empty.
	if ( len < 6 ) {
		return false;
	}
	const char* suffix = sampleName + ( len - 5 );
	if ( suffix[0] != '#' ) {
		return false;
	}
	const char c1 = ( suffix[1] >= 'A' && suffix[1] <= 'Z' ) ? static_cast<char>( suffix[1] - 'A' + 'a' ) : suffix[1];
	const char c2 = ( suffix[2] >= 'A' && suffix[2] <= 'Z' ) ? static_cast<char>( suffix[2] - 'A' + 'a' ) : suffix[2];
	const char c3 = ( suffix[3] >= 'A' && suffix[3] <= 'Z' ) ? static_cast<char>( suffix[3] - 'A' + 'a' ) : suffix[3];
	if ( c1 != 'v' || c2 != 'a' || c3 != 'r' ) {
		return false;
	}
	if ( suffix[4] < '1' || suffix[4] > static_cast<char>( '0' + SOUND_WEAPON_VARIANT_COUNT ) ) {
		return false;
	}
	const int idx = suffix[4] - '0';
	const size_t baseLen = len - 5;
	if ( outBase != nullptr ) {
		if ( outBaseSize <= baseLen ) {
			return false;
		}
		std::memcpy( outBase, sampleName, baseLen );
		outBase[baseLen] = '\0';
	}
	outVariantIndex = idx;
	return true;
}

inline bool SoundWeaponVariant_IsVariantSampleName( const char* sampleName ) {
	int idx = 0;
	return SoundWeaponVariant_ParseSampleName( sampleName, nullptr, 0, idx );
}

inline const soundWeaponVariantRecipe_t* SoundWeaponVariant_GetRecipe( int variantIndex ) {
	static const soundWeaponVariantRecipe_t RECIPES[SOUND_WEAPON_VARIANT_COUNT] = {
		{
			"var02_heavy",
			0.948,
			3,
			{
				{ SWV_BIQUAD_LOWSHELF,   180.0, 0.75, +2.6 },
				{ SWV_BIQUAD_PEAKING,    520.0, 1.10, +3.4 },
				{ SWV_BIQUAD_HIGHSHELF, 3200.0, 0.75, -3.3 },
			},
			2,
			{
				{  380.0, 1.6 },
				{ 1450.0, 1.8 },
				{    0.0, 0.0 },
			},
			+1.6,
			1.18,
			2,
			{
				{ 3.2, -0.11 },
				{ 6.8, +0.08 },
			},
		},
		{
			"var03_midbark",
			0.976,
			3,
			{
				{ SWV_BIQUAD_PEAKING,  260.0, 1.20, -2.1 },
				{ SWV_BIQUAD_PEAKING, 1150.0, 1.15, +3.8 },
				{ SWV_BIQUAD_PEAKING, 3800.0, 1.20, -2.3 },
			},
			2,
			{
				{  620.0, 2.0 },
				{ 2300.0, 1.7 },
				{    0.0, 0.0 },
			},
			-1.4,
			1.06,
			2,
			{
				{ 2.4, +0.10 },
				{ 5.5, -0.09 },
			},
		},
		{
			"var04_tight",
			1.026,
			3,
			{
				{ SWV_BIQUAD_LOWSHELF,  220.0, 0.80, -2.4 },
				{ SWV_BIQUAD_PEAKING,  1950.0, 1.10, +3.5 },
				{ SWV_BIQUAD_PEAKING,   850.0, 1.20, -1.9 },
			},
			3,
			{
				{  510.0, 1.7 },
				{ 1850.0, 2.1 },
				{ 3600.0, 1.4 },
			},
			+2.3,
			1.24,
			2,
			{
				{ 4.1, -0.10 },
				{ 7.6, -0.07 },
			},
		},
		{
			"var05_crisp",
			1.053,
			3,
			{
				{ SWV_BIQUAD_PEAKING,    420.0, 1.10, -2.5 },
				{ SWV_BIQUAD_PEAKING,   2850.0, 1.00, +3.1 },
				{ SWV_BIQUAD_HIGHSHELF, 3600.0, 0.75, +3.3 },
			},
			2,
			{
				{  740.0, 1.9 },
				{ 2750.0, 1.8 },
				{    0.0, 0.0 },
			},
			+1.1,
			1.12,
			2,
			{
				{ 2.9, +0.09 },
				{ 6.2, +0.08 },
			},
		},
	};
	if ( variantIndex < 1 || variantIndex > SOUND_WEAPON_VARIANT_COUNT ) {
		return nullptr;
	}
	return &RECIPES[variantIndex - 1];
}

namespace SoundWeaponVariantDetail {

static const double PI = 3.14159265358979323846;

struct BiquadCoeffs {
	double b0, b1, b2, a1, a2;
};

inline int ClampIndex( int idx, int maxIdx ) {
	if ( idx < 0 ) return 0;
	if ( idx > maxIdx ) return maxIdx;
	return idx;
}

inline double ClampUnit( double v ) {
	if ( v < -1.0 ) return -1.0;
	if ( v > 1.0 ) return 1.0;
	return v;
}

inline BiquadCoeffs MakePeaking( double sr, double f0, double q, double gainDb ) {
	const double a = std::pow( 10.0, gainDb / 40.0 );
	const double w0 = 2.0 * PI * f0 / sr;
	const double cw = std::cos( w0 );
	const double alpha = std::sin( w0 ) / ( 2.0 * q );
	const double b0 = 1.0 + alpha * a;
	const double b1 = -2.0 * cw;
	const double b2 = 1.0 - alpha * a;
	const double a0 = 1.0 + alpha / a;
	const double a1 = -2.0 * cw;
	const double a2 = 1.0 - alpha / a;
	return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

inline BiquadCoeffs MakeHighShelf( double sr, double f0, double q, double gainDb ) {
	const double a = std::pow( 10.0, gainDb / 40.0 );
	const double w0 = 2.0 * PI * f0 / sr;
	const double cw = std::cos( w0 );
	const double sw = std::sin( w0 );
	const double alpha = sw / ( 2.0 * q );
	const double sq = 2.0 * std::sqrt( a ) * alpha;
	const double b0 = a * ( ( a + 1.0 ) + ( a - 1.0 ) * cw + sq );
	const double b1 = -2.0 * a * ( ( a - 1.0 ) + ( a + 1.0 ) * cw );
	const double b2 = a * ( ( a + 1.0 ) + ( a - 1.0 ) * cw - sq );
	const double a0 = ( a + 1.0 ) - ( a - 1.0 ) * cw + sq;
	const double a1 = 2.0 * ( ( a - 1.0 ) - ( a + 1.0 ) * cw );
	const double a2 = ( a + 1.0 ) - ( a - 1.0 ) * cw - sq;
	return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

inline BiquadCoeffs MakeLowShelf( double sr, double f0, double q, double gainDb ) {
	const double a = std::pow( 10.0, gainDb / 40.0 );
	const double w0 = 2.0 * PI * f0 / sr;
	const double cw = std::cos( w0 );
	const double sw = std::sin( w0 );
	const double alpha = sw / ( 2.0 * q );
	const double sq = 2.0 * std::sqrt( a ) * alpha;
	const double b0 = a * ( ( a + 1.0 ) - ( a - 1.0 ) * cw + sq );
	const double b1 = 2.0 * a * ( ( a - 1.0 ) - ( a + 1.0 ) * cw );
	const double b2 = a * ( ( a + 1.0 ) - ( a - 1.0 ) * cw - sq );
	const double a0 = ( a + 1.0 ) + ( a - 1.0 ) * cw + sq;
	const double a1 = -2.0 * ( ( a - 1.0 ) + ( a + 1.0 ) * cw );
	const double a2 = ( a + 1.0 ) + ( a - 1.0 ) * cw - sq;
	return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

inline BiquadCoeffs MakeAllPass( double sr, double f0, double q ) {
	const double w0 = 2.0 * PI * f0 / sr;
	const double cw = std::cos( w0 );
	const double alpha = std::sin( w0 ) / ( 2.0 * q );
	const double b0 = 1.0 - alpha;
	const double b1 = -2.0 * cw;
	const double b2 = 1.0 + alpha;
	const double a0 = 1.0 + alpha;
	const double a1 = -2.0 * cw;
	const double a2 = 1.0 - alpha;
	return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

inline BiquadCoeffs MakeLowPass( double sr, double f0, double q ) {
	const double w0 = 2.0 * PI * f0 / sr;
	const double cw = std::cos( w0 );
	const double alpha = std::sin( w0 ) / ( 2.0 * q );
	const double b0 = ( 1.0 - cw ) * 0.5;
	const double b1 = 1.0 - cw;
	const double b2 = ( 1.0 - cw ) * 0.5;
	const double a0 = 1.0 + alpha;
	const double a1 = -2.0 * cw;
	const double a2 = 1.0 - alpha;
	return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

inline void ApplyBiquadInPlace( std::vector<double>& buf, const BiquadCoeffs& c ) {
	double z1 = 0.0;
	double z2 = 0.0;
	const size_t n = buf.size();
	for ( size_t i = 0; i < n; ++i ) {
		const double xi = buf[i];
		const double yi = c.b0 * xi + z1;
		z1 = c.b1 * xi - c.a1 * yi + z2;
		z2 = c.b2 * xi - c.a2 * yi;
		buf[i] = yi;
	}
}

inline void ResampleCubic( const std::vector<double>& in, double speed, std::vector<double>& out ) {
	const int nIn = static_cast<int>( in.size() );
	const int maxIn = nIn - 1;
	int nOut = static_cast<int>( std::llround( static_cast<double>( nIn ) / speed ) );
	if ( nOut < 1 ) {
		nOut = 1;
	}
	out.resize( static_cast<size_t>( nOut ) );
	for ( int i = 0; i < nOut; ++i ) {
		const double pos = static_cast<double>( i ) * speed;
		const int i1 = static_cast<int>( std::floor( pos ) );
		const double t = pos - static_cast<double>( i1 );
		const double y0 = in[static_cast<size_t>( ClampIndex( i1 - 1, maxIn ) )];
		const double y1 = in[static_cast<size_t>( ClampIndex( i1,     maxIn ) )];
		const double y2 = in[static_cast<size_t>( ClampIndex( i1 + 1, maxIn ) )];
		const double y3 = in[static_cast<size_t>( ClampIndex( i1 + 2, maxIn ) )];
		const double a0 = -0.5 * y0 + 1.5 * y1 - 1.5 * y2 + 0.5 * y3;
		const double a1 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
		const double a2 = -0.5 * y0 + 0.5 * y2;
		const double a3 = y1;
		out[static_cast<size_t>( i )] = ( ( a0 * t + a1 ) * t + a2 ) * t + a3;
	}
}

inline void ProcessChannel(
	const std::vector<double>& orig,
	int sampleRate,
	const soundWeaponVariantRecipe_t& recipe,
	std::vector<double>& y ) {
	const double sr = static_cast<double>( sampleRate );

	// 1. Pitch / speed cubic resampling.
	ResampleCubic( orig, recipe.speed, y );
	const int nOut = static_cast<int>( y.size() );

	// 2. All-pass wavefront phase dispersion (unity magnitude).
	for ( int i = 0; i < recipe.numAllpass; ++i ) {
		if ( recipe.allpass[i].freqHz < sr * 0.45 ) {
			ApplyBiquadInPlace( y, MakeAllPass( sr, recipe.allpass[i].freqHz, recipe.allpass[i].q ) );
		}
	}

	// 3. Chamber/barrel EQ sculpting.
	for ( int i = 0; i < recipe.numEq; ++i ) {
		const soundWeaponEqStage_t& stage = recipe.eq[i];
		if ( stage.freqHz >= sr * 0.45 ) {
			continue;
		}
		BiquadCoeffs coeffs{};
		switch ( stage.kind ) {
			case SWV_BIQUAD_PEAKING:
				coeffs = MakePeaking( sr, stage.freqHz, stage.q, stage.gainDb );
				break;
			case SWV_BIQUAD_LOWSHELF:
				coeffs = MakeLowShelf( sr, stage.freqHz, stage.q, stage.gainDb );
				break;
			case SWV_BIQUAD_HIGHSHELF:
				coeffs = MakeHighShelf( sr, stage.freqHz, stage.q, stage.gainDb );
				break;
		}
		ApplyBiquadInPlace( y, coeffs );
	}

	// 4. Subtle attack transient shaping over the first 35 ms.
	if ( std::fabs( recipe.transientBoostDb ) > 0.01 ) {
		int tLen = static_cast<int>( 0.035 * sr );
		if ( tLen > nOut ) tLen = nOut;
		if ( tLen > 0 ) {
			const double gt = std::pow( 10.0, recipe.transientBoostDb / 20.0 );
			const double denom = tLen > 1 ? static_cast<double>( tLen - 1 ) : 1.0;
			for ( int i = 0; i < tLen; ++i ) {
				const double phase = tLen > 1 ? ( PI * static_cast<double>( i ) / denom ) : 0.0;
				const double env = 1.0 + ( gt - 1.0 ) * ( 0.5 * ( 1.0 + std::cos( phase ) ) );
				y[static_cast<size_t>( i )] *= env;
			}
		}
	}

	// 5. Subtle low-passed micro-reflections in body/tail for natural phase decorrelation.
	if ( recipe.numTaps > 0 ) {
		std::vector<double> lp = y;
		const double lpCutoff = ( 2600.0 < sr * 0.42 ) ? 2600.0 : ( sr * 0.42 );
		ApplyBiquadInPlace( lp, MakeLowPass( sr, lpCutoff, 0.707 ) );
		for ( int t = 0; t < recipe.numTaps; ++t ) {
			const int delaySamples = static_cast<int>( std::llround( recipe.taps[t].delayMs * sr / 1000.0 ) );
			if ( delaySamples > 0 && delaySamples < nOut ) {
				const double tapGain = recipe.taps[t].gain;
				for ( int i = delaySamples; i < nOut; ++i ) {
					y[static_cast<size_t>( i )] += lp[static_cast<size_t>( i - delaySamples )] * tapGain;
				}
			}
		}
	}

	// 6. Subtle symmetric peak warmth.
	if ( recipe.drive > 1.0 ) {
		const double invNorm = 1.0 / std::tanh( recipe.drive );
		for ( int i = 0; i < nOut; ++i ) {
			y[static_cast<size_t>( i )] = std::tanh( y[static_cast<size_t>( i )] * recipe.drive ) * invNorm;
		}
	}

	// 7. Active-window RMS loudness match to retail original + smooth soft ceiling.
	double origPeak = 0.0;
	for ( size_t i = 0; i < orig.size(); ++i ) {
		const double mag = std::fabs( orig[i] );
		if ( mag > origPeak ) origPeak = mag;
	}
	int actN = static_cast<int>( 0.30 * sr );
	if ( actN > static_cast<int>( orig.size() ) ) actN = static_cast<int>( orig.size() );
	if ( actN > nOut ) actN = nOut;
	if ( actN > 0 ) {
		double origSumSq = 0.0;
		double curSumSq = 0.0;
		for ( int i = 0; i < actN; ++i ) {
			const double ov = orig[static_cast<size_t>( i )];
			const double cv = y[static_cast<size_t>( i )];
			origSumSq += ov * ov;
			curSumSq += cv * cv;
		}
		const double origRms = std::sqrt( origSumSq / static_cast<double>( actN ) + 1e-12 );
		const double curRms = std::sqrt( curSumSq / static_cast<double>( actN ) + 1e-12 );
		const double scale = origRms / curRms;
		for ( int i = 0; i < nOut; ++i ) {
			y[static_cast<size_t>( i )] *= scale;
		}
	}

	double ceiling = origPeak > 0.92 ? origPeak : 0.92;
	if ( ceiling > 0.98 ) ceiling = 0.98;
	const double knee = 0.82 * ceiling;
	const double span = ceiling - knee;
	for ( int i = 0; i < nOut; ++i ) {
		const double v = y[static_cast<size_t>( i )];
		const double mag = std::fabs( v );
		if ( mag > knee ) {
			const double limited = knee + span * std::tanh( ( mag - knee ) / span );
			y[static_cast<size_t>( i )] = v >= 0.0 ? limited : -limited;
		}
	}

	// 8. Clean 10 ms tail fade so no end click can occur.
	int ef = static_cast<int>( 0.010 * sr );
	if ( ef > nOut ) ef = nOut;
	if ( ef > 1 ) {
		const double denom = static_cast<double>( ef - 1 );
		const int start = nOut - ef;
		for ( int k = 0; k < ef; ++k ) {
			y[static_cast<size_t>( start + k )] *= static_cast<double>( ef - 1 - k ) / denom;
		}
	}
}

} // namespace SoundWeaponVariantDetail

// Synthesizes a standalone 16-bit interleaved PCM variant from source 16-bit PCM.
// Returns true on success and fills outPcm with (outFrames * channels) samples.
inline bool SoundWeaponVariant_SynthesizePcm16(
	const int16_t* srcPcm,
	int srcFrames,
	int channels,
	int sampleRate,
	int variantIndex,
	std::vector<int16_t>& outPcm ) {
	outPcm.clear();
	if ( srcPcm == nullptr || srcFrames <= 0 || channels < 1 || channels > 2 || sampleRate <= 0 ) {
		return false;
	}
	const soundWeaponVariantRecipe_t* recipe = SoundWeaponVariant_GetRecipe( variantIndex );
	if ( recipe == nullptr ) {
		return false;
	}

	std::vector<double> chanIn( static_cast<size_t>( srcFrames ) );
	std::vector<double> chanOut;
	int outFrames = 0;

	for ( int ch = 0; ch < channels; ++ch ) {
		for ( int f = 0; f < srcFrames; ++f ) {
			chanIn[static_cast<size_t>( f )] = static_cast<double>( srcPcm[static_cast<size_t>( f ) * static_cast<size_t>( channels ) + static_cast<size_t>( ch )] ) / 32768.0;
		}
		SoundWeaponVariantDetail::ProcessChannel( chanIn, sampleRate, *recipe, chanOut );
		if ( ch == 0 ) {
			outFrames = static_cast<int>( chanOut.size() );
			if ( outFrames <= 0 ) {
				return false;
			}
			outPcm.resize( static_cast<size_t>( outFrames ) * static_cast<size_t>( channels ) );
		} else if ( static_cast<int>( chanOut.size() ) != outFrames ) {
			return false;
		}
		for ( int f = 0; f < outFrames; ++f ) {
			const double clamped = SoundWeaponVariantDetail::ClampUnit( chanOut[static_cast<size_t>( f )] );
			long long q = std::llround( clamped * 32767.0 );
			if ( q < -32768 ) q = -32768;
			if ( q > 32767 ) q = 32767;
			outPcm[static_cast<size_t>( f ) * static_cast<size_t>( channels ) + static_cast<size_t>( ch )] = static_cast<int16_t>( q );
		}
	}
	return true;
}

#endif // OPENPR06_SOUND_WEAPON_VARIANT_H
