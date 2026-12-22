//----------------------------------------------------------------
// MpMapHost.cpp
//
// openPR06: Prey game-module host adapter for multiplayer arena
// database, structured map cycles, player queue (mymap), and
// end-of-match 3-arena pick voting (mappick / g_mapPick).
//----------------------------------------------------------------

#include "../idlib/precompiled.h"
#pragma hdrstop

#include "Game_local.h"
#include "MpMapHost.h"

idCVar g_mapDatabase( "g_mapDatabase", "1", CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "enable multiplayer arena database and structured map cycling" );
idCVar g_mapRotation( "g_mapRotation", "1", CVAR_GAME | CVAR_ARCHIVE | CVAR_INTEGER, "multiplayer map rotation mode: 0=same map, 1=in order, 2=shuffle, 3=legacy script", 0, 3 );
idCVar g_mapCycleFile( "g_mapCycleFile", "", CVAR_GAME | CVAR_ARCHIVE, "active structured map cycle slug under mapcycles/ (without .cycle)" );
idCVar g_mapUsePlayerBounds( "g_mapUsePlayerBounds", "0", CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "filter multiplayer map rotation and picks by player count bounds" );
idCVar g_mapQueue( "g_mapQueue", "1", CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "allow players to request the next arena via mymap" );
idCVar g_mapPick( "g_mapPick", "1", CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "offer a 3-arena end-of-match vote during game review" );

idCVar si_mapCycle( "si_mapCycle", "", CVAR_GAME | CVAR_SERVERINFO, "active structured map cycle name" );
idCVar si_nextMap( "si_nextMap", "", CVAR_GAME | CVAR_SERVERINFO, "next scheduled multiplayer arena path" );
idCVar si_nextMapInfo( "si_nextMapInfo", "", CVAR_GAME | CVAR_SERVERINFO, "next scheduled arena rule summary" );
idCVar si_mapPick( "si_mapPick", "", CVAR_GAME | CVAR_SERVERINFO, "semicolon-delimited end-of-match arena vote candidates" );
idCVar si_mapPickMeta( "si_mapPickMeta", "", CVAR_GAME | CVAR_SERVERINFO, "semicolon-delimited end-of-match arena rule summaries" );
idCVar si_mapPickVotes( "si_mapPickVotes", "", CVAR_GAME | CVAR_SERVERINFO, "comma-delimited vote counts for end-of-match arena candidates" );
idCVar si_mapQueue( "si_mapQueue", "", CVAR_GAME | CVAR_SERVERINFO, "semicolon-delimited player-requested arena queue" );
idCVar si_mapQueueOpen( "si_mapQueueOpen", "1", CVAR_GAME | CVAR_SERVERINFO, "whether the player map queue is accepting requests" );
idCVar si_cycleMeta( "si_cycleMeta", "", CVAR_GAME | CVAR_SERVERINFO, "rotation mode, step progress and cycle title" );
idCVar si_cycleList( "si_cycleList", "", CVAR_GAME | CVAR_SERVERINFO, "semicolon-delimited arenas in the active rotation or cycle" );

/*
================
mpMapHost::mpMapHost
================
*/
mpMapHost::mpMapHost( void ) :
	initialized( false ),
	seedCounter( 1u ),
	hasPendingSelection( false ),
	hasBaseline( false ),
	baselineFragLimit( 0 ),
	baselineTimeLimit( 0 ),
	lastRotation( -1 ),
	lastQueueOpen( false ),
	lastUseBounds( false ),
	lastMapPick( false ),
	lastPlayerCount( -1 ),
	nextThinkCheckTime( 0 ),
	clientPickOpen( false ),
	clientPickChoice( -1 ),
	clientPickEndTime( 0 ),
	clientPickTotalMs( 0 ) {
	pendingSelection.Clear();
}

/*
================
mpMapHost::Init
================
*/
void mpMapHost::Init( void ) {
	if ( initialized ) {
		return;
	}
	initialized = true;
	db.Reset();
	hasPendingSelection = false;
	pendingSelection.Clear();
	hasBaseline = false;
	savedCustomCVars.Clear();
	clientPickOpen = false;
	clientPickChoice = -1;
	clientPickEndTime = 0;
	clientPickTotalMs = 0;
	ReloadDatabase( false );
}

/*
================
mpMapHost::Shutdown
================
*/
void mpMapHost::Shutdown( void ) {
	RevertStepRules();
	db.Reset();
	hasPendingSelection = false;
	pendingSelection.Clear();
	clientPickOpen = false;
	clientPickChoice = -1;
	clientPickEndTime = 0;
	clientPickTotalMs = 0;
	initialized = false;
}

/*
================
mpMapHost::RegisterCommands
================
*/
void mpMapHost::RegisterCommands( void ) {
	cmdSystem->AddCommand( "mymap", mpMapHost::MyMap_f, CMD_FL_GAME, "request the next multiplayer arena: mymap <arena | list | clear>" );
	cmdSystem->AddCommand( "mappick", mpMapHost::MapPick_f, CMD_FL_GAME, "vote for one of the end-of-match arena choices: mappick <1..3>" );
	cmdSystem->AddCommand( "mapdb", mpMapHost::MapDb_f, CMD_FL_GAME, "inspect or manage multiplayer map rotation: mapdb <status | list | next | reload | pick | cycle>" );
}

/*
================
mpMapHost::IsSafeStepCvar
================
*/
bool mpMapHost::IsSafeStepCvar( const char *name ) {
	if ( name == NULL || name[ 0 ] == '\0' ) {
		return false;
	}
	// Block sensitive or map-breaking CVars even if prefixed g_/si_.
	static const char *const blocked[] = {
		"g_password", "g_refPassword", "g_mapCycle", "g_mapCycleFile",
		"si_map", "si_name", "si_usePass", "si_pure", "si_mapPick",
		"si_mapPickVotes", "si_mapPickMeta", "si_nextMap", "si_nextMapInfo",
		"si_mapQueue", "si_mapQueueOpen", "si_cycleMeta", "si_cycleList", "si_mapCycle"
	};
	for ( int i = 0; i < static_cast<int>( sizeof( blocked ) / sizeof( blocked[ 0 ] ) ); ++i ) {
		if ( !idStr::Icmp( name, blocked[ i ] ) ) {
			return false;
		}
	}
	return ( !idStr::Icmpn( name, "g_", 2 ) || !idStr::Icmpn( name, "si_", 3 ) || !idStr::Icmpn( name, "bot_", 4 ) );
}

/*
================
mpMapHost::FormatStepSummary
================
*/
void mpMapHost::FormatStepSummary( const char *gameType, int scoreLimit, int timeLimit, idStr &out ) {
	out.Clear();
	if ( gameType != NULL && gameType[ 0 ] != '\0' ) {
		if ( !idStr::Icmp( gameType, "Team DM" ) ) {
			out = "Team DM";
		} else {
			out = "Deathmatch";
		}
	}
	if ( scoreLimit > 0 ) {
		if ( out.Length() > 0 ) {
			out += " - ";
		}
		out += va( "%d Frags", scoreLimit );
	}
	if ( timeLimit > 0 ) {
		if ( out.Length() > 0 ) {
			out += " - ";
		}
		out += va( "%dm", timeLimit );
	}
}

