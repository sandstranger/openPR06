# Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
"""Prey steel-glass Single Player page (guis/menu/singleplayer.rui).

Opened from the title screen's Single Player arc entry (`singlePlayer`) or from
the console (`campaignMenu`, `campaignSelect prey [chapters]`). Styled in Prey's
full-page claw frame (docs/dev/prey-ui-visual-design.md) with two top tabs:

  - New Game (#str_20553): Tommy's portrait, Campaign Progress summary card,
    Prey's skill buttons (Normal, Cherokee when unlocked via g_nightmare, and
    Casino when unlocked via g_roadhouseCompleted), and a live mode description
    panel driven by the document's `detail` subject (`sp.skillPreview`).
  - Chapters (#str_122481): OpenQ4-style Chapter Selection in Prey's steel-glass
    visual language — a 2-column framed table listing all 22 Prey campaign
    chapters with autosave/fresh-start/locked indicators, a 4:3 levelshot
    preview with locked veil, status & detail notes, an optional Normal /
    Cherokee switch for fresh starts when Cherokee is unlocked, and Start
    Chapter.

Driven by idSessionLocal::PublishCampaignChapters (src/framework/Session.cpp)
and HandleRetainedSinglePlayerRequest (src/framework/Session_menu.cpp).
"""
from __future__ import annotations

CHAPTER_ROWS = 22                       # SESSION_PREY_CHAPTERS in Session.cpp
TITLE = "#str_122480"                   # Single Player
SP_BOOK = (25, 55, 570, 370)            # matches OPTIONS_BOOK and MP_BOOK
SP_TABS_BOX = (65, 35, 490, 20)         # two 245 u top tabs, leaving Q/LB and E/RB room
SP_TABS = ("#str_20553", "#str_122481") # New Game, Chapters

DARK_RECESS = [0.03, 0.05, 0.08, 0.92]
MUTED_SLATE = [0.5608, 0.6392, 0.7412, 0.85]  # #8FA3BD at 0.85


def _lock_paths(ui, w: float, h: float, tint: list[float]) -> list[dict]:
    """Crisp steel-glass vector padlock paths (14x14 coordinate space scaled to w x h)."""
    scale = (w / 14.0 * ui.U, h / 14.0 * ui.U)
    shackle_d = "M4.3 6.3V4.5C4.3 2.75 5.5 1.6 7.0 1.6C8.5 1.6 9.7 2.75 9.7 4.5V6.3"
    body_d = ui.rounded_d(2.5, 6.0, 9.0, 6.6, 1.35)
    hole_d = ui.ellipse_d(7.0, 8.7, 1.05, 1.05)
    slot_d = "M6.45 9.2H7.55V11.2H6.45Z"
    return [
        ui.svg("shackle", shackle_d, scale=scale,
               stroke=ui.stroke(ui.solid(tint), 1.45 * (w / 14.0) * ui.U, minimum=1, join="round", cap="round")),
        ui.svg("body", body_d, scale=scale, fill=ui.solid(tint)),
        ui.svg("hole", hole_d, scale=scale, fill=ui.solid(DARK_RECESS)),
        ui.svg("slot", slot_d, scale=scale, fill=ui.solid(DARK_RECESS)),
    ]


def _lock_icon(ui, ident: str, box: tuple, tint: list[float]) -> dict:
    x, y, w, h = box
    return ui.vector(ident, {**ui.absolute(x, y, w, h), **ui.PASSIVE}, _lock_paths(ui, w, h, tint))


def _autosave_paths(ui, w: float, h: float, tint: list[float]) -> list[dict]:
    """Crisp steel-glass vector autosave disk paths (14x14 space scaled to w x h)."""
    scale = (w / 14.0 * ui.U, h / 14.0 * ui.U)
    outer_d = "M2.0 2.0H10.1L12.1 4.0V12.1H2.0Z"
    shutter_d = "M4.1 2.0H9.3V5.4H4.1Z"
    notch_d = "M7.3 2.6H8.5V4.8H7.3Z"
    label_d = "M3.7 7.6H10.4V11.4H3.7Z"
    return [
        ui.svg("outer", outer_d, scale=scale, fill=ui.solid(tint)),
        ui.svg("shutter", shutter_d, scale=scale, fill=ui.solid(DARK_RECESS)),
        ui.svg("notch", notch_d, scale=scale, fill=ui.solid(tint)),
        ui.svg("label", label_d, scale=scale, fill=ui.solid(DARK_RECESS)),
    ]


