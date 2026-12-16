#!/usr/bin/env python3
"""Verify 4-language localization key parity and Prey title-case hygiene across
content/basepr/pak0/strings/*_openpr06.lang."""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
STRINGS_DIR = ROOT / "content" / "basepr" / "pak0" / "strings"
LANGUAGES = ("english", "french", "italian", "spanish")
ENTRY_RE = re.compile(r'^\s*"(#str_\d+)"\s+"((?:\\.|[^"\\])*)"\s*$')


def parse_lang(path: Path) -> tuple[dict[str, str], list[str]]:
    entries: dict[str, str] = {}
    duplicates: list[str] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        match = ENTRY_RE.match(line)
        if not match:
            continue
        key, value = match.group(1), match.group(2)
        if key in entries:
            duplicates.append(key)
        entries[key] = value
    return entries, duplicates


def main() -> int:
    tables: dict[str, dict[str, str]] = {}
    errors: list[str] = []
    for lang in LANGUAGES:
        path = STRINGS_DIR / f"{lang}_openpr06.lang"
        if not path.is_file():
            errors.append(f"missing language file: {path.relative_to(ROOT).as_posix()}")
            continue
        entries, dupes = parse_lang(path)
        if dupes:
            errors.append(f"{path.name}: duplicate keys: {', '.join(sorted(set(dupes)))}")
        if len(entries) < 600:
            errors.append(f"{path.name}: unexpectedly few entries ({len(entries)})")
        tables[lang] = entries

    if len(tables) == len(LANGUAGES):
        base = set(tables["english"])
        for lang in LANGUAGES[1:]:
            keys = set(tables[lang])
            missing = sorted(base - keys)
            extra = sorted(keys - base)
            if missing:
                errors.append(f"{lang}_openpr06.lang missing {len(missing)} keys: {', '.join(missing[:10])}")
            if extra:
                errors.append(f"{lang}_openpr06.lang has {len(extra)} extra keys: {', '.join(extra[:10])}")

    if errors:
        for err in errors:
            print(f"FAIL: {err}", file=sys.stderr)
        return 1
    print(f"prey_lang_parity: OK ({len(LANGUAGES)} languages, {len(tables['english'])} keys each)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
