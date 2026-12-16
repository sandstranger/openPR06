"""The pull-down console's retained presentation (guis/console.rui), styled to
Prey's steel-glass interface (docs/dev/prey-ui-visual-design.md).

The console keeps its own model and input (src/framework/Console.cpp): the
scrollback, the edit line, history, completion and selection. This document
presents them in cool steel-glass slate (#06090F / #B3C6E2 / #B8C9E6 / #CCDEFA)
with crisp 1 dp rails and Profont monospace log rows.
"""
from __future__ import annotations

# The figures src/framework/ConsolePresentation.h holds too
# (tools/tests/console_presentation_contract.py keeps them equal).
ROWS = 44                 # log rows: a full-height console at 720 dp
SEGMENTS = 4              # coloured runs a row draws; the rest take the last run's colour
NOTIFY_ROWS = 4           # the console's NUM_CON_TIMES
COMPLETION_ROWS = 8       # the console's CON_COMPLETION_MAX_VISIBLE
ROW_H = 16.0              # dp: a log row
LOG_FONT = 13.0
INPUT_FONT = 14.0
HEADER_H = 30.0           # dp: the title band
FIELD_H = 32.0            # dp: the edit line's field
FIELD_GAP = 8.0           # dp: under and over it
FOOTER_H = FIELD_H + 2 * FIELD_GAP
SIDE = 20.0               # dp: the content's inset from the safe area's sides
SCROLL_W = 10.0           # dp: the scrollbar's lane at the log's trailing side
COMP_ROW_H = 20.0         # dp: a completion row
COMP_PAD = 4.0            # dp: the completion card's inset over and under its rows
COMP_FOOTER_H = 22.0      # dp: the completion card's metadata footer bar
COMP_DEFAULT_X = SIDE + 22.0  # dp: default left anchor aligned to edit text start
RULER = 100.0             # dp: the ruler's side, how the console converts its units to dp

TITLE = "#str_233604"     # Console
PLACEHOLDER = "#str_20128"

# Prey steel-glass console palette (docs/dev/prey-ui-visual-design.md).
ACCENT = [0.702, 0.776, 0.886, 1.0]        # #B3C6E2 steel rail
ACCENT_BRIGHT = [0.800, 0.871, 0.980, 1.0] # #CCDEFA bright ice-blue
VALUE = [0.722, 0.788, 0.902, 1.0]         # #B8C9E6 slate value
BODY_TOP = [0.020, 0.028, 0.042, 0.94]     # dark steel glass top
BODY_BOT = [0.028, 0.040, 0.058, 0.91]     # dark steel glass foot
RAIL = [0.702, 0.776, 0.886, 0.88]         # 1 dp bottom rail
RIM = [0.435, 0.525, 0.631, 0.30]          # #6F86A1 cool drop glow
RIM_ZERO = [0.435, 0.525, 0.631, 0.0]
TEXT_TITLE = [0.800, 0.871, 0.980, 0.88]
TEXT_TERTIARY = [0.680, 0.755, 0.860, 0.78]
INSET = [0.032, 0.045, 0.068, 0.94]
SELECTION = [0.435, 0.565, 0.745, 0.44]
CLEAR = [0.0, 0.0, 0.0, 0.0]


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


def _typeface(face: str, size: float, line: float, tint: list[float]) -> dict:
    return {"font-family": _font(face), "font-size": _length(size), "line-height": _length(line),
            "color": _colour(tint)}


def _group(ident: str, props: dict, children: list) -> dict:
    return {"id": ident, "type": "group", "properties": props, "children": children}


def _label(ident: str, text_value: str, props: dict) -> dict:
    return {"id": ident, "type": "text", "properties": {"text": _text(text_value), **props}}


def _point(coord) -> dict:
    if isinstance(coord, dict):
        return {"fraction": coord.get("fraction", 0), "dp": coord.get("dp", 0)}
    return {"fraction": 0, "dp": coord}


