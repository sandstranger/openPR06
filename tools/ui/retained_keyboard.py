"""The on-screen keyboard (guis/menu/keyboard.rui) styled to Prey's steel-glass
interface (docs/dev/prey-ui-visual-design.md).

Driven by idSessionLocal::UpdateOnScreenKeyboard (src/framework/Session_menu.cpp)
with four rows of eleven keys, a function row (Shift, Layer, Space, Left, Right,
Delete, Done) and a console row (Complete, History Older/Newer, Page Up/Down)
that appears while typing into guis/console.rui.
"""
from __future__ import annotations

import retained_key_glyphs as glyphs

COLUMNS, ROWS = 11, 4
KEYS = COLUMNS * ROWS
CANVAS_W = 960.0
KEY_W, KEY_H, GAP = 50.0, 38.0, 4.0          # dp
PAD = 12.0                                    # dp
INNER_W = COLUMNS * KEY_W + (COLUMNS - 1) * GAP
PANEL_W = INNER_W + 2 * PAD
PANEL_H = (ROWS + 1) * KEY_H + ROWS * GAP + 2 * PAD
MARGIN = 20.0                                 # dp
CONSOLE_H = PANEL_H + KEY_H + GAP             # dp
FIRST_FOCUS = 2 * COLUMNS + 5
PLACEHOLDER = "#str_20128"

# Prey steel-glass palette
BACKING_BG = [0.024, 0.033, 0.048, 0.95]
RAIL = [0.702, 0.776, 0.886, 0.88]           # #B3C6E2
KEY_BG = [0.08, 0.11, 0.16, 0.82]
KEY_HOT = [0.435, 0.525, 0.631, 0.55]        # #6F86A1
KEY_PRESS = [0.435, 0.525, 0.631, 0.85]
KEY_SEL = [0.702, 0.776, 0.886, 0.35]
KEY_BORDER = [0.702, 0.776, 0.886, 0.45]
KEY_TINT = [0.85, 0.90, 0.98, 0.95]
KEY_TINT_HOT = [1.0, 1.0, 1.0, 1.0]

SPACE, DONE, SHIFT, DELETE = "#str_232771", "#str_232772", "#str_232773", "#str_232774"
COMPLETE = "#str_233605"
HINT = 14.0                                   # dp: controller shortcut badge on function & console keys

FUNCTIONS = (
    ("shift", "oskShift", 86.0, SHIFT, ("trigger", 0), "onSectionPrevious"),
    ("layer", "oskLayer", 70.0, None, ("trigger", 1), "onSectionNext"),
    ("space", "oskSpace", 120.0, SPACE, ("face", "north"), "onTertiary"),
    ("left", "oskLeft", 50.0, None, ("bumper", 0), "onTabPrevious"),
    ("right", "oskRight", 50.0, None, ("bumper", 1), "onTabNext"),
    ("delete", "oskBackspace", 100.0, DELETE, ("face", "west"), "onSecondary"),
    ("done", "oskDone", 90.0, DONE, ("special", "menu"), "onMenuButton"),
)
assert abs(sum(w for _i, _v, w, _k, _g, _e in FUNCTIONS) + (len(FUNCTIONS) - 1) * GAP - INNER_W) < 0.01

CONSOLE_KEYS = (
    ("complete", "oskComplete", 182.0, COMPLETE, ("special", "left-stick"), "onLeftStick", None),
    ("older", "oskOlder", 98.0, None, ("special", "right-stick"), "onRightStick", (False, 1)),
    ("newer", "oskNewer", 98.0, None, None, None, (True, 1)),
    ("pageup", "oskPageUp", 98.0, None, None, None, (False, 2)),
    ("pagedown", "oskPageDown", 98.0, None, None, None, (True, 2)),
)
assert abs(sum(k[2] for k in CONSOLE_KEYS) + (len(CONSOLE_KEYS) - 1) * GAP - INNER_W) < 0.01


