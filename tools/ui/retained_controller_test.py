"""Prey steel-glass Controller Test Modal (PAD-07) for guis/menu/settings.rui.

Opened from Options -> Controls -> Controller -> Test Controller. Displays live
stick throw, deadzone and outer-deadzone rings, trigger travel bars with press
threshold markers, gyro tracking dot and calibration status, 18-button family
glyph strip, battery level, rumble test, and Steam Input notice. Driven by
idSessionLocal::UpdateControllerTestPanel (src/framework/Session_menu.cpp).
"""
from __future__ import annotations

import retained_key_glyphs as glyphs

IDENT = "controllerTestModal"
SHOW = f"{IDENT}Show"
HIDE = f"{IDENT}Hide"
TITLE = "#str_232754"
RUMBLE = "#str_232755"
CLOSE = "#str_41537"
MOTORS = ("#str_232756", "#str_232757", "#str_232758", "#str_232759")
POWER = ("#str_232760", "#str_232761", "#str_232762", "#str_232763")
NO_CONTROLLER = "#str_232764"
CALIBRATION = ("#str_232765", "#str_232766", "#str_232767")
STEAM = "#str_232768"
STRIP = (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 17, 18, 19, 20, 21, 22)

# Modal frame dimensions in 640x480 GUI units (u), scaled by ui.U (1.5 dp/u).
FRAME_W = 468.0
FRAME_H = 316.0
PAD = 24.0                    # u
STICK = 92.0                  # u: stick box
THROW = 42.0                  # u: full throw radius
SIDE = 242.0                  # u: right column for triggers, gyro, motor
BAR = 152.0                   # u: trigger bar width
GLYPH_DP = 19.0               # dp: button glyph height
DIM, LIT = 0.28, 1.0


def _st(name: str) -> dict:
    return {"state": f"controllerTest.{name}"}


def _op(name: str, *args) -> dict:
    return {"op": name, "args": list(args)}


def _choose(state: dict, keys: tuple, first: int = 1) -> dict:
    result: object = ""
    for index in reversed(range(len(keys))):
        result = _op("select", _op("==", state, first + index), keys[index], result)
    return result


def _glyph(doc, key: int) -> dict:
    name = f"controllerTest.key{key}"
    slot = glyphs.pad_slot(doc, f"ct-btn-{key}", name)
    slot["properties"].update({"display": glyphs.keyword("flex"), "opacity": glyphs.number(DIM)})
    doc.state[f"controllerTest.b{key}"] = {"type": "boolean", "initial": False}
    doc.bind(f"ct-btn-{key}", "opacity", _op("select", _st(f"b{key}"), LIT, DIM))
    return slot


def _glyph_row(ui, ident: str, left: float, top: float, width: float, slots: list, centre: bool = False) -> dict:
    return ui.group(ident, {
        **ui.absolute(left, top, width, GLYPH_DP / ui.U),
        "display": ui.keyword("flex"), "flex-direction": ui.keyword("row"),
        "align-items": ui.keyword("center"),
        "justify-content": ui.keyword("center" if centre else "flex-start"),
        "font-size": ui.length(GLYPH_DP), **ui.PASSIVE,
    }, slots)