def _path(ident: str, points: list, *, closed: bool = True, fill: dict | None = None, stroke: dict | None = None) -> dict:
    commands = [{"id": f"p{i}", "op": "move" if i == 0 else "line", "points": [[px, py]]}
                for i, (px, py) in enumerate(points)]
    if closed:
        commands.append({"id": "close", "op": "close"})
    out = {"id": ident, "commands": commands}
    if fill is not None:
        out["fill"] = fill
    if stroke is not None:
        out["stroke"] = stroke
    return out


def _solid(rgba: list[float]) -> dict:
    return {"type": "solid", "color": _colour(rgba)}


def _stroke(paint: dict, width: float, *, minimum: float = 1.0) -> dict:
    return {"paint": paint, "widthDp": round(width, 3), "minimumPixels": minimum, "join": "miter", "cap": "butt"}


def _vector(ident: str, props: dict, paths: list) -> dict:
    return {"id": ident, "type": "vector", "properties": props, "paths": paths}


def S(name: str) -> dict:
    return {"state": name}


def op(name: str, *args) -> dict:
    return {"op": name, "args": list(args)}


def shown(condition) -> dict:
    return op("select", condition, "block", "none")


def packed_colour(state: str, alpha: float) -> list:
    value = S(state)
    red = op("floor", op("/", value, 65536))
    green = op("-", op("floor", op("/", value, 256)), op("*", red, 256))
    blue = op("-", value, op("*", op("floor", op("/", value, 256)), 256))
    return [op("/", red, 255), op("/", green, 255), op("/", blue, 255), alpha]


class _ConsoleDoc:
    def __init__(self, ident: str):
        self.ident = ident
        self.state: dict[str, dict] = {}
        self.bindings: list[dict] = []

    def declare(self, name: str, kind: str, initial) -> str:
        self.state[name] = {"type": kind, "initial": initial}
        return name

    def bind(self, ident: str, node: str, prop: str, expr) -> None:
        self.bindings.append({"id": ident, "node": node, "property": prop, "value": expr})

    def build(self, root: dict) -> dict:
        for edge in ("safeLeft", "safeTop", "safeRight", "safeBottom"):
            self.state[f"view.{edge}"] = {"type": "number", "initial": 0, "view": edge}
        return {
            "format": "retained-ui",
            "version": 1,
            "id": self.ident,
            "canvas": {"height": 720},
            "state": self.state,
            "bindings": self.bindings,
            "timelines": [],
            "root": root,
        }


def bound_text(doc: _ConsoleDoc, ident: str, state: str, props: dict) -> dict:
    node = _label(ident, PLACEHOLDER, props)
    doc.bind(f"{ident}.text", ident, "text", S(state))
    return node


def segments(doc: _ConsoleDoc, prefix: str, state: str, size: float, line: float) -> list:
    runs = []
    for j in range(SEGMENTS):
        ident = f"{prefix}-s{j}"
        doc.declare(f"{state}s{j}", "string", "")
        doc.declare(f"{state}c{j}", "number", 0xDCE6F5)
        run = bound_text(doc, ident, f"{state}s{j}", {
            **_typeface("profont", size, line, [0.86, 0.90, 0.96, 0.94]),
            "white-space": _keyword("pre"), "display": _keyword("block"),
            "flex-shrink": _number(0), "pointer-events": _keyword("none"),
        })
        doc.bind(f"{ident}.color", ident, "color", packed_colour(f"{state}c{j}", 0.94))
        runs.append(run)
    return runs


def flex_row(ident: str, children: list, props: dict) -> dict:
    return _group(ident, {"display": _keyword("flex"), "flex-direction": _keyword("row"),
                          "align-items": _keyword("flex-start"), **props}, children)


