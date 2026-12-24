// Copyright (C) 2004 Id Software, Inc.
//

#include "../idlib/precompiled.h"
#pragma hdrstop

#include "Game_local.h"
#include "../sound/VoicePacket.h"

#if INGAME_DEBUGGER_ENABLED //HUMANHEAD rww - make debugger work in mp too
	#include "../Prey/sys_debugger.h"
#endif

// could be a problem if players manage to go down sudden deaths till this .. oh well
#define LASTMAN_NOLIVES -20

#define MAX_SCOREBOARD_NAMES	8 //HUMANHEAD rww - maximum number of players to display on the scoreboard

idCVar g_spectatorChat( "g_spectatorChat", "0", CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "let spectators talk to everyone during game" );

// openPR06: Prey's scoreboard lists eight players a list (MAX_SCOREBOARD_NAMES),
// as many as its servers took; openPR06's take MAX_CLIENTS. Up to eight a list
// the stock layout stands. Past that guis/scoreboard.gui lays the rows out by
// sb_layout (1: one compact column in the stock panel, 2: two columns in a
// wider one, the teams side by side) and sb_pitch, the row pitch in units
// (docs/dev/prey-ui-visual-design.md, section 10.6).
static const int SB_LAYOUT_CLASSIC		= 0;
static const int SB_LAYOUT_COLUMN		= 1;
static const int SB_LAYOUT_COLUMNS		= 2;
static const int SB_COLUMN_ROWS			= 16;		// the most rows one compact column takes
static const int SB_LIST_BAND			= 286;		// units of the column wells a compact list fills
static const int SB_TEAM_BAND			= 269;		// the same under a team's heading strip
static const int SB_MAX_PITCH			= 24;
static const int SB_MIN_PITCH			= 12;
static const int SB_TEAM_ROWS			= SB_TEAM_BAND / SB_MIN_PITCH;	// 22: a longer team ends in a "+N" row
static const int HUD_STANDINGS			= 4;		// the HUD's standings box (hud_mpmisc.guifragment)

idCVar g_forceScoreboard( "g_forceScoreboard", "0", CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "keep the scoreboard up as if the scores button were held (for scripted captures)" );

static int ScoreboardPitch( int band, int rows ) {
	return idMath::ClampInt( SB_MIN_PITCH, SB_MAX_PITCH, band / Max( 1, rows ) );
}

// openPR06: one scoreboard row, gathered before any row is written.
typedef struct scoreboardLine_s {
	idStr	name;
	idStr	portrait;
	idStr	score;
	idStr	wins;
	int		ping;
	bool	visible;
} scoreboardLine_t;

// openPR06: voting policy constants and strict electorate / payload helpers.
static const int VOTE_DURATION_MSEC					= 20000;
static const int VOTE_EXEC_DELAY_MSEC				= 2000;
static const int VOTE_CALL_COOLDOWN_MSEC			= 30000;
static const int VOTE_REJECT_NOTICE_INTERVAL_MSEC	= 5000;

static bool IsValidVotePlayerSlot( int clientNum ) {
	if ( clientNum < 0 || clientNum >= gameLocal.numClients || clientNum >= MAX_CLIENTS ) {
		return false;
	}
	idEntity *ent = gameLocal.entities[ clientNum ];
	return ent != NULL && ent->IsType( idPlayer::Type );
}

static bool IsBotVotePlayerSlot( int clientNum ) {
	if ( !IsValidVotePlayerSlot( clientNum ) ) {
		return false;
	}
	if ( gameLocal.entities[ clientNum ]->IsType( hhArtificialPlayer::Type ) ) {
		return true;
	}
	// On a remote client, a bot's initial reliable SPAWN_PLAYER placeholder
	// precedes the first snapshot upgrade to hhArtificialPlayer, while userInfo
	// already identifies the synthetic client. On the server, only the concrete
	// entity type is trusted.
	return gameLocal.isClient && (
		gameLocal.userInfo[ clientNum ].GetString( "bot_character" )[ 0 ] != '\0' ||
		gameLocal.userInfo[ clientNum ].FindKey( "bot_skill" ) != NULL );
}

static bool IsCurrentVotePlayerTarget( int clientNum, int spawnId ) {
	return IsValidVotePlayerSlot( clientNum ) && spawnId >= 0 &&
		gameLocal.spawnIds[ clientNum ] == spawnId;
}

static bool IsEligibleVotePlayerSlot( int clientNum ) {
	if ( !IsValidVotePlayerSlot( clientNum ) || !gameLocal.mpGame.IsInGame( clientNum ) ) {
		return false;
	}
	if ( IsBotVotePlayerSlot( clientNum ) ) {
		return false;
	}
	const idPlayer *player = static_cast<const idPlayer *>( gameLocal.entities[ clientNum ] );
	// Check wantSpectate rather than spectating so players on the end-of-match
	// GAMEREVIEW scoreboard remain eligible while voluntary spectators obey
	// si_spectatorVote. Bots never enter the voting pool.
	const bool spectatorVote = gameLocal.serverInfo.GetBool( "si_spectatorVote" );
	return spectatorVote || !player->wantSpectate;
}

static bool ParseVoteIntegerRange( const char *text, int minValue, int maxValue, int &value ) {
	value = -1;
	if ( text == NULL || text[ 0 ] == '\0' || minValue < 0 || maxValue < minValue ) {
		return false;
	}
	int parsed = 0;
	for ( const char *cursor = text; *cursor != '\0'; ++cursor ) {
		if ( *cursor < '0' || *cursor > '9' ) {
			return false;
		}
		const int digit = *cursor - '0';
		if ( parsed > maxValue / 10 || ( parsed == maxValue / 10 && digit > maxValue % 10 ) ) {
			return false;
		}
		parsed = parsed * 10 + digit;
	}
	if ( parsed < minValue ) {
		return false;
	}
	value = parsed;
	return true;
}

static bool ParseVotePlayerSlot( const char *text, int &clientNum ) {
	if ( !ParseVoteIntegerRange( text, 0, MAX_CLIENTS - 1, clientNum ) ) {
		return false;
	}
	return IsValidVotePlayerSlot( clientNum );
}

static bool HasBoundedMessageString( const idBitMsg &msg, int maxBytesIncludingTerminator ) {
	if ( msg.IsReadOverflowed() || msg.GetReadBit() != 0 || maxBytesIncludingTerminator <= 0 ) {
		return false;
	}
	const int remainingBytes = msg.GetRemainingData();
	if ( remainingBytes <= 0 ) {
		return false;
	}
	const int searchBytes = Min( remainingBytes, maxBytesIncludingTerminator );
	return memchr( msg.GetReadData(), '\0', searchBytes ) != NULL;
}

static void NormalizeVoteMapPath( const char *mapPath, idStr &normalized ) {
	normalized = "";
	if ( !mapPath ) {
		return;
	}
	for ( const char *p = mapPath; *p; ++p ) {
		if ( static_cast<unsigned char>( *p ) < 32 || *p == 127 || *p == '"' || *p == ';' ) {
			return;
		}
	}
	normalized = mapPath;
	normalized.BackSlashesToSlashes();
	normalized.StripFileExtension();
	if ( !idStr::Icmpn( normalized.c_str(), "maps/", 5 ) ) {
		normalized = normalized.c_str() + 5;
	}
}

static bool IsMultiplayerMapDecl( const idDict *dict ) {
	if ( dict == NULL ) {
		return false;
	}
#ifdef ID_DEMO_BUILD
	if ( !dict->GetBool( "indemo" ) ) {
		return false;
	}
#endif
	int igt = GAME_SP + 1;
	while ( si_gameTypeArgs[ igt ] ) {
		if ( dict->GetBool( si_gameTypeArgs[ igt ] ) ) {
			return true;
		}
		igt++;
	}
	return false;
}

// global sounds transmitted by index - 0 .. SND_COUNT
// sounds in this list get precached on MP start
const char *idMultiplayerGame::GlobalSoundStrings[] = {
	"sound/feedback/voc_youwin.wav",
	"sound/feedback/voc_youlose.wav",
	"sound/feedback/fight.wav",
	"sound/feedback/vote_now.wav",
	"sound/feedback/vote_passed.wav",
	"sound/feedback/vote_failed.wav",
	"sound/feedback/three.wav",
	"sound/feedback/two.wav",
	"sound/feedback/one.wav",
	"sound/feedback/sudden_death.wav",
	//HUMANHEAD rww
	"sound/feedback/lead_taken.wav",
	"sound/feedback/lead_lost.wav",
	"sound/feedback/lead_tied.wav"
	//HUMANHEAD END
};

// handy verbose
const char *idMultiplayerGame::GameStateStrings[] = {
	"INACTIVE",
	"WARMUP",
	"COUNTDOWN",
	"GAMEON",
	"SUDDENDEATH",
	"GAMEREVIEW",
	"NEXTGAME"
};

const char *idMultiplayerGame::MPGuis[] = {
	"guis/mphud.gui",
	"guis/mpmain.gui",
	"guis/mpmsgmode.gui",
	"guis/netmenu.gui",
	"guis/obituaries.gui",		// openPR06
	NULL
};

// openPR06: the graphical obituary feed. Deaths draw as "killer [weapon] victim"
// lines at the HUD's top left (guis/obituaries.gui, src/ui/ObituaryWindow.h)
// instead of chat lines; the console and the menu's chat history keep the text.
idCVar hud_graphicalObits( "hud_graphicalObits", "1", CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "show multiplayer deaths as a graphical feed at the top left of the HUD instead of chat lines" );

// Each projectile's icon (and corner badge for an alternate fire), by entityDef
// name, then by its death message for a mod's projectile that reuses one. A
// def's own "mtr_obituary" / "mtr_obituaryBadge" (bare names under
// guis/assets/hud/obits/) override both.
typedef struct obituaryIcon_s {
	const char *	projectile;
	const char *	deathMessage;
	const char *	icon;
	const char *	badge;
} obituaryIcon_t;

static const obituaryIcon_t obituaryIcons[] = {
	{ "projectile_wrench",				"#str_08001",	"wrench",			NULL },
	{ "projectile_arrow",				"#str_08000",	"bow",				NULL },
	{ "projectile_rifle",				"#str_08002",	"rifle",			NULL },
	{ "projectile_riflesniper",			"#str_08003",	"rifle",			"scope" },
	{ "projectile_crawler",				"#str_08004",	"crawler",			NULL },
	{ "projectile_stickycrawler",		"#str_08005",	"crawler",			"mine" },
	{ "projectile_autocannon",			"#str_08006",	"autocannon",		NULL },
	{ "projectile_autocannon_grenade",	"#str_08007",	"autocannon",		"grenade" },
	{ "projectile_acidspray",			"#str_08008",	"acidsprayer",		NULL },
	{ "projectile_acidcartridge",		NULL,			"acidsprayer",		"grenade" },
	{ "projectile_rocket",				"#str_08009",	"rocketlauncher",	NULL },
	{ "projectile_plasma",				"#str_08010",	"leechgun",			"plasma" },
	{ "projectile_railgun",				"#str_08011",	"leechgun",			"bolt" },
	{ "projectile_sunbeam",				"#str_08012",	"leechgun",			"sun" },
};
static const int numObituaryIcons = sizeof( obituaryIcons ) / sizeof( obituaryIcons[ 0 ] );

// The feed's own glyphs, and every name above, for the precache.
static const char *obituaryGlyphs[] = {
	"wrench", "bow", "rifle", "crawler", "autocannon", "acidsprayer", "rocketlauncher", "leechgun",
	"skull", "telefrag", "generic",
	"scope", "mine", "grenade", "plasma", "bolt", "sun", "skull_badge",
	NULL
};

static idStr ObituaryMaterial( const char *name ) {
	return name != NULL && name[ 0 ] ? va( "guis/assets/hud/obits/%s", name ) : "";
}

static void ObituaryIconsFor( int projectileDefNum, idStr &icon, idStr &badge ) {
	icon.Clear();
	badge.Clear();
	if ( !projectileDefNum ) {
		return;
	}
	const idDeclEntityDef *def = static_cast<const idDeclEntityDef *>( declManager->DeclByIndex( DECL_ENTITYDEF, projectileDefNum, false ) );
	if ( def == NULL ) {
		return;
	}
	const char *own = def->dict.GetString( "mtr_obituary" );
	if ( own[ 0 ] ) {
		icon = ObituaryMaterial( own );
		badge = ObituaryMaterial( def->dict.GetString( "mtr_obituaryBadge" ) );
		return;
	}
	const char *deathMessage = def->dict.GetString( "str_deathmessage" );
	const obituaryIcon_t *match = NULL;
	for ( int i = 0; i < numObituaryIcons && match == NULL; i++ ) {
		if ( !idStr::Icmp( def->GetName(), obituaryIcons[ i ].projectile ) ) {
			match = &obituaryIcons[ i ];
		}
	}
	for ( int i = 0; i < numObituaryIcons && match == NULL && deathMessage[ 0 ]; i++ ) {
		if ( obituaryIcons[ i ].deathMessage != NULL && !idStr::Icmp( deathMessage, obituaryIcons[ i ].deathMessage ) ) {
			match = &obituaryIcons[ i ];
		}
	}
	if ( match != NULL ) {
		icon = ObituaryMaterial( match->icon );
		badge = ObituaryMaterial( match->badge );
	}
}

const char *idMultiplayerGame::ThrottleVars[] = {
	"ui_spectate",
	"ui_ready",
	"ui_team",
	"ui_modelNum", //HUMANHEAD rww
	NULL
};

const char *idMultiplayerGame::ThrottleVarsInEnglish[] = {
	"#str_06738",
	"#str_06737",
	"#str_01991",
	"#str_06739", //HUMANHEAD rww
	NULL
};

const int idMultiplayerGame::ThrottleDelay[] = {
	8,
	5,
	5,
	5 //HUMANHEAD rww
};

/*
================
idMultiplayerGame::idMultiplayerGame
================
*/
idMultiplayerGame::idMultiplayerGame() {
	scoreBoard = NULL;
	spectateGui = NULL;
	guiChat = NULL;
	guiObits = NULL;
	mainGui = NULL;
#ifdef _GUITEST_SERVERWAIT
	serverWaitGui = NULL; //HUMANHEAD rww
#endif
	mapList = NULL;
	chatHistoryList = NULL;		// HUMANHEAD pdm
	chatListIndex = 0;
	msgmodeGui = NULL;
	lastGameType = GAME_SP;
	Clear();
}

/*
================
idMultiplayerGame::Shutdown
================
*/
void idMultiplayerGame::Shutdown( void ) {
	Clear();
}

/*
================
idMultiplayerGame::SetMenuSkin
================
*/
/* HUMANHEAD pdm: removed
void idMultiplayerGame::SetMenuSkin( void ) {
	// skins
	idStr str = cvarSystem->GetCVarString( "mod_validSkins" );
	idStr uiSkin = cvarSystem->GetCVarString( "ui_skin" );
	idStr skin;
	int skinId = 1;
	int count = 1;
	while ( str.Length() ) {
		int n = str.Find( ";" );
		if ( n >= 0 ) {
			skin = str.Left( n );
			str = str.Right( str.Length() - n - 1 );
		} else {
			skin = str;
			str = "";
		}
		if ( skin.Icmp( uiSkin ) == 0 ) {
			skinId = count;
		}
		count++;
	}

	for ( int i = 0; i < count; i++ ) {
		mainGui->SetStateInt( va( "skin%i", i+1 ), 0 );
	}
	mainGui->SetStateInt( va( "skin%i", skinId ), 1 );
}
*/

/*
================
idMultiplayerGame::Reset
================
*/
void idMultiplayerGame::Reset() {
	// Clear() frees chatHistoryList. Don't clear the list first: its GUI,
	// guis/mpmain.gui, may already be freed with the level's GUIs.
	Clear();
	assert( !scoreBoard && !spectateGui && !guiChat && !mainGui && !mapList );
	assert( !chatHistoryList );	// HUMANHEAD pdm
	if ( gameLocal.isMultiplayer ) {
		scoreBoard = uiManager->FindGui( "guis/scoreboard.gui", true, false, true );
		spectateGui = uiManager->FindGui( "guis/spectate.gui", true, false, true );
		guiChat = uiManager->FindGui( "guis/chat.gui", true, false, true );
		guiObits = uiManager->FindGui( "guis/obituaries.gui", true, false, true );
		mainGui = uiManager->FindGui( "guis/mpmain.gui", true, false, true );
#ifdef _GUITEST_SERVERWAIT
		serverWaitGui = uiManager->FindGui( "guis/mpserverwait.gui", true, false, true ); //HUMANHEAD rww
#endif
		mapList = uiManager->AllocListGUI( );
		if ( mapList && mainGui ) {
			mapList->Config( mainGui, "mapList" );
		}
		// HUMANHEAD pdm: chat history
		chatHistoryList = uiManager->AllocListGUI();
		if ( chatHistoryList && mainGui ) {
			chatHistoryList->Config( mainGui, "chatHistory" );
		}
		// HUMANHEAD END
		// set this GUI so that our Draw function is still called when it becomes the active/fullscreen GUI
		if ( mainGui ) {
			mainGui->SetStateBool( "gameDraw", true );
			mainGui->SetKeyBindingNames();
			mainGui->SetStateInt( "com_imageQuality", cvarSystem->GetCVarInteger( "com_imageQuality" ) );
		}
//		SetMenuSkin();	// HUMANHEAD pdm: removed
		msgmodeGui = uiManager->FindGui( "guis/mpmsgmode.gui", true, false, true );
		if ( msgmodeGui ) {
			msgmodeGui->SetStateBool( "gameDraw", true );
		}
	}
	ClearGuis();
	ClearChatData();
	warmupEndTime = 0;
}

void idMultiplayerGame::ShutdownMapResources( void ) {
	Clear();
}

static bool MP_SanitizeTextPass( const char *in, char *out, int outSize, int maxVisible ) {
	char text[ 256 ];
	int textLen = 0;
	for ( const char *at = in; *at != '\0' && textLen < static_cast<int>( sizeof( text ) ) - 1; ++at ) {
		const unsigned char c = static_cast<unsigned char>( *at );
		if ( c < 0x20 || c == 0x7f ) {
			if ( c == '\t' ) {
				text[ textLen++ ] = ' ';
			}
			continue;
		}
		text[ textLen++ ] = static_cast<char>( c );
	}
	text[ textLen ] = '\0';

	int len = 0;
	int visible = 0;
	int lastShown = 0;
	for ( const char *at = text; *at != '\0'; ) {
		const unsigned char c = static_cast<unsigned char>( *at );
		if ( c == '^' ) {
			const unsigned char next = static_cast<unsigned char>( at[ 1 ] );
			if ( next == '\0' ) {
				++at;
				continue;
			}
			// Drop icon (^i/^I) and repeat (^n<digit>/^N<digit>) escapes and malformed ^c codes.
			if ( next == 'i' || next == 'I' ) {
				at += 2;
				continue;
			}
			if ( ( next == 'n' || next == 'N' ) && at[ 2 ] >= '0' && at[ 2 ] <= '9' ) {
				at += 3;
				continue;
			}
			if ( next == 'c' || next == 'C' ) {
				if ( at[ 2 ] >= '0' && at[ 2 ] <= '9' && at[ 3 ] >= '0' && at[ 3 ] <= '9' && at[ 4 ] >= '0' && at[ 4 ] <= '9' ) {
					if ( len + 5 >= outSize ) {
						break;
					}
					for ( int k = 0; k < 5; ++k ) {
						out[ len++ ] = at[ k ];
					}
					at += 5;
				} else {
					at += 2;
				}
				continue;
			}
			if ( ( next >= '0' && next <= '9' ) || ( next >= 'a' && next <= 'z' ) || ( next >= 'A' && next <= 'Z' ) ) {
				if ( len + 2 >= outSize ) {
					break;
				}
				out[ len++ ] = at[ 0 ];
				out[ len++ ] = at[ 1 ];
				at += 2;
				continue;
			}
			++at;
			continue;
		}
		if ( c == ' ' && visible == 0 ) {
			++at;
			continue;
		}
		if ( visible >= maxVisible || len + 1 >= outSize ) {
			break;
		}
		out[ len++ ] = static_cast<char>( c );
		++at;
		++visible;
		if ( c != ' ' ) {
			lastShown = len;
		}
	}
	len = lastShown;
	// Prevent trailing ^n<digit> from forming a repeat when followed by ^0 on print.
	if ( len >= 3 && out[ len - 3 ] == '^' && ( out[ len - 2 ] == 'n' || out[ len - 2 ] == 'N' )
			&& out[ len - 1 ] >= '0' && out[ len - 1 ] <= '9' ) {
		out[ len - 2 ] = '0';
	}
	out[ len ] = '\0';
	return idStr::Cmp( text, out ) != 0;
}

bool idMultiplayerGame::SanitizeText( const char *in, char *out, int outSize, int maxVisible ) {
	if ( outSize <= 0 ) {
		return false;
	}
	if ( in == NULL ) {
		in = "";
	}
	if ( maxVisible < 1 ) {
		maxVisible = 1;
	}
	bool again = MP_SanitizeTextPass( in, out, outSize, maxVisible );
	for ( int pass = 0; again && pass < 32; ++pass ) {
		again = MP_SanitizeTextPass( out, out, outSize, maxVisible );
	}
	return idStr::Cmp( in, out ) != 0;
}

/*
================
idMultiplayerGame::ServerClientConnect
================
*/
void idMultiplayerGame::ServerClientConnect( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}
	memset( &playerState[ clientNum ], 0, sizeof( playerState[ clientNum ] ) );
	ResetVoteCooldownSlot( clientNum );
}

/*
================
idMultiplayerGame::SpawnPlayer
================
*/
void idMultiplayerGame::SpawnPlayer( int clientNum ) {

	bool ingame = playerState[ clientNum ].ingame;

	memset( &playerState[ clientNum ], 0, sizeof( playerState[ clientNum ] ) );
	if ( !gameLocal.isClient ) {		
		//HUMANHEAD PCF rww 05/16/06
		playerState[clientNum].wins = persistentPlayerDict.GetInt(va("%s_wins", gameLocal.userInfo[clientNum].GetString( "ui_name" )));
		//HUMANHEAD END

		idPlayer *p = static_cast< idPlayer * >( gameLocal.entities[ clientNum ] );
		p->spawnedTime = gameLocal.time;
		if ( gameLocal.gameType == GAME_TDM ) {
			SwitchToTeam( clientNum, -1, p->team );
		}
		p->tourneyRank = 0;
		if ( gameLocal.gameType == GAME_TOURNEY && gameState == GAMEON ) {
			p->tourneyRank++;
		}
		playerState[ clientNum ].ingame = ingame;
	}
}

/*
================
idMultiplayerGame::Clear
================
*/
void idMultiplayerGame::Clear() {
	int i;

	gameState = INACTIVE;
	nextState = INACTIVE;
	pingUpdateTime = 0;
	vote = VOTE_NONE;
	voteTimeOut = 0;
	voteExecTime = 0;
	yesVotes = 0;
	noVotes = 0;
	voteEligibleCount = 0;
	voteKickClientNum = -1;
	voteKickSpawnId = -1;
	voted = false;
	kickVoteCount = 0;
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		kickVoteMap[ i ] = -1;
		kickVoteSpawnId[ i ] = -1;
	}
	nextStateSwitch = 0;
	matchStartedTime = 0;
	currentTourneyPlayer[ 0 ] = -1;
	currentTourneyPlayer[ 1 ] = -1;
	one = two = three = false;
	memset( &playerState, 0 , sizeof( playerState ) );
	lastWinner = -1;
	currentMenu = 0;
	bCurrentMenuMsg = false;
	nextMenu = 0;
	pureReady = false;
	scoreBoard = NULL;
	spectateGui = NULL;
	guiChat = NULL;
	guiObits = NULL;
	mainGui = NULL;
#ifdef _GUITEST_SERVERWAIT
	serverWaitGui = NULL; //HUMANHEAD rww
#endif
	msgmodeGui = NULL;
	if ( mapList ) {
		uiManager->FreeListGUI( mapList );
		mapList = NULL;
	}
	// HUMANHEAD pdm
	if ( chatHistoryList ) {
		uiManager->FreeListGUI( chatHistoryList );
		chatHistoryList = NULL;
	}
	// HUMANHEAD END
	fragLimitTimeout = 0;
	memset( &switchThrottle, 0, sizeof( switchThrottle ) );
	memset( serverChatThrottle, 0, sizeof( serverChatThrottle ) );
	memset( serverVoiceThrottle, 0, sizeof( serverVoiceThrottle ) );
	memset( nextVoteAllowedTime, 0, sizeof( nextVoteAllowedTime ) );
	memset( nextVoteRejectNoticeTime, 0, sizeof( nextVoteRejectNoticeTime ) );
	memset( votesCalledThisMap, 0, sizeof( votesCalledThisMap ) );
	voiceChatThrottle = 0;
	for ( i = 0; i < NUM_CHAT_HISTORY_LINES; i++ ) {
		chatHistory[ i ].line.Clear();
	}
	warmupText.Clear();
	voteValue.Clear();
	voteString.Clear();
	startFragLimit = -1;
	ResetVoiceState( -1 );
}

/*
================
idMultiplayerGame::ClearGuis
	HUMANHEAD: rewritten
================
*/
void idMultiplayerGame::ClearGuis() {
	int i;
	if ( scoreBoard == NULL ) {
		return;
	}
	
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		scoreBoard->SetStateString( va( "player%i",i+1 ), "" );
		scoreBoard->SetStateString( va( "player%i_score", i+1 ), "" );
		scoreBoard->SetStateString( va( "player%i_portrait",i+1 ), "" );
		scoreBoard->SetStateString( va( "player%i_wins", i+1 ), "" );
		scoreBoard->SetStateInt( va( "rank%i", i+1 ), 0 );
		scoreBoard->SetStateInt( "rank_self", 0 );

		scoreBoard->SetStateString( va( "red%i",i+1 ), "" );
		scoreBoard->SetStateString( va( "red%i_rank",i+1 ), "" );
		scoreBoard->SetStateString( va( "red%i_portrait", i+1 ), "" );
		scoreBoard->SetStateString( va( "red%i_score", i+1 ), "" );
		scoreBoard->SetStateString( va( "red%i_wins", i+1 ), "" );
		scoreBoard->SetStateString( va( "red%i_ping", i+1 ), "" );
		scoreBoard->SetStateString( va( "blue%i",i+1 ), "" );
		scoreBoard->SetStateString( va( "blue%i_rank",i+1 ), "" );
		scoreBoard->SetStateString( va( "blue%i_portrait", i+1 ), "" );
		scoreBoard->SetStateString( va( "blue%i_score", i+1 ), "" );
		scoreBoard->SetStateString( va( "blue%i_wins", i+1 ), "" );
		scoreBoard->SetStateString( va( "blue%i_ping", i+1 ), "" );

		idPlayer *player = static_cast<idPlayer *>( gameLocal.entities[ i ] );
		if ( !player || !player->hud ) {
			continue;
		}
		player->hud->SetStateString( va( "player%i",i+1 ), "" );
		player->hud->SetStateString( va( "player%i_portrait",i+1 ), "" );
		player->hud->SetStateString( va( "player%i_score", i+1 ), "" );
		player->hud->SetStateString( va( "player%i_ready", i+1 ), "" );
		scoreBoard->SetStateInt( va( "rank%i", i+1 ), 0 );
		player->hud->SetStateInt( "rank_self", 0 );
	}		

	scoreBoard->SetStateString("teamdm", "0");
}

/*
================
idMultiplayerGame::UpdatePlayerRanks
================
*/
void idMultiplayerGame::UpdatePlayerRanks() {
	int i, j, k;
	idPlayer *players[MAX_CLIENTS];
	idEntity *ent;
	idPlayer *player;

	memset( players, 0, sizeof( players ) );
	numRankedPlayers = 0;

	for ( i = 0; i < gameLocal.numClients; i++ ) {
		ent = gameLocal.entities[ i ];
		if ( !ent || !ent->IsType( idPlayer::Type ) ) {
			continue;
		}
		player = static_cast< idPlayer * >( ent );
		if ( !CanPlay( player ) ) {
			continue;
		}
		for ( j = 0; j < numRankedPlayers; j++ ) {
			bool insert = false;
			if ( gameLocal.gameType == GAME_TDM ) {
				if ( player->team != players[ j ]->team ) {
					if ( playerState[ i ].teamFragCount > playerState[ players[ j ]->entityNumber ].teamFragCount ) {
						// team scores
						insert = true;
					} else if ( playerState[ i ].teamFragCount == playerState[ players[ j ]->entityNumber ].teamFragCount && player->team < players[ j ]->team ) {
						// at equal scores, sort by team number
						insert = true;
					}
				} else if ( playerState[ i ].fragCount > playerState[ players[ j ]->entityNumber ].fragCount ) {
					// in the same team, sort by frag count
					insert = true;
				}
			} else {
				insert = ( playerState[ i ].fragCount > playerState[ players[ j ]->entityNumber ].fragCount );
			}
			if ( insert ) {
				for ( k = numRankedPlayers; k > j; k-- ) {
					players[ k ] = players[ k-1 ];
				}
				players[ j ] = player;
				break;
			}
		}
		if ( j == numRankedPlayers ) {
			players[ numRankedPlayers ] = player;
		}
		numRankedPlayers++;
	}

	memcpy( rankedPlayers, players, sizeof( players ) );
}