/*
================
mpMapHost::CountActivePlayers
================
*/
int mpMapHost::CountActivePlayers( void ) const {
	int players = 0;
	for ( int i = 0; i < gameLocal.numClients; ++i ) {
		idEntity *ent = gameLocal.entities[ i ];
		if ( ent != NULL && ent->IsType( idPlayer::Type ) ) {
			++players;
		}
	}
	return players;
}

/*
================
mpMapHost::ActiveModeBit
================
*/
uint32_t mpMapHost::ActiveModeBit( void ) const {
	const char *gt = gameLocal.serverInfo.GetString( "si_gameType", cvarSystem->GetCVarString( "si_gameType" ) );
	return mpMapDatabase::ModeBitFromGameType( gt );
}

/*
================
mpMapHost::ActiveRotation
================
*/
mpMapRotation_t mpMapHost::ActiveRotation( void ) const {
	if ( !g_mapDatabase.GetBool() ) {
		return g_runMapCycle.GetBool() ? MP_ROTATION_LEGACY : MP_ROTATION_OFF;
	}
	const int rot = idMath::ClampInt( MP_ROTATION_OFF, MP_ROTATION_LEGACY, g_mapRotation.GetInteger() );
	return static_cast<mpMapRotation_t>( rot );
}

/*
================
mpMapHost::NextSeed
================
*/
uint32_t mpMapHost::NextSeed( void ) {
	seedCounter = seedCounter * 1664525u + 1013904223u;
	return seedCounter ^ static_cast<uint32_t>( gameLocal.time + 0x9e3779b9u );
}

/*
================
mpMapHost::ResolveDisplayName
================
*/
idStr mpMapHost::ResolveDisplayName( const char *mapPath ) const {
	if ( mapPath == NULL || mapPath[ 0 ] == '\0' ) {
		return idStr();
	}
	const int idx = db.FindMap( mapPath );
	if ( idx >= 0 ) {
		return idStr( db.Map( idx )->displayName );
	}
	char token[ MP_MAPCYCLE_TOKEN_BYTES ];
	if ( mpMapCycle::NormalizeMapToken( mapPath, token ) ) {
		const char *base = strrchr( token, '/' );
		return idStr( base != NULL ? base + 1 : token );
	}
	return idStr( mapPath );
}

/*
================
mpMapHost::LoadStructuredCycle
================
*/
bool mpMapHost::LoadStructuredCycle( const char *slug ) {
	if ( slug == NULL || slug[ 0 ] == '\0' ) {
		db.ClearActiveCycle();
		return false;
	}
	char cleanSlug[ MP_MAPCYCLE_NAME_BYTES ];
	if ( !mpMapCycle::IsSafeSlug( slug ) ) {
		if ( !mpMapCycle::SanitizeSlug( slug, cleanSlug ) ) {
			db.ClearActiveCycle();
			return false;
		}
	} else {
		idStr::Copynz( cleanSlug, slug, sizeof( cleanSlug ) );
	}
	const idStr relPath = va( "%s/%s%s", MP_MAPCYCLE_DIR, cleanSlug, MP_MAPCYCLE_EXT );
	void *buffer = NULL;
	const int len = fileSystem->ReadFile( relPath.c_str(), &buffer, NULL );
	if ( len <= 0 || buffer == NULL ) {
		if ( buffer != NULL ) {
			fileSystem->FreeFile( buffer );
		}
		db.ClearActiveCycle();
		return false;
	}
	mpMapCycle parsed;
	mpMapCycleReport report;
	const bool ok = parsed.Parse( static_cast<const char *>( buffer ), len, report );
	fileSystem->FreeFile( buffer );
	if ( !ok ) {
		common->Warning( "MpMapHost: failed to parse '%s' (line %d): %s", relPath.c_str(), report.line, report.error );
		db.ClearActiveCycle();
		return false;
	}
	db.SetActiveCycle( parsed, cleanSlug );
	return parsed.EnabledCount() > 0;
}

/*
================
mpMapHost::ReloadDatabase
================
*/
void mpMapHost::ReloadDatabase( bool logSummary ) {
	const int prevCursor = db.CycleCursor();
	db.Reset();

	// Discover all Prey multiplayer maps without triggering media precache.
	const bool oldPrecache = cvarSystem->GetCVarBool( "com_precache" );
	cvarSystem->SetCVarBool( "com_precache", false );
	const int numMaps = fileSystem->GetNumMaps();
	for ( int i = 0; i < numMaps; ++i ) {
		const idDict *dict = fileSystem->GetMapDecl( i );
		if ( dict == NULL ) {
			continue;
		}
		uint32_t mask = 0u;
		if ( dict->GetBool( "Deathmatch" ) || dict->GetBool( "deathmatch" ) ) {
			mask |= MP_MAPMODE_DM;
		}
		if ( dict->GetBool( "Team DM" ) || dict->GetBool( "team dm" ) ) {
			mask |= MP_MAPMODE_TDM;
		}
		if ( mask == 0u ) {
			continue;
		}
#ifdef ID_DEMO_BUILD
		if ( !dict->GetBool( "indemo" ) ) {
			continue;
		}
#endif
		const char *path = dict->GetString( "path" );
		if ( path == NULL || path[ 0 ] == '\0' ) {
			continue;
		}
		const char *rawName = dict->GetString( "name" );
		idStr display = ( rawName != NULL && rawName[ 0 ] != '\0' )
			? common->GetLanguageDict()->GetString( rawName )
			: path;
		display.RemoveColors();
		db.RegisterMap( path, display.c_str(), mask );
	}
	cvarSystem->SetCVarBool( "com_precache", oldPrecache );

	// Optional mapdb.txt metadata overrides.
	void *overrideBuf = NULL;
	const int overrideLen = fileSystem->ReadFile( "mapdb.txt", &overrideBuf, NULL );
	if ( overrideLen > 0 && overrideBuf != NULL ) {
		char err[ 160 ];
		if ( !db.ParseOverrides( static_cast<const char *>( overrideBuf ), overrideLen, err, sizeof( err ) ) ) {
			common->Warning( "MpMapHost: %s", err );
		}
		fileSystem->FreeFile( overrideBuf );
	} else if ( overrideBuf != NULL ) {
		fileSystem->FreeFile( overrideBuf );
	}

	// Load structured .cycle playlist if configured.
	const idStr cycleSlug = g_mapCycleFile.GetString();
	lastCycleFile = cycleSlug;
	if ( cycleSlug.Length() > 0 ) {
		LoadStructuredCycle( cycleSlug.c_str() );
		if ( prevCursor >= 0 && prevCursor < db.ActiveCycle().Count() ) {
			db.SetCycleCursor( prevCursor );
		}
	}

	if ( logSummary ) {
		common->Printf( "mapdb: loaded %d arenas%s\n", db.MapCount(),
			db.HasActiveCycle() ? va( ", active cycle '%s' (%d steps)", db.ActiveCycleSlug(), db.ActiveCycle().Count() ) : "" );
	}
}

/*
================
mpMapHost::RevertStepRules
================
*/
void mpMapHost::RevertStepRules( void ) {
	if ( !hasBaseline ) {
		return;
	}
	if ( baselineGameType.Length() > 0 ) {
		cvarSystem->SetCVarString( "si_gameType", baselineGameType.c_str() );
	}
	cvarSystem->SetCVarInteger( "si_fragLimit", baselineFragLimit );
	cvarSystem->SetCVarInteger( "si_timeLimit", baselineTimeLimit );
	for ( int i = 0; i < savedCustomCVars.Num(); ++i ) {
		cvarSystem->SetCVarString( savedCustomCVars[ i ].name.c_str(), savedCustomCVars[ i ].value.c_str() );
	}
	savedCustomCVars.Clear();
	hasBaseline = false;
}