def log_rows(doc: _ConsoleDoc) -> dict:
    doc.declare("con.scroll", "number", 0)
    rows = []
    for i in range(ROWS):
        ident, state = f"con-row-{i}", f"con.r{i}"
        doc.declare(f"{state}sl", "number", 0)
        doc.declare(f"{state}sw", "number", 0)
        band = _group(f"{ident}-sel", {
            **_absolute(left=0, top=1, width=0, height=ROW_H - 2),
            "display": _keyword("none"), "background-color": _colour(SELECTION),
            "pointer-events": _keyword("none"),
        }, [])
        doc.bind(f"{ident}-sel.left", f"{ident}-sel", "left", S(f"{state}sl"))
        doc.bind(f"{ident}-sel.width", f"{ident}-sel", "width", S(f"{state}sw"))
        doc.bind(f"{ident}-sel.display", f"{ident}-sel", "display", shown(op(">", S(f"{state}sw"), 0)))
        text = flex_row(f"{ident}-text", segments(doc, ident, state, LOG_FONT, ROW_H),
                        {**_absolute(left=0, top=0, height=ROW_H), "width": _length(100, "%"),
                         "pointer-events": _keyword("none")})
        rows.append(_group(ident, {**_absolute(left=0, bottom=i * ROW_H, height=ROW_H), "width": _length(100, "%"),
                                   "pointer-events": _keyword("none")}, [band, text]))
    stack = _group("con-rows", {**_absolute(left=0, bottom=0, height=ROWS * ROW_H), "width": _length(100, "%"),
                                "pointer-events": _keyword("none")}, rows)
    doc.bind("con-rows.bottom", "con-rows", "bottom", op("-", 0, S("con.scroll")))
    measure = _label("con-measure", PLACEHOLDER, {
        **_absolute(left=0, top=0, width=1, height=ROW_H),
        **_typeface("profont", LOG_FONT, ROW_H, CLEAR), "opacity": _number(0),
        "white-space": _keyword("pre"), "pointer-events": _keyword("none"),
    })
    return _group("con-log", {**_absolute(left=SIDE, right=SIDE + SCROLL_W, top=HEADER_H + 4, bottom=FOOTER_H + 2),
                              "overflow": _keyword("hidden"), "pointer-events": _keyword("none")}, [stack, measure])


def scrollbar(doc: _ConsoleDoc, ident: str, prefix: str, props: dict) -> dict:
    for key, initial in (("top", 0), ("size", 100), ("hover", 0)):
        doc.declare(f"{prefix}{key}", "number", initial)
    doc.declare(f"{prefix}shown", "boolean", False)
    hover = S(f"{prefix}hover")
    track = _group(f"{ident}-track", {**_absolute(right=0, top=0, width=2), "height": _length(100, "%"),
                                      "background-color": _colour([0.70, 0.78, 0.89, 0.10]),
                                      "pointer-events": _keyword("none")}, [])
    doc.bind(f"{ident}-track.width", f"{ident}-track", "width", op("+", 2, op("*", hover, 3)))
    thumb = _group(f"{ident}-thumb", {**_absolute(right=0, width=2), "top": _length(0, "%"), "height": _length(100, "%"),
                                      "background-color": _colour(RAIL), "opacity": _number(0.68),
                                      "pointer-events": _keyword("none")}, [])
    doc.bind(f"{ident}-thumb.top", f"{ident}-thumb", "top", S(f"{prefix}top"))
    doc.bind(f"{ident}-thumb.height", f"{ident}-thumb", "height", S(f"{prefix}size"))
    doc.bind(f"{ident}-thumb.width", f"{ident}-thumb", "width", op("+", 2, op("*", hover, 3)))
    doc.bind(f"{ident}-thumb.opacity", f"{ident}-thumb", "opacity", op("+", 0.68, op("*", hover, 0.3)))
    node = _group(ident, {**props, "display": _keyword("none"), "pointer-events": _keyword("none")}, [track, thumb])
    doc.bind(f"{ident}.display", ident, "display", shown(S(f"{prefix}shown")))
    return node


