// Copyright (C) 2026 DarkMatter Productions
//
// The render thread shared by the Vulkan and OpenGL modules (vk_RenderThread.cpp,
// gl_RenderThread.cpp). The including file defines, before including this:
//
//	static idCVar &RT_ModeCvar( void );		the module's 0/1/2 cvar
//	static void RT_Module_PrepareFrame( void );	main thread, at the hand-off
//	static void RT_Module_HandOff( void );		main thread, last before the thread gets the frame
//	static void RT_Module_CompleteFrame( void );	main thread, retiring a frame
//	static void RT_Module_ThreadBeginFrame( void );	render thread, before its backend
//	static void RT_Module_ThreadExit( void );		render thread, as it stops

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#if !defined( _WIN32 )
#include <pthread.h>
#endif

/*
===============================================================================

	Render thread (HF-07, REN-07 in docs/dev/roadmap.md).

	EndFrame hands the finished command list to this thread, which runs
	RB_ExecuteBackEndCommands (the module's recording or GL calls, submit and present) while
	the main thread returns to the next frame's events, console commands,
	sound and game tic. Mode 1 joins at BeginFrame. Mode 2 also builds the
	next front end in a second arena, with immutable submitted geometry/defs,
	separate scene packets, cache headers and metrics. It joins at EndFrame
	before handing off another frame. Resource mutation and readback retain
	explicit barriers; neither mode permits a second backend in flight.

===============================================================================
*/

// The worker must unwind before any common error path can tear down the
// renderer. Keep fatality in the receipt so main-thread retirement does not
// silently turn an invariant violation into a recoverable game drop.
class renderThreadException_t : public idException {
public:
	renderThreadException_t( const char *message, bool isFatal ) : idException( message ), fatal( isFatal ) {}
	bool fatal;
};

void R_RenderThread_Error( const char *message, bool fatal ) {
	if ( R_RenderThread_OnRenderThread() ) {
		throw renderThreadException_t( message, fatal );
	}
	if ( fatal ) {
		common->FatalError( "%s", message );
	} else {
		common->Error( "%s", message );
	}
}

static frameData_t *rt_frame = NULL;
static viewDef_t *rt_primaryView = NULL;
static bool rt_takingScreenshot = false;
static bool rt_frontEndOverlap = false;
static bool rt_frameBegun = true;		// main thread: BeginFrame has run since the last hand-off
static int rt_frontEndsOverlapped = 0;
static int rt_frontEndsFinishedWhileBusy = 0;
/*
	The thread itself. The backend runs the engine's desktop-sized stack frames
	(RB_RenderDebugTools keeps a 1 MB gamma test image on the stack): it gets the
	stack the engine's own thread has, 16 MB. A Windows thread takes the
	executable's /STACK reserve (16 MB); POSIX threads are made with it
	explicitly - Android's default is 1 MB.
*/
static const size_t					RT_STACK_BYTES = 16u * 1024u * 1024u;
static void R_RenderThread_Main( void );
#if defined( _WIN32 )
static std::thread					rt_thread;
static std::thread::id				rt_threadId;
static bool RT_ThreadRunning( void ) { return rt_thread.joinable(); }
static bool RT_OnThread( void ) { return rt_thread.joinable() && std::this_thread::get_id() == rt_threadId; }
static bool RT_StartThread( void ) {
	rt_thread = std::thread( R_RenderThread_Main );
	rt_threadId = rt_thread.get_id();
	return true;
}
static void RT_JoinThread( void ) {
	rt_thread.join();
	rt_threadId = std::thread::id();
}
#else
static pthread_t					rt_pthread;
static std::atomic<bool>			rt_pthreadRunning( false );
static void *RT_ThreadEntry( void * ) {
	R_RenderThread_Main();
	return NULL;
}
static bool RT_ThreadRunning( void ) { return rt_pthreadRunning.load( std::memory_order_acquire ); }
static bool RT_OnThread( void ) { return RT_ThreadRunning() && pthread_equal( pthread_self(), rt_pthread ); }
static bool RT_StartThread( void ) {
	pthread_attr_t attr;
	pthread_attr_init( &attr );
	pthread_attr_setstacksize( &attr, RT_STACK_BYTES );
	const int result = pthread_create( &rt_pthread, &attr, RT_ThreadEntry, NULL );
	pthread_attr_destroy( &attr );
	if ( result != 0 ) {
		return false;
	}
#if defined( __ANDROID__ ) || defined( __linux__ )
	pthread_setname_np( rt_pthread, "RenderThread" );
#endif
	rt_pthreadRunning.store( true, std::memory_order_release );
	return true;
}
static void RT_JoinThread( void ) {
	pthread_join( rt_pthread, NULL );
	rt_pthreadRunning.store( false, std::memory_order_release );
}
#endif
static std::mutex					rt_mutex;
static std::condition_variable		rt_wake;
static std::condition_variable		rt_done;
static const emptyCommand_t *		rt_commands = NULL;	// owned by the render thread while rt_busy
static std::function<void()>		rt_job;				// R_RenderThread_RunOnThread: runs between frames
static bool							rt_busy = false;
static bool							rt_quit = false;
static bool							rt_failed = false;
static bool							rt_fatal = false;
static char							rt_failure[1024];
static int							rt_backEndMsec = 0;
// A frame stays owned until the main thread retires it, even when the worker
// has already finished. Clearing this on the worker loses the completion when
// a short frame finishes before the next Sync (including its errors/def ops).
static std::atomic<bool>			rt_inFlight( false );