/*
================
mpMapHost::ApplySelectionRules
================
*/
void mpMapHost::ApplySelectionRules( const mpMapSelection_t &sel ) {
	RevertStepRules();

	const bool needsOverrides = ( sel.gameType[ 0 ] != '\0' || sel.scoreLimit >= 0 || sel.timeLimit >= 0 || sel.customSettingCount > 0 );
	if ( !needsOverrides ) {
		return;
	}

	// Capture current baseline CVars so future steps without overrides revert cleanly.
	hasBaseline = true;
	baselineGameType = cvarSystem->GetCVarString( "si_gameType" );
	baselineFragLimit = cvarSystem->GetCVarInteger( "si_fragLimit" );
	baselineTimeLimit = cvarSystem->GetCVarInteger( "si_timeLimit" );
	savedCustomCVars.Clear();

	if ( sel.gameType[ 0 ] != '\0' ) {
		char canonical[ MP_MAPCYCLE_MODE_BYTES ];
		mpMapDatabase::CanonicalizeGameType( sel.gameType, canonical );
		if ( canonical[ 0 ] != '\0' ) {
			cvarSystem->SetCVarString( "si_gameType", canonical );
		}
	}
	if ( sel.scoreLimit >= 0 ) {
		cvarSystem->SetCVarInteger( "si_fragLimit", sel.scoreLimit );
	}
	if ( sel.timeLimit >= 0 ) {
		cvarSystem->SetCVarInteger( "si_timeLimit", sel.timeLimit );
	}
	for ( int i = 0; i < sel.customSettingCount; ++i ) {
		const char *key = sel.customSettings[ i ].key;
		const char *val = sel.customSettings[ i ].value;
		if ( !IsSafeStepCvar( key ) ) {
			continue;
		}
		const idCVar *cv = cvarSystem->Find( key );
		if ( cv == NULL ) {
			continue;
		}
		savedCvar_t saved;
		saved.name = key;
		saved.value = cv->GetString();
		savedCustomCVars.Append( saved );
		cvarSystem->SetCVarString( key, val );
	}
}

/*
================
mpMapHost::ServerPrepareMap
Called by idAsyncServer::ExecuteMapChange right before rescanSI so per-map
or per-cycle-step settings are applied before serverInfo is latched.
================
*/
void mpMapHost::ServerPrepareMap( const char *nextMap ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		return;
	}
	if ( !initialized ) {
		Init();
	}
	// Reload cycle file if g_mapCycleFile changed before server start / map change.
	if ( lastCycleFile.Icmp( g_mapCycleFile.GetString() ) != 0 ) {
		ReloadDatabase( false );
	}

	char nextToken[ MP_MAPCYCLE_TOKEN_BYTES ];
	const bool hasNext = mpMapCycle::NormalizeMapToken( nextMap, nextToken );

	if ( hasPendingSelection && hasNext && !idStr::Icmp( pendingSelection.map, nextToken ) ) {
		ApplySelectionRules( pendingSelection );
		hasPendingSelection = false;
		pendingSelection.Clear();
		return;
	}

	hasPendingSelection = false;
	pendingSelection.Clear();

	// If changing directly to a map in the active cycle (e.g. initial server launch),
	// sync cursor and apply any step or mapdb overrides for that map.
	if ( hasNext ) {
		if ( db.HasActiveCycle() ) {
			db.SyncCursorToMap( nextToken );
			const int stepIdx = db.CycleCursor();
			const mpMapCycleEntry *step = db.ActiveCycle().Entry( stepIdx );
			if ( step != NULL && step->enabled && !idStr::Icmp( step->map, nextToken ) ) {
				mpMapSelection_t sel;
				sel.Clear();
				sel.valid = true;
				idStr::Copynz( sel.map, step->map, sizeof( sel.map ) );
				mpMapDatabase::CanonicalizeGameType( step->gameType, sel.gameType );
				sel.scoreLimit = step->scoreLimit;
				sel.timeLimit = step->timeLimit;
				sel.cycleStep = stepIdx;
				sel.customSettingCount = step->customSettingCount;
				for ( int i = 0; i < step->customSettingCount; ++i ) {
					sel.customSettings[ i ] = step->customSettings[ i ];
				}
				ApplySelectionRules( sel );
				return;
			}
		}
		const int mapIdx = db.FindMap( nextToken );
		if ( mapIdx >= 0 && db.Map( mapIdx )->customSettingCount > 0 ) {
			const mpMapEntry_t *m = db.Map( mapIdx );
			mpMapSelection_t sel;
			sel.Clear();
			sel.valid = true;
			idStr::Copynz( sel.map, m->path, sizeof( sel.map ) );
			sel.customSettingCount = m->customSettingCount;
			for ( int i = 0; i < m->customSettingCount; ++i ) {
				sel.customSettings[ i ] = m->customSettings[ i ];
			}
			ApplySelectionRules( sel );
			return;
		}
	}
	RevertStepRules();
}

/*
================
mpMapHost::ServerMapStarted
================
*/
void mpMapHost::ServerMapStarted( const char *mapName ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		return;
	}
	if ( !initialized ) {
		Init();
	}
	if ( lastCycleFile.Icmp( g_mapCycleFile.GetString() ) != 0 || db.MapCount() == 0 ) {
		ReloadDatabase( false );
	}
	db.PickClose();
	clientPickOpen = false;
	clientPickChoice = -1;
	clientPickEndTime = 0;
	clientPickTotalMs = 0;

	db.RecordPlayed( mapName );
	db.SyncCursorToMap( mapName );
	PublishServerInfo( true );
}

/*
================
mpMapHost::ClientMapStarted
================
*/
void mpMapHost::ClientMapStarted( void ) {
	if ( !initialized ) {
		Init();
	} else if ( db.MapCount() == 0 ) {
		ReloadDatabase( false );
	}
	clientPickOpen = false;
	clientPickChoice = -1;
	clientPickEndTime = 0;
	clientPickTotalMs = 0;
}

/*
================
mpMapHost::ServerMapShutdown
================
*/
void mpMapHost::ServerMapShutdown( void ) {
	db.PickClose();
	clientPickOpen = false;
	clientPickChoice = -1;
	clientPickEndTime = 0;
	clientPickTotalMs = 0;
}

/*
================
mpMapHost::ServerClientDisconnected
================
*/
void mpMapHost::ServerClientDisconnected( int clientNum ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		return;
	}
	bool changed = false;
	if ( db.QueueRemoveClient( clientNum ) ) {
		changed = true;
	}
	if ( db.PickClearClient( clientNum ) ) {
		changed = true;
	}
	if ( changed ) {
		PublishServerInfo( false );
	}
}

void mpMapHost::ServerClientInitialSync( int clientNum ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		return;
	}
	if ( db.IsPickOpen() ) {
		BroadcastPickState( clientNum );
	}
}