def below_chip(doc: _ConsoleDoc) -> dict:
    doc.declare("con.below", "number", 0)
    chevron = _vector("con-below-arrow", {**_absolute(left=8, top=7, width=8, height=6), "pointer-events": _keyword("none")},
                      [_path("chevron", [(0, 0), (4, 5), (8, 0)], closed=False, stroke=_stroke(_solid(ACCENT_BRIGHT), 1.5, minimum=1))])
    count = _label("con-below-count", PLACEHOLDER, {
        **_absolute(left=22, top=0, height=20), **_typeface("chain", 12, 20, ACCENT_BRIGHT),
        "white-space": _keyword("pre"), "pointer-events": _keyword("none"),
    })
    doc.bind("con-below-count.text", "con-below-count", "text", op("numberText", S("con.below")))
    chip = _group("con-below", {
        **_absolute(right=SIDE + SCROLL_W + 6, bottom=FOOTER_H + 8, width=64, height=20),
        "background-color": _colour([0.025, 0.036, 0.055, 0.90]), "border-width": _length(1),
        "border-color": _colour(RAIL), "display": _keyword("none"), "pointer-events": _keyword("none"),
    }, [chevron, count])
    doc.bind("con-below.display", "con-below", "display", shown(op(">", S("con.below"), 0)))
    return chip


def keyboard_key(doc: _ConsoleDoc) -> dict:
    lit = S("con.keys")
    tint = [0.80, 0.87, 0.98, 1.0]
    parts = [_path("body", [(1, 3), (19, 3), (19, 14), (1, 14)], stroke=_stroke(_solid(tint), 1.5, minimum=1))]
    for row, (y, count) in enumerate(((6, 5), (9, 5))):
        for column in range(count):
            x = 3.5 + column * 3.2
            parts.append(_path(f"k{row}{column}", [(x, y), (x + 1.6, y), (x + 1.6, y + 1.4), (x, y + 1.4)], fill=_solid(tint)))
    parts.append(_path("space", [(6, 12), (14, 12)], closed=False, stroke=_stroke(_solid(tint), 1.2, minimum=1)))
    glyph = _vector("con-keys-glyph", {**_absolute(left=6, top=7, width=20, height=17), "opacity": _number(0.60),
                                       "pointer-events": _keyword("none")}, parts)
    doc.bind("con-keys-glyph.opacity", "con-keys-glyph", "opacity",
             op("select", lit, 1, op("select", S("con.keysHot"), 0.88, 0.55)))
    band = _group("con-keys-lit", {**_absolute(left=4, top=FIELD_H - 5, width=24, height=2),
                                   "background-color": _colour(ACCENT_BRIGHT),
                                   "display": _keyword("none"), "pointer-events": _keyword("none")}, [])
    doc.bind("con-keys-lit.display", "con-keys-lit", "display", shown(lit))
    return _group("con-keys", {**_absolute(right=4, top=0, width=32, height=FIELD_H), "pointer-events": _keyword("none")},
                  [glyph, band])


