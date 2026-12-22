//----------------------------------------------------------------
// MpMapDatabase.cpp
//
// openPR06: Prey-native multiplayer arena database, structured map
// cycling, player map queue (mymap), and end-of-match 3-arena pick
// voting core.
//----------------------------------------------------------------

#if defined( MP_MAP_DATABASE_STANDALONE_TEST )
	#include "MpMapDatabase.h"
	#include <stdio.h>
	#include <string.h>
#else
	#include "../idlib/precompiled.h"
	#pragma hdrstop
	#include "MpMapDatabase.h"
#endif

namespace {

static int DbLower( int c ) {
	return ( c >= 'A' && c <= 'Z' ) ? ( c + ( 'a' - 'A' ) ) : c;
}

static bool DbEquals( const char *a, const char *b ) {
	if ( a == NULL || b == NULL ) {
		return false;
	}
	while ( *a != '\0' && *b != '\0' ) {
		if ( DbLower( static_cast<unsigned char>( *a ) ) != DbLower( static_cast<unsigned char>( *b ) ) ) {
			return false;
		}
		++a;
		++b;
	}
	return *a == *b;
}

static bool DbContainsNoCase( const char *haystack, const char *needle ) {
	if ( haystack == NULL || needle == NULL || needle[ 0 ] == '\0' ) {
		return false;
	}
	for ( const char *h = haystack; *h != '\0'; ++h ) {
		const char *a = h;
		const char *b = needle;
		while ( *a != '\0' && *b != '\0' &&
			DbLower( static_cast<unsigned char>( *a ) ) == DbLower( static_cast<unsigned char>( *b ) ) ) {
			++a;
			++b;
		}
		if ( *b == '\0' ) {
			return true;
		}
	}
	return false;
}

static void DbCopy( char *dst, int bytes, const char *src ) {
	if ( dst == NULL || bytes <= 0 ) {
		return;
	}
	int len = 0;
	if ( src != NULL ) {
		while ( len < bytes - 1 && src[ len ] != '\0' ) {
			dst[ len ] = src[ len ];
			++len;
		}
	}
	for ( int i = len; i < bytes; ++i ) {
		dst[ i ] = '\0';
	}
}

static const char *DbBasename( const char *path ) {
	if ( path == NULL ) {
		return "";
	}
	const char *slash = path;
	for ( const char *p = path; *p != '\0'; ++p ) {
		if ( *p == '/' || *p == '\\' ) {
			slash = p + 1;
		}
	}
	return slash;
}

static uint32_t DbNextRng( uint32_t &state ) {
	if ( state == 0u ) {
		state = 0x243f6a88u;
	}
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

static uint32_t DbHash( const char *text, uint32_t seed ) {
	uint32_t h = seed ^ 2166136261u;
	if ( text != NULL ) {
		for ( const char *p = text; *p != '\0'; ++p ) {
			h ^= static_cast<uint32_t>( DbLower( static_cast<unsigned char>( *p ) ) );
			h *= 16777619u;
		}
	}
	return h;
}

static bool DbParseInt( const char *word, int minVal, int maxVal, int &out ) {
	if ( word == NULL || word[ 0 ] == '\0' ) {
		return false;
	}
	bool neg = false;
	const char *p = word;
	if ( *p == '-' ) {
		neg = true;
		++p;
		if ( *p == '\0' ) {
			return false;
		}
	}
	int val = 0;
	int digits = 0;
	for ( ; *p != '\0'; ++p ) {
		if ( *p < '0' || *p > '9' || ++digits > 6 ) {
			return false;
		}
		val = val * 10 + ( *p - '0' );
	}
	if ( neg ) {
		val = -val;
	}
	if ( val < minVal || val > maxVal ) {
		return false;
	}
	out = val;
	return true;
}

class dbTokenReader {
public:
	dbTokenReader( const char *src, int len ) : text( src ), length( len ), pos( 0 ), line( 1 ), failed( false ) {
		if ( length >= 3 &&
			static_cast<unsigned char>( text[ 0 ] ) == 0xEF &&
			static_cast<unsigned char>( text[ 1 ] ) == 0xBB &&
			static_cast<unsigned char>( text[ 2 ] ) == 0xBF ) {
			pos = 3;
		}
	}

	bool Read( char out[ 128 ], bool &quoted ) {
		quoted = false;
		out[ 0 ] = '\0';
		if ( failed || !SkipSpace() ) {
			return false;
		}
		if ( text[ pos ] == '{' || text[ pos ] == '}' ) {
			out[ 0 ] = text[ pos++ ];
			out[ 1 ] = '\0';
			return true;
		}
		int n = 0;
		if ( text[ pos ] == '"' ) {
			quoted = true;
			++pos;
			while ( pos < length && text[ pos ] != '"' ) {
				if ( text[ pos ] == '\n' || text[ pos ] == '\r' || text[ pos ] == '\0' || n >= 127 ) {
					failed = true;
					return false;
				}
				out[ n++ ] = text[ pos++ ];
			}
			if ( pos >= length ) {
				failed = true;
				return false;
			}
			++pos;
			out[ n ] = '\0';
			return true;
		}
		while ( pos < length ) {
			const char c = text[ pos ];
			if ( c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\0' || c == '{' || c == '}' || c == '"' ) {
				break;
			}
			if ( c == '/' && pos + 1 < length && ( text[ pos + 1 ] == '/' || text[ pos + 1 ] == '*' ) ) {
				break;
			}
			if ( n >= 127 ) {
				failed = true;
				return false;
			}
			out[ n++ ] = c;
			++pos;
		}
		out[ n ] = '\0';
		return n > 0;
	}

	int Line( void ) const { return line; }
	bool Failed( void ) const { return failed; }

private:
	bool SkipSpace( void ) {
		while ( pos < length ) {
			const char c = text[ pos ];
			if ( c == '\n' ) {
				++line;
				++pos;
			} else if ( c == ' ' || c == '\t' || c == '\r' ) {
				++pos;
			} else if ( c == '\0' ) {
				pos = length;
			} else if ( c == '/' && pos + 1 < length && text[ pos + 1 ] == '/' ) {
				while ( pos < length && text[ pos ] != '\n' ) {
					++pos;
				}
			} else if ( c == '/' && pos + 1 < length && text[ pos + 1 ] == '*' ) {
				pos += 2;
				bool closed = false;
				while ( pos < length ) {
					if ( text[ pos ] == '\n' ) {
						++line;
					} else if ( text[ pos ] == '*' && pos + 1 < length && text[ pos + 1 ] == '/' ) {
						pos += 2;
						closed = true;
						break;
					}
					++pos;
				}
				if ( !closed ) {
					failed = true;
					return false;
				}
			} else {
				return true;
			}
		}
		return false;
	}

	const char *	text;
	int				length;
	int				pos;
	int				line;
	bool			failed;
};

} // namespace

/*
===============================================================================

	POD helpers

===============================================================================
*/

void mpMapEntry_t::Clear( void ) {
	memset( this, 0, sizeof( *this ) );
	weight = 100;
	modeMask = MP_MAPMODE_ALL;
	inRotation = true;
}

bool mpMapEntry_t::MatchesPlayerCount( int players ) const {
	if ( players <= 0 ) {
		return true;
	}
	if ( minPlayers > 0 && players < minPlayers ) {
		return false;
	}
	if ( maxPlayers > 0 && players > maxPlayers ) {
		return false;
	}
	return true;
}

bool mpMapEntry_t::SetCustomSetting( const char *key, const char *value ) {
	if ( key == NULL || value == NULL || key[ 0 ] == '\0' ||
		!mpMapCycle::IsSafeFieldText( key, MP_MAPCYCLE_KEY_BYTES ) ||
		!mpMapCycle::IsSafeFieldText( value, MP_MAPCYCLE_VALUE_BYTES ) ) {
		return false;
	}
	for ( int i = 0; i < customSettingCount; ++i ) {
		if ( DbEquals( customSettings[ i ].key, key ) ) {
			DbCopy( customSettings[ i ].value, MP_MAPCYCLE_VALUE_BYTES, value );
			return true;
		}
	}
	if ( customSettingCount >= MP_MAPCYCLE_MAX_CUSTOM_SETTINGS ) {
		return false;
	}
	DbCopy( customSettings[ customSettingCount ].key, MP_MAPCYCLE_KEY_BYTES, key );
	DbCopy( customSettings[ customSettingCount ].value, MP_MAPCYCLE_VALUE_BYTES, value );
	++customSettingCount;
	return true;
}

void mpMapQueueItem_t::Clear( void ) {
	memset( this, 0, sizeof( *this ) );
	clientNum = -1;
}

void mpMapPickCandidate_t::Clear( void ) {
	memset( this, 0, sizeof( *this ) );
	scoreLimit = -1;
	timeLimit = -1;
	cycleStep = -1;
}

void mpMapPickState_t::Clear( void ) {
	open = false;
	count = 0;
	seed = 0u;
	for ( int i = 0; i < MP_MAPDB_PICK_CANDIDATES; ++i ) {
		candidates[ i ].Clear();
	}
	for ( int i = 0; i < MP_MAPDB_MAX_CLIENTS; ++i ) {
		clientVotes[ i ] = -1;
	}
}

void mpMapSelection_t::Clear( void ) {
	memset( this, 0, sizeof( *this ) );
	scoreLimit = -1;
	timeLimit = -1;
	cycleStep = -1;
}

/*
===============================================================================

	mpMapDatabase

===============================================================================
*/

mpMapDatabase::mpMapDatabase( void ) :
	mapCount( 0 ),
	cycleCursor( -1 ),
	historyCount( 0 ),
	queueCount( 0 ) {
	memset( activeCycleSlug, 0, sizeof( activeCycleSlug ) );
	Reset();
}

void mpMapDatabase::Reset( void ) {
	mapCount = 0;
	for ( int i = 0; i < MP_MAPDB_MAX_MAPS; ++i ) {
		maps[ i ].Clear();
	}
	activeCycle.Clear();
	memset( activeCycleSlug, 0, sizeof( activeCycleSlug ) );
	cycleCursor = -1;
	historyCount = 0;
	memset( history, 0, sizeof( history ) );
	queueCount = 0;
	for ( int i = 0; i < MP_MAPDB_MAX_QUEUE; ++i ) {
		queue[ i ].Clear();
	}
	pick.Clear();
}

void mpMapDatabase::ClearOverrides( void ) {
	for ( int i = 0; i < mapCount; ++i ) {
		maps[ i ].minPlayers = 0;
		maps[ i ].maxPlayers = 0;
		maps[ i ].weight = 100;
		maps[ i ].inRotation = true;
		maps[ i ].customSettingCount = 0;
		memset( maps[ i ].customSettings, 0, sizeof( maps[ i ].customSettings ) );
	}
}

int mpMapDatabase::RegisterMap( const char *path, const char *displayName, uint32_t modeMask ) {
	char token[ MP_MAPCYCLE_TOKEN_BYTES ];
	if ( !mpMapCycle::NormalizeMapToken( path, token ) ) {
		return -1;
	}
	const uint32_t mask = ( modeMask != 0u ) ? ( modeMask & MP_MAPMODE_ALL ) : MP_MAPMODE_ALL;
	for ( int i = 0; i < mapCount; ++i ) {
		if ( DbEquals( maps[ i ].path, token ) ) {
			if ( displayName != NULL && displayName[ 0 ] != '\0' ) {
				DbCopy( maps[ i ].displayName, MP_MAPDB_NAME_BYTES, displayName );
			}
			maps[ i ].modeMask = mask;
			return i;
		}
	}
	if ( mapCount >= MP_MAPDB_MAX_MAPS ) {
		return -1;
	}
	mpMapEntry_t &entry = maps[ mapCount ];
	entry.Clear();
	DbCopy( entry.path, MP_MAPCYCLE_TOKEN_BYTES, token );
	DbCopy( entry.displayName, MP_MAPDB_NAME_BYTES,
		( displayName != NULL && displayName[ 0 ] != '\0' ) ? displayName : DbBasename( token ) );
	entry.modeMask = mask;
	return mapCount++;
}

const mpMapEntry_t *mpMapDatabase::Map( int index ) const {
	return ( index >= 0 && index < mapCount ) ? &maps[ index ] : NULL;
}

int mpMapDatabase::FindMap( const char *query ) const {
	if ( query == NULL || query[ 0 ] == '\0' ) {
		return -1;
	}
	char normalized[ MP_MAPCYCLE_TOKEN_BYTES ];
	const bool hasToken = mpMapCycle::NormalizeMapToken( query, normalized );
	// 1. Exact canonical path match.
	if ( hasToken ) {
		for ( int i = 0; i < mapCount; ++i ) {
			if ( DbEquals( maps[ i ].path, normalized ) ) {
				return i;
			}
		}
		// 2. Exact basename match (e.g. "dmroadhouse" -> "game/dmroadhouse").
		for ( int i = 0; i < mapCount; ++i ) {
			if ( DbEquals( DbBasename( maps[ i ].path ), normalized ) ) {
				return i;
			}
		}
	}
	// 3. Exact display name match.
	for ( int i = 0; i < mapCount; ++i ) {
		if ( DbEquals( maps[ i ].displayName, query ) ) {
			return i;
		}
	}
	// 4. Unique substring match on path or display name.
	int match = -1;
	for ( int i = 0; i < mapCount; ++i ) {
		if ( DbContainsNoCase( maps[ i ].path, query ) || DbContainsNoCase( maps[ i ].displayName, query ) ) {
			if ( match >= 0 ) {
				return -1; // ambiguous
			}
			match = i;
		}
	}
	return match;
}

bool mpMapDatabase::ParseOverrides( const char *text, int length, char *errorOut, int errorBytes ) {
	if ( errorOut != NULL && errorBytes > 0 ) {
		errorOut[ 0 ] = '\0';
	}
	if ( text == NULL || length <= 0 || length > MP_MAPCYCLE_MAX_TEXT_BYTES ) {
		return true;
	}

	dbTokenReader reader( text, length );
	char word[ 128 ];
	char arg[ 128 ];
	char arg2[ 128 ];
	bool quoted = false;

	while ( reader.Read( word, quoted ) ) {
		if ( quoted || !DbEquals( word, "map" ) ) {
			if ( errorOut != NULL ) {
				DbCopy( errorOut, errorBytes, "mapdb.txt: expected 'map <path> { ... }'" );
			}
			return false;
		}
		if ( !reader.Read( arg, quoted ) ) {
			if ( errorOut != NULL ) {
				DbCopy( errorOut, errorBytes, "mapdb.txt: missing map name" );
			}
			return false;
		}
		char token[ MP_MAPCYCLE_TOKEN_BYTES ];
		const bool validMap = mpMapCycle::NormalizeMapToken( arg, token );
		if ( !reader.Read( word, quoted ) || quoted || word[ 0 ] != '{' ) {
			if ( errorOut != NULL ) {
				DbCopy( errorOut, errorBytes, "mapdb.txt: expected '{' after map name" );
			}
			return false;
		}
		const int idx = validMap ? FindMap( token ) : -1;
		mpMapEntry_t scratch;
		scratch.Clear();
		mpMapEntry_t *target = ( idx >= 0 ) ? &maps[ idx ] : &scratch;
		for ( ;; ) {
			if ( !reader.Read( word, quoted ) ) {
				if ( errorOut != NULL ) {
					DbCopy( errorOut, errorBytes, "mapdb.txt: unclosed map block" );
				}
				return false;
			}
			if ( !quoted && word[ 0 ] == '}' ) {
				break;
			}
			if ( !reader.Read( arg, quoted ) ) {
				if ( errorOut != NULL ) {
					DbCopy( errorOut, errorBytes, "mapdb.txt: missing statement value" );
				}
				return false;
			}
			if ( DbEquals( word, "minplayers" ) ) {
				int v = 0;
				if ( DbParseInt( arg, 0, MP_MAPDB_MAX_CLIENTS, v ) ) {
					target->minPlayers = v;
				}
			} else if ( DbEquals( word, "maxplayers" ) ) {
				int v = 0;
				if ( DbParseInt( arg, 0, MP_MAPDB_MAX_CLIENTS, v ) ) {
					target->maxPlayers = v;
				}
			} else if ( DbEquals( word, "players" ) ) {
				int lo = 0, hi = 0;
				if ( reader.Read( arg2, quoted ) &&
					DbParseInt( arg, 0, MP_MAPDB_MAX_CLIENTS, lo ) &&
					DbParseInt( arg2, 0, MP_MAPDB_MAX_CLIENTS, hi ) &&
					( hi == 0 || lo <= hi ) ) {
					target->minPlayers = lo;
					target->maxPlayers = hi;
				}
			} else if ( DbEquals( word, "weight" ) ) {
				int v = 100;
				if ( DbParseInt( arg, 1, 1000, v ) ) {
					target->weight = v;
				}
			} else if ( DbEquals( word, "inrotation" ) ) {
				int v = 1;
				if ( DbParseInt( arg, 0, 1, v ) ) {
					target->inRotation = ( v != 0 );
				}
			} else if ( DbEquals( word, "set" ) ) {
				if ( reader.Read( arg2, quoted ) ) {
					target->SetCustomSetting( arg, arg2 );
				}
			}
		}
		if ( target->maxPlayers > 0 && target->minPlayers > target->maxPlayers ) {
			target->minPlayers = target->maxPlayers;
		}
	}
	if ( reader.Failed() ) {
		if ( errorOut != NULL ) {
			DbCopy( errorOut, errorBytes, "mapdb.txt: malformed token or unterminated comment" );
		}
		return false;
	}
	return true;
}

void mpMapDatabase::SetActiveCycle( const mpMapCycle &cycle, const char *slug ) {
	activeCycle = cycle;
	DbCopy( activeCycleSlug, MP_MAPCYCLE_NAME_BYTES, slug != NULL ? slug : "" );
	if ( cycleCursor >= activeCycle.Count() ) {
		cycleCursor = -1;
	}
}

void mpMapDatabase::ClearActiveCycle( void ) {
	activeCycle.Clear();
	memset( activeCycleSlug, 0, sizeof( activeCycleSlug ) );
	cycleCursor = -1;
}

void mpMapDatabase::SetCycleCursor( int step ) {
	if ( step >= 0 && step < activeCycle.Count() ) {
		cycleCursor = step;
	} else {
		cycleCursor = -1;
	}
}

void mpMapDatabase::SyncCursorToMap( const char *currentMap ) {
	if ( activeCycle.Count() <= 0 || currentMap == NULL || currentMap[ 0 ] == '\0' ) {
		return;
	}
	char token[ MP_MAPCYCLE_TOKEN_BYTES ];
	if ( !mpMapCycle::NormalizeMapToken( currentMap, token ) ) {
		return;
	}
	const mpMapCycleEntry *cur = activeCycle.Entry( cycleCursor );
	if ( cur != NULL && cur->enabled && DbEquals( cur->map, token ) ) {
		return;
	}
	const int found = activeCycle.FindFirst( token, 0 );
	if ( found >= 0 ) {
		cycleCursor = found;
	}
}

void mpMapDatabase::RecordPlayed( const char *mapPath ) {
	char token[ MP_MAPCYCLE_TOKEN_BYTES ];
	if ( !mpMapCycle::NormalizeMapToken( mapPath, token ) ) {
		return;
	}
	if ( historyCount > 0 && DbEquals( history[ 0 ], token ) ) {
		return;
	}
	const int moveCount = ( historyCount < MP_MAPDB_MAX_HISTORY ) ? historyCount : ( MP_MAPDB_MAX_HISTORY - 1 );
	for ( int i = moveCount; i > 0; --i ) {
		DbCopy( history[ i ], MP_MAPCYCLE_TOKEN_BYTES, history[ i - 1 ] );
	}
	DbCopy( history[ 0 ], MP_MAPCYCLE_TOKEN_BYTES, token );
	if ( historyCount < MP_MAPDB_MAX_HISTORY ) {
		++historyCount;
	}
}

const char *mpMapDatabase::HistoryMap( int index ) const {
	return ( index >= 0 && index < historyCount ) ? history[ index ] : "";
}

bool mpMapDatabase::WasRecentlyPlayed( const char *mapPath, int window ) const {
	if ( window <= 0 || historyCount <= 0 ) {
		return false;
	}
	char token[ MP_MAPCYCLE_TOKEN_BYTES ];
	if ( !mpMapCycle::NormalizeMapToken( mapPath, token ) ) {
		return false;
	}
	const int limit = ( window < historyCount ) ? window : historyCount;
	for ( int i = 0; i < limit; ++i ) {
		if ( DbEquals( history[ i ], token ) ) {
			return true;
		}
	}
	return false;
}

bool mpMapDatabase::QueueAdd( int clientNum, const char *requester, const char *mapQuery,
	int activePlayers, uint32_t modeBit, bool respectBounds,
	char *resolvedOut, int resolvedBytes, char *reasonOut, int reasonBytes ) {
	if ( resolvedOut != NULL && resolvedBytes > 0 ) {
		resolvedOut[ 0 ] = '\0';
	}
	if ( reasonOut != NULL && reasonBytes > 0 ) {
		reasonOut[ 0 ] = '\0';
	}
	const int mapIdx = FindMap( mapQuery );
	if ( mapIdx < 0 ) {
		DbCopy( reasonOut, reasonBytes, "Unknown arena." );
		return false;
	}
	const mpMapEntry_t &entry = maps[ mapIdx ];
	if ( modeBit != 0u && ( entry.modeMask & modeBit ) == 0u ) {
		DbCopy( reasonOut, reasonBytes, "Arena does not support the active game mode." );
		return false;
	}
	if ( respectBounds && !entry.MatchesPlayerCount( activePlayers ) ) {
		DbCopy( reasonOut, reasonBytes, "Arena is outside the current player count bounds." );
		return false;
	}
	// Replace this client's existing request if they already queued a map.
	const int existingClient = ( clientNum >= 0 ) ? QueueIndexForClient( clientNum ) : -1;
	for ( int i = 0; i < queueCount; ++i ) {
		if ( i != existingClient && DbEquals( queue[ i ].map, entry.path ) ) {
			DbCopy( reasonOut, reasonBytes, "Arena is already in the queue." );
			return false;
		}
	}
	if ( existingClient >= 0 ) {
		DbCopy( queue[ existingClient ].map, MP_MAPCYCLE_TOKEN_BYTES, entry.path );
		DbCopy( queue[ existingClient ].requester, MP_MAPCYCLE_NAME_BYTES, requester != NULL ? requester : "" );
		DbCopy( resolvedOut, resolvedBytes, entry.path );
		return true;
	}
	if ( queueCount >= MP_MAPDB_MAX_QUEUE ) {
		DbCopy( reasonOut, reasonBytes, "The map queue is full." );
		return false;
	}
	queue[ queueCount ].Clear();
	DbCopy( queue[ queueCount ].map, MP_MAPCYCLE_TOKEN_BYTES, entry.path );
	DbCopy( queue[ queueCount ].requester, MP_MAPCYCLE_NAME_BYTES, requester != NULL ? requester : "" );
	queue[ queueCount ].clientNum = clientNum;
	++queueCount;
	DbCopy( resolvedOut, resolvedBytes, entry.path );
	return true;
}

bool mpMapDatabase::QueueRemoveClient( int clientNum ) {
	if ( clientNum < 0 ) {
		return false;
	}
	const int idx = QueueIndexForClient( clientNum );
	if ( idx < 0 ) {
		return false;
	}
	for ( int i = idx + 1; i < queueCount; ++i ) {
		queue[ i - 1 ] = queue[ i ];
	}
	--queueCount;
	queue[ queueCount ].Clear();
	return true;
}

void mpMapDatabase::QueueClear( void ) {
	for ( int i = 0; i < MP_MAPDB_MAX_QUEUE; ++i ) {
		queue[ i ].Clear();
	}
	queueCount = 0;
}

const mpMapQueueItem_t *mpMapDatabase::QueueItem( int index ) const {
	return ( index >= 0 && index < queueCount ) ? &queue[ index ] : NULL;
}

int mpMapDatabase::QueueIndexForClient( int clientNum ) const {
	if ( clientNum < 0 ) {
		return -1;
	}
	for ( int i = 0; i < queueCount; ++i ) {
		if ( queue[ i ].clientNum == clientNum ) {
			return i;
		}
	}
	return -1;
}

void mpMapDatabase::CanonicalizeGameType( const char *raw, char out[ MP_MAPCYCLE_MODE_BYTES ] ) {
	DbCopy( out, MP_MAPCYCLE_MODE_BYTES, "" );
	if ( raw == NULL || raw[ 0 ] == '\0' ) {
		return;
	}
	if ( DbEquals( raw, "Team DM" ) || DbEquals( raw, "tdm" ) || DbEquals( raw, "team deathmatch" ) || DbEquals( raw, "teamdm" ) ) {
		DbCopy( out, MP_MAPCYCLE_MODE_BYTES, "Team DM" );
	} else if ( DbEquals( raw, "deathmatch" ) || DbEquals( raw, "dm" ) || DbEquals( raw, "ffa" ) ) {
		DbCopy( out, MP_MAPCYCLE_MODE_BYTES, "deathmatch" );
	}
}

uint32_t mpMapDatabase::ModeBitFromGameType( const char *gameType ) {
	if ( gameType == NULL || gameType[ 0 ] == '\0' ) {
		return MP_MAPMODE_DM;
	}
	char canonical[ MP_MAPCYCLE_MODE_BYTES ];
	CanonicalizeGameType( gameType, canonical );
	if ( DbEquals( canonical, "Team DM" ) ) {
		return MP_MAPMODE_TDM;
	}
	return MP_MAPMODE_DM;
}

void mpMapDatabase::FillSelectionFromMap( const mpMapEntry_t &entry, mpMapSelection_t &out ) const {
	out.Clear();
	out.valid = true;
	DbCopy( out.map, MP_MAPCYCLE_TOKEN_BYTES, entry.path );
	DbCopy( out.displayName, MP_MAPDB_NAME_BYTES, entry.displayName );
	out.customSettingCount = entry.customSettingCount;
	for ( int i = 0; i < entry.customSettingCount && i < MP_MAPCYCLE_MAX_CUSTOM_SETTINGS; ++i ) {
		out.customSettings[ i ] = entry.customSettings[ i ];
	}
}

void mpMapDatabase::FillSelectionFromCycleStep( int stepIndex, mpMapSelection_t &out ) const {
	out.Clear();
	const mpMapCycleEntry *step = activeCycle.Entry( stepIndex );
	if ( step == NULL ) {
		return;
	}
	const int mapIdx = FindMap( step->map );
	if ( mapIdx >= 0 ) {
		FillSelectionFromMap( maps[ mapIdx ], out );
	} else {
		out.valid = true;
		DbCopy( out.map, MP_MAPCYCLE_TOKEN_BYTES, step->map );
		DbCopy( out.displayName, MP_MAPDB_NAME_BYTES, DbBasename( step->map ) );
	}
	CanonicalizeGameType( step->gameType, out.gameType );
	out.scoreLimit = step->scoreLimit;
	out.timeLimit = step->timeLimit;
	out.cycleStep = stepIndex;
	// Cycle step custom settings override or append onto mapdb custom settings.
	for ( int s = 0; s < step->customSettingCount; ++s ) {
		bool replaced = false;
		for ( int d = 0; d < out.customSettingCount; ++d ) {
			if ( DbEquals( out.customSettings[ d ].key, step->customSettings[ s ].key ) ) {
				out.customSettings[ d ] = step->customSettings[ s ];
				replaced = true;
				break;
			}
		}
		if ( !replaced && out.customSettingCount < MP_MAPCYCLE_MAX_CUSTOM_SETTINGS ) {
			out.customSettings[ out.customSettingCount++ ] = step->customSettings[ s ];
		}
	}
}

bool mpMapDatabase::StepMatchesBounds( const mpMapCycleEntry &step, const mpMapEntry_t *mapEntry, int players, bool respectBounds ) const {
	if ( !respectBounds || players <= 0 ) {
		return true;
	}
	const int minP = ( step.minPlayers > 0 ) ? step.minPlayers : ( mapEntry != NULL ? mapEntry->minPlayers : 0 );
	const int maxP = ( step.maxPlayers > 0 ) ? step.maxPlayers : ( mapEntry != NULL ? mapEntry->maxPlayers : 0 );
	if ( minP > 0 && players < minP ) {
		return false;
	}
	if ( maxP > 0 && players > maxP ) {
		return false;
	}
	return true;
}

int mpMapDatabase::NextCycleStep( const char *currentMap, int activePlayers, bool respectBounds,
	mpMapRotation_t rotation, uint32_t seed, bool /*advanceCursor*/ ) const {
	const int total = activeCycle.Count();
	if ( total <= 0 ) {
		return -1;
	}
	char curToken[ MP_MAPCYCLE_TOKEN_BYTES ];
	const bool hasCur = mpMapCycle::NormalizeMapToken( currentMap, curToken );
	const bool useBounds = respectBounds && activeCycle.RespectPlayerBounds();

	if ( rotation == MP_ROTATION_SHUFFLE ) {
		int eligible[ MP_MAPCYCLE_MAX_ENTRIES ];
		int eligibleCount = 0;
		for ( int pass = 0; pass < 3 && eligibleCount == 0; ++pass ) {
			const bool avoidRecent = ( pass == 0 );
			const bool checkBounds = ( pass < 2 ) ? useBounds : false;
			for ( int i = 0; i < total; ++i ) {
				const mpMapCycleEntry *step = activeCycle.Entry( i );
				if ( step == NULL || !step->enabled ) {
					continue;
				}
				const int mapIdx = FindMap( step->map );
				if ( mapCount > 0 && mapIdx < 0 ) {
					continue;
				}
				if ( hasCur && total > 1 && DbEquals( step->map, curToken ) && pass < 2 ) {
					continue;
				}
				if ( avoidRecent && WasRecentlyPlayed( step->map, 3 ) ) {
					continue;
				}
				if ( !StepMatchesBounds( *step, mapIdx >= 0 ? &maps[ mapIdx ] : NULL, activePlayers, checkBounds ) ) {
					continue;
				}
				eligible[ eligibleCount++ ] = i;
			}
		}
		if ( eligibleCount <= 0 ) {
			return -1;
		}
		uint32_t state = seed ^ DbHash( hasCur ? curToken : "", static_cast<uint32_t>( cycleCursor + 17 ) );
		return eligible[ DbNextRng( state ) % static_cast<uint32_t>( eligibleCount ) ];
	}

	// Sequential order starting after cycleCursor.
	const int start = ( cycleCursor >= 0 && cycleCursor < total ) ? ( ( cycleCursor + 1 ) % total ) : 0;
	for ( int pass = 0; pass < 2; ++pass ) {
		const bool checkBounds = ( pass == 0 ) ? useBounds : false;
		for ( int offset = 0; offset < total; ++offset ) {
			const int idx = ( start + offset ) % total;
			const mpMapCycleEntry *step = activeCycle.Entry( idx );
			if ( step == NULL || !step->enabled ) {
				continue;
			}
			const int mapIdx = FindMap( step->map );
			if ( mapCount > 0 && mapIdx < 0 ) {
				continue;
			}
			if ( !StepMatchesBounds( *step, mapIdx >= 0 ? &maps[ mapIdx ] : NULL, activePlayers, checkBounds ) ) {
				continue;
			}
			return idx;
		}
	}
	return -1;
}

int mpMapDatabase::NextPoolMap( const char *currentMap, int activePlayers, uint32_t modeBit,
	bool respectBounds, mpMapRotation_t rotation, uint32_t seed ) const {
	if ( mapCount <= 0 ) {
		return -1;
	}
	char curToken[ MP_MAPCYCLE_TOKEN_BYTES ];
	const bool hasCur = mpMapCycle::NormalizeMapToken( currentMap, curToken );
	const int curIdx = hasCur ? FindMap( curToken ) : -1;

	if ( rotation == MP_ROTATION_SHUFFLE ) {
		int candidates[ MP_MAPDB_MAX_MAPS ];
		int totalWeight = 0;
		int count = 0;
		for ( int pass = 0; pass < 3 && count == 0; ++pass ) {
			const bool avoidRecent = ( pass == 0 );
			const bool checkBounds = ( pass < 2 ) ? respectBounds : false;
			for ( int i = 0; i < mapCount; ++i ) {
				const mpMapEntry_t &m = maps[ i ];
				if ( !m.inRotation ) {
					continue;
				}
				if ( modeBit != 0u && ( m.modeMask & modeBit ) == 0u ) {
					continue;
				}
				if ( i == curIdx && mapCount > 1 && pass < 2 ) {
					continue;
				}
				if ( avoidRecent && WasRecentlyPlayed( m.path, 3 ) ) {
					continue;
				}
				if ( checkBounds && !m.MatchesPlayerCount( activePlayers ) ) {
					continue;
				}
				candidates[ count++ ] = i;
				totalWeight += ( m.weight > 0 ) ? m.weight : 1;
			}
		}
		if ( count <= 0 ) {
			return ( curIdx >= 0 ) ? curIdx : 0;
		}
		uint32_t state = seed ^ DbHash( hasCur ? curToken : "", static_cast<uint32_t>( historyCount + 31 ) );
		int roll = static_cast<int>( DbNextRng( state ) % static_cast<uint32_t>( totalWeight > 0 ? totalWeight : 1 ) );
		for ( int i = 0; i < count; ++i ) {
			const int w = ( maps[ candidates[ i ] ].weight > 0 ) ? maps[ candidates[ i ] ].weight : 1;
			if ( roll < w ) {
				return candidates[ i ];
			}
			roll -= w;
		}
		return candidates[ 0 ];
	}

	// Sequential order through discovered pool.
	const int start = ( curIdx >= 0 ) ? ( ( curIdx + 1 ) % mapCount ) : 0;
	for ( int pass = 0; pass < 2; ++pass ) {
		const bool checkBounds = ( pass == 0 ) ? respectBounds : false;
		for ( int offset = 0; offset < mapCount; ++offset ) {
			const int idx = ( start + offset ) % mapCount;
			const mpMapEntry_t &m = maps[ idx ];
			if ( !m.inRotation ) {
				continue;
			}
			if ( modeBit != 0u && ( m.modeMask & modeBit ) == 0u ) {
				continue;
			}
			if ( checkBounds && !m.MatchesPlayerCount( activePlayers ) ) {
				continue;
			}
			return idx;
		}
	}
	return ( curIdx >= 0 ) ? curIdx : 0;
}

mpMapSelection_t mpMapDatabase::PeekNext( const char *currentMap, int activePlayers, uint32_t modeBit,
	mpMapRotation_t rotation, bool respectBounds, uint32_t seed ) const {
	mpMapSelection_t out;
	out.Clear();

	// 1. Active end-of-match pick leader takes precedence while pick is open.
	if ( IsPickOpen() ) {
		const int winner = PickLeader();
		if ( winner >= 0 && winner < pick.count ) {
			const mpMapPickCandidate_t &cand = pick.candidates[ winner ];
			if ( cand.cycleStep >= 0 && cand.cycleStep < activeCycle.Count() ) {
				FillSelectionFromCycleStep( cand.cycleStep, out );
			} else {
				const int mapIdx = FindMap( cand.map );
				if ( mapIdx >= 0 ) {
					FillSelectionFromMap( maps[ mapIdx ], out );
				} else {
					out.valid = true;
					DbCopy( out.map, MP_MAPCYCLE_TOKEN_BYTES, cand.map );
					DbCopy( out.displayName, MP_MAPDB_NAME_BYTES, cand.displayName );
				}
				DbCopy( out.gameType, MP_MAPCYCLE_MODE_BYTES, cand.gameType );
				out.scoreLimit = cand.scoreLimit;
				out.timeLimit = cand.timeLimit;
			}
			out.fromPick = true;
			return out;
		}
	}

	// 2. Player-requested map queue.
	if ( queueCount > 0 ) {
		const int mapIdx = FindMap( queue[ 0 ].map );
		if ( mapIdx >= 0 ) {
			FillSelectionFromMap( maps[ mapIdx ], out );
		} else {
			out.valid = true;
			DbCopy( out.map, MP_MAPCYCLE_TOKEN_BYTES, queue[ 0 ].map );
			DbCopy( out.displayName, MP_MAPDB_NAME_BYTES, DbBasename( queue[ 0 ].map ) );
		}
		out.fromQueue = true;
		return out;
	}

	// 3. Same-map rotation returns current arena.
	if ( rotation == MP_ROTATION_OFF ) {
		const int curIdx = FindMap( currentMap );
		if ( curIdx >= 0 ) {
			FillSelectionFromMap( maps[ curIdx ], out );
		} else if ( currentMap != NULL && currentMap[ 0 ] != '\0' ) {
			char token[ MP_MAPCYCLE_TOKEN_BYTES ];
			if ( mpMapCycle::NormalizeMapToken( currentMap, token ) ) {
				out.valid = true;
				DbCopy( out.map, MP_MAPCYCLE_TOKEN_BYTES, token );
				DbCopy( out.displayName, MP_MAPDB_NAME_BYTES, DbBasename( token ) );
			}
		}
		return out;
	}

	// 4. Structured active cycle.
	if ( HasActiveCycle() ) {
		const int step = NextCycleStep( currentMap, activePlayers, respectBounds, rotation, seed, false );
		if ( step >= 0 ) {
			FillSelectionFromCycleStep( step, out );
			return out;
		}
	}

	// 5. Discovered map pool fallback.
	const int poolIdx = NextPoolMap( currentMap, activePlayers, modeBit, respectBounds, rotation, seed );
	if ( poolIdx >= 0 ) {
		FillSelectionFromMap( maps[ poolIdx ], out );
	}
	return out;
}

mpMapSelection_t mpMapDatabase::SelectNext( const char *currentMap, int activePlayers, uint32_t modeBit,
	mpMapRotation_t rotation, bool respectBounds, uint32_t seed ) {
	mpMapSelection_t out = PeekNext( currentMap, activePlayers, modeBit, rotation, respectBounds, seed );
	if ( !out.valid ) {
		return out;
	}
	if ( out.fromPick ) {
		if ( out.cycleStep >= 0 ) {
			cycleCursor = out.cycleStep;
		}
		// If the winning pick matched the head of the queue, consume it.
		if ( queueCount > 0 && DbEquals( queue[ 0 ].map, out.map ) ) {
			for ( int i = 1; i < queueCount; ++i ) {
				queue[ i - 1 ] = queue[ i ];
			}
			--queueCount;
			queue[ queueCount ].Clear();
		}
		pick.Clear();
		return out;
	}
	if ( out.fromQueue && queueCount > 0 ) {
		for ( int i = 1; i < queueCount; ++i ) {
			queue[ i - 1 ] = queue[ i ];
		}
		--queueCount;
		queue[ queueCount ].Clear();
		return out;
	}
	if ( out.cycleStep >= 0 ) {
		cycleCursor = out.cycleStep;
	}
	return out;
}

mpMapSelection_t mpMapDatabase::SelectRandom( const char *currentMap, int activePlayers, uint32_t modeBit,
	bool respectBounds, uint32_t seed ) const {
	mpMapSelection_t out;
	out.Clear();
	if ( HasActiveCycle() ) {
		const int step = NextCycleStep( currentMap, activePlayers, respectBounds, MP_ROTATION_SHUFFLE, seed, false );
		if ( step >= 0 ) {
			FillSelectionFromCycleStep( step, out );
			return out;
		}
	}
	const int poolIdx = NextPoolMap( currentMap, activePlayers, modeBit, respectBounds, MP_ROTATION_SHUFFLE, seed );
	if ( poolIdx >= 0 ) {
		FillSelectionFromMap( maps[ poolIdx ], out );
	}
	return out;
}

int mpMapDatabase::PickOpen( const char *currentMap, int activePlayers, uint32_t modeBit,
	mpMapRotation_t rotation, bool respectBounds, uint32_t seed ) {
	pick.Clear();
	pick.seed = ( seed != 0u ) ? seed : 0x517cc1b7u;

	char curToken[ MP_MAPCYCLE_TOKEN_BYTES ];
	const bool hasCur = mpMapCycle::NormalizeMapToken( currentMap, curToken );

	const auto alreadyPicked = [&]( const char *path ) -> bool {
		for ( int i = 0; i < pick.count; ++i ) {
			if ( DbEquals( pick.candidates[ i ].map, path ) ) {
				return true;
			}
		}
		return false;
	};

	const auto addCandidate = [&]( const mpMapSelection_t &sel ) -> bool {
		if ( !sel.valid || pick.count >= MP_MAPDB_PICK_CANDIDATES || alreadyPicked( sel.map ) ) {
			return false;
		}
		mpMapPickCandidate_t &cand = pick.candidates[ pick.count++ ];
		cand.Clear();
		DbCopy( cand.map, MP_MAPCYCLE_TOKEN_BYTES, sel.map );
		DbCopy( cand.displayName, MP_MAPDB_NAME_BYTES, sel.displayName );
		DbCopy( cand.gameType, MP_MAPCYCLE_MODE_BYTES, sel.gameType );
		cand.scoreLimit = sel.scoreLimit;
		cand.timeLimit = sel.timeLimit;
		cand.cycleStep = sel.cycleStep;
		return true;
	};

	// Candidate 0: scheduled next arena (queue, next cycle step, or next pool arena).
	const mpMapRotation_t effectiveRot = ( rotation == MP_ROTATION_OFF || rotation == MP_ROTATION_LEGACY )
		? MP_ROTATION_ORDER : rotation;
	const mpMapSelection_t scheduled = PeekNext( currentMap, activePlayers, modeBit, effectiveRot, respectBounds, pick.seed );
	if ( scheduled.valid && ( !hasCur || !DbEquals( scheduled.map, curToken ) || mapCount <= 2 ) ) {
		addCandidate( scheduled );
	}

	// Build additional distinct candidate pool: prefer active cycle steps first, then general pool.
	uint32_t rng = pick.seed ^ DbHash( hasCur ? curToken : "", static_cast<uint32_t>( historyCount + 97 ) );
	const bool useBounds = respectBounds && ( !HasActiveCycle() || activeCycle.RespectPlayerBounds() );

	if ( HasActiveCycle() && pick.count < MP_MAPDB_PICK_CANDIDATES ) {
		int stepPool[ MP_MAPCYCLE_MAX_ENTRIES ];
		int stepCount = 0;
		for ( int pass = 0; pass < 3 && pick.count < MP_MAPDB_PICK_CANDIDATES; ++pass ) {
			stepCount = 0;
			const bool avoidRecent = ( pass == 0 );
			const bool checkBounds = ( pass < 2 ) ? useBounds : false;
			for ( int i = 0; i < activeCycle.Count(); ++i ) {
				const mpMapCycleEntry *step = activeCycle.Entry( i );
				if ( step == NULL || !step->enabled ) {
					continue;
				}
				const int mapIdx = FindMap( step->map );
				if ( mapCount > 0 && mapIdx < 0 ) {
					continue;
				}
				if ( alreadyPicked( step->map ) ) {
					continue;
				}
				if ( hasCur && DbEquals( step->map, curToken ) && pass < 2 ) {
					continue;
				}
				if ( avoidRecent && WasRecentlyPlayed( step->map, 2 ) ) {
					continue;
				}
				if ( !StepMatchesBounds( *step, mapIdx >= 0 ? &maps[ mapIdx ] : NULL, activePlayers, checkBounds ) ) {
					continue;
				}
				stepPool[ stepCount++ ] = i;
			}
			for ( int i = stepCount - 1; i > 0; --i ) {
				const int j = static_cast<int>( DbNextRng( rng ) % static_cast<uint32_t>( i + 1 ) );
				const int tmp = stepPool[ i ];
				stepPool[ i ] = stepPool[ j ];
				stepPool[ j ] = tmp;
			}
			for ( int i = 0; i < stepCount && pick.count < MP_MAPDB_PICK_CANDIDATES; ++i ) {
				mpMapSelection_t sel;
				FillSelectionFromCycleStep( stepPool[ i ], sel );
				addCandidate( sel );
			}
		}
	}

	// Fill remaining slots from the discovered MP arena pool.
	if ( pick.count < MP_MAPDB_PICK_CANDIDATES && mapCount > 0 ) {
		int mapPool[ MP_MAPDB_MAX_MAPS ];
		for ( int pass = 0; pass < 4 && pick.count < MP_MAPDB_PICK_CANDIDATES; ++pass ) {
			int poolCount = 0;
			const bool avoidRecent = ( pass == 0 );
			const bool checkBounds = ( pass < 2 ) ? respectBounds : false;
			const bool avoidCurrent = ( pass < 3 );
			const bool requireInRot = ( pass < 2 );
			for ( int i = 0; i < mapCount; ++i ) {
				const mpMapEntry_t &m = maps[ i ];
				if ( requireInRot && !m.inRotation ) {
					continue;
				}
				if ( modeBit != 0u && ( m.modeMask & modeBit ) == 0u ) {
					continue;
				}
				if ( alreadyPicked( m.path ) ) {
					continue;
				}
				if ( avoidCurrent && hasCur && DbEquals( m.path, curToken ) ) {
					continue;
				}
				if ( avoidRecent && WasRecentlyPlayed( m.path, 2 ) ) {
					continue;
				}
				if ( checkBounds && !m.MatchesPlayerCount( activePlayers ) ) {
					continue;
				}
				mapPool[ poolCount++ ] = i;
			}
			for ( int i = poolCount - 1; i > 0; --i ) {
				const int j = static_cast<int>( DbNextRng( rng ) % static_cast<uint32_t>( i + 1 ) );
				const int tmp = mapPool[ i ];
				mapPool[ i ] = mapPool[ j ];
				mapPool[ j ] = tmp;
			}
			for ( int i = 0; i < poolCount && pick.count < MP_MAPDB_PICK_CANDIDATES; ++i ) {
				mpMapSelection_t sel;
				FillSelectionFromMap( maps[ mapPool[ i ] ], sel );
				addCandidate( sel );
			}
		}
	}

	if ( pick.count < 2 ) {
		pick.Clear();
		return 0;
	}
	pick.open = true;
	return pick.count;
}

bool mpMapDatabase::PickVote( int clientNum, int choice ) {
	if ( !IsPickOpen() || clientNum < 0 || clientNum >= MP_MAPDB_MAX_CLIENTS ) {
		return false;
	}
	if ( choice < 0 || choice >= pick.count ) {
		return false;
	}
	if ( pick.clientVotes[ clientNum ] == choice ) {
		return false;
	}
	pick.clientVotes[ clientNum ] = choice;
	return true;
}

bool mpMapDatabase::PickClearClient( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MP_MAPDB_MAX_CLIENTS ) {
		return false;
	}
	if ( pick.clientVotes[ clientNum ] < 0 ) {
		return false;
	}
	pick.clientVotes[ clientNum ] = -1;
	return true;
}

