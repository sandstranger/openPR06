#!/usr/bin/env python3
"""Verify mouse grab is disabled and OS cursor is hidden during level loads and
initialization screens, while interactive overlays re-enable pointer input."""

from pathlib import Path
import shutil
import subprocess
import tempfile

from filesystem_case_segments import function_body

ROOT = Path(__file__).resolve().parents[2]

SDL3_SUPPORT = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>

struct CVar { bool value = true; bool GetBool() const { return value; } };
struct {
    CVar in_mouse;
    bool activeApp = true;
    bool cdsFullscreen = false;
    bool mouseGrabbed = false;
    bool mouseReleased = false;
    bool movingWindow = false;
    uint32_t printScreenFocusReleaseUntil = 0;
} win32;

uint32_t GetTickCount() { return 1000; }

using SDL_WindowFlags = unsigned;
constexpr unsigned SDL_WINDOW_HIDDEN = 8, SDL_WINDOW_MINIMIZED = 16;
struct SDL_Window { unsigned flags = 0; } window;
SDL_Window* s_sdlWindow = &window;
unsigned SDL_GetWindowFlags(SDL_Window* w) { return w->flags; }

bool cursorShown = true;
bool mouseCaptured = false;
unsigned syncCalls = 0;
unsigned activateCalls = 0;
unsigned deactivateCalls = 0;

bool SDL_ShowCursor() { cursorShown = true; return true; }
bool SDL_HideCursor() { cursorShown = false; return true; }
bool SDL3_IsMouseCaptured() { return mouseCaptured; }

bool com_editorActive = false;
bool retainedOpen = false;
bool RetainedUI_IsOpen() { return retainedOpen; }
bool vrFocused = false;
bool VR_HasInputFocus() { return vrFocused; }
bool s_vrPointerActive = false;
bool s_menuMouseInsideWindow = true;
bool s_menuMouseRouteActive = false;
bool s_haveMenuMousePosition = false;

struct Common {
    bool initialized = true;
    bool IsInitialized() const { return initialized; }
} commonObject;
Common* common = &commonObject;

bool g_initializationActive = false;
bool openQ4_IsInitializationActive() { return g_initializationActive; }

bool g_sessionLoadingOrInit = false;
bool Session_IsLoadingOrInitScreen() { return g_sessionLoadingOrInit; }

struct Session {
    bool guiActive = false;
    bool IsGUIActive() const { return guiActive || retainedOpen; }
} sessionObject;
Session* session = &sessionObject;

struct Console {
    bool active = false;
    bool Active() const { return active; }
} consoleObject;
Console* console = &consoleObject;

struct idUserInterface {};
idUserInterface menuGui;
idUserInterface* s_trackedMenuGui = nullptr;
bool s_trackedConsoleActive = false;
idUserInterface* SDL3_GetActiveMenuGui() { return sessionObject.guiActive && !retainedOpen ? &menuGui : nullptr; }

static void SDL3_UpdateCursorVisibility();  // static in sdl3_backend.cpp
void SDL3_InvalidateMenuMouseRouting() { s_haveMenuMousePosition = false; s_menuMouseRouteActive = false; }
void SDL3_ResetMenuMouseTracking() { s_haveMenuMousePosition = false; }
void SDL3_SyncSystemMouseToActiveCursor() { ++syncCalls; s_haveMenuMousePosition = true; }
void SDL3_UpdateKeyboardGrab() {}
void SDL3_UpdateTextInputState() {}

void IN_ActivateMouse() {
    if (!s_sdlWindow || !win32.in_mouse.GetBool() || mouseCaptured) return;
    ++activateCalls;
    mouseCaptured = true;
    win32.mouseGrabbed = true;
    SDL3_UpdateCursorVisibility();
}

