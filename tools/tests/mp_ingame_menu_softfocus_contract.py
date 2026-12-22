#!/usr/bin/env python3
# Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
"""Contract test for soft focus under active in-game multiplayer menus
(guis/menu/mp_escape.rui and guis/menu/mp_mappick.rui) and Session draw order."""

from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def load_rui(rel: str) -> dict:
    raw = (ROOT / rel).read_text(encoding="utf-8")
    body = "\n".join(line for line in raw.splitlines() if not line.lstrip().startswith("//"))
    return json.loads(body)


def find_timeline(doc: dict, ident: str) -> dict | None:
    return next((t for t in doc.get("timelines", ()) if t.get("id") == ident), None)


def find_binding(doc: dict, node: str, prop: str) -> dict | None:
    return next((b for b in doc.get("bindings", ()) if b.get("node") == node and b.get("property") == prop), None)


def check_document(rel: str, *, expect_release: bool) -> list[str]:
    failures: list[str] = []
    doc = load_rui(rel)
    state = doc.get("state", {})

    if state.get("soft_focus", {}).get("cvar") != "ui_retainedSoftFocus":
        failures.append(f"{rel}: missing soft_focus cvar binding to ui_retainedSoftFocus")
    if state.get("view.variant", {}).get("view") != "variant":
        failures.append(f"{rel}: missing view.variant view binding")

    root = doc.get("root", {})
    children = root.get("children", ())
    if len(children) < 3:
        failures.append(f"{rel}: expected at least 3 root children (scene-softfocus, scene-scrim, content)")
        return failures

    soft, scrim, content = children[0], children[1], children[2]
    if soft.get("id") != "scene-softfocus":
        failures.append(f"{rel}: first root child must be 'scene-softfocus', got {soft.get('id')!r}")
    sprops = soft.get("properties", {})
    if sprops.get("backdrop-blur") != {"type": "length", "value": 7.5, "unit": "dp"}:
        failures.append(f"{rel}: scene-softfocus backdrop-blur must be 7.5 dp (prey.softfocus)")
    if sprops.get("backdrop-saturate") != {"type": "number", "value": 0.8}:
        failures.append(f"{rel}: scene-softfocus backdrop-saturate must be 0.8 (prey.softfocus)")
    if sprops.get("pointer-events", {}).get("value") != "none":
        failures.append(f"{rel}: scene-softfocus must be passive (pointer-events: none)")

    if scrim.get("id") != "scene-scrim":
        failures.append(f"{rel}: second root child must be 'scene-scrim', got {scrim.get('id')!r}")
    if scrim.get("properties", {}).get("pointer-events", {}).get("value") != "none":
        failures.append(f"{rel}: scene-scrim must be passive")

    if find_binding(doc, "scene-softfocus", "display") is None:
        failures.append(f"{rel}: missing display binding on scene-softfocus")
    if find_binding(doc, "scene-scrim", "display") is None:
        failures.append(f"{rel}: missing display binding on scene-scrim")

    open_tl = find_timeline(doc, "open")
    if open_tl is None or open_tl.get("durationMs") != 250:
        failures.append(f"{rel}: missing 250 ms 'open' timeline")
    else:
        targets = {(t["node"], t["property"]) for t in open_tl.get("tracks", ())}
        for req in (("scene-softfocus", "backdrop-blur"), ("scene-softfocus", "backdrop-saturate"),
                    ("scene-scrim", "opacity"), ("stage", "opacity")):
            if req not in targets:
                failures.append(f"{rel}: 'open' timeline missing track {req}")

    open_ev = doc.get("events", {}).get("open", ())
    if not any(step.get("op") == "playTimeline" and step.get("timeline") == "open" for step in open_ev):
        failures.append(f"{rel}: 'open' event must play 'open' timeline")

    if expect_release:
        if content.get("id") != "chrome":
            failures.append(f"{rel}: third root child must be 'chrome', got {content.get('id')!r}")
        if "card.released" not in state:
            failures.append(f"{rel}: missing card.released state")
        if find_binding(doc, "chrome", "display") is None:
            failures.append(f"{rel}: missing display binding on chrome")
        rel_tl = find_timeline(doc, "release")
        if rel_tl is None or rel_tl.get("durationMs") != 250:
            failures.append(f"{rel}: missing 250 ms 'release' timeline")
        else:
            targets = {(t["node"], t["property"]) for t in rel_tl.get("tracks", ())}
            for req in (("scene-softfocus", "backdrop-blur"), ("scene-softfocus", "backdrop-saturate"),
                        ("scene-scrim", "opacity")):
                if req not in targets:
                    failures.append(f"{rel}: 'release' timeline missing track {req}")
        if find_timeline(doc, "unrelease") is None:
            failures.append(f"{rel}: missing 'unrelease' timeline")
        rel_ev = doc.get("events", {}).get("release", ())
        if not any(step.get("op") == "setState" and step.get("values", {}).get("card.released") is True for step in rel_ev):
            failures.append(f"{rel}: 'release' event must set card.released = true")
        if not any(step.get("op") == "playTimeline" and step.get("timeline") == "release" for step in rel_ev):
            failures.append(f"{rel}: 'release' event must play 'release' timeline")
        act_ev = doc.get("events", {}).get("onActivate", ())
        if not act_ev:
            failures.append(f"{rel}: missing onActivate unrelease handler")
    else:
        if content.get("id") != "stage":
            failures.append(f"{rel}: third root child must be 'stage', got {content.get('id')!r}")

    return failures


def check_session_draw_order() -> list[str]:
    failures: list[str] = []
    session_cpp = (ROOT / "src/framework/Session.cpp").read_text(encoding="utf-8", errors="replace")
    if "bool subtitlesDrawn = false;" not in session_cpp:
        failures.append("Session.cpp must track subtitlesDrawn so subtitles render beneath active in-game menus")
    if "if ( !subtitlesDrawn && guiSubtitles != NULL" not in session_cpp:
        failures.append("Session.cpp fallback subtitle draw must check !subtitlesDrawn")

    session_menu = (ROOT / "src/framework/Session_menu.cpp").read_text(encoding="utf-8", errors="replace")
    if "if ( release && mapSpawned && guiActive == NULL && !isChatLine )" not in session_menu:
        failures.append("Session_menu.cpp RetireRetainedMultiplayer must skip 250 ms release hold for mp_chat.rui")
    return failures


def main() -> int:
    failures: list[str] = []
    failures.extend(check_document("content/basepr/pak0/guis/menu/mp_escape.rui", expect_release=True))
    failures.extend(check_document("content/basepr/pak0/guis/menu/mp_mappick.rui", expect_release=False))
    failures.extend(check_session_draw_order())
    for msg in failures:
        print("FAILED:", msg)
    print("mp_ingame_menu_softfocus_contract:", "ok" if not failures else f"{len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
