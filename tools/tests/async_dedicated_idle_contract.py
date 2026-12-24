#!/usr/bin/env python3
"""Compile and exercise empty dedicated-server idle pausing and POSIX async sleep."""

from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from async_drop_client_contract import function_body
from presentation_clock_ownership import definition


ROOT = Path(__file__).resolve().parents[2]


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


SERVER_SUPPORT = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#define ID_INLINE inline
using byte = unsigned char;

constexpr int MAX_ASYNC_CLIENTS = 32;
constexpr int MAX_MESSAGE_SIZE = 256;
constexpr int MAX_USERCMD_BACKUP = 64;
constexpr int CVAR_NETWORKSYNC = 1;
constexpr int CVAR_USERINFO = 2;
constexpr int PING_RESEND_TIME = 500;
constexpr int PENDING_USERINFO_RESERVE_BYTES = 256;

template <typename T>
T Min( T a, T b ) { return a < b ? a : b; }
template <typename T>
T Max( T a, T b ) { return a > b ? a : b; }

namespace idMath {
inline int ClampInt( int min, int max, int value ) {
    if ( value < min ) return min;
    if ( value > max ) return max;
    return value;
}
}

enum netadrtype_t { NA_BAD = 0, NA_IP, NA_BOT };
struct netadr_t { netadrtype_t type = NA_IP; int port = 0; };
enum serverClientState_t { SCS_FREE = 0, SCS_ZOMBIE, SCS_PUREWAIT, SCS_CONNECTED, SCS_INGAME };

struct idStr {
    std::string value;
    const char *c_str() const { return value.c_str(); }
};
struct idDict {
    void Set( const char *, const char * ) {}
};
struct idBitMsg {
    const byte *data = nullptr;
    int size = 0;
    void Init( byte *buf, int ) { data = buf; }
    void SetSize( int s ) { size = s; }
    void BeginReading() {}
};
struct usercmd_t {};
struct gameReturn_t { const char *sessionCommand = ""; };

struct TestCVar {
    int intVal = 0;
    bool modified = false;
    int GetInteger() const { return intVal; }
    bool GetBool() const { return intVal != 0; }
    const char *GetString() const { return intVal ? "1" : "0"; }
    void SetBool( bool b ) { intVal = b ? 1 : 0; }
    bool IsModified() const { return modified; }
    void ClearModified() { modified = false; }
};

struct TestCVarSystem {
    int modifiedFlags = 0;
    std::unordered_map<std::string, std::string> values;
    idDict scratch;

    void Set( const char *name, const char *value ) { values[ name ] = value; }
    void SetInt( const char *name, int value ) { values[ name ] = std::to_string( value ); }
    bool GetCVarBool( const char *name ) const {
        auto it = values.find( name );
        return it != values.end() && !it->second.empty() && std::atoi( it->second.c_str() ) != 0;
    }
    int GetCVarInteger( const char *name ) const {
        auto it = values.find( name );
        return it == values.end() ? 0 : std::atoi( it->second.c_str() );
    }
    const char *GetCVarString( const char *name ) const {
        auto it = values.find( name );
        return it == values.end() ? "" : it->second.c_str();
    }
    int GetModifiedFlags() const { return modifiedFlags; }
    void ClearModifiedFlags( int flags ) { modifiedFlags &= ~flags; }
    idDict *MoveCVarsToDict( int ) { return &scratch; }
};
static TestCVarSystem cvarStore, *cvarSystem = &cvarStore;

static int simClockMs = 0;
static int Sys_Milliseconds() { return simClockMs; }

struct TestCommon {
    int GetUserCmdMSec() const { return 16; }
    int GetUserCmdDeltaMsec( int frame ) const { return ( frame % 3 == 0 ) ? 16 : 17; }
    void Printf( const char *, ... ) {}
};
static TestCommon commonStore, *common = &commonStore;

struct TestSession {
    struct { idDict serverInfo; } mapSpawnData;
};
static TestSession sessLocal;

struct TestMVD {
    bool recording = false;
    bool IsRecording() const { return recording; }
};

struct idAsyncNetwork {
    static TestCVar serverDedicated;
    static TestCVar idleServer;
    static TestCVar serverMaxClientRate;
    static TestCVar serverSnapshotDelay;
    static TestMVD multiViewDemo;
    static void ExecuteSessionCommand( const char * ) {}
};
TestCVar idAsyncNetwork::serverDedicated{ 1, false };
TestCVar idAsyncNetwork::idleServer{ 0, false };
TestCVar idAsyncNetwork::serverMaxClientRate{ 16000, false };
TestCVar idAsyncNetwork::serverSnapshotDelay{ 50, false };
TestMVD idAsyncNetwork::multiViewDemo{};

static TestCVar com_showAsyncStats{ 0, false };

