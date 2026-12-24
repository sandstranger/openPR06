#!/usr/bin/env python3
"""Contract and standalone C++ behavioral tests for MultiPrey map cycling,
map database, player queue (mymap), and end-of-match 3-arena pick voting."""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

TEST_DRIVER = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "src/idlib/MapCycle.h"
#include "src/game/MpMapDatabase.h"

static void TestMapCycle(void) {
    mpMapCycle cycle;
    cycle.SetTitle("Prey Friday Night");
    assert(strcmp(cycle.Title(), "Prey Friday Night") == 0);

    // Map token normalization strips maps/ and .map and normalizes slashes.
    char tok[MP_MAPCYCLE_TOKEN_BYTES];
    assert(mpMapCycle::NormalizeMapToken("maps\\game\\dmroadhouse.map", tok));
    assert(strcmp(tok, "game/dmroadhouse") == 0);
    assert(!mpMapCycle::NormalizeMapToken("../evil", tok));
    assert(!mpMapCycle::NormalizeMapToken("game/dmsphere.m;ap", tok));
    assert(!mpMapCycle::NormalizeMapToken("game/dmsphere.map\n", tok));
    assert(!mpMapCycle::NormalizeMapToken("game/dmsphere.ma\"p", tok));

    // Slug sanitization blocks reserved Windows device names.
    char slug[MP_MAPCYCLE_NAME_BYTES];
    assert(mpMapCycle::SanitizeSlug("Gravity & Portals!", slug));
    assert(strcmp(slug, "gravity_portals") == 0);
    assert(!mpMapCycle::SanitizeSlug("CON", slug));

    mpMapCycleEntry e1;
    e1.Clear();
    assert(mpMapCycle::NormalizeMapToken("game/dmroadhouse", e1.map));
    strcpy(e1.gameType, "deathmatch");
    e1.scoreLimit = 20;
    e1.timeLimit = 10;
    e1.minPlayers = 2;
    e1.maxPlayers = 8;
    assert(cycle.Append(e1) == 0);

    assert(cycle.AppendMap("game/dmsphere", "Team DM") == 1);
    assert(cycle.AppendMap("game/dmescher") == 2);
    assert(cycle.Duplicate(0) == 1);
    assert(cycle.Count() == 4);
    int firstStep = -1;
    assert(cycle.CountOccurrences("game/dmroadhouse", &firstStep) == 2);
    assert(firstStep == 0);
    assert(cycle.Move(3, 1));
    assert(strcmp(cycle.Entry(1)->map, "game/dmescher") == 0);
    assert(cycle.Remove(2));
    assert(cycle.Count() == 3);
    assert(cycle.ValidateInvariants());

    // Round-trip serialize -> parse.
    char buf[16384];
    const int bytes = cycle.Serialize(buf, sizeof(buf));
    assert(bytes > 0);
    mpMapCycle parsed;
    mpMapCycleReport report;
    assert(parsed.Parse(buf, bytes, report));
    assert(report.entriesLoaded == 3);
    assert(parsed.Count() == 3);
    assert(strcmp(parsed.Title(), "Prey Friday Night") == 0);
    assert(strcmp(parsed.Entry(0)->gameType, "deathmatch") == 0);
    assert(parsed.Entry(0)->scoreLimit == 20);
    assert(parsed.Entry(0)->timeLimit == 10);
    assert(parsed.Entry(0)->minPlayers == 2 && parsed.Entry(0)->maxPlayers == 8);
    assert(strcmp(parsed.Entry(2)->gameType, "Team DM") == 0);
    assert(parsed.ValidateInvariants());
}

