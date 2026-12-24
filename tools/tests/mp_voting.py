#!/usr/bin/env python3
"""Regression contracts and native behavioral harness for MultiPrey voting.

Validates Phase 1 voting hardening across CVars, electorate calculation, bot
exclusion, frozen denominator math, rate/limit controls, spawnId-bound kick
targets, map validation, wire framing, and localization:

  * Bots (`hhArtificialPlayer`) never enter the voting pool, never count toward
    pass/fail denominators, cannot call or cast votes, are excluded from the
    kick menu, and are rejected server-side if targeted (`#str_42749`).
  * The eligible human electorate (`voteEligibleCount`) is frozen at vote start.
    Disconnects cannot shrink the denominator or flip a failing vote to pass,
    and mid-vote joiners do not receive ballots.
  * Pass/fail thresholds use exact integer cross-multiplication against
    `g_votePercent` (1-100, default 51) and fail early as soon as remaining
    connected eligible voters can no longer reach the threshold.
  * Spectator eligibility obeys `si_spectatorVote` using `!wantSpectate` rather
    than `!spectating` so players on the `GAMEREVIEW` scoreboard stay eligible.
  * Kick votes bind target `(clientNum, spawnId)` end-to-end and abort on
    disconnect or slot reuse (including during the 2 s post-pass delay).
  * Production helpers and state-machine methods are spliced directly from
    `src/game/MultiplayerGame.cpp`, compiled with C++, executed across 16 edge
    case scenarios, and verified with single-reversal mutation controls.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
GAME_LIBS_ROOT = Path(os.environ.get("OPENQ4_GAMELIBS_REPO", ROOT)).resolve()

STRINGS_DIR = ROOT / "content" / "basepr" / "pak0" / "strings"
LANGUAGES = ("english", "french", "italian", "spanish")

MP_CPP_REL = "src/game/MultiplayerGame.cpp"
MP_H_REL = "src/game/MultiplayerGame.h"
NET_CPP_REL = "src/game/Game_network.cpp"
CVAR_H_REL = "src/game/gamesys/SysCvar.h"
CVAR_CPP_REL = "src/game/gamesys/SysCvar.cpp"


def read_text(path: Path) -> str:
    if not path.is_file():
        raise AssertionError(f"{path} does not exist")
    return path.read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def require(haystack: str, needle: str, context: str) -> None:
    if needle not in haystack:
        raise AssertionError(f"Missing {needle!r} in {context}")


def forbid(haystack: str, needle: str, context: str) -> None:
    if needle in haystack:
        raise AssertionError(f"Forbidden {needle!r} still present in {context}")


def extract_function(source: str, signature: str, context: str) -> str:
    start = source.find(signature)
    if start < 0:
        raise AssertionError(f"Missing {signature!r} in {context}")
    open_brace = source.find("{", start)
    if open_brace < 0:
        raise AssertionError(f"Missing opening brace for {signature!r} in {context}")
    depth = 0
    in_string = False
    in_char = False
    in_line_comment = False
    in_block_comment = False
    escape = False
    i = open_brace
    while i < len(source):
        ch = source[i]
        nxt = source[i + 1] if i + 1 < len(source) else ""
        if in_line_comment:
            if ch == "\n":
                in_line_comment = False
        elif in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                i += 1
        elif escape:
            escape = False
        elif in_string:
            if ch == "\\":
                escape = True
            elif ch == '"':
                in_string = False
        elif in_char:
            if ch == "\\":
                escape = True
            elif ch == "'":
                in_char = False
        else:
            if ch == "/" and nxt == "/":
                in_line_comment = True
                i += 1
            elif ch == "/" and nxt == "*":
                in_block_comment = True
                i += 1
            elif ch == '"':
                in_string = True
            elif ch == "'":
                in_char = True
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return source[start : i + 1]
        i += 1
    raise AssertionError(f"Unterminated function {signature!r} in {context}")


def validate_cvars() -> None:
    cvar_h = strip_comments(read_text(GAME_LIBS_ROOT / CVAR_H_REL))
    cvar_cpp = strip_comments(read_text(GAME_LIBS_ROOT / CVAR_CPP_REL))

    for name in ("g_votePercent", "g_voteLimit", "si_allowVoting", "si_spectatorVote"):
        require(cvar_h, f"extern idCVar\t{name};", CVAR_H_REL)

    require(cvar_cpp, '"si_allowVoting"', CVAR_CPP_REL)
    require(cvar_cpp, '"si_spectatorVote"', CVAR_CPP_REL)
    require(cvar_cpp, '"g_votePercent"', CVAR_CPP_REL)
    require(cvar_cpp, '"g_voteLimit"', CVAR_CPP_REL)

    for pattern, desc in (
        (r'idCVar\s+si_allowVoting\(\s*"si_allowVoting"\s*,\s*"1"\s*,\s*[^\n]*CVAR_SERVERINFO', "si_allowVoting default 1 + CVAR_SERVERINFO"),
        (r'idCVar\s+si_spectatorVote\(\s*"si_spectatorVote"\s*,\s*"0"\s*,\s*[^\n]*CVAR_SERVERINFO', "si_spectatorVote default 0 + CVAR_SERVERINFO"),
        (r'idCVar\s+g_votePercent\(\s*"g_votePercent"\s*,\s*"51"\s*,\s*[^\n]*CVAR_INTEGER[^\n]*,\s*1\s*,\s*100\s*\)', "g_votePercent default 51 range 1..100"),
        (r'idCVar\s+g_voteLimit\(\s*"g_voteLimit"\s*,\s*"0"\s*,\s*[^\n]*CVAR_INTEGER[^\n]*,\s*0\s*,\s*100\s*\)', "g_voteLimit default 0 range 0..100"),
    ):
        if not re.search(pattern, cvar_cpp):
            raise AssertionError(f"{CVAR_CPP_REL}: missing contract for {desc}")


def validate_header_and_network() -> None:
    mp_h = strip_comments(read_text(GAME_LIBS_ROOT / MP_H_REL))
    for needle in (
        "int\t\t\t\tyesVotes;",
        "int\t\t\t\tnoVotes;",
        "int\t\t\t\tvoteEligibleCount;",
        "int\t\t\t\tvoteKickClientNum;",
        "int\t\t\t\tvoteKickSpawnId;",
        "int\t\t\t\tkickVoteSpawnId[ MAX_CLIENTS ];",
        "int\t\t\t\tkickVoteCount;",
        "int\t\t\t\tnextVoteAllowedTime[ MAX_CLIENTS ];",
        "int\t\t\t\tnextVoteRejectNoticeTime[ MAX_CLIENTS ];",
        "int\t\t\t\tvotesCalledThisMap[ MAX_CLIENTS ];",
        "ClientCallVote( vote_flags_t voteIndex, const char *voteValue, int kickSpawnId = -1 );",
        "ResetVoteState( void );",
        "AbortActiveVote( void );",
        "ExecuteVoteInternal( vote_flags_t execVote, const char *execValue, int execKickClient, int execKickSpawnId );",
        "VoteKickTargetCurrent( void ) const;",
        "VoteRateLimitAccepted( int clientNum );",
        "VoteLimitAccepted( int clientNum );",
        "StampVoteRateLimit( int clientNum );",
        "ResetVoteCooldownSlot( int clientNum );",
        "PopulateKickChoices( void );",
    ):
        require(mp_h, needle, MP_H_REL)

    forbid(mp_h, "float\t\t\tyesVotes;", MP_H_REL)
    forbid(mp_h, "float\t\t\tnoVotes;", MP_H_REL)
    forbid(mp_h, "DisconnectVotingPlayer", MP_H_REL)

    net_cpp = strip_comments(read_text(GAME_LIBS_ROOT / NET_CPP_REL))
    srv_msg = extract_function(
        net_cpp,
        "void idGameLocal::ServerProcessReliableMessage( int clientNum, const idBitMsg &msg )",
        NET_CPP_REL,
    )
    cast_block = extract_function(srv_msg, "case GAME_RELIABLE_MESSAGE_CASTVOTE:", "GAME_RELIABLE_MESSAGE_CASTVOTE")
    require(cast_block, "msg.GetRemainingReadBits() != 8", "GAME_RELIABLE_MESSAGE_CASTVOTE")
    require(cast_block, "msg.IsReadOverflowed()", "GAME_RELIABLE_MESSAGE_CASTVOTE")

    cli_msg = extract_function(
        net_cpp,
        "void idGameLocal::ClientProcessReliableMessage( int clientNum, const idBitMsg &msg )",
        NET_CPP_REL,
    )
    start_block = extract_function(cli_msg, "case GAME_RELIABLE_MESSAGE_STARTVOTE:", "GAME_RELIABLE_MESSAGE_STARTVOTE")
    require(start_block, "numStrings < 0 || numStrings > 16", "GAME_RELIABLE_MESSAGE_STARTVOTE")
    if start_block.count("msg.IsReadOverflowed()") < 2:
        raise AssertionError("GAME_RELIABLE_MESSAGE_STARTVOTE must check overflow on both header and strings")

    upd_block = extract_function(cli_msg, "case GAME_RELIABLE_MESSAGE_UPDATEVOTE:", "GAME_RELIABLE_MESSAGE_UPDATEVOTE")
    require(upd_block, "msg.IsReadOverflowed()", "GAME_RELIABLE_MESSAGE_UPDATEVOTE")
    require(upd_block, "result < idMultiplayerGame::VOTE_UPDATE || result > idMultiplayerGame::VOTE_RESET", "GAME_RELIABLE_MESSAGE_UPDATEVOTE")


def validate_cpp_contracts(mp_cpp_raw: str) -> None:
    mp_cpp = strip_comments(mp_cpp_raw)

    forbid(mp_cpp, "DisconnectVotingPlayer", MP_CPP_REL)

    bot_fn = extract_function(mp_cpp, "static bool IsBotVotePlayerSlot( int clientNum )", MP_CPP_REL)
    require(bot_fn, "hhArtificialPlayer::Type", "IsBotVotePlayerSlot")
    require(bot_fn, "gameLocal.isClient", "IsBotVotePlayerSlot")

    elig_fn = extract_function(mp_cpp, "static bool IsEligibleVotePlayerSlot( int clientNum )", MP_CPP_REL)
    require(elig_fn, "IsBotVotePlayerSlot( clientNum )", "IsEligibleVotePlayerSlot")
    require(elig_fn, '"si_spectatorVote"', "IsEligibleVotePlayerSlot")
    require(elig_fn, "!player->wantSpectate", "IsEligibleVotePlayerSlot")
    forbid(elig_fn, "->spectating", "IsEligibleVotePlayerSlot (must use wantSpectate for GAMEREVIEW)")

    clear_fn = extract_function(mp_cpp, "void idMultiplayerGame::Clear()", MP_CPP_REL)
    for needle in (
        "yesVotes = 0;",
        "noVotes = 0;",
        "voteEligibleCount = 0;",
        "voteKickClientNum = -1;",
        "voteKickSpawnId = -1;",
        "voted = false;",
        "kickVoteCount = 0;",
        "nextVoteAllowedTime",
        "nextVoteRejectNoticeTime",
        "votesCalledThisMap",
    ):
        require(clear_fn, needle, "idMultiplayerGame::Clear")

    connect_fn = extract_function(mp_cpp, "void idMultiplayerGame::ServerClientConnect( int clientNum )", MP_CPP_REL)
    require(connect_fn, "ResetVoteCooldownSlot( clientNum );", "idMultiplayerGame::ServerClientConnect")

    check_fn = extract_function(mp_cpp, "void idMultiplayerGame::CheckVote( void )", MP_CPP_REL)
    require(check_fn, "VoteKickTargetCurrent()", "idMultiplayerGame::CheckVote")
    if check_fn.index("VoteKickTargetCurrent()") > check_fn.index("if ( voteExecTime )"):
        raise AssertionError("CheckVote must verify VoteKickTargetCurrent() before post-pass voteExecTime execution")
    require(check_fn, "ResetVoteState();", "idMultiplayerGame::CheckVote")
    require(check_fn, "ExecuteVoteInternal(", "idMultiplayerGame::CheckVote")
    if check_fn.index("ResetVoteState();") > check_fn.index("ExecuteVoteInternal("):
        raise AssertionError("CheckVote must reset vote state before ExecuteVoteInternal")
    require(check_fn, "g_votePercent.GetInteger()", "idMultiplayerGame::CheckVote")
    require(check_fn, "yesVotes * 100 >= voteEligibleCount * passPercent", "idMultiplayerGame::CheckVote")
    require(check_fn, "maxPossibleYes * 100 < voteEligibleCount * passPercent", "idMultiplayerGame::CheckVote")
    forbid(check_fn, "0.5f", "idMultiplayerGame::CheckVote (no float rounding)")

    exec_fn = extract_function(
        mp_cpp,
        "void idMultiplayerGame::ExecuteVoteInternal( vote_flags_t execVote, const char *execValue, int execKickClient, int execKickSpawnId )",
        MP_CPP_REL,
    )
    require(exec_fn, "IsCurrentVotePlayerTarget( execKickClient, execKickSpawnId )", "ExecuteVoteInternal")
    require(exec_fn, "!IsBotVotePlayerSlot( execKickClient )", "ExecuteVoteInternal")
    require(exec_fn, "execKickClient != gameLocal.localClientNum", "ExecuteVoteInternal")

    kick_menu_fn = extract_function(mp_cpp, "void idMultiplayerGame::PopulateKickChoices( void )", MP_CPP_REL)
    require(kick_menu_fn, "IsBotVotePlayerSlot( i )", "PopulateKickChoices")
    require(kick_menu_fn, "i == gameLocal.localClientNum", "PopulateKickChoices")
    require(kick_menu_fn, "kickVoteSpawnId[ kickVoteCount ] = gameLocal.spawnIds[ i ];", "PopulateKickChoices")

    start_menu_fn = extract_function(mp_cpp, "idUserInterface* idMultiplayerGame::StartMenu( void )", MP_CPP_REL)
    require(start_menu_fn, 'gameLocal.serverInfo.GetBool( "si_allowVoting", "1" )', "StartMenu")
    require(start_menu_fn, "PopulateKickChoices();", "StartMenu")

    gui_cmd_fn = extract_function(mp_cpp, "const char* idMultiplayerGame::HandleGuiCommands( const char *_menuCommand )", MP_CPP_REL)
    require(gui_cmd_fn, "ParseVoteIntegerRange( voteValue, 0, kickVoteCount - 1, kickIdx )", "HandleGuiCommands")
    require(gui_cmd_fn, "kickVoteSpawnId[ kickIdx ]", "HandleGuiCommands")

    cast_fn = extract_function(mp_cpp, "void idMultiplayerGame::CastVote( int clientNum, bool castVote )", MP_CPP_REL)
    require(cast_fn, "if ( voteExecTime != 0 )", "CastVote")
    require(cast_fn, "IsBotVotePlayerSlot( clientNum )", "CastVote")
    require(cast_fn, '"#str_42756"', "CastVote")

    srv_call_fn = extract_function(mp_cpp, "void idMultiplayerGame::ServerCallVote( int clientNum, const idBitMsg &msg )", MP_CPP_REL)
    for needle in (
        "msg.GetRemainingReadBits()",
        "HasBoundedMessageString( msg, sizeof( value ) )",
        "msg.IsReadOverflowed()",
        "IsEligibleVotePlayerSlot( clientNum )",
        'gameLocal.serverInfo.GetBool( "si_allowVoting", "1" )',
        "g_voteFlags.GetInteger()",
        "VoteRateLimitAccepted( clientNum )",
        "VoteLimitAccepted( clientNum )",
        '"#str_42749"',
        "IsCurrentVotePlayerTarget( vote_clientNum, kickSpawnId )",
        "NormalizeVoteMapPath(",
        "IsMultiplayerMapDecl( dict )",
    ):
        require(srv_call_fn, needle, "ServerCallVote")

    dc_fn = extract_function(mp_cpp, "void idMultiplayerGame::DisconnectClient( int clientNum )", MP_CPP_REL)
    require(dc_fn, "ResetVoteCooldownSlot( clientNum );", "DisconnectClient")
    require(dc_fn, "!VoteKickTargetCurrent()", "DisconnectClient")
    require(dc_fn, "AbortActiveVote();", "DisconnectClient")

    restart_fn = extract_function(mp_cpp, "void idMultiplayerGame::MapRestart( void )", MP_CPP_REL)
    require(restart_fn, "AbortActiveVote();", "MapRestart")

    cli_upd_fn = extract_function(mp_cpp, "void idMultiplayerGame::ClientUpdateVote( vote_result_t status, int yesCount, int noCount )", MP_CPP_REL)
    require(cli_upd_fn, "gameSoundWorld != NULL", "ClientUpdateVote")
    if cli_upd_fn.count("voteString.Clear();") < 3:
        raise AssertionError("ClientUpdateVote must clear client vote state on VOTE_FAILED, VOTE_RESET, and VOTE_ABORTED")


def validate_localization() -> None:
    entry_re = re.compile(r'^\s*"(#str_\d+)"\s+"((?:\\.|[^"\\])*)"\s*$', re.MULTILINE)
    fmt_re = re.compile(r"%(?:[-+0#]*\d*(?:\.\d+)?(?:hh|ll|[hljztL])?[diuoxXfFeEgGaAcsp]|%)")
    required_keys = ("#str_42749", "#str_42750", "#str_42755", "#str_42756", "#str_108023")

    for lang in LANGUAGES:
        path = STRINGS_DIR / f"{lang}_openpr06.lang"
        entries = dict(entry_re.findall(read_text(path)))
        for key in required_keys:
            if key not in entries or not entries[key].strip():
                raise AssertionError(f"{path.name}: missing or empty voting localization key {key}")
        # SPECIALMSG_ALREADYRUNNINGMAP requires exactly one %s specifier for #str_42750.
        specs = fmt_re.findall(entries["#str_42750"])
        if specs != ["%s"]:
            raise AssertionError(
                f"{path.name}: #str_42750 must contain exactly ['%s'] for SPECIALMSG_ALREADYRUNNINGMAP, got {specs!r}"
            )


CPP_HARNESS_TEMPLATE = r"""
#include <cassert>
#include <cctype>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const int MAX_CLIENTS = 32;