def _length(value: float, unit: str = "dp") -> dict:
    return {"type": "length", "value": value, "unit": unit}


def _number(value: float) -> dict:
    return {"type": "number", "value": value}


def _keyword(value: str) -> dict:
    return {"type": "keyword", "value": value}


def _colour(rgba: list[float]) -> dict:
    return {"type": "color", "value": rgba}


def _font(name: str) -> dict:
    return {"type": "font", "value": name}


def _text(value: str) -> dict:
    return {"type": "text", "value": value}


def _absolute(**edges: float) -> dict:
    return {"position": _keyword("absolute"), **{k: _length(v) for k, v in edges.items()}}


def _group(ident: str, props: dict, children: list, control: dict | None = None) -> dict:
    node = {"id": ident, "type": "group", "properties": props, "children": children}
    if control is not None:
        node["control"] = control
    return node


def _label(ident: str, value: str, props: dict) -> dict:
    return {"id": ident, "type": "text", "properties": {"text": _text(value), **props}}


def _point(v: float) -> dict:
    return {"fraction": 0, "dp": v}


def _path(ident: str, points: list, *, closed: bool = False, stroke_rgba: list[float] | None = None,
          width: float = 2.0) -> dict:
    commands = [{"id": f"p{i}", "op": "move" if i == 0 else "line", "points": [[round(px, 3), round(py, 3)]]}
                for i, (px, py) in enumerate(points)]
    if closed:
        commands.append({"id": "close", "op": "close"})
    out = {"id": ident, "commands": commands}
    if stroke_rgba is not None:
        out["stroke"] = {"paint": {"type": "solid", "color": _colour(stroke_rgba)},
                         "widthDp": round(width, 3), "minimumPixels": 1.0, "join": "miter", "cap": "butt"}
    return out


def _vector(ident: str, props: dict, paths: list) -> dict:
    return {"id": ident, "type": "vector", "properties": props, "paths": paths}


class _OskDoc:
    def __init__(self, ident: str):
        self.ident = ident
        self.state: dict[str, dict] = {}
        self.symbols: dict[str, list] = {}
        self.actions: dict[str, dict] = {}
        self.events: dict[str, list] = {}
        self.timelines: list[dict] = []
        self.bindings: list[dict] = []

    def session(self, verb: str) -> str:
        self.actions[verb] = {"operation": "session.menu", "arguments": {"command": verb}}
        return verb

    def bind(self, ident_or_node: str, node_or_prop: str, prop_or_expr, expr=None) -> None:
        if expr is None:
            node, prop, val = ident_or_node, node_or_prop, prop_or_expr
            ident = f"{node}.{prop}"
        else:
            ident, node, prop, val = ident_or_node, node_or_prop, prop_or_expr, expr
        self.bindings.append({"id": ident, "node": node, "property": prop, "value": val})

    def states(self, ident: str, table: dict) -> dict:
        out = {}
        for name, props in table.items():
            tl = f"{ident}-{name}"
            tracks = [{"node": node, "property": prop, "keys": [{"atMs": 0, "value": val}, {"atMs": 1, "value": val}]}
                      for node, prop, val in props]
            self.timelines.append({"id": tl, "durationMs": 1, "tracks": tracks})
            out[name] = tl
        return out

    def build(self, root: dict) -> dict:
        for edge in ("safeLeft", "safeTop", "safeRight", "safeBottom"):
            self.state[f"view.{edge}"] = {"type": "number", "initial": 0, "view": edge}
        out = {
            "format": "retained-ui",
            "version": 1,
            "id": self.ident,
            "canvas": {"height": 720, "minWidth": 960},
            "state": self.state,
            "actions": self.actions,
            "events": self.events,
            "bindings": self.bindings,
            "timelines": self.timelines,
            "root": root,
        }
        if self.symbols:
            out["symbols"] = self.symbols
        return out


