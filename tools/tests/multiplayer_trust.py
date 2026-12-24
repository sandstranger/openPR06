#!/usr/bin/env python3
"""Exercise settings persistence, connection lifetime and multiplayer content policy offline."""

from pathlib import Path
import os
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def read(name):
    return (ROOT / name).read_text(encoding="utf-8")


def method(text, signature):
    start = text.index(signature)
    return text[start:text.index("\n}", start) + 2]


def before(text, first, second):
    assert text.index(first) < text.index(second), (first, second)


def source_checks():
    cvars = read("src/framework/CVarSystem.cpp")
    setter = method(cvars, "bool idCVarSystemLocal::SetCVarsFromDictByFlags(")
    before(setter, "ValidValue(", "InternalServerSetString(")
    if "void idCVarSystemLocal::WriteFlaggedVariablesFiltered(" in cvars:
        writer = method(cvars, "void idCVarSystemLocal::WriteFlaggedVariablesFiltered(")
        before(writer, "cvar->ArchiveValue()", "oq4config::WriteSetting(")
    server = read("src/framework/async/AsyncServer.cpp")
    send = method(server, "void idAsyncServer::SendReliableMessage(")
    assert "DropClient(" not in send
    before(send, "ClearReliableMessages()", "dropPending =")
    drain = method(server, "void idAsyncServer::RunFrame(")
    before(drain, "dropPending = false", "DropClient( slot,")
    for name in ("ClearClient", "InitClient", "DropClient"):
        assert "dropPending = false" in method(server, f"void idAsyncServer::{name}(")

    client = read("src/framework/async/AsyncClient.cpp")
    for name in ("Clear", "DisconnectFromServer", "Shutdown", "ProcessConnectResponseMessage"):
        assert "ForgetJoinPassword();" in method(client, f"void idAsyncClient::{name}(")
    assert 'SetCVarString( "password", retpass' not in client
    fs = read("src/framework/FileSystem.cpp")
    assert "FSFLAG_COMMAND_SOURCE" in method(fs, "idFile *FS_OpenCommandFile(")
    assert "!search->pack->trustedCommands" in fs
    assert "pack->trustedCommands = true;" in method(fs, "bool idFileSystemLocal::ValidateOpenQ4Paks(")
    execute = method(read("src/framework/CmdSystem.cpp"), "void idCmdSystemLocal::Exec_f(")
    before(execute, "FS_OpenCommandFile(", "file->Read(")
    assert "fileSystem->ReadFile(" not in execute
    gui = read("src/ui/GuiScript.cpp")
    before(method(gui, "void Script_ConsoleCmd("), "FS_AllowGuiCommands(", "BufferCommandText(")
    assert "FS_AllowGuiCommands( src->GetFileName()" in gui
    for path in ("src/renderer/RendererGLModule.cpp", "src/sys/win32/win_qgl.cpp"):
        assert 'LoadLibraryExW( L"opengl32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32 )' in read(path)
    capture = read("src/framework/VideoCapture.cpp")
    assert "com_videoFFmpeg.GetString()" not in capture
    assert capture.count("VideoEncoder_FindFFmpeg( Com_LaunchFFmpeg()") == 2
    program = method(read("src/framework/VideoEncoder.cpp"), "static bool VideoEncoder_IsProgram(")
    before(program, "GetDriveTypeW", "GetFileAttributesW")
    assert 'L"ffmpeg.exe"' in program and '!= "ffmpeg"' in program
    game = "src/game/"
    network = read(game + "Game_network.cpp")
    snapshot = method(network, "void idGameLocal::ClientReadSnapshot(")
    before(snapshot, "typeInfo->IsType( idPlayer::Type ) != ( i < MAX_CLIENTS )", "delete ent;")
    before(snapshot, 'GetString( "spawnclass" )', "delete ent;")
    deletion = network.split("case GAME_RELIABLE_MESSAGE_DELETE_ENT: {", 1)[1]
    before(deletion, "ENTITYNUM_WORLD", "delete entPtr")
    teleporter = method(read(game + "Misc.cpp"), "bool idPlayerStart::ClientReceiveEvent(")
    before(teleporter, "msg.IsReadOverflowed()", "gameLocal.entities[entityNumber]")
    mp = read(game + "MultiplayerGame.cpp")
    assert "ServerStartVote( clientNum, voteIndex, canonicalPath.c_str() );" in mp


