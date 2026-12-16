#!/usr/bin/env python3
"""openPR06: PREY beam files give a sine command's phase before its offset.

A beam declaration writes its sine spline commands as

    SplineAddSinTimeScaled 1 ( 1.2, 1.3, 1.21 ) ( .3, .2, .1 )

Retail hhDeclBeam::Parse (1.4 Mac build, prey-decomp
src/game/framework/DeclPreyBeam.cpp) reads the first vector into cmd.phase
and the second into cmd.offset, for SplineAddSin, SplineAddSinTime and
SplineAddSinTimeScaled alike. hhBeamSystem::ExecuteBeam then passes phase,
then offset, to hhBeam.

openPR06 read the two vectors the other way round, so the phase rates became
the offsets. 67 of the 78 retail beam declarations use these commands. On the
Leech Gun's canister arcs (beams/railgun_can) the offsets grew up to 12 times,
and the arcs sprayed far out of the canisters.

This script checks src/framework/DeclPreyBeam.cpp and that ExecuteBeam still
passes phase before offset.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
COMMANDS = ("SplineAddSin", "SplineAddSinTime", "SplineAddSinTimeScaled")


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def squash(text: str) -> str:
    return re.sub(r"\s+", "", text)


def command_branch(flat: str, name: str) -> str | None:
    match = re.search(r'if\(!token\.Icmp\("' + name + r'"\)\)\{(.*?)\}', flat)
    return match.group(1) if match else None


def check_parser(source: str) -> list[str]:
    failures: list[str] = []
    flat = squash(strip_comments(source))
    for name in COMMANDS:
        branch = command_branch(flat, name)
        if branch is None:
            failures.append(f"DeclPreyBeam.cpp: no branch parses {name}")
            continue
        phase = branch.find("ParseBeamVec3(src,cmd.phase)")
        offset = branch.find("ParseBeamVec3(src,cmd.offset)")
        if phase < 0 or offset < 0:
            failures.append(f"DeclPreyBeam.cpp: {name} does not read both cmd.phase and cmd.offset")
        elif phase > offset:
            failures.append(f"DeclPreyBeam.cpp: {name} reads the offset before the phase")
        if "cmd.index=src.ParseInt();" not in branch:
            failures.append(f"DeclPreyBeam.cpp: {name} no longer reads its spline index first")
    return failures


def check_execute(source: str) -> list[str]:
    failures: list[str] = []
    flat = squash(strip_comments(source))
    for name in COMMANDS:
        call = f"beam->{name}(cmd->index,cmd->phase.x,cmd->phase.y,cmd->phase.z,cmd->offset.x,cmd->offset.y,cmd->offset.z)"
        if call not in flat:
            failures.append(f"prey_beam.cpp: ExecuteBeam no longer passes phase, then offset, to hhBeam::{name}")
    return failures


def self_test(source: str) -> list[str]:
    """A parser that reads the offset first must fail."""
    problems = []
    for name in COMMANDS:
        flat_marker = f'if ( !token.Icmp( "{name}" ) ) {{'
        start = source.find(flat_marker)
        if start < 0:
            problems.append(f"self-test: {name} branch not found")
            continue
        end = source.find("}", start + len(flat_marker))
        branch = source[start:end]
        swapped = branch.replace("ParseBeamVec3( src, cmd.phase ) && ParseBeamVec3( src, cmd.offset )",
                                 "ParseBeamVec3( src, cmd.offset ) && ParseBeamVec3( src, cmd.phase )")
        if swapped == branch:
            problems.append(f"self-test: could not swap the vectors of {name}")
            continue
        if not check_parser(source[:start] + swapped + source[end:]):
            problems.append(f"self-test: swapping {name}'s vectors still passes")
    return problems


def main() -> int:
    parser = read("src/framework/DeclPreyBeam.cpp")
    failures = check_parser(parser) + check_execute(read("src/Prey/prey_beam.cpp"))
    if not failures:
        failures = self_test(parser)
    if failures:
        for failure in failures:
            print(f"FAIL: {failure}")
        return 1
    print("prey_beam_sin_arg_order: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
