"""The retained Options page's tree (docs/dev/prey-ui-visual-design.md
section 12.5, "Options"): its four top tabs, their side tabs and, on each
page, two columns of rows under inline section headings.

The stock page (guis/mainmenu/mainmenu_options.guifragment) still holds the
retail tree for `ui_retained 0`; this tree is the retained page's own and
adds openPR06's settings to it. Each row names what it changes:

- `bind(command, label)`: a binding row. The rows' commands, in tree order,
  are PREY_CONTROLS_BINDINGS in src/framework/Session_menu.cpp.
- `toggle(cvar, label)`: No or Yes (`inverted` for a "skip" setting, Yes or No).
- `choice(cvar, label, choices, values)`: one of a language list's options.
- `slider(cvar, label, low, high, step)`.
- `verb(key, label)`: a row the session acts on (OPTION_VERBS in the
  generator), with the stock row's choices or range.
- `size(label, width_cvar, height_cvar)`: two number fields.
- `detect()`: the Quality Preset's Detect box (two slots).
- `heading(key)`: a section heading, one slot.
- `either(section, row, section, row)`: two rows in one slot, each shown in
  its section (the Audio page's software and OpenAL rows).

Every interactive row supports `tip`, the language key of the tooltip shown in
the Options page's tooltip card (section 12.5).

A setting's kind (Boolean, number or text) follows its CVar's declared type;
the engine's list of settings a page may change (FindPlayerSetting in
src/ui/UserInterfaceRetained.cpp) must hold each with the same bounds, and
the generator checks that it does.

Language keys #str_1221xx to #str_1226xx are openPR06's
(content/basepr/pak0/strings/*_openpr06.lang); the rest are retail Prey's."""
from __future__ import annotations

NO_YES, YES_NO = "#str_20152", "#str_20297"


def _tip(row: dict, tip: str | None) -> dict:
    if tip:
        row["tip"] = tip
    return row


def bind(command: str, label: str, *, tip: str | None = None) -> dict:
    return _tip({"kind": "bind", "bind": command, "label": label}, tip or "#str_231545")


def toggle(cvar: str, label: str, *, inverted: bool = False, kind: str = "boolean", tip: str | None = None) -> dict:
    return _tip({"kind": "choice", "cvar": cvar, "label": label, "choices": YES_NO if inverted else NO_YES,
                 "values": None, "type": kind}, tip)


def choice(cvar: str, label: str, choices: str, values: list, *, kind: str = "number", tip: str | None = None) -> dict:
    return _tip({"kind": "choice", "cvar": cvar, "label": label, "choices": choices,
                 "values": None if values is None else [str(v) for v in values], "type": kind}, tip)


def slider(cvar: str, label: str, low: float, high: float, step: float, *, tip: str | None = None) -> dict:
    return _tip({"kind": "slider", "cvar": cvar, "label": label, "low": low, "high": high, "step": step, "type": "number"}, tip)


def action(command: str, label: str, *, value_state: str | None = None, value_key: str | None = None,
           event: bool = False, enabled=None, tip: str | None = None) -> dict:
    row = {"kind": "action", "command": command, "label": label, "event": event}
    if value_state is not None:
        row["value_state"] = value_state
    if value_key is not None:
        row["value_key"] = value_key
    if enabled is not None:
        row["enabled"] = enabled
    return _tip(row, tip)


def info(state: str, *, name: str) -> dict:
    return {"kind": "info", "state": state, "name": name}


def verb(key: str, label: str, *, choices: str | None = None, values: list | None = None, low: float = 0, high: float = 1,
         step: float = 0.05, slide: bool = False, tip: str | None = None) -> dict:
    if slide:
        return _tip({"kind": "slider", "cvar": key, "label": label, "low": low, "high": high, "step": step}, tip)
    return _tip({"kind": "choice", "cvar": key, "label": label, "choices": choices, "values": values}, tip)


def size(label: str, width: str, height: str, *, tip: str | None = None) -> dict:
    return _tip({"kind": "size", "label": label, "fields": [{"cvar": width}, {"cvar": height}]}, tip)


def detect() -> dict:
    return {"kind": "detect", "label": "#str_41177", "button": "#str_41178"}


def heading(key: str) -> dict:
    return {"kind": "heading", "key": key}


def either(*pairs) -> dict:
    """Rows sharing a slot: (section, row) pairs."""
    return {"kind": "either", "rows": list(pairs)}


def side(key: str, left: list, right: list, *, name: str, apply: bool = False) -> dict:
    return {"key": key, "name": name, "columns": [left, right], "apply": apply}


# ------------------------------------------------------------------ Controls