def _stick(ui, doc, ident: str, left: float, top: float, x: str, y: str, dead: dict, outer: dict, press: int) -> list:
    U = ui.U
    mid = STICK / 2
    box_dp = STICK * U
    mid_dp = mid * U
    throw_dp = THROW * U
    ring_line = ui.stroke(ui.solid(ui.rgb("#B3C6E2", 0.55)), 1.4, minimum=1)
    hair_line = ui.stroke(ui.solid(ui.rgb("#B3C6E2", 0.16)), 1.0, minimum=1)
    whole = {**ui.absolute(0, 0, STICK, STICK), **ui.PASSIVE}

    rim = ui.vector(f"{ident}-rim", whole, [
        ui.svg("throw", ui.ellipse_d(mid, mid, THROW, THROW), fill=ui.solid([0.02, 0.03, 0.05, 0.72]), stroke=ring_line),
        ui.poly("across", [(mid_dp - throw_dp, mid_dp), (mid_dp + throw_dp, mid_dp)], closed=False, stroke=hair_line),
        ui.poly("down", [(mid_dp, mid_dp - throw_dp), (mid_dp, mid_dp + throw_dp)], closed=False, stroke=hair_line),
    ])
    outer_ring = ui.vector(f"{ident}-outer", {**whole, "transform": ui.transform()}, [
        ui.svg("limit", ui.ellipse_d(mid, mid, THROW, THROW),
               stroke=ui.stroke(ui.solid(ui.rgb("#6F86A1", 0.85)), 1.5, minimum=1)),
    ])
    doc.bind(f"{ident}-outer", "transform", [0, 0, outer, outer, 0])

    dead_ring = ui.vector(f"{ident}-dead", {**whole, "transform": ui.transform()}, [
        ui.svg("zone", ui.ellipse_d(mid, mid, THROW, THROW),
               fill=ui.solid(ui.rgb("#B3C6E2", 0.18)),
               stroke=ui.stroke(ui.solid(ui.rgb("#B3C6E2", 0.42)), 1.0, minimum=1)),
    ])
    doc.bind(f"{ident}-dead", "transform", [0, 0, dead, dead, 0])

    dot = ui.vector(f"{ident}-dot", {**whole, "transform": ui.transform()}, [
        ui.svg("at", ui.ellipse_d(mid, mid, 4.0, 4.0),
               fill=ui.solid(ui.TEXT_HOVER),
               stroke=ui.stroke(ui.solid([0.02, 0.03, 0.05, 0.9]), 1.0, minimum=1)),
    ])
    along = lambda name: _op("*", _op("clamp", _st(name), -1, 1), throw_dp)
    doc.bind(f"{ident}-dot", "transform", [along(x), along(y), 1, 1, 0])

    box = ui.group(ident, {**ui.absolute(left, top, STICK, STICK), **ui.PASSIVE}, [rim, outer_ring, dead_ring, dot])
    return [box, _glyph_row(ui, f"{ident}-press", left, top + STICK + 4, STICK, [_glyph(doc, press)], centre=True)]


def _trigger(ui, doc, ident: str, top: float, value: str, key: int, threshold: dict) -> list:
    U = ui.U
    left = SIDE + 28.0
    h = 9.0
    frame = ui.box_fill(f"{ident}-frame", (left, top + 2, BAR, h), [0.02, 0.03, 0.05, 0.72], border=ui.rgb("#B3C6E2", 0.55))
    fill = ui.group(f"{ident}-fill", {
        **ui.absolute(left + 0.5, top + 2.5, 0, h - 1),
        "background-color": ui.colour(ui.TEXT_HOVER), **ui.PASSIVE,
    })
    doc.bind(f"{ident}-fill", "width", _op("*", _op("clamp", _st(value), 0, 1), (BAR - 1) * U))
    mark = ui.group(f"{ident}-mark", {
        **ui.absolute(left, top, 1.5, h + 4),
        "background-color": ui.colour(ui.RAIL), **ui.PASSIVE,
    })
    doc.bind(f"{ident}-mark", "left", _op("+", left * U - 1, _op("*", _op("clamp", threshold, 0, 1), BAR * U)))
    return [_glyph_row(ui, f"{ident}-glyph", SIDE, top, 26, [_glyph(doc, key)]), frame, fill, mark]


