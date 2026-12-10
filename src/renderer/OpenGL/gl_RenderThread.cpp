// Copyright (C) 2026 DarkMatter Productions
#ifdef OPENQ4_RENDERER_GL_MODULE
#include "../../idlib/precompiled.h"
#pragma hdrstop
#include "../tr_local.h"
#include "../RendererMetrics.h"
#if defined( OPR06_ANDROID_GLAD )
#include <SDL3/SDL.h>
#include "opr06_gl_guard.h"
#endif

/*
===============================================================================

	OpenGL render thread: the shared core (RenderThreadCore.inl, the Vulkan
	module's render thread) with the OpenGL module's hooks.

	The backend - every GL call of a frame, gl4es' translation and the driver,
	two thirds of a frame on a phone - runs on its own thread while the main
	thread runs the game tic (mode 1) and the next front end (mode 2), as
	Doom 3 BFG splits them.

	A GL context is current on one thread at a time (gl_ContextSDL3.cpp keeps
	the owner). The main thread releases it at each hand-off, the render thread
	keeps it between frames, and the main thread takes it back only when it
	needs GL itself: R_GLRenderThread_ReleaseContext completes the frame and has
	the render thread release it. On Android every GL call goes through glad's
	pointers, and the guard (android/glad/opr06_gl_guard.c) wraps them once the
	thread runs: a call on a thread without the context takes it over the same
	way, so a GL call the main thread makes outside the resource syncs stays
	correct and is named in the log (glRenderThreadCalls lists them).

===============================================================================
*/

idCVar r_glRenderThread( "r_glRenderThread", "0", CVAR_RENDERER | CVAR_INTEGER,
	"0 runs the OpenGL backend inline; 1 runs it on a render thread while the main thread runs the game tic; "
	"2 also builds the next front end meanwhile", 0, 2 );

// gl_ContextSDL3.cpp
void GLimp_PrepareThreadedFrame( void );
void GLimp_ReleaseContextOnThisThread( void );
bool GLimp_EnsureActiveContext( const char *operation );
bool GLimp_OnMainThread( void );

#if defined( OPR06_ANDROID_GLAD )
static void R_GLRenderThread_InstallGuard( void );
#endif

static idCVar &RT_ModeCvar( void ) { return r_glRenderThread; }

static void RT_Module_PrepareFrame( void ) {
#if defined( OPR06_ANDROID_GLAD )
	R_GLRenderThread_InstallGuard();
#endif
	GLimp_PrepareThreadedFrame();
}

static void RT_Module_CompleteFrame( void ) {
}

static void RT_Module_ThreadBeginFrame( void ) {
	// the hand-off released the context; a job may have handed it back to the main thread
	if ( !GLimp_EnsureActiveContext( "render thread frame" ) ) {
		R_RenderThread_Error( "the GL context could not be made current on the render thread", true );
	}
}

static void RT_Module_ThreadExit( void ) {
	// whoever runs GL next (the main thread at shutdown) makes it current there
	GLimp_ReleaseContextOnThisThread();
}

#include "../RenderThreadCore.inl"

/*
==================
R_GLRenderThread_ReleaseContext

Main thread, the context current on the render thread: completes its frame and
has it release the context, for the caller to make it current. The render
thread itself never takes it from the main thread: the hand-off released it.
==================
*/
bool R_GLRenderThread_ReleaseContext( const char *reason ) {
	if ( R_RenderThread_OnRenderThread() || !GLimp_OnMainThread() ) {
		return false;
	}
	R_RenderThread_RunOnThread( [] { GLimp_ReleaseContextOnThisThread(); }, reason != NULL ? reason : "GL context" );
	return true;
}

#if defined( OPR06_ANDROID_GLAD )
/*
==================
GL calls the main thread makes without the context (the guard)

Each one took the context back from the render thread, ending the overlap of
that frame: named once in the log and counted for glRenderThreadCalls, which
is where the work to move them off the main thread starts.
==================
*/
static idStrList	rg_foreignCallNames;
static idList<int>	rg_foreignCallCounts;
static bool			rg_eventWatchAdded = false;

extern "C" void OPR06_GLGuard_Foreign( const char *name ) {
	if ( R_RenderThread_OnRenderThread() ) {
		// before the first frame's begin hook (or after an exit): take it as the frame would
		(void)GLimp_EnsureActiveContext( name );
		return;
	}
	if ( !GLimp_OnMainThread() ) {
		static int warned = 0;
		if ( warned < 8 ) {
			warned++;
			common->Warning( "%s called on a thread that is neither the main nor the render thread", name );
		}
		return;
	}
	const int index = rg_foreignCallNames.FindIndex( name );
	if ( index >= 0 ) {
		rg_foreignCallCounts[index]++;
	} else if ( rg_foreignCallNames.Num() < 256 ) {
		rg_foreignCallNames.Append( name );
		rg_foreignCallCounts.Append( 1 );
		common->Printf( "GL render thread: %s on the main thread took the context back\n", name );
	}
	(void)GLimp_EnsureActiveContext( name );
}

static void R_GLRenderThreadCalls_f( const idCmdArgs &args ) {
	if ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "reset" ) == 0 ) {
		rg_foreignCallNames.Clear();
		rg_foreignCallCounts.Clear();
		return;
	}
	common->Printf( "GL calls on the main thread that took the context back from the render thread:\n" );
	for ( int i = 0; i < rg_foreignCallNames.Num(); i++ ) {
		common->Printf( "%8d  %s\n", rg_foreignCallCounts[i], rg_foreignCallNames[i].c_str() );
	}
}

/*
==================
R_GLRenderThread_EventWatch

SDL on Android backs the context up on the main thread when the app pauses
(android_egl_context_backup: SDL_GL_GetCurrentContext, then releases it so the
surface can go), right after queuing SDL_EVENT_WILL_ENTER_BACKGROUND - whose
watchers run on that thread first. The context must be current there by then.
==================
*/
static bool SDLCALL R_GLRenderThread_EventWatch( void *, SDL_Event *event ) {
	if ( event->type == SDL_EVENT_WILL_ENTER_BACKGROUND && GLimp_OnMainThread() ) {
		(void)GLimp_EnsureActiveContext( "enter background" );
	}
	return true;
}

/*
==================
R_GLRenderThread_InstallGuard

Main thread, before the first threaded frame and after every glad reload (a
new context loads glad's pointers anew).
==================
*/
static void R_GLRenderThread_InstallGuard( void ) {
	if ( !rg_eventWatchAdded ) {
		rg_eventWatchAdded = SDL_AddEventWatch( R_GLRenderThread_EventWatch, NULL );
		cmdSystem->AddCommand( "glRenderThreadCalls", R_GLRenderThreadCalls_f, CMD_FL_RENDERER,
			"lists the GL calls the main thread made without the context while the render thread had it; 'reset' clears them" );
	}
	if ( !OPR06_GLGuard_Installed() ) {
		OPR06_GLGuard_Install();
		// the main thread has it current until the hand-off that follows
		(void)GLimp_EnsureActiveContext( "GL thread guard" );
	}
}
#endif

#endif // OPENQ4_RENDERER_GL_MODULE