CONTROLS = [
    side("#str_20211", name="movement", left=[
        heading("#str_20211"),
        bind("_forward", "#str_20214"), bind("_back", "#str_20215"), bind("_moveLeft", "#str_20216"),
        bind("_moveRight", "#str_20217"), bind("_moveUp", "#str_20218"), bind("_moveDown", "#str_20219"),
        bind("_speed", "#str_122103"), bind("_strafe", "#str_20220"),
    ], right=[
        heading("#str_20236"),
        bind("_left", "#str_20237"), bind("_right", "#str_20238"), bind("_lookUp", "#str_20239"),
        bind("_lookDown", "#str_20240"), bind("_mlook", "#str_20241"), bind("_impulse18", "#str_20242"),
    ]),
    side("#str_20229", name="combat", left=[
        heading("#str_20229"),
        bind("_attack", "#str_20230"), bind("_attackAlt", "#str_20231"), bind("_impulse15", "#str_20232"),
        bind("_impulse14", "#str_20233"), bind("_zoom", "#str_20243"), bind("_impulse25", "#str_122232"),
        bind("_weaponWheel", "#str_122316"),
        heading("#str_122102"),
        bind("_impulse16", "#str_20234"), bind("_impulse54", "#str_20235"),
    ], right=[
        heading("#str_20221"),
        bind("_impulse1", "#str_20222"), bind("_impulse2", "#str_20223"), bind("_impulse3", "#str_20224"),
        bind("_impulse4", "#str_20228"), bind("_impulse5", "#str_20225"), bind("_impulse6", "#str_20226"),
        bind("_impulse7", "#str_20227"),
    ]),
    side("#str_20244", name="system", left=[
        heading("#str_20244"),
        bind("savegame quick", "#str_20245"), bind("loadgame quick", "#str_20246"), bind("screenshot", "#str_20247"),
        bind("toggleVideo", "#str_122398"),
    ], right=[
        heading("#str_20338"),
        bind("clientMessageMode", "#str_20249"), bind("clientMessageMode 1", "#str_20250"), bind("_impulse20", "#str_20251"),
        bind("_impulse22", "#str_20252"), bind("_impulse17", "#str_20253"), bind("_impulse28", "#str_20254"),
        bind("_impulse29", "#str_20255"), bind("_impulse19", "#str_20256"),
    ]),
    side("#str_122100", name="mouse", left=[
        heading("#str_122104"),
        toggle("in_freeLook", "#str_20277", tip="#str_122500"),
        choice("m_invertLook", "#str_20274", "#str_122323", [0, 1, 2, 3], tip="#str_122501"),
        toggle("in_toggleZoom", "#str_20279", tip="#str_122502"),
        heading("#str_122100"),
        slider("sensitivity", "#str_20276", 1, 30, 0.5, tip="#str_122503"),
        slider("m_smooth", "#str_20275", 1, 8, 1, tip="#str_122504"),
        slider("m_cpi", "#str_122409", 0, 32000, 100, tip="#str_122505"),
        slider("m_filter", "#str_122410", 0, 31, 1, tip="#str_122506"),
        heading("#str_122107"),
        toggle("in_alwaysRun", "#str_122112", tip="#str_122507"),
        toggle("in_toggleCrouch", "#str_122113", tip="#str_122508"),
        toggle("in_grabKeyboard", "#str_122324", tip="#str_122509"),
        toggle("in_ignoreConsoleKey", "#str_122325", tip="#str_122510"),
    ], right=[
        heading("#str_122106"),
        slider("cl_mouseAccel", "#str_122108", 0, 5, 0.1, tip="#str_122511"),
        slider("cl_mouseAccelOffset", "#str_122109", 0, 50, 1, tip="#str_122512"),
        slider("cl_mouseAccelPower", "#str_122110", 1, 8, 0.5, tip="#str_122513"),
        slider("cl_mouseSensCap", "#str_122111", 0, 100, 1, tip="#str_122514"),
        slider("pm_zoomedSlow", "#str_122461", 1, 100, 1, tip="#str_122515"),
        heading("#str_122452"),
        action("controlsResetKeyboard", "#str_122423", tip="#str_122516"),
    ]),
    side("#str_122101", name="controller", left=[
        heading("#str_122115"),
        toggle("in_joystick", "#str_122116", tip="#str_122517"),
        choice("in_joystickLayout", "#str_122411", "#str_122412", [0, 1, 2, 3, 4], tip="#str_122518"),
        choice("in_joystickSouthpaw", "#str_122117", "#str_122118", [0, 1], tip="#str_122519"),
        choice("in_joystickResponse", "#str_122413", "#str_122414", [0, 1, 2, 3], tip="#str_122520"),
        choice("in_aimAssist", "#str_122415", "#str_122416", [0, 1, 2, 3], tip="#str_122521"),
        slider("in_joystickLookSensitivity", "#str_122120", 0.1, 4, 0.05, tip="#str_122522"),
        slider("in_joystickLookCurve", "#str_122121", 1, 3, 0.05, tip="#str_122523"),
        slider("in_joystickMoveCurve", "#str_122122", 1, 3, 0.05, tip="#str_122524"),
        toggle("in_joystickInvertLook", "#str_122123", tip="#str_122525"),
        slider("in_joystickLookDeadZone", "#str_122417", 0, 0.5, 0.01, tip="#str_122526"),
        slider("in_joystickLookOuterDeadZone", "#str_122462", 0, 0.5, 0.01, tip="#str_122527"),
        slider("in_joystickMoveDeadZone", "#str_122418", 0, 0.5, 0.01, tip="#str_122528"),
        slider("in_joystickMoveOuterDeadZone", "#str_122463", 0, 0.5, 0.01, tip="#str_122529"),
    ], right=[
        heading("#str_122451"),
        slider("in_joystickTriggerThreshold", "#str_122129", 0.05, 1, 0.05, tip="#str_122530"),
        toggle("in_joystickRumble", "#str_122130", tip="#str_122531"),
        slider("in_joystickRumbleScale", "#str_122131", 0, 2, 0.05, tip="#str_122532"),
        toggle("in_joystickAdaptiveTriggers", "#str_122419", tip="#str_122533"),
        toggle("in_joystickTriggerRumble", "#str_122420", tip="#str_122534"),
        toggle("in_joystickDirectionalRumble", "#str_122421", tip="#str_122535"),
        toggle("in_joystickLight", "#str_122464", tip="#str_122536"),
        heading("#str_122138"),
        choice("in_promptStyle", "#str_122124", "#str_122125", [0, 1, 2, 3, 4, 5], tip="#str_122537"),
        choice("in_swapConfirmBack", "#str_122126", "#str_122127", [0, 1, 2], tip="#str_122538"),
        heading("#str_122452"),
        action("controllerTestModalShow", "#str_232753", event=True, tip="#str_122539"),
        action("controlsResetController", "#str_122422", tip="#str_122540"),
    ]),
    side("#str_122424", name="gyro", left=[
        heading("#str_122132"),
        toggle("in_gyro", "#str_122133", tip="#str_122541"),
        slider("in_gyroSensitivity", "#str_122134", 0, 8, 0.1, tip="#str_122542"),
        choice("in_gyroActivation", "#str_122425", "#str_122426", [0, 1, 2, 3], tip="#str_122543"),
        choice("in_gyroSpace", "#str_122427", "#str_122428", [0, 1, 2], tip="#str_122544"),
        slider("in_gyroDeadZone", "#str_122429", 0, 0.2, 0.01, tip="#str_122545"),
        toggle("in_gyroInvertYaw", "#str_122430", tip="#str_122546"),
        toggle("in_gyroInvertPitch", "#str_122431", tip="#str_122547"),
        toggle("in_gyroMenuPointer", "#str_122432", tip="#str_122548"),
        action("controlsCalibrateGyro", "#str_122433", tip="#str_122549"),
    ], right=[
        heading("#str_122460"),
        choice("in_touchpadMode", "#str_122135", "#str_122136", [0, 1, 2, 3], tip="#str_122550"),
        slider("in_touchpadSensitivity", "#str_122137", 0, 8, 0.1, tip="#str_122551"),
        toggle("in_touchscreen", "#str_229969", tip="#str_122895"),
        choice("in_autoAim", "#str_122900", "#str_122416", [0, 1, 2, 3], tip="#str_122901"),
        heading("#str_122894"),
        slider("in_joystickLowBatteryRumbleThreshold", "#str_229970", 0, 100, 5, tip="#str_122896"),
        slider("in_joystickLowBatteryRumbleScale", "#str_229971", 0, 2, 0.05, tip="#str_122897"),
        slider("in_joystickLowBatteryNotice", "#str_232741", 0, 100, 5, tip="#str_122898"),
    ]),
    {"key": "#str_20258", "name": "profiles", "profiles": True},
]