/*
================
idMultiplayerGame::UpdateTeamScoreboard
	HUMANHEAD pdm
	openPR06: each team's lines are gathered before any row is written, so a
	team longer than its column (SB_TEAM_ROWS) ends in a "+N" row and still
	shows the local player's own row
================
*/
void idMultiplayerGame::UpdateTeamScoreboard( idUserInterface *scoreBoard, idPlayer *player ) {
	int i, j, k;
	idEntity *ent;
	idPlayer *p;
	int value;
	int redScore = 0;
	int blueScore = 0;
	int team = 0;
	scoreboardLine_t lines[ 2 ][ MAX_CLIENTS ];		// [0] blue, [1] red, in the order shown
	int counts[ 2 ] = { 0, 0 };
	int self[ 2 ] = { -1, -1 };

	scoreBoard->SetStateString("teamdm", "1");
	scoreBoard->SetStateInt( "rank_self", 0 );

	// Ranked players first
	if ( gameState != WARMUP ) {
		for ( i = 0; i < numRankedPlayers; i++ ) {
			// Update player stats
			team = ( idStr::Icmp( rankedPlayers[ i ]->GetUserInfo()->GetString( "ui_team" ), "Red" ) == 0 );
			if (team) {
				redScore = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[ rankedPlayers[ i ]->entityNumber ].teamFragCount );
			}
			else {
				blueScore = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[ rankedPlayers[ i ]->entityNumber ].teamFragCount );
			}
			if ( counts[ team ] >= MAX_CLIENTS ) {
				continue;
			}
			scoreboardLine_t &line = lines[ team ][ counts[ team ] ];

			if ( rankedPlayers[ i ]->entityNumber == player->entityNumber ) {
				// highlight who we are
				self[ team ] = counts[ team ];
			}

			value = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[ rankedPlayers[ i ]->entityNumber ].fragCount );
			line.score = va("%i", value);
			value = idMath::ClampInt( 0, MP_PLAYER_MAXWINS, playerState[ rankedPlayers[ i ]->entityNumber ].wins );
			line.wins = va("%i", value);
			line.ping = playerState[ rankedPlayers[ i ]->entityNumber ].ping;
			line.name = rankedPlayers[ i ]->GetUserInfo()->GetString( "ui_name" );
			line.portrait = rankedPlayers[ i ]->GetModelPortraitName(true);
			line.visible = true;
			counts[ team ]++;
		}
	}

	// if warmup, this draws everyone, otherwise it goes over spectators only
	// when doing warmup we loop twice to draw ready/not ready first *then* spectators
	for ( k = 0; k < ( gameState == WARMUP ? 2 : 1 ); k++ ) {
		for ( i = 0; i < MAX_CLIENTS; i++ ) {
			ent = gameLocal.entities[ i ];
			if ( !ent || !ent->IsType( idPlayer::Type ) ) {
				continue;
			}
			if ( gameState != WARMUP ) {
				// check he's not covered by ranks already
				for ( j = 0; j < numRankedPlayers; j++ ) {
					if ( ent == rankedPlayers[ j ] ) {
						break;
					}
				}
				if ( j != numRankedPlayers ) {
					continue;
				}
			}
			p = static_cast< idPlayer * >( ent );
			if ( gameState == WARMUP ) {
				if ( k == 0 && p->spectating ) {
					continue;
				}
				if ( k == 1 && !p->spectating ) {
					continue;
				}
			}

			team = ( idStr::Icmp( gameLocal.userInfo[ ent->entityNumber ].GetString( "ui_team" ), "Red" ) == 0 );
			if ( counts[ team ] >= MAX_CLIENTS ) {
				continue;
			}
			scoreboardLine_t &line = lines[ team ][ counts[ team ] ];

			if ( !playerState[ i ].ingame ) {
				line.name = common->GetLanguageDict()->GetString( "#str_04244" );		// "New Player"
				line.portrait = "";
				line.score = common->GetLanguageDict()->GetString( "#str_04245" );		// "Connecting"
			} else {
				line.name = gameLocal.userInfo[ i ].GetString( "ui_name" );
				line.portrait = p->GetModelPortraitName(true);
				if ( gameState == WARMUP && !p->spectating ) {
					if (p->IsReady()) {
						line.score = common->GetLanguageDict()->GetString( "#str_04247" );	// "Ready"
					}
					else {
						line.score = common->GetLanguageDict()->GetString( "#str_04248" );	// "Not Ready"
					}
				} else {	// spectating in warmup, or not ranked but in game
					line.score = common->GetLanguageDict()->GetString( "#str_04246" );		// "Spectating"
				}
			}
			line.visible = true;
			line.wins = "";
			line.ping = playerState[ i ].ping;

			if ( i == player->entityNumber ) {
				// highlight who we are
				self[ team ] = counts[ team ];
			}
			counts[ team ]++;
		}
	}

	// openPR06: lay the board out, then write each team's rows
	const int longest = Max( counts[ 0 ], counts[ 1 ] );
	const int layout = longest > MAX_SCOREBOARD_NAMES ? SB_LAYOUT_COLUMNS : SB_LAYOUT_CLASSIC;
	scoreBoard->SetStateInt( "sb_layout", layout );
	scoreBoard->SetStateInt( "sb_pitch", ScoreboardPitch( SB_TEAM_BAND, Min( longest, SB_TEAM_ROWS ) ) );

	for ( team = 0; team < 2; team++ ) {
		const char *teamStr = team ? "red" : "blue";
		int order[ MAX_CLIENTS ];	// the line each row shows; -1 for the "+N" row
		int rows = counts[ team ];
		int more = 0;
		if ( layout == SB_LAYOUT_COLUMNS && rows > SB_TEAM_ROWS ) {
			// the local player's own row stays, last, under the "+N" row
			const bool keepSelf = self[ team ] >= SB_TEAM_ROWS - 1;
			const int leading = keepSelf ? SB_TEAM_ROWS - 2 : SB_TEAM_ROWS - 1;
			for ( i = 0; i < leading; i++ ) {
				order[ i ] = i;
			}
			order[ leading ] = -1;
			if ( keepSelf ) {
				order[ leading + 1 ] = self[ team ];
			}
			more = rows - ( SB_TEAM_ROWS - 1 );
			rows = SB_TEAM_ROWS;
		} else {
			for ( i = 0; i < rows; i++ ) {
				order[ i ] = i;
			}
		}

		for ( i = 0; i < rows; i++ ) {
			if ( order[ i ] < 0 ) {
				scoreBoard->SetStateBool( va( "%s%i_rank", teamStr, i+1 ), true );
				scoreBoard->SetStateString( va( "%s%i", teamStr, i+1 ), va( "+%i", more ) );
				scoreBoard->SetStateString( va( "%s%i_portrait", teamStr, i+1 ), "" );
				scoreBoard->SetStateString( va( "%s%i_score", teamStr, i+1 ), "" );
				scoreBoard->SetStateString( va( "%s%i_wins", teamStr, i+1 ), "" );
				scoreBoard->SetStateString( va( "%s%i_ping", teamStr, i+1 ), "" );
				continue;
			}
			const scoreboardLine_t &line = lines[ team ][ order[ i ] ];
			if ( order[ i ] == self[ team ] ) {
				scoreBoard->SetStateInt( "rank_self", i+1 );
			}
			scoreBoard->SetStateBool( va( "%s%i_rank", teamStr, i+1 ), line.visible );
			scoreBoard->SetStateString( va( "%s%i", teamStr, i+1 ), line.name.c_str() );
			scoreBoard->SetStateString( va( "%s%i_portrait", teamStr, i+1 ), line.portrait.c_str() );
			scoreBoard->SetStateString( va( "%s%i_score", teamStr, i+1 ), line.score.c_str() );
			scoreBoard->SetStateString( va( "%s%i_wins", teamStr, i+1 ), line.wins.c_str() );
			scoreBoard->SetStateInt( va( "%s%i_ping", teamStr, i+1 ), line.ping );
		}
		scoreBoard->SetStateInt( va( "%s_count", teamStr ), rows );

		// clear empty slots
		//HUMANHEAD PCF rww 05/26/06 - the blue rows were cleared with the red count
		for ( ; rows < MAX_CLIENTS; rows++ ) {
			scoreBoard->SetStateBool( va( "%s%i_rank", teamStr, rows+1 ), false );
			scoreBoard->SetStateString( va( "%s%i", teamStr, rows+1 ), "" );
			scoreBoard->SetStateString( va( "%s%i_score", teamStr, rows+1 ), "" );
			scoreBoard->SetStateString( va( "%s%i_wins", teamStr, rows+1 ), "" );
			scoreBoard->SetStateString( va( "%s%i_ping", teamStr, rows+1 ), "" );
			scoreBoard->SetStateString( va( "%s%i_portrait", teamStr, rows+1 ), "" );
		}
	}

	if (gameLocal.GetLocalPlayer()) {
		team = ( idStr::Icmp( gameLocal.GetLocalPlayer()->GetUserInfo()->GetString("ui_team"), "Red" ) == 0 );
		if (team) {
			scoreBoard->SetStateBool("local_team_blue", false);
			scoreBoard->SetStateBool("local_team_red", true);
		}
		else {
			scoreBoard->SetStateBool("local_team_blue", true);
			scoreBoard->SetStateBool("local_team_red", false);
		}
	}

	if (gameState == WARMUP || gameState == COUNTDOWN) {
		scoreBoard->SetStateString("blue_score", "");
		scoreBoard->SetStateString("red_score", "");
	}
	else {
		scoreBoard->SetStateString("red_score", va("%i", redScore));
		scoreBoard->SetStateString("blue_score", va("%i", blueScore));
	}
}

/*
================
idMultiplayerGame::UpdateDMScoreboard
	HUMANHEAD pdm
================
*/
void idMultiplayerGame::UpdateDMScoreboard( idUserInterface *scoreBoard, idPlayer *player ) {
	int i, j, iline, k;
	idEntity *ent;
	idPlayer *p;
	int value;

	scoreBoard->SetStateString("teamdm", "0");
	scoreBoard->SetStateInt( "rank_self", 0 );

	iline = 0; // the display lines
	if ( gameState != WARMUP ) {
		for ( i = 0; i < numRankedPlayers; i++ ) {
			// ranked player
			iline++;
			scoreBoard->SetStateString( va( "player%i", iline ), rankedPlayers[ i ]->GetUserInfo()->GetString( "ui_name" ) );

			scoreBoard->SetStateString( va( "player%i_portrait", iline ), rankedPlayers[ i ]->GetModelPortraitName(true) );
			value = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[ rankedPlayers[ i ]->entityNumber ].fragCount );
			scoreBoard->SetStateInt( va( "player%i_score", iline ), value );
			value = idMath::ClampInt( 0, MP_PLAYER_MAXWINS, playerState[ rankedPlayers[ i ]->entityNumber ].wins );
			scoreBoard->SetStateInt( va( "player%i_wins", iline ), value );
			scoreBoard->SetStateInt( va( "player%i_ping", iline ), playerState[ rankedPlayers[ i ]->entityNumber ].ping );

			// set the color band
			scoreBoard->SetStateInt( va( "rank%i", iline ), 1 );
			if ( rankedPlayers[ i ] == player ) {
				// highlight who we are
				scoreBoard->SetStateInt( "rank_self", iline );
			}
		}
	}

	// if warmup, this draws everyone, otherwise it goes over spectators only
	// when doing warmup we loop twice to draw ready/not ready first *then* spectators
	// NOTE: in tourney, shows spectators according to their playing rank order?
	for ( k = 0; k < ( gameState == WARMUP ? 2 : 1 ); k++ ) {
		for ( i = 0; i < MAX_CLIENTS; i++ ) {
			ent = gameLocal.entities[ i ];
			if ( !ent || !ent->IsType( idPlayer::Type ) ) {
				continue;
			}
			if ( gameState != WARMUP ) {
				// check he's not covered by ranks already
				for ( j = 0; j < numRankedPlayers; j++ ) {
					if ( ent == rankedPlayers[ j ] ) {
						break;
					}
				}
				if ( j != numRankedPlayers ) {
					continue;
				}
			}
			p = static_cast< idPlayer * >( ent );
			if ( gameState == WARMUP ) {
				if ( k == 0 && p->spectating ) {
					continue;
				}
				if ( k == 1 && !p->spectating ) {
					continue;
				}
			}
	
			iline++;
			if ( !playerState[ i ].ingame ) {
				scoreBoard->SetStateString( va( "player%i", iline ), common->GetLanguageDict()->GetString( "#str_04244" ) );
				scoreBoard->SetStateString( va( "player%i_portrait", iline ), "" ); //HUMANHEAD rww
				scoreBoard->SetStateString( va( "player%i_score", iline ), common->GetLanguageDict()->GetString( "#str_04245" ) );
				scoreBoard->SetStateInt( va( "rank%i", iline ), 0 );
			} else {
				scoreBoard->SetStateString( va( "player%i", iline ), gameLocal.userInfo[ i ].GetString( "ui_name" ) );
				scoreBoard->SetStateString( va( "player%i_portrait", iline ), p->GetModelPortraitName(true) ); //HUMANHEAD rww
				if ( gameState == WARMUP ) {
					if ( p->spectating ) {
						scoreBoard->SetStateString( va( "player%i_score", iline ), common->GetLanguageDict()->GetString( "#str_04246" ) );
						scoreBoard->SetStateInt( va( "rank%i", iline ), 0 );
					} else {
						scoreBoard->SetStateString( va( "player%i_score", iline ), p->IsReady() ? common->GetLanguageDict()->GetString( "#str_04247" ) : common->GetLanguageDict()->GetString( "#str_04248" ) );
						scoreBoard->SetStateInt( va( "rank%i", iline ), 1 );
					}
				} else {
					scoreBoard->SetStateString( va( "player%i_score", iline ), common->GetLanguageDict()->GetString( "#str_04246" ) );
					scoreBoard->SetStateInt( va( "rank%i", iline ), 0 );
				}
			}
			
			scoreBoard->SetStateString( va( "player%i_wins", iline ), "" );
			scoreBoard->SetStateInt( va( "player%i_ping", iline ), playerState[ i ].ping );
			if ( i == player->entityNumber ) {
				// highlight who we are
				scoreBoard->SetStateInt( "rank_self", iline );
			}
		}
	}

	// openPR06: lay the board out (SB_LAYOUT_*): past one compact column, the
	// leading column takes the first half of the lines
	const int lines = iline;
	const int layout = lines <= MAX_SCOREBOARD_NAMES ? SB_LAYOUT_CLASSIC : lines <= SB_COLUMN_ROWS ? SB_LAYOUT_COLUMN : SB_LAYOUT_COLUMNS;
	const int split = layout == SB_LAYOUT_COLUMNS ? ( lines + 1 ) / 2 : lines;
	scoreBoard->SetStateInt( "sb_layout", layout );
	scoreBoard->SetStateInt( "sb_count", lines );
	scoreBoard->SetStateInt( "sb_split", split );
	scoreBoard->SetStateInt( "sb_pitch", ScoreboardPitch( SB_LIST_BAND, split ) );

	// clear empty slots (openPR06: all of them; the stock stopped at MAX_SCOREBOARD_NAMES)
	iline++;
	while ( iline <= MAX_CLIENTS ) {
		scoreBoard->SetStateString( va( "player%i", iline ), "" );
		scoreBoard->SetStateString( va( "player%i_score", iline ), "" );
		scoreBoard->SetStateString( va( "player%i_portrait", iline ), "" );
		scoreBoard->SetStateString( va( "player%i_wins", iline ), "" );
		scoreBoard->SetStateString( va( "player%i_ping", iline ), "" );
		scoreBoard->SetStateInt( va( "rank%i", iline ), 0 );
		iline++;
	}
}

/*
================
idMultiplayerGame::UpdateScoreboard
	HUMANHEAD: rewritten
================
*/
void idMultiplayerGame::UpdateScoreboard( idUserInterface *scoreBoard, idPlayer *player ) {
	idStr gameinfo;
	idStr livesinfo;
	idStr timeinfo;

	if (gameLocal.gameType == GAME_TDM) {
		UpdateTeamScoreboard(scoreBoard, player);
	}
	else {
		UpdateDMScoreboard(scoreBoard, player);
	}

	// Update game info
	// openPR06: the game type by its menu name ("Deathmatch;Team DM"), where the
	// stock printed the server's token ("deathmatch")
	idStr typeName = gameLocal.serverInfo.GetString( "si_gameType" );
	if ( gameLocal.gameType == GAME_DM || gameLocal.gameType == GAME_TDM ) {
		const idStr names = common->GetLanguageDict()->GetString( "#str_20150" );
		const int semicolon = names.Find( ';' );
		if ( semicolon > 0 ) {
			typeName = gameLocal.gameType == GAME_TDM ? names.Right( names.Length() - semicolon - 1 ) : names.Left( semicolon );
		}
	}
	gameinfo = va( "%s: %s", common->GetLanguageDict()->GetString( "#str_02376" ), typeName.c_str() );
	livesinfo = va( "%s: %i", common->GetLanguageDict()->GetString( "#str_01982" ), gameLocal.serverInfo.GetInt( "si_fragLimit" ) );

	if ( gameLocal.serverInfo.GetInt( "si_timeLimit" ) > 0 ) {
		timeinfo = va( "%s: %i", common->GetLanguageDict()->GetString( "#str_01983" ), gameLocal.serverInfo.GetInt( "si_timeLimit" ) );
	} else {
		timeinfo = va("%s", common->GetLanguageDict()->GetString( "#str_07209" ));
	}
	scoreBoard->SetStateString( "gameinfo", gameinfo );
	scoreBoard->SetStateString( "livesinfo", livesinfo );
	scoreBoard->SetStateString( "timeinfo", timeinfo );

	scoreBoard->Redraw( gameLocal.time );
}

/*
================
idMultiplayerGame::GameTime
================
*/
const char *idMultiplayerGame::GameTime() {
	static char buff[16];
	int m, s, t, ms;

	if ( gameState == COUNTDOWN ) {
		ms = warmupEndTime - gameLocal.realClientTime;
		s = ms / 1000 + 1;
		//HUMANHEAD rww
		/*
		if ( ms <= 0 ) {
			strcpy( buff, "WMP --" );
		} else {
			sprintf( buff, "WMP %i", s );
		}
		*/
		strcpy(buff, "");
		//HUMANHEAD END
	} else {
		int timeLimit = gameLocal.serverInfo.GetInt( "si_timeLimit" );
		if ( timeLimit ) {
			ms = ( timeLimit * 60000 ) - ( gameLocal.time - matchStartedTime );
		} else {
			ms = gameLocal.time - matchStartedTime;
		}
		if ( ms < 0 ) {
			ms = 0;
		}
	
		s = ms / 1000;
		m = s / 60;
		s -= m * 60;
		t = s / 10;
		s -= t * 10;

		sprintf( buff, "%i:%i%i", m, t, s );
	}
	return &buff[0];
}

/*
================
idMultiplayerGame::GameFrags
	HUMANHEAD pdm
	rww - changed to report frags remaining for player instead of frag limit
================
*/
const char *idMultiplayerGame::GameFrags(idPlayer *localPlayer) {
	static char buff[16];

	int fragLimit = gameLocal.serverInfo.GetInt( "si_fragLimit" );
	if (fragLimit) {
		if (localPlayer) {
			if (gameLocal.gameType == GAME_TDM) {
				fragLimit -= playerState[localPlayer->entityNumber].teamFragCount;
			}
			else {
				fragLimit -= playerState[localPlayer->entityNumber].fragCount;
			}
			if (fragLimit < 0) {
				fragLimit = 0;
			}
		}
		sprintf( buff, "%i", fragLimit );
	}
	else {
		sprintf( buff, "" );
	}

	return &buff[0];
}

/*
================
idMultiplayerGame::NumActualClients
================
*/
int idMultiplayerGame::NumActualClients( bool countSpectators, int *teamcounts ) {
	idPlayer *p;
	int c = 0;

	if ( teamcounts ) {
		teamcounts[ 0 ] = teamcounts[ 1 ] = 0;
	}
	for( int i = 0 ; i < gameLocal.numClients ; i++ ) {
		idEntity *ent = gameLocal.entities[ i ];
		if ( !ent || !ent->IsType( idPlayer::Type ) ) {
			continue;
		}
		p = static_cast< idPlayer * >( ent );
		if ( countSpectators || CanPlay( p ) ) {
			c++;
		}
		if ( teamcounts && CanPlay( p ) ) {
			teamcounts[ p->team ]++;
		}
	}
	return c;
}

/*
================
idMultiplayerGame::EnoughClientsToPlay
================
*/
bool idMultiplayerGame::EnoughClientsToPlay() {
	int team[ 2 ];
	int clients = NumActualClients( false, &team[ 0 ] );
	if ( gameLocal.gameType == GAME_TDM ) {
		return clients >= 2 && team[ 0 ] && team[ 1 ];
	} else {
		return clients >= 2;
	}
}

/*
================
idMultiplayerGame::AllPlayersReady
================
*/
bool idMultiplayerGame::AllPlayersReady() {
	int			i;
	idEntity	*ent;
	idPlayer	*p;
	int			team[ 2 ];

	if ( NumActualClients( false, &team[ 0 ] ) <= 1 ) {
		return false;
	}

	if ( gameLocal.gameType == GAME_TDM ) {
		if ( !team[ 0 ] || !team[ 1 ] ) {
			return false;
		}
	}

	if ( !gameLocal.serverInfo.GetBool( "si_warmup" ) ) {
		return true;
	}

	for( i = 0; i < gameLocal.numClients; i++ ) {
		if ( gameLocal.gameType == GAME_TOURNEY && i != currentTourneyPlayer[ 0 ] && i != currentTourneyPlayer[ 1 ] ) {
			continue;
		}
		ent = gameLocal.entities[ i ];
		if ( !ent || !ent->IsType( idPlayer::Type ) ) {
			continue;
		}
		p = static_cast< idPlayer * >( ent );
		if ( CanPlay( p ) && !p->IsReady() ) {
			return false;
		}
		team[ p->team ]++;
	}

	return true;
}

/*
================
idMultiplayerGame::FragLimitHit
return the winning player (team player)
if there is no FragLeader(), the game is tied and we return NULL
================
*/
idPlayer *idMultiplayerGame::FragLimitHit() {
	int i;
	int fragLimit = gameLocal.serverInfo.GetInt( "si_fragLimit" );
	idPlayer *leader;

	leader = FragLeader();
	if ( !leader ) {
		return NULL;
	}

	if ( fragLimit <= 0 ) {
		fragLimit = MP_PLAYER_MAXFRAGS;
	}

	if ( gameLocal.gameType == GAME_LASTMAN ) {
		// we have a leader, check if any other players have frags left
		assert( !static_cast< idPlayer * >( leader )->lastManOver );
		for( i = 0 ; i < gameLocal.numClients ; i++ ) {
			idEntity *ent = gameLocal.entities[ i ];
			if ( !ent || !ent->IsType( idPlayer::Type ) ) {
				continue;
			}
			if ( !CanPlay( static_cast< idPlayer * >( ent ) ) ) {
				continue;
			}
			if ( ent == leader ) {
				continue;
			}
			if ( playerState[ ent->entityNumber ].fragCount > 0 ) {
				return NULL;
			}
		}
		// there is a leader, his score may even be negative, but no one else has frags left or is !lastManOver
		return leader;
	} else if ( gameLocal.gameType == GAME_TDM ) {
		if ( playerState[ leader->entityNumber ].teamFragCount >= fragLimit ) {
			return leader;
		}
	} else {
		if ( playerState[ leader->entityNumber ].fragCount >= fragLimit ) {
			return leader;
		}
	}

	return NULL;
}

/*
================
idMultiplayerGame::TimeLimitHit
================
*/
bool idMultiplayerGame::TimeLimitHit() {	
	int timeLimit = gameLocal.serverInfo.GetInt( "si_timeLimit" );
	if ( timeLimit ) {
		if ( gameLocal.time >= matchStartedTime + timeLimit * 60000 ) {
			return true;
		}
	}
	return false;
}

/*
================
idMultiplayerGame::FragLeader
return the current winner ( or a player from the winning team )
NULL if even
================
*/
idPlayer *idMultiplayerGame::FragLeader( void ) {
	int i;
	int frags[ MAX_CLIENTS ];
	idPlayer *leader = NULL;
	idEntity *ent;
	idPlayer *p;
	int high = -9999;
	int count = 0;
	bool teamLead[ 2 ] = { false, false };

	for ( i = 0 ; i < gameLocal.numClients ; i++ ) {
		ent = gameLocal.entities[ i ];
		if ( !ent || !ent->IsType( idPlayer::Type ) ) {
			continue;
		}
		if ( !CanPlay( static_cast< idPlayer * >( ent ) ) ) {
			continue;
		}
		if ( gameLocal.gameType == GAME_TOURNEY && ent->entityNumber != currentTourneyPlayer[ 0 ] && ent->entityNumber != currentTourneyPlayer[ 1 ] ) {
			continue;
		}
		if ( static_cast< idPlayer * >( ent )->lastManOver ) {
			continue;
		}

		int fragc = ( gameLocal.gameType == GAME_TDM ) ? playerState[i].teamFragCount : playerState[i].fragCount;
		if ( fragc > high ) {
			high = fragc;
		}

		frags[ i ] = fragc;
	}

	for ( i = 0; i < gameLocal.numClients; i++ ) {
		ent = gameLocal.entities[ i ];
		if ( !ent || !ent->IsType( idPlayer::Type ) ) {
			continue;
		}
		p = static_cast< idPlayer * >( ent );
		p->SetLeader( false );

		if ( !CanPlay( p ) ) {
			continue;
		}
		if ( gameLocal.gameType == GAME_TOURNEY && ent->entityNumber != currentTourneyPlayer[ 0 ] && ent->entityNumber != currentTourneyPlayer[ 1 ] ) {
			continue;
		}
		if ( p->lastManOver ) {
			continue;
		}
		if ( p->spectating ) {
			continue;
		}

		if ( frags[ i ] >= high ) {
			leader = p;
			count++;
			p->SetLeader( true );
			if ( gameLocal.gameType == GAME_TDM ) {
				teamLead[ p->team ] = true;
			}
		}
	}

	if ( gameLocal.gameType != GAME_TDM ) {
		// more than one player at the highest frags
		//HUMANHEAD rww - no more sudden death concept, just give all winning players score
		/*
		if ( count > 1 ) {
			return NULL;
		} else {
			return leader;
		}
		*/
		return leader;
		//HUMANHEAD END
	} else {
		//HUMANHEAD rww - no more sudden death concept, just give all winning players score
		/*
		if ( teamLead[ 0 ] && teamLead[ 1 ] ) {
			// even game in team play
			return NULL;
		}
		*/
		//HUMANHEAD END
		return leader;
	}
}

/*
================
idGameLocal::UpdateWinsLosses
================
*/
void idMultiplayerGame::UpdateWinsLosses( idPlayer *winner ) {
	if ( winner ) {
		// run back through and update win/loss count
		for( int i = 0; i < gameLocal.numClients; i++ ) {
			idEntity *ent = gameLocal.entities[ i ];
			if ( !ent || !ent->IsType( idPlayer::Type ) ) {
				continue;
			}
			idPlayer *player = static_cast<idPlayer *>(ent);
			if ( gameLocal.gameType == GAME_TDM ) {
				if ( bTeamsTied || player == winner || ( player != winner && player->team == winner->team ) ) { //HUMANHEAD rww - check for bTeamsTied
					playerState[ i ].wins++;
					PlayGlobalSound( player->entityNumber, SND_YOUWIN );
				} else {
					PlayGlobalSound( player->entityNumber, SND_YOULOSE );
				}
			} else if ( gameLocal.gameType == GAME_LASTMAN ) {
				if ( player == winner ) {
					playerState[ i ].wins++;
					PlayGlobalSound( player->entityNumber, SND_YOUWIN );
				} else if ( !player->wantSpectate ) {
					PlayGlobalSound( player->entityNumber, SND_YOULOSE );
				}
			} else if ( gameLocal.gameType == GAME_TOURNEY ) {
				if ( player == winner ) { 
					playerState[ i ].wins++;
					PlayGlobalSound( player->entityNumber, SND_YOUWIN );
				} else if ( i == currentTourneyPlayer[ 0 ] || i == currentTourneyPlayer[ 1 ] ) {
					PlayGlobalSound( player->entityNumber, SND_YOULOSE );
				}
			} else {
				if ( player == winner || playerState[player->entityNumber].fragCount == playerState[winner->entityNumber].fragCount ) { //HUMANHEAD rww - added or condition for ties
					playerState[i].wins++;
					PlayGlobalSound( player->entityNumber, SND_YOUWIN );
				} else if ( !player->wantSpectate ) {
					PlayGlobalSound( player->entityNumber, SND_YOULOSE );
				}
			}
		}
	}
	if ( winner ) {
		lastWinner = winner->entityNumber;
	} else {
		lastWinner = -1;
	}

	//HUMANHEAD rww
	persistentPlayerDict.Clear();
	for( int i = 0; i < gameLocal.numClients; i++ ) {
		idEntity *ent = gameLocal.entities[ i ];
		if ( !ent || !ent->IsType( idPlayer::Type ) ) {
			continue;
		}
		idPlayer *player = static_cast<idPlayer *>(ent);
		persistentPlayerDict.SetInt(va("%s_wins", gameLocal.userInfo[ent->entityNumber].GetString( "ui_name" )), playerState[player->entityNumber].wins);
	}
	//HUMANHEAD END
}

/*
================
idMultiplayerGame::TeamScore
================
*/
void idMultiplayerGame::TeamScore( int entityNumber, int team, int delta ) {
	playerState[ entityNumber ].fragCount += delta;
	for( int i = 0 ; i < gameLocal.numClients ; i++ ) {
		idEntity *ent = gameLocal.entities[ i ];
		if ( !ent || !ent->IsType( idPlayer::Type ) ) {
			continue;
		}
		idPlayer *player = static_cast<idPlayer *>(ent);
		if ( player->team == team ) {
			playerState[ player->entityNumber ].teamFragCount += delta;
		}
	}
}

/*
================
idMultiplayerGame::PlayerDeath
================
*/
void idMultiplayerGame::PlayerDeath( idPlayer *dead, idPlayer *killer, idEntity *inflictor, bool telefrag ) { //HUMANHEAD rww - pass inflictor
	//HUMANHEAD rww
	int oldScore = 0;
	//HUMANHEAD END

	// don't do PrintMessageEvent and shit
	assert( !gameLocal.isClient );

	//HUMANHEAD rww
	if (killer) {
		if (gameLocal.gameType == GAME_TDM) {
			oldScore = playerState[killer->entityNumber].teamFragCount;
		}
		else {
			oldScore = playerState[killer->entityNumber].fragCount;
		}
	}
	//HUMANHEAD END

	if ( killer ) {
		if ( gameLocal.gameType == GAME_LASTMAN ) {
			playerState[ dead->entityNumber ].fragCount--;
		} else if ( gameLocal.gameType == GAME_TDM ) {
			if ( killer == dead || killer->team == dead->team ) {
				// suicide or teamkill
				TeamScore( killer->entityNumber, killer->team, -1 );
			} else {
				TeamScore( killer->entityNumber, killer->team, +1 );
			}
		} else {
			playerState[ killer->entityNumber ].fragCount += ( killer == dead ) ? -1 : 1;
		}
	}

	//HUMANHEAD rww
	int inflictorDefNum = 0;
	if (inflictor && inflictor->IsType(hhProjectile::Type)) { //send the decl num for the projectile if applicable
		const char			*inflictorClass;

		inflictor->spawnArgs.GetString( "classname", NULL, &inflictorClass );
		const idDeclEntityDef *def = gameLocal.FindEntityDef( inflictorClass, false );
		if (def) {
			inflictorDefNum = def->Index();
		}
	}
	//HUMANHEAD END

	if ( killer && killer == dead ) {
		PrintDeathMessageEvent( -1, MSG_SUICIDE, dead->entityNumber, -1, inflictorDefNum ); //HUMANHEAD rww - seperate death message event function
	} else if ( killer ) {
		if ( telefrag ) {
			PrintDeathMessageEvent( -1, MSG_TELEFRAGGED, dead->entityNumber, killer->entityNumber, inflictorDefNum ); //HUMANHEAD rww - seperate death message event function
		} else if ( gameLocal.gameType == GAME_TDM && dead->team == killer->team ) {
			PrintDeathMessageEvent( -1, MSG_KILLEDTEAM, dead->entityNumber, killer->entityNumber, inflictorDefNum ); //HUMANHEAD rww - seperate death message event function
		} else {
			PrintDeathMessageEvent( -1, MSG_KILLED, dead->entityNumber, killer->entityNumber, inflictorDefNum ); //HUMANHEAD rww - seperate death message event function
		}
	} else {
		PrintDeathMessageEvent( -1, MSG_DIED, dead->entityNumber, -1, inflictorDefNum ); //HUMANHEAD rww - seperate death message event function
		playerState[ dead->entityNumber ].fragCount--;
	}

	//HUMANHEAD rww
	if (killer) {
		if (gameLocal.gameType == GAME_TDM) {
			if (oldScore != playerState[killer->entityNumber].teamFragCount) {
				CheckScoreChange(killer->entityNumber, oldScore, playerState[killer->entityNumber].teamFragCount, false);
			}
		}
		else {
			if (oldScore != playerState[killer->entityNumber].fragCount) {
				CheckScoreChange(killer->entityNumber, oldScore, playerState[killer->entityNumber].fragCount, false);
			}
		}
	}
	//HUMANHEAD END

	// Named artificial players share the ordinary player/death path, so this
	// is the single authoritative place to turn combat results into dialogue.
	const char *weaponName = NULL;
	if ( killer && killer->IsType( hhPlayer::Type ) ) {
		hhPlayer *preyKiller = static_cast<hhPlayer *>( killer );
		weaponName = preyKiller->GetWeaponName( preyKiller->GetCurrentWeapon() );
	}
	if ( killer && killer != dead && killer->IsType( hhArtificialPlayer::Type ) &&
		( gameLocal.gameType != GAME_TDM || killer->team != dead->team ) ) {
		static_cast<hhArtificialPlayer *>( killer )->OnBotKill( dead, weaponName );
	}
	if ( dead->IsType( hhArtificialPlayer::Type ) ) {
		static_cast<hhArtificialPlayer *>( dead )->OnBotDeath(
			killer, weaponName, !killer || killer == dead );
	}
}