void IN_DeactivateMouse() {
    if (!s_sdlWindow || !mouseCaptured) return;
    ++deactivateCalls;
    mouseCaptured = false;
    win32.mouseGrabbed = false;
    SDL3_UpdateCursorVisibility();
}
'''

SDL3_MAIN = r'''
static void ResetState() {
    win32.in_mouse.value = true;
    win32.activeApp = true;
    win32.cdsFullscreen = false;
    win32.mouseGrabbed = false;
    win32.mouseReleased = false;
    win32.movingWindow = false;
    win32.printScreenFocusReleaseUntil = 0;
    window.flags = 0;
    s_sdlWindow = &window;
    cursorShown = true;
    mouseCaptured = false;
    syncCalls = 0;
    activateCalls = 0;
    deactivateCalls = 0;
    com_editorActive = false;
    retainedOpen = false;
    vrFocused = false;
    s_vrPointerActive = false;
    s_menuMouseInsideWindow = true;
    s_menuMouseRouteActive = false;
    s_haveMenuMousePosition = false;
    commonObject.initialized = true;
    g_initializationActive = false;
    g_sessionLoadingOrInit = false;
    sessionObject.guiActive = false;
    consoleObject.active = false;
    s_trackedMenuGui = nullptr;
    s_trackedConsoleActive = false;
}

int main() {
    // 1. All load/init screen sources disable mouse grab in both windowed and
    // fullscreen modes, even after explicit grab requests, and hide the OS
    // cursor only while the focused visible window owns the pointer.
    for (int mode = 0; mode < 3; ++mode) {
        for (int fullscreen = 0; fullscreen < 2; ++fullscreen)
        for (int focused = 0; focused < 2; ++focused)
        for (int inside = 0; inside < 2; ++inside)
        for (int hidden = 0; hidden < 2; ++hidden) {
            ResetState();
            if (mode == 0) commonObject.initialized = false;
            else if (mode == 1) g_initializationActive = true;
            else g_sessionLoadingOrInit = true;
            win32.cdsFullscreen = fullscreen != 0;
            win32.activeApp = focused != 0;
            s_menuMouseInsideWindow = inside != 0;
            window.flags = hidden ? SDL_WINDOW_HIDDEN : 0;

            Sys_GrabMouseCursor(true);
            IN_Frame();

            assert(!mouseCaptured);
            assert(!win32.mouseGrabbed);
            const bool expectHidden = !hidden && focused && (fullscreen || inside);
            assert(cursorShown == !expectHidden);
        }
    }

    // 2. Active gameplay captures the mouse and hides the cursor; entering a
    // level load releases grab immediately (even in fullscreen) while keeping
    // the OS cursor hidden inside the focused window.
    for (int fullscreen = 0; fullscreen < 2; ++fullscreen) {
        ResetState();
        win32.cdsFullscreen = fullscreen != 0;
        IN_Frame();
        assert(mouseCaptured && win32.mouseGrabbed && !cursorShown);

        g_sessionLoadingOrInit = true;
        Sys_GrabMouseCursor(false);
        assert(!mouseCaptured && !win32.mouseGrabbed && !cursorShown);

        // Per-frame or focus-gained grab attempts during load must stay ungrabbed.
        Sys_GrabMouseCursor(true);
        IN_Frame();
        assert(!mouseCaptured && !win32.mouseGrabbed && !cursorShown);

        // Moving pointer outside a windowed loading screen restores OS cursor.
        if (!fullscreen) {
            s_menuMouseInsideWindow = false;
            SDL3_UpdateCursorVisibility();
            assert(cursorShown);
            s_menuMouseInsideWindow = true;
            SDL3_UpdateCursorVisibility();
            assert(!cursorShown);
        }

        // Finishing the load re-enables gameplay mouse capture.
        g_sessionLoadingOrInit = false;
        Sys_GrabMouseCursor(true);
        IN_Frame();
        assert(mouseCaptured && win32.mouseGrabbed && !cursorShown);
    }

    // 3. Interactive overlays during a load/init screen (modal guiMsg dialog,
    // console, retained UI, or editor) re-enable pointer handling.
    {
        // Modal GUI (e.g. guiMsg) during level load: routes menu mouse, no grab.
        ResetState();
        g_sessionLoadingOrInit = true;
        IN_Frame();
        assert(SDL3_IsLoadingOrInitScreen());
        assert(!mouseCaptured && !cursorShown && syncCalls == 0);

        sessionObject.guiActive = true;
        IN_Frame();
        assert(!SDL3_IsLoadingOrInitScreen());
        assert(SDL3_ShouldRouteMenuMouse());
        assert(!mouseCaptured && !cursorShown && syncCalls == 1);

        // Closing the dialog returns to non-interactive loading state.
        sessionObject.guiActive = false;
        IN_Frame();
        assert(SDL3_IsLoadingOrInitScreen());
        assert(!mouseCaptured && !cursorShown);
    }
    {
        // Pull-down console during init screen: routes console mouse, no grab.
        ResetState();
        commonObject.initialized = false;
        consoleObject.active = true;
        IN_Frame();
        assert(!SDL3_IsLoadingOrInitScreen());
        assert(SDL3_ShouldRouteMenuMouse());
        assert(!mouseCaptured && !cursorShown && syncCalls == 1);
    }
    {
        // Retained UI overlay during load: uses native visible OS cursor.
        ResetState();
        g_sessionLoadingOrInit = true;
        retainedOpen = true;
        IN_Frame();
        assert(!SDL3_IsLoadingOrInitScreen());
        assert(SDL3_ShouldRouteMenuMouse());
        assert(!mouseCaptured && cursorShown);
    }
    {
        // Editor active: mouse not grabbed, native OS cursor visible.
        ResetState();
        g_sessionLoadingOrInit = true;
        com_editorActive = true;
        win32.mouseReleased = true;
        IN_Frame();
        assert(!SDL3_IsLoadingOrInitScreen());
        assert(!mouseCaptured && cursorShown);
    }

    std::puts("loading_cursor_policy: SDL3 grab and cursor matrix passed");
    return 0;
}
'''

SESSION_SUPPORT = r'''
#include <cassert>
#include <cstdio>