struct TestChannel {
    netadr_t remote{};
    netadr_t GetRemoteAddress() const { return remote; }
    void SetMaxOutgoingRate( int ) {}
    int GetMaxOutgoingRate() const { return 16000; }
    bool UnsentFragmentsLeft() const { return false; }
    bool ReadyToSend( int ) const { return true; }
};

struct serverClient_t {
    serverClientState_t clientState = SCS_FREE;
    bool dropPending = false;
    TestChannel channel{};
    int clientRate = 16000;
    unsigned int pendingUserInfo = 0;
    int lastPingTime = 0;
    int lastSnapshotGameFrame = 0;
    int statsSnapshotsSent = 0;
    int statsSnapshotBytes = 0;
    int statsSendsRefusedByRate = 0;
    int statsLateUsercmds = 0;
};

struct ScheduledPacket {
    int arrivalMs = 0;
    byte kind = 0;
};

struct TestPort {
    int port = 27719;
    std::deque<ScheduledPacket> packets;
    std::vector<int> blockingTimeouts;

    int GetPort() const { return port; }
    bool GetPacketBlocking( netadr_t &from, void *data, int &size, int maxSize, int timeout ) {
        if ( blockingTimeouts.size() > 10000 ) {
            throw std::runtime_error( "runaway GetPacketBlocking poll loop" );
        }
        blockingTimeouts.push_back( timeout );
        if ( !packets.empty() && packets.front().arrivalMs <= simClockMs ) {
            from.type = NA_IP;
            static_cast<byte *>( data )[ 0 ] = packets.front().kind;
            size = ( maxSize > 0 ) ? 1 : 0;
            packets.pop_front();
            return true;
        }
        if ( timeout < 0 ) {
            size = 0;
            return false;
        }
        // timeout == 0 is the final 1 ms spin before the next tic while wall time ticks.
        const int waitMsec = ( timeout == 0 ) ? 1 : timeout;
        const int deadline = simClockMs + waitMsec;
        if ( !packets.empty() && packets.front().arrivalMs <= deadline ) {
            simClockMs = packets.front().arrivalMs;
            from.type = NA_IP;
            static_cast<byte *>( data )[ 0 ] = packets.front().kind;
            size = ( maxSize > 0 ) ? 1 : 0;
            packets.pop_front();
            return true;
        }
        simClockMs = deadline;
        size = 0;
        return false;
    }
};

struct TestGame {
    std::function<void()> onRunFrame;
    int runFrameCalls = 0;
    void SetServerInfo( const idDict & ) {}
    void ThrottleUserInfo() {}
    gameReturn_t RunFrame( const usercmd_t * ) {
        ++runFrameCalls;
        if ( onRunFrame ) {
            onRunFrame();
        }
        return {};
    }
};
static TestGame gameStore, *game = &gameStore;

static inline int AsyncServer_NextGameFrameMsec( int gameFrame ) {
    return common->GetUserCmdDeltaMsec( gameFrame + 1 );
}
static inline int AsyncServer_SnapshotFrameInterval() { return 3; }
static inline void AsyncServer_SendFragmentBurst( TestChannel &, TestPort &, int ) {}

/* @SERVER_CONST_AND_HELPERS@ */

struct idAsyncServer {
    bool active = true;
    int realTime = 0;
    int serverTime = 0;
    int localClientNum = -1;
    int gameFrame = 0;
    int gameTime = 0;
    int gameTimeResidual = 0;
    int nextAsyncStatsTime = 0;
    TestPort serverPort;
    serverClient_t clients[ MAX_ASYNC_CLIENTS ]{};
    usercmd_t userCmds[ MAX_USERCMD_BACKUP ][ MAX_ASYNC_CLIENTS ]{};

    std::vector<int> heartbeatTimes;
    std::vector<int> timeoutCheckTimes;
    std::vector<int> queryHandledTimes;
    std::vector<int> emptySendTimes;
    int rconSeenResidual = -1;
    int joinSeenServerTime = -1;
    int joinSeenResidual = -1;
    std::function<bool( byte )> onPacket;