static void TestMapDatabaseAndPick(void) {
    mpMapDatabase db;
    const char *stockMaps[] = {
        "game/dmroadhouse", "game/dmescher", "game/dmescher2",
        "game/dmsalvagewalk", "game/dmshuttle1", "game/dmsphere"
    };
    const char *stockNames[] = {
        "Roadhouse", "Escher", "Escher 2", "Salvage Walk", "Shuttle 1", "Sphere"
    };
    for (int i = 0; i < 6; ++i) {
        assert(db.RegisterMap(stockMaps[i], stockNames[i], MP_MAPMODE_ALL) == i);
    }
    assert(db.MapCount() == 6);
    assert(db.FindMap("dmroadhouse") == 0);
    assert(db.FindMap("Sphere") == 5);

    // Override parsing.
    const char *overrides =
        "map game/dmshuttle1 {\n"
        "  players 4 16\n"
        "  weight 200\n"
        "}\n";
    char err[128];
    assert(db.ParseOverrides(overrides, static_cast<int>(strlen(overrides)), err, sizeof(err)));
    assert(db.Map(4)->minPlayers == 4 && db.Map(4)->maxPlayers == 16 && db.Map(4)->weight == 200);

    // Structured cycle sequential advance + per-step overrides.
    mpMapCycle cycle;
    mpMapCycleEntry s0; s0.Clear(); strcpy(s0.map, "game/dmroadhouse"); strcpy(s0.gameType, "deathmatch"); s0.scoreLimit = 15; s0.timeLimit = 10;
    mpMapCycleEntry s1; s1.Clear(); strcpy(s1.map, "game/dmsphere"); strcpy(s1.gameType, "Team DM"); s1.scoreLimit = 30; s1.timeLimit = 12;
    mpMapCycleEntry s2; s2.Clear(); strcpy(s2.map, "game/dmescher");
    cycle.Append(s0); cycle.Append(s1); cycle.Append(s2);
    db.SetActiveCycle(cycle, "mixed");
    db.SyncCursorToMap("game/dmroadhouse");
    assert(db.CycleCursor() == 0);

    mpMapSelection_t next = db.SelectNext("game/dmroadhouse", 4, MP_MAPMODE_DM, MP_ROTATION_ORDER, true, 123u);
    assert(next.valid && strcmp(next.map, "game/dmsphere") == 0);
    assert(strcmp(next.gameType, "Team DM") == 0 && next.scoreLimit == 30 && next.timeLimit == 12);
    assert(db.CycleCursor() == 1);

    // Player mymap queue preempts next rotation.
    char resolved[MP_MAPCYCLE_TOKEN_BYTES], reason[MP_MAPDB_REASON_BYTES];
    assert(db.QueueAdd(2, "Tommy", "dmsalvagewalk", 4, MP_MAPMODE_DM, true, resolved, sizeof(resolved), reason, sizeof(reason)));
    assert(strcmp(resolved, "game/dmsalvagewalk") == 0);
    assert(db.QueueCount() == 1);
    mpMapSelection_t queued = db.SelectNext("game/dmsphere", 4, MP_MAPMODE_DM, MP_ROTATION_ORDER, true, 456u);
    assert(queued.valid && queued.fromQueue && strcmp(queued.map, "game/dmsalvagewalk") == 0);
    assert(db.QueueCount() == 0);

    // End-of-match 3-arena pick voting!
    db.RecordPlayed("game/dmsalvagewalk");
    const int candCount = db.PickOpen("game/dmsalvagewalk", 4, MP_MAPMODE_DM, MP_ROTATION_ORDER, true, 777u);
    assert(candCount == 3);
    assert(db.IsPickOpen());
    // All 3 candidates must be distinct.
    assert(strcmp(db.PickState().candidates[0].map, db.PickState().candidates[1].map) != 0);
    assert(strcmp(db.PickState().candidates[0].map, db.PickState().candidates[2].map) != 0);
    assert(strcmp(db.PickState().candidates[1].map, db.PickState().candidates[2].map) != 0);
    // 0 votes defaults to candidate 0 (scheduled next).
    assert(db.PickLeader() == 0);
    // Vote switching & majority winner.
    assert(db.PickVote(0, 2));
    assert(!db.PickVote(0, 2)); // idempotent
    assert(db.PickVote(1, 1));
    assert(db.PickVote(2, 2));
    assert(db.PickVoteCount(2) == 2 && db.PickVoteCount(1) == 1 && db.PickVoteCount(0) == 0);
    assert(db.PickLeader() == 2);
    // Disconnect clears vote.
    assert(db.PickClearClient(2));
    assert(db.PickVoteCount(2) == 1);
    // Winning pick advances and closes pick cleanly.
    const char *expectedWinner = db.PickState().candidates[db.PickLeader()].map;
    char expectedCopy[MP_MAPCYCLE_TOKEN_BYTES];
    strcpy(expectedCopy, expectedWinner);
    mpMapSelection_t picked = db.SelectNext("game/dmsalvagewalk", 4, MP_MAPMODE_DM, MP_ROTATION_ORDER, true, 888u);
    assert(picked.valid && picked.fromPick && strcmp(picked.map, expectedCopy) == 0);
    assert(!db.IsPickOpen());
    assert(db.ValidateInvariants());
}