/*
================
idMultiplayerGame::PlayerStats
================
*/
void idMultiplayerGame::PlayerStats( int clientNum, char *data, const int len ) {

	idEntity *ent;
	int team;

	*data = 0;

	// make sure we don't exceed the client list
	if ( clientNum < 0 || clientNum > gameLocal.numClients ) {
		return;
	}

	// find which team this player is on
	ent = gameLocal.entities[ clientNum ]; 
	if ( ent && ent->IsType( idPlayer::Type ) ) {
		team = static_cast< idPlayer * >(ent)->team;
	} else {
		return;
	}

	idStr::snPrintf( data, len, "team=%d score=%d tks=%d", team, playerState[ clientNum ].fragCount, playerState[ clientNum ].teamFragCount );

	return;

}

/*
================
idMultiplayerGame::PlayerVote
================
*/
void idMultiplayerGame::PlayerVote( int clientNum, playerVote_t vote ) {
	playerState[ clientNum ].vote = vote;
}

/*
================
idMultiplayerGame::DumpTourneyLine
================
*/
void idMultiplayerGame::DumpTourneyLine( void ) {
	int i;
	for ( i = 0; i < gameLocal.numClients; i++ ) {
		if ( gameLocal.entities[ i ] && gameLocal.entities[ i ]->IsType( idPlayer::Type ) ) {
			common->Printf( "client %d: rank %d\n", i, static_cast< idPlayer * >( gameLocal.entities[ i ] )->tourneyRank );
		}
	}
}

//HUMANHEAD rww
/*
================
idMultiplayerGame::CheckTeamsTied
================
*/
bool idMultiplayerGame::CheckTeamsTied(void) {
	if ( gameLocal.gameType != GAME_TDM ) {
		return false;
	}

	int highestScore = 0;
	int highScoreTeam = 0;
	bool mutipleTeamsScoredHigh = false;
	bool highestScoreSet = false;
	for (int i = 0; i < MAX_CLIENTS; i++) {
		if (gameLocal.entities[i] && gameLocal.entities[i]->IsType(hhPlayer::Type)) {
			hhPlayer *pl = static_cast<hhPlayer *>(gameLocal.entities[i]);
			if (!pl->wantSpectate) {
				if (!highestScoreSet || playerState[i].fragCount > highestScore) { //set the high scorer
					highestScore = playerState[i].fragCount;
					highScoreTeam = pl->team;
					mutipleTeamsScoredHigh = false;
					highestScoreSet = true;
				}
				else if (playerState[i].fragCount == highestScore && pl->team != highScoreTeam) { //someone not on the same team is tied
					mutipleTeamsScoredHigh = true;
				}
			}
		}
	}

	return mutipleTeamsScoredHigh;
}
//HUMANHEAD END

/*
================
idMultiplayerGame::NewState
================
*/
void idMultiplayerGame::NewState( gameState_t news, idPlayer *player ) {
	idBitMsg	outMsg;
	byte		msgBuf[MAX_GAME_MESSAGE_SIZE];
	int			i;

	assert( news != gameState );
	assert( !gameLocal.isClient );
	gameLocal.DPrintf( "%s -> %s\n", GameStateStrings[ gameState ], GameStateStrings[ news ] );
	switch( news ) {
		case GAMEON: {
			gameLocal.LocalMapRestart();
			outMsg.Init( msgBuf, sizeof( msgBuf ) );
			outMsg.WriteByte( GAME_RELIABLE_MESSAGE_RESTART );
			outMsg.WriteBits( 0, 1 );
			networkSystem->ServerSendReliableMessage( -1, outMsg );

			PlayGlobalSound( -1, SND_FIGHT );
			matchStartedTime = gameLocal.time;
			fragLimitTimeout = 0;
			for( i = 0; i < gameLocal.numClients; i++ ) {
				idEntity *ent = gameLocal.entities[ i ];
				if ( !ent || !ent->IsType( idPlayer::Type ) ) {
					continue;
				}
				idPlayer *p = static_cast<idPlayer *>( ent );
				p->SetLeader( false ); // don't carry the flag from previous games
				if ( gameLocal.gameType == GAME_TOURNEY && currentTourneyPlayer[ 0 ] != i && currentTourneyPlayer[ 1 ] != i ) {
					p->ServerSpectate( true );
					p->tourneyRank++;
				} else {
					int fragLimit = gameLocal.serverInfo.GetInt( "si_fragLimit" );
					int startingCount = ( gameLocal.gameType == GAME_LASTMAN ) ? fragLimit : 0;
					playerState[ i ].fragCount = startingCount;
					playerState[ i ].teamFragCount = startingCount;
					if ( !static_cast<idPlayer *>(ent)->wantSpectate ) {
						static_cast<idPlayer *>(ent)->ServerSpectate( false );
						if ( gameLocal.gameType == GAME_TOURNEY ) {
							p->tourneyRank = 0;
						}
					}
				}
				if ( CanPlay( p ) ) {
					p->lastManPresent = true;
				} else {
					p->lastManPresent = false;
				}
			}
			cvarSystem->SetCVarString( "ui_ready", "Not Ready" );
			switchThrottle[ 1 ] = 0;	// passby the throttle
			startFragLimit = gameLocal.serverInfo.GetInt( "si_fragLimit" );
			break;
		}
		case GAMEREVIEW: {
			nextState = INACTIVE;	// used to abort a game. cancel out any upcoming state change
			// set all players not ready and spectating
			for( i = 0; i < gameLocal.numClients; i++ ) {
				idEntity *ent = gameLocal.entities[ i ];
				if ( !ent || !ent->IsType( idPlayer::Type ) ) {
					continue;
				}
				static_cast< idPlayer *>( ent )->forcedReady = false;
				static_cast<idPlayer *>(ent)->ServerSpectate( true );
			}
			//HUMANHEAD rww
			bTeamsTied = CheckTeamsTied();
			//HUMANHEAD END
			UpdateWinsLosses( player );
			gameLocal.mpMapHost.ServerMatchEnded( Max( 2, cvarSystem->GetCVarInteger( "g_gameReviewPause" ) ) * 1000 );
			break;
		}
		case SUDDENDEATH: {
			PrintMessageEvent( -1, MSG_SUDDENDEATH );
			PlayGlobalSound( -1, SND_SUDDENDEATH );
			break;
		}
		case COUNTDOWN: {
			idBitMsg	outMsg;
			byte		msgBuf[ 128 ];

			warmupEndTime = gameLocal.time + 1000*cvarSystem->GetCVarInteger( "g_countDown" );

			outMsg.Init( msgBuf, sizeof( msgBuf ) );
			outMsg.WriteByte( GAME_RELIABLE_MESSAGE_WARMUPTIME );
			outMsg.WriteLong( warmupEndTime );
			networkSystem->ServerSendReliableMessage( -1, outMsg );

			break;
		}
		default:
			break;
	}

	gameState = news;
	if ( news == GAMEON || news == GAMEREVIEW ) {
		for ( i = 0; i < gameLocal.numClients; ++i ) {
			idEntity *entity = gameLocal.entities[i];
			if ( !entity || !entity->IsType( hhArtificialPlayer::Type ) ) {
				continue;
			}
			hhArtificialPlayer *bot = static_cast<hhArtificialPlayer *>( entity );
			if ( news == GAMEON ) {
				bot->OnBotMatchStart();
			} else {
				bot->OnBotMatchEnd( player == bot || bot->IsLeader() );
			}
		}
	}
}

/*
================
idMultiplayerGame::FillTourneySlots
NOTE: called each frame during warmup to keep the tourney slots filled
================
*/
void idMultiplayerGame::FillTourneySlots( ) {
	int i, j, rankmax, rankmaxindex;
	idEntity *ent;
	idPlayer *p;

	// fill up the slots based on tourney ranks
	for ( i = 0; i < 2; i++ ) {
		if ( currentTourneyPlayer[ i ] != -1 ) {
			continue;
		}
		rankmax = -1;
		rankmaxindex = -1;
		for ( j = 0; j < gameLocal.numClients; j++ ) {
			ent = gameLocal.entities[ j ];
			if ( !ent || !ent->IsType( idPlayer::Type ) ) {
				continue;
			}
			if ( currentTourneyPlayer[ 0 ] == j || currentTourneyPlayer[ 1 ] == j ) {
				continue;
			}
			p = static_cast< idPlayer * >( ent );
			if ( p->wantSpectate ) {
				continue;
			}
			if ( p->tourneyRank >= rankmax ) {
				// when ranks are equal, use time in game
				if ( p->tourneyRank == rankmax ) {
					assert( rankmaxindex >= 0 );
					if ( p->spawnedTime > static_cast< idPlayer * >( gameLocal.entities[ rankmaxindex ] )->spawnedTime ) {
						continue;
					}
				}
				rankmax = static_cast< idPlayer * >( ent )->tourneyRank;
				rankmaxindex = j;
			}
		}
		currentTourneyPlayer[ i ] = rankmaxindex; // may be -1 if we found nothing
	}
}

/*
================
idMultiplayerGame::UpdateTourneyLine
we manipulate tourneyRank on player entities for internal ranking. it's easier to deal with.
but we need a real wait list to be synced down to clients for GUI
ignore current players, ignore wantSpectate
================
*/
void idMultiplayerGame::UpdateTourneyLine( void ) {
	int i, j, imax, max, globalmax = -1;
	idPlayer *p;

	assert( !gameLocal.isClient );
	if ( gameLocal.gameType != GAME_TOURNEY ) {
		return;
	}

	for ( j = 1; j <= gameLocal.numClients; j++ ) {
		max = -1; imax = -1;
		for ( i = 0; i < gameLocal.numClients; i++ ) {
			if ( currentTourneyPlayer[ 0 ] == i || currentTourneyPlayer[ 1 ] == i ) {
				continue;
			}
			p = static_cast< idPlayer * >( gameLocal.entities[ i ] );
			if ( !p || p->wantSpectate ) {
				continue;
			}
			if ( p->tourneyRank > max && ( globalmax == -1 || p->tourneyRank < globalmax ) ) {
				imax = i;
				max = p->tourneyRank;
			}
		}
		if ( imax == -1 ) {
			break;
		}

		idBitMsg outMsg;
		byte msgBuf[1024];
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_TOURNEYLINE );
		outMsg.WriteByte( j );
		networkSystem->ServerSendReliableMessage( imax, outMsg );

		globalmax = max;
	}
}

/*
================
idMultiplayerGame::CycleTourneyPlayers
================
*/
void idMultiplayerGame::CycleTourneyPlayers( ) {
	int i;
	idEntity *ent;
	idPlayer *player;

	currentTourneyPlayer[ 0 ] = -1;
	currentTourneyPlayer[ 1 ] = -1;
	// if any, winner from last round will play again
	if ( lastWinner != -1 ) {
		idEntity *ent = gameLocal.entities[ lastWinner ];
		if ( ent && ent->IsType( idPlayer::Type ) ) {
			currentTourneyPlayer[ 0 ] = lastWinner;		
		}
	}
	FillTourneySlots( );
	// force selected players in/out of the game and update the ranks
	for ( i = 0 ; i < gameLocal.numClients ; i++ ) {
		if ( currentTourneyPlayer[ 0 ] == i || currentTourneyPlayer[ 1 ] == i ) {
			player = static_cast<idPlayer *>( gameLocal.entities[ i ] );
			player->ServerSpectate( false );
		} else {
			ent = gameLocal.entities[ i ];
			if ( ent && ent->IsType( idPlayer::Type ) ) {
				player = static_cast<idPlayer *>( gameLocal.entities[ i ] );
				player->ServerSpectate( true );
			}
		}
	}
	UpdateTourneyLine();
}

/*
================
idMultiplayerGame::ResetVoteState
================
*/
void idMultiplayerGame::ResetVoteState( void ) {
	vote = VOTE_NONE;
	voteTimeOut = 0;
	voteExecTime = 0;
	yesVotes = 0;
	noVotes = 0;
	voteEligibleCount = 0;
	voteKickClientNum = -1;
	voteKickSpawnId = -1;
	voted = false;
	voteValue.Clear();
	voteString.Clear();
	for ( int i = 0; i < MAX_CLIENTS; i++ ) {
		playerState[ i ].vote = PLAYER_VOTE_NONE;
	}
}

/*
================
idMultiplayerGame::AbortActiveVote
================
*/
void idMultiplayerGame::AbortActiveVote( void ) {
	if ( vote == VOTE_NONE && voteExecTime == 0 ) {
		return;
	}
	if ( vote != VOTE_NONE ) {
		ClientUpdateVote( VOTE_ABORTED, yesVotes, noVotes );
	}
	ResetVoteState();
}

/*
================
idMultiplayerGame::VoteKickTargetCurrent
================
*/
bool idMultiplayerGame::VoteKickTargetCurrent( void ) const {
	if ( vote != VOTE_KICK ) {
		return true;
	}
	return IsCurrentVotePlayerTarget( voteKickClientNum, voteKickSpawnId ) &&
		!IsBotVotePlayerSlot( voteKickClientNum ) &&
		voteKickClientNum != gameLocal.localClientNum;
}

/*
================
idMultiplayerGame::ExecuteVote
the votes are checked for validity/relevance before they are started
we re-verify kick target identity at execution time
================
*/
void idMultiplayerGame::ExecuteVote( void ) {
	ExecuteVoteInternal( vote, voteValue.c_str(), voteKickClientNum, voteKickSpawnId );
}

void idMultiplayerGame::ExecuteVoteInternal( vote_flags_t execVote, const char *execValue, int execKickClient, int execKickSpawnId ) {
	bool needRestart;
	switch ( execVote ) {
		case VOTE_RESTART:
			gameLocal.MapRestart();
			break;
		case VOTE_TIMELIMIT:
			si_timeLimit.SetInteger( atoi( execValue ) );
			needRestart = gameLocal.NeedRestart();
			cmdSystem->BufferCommandText( CMD_EXEC_NOW, "rescanSI" );
			if ( needRestart ) {
				cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "nextMap\n" );
			}
			break;
		case VOTE_FRAGLIMIT:
			si_fragLimit.SetInteger( atoi( execValue ) );
			needRestart = gameLocal.NeedRestart();
			cmdSystem->BufferCommandText( CMD_EXEC_NOW, "rescanSI" );
			if ( needRestart ) {
				cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "nextMap\n" );
			}
			break;
		case VOTE_GAMETYPE:
			si_gameType.SetString( execValue );
			gameLocal.MapRestart();
			break;
		case VOTE_KICK: {
			if ( IsCurrentVotePlayerTarget( execKickClient, execKickSpawnId ) &&
					!IsBotVotePlayerSlot( execKickClient ) &&
					execKickClient != gameLocal.localClientNum ) {
				cmdSystem->BufferCommandText( CMD_EXEC_NOW, va( "kick %d\n", execKickClient ) );
			} else {
				common->Warning( "Ignoring vote execution for stale or invalid kick slot %d", execKickClient );
			}
			break;
		}
		case VOTE_MAP:
			si_map.SetString( execValue );
			gameLocal.MapRestart();
			break;
		case VOTE_SPECTATORS:
			si_spectators.SetBool( !si_spectators.GetBool() );
			needRestart = gameLocal.NeedRestart();
			cmdSystem->BufferCommandText( CMD_EXEC_NOW, "rescanSI" );
			if ( needRestart ) {
				cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "nextMap\n" );
			}
			break;
		case VOTE_NEXTMAP:
			cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "serverNextMap\n" );
			break;
		case VOTE_RANDOMMAP: {
			idStr randomMap;
			if ( gameLocal.mpMapHost.ServerSelectRandomMap( randomMap ) ) {
				si_map.SetString( randomMap.c_str() );
				gameLocal.MapRestart();
			} else {
				cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "serverNextMap\n" );
			}
			break;
		}
		default:
			break;
	}
}

/*
================
idMultiplayerGame::CheckVote
================
*/
void idMultiplayerGame::CheckVote( void ) {
	if ( vote == VOTE_NONE ) {
		return;
	}

	// Re-check kick target identity every tick, including during the post-pass
	// execution delay, so a disconnect or slot reuse can never kick someone else.
	if ( !VoteKickTargetCurrent() ) {
		AbortActiveVote();
		return;
	}

	if ( voteExecTime ) {
		if ( gameLocal.time > voteExecTime ) {
			const vote_flags_t execVote = vote;
			const idStr execValue = voteValue;
			const int execKickClient = voteKickClientNum;
			const int execKickSpawnId = voteKickSpawnId;
			ClientUpdateVote( VOTE_RESET, 0, 0 );
			ResetVoteState();
			ExecuteVoteInternal( execVote, execValue.c_str(), execKickClient, execKickSpawnId );
		}
		return;
	}

	// The electorate is frozen at vote start (bots are never included).
	// Disconnects cannot lower the denominator or hand a late joiner a ballot.
	if ( voteEligibleCount <= 0 ) {
		AbortActiveVote();
		return;
	}

	int connectedEligible = 0;
	int waitingConnected = 0;
	const int clientLimit = Min( gameLocal.numClients, MAX_CLIENTS );
	for ( int i = 0; i < clientLimit; i++ ) {
		if ( !IsValidVotePlayerSlot( i ) || !playerState[ i ].ingame || IsBotVotePlayerSlot( i ) ) {
			continue;
		}
		if ( playerState[ i ].vote != PLAYER_VOTE_NONE ) {
			connectedEligible++;
			if ( playerState[ i ].vote == PLAYER_VOTE_WAIT ) {
				waitingConnected++;
			}
		}
	}
	if ( connectedEligible <= 0 ) {
		AbortActiveVote();
		return;
	}

	const int passPercent = idMath::ClampInt( 1, 100, g_votePercent.GetInteger() );
	if ( yesVotes * 100 >= voteEligibleCount * passPercent ) {
		ClientUpdateVote( VOTE_PASSED, yesVotes, noVotes );
		voteExecTime = gameLocal.time + VOTE_EXEC_DELAY_MSEC;
		return;
	}

	const int maxPossibleYes = Min( voteEligibleCount - noVotes, yesVotes + waitingConnected );
	if ( gameLocal.time > voteTimeOut || maxPossibleYes * 100 < voteEligibleCount * passPercent ) {
		ClientUpdateVote( VOTE_FAILED, yesVotes, noVotes );
		ResetVoteState();
		return;
	}
}

/*
================
idMultiplayerGame::Warmup
================
*/
bool idMultiplayerGame::Warmup() {
	return ( gameState == WARMUP );
}

/*
================
idMultiplayerGame::Run
================
*/
void idMultiplayerGame::Run() {
	int i, timeLeft;
	idPlayer *player;
	int gameReviewPause;

	assert( gameLocal.isMultiplayer );
	assert( !gameLocal.isClient );

	pureReady = true;

	if ( gameState == INACTIVE ) {
		lastGameType = gameLocal.gameType;
		NewState( WARMUP );
	}

	CheckVote();
	gameLocal.mpMapHost.ServerThink();

	CheckRespawns();
	XmitVoiceData();

	const bool switchNow = nextState != INACTIVE && gameLocal.time > nextStateSwitch;
	if ( switchNow ) {
		NewState( nextState );
		nextState = INACTIVE;
	}

	// don't update the ping every frame to save bandwidth
	if ( gameLocal.time > pingUpdateTime ) {
		for ( i = 0; i < gameLocal.numClients; i++ ) {
			// openPR06: a bot is an entity in a client slot the server never
			// connected, whose ping it reports as 99999; it runs in the
			// server's own frame, so it has none.
			idEntity *ent = gameLocal.entities[ i ];
			if ( ent != NULL && ent->IsType( hhArtificialPlayer::Type ) ) {
				playerState[i].ping = 0;
				continue;
			}
			playerState[i].ping = networkSystem->ServerGetClientPing( i );
		}
		pingUpdateTime = gameLocal.time + 1000;
	}

	warmupText = "";

	switch( gameState ) {
		case GAMEREVIEW: {
			if ( nextState == INACTIVE ) {
				gameReviewPause = cvarSystem->GetCVarInteger( "g_gameReviewPause" );
				nextState = NEXTGAME;
				nextStateSwitch = gameLocal.time + 1000 * gameReviewPause;
			}
			break;
		}
		case NEXTGAME: {
			// Advance only on entry. The restart may sit in the command
			// buffer for several frames, while NextMap consumes a vote or
			// moves the rotation cursor each time it is called.
			if ( switchNow ) {
				if ( gameLocal.NextMap() ) {
					cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "serverMapRestart\n" );
					return;
				}
				NewState( WARMUP );
				if ( gameLocal.gameType == GAME_TOURNEY ) {
					CycleTourneyPlayers();
				}
				// put everyone back in from endgame spectate
				for ( i = 0; i < gameLocal.numClients; i++ ) {
					idEntity *ent = gameLocal.entities[ i ];
					if ( ent && ent->IsType( idPlayer::Type ) ) {
						if ( !static_cast< idPlayer * >( ent )->wantSpectate ) {
							CheckRespawns( static_cast<idPlayer *>( ent ) );
						}
					}
				}
			}
			break;
		}
		case WARMUP: {
			if ( AllPlayersReady() ) {
				NewState( COUNTDOWN );
				nextState = GAMEON;
				nextStateSwitch = gameLocal.time + 1000 * cvarSystem->GetCVarInteger( "g_countDown" );
			}
			//HUMANHEAD rww - use proper lang string
			//warmupText = "Warming up.. waiting for players to get ready";
			warmupText = common->GetLanguageDict()->GetString( "#str_09001" );
			//HUMANHEAD END
			one = two = three = false;
			break;
		}
		case COUNTDOWN: {
			timeLeft = ( nextStateSwitch - gameLocal.time ) / 1000 + 1;
			if ( timeLeft == 3 && !three ) {
				PlayGlobalSound( -1, SND_THREE );
				three = true;
			} else if ( timeLeft == 2 && !two ) {
				PlayGlobalSound( -1, SND_TWO );
				two = true;
			} else if ( timeLeft == 1 && !one ) {
				PlayGlobalSound( -1, SND_ONE );
				one = true;
			}
			//HUMANHEAD rww - use proper lang string
			//warmupText = va( "Match starts in %i", timeLeft );
			warmupText = va( "%s%i", common->GetLanguageDict()->GetString( "#str_09000" ), timeLeft );
			//HUMANHEAD END
			break;
		}
		case GAMEON: {
			player = FragLimitHit();
			if ( player ) {
				// delay between detecting frag limit and ending game. let the death anims play
				//HUMANHEAD rww - no sudden death concept
				/*
				if ( !fragLimitTimeout ) {
					common->DPrintf( "enter FragLimit timeout, player %d is leader\n", player->entityNumber );
					fragLimitTimeout = gameLocal.time + FRAGLIMIT_DELAY;
				}
				*/
				if ( gameLocal.time > fragLimitTimeout ) {
					NewState( GAMEREVIEW, player );
					PrintMessageEvent( -1, MSG_FRAGLIMIT, player->entityNumber );
				}
			} else {
				//HUMANHEAD rww - no sudden death concept
				/*
				if ( fragLimitTimeout ) {
					// frag limit was hit and cancelled. means the two teams got even during FRAGLIMIT_DELAY
					// enter sudden death, the next frag leader will win
					SuddenRespawn();
					PrintMessageEvent( -1, MSG_HOLYSHIT );
					fragLimitTimeout = 0;
					NewState( SUDDENDEATH );
				} else*/ if ( TimeLimitHit() ) {
					player = FragLeader();
					if ( !player ) {
						NewState( SUDDENDEATH );
					} else {
						NewState( GAMEREVIEW, player );
						PrintMessageEvent( -1, MSG_TIMELIMIT );
					}
				}
			}
			break;
		}
		case SUDDENDEATH: {
			player = FragLeader();
			if ( player ) {
				if ( !fragLimitTimeout ) {
					common->DPrintf( "enter sudden death FragLeader timeout, player %d is leader\n", player->entityNumber );
					fragLimitTimeout = gameLocal.time + FRAGLIMIT_DELAY;
				}
				if ( gameLocal.time > fragLimitTimeout ) {
					NewState( GAMEREVIEW, player );
					PrintMessageEvent( -1, MSG_FRAGLIMIT, player->entityNumber );
				}
			} else if ( fragLimitTimeout ) {
				SuddenRespawn();
				PrintMessageEvent( -1, MSG_HOLYSHIT );
				fragLimitTimeout = 0;
			}
			break;
		}
	}
}

/*
================
idMultiplayerGame::UpdateMainGui
================
*/
void idMultiplayerGame::UpdateMainGui( void ) {
	int i;
	mainGui->SetStateInt( "readyon", gameState == WARMUP ? 1 : 0 );
//	mainGui->SetStateInt( "readyoff", gameState != WARMUP ? 1 : 0 );	//HUMANHEAD pdm
	idStr strReady = cvarSystem->GetCVarString( "ui_ready" );
	if ( strReady.Icmp( "ready") == 0 ){
		strReady = common->GetLanguageDict()->GetString( "#str_04248" );
	} else {
		strReady = common->GetLanguageDict()->GetString( "#str_04247" );
	}
	mainGui->SetStateString( "ui_ready", strReady );
	mainGui->SetStateInt( "teamon", gameLocal.gameType == GAME_TDM ? 1 : 0 );
//	mainGui->SetStateInt( "teamoff", gameLocal.gameType != GAME_TDM ? 1 : 0 );	//HUMANHEAD pdm
	if ( gameLocal.gameType == GAME_TDM ) {
		idPlayer *p = gameLocal.GetClientByNum( gameLocal.localClientNum );
		if ( p != NULL ) {
			mainGui->SetStateInt( "team", p->team );
		}
	}
	// setup vote
//	mainGui->SetStateInt( "voteon", ( vote != VOTE_NONE && !voted ) ? 1 : 0 );	//HUMANHEAD pdm
//	mainGui->SetStateInt( "voteoff", ( vote != VOTE_NONE && !voted ) ? 0 : 1 );	//HUMANHEAD pdm
	// last man hack
//	mainGui->SetStateInt( "isLastMan", gameLocal.gameType == GAME_LASTMAN ? 1 : 0 ); //HUMANHEAD pdm
	// send the current serverinfo values
	for ( i = 0; i < gameLocal.serverInfo.GetNumKeyVals(); i++ ) {
		const idKeyValue *keyval = gameLocal.serverInfo.GetKeyVal( i );
		mainGui->SetStateString( keyval->GetKey(), keyval->GetValue() );
	}

	// HUMANHEAD pdm
	mainGui->SetStateInt( "activevote", ( vote != VOTE_NONE ) ? 1 : 0 );
	mainGui->SetStateInt( "registeredvote", ( vote != VOTE_NONE && voted ) ? 1 : 0 );
	if ( vote != VOTE_NONE ) {
		const int secondsLeft = ( Max( 0, voteTimeOut - gameLocal.time ) + 999 ) / 1000;
		mainGui->SetStateInt( "votetime", secondsLeft );
		const char *voteFormat = common->GetLanguageDict()->GetString( "#str_00627" );
		mainGui->SetStateString( "vote", va( voteFormat, voteString.c_str(), yesVotes, noVotes ) );
	} else {
		mainGui->SetStateString( "vote", "" );
		mainGui->SetStateInt( "votetime", 0 );
	}
	// HUMANHEAD END

	mainGui->StateChanged( gameLocal.time );
#if defined( __linux__ )
	// replacing the oh-so-useful s_reverse with sound backend prompt
	mainGui->SetStateString( "driver_prompt", "1" );
#else
	mainGui->SetStateString( "driver_prompt", "0" );
#endif
}

void idMultiplayerGame::PopulateKickChoices( void ) {
	if ( mainGui == NULL ) {
		return;
	}
	idStr kickList;
	kickVoteCount = 0;
	for ( int i = 0; i < MAX_CLIENTS; i++ ) {
		kickVoteMap[ i ] = -1;
		kickVoteSpawnId[ i ] = -1;
	}
	const int clientLimit = Min( gameLocal.numClients, MAX_CLIENTS );
	for ( int i = 0; i < clientLimit; i++ ) {
		if ( !IsValidVotePlayerSlot( i ) || IsBotVotePlayerSlot( i ) || i == gameLocal.localClientNum ) {
			continue;
		}
		if ( kickList.Length() ) {
			kickList += ";";
		}
		kickList += va( "\"%d - %s\"", i, gameLocal.userInfo[ i ].GetString( "ui_name" ) );
		kickVoteMap[ kickVoteCount ] = i;
		kickVoteSpawnId[ kickVoteCount ] = gameLocal.spawnIds[ i ];
		kickVoteCount++;
	}
	mainGui->SetStateString( "kickChoices", kickList );
}

/*
================
idMultiplayerGame::StartMenu
================
*/
idUserInterface* idMultiplayerGame::StartMenu( void ) {

	if ( mainGui == NULL ) {
		return NULL;
	}

	int i;
	if ( currentMenu ) {
		currentMenu = 0;
		cvarSystem->SetCVarBool( "ui_chat", false );
	} else {
		if ( nextMenu >= 2 ) {
			currentMenu = nextMenu;
		} else {
			// for default and explicit
			currentMenu = 1;
		}
		cvarSystem->SetCVarBool( "ui_chat", true );
	}
	nextMenu = 0;
	gameLocal.sessionCommand = "";	// in case we used "game_startMenu" to trigger the menu
	if ( currentMenu == 1 ) {
		UpdateMainGui();

		// UpdateMainGui sets most things, but it doesn't set these because
		// it'd be pointless and/or harmful to set them every frame (for various reasons)
		// Currenty the gui doesn't update properly if they change anyway, so we'll leave it like this.

		// setup callvote
		if ( vote == VOTE_NONE ) {
			const bool votingAllowed = gameLocal.serverInfo.GetBool( "si_allowVoting", "1" );
			bool callvote_ok = false;
			for ( i = 0; i < VOTE_COUNT; i++ ) {
				// flag on means vote is denied, so default value 0 means all votes and -1 disables
				const bool allowed = votingAllowed && !( g_voteFlags.GetInteger() & ( 1 << i ) );
				mainGui->SetStateInt( va( "vote%d", i ), allowed ? 1 : 0 );
				if ( allowed ) {
					callvote_ok = true;
				}
			}
			mainGui->SetStateInt( "callvote", callvote_ok ? 1 : 0 );
		} else {
			mainGui->SetStateInt( "callvote", 2 );
		}

		PopulateKickChoices();

		mainGui->SetStateString( "chattext", "" );
		mainGui->Activate( true, gameLocal.time );
		return mainGui;
	} else if ( currentMenu == 2 ) {
		// the setup is done in MessageMode
		msgmodeGui->Activate( true, gameLocal.time );
		cvarSystem->SetCVarBool( "ui_chat", true );
		return msgmodeGui;
	}
	return NULL;
}

