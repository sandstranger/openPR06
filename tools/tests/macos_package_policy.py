#!/usr/bin/env python3
"""Regression checks for the macOS package UX and release policy contract."""

from __future__ import annotations

from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


def read(relative_path: str) -> str:
    return (ROOT / relative_path).read_text(encoding="utf-8")


def require(haystack: str, needle: str, context: str) -> None:
    if needle not in haystack:
        raise AssertionError(f"Missing {needle!r} in {context}")


def validate_package_layout_policy_doc() -> None:
    policy = read("docs/dev/macos-package-layout-and-release-policy.md")

    for token in (
        "# macOS Package Layout And Release Policy",
        "self-contained, drag-installable",
        "`openPR06.app`",
        "`Contents/Resources/basepr/`",
        "`Contents/Frameworks/`",
        "Mach-O game modules deliberately live in `Contents/Frameworks`",
        "legacy adjacent-package fallback",
        "`fs_basepath`, `fs_cdpath`, and `fs_savepath`",
        "Gatekeeper behavior",
        "First-class macOS releases require signed and notarized DMGs",
        "Unsigned `-unsigned.tar.gz` archives are allowed only for experimental, preview,",
        "tools/build/package_nightly.py",
    ):
        require(policy, token, "macOS package layout and release policy doc")


def validate_signoff_evidence_contract() -> None:
    workflow_doc = read("docs/dev/macos-vm-testing-workflow.md")
    guest = read("tools/macos/guest/openq4-macos-sync-build-test.sh")
    validator = read("tools/macos/validate_signoff_archive.py")
    evidence = read("docs/dev/macos-signoff-evidence.md")
    recorder = read("tools/macos/record_signoff_evidence.py")

    for token in (
        "docs/dev/macos-package-layout-and-release-policy.md",
        "mounted signed/notarized DMG",
        "drag only the app",
        "whole payload",
        "embedded `Contents/Resources` and `Contents/Frameworks` paths",
        "`fs_basepath`, `fs_cdpath`, and",
        "Gatekeeper behavior",
    ):
        require(workflow_doc, token, "macOS workflow package UX documentation")

    for token in (
        "Package layout contract is self-contained app",
        "mounted signed/notarized DMG",
        "whole package payload",
        "Contents/Resources",
        "Contents/Frameworks",
        "unrelated working directory",
        "fs_basepath",
        "fs_cdpath",
        "fs_savepath",
        "Gatekeeper assessment",
    ):
        require(guest, token, "macOS guest signoff package UX checklist")
        require(validator, token, "macOS signoff archive package UX validation")

    for token in (
        "Package layout contract",
        "Mounted DMG launch coverage",
        "Copied package launch coverage",
        "App-only move behavior",
        "Path resolution log coverage",
        "Gatekeeper assessment",
        "First-class macOS release artifacts are signed/notarized DMGs",
    ):
        require(evidence, token, "macOS signoff evidence package UX fields")
        require(recorder, token, "macOS signoff evidence recorder package UX output")


def validate_release_workflow_gate() -> None:
    workflow = read(".github/workflows/manual-release.yml")
    platform_support = read("docs/dev/platform-support.md")

    for token in (
        "macos_signed_release_enabled",
        "macos_release_mode",
        "-unsigned",
        "signed/notarized DMG",
    ):
        require(workflow, token, "manual release macOS signing/preview gate")

    require(platform_support, "`-unsigned.tar.gz`", "platform support documentation")
    require(platform_support, "signed DMGs", "platform support documentation")


def validate_user_docs_and_package_readme() -> None:
    package_readme = read("assets/release/README.html")
    require(package_readme, "openPR06", "packaged README")


def validate_plan_status_and_ci_wiring() -> None:
    local_runner = read("tools/validation/openq4_validate.py")
    require(local_runner, "macos_package_policy.py", "local validation runner")


def main() -> None:
    validate_package_layout_policy_doc()
    validate_signoff_evidence_contract()
    validate_release_workflow_gate()
    validate_user_docs_and_package_readme()
    validate_plan_status_and_ci_wiring()
    print("macos_package_policy: ok")


if __name__ == "__main__":
    main()
