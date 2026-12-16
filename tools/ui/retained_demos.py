"""Prey steel-glass Demos Browser (guis/menu/demos.rui).

Opened from MultiPrey -> Demos (multiplayerDemos). Styled in Prey's full-page
claw frame (docs/dev/prey-ui-visual-design.md) matching Load Game's table,
levelshot preview, detail lines, action buttons, filter tags, empty state, and
delete confirmation. Driven by idSessionLocal::PublishRetainedDemosPage and
HandleRetainedDemosRequest (src/framework/Session_menu.cpp).
"""
from __future__ import annotations

ROWS = 64                       # RETAINED_DEMO_ROWS in Session_menu.cpp
TITLE = "#str_41500"
TAGS = (
    ("demo-tag-mvd", "#str_41503", 1),
    ("demo-tag-render", "#str_41504", 2),
    ("demo-tag-legacy", "#str_41505", 3),
    ("demo-tag-incomplete", "#str_41506", 4),
)
COLUMNS = (
    ("name", "#str_41507", 0, 152),
    ("map", "#str_41509", 153, 94),
    ("date", "#str_41557", 248, 72),
    ("length", "#str_41510", 321, 63),
)


def _filter_tag(ui, doc, ident: str, key: str, value: int, x: float, y: float, w: float, h: float) -> dict:
    active = {"op": "==", "args": [{"state": "demos.filter"}, value]}
    base = ui.box_fill(f"{ident}-bg", (0, 0, w, h), ui.rgb("#0B111A", 0.78), border=ui.rgb("#6F86A1", 0.55))
    on = ui.shown_when(doc, ui.box_fill(f"{ident}-on", (0, 0, w, h), ui.rgb("#6F86A1", 0.45), border=ui.RAIL), active)
    rim = ui.box_fill(f"{ident}-rim", (0, 0, w, h), [0, 0, 0, 0], border=ui.TEXT_HOVER, opacity=ui.number(0))
    lbl = ui.label(f"{ident}-label", key, (4, 0, w - 8, h), ui.BODY, 0.25, ui.TEXT_LABEL,
                   centre=True, shadow=True, overflow=ui.keyword("hidden"), **ui.ELLIPSIS)
    event = f"demoFilterTag{value}"
    doc.events[event] = [
        {"op": "action", "action": "soundTick"},
        {"op": "setState", "values": {"demos.filter": {"op": "select", "args": [active, 0, value]}}},
        {"op": "action", "action": "filter"},
    ]
    def lit(tint: list[float], rim_on: float) -> list:
        return [(f"{ident}-label", "color", ui.colour(tint)), (f"{ident}-rim", "opacity", ui.number(rim_on))]
    ids = doc.states(ident, {
        "default": lit(ui.TEXT_LABEL, 0),
        "hover": lit(ui.TEXT_HOVER, 0.65),
        "focus": lit(ui.TEXT_HOVER, 1.0),
        "pressed": lit(ui.TEXT_HOVER, 1.0),
        "disabled": lit(ui.rgb("#A6BAD4", 0.35), 0),
    }, enter=1, leave=1)
    return ui.group(ident, ui.absolute(x, y, w, h), [base, on, rim, *lbl],
                    control=ui.control(key, ids, event=event))