def edit_line(doc: _ConsoleDoc) -> dict:
    for name in ("con.inBefore", "con.inSel", "con.inAfter", "con.inGhost"):
        doc.declare(name, "string", "")
    for name, initial in (("con.caretStart", False), ("con.caretEnd", True), ("con.caretOn", True),
                          ("con.overstrike", False), ("con.focusInput", True), ("con.keys", False),
                          ("con.keysHot", False)):
        doc.declare(name, "boolean", initial)
    entry = {**_typeface("profont", INPUT_FONT, FIELD_H, [0.95, 0.97, 1.0, 0.96]),
             "white-space": _keyword("pre"), "display": _keyword("block"),
             "flex-shrink": _number(0), "pointer-events": _keyword("none")}
    before = bound_text(doc, "con-in-before", "con.inBefore", entry)
    selected = bound_text(doc, "con-in-sel", "con.inSel", {**entry, "background-color": _colour(SELECTION)})
    after = bound_text(doc, "con-in-after", "con.inAfter", entry)
    ghost = bound_text(doc, "con-in-ghost", "con.inGhost", {**entry, "color": _colour([0.72, 0.79, 0.90, 0.42])})
    advance = 1514 / 2048 * INPUT_FONT
    carets = []
    for ident, state in (("con-caret-a", "con.caretStart"), ("con-caret-b", "con.caretEnd")):
        bar = _group(f"{ident}-bar", {**_absolute(left=0, top=(FIELD_H - 18) / 2, width=2, height=18),
                                      "background-color": _colour(ACCENT_BRIGHT), "pointer-events": _keyword("none")}, [])
        overstrike = S("con.overstrike")
        doc.bind(f"{ident}-bar.width", f"{ident}-bar", "width", op("select", overstrike, round(advance, 3), 2))
        doc.bind(f"{ident}-bar.height", f"{ident}-bar", "height", op("select", overstrike, 2, 18))
        doc.bind(f"{ident}-bar.top", f"{ident}-bar", "top",
                 op("select", overstrike, (FIELD_H + 18) / 2 - 2, (FIELD_H - 18) / 2))
        at = _group(ident, {"position": _keyword("relative"), "display": _keyword("none"), "width": _length(0),
                            "height": _length(FIELD_H), "flex-shrink": _number(0),
                            "pointer-events": _keyword("none")}, [bar])
        doc.bind(f"{ident}.display", ident, "display", shown(op("&&", S(state), S("con.caretOn"))))
        carets.append(at)
    line = flex_row("con-in-line", [before, carets[0], selected, carets[1], after, ghost],
                    {**_absolute(left=0, top=0, height=FIELD_H), "width": _length(4000),
                     "pointer-events": _keyword("none")})
    measure = _label("con-in-measure", PLACEHOLDER, {
        **_absolute(left=0, top=0, width=1, height=FIELD_H),
        **_typeface("profont", INPUT_FONT, FIELD_H, CLEAR), "opacity": _number(0),
        "white-space": _keyword("pre"), "pointer-events": _keyword("none"),
    })
    view = _group("con-in-view", {**_absolute(left=30, right=44, top=0, height=FIELD_H), "overflow": _keyword("hidden"),
                                  "pointer-events": _keyword("none")}, [line, measure])
    focus = S("con.focusInput")
    trough = _group("con-field-trough", {
        **_absolute(left=0, top=0), "width": _length(100, "%"), "height": _length(100, "%"),
        "background-color": _colour(INSET), "pointer-events": _keyword("none"),
    }, [])
    frame = _group("con-field-frame", {
        **_absolute(left=0, top=0), "width": _length(100, "%"), "height": _length(100, "%"),
        "border-width": _length(1), "border-color": _colour(ACCENT), "box-sizing": _keyword("border-box"),
        "opacity": _number(0.85), "pointer-events": _keyword("none"),
    }, [])
    doc.bind("con-field-frame.opacity", "con-field-frame", "opacity", op("select", focus, 0.85, 0.30))
    prompt = _vector("con-prompt", {**_absolute(left=11, top=(FIELD_H - 12) / 2, width=8, height=12),
                                    "pointer-events": _keyword("none")},
                     [_path("chevron", [(1, 1), (7, 6), (1, 11)], closed=False,
                            stroke=_stroke(_solid(ACCENT_BRIGHT), 2, minimum=1))])
    keys = keyboard_key(doc)
    return _group("con-field", {**_absolute(left=SIDE, right=SIDE, bottom=FIELD_GAP, height=FIELD_H),
                                "pointer-events": _keyword("none")}, [trough, frame, prompt, view, keys])