def _fresh_paths(ui, w: float, h: float, tint: list[float]) -> list[dict]:
    """Subtle steel play chevron paths for reached chapters starting fresh."""
    scale = (w / 14.0 * ui.U, h / 14.0 * ui.U)
    tri_d = "M4.2 2.8L10.8 7.0L4.2 11.2Z"
    return [ui.svg("chevron", tri_d, scale=scale, fill=ui.solid(tint))]


def _chapter_row(ui, doc, index: int, width: float) -> dict:
    """One row of Prey's 22-chapter campaign table.

    Every row is focusable and selectable (even locked chapters) so the player
    can inspect all 22 chapters and see how to unlock locked ones. Accept on an
    unselected row selects it; Accept on the already-selected row launches it
    if open or plays the cancel sound if locked.
    """
    ident, key = f"row-{index}", f"chapter.row{index}"
    row_h = ui.ROW_H
    doc.state[f"{key}.name"] = {"type": "string", "initial": ""}
    doc.state[f"{key}.location"] = {"type": "string", "initial": ""}
    doc.state[f"{key}.open"] = {"type": "boolean", "initial": False}
    doc.state[f"{key}.saved"] = {"type": "boolean", "initial": False}

    selected = {"op": "==", "args": [{"state": "chapter.selected"}, index]}
    is_open = {"state": f"{key}.open"}
    is_saved = {"state": f"{key}.saved"}
    is_fresh = {"op": "&&", "args": [is_open, {"op": "!", "args": [is_saved]}]}
    is_locked = {"op": "!", "args": [is_open]}

    whole = (0, 0, width, row_h)
    band = ui.shown_when(doc, ui.box_fill(f"{ident}-selected", whole, ui.LIST_SELECTION, border=ui.LIST_OUTLINE), selected)
    rim = ui.box_fill(f"{ident}-rim", whole, [0, 0, 0, 0], border=ui.RAIL, opacity=ui.number(0))

    name_nodes = ui.bound(
        doc,
        ui.label(f"{ident}-name", ui.PLACEHOLDER, (6, 0, 220, row_h), ui.BODY, 0.27, ui.TEXT_LIST,
                 align="left", centre=True, overflow=ui.keyword("hidden"), **ui.ELLIPSIS),
        f"{key}.name",
    )
    status_nodes = ui.bound(
        doc,
        ui.label(f"{ident}-status", ui.PLACEHOLDER, (250, 0, 88, row_h), ui.BODY, 0.23, ui.TEXT_LIST,
                 align="left", centre=True, overflow=ui.keyword("hidden"), **ui.ELLIPSIS),
        f"{key}.location",
    )
    icon_props = {**ui.absolute(235, 4.5, 11, 11), **ui.PASSIVE}
    icons = [
        ui.shown_when(doc, ui.vector(f"{ident}-icon-save", dict(icon_props), symbol="sp.row.save"), is_saved),
        ui.shown_when(doc, ui.vector(f"{ident}-icon-fresh", dict(icon_props), symbol="sp.row.fresh"), is_fresh),
        ui.shown_when(doc, ui.vector(f"{ident}-icon-lock", dict(icon_props), symbol="sp.row.lock"), is_locked),
    ]

    # Dim locked rows via an inner content group's opacity so the hover/focus
    # timeline can own text color cleanly without any binding/timeline clash.
    content = ui.group(f"{ident}-content", {**ui.absolute(0, 0, width, row_h), "opacity": ui.number(1), **ui.PASSIVE},
                       [*name_nodes, *icons, *status_nodes])
    doc.bind(f"{ident}-content", "opacity", {"op": "select", "args": [is_open, 1.0, 0.54]})

    text_ids = [name_nodes[-1]["id"], status_nodes[-1]["id"]]

    def lit(tint: list[float], rim_on: float) -> list:
        return [(tid, "color", ui.colour(tint)) for tid in text_ids] + [(f"{ident}-rim", "opacity", ui.number(rim_on))]

    ids = doc.states(ident, {
        "default": lit(ui.TEXT_LIST, 0),
        "hover": lit(ui.TEXT_HOVER, 0),
        "focus": lit(ui.TEXT_HOVER, 1),
        "pressed": lit(ui.TEXT_HOVER, 1),
        "disabled": lit(ui.rgb("#A6BAD4", 0.3), 0),
    }, enter=1, leave=1)

    event = f"chapterRow{index}"
    doc.events[event] = [{
        "op": "if",
        "condition": selected,
        "then": [{
            "op": "if",
            "condition": is_open,
            "then": [{"op": "call", "event": "chapterStartPick"}],
            "else": [{"op": "action", "action": "soundCancel"}],
        }],
        "else": [
            {"op": "action", "action": "soundTick"},
            {"op": "setState", "values": {"chapter.pick": index}},
            {"op": "action", "action": "chapterSelect"},
        ],
    }]

    nav: dict[str, str] = {
        "up": f"row-{index - 1}" if index > 0 else "tab_sp_tab1",
        "down": f"row-{index + 1}" if index + 1 < CHAPTER_ROWS else "page_back",
        "left": ident,
        "right": "sp_chapter_start",
    }
    prompt_expr = {
        "op": "select",
        "args": [
            {"op": "&&", "args": [selected, is_open]},
            "#str_122484",
            ui.PROMPT_SELECT,
        ],
    }
    row = ui.group(
        ident,
        {
            "position": ui.keyword("relative"),
            "display": ui.keyword("none"),
            "width": ui.ul(width),
            "height": ui.ul(row_h),
            "flex-shrink": ui.number(0),
        },
        [band, rim, content],
        control=ui.control(ui.PLACEHOLDER, ids, event=event, navigation=nav, prompt=prompt_expr),
    )
    doc.bind(ident, "display", {"op": "select", "args": [{"op": "<", "args": [index, {"state": "chapter.count"}]}, "block", "none"]})
    return row