/*
================
idMultiplayerGame::DisableMenu
================
*/
void idMultiplayerGame::DisableMenu( void ) {
	gameLocal.sessionCommand = "";	// in case we used "game_startMenu" to trigger the menu
	if ( currentMenu == 1 ) {
		mainGui->Activate( false, gameLocal.time );
	} else if ( currentMenu == 2 ) {
		msgmodeGui->Activate( false, gameLocal.time );
	}
	currentMenu = 0;
	nextMenu = 0;
	cvarSystem->SetCVarBool( "ui_chat", false );
}

/*
================
idMultiplayerGame::SetMapShot
================
*/
void idMultiplayerGame::SetMapShot( void ) {
	char screenshot[ MAX_STRING_CHARS ];
	int mapNum = mapList->GetSelection( NULL, 0 );
	const idDict *dict = NULL;
	if ( mapNum >= 0 ) {
		dict = fileSystem->GetMapDecl( mapNum );
	}
	fileSystem->FindMapScreenshot( dict ? dict->GetString( "path" ) : "", screenshot, MAX_STRING_CHARS );
	mainGui->SetStateString( "current_levelshot", screenshot );
}

/*
================
idMultiplayerGame::HandleGuiCommands
================
*/
const char* idMultiplayerGame::HandleGuiCommands( const char *_menuCommand ) {
	idUserInterface	*currentGui;
	const char		*voteValue;
	int				vote_clientNum;
	int				icmd;
	idCmdArgs		args;

	if ( !_menuCommand[ 0 ] ) {
		common->Printf( "idMultiplayerGame::HandleGuiCommands: empty command\n" );
		return "continue";
	}
	assert( currentMenu );
	if ( currentMenu == 1 ) {
		currentGui = mainGui;
	} else {
		currentGui = msgmodeGui;
	}

	args.TokenizeString( _menuCommand, false );

	for( icmd = 0; icmd < args.Argc(); ) {
		const char *cmd = args.Argv( icmd++ );

		if ( !idStr::Icmp( cmd,	";"	) )	{
			continue;
		} else if (	!idStr::Icmp( cmd, "video" ) ) {
			idStr vcmd;
			if ( args.Argc() - icmd	>= 1 ) {
				vcmd = args.Argv( icmd++ );
			}

			int	oldSpec	= cvarSystem->GetCVarInteger( "com_imageQuality" );

			if ( idStr::Icmp( vcmd,	"low" )	== 0 ) {
				cvarSystem->SetCVarInteger(	"com_imageQuality", 0 );
			} else if (	idStr::Icmp( vcmd, "medium"	) == 0 ) {
				cvarSystem->SetCVarInteger(	"com_imageQuality", 1 );
			} else	if ( idStr::Icmp( vcmd,	"high" ) ==	0 )	{
				cvarSystem->SetCVarInteger(	"com_imageQuality", 2 );
			//} else	if ( idStr::Icmp( vcmd,	"ultra"	) == 0 ) {
			//	cvarSystem->SetCVarInteger(	"com_machineSpec", 3 );
			} else if (	idStr::Icmp( vcmd, "recommended" ) == 0	) {
				cmdSystem->BufferCommandText( CMD_EXEC_NOW,	"setMachineSpec\n" );
			}

			if ( oldSpec !=	cvarSystem->GetCVarInteger(	"com_imageQuality" ) ) {
				currentGui->SetStateInt( "com_imageQuality",	cvarSystem->GetCVarInteger(	"com_imageQuality" ) );
				currentGui->StateChanged( gameLocal.realClientTime );
				//cmdSystem->BufferCommandText( CMD_EXEC_NOW,	"execMachineSpec\n"	);
				cmdSystem->BufferCommandText( CMD_EXEC_NOW, "execImageQuality\n" );
			}

			if ( idStr::Icmp( vcmd,	"restart" )	 ==	0) {
				cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "vid_restart\n" );
			}

			continue;
		} else if (	!idStr::Icmp( cmd, "play" )	) {
			if ( args.Argc() - icmd	>= 1 ) {
				idStr snd =	args.Argv( icmd++ );
				int	channel	= 1;
				if ( snd.Length() == 1 ) {
					channel	= atoi(	snd	);
					snd	= args.Argv( icmd++	);
				}
				gameSoundWorld->PlayShaderDirectly(	snd, channel );
			}
			continue;
/* HUMANHEAD pdm: removed
		} else if (	!idStr::Icmp( cmd, "mpSkin"	) )	{
			idStr skin;
			if ( args.Argc() - icmd	>= 1 ) {
				skin = args.Argv( icmd++ );
				cvarSystem->SetCVarString( "ui_skin", skin );
			}
			SetMenuSkin();
			continue;
*/
		} else if (	!idStr::Icmp( cmd, "quit" )	) {
			cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "quit\n"	);
			return NULL;
		} else if (	!idStr::Icmp( cmd, "disconnect"	) )	{
			cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "disconnect\n" );
			return NULL;
		} else if (	!idStr::Icmp( cmd, "close" ) ) {
			DisableMenu( );
			return NULL;
		} else if (	!idStr::Icmp( cmd, "spectate" )	) {
			ToggleSpectate();
			DisableMenu( );
			return NULL;
		} else if (	!idStr::Icmp( cmd, "chatmessage" ) ) {
			const bool teamMode = currentGui->State().GetInt( "messagemode" ) != 0;
			char cleanChat[ 128 ];
			SanitizeText( currentGui->State().GetString( "chattext" ), cleanChat, sizeof( cleanChat ), 120 );
			if ( cleanChat[ 0 ] != '\0' ) {
				const char *localName = cvarSystem->GetCVarString( "ui_name" );
				if ( gameLocal.isClient ) {
					idBitMsg outMsg;
					byte msgBuf[ 256 ];
					outMsg.Init( msgBuf, sizeof( msgBuf ) );
					outMsg.WriteByte( teamMode ? GAME_RELIABLE_MESSAGE_TCHAT : GAME_RELIABLE_MESSAGE_CHAT );
					outMsg.WriteString( localName );
					outMsg.WriteString( cleanChat, -1, false );
					networkSystem->ClientSendReliableMessage( outMsg );
				} else {
					ProcessChatMessage( gameLocal.localClientNum, teamMode, localName, cleanChat, NULL );
				}
			}
			currentGui->SetStateString(	"chattext",	"" );
			if ( currentMenu ==	1 )	{
				return "continue";
			} else {
				DisableMenu();
				return NULL;
			}
		} else if (	!idStr::Icmp( cmd, "readytoggle" ) ) {
			ToggleReady( );
			DisableMenu( );
			return NULL;
		} else if (	!idStr::Icmp( cmd, "teamtoggle"	) )	{
			ToggleTeam(	);
			DisableMenu( );
			return NULL;
		} else if (	!idStr::Icmp( cmd, "callVote" )	) {
			vote_flags_t voteIndex = (vote_flags_t)mainGui->State().GetInt(	"voteIndex"	);
			if ( voteIndex == VOTE_MAP ) {
				int mapNum = mapList->GetSelection( NULL, 0 );
				if ( mapNum >= 0 ) {
					const idDict *dict = fileSystem->GetMapDecl( mapNum );
					if ( dict ) {
						ClientCallVote( VOTE_MAP, dict->GetString( "path" ) );
					}
				}
			} else {
				voteValue =	mainGui->State().GetString(	"str_voteValue"	);
				if ( voteIndex == VOTE_KICK	) {
					int kickIdx = -1;
					if ( kickVoteCount > 0 && ParseVoteIntegerRange( voteValue, 0, kickVoteCount - 1, kickIdx ) ) {
						vote_clientNum = kickVoteMap[ kickIdx ];
						if ( vote_clientNum >= 0 && vote_clientNum < MAX_CLIENTS ) {
							ClientCallVote(	voteIndex, va( "%d", vote_clientNum	), kickVoteSpawnId[ kickIdx ] );
						}
					}
				} else {
					ClientCallVote(	voteIndex, voteValue );
				}
			}
			DisableMenu();
			return NULL;
		} else if (	!idStr::Icmp( cmd, "voteyes" ) ) {
			CastVote( gameLocal.localClientNum,	true );
			DisableMenu();
			return NULL;
		} else if (	!idStr::Icmp( cmd, "voteno"	) )	{
			CastVote( gameLocal.localClientNum,	false );
			DisableMenu();
			return NULL;
		} else if ( !idStr::Icmp( cmd, "bind" ) ) {
			if ( args.Argc() - icmd >= 2 ) {
				idStr key = args.Argv( icmd++ );
				idStr bind = args.Argv( icmd++ );
				key.Replace( "\"", "" ); key.Replace( "\n", "" ); key.Replace( "\r", "" ); key.Replace( ";", "" );
				bind.Replace( "\"", "" ); bind.Replace( "\n", "" ); bind.Replace( "\r", "" ); bind.Replace( ";", "" );
				cmdSystem->BufferCommandText( CMD_EXEC_NOW, va( "bindunbindtwo \"%s\" \"%s\"\n", key.c_str(), bind.c_str() ) );
				mainGui->SetKeyBindingNames();
			}
			continue;
		} else if ( !idStr::Icmp( cmd, "clearbind" ) ) {
			if ( args.Argc() - icmd >= 1 ) {
				idStr bind = args.Argv( icmd++ );
				bind.Replace( "\"", "" ); bind.Replace( "\n", "" ); bind.Replace( "\r", "" ); bind.Replace( ";", "" );
				cmdSystem->BufferCommandText( CMD_EXEC_NOW, va( "unbind \"%s\"\n", bind.c_str() ) );
				mainGui->SetKeyBindingNames();
			}
			continue;

		// HUMANHEAD pdm: Model list
		} else if ( !idStr::Icmp( cmd, "ModelScan" ) ) {
			idStr name;
			idStr text;

			// skip precaching all player models
			bool oldPrecache = g_precache.GetBool();
			g_precache.SetBool(false);
			const idDecl *playerDef = declManager->FindType(DECL_ENTITYDEF, GAME_PLAYERDEFNAME_MP, false);
			g_precache.SetBool(oldPrecache);

			if (playerDef) {
				const idDict *playerDict = &static_cast<const idDeclEntityDef *>(playerDef)->dict;
				const idKeyValue *kv = playerDict->MatchPrefix("model_mp", NULL);
				while (kv != NULL) {
					idStr tmp = kv->GetKey();
					tmp.StripLeading("model_mp");
					int index = atoi(tmp.c_str());

					text = playerDict->GetString(va("mtr_modelPortrait%d", index), "guis/assets/menu/questionmark");
					mainGui->SetStateString(va("mp_modelportrait%d", index), text);

					text = playerDict->GetString(va("text_modelname%d", index));
					text = common->GetLanguageDict()->GetString(text.c_str());
					mainGui->SetStateString(va("mp_modelname%d", index), text);

					kv = playerDict->MatchPrefix("model_mp", kv);
				}

				// set current selection
				int currentModel = cvarSystem->GetCVarInteger("ui_modelNum");
				mainGui->SetStateString("mp_currentmodelportrait", mainGui->GetStateString(va("mp_modelportrait%d", currentModel)));
				mainGui->SetStateString("mp_currentmodelname", mainGui->GetStateString(va("mp_modelname%d", currentModel)));
			}
			continue;
		} else if ( !idStr::Icmp( cmd, "click_modelList" ) ) {
			if ( icmd < args.Argc() ) {
				int modelNum = atoi( args.Argv( icmd++ ) );
				idStr modelPortrait = mainGui->GetStateString(va("mp_modelportrait%d", modelNum));
				if (modelPortrait.Length()) {
					cvarSystem->SetCVarInteger("ui_modelNum", modelNum);
					mainGui->SetStateString("mp_currentmodelportrait", modelPortrait.c_str());
					mainGui->SetStateString("mp_currentmodelname", mainGui->GetStateString(va("mp_modelname%d", modelNum)));
				}
			}
			continue;
		// HUMANHEAD END

		} else if (	!idStr::Icmp( cmd, "MAPScan" ) ) {
			const char *gametype = gameLocal.serverInfo.GetString( "si_gameType" );
			if ( gametype == NULL || *gametype == 0 || idStr::Icmp( gametype, "singleplayer" ) == 0 ) {
				gametype = "Deathmatch";
			}

			int i, num;
			idStr si_map = gameLocal.serverInfo.GetString("si_map");
			const idDict *dict;

			//HUMANHEAD PCF rww 05/09/06 - avoid caching map dictionary media when we run through the map defs
			assert(cvarSystem);
			bool oldPrecache = cvarSystem->GetCVarBool("com_precache");
			cvarSystem->SetCVarBool("com_precache", false);
			//HUMANHEAD END

			mapList->Clear();
			mapList->SetSelection( -1 );
			num = fileSystem->GetNumMaps();
			for ( i = 0; i < num; i++ ) {
				dict = fileSystem->GetMapDecl( i );
				if ( IsMultiplayerMapDecl( dict ) ) {
					const char *mapName = dict->GetString( "name" );
					if ( mapName[0] == '\0' ) {
						mapName = dict->GetString( "path" );
					}
					mapName = common->GetLanguageDict()->GetString( mapName );
					mapList->Add( i, mapName );
					if ( !si_map.Icmp( dict->GetString( "path" ) ) ) {
						mapList->SetSelection( mapList->Num() - 1 );
					}
				}
			}
			//HUMANHEAD PCF rww 05/09/06 - avoid caching map dictionary media when we run through the map defs
			cvarSystem->SetCVarBool("com_precache", oldPrecache);
			//HUMANHEAD END

			// set the current level shot
			SetMapShot(	);
			return "continue";
		} else if (	!idStr::Icmp( cmd, "click_maplist" ) ) {
			SetMapShot(	);
			return "continue";
		} else if ( !idStr::Icmp( cmd, "mpQueueSelected" ) ) {
			int mapNum = mapList->GetSelection( NULL, 0 );
			if ( mapNum >= 0 ) {
				const idDict *dict = fileSystem->GetMapDecl( mapNum );
				if ( dict != NULL ) {
					gameLocal.mpMapHost.ClientQueueMap( dict->GetString( "path" ) );
				}
			}
			return "continue";
		} else if ( !idStr::Icmp( cmd, "mpQueueClear" ) ) {
			gameLocal.mpMapHost.ClientQueueClear();
			return "continue";
		} else if ( strstr( cmd, "sound" ) == cmd ) {
			// pass that back to the core, will know what to do with it
			return _menuCommand;
		}
		// HUMANHEAD pdm
		else if ( !idStr::Icmp( cmd, "main" ) ) {
			DisableMenu();
			return _menuCommand;
		}
		// HUMANHEAD END
		common->Printf(	"idMultiplayerGame::HandleGuiCommands: '%s'	unknown\n",	cmd	);

	}
	return "continue";
}

static void PopulateVoteHudState( idUserInterface *gui, idMultiplayerGame::vote_flags_t vote,
		const idStr &voteString, int yesVotes, int noVotes, int voteEligibleCount,
		int voteTimeOut, bool voted );

/*
================
idMultiplayerGame::Draw
================
*/
bool idMultiplayerGame::Draw( int clientNum ) {
	hhPlayer *player, *viewPlayer; //HUMANHEAD rww - changed to hhPlayer

	// clear the render entities for any players that don't need
	// icons and which might not be thinking because they weren't in
	// the last snapshot.
	for ( int i = 0; i < gameLocal.numClients; i++ ) {
		player = static_cast<hhPlayer *>( gameLocal.entities[ i ] );
		if ( player && !player->NeedsIcon() ) {
			player->HidePlayerIcons();
		}
	}

	player = viewPlayer = static_cast<hhPlayer *>( gameLocal.entities[ clientNum ] );

	if ( player == NULL ) {
		//HUMANHEAD rww - waiting on the server if we don't exist in the snapshot yet.
#ifdef _GUITEST_SERVERWAIT
		if (serverWaitGui) {
			serverWaitGui->Redraw(gameLocal.time);
		}
		//HUMANHEAD END
		return true;
#else
		return false;
#endif
	}

	if ( player->spectating ) {
		viewPlayer = static_cast<hhPlayer *>( gameLocal.entities[ player->spectator ] ); //HUMANHEAD rww - changed to hhPlayer
		if ( viewPlayer == NULL ) {
			return false;
		}
	}

	UpdatePlayerRanks();
	//HUMANHEAD rww
	if (viewPlayer->InVehicle()) {
		UpdateHud( viewPlayer, viewPlayer->GetVehicleInterfaceLocal()->GetHUD() );
		// use the hud of the local player
		viewPlayer->playerView.RenderPlayerView( viewPlayer->GetVehicleInterfaceLocal()->GetHUD() );
	}
	else {
	//HUMANHEAD END
		UpdateHud( viewPlayer, player->hud );
		// use the hud of the local player
		viewPlayer->playerView.RenderPlayerView( player->hud );
	}
	DrawObituaries();		// openPR06

	if ( currentMenu ) {
#if 0
		// uncomment this if you want to track when players are in a menu
		if ( !bCurrentMenuMsg ) {
			idBitMsg	outMsg;
			byte		msgBuf[ 128 ];

			outMsg.Init( msgBuf, sizeof( msgBuf ) );
			outMsg.WriteByte( GAME_RELIABLE_MESSAGE_MENU );
			outMsg.WriteBits( 1, 1 );
			networkSystem->ClientSendReliableMessage( outMsg );

			bCurrentMenuMsg = true;
		}
#endif
		if ( player->wantSpectate ) {
			mainGui->SetStateString( "spectext", common->GetLanguageDict()->GetString( "#str_04249" ) );
		} else {
			mainGui->SetStateString( "spectext", common->GetLanguageDict()->GetString( "#str_04250" ) );
		}
		if ( currentMenu == 1 ) {
			UpdateMainGui();
			mainGui->Redraw( gameLocal.time );
		} else {
			DrawChat();
			msgmodeGui->Redraw( gameLocal.time );
		}
	} else {
#if 0
		// uncomment this if you want to track when players are in a menu
		if ( bCurrentMenuMsg ) {
			idBitMsg	outMsg;
			byte		msgBuf[ 128 ];

			outMsg.Init( msgBuf, sizeof( msgBuf ) );
			outMsg.WriteByte( GAME_RELIABLE_MESSAGE_MENU );
			outMsg.WriteBits( 0, 1 );
			networkSystem->ClientSendReliableMessage( outMsg );

			bCurrentMenuMsg = false;
		}
#endif
		if ( player->spectating ) {
			idStr spectatetext[ 2 ];
			int ispecline = 0;
			if ( gameLocal.gameType == GAME_TOURNEY ) {
				if ( !player->wantSpectate ) {
					spectatetext[ 0 ] = common->GetLanguageDict()->GetString( "#str_04246" );
					switch ( player->tourneyLine ) {
						case 0:
							spectatetext[ 0 ] += common->GetLanguageDict()->GetString( "#str_07003" );
							break;
						case 1:
							spectatetext[ 0 ] += common->GetLanguageDict()->GetString( "#str_07004" );
							break;
						case 2:
							spectatetext[ 0 ] += common->GetLanguageDict()->GetString( "#str_07005" );
							break;
						default:
							spectatetext[ 0 ] += va( common->GetLanguageDict()->GetString( "#str_07006" ), player->tourneyLine );
							break;
					}
					ispecline++;
				}
			}
//HUMANHEAD pdm: removed lastman
//			else if ( gameLocal.gameType == GAME_LASTMAN ) {
//				if ( !player->wantSpectate ) {
//					spectatetext[ 0 ] = common->GetLanguageDict()->GetString( "#str_07007" );
//					ispecline++;
//				}
//			}
			if ( player->spectator != player->entityNumber ) {
				spectatetext[ ispecline ] = va( common->GetLanguageDict()->GetString( "#str_07008" ), viewPlayer->GetUserInfo()->GetString( "ui_name" ) );
			} else if ( !ispecline ) {
				spectatetext[ 0 ] = common->GetLanguageDict()->GetString( "#str_04246" );
			}
			spectateGui->SetStateString( "spectatetext0", spectatetext[0].c_str() );
			spectateGui->SetStateString( "spectatetext1", spectatetext[1].c_str() );
			spectateGui->SetStateBool( "spectate0_vis", spectatetext[0].Length() > 0 );
			spectateGui->SetStateBool( "spectate1_vis", spectatetext[1].Length() > 0 );
			PopulateVoteHudState( spectateGui, vote, voteString, yesVotes, noVotes, voteEligibleCount, voteTimeOut, voted );
			spectateGui->Redraw( gameLocal.time );
		}
		DrawChat();
		DrawScoreBoard( player );
	}

#if INGAME_DEBUGGER_ENABLED //HUMANHEAD rww - make debugger work in mp too
	debugger.UpdateDebugger();
#endif

	return true;
}

int idMultiplayerGame::GetTeamScore(int team) {
	int count = 0;

	for (int i=0; i<numRankedPlayers; i++) {
		int playerTeam = ( idStr::Icmp( rankedPlayers[ i ]->GetUserInfo()->GetString( "ui_team" ), "Red" ) == 0 );
		if (playerTeam == team) {
			count = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[ rankedPlayers[ i ]->entityNumber ].teamFragCount );
			break;
		}
	}

	return count;
}

/*
================
PopulateVoteHudState
	openPR06: feeds the curved Prey vote banner in mphud.gui and spectate.gui.
================
*/
static void PopulateVoteHudState( idUserInterface *gui, idMultiplayerGame::vote_flags_t vote,
		const idStr &voteString, int yesVotes, int noVotes, int voteEligibleCount,
		int voteTimeOut, bool voted ) {
	if ( !gui ) {
		return;
	}
	if ( vote != idMultiplayerGame::VOTE_NONE ) {
		const char *voteFormat = common->GetLanguageDict()->GetString( "#str_00627" );
		gui->SetStateBool( "vote_active", true );
		gui->SetStateBool( "vote_voted", voted );
		gui->SetStateString( "vote", va( voteFormat, voteString.c_str(), yesVotes, noVotes ) );
		const int secs = Max( 0, ( voteTimeOut - gameLocal.time + 999 ) / 1000 );
		gui->SetStateString( "vote_time_str", va( "%is", secs ) );
		float yesFrac = 0.0f;
		if ( voteEligibleCount > 0 ) {
			yesFrac = idMath::ClampFloat( 0.0f, 1.0f,
				static_cast<float>( yesVotes ) / static_cast<float>( voteEligibleCount ) );
		} else if ( yesVotes + noVotes > 0 ) {
			yesFrac = idMath::ClampFloat( 0.0f, 1.0f,
				static_cast<float>( yesVotes ) / static_cast<float>( yesVotes + noVotes ) );
		}
		gui->SetStateFloat( "vote_yes_frac", yesFrac );
		if ( !voted ) {
			char yesMat[ 256 ], yesKey[ 256 ], noMat[ 256 ], noKey[ 256 ];
			yesMat[ 0 ] = yesKey[ 0 ] = noMat[ 0 ] = noKey[ 0 ] = '\0';
			bool yesWide = false, noWide = false;
			common->MaterialKeyForBinding( "_impulse28", yesMat, yesKey, yesWide );
			common->MaterialKeyForBinding( "_impulse29", noMat, noKey, noWide );
			const char *yesLabel = common->GetLanguageDict()->GetString( "#str_20254" );
			const char *noLabel = common->GetLanguageDict()->GetString( "#str_20255" );
			if ( yesKey[ 0 ] && noKey[ 0 ] ) {
				gui->SetStateString( "vote_hint", va( "[%s] %s    [%s] %s", yesKey, yesLabel, noKey, noLabel ) );
			} else {
				gui->SetStateString( "vote_hint", va( "%s  /  %s", yesLabel, noLabel ) );
			}
		} else {
			gui->SetStateString( "vote_hint", common->GetLanguageDict()->GetString( "#str_20578" ) );
		}
	} else {
		gui->SetStateBool( "vote_active", false );
		gui->SetStateBool( "vote_voted", false );
		gui->SetStateString( "vote", "" );
		gui->SetStateString( "vote_time_str", "" );
		gui->SetStateFloat( "vote_yes_frac", 0.0f );
		gui->SetStateString( "vote_hint", "" );
	}
}

/*
================
idMultiplayerGame::UpdateHud
	HUMANHEAD: rewritten
================
*/
void idMultiplayerGame::UpdateHud( idPlayer *player, idUserInterface *hud ) {
	int i;

	if ( !hud ) {
		return;
	}

	// HUMANHEAD pdm
	hud->SetStateBool("ready_self", player->IsReady());
	idVec4 teamColor = player->GetTeamColor();
	hud->SetStateFloat( "team_R", teamColor.x );
	hud->SetStateFloat( "team_G", teamColor.y );
	hud->SetStateFloat( "team_B", teamColor.z );
	hud->SetStateFloat( "team_A", gameLocal.gameType == GAME_TDM ? 1.0f : 0.0f );
	hud->SetStateString( "playername", player->GetUserInfo()->GetString("ui_name") );
	hud->SetStateBool( "ismultiplayer", true );
	// HUMANHEAD END

	hud->SetStateBool( "warmup", Warmup() );
	hud->SetStateBool( "gameon", !(Warmup() || gameState == COUNTDOWN || gameState == GAMEREVIEW));
	hud->SetStateBool( "teamdm", gameLocal.gameType == GAME_TDM );

	hud->SetStateBool( "readytipvisible", false );
	if ( gameState == WARMUP ) {
		hud->SetStateString( "gamestateText", common->GetLanguageDict()->GetString( "#str_09001" ) );

		// HUMANHEAD PCF pdm 05-06-06: added check for g_tips
		// HUMANHEAD pdm: display tip for ready key
		if (!player->IsReady() && g_tips.GetBool()) {
			// Determine key material to display
			char keyMaterial[256];	// No passing idStr between game and engine
			char key[256];			// No passing idStr between game and engine
			const char *material = NULL;
			keyMaterial[0] = '\0';
			key[0] = '\0';
			bool keywide;
			common->MaterialKeyForBinding("_impulse17", keyMaterial, key, keywide);
			material = keyMaterial;
			if (material) {
				hud->SetStateBool( "readytipvisible", true );
				hud->SetStateBool( "readykeywide", keywide );
				hud->SetStateString( "readykey", key ? key : "" );
				hud->SetStateString( "readykeyMaterial", keyMaterial ? keyMaterial : "" );
			}
		}
		// HUMANHEAD END
	}
	else if (gameState == COUNTDOWN) {
		int timeLeft = ( nextStateSwitch - gameLocal.time ) / 1000 + 1;
		hud->SetStateString( "gamestateText", va( "%s%i", common->GetLanguageDict()->GetString( "#str_09000" ), timeLeft ) );
	}
	else {
		hud->SetStateString( "gamestateText", "" );
	}
	hud->SetStateBool( "gamestate_active", gameState == WARMUP || gameState == COUNTDOWN );
	//HUMANHEAD END

	// HUMANHEAD pdm: removed sudden death clause, and added frags, fraglimit, timelimit
	const bool hasFragLimit = gameLocal.serverInfo.GetInt("si_fragLimit") != 0;
	const bool hasTimeLimit = gameLocal.serverInfo.GetInt("si_timeLimit") != 0;
	hud->SetStateBool( "fraglimit", hasFragLimit );
	hud->SetStateString( "frags", (Warmup() || gameState == COUNTDOWN) ? "" : GameFrags(player) );
	hud->SetStateBool( "timelimit", hasTimeLimit );
	hud->SetStateString( "timer", (Warmup() || gameState == COUNTDOWN) ? "" : GameTime() );
	PopulateVoteHudState( hud, vote, voteString, yesVotes, noVotes, voteEligibleCount, voteTimeOut, voted );

	// openPR06: VoteBanner integrates the bound Yes/No key hints cleanly inside
	// the curved top-center banner, so keep the legacy oversized VoteTipWindow down.
	if ( hud->GetStateBool( "voteTipIsUp" ) ) {
		hud->HandleNamedEvent( "voteTipWindowDown" );
		hud->SetStateBool( "voteTipIsUp", false );
	}

	hud->SetStateInt( "rank_self", 0 );
	hud->SetStateInt( "topfour_count", 0 );
	//HUMANHEAD rww - reworked logic here a little (was all terrible and hardcoded around 4 players)
	i = 0;
	if ( gameState == GAMEON ) {

		if ( gameLocal.gameType == GAME_TDM ) {
			int rank1_team, rank2_team;
			int rank1_score, rank2_score;
			int blueScore = GetTeamScore(0);
			int redScore = GetTeamScore(1);
			if (blueScore > redScore) {
				rank1_team = 0;
				rank1_score = blueScore;
				rank2_team = 1;
				rank2_score = redScore;
			}
			else {
				rank1_team = 1;
				rank1_score = redScore;
				rank2_team = 0;
				rank2_score = blueScore;
			}
			const char *blueStr = common->GetLanguageDict()->GetString( "#str_02500" );
			const char *redStr = common->GetLanguageDict()->GetString( "#str_02499" );
			hud->SetStateString("player1", rank1_team ? redStr : blueStr );	// HUMANHEAD PCF pdm 05/29/06: Made use of localized strings
			hud->SetStateInt("player1_team", rank1_team );
			hud->SetStateInt("player1_score", rank1_score );
			hud->SetStateString("player2", rank2_team ? redStr : blueStr );	// HUMANHEAD PCF pdm 05/29/06: Made use of localized strings
			hud->SetStateInt("player2_team", rank2_team );
			hud->SetStateInt("player2_score", rank2_score );
			hud->SetStateInt( "topfour_count", 2 );
			if ( player && !player->wantSpectate ) {
				const int localTeam = ( idStr::Icmp( player->GetUserInfo()->GetString( "ui_team" ), "Red" ) == 0 ) ? 1 : 0;
				hud->SetStateInt( "rank_self", ( rank1_team == localTeam ) ? 1 : 2 );
			}
			i = 2;	// Zero out the rest
		}
		else {
			// openPR06: the box shows four standings. Past the top four its
			// last line is the player's own, so a crowded match still shows
			// where the player stands against the leaders (self_rankstring
			// gives the place).
			int selfPlace = -1;
			for ( int place = 0; place < numRankedPlayers; place++ ) {
				if ( rankedPlayers[ place ] == player ) {
					selfPlace = place;
					break;
				}
			}
			const int shown = Min( numRankedPlayers, HUD_STANDINGS );
			hud->SetStateInt( "topfour_count", shown );
			while (i < shown) {
				const int place = ( i == HUD_STANDINGS - 1 && selfPlace >= HUD_STANDINGS ) ? selfPlace : i;
				hud->SetStateString( va( "player%i", i+1 ), rankedPlayers[ place ]->GetUserInfo()->GetString( "ui_name" ) );
				hud->SetStateInt( va( "player%i_score", i+1 ), playerState[ rankedPlayers[ place ]->entityNumber ].fragCount );
				hud->SetStateString( va( "player%i_portrait", i+1 ), rankedPlayers[ place ]->GetModelPortraitName(true) );
				hud->SetStateInt( va( "rank%i", i+1 ), 1 );
				if ( place == selfPlace ) {
					hud->SetStateInt( "rank_self", i+1 );
				}
				i++;
			}
		}
	}
	while (i < MAX_SCOREBOARD_NAMES) { //go through the rest of the list and zero out the values
		hud->SetStateString( va( "player%i", i+1 ), "" );
		hud->SetStateString( va( "player%i_portrait", i+1 ), "" ); //HUMANHEAD rww
		hud->SetStateString( va( "player%i_score", i+1 ), "" );
		hud->SetStateInt( va( "rank%i", i+1 ), 0 );
		i++;
	}

	//HUMANHEAD rww
	// openPR06: the place of the player in view (hud_mpmisc.guifragment's
	// SelfRank), the followed player's while spectating; it was the local
	// client's alone and went stale while following someone
	const char *selfRankStr = "";
	if (player) {
		if (gameState == GAMEON) {
			int myPlaceRank = -1;
			for (i = 0; i < numRankedPlayers; i++) {
				if (rankedPlayers[i] == player) {
					myPlaceRank = i+1;
					break;
				}
			}
			if (myPlaceRank != -1) {
				selfRankStr = va("%i/%i", myPlaceRank, numRankedPlayers);
			}
		}
		hud->SetStateString("self_rankstring", selfRankStr);
	}
	hud->SetStateBool( "meta_visible",
		( gameState == GAMEON ) &&
		( ( gameLocal.gameType != GAME_TDM && selfRankStr[ 0 ] != '\0' ) || hasFragLimit || hasTimeLimit ) );
	//HUMANHEAD END
}