def completion(doc: _ConsoleDoc) -> dict:
    for name, initial in (("con.compX", COMP_DEFAULT_X), ("con.compW", 240), ("con.compH", 0),
                          ("con.compSel", -1), ("con.compHover", -1)):
        doc.declare(name, "number", initial)
    for name, initial in (("con.comp", False), ("con.compFooter", False)):
        doc.declare(name, "boolean", initial)
    for name in ("con.compMeta", "con.compCount"):
        doc.declare(name, "string", "")
    run_base = {**_typeface("profont", LOG_FONT, COMP_ROW_H, [0.90, 0.94, 1.0, 0.92]),
                "white-space": _keyword("pre"), "display": _keyword("block"),
                "flex-shrink": _number(0), "pointer-events": _keyword("none")}
    hit_style = {**run_base, "color": _colour(ACCENT_BRIGHT)}
    rows = []
    for i in range(COMPLETION_ROWS):
        ident, state = f"con-comp-row-{i}", f"con.cm{i}"
        for suffix in ("n", "h", "t", "v"):
            doc.declare(f"{state}{suffix}", "string", "")
        doc.declare(f"{state}m", "boolean", False)
        hover = _group(f"{ident}-hover", {**_absolute(left=0, top=0, height=COMP_ROW_H), "width": _length(100, "%"),
                                          "background-color": _colour([0.70, 0.78, 0.89, 0.12]),
                                          "display": _keyword("none"), "pointer-events": _keyword("none")}, [])
        doc.bind(f"{ident}-hover.display", f"{ident}-hover", "display",
                 shown(op("&&", op("==", S("con.compHover"), i), op("!=", S("con.compSel"), i))))
        band = _group(f"{ident}-sel", {**_absolute(left=0, top=0, height=COMP_ROW_H), "width": _length(100, "%"),
                                       "background-color": _colour(SELECTION), "display": _keyword("none"),
                                       "pointer-events": _keyword("none")}, [])
        doc.bind(f"{ident}-sel.display", f"{ident}-sel", "display", shown(op("==", S("con.compSel"), i)))
        name = bound_text(doc, f"{ident}-name", f"{state}n", run_base)
        hit = bound_text(doc, f"{ident}-hit", f"{state}h", hit_style)
        tail = bound_text(doc, f"{ident}-tail", f"{state}t", run_base)
        label_row = flex_row(f"{ident}-label", [name, hit, tail],
                             {**_absolute(left=10, top=0, height=COMP_ROW_H), "pointer-events": _keyword("none")})
        value = bound_text(doc, f"{ident}-value", f"{state}v", {
            **_absolute(right=14, top=0, height=COMP_ROW_H),
            **_typeface("profont", LOG_FONT, COMP_ROW_H, [0.72, 0.79, 0.90, 0.84]),
            "white-space": _keyword("pre"), "text-align": _keyword("right"), "pointer-events": _keyword("none"),
        })
        modified = S(f"{state}m")
        doc.bind(f"{ident}-value.color", f"{ident}-value", "color",
                 [op("select", modified, c, v) for c, v in zip(ACCENT_BRIGHT, [0.72, 0.79, 0.90, 0.84])])
        rows.append(_group(ident, {**_absolute(left=0, top=COMP_PAD + i * COMP_ROW_H, height=COMP_ROW_H),
                                   "width": _length(100, "%"), "pointer-events": _keyword("none")},
                           [hover, band, label_row, value]))
    backing = _group("con-comp-backing", {
        **_absolute(left=0, top=0), "width": _length(100, "%"), "height": _length(100, "%"),
        "background-color": _colour([0.022, 0.030, 0.044, 0.98]), "border-width": _length(1),
        "border-color": _colour(RAIL), "box-sizing": _keyword("border-box"), "pointer-events": _keyword("none"),
    }, [])
    marker = _group("con-comp-marker", {
        **_absolute(left=0, top=0, width=2.5), "height": _length(100, "%"),
        "background-color": _colour(ACCENT), "pointer-events": _keyword("none"),
    }, [])
    bar = scrollbar(doc, "con-comp-scroll", "con.cs",
                    {**_absolute(right=4, top=COMP_PAD + 2, bottom=COMP_PAD + 2, width=5)})
    doc.bind("con-comp-scroll.bottom", "con-comp-scroll", "bottom",
             op("select", S("con.compFooter"), COMP_FOOTER_H + COMP_PAD + 2, COMP_PAD + 2))
    footer_rule = _group("con-comp-footer-rule", {**_absolute(left=1, right=1, top=0, height=1),
                                                  "background-color": _colour([0.70, 0.78, 0.89, 0.16]),
                                                  "pointer-events": _keyword("none")}, [])
    footer_meta = bound_text(doc, "con-comp-meta", "con.compMeta", {
        **_absolute(left=10, right=74, top=1, height=COMP_FOOTER_H - 1),
        **_typeface("profont", 11.5, COMP_FOOTER_H - 1, [0.74, 0.81, 0.91, 0.92]),
        "white-space": _keyword("pre"), "overflow": _keyword("hidden"), "pointer-events": _keyword("none"),
    })
    footer_count = bound_text(doc, "con-comp-count", "con.compCount", {
        **_absolute(right=10, top=1, height=COMP_FOOTER_H - 1),
        **_typeface("chain", 11.5, COMP_FOOTER_H - 1, [0.72, 0.79, 0.90, 0.86]),
        "white-space": _keyword("pre"), "text-align": _keyword("right"), "pointer-events": _keyword("none"),
    })
    footer = _group("con-comp-footer", {
        **_absolute(left=1, right=1, bottom=1, height=COMP_FOOTER_H),
        "background-color": _colour([0.018, 0.026, 0.040, 0.98]), "display": _keyword("none"),
        "pointer-events": _keyword("none"),
    }, [footer_rule, footer_meta, footer_count])
    doc.bind("con-comp-footer.display", "con-comp-footer", "display", shown(S("con.compFooter")))
    card = _group("con-comp", {
        **_absolute(left=COMP_DEFAULT_X, bottom=FOOTER_H - FIELD_GAP + 4, width=240, height=0),
        "display": _keyword("none"), "overflow": _keyword("hidden"), "pointer-events": _keyword("none"),
    }, [backing, marker, *rows, bar, footer])
    doc.bind("con-comp.left", "con-comp", "left", S("con.compX"))
    doc.bind("con-comp.width", "con-comp", "width", S("con.compW"))
    doc.bind("con-comp.height", "con-comp", "height", S("con.compH"))
    doc.bind("con-comp.display", "con-comp", "display", shown(S("con.comp")))
    return card


