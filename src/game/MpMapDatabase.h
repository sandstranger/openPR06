//----------------------------------------------------------------
// MpMapDatabase.h
//
// openPR06: Prey-native multiplayer arena database, structured map
// cycling, player map queue (mymap), and end-of-match 3-arena pick
// voting core. Zero engine/game dependencies for standalone testing.
//----------------------------------------------------------------

#ifndef __GAME_MPMAPDATABASE_H__
#define __GAME_MPMAPDATABASE_H__

#include "../idlib/MapCycle.h"

static const int MP_MAPDB_MAX_MAPS			= 64;
static const int MP_MAPDB_MAX_HISTORY		= 16;
static const int MP_MAPDB_MAX_QUEUE			= 16;
static const int MP_MAPDB_MAX_CLIENTS		= 32;
static const int MP_MAPDB_PICK_CANDIDATES	= 3;
static const int MP_MAPDB_NAME_BYTES		= 64;
static const int MP_MAPDB_REASON_BYTES		= 160;

static const uint32_t MP_MAPMODE_DM			= ( 1u << 0 );
static const uint32_t MP_MAPMODE_TDM		= ( 1u << 1 );
static const uint32_t MP_MAPMODE_ALL		= ( MP_MAPMODE_DM | MP_MAPMODE_TDM );

enum mpMapRotation_t {
	MP_ROTATION_OFF		= 0,	// stay on current arena
	MP_ROTATION_ORDER	= 1,	// advance through active cycle or discovered pool in order
	MP_ROTATION_SHUFFLE	= 2,	// weighted/non-repeating random pick from active cycle or pool
	MP_ROTATION_LEGACY	= 3		// run legacy g_mapCycle .scriptcfg
};

struct mpMapEntry_t {
	char						path[ MP_MAPCYCLE_TOKEN_BYTES ];
	char						displayName[ MP_MAPDB_NAME_BYTES ];
	int							minPlayers;
	int							maxPlayers;
	int							weight;
	uint32_t					modeMask;
	bool						inRotation;
	mpMapCycleCustomSetting		customSettings[ MP_MAPCYCLE_MAX_CUSTOM_SETTINGS ];
	int							customSettingCount;

	void	Clear( void );
	bool	MatchesPlayerCount( int players ) const;
	bool	SetCustomSetting( const char *key, const char *value );
};

struct mpMapQueueItem_t {
	char	map[ MP_MAPCYCLE_TOKEN_BYTES ];
	char	requester[ MP_MAPCYCLE_NAME_BYTES ];
	int		clientNum;

	void	Clear( void );
};

struct mpMapPickCandidate_t {
	char	map[ MP_MAPCYCLE_TOKEN_BYTES ];
	char	displayName[ MP_MAPDB_NAME_BYTES ];
	char	gameType[ MP_MAPCYCLE_MODE_BYTES ];
	int		scoreLimit;		// -1 = inherit
	int		timeLimit;		// -1 = inherit
	int		cycleStep;		// -1 = pool/queue map, >= 0 = index in activeCycle

	void	Clear( void );
};

struct mpMapPickState_t {
	bool					open;
	int						count;
	mpMapPickCandidate_t	candidates[ MP_MAPDB_PICK_CANDIDATES ];
	int						clientVotes[ MP_MAPDB_MAX_CLIENTS ];
	uint32_t				seed;

	void	Clear( void );
};

struct mpMapSelection_t {
	bool						valid;
	char						map[ MP_MAPCYCLE_TOKEN_BYTES ];
	char						displayName[ MP_MAPDB_NAME_BYTES ];
	char						gameType[ MP_MAPCYCLE_MODE_BYTES ];
	int							scoreLimit;		// -1 = inherit
	int							timeLimit;		// -1 = inherit
	int							cycleStep;		// -1 = not from cycle step
	bool						fromQueue;
	bool						fromPick;
	mpMapCycleCustomSetting		customSettings[ MP_MAPCYCLE_MAX_CUSTOM_SETTINGS ];
	int							customSettingCount;

	void	Clear( void );
};

class mpMapDatabase {
public:
	mpMapDatabase( void );

	void						Reset( void );
	void						ClearOverrides( void );

	int							RegisterMap( const char *path, const char *displayName, uint32_t modeMask );
	int							MapCount( void ) const { return mapCount; }
	const mpMapEntry_t *		Map( int index ) const;
	int							FindMap( const char *query ) const;