// counters for renderThreadStats; main thread only
static int							rt_framesThreaded = 0;
static int							rt_framesInline = 0;
static int							rt_framesCompleted = 0;
static int							rt_syncWaits = 0;
static long long					rt_syncWaitUsec = 0;
static int							rt_jobsRun = 0;
static idStrList					rt_syncReasons;
static idList<int>					rt_syncReasonCounts;

static void R_RenderThread_Main( void ) {
	for ( ;; ) {
		const emptyCommand_t *cmds;
		{
			std::unique_lock<std::mutex> lock( rt_mutex );
			rt_wake.wait( lock, [] { return rt_quit || rt_commands != NULL || rt_job; } );
			if ( rt_job && rt_commands == NULL ) {
				// between frames: the main thread waits for it in R_RenderThread_RunOnThread
				std::function<void()> job;
				job.swap( rt_job );
				lock.unlock();
				job();
				lock.lock();
				rt_jobsRun++;
				rt_done.notify_all();
				continue;
			}
			if ( rt_quit && rt_commands == NULL ) {
				lock.unlock();
				RT_Module_ThreadExit();
				return;
			}
			cmds = rt_commands;
		}

		bool failed = false;
		bool fatal = false;
		const int start = Sys_Milliseconds();
		R_SetBackEndFrameData( rt_frame );
		try {
			RT_Module_ThreadBeginFrame();
			RB_ExecuteBackEndCommands( cmds );
		} catch ( const renderThreadException_t &ex ) {
			failed = true;
			fatal = ex.fatal;
			idStr::Copynz( rt_failure, ex.error, sizeof( rt_failure ) );
		} catch ( idException &ex ) {
			// common->Error queued its message for the main thread and unwound
			// this thread only; R_RenderThread_Sync re-raises it there
			failed = true;
			idStr::Copynz( rt_failure, ex.error, sizeof( rt_failure ) );
		} catch ( const std::exception &ex ) {
			failed = true;
			fatal = true;
			idStr::Copynz( rt_failure, ex.what() != NULL ? ex.what() : "unhandled std::exception on render thread", sizeof( rt_failure ) );
		} catch ( ... ) {
			failed = true;
			fatal = true;
			idStr::Copynz( rt_failure, "unknown C++ exception on render thread", sizeof( rt_failure ) );
		}
		R_RendererMetrics_MarkBackEndFinished();
		R_SetBackEndFrameData( NULL );
		const int elapsed = Sys_Milliseconds() - start;

		{
			std::lock_guard<std::mutex> lock( rt_mutex );
			rt_commands = NULL;
			rt_busy = false;
			rt_failed = rt_failed || failed;
			rt_fatal = rt_fatal || fatal;
			rt_backEndMsec = elapsed;
		}
		rt_done.notify_all();
	}
}

static bool R_RenderThread_Start( void ) {
	if ( RT_ThreadRunning() ) {
		return true;
	}
	rt_quit = false;
	if ( !RT_StartThread() ) {
		common->Warning( "Render thread could not be started (%s): the backend runs inline", RT_ModeCvar().GetName() );
		return false;
	}
	common->Printf( "Render thread started (%s %d)\n", RT_ModeCvar().GetName(), RT_ModeCvar().GetInteger() );
	return true;
}

/*
==================
R_BackEndSetCVar / R_ApplyBackEndCVars
==================
*/
struct backEndCVar_t {
	idCVar *	cvar;
	int			value;
	bool		clearModified;
};
static std::mutex		rt_cvarMutex;
static backEndCVar_t	rt_cvars[16];
static int				rt_numCVars = 0;