def _new_game_tab(ui, doc) -> list[dict]:
    """Tab 0: Prey's New Game skill selection, Tommy's portrait & Campaign Progress."""
    # Left column: Tommy portrait + Campaign Progress summary card.
    is_cherokee = {"op": "==", "args": [{"state": "sp.skillPreview"}, 2]}
    is_casino = {"op": "==", "args": [{"state": "sp.skillPreview"}, 3]}
    is_normal = {"op": "&&", "args": [{"op": "!", "args": [is_cherokee]}, {"op": "!", "args": [is_casino]}]}

    pbox = (47, 74, 176, 176)
    portrait_nodes = [
        ui.box_fill("sp-portrait-bg", pbox, [0, 0, 0, 0.72]),
        ui.shown_when(doc, ui.picture("sp-portrait-normal", "guis/assets/menu/players/tommy",
                                      {**ui.absolute(*pbox), **ui.PASSIVE}), is_normal),
        ui.shown_when(doc, ui.picture("sp-portrait-cherokee", "guis/assets/menu/players/tommy_wicked",
                                      {**ui.absolute(*pbox), **ui.PASSIVE}), is_cherokee),
        ui.shown_when(doc, ui.picture("sp-portrait-casino", "guis/assets/menu/players/tommy_casino",
                                      {**ui.absolute(*pbox), **ui.PASSIVE}), is_casino),
        ui.picture_frame("sp-portrait-frame", (45, 72, 180, 180)),
    ]

    # Campaign Progress card (x=45..225, y=264..404, 180x140)
    card_x, card_y, card_w, card_h = 45, 264, 180, 140
    ladder_x, ladder_y, seg_w, seg_gap, seg_h = card_x + 11, card_y + 54, 6.0, 1.25, 6.0
    ladder_nodes = []
    for i in range(CHAPTER_ROWS):
        sx = round(ladder_x + i * (seg_w + seg_gap), 2)
        ladder_nodes.append(ui.box_fill(f"sp-ladder-dim{i}", (sx, ladder_y, seg_w, seg_h), ui.rgb("#A6C4E6", 0.14)))
        ladder_nodes.append(ui.shown_when(
            doc,
            ui.box_fill(f"sp-ladder-lit{i}", (sx, ladder_y, seg_w, seg_h), ui.RAIL),
            {"state": f"chapter.row{i}.open"},
        ))

    fshot_box = (card_x + 11, card_y + 72, 60, 45)
    fshot = ui.picture("sp-furthest-shot", ui.RETAINED_GENERIC_SHOT,
                       {**ui.absolute(*fshot_box), "background-color": ui.colour([0, 0, 0, 1]), **ui.PASSIVE}, fit="cover")
    doc.bind("sp-furthest-shot", "image", {"state": "sp.furthestShot"})

    progress_card = [
        ui.box_fill("sp-progress-bg", (card_x, card_y, card_w, card_h), [0.02, 0.03, 0.045, 0.62]),
        ui.box_fill("sp-progress-accent", (card_x + 3, card_y + 4, 2, card_h - 8), ui.rgb("#B3C6E2", 0.75)),
        *ui.label("sp-progress-title", "#str_122485", (card_x + 11, card_y + 8, card_w - 20, 18),
                  ui.DISPLAY, 0.25, ui.TEXT_NAV, align="left", shadow=True, ty=-2),
        ui.box_fill("sp-progress-rule", (card_x + 11, card_y + 27, card_w - 22, 1), ui.OPT_RULE),
        *ui.label("sp-progress-label", "#str_122486", (card_x + 11, card_y + 33, 114, 16),
                  ui.BODY, 0.23, ui.TEXT_LIST, align="left", shadow=True, overflow=ui.keyword("hidden"), **ui.ELLIPSIS),
        *ui.bound(doc, ui.label("sp-progress-value", ui.PLACEHOLDER, (card_x + 122, card_y + 32, 47, 17),
                                ui.BODY, 0.27, ui.TEXT_HOVER, align="right", shadow=True), "sp.progress"),
        *ladder_nodes,
        fshot,
        ui.picture_frame("sp-furthest-frame", (fshot_box[0] - 1, fshot_box[1] - 1, fshot_box[2] + 2, fshot_box[3] + 2)),
        *ui.bound(doc, ui.label("sp-furthest-name", ui.PLACEHOLDER, (card_x + 76, card_y + 73, 95, 48),
                                ui.BODY, 0.23, ui.TEXT_VALUE, align="left", wrap=True, shadow=True), "sp.furthestName"),
        ui.picture_frame("sp-progress-frame", (card_x, card_y, card_w, card_h)),
    ]

    # Right column: Choose Skill header, Normal / Cherokee / Casino buttons, Description card.
    rx, rw = 242, 336
    head = [
        *ui.header_bar("sp-skill-head", (rx, 72, rw, 26), None),
        *ui.label("sp-skill-head-text", "#str_20205", (rx, 72, rw, 26), ui.DISPLAY, 0.38, ui.TEXT_NAV, shadow=True, ty=-4),
    ]

    doc.events["newGameNormalPick"] = [{"op": "action", "action": doc.session("newGameNormal")}]
    doc.events["newGameWickedPick"] = [{"op": "action", "action": doc.session("newGameWicked")}]
    doc.events["newGameCasinoPick"] = [{"op": "action", "action": doc.session("newGameCasino")}]

    btn_x, btn_w, btn_h = rx + 20, rw - 40, 32
    cherokee_lock = ui.shown_when(
        doc,
        _lock_icon(ui, "skill_cherokee-lock", (btn_w - 28, 9, 14, 14), ui.rgb("#B5C9E3", 0.55)),
        {"op": "!", "args": [{"state": "skill.cherokee"}]},
    )

    btn_normal = ui.button(
        doc, "skill_normal", "#str_20206", (btn_x, 110, btn_w, btn_h),
        event="newGameNormalPick", scale=0.35, detail=1, prompt="#str_20553",
        navigation={"up": "tab_sp_tab0", "down": "skill_cherokee", "left": "skill_normal", "right": "skill_normal"},
    )
    btn_cherokee = ui.button(
        doc, "skill_cherokee", "#str_41158", (btn_x, 150, btn_w, btn_h),
        event="newGameWickedPick", scale=0.35, enabled={"state": "skill.cherokee"}, extra=(cherokee_lock,),
        detail=2, prompt="#str_20553",
        navigation={"up": "skill_normal", "down": "skill_casino", "left": "skill_cherokee", "right": "skill_cherokee"},
    )
    btn_casino = ui.shown_when(
        doc,
        ui.button(
            doc, "skill_casino", "#str_41173", (btn_x, 190, btn_w, btn_h),
            event="newGameCasinoPick", scale=0.35, detail=3, prompt="#str_20553",
            navigation={"up": "skill_cherokee", "down": "page_back", "left": "skill_casino", "right": "skill_casino"},
        ),
        {"state": "skill.casino"},
    )

    # Live description panel (x=242..578, y=236..404, 336x168)
    dx, dy, dw, dh = rx, 236, rw, 168
    mode_title_expr = {"op": "select", "args": [is_cherokee, "#str_41158",
                       {"op": "select", "args": [is_casino, "#str_41173", "#str_20206"]}]}
    mode_desc_expr = {"op": "select", "args": [is_cherokee, "#str_41159",
                      {"op": "select", "args": [is_casino, "#str_41175", "#str_41174"]}]}

    locked_note = ui.shown_when(
        doc,
        ui.group("sp-cherokee-locked-note", {**ui.absolute(dx + 14, dy + 112, dw - 28, 48), **ui.PASSIVE}, [
            ui.box_fill("sp-cherokee-locked-rule", (0, 0, dw - 28, 1), ui.rgb("#BDCFE0", 0.28)),
            _lock_icon(ui, "sp-cherokee-locked-icon", (0, 10, 12, 12), MUTED_SLATE),
            *ui.label("sp-cherokee-locked-text", "#str_41159", (18, 7, dw - 46, 38),
                      ui.BODY, 0.22, ui.rgb("#A6BAD4", 0.80), align="left", wrap=True, shadow=True),
        ]),
        {"op": "!", "args": [{"state": "skill.cherokee"}]},
    )

    desc_card = [
        ui.box_fill("sp-desc-bg", (dx, dy, dw, dh), [0.02, 0.03, 0.045, 0.56]),
        *ui.bound(doc, ui.label("sp-desc-title", "#str_20206", (dx + 14, dy + 10, dw - 28, 22),
                                ui.DISPLAY, 0.31, ui.TEXT_NAV, align="left", shadow=True, ty=-2), mode_title_expr),
        ui.box_fill("sp-desc-rule", (dx + 14, dy + 33, dw - 28, 1), ui.OPT_RULE),
        *ui.bound(doc, ui.label("sp-desc-body", "#str_41174", (dx + 14, dy + 42, dw - 28, 66),
                                ui.BODY, 0.27, ui.TEXT_BUTTON, align="left", wrap=True, shadow=True), mode_desc_expr),
        locked_note,
        ui.picture_frame("sp-desc-frame", (dx, dy, dw, dh)),
    ]

    return [*portrait_nodes, *progress_card, *head, btn_normal, btn_cherokee, btn_casino, *desc_card]