/*
================
mpMapHost::ServerThink
================
*/
void mpMapHost::ServerThink( void ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient || !initialized ) {
		return;
	}
	if ( gameLocal.time < nextThinkCheckTime ) {
		return;
	}
	nextThinkCheckTime = gameLocal.time + 500;

	bool dirty = false;
	const idStr currentCycleFile = g_mapCycleFile.GetString();
	if ( lastCycleFile.Icmp( currentCycleFile ) != 0 ) {
		ReloadDatabase( false );
		db.SyncCursorToMap( gameLocal.serverInfo.GetString( "si_map" ) );
		dirty = true;
	}
	const int rot = static_cast<int>( ActiveRotation() );
	const bool queueOpen = g_mapQueue.GetBool();
	const bool useBounds = g_mapUsePlayerBounds.GetBool();
	const bool mapPick = g_mapPick.GetBool();
	const int players = CountActivePlayers();
	if ( rot != lastRotation || queueOpen != lastQueueOpen || useBounds != lastUseBounds ||
		mapPick != lastMapPick || players != lastPlayerCount ) {
		lastRotation = rot;
		lastQueueOpen = queueOpen;
		lastUseBounds = useBounds;
		lastMapPick = mapPick;
		lastPlayerCount = players;
		dirty = true;
	}
	if ( dirty ) {
		PublishServerInfo( false );
	}
}

/*
================
mpMapHost::ServerMatchEnded
================
*/
void mpMapHost::ServerMatchEnded( int reviewDurationMs ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		return;
	}
	if ( !initialized ) {
		Init();
	}
	db.PickClose();
	clientPickOpen = false;
	clientPickChoice = -1;
	clientPickEndTime = 0;
	clientPickTotalMs = 0;

	if ( !g_mapPick.GetBool() ) {
		PublishServerInfo( true );
		BroadcastPickState( -1 );
		return;
	}

	const char *curMap = gameLocal.serverInfo.GetString( "si_map" );
	const int opened = db.PickOpen( curMap, CountActivePlayers(), ActiveModeBit(),
		ActiveRotation(), g_mapUsePlayerBounds.GetBool(), NextSeed() );
	if ( opened >= 2 ) {
		const int totalMs = Max( 2000, reviewDurationMs );
		clientPickOpen = true;
		clientPickChoice = -1;
		clientPickTotalMs = totalMs;
		clientPickEndTime = gameLocal.time + totalMs;

		const mpMapPickState_t &state = db.PickState();
		idStr banner = "Vote for next arena (1-3): ";
		for ( int i = 0; i < state.count; ++i ) {
			if ( i > 0 ) {
				banner += "  |  ";
			}
			banner += va( "[%d] %s", i + 1, state.candidates[ i ].displayName );
		}
		gameLocal.ServerSendChatMessage( -1, "Server", banner.c_str() );
	}

	PublishServerInfo( true );
	BroadcastPickState( -1 );
}

/*
================
mpMapHost::ServerAdvance
================
*/
bool mpMapHost::ServerAdvance( void ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		return false;
	}
	if ( !initialized ) {
		Init();
	}
	const char *curMap = gameLocal.serverInfo.GetString( "si_map" );
	const mpMapRotation_t rot = ActiveRotation();

	// If an end-of-match pick is open, always honor the pick winner.
	if ( !db.IsPickOpen() ) {
		if ( rot == MP_ROTATION_LEGACY ) {
			return false; // let idGameLocal::NextMap run legacy .scriptcfg
		}
		if ( rot == MP_ROTATION_OFF && db.QueueCount() == 0 ) {
			return true; // stay on same map
		}
	}

	const mpMapSelection_t chosen = db.SelectNext( curMap, CountActivePlayers(), ActiveModeBit(),
		rot, g_mapUsePlayerBounds.GetBool(), NextSeed() );

	clientPickOpen = false;
	clientPickChoice = -1;
	clientPickEndTime = 0;
	clientPickTotalMs = 0;

	if ( !chosen.valid || chosen.map[ 0 ] == '\0' ) {
		PublishServerInfo( true );
		BroadcastPickState( -1 );
		return true;
	}

	hasPendingSelection = true;
	pendingSelection = chosen;
	cvarSystem->SetCVarString( "si_map", chosen.map );

	// Also apply game type and limits immediately so serverMapRestart latches them cleanly.
	ApplySelectionRules( chosen );

	PublishServerInfo( true );
	BroadcastPickState( -1 );
	return true;
}

/*
================
mpMapHost::ServerSelectRandomMap
================
*/
bool mpMapHost::ServerSelectRandomMap( idStr &outMap ) {
	outMap.Clear();
	if ( !initialized ) {
		Init();
	}
	const char *curMap = gameLocal.serverInfo.GetString( "si_map" );
	const mpMapSelection_t sel = db.SelectRandom( curMap, CountActivePlayers(), ActiveModeBit(),
		g_mapUsePlayerBounds.GetBool(), NextSeed() );
	if ( !sel.valid || sel.map[ 0 ] == '\0' ) {
		return false;
	}
	outMap = sel.map;
	return true;
}

/*
================
mpMapHost::IsPickOpen
================
*/
bool mpMapHost::IsPickOpen( void ) const {
	if ( !gameLocal.isMultiplayer ) {
		return false;
	}
	if ( !gameLocal.isClient ) {
		return db.IsPickOpen();
	}
	if ( clientPickOpen ) {
		return true;
	}
	const char *pickList = gameLocal.serverInfo.GetString( "si_mapPick" );
	return ( pickList != NULL && strchr( pickList, ';' ) != NULL );
}

