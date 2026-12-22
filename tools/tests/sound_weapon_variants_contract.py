#!/usr/bin/env python3
"""Pin the load-time 5-variant standalone weapon sound bank contract.

Single-sample retail Hunter Rifle and Auto-Cannon fire shaders expand at load
time into 5 standalone PCM buffers (entry 0 untouched retail + 4 DSP sibling
variants), rotating 1 complete buffer per shot with no_dups and zero
overlapping/layered audio clips, controlled by s_weaponSoundVariants (default 1).
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]


def read(relative: str) -> str:
    return (ROOT / relative).read_text(encoding="utf-8", errors="replace")


def body(text: str, signature: str) -> str:
    at = text.index(signature)
    start = text.index("{", at)
    depth = 0
    for match in re.finditer(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]', text[start:], re.S):
        tok = match.group()
        if tok == "{":
            depth += 1
        elif tok == "}":
            depth -= 1
            if depth == 0:
                return text[at:start + match.end()]
    raise ValueError(signature)


def cvar_default(text: str, name: str):
    match = re.search(r'idCVar\s+\w+\(\s*"' + re.escape(name) + r'",\s*"([^"]*)"', text)
    return match.group(1) if match else None


def main() -> int:
    failures = []

    def require(condition: bool, message: str) -> None:
        if not condition:
            failures.append(message)

    header = read("src/sound/SoundWeaponVariant.h")
    system = read("src/sound/snd_system.cpp")
    shader = read("src/sound/snd_shader.cpp")
    emitter = read("src/sound/snd_emitter.cpp")
    sample = read("src/sound/OpenAL/AL_SoundSample.cpp")

    require("SOUND_WEAPON_VARIANT_COUNT = 4" in header, "4 synthesized variants (+1 retail = 5 buffers)")
    for target in (
        "weapon_rifle_fire",
        "weapon_rifle_sniper_fire",
        "monster_hunter_missileattack",
        "monster_hunter_snipe_1",
        "weapon_autocannon_fire",
        "weapon_autocannon_altfire",
        "weapon_plasma_fire",
        "monster_creaturex_plasma_attack",
    ):
        require(f'"{target}"' in header, f"target shader {target} listed in SoundWeaponVariant.h")

    require(cvar_default(system, "s_weaponSoundVariants") == "1", "s_weaponSoundVariants defaults to 1")
    load_sample = body(system, "idSoundSample* idSoundSystemLocal::LoadSample(")
    require("SoundWeaponVariant_IsVariantSampleName" in load_sample,
            "LoadSample skips recording synthetic #varN names in level-load manifests")

    parse_shader = body(shader, "bool idSoundShader::ParseShader(")
    require("entries.Num() == 1 && leadins.Num() == 0" in parse_shader and
            "SoundWeaponVariant_IsTargetShader( GetName() )" in parse_shader,
            "ParseShader only expands qualifying single-sample non-looping target shaders")
    rebuild = body(shader, "bool idSoundShader::RebuildTextSource()")
    require("!SoundWeaponVariant_IsVariantSampleName(" in rebuild,
            "RebuildTextSource omits synthetic #varN entries")

    start = body(emitter, "int idSoundEmitterLocal::StartSound(")
    require("s_weaponSoundVariants.GetBool()" in start and "SSF_NO_DUPS" in start and "numEntries = 1" in start,
            "StartSound rotates all 5 with SSF_NO_DUPS when enabled and falls back to entry 0 when disabled")

    load_res = body(sample, "void idSoundSample_OpenAL::LoadResource()")
    require("SoundWeaponVariant_ParseSampleName(" in load_res and "ApplyWeaponVariantDsp(" in load_res,
            "LoadResource loads the base retail WAV and synthesizes variant PCM before OpenAL upload")
    load_async = body(sample, "void idSoundSample_OpenAL::LoadResourceAsync()")
    require("SoundWeaponVariant_IsVariantSampleName( GetName() )" in load_async,
            "LoadResourceAsync routes synthetic #varN samples through LoadResource")

    if failures:
        for failure in failures:
            print("FAIL:", failure)
        return 1
    print("sound weapon variants contract: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