    int UpdateTime( int clamp ) {
        const int time = Sys_Milliseconds();
        const int msec = idMath::ClampInt( 0, clamp, time - realTime );
        realTime = time;
        serverTime += msec;
        return msec;
    }
    int GetNumClients() const {
        int ret = 0;
        for ( int i = 0; i < MAX_ASYNC_CLIENTS; i++ ) {
            if ( clients[ i ].clientState >= SCS_CONNECTED ) {
                ret++;
            }
        }
        return ret;
    }
    int GetNumIdleClients() const { return 0; }
    int GetDelay() const { return gameTimeResidual; }
    int GetOutgoingRate() const { return 0; }
    int GetIncomingRate() const { return 0; }
    int GetClientOutgoingRate( int ) const { return -1; }
    int GetClientIncomingRate( int ) const { return -1; }
    float GetClientOutgoingCompression( int ) const { return 0.0f; }
    float GetClientIncomingCompression( int ) const { return 0.0f; }
    void ProcessConnectionLessMessages() {}
    void MasterHeartbeat() { heartbeatTimes.push_back( serverTime ); }
    void DropClient( int slot, const char * ) { clients[ slot ].clientState = SCS_ZOMBIE; }
    void CheckClientTimeouts() { timeoutCheckTimes.push_back( serverTime ); }
    void ExecuteMapChange() {}
    void SendSyncedCvarsBroadcast( const idDict & ) {}
    void SendUserInfoBroadcast( int, const idDict & ) {}
    void LocalClientInput() {}
    void DuplicateUsercmds( int, int ) {}
    void CountLateUsercmds( int ) {}
    void SendPendingUserInfo( int, int ) {}
    void SendPingToClient( int ) {}
    bool SendSnapshotToClient( int ) { return true; }
    void SendEmptyToClient( int ) { emptySendTimes.push_back( serverTime ); }
    void FlushVoiceMessages() {}
    void UpdateAsyncStatsAvg() {}
    void GetAsyncStatsAvgMsg( idStr & ) {}
    bool ProcessMessage( const netadr_t &, idBitMsg &msg ) {
        const byte kind = ( msg.data != nullptr && msg.size > 0 ) ? msg.data[ 0 ] : 0;
        if ( onPacket ) {
            return onPacket( kind );
        }
        return false;
    }

    bool ShouldPauseEmptyDedicated( void ) const;
    void RunFrame( bool allowBlocking );
};

/* @SERVER_METHODS@ */
'''

SERVER_MAIN = r'''
static void check( bool ok, const char *message ) {
    if ( !ok ) {
        throw std::runtime_error( message );
    }
}

static void resetEnv( idAsyncServer &srv ) {
    simClockMs = 0;
    cvarStore = TestCVarSystem{};
    cvarStore.SetInt( "bot_minPlayers", 0 );
    cvarStore.SetInt( "g_artificialPlayerCount", 0 );
    cvarStore.SetInt( "g_artificialPlayersActive", 0 );
    idAsyncNetwork::serverDedicated.intVal = 1;
    idAsyncNetwork::idleServer.intVal = 0;
    idAsyncNetwork::multiViewDemo.recording = false;
    gameStore = TestGame{};
    srv = idAsyncServer{};
}