/*
================
mpMapHost::PublishServerInfo
================
*/
void mpMapHost::PublishServerInfo( bool force ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		return;
	}
	const char *curMap = gameLocal.serverInfo.GetString( "si_map" );
	const mpMapRotation_t rot = ActiveRotation();

	// Next scheduled arena preview.
	idStr nextPath, nextInfo;
	if ( rot == MP_ROTATION_LEGACY && !db.IsPickOpen() && db.QueueCount() == 0 ) {
		nextPath = "";
		nextInfo = g_mapCycle.GetString();
	} else {
		const mpMapSelection_t peek = db.PeekNext( curMap, CountActivePlayers(), ActiveModeBit(),
			rot, g_mapUsePlayerBounds.GetBool(), seedCounter );
		if ( peek.valid ) {
			nextPath = peek.map;
			FormatStepSummary( peek.gameType, peek.scoreLimit, peek.timeLimit, nextInfo );
			if ( peek.fromQueue ) {
				if ( nextInfo.Length() > 0 ) {
					nextInfo = idStr( "Queued - " ) + nextInfo;
				} else {
					nextInfo = "Queued";
				}
			}
		}
	}

	// End-of-match 3-arena pick candidates & votes.
	idStr pickPaths, pickMeta, pickVotes;
	if ( db.IsPickOpen() ) {
		const mpMapPickState_t &st = db.PickState();
		for ( int i = 0; i < st.count; ++i ) {
			if ( i > 0 ) {
				pickPaths += ";";
				pickMeta += ";";
				pickVotes += ",";
			}
			pickPaths += st.candidates[ i ].map;
			idStr stepMeta;
			FormatStepSummary( st.candidates[ i ].gameType, st.candidates[ i ].scoreLimit, st.candidates[ i ].timeLimit, stepMeta );
			if ( i == 0 && stepMeta.Length() == 0 ) {
				stepMeta = "Next in Rotation";
			}
			pickMeta += stepMeta;
			pickVotes += va( "%d", db.PickVoteCount( i ) );
		}
	}

	// Queue list.
	idStr queuePaths;
	for ( int i = 0; i < db.QueueCount(); ++i ) {
		if ( i > 0 ) {
			queuePaths += ";";
		}
		queuePaths += db.QueueItem( i )->map;
	}
	const idStr queueOpenStr = g_mapQueue.GetBool() ? "1" : "0";

	// Cycle metadata & map list.
	const char *cycleName = db.HasActiveCycle()
		? ( db.ActiveCycle().Title()[ 0 ] != '\0' ? db.ActiveCycle().Title() : db.ActiveCycleSlug() )
		: "";
	const int totalSteps = db.HasActiveCycle() ? db.ActiveCycle().EnabledCount() : db.MapCount();
	const int curStep = db.HasActiveCycle()
		? ( db.CycleCursor() >= 0 ? db.CycleCursor() + 1 : 1 )
		: ( db.FindMap( curMap ) >= 0 ? db.FindMap( curMap ) + 1 : 1 );
	const idStr cycleMetaStr = va( "%d|%d/%d|%d|%s", static_cast<int>( rot ), curStep, Max( 1, totalSteps ),
		g_mapPick.GetBool() ? 1 : 0, cycleName );

	idStr cycleListStr;
	if ( db.HasActiveCycle() ) {
		int emitted = 0;
		for ( int i = 0; i < db.ActiveCycle().Count() && emitted < 32; ++i ) {
			const mpMapCycleEntry *step = db.ActiveCycle().Entry( i );
			if ( step == NULL || !step->enabled ) {
				continue;
			}
			if ( emitted > 0 ) {
				cycleListStr += ";";
			}
			cycleListStr += step->map;
			++emitted;
		}
	}
	const idStr mapCycleSlugStr = db.HasActiveCycle() ? db.ActiveCycleSlug() : "";

	idStr changedList;
	auto updateSI = [&]( idCVar &cv, idStr &cache, const idStr &val ) {
		if ( force || cache.Cmp( val ) != 0 || idStr::Cmp( cv.GetString(), val.c_str() ) != 0 ) {
			cache = val;
			cv.SetString( val.c_str() );
			gameLocal.serverInfo.Set( cv.GetName(), val.c_str() );
			if ( changedList.Length() > 0 ) {
				changedList += " ";
			}
			changedList += cv.GetName();
		}
	};

	updateSI( si_mapCycle, pubMapCycle, mapCycleSlugStr );
	updateSI( si_nextMap, pubNextMap, nextPath );
	updateSI( si_nextMapInfo, pubNextMapInfo, nextInfo );
	updateSI( si_mapPick, pubMapPick, pickPaths );
	updateSI( si_mapPickMeta, pubMapPickMeta, pickMeta );
	updateSI( si_mapPickVotes, pubMapPickVotes, pickVotes );
	updateSI( si_mapQueue, pubMapQueue, queuePaths );
	updateSI( si_mapQueueOpen, pubMapQueueOpen, queueOpenStr );
	updateSI( si_cycleMeta, pubCycleMeta, cycleMetaStr );
	updateSI( si_cycleList, pubCycleList, cycleListStr );

	if ( changedList.Length() > 0 ) {
		cmdSystem->BufferCommandText( CMD_EXEC_NOW, va( "publishSI %s\n", changedList.c_str() ) );
	}
}

/*
================
mpMapHost::BroadcastPickState
================
*/
void mpMapHost::BroadcastPickState( int targetClient ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		return;
	}
	const bool open = db.IsPickOpen();
	auto sendTo = [&]( int c ) {
		if ( c == gameLocal.localClientNum ) {
			clientPickOpen = open;
			clientPickChoice = open ? db.PickClientVote( c ) : -1;
			return;
		}
		if ( c < 0 || c >= gameLocal.numClients ) {
			return;
		}
		idEntity *ent = gameLocal.entities[ c ];
		if ( ent == NULL || !ent->IsType( idPlayer::Type ) || ent->IsType( hhArtificialPlayer::Type ) ) {
			return;
		}
		idBitMsg outMsg;
		byte msgBuf[ 64 ];
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_MAPDB );
		outMsg.WriteByte( MAPDB_S2C_PICK_STATE );
		outMsg.WriteByte( open ? 1 : 0 );
		outMsg.WriteChar( static_cast<signed char>( open ? db.PickClientVote( c ) : -1 ) );
		outMsg.WriteLong( open ? clientPickEndTime : 0 );
		outMsg.WriteLong( open ? clientPickTotalMs : 0 );
		networkSystem->ServerSendReliableMessage( c, outMsg );
	};

	if ( targetClient >= 0 ) {
		sendTo( targetClient );
	} else {
		for ( int i = 0; i < gameLocal.numClients; ++i ) {
			sendTo( i );
		}
	}
}

/*
================
mpMapHost::ClientQueueMap
================
*/
void mpMapHost::ClientQueueMap( const char *mapArg ) {
	if ( !gameLocal.isMultiplayer ) {
		common->Printf( "mymap: only available in multiplayer\n" );
		return;
	}
	if ( mapArg == NULL || mapArg[ 0 ] == '\0' ) {
		return;
	}
	if ( gameLocal.isClient ) {
		idBitMsg outMsg;
		byte msgBuf[ 128 ];
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_MAPDB );
		outMsg.WriteByte( MAPDB_C2S_QUEUE_ADD );
		outMsg.WriteString( mapArg );
		networkSystem->ClientSendReliableMessage( outMsg );
		return;
	}
	HandleServerQueueAdd( gameLocal.localClientNum >= 0 ? gameLocal.localClientNum : 0, mapArg );
}

/*
================
mpMapHost::ClientQueueClear
================
*/
void mpMapHost::ClientQueueClear( void ) {
	if ( !gameLocal.isMultiplayer ) {
		return;
	}
	if ( gameLocal.isClient ) {
		idBitMsg outMsg;
		byte msgBuf[ 32 ];
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_MAPDB );
		outMsg.WriteByte( MAPDB_C2S_QUEUE_CLEAR );
		networkSystem->ClientSendReliableMessage( outMsg );
		return;
	}
	HandleServerQueueClear( gameLocal.localClientNum >= 0 ? gameLocal.localClientNum : 0 );
}

/*
================
mpMapHost::ClientPickVote
================
*/
void mpMapHost::ClientPickVote( int choiceIndex ) {
	if ( !gameLocal.isMultiplayer || choiceIndex < 0 || choiceIndex >= MP_MAPDB_PICK_CANDIDATES ) {
		return;
	}
	if ( gameLocal.isClient ) {
		clientPickChoice = choiceIndex;
		idBitMsg outMsg;
		byte msgBuf[ 32 ];
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_MAPDB );
		outMsg.WriteByte( MAPDB_C2S_PICK_VOTE );
		outMsg.WriteByte( static_cast<byte>( choiceIndex ) );
		networkSystem->ClientSendReliableMessage( outMsg );
		return;
	}
	if ( gameLocal.localClientNum >= 0 ) {
		HandleServerPickVote( gameLocal.localClientNum, choiceIndex );
	}
}