def _chapters_tab(ui, doc) -> list[dict]:
    """Tab 1: Prey's 22-chapter campaign selector with levelshot, status & launch."""
    ox, oy = 37, 68
    black = [0, 0, 0, 1]
    col0_w, col1_head_w, col1_body_w = 230, 127, 109
    list_w = col0_w + 1 + col1_body_w  # 340 u
    body_h = 320

    table_nodes = [
        ui.box_fill("sp-ch-head0", (ox, oy, col0_w, 20), ui.LIST_WASH, border=black),
        *ui.label("sp-ch-head0-text", "#str_122482", (ox + 6, oy, col0_w - 8, 20),
                  ui.BODY, 0.30, ui.TEXT_HOVER, align="left", shadow=True, ty=-3),
        ui.box_fill("sp-ch-head1", (ox + col0_w + 1, oy, col1_head_w, 20), ui.LIST_WASH, border=black),
        *ui.label("sp-ch-head1-text", "#str_122483", (ox + col0_w + 7, oy, col1_head_w - 9, 20),
                  ui.BODY, 0.30, ui.TEXT_HOVER, align="left", shadow=True, ty=-3),
        ui.box_fill("sp-ch-box0", (ox, oy + 22, col0_w, body_h), ui.LIST_WASH, border=black),
        ui.box_fill("sp-ch-box1", (ox + col0_w + 1, oy + 22, col1_body_w, body_h), ui.LIST_WASH, border=black),
        ui.picture_frame("sp-ch-frame0", (ox - 2, oy - 3, 362, 24)),
        ui.picture_frame("sp-ch-frame1", (ox - 2, oy + 21, 362, body_h + 2)),
    ]

    rows = [_chapter_row(ui, doc, i, list_w) for i in range(CHAPTER_ROWS)]
    col = ui.group("sp-ch-column", {"position": ui.keyword("relative"), "display": ui.keyword("flex"),
                                    "flex-direction": ui.keyword("column")}, rows)
    viewport = ui.group("sp-ch-list", {**ui.absolute(ox, oy + 25, list_w, body_h - 6), "overflow": ui.keyword("auto")}, [col])
    sbar = ui.scrollbar(doc, "sp_ch_scroll", "sp-ch-list", (ox + list_w + 2, oy + 22, 16, body_h), "#str_122481")

    # Right column: 4:3 levelshot preview, chapter title/status/detail, optional
    # Normal/Cherokee fresh-start switch, Start Chapter button, and progress line.
    px, pw = 407, 176
    shot_box = (px + 2, 68, 172, 129)  # exact 4:3 (172x129)
    shot = ui.picture("sp-ch-shot", ui.RETAINED_GENERIC_SHOT,
                      {**ui.absolute(*shot_box), "background-color": ui.colour([0, 0, 0, 1]), **ui.PASSIVE}, fit="cover")
    doc.bind("sp-ch-shot", "image", {"state": "chapter.shot"})

    locked_veil = ui.shown_when(
        doc,
        ui.group("sp-ch-shot-locked", {**ui.absolute(*shot_box), **ui.PASSIVE}, [
            ui.box_fill("sp-ch-shot-veil", (0, 0, shot_box[2], shot_box[3]), [0.02, 0.03, 0.05, 0.62]),
            _lock_icon(ui, "sp-ch-shot-lock", ((shot_box[2] - 32) / 2, (shot_box[3] - 32) / 2, 32, 32),
                       ui.rgb("#B3C6E2", 0.90)),
        ]),
        {"op": "!", "args": [{"state": "chapter.open"}]},
    )

    ch_title = ui.bound(
        doc,
        ui.label("sp-ch-name", ui.PLACEHOLDER, (px, 203, pw, 20), ui.DISPLAY, 0.27, ui.TEXT_NAV,
                 align="center", shadow=True, overflow=ui.keyword("hidden"), **ui.ELLIPSIS),
        "chapter.name",
    )
    ch_status = ui.bound(
        doc,
        ui.label("sp-ch-status", ui.PLACEHOLDER, (px, 224, pw, 16), ui.BODY, 0.25, ui.TEXT_VALUE,
                 align="center", shadow=True, overflow=ui.keyword("hidden"), **ui.ELLIPSIS),
        "chapter.status",
    )
    doc.bind(ch_status[-1]["id"], "color", [
        {"op": "select", "args": [{"state": "chapter.saved"}, ui.TEXT_HOVER[0],
         {"op": "select", "args": [{"state": "chapter.open"}, ui.TEXT_VALUE[0], MUTED_SLATE[0]]}]},
        {"op": "select", "args": [{"state": "chapter.saved"}, ui.TEXT_HOVER[1],
         {"op": "select", "args": [{"state": "chapter.open"}, ui.TEXT_VALUE[1], MUTED_SLATE[1]]}]},
        {"op": "select", "args": [{"state": "chapter.saved"}, ui.TEXT_HOVER[2],
         {"op": "select", "args": [{"state": "chapter.open"}, ui.TEXT_VALUE[2], MUTED_SLATE[2]]}]},
        1.0,
    ])
    ch_detail = ui.bound(
        doc,
        ui.label("sp-ch-detail", ui.PLACEHOLDER, (px, 242, pw, 56), ui.BODY, 0.22, ui.TEXT_LABEL,
                 align="center", wrap=True, shadow=True),
        "chapter.detail",
    )

    # Fresh-start Normal / Cherokee switch (shown only when chapter is open,
    # has no start autosave, and Cherokee has been unlocked via g_nightmare).
    can_pick_skill = {"op": "&&", "args": [
        {"state": "chapter.open"},
        {"op": "&&", "args": [{"op": "!", "args": [{"state": "chapter.saved"}]}, {"state": "skill.cherokee"}]},
    ]}
    diff_switch = ui.two_way_switch(
        doc, "sp_chapter_wicked", (8, 16, 160, 22), "#str_122488", ("#str_20206", "#str_41158"),
        "chapter.wicked", ("chapterWickedOff", "chapterWickedOn"),
    )
    diff_switch["control"]["navigation"] = {"up": "tab_sp_tab1", "down": "sp_chapter_start", "right": "sp_chapter_wicked"}
    diff_group = ui.shown_when(
        doc,
        ui.group("sp-ch-difficulty", ui.absolute(px, 300, pw, 40), [
            *ui.label("sp-ch-diff-label", "#str_122488", (0, 0, pw, 14), ui.BODY, 0.22, ui.TEXT_LIST,
                      align="center", shadow=True),
            diff_switch,
        ]),
        can_pick_skill,
    )

    btn_start = ui.button(
        doc, "sp_chapter_start", "#str_122484", (px + 4, 352, pw - 8, 28),
        event="chapterStartPick", scale=0.30, enabled={"state": "chapter.open"}, prompt="#str_122484",
        navigation={"up": "sp_chapter_wicked", "down": "page_back", "right": "sp_chapter_start"},
    )

    foot_rule = ui.box_fill("sp-ch-foot-rule", (px + 8, 386, pw - 16, 1), ui.rgb("#BDCFE0", 0.30))
    progress_line = ui.bound(
        doc,
        ui.label("sp-ch-progress-line", ui.PLACEHOLDER, (px, 391, pw, 16), ui.BODY, 0.22, ui.TEXT_LIST,
                 align="center", shadow=True, overflow=ui.keyword("hidden"), **ui.ELLIPSIS),
        "sp.progressLine",
    )

    return [
        *table_nodes, viewport, sbar,
        shot, locked_veil, ui.picture_frame("sp-ch-shot-frame", (shot_box[0] - 2, shot_box[1] - 2, shot_box[2] + 4, shot_box[3] + 4)),
        *ch_title, *ch_status, *ch_detail, diff_group, btn_start, foot_rule, *progress_line,
    ]