SUPPORT = r"""
#include "src/framework/ConfigSafety.h"
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define ID_DEDICATED 1
#define ID_TYPEINFO 1
#define ID_ALLOW_CHEATS 0
enum { CVAR_ARCHIVE=1, CVAR_PRIVATE=2, CVAR_CASE_SENSITIVE=4, CVAR_CHEAT=8, CVAR_INIT=16, CVAR_ROM=32 };
struct idStr : std::string {
    using std::string::string;
    using std::string::operator=;
    int Cmp(const char *s) const { return compare(s); }
    int Icmp(const char *s) const { return compare(s); }
    void Clear() { clear(); }
    operator const char *() const { return c_str(); }
    static void Copynz(char *dst, const char *src, size_t n) { std::snprintf(dst, n, "%s", src); }
};
struct idFile {
    std::string bytes;
    void Printf(const char *format, ...) {
        char text[512];
        va_list args;
        va_start(args,format);
        std::vsnprintf(text,sizeof(text),format,args);
        va_end(args);
        bytes += text;
    }
};
namespace openq4 {
    namespace CVarAssignmentCapture { void Record(const char *) {} }
    void NativeInputBeforeInputBlockerChange() {}
}
namespace idCrypto { void SecureZero(void *ptr,size_t size) { std::memset(ptr,0,size); } }
namespace idAsyncNetwork { bool AreCheatsEnabled() { return false; } }
struct Session { bool IsMultiplayer() const { return false; } } *session = nullptr;
struct Console { void Printf(const char*, ...) {} } console, *common = &console;
void CVar_AssignString(idStr &out,const char *s,bool) { out = s; }
struct idInternalCVar {
    idStr nameString="choice", valueString="local", resetString="default", localValue;
    const char *value = valueString.c_str();
    int flags = CVAR_ARCHIVE;
    bool remoteOverride = false;
    int GetFlags() const { return flags; }
    const char *GetName() const { return nameString.c_str(); }
    const char *GetString() const { return valueString.c_str(); }
    void UpdateValue() {}
    void SetModified() {}
    void Set(const char *, bool, bool);
    @ARCHIVE@
};
struct Variables : std::vector<idInternalCVar *> { int Num() const { return (int)size(); } };
struct idCVarSystemLocal {
    Variables cvars;
    int modified=0;
    std::string supplied;
    void SetModifiedFlags(int bits) { modified |= bits; }
    const char *GetCVarString(const char *) { return supplied.c_str(); }
    void SetCVarString(const char *, const char *s) { supplied=s; }
    void WriteFlaggedVariables(int, const char *, idFile *) const;
} registry, *cvarSystem=&registry;
@SET@
@WRITE@
struct Endpoint { int host,port; };
bool AsyncClient_SameEndpoint(Endpoint a, Endpoint b) { return a.host==b.host && a.port==b.port; }
struct Packet {
    std::string text;
    void WriteString(const char *s, int) { text=s; }
};
struct idAsyncClient {
    char joinPassword[32]={};
    Endpoint joinPasswordAddress={}, serverAddress={1,100};
    void ForgetJoinPassword();
    void connect(Endpoint adr) {
        ForgetJoinPassword();
        serverAddress = adr;
        @CLAIM@
    }
    std::string attempt() {
        Packet msg;
        @PASSWORD@
        return msg.text;
    }
};
@FORGET@


constexpr int MAX_ASYNC_CLIENTS=3, SCS_ZOMBIE=1;
struct Slot { bool dropPending; int clientState; };
struct Server {
    Slot clients[MAX_ASYNC_CLIENTS]={{true,2},{true,SCS_ZOMBIE},{false,2}};
    int drops=0;
    void DropClient(int slot, const char *) {
        assert(slot==0 && !clients[slot].dropPending);
        ++drops;
    }
    void drain() {
        @DRAIN@
    }
};

constexpr int GENTITYNUM_BITS_PLUSCENT = 3;
struct idTypeInfo { int kind; };
struct idEntity {
    int kind;
    bool IsType(const idTypeInfo &type) const { return kind == type.kind; }
};
struct Weapon { static constexpr idTypeInfo Type{1}; };
idEntity actor{0}, weapon{1};
idEntity *slots[8] = {&actor, &weapon};
int openPR06_GetSpawnId(int) { return 1; }
idEntity *openPR06_GetEntity(int index) { return slots[index]; }
@CLASS@
template<class type> struct idEntityPtr {
    int spawnId = 0;
    bool SetSpawnId(int id);
};
#define ID_INLINE inline
template<class type>
@SPAWN@

void checkEntities() {
    idEntityPtr<Weapon> ref;
    assert(ref.SetSpawnId(9));
    assert(!ref.SetSpawnId(8) && ref.spawnId == 9);   // wrong class
    assert(!ref.SetSpawnId(10) && ref.spawnId == 9);  // empty slot
    assert(!ref.SetSpawnId(17) && ref.spawnId == 9);  // stale generation
}

int main() {
    Server server;
    server.drain();
    server.drain();
    assert(server.drops==1 && !server.clients[1].dropPending);
    checkEntities();
    idInternalCVar setting;
    registry.cvars.push_back(&setting);
    const auto save = [&] {
        idFile file;
        registry.WriteFlaggedVariables(CVAR_ARCHIVE,"seta",&file);
        return file.bytes;
    };
    const auto original=save();
    assert(original=="seta choice \"local\"\n");
    for (const char *bad : {"a\rb","a\nb","a\"b","a\tb","a\x7f"}) {
        setting.Set(bad,true,true);
        assert(setting.valueString=="local" && save()==original);
        setting.Set(bad,true,false);
        assert(save().empty());
        setting.Set("local",true,false);
    }
    registry.modified=0;
    setting.Set("temporary",true,true);
    setting.Set("updated",true,true);
    assert(setting.valueString=="updated" && !(registry.modified&CVAR_ARCHIVE));
    assert(save()==original);
    setting.Set("updated",true,false);
    assert(save()=="seta choice \"updated\"\n");
    setting.Set("user path\\file;keep",true,false);
    assert(save()=="seta choice \"user path\\file;keep\"\n" && (registry.modified&CVAR_ARCHIVE));
    setting.nameString="invalid name";
    assert(save().empty());
    setting.nameString="choice";
    setting.flags |= CVAR_PRIVATE;
    assert(save().empty());
    idAsyncClient client;
    registry.supplied="cancelled";
    client.connect({1, 100});
    client.connect({2, 200});
    assert(client.attempt().empty());
    registry.supplied="test";
    client.connect({1, 100});
    assert(client.attempt()=="test" && registry.supplied.empty());
    assert(client.attempt()=="test");
    ++client.serverAddress.port;
    assert(client.attempt().empty());
    registry.supplied="next";
    client.connect({1, 101});
    assert(client.attempt()=="next");
    ++client.serverAddress.host;
    assert(client.attempt().empty());
    registry.supplied="retry";
    client.connect({1, 101});
    assert(client.attempt()=="retry");
    client.ForgetJoinPassword();
    assert(client.attempt().empty());
}
"""