/*
================
mpMapHost::HandleServerQueueAdd
================
*/
void mpMapHost::HandleServerQueueAdd( int clientNum, const char *mapQuery ) {
	if ( !g_mapQueue.GetBool() ) {
		gameLocal.ServerSendChatMessage( clientNum, "Server", "Map requests (mymap) are disabled on this server." );
		return;
	}
	const char *requester = ( clientNum >= 0 && clientNum < MAX_CLIENTS )
		? gameLocal.userInfo[ clientNum ].GetString( "ui_name", "Player" )
		: "Console";
	char resolved[ MP_MAPCYCLE_TOKEN_BYTES ];
	char reason[ MP_MAPDB_REASON_BYTES ];
	if ( !db.QueueAdd( clientNum, requester, mapQuery, CountActivePlayers(), ActiveModeBit(),
		g_mapUsePlayerBounds.GetBool(), resolved, sizeof( resolved ), reason, sizeof( reason ) ) ) {
		gameLocal.ServerSendChatMessage( clientNum, "Server", va( "mymap: %s", reason ) );
		return;
	}
	const idStr display = ResolveDisplayName( resolved );
	gameLocal.ServerSendChatMessage( -1, "Server", va( "%s queued arena %s.", requester, display.c_str() ) );
	PublishServerInfo( false );
}

/*
================
mpMapHost::HandleServerQueueClear
================
*/
void mpMapHost::HandleServerQueueClear( int clientNum ) {
	if ( db.QueueRemoveClient( clientNum ) ) {
		gameLocal.ServerSendChatMessage( clientNum, "Server", "Removed your arena request from the queue." );
		PublishServerInfo( false );
	} else {
		gameLocal.ServerSendChatMessage( clientNum, "Server", "You do not have an arena in the queue." );
	}
}

/*
================
mpMapHost::HandleServerPickVote
================
*/
void mpMapHost::HandleServerPickVote( int clientNum, int choiceIndex ) {
	if ( !db.IsPickOpen() ) {
		return;
	}
	if ( choiceIndex < 0 || choiceIndex >= db.PickState().count ) {
		return;
	}
	if ( !db.PickVote( clientNum, choiceIndex ) ) {
		return;
	}
	if ( clientNum == gameLocal.localClientNum ) {
		clientPickChoice = choiceIndex;
	}
	const char *voter = ( clientNum >= 0 && clientNum < MAX_CLIENTS )
		? gameLocal.userInfo[ clientNum ].GetString( "ui_name", "Player" )
		: "Player";
	const mpMapPickCandidate_t &cand = db.PickState().candidates[ choiceIndex ];
	gameLocal.ServerSendChatMessage( -1, "Server", va( "%s voted for [%d] %s.", voter, choiceIndex + 1, cand.displayName ) );
	PublishServerInfo( false );
	BroadcastPickState( clientNum );
}

/*
================
mpMapHost::ServerReceiveMessage
================
*/
void mpMapHost::ServerReceiveMessage( int clientNum, const idBitMsg &msg ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		return;
	}
	const int op = msg.ReadByte();
	if ( msg.IsReadOverflowed() ) {
		return;
	}
	switch ( op ) {
		case MAPDB_C2S_QUEUE_ADD: {
			char mapArg[ 128 ];
			msg.ReadString( mapArg, sizeof( mapArg ) );
			if ( !msg.IsReadOverflowed() && mapArg[ 0 ] != '\0' ) {
				HandleServerQueueAdd( clientNum, mapArg );
			}
			break;
		}
		case MAPDB_C2S_QUEUE_CLEAR: {
			HandleServerQueueClear( clientNum );
			break;
		}
		case MAPDB_C2S_PICK_VOTE: {
			const int choice = msg.ReadByte();
			if ( !msg.IsReadOverflowed() ) {
				HandleServerPickVote( clientNum, choice );
			}
			break;
		}
		default:
			break;
	}
}

/*
================
mpMapHost::ClientReceiveMessage
================
*/
void mpMapHost::ClientReceiveMessage( const idBitMsg &msg ) {
	const int op = msg.ReadByte();
	if ( msg.IsReadOverflowed() ) {
		return;
	}
	if ( op == MAPDB_S2C_PICK_STATE ) {
		const bool open = ( msg.ReadByte() != 0 );
		const int choice = static_cast<int>( msg.ReadChar() );
		const int endTime = msg.ReadLong();
		const int totalMs = msg.ReadLong();
		if ( !msg.IsReadOverflowed() ) {
			clientPickOpen = open;
			clientPickChoice = open ? choice : -1;
			clientPickEndTime = open ? endTime : 0;
			clientPickTotalMs = open ? totalMs : 0;
		}
	}
}

static idStr StripLeadingModeLabel( const char *text ) {
	if ( text == NULL || text[ 0 ] == '\0' ) {
		return idStr();
	}
	idStr s = text;
	bool queued = false;
	if ( !idStr::Icmpn( s.c_str(), "Queued - ", 9 ) ) {
		queued = true;
		s = s.c_str() + 9;
	}
	if ( !idStr::Icmpn( s.c_str(), "Team DM - ", 10 ) ) {
		s = s.c_str() + 10;
	} else if ( !idStr::Icmp( s.c_str(), "Team DM" ) ) {
		s.Clear();
	} else if ( !idStr::Icmpn( s.c_str(), "Deathmatch - ", 13 ) ) {
		s = s.c_str() + 13;
	} else if ( !idStr::Icmp( s.c_str(), "Deathmatch" ) ) {
		s.Clear();
	}
	if ( queued ) {
		return s.Length() > 0 ? idStr( "Queued - " ) + s : idStr( "Queued" );
	}
	return s;
}