template <typename T>
static inline T Min( T a, T b ) { return a < b ? a : b; }
template <typename T>
static inline T Max( T a, T b ) { return a > b ? a : b; }

struct idMath {
	static int ClampInt( int minv, int maxv, int v ) {
		return v < minv ? minv : ( v > maxv ? maxv : v );
	}
};

struct idStr {
	std::string s;
	idStr() = default;
	idStr( const char *p ) : s( p ? p : "" ) {}
	idStr &operator=( const char *p ) { s = ( p ? p : "" ); return *this; }
	const char *c_str() const { return s.c_str(); }
	int Length() const { return static_cast<int>( s.size() ); }
	void Clear() { s.clear(); }
	void BackSlashesToSlashes() {
		for ( char &c : s ) {
			if ( c == '\\' ) c = '/';
		}
	}
	void StripFileExtension() {
		size_t slash = s.find_last_of( '/' );
		size_t dot = s.find_last_of( '.' );
		if ( dot != std::string::npos && ( slash == std::string::npos || dot > slash ) ) {
			s.resize( dot );
		}
	}
	static int Icmpn( const char *a, const char *b, int n ) {
		for ( int i = 0; i < n; ++i ) {
			unsigned char ca = static_cast<unsigned char>( a[ i ] );
			unsigned char cb = static_cast<unsigned char>( b[ i ] );
			int d = std::tolower( ca ) - std::tolower( cb );
			if ( d != 0 || ca == '\0' ) return d;
		}
		return 0;
	}
	static int snPrintf( char *dest, int size, const char *fmt, ... ) {
		va_list ap;
		va_start( ap, fmt );
		int r = std::vsnprintf( dest, static_cast<size_t>( size ), fmt, ap );
		va_end( ap );
		return r;
	}
};

