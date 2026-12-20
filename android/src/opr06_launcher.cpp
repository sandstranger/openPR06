/*
 * The com.mobilerpgpack.phone launcher's side of libopenpr06.so: the JNA entry points it calls (EngineInfo,
 * PreyEngineInfo) and the settings it gives before SDL_main runs.
 *
 * Setters (called once, before the start): setPathToResources (the PREY folder, the one holding "base"),
 * setPathToUserFolder (saves, config, logs), setPathToCacheFolder (the app's cache: the engine's generated/ tree,
 * ASTC textures and the rest it can make again), setPathToNativeLibs (where the game and renderer modules are),
 * setPathToSDLControllerDB, setUseGLES2_0State (gl4es for OpenGL ES 2.0, NG-GL4ES for 3.x), and
 * updateOnScreenControlsState.
 *
 * Queries (read on the launcher's thread every frame): the answers are worked out on the engine's thread after
 * every frame (OPR06_Android_UpdateLauncherQueries) and only read here. They are ints: JNA reads a java 'boolean'
 * result as a 32 bit int, of a C 'bool' only the low byte is defined on arm64.
 */
#include "opr06_launcher.h"

#include <atomic>
#include <mutex>
#include <stdlib.h>
#include <string>

#define OPR06_JNA extern "C" __attribute__((used)) __attribute__((visibility("default")))

static std::atomic<int> g_onScreenControlsEnabled{0};
static std::atomic<int> g_showScreenControls{0};
static std::atomic<int> g_invokeMouseButtonsEvents{1};
static std::atomic<int> g_mouseCursorCanBeDrawn{0};
static std::atomic<int> g_attackButtonIsEnter{0};
// the launcher's frame pacing target (its framePacingTargetFPS, as the other engines take it): the engine makes that
// many frames a second, Swappy presents them (Common_GetRequestedPresentationCap)
static std::atomic<int> g_targetFps{60};
// the engine restarted its joystick subsystem with the launcher's virtual gamepad attached (in_joystick turned
// off and on, the renderer's input restart): SDL dropped the gamepad with it
static std::atomic<int> g_reinitGameControllers{0};

static std::mutex &g_settingsMutex = *new std::mutex;      // never destroyed: read by threads still running at exit
static std::string &g_gameDataPath = *new std::string;
static std::string &g_userFolderPath = *new std::string;
static std::string &g_cacheFolderPath = *new std::string;
static std::string &g_nativeLibsPath = *new std::string;
static std::string &g_controllerDBPath = *new std::string;

// ---------------------------------------------------------------------------------------------------------------
// setters
// ---------------------------------------------------------------------------------------------------------------
// EngineInfo.setUseGLES2_0State, before the start: the gl4es choice of the other engines. PREY's tile renderer makes
// an OpenGL ES 3.0 context whatever it says; JNA registers the launcher's natives by name, so it stays
OPR06_JNA void setUseGLES2_0State(const int useGLES2_0) {
    (void)useGLES2_0;
}

OPR06_JNA void setPathToResources(const char *pathToGameData) {
    std::lock_guard<std::mutex> lock(g_settingsMutex);
    g_gameDataPath = pathToGameData != nullptr ? pathToGameData : "";
}

OPR06_JNA void setPathToUserFolder(const char *pathToUserFolder) {
    std::lock_guard<std::mutex> lock(g_settingsMutex);
    g_userFolderPath = pathToUserFolder != nullptr ? pathToUserFolder : "";
}

// a folder in the app's cache (context.cacheDir): fs_cachepath, the engine's generated/ tree (the ASTC .bimage files,
// the verified packs) -- everything it can make again, which Android may clear
OPR06_JNA void setPathToCacheFolder(const char *pathToCacheFolder) {
    std::lock_guard<std::mutex> lock(g_settingsMutex);
    g_cacheFolderPath = pathToCacheFolder != nullptr ? pathToCacheFolder : "";
}

OPR06_JNA void setPathToNativeLibs(const char *pathToNativeLibs) {
    std::lock_guard<std::mutex> lock(g_settingsMutex);
    g_nativeLibsPath = pathToNativeLibs != nullptr ? pathToNativeLibs : "";
}