# -------------------------------------------------------------- Game Options

GAME = [
    side("#str_122139", name="general", left=[
        heading("#str_122140"),
        toggle("g_useDDA", "#str_41097", tip="#str_122552"),
        toggle("ui_autoSwitch", "#str_122141", tip="#str_122553"),
        toggle("ui_autoReload", "#str_122394", tip="#str_122554"),
        toggle("g_autoSkipCinematics", "#str_122393", tip="#str_122555"),
        heading("#str_122142"),
        slider("g_fov", "#str_122143", 70, 130, 1, tip="#str_122556"),
        slider("cl_gunfov", "#str_122144", 0, 130, 1, tip="#str_122557"),
        toggle("cl_gunfov_adjust", "#str_122145", kind="number", tip="#str_122558"),
        toggle("ui_showGun", "#str_20266", tip="#str_122559"),
        toggle("g_showPlayerShadow", "#str_122146", tip="#str_122560"),
    ], right=[
        heading("#str_122147"),
        toggle("g_decals", "#str_20264", tip="#str_122561"),
        toggle("g_bloodEffects", "#str_122148", tip="#str_122562"),
        toggle("g_ragdollDecals", "#str_122149", tip="#str_122563"),
        toggle("g_showBrass", "#str_122150", tip="#str_122564"),
        toggle("g_muzzleFlash", "#str_122151", tip="#str_122565"),
        toggle("g_projectileLights", "#str_122152", tip="#str_122566"),
        toggle("com_profanity", "#str_41002", tip="#str_122567"),
        heading("#str_122391"),
        verb("sys_lang", "#str_122391", choices="#str_122392", values=["0", "1", "2", "3"], tip="#str_122568"),
    ]),
    side("#str_122153", name="hud", left=[
        heading("#str_122153"),
        toggle("g_showHud", "#str_20265", tip="#str_122569"),
        toggle("g_tips", "#str_122154", tip="#str_122570"),
        choice("com_showFPS", "#str_122155", "#str_122156", [0, 1, 2], tip="#str_122571"),
        heading("#str_20268"),
        choice("g_crosshair", "#str_20268", "#str_20269", list(range(9)), tip="#str_122572"),
    ], right=[
        heading("#str_20249"),
        slider("ui_chatScale", "#str_122157", 0.75, 2, 0.05, tip="#str_122573"),
        slider("ui_chatLines", "#str_122158", 2, 16, 1, tip="#str_122574"),
        slider("ui_chatAlpha", "#str_122159", 0, 1, 0.05, tip="#str_122575"),
        slider("ui_chatTime", "#str_122160", 0, 30, 1, tip="#str_122576"),
        heading("#str_122316"),
        slider("ui_weaponWheelOffset", "#str_122317", -40, 40, 1, tip="#str_122577"),
        slider("in_weaponWheelSensitivity", "#str_122318", 0.25, 16, 0.25, tip="#str_122578"),
    ]),
    side("#str_122161", name="access", left=[
        heading("#str_20267"),
        toggle("g_subtitles", "#str_20267", tip="#str_122579"),
        heading("#str_122163"),
        toggle("g_doubleVision", "#str_122164", tip="#str_122580"),
        toggle("r_underwater", "#str_122165", tip="#str_122581"),
        toggle("ui_reducedFlashing", "#str_122395", tip="#str_122582"),
        slider("ui_cinematicShake", "#str_122396", 0, 1, 0.05, tip="#str_122583"),
        slider("g_screenShake", "#str_122465", 0, 1, 0.05, tip="#str_122584"),
        slider("g_viewKick", "#str_122466", 0, 1, 0.05, tip="#str_122585"),
        toggle("g_weaponMuzzleKick", "#str_122467", tip="#str_122586"),
    ], right=[
        heading("#str_122169"),
        toggle("ui_retainedReducedMotion", "#str_122166", tip="#str_122587"),
        toggle("ui_retainedOpaqueBacking", "#str_122167", tip="#str_122588"),
        toggle("ui_retainedCueSounds", "#str_122468", tip="#str_122589"),
        slider("ui_retainedScale", "#str_122469", 0.75, 2.0, 0.05, tip="#str_122590"),
        slider("ui_retainedTextScale", "#str_122470", 1.0, 2.0, 0.05, tip="#str_122591"),
        slider("gui_textBackground", "#str_122168", 0, 1, 0.05, tip="#str_122592"),
    ]),
    side("#str_122177", name="system", left=[
        heading("#str_122177"),
        toggle("ui_menuScene", "#str_122170", tip="#str_122593"),
        toggle("con_allowConsole", "#str_122173", kind="number", tip="#str_122594"),
        toggle("ui_antialias", "#str_122326", tip="#str_122595"),
        choice("r_screenshotFormat", "#str_122174", "#str_122175", [0, 1, 2], tip="#str_122596"),
        slider("r_screenshotJpgQuality", "#str_122327", 10, 100, 5, tip="#str_122597"),
        heading("#str_122176"),
        toggle("com_skipLogoVideos", "#str_122171", tip="#str_122598"),
        toggle("com_updateCheck", "#str_122172", tip="#str_122599"),
        toggle("ui_tooltips", "#str_122328", tip="#str_122600"),
    ], right=[
        heading("#str_122397"),
        choice("com_videoFormat", "#str_122399", "#str_122400", ["mp4", "mkv", "webm", "mov", "avi", "gif"], kind="string", tip="#str_122601"),
        slider("com_videoQuality", "#str_122401", 1, 100, 1, tip="#str_122602"),
        choice("com_videoFPS", "#str_122402", "#str_122403", [24, 30, 60, 120], tip="#str_122603"),
        choice("com_videoHeight", "#str_122404", "#str_122405", [0, 480, 720, 1080, 1440, 2160], tip="#str_122604"),
        toggle("com_videoAudio", "#str_122406", tip="#str_122605"),
        choice("com_videoTiming", "#str_122407", "#str_122408", ["auto", "fixed", "realtime"], kind="string", tip="#str_122606"),
    ]),
    side("#str_234200", name="storage", left=[
        heading("#str_234200"),
        info("storage.summary", name="storage_summary"),
        choice("r_screenshotNaming", "#str_234201", "#str_234202", [0, 1], tip="#str_234227"),
        toggle("r_screenshotCopyClipboard", "#str_234203", tip="#str_234228"),
        toggle("r_screenshotNotice", "#str_234204", tip="#str_234229"),
        toggle("r_screenshotSound", "#str_234205", tip="#str_234230"),
        verb("storageScreenshotMode", "#str_234210", choices="#str_234211", values=[0, 1, 2], tip="#str_234231"),
        action("storageBrowseScreenshots", "#str_234212", value_state="storage.screenshotPathShort",
               enabled={"state": "storage.canBrowse"}, tip="#str_234231"),
        verb("storageVideoMode", "#str_234213", choices="#str_234214", values=[0, 1, 2], tip="#str_234231"),
        action("storageBrowseVideos", "#str_234215", value_state="storage.videoPathShort",
               enabled={"state": "storage.canBrowse"}, tip="#str_234231"),
        action("storageClearCache", "#str_234223", value_state="storage.cacheSize", tip="#str_122607"),
    ], right=[
        heading("#str_234206"),
        action("storageOpenScreenshots", "#str_234216", enabled={"state": "storage.canOpenFolder"}, tip="#str_234231"),
        action("storageOpenVideos", "#str_234217", enabled={"state": "storage.canOpenFolder"}, tip="#str_234231"),
        action("storageOpenSaves", "#str_234218", enabled={"state": "storage.canOpenFolder"}, tip="#str_234231"),
        action("storageOpenDemos", "#str_234219", enabled={"state": "storage.canOpenFolder"}, tip="#str_234231"),
        action("storageOpenConfig", "#str_234220", enabled={"state": "storage.canOpenFolder"}, tip="#str_234231"),
        action("storageOpenLogs", "#str_234221", enabled={"state": "storage.canOpenFolder"}, tip="#str_234231"),
        action("storageOpenCrashes", "#str_234222", enabled={"state": "storage.canOpenFolder"}, tip="#str_234231"),
    ]),
    side("#str_230120", name="vr", left=[
        heading("#str_230120"),
        choice("vr_enable", "#str_230121", "#str_233505", [0, 1, 2], tip="#str_122608"),
        action("vrDetect", "#str_233507", tip="#str_122609"),
        choice("vr_aimMode", "#str_230122", "#str_230123", [1, 0], tip="#str_122610"),
        choice("vr_leftHanded", "#str_230124", "#str_230125", [0, 1], tip="#str_122611"),
        choice("vr_turnMode", "#str_230126", "#str_230127", [0, 1], tip="#str_122612"),
        choice("vr_snapTurnAngle", "#str_230128", "#str_230129", [30, 45, 60, 90], tip="#str_122613"),
        choice("vr_moveDirection", "#str_230130", "#str_230131", [0, 1], tip="#str_122614"),
        toggle("vr_roomScale", "#str_230132", tip="#str_122615"),
        choice("vr_aimLaser", "#str_230133", "#str_230134", [0, 1, 2], tip="#str_122616"),
        choice("vr_hapticStrength", "#str_230135", "#str_230136", ["0", "0.5", "1"], kind="string", tip="#str_122617"),
        choice("vr_comfortVignette", "#str_230138", "#str_230136", ["0", "0.5", "1"], kind="string", tip="#str_122618"),
        toggle("vr_physicalCrouch", "#str_230139", tip="#str_122619"),
        choice("vr_playSpace", "#str_231760", "#str_231761", [0, 1, 2], tip="#str_122620"),
    ], right=[
        heading("#str_234133"),
        choice("vr_body", "#str_232514", "#str_232515", [0, 1, 2], tip="#str_122621"),
        choice("vr_hudMode", "#str_233560", "#str_233561", [1, 0], tip="#str_122622"),
        toggle("vr_twoHanded", "#str_230137", tip="#str_122623"),
        slider("vr_weaponPitch", "#str_234134", -45, 45, 1, tip="#str_234135"),
        slider("vr_weaponYaw", "#str_234136", -30, 30, 1, tip="#str_234137"),
        slider("vr_hudWidth", "#str_234138", 0.8, 3.0, 0.1, tip="#str_234139"),
        toggle("vr_hrtf", "#str_233570", tip="#str_122624"),
        action("vrSetupModalShow", "#str_233506", event=True, tip="#str_122625"),
        heading("#str_234242"),
        info("vrProfile.summary", name="vr_profile_summary"),
        toggle("vr_separateConfig", "#str_234240", tip="#str_234251"),
        action("vrProfileCopyDesktop", "#str_234243", tip="#str_234252"),
        action("vrProfileReset", "#str_234244", tip="#str_234252"),
    ]),
]