/*
================
idMultiplayerGame::DrawScoreBoard
================
*/
void idMultiplayerGame::DrawScoreBoard( idPlayer *player ) {
	const bool pickCoversReview = ( gameState == GAMEREVIEW && gameLocal.mpMapHost.IsPickOpen() &&
		!player->scoreBoardOpen && !g_forceScoreboard.GetBool() );
	if ( !pickCoversReview && ( player->scoreBoardOpen || gameState == GAMEREVIEW || g_forceScoreboard.GetBool() ) ) {	// openPR06: g_forceScoreboard
		if ( !playerState[ player->entityNumber ].scoreBoardUp ) {
			scoreBoard->Activate( true, gameLocal.time );
			playerState[ player->entityNumber ].scoreBoardUp = true;
		}
		UpdateScoreboard( scoreBoard, player );
	} else {
		if ( playerState[ player->entityNumber ].scoreBoardUp ) {
			scoreBoard->Activate( false, gameLocal.time );
			playerState[ player->entityNumber ].scoreBoardUp = false;
		}
	}
}

/*
===============
idMultiplayerGame::ClearChatData
===============
*/
void idMultiplayerGame::ClearChatData() {
//	HUMANHEAD pdm: Reworked for our chat system
	chatHistoryIndex	= 0;
//	HUMANHEAD END
	chatListIndex = 0;
	if ( guiObits ) {
		guiObits->HandleNamedEvent( "obitReset" );
	}
}

/*
===============
idMultiplayerGame::AddChatLine
===============
*/
void idMultiplayerGame::AddChatLine( const char *fmt, ... ) {
	idStr temp;
	va_list argptr;
	
	va_start( argptr, fmt );
	vsprintf( temp, fmt, argptr );
	va_end( argptr );

	AddChatLineText( temp, true );
}

/*
===============
idMultiplayerGame::AddChatLineText
	openPR06: a line with notify false reaches the console and the menu's
	chat history but not the HUD's transient chat lines (chat.gui): the
	obituaries, while the graphical feed shows them
===============
*/
void idMultiplayerGame::AddChatLineText( const char *line, bool notify ) {
	gameLocal.Printf( "%s\n", line );

	if (!chatHistoryList) { //HUMANHEAD rww - can be null if session has shut down
		return;
	}

//	HUMANHEAD pdm: Reworked for our chat system
	if ( notify ) {
		int safeIndex = chatHistoryIndex % NUM_CHAT_HISTORY_LINES;
		chatHistory[ safeIndex ].line = line;
		chatHistory[ safeIndex ].startTime = gameLocal.time;
		chatHistoryIndex++;
	}

	if (chatHistoryList->Num() >= MAX_HISTORY_LIST) {					// Don't let the list get out of control
		chatHistoryList->Clear();
	}
	chatHistoryList->Add(chatListIndex % MAX_HISTORY_LIST, line);	// Wrap around after MAX_HISTORY_LIST entries
	chatHistoryList->SetSelection(chatListIndex % MAX_HISTORY_LIST);
	if (mainGui) {
		mainGui->HandleNamedEvent("viewBottom");
	}

	chatListIndex++;
//	HUMANHEAD END
}

/*
===============
idMultiplayerGame::DrawChat
	HUMANHEAD pdm: Reworked for our chat system
===============
*/
void idMultiplayerGame::DrawChat() {
//	HUMANHEAD pdm: Reworked for our chat system
	if ( guiChat ) {
		// draw any text that was started within CHAT_MAX_LIFE_TIME from currenttime,
		// with smooth fade-in and fade-out alpha for the curved Prey HUD chat ribbons.
		for (int ix=0; ix<NUM_CHAT_DISPLAY_LINES; ix++) {
			int index = (chatHistoryIndex - 1) - ix;
			int safeIndex = index % NUM_CHAT_HISTORY_LINES;
			const int age = ( index >= 0 ) ? Max( 0, gameLocal.time - chatHistory[ safeIndex ].startTime ) : ( CHAT_MAX_LIFE_TIME + 1 );

			if ( ( index < 0 ) || ( age > CHAT_MAX_LIFE_TIME ) || chatHistory[ safeIndex ].line.IsEmpty() ) {
				guiChat->SetStateString( va( "chat%i", ix ), "" );
				guiChat->SetStateBool( va( "chat%i_vis", ix ), false );
				guiChat->SetStateFloat( va( "chat%i_alpha", ix ), 0.0f );
			}
			else {
				const float enter = idMath::ClampFloat( 0.0f, 1.0f, static_cast<float>( age ) / 180.0f );
				const float leave = idMath::ClampFloat( 0.0f, 1.0f, static_cast<float>( CHAT_MAX_LIFE_TIME - age ) / 600.0f );
				guiChat->SetStateString( va( "chat%i", ix ), chatHistory[ safeIndex ].line );
				guiChat->SetStateBool( va( "chat%i_vis", ix ), true );
				guiChat->SetStateFloat( va( "chat%i_alpha", ix ), enter * leave );
			}
		}

		guiChat->Redraw( gameLocal.time );
	}
//	HUMANHEAD END
}

//HUMANHEAD rww
/*
================
idMultiplayerGame::ClearFrags
rww - moved from being inline
================
*/
void idMultiplayerGame::ClearFrags( int clientNum ) {
	if (gameLocal.gameType == GAME_TDM) { //HUMANHEAD rww
		CheckScoreChange(clientNum, playerState[clientNum].teamFragCount, 0, true);
	}
	else {
		CheckScoreChange(clientNum, playerState[clientNum].fragCount, 0, true);
	} //HUMANHEAD END
	playerState[ clientNum ].fragCount = 0;
}

/*
================
idMultiplayerGame::CheckScoreChange
================
*/
void idMultiplayerGame::CheckScoreChange(int clientNum, int oldScore, int newScore, bool leavingGame) {
	int highestScore = 0;
	bool highestScoreSet = false;
	int i;
	int numWithHighscore = 0;
	int numInGame = 0;

	if (gameLocal.isClient) { //only do this on the server
		return;
	}

	if (gameState == WARMUP) { //no need to announce score changes during warmup
		return;
	}

	if (oldScore == newScore && !leavingGame) {
		return;
	}

	if (!gameLocal.entities[clientNum] || !gameLocal.entities[clientNum]->IsType(hhPlayer::Type)) {
		return;
	}
	hhPlayer *thisClient = static_cast<hhPlayer *>(gameLocal.entities[clientNum]);

	if (gameLocal.gameType == GAME_TDM && leavingGame) { //when leaving game in tdm, only care if this is the last player on the team.
		for (i = 0; i < MAX_CLIENTS; i++) {
			if (gameLocal.entities[i] && gameLocal.entities[i]->IsType(hhPlayer::Type) && i != clientNum) {
				hhPlayer *pl = static_cast<hhPlayer *>(gameLocal.entities[i]);
				if (!pl->spectating && pl->team == thisClient->team) {
					return;
				}
			}
		}
	}

	for (i = 0; i < MAX_CLIENTS; i++) {
		if (gameLocal.entities[i] && gameLocal.entities[i]->IsType(hhPlayer::Type) && i != clientNum) {
			hhPlayer *pl = static_cast<hhPlayer *>(gameLocal.entities[i]);
			if (!pl->spectating) {
				numInGame++;
				if (gameLocal.gameType == GAME_TDM && pl->team == thisClient->team) { //do not care about my teammates.
					continue;
				}
				int plFrags;
				if (gameLocal.gameType == GAME_TDM) {
					plFrags = playerState[i].teamFragCount;
				}
				else {
					plFrags = playerState[i].fragCount;
				}
				if (!highestScoreSet || plFrags > highestScore) {
					highestScore = plFrags;
					numWithHighscore = 1;
					highestScoreSet = true;
				}
				else if (plFrags == highestScore) { //count up people who are tied
					numWithHighscore++;
				}
			}
		}
	}

	if (numInGame <= 1 || numWithHighscore <= 0) { //if only 1 person or less is actively playing, or no one on the othe team in tdm, we shouldn't say anything
		return;
	}

	if (gameLocal.gameType == GAME_TDM) { //for team dm, just say only one person has the score, so all the teammates hear ties/losses
		numWithHighscore = 1;
	}

	if (newScore > highestScore && oldScore <= highestScore && !leavingGame) { //taken the lead
		PlayGlobalSound(clientNum, SND_LEADTAKEN);
		for (i = 0; i < MAX_CLIENTS; i++) { //see who was ahead, tell them they lost the lead
			if (gameLocal.entities[i] && gameLocal.entities[i]->IsType(hhPlayer::Type) && i != clientNum) {
				int plFrags;
				if (gameLocal.gameType == GAME_TDM) {
					plFrags = playerState[i].teamFragCount;
				}
				else {
					plFrags = playerState[i].fragCount;
				}
				if (plFrags == highestScore) {
					hhPlayer *pl = static_cast<hhPlayer *>(gameLocal.entities[i]);
					if (!pl->spectating) {
						PlayGlobalSound(i, SND_LEADLOST);
					}
				}
				else if (gameLocal.gameType == GAME_TDM && plFrags == newScore) { //teammates are now in the lead too
					hhPlayer *pl = static_cast<hhPlayer *>(gameLocal.entities[i]);
					if (!pl->spectating) {
						PlayGlobalSound(i, SND_LEADTAKEN);
					}
				}
			}
		}
	}
	else if (newScore == highestScore && !leavingGame) { //tied for the lead
		PlayGlobalSound(clientNum, SND_LEADTIED);
		if (numWithHighscore == 1) {
			for (i = 0; i < MAX_CLIENTS; i++) { //see who else is tied, but only if there was not already a tie at this score
				if (gameLocal.entities[i] && gameLocal.entities[i]->IsType(hhPlayer::Type) && i != clientNum) {
					int plFrags;
					if (gameLocal.gameType == GAME_TDM) {
						plFrags = playerState[i].teamFragCount;
					}
					else {
						plFrags = playerState[i].fragCount;
					}
					if (plFrags == highestScore) {
						hhPlayer *pl = static_cast<hhPlayer *>(gameLocal.entities[i]);
						if (!pl->spectating) {
							PlayGlobalSound(i, SND_LEADTIED);
						}
					}
				}
			}
		}
	}
	else if ((newScore < highestScore || leavingGame) && oldScore >= highestScore) { //lost the lead
		if (!leavingGame) {
			PlayGlobalSound(clientNum, SND_LEADLOST);
		}
		if (numWithHighscore == 1 || oldScore > highestScore) { //if they were tied, only report to one person, otherwise report ties to everyone below
			for (i = 0; i < MAX_CLIENTS; i++) { //see who is ahead now
				if (gameLocal.entities[i] && gameLocal.entities[i]->IsType(hhPlayer::Type) && i != clientNum) {
					int plFrags;
					if (gameLocal.gameType == GAME_TDM) {
						plFrags = playerState[i].teamFragCount;
					}
					else {
						plFrags = playerState[i].fragCount;
					}
					if (plFrags == highestScore) {
						hhPlayer *pl = static_cast<hhPlayer *>(gameLocal.entities[i]);
						if (!pl->spectating) {
							if (numWithHighscore > 1) { //if they are tied with someone now
								PlayGlobalSound(i, SND_LEADTIED);
							}
							else { //or, if they took the lead altogether
								PlayGlobalSound(i, SND_LEADTAKEN);
							}
						}
					}
				}
			}
		}
	}
}
//HUMANHEAD END

const int ASYNC_PLAYER_FRAG_BITS = -idMath::BitsForInteger( MP_PLAYER_MAXFRAGS - MP_PLAYER_MINFRAGS );	// player can have negative frags
const int ASYNC_PLAYER_WINS_BITS = idMath::BitsForInteger( MP_PLAYER_MAXWINS );
const int ASYNC_PLAYER_PING_BITS = idMath::BitsForInteger( MP_PLAYER_MAXPING );

/*
================
idMultiplayerGame::WriteToSnapshot
================
*/
void idMultiplayerGame::WriteToSnapshot( idBitMsgDelta &msg ) const {
	int i;
	int value;

	msg.WriteByte( gameState );
	msg.WriteShort( currentTourneyPlayer[ 0 ] );
	msg.WriteShort( currentTourneyPlayer[ 1 ] );
	msg.WriteBits(nextStateSwitch, 32); //HUMANHEAD rww - cheaper than sending strings
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		// clamp all values to min/max possible value that we can send over
		value = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[i].fragCount );
		msg.WriteBits( value, ASYNC_PLAYER_FRAG_BITS );
		value = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[i].teamFragCount );
		msg.WriteBits( value, ASYNC_PLAYER_FRAG_BITS );
		value = idMath::ClampInt( 0, MP_PLAYER_MAXWINS, playerState[i].wins );
		msg.WriteBits( value, ASYNC_PLAYER_WINS_BITS );
		value = idMath::ClampInt( 0, MP_PLAYER_MAXPING, playerState[i].ping );
		msg.WriteBits( value, ASYNC_PLAYER_PING_BITS );
		msg.WriteBits( playerState[i].ingame, 1 );
	}
}

/*
================
idMultiplayerGame::ReadFromSnapshot
================
*/
void idMultiplayerGame::ReadFromSnapshot( const idBitMsgDelta &msg ) {
	int i;
	gameState_t newState;

	const int rawState = msg.ReadByte();
	newState = ( rawState >= 0 && rawState < STATE_COUNT ) ? (idMultiplayerGame::gameState_t)rawState : gameState;
	if ( newState != gameState ) {
		gameLocal.DPrintf( "%s -> %s\n", GameStateStrings[ gameState ], GameStateStrings[ newState ] );
		gameState = newState;
		// these could be gathered in a BGNewState() kind of thing, as we have to do them in NewState as well
		if ( gameState == GAMEON ) {
			matchStartedTime = gameLocal.time;
			cvarSystem->SetCVarString( "ui_ready", "Not Ready" );
			switchThrottle[ 1 ] = 0;	// passby the throttle
			startFragLimit = gameLocal.serverInfo.GetInt( "si_fragLimit" );
		}
	}
	const int tp0 = msg.ReadShort();
	const int tp1 = msg.ReadShort();
	currentTourneyPlayer[ 0 ] = ( tp0 >= 0 && tp0 < MAX_CLIENTS ) ? tp0 : -1;
	currentTourneyPlayer[ 1 ] = ( tp1 >= 0 && tp1 < MAX_CLIENTS ) ? tp1 : -1;
	nextStateSwitch = msg.ReadBits(32); //HUMANHEAD rww - cheaper than sending strings
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		playerState[i].fragCount = msg.ReadBits( ASYNC_PLAYER_FRAG_BITS );
		playerState[i].teamFragCount = msg.ReadBits( ASYNC_PLAYER_FRAG_BITS );
		playerState[i].wins = msg.ReadBits( ASYNC_PLAYER_WINS_BITS );
		playerState[i].ping = msg.ReadBits( ASYNC_PLAYER_PING_BITS );
		playerState[i].ingame = msg.ReadBits( 1 ) != 0;
	}
}

/*
================
idMultiplayerGame::PlayGlobalSound
================
*/
void idMultiplayerGame::PlayGlobalSound( int to, snd_evt_t evt, const char *shader ) {
	const idSoundShader *shaderDecl;

	if ( to == -1 || to == gameLocal.localClientNum ) {
		if ( shader ) {
			gameSoundWorld->PlayShaderDirectly( shader );
		} else if ( evt >= 0 && evt < SND_COUNT ) {
			gameSoundWorld->PlayShaderDirectly( GlobalSoundStrings[ evt ] );
		}
	}

	if ( !gameLocal.isClient ) {
		idBitMsg outMsg;
		byte msgBuf[1024];
		outMsg.Init( msgBuf, sizeof( msgBuf ) );

		if ( shader ) {
			shaderDecl = declManager->FindSound( shader );
			if ( !shaderDecl ) {
				return;
			}
			outMsg.WriteByte( GAME_RELIABLE_MESSAGE_SOUND_INDEX );
			outMsg.WriteLong( gameLocal.ServerRemapDecl( to, DECL_SOUND, shaderDecl->Index() ) );
		} else {
			outMsg.WriteByte( GAME_RELIABLE_MESSAGE_SOUND_EVENT );
			outMsg.WriteByte( evt );
		}

		networkSystem->ServerSendReliableMessage( to, outMsg );
	}
}

//HUMANHEAD rww
const char *idMultiplayerGame::DeathStringForProjectile(int projectileDefNum) {
	if (projectileDefNum) {
		const idDeclEntityDef *projDecl = static_cast<const idDeclEntityDef *>(declManager->DeclByIndex(DECL_ENTITYDEF, projectileDefNum, false));
		if (projDecl) {
			const char *deathStr = projDecl->dict.GetString("str_deathmessage", "");
			if (deathStr && deathStr[0]) {
				return common->GetLanguageDict()->GetString(deathStr);
			}
		}
	}

	return common->GetLanguageDict()->GetString( "#str_04292" );
}

void idMultiplayerGame::PrintDeathMessageEvent( int to, msg_evt_t evt, int parm1, int parm2, int inflictorDef, bool broadcast ) {
	idStr line;		// openPR06: built here, then sent to chat or to the graphical feed
	switch ( evt ) {
		//HUMANHEAD rww - reworked all of these AddChatLine calls to allow for our coloring-based-on-kill-involvement junk
		char *formatting;
		case MSG_SUICIDE:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS ) { return; }
			if (parm1 == gameLocal.localClientNum) {
				formatting = "^3%s^1%s^0";
			}
			else {
				formatting = "%s^0%s";
			}
			sprintf( line, formatting, gameLocal.userInfo[ parm1 ].GetString( "ui_name" ), common->GetLanguageDict()->GetString( "#str_04293" ) );
			break;
		case MSG_KILLED:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS || parm2 < 0 || parm2 >= MAX_CLIENTS ) { return; }
			if (parm1 == gameLocal.localClientNum) {
				formatting = "^3%s^1%s^3%s^0";
			}
			else if (parm2 == gameLocal.localClientNum) {
				formatting = "^3%s^2%s^3%s^0";
			}
			else {
				formatting = "%s^0%s%s^0";
			}
			sprintf( line, formatting, gameLocal.userInfo[ parm1 ].GetString( "ui_name" ), DeathStringForProjectile(inflictorDef), gameLocal.userInfo[ parm2 ].GetString( "ui_name" ) );
			break;
		case MSG_KILLEDTEAM:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS || parm2 < 0 || parm2 >= MAX_CLIENTS ) { return; }
			if (parm1 == gameLocal.localClientNum) {
				formatting = "^3%s^1%s^3%s^0";
			}
			else if (parm2 == gameLocal.localClientNum) {
				formatting = "^3%s^1%s^3%s^0";
			}
			else {
				formatting = "%s^0%s%s^0";
			}
			sprintf( line, formatting, gameLocal.userInfo[ parm1 ].GetString( "ui_name" ), common->GetLanguageDict()->GetString( "#str_04291" ), gameLocal.userInfo[ parm2 ].GetString( "ui_name" ) );
			break;
		case MSG_TELEFRAGGED:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS || parm2 < 0 || parm2 >= MAX_CLIENTS ) { return; }
			if (parm1 == gameLocal.localClientNum) {
				formatting = "^3%s^1%s^3%s^0";
			}
			else if (parm2 == gameLocal.localClientNum) {
				formatting = "^3%s^2%s^3%s^0";
			}
			else {
				formatting = "%s^0%s%s^0";
			}
			sprintf( line, formatting, gameLocal.userInfo[ parm1 ].GetString( "ui_name" ), common->GetLanguageDict()->GetString( "#str_04290" ), gameLocal.userInfo[ parm2 ].GetString( "ui_name" ) );
			break;
		case MSG_DIED:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS ) { return; }
			if (parm1 == gameLocal.localClientNum) {
				formatting = "^3%s^1%s^0";
			}
			else {
				formatting = "%s^0%s";
			}
			sprintf( line, formatting, gameLocal.userInfo[ parm1 ].GetString( "ui_name" ), common->GetLanguageDict()->GetString( "#str_04289" ) );
			break;
		default:
			gameLocal.DPrintf( "PrintDeathMessageEvent: unknown message type %d\n", evt );
			return;
	}

	// openPR06: with the graphical feed on, the line leaves the HUD's chat lines
	// for an icon line at the top left; the console and the menu's history keep it.
	if ( guiObits != NULL && hud_graphicalObits.GetBool() ) {
		AddChatLineText( line, false );
		PushObituary( evt, parm1, parm2, inflictorDef );
	} else {
		AddChatLineText( line, true );
	}

	if ( broadcast && !gameLocal.isClient ) {
		idBitMsg outMsg;
		byte msgBuf[1024];
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_DB_DEATH );
		outMsg.WriteByte( evt );
		outMsg.WriteByte( MP_EventParmToByte( parm1 ) );
		outMsg.WriteByte( MP_EventParmToByte( parm2 ) );
		outMsg.WriteBits(gameLocal.ServerRemapDecl(-1, DECL_ENTITYDEF, inflictorDef ), gameLocal.entityDefBits);
		networkSystem->ServerSendReliableMessage( to, outMsg );
	}
}
//HUMANHEAD END

/*
================
idMultiplayerGame::PushObituary
	openPR06: hands one death to the graphical feed (guis/obituaries.gui).
	A kill shows the killer's weapon; a suicide the skull, or the weapon with
	a skull badge; a death without a killer the skull, or what killed; a
	telefrag the portal; a kill by anything else the generic mark.
================
*/
void idMultiplayerGame::PushObituary( msg_evt_t evt, int victim, int killer, int inflictorDef ) {
	if ( guiObits == NULL || victim < 0 || victim >= MAX_CLIENTS ) {
		return;
	}
	idStr icon, badge;
	ObituaryIconsFor( inflictorDef, icon, badge );
	switch ( evt ) {
		case MSG_SUICIDE:
			killer = -1;
			if ( icon.Length() ) {
				badge = ObituaryMaterial( "skull_badge" );
			} else {
				icon = ObituaryMaterial( "skull" );
				badge.Clear();
			}
			break;
		case MSG_DIED:
			killer = -1;
			if ( !icon.Length() ) {
				icon = ObituaryMaterial( "skull" );
			}
			break;
		case MSG_TELEFRAGGED:
			icon = ObituaryMaterial( "telefrag" );
			badge.Clear();
			break;
		default:
			if ( !icon.Length() ) {
				icon = ObituaryMaterial( "generic" );
			}
			break;
	}
	if ( killer >= MAX_CLIENTS ) {
		killer = -1;
	}

	const bool teams = gameLocal.gameType == GAME_TDM;
	int self = 0;
	if ( killer >= 0 && killer == gameLocal.localClientNum ) {
		self |= 1;
	}
	if ( victim == gameLocal.localClientNum ) {
		self |= 2;
	}
	guiObits->SetStateString( "obit_killer", killer >= 0 ? gameLocal.userInfo[ killer ].GetString( "ui_name" ) : "" );
	guiObits->SetStateString( "obit_victim", gameLocal.userInfo[ victim ].GetString( "ui_name" ) );
	guiObits->SetStateString( "obit_icon", icon );
	guiObits->SetStateString( "obit_badge", badge );
	guiObits->SetStateInt( "obit_killerTeam", teams && killer >= 0 ? ( idStr::Icmp( gameLocal.userInfo[ killer ].GetString( "ui_team" ), "Red" ) == 0 ) : -1 );
	guiObits->SetStateInt( "obit_victimTeam", teams ? ( idStr::Icmp( gameLocal.userInfo[ victim ].GetString( "ui_team" ), "Red" ) == 0 ) : -1 );
	guiObits->SetStateInt( "obit_self", self );
	guiObits->SetStateInt( "obit_time", gameLocal.time );
	guiObits->HandleNamedEvent( "obitPush" );
}

/*
================
idMultiplayerGame::TestObituary_f
	openPR06: a death shown here only, for captures and tests without a fight:
	testObituary <killed|teamkill|suicide|died|telefrag> <victim> [killer] [projectile entityDef]
	(client numbers; "-" for no projectile). Nothing reaches the network or the scores.
================
*/
void idMultiplayerGame::TestObituary_f( const idCmdArgs &args ) {
	static const char *kinds[] = { "killed", "teamkill", "suicide", "died", "telefrag" };
	static const msg_evt_t events[] = { MSG_KILLED, MSG_KILLEDTEAM, MSG_SUICIDE, MSG_DIED, MSG_TELEFRAGGED };
	if ( !gameLocal.isMultiplayer || args.Argc() < 3 ) {
		common->Printf( "usage: testObituary <killed|teamkill|suicide|died|telefrag> <victim> [killer] [projectile] (multiplayer)\n" );
		return;
	}
	int kind = -1;
	for ( int i = 0; i < 5; i++ ) {
		if ( !idStr::Icmp( args.Argv( 1 ), kinds[ i ] ) ) {
			kind = i;
		}
	}
	const int victim = atoi( args.Argv( 2 ) );
	int killer = args.Argc() > 3 ? atoi( args.Argv( 3 ) ) : -1;
	if ( kind < 0 || victim < 0 || victim >= MAX_CLIENTS || killer >= MAX_CLIENTS ) {
		common->Printf( "testObituary: unknown kind or client\n" );
		return;
	}
	if ( events[ kind ] == MSG_SUICIDE || events[ kind ] == MSG_DIED ) {
		killer = -1;
	} else if ( killer < 0 ) {
		common->Printf( "testObituary: %s needs a killer\n", kinds[ kind ] );
		return;
	}
	int inflictorDef = 0;
	if ( args.Argc() > 4 && idStr::Cmp( args.Argv( 4 ), "-" ) ) {
		const idDeclEntityDef *def = gameLocal.FindEntityDef( args.Argv( 4 ), false );
		if ( def == NULL ) {
			common->Printf( "testObituary: no entityDef '%s'\n", args.Argv( 4 ) );
			return;
		}
		inflictorDef = def->Index();
	}
	gameLocal.mpGame.PrintDeathMessageEvent( -1, events[ kind ], victim, killer, inflictorDef, false );
}

/*
================
idMultiplayerGame::DrawObituaries
	openPR06: over the HUD, under the menus and the scoreboard; hidden with the HUD
================
*/
void idMultiplayerGame::DrawObituaries( void ) {
	if ( guiObits != NULL && hud_graphicalObits.GetBool() && g_showHud.GetBool() ) {
		guiObits->Redraw( gameLocal.time );
	}
}

/*
================
idMultiplayerGame::PrintMessageEvent
================
*/
void idMultiplayerGame::PrintMessageEvent( int to, msg_evt_t evt, int parm1, int parm2 ) {
	switch ( evt ) {
		case MSG_VOTE:
			AddChatLine( common->GetLanguageDict()->GetString( "#str_04288" ) );
			break;
#if HUMANHEAD	// HUMANHEAD pdm: Announce individual votes
		case MSG_PLAYERVOTED:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS ) { return; }
			AddChatLine( common->GetLanguageDict()->GetString( "#str_00835" ), gameLocal.userInfo[ parm1 ].GetString( "ui_name" ) );
			break;
#endif
		case MSG_SUDDENDEATH:
			AddChatLine( common->GetLanguageDict()->GetString( "#str_04287" ) );
			break;
		case MSG_FORCEREADY:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS ) { return; }
			AddChatLine( common->GetLanguageDict()->GetString( "#str_04286" ), gameLocal.userInfo[ parm1 ].GetString( "ui_name" ) );
			if ( gameLocal.entities[ parm1 ] && gameLocal.entities[ parm1 ]->IsType( idPlayer::Type ) ) {
				static_cast< idPlayer * >( gameLocal.entities[ parm1 ] )->forcedReady = true;
			}
			break;
		case MSG_JOINEDSPEC:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS ) { return; }
			AddChatLine( common->GetLanguageDict()->GetString( "#str_04285" ), gameLocal.userInfo[ parm1 ].GetString( "ui_name" ) );
			break;
		case MSG_TIMELIMIT:
			AddChatLine( common->GetLanguageDict()->GetString( "#str_04284" ) );
			break;
		case MSG_FRAGLIMIT:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS ) { return; }
			if ( gameLocal.gameType == GAME_TDM ) {
				AddChatLine( common->GetLanguageDict()->GetString( "#str_04282" ), gameLocal.userInfo[ parm1 ].GetString( "ui_team" ) );
			} else {
				AddChatLine( common->GetLanguageDict()->GetString( "#str_04281" ), gameLocal.userInfo[ parm1 ].GetString( "ui_name" ) );
			}
			break;
		case MSG_JOINTEAM:
			if ( parm1 < 0 || parm1 >= MAX_CLIENTS ) { return; }
			AddChatLine( common->GetLanguageDict()->GetString( "#str_04280" ), gameLocal.userInfo[ parm1 ].GetString( "ui_name" ), parm2 ? common->GetLanguageDict()->GetString( "#str_02500" ) : common->GetLanguageDict()->GetString( "#str_02499" ) );
			break;
		case MSG_HOLYSHIT:
			AddChatLine( common->GetLanguageDict()->GetString( "#str_06732" ) );
			break;
		default:
			gameLocal.DPrintf( "PrintMessageEvent: unknown message type %d\n", evt );
			return;
	}
	if ( !gameLocal.isClient ) {
		idBitMsg outMsg;
		byte msgBuf[1024];
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_DB );
		outMsg.WriteByte( evt );
		outMsg.WriteByte( MP_EventParmToByte( parm1 ) );
		outMsg.WriteByte( MP_EventParmToByte( parm2 ) );
		networkSystem->ServerSendReliableMessage( to, outMsg );
	}
}