/*
================
mpMapHost::PublishRetainedEscapeState
================
*/
void mpMapHost::PublishRetainedEscapeState( idUserInterface *gui ) const {
	if ( gui == NULL || !gameLocal.isMultiplayer ) {
		return;
	}
	const idDict &si = gameLocal.serverInfo;
	const char *nextPath = si.GetString( "si_nextMap" );
	const char *nextInfo = si.GetString( "si_nextMapInfo" );
	const char *queueStr = si.GetString( "si_mapQueue" );
	const bool queueOpen = si.GetBool( "si_mapQueueOpen", "1" );
	const char *cycleMeta = si.GetString( "si_cycleMeta" );

	// Parse cycleMeta: "<rot>|<step/total>|<pick>|<cycleName>"
	int rot = 1;
	int pickOn = 1;
	idStr stepProg, cycleTitle;
	{
		idStrList parts;
		idStr::Split( cycleMeta, parts, '|' );
		if ( parts.Num() >= 1 ) {
			rot = atoi( parts[ 0 ].c_str() );
		}
		if ( parts.Num() >= 2 ) {
			stepProg = parts[ 1 ];
		}
		if ( parts.Num() >= 3 ) {
			pickOn = atoi( parts[ 2 ].c_str() );
		}
		if ( parts.Num() >= 4 ) {
			cycleTitle = parts[ 3 ];
		}
	}

	const char *rotName = ( rot == MP_ROTATION_OFF ) ? "Same Map"
		: ( rot == MP_ROTATION_SHUFFLE ) ? "Shuffle"
		: ( rot == MP_ROTATION_LEGACY ) ? "Legacy Script"
		: "In Order";

	idStr rotBadge = rotName;
	if ( stepProg.Length() > 0 && rot != MP_ROTATION_OFF && rot != MP_ROTATION_LEGACY ) {
		rotBadge += va( " - %s", stepProg.c_str() );
	}
	if ( pickOn != 0 ) {
		rotBadge += " - Arena Vote";
	}
	if ( cycleTitle.Length() > 0 ) {
		rotBadge = va( "%s (%s)", cycleTitle.c_str(), rotBadge.c_str() );
	}

	// Build human-readable queue summary.
	idStr queueDisplay;
	int queueItems = 0;
	if ( queueStr != NULL && queueStr[ 0 ] != '\0' ) {
		idStrList qParts;
		idStr::Split( queueStr, qParts, ';' );
		for ( int i = 0; i < qParts.Num(); ++i ) {
			if ( qParts[ i ].Length() == 0 ) {
				continue;
			}
			if ( queueItems > 0 ) {
				queueDisplay += ", ";
			}
			queueDisplay += ResolveDisplayName( qParts[ i ].c_str() );
			++queueItems;
		}
	}

	const idStr nextInfoRetained = StripLeadingModeLabel( nextInfo );
	gui->SetStateString( "mp.rot.next_path", nextPath );
	gui->SetStateString( "mp.rot.next_name", nextPath[ 0 ] != '\0' ? ResolveDisplayName( nextPath ).c_str() : ResolveDisplayName( si.GetString( "si_map" ) ).c_str() );
	gui->SetStateString( "mp.rot.next_info", nextInfoRetained.c_str() );
	gui->SetStateString( "mp.rot.badge", rotBadge.c_str() );
	gui->SetStateBool( "mp.rot.queue_open", queueOpen );
	gui->SetStateInt( "mp.rot.queue_count", queueItems );
	gui->SetStateString( "mp.rot.queue_text", queueItems > 0 ? queueDisplay.c_str() : "" );
	gui->SetStateBool( "mp.rot.has_my_queue", !gameLocal.isClient && db.QueueIndexForClient( gameLocal.localClientNum ) >= 0 );

	// Current server rules for Call Vote context subtitles.
	const int curTL = si.GetInt( "si_timeLimit" );
	const int curFL = si.GetInt( "si_fragLimit" );
	gui->SetStateInt( "mp.cur.timelimit", curTL );
	gui->SetStateInt( "mp.cur.fraglimit", curFL );
	gui->SetStateString( "mp.cur.timelimit_text", curTL > 0 ? va( "Current: %d min", curTL ) : "Current: Unlimited" );
	gui->SetStateString( "mp.cur.fraglimit_text", curFL > 0 ? va( "Current: %d frags", curFL ) : "Current: Unlimited" );
	const char *curMode = si.GetString( "si_gameType", "deathmatch" );
	const int curModeId = !idStr::Icmp( curMode, "Team DM" ) ? 2 : 1;
	int nextMode = 0;
	if ( nextInfo != NULL && idStr::FindText( nextInfo, "Team DM", false ) >= 0 ) {
		nextMode = 2;
	} else if ( nextInfo != NULL && idStr::FindText( nextInfo, "Deathmatch", false ) >= 0 ) {
		nextMode = 1;
	} else if ( rot != MP_ROTATION_LEGACY ) {
		nextMode = curModeId;
	}
	gui->SetStateInt( "mp.rot.next_mode", nextMode );
	gui->SetStateInt( "mp.cur.mode", curModeId );
	gui->SetStateString( "mp.cur.gametype", curModeId == 2 ? "Current: Team DM" : "Current: Deathmatch" );
}

/*
================
mpMapHost::PublishRetainedMapPickState
================
*/
void mpMapHost::PublishRetainedMapPickState( idUserInterface *gui ) const {
	if ( gui == NULL ) {
		return;
	}
	const bool open = IsPickOpen() && ( gameLocal.mpGame.GetGameState() == idMultiplayerGame::GAMEREVIEW );
	gui->SetStateBool( "mp.pick.open", open );
	if ( !open ) {
		gui->SetStateInt( "mp.pick.count", 0 );
		return;
	}

	const idDict &si = gameLocal.serverInfo;
	idStrList paths, metas, votes;
	idStr::Split( si.GetString( "si_mapPick" ), paths, ';' );
	idStr::Split( si.GetString( "si_mapPickMeta" ), metas, ';' );
	idStr::Split( si.GetString( "si_mapPickVotes" ), votes, ',' );

	const int count = Min( MP_MAPDB_PICK_CANDIDATES, paths.Num() );
	int bestVotes = 0;
	int voteNums[ MP_MAPDB_PICK_CANDIDATES ] = { 0, 0, 0 };
	for ( int i = 0; i < count; ++i ) {
		voteNums[ i ] = ( i < votes.Num() ) ? Max( 0, atoi( votes[ i ].c_str() ) ) : 0;
		if ( voteNums[ i ] > bestVotes ) {
			bestVotes = voteNums[ i ];
		}
	}

	gui->SetStateInt( "mp.pick.count", count );
	gui->SetStateInt( "mp.pick.mine", clientPickChoice );
	const int curModeId = !idStr::Icmp( si.GetString( "si_gameType", "deathmatch" ), "Team DM" ) ? 2 : 1;

	for ( int i = 0; i < MP_MAPDB_PICK_CANDIDATES; ++i ) {
		if ( i < count ) {
			const idStr &path = paths[ i ];
			const idStr display = ResolveDisplayName( path.c_str() );
			const char *meta = ( i < metas.Num() ) ? metas[ i ].c_str() : "";
			int pickMode = curModeId;
			if ( idStr::FindText( meta, "Team DM", false ) >= 0 ) {
				pickMode = 2;
			} else if ( idStr::FindText( meta, "Deathmatch", false ) >= 0 ) {
				pickMode = 1;
			}
			const idStr pickMetaRetained = StripLeadingModeLabel( meta );
			char shot[ MAX_STRING_CHARS ];
			fileSystem->FindMapScreenshot( path.c_str(), shot, sizeof( shot ) );
			gui->SetStateString( va( "mp.pick%d.path", i ), path.c_str() );
			gui->SetStateString( va( "mp.pick%d.name", i ), display.c_str() );
			gui->SetStateString( va( "mp.pick%d.meta", i ), pickMetaRetained.c_str() );
			gui->SetStateInt( va( "mp.pick%d.mode", i ), pickMode );
			gui->SetStateString( va( "mp.pick%d.shot", i ), shot );
			gui->SetStateString( va( "mp.pick%d.key", i ), va( "%d", i + 1 ) );
			gui->SetStateInt( va( "mp.pick%d.votes", i ), voteNums[ i ] );
			gui->SetStateString( va( "mp.pick%d.votes_text", i ),
				voteNums[ i ] == 1 ? "1 Vote" : va( "%d Votes", voteNums[ i ] ) );
			gui->SetStateBool( va( "mp.pick%d.leading", i ), bestVotes > 0 && voteNums[ i ] == bestVotes );
		} else {
			gui->SetStateString( va( "mp.pick%d.path", i ), "" );
			gui->SetStateString( va( "mp.pick%d.name", i ), "" );
			gui->SetStateString( va( "mp.pick%d.meta", i ), "" );
			gui->SetStateInt( va( "mp.pick%d.mode", i ), 0 );
			gui->SetStateString( va( "mp.pick%d.shot", i ), "" );
			gui->SetStateString( va( "mp.pick%d.key", i ), "" );
			gui->SetStateInt( va( "mp.pick%d.votes", i ), 0 );
			gui->SetStateString( va( "mp.pick%d.votes_text", i ), "" );
			gui->SetStateBool( va( "mp.pick%d.leading", i ), false );
		}
	}

	// Countdown timer.
	int remainMs = 0;
	int totalMs = Max( 1000, clientPickTotalMs > 0 ? clientPickTotalMs : cvarSystem->GetCVarInteger( "g_gameReviewPause" ) * 1000 );
	if ( clientPickEndTime > 0 ) {
		remainMs = Max( 0, clientPickEndTime - gameLocal.time );
	}
	const int remainSec = ( remainMs + 999 ) / 1000;
	const float frac = idMath::ClampFloat( 0.0f, 1.0f, static_cast<float>( remainMs ) / static_cast<float>( totalMs ) );
	gui->SetStateInt( "mp.pick.seconds", remainSec );
	gui->SetStateString( "mp.pick.timer", va( "%ds", remainSec ) );
	gui->SetStateFloat( "mp.pick.progress", frac );
}