int main() {
    try {
        idAsyncServer srv;

        // 1. Empty dedicated server with bots off: pauses on 100 ms waits,
        // advances serverTime and runs housekeeping, runs 0 game frames.
        resetEnv( srv );
        for ( int pass = 0; pass < 50; ++pass ) {
            srv.RunFrame( true );
        }
        check( simClockMs == 5000 && srv.serverTime == 5000, "empty dedicated server clock did not advance 5000 ms" );
        check( gameStore.runFrameCalls == 0 && srv.gameFrame == 0 && srv.gameTime == 0 && srv.gameTimeResidual == 0,
               "empty dedicated server simulated game frames while idle" );
        check( srv.heartbeatTimes.size() == 50 && srv.timeoutCheckTimes.size() == 50,
               "empty dedicated server skipped housekeeping" );
        check( srv.serverPort.blockingTimeouts.size() == 50, "empty dedicated server woke more than once per 100 ms" );
        for ( int t : srv.serverPort.blockingTimeouts ) {
            check( t == DEDICATED_IDLE_PACKET_MSEC, "empty dedicated server did not wait for DEDICATED_IDLE_PACKET_MSEC" );
        }

        // 2. Fresh dedicated map with bot_minPlayers 2:
        // Prey's hhArtificialPlayer bots are game-side entities (GetNumClients() stays 0),
        // so the server must keep ticking on bot_minPlayers > 0 and while g_artificialPlayersActive > 0.
        resetEnv( srv );
        cvarStore.SetInt( "bot_minPlayers", 2 );
        int addBotAtMs = -1;
        int activeBots = 0;
        gameStore.onRunFrame = [&]() {
            const int desired = Max( cvarStore.GetCVarInteger( "bot_minPlayers" ),
                                     cvarStore.GetCVarInteger( "g_artificialPlayerCount" ) );
            if ( activeBots < desired ) {
                if ( addBotAtMs < 0 ) {
                    addBotAtMs = srv.serverTime;
                }
                ++activeBots;
                cvarStore.SetInt( "g_artificialPlayersActive", activeBots );
            } else if ( activeBots > desired ) {
                --activeBots;
                cvarStore.SetInt( "g_artificialPlayersActive", activeBots );
            }
        };
        while ( simClockMs < 100 && activeBots < 2 ) {
            srv.RunFrame( true );
            if ( srv.gameTimeResidual < AsyncServer_NextGameFrameMsec( srv.gameFrame ) ) {
                ++simClockMs;
            }
        }
        check( addBotAtMs >= 16 && addBotAtMs <= 20, "fresh dedicated map with bot_minPlayers 2 did not spawn first bot on first tic" );
        check( activeBots == 2 && srv.GetNumClients() == 0 && !srv.ShouldPauseEmptyDedicated(),
               "active Prey artificial players did not keep dedicated server ticking" );

        // 3. Lowering bot_minPlayers back to 0 on a bot-populated server with 0 humans:
        // g_artificialPlayersActive keeps the server ticking until ReconcileArtificialPlayers()
        // removes every bot, then the server cleanly returns to 100 ms idle waits.
        cvarStore.SetInt( "bot_minPlayers", 0 );
        check( !srv.ShouldPauseEmptyDedicated(), "server paused before active bots were reconciled out" );
        while ( simClockMs < 200 && activeBots > 0 ) {
            srv.RunFrame( true );
            if ( srv.gameTimeResidual < AsyncServer_NextGameFrameMsec( srv.gameFrame ) ) {
                ++simClockMs;
            }
        }
        check( activeBots == 0 && cvarStore.GetCVarInteger( "g_artificialPlayersActive" ) == 0,
               "lowering bot_minPlayers to 0 did not despawn active bots" );
        check( srv.ShouldPauseEmptyDedicated(), "server did not resume idle pause after bots were removed" );
        const int framesBeforePause = gameStore.runFrameCalls;
        srv.serverPort.blockingTimeouts.clear();
        for ( int pass = 0; pass < 5; ++pass ) {
            srv.RunFrame( true );
        }
        check( gameStore.runFrameCalls == framesBeforePause && srv.serverPort.blockingTimeouts.size() == 5,
               "server did not stay paused after bots were removed" );

        // 4. Fresh dedicated map with g_artificialPlayerCount 2 (bot_minPlayers 0):
        // must tick and spawn bots, then enabling g_artificialPlayerCount on an already-empty
        // server must also wake and spawn bots.
        resetEnv( srv );
        for ( int pass = 0; pass < 10; ++pass ) {
            srv.RunFrame( true );
        }
        check( simClockMs == 1000 && gameStore.runFrameCalls == 0, "baseline empty server did not pause" );
        cvarStore.SetInt( "g_artificialPlayerCount", 2 );
        addBotAtMs = -1;
        activeBots = 0;
        gameStore.onRunFrame = [&]() {
            if ( activeBots < cvarStore.GetCVarInteger( "g_artificialPlayerCount" ) ) {
                if ( addBotAtMs < 0 ) {
                    addBotAtMs = srv.serverTime;
                }
                ++activeBots;
                cvarStore.SetInt( "g_artificialPlayersActive", activeBots );
            }
        };
        while ( simClockMs < 1100 && addBotAtMs < 0 ) {
            srv.RunFrame( true );
            if ( srv.gameTimeResidual < AsyncServer_NextGameFrameMsec( srv.gameFrame ) ) {
                ++simClockMs;
            }
        }
        check( addBotAtMs >= 1016 && addBotAtMs <= 1020 && activeBots == 1,
               "enabling g_artificialPlayerCount on an already-empty server did not trigger bot spawn" );

        // 5. RCON enables bot_minPlayers 2 at +80 ms into an idle wait:
        // idle wait is discarded (no 5-frame burst), then the next pass runs 1 frame and spawns a bot.
        resetEnv( srv );
        for ( int pass = 0; pass < 5; ++pass ) {
            srv.RunFrame( true );
        }
        check( simClockMs == 500 && gameStore.runFrameCalls == 0, "pre-rcon idle wait ran frames" );
        srv.serverPort.packets.push_back( { 580, 'R' } );
        srv.onPacket = [&]( byte kind ) -> bool {
            if ( kind == 'R' ) {
                srv.rconSeenResidual = srv.gameTimeResidual;
                cvarStore.SetInt( "bot_minPlayers", 2 );
                return true;
            }
            return false;
        };
        srv.RunFrame( true );
        check( simClockMs == 580 && srv.rconSeenResidual == 0 && srv.gameTimeResidual == 0 && gameStore.runFrameCalls == 0,
               "RCON waking an empty wait leaked idle residual" );
        addBotAtMs = -1;
        gameStore.onRunFrame = [&]() {
            if ( addBotAtMs < 0 ) {
                addBotAtMs = srv.serverTime;
                cvarStore.SetInt( "g_artificialPlayersActive", 1 );
            }
        };
        while ( simClockMs < 650 && addBotAtMs < 0 ) {
            srv.RunFrame( true );
            if ( srv.gameTimeResidual < AsyncServer_NextGameFrameMsec( srv.gameFrame ) ) {
                ++simClockMs;
            }
        }
        check( addBotAtMs >= 596 && addBotAtMs <= 600 && gameStore.runFrameCalls == 1,
               "enabling bot_minPlayers via RCON did not run a single clean frame" );

        // 6. 40 OOB queries spaced 50 ms apart followed by a client join at 2050 ms:
        // housekeeping must keep running every <= 100 ms throughout the query stream,
        // 0 game frames during queries, and the join pass runs 1 frame (not 123).
        resetEnv( srv );
        for ( int q = 1; q <= 40; ++q ) {
            srv.serverPort.packets.push_back( { q * 50, 'Q' } );
        }
        srv.serverPort.packets.push_back( { 2050, 'J' } );
        int framesDuringQueries = 0;
        int joinPassFrames = 0;
        bool joined = false;
        srv.onPacket = [&]( byte kind ) -> bool {
            if ( kind == 'Q' ) {
                srv.queryHandledTimes.push_back( srv.serverTime );
                return false;
            }
            if ( kind == 'J' ) {
                srv.joinSeenServerTime = srv.serverTime;
                srv.joinSeenResidual = srv.gameTimeResidual;
                srv.clients[ 0 ].clientState = SCS_CONNECTED;
                joined = true;
                return false;
            }
            return false;
        };
        while ( !joined ) {
            const int before = gameStore.runFrameCalls;
            srv.RunFrame( true );
            if ( !joined ) {
                framesDuringQueries += ( gameStore.runFrameCalls - before );
            } else {
                joinPassFrames = gameStore.runFrameCalls - before;
            }
        }
        check( srv.queryHandledTimes.size() == 40, "not all 40 queries were answered" );
        for ( int q = 0; q < 40; ++q ) {
            check( srv.queryHandledTimes[ q ] == ( q + 1 ) * 50, "query was not answered immediately on arrival" );
        }
        check( framesDuringQueries == 0, "queries on an empty server triggered game simulation" );
        int heartbeatsBeforeJoin = 0;
        int timeoutsBeforeJoin = 0;
        int prevHb = 0;
        for ( int t : srv.heartbeatTimes ) {
            if ( t <= 2000 ) {
                check( t - prevHb <= DEDICATED_IDLE_PACKET_MSEC, "MasterHeartbeat was deferred past 100 ms under continuous queries" );
                prevHb = t;
                ++heartbeatsBeforeJoin;
            }
        }
        int prevTo = 0;
        for ( int t : srv.timeoutCheckTimes ) {
            if ( t <= 2000 ) {
                check( t - prevTo <= DEDICATED_IDLE_PACKET_MSEC, "CheckClientTimeouts was deferred past 100 ms under continuous queries" );
                prevTo = t;
                ++timeoutsBeforeJoin;
            }
        }
        check( heartbeatsBeforeJoin >= 20 && timeoutsBeforeJoin >= 20,
               "housekeeping did not run regularly across 40 queries spaced 50 ms apart" );
        check( srv.joinSeenServerTime == 2050 && srv.joinSeenResidual == 0,
               "join after query stream did not see updated serverTime with discarded idle residual" );
        check( joinPassFrames == 1, "join after 2000 ms of queries fast-forwarded multiple game frames" );

        // 7. Join 90 ms into a 100 ms empty wait:
        // idle wait must be discarded before ProcessMessage moves client to SCS_CONNECTED,
        // running 1 game frame (not 5).
        resetEnv( srv );
        srv.serverPort.packets.push_back( { 90, 'J' } );
        srv.onPacket = [&]( byte kind ) -> bool {
            if ( kind == 'J' ) {
                srv.joinSeenServerTime = srv.serverTime;
                srv.joinSeenResidual = srv.gameTimeResidual;
                srv.clients[ 0 ].clientState = SCS_CONNECTED;
            }
            return false;
        };
        srv.RunFrame( true );
        check( srv.joinSeenServerTime == 90 && srv.joinSeenResidual == 0,
               "join 90 ms into empty wait did not discard idle time before ProcessMessage" );
        check( gameStore.runFrameCalls == 1, "join 90 ms into empty wait ran catch-up game frames" );

        // 8. Last client disconnects mid-pass:
        // exits immediately for housekeeping and final sends without sleeping 100 ms,
        // runs 0 empty game frames, then idles on 100 ms waits while SCS_ZOMBIE expires.
        resetEnv( srv );
        srv.clients[ 0 ].clientState = SCS_INGAME;
        srv.serverPort.packets.push_back( { 5, 'D' } );
        srv.onPacket = [&]( byte kind ) -> bool {
            if ( kind == 'D' ) {
                srv.clients[ 0 ].clientState = SCS_ZOMBIE;
            }
            return false;
        };
        srv.RunFrame( true );
        check( simClockMs == 5 && srv.heartbeatTimes.size() == 1 && srv.heartbeatTimes[ 0 ] == 5,
               "disconnect pass stalled before running housekeeping" );
        check( srv.emptySendTimes.size() == 1 && srv.emptySendTimes[ 0 ] == 5,
               "disconnect pass did not flush final sends for zombie slot" );
        check( gameStore.runFrameCalls == 0 && srv.gameTimeResidual == 0,
               "disconnect pass simulated empty game frames" );
        srv.serverPort.blockingTimeouts.clear();
        srv.RunFrame( true );
        check( simClockMs == 105 && srv.serverPort.blockingTimeouts.size() == 1 &&
               srv.serverPort.blockingTimeouts[ 0 ] == DEDICATED_IDLE_PACKET_MSEC && gameStore.runFrameCalls == 0,
               "post-disconnect pass with zombie client did not enter idle wait" );

        // 9. Guardrails that keep an empty server ticking:
        // SCS_PUREWAIT, bot_minPlayers, g_artificialPlayerCount, g_artificialPlayersActive,
        // MVD recording, and listen server.
        resetEnv( srv );
        check( srv.ShouldPauseEmptyDedicated(), "baseline empty dedicated server should pause" );
        srv.clients[ 0 ].clientState = SCS_PUREWAIT;
        check( !srv.ShouldPauseEmptyDedicated(), "SCS_PUREWAIT client must not pause server" );
        srv.clients[ 0 ].clientState = SCS_FREE;
        cvarStore.SetInt( "bot_minPlayers", 1 );
        check( !srv.ShouldPauseEmptyDedicated(), "bot_minPlayers > 0 must not pause server" );
        cvarStore.SetInt( "bot_minPlayers", 0 );
        cvarStore.SetInt( "g_artificialPlayerCount", 1 );
        check( !srv.ShouldPauseEmptyDedicated(), "g_artificialPlayerCount > 0 must not pause server" );
        cvarStore.SetInt( "g_artificialPlayerCount", 0 );
        cvarStore.SetInt( "g_artificialPlayersActive", 1 );
        check( !srv.ShouldPauseEmptyDedicated(), "active artificial players must not pause server" );
        cvarStore.SetInt( "g_artificialPlayersActive", 0 );
        idAsyncNetwork::multiViewDemo.recording = true;
        check( !srv.ShouldPauseEmptyDedicated(), "active MVD recording must not pause server" );
        idAsyncNetwork::multiViewDemo.recording = false;
        idAsyncNetwork::serverDedicated.intVal = 0;
        check( !srv.ShouldPauseEmptyDedicated(), "listen server must never use empty dedicated pause" );

        std::puts( "dedicated empty idle server loop: PASS" );
        return 0;
    } catch ( const std::exception &e ) {
        std::fprintf( stderr, "FAIL: %s\n", e.what() );
        return 1;
    }
}
'''


TIMER_SUPPORT = r'''
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <vector>