# --------------------------------------------------------------------- Video

VIDEO = [
    side("#str_122027", name="display", apply=True, left=[
        heading("#str_122194"),
        choice("r_renderApi", "#str_122042", "#str_122043", ["best", "gl", "vulkan"], kind="string", tip="#str_122454"),
        verb("r_renderDevice", "#str_122361", tip="#str_122454"),
        verb("r_screen", "#str_122029", tip="#str_122626"),
        verb("display_mode_choice", "#str_20287", tip="#str_122627"),
        verb("r_fullscreen", "#str_20289", choices=NO_YES, tip="#str_122628"),
        choice("r_fullscreenDesktop", "#str_122030", "#str_122031", ["1", "0"], kind="boolean", tip="#str_122629"),
        toggle("r_borderless", "#str_122032", tip="#str_122630"),
        verb("r_displayRefresh", "#str_122033", tip="#str_122631"),
        toggle("r_multiScreen", "#str_122036", kind="number", tip="#str_122632"),
        size("#str_122037", "r_windowWidth", "r_windowHeight", tip="#str_122633"),
        size("#str_122038", "r_customWidth", "r_customHeight", tip="#str_122634"),
    ], right=[
        heading("#str_122195"),
        toggle("r_swapInterval", "#str_20303", kind="number", tip="#str_122635"),
        verb("com_maxfps", "#str_122034", tip="#str_122636"),
        choice("r_screenFraction", "#str_122039", "#str_122060", [10, 25, 50, 75, 85, 100, 125, 150, 200], tip="#str_122637"),
        choice("r_resolutionScaleMode", "#str_122196", "#str_122197", [0, 1, 2, 3], tip="#str_122638"),
        slider("r_resolutionScaleSharpness", "#str_122198", 0, 1.5, 0.05, tip="#str_122639"),
        heading("#str_122199"),
        slider("r_brightness", "#str_20290", 0.5, 4, 0.1, tip="#str_122640"),
        slider("r_gamma", "#str_20291", 0.5, 4, 0.1, tip="#str_122641"),
        choice("r_hdrOutput", "#str_233574", "#str_122329", [0, 1, 2], tip="#str_233578"),
        choice("r_hdrOutputPeak", "#str_233575", "#str_233582", [0, 400, 600, 800, 1000, 1500, 2000, 4000], tip="#str_233579"),
        choice("r_hdrOutputPaperWhite", "#str_233576", "#str_233583", [0, 80, 120, 160, 200, 250, 300, 400], tip="#str_233580"),
        action("hdrCalibrationOpen", "#str_233577", value_key="#str_234165", event=True,
               enabled={"op": "!=", "args": [{"state": "cv.r_hdrOutput"}, 0]}, tip="#str_233581"),
    ]),
    side("#str_122178", name="quality", apply=True, left=[
        detect(),
        verb("com_performancePreset", "#str_122025", tip="#str_122642"),
        heading("#str_122179"),
        toggle("r_skipNewAmbient", "#str_20296", inverted=True, tip="#str_122643"),
        choice("r_shaderLevel", "#str_20298", "#str_20299", [0, 1, 2, 3], tip="#str_122644"),
        toggle("r_shadows", "#str_20300", tip="#str_122645"),
        toggle("r_useShadowMap", "#str_122040", tip="#str_122646"),
        toggle("r_shadowMapPointLights", "#str_122471", tip="#str_122647"),
        choice("r_shadowMapSize", "#str_122180", "#str_122181", [256, 512, 1024, 2048, 4096], tip="#str_122648"),
        choice("r_shadowMapFilterMode", "#str_122182", "#str_122183", [0, 1, 2, 3], tip="#str_122649"),
        choice("r_shadowMapPointFilterMode", "#str_122330", "#str_122331", [0, 1, 2], tip="#str_122650"),
        toggle("r_shadowMapAdaptiveResolution", "#str_122332", tip="#str_122651"),
        toggle("r_shadowMapCharacterSelfShadow", "#str_122384", tip="#str_122652"),
    ], right=[
        heading("#str_122184"),
        toggle("r_skipSpecular", "#str_20301", inverted=True, tip="#str_122653"),
        toggle("r_skipBump", "#str_20302", inverted=True, tip="#str_122654"),
        toggle("r_correctspecular", "#str_20306", tip="#str_122655"),
        toggle("r_normalizebumpmap", "#str_20307", tip="#str_122656"),
        choice("r_skipGlowOverlay", "#str_20308", YES_NO, None, kind="string", tip="#str_122657"),
        choice("image_anisotropy", "#str_41180", "#str_20305", [1, 2, 4, 8, 16], tip="#str_122658"),
        # Automatic (-1) is on from the Performance preset up and off on Minimum, Low Power and Low.
        choice("r_softParticles", "#str_122185", "#str_122319", [-1, 0, 1], tip="#str_122322"),
        toggle("r_useFastSkinning", "#str_41072", inverted=True, tip="#str_122659"),
        toggle("image_mipStreaming", "#str_122333", tip="#str_122660"),
        toggle("r_shadowMapCSM", "#str_122385", tip="#str_122661"),
        toggle("r_shadowMapHashedAlpha", "#str_122472", tip="#str_122662"),
        toggle("r_useLightGrid", "#str_122386", tip="#str_122663"),
    ]),
    side("#str_122003", name="post", apply=True, left=[
        heading("#str_122186"),
        choice("r_multiSamples", "#str_122007", "#str_122023", [0, 2, 4, 8, 16], tip="#str_122664"),
        toggle("r_msaaAlphaToCoverage", "#str_122014", tip="#str_122665"),
        choice("r_postAA", "#str_122008", "#str_122024", [0, 1, 2, 3, 4], tip="#str_122666"),
        choice("r_temporalAA", "#str_122187", "#str_122188", [0, 1, 2], tip="#str_122667"),
        heading("#str_122189"),
        toggle("r_ssao", "#str_122009", tip="#str_122668"),
        choice("r_ssaoMethod", "#str_122382", "#str_122383", [0, 1], tip="#str_122669"),
        slider("r_ssaoRadius", "#str_122015", 4, 256, 4, tip="#str_122670"),
        slider("r_ssaoIntensity", "#str_122016", 0, 4, 0.05, tip="#str_122671"),
    ], right=[
        heading("#str_122190"),
        toggle("r_bloom", "#str_122010", tip="#str_122672"),
        slider("r_bloomIntensity", "#str_122011", 0, 2, 0.05, tip="#str_122673"),
        slider("r_bloomRadius", "#str_122017", 0.1, 8, 0.05, tip="#str_122674"),
        slider("r_bloomThreshold", "#str_122191", 0, 4, 0.05, tip="#str_122675"),
        toggle("r_hdrToneMap", "#str_122012", tip="#str_122676"),
        slider("r_hdrExposure", "#str_122013", 0.25, 3, 0.05, tip="#str_122677"),
        slider("r_hdrWhitePoint", "#str_122018", 1, 16, 0.25, tip="#str_122678"),
        slider("r_hdrSaturation", "#str_122019", 0, 2, 0.05, tip="#str_122679"),
        slider("r_hdrContrast", "#str_122020", 0.5, 6, 0.05, tip="#str_122680"),
    ]),
    side("#str_122004", name="effects", apply=True, left=[
        heading("#str_122041"),
        toggle("r_motionBlur", "#str_122041", tip="#str_122681"),
        slider("r_motionBlurStrength", "#str_122192", 0, 2, 0.05, tip="#str_122682"),
        heading("#str_122002"),
        toggle("r_crt", "#str_122002", tip="#str_122683"),
        slider("r_crtAmount", "#str_122021", 0, 1, 0.05, tip="#str_122684"),
        slider("r_crtChromatic", "#str_122231", 0, 0.35, 0.01, tip="#str_122685"),
        toggle("r_lightGridPreload", "#str_122387", tip="#str_122686"),
        toggle("r_skipSky", "#str_122388", inverted=True, tip="#str_122687"),
    ], right=[
        heading("#str_122193"),
        slider("r_glowStrength", "#str_122230", 0, 4, 0.05, tip="#str_122688"),
        heading("#str_122314"),
        toggle("r_depthOfField", "#str_122314", tip="#str_122689"),
        slider("r_depthOfFieldRadius", "#str_122315", 0, 32, 1, tip="#str_122690"),
        heading("#str_122367"),
        choice("r_stereo3D", "#str_122362", "#str_122363", [0, 1, 2, 3, 4, 5], tip="#str_122691"),
        slider("r_stereoSeparation", "#str_122364", 0, 8, 0.25, tip="#str_122692"),
        slider("r_stereoConvergence", "#str_122365", 32, 512, 16, tip="#str_122693"),
        toggle("r_stereoSwapEyes", "#str_122366", tip="#str_122694"),
    ]),
    side("#str_122368", name="experimental", apply=False, left=[
        heading("#str_122449"),
        choice("r_rayTracing", "#str_122369", "#str_122370", [0, 1, 2], tip="#str_122695"),
        toggle("r_rendererFroxelVolumetrics", "#str_122371", tip="#str_122696"),
        choice("r_volumetricResolution", "#str_122372", "#str_122373", [2, 1], tip="#str_122697"),
        toggle("r_rendererSSR", "#str_122374", tip="#str_122698"),
        toggle("r_rendererSSGI", "#str_122375", tip="#str_122699"),
    ], right=[
        heading("#str_122450"),
        toggle("r_rendererDynamicResolution", "#str_122376", tip="#str_122700"),
        choice("r_dynamicResolutionMinScale", "#str_122377", "#str_122378", [50, 60, 70, 75, 85], tip="#str_122701"),
        toggle("r_gpuSkinning", "#str_122379", tip="#str_122702"),
        choice("r_md5Subdivision", "#str_122380", "#str_122381", [0, 1, 2], tip="#str_122703"),
    ]),
]