/*
================
mpMapHost::MyMap_f
================
*/
void mpMapHost::MyMap_f( const idCmdArgs &args ) {
	if ( !gameLocal.isMultiplayer ) {
		common->Printf( "mymap: only available in multiplayer\n" );
		return;
	}
	if ( args.Argc() < 2 || !idStr::Icmp( args.Argv( 1 ), "list" ) ) {
		const mpMapDatabase &db = gameLocal.mpMapHost.Database();
		common->Printf( "Available arenas (%d):\n", db.MapCount() );
		for ( int i = 0; i < db.MapCount(); ++i ) {
			const mpMapEntry_t *m = db.Map( i );
			common->Printf( "  %-24s  %s\n", m->path, m->displayName );
		}
		if ( gameLocal.serverInfo.GetString( "si_mapQueue" )[ 0 ] != '\0' ) {
			common->Printf( "Queued: %s\n", gameLocal.serverInfo.GetString( "si_mapQueue" ) );
		}
		return;
	}
	if ( !idStr::Icmp( args.Argv( 1 ), "clear" ) ) {
		gameLocal.mpMapHost.ClientQueueClear();
		return;
	}
	gameLocal.mpMapHost.ClientQueueMap( args.Argv( 1 ) );
}

/*
================
mpMapHost::MapPick_f
================
*/
void mpMapHost::MapPick_f( const idCmdArgs &args ) {
	if ( !gameLocal.isMultiplayer ) {
		common->Printf( "mappick: only available in multiplayer\n" );
		return;
	}
	if ( !gameLocal.mpMapHost.IsPickOpen() ) {
		common->Printf( "mappick: no end-of-match arena vote is currently open\n" );
		return;
	}
	if ( args.Argc() < 2 ) {
		common->Printf( "usage: mappick <1..3>\n" );
		common->Printf( "candidates: %s (votes: %s)\n",
			gameLocal.serverInfo.GetString( "si_mapPick" ),
			gameLocal.serverInfo.GetString( "si_mapPickVotes" ) );
		return;
	}
	const int choice = atoi( args.Argv( 1 ) );
	if ( choice < 1 || choice > MP_MAPDB_PICK_CANDIDATES ) {
		common->Printf( "mappick: pick a number from 1 to %d\n", MP_MAPDB_PICK_CANDIDATES );
		return;
	}
	gameLocal.mpMapHost.ClientPickVote( choice - 1 );
}

/*
================
mpMapHost::MapDb_f
================
*/
void mpMapHost::MapDb_f( const idCmdArgs &args ) {
	if ( !gameLocal.isMultiplayer ) {
		common->Printf( "mapdb: only available in multiplayer\n" );
		return;
	}
	const char *sub = ( args.Argc() >= 2 ) ? args.Argv( 1 ) : "status";
	if ( !idStr::Icmp( sub, "reload" ) ) {
		if ( gameLocal.isClient ) {
			common->Printf( "mapdb: reload is server-only\n" );
			return;
		}
		gameLocal.mpMapHost.ReloadDatabase( true );
		gameLocal.mpMapHost.PublishServerInfo( true );
		return;
	}
	if ( !idStr::Icmp( sub, "list" ) ) {
		const mpMapDatabase &db = gameLocal.mpMapHost.Database();
		common->Printf( "mapdb arenas (%d):\n", db.MapCount() );
		for ( int i = 0; i < db.MapCount(); ++i ) {
			const mpMapEntry_t *m = db.Map( i );
			common->Printf( "  %2d. %-24s  %-22s  players=%d..%d  weight=%d  rot=%d\n",
				i + 1, m->path, m->displayName, m->minPlayers, m->maxPlayers, m->weight, m->inRotation ? 1 : 0 );
		}
		return;
	}
	if ( !idStr::Icmp( sub, "cycle" ) ) {
		const mpMapDatabase &db = gameLocal.mpMapHost.Database();
		if ( !db.HasActiveCycle() ) {
			common->Printf( "mapdb: no structured .cycle loaded (using discovered pool)\n" );
			return;
		}
		common->Printf( "Active cycle '%s' (%s, %d steps, cursor=%d):\n",
			db.ActiveCycleSlug(), db.ActiveCycle().Title(), db.ActiveCycle().Count(), db.CycleCursor() );
		for ( int i = 0; i < db.ActiveCycle().Count(); ++i ) {
			const mpMapCycleEntry *step = db.ActiveCycle().Entry( i );
			idStr summary;
			FormatStepSummary( step->gameType, step->scoreLimit, step->timeLimit, summary );
			common->Printf( "  %s%2d. %-24s  %s%s\n",
				( i == db.CycleCursor() ) ? "*" : " ",
				i + 1, step->map,
				summary.Length() > 0 ? summary.c_str() : "(inherit)",
				step->enabled ? "" : " [disabled]" );
		}
		return;
	}
	if ( !idStr::Icmp( sub, "next" ) ) {
		if ( gameLocal.isClient ) {
			common->Printf( "mapdb: next is server-only\n" );
			return;
		}
		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "serverNextMap\n" );
		return;
	}
	if ( !idStr::Icmp( sub, "pick" ) ) {
		if ( gameLocal.isClient ) {
			common->Printf( "mapdb: pick is server-only\n" );
			return;
		}
		const int pauseSec = Max( 5, cvarSystem->GetCVarInteger( "g_gameReviewPause" ) );
		gameLocal.mpMapHost.ServerMatchEnded( pauseSec * 1000 );
		common->Printf( "mapdb: opened arena pick: %s\n", gameLocal.serverInfo.GetString( "si_mapPick" ) );
		return;
	}
	common->Printf( "mapdb status: arenas=%d rotation=%d cycle='%s' next='%s' queue='%s' pick='%s' votes='%s'\n",
		gameLocal.mpMapHost.Database().MapCount(),
		g_mapRotation.GetInteger(),
		gameLocal.serverInfo.GetString( "si_mapCycle" ),
		gameLocal.serverInfo.GetString( "si_nextMap" ),
		gameLocal.serverInfo.GetString( "si_mapQueue" ),
		gameLocal.serverInfo.GetString( "si_mapPick" ),
		gameLocal.serverInfo.GetString( "si_mapPickVotes" ) );
}
