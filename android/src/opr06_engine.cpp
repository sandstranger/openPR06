/*
 * The engine's side of the com.mobilerpgpack.phone launcher (OPR06_APP_LAUNCHER, src/sys/android/android_main.cpp):
 *
 *   OPR06_Android_PrepareStart    before common->Init: the paths the launcher gave (opr06_launcher.cpp) as the
 *                                 Android host reads them -- the native library directory and the save root in its
 *                                 environment variables, the PREY folder as the working directory (fs_basepath)
 *   OPR06_Android_EngineStarted   after common->Init (the configs are read): the keys of the launcher's on-screen
 *                                 buttons, bound once (PreyControlsLayout.kt)
 *   OPR06_Android_EngineFrame     after every frame: what the launcher asks (needToShowScreenControls & co.)
 */
#include "../../src/idlib/precompiled.h"
#include "../../src/sys/android/android_public.h"

#include "opr06_launcher.h"

#include <SDL3/SDL.h>
#include <android/log.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#define OPR06_LOG_TAG "openPR06"

void OPR06_Android_PrepareStart(void) {
	const std::string nativeLibs = OPR06_Android_NativeLibsPath();
	if (!nativeLibs.empty()) {
		setenv(OPENQ4_ANDROID_NATIVE_LIBS_ENV, nativeLibs.c_str(), 1);
	}

	const std::string userFolder = OPR06_Android_UserFolderPath();
	if (!userFolder.empty()) {
		mkdir(userFolder.c_str(), 0777);
		setenv(OPENQ4_ANDROID_SAVE_ROOT_ENV, userFolder.c_str(), 1);
	}

	const std::string gameData = OPR06_Android_GameDataPath();
	if (!gameData.empty() && chdir(gameData.c_str()) != 0) {
		__android_log_print(ANDROID_LOG_ERROR, OPR06_LOG_TAG, "can't enter the PREY folder %s: %s", gameData.c_str(),
			strerror(errno));
	}
	__android_log_print(ANDROID_LOG_INFO, OPR06_LOG_TAG, "PREY folder %s, user folder %s, native libraries %s",
		gameData.c_str(), userFolder.c_str(), nativeLibs.c_str());
}

/*
 * The keys the launcher's on-screen buttons send (PreyControlsLayout.kt), bound the first time the game runs from the
 * launcher, and again when this list changes (its version): afterwards the game's own key menu changes them for good.
 */
#define OPR06_LAUNCHER_BINDS_VERSION 1

static idCVar android_launcherBinds("android_launcherBinds", "0", CVAR_SYSTEM | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NOCHEAT,
	"the version of the launcher's on-screen button binds this config has");

static const struct {
	const char *key;
	const char *command;
} opr06_launcherBinds[] = {
	{ "CTRL",		"_attack" },
	{ "x",			"_attackalt" },
	{ "SPACE",		"_moveUp" },
	{ "c",			"_moveDown" },
	{ "SHIFT",		"_speed" },
	{ "z",			"_zoom" },
	{ "r",			"_impulse13" },		// reload
	{ "f",			"_impulse16" },		// lighter
	{ "g",			"_impulse25" },		// grenade
	{ "e",			"_impulse54" },		// spirit walk
	{ "q",			"_weaponWheel" },
	{ "MWHEELUP",	"_impulse15" },		// previous weapon
	{ "MWHEELDOWN",	"_impulse14" },		// next weapon
	{ "1",			"_impulse1" },
	{ "2",			"_impulse2" },
	{ "3",			"_impulse3" },
	{ "4",			"_impulse4" },
	{ "5",			"_impulse5" },
	{ "6",			"_impulse6" },
	{ "7",			"_impulse7" },
	{ "8",			"_impulse8" },
	{ "9",			"_impulse9" },
	{ "0",			"_impulse10" },
	{ "F5",			"savegame quick" },
	{ "F9",			"loadgame quick" },
};

void OPR06_Android_EngineStarted(void) {
	if (android_launcherBinds.GetInteger() >= OPR06_LAUNCHER_BINDS_VERSION) {
		return;
	}
	for (const auto &bind : opr06_launcherBinds) {
		cmdSystem->BufferCommandText(CMD_EXEC_APPEND, va("bind \"%s\" \"%s\"\n", bind.key, bind.command));
	}
	android_launcherBinds.SetInteger(OPR06_LAUNCHER_BINDS_VERSION);
	common->Printf("launcher: the on-screen buttons' keys bound (version %d)\n", OPR06_LAUNCHER_BINDS_VERSION);
}

void OPR06_Android_EngineFrame(void) {
	// a menu (the main menu, the in-game one, a message box, the retained interface) takes the mouse; no menu is the
	// game, the console over it included
	const bool inMenu = session != NULL && session->IsGUIActive();
	const bool consoleActive = console != NULL && console->Active();
	SDL_Window *keyboardFocus = SDL_GetKeyboardFocus();
	const bool textInput = keyboardFocus != NULL && SDL_TextInputActive(keyboardFocus);
	OPR06_Android_UpdateLauncherQueries(!inMenu, inMenu, consoleActive || textInput);
}
