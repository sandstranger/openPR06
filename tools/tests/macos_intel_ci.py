#!/usr/bin/env python3
"""Regression checks for the evidence-honest experimental macOS Intel CI corridor."""

from __future__ import annotations

import os
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
GAME_LIBS_ROOT = Path(os.environ.get("OPENQ4_GAMELIBS_REPO", ROOT)).resolve()


def read(relative_path: str) -> str:
    return (ROOT / relative_path).read_text(encoding="utf-8")


def read_game(relative_path: str) -> str:
    path = GAME_LIBS_ROOT / relative_path
    if not path.is_file():
        raise AssertionError(f"openQ4-game file not found: {path}")
    return path.read_text(encoding="utf-8")


def require(source: str, needle: str, context: str) -> None:
    if needle not in source:
        raise AssertionError(f"Missing {needle!r} in {context}")


def reject(source: str, needle: str, context: str) -> None:
    if needle in source:
        raise AssertionError(f"Unexpected {needle!r} in {context}")


def validate_engine_corridor() -> None:
    meson = read("meson.build")
    validator = read("tools/validation/openq4_validate.py")
    dedicated = read("tools/tests/macos_dedicated_server_smoke.py")
    active = read(".github/workflows/openpr06-validation.yml")

    for token in (
        "if host_cpu_family == 'x86_64'",
        "binary_arch = 'x64'",
        "engine_client_binary_name = meson.project_name() + '-client_' + binary_arch",
        "engine_ded_binary_name = meson.project_name() + '-ded_' + binary_arch",
    ):
        require(meson, token, "openPR06 macOS x64 Meson naming")

    for token in (
        '"x64": frozenset(("x86_64",))',
        "validate_macos_binary_architectures(",
        "validate_macos_staged_metadata(",
    ):
        require(validator, token, "openPR06 staged x64 Mach-O validation")

    for token in (
        'if machine in {"x86_64", "amd64"}',
        'return "x64"',
        'f"openPR06-ded_{arch}"',
        'f"game_{arch}.dylib"',
    ):
        require(dedicated, token, "macOS dedicated smoke Intel support")

    require(active, "os: macos-15-intel", "openPR06 validation Intel matrix entry")
    if active.count("os: macos-15-intel") != 1:
        raise AssertionError("openpr06-validation must build exactly one Intel bridge variant")

    candidate = read(".github/workflows/macos-universal2-candidate.yml")
    for token in ('"runner": "macos-15-intel"', 'expected_arch="x86_64"', 'actual_arch="$(uname -m)"'):
        require(candidate, token, "universal2 candidate Intel thin builds")


def validate_companion_corridor() -> None:
    meson = read("meson.build")
    modules = read("content/basepr/meson.build")
    active = read(".github/workflows/openpr06-validation.yml")
    for token in ("binary_arch = 'x64'", "binary_arch = 'arm64'"):
        require(meson, token, "canonical macOS game architecture")
    require(
        modules,
        "'-Wl,-install_name,@loader_path/' + game_binary_name + '.dylib'",
        "canonical macOS unified game install name",
    )
    require(active, "macos-15", "canonical macOS CI corridor")
    require(active, "macos-15-intel", "canonical macOS Intel CI corridor")
    reject(active, "openQ4-game.git", "retired companion checkout")
    require(read("tools/validation/openq4_validate.py"), "lipo", "staged Mach-O architecture guard")


def validate_policy_and_wiring() -> None:
    manual = read(".github/workflows/manual-release.yml")
    policy = read("docs/dev/macos-support-matrix-policy.md")
    platform = read("docs/dev/platform-support.md")
    validator = read("tools/validation/openq4_validate.py")

    for token in ("macos-x64", "macos-universal2", "macOS x64", "macOS universal2"):
        reject(manual, token, "manual release must remain arm64-only")

    for token in (
        "### Experimental Intel CI Corridor",
        "macos-15-intel",
        "hosted-runner reference",
        "experimental build/loader evidence only",
        "does not publish",
        "real Intel Apple hardware",
    ):
        require(policy, token, "macOS Intel matrix policy")

    require(platform, "macos-15-intel", "platform support Intel corridor")
    require(validator, "macos_intel_ci.py", "local validation runner")


def main() -> None:
    validate_engine_corridor()
    validate_companion_corridor()
    validate_policy_and_wiring()
    print("macos_intel_ci: ok")


if __name__ == "__main__":
    main()