static void require( bool ok, const char *message ) {
    if ( !ok ) {
        throw std::runtime_error( message );
    }
}

static int simNow = 0;
static int com_ticNumber = 0;
static int events = 0;
static bool com_shuttingDown = false;
static bool lastTicMsecValid = false;
static bool smoothSlow = false;
static bool stopRequested = false;
static int stopAtNow = 0;
static double lastTicMsec = 0.0;
static std::vector<unsigned> recordedSleeps;

static int Sys_Milliseconds() { return simNow; }
struct Cvar {
    float value = 1.0f;
    bool GetBool() const { return value != 0.0f; }
    float GetFloat() const { return value; }
};
static Cvar com_preciseTic{ 1.0f };
static Cvar com_timescale{ 1.0f };
static std::atomic<float> openQ4_gameTimeScale{ 1.0f };
static bool openQ4_ShouldUseSmoothSingleplayerSlowTime( float ) { return smoothSlow; }

struct idCommonLocal {
    void Async();
    void SingleAsyncTic() { ++com_ticNumber; }
    int GetUserCmdMsecNumerator() const { return 1000; }
    int GetUserCmdMsecDenominator() const { return 60; }
    /* @USERCMD_INTERVAL@ */
};
static idCommonLocal commonValue;
static idCommonLocal *common = &commonValue;