# --------------------------------------------------------------------- Audio

AUDIO = [
    side(None, name="audio", left=[
        heading("#str_20314"),
        verb("s_volume_dB", "#str_41132", slide=True, low=0, high=1, step=0.05, tip="#str_122704"),
        verb("s_musicvolume_dB", "#str_41133", slide=True, low=0, high=1, step=0.05, tip="#str_122705"),
        slider("s_dialogueVolume", "#str_122200", 0, 1, 0.05, tip="#str_122706"),
        toggle("g_levelloadmusic", "#str_20315", tip="#str_122707"),
        heading("#str_122201"),
        verb("s_deviceName", "#str_20321", tip="#str_122708"),
        verb("s_numberOfSpeakers", "#str_20317", choices="#str_122215", values=["0", "2", "6"], tip="#str_122709"),
        verb("s_openALHRTF", "#str_122389", choices="#str_122390", values=["0", "1", "2"], tip="#str_122710"),
        verb("s_useEAXReverb", "#str_20322", choices="#str_20323", values=["1", "0"], tip="#str_122711"),
        # Original Game Sound: the retail mixer's sample repetition, which
        # applies when the sound system restarts (a session verb).
        verb("s_retailUpsampling", "#str_122320", choices=NO_YES, tip="#str_122321"),
    ], right=[
        heading("#str_122202"),
        toggle("s_useEAXOcclusion", "#str_122203", tip="#str_122712"),
        toggle("s_airAbsorption", "#str_122204", tip="#str_122713"),
        toggle("s_outputLimiter", "#str_122205", tip="#str_122714"),
        toggle("s_muteUnfocused", "#str_122206", tip="#str_122715"),
        toggle("s_reverse", "#str_122473", tip="#str_122716"),
        heading("#str_122474"),
        toggle("s_voiceChatSend", "#str_122475", tip="#str_122717"),
        toggle("s_voiceChatReceive", "#str_122476", tip="#str_122718"),
        slider("s_micInputLevel", "#str_122477", 0, 10, 0.5, tip="#str_122719"),
    ]),
]

# The top tabs: label, sides.
TABS = [("#str_20210", CONTROLS), ("#str_20262", GAME), ("#str_20280", VIDEO), ("#str_20310", AUDIO)]


def rows(tree=TABS):
    """Every row of the tree, either's rows included, in order."""
    for _, sides in tree:
        for page in sides:
            for column in page.get("columns", ()):
                for row in column:
                    if row["kind"] == "either":
                        yield from (inner for _, inner in row["rows"])
                    else:
                        yield row


def bindings(tree=TABS) -> list[str]:
    return [row["bind"] for row in rows(tree) if row["kind"] == "bind"]