struct idDict {
	bool spectatorVote = false;
	std::string botChar;
	bool hasBotSkill = false;
	bool GetBool( const char *key, const char *def = "0" ) const {
		if ( std::strcmp( key, "si_spectatorVote" ) == 0 ) return spectatorVote;
		return std::strcmp( def, "0" ) != 0;
	}
	const char *GetString( const char *key, const char *def = "" ) const {
		if ( std::strcmp( key, "bot_character" ) == 0 ) return botChar.c_str();
		return def;
	}
	const void *FindKey( const char *key ) const {
		if ( std::strcmp( key, "bot_skill" ) == 0 && hasBotSkill ) return &hasBotSkill;
		return nullptr;
	}
};

struct idCVar {
	int value;
	explicit idCVar( int v ) : value( v ) {}
	int GetInteger() const { return value; }
	void SetInteger( int v ) { value = v; }
};

static idCVar g_votePercent( 51 );
static idCVar g_voteLimit( 0 );

struct idTypeInfo { int id; };
struct idEntity {
	static const idTypeInfo Type;
	bool isPlayer = false;
	bool isBot = false;
	bool IsType( const idTypeInfo &t ) const;
};
struct idPlayer : public idEntity {
	static const idTypeInfo Type;
	bool spectating = false;
	bool wantSpectate = false;
};
struct hhArtificialPlayer : public idPlayer {
	static const idTypeInfo Type;
};