def _demo_row(ui, doc, index: int, width: float) -> dict:
    ident, key = f"row-{index}", f"demos.row{index}"
    row_h = ui.ROW_H
    demo = {"op": "+", "args": [{"state": "demos.first"}, index]}
    selected = {"op": "==", "args": [{"state": "demos.selected"}, demo]}
    whole = (0, 0, width, row_h)
    band = ui.shown_when(doc, ui.box_fill(f"{ident}-selected", whole, ui.LIST_SELECTION, border=ui.LIST_OUTLINE), selected)
    rim = ui.box_fill(f"{ident}-rim", whole, [0, 0, 0, 0], border=ui.RAIL, opacity=ui.number(0))
    cells, names = [], []
    for field, _, cx, cw in COLUMNS:
        doc.state[f"{key}.{field}"] = {"type": "string", "initial": ""}
        pad_x = 6 if cx == 0 else 2
        nodes = ui.bound(doc, ui.label(f"{ident}-{field}", ui.PLACEHOLDER, (cx + pad_x, 0, cw - pad_x - 2, row_h),
                                       ui.BODY, 0.27, ui.TEXT_LIST, align="left", centre=True,
                                       overflow=ui.keyword("hidden"), **ui.ELLIPSIS), f"{key}.{field}")
        cells += nodes
        names.append(nodes[-1]["id"])
    def lit(tint: list[float], rim_on: float) -> list:
        return [(name, "color", ui.colour(tint)) for name in names] + [(f"{ident}-rim", "opacity", ui.number(rim_on))]
    ids = doc.states(ident, {
        "default": lit(ui.TEXT_LIST, 0),
        "hover": lit(ui.TEXT_HOVER, 0),
        "focus": lit(ui.TEXT_HOVER, 1),
        "pressed": lit(ui.TEXT_HOVER, 1),
        "disabled": lit(ui.rgb("#A6BAD4", 0.3), 0),
    }, enter=1, leave=1)
    event = f"demosRow{index}"
    doc.events[event] = [{
        "op": "if", "condition": selected,
        "then": [{"op": "if", "condition": {"state": "demos.canPlay"}, "then": [{"op": "call", "event": "demoPlayPick"}]}],
        "else": [
            {"op": "action", "action": "soundTick"},
            {"op": "setState", "values": {"demos.pick": index}},
            {"op": "action", "action": "select"},
        ],
    }]
    row = ui.group(ident, {
        "position": ui.keyword("relative"), "display": ui.keyword("none"),
        "width": ui.ul(width), "height": ui.ul(row_h), "flex-shrink": ui.number(0),
    }, [band, rim, *cells], control=ui.control(ui.PLACEHOLDER, ids, event=event))
    doc.bind(ident, "display", {"op": "select", "args": [{"op": "<", "args": [demo, {"state": "demos.count"}]}, "block", "none"]})
    return row