/*
================
idMultiplayerGame::SuddenRespawns
solely for LMN if an end game ( fragLimitTimeout ) was entered and aborted before expiration
LMN players which still have lives left need to be respawned without being marked lastManOver
================
*/
void idMultiplayerGame::SuddenRespawn( void ) {
	int i;

	if ( gameLocal.gameType != GAME_LASTMAN ) {
		return;
	}

	for ( i = 0; i < gameLocal.numClients; i++ ) {
		if ( !gameLocal.entities[ i ] || !gameLocal.entities[ i ]->IsType( idPlayer::Type ) ) {
			continue;
		}
		if ( !CanPlay( static_cast< idPlayer * >( gameLocal.entities[ i ] ) ) ) {
			continue;
		}
		if ( static_cast< idPlayer * >( gameLocal.entities[ i ] )->lastManOver ) {
			continue;
		}
		static_cast< idPlayer * >( gameLocal.entities[ i ] )->lastManPlayAgain = true;
	}
}

/*
================
idMultiplayerGame::CheckSpawns
================
*/
void idMultiplayerGame::CheckRespawns( idPlayer *spectator ) {
	for( int i = 0 ; i < gameLocal.numClients ; i++ ) {
		idEntity *ent = gameLocal.entities[ i ];
		if ( !ent || !ent->IsType( idPlayer::Type ) ) {
			continue;
		}
		idPlayer *p = static_cast<idPlayer *>(ent);
		// once we hit sudden death, nobody respawns till game has ended
		if ( WantRespawn( p ) || p == spectator ) {
			if ( gameState == SUDDENDEATH && gameLocal.gameType != GAME_LASTMAN ) {
				// respawn rules while sudden death are different
				// sudden death may trigger while a player is dead, so there are still cases where we need to respawn
				// don't do any respawns while we are in end game delay though
				if ( !fragLimitTimeout ) {
					if ( gameLocal.gameType == GAME_TDM || p->IsLeader() ) {
#ifdef _DEBUG
						if ( gameLocal.gameType == GAME_TOURNEY ) {
							assert( p->entityNumber == currentTourneyPlayer[ 0 ] || p->entityNumber == currentTourneyPlayer[ 1 ] );
						}
#endif
						p->ServerSpectate( false );
					} else if ( !p->IsLeader() ) {
						// sudden death is rolling, this player is not a leader, have him spectate
						p->ServerSpectate( true );
						CheckAbortGame();
					}
				}
			} else {
				if (gameLocal.gameType == GAME_SP)
				{ //HUMANHEAD rww - stick players in immediately for coop
					p->ServerSpectate( false );
				}
				else if ( gameLocal.gameType == GAME_DM ||
					gameLocal.gameType == GAME_TDM ) {
					if ( gameState == WARMUP || gameState == COUNTDOWN || gameState == GAMEON ) {
						p->ServerSpectate( false );
					}				
				} else if ( gameLocal.gameType == GAME_TOURNEY ) {
					if ( i == currentTourneyPlayer[ 0 ] || i == currentTourneyPlayer[ 1 ] ) {
						if ( gameState == WARMUP || gameState == COUNTDOWN || gameState == GAMEON ) {
							p->ServerSpectate( false );
						}
					} else if ( gameState == WARMUP ) {
						// make sure empty tourney slots get filled first
						FillTourneySlots( );
						if ( i == currentTourneyPlayer[ 0 ] || i == currentTourneyPlayer[ 1 ] ) {
							p->ServerSpectate( false );
						}
					}
				} else if ( gameLocal.gameType == GAME_LASTMAN ) {
					if ( gameState == WARMUP || gameState == COUNTDOWN ) {
						p->ServerSpectate( false );
					} else if ( gameState == GAMEON || gameState == SUDDENDEATH ) {
						if ( gameState == GAMEON && playerState[ i ].fragCount > 0 && p->lastManPresent ) {
							assert( !p->lastManOver );
							p->ServerSpectate( false );
						} else if ( p->lastManPlayAgain && p->lastManPresent ) {
							assert( gameState == SUDDENDEATH );
							p->ServerSpectate( false );
						} else {
							// if a fragLimitTimeout was engaged, do NOT mark lastManOver as that could mean
							// everyone ends up spectator and game is stalled with no end
							// if the frag limit delay is engaged and cancels out before expiring, LMN players are
							// respawned to play the tie again ( through SuddenRespawn and lastManPlayAgain )
							if ( !fragLimitTimeout && !p->lastManOver ) {
								common->DPrintf( "client %d has lost all last man lives\n", i );
								// end of the game for this guy, send him to spectators
								p->lastManOver = true;
								// clients don't have access to lastManOver
								// so set the fragCount to something silly ( used in scoreboard and player ranking )
								playerState[ i ].fragCount = LASTMAN_NOLIVES;
								p->ServerSpectate( true );
								
								//Check for a situation where the last two player dies at the same time and don't
								//try to respawn manually...This was causing all players to go into spectate mode
								//and the server got stuck
								{
									int j;
									for ( j = 0; j < gameLocal.numClients; j++ ) {
										if ( !gameLocal.entities[ j ] ) {
											continue;
										}
										if ( !CanPlay( static_cast< idPlayer * >( gameLocal.entities[ j ] ) ) ) {
											continue;
										}
										if ( !static_cast< idPlayer * >( gameLocal.entities[ j ] )->lastManOver ) {
											break;
										}
									}
									if( j == gameLocal.numClients) {
										//Everyone is dead so don't allow this player to spectate
										//so the match will end
										p->ServerSpectate( false );
									}
								}
							}
						}
					}
				}
			}
		} else if ( p->wantSpectate && !p->spectating ) {
			playerState[ i ].fragCount = 0; // whenever you willingly go spectate during game, your score resets
			p->ServerSpectate( true );
			UpdateTourneyLine();
			CheckAbortGame();
		}
	}
}

/*
================
idMultiplayerGame::ForceReady
================
*/
void idMultiplayerGame::ForceReady( ) {

	for( int i = 0 ; i < gameLocal.numClients ; i++ ) {
		idEntity *ent = gameLocal.entities[ i ];
		if ( !ent || !ent->IsType( idPlayer::Type ) ) {
			continue;
		}
		idPlayer *p = static_cast<idPlayer *>( ent );
		if ( !p->IsReady() ) {
			PrintMessageEvent( -1, MSG_FORCEREADY, i );
			p->forcedReady = true;
		}
	}
}

/*
================
idMultiplayerGame::ForceReady_f
================
*/
void idMultiplayerGame::ForceReady_f( const idCmdArgs &args ) {
	if ( !gameLocal.isMultiplayer || gameLocal.isClient ) {
		common->Printf( "forceReady: multiplayer server only\n" );
		return;
	}
	gameLocal.mpGame.ForceReady();
}

/*
================
idMultiplayerGame::DropWeapon
================
*/
void idMultiplayerGame::DropWeapon( int clientNum ) {
	assert( !gameLocal.isClient );
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}
	idEntity *ent = gameLocal.entities[ clientNum ];
	if ( !ent || !ent->IsType( idPlayer::Type ) ) {
		return;
	}
	static_cast< idPlayer* >( ent )->DropWeapon( false );
}

/*
================
idMultiplayerGame::DropWeapon_f
================
*/
void idMultiplayerGame::DropWeapon_f( const idCmdArgs &args ) {
	//HUMANHEAD rww - disabling functionality for this, for now (and probably for good)
	/*
	if ( !gameLocal.isMultiplayer ) {
		common->Printf( "clientDropWeapon: only valid in multiplayer\n" );
		return;
	}
	idBitMsg	outMsg;
	byte		msgBuf[128];
	outMsg.Init( msgBuf, sizeof( msgBuf ) );
	outMsg.WriteByte( GAME_RELIABLE_MESSAGE_DROPWEAPON );
	networkSystem->ClientSendReliableMessage( outMsg );
	*/
	//HUMANHEAD END
}

/*
================
idMultiplayerGame::MessageMode_f
================
*/
void idMultiplayerGame::MessageMode_f( const idCmdArgs &args ) {
	gameLocal.mpGame.MessageMode( args );
}

/*
================
idMultiplayerGame::MessageMode
================
*/
void idMultiplayerGame::MessageMode( const idCmdArgs &args ) {
	const char *mode;
	int imode;

	if ( !gameLocal.isMultiplayer ) {
		common->Printf( "clientMessageMode: only valid in multiplayer\n" );
		return;
	}
	if ( !mainGui ) {
		common->Printf( "no local client\n" );
		return;
	}
	mode = args.Argv( 1 );
	if ( !mode[ 0 ] ) {
		imode = 0;
	} else {
		imode = atoi( mode );
	}
	msgmodeGui->SetStateString( "messagemode", imode ? "1" : "0" );
	msgmodeGui->SetStateString( "chattext", "" );
	nextMenu = 2;
	// let the session know that we want our ingame main menu opened
	gameLocal.sessionCommand = "game_startmenu";
}

/*
================
idMultiplayerGame::Vote_f
FIXME: voting from console
================
*/
void idMultiplayerGame::Vote_f( const idCmdArgs &args ) {
	if ( !gameLocal.isMultiplayer ) {
		common->Printf( "vote: only available in multiplayer\n" );
		return;
	}
	if ( args.Argc() < 2 ) {
		common->Printf( "usage: vote <yes | no>\n" );
		return;
	}
	const char *val = args.Argv( 1 );
	if ( !idStr::Icmp( val, "yes" ) || !idStr::Icmp( val, "y" ) || !idStr::Icmp( val, "1" ) ) {
		gameLocal.mpGame.CastVote( gameLocal.localClientNum, true );
	} else if ( !idStr::Icmp( val, "no" ) || !idStr::Icmp( val, "n" ) || !idStr::Icmp( val, "0" ) ) {
		gameLocal.mpGame.CastVote( gameLocal.localClientNum, false );
	} else {
		common->Printf( "usage: vote <yes | no>\n" );
	}
}

/*
================
idMultiplayerGame::CallVote_f
================
*/
void idMultiplayerGame::CallVote_f( const idCmdArgs &args ) {
	if ( !gameLocal.isMultiplayer ) {
		common->Printf( "callvote: only available in multiplayer\n" );
		return;
	}
	if ( args.Argc() < 2 ) {
		common->Printf( "usage: callvote <restart | nextmap | randommap | map <name> | gametype <dm|tdm> | timelimit <m> | fraglimit <n> | kick <id> | spectators>\n" );
		return;
	}
	const char *kind = args.Argv( 1 );
	const char *val = args.Argc() >= 3 ? args.Argv( 2 ) : "";
	if ( !idStr::Icmp( kind, "restart" ) ) {
		gameLocal.mpGame.ClientCallVote( VOTE_RESTART, "" );
	} else if ( !idStr::Icmp( kind, "nextmap" ) ) {
		gameLocal.mpGame.ClientCallVote( VOTE_NEXTMAP, "" );
	} else if ( !idStr::Icmp( kind, "randommap" ) ) {
		gameLocal.mpGame.ClientCallVote( VOTE_RANDOMMAP, "" );
	} else if ( !idStr::Icmp( kind, "map" ) && val[ 0 ] != '\0' ) {
		const int idx = gameLocal.mpMapHost.Database().FindMap( val );
		const char *resolved = ( idx >= 0 ) ? gameLocal.mpMapHost.Database().Map( idx )->path : val;
		gameLocal.mpGame.ClientCallVote( VOTE_MAP, resolved );
	} else if ( !idStr::Icmp( kind, "timelimit" ) && val[ 0 ] != '\0' ) {
		gameLocal.mpGame.ClientCallVote( VOTE_TIMELIMIT, val );
	} else if ( !idStr::Icmp( kind, "fraglimit" ) && val[ 0 ] != '\0' ) {
		gameLocal.mpGame.ClientCallVote( VOTE_FRAGLIMIT, val );
	} else if ( !idStr::Icmp( kind, "gametype" ) && val[ 0 ] != '\0' ) {
		const bool isTdm = !idStr::Icmp( val, "1" ) || !idStr::Icmp( val, "tdm" ) || !idStr::Icmp( val, "team dm" ) || !idStr::Icmp( val, "teamdm" );
		gameLocal.mpGame.ClientCallVote( VOTE_GAMETYPE, isTdm ? "1" : "0" );
	} else if ( !idStr::Icmp( kind, "kick" ) && val[ 0 ] != '\0' ) {
		gameLocal.mpGame.ClientCallVote( VOTE_KICK, val );
	} else if ( !idStr::Icmp( kind, "spectators" ) ) {
		gameLocal.mpGame.ClientCallVote( VOTE_SPECTATORS, "" );
	} else {
		common->Printf( "callvote: unknown or incomplete vote '%s'\n", kind );
	}
}

/*
================
idMultiplayerGame::PublishRetainedVoteState
================
*/
void idMultiplayerGame::PublishRetainedVoteState( idUserInterface *gui ) const {
	if ( gui == NULL ) {
		return;
	}
	const bool active = ( vote != VOTE_NONE );
	int voters = 0;
	if ( !gameLocal.isClient && active && voteEligibleCount > 0 ) {
		voters = voteEligibleCount;
	} else {
		const int clientLimit = Min( gameLocal.numClients, MAX_CLIENTS );
		for ( int i = 0; i < clientLimit; ++i ) {
			if ( IsEligibleVotePlayerSlot( i ) ) {
				++voters;
			}
		}
	}
	if ( voters < yesVotes + noVotes ) {
		voters = yesVotes + noVotes;
	}
	const int yes = active ? yesVotes : 0;
	const int no = active ? noVotes : 0;
	const int total = Max( 1, voters );
	gui->SetStateString( "mp.vote.desc", active ? voteString.c_str() : "" );
	gui->SetStateInt( "mp.vote.yes", yes );
	gui->SetStateInt( "mp.vote.no", no );
	gui->SetStateInt( "mp.vote.voters", voters );
	gui->SetStateFloat( "mp.vote.yes_frac", active ? idMath::ClampFloat( 0.0f, 1.0f, static_cast<float>( yes ) / static_cast<float>( total ) ) : 0.0f );
	gui->SetStateFloat( "mp.vote.no_frac", active ? idMath::ClampFloat( 0.0f, 1.0f, static_cast<float>( no ) / static_cast<float>( total ) ) : 0.0f );
}

/*
================
idMultiplayerGame::PublishMatchResultsForPick
================
*/
void idMultiplayerGame::PublishMatchResultsForPick( idUserInterface *gui ) const {
	if ( gui == NULL ) {
		return;
	}
	const bool isTeam = ( gameLocal.gameType == GAME_TDM );
	gui->SetStateBool( "mp.pick.is_team", isTeam );
	gui->SetStateString( "mp.pick.map_name", gameLocal.mpMapHost.ResolveDisplayName( gameLocal.serverInfo.GetString( "si_map" ) ).c_str() );
	gui->SetStateString( "mp.pick.mode_name", isTeam ? "Team Deathmatch" : "Deathmatch" );

	int redScore = 0;
	int blueScore = 0;
	if ( isTeam ) {
		for ( int i = 0; i < numRankedPlayers; ++i ) {
			idPlayer *p = rankedPlayers[ i ];
			if ( p == NULL ) {
				continue;
			}
			const bool isRed = ( idStr::Icmp( p->GetUserInfo()->GetString( "ui_team" ), "Red" ) == 0 );
			const int tf = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[ p->entityNumber ].teamFragCount );
			if ( isRed ) {
				redScore = tf;
			} else {
				blueScore = tf;
			}
		}
	}
	gui->SetStateInt( "mp.pick.red_score", redScore );
	gui->SetStateInt( "mp.pick.blue_score", blueScore );

	idStr winnerBanner;
	if ( isTeam ) {
		if ( redScore > blueScore ) {
			winnerBanner = va( "Red Team Wins  (%d - %d)", redScore, blueScore );
		} else if ( blueScore > redScore ) {
			winnerBanner = va( "Blue Team Wins  (%d - %d)", blueScore, redScore );
		} else {
			winnerBanner = va( "Match Tied  (%d - %d)", redScore, blueScore );
		}
	} else if ( numRankedPlayers > 0 && rankedPlayers[ 0 ] != NULL ) {
		idStr winName = gameLocal.userInfo[ rankedPlayers[ 0 ]->entityNumber ].GetString( "ui_name", "Player" );
		winName.RemoveColors();
		const int topFrags = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[ rankedPlayers[ 0 ]->entityNumber ].fragCount );
		winnerBanner = va( "%s Wins  (%d %s)", winName.c_str(), topFrags, topFrags == 1 ? "Frag" : "Frags" );
	} else {
		winnerBanner = "Match Complete";
	}
	gui->SetStateString( "mp.pick.winner", winnerBanner.c_str() );

	static const int PICK_RESULT_ROWS = 6;
	int rowCount = 0;
	for ( int i = 0; i < numRankedPlayers && rowCount < PICK_RESULT_ROWS; ++i ) {
		idPlayer *p = rankedPlayers[ i ];
		if ( p == NULL ) {
			continue;
		}
		const int cnum = p->entityNumber;
		idStr pname = gameLocal.userInfo[ cnum ].GetString( "ui_name", "Player" );
		pname.RemoveColors();
		const int frags = idMath::ClampInt( MP_PLAYER_MINFRAGS, MP_PLAYER_MAXFRAGS, playerState[ cnum ].fragCount );
		const int wins = playerState[ cnum ].wins;
		const int ping = playerState[ cnum ].ping;
		const int teamId = isTeam ? ( idStr::Icmp( gameLocal.userInfo[ cnum ].GetString( "ui_team" ), "Red" ) == 0 ? 1 : 2 ) : 0;
		const char *portrait = p->GetModelPortraitName( true );

		gui->SetStateString( va( "mp.pick.row%d.rank", rowCount ), va( "#%d", rowCount + 1 ) );
		gui->SetStateString( va( "mp.pick.row%d.name", rowCount ), pname.c_str() );
		gui->SetStateString( va( "mp.pick.row%d.score", rowCount ), va( "%d", frags ) );
		gui->SetStateString( va( "mp.pick.row%d.wins", rowCount ), va( "%d", wins ) );
		gui->SetStateString( va( "mp.pick.row%d.ping", rowCount ), va( "%d", ping ) );
		gui->SetStateInt( va( "mp.pick.row%d.team", rowCount ), teamId );
		gui->SetStateBool( va( "mp.pick.row%d.self", rowCount ), cnum == gameLocal.localClientNum );
		gui->SetStateString( va( "mp.pick.row%d.portrait", rowCount ), portrait != NULL ? portrait : "" );
		++rowCount;
	}
	for ( int i = rowCount; i < PICK_RESULT_ROWS; ++i ) {
		gui->SetStateString( va( "mp.pick.row%d.rank", i ), "" );
		gui->SetStateString( va( "mp.pick.row%d.name", i ), "" );
		gui->SetStateString( va( "mp.pick.row%d.score", i ), "" );
		gui->SetStateString( va( "mp.pick.row%d.wins", i ), "" );
		gui->SetStateString( va( "mp.pick.row%d.ping", i ), "" );
		gui->SetStateInt( va( "mp.pick.row%d.team", i ), 0 );
		gui->SetStateBool( va( "mp.pick.row%d.self", i ), false );
		gui->SetStateString( va( "mp.pick.row%d.portrait", i ), "" );
	}
	gui->SetStateInt( "mp.pick.row_count", rowCount );
}

/*
================
idMultiplayerGame::VoteRateLimitAccepted
================
*/
bool idMultiplayerGame::VoteRateLimitAccepted( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return false;
	}
	const int now = Max( 0, gameLocal.time );
	const int deadline = nextVoteAllowedTime[ clientNum ];
	if ( now >= deadline ) {
		return true;
	}
	if ( now >= nextVoteRejectNoticeTime[ clientNum ] ) {
		nextVoteRejectNoticeTime[ clientNum ] = now + VOTE_REJECT_NOTICE_INTERVAL_MSEC;
		char secondsStr[ 32 ];
		idStr::snPrintf( secondsStr, sizeof( secondsStr ), "%d", ( deadline - now + 999 ) / 1000 );
		const char *strPtr[ 2 ] = { "#str_42750", secondsStr };
		gameLocal.ServerSendSpecialMessage( idGameLocal::SPECIALMSG_ALREADYRUNNINGMAP, clientNum, "#str_02047", 2, strPtr );
	}
	common->DPrintf( "client %d: vote call rejected during cooldown\n", clientNum );
	return false;
}

/*
================
idMultiplayerGame::VoteLimitAccepted
================
*/
bool idMultiplayerGame::VoteLimitAccepted( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return false;
	}
	const int limit = g_voteLimit.GetInteger();
	if ( limit <= 0 || votesCalledThisMap[ clientNum ] < limit ) {
		return true;
	}
	const int now = Max( 0, gameLocal.time );
	if ( now >= nextVoteRejectNoticeTime[ clientNum ] ) {
		nextVoteRejectNoticeTime[ clientNum ] = now + VOTE_REJECT_NOTICE_INTERVAL_MSEC;
		const char *strPtr[ 1 ] = { "#str_42755" };
		gameLocal.ServerSendSpecialMessage( idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr );
	}
	common->DPrintf( "client %d: called vote past g_voteLimit %d - ignored\n", clientNum, limit );
	return false;
}

/*
================
idMultiplayerGame::StampVoteRateLimit
================
*/
void idMultiplayerGame::StampVoteRateLimit( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}
	nextVoteAllowedTime[ clientNum ] = voteTimeOut > 0x7fffffff - VOTE_CALL_COOLDOWN_MSEC
		? 0x7fffffff
		: voteTimeOut + VOTE_CALL_COOLDOWN_MSEC;
	if ( votesCalledThisMap[ clientNum ] < 0x7fffffff ) {
		votesCalledThisMap[ clientNum ]++;
	}
}

/*
================
idMultiplayerGame::ResetVoteCooldownSlot
================
*/
void idMultiplayerGame::ResetVoteCooldownSlot( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}
	nextVoteAllowedTime[ clientNum ] = 0;
	nextVoteRejectNoticeTime[ clientNum ] = 0;
	votesCalledThisMap[ clientNum ] = 0;
}

/*
================
idMultiplayerGame::ServerStartVote
================
*/
void idMultiplayerGame::ServerStartVote( int clientNum, vote_flags_t voteIndex, const char *value ) {
	int i;

	assert( vote == VOTE_NONE );

	if ( gameLocal.isClient || vote != VOTE_NONE || !IsEligibleVotePlayerSlot( clientNum ) ) {
		return;
	}

	int kickClient = -1;
	int kickSpawnId = -1;
	if ( voteIndex == VOTE_KICK ) {
		if ( !ParseVotePlayerSlot( value, kickClient ) ||
				IsBotVotePlayerSlot( kickClient ) ||
				kickClient == gameLocal.localClientNum ||
				gameLocal.spawnIds[ kickClient ] < 0 ) {
			return;
		}
		kickSpawnId = gameLocal.spawnIds[ kickClient ];
	}

	// setup
	yesVotes = 1;
	noVotes = 0;
	vote = voteIndex;
	voteValue = value;
	voteTimeOut = gameLocal.time + VOTE_DURATION_MSEC;
	voteExecTime = 0;
	voteEligibleCount = 0;
	voteKickClientNum = kickClient;
	voteKickSpawnId = kickSpawnId;
	StampVoteRateLimit( clientNum );

	// Freeze the eligible human electorate at vote start. Bots never enter the
	// pool, and players joining mid-vote cannot vote or alter the denominator.
	const int clientLimit = Min( gameLocal.numClients, MAX_CLIENTS );
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( i < clientLimit && IsEligibleVotePlayerSlot( i ) ) {
			playerState[ i ].vote = ( i == clientNum ) ? PLAYER_VOTE_YES : PLAYER_VOTE_WAIT;
			voteEligibleCount++;
		} else {
			playerState[ i ].vote = PLAYER_VOTE_NONE;
		}
	}
}

/*
================
idMultiplayerGame::ClientStartVote
================
*/
#if _HH_LOCALIZE_VOTESTRINGS
void idMultiplayerGame::ClientStartVote( int clientNum, voteStringType_e strType, const int numStrings, const char **strings ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS || numStrings < 0 || numStrings > 16 ) {
		return;
	}
	if ( !gameLocal.isClient ) {
		idBitMsg	outMsg;
		byte		msgBuf[ MAX_GAME_MESSAGE_SIZE ];

		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_STARTVOTE );
		outMsg.WriteByte( clientNum );
		assert(strType < (1<<6));
		outMsg.WriteBits(strType, 6);
		assert(numStrings < (1<<4));
		outMsg.WriteBits(numStrings, 4);
		for (int i = 0; i < numStrings; i++) {
			outMsg.WriteString( strings[i] );
		}
		networkSystem->ServerSendReliableMessage( -1, outMsg );
	}

	auto safeLangFmt = []( const char *key ) -> const char * {
		if ( key == NULL || idStr::Icmpn( key, "#str_", 5 ) != 0 ) {
			return NULL;
		}
		return common->GetLanguageDict()->GetString( key );
	};

	static char assembledVoteString[MAX_STRING_CHARS];
	assembledVoteString[0] = '\0';
	switch (strType) {
		case VOTESTR_JUSTONE:
			if ( numStrings >= 1 && strings[0] != NULL ) {
				idStr::snPrintf( assembledVoteString, sizeof( assembledVoteString ), "%s", common->GetLanguageDict()->GetString( strings[0] ) );
			}
			break;
		case VOTESTR_TIMELIMIT:
			if ( numStrings >= 2 && strings[0] != NULL && strings[1] != NULL ) {
				const char *fmt = safeLangFmt( strings[0] );
				if ( fmt != NULL ) {
					idStr::snPrintf( assembledVoteString, sizeof( assembledVoteString ), fmt, atoi( strings[1] ) );
				}
			}
			break;
		case VOTESTR_FRAGLIMIT:
			if ( numStrings >= 3 && strings[0] != NULL && strings[1] != NULL && strings[2] != NULL ) {
				const char *fmt = safeLangFmt( strings[0] );
				if ( fmt != NULL ) {
					idStr::snPrintf( assembledVoteString, sizeof( assembledVoteString ), fmt, common->GetLanguageDict()->GetString( strings[1] ), atoi( strings[2] ) );
				}
			}
			break;
		case VOTESTR_VALUE:
			if ( numStrings >= 2 && strings[0] != NULL && strings[1] != NULL ) {
				const char *fmt = safeLangFmt( strings[0] );
				if ( fmt != NULL ) {
					idStr::snPrintf( assembledVoteString, sizeof( assembledVoteString ), fmt, strings[1] );
				}
			}
			break;
		case VOTESTR_CLNUMNAME:
			if ( numStrings >= 3 && strings[0] != NULL && strings[1] != NULL && strings[2] != NULL ) {
				const char *fmt = safeLangFmt( strings[0] );
				if ( fmt != NULL ) {
					idStr::snPrintf( assembledVoteString, sizeof( assembledVoteString ), fmt, atoi( strings[1] ), strings[2] );
				}
			}
			break;
		case VOTESTR_NAMEVAL:
			if ( numStrings >= 2 && strings[0] != NULL && strings[1] != NULL ) {
				const char *fmt = safeLangFmt( strings[0] );
				if ( fmt != NULL ) {
					idStr::snPrintf( assembledVoteString, sizeof( assembledVoteString ), fmt, common->GetLanguageDict()->GetString( strings[1] ) );
				}
			}
			break;
		default:
			idStr::Copynz( assembledVoteString, "unknown", sizeof( assembledVoteString ) );
			break;
	}
	if ( assembledVoteString[0] == '\0' ) {
		idStr::Copynz( assembledVoteString, "unknown", sizeof( assembledVoteString ) );
	}

	voteString = assembledVoteString;
	AddChatLine( "%s", va( common->GetLanguageDict()->GetString( "#str_04279" ), gameLocal.userInfo[ clientNum ].GetString( "ui_name" ) ) );
	if ( gameSoundWorld != NULL ) {
		gameSoundWorld->PlayShaderDirectly( GlobalSoundStrings[ SND_VOTE ] );
	}
	if ( clientNum == gameLocal.localClientNum ) {
		voted = true;
	} else {
		voted = false;
	}
	if ( gameLocal.isClient ) {
		// set the vote value to something so the vote line is displayed
		vote = VOTE_RESTART;
		yesVotes = 1;
		noVotes = 0;
		voteTimeOut = gameLocal.time + VOTE_DURATION_MSEC;	// HUMANHEAD pdm: predict vote expiration time on clients
	}
}
#else
void idMultiplayerGame::ClientStartVote( int clientNum, const char *_voteString ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}
	idBitMsg	outMsg;
	byte		msgBuf[ MAX_GAME_MESSAGE_SIZE ];

	if ( !gameLocal.isClient ) {
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_STARTVOTE );
		outMsg.WriteByte( clientNum );
		outMsg.WriteString( _voteString );
		networkSystem->ServerSendReliableMessage( -1, outMsg );
	}

	voteString = _voteString;
	AddChatLine( "%s", va( common->GetLanguageDict()->GetString( "#str_04279" ), gameLocal.userInfo[ clientNum ].GetString( "ui_name" ) ) );
	if ( gameSoundWorld != NULL ) {
		gameSoundWorld->PlayShaderDirectly( GlobalSoundStrings[ SND_VOTE ] );
	}
	if ( clientNum == gameLocal.localClientNum ) {
		voted = true;
	} else {
		voted = false;
	}
	if ( gameLocal.isClient ) {
		// set the vote value to something so the vote line is displayed
		vote = VOTE_RESTART;
		yesVotes = 1;
		noVotes = 0;
		voteTimeOut = gameLocal.time + VOTE_DURATION_MSEC;	// HUMANHEAD pdm: predict vote expiration time on clients
	}
}
#endif

/*
================
idMultiplayerGame::ClientUpdateVote
================
*/
void idMultiplayerGame::ClientUpdateVote( vote_result_t status, int yesCount, int noCount ) {
	idBitMsg	outMsg;
	byte		msgBuf[ MAX_GAME_MESSAGE_SIZE ];

	if ( !gameLocal.isClient ) {
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_UPDATEVOTE );
		outMsg.WriteByte( status );
		outMsg.WriteByte( idMath::ClampInt( 0, 255, yesCount ) );
		outMsg.WriteByte( idMath::ClampInt( 0, 255, noCount ) );
		networkSystem->ServerSendReliableMessage( -1, outMsg );
	}

	if ( vote == VOTE_NONE ) {
		// clients coming in late don't get the vote start and are not allowed to vote
		return;
	}

	switch ( status ) {
		case VOTE_FAILED:
			AddChatLine( common->GetLanguageDict()->GetString( "#str_04278" ) );
			if ( gameSoundWorld != NULL ) {
				gameSoundWorld->PlayShaderDirectly( GlobalSoundStrings[ SND_VOTE_FAILED ] );
			}
			if ( gameLocal.isClient ) {
				vote = VOTE_NONE;
				voted = false;
				voteTimeOut = 0;
				voteString.Clear();
			}
			break;
		case VOTE_PASSED:
			AddChatLine( common->GetLanguageDict()->GetString( "#str_04277" ) );
			if ( gameSoundWorld != NULL ) {
				gameSoundWorld->PlayShaderDirectly( GlobalSoundStrings[ SND_VOTE_PASSED ] );
			}
			break;
		case VOTE_RESET:
			if ( gameLocal.isClient ) {
				vote = VOTE_NONE;
				voted = false;
				voteTimeOut = 0;
				voteString.Clear();
			}
			break;
		case VOTE_ABORTED:
			AddChatLine( common->GetLanguageDict()->GetString( "#str_04276" ) );
			if ( gameLocal.isClient ) {
				vote = VOTE_NONE;
				voted = false;
				voteTimeOut = 0;
				voteString.Clear();
			}
			break;
		default:
			break;
	}
	if ( gameLocal.isClient ) {
		yesVotes = yesCount;
		noVotes = noCount;
	}
}

