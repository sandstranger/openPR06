//----------------------------------------------------------------
// MpMapHost.h
//
// openPR06: Prey game-module host adapter for multiplayer arena
// database, structured map cycles, player queue (mymap), and
// end-of-match 3-arena pick voting (mappick / g_mapPick).
//----------------------------------------------------------------

#ifndef __GAME_MPMAPHOST_H__
#define __GAME_MPMAPHOST_H__

#include "MpMapDatabase.h"

enum mpMapDbNetOp_t {
	// Client -> Server
	MAPDB_C2S_QUEUE_ADD		= 1,
	MAPDB_C2S_QUEUE_CLEAR	= 2,
	MAPDB_C2S_PICK_VOTE		= 3,

	// Server -> Client
	MAPDB_S2C_PICK_STATE	= 16
};

extern idCVar	g_mapDatabase;
extern idCVar	g_mapRotation;
extern idCVar	g_mapCycleFile;
extern idCVar	g_mapUsePlayerBounds;
extern idCVar	g_mapQueue;
extern idCVar	g_mapPick;

extern idCVar	si_mapCycle;
extern idCVar	si_nextMap;
extern idCVar	si_nextMapInfo;
extern idCVar	si_mapPick;
extern idCVar	si_mapPickMeta;
extern idCVar	si_mapPickVotes;
extern idCVar	si_mapQueue;
extern idCVar	si_mapQueueOpen;
extern idCVar	si_cycleMeta;
extern idCVar	si_cycleList;

class mpMapHost {
public:
	mpMapHost( void );

	void					Init( void );
	void					Shutdown( void );
	static void				RegisterCommands( void );

	void					ReloadDatabase( bool logSummary = false );
	void					ServerPrepareMap( const char *nextMap );
	void					ServerMapStarted( const char *mapName );
	void					ClientMapStarted( void );
	void					ServerMapShutdown( void );
	void					ServerClientDisconnected( int clientNum );
	void					ServerClientInitialSync( int clientNum );
	void					ServerThink( void );
	void					ServerMatchEnded( int reviewDurationMs );
	bool					ServerAdvance( void );
	bool					ServerSelectRandomMap( idStr &outMap );

	bool					IsPickOpen( void ) const;
	int						LocalPickChoice( void ) const { return clientPickChoice; }
	int						PickReviewEndTime( void ) const { return clientPickEndTime; }
	int						PickReviewTotalMs( void ) const { return clientPickTotalMs; }

	void					ClientQueueMap( const char *mapArg );
	void					ClientQueueClear( void );
	void					ClientPickVote( int choiceIndex );

	void					ServerReceiveMessage( int clientNum, const idBitMsg &msg );
	void					ClientReceiveMessage( const idBitMsg &msg );

	void					PublishRetainedEscapeState( idUserInterface *gui ) const;
	void					PublishRetainedMapPickState( idUserInterface *gui ) const;

	const mpMapDatabase &	Database( void ) const { return db; }
	idStr					ResolveDisplayName( const char *mapPath ) const;

private:
	struct savedCvar_t {
		idStr	name;
		idStr	value;
	};

	static bool				IsSafeStepCvar( const char *name );
	static void				FormatStepSummary( const char *gameType, int scoreLimit, int timeLimit, idStr &out );

	int						CountActivePlayers( void ) const;
	uint32_t				ActiveModeBit( void ) const;
	mpMapRotation_t			ActiveRotation( void ) const;
	uint32_t				NextSeed( void );

	bool					LoadStructuredCycle( const char *slug );
	void					ApplySelectionRules( const mpMapSelection_t &sel );
	void					RevertStepRules( void );
	void					PublishServerInfo( bool force );
	void					BroadcastPickState( int targetClient = -1 );

	void					HandleServerQueueAdd( int clientNum, const char *mapQuery );
	void					HandleServerQueueClear( int clientNum );
	void					HandleServerPickVote( int clientNum, int choiceIndex );

	static void				MyMap_f( const idCmdArgs &args );
	static void				MapPick_f( const idCmdArgs &args );
	static void				MapDb_f( const idCmdArgs &args );

	mpMapDatabase			db;
	bool					initialized;
	uint32_t				seedCounter;

	// Pending step selection carried from ServerAdvance -> ServerPrepareMap.
	bool					hasPendingSelection;
	mpMapSelection_t		pendingSelection;

	// Saved baseline CVars restored before applying another step's overrides.
	bool					hasBaseline;
	idStr					baselineGameType;
	int						baselineFragLimit;
	int						baselineTimeLimit;
	idList<savedCvar_t>		savedCustomCVars;

	// Server change tracking so ServerThink publishes only on state changes.
	idStr					lastCycleFile;
	int						lastRotation;
	bool					lastQueueOpen;
	bool					lastUseBounds;
	bool					lastMapPick;
	int						lastPlayerCount;
	int						nextThinkCheckTime;

	// Cached server info strings to avoid redundant publishSI calls.
	idStr					pubNextMap;
	idStr					pubNextMapInfo;
	idStr					pubMapPick;
	idStr					pubMapPickMeta;
	idStr					pubMapPickVotes;
	idStr					pubMapQueue;
	idStr					pubMapQueueOpen;
	idStr					pubCycleMeta;
	idStr					pubCycleList;
	idStr					pubMapCycle;

	// Client-side (and listen-host local) mirror of active pick timing & vote.
	bool					clientPickOpen;
	int						clientPickChoice;
	int						clientPickEndTime;
	int						clientPickTotalMs;
};

#endif // __GAME_MPMAPHOST_H__