void R_BackEndSetCVar( idCVar &cvar, int value, bool clearModified ) {
	if ( !RT_OnThread() ) {
		cvar.SetInteger( value );
		if ( clearModified ) {
			cvar.ClearModified();
		}
		return;
	}
	std::lock_guard<std::mutex> lock( rt_cvarMutex );
	int i = 0;
	while ( i < rt_numCVars && rt_cvars[i].cvar != &cvar ) {
		i++;
	}
	if ( i == static_cast<int>( sizeof( rt_cvars ) / sizeof( rt_cvars[0] ) ) ) {
		return;		// (the backend writes three settings in all, and tries again with the next frame)
	}
	rt_cvars[i].cvar = &cvar;
	rt_cvars[i].value = value;
	rt_cvars[i].clearModified = clearModified;
	rt_numCVars = Max( rt_numCVars, i + 1 );
}

void R_ApplyBackEndCVars( void ) {
	backEndCVar_t set[sizeof( rt_cvars ) / sizeof( rt_cvars[0] )];
	int count;
	{
		std::lock_guard<std::mutex> lock( rt_cvarMutex );
		count = rt_numCVars;
		memcpy( set, rt_cvars, count * sizeof( set[0] ) );
		rt_numCVars = 0;
	}
	for ( int i = 0; i < count; i++ ) {
		set[i].cvar->SetInteger( set[i].value );
		if ( set[i].clearModified ) {
			set[i].cvar->ClearModified();
		}
	}
}

/*
==================
R_RenderThread_OnRenderThread
==================
*/
bool R_RenderThread_OnRenderThread( void ) {
	return RT_OnThread();
}

/*
==================
R_RenderThread_InFlight

True until the main thread has collected the frame's backend result. Game-tic
updates must keep queuing after recording ends, preserving their call order.
==================
*/
bool R_RenderThread_InFlight( void ) {
	return rt_inFlight.load( std::memory_order_acquire );
}

bool R_RenderThread_OverlapRequested( void ) {
	if ( R_RenderThread_OnRenderThread() ) return rt_frontEndOverlap;
	return RT_ModeCvar().GetInteger() == 2 && !r_lockSurfaces.GetBool();
}

bool R_RenderThread_FrontEndMayOverlap( void ) {
	return R_RenderThread_InFlight() && rt_frontEndOverlap;
}

void R_RenderThread_SyncFrameTemps( void ) {
	if ( !R_RenderThread_FrontEndMayOverlap() || !rt_frameBegun ) {
		R_RenderThread_Sync( "frame temps" );
	}
}

void R_RenderThread_SyncFrontEnd( const char *reason ) {
	if ( idStr::Cmp( reason, "frame" ) == 0 ) {
		rt_frameBegun = true;
	}
	if ( !R_RenderThread_FrontEndMayOverlap() ) {
		R_RenderThread_Sync( reason );
	} else if ( idStr::Cmp( reason, "frame" ) == 0 ) {
		std::lock_guard<std::mutex> lock( rt_mutex );
		if ( rt_busy ) ++rt_frontEndsOverlapped;
	}
}

viewDef_t *R_SubmittedPrimaryView( void ) {
	return R_RenderThread_OnRenderThread() ? rt_primaryView : tr.primaryView;
}

bool R_SubmittedTakingScreenshot( void ) {
	return R_RenderThread_OnRenderThread() ? rt_takingScreenshot : tr.takingScreenshot;
}

