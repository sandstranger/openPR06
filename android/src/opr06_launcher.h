/*
 * The com.mobilerpgpack.phone launcher's settings and queries (opr06_launcher.cpp), for the engine's Android code.
 */
#ifndef OPR06_LAUNCHER_H
#define OPR06_LAUNCHER_H

#include <string>

// "1" when the launcher's choice is OpenGL ES 2.0 (gl4es), "0" for 3.x (NG-GL4ES): read by the renderer module
#define OPR06_ANDROID_GLES2_ENV "OPR06_ANDROID_GLES2"

// after every frame, on the engine's thread: what the launcher asks (needToShowScreenControls & co.)
void OPR06_Android_UpdateLauncherQueries(bool inGame, bool inMenu, bool typingText);

bool OPR06_Android_UseGLES2(void);
bool OPR06_Android_OnScreenControlsEnabled(void);
std::string OPR06_Android_GameDataPath(void);
std::string OPR06_Android_UserFolderPath(void);
std::string OPR06_Android_NativeLibsPath(void);
std::string OPR06_Android_ControllerDBPath(void);

// opr06_engine.cpp, called by src/sys/android/android_main.cpp: before common->Init, after it, after every frame
void OPR06_Android_PrepareStart(void);
void OPR06_Android_EngineStarted(void);
void OPR06_Android_EngineFrame(void);

#endif
