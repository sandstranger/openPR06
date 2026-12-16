#!/usr/bin/env python3
"""Regression checks for the macOS universal2 runtime-module contract."""

from __future__ import annotations

from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


def read(relative_path: str) -> str:
    return (ROOT / relative_path).read_text(encoding="utf-8")


def require(source: str, needle: str, context: str) -> None:
    if needle not in source:
        raise AssertionError(f"Missing {needle!r} in {context}")


def reject(source: str, needle: str, context: str) -> None:
    if needle in source:
        raise AssertionError(f"Unexpected {needle!r} in {context}")


def validate_loader_fallback() -> None:
    common = read("src/framework/Common.cpp")
    cand_start = common.index("static void openPR06_BuildGameModuleCandidateList")
    cand_end = common.index("\n}\n", cand_start) + 2
    cand = common[cand_start:cand_end]
    load_start = common.index("void idCommonLocal::LoadGameDLL")
    load_end = common.index("void idCommonLocal::UnloadGameDLL", load_start)
    load = common[load_start:load_end]

    for token in (
        "openPR06_BuildGameModuleCandidateList",
        "OPENPR06_MODULE_ARCH_TAG",
        '"game_universal2"',
        "#if defined( MACOS_X ) || defined( __APPLE__ )",
    ):
        require(cand, token, "macOS universal2 game-module candidate list")

    thin_pos = cand.index('va( "game_%s", OPENPR06_MODULE_ARCH_TAG )')
    univ_pos = cand.index('"game_universal2"')
    if thin_pos >= univ_pos:
        raise AssertionError("universal2 lookup must follow architecture-specific thin lookup")

    for token in (
        "openPR06_BuildGameModuleCandidateList( gameModuleCandidates );",
        "fileSystem->FindDLL( gameModuleCandidates[i].c_str(), dllPath, true );",
        "selectedModuleBinary = gameModuleCandidates[i];",
        "couldn't find unified game dynamic library",
    ):
        require(load, token, "macOS universal2 game-module loader")


def validate_bundle_integrity_fallback() -> None:
    compat = read("src/sys/macos/macos_compat.mm")
    start = compat.index("static void Sys_CollectMacOSGameModuleIssues")
    end = compat.index("static bool Sys_MacOSAppBundleHasEmbeddedRuntimeMarker", start)
    contract = compat[start:end]

    for token in (
        "Sys_CollectMacOSGameModuleIssues",
        "Sys_MacOSPackageRuntimeArchSuffix()",
        'Sys_CollectMacOSGameModuleIssues( frameworkDirectory, "universal2"',
        "architectureModuleIssues.Length() == 0",
        "universalModuleIssues.Length() == 0",
        "architecture-specific module unavailable",
        "universal2 module unavailable",
        "Sys_RequireMacOSPackageRootRegularFile",
    ):
        require(contract, token, "self-contained app universal2 integrity fallback")

    arch_check = contract.index("Sys_MacOSPackageRuntimeArchSuffix()")
    universal_check = contract.index('frameworkDirectory, "universal2"')
    if arch_check >= universal_check:
        raise AssertionError("self-contained app validation must prefer architecture-specific modules")


def validate_module_search_diagnostics() -> None:
    filesystem = read("src/framework/FileSystem.cpp")
    common = read("src/framework/Common.cpp")
    start = filesystem.index("static idFile *FS_OpenGameModuleFromExeDir")
    end = filesystem.index("void idFileSystemLocal::ClearDirCache", start)
    contract = filesystem[start:end]

    for token in (
        "FS_AppendGameModuleSearchPath",
        "trustedModuleRoots",
        "attemptedModulePaths",
        "Game module search failed:",
        "Sys_GetGameModuleRootDirectory",
        "FS_AppendGameModuleSearchPath( attemptedModulePaths, moduleSearchRoots[i], moduleGameDir, dllName );",
        "FS_AppendGameModuleSearchPath( attemptedModulePaths, moduleSearchRoots[i], OPENQ4_GAMEDIR, dllName );",
        "FS_AppendGameModuleSearchPath( attemptedModulePaths, moduleSearchRoots[i], NULL, dllName );",
    ):
        require(contract, token, "trusted game-module search diagnostics")

    diagnostic = contract.index("Game module search failed:")
    flat_lookup = contract.index("FS_AppendGameModuleSearchPath( attemptedModulePaths, moduleSearchRoots[i], NULL, dllName );")
    if diagnostic <= flat_lookup:
        raise AssertionError("missing-module diagnostic must follow all trusted module lookup attempts")

    for token in (
        "Game module load failed:",
        "inspect the preceding platform loader error.",
        "gameDLL = sys->DLL_Load( dllPath );",
        "couldn't load game dynamic library",
    ):
        require(common, token, "game-module dynamic-loader failure diagnostic")

    load_attempt = common.index("gameDLL = sys->DLL_Load( dllPath );")
    load_diagnostic = common.index("Game module load failed:", load_attempt)
    load_fatal = common.index("couldn't load game dynamic library", load_diagnostic)
    if not load_attempt < load_diagnostic < load_fatal:
        raise AssertionError("game-module load diagnostic must precede the generic fatal error")


def validate_docs_and_wiring() -> None:
    design = read("docs/dev/macos-universal2-design.md")
    matrix = read("docs/dev/macos-support-matrix-policy.md")
    validator = read("tools/validation/openq4_validate.py")
    candidate = read(".github/workflows/macos-universal2-candidate.yml")
    package = read("tools/build/package_nightly.py")

    for token in (
        "# macOS Universal2 Design",
        "tools/build/assemble_macos_universal2.py",
        "lipo -create",
        "exact slice set `arm64 x86_64`",
        "sign nested modules inside-out",
        "Publishing `macos-universal2` requires",
    ):
        require(design, token, "macOS universal2 design")

    require(matrix, "macos-universal2-design.md", "macOS matrix universal2 design link")
    require(validator, "macos_universal2_runtime.py", "local validation runner")

    for token in (
        "assemble_macos_universal2.py record",
        "assemble_macos_universal2.py assemble",
        "--arch universal2",
        "python tools/tests/macos_dedicated_server_smoke.py",
    ):
        require(candidate, token, "manual universal2 assembly workflow")

    require(package, "macos_expected_lipo_arches(arch)", "exact universal2 package slice validation")
    require(package, '"universal2": frozenset(("arm64", "x86_64"))', "universal2 package slice mapping")


def main() -> None:
    validate_loader_fallback()
    validate_bundle_integrity_fallback()
    validate_module_search_diagnostics()
    validate_docs_and_wiring()
    print("macos_universal2_runtime: ok")


if __name__ == "__main__":
    main()