const idTypeInfo idEntity::Type = { 1 };
const idTypeInfo idPlayer::Type = { 2 };
const idTypeInfo hhArtificialPlayer::Type = { 3 };

bool idEntity::IsType( const idTypeInfo &t ) const {
	if ( t.id == idEntity::Type.id ) return true;
	if ( t.id == idPlayer::Type.id ) return isPlayer || isBot;
	if ( t.id == hhArtificialPlayer::Type.id ) return isBot;
	return false;
}

struct MockCommon {
	void DPrintf( const char *, ... ) {}
	void Warning( const char *, ... ) {}
};
static MockCommon commonObj;
static MockCommon *common = &commonObj;

struct idMultiplayerGame;

struct SpecialNotice {
	int type;
	int clientNum;
	std::string key;
	std::string arg;
};

struct idGameLocal {
	enum {
		SPECIALMSG_JUSTONE = 1,
		SPECIALMSG_ALREADYRUNNINGMAP = 2
	};
	int time = 0;
	int numClients = 0;
	int localClientNum = -1;
	bool isClient = false;
	idEntity *entities[ MAX_CLIENTS ] = {};
	int spawnIds[ MAX_CLIENTS ] = {};
	idDict userInfo[ MAX_CLIENTS ];
	idDict serverInfo;
	idMultiplayerGame *mpGamePtr = nullptr;
	std::vector<SpecialNotice> notices;

	void ServerSendSpecialMessage( int type, int clientNum, const char *, int numStrings, const char **strings ) {
		SpecialNotice n;
		n.type = type;
		n.clientNum = clientNum;
		n.key = ( numStrings >= 1 && strings[ 0 ] ) ? strings[ 0 ] : "";
		n.arg = ( numStrings >= 2 && strings[ 1 ] ) ? strings[ 1 ] : "";
		notices.push_back( n );
	}
};

struct idMultiplayerGame {
	typedef enum {
		VOTE_RESTART = 0,
		VOTE_TIMELIMIT,
		VOTE_FRAGLIMIT,
		VOTE_GAMETYPE,
		VOTE_KICK,
		VOTE_MAP,
		VOTE_SPECTATORS,
		VOTE_NEXTMAP,
		VOTE_COUNT,
		VOTE_NONE
	} vote_flags_t;

	typedef enum {
		PLAYER_VOTE_NONE = 0,
		PLAYER_VOTE_NO,
		PLAYER_VOTE_YES,
		PLAYER_VOTE_WAIT
	} playerVote_t;

	typedef enum {
		VOTE_UPDATE = 0,
		VOTE_FAILED,
		VOTE_PASSED,
		VOTE_ABORTED,
		VOTE_RESET
	} vote_result_t;

	struct mpPlayerState_t {
		bool ingame = false;
		playerVote_t vote = PLAYER_VOTE_NONE;
	};

	struct UpdateEvent {
		vote_result_t status;
		int yes;
		int no;
	};

	struct ExecEvent {
		vote_flags_t vote;
		std::string value;
		int kickClient;
		int kickSpawnId;
		bool voteWasResetBeforeExec;
	};

	mpPlayerState_t playerState[ MAX_CLIENTS ];
	vote_flags_t vote = VOTE_NONE;
	int voteTimeOut = 0;
	int voteExecTime = 0;
	int yesVotes = 0;
	int noVotes = 0;
	int voteEligibleCount = 0;
	int voteKickClientNum = -1;
	int voteKickSpawnId = -1;
	idStr voteValue;
	idStr voteString;
	bool voted = false;
	int nextVoteAllowedTime[ MAX_CLIENTS ] = {};
	int nextVoteRejectNoticeTime[ MAX_CLIENTS ] = {};
	int votesCalledThisMap[ MAX_CLIENTS ] = {};

	std::vector<UpdateEvent> updates;
	std::vector<ExecEvent> executions;

	bool IsInGame( int clientNum ) const {
		return clientNum >= 0 && clientNum < MAX_CLIENTS && playerState[ clientNum ].ingame;
	}

	void ClientUpdateVote( vote_result_t status, int yesCount, int noCount ) {
		updates.push_back( { status, yesCount, noCount } );
	}

	void ExecuteVoteInternal( vote_flags_t execVote, const char *execValue, int execKickClient, int execKickSpawnId ) {
		ExecEvent e;
		e.vote = execVote;
		e.value = execValue ? execValue : "";
		e.kickClient = execKickClient;
		e.kickSpawnId = execKickSpawnId;
		e.voteWasResetBeforeExec = ( vote == VOTE_NONE && voteExecTime == 0 && voteEligibleCount == 0 );
		executions.push_back( e );
	}

	void ResetVoteState( void );
	void AbortActiveVote( void );
	bool VoteKickTargetCurrent( void ) const;
	void CheckVote( void );
	bool VoteRateLimitAccepted( int clientNum );
	bool VoteLimitAccepted( int clientNum );
	void StampVoteRateLimit( int clientNum );
	void ResetVoteCooldownSlot( int clientNum );
	void ServerStartVote( int clientNum, vote_flags_t voteIndex, const char *value );
};

struct GameLocalWithMp : public idGameLocal {
	idMultiplayerGame mpGame;
};
static GameLocalWithMp gameLocal;

// PRODUCTION_CONSTANTS
// PRODUCTION_IS_VALID
// PRODUCTION_IS_BOT
// PRODUCTION_IS_CURRENT_TARGET
// PRODUCTION_IS_ELIGIBLE
// PRODUCTION_PARSE_INT
// PRODUCTION_PARSE_SLOT
// PRODUCTION_NORMALIZE_MAP
// PRODUCTION_RESET_VOTE_STATE
// PRODUCTION_ABORT_ACTIVE_VOTE
// PRODUCTION_VOTE_KICK_TARGET_CURRENT
// PRODUCTION_CHECK_VOTE
// PRODUCTION_VOTE_RATE_LIMIT
// PRODUCTION_VOTE_LIMIT
// PRODUCTION_STAMP_RATE_LIMIT
// PRODUCTION_RESET_COOLDOWN_SLOT
// PRODUCTION_SERVER_START_VOTE