/*
================
idMultiplayerGame::ClientCallVote
================
*/
void idMultiplayerGame::ClientCallVote( vote_flags_t voteIndex, const char *voteValue, int kickSpawnId ) {
	idBitMsg	outMsg;
	byte		msgBuf[ MAX_GAME_MESSAGE_SIZE ];

	if ( voteIndex == VOTE_KICK ) {
		int targetClient = -1;
		if ( !ParseVotePlayerSlot( voteValue, targetClient ) ) {
			return;
		}
		if ( kickSpawnId < 0 ) {
			kickSpawnId = gameLocal.spawnIds[ targetClient ];
		}
		if ( !IsCurrentVotePlayerTarget( targetClient, kickSpawnId ) ) {
			return;
		}
	}

	// send 
	outMsg.Init( msgBuf, sizeof( msgBuf ) );
	outMsg.WriteByte( GAME_RELIABLE_MESSAGE_CALLVOTE );
	outMsg.WriteByte( voteIndex );
	outMsg.WriteString( voteValue );
	if ( voteIndex == VOTE_KICK ) {
		outMsg.WriteLong( kickSpawnId );
	}
	networkSystem->ClientSendReliableMessage( outMsg );
}

/*
================
idMultiplayerGame::CastVote
================
*/
void idMultiplayerGame::CastVote( int clientNum, bool castVote ) {
	idBitMsg	outMsg;
	byte		msgBuf[ 128 ];

	if ( gameLocal.isClient ) {
		if ( vote == VOTE_NONE ) {
			return;
		}
		if ( clientNum == gameLocal.localClientNum ) {
			const idPlayer *localPlayer = gameLocal.GetLocalPlayer();
			if ( gameLocal.serverInfo.GetBool( "si_spectatorVote" ) || localPlayer == NULL || !localPlayer->wantSpectate ) {
				voted = true;
			}
		}
		outMsg.Init( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_CASTVOTE );
		outMsg.WriteByte( castVote ? 1 : 0 );
		networkSystem->ClientSendReliableMessage( outMsg );
		return;
	}

	// sanity
	if ( !IsValidVotePlayerSlot( clientNum ) || !playerState[ clientNum ].ingame || IsBotVotePlayerSlot( clientNum ) ) {
		common->DPrintf( "client %d: cast vote ignored (invalid, not ingame, or bot)\n", clientNum );
		return;
	}
	if ( vote == VOTE_NONE ) {
		gameLocal.ServerSendChatMessage( clientNum, "server", common->GetLanguageDict()->GetString( "#str_04275" ) );
		common->DPrintf( "client %d: cast vote while no vote in progress\n", clientNum );
		return;
	}
	if ( voteExecTime != 0 ) {
		common->DPrintf( "client %d: cast vote ignored during post-pass execution delay\n", clientNum );
		return;
	}
	if ( playerState[ clientNum ].vote != PLAYER_VOTE_WAIT ) {
		const idPlayer *player = static_cast<const idPlayer *>( gameLocal.entities[ clientNum ] );
		if ( playerState[ clientNum ].vote == PLAYER_VOTE_NONE && player->wantSpectate && !gameLocal.serverInfo.GetBool( "si_spectatorVote" ) ) {
			const char *strPtr[ 1 ] = { "#str_42756" };
			gameLocal.ServerSendSpecialMessage( idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr );
		} else {
			gameLocal.ServerSendChatMessage( clientNum, "server", common->GetLanguageDict()->GetString( "#str_04274" ) );
		}
		common->DPrintf( "client %d: cast vote - vote %d != PLAYER_VOTE_WAIT\n", clientNum, playerState[ clientNum ].vote );
		return;
	}

	if ( castVote ) {
		playerState[ clientNum ].vote = PLAYER_VOTE_YES;
		yesVotes++;
	} else {
		playerState[ clientNum ].vote = PLAYER_VOTE_NO;
		noVotes++;
	}
	if ( clientNum == gameLocal.localClientNum ) {
		voted = true;
	}

#if HUMANHEAD // HUMANHEAD pdm: Announce client's vote
	PrintMessageEvent( -1, MSG_PLAYERVOTED, clientNum, (int)castVote );
#endif

	ClientUpdateVote( VOTE_UPDATE, yesVotes, noVotes );
}

/*
================
idMultiplayerGame::ServerCallVote
================
*/
void idMultiplayerGame::ServerCallVote( int clientNum, const idBitMsg &msg ) {
	vote_flags_t	voteIndex;
	int				vote_timeLimit, vote_fragLimit, vote_clientNum, vote_gameTypeIndex;
	int				kickSpawnId = -1;
	char			value[ MAX_STRING_CHARS ];

	assert( clientNum != -1 );
	assert( !gameLocal.isClient );
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}

	// Decode and validate wire framing completely before touching policy or state.
	if ( msg.GetRemainingReadBits() < 8 ) {
		common->Warning( "client %d: truncated callvote message - ignored", clientNum );
		return;
	}
	voteIndex = (vote_flags_t)msg.ReadByte();
	if ( !HasBoundedMessageString( msg, sizeof( value ) ) ) {
		common->Warning( "client %d: missing or oversized callvote value - ignored", clientNum );
		return;
	}
	msg.ReadString( value, sizeof( value ) );
	if ( voteIndex == VOTE_KICK ) {
		if ( msg.GetRemainingReadBits() != 32 ) {
			common->Warning( "client %d: kick vote missing or malformed target identity (%d bits) - ignored", clientNum, msg.GetRemainingReadBits() );
			return;
		}
		kickSpawnId = msg.ReadLong();
	} else if ( msg.GetRemainingReadBits() != 0 ) {
		common->Warning( "client %d: callvote contains %d trailing bits - ignored", clientNum, msg.GetRemainingReadBits() );
		return;
	}
	if ( msg.IsReadOverflowed() ) {
		return;
	}

#if _HH_LOCALIZE_VOTESTRINGS
	const char		*strPtr[16];
	char			strIntHolder[MAX_STRING_CHARS];
#endif

	// Only connected, ingame human players (and spectators when si_spectatorVote 1)
	// may call a vote; bots never enter the voting pool.
	if ( !IsEligibleVotePlayerSlot( clientNum ) ) {
		if ( IsValidVotePlayerSlot( clientNum ) && IsInGame( clientNum ) && !IsBotVotePlayerSlot( clientNum ) &&
				!gameLocal.serverInfo.GetBool( "si_spectatorVote" ) ) {
			const char *specStr[ 1 ] = { "#str_42756" };
			gameLocal.ServerSendSpecialMessage( idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, specStr );
		}
		common->DPrintf( "client %d: ineligible to call vote - ignored\n", clientNum );
		return;
	}

	if ( !gameLocal.serverInfo.GetBool( "si_allowVoting", "1" ) ) {
		const char *disStr[ 1 ] = { "#str_108023" };
		gameLocal.ServerSendSpecialMessage( idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, disStr );
		common->DPrintf( "client %d: voting disabled by si_allowVoting - ignored\n", clientNum );
		return;
	}

	// Enforce server-side g_voteFlags, per-caller cooldown, and per-map vote limit.
	if ( voteIndex < VOTE_RESTART || voteIndex >= VOTE_COUNT ) {
		common->DPrintf( "client %d: invalid vote index %d - ignored\n", clientNum, (int)voteIndex );
		return;
	}
	if ( ( g_voteFlags.GetInteger() & ( 1 << voteIndex ) ) != 0 ) {
		common->DPrintf( "client %d: vote index %d disabled by g_voteFlags - ignored\n", clientNum, (int)voteIndex );
		return;
	}
	if ( !VoteRateLimitAccepted( clientNum ) || !VoteLimitAccepted( clientNum ) ) {
		return;
	}

	// sanity checks - setup the vote
	if ( vote != VOTE_NONE ) {
		//HUMANHEAD PCF rww 05/17/06
		//gameLocal.ServerSendChatMessage( clientNum, "server", common->GetLanguageDict()->GetString( "#str_04273" ) );
		strPtr[0] = "#str_04273";
		gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr);
		//HUMANHEAD END
		common->DPrintf( "client %d: called vote while voting already in progress - ignored\n", clientNum );
		return;
	}
	switch ( voteIndex ) {
		case VOTE_RESTART:
			ServerStartVote( clientNum, voteIndex, "" );
#if _HH_LOCALIZE_VOTESTRINGS
			strPtr[0] = "#str_04271";
			ClientStartVote(clientNum, VOTESTR_JUSTONE, 1, strPtr);
#else
			ClientStartVote( clientNum, common->GetLanguageDict()->GetString( "#str_04271" ) );
#endif
			break;
		case VOTE_NEXTMAP:
			ServerStartVote( clientNum, voteIndex, "" );
#if _HH_LOCALIZE_VOTESTRINGS
			strPtr[0] = "#str_04272";
			ClientStartVote(clientNum, VOTESTR_JUSTONE, 1, strPtr);
#else
			ClientStartVote( clientNum, common->GetLanguageDict()->GetString( "#str_04272" ) );
#endif
			break;
		case VOTE_RANDOMMAP:
			ServerStartVote( clientNum, voteIndex, "" );
#if _HH_LOCALIZE_VOTESTRINGS
			strPtr[0] = "#str_122720";
			ClientStartVote( clientNum, VOTESTR_JUSTONE, 1, strPtr );
#else
			ClientStartVote( clientNum, common->GetLanguageDict()->GetString( "#str_122720" ) );
#endif
			break;
		case VOTE_TIMELIMIT: {
			if ( !ParseVoteIntegerRange( value, (int)si_timeLimit.GetMinValue(), (int)si_timeLimit.GetMaxValue(), vote_timeLimit ) ) {
				//HUMANHEAD PCF rww 05/17/06
				strPtr[0] = "#str_04269";
				gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr);
				//HUMANHEAD END
				common->DPrintf( "client %d: invalid or out-of-range timelimit value for vote: %s\n", clientNum, value );
				return;
			}
			if ( vote_timeLimit == gameLocal.serverInfo.GetInt( "si_timeLimit" ) ) {
				//HUMANHEAD PCF rww 05/17/06
				strPtr[0] = "#str_04270";
				gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr);
				//HUMANHEAD END
				common->DPrintf( "client %d: already at the voted Time Limit\n", clientNum );
				return;
			}
			ServerStartVote( clientNum, voteIndex, va( "%d", vote_timeLimit ) );
#if _HH_LOCALIZE_VOTESTRINGS
			strPtr[0] = "#str_04268";
			idStr::snPrintf( strIntHolder, sizeof( strIntHolder ), "%i", vote_timeLimit );
			strPtr[1] = strIntHolder;
			ClientStartVote(clientNum, VOTESTR_TIMELIMIT, 2, strPtr);
#else
			ClientStartVote( clientNum, va( common->GetLanguageDict()->GetString( "#str_04268" ), vote_timeLimit ) );
#endif
			break;
		}
		case VOTE_FRAGLIMIT: {
			if ( !ParseVoteIntegerRange( value, (int)si_fragLimit.GetMinValue(), (int)si_fragLimit.GetMaxValue(), vote_fragLimit ) ) {
				//HUMANHEAD PCF rww 05/17/06
				strPtr[0] = "#str_04266";
				gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr);
				//HUMANHEAD END
				common->DPrintf( "client %d: invalid or out-of-range fraglimit value for vote: %s\n", clientNum, value );
				return;
			}
			if ( vote_fragLimit == gameLocal.serverInfo.GetInt( "si_fragLimit" ) ) {
				//HUMANHEAD PCF rww 05/17/06
				strPtr[0] = "#str_04267";
				gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr);
				//HUMANHEAD END
				common->DPrintf( "client %d: already at the voted Frag Limit\n", clientNum );
				return;
			}
			ServerStartVote( clientNum, voteIndex, va( "%d", vote_fragLimit ) );
			// HUMANHEAD pdm: removed lastman clause
#if _HH_LOCALIZE_VOTESTRINGS
			strPtr[0] = "#str_04303";
			strPtr[1] = "#str_04265";
			idStr::snPrintf( strIntHolder, sizeof( strIntHolder ), "%i", vote_fragLimit );
			strPtr[2] = strIntHolder;
			ClientStartVote(clientNum, VOTESTR_FRAGLIMIT, 3, strPtr);
#else
			ClientStartVote( clientNum, va( common->GetLanguageDict()->GetString( "#str_04303" ), common->GetLanguageDict()->GetString( "#str_04265" ), vote_fragLimit ) );
#endif
			break;
		}
		case VOTE_GAMETYPE: {
			if ( !ParseVoteIntegerRange( value, 0, 3, vote_gameTypeIndex ) ) {
				common->DPrintf( "client %d: invalid game type index for vote: %s\n", clientNum, value );
				return;
			}
			switch ( vote_gameTypeIndex ) {
				case 0:
					idStr::Copynz( value, "Deathmatch", sizeof( value ) );
					break;
				case 1:
				case 2:
				case 3:
					idStr::Copynz( value, "Team DM", sizeof( value ) ); //HUMANHEAD rww
					break;
			}
			if ( !idStr::Icmp( value, gameLocal.serverInfo.GetString( "si_gameType" ) ) ) {
				//HUMANHEAD PCF rww 05/17/06
				strPtr[0] = "#str_04259";
				gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr);
				//HUMANHEAD END
				common->DPrintf( "client %d: already at the voted Game Type\n", clientNum );
				return;
			}
			ServerStartVote( clientNum, voteIndex, value );
#if _HH_LOCALIZE_VOTESTRINGS
			strPtr[0] = "#str_04258";
			strPtr[1] = value;
			ClientStartVote(clientNum, VOTESTR_VALUE, 2, strPtr);
#else
			ClientStartVote( clientNum, va( common->GetLanguageDict()->GetString( "#str_04258" ), value ) );
#endif
			break;
		}
		case VOTE_KICK: {
			if ( !ParseVotePlayerSlot( value, vote_clientNum ) ) {
				common->DPrintf( "client %d: invalid kick vote target: %s\n", clientNum, value );
				return;
			}
			if ( IsBotVotePlayerSlot( vote_clientNum ) ) {
				strPtr[0] = "#str_42749";
				gameLocal.ServerSendSpecialMessage( idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr );
				common->DPrintf( "client %d: called kick for bot slot %d\n", clientNum, vote_clientNum );
				return;
			}
			if ( vote_clientNum == gameLocal.localClientNum ) {
				//HUMANHEAD PCF rww 05/17/06
				strPtr[0] = "#str_04257";
				gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_JUSTONE, clientNum, "#str_02047", 1, strPtr);
				//HUMANHEAD END
				common->DPrintf( "client %d: called kick for the server host\n", clientNum );
				return;
			}
			if ( !IsCurrentVotePlayerTarget( vote_clientNum, kickSpawnId ) ) {
				common->DPrintf( "client %d: stale kick target identity for slot %d\n", clientNum, vote_clientNum );
				return;
			}
			ServerStartVote( clientNum, voteIndex, va( "%d", vote_clientNum ) );
#if _HH_LOCALIZE_VOTESTRINGS
			strPtr[0] = "#str_04302";
			idStr::snPrintf( strIntHolder, sizeof( strIntHolder ), "%i", vote_clientNum );
			strPtr[1] = strIntHolder;
			strPtr[2] = gameLocal.userInfo[ vote_clientNum ].GetString( "ui_name" );
			ClientStartVote(clientNum, VOTESTR_CLNUMNAME, 3, strPtr);
#else
			ClientStartVote( clientNum, va( common->GetLanguageDict()->GetString( "#str_04302" ), vote_clientNum, gameLocal.userInfo[ vote_clientNum ].GetString( "ui_name" ) ) );
#endif
			break;
		}
		case VOTE_MAP: {
			idStr normalizedRequested;
			idStr normalizedCurrent;
			NormalizeVoteMapPath( value, normalizedRequested );
			NormalizeVoteMapPath( gameLocal.serverInfo.GetString( "si_map" ), normalizedCurrent );
			if ( normalizedRequested.Length() == 0 ) {
				strPtr[0] = "#str_04296";
				strPtr[1] = value;
				gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_ALREADYRUNNINGMAP, clientNum, "#str_02047", 2, strPtr);
				common->Printf( "client %d: empty map vote target\n", clientNum );
				return;
			}
			if ( normalizedCurrent.Icmp( normalizedRequested ) == 0 ) {
				//HUMANHEAD PCF rww 05/17/06
				strPtr[0] = "#str_04295";
				strPtr[1] = value;
				gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_ALREADYRUNNINGMAP, clientNum, "#str_02047", 2, strPtr);
				//HUMANHEAD END
				common->DPrintf( "client %d: already running the voted map: %s\n", clientNum, value );
				return;
			}
			//HUMANHEAD PCF rww 05/09/06 - avoid caching map dictionary media when we run through the map defs
			assert(cvarSystem);
			bool oldPrecache = cvarSystem->GetCVarBool("com_precache");
			cvarSystem->SetCVarBool("com_precache", false);
			//HUMANHEAD END
			int				num = fileSystem->GetNumMaps();
			int				i;
			const idDict	*dict = NULL;
			bool			haveMap = false;
			idStr			canonicalPath;
			idStr			displayName;
			for ( i = 0; i < num; i++ ) {
				dict = fileSystem->GetMapDecl( i );
				if ( !IsMultiplayerMapDecl( dict ) ) {
					continue;
				}
				idStr normalizedDeclPath;
				NormalizeVoteMapPath( dict->GetString( "path" ), normalizedDeclPath );
				if ( normalizedDeclPath.Icmp( normalizedRequested ) == 0 ) {
					haveMap = true;
					canonicalPath = dict->GetString( "path" );
					displayName = dict->GetString( "name" );
					if ( displayName.Length() == 0 ) {
						displayName = canonicalPath;
					}
					break;
				}
			}
			//HUMANHEAD PCF rww 05/09/06 - avoid caching map dictionary media when we run through the map defs
			cvarSystem->SetCVarBool("com_precache", oldPrecache);
			//HUMANHEAD END

			if ( !haveMap ) {
				//HUMANHEAD PCF rww 05/17/06
				strPtr[0] = "#str_04296";
				strPtr[1] = value;
				gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_ALREADYRUNNINGMAP, clientNum, "#str_02047", 2, strPtr);
				//HUMANHEAD END
				common->Printf( "client %d: multiplayer map not found: %s\n", clientNum, value );
				return;
			}
			ServerStartVote( clientNum, voteIndex, canonicalPath.c_str() );
#if _HH_LOCALIZE_VOTESTRINGS
			strPtr[0] = "#str_04256";
			strPtr[1] = displayName.c_str();
			ClientStartVote(clientNum, VOTESTR_NAMEVAL, 2, strPtr);
#else
			ClientStartVote( clientNum, va( common->GetLanguageDict()->GetString( "#str_04256" ), common->GetLanguageDict()->GetString( displayName.c_str() ) ) );
#endif
			break;
		}
		case VOTE_SPECTATORS:
			if ( gameLocal.serverInfo.GetBool( "si_spectators" ) ) {
				ServerStartVote( clientNum, voteIndex, "" );
#if _HH_LOCALIZE_VOTESTRINGS
				strPtr[0] = "#str_04255";
				ClientStartVote(clientNum, VOTESTR_JUSTONE, 1, strPtr);
#else
				ClientStartVote( clientNum, common->GetLanguageDict()->GetString( "#str_04255" ) );
#endif
			} else {
				ServerStartVote( clientNum, voteIndex, "" );
#if _HH_LOCALIZE_VOTESTRINGS
				strPtr[0] = "#str_04254";
				ClientStartVote(clientNum, VOTESTR_JUSTONE, 1, strPtr);
#else
				ClientStartVote( clientNum, common->GetLanguageDict()->GetString( "#str_04254" ) );
#endif
			}
			break;
		default:
			gameLocal.ServerSendChatMessage( clientNum, "server", va( common->GetLanguageDict()->GetString( "#str_04297" ), (int)voteIndex ) );
			common->DPrintf( "client %d: unknown vote index %d\n", clientNum, voteIndex );
	}
}

/*
================
idMultiplayerGame::DisconnectClient
================
*/
void idMultiplayerGame::DisconnectClient( int clientNum ) {
	if ( clientNum >= 0 && clientNum < MAX_CLIENTS ) {
		playerState[ clientNum ].vote = PLAYER_VOTE_NONE;
		playerState[ clientNum ].ingame = false;
		ResetVoteCooldownSlot( clientNum );
	}
	if ( !gameLocal.isClient && vote != VOTE_NONE && !VoteKickTargetCurrent() ) {
		AbortActiveVote();
	}
	gameLocal.mpMapHost.ServerClientDisconnected( clientNum );
	ResetVoiceState( clientNum );

	if (gameLocal.gameType == GAME_TDM) { //HUMANHEAD rww
		CheckScoreChange(clientNum, playerState[clientNum].teamFragCount, 0, true);
	}
	else {
		CheckScoreChange(clientNum, playerState[clientNum].fragCount, 0, true);
	} //HUMANHEAD END
	if ( lastWinner == clientNum ) {
		lastWinner = -1;
	}
	UpdatePlayerRanks();
	CheckAbortGame();
}

/*
================
idMultiplayerGame::CheckAbortGame
================
*/
void idMultiplayerGame::CheckAbortGame( void ) {
	int i;
	if ( gameLocal.gameType == GAME_TOURNEY && gameState == WARMUP ) {
		// if a tourney player joined spectators, let someone else have his spot
		for ( i = 0; i < 2; i++ ) {
			const int tp = currentTourneyPlayer[ i ];
			if ( tp < 0 || tp >= MAX_CLIENTS || !gameLocal.entities[ tp ] || !gameLocal.entities[ tp ]->IsType( idPlayer::Type )
					|| static_cast< idPlayer * >( gameLocal.entities[ tp ] )->spectating ) {
				currentTourneyPlayer[ i ] = -1;
			}
		}
	}
	// only checks for aborts -> game review below
	if ( gameState != COUNTDOWN && gameState != GAMEON && gameState != SUDDENDEATH ) {
		return;
	}
	switch ( gameLocal.gameType ) {
		case GAME_TOURNEY:
			for ( i = 0; i < 2; i++ ) {
				const int tp = currentTourneyPlayer[ i ];
				if ( tp < 0 || tp >= MAX_CLIENTS || !gameLocal.entities[ tp ] || !gameLocal.entities[ tp ]->IsType( idPlayer::Type )
						|| static_cast< idPlayer * >( gameLocal.entities[ tp ] )->spectating ) {
					NewState( GAMEREVIEW );
					return;
				}
			}
			break;
		default:
			if ( !EnoughClientsToPlay() ) {
				NewState( GAMEREVIEW );
			}
			break;
	}
}

/*
================
idMultiplayerGame::WantKilled
================
*/
void idMultiplayerGame::WantKilled( int clientNum ) {
	if ( clientNum < 0 || clientNum >= MAX_CLIENTS ) {
		return;
	}
	idEntity *ent = gameLocal.entities[ clientNum ];
	if ( ent && ent->IsType( idPlayer::Type ) ) {
		static_cast<idPlayer *>( ent )->Kill( false, false );
	}
}

/*
================
idMultiplayerGame::MapRestart
================
*/
void idMultiplayerGame::MapRestart( void ) {
	int clientNum;

	assert( !gameLocal.isClient );
	AbortActiveVote();
	if ( gameState != WARMUP ) {
		NewState( WARMUP );
		nextState = INACTIVE;
		nextStateSwitch = 0;
	}
	if ( g_balanceTDM.GetBool() && lastGameType != GAME_TDM && gameLocal.gameType == GAME_TDM ) {
		for ( clientNum = 0; clientNum < gameLocal.numClients; clientNum++ ) {
			if ( gameLocal.entities[ clientNum ] && gameLocal.entities[ clientNum ]->IsType( idPlayer::Type ) ) {
				if ( static_cast< idPlayer* >( gameLocal.entities[ clientNum ] )->BalanceTDM() ) {
					// core is in charge of syncing down userinfo changes
					// it will also call back game through SetUserInfo with the current info for update
					cmdSystem->BufferCommandText( CMD_EXEC_NOW, va( "updateUI %d\n", clientNum ) );
				}
			}
		}
	}
	lastGameType = gameLocal.gameType;
}

/*
================
idMultiplayerGame::SwitchToTeam
================
*/
void idMultiplayerGame::SwitchToTeam( int clientNum, int oldteam, int newteam ) {
	idEntity *ent;
	int i;

	assert( gameLocal.gameType == GAME_TDM );
	assert( oldteam != newteam );
	assert( !gameLocal.isClient );

	if ( !gameLocal.isClient && newteam >= 0 && IsInGame( clientNum ) ) {
		PrintMessageEvent( -1, MSG_JOINTEAM, clientNum, newteam );
	}
	// assign the right teamFragCount
	for( i = 0; i < gameLocal.numClients; i++ ) {
		if ( i == clientNum ) {
			continue;
		}
		ent = gameLocal.entities[ i ]; 
		if ( ent && ent->IsType( idPlayer::Type ) && static_cast< idPlayer * >(ent)->team == newteam ) {
			playerState[ clientNum ].teamFragCount = playerState[ i ].teamFragCount;
			break;
		}	
	}
	if ( i == gameLocal.numClients ) {
		// alone on this team
		playerState[ clientNum ].teamFragCount = 0;
	}
	if ( gameState == GAMEON && oldteam != -1 ) {
		// when changing teams during game, kill and respawn
		idPlayer *p = static_cast<idPlayer *>( gameLocal.entities[ clientNum ] );
		if ( p->IsInTeleport() ) {
			p->ServerSendEvent( idPlayer::EVENT_ABORT_TELEPORTER, NULL, false, -1 );
			p->SetPrivateCameraView( NULL );
		}
		p->Kill( true, true );
		CheckAbortGame();
	}
}

/*
================
idMultiplayerGame::ProcessChatMessage
================
*/
void idMultiplayerGame::ProcessChatMessage( int clientNum, bool team, const char *name, const char *text, const char *sound ) {
	idBitMsg	outMsg;
	byte		msgBuf[ 256 ];
	const char *prefix = NULL;
	int			send_to; // 0 - all, 1 - specs, 2 - team
	int			i;
	idEntity 	*ent;
	idPlayer	*p;
	idStr		prefixed_name;
#if HUMANHEAD	// HUMANHEAD pdm
	idStr		prefixColor = S_COLOR_DEFAULT;
#endif
	assert( !gameLocal.isClient );

	char cleanName[ 128 ];
	char cleanText[ 128 ];
	SanitizeText( name, cleanName, sizeof( cleanName ), 64 );
	SanitizeText( text, cleanText, sizeof( cleanText ), 120 );
	if ( cleanText[ 0 ] == '\0' ) {
		return;
	}
	name = cleanName[ 0 ] ? cleanName : "Player";
	text = cleanText;

	if ( clientNum >= MAX_CLIENTS ) {
		return;
	}
	if ( clientNum >= 0 ) {
		if ( !hhArtificialPlayer::ReplyDispatchSuppressed() && serverChatThrottle[ clientNum ] > gameLocal.time ) {
			return;
		}
		serverChatThrottle[ clientNum ] = gameLocal.time + 400;
		p = static_cast< idPlayer * >( gameLocal.entities[ clientNum ] );
		if ( !( p && p->IsType( idPlayer::Type ) ) ) {
			return;
		}

		if ( p->spectating ) {
			// HUMANHEAD PCF pdm 05/29/06: Made use of localized strings
			prefix = common->GetLanguageDict()->GetString( "#str_04246" );	// "Spectating"
#if HUMANHEAD	// HUMANHEAD pdm
			prefixColor = S_COLOR_GREEN;
#endif
			if ( team || ( !g_spectatorChat.GetBool() && ( gameState == GAMEON || gameState == SUDDENDEATH ) ) ) {
				// to specs
				send_to = 1;
			} else {
				// to all
				send_to = 0;
			}
		} else if ( team ) {
			// HUMANHEAD PCF pdm 05/29/06: Made use of localized strings
			prefix = common->GetLanguageDict()->GetString( "#str_01991" );	//"team";
#if HUMANHEAD	// HUMANHEAD pdm
			prefixColor = (p->team==0) ? S_COLOR_RED : S_COLOR_BLUE;
#endif
			// to team
			send_to = 2;
		} else {
			// to all
			send_to = 0;
		}
	} else {
		p = NULL;
		send_to = 0;
	}
	// put the message together
	outMsg.Init( msgBuf, sizeof( msgBuf ) );
	outMsg.WriteByte( GAME_RELIABLE_MESSAGE_CHAT );
	if ( prefix ) {
#if HUMANHEAD	// HUMANHEAD pdm
		prefixed_name = va( "%s(%s) %s", prefixColor.c_str(), prefix, name );
#else
		prefixed_name = va( "(%s) %s", prefix, name );
#endif
	} else {
		prefixed_name = name;
	}
	outMsg.WriteString( prefixed_name );
	outMsg.WriteString( text, -1, false );
	if ( !send_to ) {
		AddChatLine( "%s^0: %s\n", prefixed_name.c_str(), text );
		networkSystem->ServerSendReliableMessage( -1, outMsg );
		if ( sound ) {
			PlayGlobalSound( -1, SND_COUNT, sound );
		}
	} else {
		for ( i = 0; i < gameLocal.numClients; i++ ) {
			ent = gameLocal.entities[ i ]; 
			if ( !ent || !ent->IsType( idPlayer::Type ) ) {
				continue;
			}
			if ( send_to == 1 && static_cast< idPlayer * >( ent )->spectating ) {
				if ( sound ) {
					PlayGlobalSound( i, SND_COUNT, sound );
				}
				if ( i == gameLocal.localClientNum ) {
					AddChatLine( "%s^0: %s\n", prefixed_name.c_str(), text );
				} else {
					networkSystem->ServerSendReliableMessage( i, outMsg );
				}
			} else if ( send_to == 2 && static_cast< idPlayer * >( ent )->team == p->team ) {
				if ( sound ) {
					PlayGlobalSound( i, SND_COUNT, sound );
				}
				if ( i == gameLocal.localClientNum ) {
					AddChatLine( "%s^0: %s\n", prefixed_name.c_str(), text );
				} else {
					networkSystem->ServerSendReliableMessage( i, outMsg );
				}
			}
		}
	}

	// Offer an accepted visible message to at most one eligible bot.  A reply
	// marks its own delivery through ReplyDispatchSuppressed(), which is the
	// recursion brake; ordinary event banter may still prompt a natural answer.
	if ( clientNum >= 0 && send_to != 1 &&
		!hhArtificialPlayer::ReplyDispatchSuppressed() && p ) {
		idStr normalizedText;
		botCharacterManager.NormalizeReplyText( text, normalizedText );
		if ( !normalizedText.IsEmpty() ) {
			idList<hhArtificialPlayer *> addressedCandidates;
			idList<hhArtificialPlayer *> generalCandidates;
			int longestAddressedName = 0;
			bool foundAddressedName = false;
			const bool sourceIsBot = p->IsType( hhArtificialPlayer::Type );
			for ( i = 0; i < gameLocal.numClients; ++i ) {
				idEntity *candidateEntity = gameLocal.entities[i];
				if ( !candidateEntity || i == clientNum ||
					!candidateEntity->IsType( hhArtificialPlayer::Type ) ) {
					continue;
				}
				hhArtificialPlayer *candidate =
					static_cast<hhArtificialPlayer *>( candidateEntity );
				if ( candidate->IsHidden() || ( team && candidate->team != p->team ) ||
					!candidate->GetBotCharacter() ) {
					continue;
				}
				const bool addressed = rvBotCharacterManager::ReplyNameMatches(
					candidate->GetBotCharacterName(), normalizedText );
				if ( addressed ) {
					idStr normalizedName;
					botCharacterManager.NormalizeReplyText(
						candidate->GetBotCharacterName(), normalizedName );
					if ( normalizedName.Length() > longestAddressedName ) {
						// "Elite Hunter" owns a message that also contains "Hunter".
						addressedCandidates.Clear();
						longestAddressedName = normalizedName.Length();
					}
					if ( normalizedName.Length() < longestAddressedName ) {
						continue;
					}
					foundAddressedName = true;
					if ( botCharacterManager.HasReply( candidate->GetBotCharacter(),
						normalizedText, sourceIsBot, true ) ) {
						addressedCandidates.Append( candidate );
					}
				} else if ( botCharacterManager.HasReply( candidate->GetBotCharacter(),
					normalizedText, sourceIsBot, false ) ) {
						generalCandidates.Append( candidate );
				}
			}

			idList<hhArtificialPlayer *> *candidates = foundAddressedName ?
				&addressedCandidates : &generalCandidates;
			if ( candidates->Num() ) {
				hhArtificialPlayer *responder =
					( *candidates )[gameLocal.random.RandomInt( candidates->Num() )];
				responder->TryQueueBotReply( normalizedText, sourceIsBot,
					foundAddressedName, p, team );
			}
		}
	}
}