def _shortcut_hint(doc: _OskDoc, ident: str, glyph_spec: tuple, left: float = 4.0, top: float | None = None) -> dict:
    kind, val = glyph_spec
    kwargs = {"size_dp": HINT}
    if kind == "face":
        kwargs["face"] = val
    elif kind == "bumper":
        kwargs["shoulder"] = val
    elif kind == "trigger":
        kwargs["shoulder"] = val
        kwargs["trigger"] = True
    elif kind == "special":
        kwargs["special"] = val
    y = (KEY_H - HINT) / 2 if top is None else top
    return _group(f"{ident}-hint", {
        **_absolute(left=left, top=y, width=HINT * 1.8, height=HINT),
        "display": _keyword("flex"), "flex-direction": _keyword("row"),
        "align-items": _keyword("center"), "opacity": _number(0.82),
        "pointer-events": _keyword("none"),
    }, [glyphs.prompt_glyph(doc, f"{ident}-glyph", **kwargs)])


def key_label(ident: str, key: str, width: float, size: float, left: float = 0.0) -> dict:
    return _label(f"{ident}-label", key, {
        **_absolute(left=left, top=0, width=width - left, height=KEY_H),
        "font-family": _font("chain"), "font-size": _length(size), "line-height": _length(KEY_H),
        "color": _colour(KEY_TINT), "text-align": _keyword("center"), "white-space": _keyword("pre"),
        "overflow": _keyword("hidden"), "pointer-events": _keyword("none"),
    })


def key_node(doc: _OskDoc, ident: str, left: float, top: float, width: float, parts: list,
             control: dict, worded: bool = True, selectable: bool = False) -> dict:
    bg = _group(f"{ident}-bg", {
        **_absolute(left=0, top=0, width=width, height=KEY_H),
        "background-color": _colour(KEY_BG), "border-width": _length(1), "border-color": _colour(KEY_BORDER),
        "box-sizing": _keyword("border-box"), "pointer-events": _keyword("none"),
    }, [])
    hot = _group(f"{ident}-hot", {
        **_absolute(left=0, top=0, width=width, height=KEY_H),
        "background-color": _colour(KEY_HOT), "border-width": _length(1), "border-color": _colour(RAIL),
        "box-sizing": _keyword("border-box"), "opacity": _number(0), "pointer-events": _keyword("none"),
    }, [])
    children = [bg, hot]
    if selectable:
        sel = _group(f"{ident}-sel", {
            **_absolute(left=1, top=1, width=width - 2, height=KEY_H - 2),
            "background-color": _colour(KEY_SEL), "display": _keyword("none"), "pointer-events": _keyword("none"),
        }, [])
        children.append(sel)
    children += parts

    def lit(hot_op: float, text_tint: list[float]) -> list:
        items = [(f"{ident}-hot", "opacity", _number(hot_op))]
        if worded:
            items.append((f"{ident}-label", "color", _colour(text_tint)))
        return items

    state_ids = doc.states(ident, {
        "default": lit(0, KEY_TINT),
        "hover": lit(0.75, KEY_TINT_HOT),
        "focus": lit(1.0, KEY_TINT_HOT),
        "pressed": lit(1.0, KEY_TINT_HOT),
        "disabled": lit(0, [0.5, 0.56, 0.66, 0.4]),
    })
    return _group(ident, {**_absolute(left=left, top=top, width=width, height=KEY_H), "opacity": _number(1)},
                  children, control={"role": "button", **control, "states": state_ids})


def arrow(ident: str, width: float, forward: bool) -> dict:
    mid_x, mid_y, reach = width / 2, KEY_H / 2, 6.0
    tip = mid_x + (reach / 2 if forward else -reach / 2)
    tail = mid_x - (reach / 2 if forward else -reach / 2)
    return _vector(f"{ident}-arrow", {**_absolute(left=0, top=0, width=width, height=KEY_H),
                                      "pointer-events": _keyword("none")},
                   [_path("chevron", [(tail, mid_y - reach), (tip, mid_y), (tail, mid_y + reach)],
                          stroke_rgba=KEY_TINT)])


