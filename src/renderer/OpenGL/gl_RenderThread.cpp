// Copyright (C) 2026 DarkMatter Productions
#include "../../idlib/precompiled.h"
#pragma hdrstop
#include "../tr_local.h"
#if defined( OPR06_GL_RENDER_THREAD_MODULE )
#include "../RendererMetrics.h"
#include <functional>
#if defined( OPR06_ANDROID_RENDERER )
#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <unwind.h>
#include "opr06_gl_guard.h"
#endif

/*
===============================================================================

	OpenGL render thread: the shared core (RenderThreadCore.inl, the Vulkan
	module's render thread) with the OpenGL module's hooks.

	The backend - every GL call of a frame and the driver's work behind them,
	two thirds of a frame on a phone - runs on its own thread while the main
	thread runs the game tic (mode 1) and the next front end (mode 2), as
	Doom 3 BFG splits them.

	A GL context is current on one thread at a time (gl_ContextSDL3.cpp keeps
	the owner). The main thread releases it at each hand-off, the render thread
	keeps it between frames, and the main thread takes it back only when it
	needs GL itself: R_GLRenderThread_ReleaseContext completes the frame and has
	the render thread release it. On Android every GL call goes through glad's
	pointers, and the guard (android/glad_gles3/opr06_gl_guard.c) wraps them once the
	thread runs: a call on a thread without the context takes it over the same
	way, so a GL call the main thread makes outside the resource syncs stays
	correct and is named in the log (glRenderThreadCalls lists them).

===============================================================================
*/

// The com.mobilerpgpack.phone build (the GLES3 tile renderer, on a phone) runs it by default: the backend is two
// thirds of the engine thread there (verified on a Mali-G610 with the OpenGL module on gl4es: 42-43 fps inline, 54-56
// with 2, same view).
#if defined( OPR06_ANDROID_RENDERER )
#define R_GL_RENDER_THREAD_DEFAULT "2"
#else
#define R_GL_RENDER_THREAD_DEFAULT "0"
#endif
idCVar r_glRenderThread( "r_glRenderThread", R_GL_RENDER_THREAD_DEFAULT, CVAR_RENDERER | CVAR_INTEGER,
	"0 runs the OpenGL backend inline; 1 runs it on a render thread while the main thread runs the game tic; "
	"2 also builds the next front end meanwhile", 0, 2 );

// gl_ContextSDL3.cpp
void GLimp_PrepareThreadedFrame( void );
void GLimp_ReleaseContextOnThisThread( void );
bool GLimp_EnsureActiveContext( const char *operation );
bool GLimp_OnMainThread( void );
#if defined( OPR06_ANDROID_RENDERER )
bool R_GLRenderThread_Suspended( void );
#endif

#if defined( OPR06_ANDROID_RENDERER )
static void R_GLRenderThread_InstallGuard( void );
#endif

static idCVar &RT_ModeCvar( void ) { return r_glRenderThread; }