void mpMapDatabase::PickClose( void ) {
	pick.Clear();
}

int mpMapDatabase::PickVoteCount( int candidateIndex ) const {
	if ( !pick.open || candidateIndex < 0 || candidateIndex >= pick.count ) {
		return 0;
	}
	int votes = 0;
	for ( int c = 0; c < MP_MAPDB_MAX_CLIENTS; ++c ) {
		if ( pick.clientVotes[ c ] == candidateIndex ) {
			++votes;
		}
	}
	return votes;
}

int mpMapDatabase::PickClientVote( int clientNum ) const {
	if ( !pick.open || clientNum < 0 || clientNum >= MP_MAPDB_MAX_CLIENTS ) {
		return -1;
	}
	return pick.clientVotes[ clientNum ];
}

int mpMapDatabase::PickLeader( void ) const {
	if ( !IsPickOpen() ) {
		return -1;
	}
	int counts[ MP_MAPDB_PICK_CANDIDATES ];
	int bestVotes = 0;
	for ( int i = 0; i < pick.count; ++i ) {
		counts[ i ] = PickVoteCount( i );
		if ( counts[ i ] > bestVotes ) {
			bestVotes = counts[ i ];
		}
	}
	// If nobody voted, advance cleanly to candidate 0 (the scheduled next arena).
	if ( bestVotes == 0 ) {
		return 0;
	}
	int tied[ MP_MAPDB_PICK_CANDIDATES ];
	int tiedCount = 0;
	for ( int i = 0; i < pick.count; ++i ) {
		if ( counts[ i ] == bestVotes ) {
			tied[ tiedCount++ ] = i;
		}
	}
	if ( tiedCount == 1 ) {
		return tied[ 0 ];
	}
	uint32_t rng = pick.seed ^ 0x9e3779b9u;
	return tied[ DbNextRng( rng ) % static_cast<uint32_t>( tiedCount ) ];
}

bool mpMapDatabase::ValidateInvariants( void ) const {
	if ( mapCount < 0 || mapCount > MP_MAPDB_MAX_MAPS ) {
		return false;
	}
	if ( historyCount < 0 || historyCount > MP_MAPDB_MAX_HISTORY ) {
		return false;
	}
	if ( queueCount < 0 || queueCount > MP_MAPDB_MAX_QUEUE ) {
		return false;
	}
	if ( pick.count < 0 || pick.count > MP_MAPDB_PICK_CANDIDATES ) {
		return false;
	}
	if ( !activeCycle.ValidateInvariants() ) {
		return false;
	}
	for ( int i = 0; i < mapCount; ++i ) {
		if ( !mpMapCycle::IsSafeToken( maps[ i ].path ) ) {
			return false;
		}
		if ( maps[ i ].maxPlayers > 0 && maps[ i ].minPlayers > maps[ i ].maxPlayers ) {
			return false;
		}
	}
	for ( int c = 0; c < MP_MAPDB_MAX_CLIENTS; ++c ) {
		const int v = pick.clientVotes[ c ];
		if ( v < -1 || ( pick.open && v >= pick.count ) ) {
			return false;
		}
	}
	return true;
}