/*
================
idMultiplayerGame::Precache
================
*/
void idMultiplayerGame::Precache( void ) {
	int			i;

	if ( !gameLocal.isMultiplayer ) {
		return;
	}
#if HUMANHEAD	// HUMANHEAD pdm: removed hardcoded name, cached MP specific version
	gameLocal.FindEntityDefDict( GAME_PLAYERDEFNAME_MP, false );
#else
	gameLocal.FindEntityDefDict( "player_doommarine", false );;
#endif
	// Named bots instantiate this multiplayer player class directly rather than
	// through a map reference, so warm it before the first addbot command.
	gameLocal.FindEntityDef( "player_artificial_mp", false );

	// These are created or resolved directly by multiplayer runtime code rather
	// than through conventional model/snd/gui entityDef keys.
	declManager->FindMaterial( "textures/decals/painview", false );
	// _scratch is an intrinsic render target rather than a declared material;
	// allow FindMaterial to create its implicit material during level load.
	declManager->FindMaterial( "_scratch", true );
	declManager->FindMaterial( "textures/decals/hurtview", false );
	declManager->FindMaterial( LAGO_MATERIAL, false );
	declManager->FindMaterial( "textures/interface/directionalDamageLeft", false );
	declManager->FindMaterial( "textures/interface/directionalDamageFront", false );
	gameLocal.FindEntityDef( "ammo_types", false );
	gameLocal.FindEntityDef( "func_fx", false );
	
	// skins
/* HUMANHEAD pdm: removed
	idStr str = cvarSystem->GetCVarString( "mod_validSkins" );
	idStr skin;
	while ( str.Length() ) {
		int n = str.Find( ";" );
		if ( n >= 0 ) {
			skin = str.Left( n );
			str = str.Right( str.Length() - n - 1 );
		} else {
			skin = str;
			str = "";
		}
		declManager->FindSkin( skin, false );
	}

	for ( i = 0; ui_skinArgs[ i ]; i++ ) {
		declManager->FindSkin( ui_skinArgs[ i ], false );
	}
*/
	// MP game sounds
	for ( i = 0; i < SND_COUNT; i++ ) {
		//HUMANHEAD rww - let's actually cache these sounds instead of just accessing the file.
		//idFile *f = fileSystem->OpenFileRead( GlobalSoundStrings[ i ] );
		//fileSystem->CloseFile( f );
		declManager->FindSound(GlobalSoundStrings[ i ]);
		//HUMANHEAD END
	}
	// MP guis. just make sure we hit all of them
	i = 0;
	while ( MPGuis[ i ] ) {
		// openPR06: reuse the copy Reset() already loaded. A plain FindGui skips an
		// interactive copy and loads another, and menu GUIs are never freed, so
		// every map load leaked one copy of each (issue #62, gui_precache_lifetime).
		uiManager->FindGui( MPGuis[ i ], true, false, true );
		i++;
	}
	// openPR06: the obituary feed's icons, so the first kill of a match draws without a load
	for ( i = 0; obituaryGlyphs[ i ]; i++ ) {
		declManager->FindMaterial( ObituaryMaterial( obituaryGlyphs[ i ] ) );
	}
}

/*
================
idMultiplayerGame::ToggleSpectate
================
*/
void idMultiplayerGame::ToggleSpectate( void ) {
	bool spectating;
	assert( gameLocal.isClient || gameLocal.localClientNum == 0 );

	spectating = ( idStr::Icmp( cvarSystem->GetCVarString( "ui_spectate" ), "Spectate" ) == 0 );
	if ( spectating ) {
		// always allow toggling to play
		cvarSystem->SetCVarString( "ui_spectate", "Play" );
	} else {
		// only allow toggling to spectate if spectators are enabled.
		if ( gameLocal.serverInfo.GetBool( "si_spectators" ) ) {
			cvarSystem->SetCVarString( "ui_spectate", "Spectate" );
		} else {
			gameLocal.mpGame.AddChatLine( common->GetLanguageDict()->GetString( "#str_06747" ) );
		}
	}
}

/*
================
idMultiplayerGame::ToggleReady
================
*/
void idMultiplayerGame::ToggleReady( void ) {
	bool ready;
	assert( gameLocal.isClient || gameLocal.localClientNum == 0 );

	ready = ( idStr::Icmp( cvarSystem->GetCVarString( "ui_ready" ), "Ready" ) == 0 );
	if ( ready ) {
		cvarSystem->SetCVarString( "ui_ready", "Not Ready" );
	} else {
		cvarSystem->SetCVarString( "ui_ready", "Ready" );
	}
}

/*
================
idMultiplayerGame::ToggleTeam
================
*/
void idMultiplayerGame::ToggleTeam( void ) {
	bool team;
	assert( gameLocal.isClient || gameLocal.localClientNum == 0 );
	
	team = ( idStr::Icmp( cvarSystem->GetCVarString( "ui_team" ), "Red" ) == 0 );
	if ( team ) {
		cvarSystem->SetCVarString( "ui_team", "Blue" );
	} else {
		cvarSystem->SetCVarString( "ui_team", "Red" );
	}
}

/*
================
idMultiplayerGame::ToggleUserInfo
================
*/
void idMultiplayerGame::ThrottleUserInfo( void ) {
	int i;

	assert( gameLocal.localClientNum >= 0 );

	i = 0;
	while ( ThrottleVars[ i ] ) {
		if ( idStr::Icmp( gameLocal.userInfo[ gameLocal.localClientNum ].GetString( ThrottleVars[ i ] ),
			cvarSystem->GetCVarString( ThrottleVars[ i ] ) ) ) {
			if ( gameLocal.realClientTime < switchThrottle[ i ] ) {
				AddChatLine( common->GetLanguageDict()->GetString( "#str_04299" ), common->GetLanguageDict()->GetString( ThrottleVarsInEnglish[ i ] ), ( switchThrottle[ i ] - gameLocal.time ) / 1000 + 1 );
				cvarSystem->SetCVarString( ThrottleVars[ i ], gameLocal.userInfo[ gameLocal.localClientNum ].GetString( ThrottleVars[ i ] ) );
			} else {
				switchThrottle[ i ] = gameLocal.time + ThrottleDelay[ i ] * 1000;
			}
		}
		i++;
	}
}

/*
================
idMultiplayerGame::CanPlay
================
*/
bool idMultiplayerGame::CanPlay( idPlayer *p ) {
	return !p->wantSpectate && playerState[ p->entityNumber ].ingame;
}

/*
================
idMultiplayerGame::EnterGame
================
*/
void idMultiplayerGame::EnterGame( int clientNum ) {
	assert( !gameLocal.isClient );

	if ( !playerState[ clientNum ].ingame ) {
		playerState[ clientNum ].ingame = true;
		if ( gameLocal.isMultiplayer ) {
			// can't use PrintMessageEvent as clients don't know the nickname yet
			//HUMANHEAD PCF rww 05/10/06 - "fix" for server-localized join messages (this is dumb).
			//gameLocal.ServerSendChatMessage( -1, common->GetLanguageDict()->GetString( "#str_02047" ), va( common->GetLanguageDict()->GetString( "#str_07177" ), gameLocal.userInfo[ clientNum ].GetString( "ui_name" ) ) );
			const char *strs[2];
			strs[0] = "#str_07177";
			strs[1] = gameLocal.userInfo[ clientNum ].GetString( "ui_name" );
			gameLocal.ServerSendSpecialMessage(idGameLocal::SPECIALMSG_JOINED, -1, "#str_02047", 2, strs);
			//HUMANHEAD END
		}

		//HUMANHEAD rww
		playerState[clientNum].wins = persistentPlayerDict.GetInt(va("%s_wins", gameLocal.userInfo[clientNum].GetString( "ui_name" )));
		//HUMANHEAD END
	}
}

/*
================
idMultiplayerGame::WantRespawn
================
*/
bool idMultiplayerGame::WantRespawn( idPlayer *p ) {
	return p->forceRespawn && !p->wantSpectate && playerState[ p->entityNumber ].ingame;
}

/*
================
idMultiplayerGame::VoiceChat
================
*/
void idMultiplayerGame::VoiceChat_f( const idCmdArgs &args ) {
	gameLocal.mpGame.VoiceChat( args, false );
}

/*
================
idMultiplayerGame::VoiceChatTeam
================
*/
void idMultiplayerGame::VoiceChatTeam_f( const idCmdArgs &args ) {
	gameLocal.mpGame.VoiceChat( args, true );
}

/*
================
idMultiplayerGame::VoiceChat
================
*/
void idMultiplayerGame::VoiceChat( const idCmdArgs &args, bool team ) {
	idBitMsg			outMsg;
	byte				msgBuf[128];
	const char			*voc;
	const idDict		*spawnArgs;
	const idKeyValue	*keyval;
	int					index;

	if ( !gameLocal.isMultiplayer ) {
		common->Printf( "clientVoiceChat: only valid in multiplayer\n" );
		return;
	}
	if ( args.Argc() != 2 ) {
		common->Printf( "clientVoiceChat: bad args\n" );
		return;
	}
	// throttle
	if ( gameLocal.realClientTime < voiceChatThrottle ) {
		return;
	}

	voc = args.Argv( 1 );
#if HUMANHEAD	// HUMANHEAD pdm: removed hardcoded name
	spawnArgs = gameLocal.FindEntityDefDict( GAME_PLAYERDEFNAME_MP, false );
#else
	spawnArgs = gameLocal.FindEntityDefDict( "player_doommarine", false );
#endif
	if ( !spawnArgs ) {
		return;
	}
	keyval = spawnArgs->MatchPrefix( "snd_voc_", NULL );
	index = 0;
	while ( keyval ) {
		if ( !keyval->GetValue().Icmp( voc ) ) {
			break;
		}
		keyval = spawnArgs->MatchPrefix( "snd_voc_", keyval );
		index++;
	}
	if ( !keyval ) {
		common->Printf( "Voice command not found: %s\n", voc );
		return;
	}
	voiceChatThrottle = gameLocal.realClientTime + 1000;

	outMsg.Init( msgBuf, sizeof( msgBuf ) );
	outMsg.WriteByte( GAME_RELIABLE_MESSAGE_VCHAT );
	outMsg.WriteLong( index );
	outMsg.WriteBits( team ? 1 : 0, 1 );
	networkSystem->ClientSendReliableMessage( outMsg );
}

/*
================
idMultiplayerGame::ProcessVoiceChat
================
*/
void idMultiplayerGame::ProcessVoiceChat( int clientNum, bool team, int index ) {
	const idDict		*spawnArgs;
	const idKeyValue	*keyval;
	idStr				name;
	idStr				snd_key;
	idStr				text_key;
	idPlayer			*p;

	if ( clientNum < 0 || clientNum >= MAX_CLIENTS || index < 0 ) {
		return;
	}
	if ( serverVoiceThrottle[ clientNum ] > gameLocal.time ) {
		return;
	}
	serverVoiceThrottle[ clientNum ] = gameLocal.time + 1500;

	p = static_cast< idPlayer * >( gameLocal.entities[ clientNum ] );
	if ( !( p && p->IsType( idPlayer::Type ) ) ) {
		return;
	}

	if ( p->spectating ) {
		return;
	}

	// lookup the sound def
#if HUMANHEAD	// HUMANHEAD pdm: removed hardcoded name
	spawnArgs = gameLocal.FindEntityDefDict( GAME_PLAYERDEFNAME_MP, false );
#else
	spawnArgs = gameLocal.FindEntityDefDict( "player_doommarine", false );
#endif
	if ( spawnArgs == NULL ) {
		return;
	}
	keyval = spawnArgs->MatchPrefix( "snd_voc_", NULL );
	while ( index > 0 && keyval ) {
		keyval = spawnArgs->MatchPrefix( "snd_voc_", keyval );
		index--;
	}
	if ( !keyval ) {
		common->DPrintf( "ProcessVoiceChat: unknown chat index %d\n", index );
		return;
	}
	snd_key = keyval->GetKey();
	name = gameLocal.userInfo[ clientNum ].GetString( "ui_name" );
	sprintf( text_key, "txt_%s", snd_key.Right( snd_key.Length() - 4 ).c_str() );
	if ( team || gameState == COUNTDOWN || gameState == GAMEREVIEW ) {
		ProcessChatMessage( clientNum, team, name, spawnArgs->GetString( text_key ), spawnArgs->GetString( snd_key ) );
	} else {
		p->StartSound( snd_key, SND_CHANNEL_ANY, 0, true, NULL );
		ProcessChatMessage( clientNum, team, name, spawnArgs->GetString( text_key ), NULL );
	}
}

/*
================
idMultiplayerGame::ServerWriteInitialReliableMessages
================
*/
void idMultiplayerGame::ServerWriteInitialReliableMessages( int clientNum ) {
	idBitMsg	outMsg;
	byte		msgBuf[ MAX_GAME_MESSAGE_SIZE ];
	int			i;
	idEntity	*ent;

	outMsg.Init( msgBuf, sizeof( msgBuf ) );
	outMsg.BeginWriting();
	outMsg.WriteByte( GAME_RELIABLE_MESSAGE_STARTSTATE );
	// send the game state and start time
	outMsg.WriteByte( gameState );
	outMsg.WriteLong( matchStartedTime );
	outMsg.WriteShort( startFragLimit );
	// send the powerup states and the spectate states
	for( i = 0; i < gameLocal.numClients; i++ ) {
		ent = gameLocal.entities[ i ]; 
		if ( i != clientNum && ent && ent->IsType( idPlayer::Type ) ) {
			outMsg.WriteShort( i );
//			outMsg.WriteShort( static_cast< idPlayer * >( ent )->inventory.powerups );	// HUMANHEAD pdm: not used
			outMsg.WriteBits( static_cast< idPlayer * >( ent )->spectating, 1 );
		}
	}
	outMsg.WriteShort( MAX_CLIENTS );
	networkSystem->ServerSendReliableMessage( clientNum, outMsg );

	// we send SI in connectResponse messages, but it may have been modified already
	outMsg.BeginWriting( );
	outMsg.WriteByte( GAME_RELIABLE_MESSAGE_SERVERINFO );
	outMsg.WriteDeltaDict( gameLocal.serverInfo, NULL );
	networkSystem->ServerSendReliableMessage( clientNum, outMsg );

	// warmup time
	if ( gameState == COUNTDOWN ) {
		outMsg.BeginWriting();
		outMsg.WriteByte( GAME_RELIABLE_MESSAGE_WARMUPTIME );
		outMsg.WriteLong( warmupEndTime );
		networkSystem->ServerSendReliableMessage( clientNum, outMsg );
	}
	gameLocal.mpMapHost.ServerClientInitialSync( clientNum );
}

/*
================
idMultiplayerGame::ClientReadStartState
================
*/
void idMultiplayerGame::ClientReadStartState( const idBitMsg &msg ) {
	int client;

	// read the state in preparation for reading snapshot updates
	const int rawState = msg.ReadByte();
	gameState = ( rawState >= 0 && rawState < STATE_COUNT ) ? (idMultiplayerGame::gameState_t)rawState : INACTIVE;
	matchStartedTime = msg.ReadLong( );
	startFragLimit = msg.ReadShort( );
	while ( !msg.IsReadOverflowed() && ( client = msg.ReadShort() ) != MAX_CLIENTS ) {
		if ( msg.IsReadOverflowed() ) {
			break;
		}
		const bool spectate = ( msg.ReadBits( 1 ) != 0 );
		if ( msg.IsReadOverflowed() ) {
			break;
		}
		if ( client < 0 || client >= MAX_CLIENTS ) {
			common->Warning( "ClientReadStartState: invalid client %d", client );
			break;
		}
		if ( gameLocal.entities[ client ] && gameLocal.entities[ client ]->IsType( idPlayer::Type ) ) {
			static_cast< idPlayer * >( gameLocal.entities[ client ] )->Spectate( spectate );
		}
	}
}

/*
================
idMultiplayerGame::ClientReadWarmupTime
================
*/
void idMultiplayerGame::ClientReadWarmupTime( const idBitMsg &msg ) {
	warmupEndTime = msg.ReadLong();
}

/*
===============================================================================

	openPR06: Server-relayed voice chat (adapted from openQ4 VoiceComms.cpp).

===============================================================================
*/

static const int MAX_VOICE_PACKET_SIZE = oq4voice::PacketBytes;
static oq4voice::Admission voiceAdmission[ MAX_CLIENTS ];
static oq4voice::AdmissionStats voiceStats[ MAX_CLIENTS ];
static unsigned int voiceForwarded[ MAX_CLIENTS ];
static unsigned int voiceRefused[ MAX_CLIENTS ];
static int voiceGeneration[ MAX_CLIENTS ];
static bool voiceSilenced[ MAX_CLIENTS ];
static int voiceHudTransmitSelf = -1;
static int voiceHudTransmitOther = -1;

/*
================
idMultiplayerGame::ResetVoiceState
================
*/
void idMultiplayerGame::ResetVoiceState( int clientNum ) {
	if ( clientNum < 0 ) {
		for ( int i = 0; i < MAX_CLIENTS; ++i ) {
			voiceAdmission[ i ] = oq4voice::Admission();
			voiceStats[ i ] = oq4voice::AdmissionStats();
			voiceForwarded[ i ] = 0;
			voiceRefused[ i ] = 0;
			voiceGeneration[ i ] = -1;
			voiceSilenced[ i ] = false;
		}
		voiceHudTransmitSelf = -1;
		voiceHudTransmitOther = -1;
		if ( soundSystem != NULL ) {
			soundSystem->ResetVoiceChat();
		}
		return;
	}
	if ( clientNum >= MAX_CLIENTS ) {
		return;
	}
	voiceAdmission[ clientNum ] = oq4voice::Admission();
	voiceStats[ clientNum ] = oq4voice::AdmissionStats();
	voiceForwarded[ clientNum ] = 0;
	voiceRefused[ clientNum ] = 0;
	voiceGeneration[ clientNum ] = -1;
	voiceSilenced[ clientNum ] = false;
	if ( soundSystem != NULL ) {
		soundSystem->StopVoiceData( clientNum );
	}
}

/*
================
idMultiplayerGame::ServerVoiceMute_f
================
*/
void idMultiplayerGame::ServerVoiceMute_f( const idCmdArgs &args ) {
	if ( !gameLocal.isServer || args.Argc() != 3 ) {
		common->Printf( "Usage (server): serverVoiceMute <client slot> <0|1>\n" );
		return;
	}
	const char *slotArg = args.Argv( 1 );
	if ( !slotArg[ 0 ] || strlen( slotArg ) > 2 ) {
		return;
	}
	for ( const char *digit = slotArg; *digit; ++digit ) {
		if ( *digit < '0' || *digit > '9' ) {
			return;
		}
	}
	const int client = atoi( slotArg );
	if ( client < 0 || client >= gameLocal.numClients || client >= MAX_CLIENTS
			|| ( idStr::Cmp( args.Argv( 2 ), "0" ) != 0 && idStr::Cmp( args.Argv( 2 ), "1" ) != 0 ) ) {
		return;
	}
	voiceSilenced[ client ] = ( args.Argv( 2 )[ 0 ] == '1' );
	common->Printf( "VOICE_MODERATION client=%d muted=%d\n", client, voiceSilenced[ client ] ? 1 : 0 );
}

/*
================
idMultiplayerGame::ServerVoiceStats_f
================
*/
void idMultiplayerGame::ServerVoiceStats_f( const idCmdArgs & ) {
	if ( !gameLocal.isServer ) {
		common->Printf( "Usage (server): serverVoiceStats\n" );
		return;
	}
	for ( int client = 0; client < gameLocal.numClients && client < MAX_CLIENTS; ++client ) {
		oq4voice::AdmissionStats &stats = voiceStats[ client ];
		if ( !stats.accepted && !stats.rejected ) {
			continue;
		}
		common->Printf(
			"VOICE_SERVER client=%d generation=%d accepted=%u rejected=%u forwarded=%u refused=%u added_ms=%u max_added_ms=%u interval_max_added_ms=%u baseline_shift_ms=%d\n",
			client, voiceGeneration[ client ], stats.accepted, stats.rejected, voiceForwarded[ client ], voiceRefused[ client ],
			stats.lastAdded, stats.maxAdded, stats.intervalMaxAdded, int( stats.BaselineShift( voiceAdmission[ client ] ) ) );
		stats.intervalMaxAdded = 0;
	}
}

/*
================
idMultiplayerGame::ReceiveAndForwardVoiceData
================
*/
void idMultiplayerGame::ReceiveAndForwardVoiceData( int clientNum, const idBitMsg &inMsg ) {
	if ( clientNum < 0 || clientNum >= gameLocal.numClients || clientNum >= MAX_CLIENTS
			|| !gameLocal.serverInfo.GetBool( "si_voiceChat" ) || voiceSilenced[ clientNum ] ) {
		return;
	}
	if ( inMsg.GetRemainingData() != MAX_VOICE_PACKET_SIZE + 1 ) {
		return;
	}
	const int flags = inMsg.ReadByte();
	if ( flags < 0 || flags > 1 ) {
		return;
	}
	idEntity *entity = gameLocal.entities[ clientNum ];
	if ( entity == NULL || !entity->IsType( idPlayer::Type ) || entity->IsType( hhArtificialPlayer::Type ) ) {
		return;
	}
	idPlayer *from = static_cast<idPlayer *>( entity );
	const idDict *fromInfo = gameLocal.GetUserInfo( clientNum );
	if ( fromInfo == NULL || !fromInfo->GetBool( "s_voiceChatSend", "1" )
			|| fromInfo->GetInt( "ui_voiceProtocol", "1" ) != oq4voice::Version ) {
		return;
	}
	const int payloadBytes = inMsg.GetRemainingData();
	if ( payloadBytes <= 0 || payloadBytes > MAX_VOICE_PACKET_SIZE ) {
		return;
	}
	if ( voiceGeneration[ clientNum ] != gameLocal.spawnIds[ clientNum ] ) {
		voiceAdmission[ clientNum ] = oq4voice::Admission();
		voiceStats[ clientNum ] = oq4voice::AdmissionStats();
		voiceForwarded[ clientNum ] = 0;
		voiceRefused[ clientNum ] = 0;
		voiceGeneration[ clientNum ] = gameLocal.spawnIds[ clientNum ];
	}
	const uint32_t now = uint32_t( sys->Milliseconds() );
	const bool admitted = voiceAdmission[ clientNum ].Accept( inMsg.GetReadData(), payloadBytes, now );
	voiceStats[ clientNum ].Record( voiceAdmission[ clientNum ], inMsg.GetReadData(), payloadBytes, now, admitted );
	if ( !admitted ) {
		if ( g_voiceChatDebug.GetInteger() & 2 ) {
			common->Printf( "VOICE_REJECT client=%d bytes=%d\n", clientNum, payloadBytes );
		}
		return;
	}

	byte buffer[ MAX_VOICE_PACKET_SIZE + 5 ];
	idBitMsg outMsg;
	outMsg.Init( buffer, sizeof( buffer ) );
	outMsg.WriteByte( clientNum );
	outMsg.WriteLong( gameLocal.spawnIds[ clientNum ] );
	outMsg.WriteData( inMsg.GetReadData(), payloadBytes );

	const bool echo = ( flags & 1 ) != 0;
	const bool teamGame = ( gameLocal.gameType == GAME_TDM );
	for ( int i = 0; i < gameLocal.numClients && i < MAX_CLIENTS; ++i ) {
		idEntity *toEntity = gameLocal.entities[ i ];
		if ( toEntity == NULL || !toEntity->IsType( idPlayer::Type ) || toEntity->IsType( hhArtificialPlayer::Type ) ) {
			continue;
		}
		idPlayer *to = static_cast<idPlayer *>( toEntity );
		const idDict *toInfo = gameLocal.GetUserInfo( i );
		if ( toInfo == NULL || !toInfo->GetBool( "s_voiceChatReceive", "1" )
				|| toInfo->GetInt( "ui_voiceProtocol", "1" ) != oq4voice::Version ) {
			continue;
		}
		if ( from->spectating != to->spectating ) {
			continue;
		}
		if ( teamGame && from->team != to->team ) {
			continue;
		}
		if ( from == to && !echo ) {
			continue;
		}
		const bool accepted = networkSystem->ServerSendVoice( i, outMsg );
		++( accepted ? voiceForwarded[ clientNum ] : voiceRefused[ clientNum ] );
		if ( g_voiceChatDebug.GetInteger() & 2 ) {
			common->Printf( "VOICE_FORWARD from=%d to=%d accepted=%d bytes=%d\n", clientNum, i, accepted ? 1 : 0, payloadBytes );
		}
	}
}

/*
================
idMultiplayerGame::XmitVoiceData
================
*/
void idMultiplayerGame::XmitVoiceData( void ) {
	if ( soundSystem == NULL ) {
		return;
	}
	idPlayer *player = gameLocal.GetLocalPlayer();
	const bool active = gameLocal.isMultiplayer && player != NULL
		&& gameLocal.serverInfo.GetBool( "si_voiceChat" )
		&& gameLocal.serverInfo.GetInt( "si_voiceProtocol", "1" ) == oq4voice::Version;
	const bool pttHeld = player != NULL && ( ( player->usercmd.buttons & BUTTON_VOICECHAT ) != 0 );
	const bool send = soundSystem->UpdateVoiceChat( active, pttHeld, cvarSystem->GetCVarBool( "s_voiceChatTest" ) );

	if ( mainGui != NULL && player != NULL ) {
		static const char *statusKeys[] = { "#str_231306", "#str_231302", "#str_231303", "#str_231304", "#str_231305" };
		mainGui->SetStateFloat( "s_micLevel", soundSystem->GetVoiceLevel() );
		mainGui->SetStateInt( "voiceCaptureAllowed", cvarSystem->GetCVarBool( "s_voiceChatCapture" ) ? 1 : 0 );
		const int statusIdx = idMath::ClampInt( 0, 4, cvarSystem->GetCVarInteger( "s_voiceChatStatus" ) );
		const char *statusText = common->GetLanguageDict()->FindString( statusKeys[ statusIdx ] );
		mainGui->SetStateString( "voiceStatusText", statusText != NULL ? statusText : "" );
	}
	if ( !active ) {
		return;
	}
	const bool receive = cvarSystem->GetCVarBool( "s_voiceChatReceive" );
	for ( int i = 0; i < gameLocal.numClients && i < MAX_CLIENTS; ++i ) {
		if ( gameLocal.entities[ i ] == NULL || !receive ) {
			soundSystem->StopVoiceData( i );
		}
	}
	if ( send && cvarSystem->GetCVarBool( "s_voiceChatSend" ) ) {
		byte packet[ MAX_VOICE_PACKET_SIZE ];
		byte buffer[ MAX_VOICE_PACKET_SIZE + 1 ];
		for ( int i = 0; i < 3; ++i ) {
			const int count = soundSystem->GetVoiceData( packet, sizeof( packet ) );
			if ( count <= 0 ) {
				break;
			}
			idBitMsg outMsg;
			outMsg.Init( buffer, sizeof( buffer ) );
			outMsg.WriteByte( cvarSystem->GetCVarBool( "s_voiceChatEcho" ) ? 1 : 0 );
			outMsg.WriteData( packet, count );
			const bool sent = networkSystem->ClientSendVoice( outMsg );
			if ( g_voiceChatDebug.GetInteger() & 1 ) {
				common->Printf( "VOICE_SEND bytes=%d sent=%d\n", count, sent ? 1 : 0 );
			}
		}
	}
	if ( player->hud != NULL ) {
		const int transmitSelf = send ? 1 : 0;
		if ( voiceHudTransmitSelf != transmitSelf ) {
			player->hud->HandleNamedEvent( transmitSelf ? "show_transmit_self" : "hide_transmit_self" );
			voiceHudTransmitSelf = transmitSelf;
		}
		const int talker = soundSystem->GetVoiceTalker();
		if ( talker != voiceHudTransmitOther ) {
			if ( talker >= 0 && talker < gameLocal.numClients && talker < MAX_CLIENTS && gameLocal.entities[ talker ] != NULL
					&& gameLocal.entities[ talker ]->IsType( idPlayer::Type ) ) {
				idPlayer *from = static_cast<idPlayer *>( gameLocal.entities[ talker ] );
				const idDict *info = gameLocal.GetUserInfo( talker );
				player->hud->SetStateString( "audio_name", info ? info->GetString( "ui_name" ) : "" );
				player->hud->SetStateInt( "oq4_audio_team", ( gameLocal.gameType == GAME_TDM ) ? from->team : -1 );
				player->hud->HandleNamedEvent( "show_transmit" );
			} else {
				player->hud->HandleNamedEvent( "hide_transmit" );
			}
			voiceHudTransmitOther = talker;
		}
	}
}

/*
================
idMultiplayerGame::ReceiveAndPlayVoiceData
================
*/
void idMultiplayerGame::ReceiveAndPlayVoiceData( const idBitMsg &inMsg ) {
	if ( soundSystem == NULL || !gameLocal.serverInfo.GetBool( "si_voiceChat" )
			|| inMsg.GetRemainingData() != MAX_VOICE_PACKET_SIZE + 5 ) {
		return;
	}
	const int client = inMsg.ReadByte();
	const int generation = inMsg.ReadLong();
	idPlayer *local = gameLocal.GetLocalPlayer();
	if ( local == NULL || client < 0 || client >= gameLocal.numClients || client >= MAX_CLIENTS
			|| gameLocal.entities[ client ] == NULL || gameLocal.spawnIds[ client ] != generation
			|| !cvarSystem->GetCVarBool( "s_voiceChatReceive" ) ) {
		return;
	}
	soundSystem->PlayVoiceData( client, generation, inMsg.GetReadData(), inMsg.GetRemainingData() );
}