static constexpr int TRIGGER_EVENT_ONE = 1;
static void Sys_TriggerEvent( int event ) {
    require( event == TRIGGER_EVENT_ONE, "wrong trigger event" );
    ++events;
}
static bool Sys_IsCurrentThreadStopRequested() {
    return stopRequested || ( stopAtNow > 0 && simNow >= stopAtNow );
}
static int TestUsleep( unsigned usec ) {
    require( usec >= 1000u && usec <= 50000u, "async thread sleep out of [1ms, 50ms] bounds" );
    recordedSleeps.push_back( usec );
    simNow += static_cast<int>( usec / 1000u );
    return 0;
}
#define usleep TestUsleep

/* @TIMER_FUNCTIONS@ */
'''

TIMER_MAIN = r'''
static void resetTimer( float scale = 1.0f, bool smooth = false ) {
    simNow = 0;
    com_ticNumber = 0;
    events = 0;
    com_shuttingDown = false;
    lastTicMsecValid = false;
    smoothSlow = smooth;
    stopRequested = false;
    stopAtNow = 0;
    lastTicMsec = 0.0;
    com_preciseTic.value = 1.0f;
    com_timescale.value = scale;
    openQ4_gameTimeScale.store( 1.0f );
    recordedSleeps.clear();
}

int main() {
    try {
        // 1. Linux Sys_AsyncThread over 1000 ms at 60 Hz hits 60 tics with far fewer than 1000 wakes.
        resetTimer();
        stopAtNow = 1000;
        Sys_AsyncThread();
        require( com_ticNumber >= 59 && com_ticNumber <= 61, "60 Hz async thread drifted off cadence" );
        require( events == com_ticNumber, "wake event count did not match tic count" );
        require( recordedSleeps.size() < 250, "async thread is still polling every millisecond" );

        // 2. com_preciseTic 0 retains the historical 1 ms poll (one tic per wake).
        resetTimer();
        com_preciseTic.value = 0.0f;
        stopAtNow = 20;
        Sys_AsyncThread();
        // The 20th sleep reaches stopAtNow and triggers the post-sleep stop check before Async().
        require( recordedSleeps.size() == 20 && com_ticNumber == 19, "com_preciseTic 0 did not keep 1 ms poll" );
        for ( unsigned us : recordedSleeps ) {
            require( us == 1000u, "com_preciseTic 0 slept longer than 1 ms" );
        }

        // 3. Wrap boundary (Clang UBSan float-cast-overflow regression) and resumption.
        resetTimer();
        lastTicMsecValid = true;
        lastTicMsec = static_cast<double>( INT_MAX - 5 );
        simNow = INT_MIN;
        require( openQ4_GetAsyncThreadSleepMsec() == 1, "wrap boundary did not return 1 ms" );
        common->Async();
        require( com_ticNumber >= 1, "Async() did not recover at wrap boundary" );
        require( openQ4_GetAsyncThreadSleepMsec() == 15, "60 Hz sleep did not resume after wrap" );

        // 4. Slow timescale cap applied in floating point before int cast (extreme slow & degenerate).
        resetTimer( 1e-30f, false );
        lastTicMsecValid = true;
        lastTicMsec = 1000.0;
        simNow = 1000;
        require( openQ4_GetAsyncThreadSleepMsec() == 50, "extreme slow timescale was not capped before int cast" );
        for ( float bad : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() } ) {
            resetTimer( bad, false );
            lastTicMsecValid = true;
            lastTicMsec = 1000.0;
            simNow = 1000;
            const int s = openQ4_GetAsyncThreadSleepMsec();
            require( s >= 1 && s <= 50, "degenerate timescale produced out-of-range sleep" );
        }

        std::puts( "posix async thread sleep pacing: PASS" );
        return 0;
    } catch ( const std::exception &e ) {
        std::fprintf( stderr, "FAIL: %s\n", e.what() );
        return 1;
    }
}
'''


def strip_comments(text: str) -> str:
    return re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)


def verify_static_wiring() -> None:
    common_h = (ROOT / "src/framework/Common.h").read_text(encoding="utf-8")
    require("int openQ4_GetAsyncThreadSleepMsec( void );" in common_h, "Common.h must declare openQ4_GetAsyncThreadSleepMsec")

    for rel in ("src/sys/linux/main.cpp", "src/sys/macos/macos_compat.mm"):
        body = function_body(strip_comments((ROOT / rel).read_text(encoding="utf-8")), "void Sys_AsyncThread(")
        require("usleep( openQ4_GetAsyncThreadSleepMsec() * 1000 );" in body, f"{rel} Sys_AsyncThread must use openQ4_GetAsyncThreadSleepMsec()")

    game_local = strip_comments((ROOT / "src/game/Game_local.cpp").read_text(encoding="utf-8"))
    require('idCVar g_artificialPlayersActive( "g_artificialPlayersActive", "0", CVAR_GAME | CVAR_INTEGER | CVAR_NOCHEAT | CVAR_ROM,' in game_local,
            "Game_local.cpp must declare internal g_artificialPlayersActive")
    for sig in (
        "void idGameLocal::Shutdown(",
        "void idGameLocal::InitFromNewMap(",
        "void idGameLocal::MapClear(",
        "bool idGameLocal::SpawnArtificialPlayer(",
        "void idGameLocal::ReconcileArtificialPlayers(",
    ):
        require("SyncActiveArtificialPlayers();" in function_body(game_local, sig),
                f"{sig} must keep g_artificialPlayersActive in sync")

    game_network = strip_comments((ROOT / "src/game/Game_network.cpp").read_text(encoding="utf-8"))
    for sig in (
        "void idGameLocal::ServerClientConnect(",
        "void idGameLocal::ServerClientDisconnect(",
    ):
        require("SyncActiveArtificialPlayers();" in function_body(game_network, sig),
                f"{sig} must keep g_artificialPlayersActive in sync")


def build_server_source() -> str:
    server = (ROOT / "src/framework/async/AsyncServer.cpp").read_text(encoding="utf-8")
    idle_const = re.search(r"^const int DEDICATED_IDLE_PACKET_MSEC\s*=\s*\d+;", server, re.M)
    require(idle_const is not None, "Missing DEDICATED_IDLE_PACKET_MSEC in AsyncServer.cpp")
    elapsed_fn = function_body(server, "static ID_INLINE std::uint32_t AsyncServer_Elapsed(")
    should_pause = function_body(server, "bool idAsyncServer::ShouldPauseEmptyDedicated(")
    run_frame = function_body(server, "void idAsyncServer::RunFrame(")
    return (
        SERVER_SUPPORT
        .replace("/* @SERVER_CONST_AND_HELPERS@ */", idle_const.group(0) + "\n\n" + elapsed_fn)
        .replace("/* @SERVER_METHODS@ */", should_pause + "\n\n" + run_frame)
        + SERVER_MAIN
    )


def build_timer_source() -> str:
    common_cpp = (ROOT / "src/framework/Common.cpp").read_text(encoding="utf-8")
    common_h = (ROOT / "src/framework/Common.h").read_text(encoding="utf-8")
    linux_main = (ROOT / "src/sys/linux/main.cpp").read_text(encoding="utf-8")
    interval = definition(common_h, "GetUserCmdMsecFloat")
    funcs = "\n\n".join((
        function_body(common_cpp, "void idCommonLocal::Async("),
        function_body(common_cpp, "int openQ4_GetAsyncThreadSleepMsec("),
        function_body(linux_main, "void Sys_AsyncThread("),
    ))
    return (
        TIMER_SUPPORT
        .replace("/* @USERCMD_INTERVAL@ */", interval)
        .replace("/* @TIMER_FUNCTIONS@ */", funcs)
        + TIMER_MAIN
    )


def run_cpp(compiler: str | None, directory: Path, name: str, source: str) -> None:
    cpp = directory / f"{name}.cpp"
    exe = directory / (f"{name}.exe" if os.name == "nt" else name)
    cpp.write_text(source, encoding="utf-8")
    if compiler is not None:
        subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True, timeout=60)
        subprocess.run([str(exe)], check=True, timeout=30)
        if sys.platform != "win32":
            ub_exe = directory / f"{name}_ubsan"
            probe = subprocess.run(
                [compiler, "-std=c++17", "-fsanitize=undefined", "-fno-sanitize-recover=all", str(cpp), "-o", str(ub_exe)],
                capture_output=True,
                text=True,
                timeout=60,
            )
            if probe.returncode == 0:
                subprocess.run([str(ub_exe)], check=True, timeout=30)
    else:
        devcmd = ROOT / "tools/build/openpr06_devcmd.cmd"
        cmd = directory / f"build_{name}.cmd"
        cmd.write_text(
            f'@echo off\r\ncall "{devcmd}" >nul || exit /b 1\r\n'
            f'cl /nologo /std:c++17 /EHsc /W4 /WX "{cpp}" /Fe:"{exe}" || exit /b 1\r\n',
            encoding="ascii",
        )
        subprocess.run(["cmd.exe", "/c", str(cmd)], check=True, timeout=120)
        subprocess.run([str(exe)], check=True, timeout=30)


def main() -> int:
    verify_static_wiring()
    compiler = next((p for name in ("clang++", "g++", "c++") if (p := shutil.which(name))), None)
    if compiler is None and os.name != "nt":
        raise RuntimeError("a C++17 compiler is required")
    temp = ROOT / ".tmp"
    temp.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="dedicated-idle-", dir=temp) as directory:
        path = Path(directory)
        run_cpp(compiler, path, "server_idle", build_server_source())
        run_cpp(compiler, path, "async_timer", build_timer_source())
    print("async_dedicated_idle_contract: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