def singleplayer_document(ui) -> dict:
    """Build guis/menu/singleplayer.rui."""
    doc = ui.Document("openpr06.singleplayer")
    doc.detail = {"state": "sp.skillPreview", "none": 0}
    doc.symbols["sp.row.save"] = _autosave_paths(ui, 11, 11, ui.RAIL)
    doc.symbols["sp.row.fresh"] = _fresh_paths(ui, 11, 11, ui.rgb("#A6BAD4", 0.78))
    doc.symbols["sp.row.lock"] = _lock_paths(ui, 11, 11, MUTED_SLATE)
    doc.state.update({
        "sp.tab": {"type": "number", "initial": 0},
        "sp.skillPreview": {"type": "number", "initial": 0},
        "skill.cherokee": {"type": "boolean", "initial": False, "cvar": "g_nightmare"},
        "skill.casino": {"type": "boolean", "initial": False, "cvar": "g_roadhouseCompleted"},
        "sp.reachedCount": {"type": "number", "initial": 1},
        "sp.totalCount": {"type": "number", "initial": CHAPTER_ROWS},
        "sp.progress": {"type": "string", "initial": ""},
        "sp.progressLine": {"type": "string", "initial": ""},
        "sp.furthestName": {"type": "string", "initial": ""},
        "sp.furthestShot": {"type": "string", "initial": ""},
        "chapter.count": {"type": "number", "initial": 0},
        "chapter.first": {"type": "number", "initial": 0},
        "chapter.selected": {"type": "number", "initial": 0},
        "chapter.pick": {"type": "number", "initial": -1},
        "chapter.open": {"type": "boolean", "initial": True},
        "chapter.saved": {"type": "boolean", "initial": False},
        "chapter.wicked": {"type": "boolean", "initial": False},
        "chapter.shot": {"type": "string", "initial": ""},
        "chapter.name": {"type": "string", "initial": ""},
        "chapter.status": {"type": "string", "initial": ""},
        "chapter.detail": {"type": "string", "initial": ""},
    })

    for verb in ("soundTick", "soundClick", "soundCancel", "soundTabFlip", "chapterSelect", "chapterStart"):
        doc.session(verb)

    doc.events["chapterStartPick"] = [{"op": "action", "action": "soundClick"}, {"op": "action", "action": "chapterStart"}]

    focus_chapters: list[dict] = [{"op": "focus", "control": "row-0"}]
    for i in range(1, CHAPTER_ROWS):
        focus_chapters.append({
            "op": "if",
            "condition": {"op": "==", "args": [{"state": "chapter.selected"}, i]},
            "then": [{"op": "focus", "control": f"row-{i}"}],
        })
    doc.events["spFocusNewGame"] = [{"op": "focus", "control": "skill_normal"}]
    doc.events["spFocusChapters"] = focus_chapters

    new_game_nodes = _new_game_tab(ui, doc)
    chapters_nodes = _chapters_tab(ui, doc)

    furniture, tabs = ui.mp_top_tabs(
        doc, "tab_sp", SP_BOOK, SP_TABS_BOX, list(SP_TABS), "sp.tab",
        [[{"op": "call", "event": "spFocusNewGame"}], [{"op": "call", "event": "spFocusChapters"}]],
        scale=0.31,
    )
    ui.navigate(tabs, "tab_sp_tab0", left="tab_sp_tab1", right="tab_sp_tab1", up="tab_sp_tab0", down="skill_normal")
    ui.navigate(tabs, "tab_sp_tab1", left="tab_sp_tab0", right="tab_sp_tab0", up="tab_sp_tab1", down="row-0")

    # Q / E (and gamepad LB / RB) tab switching, matching Options.
    tx, ty, tw_all, th = SP_TABS_BOX
    prev_glyph = ui.group("tabs-previous", {
        **ui.absolute(tx - 28, ty + 1, 24, th - 2),
        "display": ui.keyword("flex"), "align-items": ui.keyword("center"), **ui.PASSIVE,
    }, [ui.glyphs.prompt_glyph(doc, "tabs-previous-glyph", key_name=ui.glyphs.LABEL_KEYS["Q"], shoulder=0, size_dp=18)])
    next_glyph = ui.group("tabs-next", {
        **ui.absolute(tx + tw_all + 4, ty + 1, 26, th - 2),
        "display": ui.keyword("flex"), "align-items": ui.keyword("center"), **ui.PASSIVE,
    }, [ui.glyphs.prompt_glyph(doc, "tabs-next-glyph", key_name=ui.glyphs.LABEL_KEYS["E"], shoulder=1, size_dp=18)])
    ui.unless_touch(doc, "tabs-previous")
    ui.unless_touch(doc, "tabs-next")

    toggle_tab = [{
        "op": "if",
        "condition": {"op": "==", "args": [{"state": "sp.tab"}, 0]},
        "then": [{"op": "call", "event": "tab_sp_tab1Pick"}],
        "else": [{"op": "call", "event": "tab_sp_tab0Pick"}],
    }]
    doc.events["onTabPrevious"] = toggle_tab
    doc.events["onTabNext"] = toggle_tab

    pages = [
        ui.shown_when(doc, ui.layer("sp-page0", new_game_nodes), {"op": "==", "args": [{"state": "sp.tab"}, 0]}),
        ui.shown_when(doc, ui.layer("sp-page1", chapters_nodes), {"op": "==", "args": [{"state": "sp.tab"}, 1]}),
    ]

    contents = [
        *ui.mp_page_shade("sp-book", SP_BOOK),
        prev_glyph, next_glyph,
        *pages,
        *furniture,
        *tabs,
    ]

    focus = [{
        "op": "if",
        "condition": {"op": "==", "args": [{"state": "sp.tab"}, 1]},
        "then": [{"op": "call", "event": "spFocusChapters"}],
        "else": [{"op": "call", "event": "spFocusNewGame"}],
    }]
    page = ui.full_page(
        doc, TITLE, contents, "singlePlayerBack", focus,
        alpha=0.5,
        foot=ui.page_foot(doc, [ui.accept_prompt(doc, baseline=ui.FOOT_BASELINE)]),
        back_box=ui.PAGE_BACK_BOX, back_scale=ui.OPT_FOOT_SCALE,
        back_navigation={"left": "page_back", "right": "page_back"},
    )
    return ui.page_document(doc, page, [])