/*
==================
R_RenderThread_Begin

Main thread, from EndFrame. Returns false to have the caller execute the
commands inline: the prototype is off, a capture needs the frame now, or
the configuration requires synchronous rendering.
==================
*/
bool R_RenderThread_Begin( const emptyCommand_t *cmds ) {
	if ( !RT_ModeCvar().GetBool() || r_skipBackEnd.GetBool() || !R_RenderThread_FrameQualifies() ) {
		rt_framesInline++;
		return false;
	}
#if defined( OPR06_ANDROID_RENDERER )
	// the app is in the background: the context stays on the main thread (gl_RenderThread.cpp)
	if ( R_GLRenderThread_Suspended() ) {
		rt_framesInline++;
		return false;
	}
#endif
	if ( !R_RenderThread_Start() ) {
		rt_framesInline++;
		return false;
	}
	RT_Module_PrepareFrame();
	// All views are frozen and the preceding backend has retired. Earlier
	// resource syncs can occur inside a still-building view, so they must not
	// drain the producer's deferred geometry. Do it only at this handoff.
	if ( R_RenderThread_OverlapRequested() ) {
		R_FreeDeferredFrameSurfaces();
		R_FreeRetiredTriArrays( true );
	}
	R_CountFrameData();
	R_TemporalPresentation_SubmitFrame();
	rt_frame = frameData;
	rt_primaryView = tr.primaryView;
	rt_takingScreenshot = tr.takingScreenshot;
	rt_frontEndOverlap = R_RenderThread_OverlapRequested();
	// the frame's own post process state: the next BeginFrame resets tr's while this frame draws (mode 2 builds the
	// next front end meanwhile), so RB_ExecuteBackEndCommands reads these on the render thread, never tr's
	backEnd.postProcessTexelSize = tr.postProcessTexelSize;
	backEnd.postProcessSourceColorSpace = tr.postProcessSourceColorSpace;
	backEnd.postProcessSMAAQuality = tr.postProcessSMAAQuality;
	backEnd.resolutionScaleWidth = tr.resolutionScaleWidth;
	backEnd.resolutionScaleHeight = tr.resolutionScaleHeight;
	RT_Module_HandOff();
	{
		std::lock_guard<std::mutex> lock( rt_mutex );
		assert( !rt_busy );
		assert( !rt_inFlight.load( std::memory_order_relaxed ) );
		rt_commands = cmds;
		rt_busy = true;
		rt_inFlight.store( true, std::memory_order_release );
	}
	rt_wake.notify_one();
	rt_frameBegun = false;
	rt_framesThreaded++;
	return true;
}

static void R_RenderThread_CountReason( const char *reason ) {
	const int index = rt_syncReasons.FindIndex( reason );
	if ( index >= 0 ) {
		rt_syncReasonCounts[index]++;
		return;
	}
	if ( rt_syncReasons.Num() < 64 ) {
		rt_syncReasons.Append( reason );
		rt_syncReasonCounts.Append( 1 );
	}
}

/*
==================
R_RenderThread_Sync

Main thread. Waits for the frame on the render thread, if any, and completes
it. Resource mutations call this first; producer-only entries use the
mode-aware SyncFrontEnd barrier. The render thread never waits on itself.
==================
*/
static bool rt_deferErrorForShutdown = false;
static bool rt_deferredFailed = false;
static bool rt_deferredFatal = false;
static char rt_deferredFailure[sizeof( rt_failure )] = "";

void R_RenderThread_Sync( const char *reason ) {
	if ( !rt_inFlight.load( std::memory_order_acquire ) || R_RenderThread_OnRenderThread() ) {
		return;
	}
	const unsigned long long waitStart = R_RendererMetrics_CpuClock();
	bool failed;
	bool fatal;
	char failure[sizeof( rt_failure )];
	int backEndMsec;
	{
		std::unique_lock<std::mutex> lock( rt_mutex );
		if ( rt_busy ) {
			rt_syncWaits++;
			if ( rt_frontEndOverlap && idStr::Cmp( reason, "handoff" ) == 0 ) ++rt_frontEndsFinishedWhileBusy;
		}
		rt_done.wait( lock, [] { return !rt_busy; } );
		failed = rt_failed;
		fatal = rt_fatal;
		rt_failed = rt_fatal = false;
		idStr::Copynz( failure, rt_failure, sizeof( failure ) );
		backEndMsec = rt_backEndMsec;
	}
	// Release ownership before completion: frame/cache retirement calls Sync,
	// and applying queued world updates must take their immediate paths.
	rt_inFlight.store( false, std::memory_order_release );
	rt_framesCompleted++;
	rt_syncWaitUsec += static_cast<long long>( R_RendererMetrics_CpuClock() - waitStart );	// microseconds
	if ( idStr::Cmp( reason, "frame" ) != 0 ) {
		R_RenderThread_CountReason( reason );
	}

	struct frameCleanupGuard_t {
		~frameCleanupGuard_t() {
			R_SetBackEndFrameData( NULL );
			rt_frame = NULL;
			rt_primaryView = NULL;
			rt_frontEndOverlap = false;
			RT_Module_CompleteFrame();
		}
	};
	R_SetBackEndFrameData( rt_frame );
	R_RendererMetrics_RecordSubmitMsec( backEndMsec );
	{
		frameCleanupGuard_t guard;
		tr.CompleteBackEndFrame();
	}

	if ( rt_deferErrorForShutdown ) {
		rt_deferredFailed = failed;
		rt_deferredFatal = fatal;
		idStr::Copynz( rt_deferredFailure, failure, sizeof( rt_deferredFailure ) );
		return;
	}

	if ( fatal ) {
		common->FatalError( "render thread: %s", failure );
	}
	if ( failed ) {
		common->Error( "render thread: %s", failure );
	}
}