OPR06_JNA void setPathToSDLControllerDB(const char *pathToSDLControllerDB) {
    std::lock_guard<std::mutex> lock(g_settingsMutex);
    g_controllerDBPath = pathToSDLControllerDB != nullptr ? pathToSDLControllerDB : "";
}

// EngineInfo's frame pacing settings, before the start (and again whenever the launcher sends them)
OPR06_JNA void setTargetFPS(const int targetFPS) {
    g_targetFps.store(targetFPS, std::memory_order_relaxed);
}

// whether the launcher draws its on-screen controls: the game reads only their virtual gamepad then, the real
// pads otherwise
OPR06_JNA void updateOnScreenControlsState(const int enabled) {
    g_onScreenControlsEnabled.store(enabled != 0, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------------------------------------
// queries
// ---------------------------------------------------------------------------------------------------------------
OPR06_JNA int needToShowScreenControls(void) {
    return g_showScreenControls.load(std::memory_order_relaxed);
}

OPR06_JNA int needToInvokeMouseButtonsEvents(void) {
    return g_invokeMouseButtonsEvents.load(std::memory_order_relaxed);
}

OPR06_JNA int MouseCursorCanBeDrawn(void) {
    return g_mouseCursorCanBeDrawn.load(std::memory_order_relaxed);
}

OPR06_JNA int AttackButtonIsEnter(void) {
    return g_attackButtonIsEnter.load(std::memory_order_relaxed);
}

// SDL3 re-reads its game controller list itself when one is connected; the launcher's virtual gamepad is remade
// only after SDL dropped it (OPR06_Android_RequestControllersReinit). Answered once: the on-screen sticks ask
// on every move and remake it on the next one.
OPR06_JNA int needToReInitGameControllers(void) {
    return g_reinitGameControllers.exchange(0, std::memory_order_acq_rel);
}

// ---------------------------------------------------------------------------------------------------------------
// the engine's side
// ---------------------------------------------------------------------------------------------------------------
void OPR06_Android_UpdateLauncherQueries(const bool inGame, const bool inMenu, const bool attackIsEnter) {
    // the on-screen controls in a level whenever no menu is up; the menus are driven by the mouse: the launcher
    // turns taps into clicks there and draws its cursor over them
    g_showScreenControls.store(inGame ? 1 : 0, std::memory_order_relaxed);
    g_invokeMouseButtonsEvents.store(inGame ? 0 : 1, std::memory_order_relaxed);
    g_mouseCursorCanBeDrawn.store(inMenu ? 1 : 0, std::memory_order_relaxed);
    // the fire button sends Enter: the line while text is typed (the console, a text field), the focused item of
    // a menu
    g_attackButtonIsEnter.store(attackIsEnter ? 1 : 0, std::memory_order_relaxed);
}

bool OPR06_Android_OnScreenControlsEnabled(void) {
    return g_onScreenControlsEnabled.load(std::memory_order_relaxed) != 0;
}

bool OPR06_Android_GamepadAllowed(const SDL_JoystickID id) {
    return !OPR06_Android_OnScreenControlsEnabled() || SDL_IsJoystickVirtual(id);
}

void OPR06_Android_RequestControllersReinit(void) {
    g_reinitGameControllers.store(1, std::memory_order_release);
}

static std::string CopySetting(const std::string &value) {
    std::lock_guard<std::mutex> lock(g_settingsMutex);
    return value;
}

std::string OPR06_Android_GameDataPath(void) { return CopySetting(g_gameDataPath); }
std::string OPR06_Android_UserFolderPath(void) { return CopySetting(g_userFolderPath); }
std::string OPR06_Android_CacheFolderPath(void) { return CopySetting(g_cacheFolderPath); }
std::string OPR06_Android_NativeLibsPath(void) { return CopySetting(g_nativeLibsPath); }
std::string OPR06_Android_ControllerDBPath(void) { return CopySetting(g_controllerDBPath); }

int OPR06_Android_TargetFps(void) {
    return g_targetFps.load(std::memory_order_relaxed);
}