def enter_arrow(ident: str, width: float) -> dict:
    mid, reach = width / 2, 11.0
    top, foot = KEY_H / 2 - 6, KEY_H / 2 + 4
    return _vector(f"{ident}-enter", {**_absolute(left=0, top=0, width=width, height=KEY_H),
                                      "display": _keyword("none"), "pointer-events": _keyword("none")}, [
        _path("stem", [(mid + reach, top), (mid + reach, foot), (mid - reach, foot)], stroke_rgba=KEY_TINT),
        _path("head", [(mid - reach + 5, foot - 5), (mid - reach, foot), (mid - reach + 5, foot + 5)], stroke_rgba=KEY_TINT),
    ])


def chevrons(ident: str, width: float, down: bool, count: int) -> dict:
    mid_x, reach, step = width / 2, 6.0, 5.0
    first = KEY_H / 2 - (count - 1) * step / 2
    paths = []
    for index in range(count):
        y = first + index * step
        tip, tail = (y + reach / 2, y - reach / 2) if down else (y - reach / 2, y + reach / 2)
        paths.append(_path(f"chevron{index}", [(mid_x - reach, tail), (mid_x, tip), (mid_x + reach, tail)],
                           stroke_rgba=KEY_TINT))
    return _vector(f"{ident}-arrow", {**_absolute(left=0, top=0, width=width, height=KEY_H),
                                      "pointer-events": _keyword("none")}, paths)