def panel(doc: _ConsoleDoc) -> dict:
    doc.declare("con.panelH", "number", 360)
    doc.declare("con.top", "number", 0)
    doc.declare("con.version", "string", "")
    far = 1400.0
    body = [(-far, -far), ({"fraction": 1, "dp": far}, -far), ({"fraction": 1, "dp": far}, {"fraction": 1}),
            (-far, {"fraction": 1})]
    rail = [(-far, {"fraction": 1, "dp": -0.5}), ({"fraction": 1, "dp": far}, {"fraction": 1, "dp": -0.5})]
    rim = [(-far, {"fraction": 1}), ({"fraction": 1, "dp": far}, {"fraction": 1}),
           ({"fraction": 1, "dp": far}, {"fraction": 1, "dp": 16}), (-far, {"fraction": 1, "dp": 16})]
    backing = _vector("con-backing", {**_absolute(left=0, top=0), "width": _length(100, "%"), "height": _length(100, "%"),
                                      "pointer-events": _keyword("none")}, [
        _path("glow", rim, fill={"type": "linear", "from": [0, {"fraction": 1}], "to": [0, {"fraction": 1, "dp": 16}],
                                 "stops": [{"at": 0, "color": _colour(RIM)}, {"at": 1, "color": _colour(RIM_ZERO)}]}),
        _path("fill", body, fill={"type": "linear", "from": [0, 0], "to": [0, {"fraction": 1}],
                                  "stops": [{"at": 0, "color": _colour(BODY_TOP)}, {"at": 1, "color": _colour(BODY_BOT)}]}),
        _path("rail", rail, closed=False, stroke=_stroke(_solid(RAIL), 1, minimum=1)),
    ])
    marker = _group("con-title-marker", {
        **_absolute(left=SIDE - 9, top=8, width=2.5, height=14),
        "background-color": _colour(ACCENT), "pointer-events": _keyword("none"),
    }, [])
    title = _label("con-title", TITLE, {
        **_absolute(left=SIDE, top=5, height=20), **_typeface("menu", 15, 20, TEXT_TITLE),
        "white-space": _keyword("pre"), "pointer-events": _keyword("none"),
    })
    version = bound_text(doc, "con-version", "con.version", {
        **_absolute(right=SIDE, top=6, height=20), **_typeface("chain", 12, 20, TEXT_TERTIARY),
        "text-align": _keyword("right"), "white-space": _keyword("pre"), "pointer-events": _keyword("none"),
    })
    rule = _group("con-rule", {**_absolute(left=SIDE, right=SIDE, top=HEADER_H, height=1),
                               "background-color": _colour([0.70, 0.78, 0.89, 0.22]),
                               "pointer-events": _keyword("none")}, [])
    bar = scrollbar(doc, "con-scroll", "con.ls",
                    {**_absolute(right=SIDE, top=HEADER_H + 6, bottom=FOOTER_H + 4, width=SCROLL_W)})
    node = _group("con-panel", {**_absolute(left=0, top=0, height=360), "width": _length(100, "%"),
                                "pointer-events": _keyword("none")},
                  [backing, marker, title, version, rule, log_rows(doc), bar, below_chip(doc), edit_line(doc), completion(doc)])
    doc.bind("con-panel.height", "con-panel", "height", S("con.panelH"))
    doc.bind("con-panel.top", "con-panel", "top", S("con.top"))
    doc.bind("con-panel.display", "con-panel", "display", shown(S("con.open")))
    node["properties"]["display"] = _keyword("none")
    return node