struct Fixture {
	idPlayer humans[ MAX_CLIENTS ];
	hhArtificialPlayer bots[ MAX_CLIENTS ];

	void Reset( int startTime = 10000 ) {
		gameLocal.time = startTime;
		gameLocal.numClients = 0;
		gameLocal.localClientNum = -1;
		gameLocal.isClient = false;
		gameLocal.serverInfo = idDict();
		gameLocal.notices.clear();
		for ( int i = 0; i < MAX_CLIENTS; ++i ) {
			gameLocal.entities[ i ] = nullptr;
			gameLocal.spawnIds[ i ] = -1;
			gameLocal.userInfo[ i ] = idDict();
			gameLocal.mpGame.playerState[ i ] = {};
			gameLocal.mpGame.ResetVoteCooldownSlot( i );
		}
		gameLocal.mpGame.ResetVoteState();
		gameLocal.mpGame.updates.clear();
		gameLocal.mpGame.executions.clear();
		g_votePercent.SetInteger( 51 );
		g_voteLimit.SetInteger( 0 );
	}

	void AddHuman( int slot, int spawnId, bool ingame = true, bool wantSpectate = false, bool spectating = false ) {
		humans[ slot ] = idPlayer();
		humans[ slot ].isPlayer = true;
		humans[ slot ].isBot = false;
		humans[ slot ].wantSpectate = wantSpectate;
		humans[ slot ].spectating = spectating;
		gameLocal.entities[ slot ] = &humans[ slot ];
		gameLocal.spawnIds[ slot ] = spawnId;
		gameLocal.mpGame.playerState[ slot ].ingame = ingame;
		if ( slot + 1 > gameLocal.numClients ) gameLocal.numClients = slot + 1;
	}

	void AddBot( int slot, int spawnId, bool ingame = true ) {
		bots[ slot ] = hhArtificialPlayer();
		bots[ slot ].isPlayer = true;
		bots[ slot ].isBot = true;
		gameLocal.entities[ slot ] = &bots[ slot ];
		gameLocal.spawnIds[ slot ] = spawnId;
		gameLocal.mpGame.playerState[ slot ].ingame = ingame;
		if ( slot + 1 > gameLocal.numClients ) gameLocal.numClients = slot + 1;
	}

	void Disconnect( int slot ) {
		gameLocal.entities[ slot ] = nullptr;
		gameLocal.spawnIds[ slot ] = -1;
		gameLocal.mpGame.playerState[ slot ].vote = idMultiplayerGame::PLAYER_VOTE_NONE;
		gameLocal.mpGame.playerState[ slot ].ingame = false;
		gameLocal.mpGame.ResetVoteCooldownSlot( slot );
		if ( !gameLocal.isClient && gameLocal.mpGame.vote != idMultiplayerGame::VOTE_NONE && !gameLocal.mpGame.VoteKickTargetCurrent() ) {
			gameLocal.mpGame.AbortActiveVote();
		}
	}

	void Cast( int slot, bool yes ) {
		assert( gameLocal.mpGame.playerState[ slot ].vote == idMultiplayerGame::PLAYER_VOTE_WAIT );
		if ( yes ) {
			gameLocal.mpGame.playerState[ slot ].vote = idMultiplayerGame::PLAYER_VOTE_YES;
			gameLocal.mpGame.yesVotes++;
		} else {
			gameLocal.mpGame.playerState[ slot ].vote = idMultiplayerGame::PLAYER_VOTE_NO;
			gameLocal.mpGame.noVotes++;
		}
	}
};

#define CHECK( cond, msg ) do { \
	if ( !( cond ) ) { \
		std::fprintf( stderr, "FAIL: %s (line %d)\n", ( msg ), __LINE__ ); \
		return 1; \
	} \
} while ( 0 )