	bool						ParseOverrides( const char *text, int length, char *errorOut = NULL, int errorBytes = 0 );

	void						SetActiveCycle( const mpMapCycle &cycle, const char *slug );
	void						ClearActiveCycle( void );
	bool						HasActiveCycle( void ) const { return activeCycle.EnabledCount() > 0; }
	const mpMapCycle &			ActiveCycle( void ) const { return activeCycle; }
	const char *				ActiveCycleSlug( void ) const { return activeCycleSlug; }
	int							CycleCursor( void ) const { return cycleCursor; }
	void						SetCycleCursor( int step );
	void						SyncCursorToMap( const char *currentMap );

	void						RecordPlayed( const char *mapPath );
	int							HistoryCount( void ) const { return historyCount; }
	const char *				HistoryMap( int index ) const;
	bool						WasRecentlyPlayed( const char *mapPath, int window ) const;

	bool						QueueAdd( int clientNum, const char *requester, const char *mapQuery,
									int activePlayers, uint32_t modeBit, bool respectBounds,
									char *resolvedOut = NULL, int resolvedBytes = 0,
									char *reasonOut = NULL, int reasonBytes = 0 );
	bool						QueueRemoveClient( int clientNum );
	void						QueueClear( void );
	int							QueueCount( void ) const { return queueCount; }
	const mpMapQueueItem_t *	QueueItem( int index ) const;
	int							QueueIndexForClient( int clientNum ) const;

	mpMapSelection_t			PeekNext( const char *currentMap, int activePlayers, uint32_t modeBit,
									mpMapRotation_t rotation, bool respectBounds, uint32_t seed ) const;
	mpMapSelection_t			SelectNext( const char *currentMap, int activePlayers, uint32_t modeBit,
									mpMapRotation_t rotation, bool respectBounds, uint32_t seed );
	mpMapSelection_t			SelectRandom( const char *currentMap, int activePlayers, uint32_t modeBit,
									bool respectBounds, uint32_t seed ) const;

	int							PickOpen( const char *currentMap, int activePlayers, uint32_t modeBit,
									mpMapRotation_t rotation, bool respectBounds, uint32_t seed );
	bool						PickVote( int clientNum, int choice );
	bool						PickClearClient( int clientNum );
	void						PickClose( void );
	bool						IsPickOpen( void ) const { return pick.open && pick.count >= 2; }
	const mpMapPickState_t &	PickState( void ) const { return pick; }
	int							PickVoteCount( int candidateIndex ) const;
	int							PickClientVote( int clientNum ) const;
	int							PickLeader( void ) const;

	static void					CanonicalizeGameType( const char *raw, char out[ MP_MAPCYCLE_MODE_BYTES ] );
	static uint32_t				ModeBitFromGameType( const char *gameType );
	bool						ValidateInvariants( void ) const;

private:
	void						FillSelectionFromMap( const mpMapEntry_t &entry, mpMapSelection_t &out ) const;
	void						FillSelectionFromCycleStep( int stepIndex, mpMapSelection_t &out ) const;
	bool						StepMatchesBounds( const mpMapCycleEntry &step, const mpMapEntry_t *mapEntry, int players, bool respectBounds ) const;
	int							NextCycleStep( const char *currentMap, int activePlayers, bool respectBounds,
									mpMapRotation_t rotation, uint32_t seed, bool advanceCursor ) const;
	int							NextPoolMap( const char *currentMap, int activePlayers, uint32_t modeBit,
									bool respectBounds, mpMapRotation_t rotation, uint32_t seed ) const;

	mpMapEntry_t				maps[ MP_MAPDB_MAX_MAPS ];
	int							mapCount;

	mpMapCycle					activeCycle;
	char						activeCycleSlug[ MP_MAPCYCLE_NAME_BYTES ];
	int							cycleCursor;

	char						history[ MP_MAPDB_MAX_HISTORY ][ MP_MAPCYCLE_TOKEN_BYTES ];
	int							historyCount;

	mpMapQueueItem_t			queue[ MP_MAPDB_MAX_QUEUE ];
	int							queueCount;

	mpMapPickState_t			pick;
};

#endif // __GAME_MPMAPDATABASE_H__