/*
==================
R_RenderThread_RunOnThread

Main thread. Completes the frame in flight, then runs fn on the render thread
between frames and waits for it: the work that has to happen on the thread
that owns a per-thread resource (the GL module's context). Runs fn here when
the thread does not exist.
==================
*/
void R_RenderThread_RunOnThread( const std::function<void()> &fn, const char *reason ) {
	if ( R_RenderThread_OnRenderThread() || !RT_ThreadRunning() ) {
		fn();
		return;
	}
	R_RenderThread_Sync( reason );
	std::unique_lock<std::mutex> lock( rt_mutex );
	const int target = rt_jobsRun + 1;
	rt_job = fn;
	rt_wake.notify_one();
	rt_done.wait( lock, [target] { return rt_jobsRun >= target; } );
}

/*
==================
R_RenderThread_Shutdown

Main thread. Completes any frame in flight and joins the thread; the device
and frame memory may be torn down afterwards.
==================
*/
void R_RenderThread_Shutdown( void ) {
	if ( R_RenderThread_OnRenderThread() ) {
		// Only the main thread owns thread lifetime; never join ourselves.
		return;
	}
	bool failed = false;
	bool fatal = false;
	char failure[sizeof( rt_failure )];
	failure[ 0 ] = '\0';
	{
		struct deferErrorScope_t {
			deferErrorScope_t() {
				rt_deferErrorForShutdown = true;
				rt_deferredFailed = false;
				rt_deferredFatal = false;
				rt_deferredFailure[ 0 ] = '\0';
			}
			~deferErrorScope_t() {
				rt_deferErrorForShutdown = false;
			}
		} deferScope;
		R_RenderThread_Sync( "shutdown" );
		failed = rt_deferredFailed;
		fatal = rt_deferredFatal;
		idStr::Copynz( failure, rt_deferredFailure, sizeof( failure ) );
	}
	if ( RT_ThreadRunning() ) {
		{
			std::lock_guard<std::mutex> lock( rt_mutex );
			rt_quit = true;
		}
		rt_wake.notify_all();
		RT_JoinThread();
		common->Printf( "Render thread stopped\n" );
	}
	if ( fatal ) {
		common->FatalError( "render thread: %s", failure );
	}
	if ( failed ) {
		common->Error( "render thread: %s", failure );
	}
}

/*
==================
R_RenderThreadStats_f
==================
*/
static void R_RenderThreadStats_f( const idCmdArgs &args ) {
	// Report one closed interval, including a frame that finished before this
	// command. Reset must not orphan its handoff in the next interval's count.
	R_RenderThread_Sync( "stats" );
	if ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "reset" ) == 0 ) {
		rt_framesThreaded = rt_framesInline = rt_framesCompleted = rt_syncWaits = 0;
		rt_frontEndsOverlapped = rt_frontEndsFinishedWhileBusy = 0;
		rt_syncWaitUsec = 0;
		rt_syncReasons.Clear();
		rt_syncReasonCounts.Clear();
		return;
	}
	common->Printf( "Render thread: enabled=%d running=%d threaded=%d inline=%d waits=%d waitMs=%.2f completed=%d\n",
		RT_ModeCvar().GetBool() ? 1 : 0, RT_ThreadRunning() ? 1 : 0, rt_framesThreaded, rt_framesInline,
		rt_syncWaits, rt_syncWaitUsec * 0.001f, rt_framesCompleted );
	common->Printf( "Render thread overlap: mode=%d frontEndsWhileBusy=%d frontEndsFinishedWhileBusy=%d\n", RT_ModeCvar().GetInteger(), rt_frontEndsOverlapped, rt_frontEndsFinishedWhileBusy );
	for ( int i = 0; i < rt_syncReasons.Num(); i++ ) {
		common->Printf( "Render thread early sync: %s=%d\n", rt_syncReasons[i].c_str(), rt_syncReasonCounts[i] );
	}
}

void R_RenderThread_Init( void ) {
	cmdSystem->AddCommand( "renderThreadStats", R_RenderThreadStats_f, CMD_FL_RENDERER,
		"prints render-thread frame counts and the main-thread entries that waited for it; 'reset' clears them" );
}