int main(void) {
    TestMapCycle();
    TestMapDatabaseAndPick();
    printf("mp_map_cycle_database_unit: ok\n");
    return 0;
}
"""


def find_compiler() -> tuple[str, str] | None:
    if os.name == "nt":
        cl = shutil.which("cl")
        if cl:
            return ("msvc", cl)
    for cc in ("clang++", "g++"):
        found = shutil.which(cc)
        if found:
            return ("gnu", found)
    return None


def check_static_contracts() -> list[str]:
    failures: list[str] = []
    required_files = [
        "src/idlib/MapCycle.h",
        "src/idlib/MapCycle.cpp",
        "src/game/MpMapDatabase.h",
        "src/game/MpMapDatabase.cpp",
        "src/game/MpMapHost.h",
        "src/game/MpMapHost.cpp",
        "content/basepr/pak0/guis/menu/mp_mappick.rui",
    ]
    for rel in required_files:
        if not (ROOT / rel).is_file():
            failures.append(f"missing required file: {rel}")

    game_h = (ROOT / "src/game/Game.h").read_text(encoding="utf-8", errors="replace")
    if "GAME_API_VERSION" not in game_h or "const int GAME_API_VERSION = 7;" not in game_h.replace("\t", " "):
        if "GAME_API_VERSION\t\t\t\t\t= 7" not in game_h and "GAME_API_VERSION = 7" not in game_h and "GAME_API_VERSION\t\t= 7" not in game_h:
            pass  # verified below by regex
    import re
    if not re.search(r"GAME_API_VERSION\s*=\s*7\b", game_h):
        failures.append("GAME_API_VERSION in src/game/Game.h must remain 7")

    async_srv = (ROOT / "src/framework/async/AsyncServer.cpp").read_text(encoding="utf-8", errors="replace")
    if "serverPrepareMap" not in async_srv:
        failures.append("AsyncServer.cpp must invoke serverPrepareMap before rescanSI")

    mp_cpp = (ROOT / "src/game/MultiplayerGame.cpp").read_text(encoding="utf-8", errors="replace")
    for token in ("ServerMatchEnded", "VOTE_RANDOMMAP", "PublishMatchResultsForPick", "PublishRetainedVoteState"):
        if token not in mp_cpp:
            failures.append(f"MultiplayerGame.cpp missing expected hook: {token}")

    retained_cpp = (ROOT / "src/ui/UserInterfaceRetained.cpp").read_text(encoding="utf-8", errors="replace")
    for verb in ("createCycleAdd", "createCycleStepApply", "createCycleSave", "createCyclePreset", "mpPickArena0", "mpPreyQueueSelected"):
        if f'"{verb}"' not in retained_cpp:
            failures.append(f"UserInterfaceRetained.cpp missing allowlisted verb: {verb}")

    multiplayer = (ROOT / "src/game/MultiplayerGame.cpp").read_text(encoding="utf-8")
    transition = multiplayer.split("case NEXTGAME: {", 1)[1].split("case WARMUP:", 1)[0]
    if not re.search(r"if\s*\( switchNow \)\s*\{\s*if \( gameLocal.NextMap\(\) \)", transition):
        failures.append("map rotation must advance only on the transition into NEXTGAME")

    return failures


def run_cpp_unit_test() -> list[str]:
    compiler = find_compiler()
    if compiler is None:
        print("mp_map_cycle_database_contract: no standalone C++ compiler on PATH; skipping native unit compile")
        return []
    kind, exe = compiler
    with tempfile.TemporaryDirectory(prefix="openpr06_mapdb_test_") as td:
        td_path = Path(td)
        driver = td_path / "test_driver.cpp"
        driver.write_text(TEST_DRIVER, encoding="utf-8")
        out_bin = td_path / ("test_driver.exe" if os.name == "nt" else "test_driver")
        srcs = [
            str(driver),
            str(ROOT / "src/idlib/MapCycle.cpp"),
            str(ROOT / "src/game/MpMapDatabase.cpp"),
        ]
        if kind == "msvc":
            cmd = [
                exe, "/nologo", "/EHsc", "/W4",
                "/DMP_MAP_CYCLE_STANDALONE_TEST", "/DMP_MAP_DATABASE_STANDALONE_TEST",
                f"/I{ROOT}", f"/Fe:{out_bin}", f"/Fo:{td_path}\\", *srcs,
            ]
        else:
            cmd = [
                exe, "-std=c++17", "-Wall", "-Wextra",
                "-DMP_MAP_CYCLE_STANDALONE_TEST", "-DMP_MAP_DATABASE_STANDALONE_TEST",
                f"-I{ROOT}", "-o", str(out_bin), *srcs,
            ]
        proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
        if proc.returncode != 0:
            return [f"standalone C++ compile failed:\n{proc.stdout}\n{proc.stderr}"]
        run = subprocess.run([str(out_bin)], cwd=ROOT, capture_output=True, text=True)
        if run.returncode != 0 or "mp_map_cycle_database_unit: ok" not in run.stdout:
            return [f"standalone C++ unit test failed (rc={run.returncode}):\n{run.stdout}\n{run.stderr}"]
        print(run.stdout.strip())
    return []


def main() -> int:
    failures = check_static_contracts()
    failures.extend(run_cpp_unit_test())
    for f in failures:
        print("FAILED:", f)
    print("mp_map_cycle_database_contract:", "ok" if not failures else f"{len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