int main() {
	Fixture f;

	// 1. 1 human + 7 bots: bots NEVER counted; passes immediately (1/1 >= 51%).
	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	for ( int b = 1; b <= 7; ++b ) f.AddBot( b, 100 + b );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_RESTART, "" );
	CHECK( gameLocal.mpGame.vote == idMultiplayerGame::VOTE_RESTART, "1H+7B vote started" );
	CHECK( gameLocal.mpGame.voteEligibleCount == 1, "1H+7B electorate must be 1 (bots excluded)" );
	for ( int b = 1; b <= 7; ++b ) {
		CHECK( gameLocal.mpGame.playerState[ b ].vote == idMultiplayerGame::PLAYER_VOTE_NONE, "bots must not get PLAYER_VOTE_WAIT" );
	}
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_PASSED,
		"1H+7B must pass immediately" );
	CHECK( gameLocal.mpGame.voteExecTime == 10000 + VOTE_EXEC_DELAY_MSEC, "post-pass delay stamped" );
	// At voteExecTime exact boundary, not executed yet.
	gameLocal.time = 10000 + VOTE_EXEC_DELAY_MSEC;
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.executions.empty(), "must wait until time > voteExecTime" );
	gameLocal.time = 10000 + VOTE_EXEC_DELAY_MSEC + 1;
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.executions.size() == 1, "executes once after delay" );
	CHECK( gameLocal.mpGame.executions[ 0 ].voteWasResetBeforeExec, "state reset before ExecuteVoteInternal" );
	CHECK( gameLocal.mpGame.updates.back().status == idMultiplayerGame::VOTE_RESET, "VOTE_RESET emitted before exec" );

	// 2. Bot cannot start a vote.
	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	f.AddBot( 1, 101 );
	gameLocal.mpGame.ServerStartVote( 1, idMultiplayerGame::VOTE_RESTART, "" );
	CHECK( gameLocal.mpGame.vote == idMultiplayerGame::VOTE_NONE, "bot caller must be rejected" );

	// 3. 2 humans + 6 bots: 1Y waits, 1Y+1N fails immediately, 2Y passes.
	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	f.AddHuman( 1, 101 );
	for ( int b = 2; b < 8; ++b ) f.AddBot( b, 100 + b );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_NEXTMAP, "" );
	CHECK( gameLocal.mpGame.voteEligibleCount == 2, "2H+6B electorate must be 2" );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.empty(), "1/2 at 51% must wait" );
	f.Cast( 1, false );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_FAILED,
		"1Y/1N of 2 at 51% must fail early" );
	CHECK( gameLocal.mpGame.vote == idMultiplayerGame::VOTE_NONE, "state cleared on fail" );

	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	f.AddHuman( 1, 101 );
	for ( int b = 2; b < 8; ++b ) f.AddBot( b, 100 + b );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_NEXTMAP, "" );
	f.Cast( 1, true );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_PASSED,
		"2Y of 2 must pass" );

	// 4. 2 humans: H2 disconnects before voting -> cannot flip vote to pass!
	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	f.AddHuman( 1, 101 );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_RESTART, "" );
	f.Disconnect( 1 );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_FAILED,
		"disconnect of only waiting voter must fail immediately, not pass" );

	// 5. 4-human retail QA regression: caller disconnects after 2Y/1N -> stays 2Y/1N of 4, cannot pass early.
	f.Reset( 10000 );
	for ( int i = 0; i < 4; ++i ) f.AddHuman( i, 200 + i );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_TIMELIMIT, "15" );
	CHECK( gameLocal.mpGame.voteEligibleCount == 4, "4H electorate" );
	f.Cast( 1, false );
	f.Cast( 2, true );
	f.Disconnect( 0 );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.empty(), "2Y/1N of 4 after caller disconnect still waits for P3" );
	f.Cast( 3, false );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_FAILED,
		"2Y/2N of 4 fails" );

	f.Reset( 10000 );
	for ( int i = 0; i < 4; ++i ) f.AddHuman( i, 200 + i );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_TIMELIMIT, "15" );
	f.Cast( 1, false );
	f.Cast( 2, true );
	f.Disconnect( 0 );
	f.Cast( 3, true );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_PASSED,
		"3Y/1N of 4 passes" );

	// 6. Mid-vote joiner gets no ballot and does not alter frozen denominator.
	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	f.AddHuman( 1, 101 );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_RESTART, "" );
	f.AddHuman( 2, 102 );
	CHECK( gameLocal.mpGame.voteEligibleCount == 2, "mid-vote joiner must not change voteEligibleCount" );
	CHECK( gameLocal.mpGame.playerState[ 2 ].vote == idMultiplayerGame::PLAYER_VOTE_NONE, "late joiner has no ballot" );

	// 7. All eligible voters disconnect -> clean abort.
	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	f.AddHuman( 1, 101 );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_RESTART, "" );
	f.Disconnect( 0 );
	f.Disconnect( 1 );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_ABORTED,
		"zero connected eligible voters must abort" );

	// 8. Spectator policy + GAMEREVIEW (spectating=true, wantSpectate=false).
	f.Reset( 10000 );
	f.AddHuman( 0, 100, true, false, true );  // GAMEREVIEW scoreboard: spectating=true, wantSpectate=false
	f.AddHuman( 1, 101, true, true, true );   // voluntary spectator
	gameLocal.serverInfo.spectatorVote = false;
	CHECK( IsEligibleVotePlayerSlot( 0 ), "GAMEREVIEW player must remain eligible when si_spectatorVote 0" );
	CHECK( !IsEligibleVotePlayerSlot( 1 ), "voluntary spectator excluded when si_spectatorVote 0" );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_NEXTMAP, "" );
	CHECK( gameLocal.mpGame.voteEligibleCount == 1, "only GAMEREVIEW non-spectator counted" );

	f.Reset( 10000 );
	f.AddHuman( 0, 100, true, false, false );
	f.AddHuman( 1, 101, true, true, true );
	gameLocal.serverInfo.spectatorVote = true;
	CHECK( IsEligibleVotePlayerSlot( 1 ), "voluntary spectator included when si_spectatorVote 1" );
	gameLocal.mpGame.ServerStartVote( 1, idMultiplayerGame::VOTE_NEXTMAP, "" );
	CHECK( gameLocal.mpGame.voteEligibleCount == 2, "spectator + active player counted when si_spectatorVote 1" );

	// 9. g_votePercent thresholds (50, 67, 100) + timeout.
	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	f.AddHuman( 1, 101 );
	g_votePercent.SetInteger( 50 );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_RESTART, "" );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_PASSED,
		"1/2 passes at g_votePercent 50" );

	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	f.AddHuman( 1, 101 );
	f.AddHuman( 2, 102 );
	g_votePercent.SetInteger( 67 );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_RESTART, "" );
	f.Cast( 1, false );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_FAILED,
		"max 2/3 (200 < 201) fails early at g_votePercent 67" );

	f.Reset( 10000 );
	f.AddHuman( 0, 100 );
	f.AddHuman( 1, 101 );
	g_votePercent.SetInteger( 100 );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_RESTART, "" );
	gameLocal.time = 10000 + VOTE_DURATION_MSEC;
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.empty(), "still open at exact voteTimeOut" );
	gameLocal.time = 10000 + VOTE_DURATION_MSEC + 1;
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_FAILED,
		"expires past voteTimeOut" );

	// 10. Kick target spawnId protection: disconnect mid-vote & slot reuse during post-pass delay.
	f.Reset( 10000 );
	f.AddHuman( 0, 300 );
	f.AddHuman( 1, 301 );
	f.AddHuman( 2, 302 );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_KICK, "2" );
	CHECK( gameLocal.mpGame.voteKickClientNum == 2 && gameLocal.mpGame.voteKickSpawnId == 302, "kick target bound to spawnId" );
	f.Disconnect( 2 );
	CHECK( gameLocal.mpGame.vote == idMultiplayerGame::VOTE_NONE, "kick target disconnect aborts vote" );
	CHECK( gameLocal.mpGame.updates.size() == 1 && gameLocal.mpGame.updates[ 0 ].status == idMultiplayerGame::VOTE_ABORTED,
		"VOTE_ABORTED emitted on kick target disconnect" );

	// Slot reuse during 2s voteExecTime delay (e.g. without Disconnect callback or immediate reconnect).
	f.Reset( 10000 );
	f.AddHuman( 0, 400 );
	f.AddHuman( 1, 401 );
	f.AddHuman( 2, 402 );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_KICK, "2" );
	f.Cast( 1, true );
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.voteExecTime > 0, "kick vote entered post-pass delay" );
	// New human replaces slot 2 with new spawnId 499 before execution fires.
	f.AddHuman( 2, 499 );
	gameLocal.time = gameLocal.mpGame.voteExecTime + 10;
	gameLocal.mpGame.CheckVote();
	CHECK( gameLocal.mpGame.executions.empty(), "slot reuse with new spawnId must NEVER execute kick" );
	CHECK( gameLocal.mpGame.updates.back().status == idMultiplayerGame::VOTE_ABORTED, "slot reuse aborts kick vote" );

	// Kick targeting bot or local host rejected in ServerStartVote.
	f.Reset( 10000 );
	gameLocal.localClientNum = 0;
	f.AddHuman( 0, 500 );
	f.AddHuman( 1, 501 );
	f.AddBot( 2, 502 );
	gameLocal.mpGame.ServerStartVote( 1, idMultiplayerGame::VOTE_KICK, "2" );
	CHECK( gameLocal.mpGame.vote == idMultiplayerGame::VOTE_NONE, "cannot start kick vote on bot" );
	gameLocal.mpGame.ServerStartVote( 1, idMultiplayerGame::VOTE_KICK, "0" );
	CHECK( gameLocal.mpGame.vote == idMultiplayerGame::VOTE_NONE, "cannot start kick vote on listen host" );

	// 11. Cooldown + throttled notice + per-map g_voteLimit + reset on reconnect.
	f.Reset( 10000 );
	f.AddHuman( 0, 600 );
	g_voteLimit.SetInteger( 2 );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_RESTART, "" );
	CHECK( gameLocal.mpGame.nextVoteAllowedTime[ 0 ] == 10000 + VOTE_DURATION_MSEC + VOTE_CALL_COOLDOWN_MSEC,
		"cooldown stamped to voteTimeOut + 30s" );
	CHECK( gameLocal.mpGame.votesCalledThisMap[ 0 ] == 1, "per-map count incremented" );
	gameLocal.mpGame.ResetVoteState();

	CHECK( !gameLocal.mpGame.VoteRateLimitAccepted( 0 ), "rejected immediately during cooldown" );
	CHECK( gameLocal.notices.size() == 1 && gameLocal.notices[ 0 ].key == "#str_42750" && gameLocal.notices[ 0 ].arg == "50",
		"cooldown notice reports 50s" );
	gameLocal.time = 12000;
	CHECK( !gameLocal.mpGame.VoteRateLimitAccepted( 0 ), "still rejected at +2s" );
	CHECK( gameLocal.notices.size() == 1, "rejection notice throttled within 5s window" );
	gameLocal.time = 15000;
	CHECK( !gameLocal.mpGame.VoteRateLimitAccepted( 0 ), "still rejected at +5s" );
	CHECK( gameLocal.notices.size() == 2 && gameLocal.notices[ 1 ].arg == "45", "notice re-emitted at +5s with 45s" );

	gameLocal.time = 60000;
	CHECK( gameLocal.mpGame.VoteRateLimitAccepted( 0 ), "allowed once cooldown expires" );
	CHECK( gameLocal.mpGame.VoteLimitAccepted( 0 ), "allowed below g_voteLimit=2" );
	gameLocal.mpGame.ServerStartVote( 0, idMultiplayerGame::VOTE_NEXTMAP, "" );
	gameLocal.mpGame.ResetVoteState();
	gameLocal.time = 120000;
	CHECK( !gameLocal.mpGame.VoteLimitAccepted( 0 ), "3rd vote blocked by g_voteLimit=2" );
	CHECK( gameLocal.notices.back().key == "#str_42755", "limit notice emitted" );
	const size_t noticesBeforeThrottle = gameLocal.notices.size();
	gameLocal.time = 121000;
	CHECK( !gameLocal.mpGame.VoteLimitAccepted( 0 ), "still blocked by g_voteLimit" );
	CHECK( gameLocal.notices.size() == noticesBeforeThrottle, "g_voteLimit notice throttled within 5s" );

	gameLocal.mpGame.ResetVoteCooldownSlot( 0 );
	CHECK( gameLocal.mpGame.VoteRateLimitAccepted( 0 ) && gameLocal.mpGame.VoteLimitAccepted( 0 ),
		"ResetVoteCooldownSlot clears cooldown and map count" );

	// 12. ParseVoteIntegerRange boundary & rejection checks.
	int parsed = -99;
	CHECK( ParseVoteIntegerRange( "0", 0, 60, parsed ) && parsed == 0, "parse 0" );
	CHECK( ParseVoteIntegerRange( "60", 0, 60, parsed ) && parsed == 60, "parse 60" );
	CHECK( !ParseVoteIntegerRange( nullptr, 0, 60, parsed ), "reject null" );
	CHECK( !ParseVoteIntegerRange( "", 0, 60, parsed ), "reject empty" );
	CHECK( !ParseVoteIntegerRange( "-1", 0, 60, parsed ), "reject negative" );
	CHECK( !ParseVoteIntegerRange( "+5", 0, 60, parsed ), "reject plus sign" );
	CHECK( !ParseVoteIntegerRange( " 5", 0, 60, parsed ), "reject leading space" );
	CHECK( !ParseVoteIntegerRange( "5 ", 0, 60, parsed ), "reject trailing space" );
	CHECK( !ParseVoteIntegerRange( "5abc", 0, 60, parsed ), "reject trailing chars" );
	CHECK( !ParseVoteIntegerRange( "61", 0, 60, parsed ), "reject above max" );
	CHECK( !ParseVoteIntegerRange( "0", 1, 60, parsed ), "reject below min" );
	CHECK( !ParseVoteIntegerRange( "999999999999999999999", 0, INT_MAX, parsed ), "reject overflow" );
	CHECK( ParseVoteIntegerRange( "2147483647", 0, INT_MAX, parsed ) && parsed == INT_MAX, "accept INT_MAX" );
	CHECK( !ParseVoteIntegerRange( "2147483648", 0, INT_MAX, parsed ), "reject INT_MAX+1" );

	// 13. NormalizeVoteMapPath normalization checks.
	idStr norm;
	NormalizeVoteMapPath( "maps/game/dmshuttle2.map", norm );
	CHECK( std::strcmp( norm.c_str(), "game/dmshuttle2" ) == 0, "strip maps/ and .map" );
	NormalizeVoteMapPath( "MAPS\\game\\dmshuttle2.MAP", norm );
	CHECK( std::strcmp( norm.c_str(), "game/dmshuttle2" ) == 0, "normalize backslashes and uppercase MAPS/" );
	NormalizeVoteMapPath( "game/dmshuttle2", norm );
	CHECK( std::strcmp( norm.c_str(), "game/dmshuttle2" ) == 0, "preserve canonical path" );
	for ( const char *invalid : { "game/dmshuttle2.map\n", "game/dmshuttle2.m;ap", "game/dmshuttle2.ma\"p" } ) {
		NormalizeVoteMapPath( invalid, norm );
		CHECK( norm.Length() == 0, "reject malformed map paths before stripping extensions" );
	}
	NormalizeVoteMapPath( nullptr, norm );
	CHECK( norm.Length() == 0, "null map path yields empty" );

	// 14. Remote-client bot userInfo fallback vs server strict entity-type trust.
	f.Reset( 10000 );
	f.AddHuman( 0, 700 );
	gameLocal.userInfo[ 0 ].botChar = "Tommy";
	gameLocal.isClient = false;
	CHECK( !IsBotVotePlayerSlot( 0 ), "server must not treat spoofed userInfo bot_character as bot" );
	gameLocal.isClient = true;
	CHECK( IsBotVotePlayerSlot( 0 ), "remote client uses bot_character fallback before hhArtificialPlayer upgrade" );

	std::printf( "mp_voting native harness: 14 scenario groups passed\n" );
	return 0;
}
"""


MUTATIONS = (
    (
        "bots counted in eligible voting pool",
        "\tif ( IsBotVotePlayerSlot( clientNum ) ) {\n\t\treturn false;\n\t}\n",
        "\tif ( false ) {\n\t\treturn false;\n\t}\n",
    ),
    (
        "spectator eligibility checks spectating instead of wantSpectate (breaks GAMEREVIEW)",
        "return spectatorVote || !player->wantSpectate;",
        "return spectatorVote || !player->spectating;",
    ),
    (
        "kick vote ignores spawnId mismatch during post-pass delay",
        "return IsCurrentVotePlayerTarget( voteKickClientNum, voteKickSpawnId ) &&",
        "return IsValidVotePlayerSlot( voteKickClientNum ) &&",
    ),
    (
        "disconnect shrinks denominator instead of keeping frozen voteEligibleCount",
        "const int maxPossibleYes = Min( voteEligibleCount - noVotes, yesVotes + waitingConnected );",
        "const int maxPossibleYes = voteEligibleCount - noVotes;",
    ),
    (
        "server trusts userInfo bot_character instead of concrete entity type",
        "return gameLocal.isClient && (",
        "return true && (",
    ),
)


def build_native_source(mp_cpp_raw: str) -> str:
    const_start = mp_cpp_raw.index("static const int VOTE_DURATION_MSEC")
    const_end = mp_cpp_raw.index(";", mp_cpp_raw.index("VOTE_REJECT_NOTICE_INTERVAL_MSEC", const_start)) + 1
    constants = mp_cpp_raw[const_start:const_end]

    replacements = {
        "// PRODUCTION_CONSTANTS": constants,
        "// PRODUCTION_IS_VALID": extract_function(mp_cpp_raw, "static bool IsValidVotePlayerSlot( int clientNum )", MP_CPP_REL),
        "// PRODUCTION_IS_BOT": extract_function(mp_cpp_raw, "static bool IsBotVotePlayerSlot( int clientNum )", MP_CPP_REL),
        "// PRODUCTION_IS_CURRENT_TARGET": extract_function(mp_cpp_raw, "static bool IsCurrentVotePlayerTarget( int clientNum, int spawnId )", MP_CPP_REL),
        "// PRODUCTION_IS_ELIGIBLE": extract_function(mp_cpp_raw, "static bool IsEligibleVotePlayerSlot( int clientNum )", MP_CPP_REL),
        "// PRODUCTION_PARSE_INT": extract_function(mp_cpp_raw, "static bool ParseVoteIntegerRange( const char *text, int minValue, int maxValue, int &value )", MP_CPP_REL),
        "// PRODUCTION_PARSE_SLOT": extract_function(mp_cpp_raw, "static bool ParseVotePlayerSlot( const char *text, int &clientNum )", MP_CPP_REL),
        "// PRODUCTION_NORMALIZE_MAP": extract_function(mp_cpp_raw, "static void NormalizeVoteMapPath( const char *mapPath, idStr &normalized )", MP_CPP_REL),
        "// PRODUCTION_RESET_VOTE_STATE": extract_function(mp_cpp_raw, "void idMultiplayerGame::ResetVoteState( void )", MP_CPP_REL),
        "// PRODUCTION_ABORT_ACTIVE_VOTE": extract_function(mp_cpp_raw, "void idMultiplayerGame::AbortActiveVote( void )", MP_CPP_REL),
        "// PRODUCTION_VOTE_KICK_TARGET_CURRENT": extract_function(mp_cpp_raw, "bool idMultiplayerGame::VoteKickTargetCurrent( void ) const", MP_CPP_REL),
        "// PRODUCTION_CHECK_VOTE": extract_function(mp_cpp_raw, "void idMultiplayerGame::CheckVote( void )", MP_CPP_REL),
        "// PRODUCTION_VOTE_RATE_LIMIT": extract_function(mp_cpp_raw, "bool idMultiplayerGame::VoteRateLimitAccepted( int clientNum )", MP_CPP_REL),
        "// PRODUCTION_VOTE_LIMIT": extract_function(mp_cpp_raw, "bool idMultiplayerGame::VoteLimitAccepted( int clientNum )", MP_CPP_REL),
        "// PRODUCTION_STAMP_RATE_LIMIT": extract_function(mp_cpp_raw, "void idMultiplayerGame::StampVoteRateLimit( int clientNum )", MP_CPP_REL),
        "// PRODUCTION_RESET_COOLDOWN_SLOT": extract_function(mp_cpp_raw, "void idMultiplayerGame::ResetVoteCooldownSlot( int clientNum )", MP_CPP_REL),
        "// PRODUCTION_SERVER_START_VOTE": extract_function(mp_cpp_raw, "void idMultiplayerGame::ServerStartVote( int clientNum, vote_flags_t voteIndex, const char *value )", MP_CPP_REL),
    }

    source = CPP_HARNESS_TEMPLATE
    for marker, snippet in replacements.items():
        if marker not in source:
            raise AssertionError(f"Missing harness placeholder {marker}")
        source = source.replace(marker, snippet)
    return source


def compile_and_run(source: str, directory: Path, name: str, compiler: str, *, allow_unused: bool = False) -> subprocess.CompletedProcess[str]:
    cpp = directory / f"{name}.cpp"
    exe = directory / (f"{name}.exe" if os.name == "nt" else name)
    cpp.write_text(source, encoding="utf-8")

    compiler_name = Path(compiler).name.lower()
    if compiler_name in ("cl", "cl.exe"):
        command = [compiler, "/nologo", "/EHsc", "/std:c++17", "/O1", str(cpp), f"/Fe:{exe}"]
    else:
        command = [compiler, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Wno-unused-function"]
        if allow_unused:
            command.append("-Wno-unused-but-set-variable")
        command += [str(cpp), "-o", str(exe)]
    subprocess.run(command, cwd=directory, check=True)
    return subprocess.run([str(exe)], cwd=directory, capture_output=True, text=True)


def run_native_harness(mp_cpp_raw: str) -> None:
    compiler = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or shutil.which("c++") or shutil.which("cl")
    if not compiler:
        raise RuntimeError("A C++ compiler is required for the mp_voting native harness")

    tmp_root = ROOT / ".tmp"
    tmp_root.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mp-voting-", dir=tmp_root) as directory:
        path = Path(directory)
        result = compile_and_run(build_native_source(mp_cpp_raw), path, "mp_voting", compiler)
        if result.stdout.strip():
            print(result.stdout.strip())
        if result.returncode != 0:
            raise AssertionError(f"mp_voting native harness failed:\n{result.stderr}")

        for idx, (label, original, mutated) in enumerate(MUTATIONS):
            if mp_cpp_raw.count(original) != 1:
                raise AssertionError(f"mp_voting mutation anchor not unique ({mp_cpp_raw.count(original)}): {label}")
            mutated_src = mp_cpp_raw.replace(original, mutated, 1)
            control = compile_and_run(build_native_source(mutated_src), path, f"control{idx}", compiler, allow_unused=True)
            if control.returncode == 0:
                raise AssertionError(f"mp_voting mutation control did not fail: {label}\n{control.stdout}")


def main() -> int:
    mp_cpp_raw = read_text(GAME_LIBS_ROOT / MP_CPP_REL)
    validate_cvars()
    validate_header_and_network()
    validate_cpp_contracts(mp_cpp_raw)
    validate_localization()
    run_native_harness(mp_cpp_raw)
    print(f"mp_voting: OK ({len(MUTATIONS)} mutation controls failed as expected)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