struct Console { bool active = false; bool Active() const { return active; } } consoleObject;
Console* console = &consoleObject;

struct idSessionLocal {
    bool guiActiveFlag = false;
    bool executingMapChange = false;
    bool insideExecuteMapChange = false;
    bool startupLoadingHandoff = false;
    bool fadingToStartView = false;
    bool startView = false;
    void* guiLoadingHold = nullptr;
    bool mapSpawned = false;
    void* readDemo = nullptr;

    bool IsGUIActive() const { return guiActiveFlag; }
    bool StartViewActive() const { return startView; }
    bool IsLoadingOrInitScreen() const;
};
'''

SESSION_MAIN = r'''
int main() {
    int dummy = 0;

    // Fallback init screen (nothing spawned, no demo, no GUI).
    {
        idSessionLocal s;
        assert(s.IsLoadingOrInitScreen());
        s.guiActiveFlag = true;
        assert(!s.IsLoadingOrInitScreen());
        s.guiActiveFlag = false;
        consoleObject.active = true;
        assert(!s.IsLoadingOrInitScreen());
        consoleObject.active = false;
    }

    // Active gameplay and demo playback are not loading/init screens.
    {
        idSessionLocal s;
        s.mapSpawned = true;
        assert(!s.IsLoadingOrInitScreen());
        s.mapSpawned = false;
        s.readDemo = &dummy;
        assert(!s.IsLoadingOrInitScreen());
    }

    // Every loading / start-view flag reports loading/init unless GUI or console
    // requires pointer input.
    for (int which = 0; which < 6; ++which) {
        idSessionLocal s;
        s.mapSpawned = true;
        if (which == 0) s.executingMapChange = true;
        else if (which == 1) s.insideExecuteMapChange = true;
        else if (which == 2) s.startupLoadingHandoff = true;
        else if (which == 3) s.fadingToStartView = true;
        else if (which == 4) s.startView = true;
        else s.guiLoadingHold = &dummy;

        assert(s.IsLoadingOrInitScreen());
        s.guiActiveFlag = true;
        assert(!s.IsLoadingOrInitScreen());
        s.guiActiveFlag = false;
        consoleObject.active = true;
        assert(!s.IsLoadingOrInitScreen());
        consoleObject.active = false;
        assert(s.IsLoadingOrInitScreen());
    }

    std::puts("loading_cursor_policy: Session IsLoadingOrInitScreen matrix passed");
    return 0;
}
'''


def require(haystack: str, needle: str, context: str) -> None:
    if needle not in haystack:
        raise AssertionError(f"Missing {needle!r} in {context}")


def main() -> None:
    sdl3 = (ROOT / "src/sys/sdl3/sdl3_backend.cpp").read_text(encoding="utf-8")
    session = (ROOT / "src/framework/Session.cpp").read_text(encoding="utf-8")
    common = (ROOT / "src/framework/Common.cpp").read_text(encoding="utf-8")
    async_net = (ROOT / "src/framework/async/AsyncNetwork.cpp").read_text(encoding="utf-8")
    validate = (ROOT / "tools/validation/openq4_validate.py").read_text(encoding="utf-8")

    # Source wiring checks.
    require(common, "bool openQ4_IsInitializationActive( void )", "Common.cpp init active query")
    require(common, "initializationActive = true;\n\t\tSys_GrabMouseCursor( false );", "Common.cpp InitializationScope cursor release")
    require(session, "bool Session_IsLoadingOrInitScreen( void )", "Session.cpp loading/init query")
    require(session, "executingMapChangeScope( executingMapChange );", "Session.cpp ExecuteMapChange scope")
    require(session, "fadingScope( fadingToStartView );", "Session.cpp FadeToStartView scope")
    require(session, "console->Active() || com_editorActive || IsLoadingOrInitScreen()", "Session::Frame loading guard")
    require(async_net, "Sys_GrabMouseCursor( !Session_IsLoadingOrInitScreen() );", "AsyncNetwork::RunFrame loading guard")
    require(validate, "loading_cursor_policy.py", "openq4_validate.py wiring")

    sdl3_funcs = "\n".join(
        function_body(sdl3, sig)
        for sig in (
            "static bool SDL3_ShouldRouteMenuMouse(",
            "static bool SDL3_OwnsSystemPointer(",
            "static bool SDL3_IsLoadingOrInitScreen(",
            "static void SDL3_UpdateCursorVisibility(",
            "void IN_Frame(",
            "void Sys_GrabMouseCursor(",
        )
    )
    session_func = function_body(session, "bool idSessionLocal::IsLoadingOrInitScreen(")

    compiler = next((found for name in ("clang++", "g++", "c++") if (found := shutil.which(name))), None)
    if compiler is None:
        raise RuntimeError("C++ compiler required")

    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="loading-cursor-", dir=ROOT / ".tmp") as temp:
        sdl3_cpp = Path(temp) / "sdl3_loading_cursor.cpp"
        sdl3_cpp.write_text(SDL3_SUPPORT + sdl3_funcs + SDL3_MAIN, encoding="utf-8")
        for host in ("windows", "posix"):
            binary = Path(temp) / f"sdl3_loading_cursor-{host}.exe"
            flags = ["-DOPENQ4_SDL3_POSIX_HOST"] if host == "posix" else []
            subprocess.run([compiler, "-std=c++17", *flags, str(sdl3_cpp), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
            print(f"[{host}] {result.stdout.strip()}")

        session_cpp = Path(temp) / "session_loading_cursor.cpp"
        session_cpp.write_text(SESSION_SUPPORT + session_func + SESSION_MAIN, encoding="utf-8")
        session_bin = Path(temp) / "session_loading_cursor.exe"
        subprocess.run([compiler, "-std=c++17", str(session_cpp), "-o", str(session_bin)], check=True)
        result = subprocess.run([str(session_bin)], check=True, capture_output=True, text=True)
        print(result.stdout.strip())


if __name__ == "__main__":
    main()