def notify(doc: _ConsoleDoc) -> dict:
    rows = []
    for i in range(NOTIFY_ROWS):
        ident, state = f"con-note-{i}", f"con.n{i}"
        doc.declare(f"{state}on", "boolean", False)
        row = flex_row(ident, segments(doc, ident, state, LOG_FONT, 18), {
            "position": _keyword("relative"), "display": _keyword("none"), "height": _length(18),
            "padding-left": _length(6), "padding-right": _length(6),
            "background-color": _colour([0.02, 0.03, 0.045, 0.68]), "margin-bottom": _length(2),
            "pointer-events": _keyword("none"),
        })
        doc.bind(f"{ident}.display", ident, "display", op("select", S(f"{state}on"), "flex", "none"))
        rows.append(row)
    return _group("con-notify", {**_absolute(left=SIDE - 6, top=10), "display": _keyword("flex"),
                                 "flex-direction": _keyword("column"), "align-items": _keyword("flex-start"),
                                 "pointer-events": _keyword("none")}, rows)


def console_document() -> dict:
    doc = _ConsoleDoc("openpr06.console")
    doc.declare("con.open", "boolean", False)
    ruler = _group("con-ruler", {**_absolute(left=0, top=0, width=RULER, height=RULER),
                                 "pointer-events": _keyword("none")}, [])
    safe = _group("con-safe", {**_absolute(left=0, top=0, right=0, bottom=0), "pointer-events": _keyword("none")},
                  [notify(doc), panel(doc)])
    for edge, prop in (("safeLeft", "left"), ("safeTop", "top"), ("safeRight", "right"), ("safeBottom", "bottom")):
        doc.bind(f"con-safe.{prop}", "con-safe", prop, S(f"view.{edge}"))
    root = _group("screen", {
        **_absolute(left=0, top=0), "width": _length(100, "%"), "height": _length(100, "%"),
        "font-family": _font("profont"), "font-size": _length(LOG_FONT),
        "color": _colour([0.86, 0.90, 0.96, 0.94]), "pointer-events": _keyword("none"),
    }, [ruler, safe])
    return doc.build(root)