static void RT_Module_PrepareFrame( void ) {
#if defined( OPR06_ANDROID_RENDERER )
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

/*
==================
R_GLRenderThread_RunOnThreadWithContext

Runs a GL operation on the context-owning render thread. A frontend operation
must not call glClientWaitSync directly after the frame handoff: the guard can
otherwise make the context current on the main thread in the gap before the
worker's ThreadBeginFrame, leaving the worker unable to acquire it.
==================
*/
bool R_GLRenderThread_RunOnThreadWithContext( const std::function<void()> &fn, const char *reason ) {
	bool ran = false;
	const auto invoke = [&] {
		if ( !GLimp_EnsureActiveContext( reason != NULL ? reason : "render-thread GL job" ) ) {
			return;
		}
		fn();
		ran = true;
	};

	if ( R_RenderThread_OnRenderThread() || !RT_ThreadRunning() ) {
		invoke();
		return ran;
	}

	// Sync first: CompleteBackEndFrame can itself issue guarded GL calls and
	// take the context back to the main thread. Releasing it before Sync lets
	// that completion reacquire it after our release, so the worker wakes
	// without the context and cannot run this job.
	R_RenderThread_Sync( reason != NULL ? reason : "render-thread GL job" );
	GLimp_ReleaseContextOnThisThread();
	R_RenderThread_RunOnThread( invoke, reason != NULL ? reason : "render-thread GL job" );
	return ran;
}

#if defined( OPR06_ANDROID_RENDERER )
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
static idList<uintptr_t>	rg_foreignCallSites;	// the GL call's caller, one line each in the log
static bool			rg_eventWatchAdded = false;

struct foreignBacktrace_t {
	uintptr_t	pcs[8];
	int			count;
};

static _Unwind_Reason_Code R_GLRenderThread_UnwindFrame( struct _Unwind_Context *context, void *arg ) {
	foreignBacktrace_t *trace = static_cast<foreignBacktrace_t *>( arg );
	const uintptr_t pc = _Unwind_GetIP( context );
	if ( pc != 0 ) {
		trace->pcs[trace->count++] = pc;
	}
	return trace->count < 8 ? _URC_NO_REASON : _URC_END_OF_STACK;
}

// "librenderer-gl_arm32.so+0x1a2b3c": symbolized offline against the unstripped module
static void R_GLRenderThread_FormatPc( uintptr_t pc, char *out, int size ) {
	Dl_info info;
	if ( dladdr( reinterpret_cast<void *>( pc ), &info ) != 0 && info.dli_fname != NULL ) {
		const char *name = strrchr( info.dli_fname, '/' );
		idStr::snPrintf( out, size, "%s+0x%x", name != NULL ? name + 1 : info.dli_fname,
			static_cast<unsigned int>( pc - reinterpret_cast<uintptr_t>( info.dli_fbase ) ) );
	} else {
		idStr::snPrintf( out, size, "0x%x", static_cast<unsigned int>( pc ) );
	}
}

// Once per GL function and caller: the call and the stack above it (the wrapper and this handler skipped).
static void R_GLRenderThread_LogForeignSite( const char *name ) {
	foreignBacktrace_t trace = {};
	_Unwind_Backtrace( R_GLRenderThread_UnwindFrame, &trace );
	// [0] this function, [1] OPR06_GLGuard_Foreign, [2] the guard wrapper, [3] the caller
	const uintptr_t site = trace.count > 3 ? trace.pcs[3] : 0;
	if ( rg_foreignCallSites.FindIndex( site ) >= 0 || rg_foreignCallSites.Num() >= 64 ) {
		return;
	}
	rg_foreignCallSites.Append( site );
	idStr line = va( "GL render thread: %s on the main thread took the context back, from", name );
	for ( int i = 3; i < trace.count; ++i ) {
		char pc[128];
		R_GLRenderThread_FormatPc( trace.pcs[i], pc, sizeof( pc ) );
		line += i == 3 ? " " : " <- ";
		line += pc;
	}
	common->Printf( "%s\n", line.c_str() );
}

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
	}
	R_GLRenderThread_LogForeignSite( name );
	(void)GLimp_EnsureActiveContext( name );
}

static void R_GLRenderThreadCalls_f( const idCmdArgs &args ) {
	if ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "reset" ) == 0 ) {
		rg_foreignCallNames.Clear();
		rg_foreignCallCounts.Clear();
		rg_foreignCallSites.Clear();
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

And it stays with the main thread until SDL has made it current again on the
new surface (it sends SDL_EVENT_DID_ENTER_FOREGROUND after that). The pump
returns once more before it blocks: a frame handed over then had the render
thread bind the context to the surface Android was destroying. SDL could not
make it current on the main thread at the resume, the render thread went on
drawing into the abandoned window, and the driver crashed in the first
pipeline it was asked for.
==================
*/
static std::atomic<bool>	rg_suspended( false );

bool R_GLRenderThread_Suspended( void ) {
	return rg_suspended.load( std::memory_order_acquire );
}

static bool SDLCALL R_GLRenderThread_EventWatch( void *, SDL_Event *event ) {
	if ( event->type == SDL_EVENT_WILL_ENTER_BACKGROUND && GLimp_OnMainThread() ) {
		(void)GLimp_EnsureActiveContext( "enter background" );
		rg_suspended.store( true, std::memory_order_release );
	} else if ( event->type == SDL_EVENT_DID_ENTER_FOREGROUND ) {
		rg_suspended.store( false, std::memory_order_release );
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

#endif // OPR06_GL_RENDER_THREAD_MODULE