def exercise():
    cvars = read("src/framework/CVarSystem.cpp")
    client = read("src/framework/async/AsyncClient.cpp")
    setup = method(client, "void idAsyncClient::SetupConnection(")
    end = "msg.WriteString( joinPassword, -1 );"
    source = SUPPORT.replace("@SET@", method(cvars, "void idInternalCVar::Set("))
    source = source.replace("@ARCHIVE@", next(line.strip() for line in cvars.splitlines() if "ArchiveValue() const" in line))
    source = source.replace("@WRITE@", method(cvars, "void idCVarSystemLocal::WriteFlaggedVariables("))
    source = source.replace("@FORGET@", method(client, "void idAsyncClient::ForgetJoinPassword("))
    connect = method(client, "void idAsyncClient::ConnectToServer( const netadr_t adr )")
    source = source.replace("@CLAIM@", connect[connect.index("const char *provided"):connect.index("// A numeric address")])
    source = source.replace("@PASSWORD@", setup[setup.index("if ( joinPassword[0]"):setup.index(end)+len(end)])
    server = read("src/framework/async/AsyncServer.cpp")
    frame = method(server, "void idAsyncServer::RunFrame(")
    first = frame.rindex("for ( int slot =", 0, frame.index("dropPending"))
    source = source.replace("@DRAIN@", frame[first:frame.index("CheckClientTimeouts();", first)])
    game = "src/game/"
    source = source.replace("@CLASS@", method(read(game+"Game_local.cpp"), "bool openPR06_EntityIsType("))
    source = source.replace("@SPAWN@", method(read(game+"Game_local.h"), "ID_INLINE bool idEntityPtr<type>::SetSpawnId("))
    compiler = next((shutil.which(name) for name in ("clang++", "g++", "c++") if shutil.which(name)), None)
    if not compiler:
        raise RuntimeError("A C++17 compiler is required")
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="trust-") as folder:
        cpp = Path(folder) / "settings.cpp"
        binary = cpp.with_suffix(".exe")
        cpp.write_text(source, encoding="utf-8")
        env = dict(os.environ, TMPDIR=folder, TMP=folder, TEMP=folder)
        subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-I", str(ROOT), str(cpp), "-o", str(binary)],
                       env=env, check=True)
        subprocess.run([str(binary)], env=env, check=True)


if __name__ == "__main__":
    source_checks()
    exercise()
    print("multiplayer_trust: ok")