def controller_test_modal(ui, doc) -> dict:
    """Prey steel-glass claw-framed Controller Test modal."""
    U = ui.U
    fx, fy = (ui.CANVAS_W - FRAME_W) / 2, (ui.CANVAS_H - FRAME_H) / 2

    doc.state[f"{IDENT}.visible"] = {"type": "boolean", "initial": False}
    doc.state.update({
        "controllerTest.present": {"type": "boolean", "initial": False},
        "controllerTest.name": {"type": "string", "initial": ""},
        "controllerTest.power": {"type": "number", "initial": 0},
        "controllerTest.battery": {"type": "number", "initial": -1},
        "controllerTest.gyro": {"type": "boolean", "initial": False},
        "controllerTest.calibration": {"type": "number", "initial": 0},
        "controllerTest.motor": {"type": "number", "initial": 0},
        "controllerTest.steam": {"type": "boolean", "initial": False},
        **{f"controllerTest.{n}": {"type": "number", "initial": 0} for n in ("lx", "ly", "rx", "ry", "lt", "rt", "gyroX", "gyroY")},
    })

    setting = lambda cvar: {"state": f"cv.{cvar}"}
    southpaw = _op("==", setting("in_joystickSouthpaw"), 1)
    dead = lambda look: _op("clamp", setting(f"in_joystick{'Look' if look else 'Move'}DeadZone"), 0.02, 0.95)
    outer = lambda look: _op("-", 1, _op("clamp", setting(f"in_joystick{'Look' if look else 'Move'}OuterDeadZone"), 0, 0.5))
    sides = lambda fn: (_op("select", southpaw, fn(True), fn(False)), _op("select", southpaw, fn(False), fn(True)))
    (left_dead, right_dead), (left_outer, right_outer) = sides(dead), sides(outer)

    click, cancel = doc.session("soundClick"), doc.session("soundCancel")
    rumble_act = doc.session("controlsRumbleTest")
    doc.events[SHOW] = [{"op": "action", "action": click}, {"op": "setState", "values": {f"{IDENT}.visible": True}}]
    doc.events[HIDE] = [{"op": "setState", "values": {f"{IDENT}.visible": False}}]
    doc.events[f"{IDENT}Close"] = [{"op": "action", "action": cancel}, {"op": "call", "event": HIDE}]
    doc.events[f"{IDENT}Rumble"] = [{"op": "action", "action": rumble_act}]

    name_nodes = ui.bound(doc, ui.label("ct-name", ui.PLACEHOLDER, (PAD, 36, SIDE - PAD - 8, 16),
                                        ui.BODY, 0.28, ui.TEXT_HOVER, align="left", centre=True, shadow=True,
                                        overflow=ui.keyword("hidden"), **ui.ELLIPSIS),
                          _op("select", _st("present"), _st("name"), NO_CONTROLLER))
    power_nodes = ui.bound(doc, ui.label("ct-power", ui.PLACEHOLDER, (SIDE, 36, 130, 16),
                                         ui.BODY, 0.25, ui.TEXT_VALUE, align="left", centre=True, shadow=True,
                                         overflow=ui.keyword("hidden"), **ui.ELLIPSIS),
                           _choose(_st("power"), POWER))

    cell_w, cell_h = 30.0, 9.0
    bat_fill = ui.group("ct-battery-fill", {
        **ui.absolute(1.5, 1.5, 0, cell_h - 3),
        "background-color": ui.colour(ui.TEXT_HOVER), **ui.PASSIVE,
    })
    doc.bind("ct-battery-fill", "width", _op("*", _op("/", _op("clamp", _st("battery"), 0, 100), 100), (cell_w - 3) * U))
    battery = ui.shown_when(doc, ui.group("ct-battery", {
        **ui.absolute(FRAME_W - PAD - cell_w - 4, 39, cell_w + 4, cell_h), **ui.PASSIVE,
    }, [
        ui.box_fill("ct-battery-cell", (0, 0, cell_w, cell_h), [0.02, 0.03, 0.05, 0.72], border=ui.RAIL),
        ui.box_fill("ct-battery-cap", (cell_w, 2.5, 2.5, cell_h - 5), ui.RAIL),
        bat_fill,
    ]), _op(">=", _st("battery"), 0))

    top = 58.0
    sticks = [
        *_stick(ui, doc, "ct-left", PAD, top, "lx", "ly", left_dead, left_outer, 13),
        *_stick(ui, doc, "ct-right", PAD + STICK + 12, top, "rx", "ry", right_dead, right_outer, 14),
    ]
    threshold = setting("in_joystickTriggerThreshold")
    triggers = [
        *_trigger(ui, doc, "ct-lt", top + 2, "lt", 16, threshold),
        *_trigger(ui, doc, "ct-rt", top + 24, "rt", 15, threshold),
    ]

    gbox = 44.0
    gtop = top + 48.0
    greach = (gbox / 2 - 4) * U
    gyro_art = ui.vector("ct-gyro-box", {**ui.absolute(0, 0, gbox, gbox), **ui.PASSIVE}, [
        ui.poly("frame", [(0, 0), (gbox * U, 0), (gbox * U, gbox * U), (0, gbox * U)],
                fill=ui.solid([0.02, 0.03, 0.05, 0.72]), stroke=ui.stroke(ui.solid(ui.rgb("#B3C6E2", 0.55)), 1.2, minimum=1)),
        ui.poly("across", [(3 * U, gbox * U / 2), ((gbox - 3) * U, gbox * U / 2)], closed=False,
                stroke=ui.stroke(ui.solid(ui.rgb("#B3C6E2", 0.16)), 1.0, minimum=1)),
        ui.poly("down", [(gbox * U / 2, 3 * U), (gbox * U / 2, (gbox - 3) * U)], closed=False,
                stroke=ui.stroke(ui.solid(ui.rgb("#B3C6E2", 0.16)), 1.0, minimum=1)),
    ])
    gyro_dot = ui.vector("ct-gyro-dot", {**ui.absolute(0, 0, gbox, gbox), "transform": ui.transform(), **ui.PASSIVE}, [
        ui.svg("at", ui.ellipse_d(gbox / 2, gbox / 2, 3.2, 3.2), fill=ui.solid(ui.TEXT_HOVER)),
    ])
    doc.bind("ct-gyro-dot", "transform", [
        _op("*", _op("clamp", _st("gyroX"), -1, 1), greach),
        _op("*", _op("clamp", _st("gyroY"), -1, 1), greach), 1, 1, 0,
    ])
    gyro_state = ui.bound(doc, ui.label("ct-gyro-state", ui.PLACEHOLDER, (gbox + 8, 2, FRAME_W - PAD - SIDE - gbox - 8, gbox - 4),
                                        ui.BODY, 0.24, ui.TEXT_LABEL, align="left", wrap=True, shadow=True),
                          _choose(_st("calibration"), CALIBRATION))
    gyro = ui.shown_when(doc, ui.group("ct-gyro", {**ui.absolute(SIDE, gtop, FRAME_W - PAD - SIDE, gbox), **ui.PASSIVE},
                                       [gyro_art, gyro_dot, *gyro_state]), _st("gyro"))

    motor_nodes = ui.bound(doc, ui.label("ct-motor", ui.PLACEHOLDER, (SIDE, top + STICK + 4, FRAME_W - PAD - SIDE, 16),
                                         ui.BODY, 0.26, ui.TEXT_HOVER, align="left", centre=True, shadow=True,
                                         overflow=ui.keyword("hidden"), **ui.ELLIPSIS),
                           _choose(_st("motor"), MOTORS))

    strip_top = top + STICK + 24.0
    strip = _glyph_row(ui, "ct-buttons", PAD, strip_top, FRAME_W - 2 * PAD, [_glyph(doc, key) for key in STRIP])

    steam_hint = ui.shown_when(doc, ui.group("ct-steam", {**ui.absolute(PAD, strip_top + 20, FRAME_W - 2 * PAD, 32), **ui.PASSIVE},
                                             ui.label("ct-steam-text", STEAM, (0, 0, FRAME_W - 2 * PAD, 32),
                                                      ui.BODY, 0.22, ui.TEXT_VALUE, align="left", wrap=True, shadow=True)),
                               _st("steam"))

    btn_y = FRAME_H - 42.0
    btn_rumble = ui.button(doc, f"{IDENT}_rumble", RUMBLE, (66, btn_y, 152, 26), event=f"{IDENT}Rumble", scale=0.30,
                           navigation={"left": f"{IDENT}_close", "right": f"{IDENT}_close"})
    btn_close = ui.button(doc, f"{IDENT}_close", CLOSE, (250, btn_y, 152, 26), event=f"{IDENT}Close", scale=0.30,
                          navigation={"left": f"{IDENT}_rumble", "right": f"{IDENT}_rumble"})

    contents = [
        ui.title_bar(f"{IDENT}-title-bar", (32, 8, FRAME_W - 64, 24)),
        *ui.label(f"{IDENT}-title", TITLE, (32, 8, FRAME_W - 64, 24), ui.DISPLAY, 0.38, ui.TEXT_NAV, shadow=True, ty=-3),
        *name_nodes, *power_nodes, battery,
        *sticks, *triggers, gyro, *motor_nodes, strip, steam_hint,
        btn_rumble, btn_close,
    ]
    frame = ui.group(f"{IDENT}-frame", ui.absolute(fx, fy, FRAME_W, FRAME_H),
                     [*ui.frame_parts(f"{IDENT}-frame", 0.88, 1), *contents])
    stage = ui.group(f"{IDENT}-stage", ui.STAGE, [frame])
    veil = ui.group(f"{IDENT}-scrim", {**ui.FULL, "background-color": ui.colour([0, 0, 0, 0.78])})
    node = ui.group(IDENT, {**ui.FULL, "display": ui.keyword("none")}, [ui.soft_focus(doc, IDENT), veil, stage],
                    modal={"initialFocus": f"{IDENT}_rumble", "back": f"{IDENT}Close"})
    doc.bind(IDENT, "display", {"op": "select", "args": [{"state": f"{IDENT}.visible"}, "block", "none"]})
    return node