def keyboard_document() -> dict:
    doc = _OskDoc("openpr06.keyboard")
    doc.state.update({
        "osk.pick": {"type": "number", "initial": -1},
        "osk.shift": {"type": "boolean", "initial": False},
        "osk.top": {"type": "boolean", "initial": False},
        "osk.layerName": {"type": "string", "initial": ""},
        "osk.console": {"type": "boolean", "initial": False},
    })
    console = {"state": "osk.console"}
    doc.session("oskKey")
    doc.session("oskCancel")
    keys = []
    for index in range(KEYS):
        ident, state = f"osk-key-{index}", f"osk.key{index}"
        doc.state[state] = {"type": "string", "initial": ""}
        doc.events[f"oskKey{index}"] = [{"op": "setState", "values": {"osk.pick": index}},
                                        {"op": "action", "action": "oskKey"}]
        row, column = divmod(index, COLUMNS)
        caption = key_label(ident, PLACEHOLDER, KEY_W, 18)
        doc.bind(f"{ident}-label.text", f"{ident}-label", "text", {"state": state})
        keys.append(key_node(doc, ident, PAD + column * (KEY_W + GAP), PAD + row * (KEY_H + GAP), KEY_W, [caption],
                             {"label": SPACE, "event": f"oskKey{index}"}))

    left, top = PAD, PAD + ROWS * (KEY_H + GAP)
    for name, verb, width, key, glyph_spec, shortcut in FUNCTIONS:
        ident = f"osk-{name}"
        doc.session(verb)
        doc.events[f"{verb}Pressed"] = [{"op": "action", "action": verb}]
        doc.events[shortcut] = [{"op": "action", "action": verb}]
        hint = _shortcut_hint(doc, ident, glyph_spec, left=2.0 if name in ("left", "right") else 5.0,
                              top=2.0 if name in ("left", "right") else None)
        if name in ("left", "right"):
            parts = [arrow(ident, width, name == "right")]
        elif key is None:
            parts = [key_label(ident, PLACEHOLDER, width, 14, HINT + 6)]
            doc.bind(f"{ident}-label.text", f"{ident}-label", "text", {"state": "osk.layerName"})
        else:
            parts = [key_label(ident, key, width, 13, HINT + 6)]
            if name == "done":
                parts[0]["properties"]["display"] = _keyword("block")
                parts.append(enter_arrow(ident, width))
                doc.bind(f"{ident}-label.display", f"{ident}-label", "display",
                         {"op": "select", "args": [console, "none", "block"]})
                doc.bind(f"{ident}-enter.display", f"{ident}-enter", "display",
                         {"op": "select", "args": [console, "block", "none"]})
        keys.append(key_node(doc, ident, left, top, width, [*parts, hint],
                             {"label": key or SPACE, "event": f"{verb}Pressed"},
                             worded=name not in ("left", "right"), selectable=(name == "shift")))
        left += width + GAP

    left, top = PAD, PAD + (ROWS + 1) * (KEY_H + GAP)
    for name, verb, width, key, glyph_spec, shortcut, arrow_shape in CONSOLE_KEYS:
        ident = f"osk-{name}"
        doc.session(verb)
        doc.events[f"{verb}Pressed"] = [{"op": "action", "action": verb}]
        if shortcut:
            doc.events[shortcut] = [{"op": "if", "condition": console, "then": [{"op": "action", "action": verb}]}]
        parts = [chevrons(ident, width, *arrow_shape)] if arrow_shape else [key_label(ident, key, width, 13, HINT + 6)]
        if glyph_spec is not None:
            parts.append(_shortcut_hint(doc, ident, glyph_spec, left=5.0))
        node = key_node(doc, ident, left, top, width, parts,
                        {"label": key or SPACE, "event": f"{verb}Pressed"}, worded=key is not None)
        node["properties"]["display"] = _keyword("none")
        doc.bind(f"{ident}.display", ident, "display", {"op": "select", "args": [console, "block", "none"]})
        keys.append(node)
        left += width + GAP

    doc.bind("osk-shift-sel.display", "osk-shift-sel", "display",
             {"op": "select", "args": [{"state": "osk.shift"}, "block", "none"]})
    doc.events["onBack"] = [{"op": "action", "action": "oskCancel"}]
    doc.events["onActivate"] = [{"op": "focus", "control": f"osk-key-{FIRST_FOCUS}"}]

    backing = _group("osk-backing", {
        **_absolute(left=0, top=0, width=PANEL_W), "height": _length(100, "%"),
        "background-color": _colour(BACKING_BG), "border-width": _length(1),
        "border-color": _colour(RAIL), "box-sizing": _keyword("border-box"),
        "pointer-events": _keyword("none"),
    }, [])
    foot, head, console_foot = 720 - PANEL_H - MARGIN, MARGIN, 720 - CONSOLE_H - MARGIN
    panel = _group("osk-panel", _absolute(left=(CANVAS_W - PANEL_W) / 2, top=foot, width=PANEL_W, height=PANEL_H),
                   [backing, *keys])
    doc.bind("osk-panel.top", "osk-panel", "top", {
        "op": "select", "args": [{"state": "osk.top"}, head,
                                 {"op": "select", "args": [console, console_foot, foot]}],
    })
    doc.bind("osk-panel.height", "osk-panel", "height", {"op": "select", "args": [console, CONSOLE_H, PANEL_H]})
    stage = _group("osk-stage", {
        **_absolute(top=0, width=CANVAS_W, height=720), "left": _length(50, "%"),
        "margin-left": _length(-CANVAS_W / 2),
    }, [panel])
    safe = _group("osk-safe", {**_absolute(left=0, top=0, right=0, bottom=0), "pointer-events": _keyword("none")}, [stage])
    for edge, prop in (("safeLeft", "left"), ("safeTop", "top"), ("safeRight", "right"), ("safeBottom", "bottom")):
        doc.bind(f"osk-safe.{prop}", "osk-safe", prop, {"state": f"view.{edge}"})
    root = _group("screen", {
        **_absolute(left=0, top=0), "width": _length(100, "%"), "height": _length(100, "%"),
        "font-family": _font("chain"), "font-size": _length(15), "color": _colour(KEY_TINT),
    }, [safe])
    return doc.build(root)
