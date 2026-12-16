#!/usr/bin/env python3
"""openPR06: only "blend shader" makes a PREY program stage per-light.

Retail PREY marks a material stage as a per-light program stage only when
the stage says "blend shader": idMaterial::ParseBlend sets SL_SHADER, and
RB_CreateSingleDrawInteractions draws an SL_SHADER stage once for each light.
Every other program stage is ambient. RB_STD_T_RenderShaderPasses draws it
once, with the screen size in program.env[0] and [1].

openPR06 instead guessed from the fragment program's source: a program that
samples texture units 2 and 3 was taken as per-light. In the retail content
that guess and "blend shader" agree on every stage except two, both using
glprogs/membrane.vfp without "blend shader": the rocket launcher's
launchermembrane and the sphere boss's sphere_boss_translucent. membrane.vfp
samples _currentRender on unit 2 and a specular map on unit 3. Drawn once per
light, it read a light's colours where it expects the screen scale, and the
launcher's pods turned dark blue on Vulkan and blue-white on OpenGL.

This script checks the source of idMaterial::ParseStage:

- a "blend" token whose mode is "shader" is noted before ParseBlend reads it;
- a stage without "blend shader" never keeps interactionProgram, and this is
  decided before the stage becomes SL_INTERACTION.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def body(source: str, signature: str) -> str | None:
    start = source.find(signature)
    if start < 0:
        return None
    # Braces inside string and character literals do not count.
    masked = re.sub(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'',
                    lambda m: " " * len(m.group(0)), source)
    open_brace = masked.find("{", start)
    depth = 0
    for i in range(open_brace, len(masked)):
        if masked[i] == "{":
            depth += 1
        elif masked[i] == "}":
            depth -= 1
            if depth == 0:
                return source[open_brace:i + 1]
    return None


def squash(text: str) -> str:
    return re.sub(r"\s+", "", text)


def check(source: str) -> list[str]:
    failures: list[str] = []
    stage = body(strip_comments(source), "void idMaterial::ParseStage(")
    if stage is None:
        return ["idMaterial::ParseStage not found in src/renderer/Material.cpp"]
    flat = squash(stage)

    blend = re.search(r'if\(!token\.Icmp\("blend"\)\)\{(.*?)ParseBlend\(src,ss\);continue;\}', flat)
    if blend is None:
        failures.append('ParseStage: the "blend" branch no longer ends in ParseBlend( src, ss ); continue;')
    else:
        branch = blend.group(1)
        peek = re.search(r"src\.ReadToken\(&(\w+)\)", branch)
        if peek is None:
            failures.append('ParseStage: the "blend" branch does not read the blend mode before ParseBlend')
        else:
            name = peek.group(1)
            if f'!{name}.Icmp("shader")' not in branch:
                failures.append('ParseStage: the blend mode is not compared to "shader" case-insensitively')
            if not re.search(r'!' + name + r'\.Icmp\("shader"\)\)\{?(\w+)=true;', branch):
                failures.append('ParseStage: "blend shader" does not set a flag')
            if f"src.UnreadToken(&{name});" not in branch:
                failures.append("ParseStage: the blend mode is not given back to ParseBlend (UnreadToken)")

    gate = re.search(r"if\(!(\w+)\)\{?newStage\.interactionProgram=false;", flat)
    if gate is None:
        failures.append("ParseStage: a stage without blend shader can keep newStage.interactionProgram")
    else:
        flag = gate.group(1)
        if f"{flag}=false;" not in flat:
            failures.append(f"ParseStage: {flag} is not reset for each stage")
        if blend is not None and not re.search(r'Icmp\("shader"\)\)\{?' + flag + r"=true;", blend.group(1)):
            failures.append(f'ParseStage: the gate tests {flag}, which "blend shader" does not set')
        alloc = flat.find("if(newStage.fragmentProgram||newStage.vertexProgram||newStage.glslProgram)")
        interaction = flat.find("ss->lighting=SL_INTERACTION;")
        if alloc < 0 or interaction < 0:
            failures.append("ParseStage: newStage allocation or SL_INTERACTION assignment not found")
        elif gate.start() > alloc:
            failures.append("ParseStage: the blend shader gate runs after newStage is copied into the stage")

    for token in ("program", "fragmentProgram"):
        if f'if(!token.Icmp("{token}"))' not in flat:
            failures.append(f'ParseStage: "{token}" is no longer parsed')
    return failures


def self_test(source: str) -> list[str]:
    """Each broken copy of the source must fail."""
    broken = {
        "gate removed": source.replace("\t\tnewStage.interactionProgram = false;\n", "", 1),
        "flag never set": source.replace("\t\t\t\t\tblendShader = true;\n", "", 1),
        "token not given back": source.replace("\t\t\t\tsrc.UnreadToken( &blendMode );\n", "", 1),
        "case-sensitive compare": source.replace('!blendMode.Icmp( "shader" )', '!blendMode.Cmp( "shader" )', 1),
        "flag not reset": source.replace("\tblendShader = false;\n", "", 1),
    }
    problems = []
    for label, text in broken.items():
        if text == source:
            problems.append(f"self-test '{label}': the mutation did not apply")
        elif not check(text):
            problems.append(f"self-test '{label}': the broken source still passes")
    return problems


def main() -> int:
    source = read("src/renderer/Material.cpp")
    failures = check(source)
    if not failures:
        failures = self_test(source)
    if failures:
        for failure in failures:
            print(f"FAIL: {failure}")
        return 1
    print("prey_program_stage_blend_shader: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
