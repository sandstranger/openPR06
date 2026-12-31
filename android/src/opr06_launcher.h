/*
 * The com.mobilerpgpack.phone launcher's settings and queries (opr06_launcher.cpp), for the engine's Android code.
 */
#ifndef OPR06_LAUNCHER_H
#define OPR06_LAUNCHER_H

#include <SDL3/SDL_joystick.h>

#include <string>

// after every frame, on the engine's thread: what the launcher asks (needToShowScreenControls & co.)
void OPR06_Android_UpdateLauncherQueries(bool inGame, bool inMenu, bool attackIsEnter);

// the joystick subsystem came back after a restart that dropped the launcher's virtual gamepad: the launcher
// makes it again (needToReInitGameControllers)
void OPR06_Android_RequestControllersReinit(void);
std::string OPR06_Android_GameDataPath(void);
std::string OPR06_Android_UserFolderPath(void);
std::string OPR06_Android_NativeLibsPath(void);
std::string OPR06_Android_ControllerDBPath(void);
// the launcher's frame pacing target, frames a second (setTargetFPS)
int OPR06_Android_TargetFps(void);
// the launcher's shadow distance in game units, 0 = its switch is off (setShadowLodDistance)
int OPR06_Android_ShadowLodDistance(void);
// the same for the shadows of what moves (setShadowLodDynamicDistance)
int OPR06_Android_ShadowLodDynamicDistance(void);

// opr06_engine.cpp, called by src/sys/android/android_main.cpp: before common->Init, after it, after every frame
void OPR06_Android_PrepareStart(void);
void OPR06_Android_EngineStarted(void);
void OPR06_Android_EngineFrame(void);

#endif
