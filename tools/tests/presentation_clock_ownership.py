#!/usr/bin/env python3
"""Execute production scheduler methods and SP/MP/network timestamp boundaries."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def definition(text, name):
    match = re.search(r'\b(?:int|float)\s+' + re.escape(name) + r'\([^;{}]*\)\s*const\s*\{', text)
    if not match:
        raise RuntimeError('Missing production clock definition: ' + name)
    start = text.index('{', match.start())
    depth = 1
    end = start + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[match.start():end]


def main():
    import os
    compiler = next((shutil.which(c) for c in ('clang++', 'g++', 'c++') if shutil.which(c)), None)
    use_msvc = compiler is None and os.name == 'nt'
    if not compiler and not use_msvc:
        raise RuntimeError('Executable clock coverage requires a C++ compiler')
    header = (ROOT / 'src/framework/Common.h').read_text(encoding='utf-8')
    common = (ROOT / 'src/framework/Common.cpp').read_text(encoding='utf-8')
    usercmd = (ROOT / 'src/framework/UsercmdGen.h').read_text(encoding='utf-8')
    constants = '\n'.join(re.findall(r'const int USERCMD_(?:HZ|MSEC)\s*=.*?;', usercmd))
    assert len(constants.splitlines()) == 2
    methods = '\n'.join(definition(header, name) for name in (
        'GetUserCmdTime', 'GetUserCmdDeltaMsec', 'GetUserCmdMsecNumerator', 'GetUserCmdMsecDenominator'))
    methods += '\n' + '\n'.join(definition(common, 'idCommonLocal::' + name).replace('idCommonLocal::', '')
                                 for name in ('GetUserCmdHz', 'GetUserCmdMSec'))
    # Prey's unified game module runs hhGameLocal::RunFrame in src/Prey/prey_game.cpp;
    # the async server stamps gameTime = gameFrame * common->GetUserCmdMSec().
    game = (ROOT / 'src/Prey/prey_game.cpp').read_text(encoding='utf-8')
    server = (ROOT / 'src/framework/async/AsyncServer.cpp').read_text(encoding='utf-8')
    run_frame = game[game.index('gameReturn_t hhGameLocal::RunFrame('):]
    run_frame = run_frame[run_frame.index('} else do {'):]
    frame_step = re.match(r'\} else do \{\s*(// update the game time\s*framenum\+\+;\s*previousTime = time;\s*time \+= msec;\s*realClientTime = time;)', run_frame, re.S).group(1)
    network_step = re.search(r'gameTime = gameFrame \* common->GetUserCmdMSec\(\);', server).group()
    source = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
CHECK_CONSTANTS
struct Common { CHECK_METHODS
  int warnings=0; template<class... A> void Warning(const char*, A...) { ++warnings; } };
static Common owner; static Common *common=&owner;
struct gameReturn_t { int sessionCommand; };
struct Game { int time=0, previousTime=0, realClientTime=0, msec=16, framenum=0;
  gameReturn_t Frame() { gameReturn_t ret{1}; FRAME_STEP return ret; } };
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while(0)
int main() {
  Game sp, mp;
  CHECK(owner.GetUserCmdTime(-1)==0 && owner.GetUserCmdTime(0)==0);
  CHECK(owner.GetUserCmdMSec()==16 && owner.GetUserCmdHz()==60);
  for(int gameFrame=1;gameFrame<=1000000;++gameFrame) {
    CHECK(sp.Frame().sessionCommand==1 && mp.Frame().sessionCommand==1);
    int gameTime; NETWORK_STEP
    CHECK(gameTime==sp.time && gameTime==mp.time && gameTime==gameFrame*16);
    CHECK(sp.msec==16 && mp.msec==16 && sp.framenum==gameFrame && mp.framenum==gameFrame);
    CHECK(owner.GetUserCmdTime(gameFrame)==static_cast<long long>(gameFrame)*1000/60);
    const int delta=owner.GetUserCmdDeltaMsec(gameFrame); CHECK(delta==16 || delta==17);
  }
  CHECK(owner.warnings==0);
  sp.msec=8; const int before=sp.time; sp.Frame(); CHECK(sp.time==before+8 && sp.realClientTime==before+8);
  std::puts("production scheduler/Prey/network clocks: one million ticks agree");
}
'''
    for marker, value in [('CHECK_CONSTANTS', constants), ('CHECK_METHODS', methods),
                          ('FRAME_STEP', frame_step), ('NETWORK_STEP', network_step)]:
        source = source.replace(marker, value)
    temporary = ROOT / '.tmp/clock-ownership'
    temporary.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=temporary) as directory:
        path = Path(directory)
        cpp_file = path / 'clock.cpp'
        cpp_file.write_text(source, encoding='utf-8')
        executable = path / ('clock.exe' if os.name == 'nt' else 'clock')
        if use_msvc:
            cmd = path / 'build.cmd'
            devcmd = ROOT / 'tools/build/openpr06_devcmd.cmd'
            cmd.write_text(
                f'@echo off\ncall "{devcmd}"\nif errorlevel 1 exit /b 1\n'
                + subprocess.list2cmdline(['cl', '/nologo', '/std:c++17', '/O2', '/EHsc',
                                           str(cpp_file), f'/Fo:{path / "clock.obj"}', f'/Fe:{executable}']) + '\n',
                encoding='utf-8',
            )
            subprocess.run(['cmd', '/d', '/c', str(cmd)], cwd=ROOT, check=True)
        else:
            subprocess.run([compiler, '-std=c++17', '-O2', str(cpp_file), '-o', str(executable)],
                           cwd=ROOT, check=True)
        subprocess.run([str(executable)], cwd=ROOT, check=True)


if __name__ == '__main__':
    main()