def demos_document(ui) -> dict:
    doc = ui.Document("openpr06.demos")
    doc.state.update({
        "demos.count": {"type": "number", "initial": 0},
        "demos.first": {"type": "number", "initial": 0},
        "demos.selected": {"type": "number", "initial": -1},
        "demos.pick": {"type": "number", "initial": -1},
        "demos.filter": {"type": "number", "initial": 0},
        "demos.shot": {"type": "string", "initial": ""},
        "demos.kind": {"type": "string", "initial": ""},
        "demos.status": {"type": "string", "initial": ""},
        "demos.detail": {"type": "string", "initial": ""},
        "demos.playable": {"type": "boolean", "initial": False},
        "demos.canPlay": {"type": "boolean", "initial": False},
        "demos.canDelete": {"type": "boolean", "initial": False},
        "demos.error": {"type": "string", "initial": ""},
        "demos.confirm": {"type": "string", "initial": ""},
        "demos.canOpenFolder": {"type": "boolean", "initial": False},
    })
    for action, command in (
        ("select", "demosSelect"), ("play", "demosPlay"), ("delete", "demosDelete"),
        ("refresh", "demosRefresh"), ("filter", "demosFilter"), ("newer", "demosNewer"),
        ("older", "demosOlder"), ("openFolder", "demosOpenFolder"),
    ):
        doc.actions[action] = {"operation": "session.menu", "arguments": {"command": command}}
    tick = doc.session("soundTick")
    click = doc.session("soundClick")
    doc.events["demoPlayPick"] = [{"op": "action", "action": click}, {"op": "action", "action": "play"}]
    doc.events["demoRefreshPick"] = [{"op": "action", "action": click}, {"op": "action", "action": "refresh"}]
    doc.events["demoOpenFolderPick"] = [{"op": "action", "action": click}, {"op": "action", "action": "openFolder"}]
    doc.events["demoDeleteAsk"] = [{"op": "action", "action": click}, {"op": "call", "event": "deleteModalShow"}]
    doc.events["demoClearFilter"] = [
        {"op": "action", "action": tick},
        {"op": "setState", "values": {"demos.filter": 0}},
        {"op": "action", "action": "filter"},
    ]
    doc.events["pagedOlder"] = [{"op": "focus", "control": "row-0"}]
    doc.events["pagedNewer"] = [{"op": "focus", "control": f"row-{ROWS - 1}"}]

    page_x, page_y = 30, 50
    ox, oy = page_x + 10, page_y + 38
    black = [0, 0, 0, 1]

    # Filter tags across the top of the table
    tags = []
    tag_w = 96.0
    for idx, (tid, tkey, tval) in enumerate(TAGS):
        tags.append(_filter_tag(ui, doc, tid, tkey, tval, ox + idx * (tag_w + 5), page_y + 12, tag_w, 19))

    # Table headings, column washes & picture frames
    table_nodes = []
    for index, (field, hkey, cx, cw) in enumerate(COLUMNS):
        table_nodes.append(ui.box_fill(f"demos-head{index}", (ox + cx, oy, cw, 20), ui.LIST_WASH, border=black))
        table_nodes += ui.label(f"demos-head{index}-text", hkey, (ox + cx + 6, oy, cw - 8, 20),
                                ui.BODY, 0.30, ui.TEXT_HOVER, align="left", shadow=True, ty=-3)
        table_nodes.append(ui.box_fill(f"demos-box{index}", (ox + cx, oy + 22, cw, 282), ui.LIST_WASH, border=black))
    table_nodes.append(ui.picture_frame("demos-frame0", (ox - 2, oy - 3, 403, 24)))
    table_nodes.append(ui.picture_frame("demos-frame1", (ox - 2, oy + 21, 403, 284)))

    list_w = 384.0
    rows = [_demo_row(ui, doc, i, list_w) for i in range(ROWS)]
    newer = ui.pager_row(doc, "page-newer", "#str_231116", "newer", list_w, 0.27,
                         {"op": ">", "args": [{"state": "demos.first"}, 0]})
    older = ui.pager_row(doc, "page-older", "#str_231117", "older", list_w, 0.27,
                         {"op": "<", "args": [{"op": "+", "args": [{"state": "demos.first"}, ROWS]}, {"state": "demos.count"}]})
    col = ui.group("demos-column", {"position": ui.keyword("relative"), "display": ui.keyword("flex"),
                                    "flex-direction": ui.keyword("column")}, [newer, *rows, older])
    viewport = ui.group("demos-list", {**ui.absolute(ox, oy + 25, list_w, 274), "overflow": ui.keyword("auto")}, [col])
    sbar = ui.scrollbar(doc, "demos_scroll", "demos-list", (ox + 384, oy + 22, 16, 280), TITLE)

    # Empty state inside table area when demos.count == 0
    clear_btn = ui.shown_when(doc, ui.button(doc, "demos_clearfilter", "#str_231422", (122, 92, 140, 25),
                                             event="demoClearFilter", scale=0.28),
                              {"op": "!=", "args": [{"state": "demos.filter"}, 0]})
    empty_msg = ui.bound(doc, ui.label("demos-empty-text", "#str_231115", (24, 54, list_w - 48, 34),
                                       ui.BODY, 0.26, ui.TEXT_VALUE, align="center", wrap=True, shadow=True),
                         {"op": "select", "args": [{"op": "==", "args": [{"state": "demos.filter"}, 0]}, "#str_231115", "#str_231118"]})
    empty = ui.shown_when(doc, ui.group("demos-empty", ui.absolute(ox, oy + 46, list_w, 130), [
        *ui.label("demos-empty-title", "#str_231114", (16, 24, list_w - 32, 22), ui.DISPLAY, 0.34, ui.TEXT_NAV, shadow=True),
        *empty_msg,
        clear_btn,
    ]), {"op": "==", "args": [{"state": "demos.count"}, 0]})

    # Trailing preview & metadata column (matching Load Game proportions)
    shot_box = (page_x + 426, page_y + 38, 114, 84)
    shot = ui.picture("demo-shot", ui.RETAINED_GENERIC_SHOT,
                      {**ui.absolute(*shot_box), "background-color": ui.colour([0, 0, 0, 1]), **ui.PASSIVE}, fit="cover")
    doc.bind("demo-shot", "image", {"state": "demos.shot"})

    info_x, info_y = page_x + 416, page_y + 128
    status_nodes = ui.bound(doc, ui.label("demo-status", ui.PLACEHOLDER, (0, 17, 134, 16),
                                          ui.BODY, 0.25, ui.TEXT_VALUE, align="center", shadow=True,
                                          overflow=ui.keyword("hidden"), **ui.ELLIPSIS), "demos.status")
    doc.bind(status_nodes[-1]["id"], "color", [
        {"op": "select", "args": [{"state": "demos.playable"}, ui.TEXT_VALUE[0], 0.90]},
        {"op": "select", "args": [{"state": "demos.playable"}, ui.TEXT_VALUE[1], 0.42]},
        {"op": "select", "args": [{"state": "demos.playable"}, ui.TEXT_VALUE[2], 0.36]},
        1.0,
    ])
    info = ui.shown_when(doc, ui.group("demo-info", ui.absolute(info_x, info_y, 134, 68), [
        *ui.bound(doc, ui.label("demo-kind", ui.PLACEHOLDER, (0, 0, 134, 16), ui.BODY, 0.27, ui.TEXT_HOVER,
                                align="center", shadow=True, overflow=ui.keyword("hidden"), **ui.ELLIPSIS), "demos.kind"),
        *status_nodes,
        *ui.bound(doc, ui.label("demo-detail", ui.PLACEHOLDER, (0, 34, 134, 30), ui.BODY, 0.23, ui.TEXT_LABEL,
                                align="center", wrap=True, shadow=True), "demos.detail"),
    ]), {"op": ">=", "args": [{"state": "demos.selected"}, 0]})

    btn_x = page_x + 426
    btn_play = ui.button(doc, "demo_play", "#str_41512", (btn_x, page_y + 204, 114, 25),
                         event="demoPlayPick", scale=0.32, enabled={"state": "demos.canPlay"})
    btn_delete = ui.button(doc, "demo_delete", "#str_41513", (btn_x, page_y + 234, 114, 25),
                           event="demoDeleteAsk", scale=0.32, enabled={"state": "demos.canDelete"})
    btn_refresh = ui.button(doc, "demo_refresh", "#str_41514", (btn_x, page_y + 264, 114, 25),
                            event="demoRefreshPick", scale=0.32)
    btn_folder = ui.shown_when(doc, ui.button(doc, "demo_openfolder", "#str_234156", (btn_x, page_y + 294, 114, 24),
                                              event="demoOpenFolderPick", scale=0.27),
                               {"state": "demos.canOpenFolder"})
    error = ui.shown_when(doc, ui.group("demo-error", ui.absolute(info_x, page_y + 324, 134, 36),
                                        ui.bound(doc, ui.label("demo-error-text", ui.PLACEHOLDER, (0, 0, 134, 36),
                                                               ui.BODY, 0.23, [0.95, 0.48, 0.44, 1.0], wrap=True, shadow=True),
                                                 "demos.error")),
                          {"op": "!=", "args": [{"state": "demos.error"}, ""]})

    doc.events["onSecondary"] = [{"op": "if", "condition": {"state": "demos.canDelete"},
                                  "then": [{"op": "call", "event": "demoDeleteAsk"}]}]
    focus = [{"op": "focus", "control": "demo_refresh"},
             {"op": "if", "condition": {"op": ">", "args": [{"state": "demos.count"}, 0]},
              "then": [{"op": "focus", "control": "row-0"}]}]
    contents = [
        ui.box_fill("demos-wash", (page_x, page_y, 555, 370), ui.PAGE_WASH),
        *tags, *table_nodes, viewport, sbar, empty,
        shot, ui.picture_frame("demo-shot-frame", shot_box), info,
        btn_play, btn_delete, btn_refresh, btn_folder, error,
    ]
    page = ui.full_page(doc, TITLE, contents, "demosBack", focus,
                        foot=ui.page_foot(doc, [ui.accept_prompt(doc, baseline=ui.FOOT_BASELINE)]),
                        back_box=ui.PAGE_BACK_BOX, back_scale=ui.OPT_FOOT_SCALE)
    dialogs = [ui.confirm(doc, "deleteModal", {"state": "demos.confirm"}, "#str_41513", "delete")]
    return ui.page_document(doc, page, dialogs)
