// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The GLES3 backend's seam into the renderer: what the kept front end and
	tr_backend.cpp (the frame driver: RB_ExecuteBackEndCommands, RB_SetBuffer,
	RB_SwapBuffers) call in the translation units this module leaves out
	(draw_arb2.cpp, draw_common.cpp, draw_pbr.cpp, draw_volumetric.cpp,
	tr_render.cpp, tr_rendertools.cpp), as upstream's GLES module does it
	(GLES/gles_Backend.cpp):

	- the view draw (RB_DrawView), with the bookkeeping of tr_render.cpp's;
	- the back buffer passes: resolution scale, colour mapping;
	- the CPU helpers of tr_render.cpp (texture matrices, light scale);
	- the debug lines, polygons and text of tr_rendertools.cpp;
	- "not taken" for the modern executor's, the ARB2 shadow map cache's
	  and the temporal presentation's calls, which never run on ES.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include <cstdint>
#include <mutex>
#include <vector>

#include "gles3_local.h"
#include "../ShadowMapArb2Parity.h"
#include "../ModernShadowMaps.h"
#include "../GLStateCache.h"
#include "../RendererMetrics.h"
#include "../simplex.h"	// the debug text's line font

#include "opr06_texture_cache.h"
#include "opr06_gl_guard.h"

/*
===============================================================================

	Init and shutdown

===============================================================================
*/

// the config is shared with the GL module, whose Android default kept stencil shadows: the tile renderer turns
// shadow maps on once, and the player's choice in the menu stands after that
static idCVar r_gles3ShadowMapsDefaulted( "r_gles3ShadowMapsDefaulted", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"set once the OpenGL ES 3.2 renderer has turned r_useShadowMap on, its default" );

// MSAA is off unless the player turns it on. The renderer once turned 4x on by itself and the config kept it:
// put back to off once (r_gles3MsaaOffReset), the player's choice stands after that.
static idCVar r_gles3MsaaOffReset( "r_gles3MsaaOffReset", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"set once the OpenGL ES 3.2 renderer has put r_multiSamples back to 0, its default" );

// the merged world is on by default (gles3_WorldMerge.cpp): the 0 a config kept from when it was off is put to 1 once,
// the player's choice stands after that
extern idCVar r_gles3WorldMerge;
static idCVar r_gles3WorldMergeOnDefaulted( "r_gles3WorldMergeOnDefaulted", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"set once the OpenGL ES 3.2 renderer has put r_gles3WorldMerge to 1, its default" );

// the multi light draws are off by default (gles3_LightBatch.cpp): a 1 the config kept is put back to 0 once, the
// player's choice stands after that (made 2026-12-12, when they cost draws)
extern idCVar r_gles3LightBatching;
static idCVar r_gles3LightBatchingOffReset( "r_gles3LightBatchingOffReset", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"set once the OpenGL ES 3.2 renderer has put r_gles3LightBatching back to 0, its default" );

/*
===============================================================================

	What a frame cost (r_gles3ShowStats)

===============================================================================
*/

static idCVar r_gles3ShowStats( "r_gles3ShowStats", "0", CVAR_RENDERER | CVAR_BOOL,
	"print every frame what the OpenGL ES 3.2 renderer drew: the draw calls by what they were for (scene, lighting, "
	"shadows, post and 2D), the instanced and merged draws, the framebuffer, program and texture binds, the multi "
	"light draws, the shadow maps and their cache, the back end's CPU time" );

/*
===============================================================================

	ANGLE's own counters (r_gles3AngleCounters)

	ANGLE, the Vulkan backend under OpenGL ES on the phones, counts what it did in a frame: its render passes, the
	attachments it loaded, stored, cleared, resolved and unresolved (emulated EXT_multisampled_render_to_texture
	writes the resolved image back into the samples with full screen draws), buffers it copied because the GPU still
	used them, descriptor writes, pipeline cache misses... and gives them through GL_AMD_performance_monitor.
	r_gles3AngleCounters N prints every N frames each counter's mean a frame and its last value, read at the
	frame's end before the swap (ANGLE resets its per frame counters there, the others keep growing). Two readings,
	a fast state and a slow one, show what ANGLE does differently without a GPU profiler. Nothing runs at 0.

===============================================================================
*/

static idCVar r_gles3AngleCounters( "r_gles3AngleCounters", "0", CVAR_RENDERER | CVAR_INTEGER,
	"every N frames: the counters of ANGLE (GL_AMD_performance_monitor: render passes, attachment loads, stores, "
	"resolves and unresolves, ghosted buffers...), their mean a frame over the N frames and their last value; 0 off",
	0, 100000 );

struct gles3PerfCounter_t {
	GLuint		group;
	GLuint		counter;
	idStr		name;
	uint64_t	sum;
	uint64_t	last;
	bool		perFrame;	// ANGLE resets it at every present (ContextVk::resetPerFramePerfCounters), the others grow
	bool		havePrevious;
};
static idList<gles3PerfCounter_t>	gles3PerfCounters;
static idList<GLuint>				gles3PerfData;
static GLuint	gles3PerfMonitor = 0;		// 0: ANGLE's own monitor (it takes no other), else one made after 0 failed
static int		gles3PerfGeneration = -1;
static int		gles3PerfFrames = 0;
static bool		gles3PerfUnavailable = false;
static bool		gles3PerfActive = false;		// glBeginPerfMonitorAMD: ANGLE fills its counters only while a monitor runs

static void RB_GLES3_PerfCountersSetup( void ) {
	gles3PerfGeneration = tr.glContextGeneration;
	gles3PerfCounters.Clear();
	gles3PerfMonitor = 0;
	gles3PerfFrames = 0;
	gles3PerfActive = false;
	gles3PerfUnavailable = !GLAD_GL_AMD_performance_monitor || glGetPerfMonitorGroupsAMD == NULL
		|| glGetPerfMonitorCountersAMD == NULL || glGetPerfMonitorCounterStringAMD == NULL || glGetPerfMonitorCounterDataAMD == NULL;
	if ( gles3PerfUnavailable ) {
		common->Printf( "r_gles3AngleCounters: this context has no GL_AMD_performance_monitor\n" );
		return;
	}
	GLint numGroups = 0;
	glGetPerfMonitorGroupsAMD( &numGroups, 0, NULL );
	idList<GLuint> groups;
	groups.SetNum( Max( numGroups, 0 ) );
	if ( numGroups > 0 ) {
		glGetPerfMonitorGroupsAMD( &numGroups, numGroups, groups.Ptr() );
	}
	for ( int g = 0; g < groups.Num(); g++ ) {
		GLint numCounters = 0;
		GLint maxActive = 0;
		glGetPerfMonitorCountersAMD( groups[g], &numCounters, &maxActive, 0, NULL );
		idList<GLuint> counters;
		counters.SetNum( Max( numCounters, 0 ) );
		if ( numCounters > 0 ) {
			glGetPerfMonitorCountersAMD( groups[g], &numCounters, &maxActive, numCounters, counters.Ptr() );
		}
		for ( int c = 0; c < counters.Num(); c++ ) {
			// (the name ends at its terminator: ANGLE gives a length one short, GetPerfMonitorString's characters
			// written less one, and cut there "renderPasses" never matched the five counters ANGLE resets a frame)
			char name[128] = {};
			GLsizei length = 0;
			glGetPerfMonitorCounterStringAMD( groups[g], counters[c], sizeof( name ) - 1, &length, name );
			name[ sizeof( name ) - 1 ] = '\0';
			gles3PerfCounter_t &counter = gles3PerfCounters.Alloc();
			counter.group = groups[g];
			counter.counter = counters[c];
			counter.name = name[0] != '\0' ? name : va( "group %u counter %u", groups[g], counters[c] );
			counter.sum = 0;
			counter.last = 0;
			static const char *const perFrame[] = { "renderPasses", "writeDescriptorSets", "flushedOutsideRenderPassCommandBuffers",
				"resolveImageCommands", "descriptorSetAllocations" };
			counter.perFrame = false;
			for ( const char *name : perFrame ) {
				counter.perFrame |= counter.name == name;
			}
			counter.havePrevious = false;
		}
	}
	// a monitor that runs: ANGLE updates its counters for a read only while one is active
	// (ContextVk::getPerfMonitorCounters returns the last values otherwise, zeros at first)
	if ( glGenPerfMonitorsAMD != NULL && glBeginPerfMonitorAMD != NULL ) {
		glGenPerfMonitorsAMD( 1, &gles3PerfMonitor );
		glBeginPerfMonitorAMD( gles3PerfMonitor );
		gles3PerfActive = true;
	}
	common->Printf( "r_gles3AngleCounters: %d counters in %d groups, monitor %u %s\n", gles3PerfCounters.Num(), groups.Num(),
		gles3PerfMonitor, gles3PerfActive ? "running" : "not started (no glBeginPerfMonitorAMD)" );
}

// The counters as they are now (group, counter and a 64 bit value each, GL_AMD_performance_monitor's layout of an
// UNSIGNED_INT64 counter): false when the monitor gave nothing
static bool RB_GLES3_ReadPerfCounters( void ) {
	while ( glGetError() != GL_NO_ERROR ) {
	}
	GLint size = 0;
	glGetPerfMonitorCounterDataAMD( gles3PerfMonitor, GL_PERFMON_RESULT_SIZE_AMD, sizeof( size ), reinterpret_cast<GLuint *>( &size ), NULL );
	if ( glGetError() != GL_NO_ERROR || size <= 0 ) {
		return false;
	}
	gles3PerfData.SetNum( ( size + 3 ) / 4 );
	GLint written = 0;
	glGetPerfMonitorCounterDataAMD( gles3PerfMonitor, GL_PERFMON_RESULT_AMD, size, gles3PerfData.Ptr(), &written );
	if ( glGetError() != GL_NO_ERROR || written <= 0 ) {
		return false;
	}
	const int words = Min( static_cast<int>( written / 4 ), gles3PerfData.Num() );
	for ( int i = 0; i + 4 <= words; i += 4 ) {
		uint64_t value = 0;
		memcpy( &value, &gles3PerfData[i + 2], sizeof( value ) );
		for ( int c = 0; c < gles3PerfCounters.Num(); c++ ) {
			gles3PerfCounter_t &counter = gles3PerfCounters[c];
			if ( counter.group == gles3PerfData[i] && counter.counter == gles3PerfData[i + 1] ) {
				// a frame's own count, or what a growing counter gained since the last frame
				if ( counter.perFrame ) {
					counter.sum += value;
				} else if ( counter.havePrevious ) {
					counter.sum += value >= counter.last ? value - counter.last : value;
				}
				counter.havePrevious = true;
				counter.last = value;
				break;
			}
		}
	}
	return true;
}

static int gles3TraceFramesLeft = 0;	// r_gles3PassTrace's frames to go (it reads the counters too)

static void RB_GLES3_AngleCounters( void ) {
	const int every = r_gles3AngleCounters.GetInteger();
	if ( every <= 0 ) {
		gles3PerfFrames = 0;
		if ( gles3TraceFramesLeft > 0 ) {
			return;		// (the trace's monitor)
		}
		if ( gles3PerfActive && gles3PerfGeneration == tr.glContextGeneration && glEndPerfMonitorAMD != NULL ) {
			glEndPerfMonitorAMD( gles3PerfMonitor );
		}
		gles3PerfActive = false;
		gles3PerfGeneration = -1;		// set up again (and begun) the next time
		return;
	}
	if ( gles3PerfGeneration != tr.glContextGeneration ) {
		RB_GLES3_PerfCountersSetup();
	}
	if ( gles3PerfUnavailable || gles3PerfCounters.Num() == 0 ) {
		return;
	}
	if ( !RB_GLES3_ReadPerfCounters() ) {
		common->Printf( "r_gles3AngleCounters: the counters could not be read\n" );
		gles3PerfUnavailable = true;
		return;
	}
	if ( ++gles3PerfFrames < every ) {
		return;
	}
	common->Printf( "ANGLE counters a frame, the mean over %d frames (the value now: a frame's for the five ANGLE resets at the "
		"present, the total for the others):\n", gles3PerfFrames );
	for ( int c = 0; c < gles3PerfCounters.Num(); c++ ) {
		gles3PerfCounter_t &counter = gles3PerfCounters[c];
		if ( counter.sum != 0 || counter.last != 0 ) {
			common->Printf( "  %-48s %12.1f (%llu)\n", counter.name.c_str(), static_cast<double>( counter.sum ) / gles3PerfFrames,
				static_cast<unsigned long long>( counter.last ) );
		}
		counter.sum = 0;
	}
	gles3PerfFrames = 0;
}

gles3FrameStats_t gles3FrameStats = { GLES3_DRAW_POST };
gles3FrameStats_t gles3LastFrameStats = { GLES3_DRAW_POST };
static unsigned long long gles3FrameStatsStart = 0;	// microseconds: the frame's first view

/*
====================
r_gles3PassTrace

The GL calls of the next N frames' tile passes, as the GL guard reports them (opr06_gl_guard.c, gen_gl_guard.py:
r_glRenderThread installs it): framebuffer binds, viewports, clears and invalidations, blits, copies, readbacks,
texture and buffer writes, syncs, flushes, queries, compute, attachment changes, and the draws between them - printed
at each frame's end with its breaks. A framebuffer drawn into after another one, or after a call that ends a pass on a
tiler (a blit, a copy, a read, a mipmap, a sync, a flush, a query, compute, an attachment change; ANGLE also ends it
for an upload into a resource the pass uses), without a clear or an invalidation of what it draws first, loads what
it had and resumes its pass: a break (what it has to load GL tells at its first draw: a depth target alone loads no
colour). Under ANGLE its counters are read before every call and draw (GL_AMD_performance_monitor): "ANGLE:" lines
say where it began a render pass and where it ended one that loaded an attachment - the passes ANGLE ends itself (an
upload into what the pass reads, a depth feedback loop), which the GL calls do not show. condump keeps it (the log
drops lines on some phones).
====================
*/
static idCVar r_gles3PassTrace( "r_gles3PassTrace", "0", CVAR_RENDERER | CVAR_INTEGER,
	"the GL calls of the next N frames' render passes and their breaks, printed at each frame's end (needs "
	"r_glRenderThread: the GL guard reports them); 0 off", 0, 100 );
static idCVar r_gles3PassTraceLines( "r_gles3PassTraceLines", "500", CVAR_RENDERER | CVAR_INTEGER,
	"the call lines a traced frame lists at most; its passes' ends, breaks, copies and ANGLE's loads always (a frame of "
	"thousands of calls, a scene with rain, lost its tail and its summary in Android's log)", 0, 100000 );

struct gles3TraceEvent_t {
	const char	*name;		// the GL function, or "draws"
	long long	a, b;		// two of its arguments (gen_gl_guard.py's TRACE), the count for draws
	long long	c;			// bytes a pixel: the draws' attachments (RB_GLES3_TraceBytes), a copy's source
};
static std::mutex &gles3TraceMutex = *new std::mutex;	// the guard calls in from any thread with the context
static std::vector<gles3TraceEvent_t> &gles3TraceEvents = *new std::vector<gles3TraceEvent_t>;
static int gles3TracePendingDraws = 0;
static int gles3TracePendingAttachments = 0;	// the draws' framebuffer's attachments (RB_GLES3_TraceAttachments)
static long long gles3TracePendingBytes = 0;	// and their bytes a pixel (RB_GLES3_TraceBytes)
static int gles3TraceFrame = 0;
// the traced frames together: passes, breaks, traffic, ANGLE's passes and loads
struct gles3TraceTotals_t {
	int			frames, minPasses, maxPasses, maxBreaks;
	double		loaded, stored, copied;
	long long	anglePasses, angleLoads;
};
static gles3TraceTotals_t gles3TraceTotals;

// ANGLE's counters read before every traced call and draw: where ANGLE began its render passes and ended those that loaded
// an attachment, which its GL calls alone do not tell (ANGLE ends a pass for an upload into what the pass reads, a
// depth feedback loop...). ANGLE counts a render pass where it begins it, the load operations where it ends it.
enum { GLES3_TRACE_ANGLE_PASSES, GLES3_TRACE_ANGLE_COLOR_LOADS, GLES3_TRACE_ANGLE_DEPTH_LOADS, GLES3_TRACE_ANGLE_STENCIL_LOADS,
	GLES3_TRACE_ANGLE_COUNTERS };
static const char *const gles3TraceAngleNames[GLES3_TRACE_ANGLE_COUNTERS] = { "renderPasses", "colorLoadOpLoads",
	"depthLoadOpLoads", "stencilLoadOpLoads" };
static bool gles3TraceAngle = false;
static bool gles3TraceAngleHave = false;
static int gles3TraceAngleIndex[GLES3_TRACE_ANGLE_COUNTERS];	// into gles3PerfCounters
static uint64_t gles3TraceAngleLast[GLES3_TRACE_ANGLE_COUNTERS];
static std::vector<GLuint> &gles3TraceAngleData = *new std::vector<GLuint>;

static bool RB_GLES3_TraceAngleSetup( void ) {
	if ( gles3PerfGeneration != tr.glContextGeneration ) {
		RB_GLES3_PerfCountersSetup();
	}
	if ( gles3PerfUnavailable || !gles3PerfActive ) {
		return false;
	}
	for ( int i = 0; i < GLES3_TRACE_ANGLE_COUNTERS; i++ ) {
		gles3TraceAngleIndex[i] = -1;
		for ( int c = 0; c < gles3PerfCounters.Num(); c++ ) {
			if ( gles3PerfCounters[c].name == gles3TraceAngleNames[i] ) {
				gles3TraceAngleIndex[i] = c;
			}
		}
		if ( gles3TraceAngleIndex[i] < 0 ) {
			common->Printf( "GLES3 pass trace: ANGLE has no counter %s\n", gles3TraceAngleNames[i] );
			return false;
		}
	}
	GLint size = 0;
	glGetPerfMonitorCounterDataAMD( gles3PerfMonitor, GL_PERFMON_RESULT_SIZE_AMD, sizeof( size ), reinterpret_cast<GLuint *>( &size ), NULL );
	if ( size <= 0 ) {
		return false;
	}
	gles3TraceAngleData.assign( ( size + 3 ) / 4, 0 );
	gles3TraceAngleHave = false;
	return true;
}

static bool RB_GLES3_TraceReadAngle( uint64_t values[GLES3_TRACE_ANGLE_COUNTERS] ) {
	GLint written = 0;
	glGetPerfMonitorCounterDataAMD( gles3PerfMonitor, GL_PERFMON_RESULT_AMD, ( GLsizei )( gles3TraceAngleData.size() * 4 ),
		gles3TraceAngleData.data(), &written );
	int found = 0;
	const int words = Min( static_cast<int>( written / 4 ), static_cast<int>( gles3TraceAngleData.size() ) );
	for ( int w = 0; w + 4 <= words; w += 4 ) {
		for ( int i = 0; i < GLES3_TRACE_ANGLE_COUNTERS; i++ ) {
			const gles3PerfCounter_t &counter = gles3PerfCounters[ gles3TraceAngleIndex[i] ];
			if ( counter.group == gles3TraceAngleData[w] && counter.counter == gles3TraceAngleData[w + 1] ) {
				memcpy( &values[i], &gles3TraceAngleData[w + 2], sizeof( values[i] ) );
				found++;
			}
		}
	}
	return found == GLES3_TRACE_ANGLE_COUNTERS;
}

// (gles3TraceMutex held) the draws counted since the last call, as one event
static void RB_GLES3_TraceFlushDrawsLocked( void ) {
	if ( gles3TracePendingDraws > 0 ) {
		gles3TraceEvents.push_back( { "draws", gles3TracePendingDraws, gles3TracePendingAttachments, gles3TracePendingBytes } );
		gles3TracePendingDraws = 0;
	}
}

// (gles3TraceMutex held) what ANGLE did since the last reading, as an event before the next call's
static void RB_GLES3_TraceAngleLocked( void ) {
	uint64_t now[GLES3_TRACE_ANGLE_COUNTERS];
	if ( !gles3TraceAngle || !RB_GLES3_TraceReadAngle( now ) ) {
		return;
	}
	long long delta[GLES3_TRACE_ANGLE_COUNTERS];
	bool changed = false;
	for ( int i = 0; i < GLES3_TRACE_ANGLE_COUNTERS; i++ ) {
		// (the render passes go back to 0 at the present: ContextVk::resetPerFramePerfCounters)
		delta[i] = !gles3TraceAngleHave ? 0 : now[i] >= gles3TraceAngleLast[i] ? ( long long )( now[i] - gles3TraceAngleLast[i] )
			: ( long long )now[i];
		changed |= delta[i] != 0;
		gles3TraceAngleLast[i] = now[i];
	}
	gles3TraceAngleHave = true;
	if ( changed ) {
		RB_GLES3_TraceFlushDrawsLocked();
		gles3TraceEvents.push_back( { "ANGLE", delta[GLES3_TRACE_ANGLE_PASSES], ( delta[GLES3_TRACE_ANGLE_COLOR_LOADS] & 0xffff )
			| ( delta[GLES3_TRACE_ANGLE_DEPTH_LOADS] & 0xffff ) << 16 | ( delta[GLES3_TRACE_ANGLE_STENCIL_LOADS] & 0xffff ) << 32 } );
	}
}

// the attachments of the framebuffer the draws go to, asked of GL at a group's first draw: a depth target alone loads
// no colour (the SSAO's depth pass), a colour one no depth
enum { GLES3_TRACE_HAS_COLOR = 1, GLES3_TRACE_HAS_DEPTH = 2, GLES3_TRACE_HAS_STENCIL = 4, GLES3_TRACE_ATTACHMENTS_KNOWN = 0x10 };
static int RB_GLES3_TraceAttachments( void ) {
	GLint fbo = 0;
	glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &fbo );
	const GLenum attachments[3] = { fbo == 0 ? ( GLenum )GL_BACK : ( GLenum )GL_COLOR_ATTACHMENT0,
		fbo == 0 ? ( GLenum )GL_DEPTH : ( GLenum )GL_DEPTH_ATTACHMENT, fbo == 0 ? ( GLenum )GL_STENCIL : ( GLenum )GL_STENCIL_ATTACHMENT };
	int bits = GLES3_TRACE_ATTACHMENTS_KNOWN;
	for ( int i = 0; i < 3; i++ ) {
		GLint type = GL_NONE;
		glGetFramebufferAttachmentParameteriv( GL_DRAW_FRAMEBUFFER, attachments[i], GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type );
		if ( type != GL_NONE ) {
			bits |= 1 << i;
		}
	}
	return bits;
}

/*
the bytes a pixel of a framebuffer's attachments, as GL tells their formats: what a load or a store of the pass moves
(a renderbuffer's samples each, as ANGLE's MSAA path keeps them; EXT_multisampled_render_to_texture's samples stay on
the tile and move resolved). Packed: colour (every colour attachment) | depth << 16 | stencil << 32; a depth-stencil
format counts as depth.
*/
static int RB_GLES3_TraceFormatBytes( int bits ) {
	const int bytes = ( bits + 7 ) / 8;
	int pow2 = 1;
	while ( pow2 < bytes ) {
		pow2 <<= 1;
	}
	return bytes > 0 ? pow2 : 0;
}

static int RB_GLES3_TraceSamples( GLenum target, GLenum attachment, GLint type ) {
	if ( type != GL_RENDERBUFFER ) {
		return 1;
	}
	GLint name = 0, bound = 0, samples = 0;
	glGetFramebufferAttachmentParameteriv( target, attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name );
	glGetIntegerv( GL_RENDERBUFFER_BINDING, &bound );
	glBindRenderbuffer( GL_RENDERBUFFER, ( GLuint )name );
	glGetRenderbufferParameteriv( GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &samples );
	glBindRenderbuffer( GL_RENDERBUFFER, ( GLuint )bound );
	return Max( 1, samples );
}

static long long RB_GLES3_TraceBytes( GLenum target ) {
	GLint fbo = 0;
	glGetIntegerv( target == GL_READ_FRAMEBUFFER ? GL_READ_FRAMEBUFFER_BINDING : GL_DRAW_FRAMEBUFFER_BINDING, &fbo );
	auto param = [target]( GLenum attachment, GLenum pname ) {
		GLint value = 0;
		glGetFramebufferAttachmentParameteriv( target, attachment, pname, &value );
		return value;
	};
	long long colour = 0;
	const int colourAttachments = fbo == 0 ? 1 : 4;
	for ( int i = 0; i < colourAttachments; i++ ) {
		const GLenum attachment = fbo == 0 ? ( GLenum )GL_BACK : ( GLenum )( GL_COLOR_ATTACHMENT0 + i );
		const GLint type = param( attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE );
		if ( type == GL_NONE ) {
			continue;
		}
		const int bits = param( attachment, GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE ) + param( attachment, GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE )
			+ param( attachment, GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE ) + param( attachment, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE );
		colour += RB_GLES3_TraceFormatBytes( bits ) * RB_GLES3_TraceSamples( target, attachment, type );
	}
	const GLenum depthAttachment = fbo == 0 ? ( GLenum )GL_DEPTH : ( GLenum )GL_DEPTH_ATTACHMENT;
	const GLenum stencilAttachment = fbo == 0 ? ( GLenum )GL_STENCIL : ( GLenum )GL_STENCIL_ATTACHMENT;
	const GLint depthType = param( depthAttachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE );
	const GLint stencilType = param( stencilAttachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE );
	const int depthBits = depthType != GL_NONE ? param( depthAttachment, GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE ) : 0;
	const int stencilBits = stencilType != GL_NONE ? param( stencilAttachment, GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE ) : 0;
	const bool shared = fbo != 0 && depthType != GL_NONE && stencilType != GL_NONE && depthType == stencilType
		&& param( depthAttachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME ) == param( stencilAttachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME );
	long long depth = 0, stencil = 0;
	if ( shared ) {
		depth = RB_GLES3_TraceFormatBytes( depthBits + stencilBits ) * RB_GLES3_TraceSamples( target, depthAttachment, depthType );
	} else {
		depth = depthBits > 0 ? RB_GLES3_TraceFormatBytes( depthBits ) * RB_GLES3_TraceSamples( target, depthAttachment, depthType ) : 0;
		stencil = stencilBits > 0 ? RB_GLES3_TraceFormatBytes( stencilBits ) * RB_GLES3_TraceSamples( target, stencilAttachment, stencilType ) : 0;
	}
	return ( colour & 0xffff ) | ( depth & 0xffff ) << 16 | ( stencil & 0xffff ) << 32;
}

static bool RB_GLES3_TraceCopies( const char *name ) {
	return strcmp( name, "glBlitFramebuffer" ) == 0 || idStr::Cmpn( name, "glCopyTex", 9 ) == 0 || strcmp( name, "glReadPixels" ) == 0;
}

extern "C" void OPR06_GLTrace_Call( const char *name, long long a, long long b ) {
	std::lock_guard<std::mutex> lock( gles3TraceMutex );
	RB_GLES3_TraceAngleLocked();
	RB_GLES3_TraceFlushDrawsLocked();
	// a copy's source: the read framebuffer's colour, or its depth for a depth blit
	long long c = 0;
	if ( RB_GLES3_TraceCopies( name ) ) {
		const long long bytes = RB_GLES3_TraceBytes( GL_READ_FRAMEBUFFER );
		c = strcmp( name, "glBlitFramebuffer" ) == 0 && ( a & GL_COLOR_BUFFER_BIT ) == 0 ? ( ( bytes >> 16 ) & 0xffff ) + ( ( bytes >> 32 ) & 0xffff )
			: ( bytes & 0xffff );
	} else if ( idStr::Cmpn( name, "glCopyImageSubData", 18 ) == 0 ) {
		c = 4;	// (the format is the texture's: not asked)
	}
	gles3TraceEvents.push_back( { name, a, b, c } );
}

extern "C" void OPR06_GLTrace_Draw( void ) {
	std::lock_guard<std::mutex> lock( gles3TraceMutex );
	RB_GLES3_TraceAngleLocked();
	if ( gles3TracePendingDraws == 0 ) {
		gles3TracePendingAttachments = RB_GLES3_TraceAttachments();
		gles3TracePendingBytes = RB_GLES3_TraceBytes( GL_DRAW_FRAMEBUFFER );
	}
	gles3TracePendingDraws++;
}

// a call after which a tiler's pass cannot go on (ANGLE: FramebufferVk / ContextVk end it); the uploads only when the
// pass reads what they write, which the trace cannot tell: marked apart
static bool RB_GLES3_TraceEndsPass( const char *name ) {
	static const char *const enders[] = { "glBlitFramebuffer", "glCopyTexSubImage2D", "glCopyTexImage2D",
		"glCopyTexSubImage3D", "glCopyImageSubData", "glCopyImageSubDataEXT", "glCopyImageSubDataOES", "glReadPixels",
		"glGenerateMipmap", "glFenceSync", "glClientWaitSync", "glWaitSync", "glFlush", "glFinish", "glBeginQuery",
		"glEndQuery", "glBeginQueryEXT", "glEndQueryEXT", "glQueryCounterEXT", "glDispatchCompute",
		"glDispatchComputeIndirect", "glMemoryBarrier", "glFramebufferTexture2D", "glFramebufferTextureLayer",
		"glFramebufferRenderbuffer", "glFramebufferTexture2DMultisampleEXT", "glDrawBuffers",
		"glBeginTransformFeedback", "glEndTransformFeedback", "glCopyBufferSubData" };
	for ( const char *ender : enders ) {
		if ( strcmp( name, ender ) == 0 ) {
			return true;
		}
	}
	return false;
}

static bool RB_GLES3_TraceUpload( const char *name ) {
	return idStr::Cmpn( name, "glTex", 5 ) == 0 || idStr::Cmpn( name, "glCompressedTex", 15 ) == 0 || strcmp( name, "glBufferData" ) == 0
		|| strcmp( name, "glBufferSubData" ) == 0 || strcmp( name, "glMapBufferRange" ) == 0 || strcmp( name, "glUnmapBuffer" ) == 0;
}

static void RB_GLES3_PassTrace( void ) {
	if ( gles3TraceFramesLeft > 0 ) {
		std::vector<gles3TraceEvent_t> events;
		{
			std::lock_guard<std::mutex> lock( gles3TraceMutex );
			RB_GLES3_TraceAngleLocked();
			RB_GLES3_TraceFlushDrawsLocked();
			events.swap( gles3TraceEvents );
		}
		common->Printf( "---- GLES3 pass trace, frame %d: %d calls%s ----\n", gles3TraceFrame, ( int )events.size(),
			// (asked here, of the frame that has just been drawn: the guard comes with the render thread, which the frame
			// the trace is switched on in may still have ahead of it)
			events.empty() && !OPR06_GLGuard_Installed() ? " - the GL guard is not installed (r_glRenderThread 0): nothing is seen" : "" );
		// the walk: which framebuffer draws, whether its pass started from a clear or an invalidation, what ended it
		long long drawFbo = -1;
		struct fboState_t { long long fbo; int width, height, passes, resumed, startsLoaded; double loaded, stored; };
		std::vector<fboState_t> fbos;
		auto fboState = [&fbos]( long long fbo ) -> fboState_t & {
			for ( fboState_t &f : fbos ) {
				if ( f.fbo == fbo ) {
					return f;
				}
			}
			fbos.push_back( { fbo, 0, 0, 0, 0, 0, 0.0, 0.0 } );
			return fbos.back();
		};
		bool passOpen = false;			// draws since the pass started, nothing ended it
		bool passEnded = false;			// this framebuffer had draws, then something ended its pass
		int fresh = 0;					// the clear / invalidation bits since the framebuffer was bound or its pass ended
		const char *endedBy = "";
		int breaks = 0;
		int tracePasses = 0;
		// the traffic (the attachments' formats, RB_GLES3_TraceBytes): what a pass loads at its start, what it stores at its
		// end (all but what was invalidated while it was open), what copies and blits move
		long long viewportArea = 0, passArea = 0, passBytes = 0;
		int passInvalid = 0;				// 1 colour, 2 depth, 4 stencil invalidated while the pass was open
		double loadedBytes = 0.0, storedBytes = 0.0, copiedBytes = 0.0;
		const double MB = 1.0 / ( 1024.0 * 1024.0 );
		auto endPass = [&]( void ) {
			const long long colour = ( passInvalid & 1 ) ? 0 : passBytes & 0xffff;
			const long long depth = ( passInvalid & 2 ) ? 0 : ( passBytes >> 16 ) & 0xffff;
			const long long stencil = ( passInvalid & 4 ) ? 0 : ( passBytes >> 32 ) & 0xffff;
			const double bytes = static_cast<double>( passArea ) * static_cast<double>( colour + depth + stencil );
			storedBytes += bytes;
			fboState( drawFbo ).stored += bytes;
			common->Printf( "  fb %lld: the pass ends, stores%s%s%s%s %.1f MB\n", drawFbo, colour ? " colour" : "", depth ? " depth" : "",
				stencil ? " stencil" : "", colour + depth + stencil == 0 ? " nothing" : "", bytes * MB );
			passOpen = false;
		};
		long long anglePasses = 0, angleColorLoads = 0, angleDepthLoads = 0, angleStencilLoads = 0;
		int listed = 0, unlisted = 0;
		const int listMax = r_gles3PassTraceLines.GetInteger();
		auto listLine = [&]( void ) -> bool {
			if ( listed < listMax ) {
				listed++;
				return true;
			}
			unlisted++;
			return false;
		};
		for ( const gles3TraceEvent_t &e : events ) {
			if ( strcmp( e.name, "ANGLE" ) == 0 ) {
				// what ANGLE did in the calls since the last line: a render pass begun, passes ended that loaded
				const long long colour = e.b & 0xffff, depth = ( e.b >> 16 ) & 0xffff, stencil = ( e.b >> 32 ) & 0xffff;
				anglePasses += e.a;
				angleColorLoads += colour;
				angleDepthLoads += depth;
				angleStencilLoads += stencil;
				if ( colour + depth + stencil > 0 || listLine() ) common->Printf( "  fb %lld:     ANGLE:%s%s%s%s\n", drawFbo,
					e.a > 0 ? va( " %lld render pass%s begun", e.a, e.a > 1 ? "es" : "" ) : "",
					colour > 0 ? va( " / a pass that loaded colour ended (%lld)", colour ) : "",
					depth > 0 ? va( " / a pass that loaded depth ended (%lld)", depth ) : "",
					stencil > 0 ? va( " / a pass that loaded stencil ended (%lld)", stencil ) : "" );
				continue;
			}
			const bool draws = strcmp( e.name, "draws" ) == 0;
			if ( strcmp( e.name, "glBindFramebuffer" ) == 0 && ( e.a == GL_FRAMEBUFFER || e.a == GL_DRAW_FRAMEBUFFER ) ) {
				if ( e.b != drawFbo ) {
					if ( passOpen ) {
						endPass();
					}
					// a framebuffer drawn into earlier this frame resumes its pass unless cleared or invalidated first
					drawFbo = e.b;
					passOpen = false;
					passEnded = fboState( drawFbo ).passes > 0;
					endedBy = "another framebuffer's pass";
					fresh = 0;
				}
				if ( listLine() ) {
					common->Printf( "  fb %lld: bind\n", drawFbo );
				}
				continue;
			}
			if ( strcmp( e.name, "glViewport" ) == 0 ) {
				fboState_t &f = fboState( drawFbo );
				f.width = ( int )e.a;
				f.height = ( int )e.b;
				viewportArea = e.a * e.b;
				continue;	// (not printed: one a draw group)
			}
			if ( strcmp( e.name, "glClear" ) == 0 ) {
				fresh |= ( int )e.a;
			} else if ( idStr::Cmpn( e.name, "glClearBuffer", 13 ) == 0 ) {
				fresh |= e.a == GL_COLOR ? GL_COLOR_BUFFER_BIT : e.a == GL_DEPTH ? GL_DEPTH_BUFFER_BIT
					: e.a == GL_STENCIL ? GL_STENCIL_BUFFER_BIT : GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT;
			} else if ( strcmp( e.name, "glInvalidateFramebuffer" ) == 0 || strcmp( e.name, "glDiscardFramebufferEXT" ) == 0 ) {
				// the attachments it names (1 colour, 2 depth, 4 stencil): at a pass' end it drops what the pass leaves,
				// before its first draw the pass loads none of them
				const int named = static_cast<int>( e.b );
				if ( !passOpen ) {
					fresh |= ( ( named & 1 ) ? GL_COLOR_BUFFER_BIT : 0 ) | ( ( named & 2 ) ? GL_DEPTH_BUFFER_BIT : 0 )
						| ( ( named & 4 ) ? GL_STENCIL_BUFFER_BIT : 0 );
				} else {
					passInvalid |= named;
				}
			}
			if ( draws ) {
				fboState_t &f = fboState( drawFbo );
				if ( !passOpen ) {
					f.passes++;
					tracePasses++;
					// (the attachments GL gave at the first draw: what the framebuffer has is what it can load)
					const bool known = ( e.b & GLES3_TRACE_ATTACHMENTS_KNOWN ) != 0;
					const bool colourLoads = ( fresh & GL_COLOR_BUFFER_BIT ) == 0 && ( !known || ( e.b & GLES3_TRACE_HAS_COLOR ) != 0 );
					const bool depthLoads = ( fresh & GL_DEPTH_BUFFER_BIT ) == 0 && ( !known || ( e.b & GLES3_TRACE_HAS_DEPTH ) != 0 );
					const bool stencilLoads = ( fresh & GL_STENCIL_BUFFER_BIT ) == 0 && known && ( e.b & GLES3_TRACE_HAS_STENCIL ) != 0;
					const bool loads = colourLoads || depthLoads;
					passArea = viewportArea;
					passBytes = e.c;
					passInvalid = 0;
					const double loadBytes = static_cast<double>( passArea ) * static_cast<double>( ( colourLoads ? e.c & 0xffff : 0 )
						+ ( depthLoads ? ( e.c >> 16 ) & 0xffff : 0 ) + ( stencilLoads ? ( e.c >> 32 ) & 0xffff : 0 ) );
					if ( loads && drawFbo >= 0 ) {
						loadedBytes += loadBytes;
						f.loaded += loadBytes;
					}
					if ( loads && passEnded ) {
						f.resumed++;
						breaks++;
						common->Printf( "  fb %lld (%dx%d): BREAK - resumes its pass after %s, %s loaded (%.1f MB)\n", drawFbo,
							f.width, f.height, endedBy, colourLoads ? ( depthLoads ? "colour and depth" : "colour" ) : "depth", loadBytes * MB );
					} else if ( loads ) {
						f.startsLoaded++;
					}
					passOpen = true;
				}
				passArea = Max( passArea, viewportArea );
				if ( listLine() ) {
					common->Printf( "  fb %lld: %lld draws\n", drawFbo, e.a );
				}
				continue;
			}
			const bool ender = RB_GLES3_TraceEndsPass( e.name );
			const bool upload = RB_GLES3_TraceUpload( e.name );
			// a copy or a blit: its area (b, glReadPixels: a x b) of the source's bytes a pixel (c)
			double copyBytes = 0.0;
			if ( RB_GLES3_TraceCopies( e.name ) || idStr::Cmpn( e.name, "glCopyImageSubData", 18 ) == 0 ) {
				copyBytes = static_cast<double>( strcmp( e.name, "glReadPixels" ) == 0 ? e.a * e.b : e.b ) * static_cast<double>( e.c );
				copiedBytes += copyBytes;
			}
			if ( copyBytes > 0.0 || ( ender && passOpen ) || listLine() ) common->Printf( "  fb %lld: %s 0x%llx %lld%s%s\n", drawFbo, e.name, e.a, e.b,
				copyBytes > 0.0 ? va( " (%.1f MB)", copyBytes * MB ) : "",
				ender && passOpen ? "   <- ends the pass" : upload && passOpen ? "   <- inside the pass (ANGLE ends it if the pass reads it)" : "" );
			if ( ender && passOpen ) {
				endPass();
				passEnded = true;
				endedBy = e.name;
				fresh = 0;
			}
		}
		if ( passOpen ) {
			endPass();	// (the window's at the swap)
		}
		if ( unlisted > 0 ) {
			common->Printf( "  (%d call lines not listed: r_gles3PassTraceLines %d)\n", unlisted, listMax );
		}
		for ( const fboState_t &f : fbos ) {
			if ( f.passes > 0 ) {
				common->Printf( "  summary fb %lld (%dx%d): %d passes, %d resumed (breaks), %d starting with a load, %.1f MB loaded, "
					"%.1f MB stored\n", f.fbo, f.width, f.height, f.passes, f.resumed, f.startsLoaded, f.loaded * MB, f.stored * MB );
			}
		}
		common->Printf( "---- frame %d: %d breaks; %d passes traced; %.1f MB loaded, %.1f MB stored, %.1f MB copied", gles3TraceFrame,
			breaks, tracePasses, loadedBytes * MB, storedBytes * MB, copiedBytes * MB );
		if ( gles3TraceAngle ) {
			common->Printf( ", ANGLE began %lld (loads: %lld colour, %lld depth, %lld stencil)", anglePasses, angleColorLoads,
				angleDepthLoads, angleStencilLoads );
		}
		common->Printf( " ----\n" );
		gles3TraceTotals_t &t = gles3TraceTotals;
		t.minPasses = t.frames == 0 ? tracePasses : Min( t.minPasses, tracePasses );
		t.maxPasses = Max( t.maxPasses, tracePasses );
		t.maxBreaks = Max( t.maxBreaks, breaks );
		t.loaded += loadedBytes;
		t.stored += storedBytes;
		t.copied += copiedBytes;
		t.anglePasses += anglePasses;
		t.angleLoads += angleColorLoads + angleDepthLoads + angleStencilLoads;
		t.frames++;
		gles3TraceFrame++;
		if ( --gles3TraceFramesLeft == 0 ) {
			// the traced frames in one line: what a sweep of many views and modes compares
			common->Printf( "==== r_gles3PassTrace, %d frames: %d..%d passes a frame, breaks %d at most, %.1f MB loaded, %.1f MB stored, "
				"%.1f MB copied a frame", t.frames, t.minPasses, t.maxPasses, t.maxBreaks, t.loaded * MB / t.frames,
				t.stored * MB / t.frames, t.copied * MB / t.frames );
			if ( gles3TraceAngle ) {
				common->Printf( ", ANGLE %.1f passes and %.1f loads a frame", static_cast<double>( t.anglePasses ) / t.frames,
					static_cast<double>( t.angleLoads ) / t.frames );
			}
			common->Printf( " ====\n" );
			OPR06_GLTrace_Enable( 0 );
			gles3TraceAngle = false;
		}
		return;
	}
	if ( r_gles3PassTrace.GetInteger() > 0 ) {
		// from the next frame on (this one is half over)
		gles3TraceFramesLeft = r_gles3PassTrace.GetInteger();
		r_gles3PassTrace.SetInteger( 0 );
		memset( &gles3TraceTotals, 0, sizeof( gles3TraceTotals ) );
		{
			std::lock_guard<std::mutex> lock( gles3TraceMutex );
			gles3TraceEvents.clear();
			gles3TracePendingDraws = 0;
		}
		gles3TraceEvents.reserve( 4096 );
		gles3TraceAngle = RB_GLES3_TraceAngleSetup();
		OPR06_GLTrace_Enable( 1 );
		common->Printf( "GLES3 pass trace: the next %d frames%s\n", gles3TraceFramesLeft,
			gles3TraceAngle ? ", ANGLE's counters read before every call" : "" );
	}
}

// r_gles3PassTrace's frame ends after the swap (RB_SwapBuffers' last call): what is drawn at the end of the window's pass
// (r_brightness, the window's alpha), the discard of its depth and stencil and the frame's fence are the frame's own. With
// the frame cut before them a multiply of r_brightness read as one more pass of the window that started with a load, and
// the window's pass as one that stored its depth and stencil.
void RB_GLES3_EndFrameTrace( void ) {
	RB_GLES3_PassTrace();
}

void RB_GLES3_EndFrameStats( void ) {
	RB_GLES3_AngleCounters();
	if ( r_gles3ShowStats.GetBool() ) {
		const gles3FrameStats_t &s = gles3FrameStats;
		const glStateCacheStats_t &cache = R_GLStateCache().Stats();
		int draws = 0;
		for ( int i = 0; i < GLES3_DRAW_CATEGORIES; i++ ) {
			draws += s.draws[i];
		}
		const unsigned long long now = R_RendererMetrics_CpuClock();
		common->Printf( "GLES3 frame: %d draws in %d views: scene %d (%d tris), lighting %d (%d tris), shadows %d (%d tris), "
			"post and 2D %d | %d instanced draws of %d instances, %d merged world draws of %d surfaces | binds: %d framebuffers, "
			"%d programs, %d untracked textures | back end %d us, its lights %d us\n",
			draws, s.views, s.draws[GLES3_DRAW_SCENE], s.indexes[GLES3_DRAW_SCENE] / 3, s.draws[GLES3_DRAW_LIGHTING],
			s.indexes[GLES3_DRAW_LIGHTING] / 3, s.draws[GLES3_DRAW_SHADOW], s.indexes[GLES3_DRAW_SHADOW] / 3, s.draws[GLES3_DRAW_POST],
			s.instancedDraws, s.instances, s.mergedDraws, s.mergedSurfaces, cache.framebufferMisses, s.programBinds,
			cache.textureMisses, gles3FrameStatsStart != 0 ? static_cast<int>( now - gles3FrameStatsStart ) : 0, s.interactionMicroSec );
		common->Printf( "  lights %d (%d with stencil shadows, %d depth bounded) | light instances: %d lights, %d light / surface pairs in %d"
			" draws (%d with triangle masks) and %d multi light draws (%d light stage / surface pairs) | multi draws indirect: %d ranges and"
			" commands; %d draws of different geometry: %d geometries, %d instances; %d blocks copied into the pool\n",
			s.lights, s.stencilLights, s.lightDepthBounds, s.lightInstanceLights, s.lightInstancePairs, s.lightInstanceDraws,
			s.lightInstanceMasked, s.batchModelDraws, s.batchPairs, s.multiDrawCommands, s.mixedDraws, s.mixedCommands, s.mixedInstances,
			s.poolCopies );
		common->Printf( "  blended: %d surfaces (%d groupable), %d of them drawn in %d multi draws\n",
			s.blendedSurfaces, s.blendedCandidates, s.blendedGrouped, s.blendedGroups );
		common->Printf( "  shadow maps: %d lights, %d maps, %d caster draws (%d merged world, %d instanced, %d single), %d point "
			"faces culled | cache: %d read directly, %d copied under dynamic casters, %d drawn again | not cached: %d no cache, "
			"%d moving, %d parallel or cascaded, %d no static caster, %d no contents, %d cache full, %d shared\n",
			s.shadowLights, s.shadowMaps, s.shadowCasterDraws, s.casterMergedDraws, s.casterInstancedDraws, s.casterSingleDraws,
			s.shadowFaceCulls, s.shadowCacheDirect, s.shadowCacheCopies,
			s.shadowCacheRebuilds, s.shadowCacheSkips[0], s.shadowCacheSkips[1], s.shadowCacheSkips[2], s.shadowCacheSkips[3],
			s.shadowCacheSkips[4], s.shadowCacheSkips[5], s.shadowCacheSkips[6] );
		common->Printf( "  stencil volumes: %d (%d in the world's space) in %d draws, %d of them in batches, %d vertex buffers, %d copied "
			"into the batches' before the pass\n",
			s.shadowVolumes, s.shadowVolumesWorld, s.shadowVolumeDraws, s.shadowVolumesBatched, s.shadowVolumeBuffers,
			s.shadowVolumeCopies );
	}
	gles3LastFrameStats = gles3FrameStats;
	memset( &gles3FrameStats, 0, sizeof( gles3FrameStats ) );
	gles3FrameStats.category = GLES3_DRAW_POST;	// between the views: copies, the present
	gles3FrameStatsStart = 0;
}

void R_ARB2_Init( void ) {
	if ( !r_gles3ShadowMapsDefaulted.GetBool() ) {
		r_useShadowMap.SetBool( true );
		r_gles3ShadowMapsDefaulted.SetBool( true );
	}
	if ( !r_gles3MsaaOffReset.GetBool() ) {
		r_multiSamples.SetInteger( 0 );
		r_gles3MsaaOffReset.SetBool( true );
	}
	if ( !r_gles3WorldMergeOnDefaulted.GetBool() ) {
		r_gles3WorldMerge.SetBool( true );
		r_gles3WorldMergeOnDefaulted.SetBool( true );
	}
	if ( !r_gles3LightBatchingOffReset.GetBool() ) {
		r_gles3LightBatching.SetBool( false );
		r_gles3LightBatchingOffReset.SetBool( true );
	}
	glConfig.allowARB2Path = false;
	R_GLES3_Programs_Init();
	R_GLES3_Geometry_Init();
	R_GLES3_Targets_Init();
	common->Printf( "GLES3: PREY's OpenGL ES 3.2 tile renderer, GLSL ES 3.20 programs\n" );
}

static void R_GLES3_Cinematics_PurgeGL( void );
static void R_GLES3_Cinematics_Forget( void );

// the context is still there: its objects are deleted
void RB_ShutdownScenePostProcess( void ) {
	if ( glConfig.isInitialized ) {
		R_GLES3_Cinematics_PurgeGL();
		R_GLES3_WorldMerge_PurgeGL();
		R_GLES3_GeometryPool_PurgeGL();
		R_GLES3_LightImages_PurgeGL();
		R_GLES3_ShadowBatches_PurgeGL();
		R_GLES3_Shadows_PurgeGL();
		R_GLES3_Targets_PurgeGL();
		R_GLES3_Programs_PurgeGL();
	}
}

// GLimp_Shutdown: the context goes, its objects with it; the shader cache's writer stopped
void R_GLES3_ContextShutdown( void ) {
	R_GLES3_Cinematics_Forget();
	R_GLES3_LightBatch_Shutdown();
	R_GLES3_WorldMerge_Shutdown();
	R_GLES3_GeometryPool_Shutdown();
	R_GLES3_LightImages_Shutdown();
	R_GLES3_Shadows_Shutdown();
	R_GLES3_Targets_Shutdown();
	R_GLES3_Programs_Shutdown();
	R_GLES3_Geometry_Shutdown();
}

/*
===============================================================================

	CPU helpers of tr_render.cpp

===============================================================================
*/

void RB_GetShaderTextureMatrix( const float *shaderRegisters, const textureStage_t *texture, float matrix[16] ) {
	matrix[0] = shaderRegisters[ texture->matrix[0][0] ];
	matrix[4] = shaderRegisters[ texture->matrix[0][1] ];
	matrix[8] = 0;
	matrix[12] = shaderRegisters[ texture->matrix[0][2] ];
	// scrolls kept from making huge texture values; center rotations and scales may still need more than 1
	if ( matrix[12] < -40 || matrix[12] > 40 ) {
		matrix[12] -= (int)matrix[12];
	}
	matrix[1] = shaderRegisters[ texture->matrix[1][0] ];
	matrix[5] = shaderRegisters[ texture->matrix[1][1] ];
	matrix[9] = 0;
	matrix[13] = shaderRegisters[ texture->matrix[1][2] ];
	if ( matrix[13] < -40 || matrix[13] > 40 ) {
		matrix[13] -= (int)matrix[13];
	}
	matrix[2] = 0;
	matrix[6] = 0;
	matrix[10] = 1;
	matrix[14] = 0;
	matrix[3] = 0;
	matrix[7] = 0;
	matrix[11] = 0;
	matrix[15] = 1;
}

/*
====================
RB_DetermineLightScale

How much the lighting must be scaled down to fit and multiplied back after
(backEnd.lightScale, backEnd.overBright).
====================
*/
void RB_DetermineLightScale( void ) {
	float max = 1.0f;
	for ( viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		if ( !vLight->localInteractions && !vLight->globalInteractions && !vLight->translucentInteractions ) {
			continue;
		}
		const idMaterial *shader = vLight->lightShader;
		const int numStages = shader->GetNumStages();
		for ( int i = 0; i < numStages; i++ ) {
			const shaderStage_t *stage = shader->GetStage( i );
			for ( int j = 0; j < 3; j++ ) {
				const float v = r_lightScale.GetFloat() * vLight->shaderRegisters[ stage->color.registers[j] ];
				if ( v > max ) {
					max = v;
				}
			}
		}
	}
	backEnd.pc.maxLightValue = max;
	if ( max <= tr.backEndRendererMaxLight ) {
		backEnd.lightScale = r_lightScale.GetFloat();
		backEnd.overBright = 1.0f;
	} else {
		backEnd.lightScale = r_lightScale.GetFloat() * tr.backEndRendererMaxLight / max;
		backEnd.overBright = max / tr.backEndRendererMaxLight;
	}
}

/*
======================
RB_BindVariableStageImage

A cinematic's frame decoded and uploaded once per frame serial (tr_render.cpp's)
======================
*/
static const idCinematic *	rb_lastCinematic = NULL;
static int					rb_lastCinematicSerial = 0;
static uint64_t				rb_lastCinematicStorageGeneration = 0;

/*
====================
The cinematics' textures

Each cinematic frame a view shows has a texture of its own: a slot per cinematic, two textures in it, the frame
uploaded into the one the GPU did not read last frame. Through the one _cinematic image, two cinematics in a view (or
one at two time offsets) uploaded into the image the pass had already drawn from: ANGLE ended the view's pass for the
copy (the write of an image the pass reads) and a native driver copied the whole image aside.
====================
*/
static const int			GLES3_CINEMATIC_SLOTS = 8;
struct gles3CinematicSlot_t {
	const idCinematic *	cinematic;
	int					frameSerial;	// the frame textures[current] holds
	int					usedFrame;		// backEnd.frameCount when it was last bound
	int					current;
	GLuint				textures[2];
	int					width[2];
	int					height[2];
};
static gles3CinematicSlot_t	gles3CinematicSlots[ GLES3_CINEMATIC_SLOTS ];
static int					gles3CinematicGeneration = -1;

// the context is gone: the names with it
static void R_GLES3_Cinematics_Forget( void ) {
	memset( gles3CinematicSlots, 0, sizeof( gles3CinematicSlots ) );
	gles3CinematicGeneration = -1;
}

static void R_GLES3_CinematicCheckContext( void ) {
	if ( gles3CinematicGeneration != tr.glContextGeneration ) {
		memset( gles3CinematicSlots, 0, sizeof( gles3CinematicSlots ) );
		gles3CinematicGeneration = tr.glContextGeneration;
	}
}

// the context is still there: its textures are deleted
static void R_GLES3_Cinematics_PurgeGL( void ) {
	if ( gles3CinematicGeneration == tr.glContextGeneration ) {
		for ( int i = 0; i < GLES3_CINEMATIC_SLOTS; i++ ) {
			for ( int t = 0; t < 2; t++ ) {
				if ( gles3CinematicSlots[i].textures[t] != 0 ) {
					R_GLStateCache().NotifyTextureDeleted( gles3CinematicSlots[i].textures[t] );
					glDeleteTextures( 1, &gles3CinematicSlots[i].textures[t] );
				}
			}
		}
	}
	R_GLES3_Cinematics_Forget();
}

// the cinematic's frame bound on the current unit from a texture of its own; false: no slot free this frame
static bool RB_GLES3_BindCinematicFrame( const idCinematic *cinematic, const cinData_t &cin ) {
	if ( cin.frameSerial == 0 || cin.imageHeight == cin.imageWidth * 6 ) {
		return false;		// no serial to tell frames apart, or a cube map animation: the _cinematic image's way
	}
	R_GLES3_CinematicCheckContext();
	const int frame = backEnd.frameCount;
	gles3CinematicSlot_t *slot = NULL;
	for ( int i = 0; i < GLES3_CINEMATIC_SLOTS; i++ ) {
		gles3CinematicSlot_t &candidate = gles3CinematicSlots[i];
		if ( candidate.cinematic == cinematic && candidate.frameSerial == cin.frameSerial
				&& candidate.textures[ candidate.current ] != 0 ) {
			candidate.usedFrame = frame;
			R_BindTextureForDirectAccess( GL_TEXTURE_2D, candidate.textures[ candidate.current ] );
			return true;
		}
	}
	// a new frame: the cinematic's own slot when nothing read it this frame, else the slot read longest ago
	for ( int i = 0; i < GLES3_CINEMATIC_SLOTS && slot == NULL; i++ ) {
		if ( gles3CinematicSlots[i].cinematic == cinematic && gles3CinematicSlots[i].usedFrame != frame ) {
			slot = &gles3CinematicSlots[i];
		}
	}
	if ( slot == NULL ) {
		for ( int i = 0; i < GLES3_CINEMATIC_SLOTS; i++ ) {
			gles3CinematicSlot_t &candidate = gles3CinematicSlots[i];
			if ( candidate.usedFrame != frame && ( slot == NULL || candidate.usedFrame < slot->usedFrame ) ) {
				slot = &candidate;
			}
		}
	}
	if ( slot == NULL ) {
		return false;		// every slot read this frame: the _cinematic image's way
	}
	if ( slot->cinematic != cinematic ) {
		slot->cinematic = cinematic;
		slot->frameSerial = 0;
	}
	// the texture the GPU did not read last frame
	const int target = slot->textures[ slot->current ] != 0 ? slot->current ^ 1 : slot->current;
	if ( slot->textures[target] == 0 ) {
		glGenTextures( 1, &slot->textures[target] );
		slot->width[target] = slot->height[target] = 0;
	}
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, slot->textures[target] );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );
	if ( slot->width[target] != cin.imageWidth || slot->height[target] != cin.imageHeight ) {
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0 );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, cin.imageWidth, cin.imageHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, cin.image );
		slot->width[target] = cin.imageWidth;
		slot->height[target] = cin.imageHeight;
	} else {
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, cin.imageWidth, cin.imageHeight, GL_RGBA, GL_UNSIGNED_BYTE, cin.image );
	}
	slot->current = target;
	slot->frameSerial = cin.frameSerial;
	slot->usedFrame = frame;
	return true;
}

void RB_BindVariableStageImage( const textureStage_t *texture, const float *shaderRegisters ) {
	( void )shaderRegisters;
	if ( !texture->cinematic ) {
		if ( texture->image ) {
			texture->image->Bind();
		}
		return;
	}
	if ( r_skipDynamicTextures.GetBool() ) {
		globalImages->defaultImage->Bind();
		return;
	}
	// offset by shaderParm[11]: no attempt to share identical cinematics in view or to skip frames
	const cinData_t cin = texture->cinematic->ImageForTime( (int)( 1000 * ( backEnd.viewDef->floatTime + backEnd.viewDef->renderView.shaderParms[11] ) ) );
	if ( !cin.image ) {
		globalImages->blackImage->Bind();
		return;
	}
	if ( RB_GLES3_BindCinematicFrame( texture->cinematic, cin ) ) {
		return;
	}
	idImage *cinImage = globalImages->cinematicImage;
	const bool sameFrameResident = cin.frameSerial != 0
		&& texture->cinematic == rb_lastCinematic
		&& cin.frameSerial == rb_lastCinematicSerial
		&& cinImage->IsLoaded()
		&& cinImage->GetStorageGeneration() == rb_lastCinematicStorageGeneration
		&& cinImage->GetOpts().textureType == TT_2D
		&& cin.imageHeight != cin.imageWidth * 6;
	if ( !sameFrameResident ) {
		cinImage->UploadScratch( cin.image, cin.imageWidth, cin.imageHeight );
		rb_lastCinematic = texture->cinematic;
		rb_lastCinematicSerial = cin.frameSerial;
		rb_lastCinematicStorageGeneration = cinImage->GetStorageGeneration();
	}
	cinImage->Bind();
}

void GL_SelectTextureNoClient( int unit ) {
	GL_SelectTexture( unit );
}

/*
===============================================================================

	The view

===============================================================================
*/

static bool RB_GLES3_DrawSurfIsPreFog( const drawSurf_t *surf ) {
	return surf->material != NULL && surf->material->GetSort() < SS_MEDIUM;
}

static bool RB_GLES3_DrawSurfIsPostFog( const drawSurf_t *surf ) {
	return surf->material != NULL && surf->material->GetSort() >= SS_MEDIUM && surf->material->GetSort() < SS_POST_PROCESS;
}

static bool RB_GLES3_DrawSurfIsOrdered2D( const drawSurf_t *surf ) {
	return surf->material != NULL && surf->material->GetSort() < SS_POST_PROCESS;
}

static void RB_GLES3_RenderDebugTools( void );
static bool RB_GLES3_DebugGeometryWaits( void );
static void RB_GLES3_ShadowDebugOverlay( void );

// the root 3D view of a loaded map: the one gfxInfo's MSAA report describes
static bool RB_GLES3_IsMainSceneView( const viewDef_t *viewDef ) {
	if ( viewDef == NULL || viewDef->viewEntitys == NULL || ( viewDef->renderFlags & RF_PORTAL_SKY ) != 0 ) {
		return false;
	}
	if ( viewDef->isSubview || viewDef->superView != NULL || viewDef->subviewSurface != NULL || viewDef->renderView.viewID < 0 ) {
		return false;
	}
	if ( viewDef->renderWorld != NULL && viewDef->renderWorld->mapName.Length() == 0 ) {
		return false;
	}
	return !viewDef->isXraySubview;
}

// the command after the view being drawn (RB_DrawView): what RB_GLES3_DiscardViewDepth looks ahead from
const emptyCommand_t *gles3ViewNextCommand = NULL;

/*
====================
RB_GLES3_PrepareViewGroup

tr_backend.cpp's command loop (RB_GLES3_BeforeBackEndCommand), before each command. The views drawn into one surface
(a view and the subviews drawn under it before it: its skybox, its direct portals and mirrors) run their own passes
before the first of them draws: each one's shadow atlas pass, its maps put aside for its draw (gles3_Shadows.cpp),
then the root's SSAO, cel depth, volumetric lighting and glow image. View by view, the root's passes came after its
subviews had drawn into the surface and ended that surface's pass in the middle: the tile GPU wrote it out and read
it back in for the root. A view of another surface among them (a capture's), a command other than a view's, or more
views than the maps can be put aside for leave the views to the view by view order.
====================
*/
static const int				GLES3_MAX_VIEW_GROUP = 8;
static const viewDef_t *		gles3GroupViews[ GLES3_MAX_VIEW_GROUP ];
static int						gles3GroupCount = 0;
static const viewDef_t *		gles3GroupRoot = NULL;
static const emptyCommand_t *	gles3GroupEnd = NULL;		// the command after the root's

static bool RB_GLES3_ViewPassesPrepared( const viewDef_t *view ) {
	for ( int i = 0; i < gles3GroupCount; i++ ) {
		if ( gles3GroupViews[i] == view ) {
			return true;
		}
	}
	return false;
}

static void RB_GLES3_EndViewGroup( void ) {
	if ( gles3GroupCount > 0 ) {
		RB_GLES3_ShadowStashesEnd();
	}
	gles3GroupCount = 0;
	gles3GroupRoot = NULL;
	gles3GroupEnd = NULL;
}

// a command the backend passes over (a layer drawn ahead of the frame: RB_GLES3_NextBackEndCommand): a group that ended at
// it ends there, as RB_GLES3_PrepareViewGroup would have ended it
void RB_GLES3_CommandSkipped( const emptyCommand_t *cmd ) {
	if ( gles3GroupCount > 0 && cmd == gles3GroupEnd ) {
		RB_GLES3_EndViewGroup();
	}
}

// a view RB_DrawView draws (not skipped)
static bool RB_GLES3_ViewDrawn( const viewDef_t *view ) {
	return view != NULL && view->numDrawSurfs > 0 && !( r_skipRender.GetBool() && view->viewEntitys != NULL );
}

void RB_GLES3_PrepareViewGroup( const emptyCommand_t *cmd ) {
	if ( gles3GroupCount > 0 && ( cmd == gles3GroupEnd || cmd->commandId == RC_SET_BUFFER || cmd->commandId == RC_SWAP_BUFFERS ) ) {
		RB_GLES3_EndViewGroup();
	}
	if ( cmd->commandId != RC_DRAW_VIEW || gles3GroupCount > 0 || tr.viewportOffset[0] != 0 || tr.viewportOffset[1] != 0 ) {
		return;
	}
	const viewDef_t *view = reinterpret_cast<const drawSurfsCommand_t *>( cmd )->viewDef;
	if ( view == NULL || view->viewEntitys == NULL || !RB_GLES3_ViewDrawn( view ) ) {
		return;
	}
	// a subview drawn under its root, the first of the group
	const viewDef_t *root = R_GLES3_SurfaceRoot( view );
	if ( root == NULL || root == view || root->viewEntitys == NULL ) {
		return;
	}
	const viewDef_t *views[ GLES3_MAX_VIEW_GROUP ];
	int count = 0;
	const int capacity = Min( GLES3_MAX_VIEW_GROUP, RB_GLES3_ShadowStashCapacity() );
	const emptyCommand_t *rootCmd = cmd;
	for ( int scanned = 0; rootCmd != NULL && scanned < 4096;
			rootCmd = reinterpret_cast<const emptyCommand_t *>( rootCmd->next ), scanned++ ) {
		const renderCommand_t id = rootCmd->commandId;
		if ( id == RC_NOP || id == RC_SET_POSTPROCESS_SOURCE_SIZE || id == RC_SET_POSTPROCESS_SOURCE_COLOR_SPACE
				|| id == RC_SET_POSTPROCESS_SMAA_QUALITY || id == RC_DRAW_SPECIAL_EFFECTS || id == RC_UPLOAD_IMAGE_REGION ) {
			continue;
		}
		if ( id != RC_DRAW_VIEW ) {
			return;		// a copy, a render texture, a clear among them
		}
		const viewDef_t *drawn = reinterpret_cast<const drawSurfsCommand_t *>( rootCmd )->viewDef;
		if ( drawn == NULL ) {
			return;
		}
		if ( drawn->viewEntitys == NULL ) {
			continue;		// a 2D view: no passes of its own
		}
		if ( R_GLES3_SurfaceRoot( drawn ) != root ) {
			return;		// another surface's view
		}
		if ( RB_GLES3_ViewDrawn( drawn ) ) {
			if ( count >= capacity ) {
				return;
			}
			views[ count++ ] = drawn;
		}
		if ( drawn == root ) {
			break;
		}
	}
	if ( rootCmd == NULL || rootCmd->commandId != RC_DRAW_VIEW
			|| reinterpret_cast<const drawSurfsCommand_t *>( rootCmd )->viewDef != root || count < 2 || views[ count - 1 ] != root ) {
		return;
	}
	const emptyCommand_t *end = reinterpret_cast<const emptyCommand_t *>( rootCmd->next );
	if ( end == NULL ) {
		return;
	}

	// the passes, view by view, each view's maps put aside; the root's own passes after its maps
	const viewDef_t *saved = backEnd.viewDef;
	const int category = RB_GLES3_DrawCategory( GLES3_DRAW_SHADOW );
	int prepared = 0;
	for ( int i = 0; i < count; i++ ) {
		backEnd.viewDef = const_cast<viewDef_t *>( views[i] );
		backEnd.currentRenderCopied = false;
		backEnd.currentDepthCopied = false;
		RB_GLES3_InvalidateGeometryState();
		R_GLES3_SetParm( RP_TEXTURE_LOD_BIAS, globalImages->AppliedLodBias(), 0.0f, 0.0f, 0.0f );
		RB_GLES3_DrawCategory( GLES3_DRAW_SHADOW );
		RB_GLES3_PoolView( views[i] );
		RB_GLES3_PoolLightImages( views[i] );
		RB_GLES3_ShadowAtlasPass();
		RB_GLES3_PoolShadowVolumes();
		if ( views[i] == root ) {
			RB_GLES3_PrepareSSAO();
			RB_GLES3_PrepareCelWorldDepth();
			RB_GLES3_PrepareVolumetric();
			RB_DetermineLightScale();
			RB_GLES3_GlowPrepare();
		}
		if ( !RB_GLES3_ShadowStashView() ) {
			break;		// the rest view by view (a root not put aside runs its passes again)
		}
		gles3GroupViews[ prepared++ ] = views[i];
	}
	RB_GLES3_DrawCategory( category );
	backEnd.viewDef = saved;
	gles3GroupCount = prepared;
	gles3GroupRoot = prepared > 0 ? root : NULL;
	gles3GroupEnd = prepared > 0 ? end : NULL;
}

static void RB_GLES3_DrawView( void ) {
	drawSurf_t **drawSurfs = (drawSurf_t **)&backEnd.viewDef->drawSurfs[0];
	const int numDrawSurfs = backEnd.viewDef->numDrawSurfs;
	backEnd.depthFunc = GLS_DEPTHFUNC_EQUAL;

	RB_GLES3_InvalidateGeometryState();
	// image_lodbias and the upscaling bias for the lit programs' material maps (GLES3_GLSL_MATERIAL_TEXTURE)
	R_GLES3_SetParm( RP_TEXTURE_LOD_BIAS, globalImages->AppliedLodBias(), 0.0f, 0.0f, 0.0f );
	const bool view2D = backEnd.viewDef->viewEntitys == NULL;
	gles3FrameStats.views++;
	if ( gles3FrameStatsStart == 0 && r_gles3ShowStats.GetBool() ) {
		gles3FrameStatsStart = R_RendererMetrics_CpuClock();
	}
	// every pass of the view's own first: the shadow maps, the ambient occlusion's world depth and occlusion target, the
	// cel outline's depth, the volumetric lighting, the glow image. Only then does the view's target begin (the scene
	// target's clear, the frame's pending one: gles3_Targets.cpp), so its pass stays on its tiles to the view's end and
	// is never written out cleared and read back in.
	// (run ahead for the views drawn into one surface: RB_GLES3_PrepareViewGroup; their maps put back here)
	const bool prepared = RB_GLES3_ViewPassesPrepared( backEnd.viewDef );
	if ( prepared ) {
		RB_GLES3_ShadowRestoreView( backEnd.viewDef );
	} else {
		RB_GLES3_DrawCategory( GLES3_DRAW_SHADOW );
		RB_GLES3_PoolView( backEnd.viewDef );
		RB_GLES3_PoolLightImages( backEnd.viewDef );
		RB_GLES3_ShadowAtlasPass();
		RB_GLES3_PoolShadowVolumes();
		if ( !view2D ) {
			RB_GLES3_PrepareSSAO();
			RB_GLES3_PrepareCelWorldDepth();
			RB_GLES3_PrepareVolumetric();
		}
	}
	RB_DetermineLightScale();
	if ( !prepared ) {
		RB_GLES3_GlowPrepare();
	}

	// a scaled main view's subview: that view's own target may begin here, the subview drawn into it (gles3_Targets.cpp)
	if ( !RB_GLES3_IsMainSceneView( backEnd.viewDef ) ) {
		RB_GLES3_BeginScaledSubviewScene();
	}
	// a subview drawn into the frame (a mirror): the main view's scene target takes its region (gles3_Targets.cpp)
	if ( backEnd.viewDef->isSubview && backEnd.renderTexture == NULL && RB_GLES3_FrameTargetActive() ) {
		const int x = RB_TileOffsetX() + backEnd.viewDef->viewport.x1;
		const int y = RB_TileOffsetY() + backEnd.viewDef->viewport.y1;
		RB_GLES3_NoteFrameSubview( x + backEnd.viewDef->scissor.x1, y + backEnd.viewDef->scissor.y1,
			x + backEnd.viewDef->scissor.x2, y + backEnd.viewDef->scissor.y2 );
	}

	// the main 3D view into the HDR scene target while an effect reads its range (gles3_Post.cpp)
	const bool sceneTarget = RB_GLES3_IsMainSceneView( backEnd.viewDef ) && RB_GLES3_SceneTargetWanted()
		&& RB_GLES3_BeginSceneTarget();

	if ( RB_GLES3_IsMainSceneView( backEnd.viewDef ) && !tr.takingScreenshot && tr.tiledViewport[0] == 0 ) {
		idRenderTexture *sceneTarget = backEnd.renderTexture;
		const idImage *sceneColor = sceneTarget != NULL && sceneTarget->GetNumColorImages() > 0
			? sceneTarget->GetColorImage( 0 ) : NULL;
		backEnd.mainSceneTargetContext = tr.glContextGeneration;
		backEnd.mainSceneTargetIsWindow = sceneTarget == NULL && !RB_GLES3_FrameTargetActive();
		backEnd.mainSceneTargetSamples = sceneColor != NULL ? Max( 0, sceneColor->GetOpts().numMSAASamples )
			: RB_GLES3_FrameSamples();
	}

	RB_GLES3_DrawCategory( view2D ? GLES3_DRAW_POST : GLES3_DRAW_SCENE );
	RB_GLES3_BeginDrawingView();

	// the depth pre-pass, then the lights
	RB_GLES3_FillDepthBuffer( drawSurfs, numDrawSurfs );
	const unsigned long long lightsStart = r_gles3ShowStats.GetBool() ? R_RendererMetrics_CpuClock() : 0;
	RB_GLES3_DrawInteractions();
	if ( lightsStart != 0 ) {
		gles3FrameStats.interactionMicroSec += static_cast<int>( R_RendererMetrics_CpuClock() - lightsStart );
	}
	glStencilFunc( GL_ALWAYS, 128, 255 );
	RB_GLES3_DrawCategory( GLES3_DRAW_POST );
	RB_GLES3_LightScale();
	RB_GLES3_DrawCategory( view2D ? GLES3_DRAW_POST : GLES3_DRAW_SCENE );

	if ( r_portalsDistanceCull.GetBool() && backEnd.viewDef->viewEntitys && backEnd.viewDef->renderWorld != NULL ) {
		backEnd.viewDef->renderWorld->RenderPortalFades();
	}

	// the material stages, the fog and blend lights between those under SS_MEDIUM and the others
	int processed = 0;
	while ( processed < numDrawSurfs && drawSurfs[processed]->material->GetSort() < SS_POST_PROCESS ) {
		processed++;
	}
	const bool ordered2DView = backEnd.viewDef->viewEntitys == NULL;
	// a capture before the cel outline shells copies (the restart would clear the silhouettes' stencil they test)
	RB_GLES3_FrameStencilKept( true );
	if ( processed > 0 ) {
		RB_GLES3_DrawShaderPasses( drawSurfs, processed, ordered2DView ? RB_GLES3_DrawSurfIsOrdered2D : RB_GLES3_DrawSurfIsPreFog );
	}
	// the player visibility effects and the cel outline shells over every lighting contribution, before the fog
	if ( !ordered2DView ) {
		RB_GLES3_DrawShellEffects( drawSurfs, processed );
	}
	RB_GLES3_FrameStencilKept( false );
	if ( !ordered2DView ) {
		// the volumetric lighting over the opaque scene, before the fog and the translucent surfaces
		RB_GLES3_VolumetricComposite();
	}
	RB_GLES3_FogAllLights();
	if ( !ordered2DView ) {
		RB_GLES3_VolumetricCompositeFog();
	}
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
	if ( processed > 0 && !ordered2DView ) {
		RB_GLES3_DrawShaderPasses( drawSurfs, processed, RB_GLES3_DrawSurfIsPostFog );
	}

	// the scene's own post process (bloom, tone mapping: gles3_Post.cpp), where the GL module draws it
	if ( !ordered2DView ) {
		RB_GLES3_DrawCategory( GLES3_DRAW_POST );
		// nothing of the view but the glow after it: its last effect ends the view's target (gles3_Post.cpp)
		RB_GLES3_ScenePostProcess( processed >= numDrawSurfs && !RB_GLES3_CelWorldOutlineWaits() && backEnd.viewDef->underwaterAmount <= 0.001f
			&& !RB_GLES3_DebugToolsWanted() && !RB_GLES3_DebugGeometryWaits(),
			!RB_GLES3_CelWorldOutlineWaits() && RB_GLES3_PostStagesReadRender( drawSurfs + processed, numDrawSurfs - processed ) );
		// the world's cel edges after the bloom, so the ink stays crisp
		RB_GLES3_CelWorldOutline();
	}

	// the post process stages, on a copy of the frame
	RB_GLES3_DrawCategory( GLES3_DRAW_POST );
	if ( processed < numDrawSurfs ) {
		RB_GLES3_DrawShaderPasses( drawSurfs + processed, numDrawSurfs - processed, NULL );
	}

	// PREY's glow over the finished view, before the HUD, and the underwater view on everything in the world
	RB_GLES3_GlowOverlay();
	if ( !ordered2DView ) {
		RB_GLES3_Underwater();
	}
	RB_GLES3_RenderDebugTools();
	RB_GLES3_ShadowDebugOverlay();
	RB_GLES3_ResolveSceneResolutionScale();
	RB_GLES3_ShowGroups();
	RB_GLES3_EndViewTargets();
	if ( sceneTarget ) {
		RB_GLES3_EndSceneTarget();
	} else {
		RB_GLES3_EndFrameTail();
	}
	// the frame's or the capture's depth and stencil, unless a copy reads them before the next 3D view clears them (a
	// subview of a prepared group is followed by the next view of the same pass, which clears them on the tile)
	if ( !prepared || backEnd.viewDef == gles3GroupRoot ) {
		RB_GLES3_DiscardViewDepth( gles3ViewNextCommand );
	}
	if ( prepared && backEnd.viewDef == gles3GroupRoot ) {
		RB_GLES3_EndViewGroup();
	}
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	GL_Cull( CT_FRONT_SIDED );
}

void RB_DrawView( const void *data ) {
	const drawSurfsCommand_t *cmd = ( const drawSurfsCommand_t * )data;
	backEnd.viewDef = cmd->viewDef;
	// a SS_POST_PROCESS material needs a new copy of the screen
	backEnd.currentRenderCopied = false;
	backEnd.currentDepthCopied = false;
	if ( !backEnd.viewDef->numDrawSurfs ) {
		return;
	}
	// skips everything with models, assumed 3D views, and leaves 2D rendering visible
	if ( r_skipRender.GetBool() && backEnd.viewDef->viewEntitys ) {
		return;
	}
	backEnd.pc.c_surfaces += backEnd.viewDef->numDrawSurfs;
	if ( backEnd.viewDef->viewEntitys != NULL ) {
		RB_GLES3_ShowOverdraw();		// tr_render.cpp's: the surfaces' material swapped before the view draws
	}
	gles3ViewNextCommand = reinterpret_cast<const emptyCommand_t *>( cmd->next );
	RB_GLES3_DrawView();
	gles3ViewNextCommand = NULL;
}

// Raven's (Quake 4) special effects frame: PREY has none
void RB_DrawSpecialEffects( const void *data ) {
	( void )data;
}

// the scene view resolves its own crop (gles3_Targets.cpp), ahead of the HUD
void RB_ApplyResolutionScaleToBackBuffer( void ) {
}

/*
====================
RB_ApplyColorMappingsToBackBuffer

The present of the frame target, r_brightness and r_gamma with it (ES has no
gamma ramps). A frame drawn straight into the window (r_gles3FrameTarget 0)
is mapped in place at the end of its pass (framebuffer fetch: RB_GLES3_BeginFrame
draws a frame straight into the window only where the context has it), or with
r_gles3FrameTarget 0 copied and drawn back through the colour mapping program,
as the GL module does.
====================
*/
void RB_ApplyColorMappingsToBackBuffer( void ) {
	// the frame target's present applies them as it draws the frame into the window
	if ( RB_GLES3_PresentFrame() ) {
		return;
	}
	// a frame drawn straight into the window that drew nothing into it: its clear, or the swap shows what was there
	if ( RB_GLES3_WindowFrameActive() ) {
		RB_GLES3_ClearPendingSurface();
	}
	const float brightness = idMath::ClampFloat( 0.0f, 16.0f, r_brightness.GetFloat() );
	const float gamma = Max( r_gamma.GetFloat(), 0.001f );
	if ( idMath::Fabs( brightness - 1.0f ) <= 0.0001f && idMath::Fabs( gamma - 1.0f ) <= 0.0001f ) {
		return;
	}
	// a frame drawn straight into the window: mapped at the end of the window's pass, each pixel read on the tile
	if ( RB_GLES3_ColorMapWindowInPlace( brightness, gamma ) ) {
		return;
	}
	const int width = glConfig.vidWidth;
	const int height = glConfig.vidHeight;
	idImage *sceneImage = globalImages->currentRenderImage;
	if ( width <= 0 || height <= 0 || sceneImage == NULL ) {
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_COLOR_MAPPING, 0 );
	if ( program == NULL ) {
		return;
	}
	idRenderTexture::BindNull();
	backEnd.renderTexture = NULL;
	glViewport( 0, 0, width, height );
	glScissor( 0, 0, width, height );
	GL_SelectTexture( 0 );
	if ( !sceneImage->CopyFramebuffer( 0, 0, width, height ) ) {
		return;
	}
	const float textureWidth = static_cast<float>( sceneImage->GetOpts().width );
	const float textureHeight = static_cast<float>( sceneImage->GetOpts().height );
	if ( textureWidth <= 0.0f || textureHeight <= 0.0f ) {
		return;
	}
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	sceneImage->Bind();
	R_GLES3_SetParm( RP_TEXMATRIX_S, width / textureWidth, height / textureHeight, 0.0f, 0.0f );
	R_GLES3_SetParm( RP_COLOR, brightness, 1.0f / gamma, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	GL_Cull( CT_FRONT_SIDED );
}

/*
====================
RB_ApplyCRTToBackBuffer

r_crt: the frame target's present draws it (RB_GLES3_CRTProgram). A frame drawn straight into the window is copied
and drawn back through the CRT, as the GL module does; the colour mapping follows.
====================
*/
void RB_ApplyCRTToBackBuffer( void ) {
	if ( RB_GLES3_FrameTargetActive() ) {
		return;
	}
	const int width = glConfig.vidWidth;
	const int height = glConfig.vidHeight;
	idImage *sceneImage = globalImages->currentRenderImage;
	if ( width <= 0 || height <= 0 || sceneImage == NULL || RB_GLES3_CRTProgram( false, false, 1.0f, 1.0f ) == NULL ) {
		return;	// no CRT: no copy
	}
	idRenderTexture::BindNull();
	backEnd.renderTexture = NULL;
	glViewport( 0, 0, width, height );
	glScissor( 0, 0, width, height );
	GL_SelectTexture( 0 );
	if ( !sceneImage->CopyFramebuffer( 0, 0, width, height ) ) {
		return;
	}
	const float textureWidth = static_cast<float>( sceneImage->GetOpts().width );
	const float textureHeight = static_cast<float>( sceneImage->GetOpts().height );
	if ( textureWidth <= 0.0f || textureHeight <= 0.0f ) {
		return;
	}
	gles3Program_t *program = RB_GLES3_CRTProgram( false, false, width / textureWidth, height / textureHeight );
	if ( program == NULL ) {
		return;
	}
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	sceneImage->Bind();
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	GL_Cull( CT_FRONT_SIDED );
}

/*
===============================================================================

	Debug lines, polygons and text (tr_rendertools.cpp's), drawn at the end
	of each 3D view

===============================================================================
*/

static const int MAX_DEBUG_LINES = 16384;
static const int MAX_DEBUG_TEXT = 512;
static const int MAX_DEBUG_POLYGONS = 8192;

struct gles3DebugLine_t {
	idVec4	rgb;
	idVec3	start;
	idVec3	end;
	bool	depthTest;
	int		lifeTime;
};

struct gles3DebugText_t {
	idStr	text;
	idVec3	origin;
	float	scale;
	idVec4	color;
	idMat3	viewAxis;
	int		align;
	int		lifeTime;
	bool	depthTest;
};

struct gles3DebugPolygon_t {
	idVec4		rgb;
	idWinding	winding;
	bool		depthTest;
	int			lifeTime;
};

static gles3DebugLine_t *	rb_debugLines = NULL;
static int					rb_numDebugLines = 0;
static int					rb_debugLineTime = 0;
static gles3DebugText_t *	rb_debugText = NULL;
static int					rb_numDebugText = 0;
static int					rb_debugTextTime = 0;
static gles3DebugPolygon_t *rb_debugPolygons = NULL;
static int					rb_numDebugPolygons = 0;
static int					rb_debugPolygonTime = 0;

static void RB_GLES3_AllocDebugTools( void ) {
	if ( rb_debugLines == NULL ) {
		rb_debugLines = new gles3DebugLine_t[ MAX_DEBUG_LINES ];
		rb_debugText = new gles3DebugText_t[ MAX_DEBUG_TEXT ];
		rb_debugPolygons = new gles3DebugPolygon_t[ MAX_DEBUG_POLYGONS ];
	}
}

void RB_ClearDebugText( int time ) {
	if ( rb_numDebugText == 0 && time != 0 ) {
		rb_debugTextTime = time;
		return;
	}
	if ( rb_numDebugText != 0 ) {
		R_RenderThread_Sync( "debug text" );
	}
	rb_debugTextTime = time;
	if ( !time ) {
		for ( int i = 0; i < rb_numDebugText; i++ ) {
			rb_debugText[i].text.Clear();
		}
		rb_numDebugText = 0;
		return;
	}
	int num = 0;
	for ( int i = 0; i < rb_numDebugText; i++ ) {
		if ( rb_debugText[i].lifeTime > time ) {
			if ( num != i ) {
				rb_debugText[num] = rb_debugText[i];
			}
			num++;
		}
	}
	rb_numDebugText = num;
}

void RB_AddDebugText( const char *text, const idVec3 &origin, float scale, const idVec4 &color, const idMat3 &viewAxis,
		const int align, const int lifetime, const bool depthTest ) {
	R_RenderThread_Sync( "debug text" );
	RB_GLES3_AllocDebugTools();
	if ( rb_numDebugText < MAX_DEBUG_TEXT ) {
		gles3DebugText_t &debugText = rb_debugText[ rb_numDebugText++ ];
		debugText.text = text;
		debugText.origin = origin;
		debugText.scale = scale;
		debugText.color = color;
		debugText.viewAxis = viewAxis;
		debugText.align = align;
		debugText.lifeTime = rb_debugTextTime + lifetime;
		debugText.depthTest = depthTest;
	}
}

float RB_DrawTextLength( const char *text, float scale, int len ) {
	float textLen = 0.0f;
	if ( text && *text ) {
		if ( !len ) {
			len = idLib::SizeToInt( strlen( text ), "RB_DrawTextLength" );
		}
		for ( int i = 0; i < len; i++ ) {
			const int charIndex = text[i] - 32;
			if ( charIndex < 0 || charIndex >= NUM_SIMPLEX_CHARS ) {
				continue;
			}
			textLen += simplex[charIndex][1] * scale;
		}
	}
	return textLen;
}

void RB_ClearDebugLines( int time ) {
	if ( rb_numDebugLines == 0 ) {
		rb_debugLineTime = time;
		return;
	}
	R_RenderThread_Sync( "debug lines" );
	rb_debugLineTime = time;
	if ( !time ) {
		rb_numDebugLines = 0;
		return;
	}
	int num = 0;
	for ( int i = 0; i < rb_numDebugLines; i++ ) {
		if ( rb_debugLines[i].lifeTime > time ) {
			if ( num != i ) {
				rb_debugLines[num] = rb_debugLines[i];
			}
			num++;
		}
	}
	rb_numDebugLines = num;
}

void RB_AddDebugLine( const idVec4 &color, const idVec3 &start, const idVec3 &end, const int lifeTime, const bool depthTest ) {
	R_RenderThread_Sync( "debug lines" );
	RB_GLES3_AllocDebugTools();
	if ( rb_numDebugLines < MAX_DEBUG_LINES ) {
		gles3DebugLine_t &line = rb_debugLines[ rb_numDebugLines++ ];
		line.rgb = color;
		line.start = start;
		line.end = end;
		line.depthTest = depthTest;
		line.lifeTime = rb_debugLineTime + lifeTime;
	}
}

void RB_ClearDebugPolygons( int time ) {
	if ( rb_numDebugPolygons == 0 ) {
		rb_debugPolygonTime = time;
		return;
	}
	R_RenderThread_Sync( "debug polygons" );
	rb_debugPolygonTime = time;
	if ( !time ) {
		rb_numDebugPolygons = 0;
		return;
	}
	int num = 0;
	for ( int i = 0; i < rb_numDebugPolygons; i++ ) {
		if ( rb_debugPolygons[i].lifeTime > time ) {
			if ( num != i ) {
				rb_debugPolygons[num] = rb_debugPolygons[i];
			}
			num++;
		}
	}
	rb_numDebugPolygons = num;
}

void RB_AddDebugPolygon( const idVec4 &color, const idWinding &winding, const int lifeTime, const bool depthTest ) {
	R_RenderThread_Sync( "debug polygons" );
	RB_GLES3_AllocDebugTools();
	if ( rb_numDebugPolygons < MAX_DEBUG_POLYGONS ) {
		gles3DebugPolygon_t &poly = rb_debugPolygons[ rb_numDebugPolygons++ ];
		poly.rgb = color;
		poly.winding = winding;
		poly.depthTest = depthTest;
		poly.lifeTime = rb_debugPolygonTime + lifeTime;
	}
}

void RB_ShutdownDebugTools( void ) {
	for ( int i = 0; rb_debugPolygons != NULL && i < MAX_DEBUG_POLYGONS; i++ ) {
		rb_debugPolygons[i].winding.Clear();
	}
	rb_numDebugLines = rb_numDebugText = rb_numDebugPolygons = 0;
}

static void RB_GLES3_DebugVert( idList<gles3StreamVert_t> &verts, const idVec3 &p, const idVec4 &color ) {
	gles3StreamVert_t v;
	v.xyz[0] = p.x;
	v.xyz[1] = p.y;
	v.xyz[2] = p.z;
	for ( int i = 0; i < 4; i++ ) {
		v.color[i] = static_cast<byte>( idMath::ClampInt( 0, 255, idMath::FtoiFast( color[i] * 255.0f ) ) );
	}
	v.st[0] = v.st[1] = 0.0f;
	verts.Append( v );
}

// tr_rendertools.cpp's RB_DrawText: the simplex font's strokes, oriented on the view axis
static void RB_GLES3_DebugText( idList<gles3StreamVert_t> &verts, const gles3DebugText_t &t ) {
	const char *text = t.text.c_str();
	if ( text == NULL || !*text ) {
		return;
	}
	const idVec4 color( t.color.x, t.color.y, t.color.z, 1.0f );
	int line = text[0] == '\n' ? 1 : 0;
	const int len = t.text.Length();
	idVec3 org;
	for ( int i = 0; i < len; i++ ) {
		if ( i == 0 || text[i] == '\n' ) {
			org = t.origin - t.viewAxis[2] * ( line * 36.0f * t.scale );
			if ( t.align != 0 ) {
				float textLen = 0.0f;
				for ( int j = 1; i + j <= len; j++ ) {
					if ( i + j == len || text[i + j] == '\n' ) {
						textLen = RB_DrawTextLength( text + i, t.scale, j );
						break;
					}
				}
				org += t.viewAxis[1] * ( t.align == 2 ? textLen : textLen * 0.5f );
			}
			line++;
		}
		const int charIndex = text[i] - 32;
		if ( charIndex < 0 || charIndex >= NUM_SIMPLEX_CHARS ) {
			continue;
		}
		const int num = simplex[charIndex][0] * 2;
		const float spacing = simplex[charIndex][1];
		int index = 2;
		while ( index - 2 < num ) {
			if ( simplex[charIndex][index] < 0 ) {
				index++;
				continue;
			}
			const idVec3 p1 = org + t.scale * simplex[charIndex][index] * -t.viewAxis[1] + t.scale * simplex[charIndex][index + 1] * t.viewAxis[2];
			index += 2;
			if ( simplex[charIndex][index] < 0 ) {
				index++;
				continue;
			}
			const idVec3 p2 = org + t.scale * simplex[charIndex][index] * -t.viewAxis[1] + t.scale * simplex[charIndex][index + 1] * t.viewAxis[2];
			RB_GLES3_DebugVert( verts, p1, color );
			RB_GLES3_DebugVert( verts, p2, color );
		}
		org -= t.viewAxis[1] * ( spacing * t.scale );
	}
}

/*
====================
RB_GLES3_ShadowDebugOverlay

r_shadowMapDebugOverlay (draw_arb2.cpp's RB_ShadowMapDebugOverlayDraw): the top left of the view, the chosen light's map
tiles (raw depth as grey) over a dark panel, each tile's index and the stats lines in the simplex strokes
====================
*/
void RB_GLES3_AppendDebugVert( idList<gles3StreamVert_t> &verts, const idVec3 &p, const idVec4 &color ) {
	RB_GLES3_DebugVert( verts, p, color );
}

void RB_GLES3_AppendDebugText( idList<gles3StreamVert_t> &verts, const char *text, const idVec3 &origin, float scale,
		const idVec4 &color, const idMat3 &viewAxis, int align ) {
	gles3DebugText_t t;
	t.text = text;
	t.origin = origin;
	t.scale = scale;
	t.color = color;
	t.viewAxis = viewAxis;
	t.align = align;
	t.lifeTime = 0;
	t.depthTest = false;
	RB_GLES3_DebugText( verts, t );
}

static void RB_GLES3_ScreenText( idList<gles3StreamVert_t> &verts, float x, float y, float scale, const idVec4 &color,
		const char *text ) {
	for ( ; text != NULL && *text; text++ ) {
		const int charIndex = *text - 32;
		if ( charIndex < 0 || charIndex >= NUM_SIMPLEX_CHARS ) {
			continue;
		}
		const int num = simplex[charIndex][0] * 2;
		int index = 2;
		while ( index - 2 < num ) {
			if ( simplex[charIndex][index] < 0 ) {
				index++;
				continue;
			}
			const idVec3 p1( x + simplex[charIndex][index] * scale, y + simplex[charIndex][index + 1] * scale, 0.0f );
			index += 2;
			if ( simplex[charIndex][index] < 0 ) {
				index++;
				continue;
			}
			const idVec3 p2( x + simplex[charIndex][index] * scale, y + simplex[charIndex][index + 1] * scale, 0.0f );
			RB_GLES3_DebugVert( verts, p1, color );
			RB_GLES3_DebugVert( verts, p2, color );
		}
		x += simplex[charIndex][1] * scale;
	}
}

static void RB_GLES3_ShadowDebugOverlay( void ) {
	if ( !r_shadowMapDebugOverlay.GetBool() || backEnd.viewDef->viewEntitys == NULL || backEnd.viewDef->isSubview ) {
		return;
	}
	gles3ShadowOverlay_t info;
	RB_GLES3_ShadowOverlayInfo( info );
	const int viewX = RB_TileOffsetX() + backEnd.viewDef->viewport.x1;
	const int viewY = RB_TileOffsetY() + backEnd.viewDef->viewport.y1;
	const int viewWidth = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
	const int viewHeight = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
	// the desktop's 192 pixel panel at 540 lines, larger on a denser screen
	const float unit = Max( 1.0f, static_cast<float>( viewHeight ) / 540.0f );
	const int margin = idMath::Ftoi( 8.0f * unit );
	const int panelW = idMath::Ftoi( 192.0f * unit );
	const int panelH = idMath::Ftoi( ( info.point ? 128.0f : 192.0f ) * unit );
	const int statsH = idMath::Ftoi( 52.0f * unit );
	const int left = viewX + margin;
	const int top = viewY + viewHeight - margin;
	const int panelBottom = top - panelH;

	// the panel: a clear of its rectangle
	glEnable( GL_SCISSOR_TEST );
	glScissor( left - margin / 2, panelBottom - statsH - margin / 2, panelW + margin, panelH + statsH + margin );
	glClearColor( 0.04f, 0.04f, 0.05f, 1.0f );
	glClear( GL_COLOR_BUFFER_BIT );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );

	// the tiles
	gles3Program_t *tileProgram = info.valid && info.atlas != 0 ? R_GLES3_Program( GLES3_PROG_SHADOW_OVERLAY, 0 ) : NULL;
	if ( tileProgram != NULL ) {
		const int rows = ( info.tiles + info.atlasDiv - 1 ) / info.atlasDiv;
		const int tileW = panelW / info.atlasDiv;
		const int tileH = panelH / Max( 1, rows );
		GL_SelectTexture( 0 );
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, info.atlas );
		glBindSampler( 0, RB_GLES3_ShadowRawSamplerObject() );
		R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
		R_GLES3_UseProgram( tileProgram );
		for ( int i = 0; i < info.tiles; i++ ) {
			const int x = left + ( i % info.atlasDiv ) * tileW;
			const int y = top - ( i / info.atlasDiv + 1 ) * tileH;
			glViewport( x + 1, y + 1, tileW - 2, tileH - 2 );
			glScissor( x + 1, y + 1, tileW - 2, tileH - 2 );
			R_GLES3_SetParm( RP_USER_0, info.rect[i] );
			R_GLES3_UseProgram( tileProgram );
			RB_GLES3_DrawFullscreenTriangle();
		}
		glBindSampler( 0, 0 );
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
	}

	// the labels and stats, in the view's pixels
	gles3Program_t *lineProgram = R_GLES3_Program( GLES3_PROG_STAGE, GLES3_VAR_VERTEX_COLOR );
	if ( lineProgram != NULL ) {
		glViewport( viewX, viewY, viewWidth, viewHeight );
		glScissor( viewX, viewY, viewWidth, viewHeight );
		float ortho[16] = {};
		ortho[0] = 2.0f / viewWidth;				// x: 2 x / width - 1
		ortho[12] = -1.0f - 2.0f * ( viewX - RB_TileOffsetX() - backEnd.viewDef->viewport.x1 ) / viewWidth;
		ortho[5] = 2.0f / viewHeight;
		ortho[13] = -1.0f;
		ortho[15] = 1.0f;
		static const float identity[16] = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
		R_GLES3_SetMatrixRows( RP_VP_X, ortho );
		R_GLES3_SetMatrixRows( RP_MODEL_X, identity, 3 );
		R_GLES3_SetParm( RP_COLOR, 1.0f, 1.0f, 1.0f, 1.0f );
		R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
		R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
		R_GLES3_UseProgram( lineProgram );
		idList<gles3StreamVert_t> verts;
		const idVec4 labelColor( 0.95f, 0.95f, 0.95f, 1.0f );
		const float glyph = 0.3f * unit;		// a simplex glyph is about 30 units tall: ten pixels at 540 lines
		const int localLeft = left - viewX;
		const int localTop = top - viewY;
		if ( info.valid ) {
			const int rows = ( info.tiles + info.atlasDiv - 1 ) / info.atlasDiv;
			const int tileW = panelW / info.atlasDiv;
			const int tileH = panelH / Max( 1, rows );
			for ( int i = 0; i < info.tiles; i++ ) {
				const float x = static_cast<float>( localLeft + ( i % info.atlasDiv ) * tileW ) + 4.0f * unit;
				const float y = static_cast<float>( localTop - ( i / info.atlasDiv ) * tileH ) - 14.0f * unit;
				RB_GLES3_ScreenText( verts, x, y, glyph, labelColor, va( "%d", i ) );
			}
		}
		for ( int line = 0; line < 4; line++ ) {
			const float y = static_cast<float>( localTop - panelH ) - ( 12.0f + 12.0f * line ) * unit;
			RB_GLES3_ScreenText( verts, static_cast<float>( localLeft ), y, glyph * 0.8f, labelColor, info.lines[line] );
		}
		RB_GLES3_DrawStreamVerts( verts.Ptr(), verts.Num(), GL_LINES );
		RB_GLES3_RestoreViewProjection();
	}
	glViewport( viewX, viewY, viewWidth, viewHeight );
	glScissor( viewX + backEnd.viewDef->scissor.x1, viewY + backEnd.viewDef->scissor.y1,
		backEnd.viewDef->scissor.x2 - backEnd.viewDef->scissor.x1 + 1, backEnd.viewDef->scissor.y2 - backEnd.viewDef->scissor.y1 + 1 );
	backEnd.currentScissor = backEnd.viewDef->scissor;
	backEnd.glState.forceGlState = true;
}

static bool RB_GLES3_DebugGeometryWaits( void ) {
	return rb_numDebugLines != 0 || rb_numDebugText != 0 || rb_numDebugPolygons != 0;
}

static void RB_GLES3_RenderDebugTools( void ) {
	if ( backEnd.viewDef->viewEntitys == NULL ) {
		return;
	}
	// tr_rendertools.cpp's tools (gles3_DebugTools.cpp), then the game's debug geometry, then r_showTrace
	RB_GLES3_ClassicDebugTools( false );
	if ( rb_numDebugLines == 0 && rb_numDebugText == 0 && rb_numDebugPolygons == 0 ) {
		RB_GLES3_ClassicDebugTools( true );
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, GLES3_VAR_VERTEX_COLOR );
	if ( program == NULL ) {
		return;
	}
	// world space
	backEnd.currentSpace = &backEnd.viewDef->worldSpace;
	RB_GLES3_SetSpaceMatrices( backEnd.currentSpace );
	R_GLES3_SetParm( RP_COLOR, 1.0f, 1.0f, 1.0f, 1.0f );
	R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
	R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
	glDisable( GL_STENCIL_TEST );
	GL_Cull( CT_TWO_SIDED );
	R_GLES3_UseProgram( program );

	idList<gles3StreamVert_t> verts;
	for ( int pass = 0; pass < 2; pass++ ) {
		const bool depthTested = pass == 1;
		verts.SetNum( 0, false );
		for ( int i = 0; i < rb_numDebugLines; i++ ) {
			if ( rb_debugLines[i].depthTest == depthTested ) {
				RB_GLES3_DebugVert( verts, rb_debugLines[i].start, rb_debugLines[i].rgb );
				RB_GLES3_DebugVert( verts, rb_debugLines[i].end, rb_debugLines[i].rgb );
			}
		}
		for ( int i = 0; i < rb_numDebugText; i++ ) {
			if ( rb_debugText[i].depthTest == depthTested ) {
				RB_GLES3_DebugText( verts, rb_debugText[i] );
			}
		}
		// r_debugLineDepthTest: every line depth tested; r_debugLineWidth (the driver's aliased range bounds it)
		GL_State( depthTested || r_debugLineDepthTest.GetBool() ? GLS_DEPTHFUNC_LESS : GLS_DEPTHFUNC_ALWAYS );
		glLineWidth( static_cast<float>( idMath::ClampInt( 1, 10, r_debugLineWidth.GetInteger() ) ) );
		RB_GLES3_DrawStreamVerts( verts.Ptr(), verts.Num(), GL_LINES );
		glLineWidth( 1.0f );
	}

	// the polygons as fans of triangles, blended over what is there
	GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHMASK );
	glPolygonOffset( -1, -2 );
	glEnable( GL_POLYGON_OFFSET_FILL );
	// r_debugPolygonFilled 0: their outlines, pulled toward the eye in place of GL_POLYGON_OFFSET_LINE
	const bool filled = r_debugPolygonFilled.GetBool();
	if ( !filled ) {
		GL_State( 0 );
	}
	for ( int i = 0; i < rb_numDebugPolygons; i++ ) {
		const gles3DebugPolygon_t &poly = rb_debugPolygons[i];
		const int numPoints = poly.winding.GetNumPoints();
		if ( numPoints < 3 ) {
			continue;
		}
		verts.SetNum( 0, false );
		for ( int j = 0; j < numPoints; j++ ) {
			idVec3 p = poly.winding[j].ToVec3();
			if ( !filled ) {
				p += ( backEnd.viewDef->renderView.vieworg - p ) * 0.002f;
			}
			RB_GLES3_DebugVert( verts, p, poly.rgb );
		}
		RB_GLES3_DrawStreamVerts( verts.Ptr(), verts.Num(), filled ? GL_TRIANGLE_FAN : GL_LINE_LOOP );
	}
	glDisable( GL_POLYGON_OFFSET_FILL );
	glEnable( GL_STENCIL_TEST );
	GL_Cull( CT_FRONT_SIDED );
	backEnd.currentSpace = NULL;
	RB_GLES3_ClassicDebugTools( true );
}

void RB_DrawBounds( const idBounds &bounds ) {
	if ( bounds.IsCleared() ) {
		return;
	}
	const idVec4 white( 1.0f, 1.0f, 1.0f, 1.0f );
	idVec3 corners[8];
	bounds.ToPoints( corners );
	static const int edges[12][2] = {
		{ 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
	};
	idList<gles3StreamVert_t> verts;
	for ( int i = 0; i < 12; i++ ) {
		RB_GLES3_DebugVert( verts, corners[ edges[i][0] ], white );
		RB_GLES3_DebugVert( verts, corners[ edges[i][1] ], white );
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, GLES3_VAR_VERTEX_COLOR );
	if ( program != NULL ) {
		R_GLES3_SetParm( RP_COLOR, 1.0f, 1.0f, 1.0f, 1.0f );
		R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
		R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
		R_GLES3_UseProgram( program );
		RB_GLES3_DrawStreamVerts( verts.Ptr(), verts.Num(), GL_LINES );
	}
}

// a triangle surface without caches (tr_trace.cpp's debug drawing): through the stream
void RB_DrawElementsImmediate( const srfTriangles_t *tri ) {
	if ( tri == NULL || tri->verts == NULL || tri->indexes == NULL || tri->numIndexes <= 0 ) {
		return;
	}
	idList<gles3StreamVert_t> verts;
	verts.SetNum( tri->numIndexes );
	for ( int i = 0; i < tri->numIndexes; i++ ) {
		const idDrawVert &v = tri->verts[ tri->indexes[i] ];
		gles3StreamVert_t &out = verts[i];
		out.xyz[0] = v.xyz.x;
		out.xyz[1] = v.xyz.y;
		out.xyz[2] = v.xyz.z;
		out.color[0] = out.color[1] = out.color[2] = out.color[3] = 255;
		out.st[0] = v.st.x;
		out.st[1] = v.st.y;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, GLES3_VAR_VERTEX_COLOR );
	if ( program == NULL ) {
		return;
	}
	R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
	R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	backEnd.pc.c_drawElements++;
	backEnd.pc.c_drawIndexes += tri->numIndexes;
	backEnd.pc.c_drawVertexes += tri->numVerts;
	RB_GLES3_DrawStreamVerts( verts.Ptr(), verts.Num(), GL_TRIANGLES );
}

/*
====================
RB_GLES3_DrawPortalFade

PREY's distance faded portals (r_portalsDistanceCull): a portal's image over its
winding, alpha blended, in world space (RenderWorld_portals.cpp)
====================
*/
void RB_GLES3_DrawPortalFade( idImage *image, const idVec3 *points, const idVec2 *st, int numPoints, float alpha ) {
	if ( image == NULL || numPoints < 3 ) {
		return;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, ( TG_EXPLICIT + 1 ) << GLES3_VAR_TEXGEN_SHIFT );
	if ( program == NULL ) {
		return;
	}
	idList<gles3StreamVert_t> verts;
	verts.SetNum( numPoints );
	for ( int i = 0; i < numPoints; i++ ) {
		gles3StreamVert_t &v = verts[i];
		v.xyz[0] = points[i].x;
		v.xyz[1] = points[i].y;
		v.xyz[2] = points[i].z;
		v.color[0] = v.color[1] = v.color[2] = v.color[3] = 255;
		v.st[0] = st[i].x;
		v.st[1] = st[i].y;
	}
	RB_GLES3_SetSpaceMatrices( &backEnd.viewDef->worldSpace );
	R_GLES3_SetParm( RP_COLOR, 1.0f, 1.0f, 1.0f, alpha );
	GL_SelectTexture( 0 );
	image->Bind();
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawStreamVerts( verts.Ptr(), numPoints, GL_TRIANGLE_FAN );
}

/*
===============================================================================

	The host app's overlay draws inside SDL_GL_SwapWindow, behind the
	renderer's back: everything its caches remember is set again

===============================================================================
*/
void RB_GLES_RestoreStateAfterOverlay( void ) {
	glBindFramebuffer( GL_FRAMEBUFFER, 0 );
	glBindBuffer( GL_UNIFORM_BUFFER, 0 );
	glActiveTexture( GL_TEXTURE0 );
	glBindSampler( 0, 0 );
	glUseProgram( 0 );
	R_GLES3_UnbindProgram();
	glEnable( GL_DEPTH_TEST );
	glEnable( GL_BLEND );
	glEnable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	glDepthMask( GL_TRUE );
	glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	glViewport( 0, 0, glConfig.vidWidth, glConfig.vidHeight );
	glScissor( 0, 0, glConfig.vidWidth, glConfig.vidHeight );
	backEnd.currentScissor.x1 = 0;
	backEnd.currentScissor.y1 = 0;
	backEnd.currentScissor.x2 = glConfig.vidWidth - 1;
	backEnd.currentScissor.y2 = glConfig.vidHeight - 1;
	glDisable( GL_CULL_FACE );
	backEnd.glState.faceCulling = CT_TWO_SIDED;
	memset( backEnd.glState.tmu, 0, sizeof( backEnd.glState.tmu ) );
	backEnd.glState.currenttmu = 0;
	backEnd.glState.forceGlState = true;
	R_GLStateCache_InvalidateAll( "android overlay" );
	R_GLShadow_Forget();
	RB_GLES3_InvalidateGeometryState();
}

// gl_VRPresentation.cpp's name for it
void R_GLESD3_InvalidateProgramState( void ) {
	R_GLES3_UnbindProgram();
	RB_GLES3_InvalidateGeometryState();
}

/*
===============================================================================

	Not taken: the modern executor, the ARB2 shadow map cache, temporal
	presentation, scene scaling and the shared domain owners never run on an
	OpenGL ES context; the callers keep their classic path

===============================================================================
*/

void RB_ResetAppleGL21RouteCounters( void ) { }
void RB_ResetARB2InteractionHandoffBreadcrumb( void ) { }
void R_GLES3_PrintHDRInfo( void );	// gles3_Post.cpp

void RB_HDRPrintGfxInfo( void ) {
	R_GLES3_PrintHDRInfo();
}
bool RB_ShadowMapBuildArb2ParityState( const viewLight_t *, const viewDef_t *, int, shadowMapArb2ParityState_t & ) { return false; }
bool RB_ShadowMapTextureBindings( rendererShadowTextureBindings_t & ) { return false; }
void RB_ShutdownShadowMapResources( void ) { }
bool RB_ShadowMapArb2ReceiverFallbackSelfTest( void ) { return false; }
bool RB_ShadowMapEstimateArb2CacheOwnership( const viewLight_t *, const viewDef_t *, shadowMapArb2CacheEstimate_t & ) { return false; }
bool RB_ShadowMapProjectedAtlasSlotForLight( const viewLight_t *, const viewDef_t *, shadowMapArb2AtlasSlot_t & ) { return false; }
bool RB_ShadowMapProjectedAtlasSlotMarkUsed( int, int, std::uint64_t, int, int, int ) { return false; }
bool RB_ShadowMapPointCubeForLight( const viewLight_t *, const viewDef_t *, shadowMapArb2PointCube_t & ) { return false; }
void RB_ShadowMapPointCubeMarkUsed( int lightDefIndex ) { ( void )lightDefIndex; }
bool RB_ShadowMapPrepareCacheView( const viewDef_t * ) { return false; }
bool RB_DrawSharedGuiView( const viewDef_t * ) { return false; }
bool RB_DrawSharedCinematicRootView( const viewDef_t * ) { return false; }
bool RB_ResolveTemporalPresentation( const resolveTemporalPresentationCommand_t & ) { return false; }
bool RB_PresentScaledScene( const presentScaledSceneCommand_t & ) { return false; }
void RB_InvalidateTemporalDepthStamp( idRenderTexture *target ) { ( void )target; }
void RB_StampTemporalDepthResolved( idRenderTexture *target, int frameNumber, unsigned int historyGeneration ) {
	( void )target;
	( void )frameNumber;
	( void )historyGeneration;
}
bool RB_BeginModernSceneScaling( const emptyCommand_t *cmds, int &sceneWidth, int &sceneHeight ) {
	( void )cmds;
	sceneWidth = glConfig.vidWidth;
	sceneHeight = glConfig.vidHeight;
	return false;
}
void RB_EndModernSceneScaling( void ) { }
bool RB_ModernShadowMapsBegin( const viewDef_t *, int, int, int, int ) { return false; }
void RB_ModernShadowMapBatchBegin( const viewDef_t * ) { }
void RB_ModernShadowMapBatchEnd( void ) { }
void RB_ShadowMapInvalidateDepthSamplingState( unsigned int texnum ) { ( void )texnum; }
void RB_ARB2_BeginModernClassicShadowMappedBatch( const viewDef_t *, unsigned int, int, int, bool ) { }
void RB_ARB2_EndModernClassicShadowMappedBatch( void ) { }
bool RB_ARB2_DrawModernClassicShadowMappedLight( const viewDef_t *, viewLight_t *, unsigned int, int, int, bool, bool, bool, bool ) {
	return false;
}
bool RB_ModernShadowMapRender( const viewDef_t *, struct modernShadowLightDescriptor_s & ) { return false; }
bool RB_ModernShadowMapBindings( rendererShadowTextureBindings_t & ) { return false; }
bool RB_PrepareModernLightGrid( const drawSurf_t *, const viewDef_t *, const LightGrid *&grid ) {
	grid = NULL;
	return false;
}
int RB_LightGridClassicAlbedoStages( const drawSurf_t *, idImage **, idVec4 [2], idImage **, idVec4 [2], float [4], float [2] ) {
	return 0;
}
bool RB_LightGridSurfaceModernRepresentable( const drawSurf_t *, const viewDef_t *, const char **reason ) {
	if ( reason != NULL ) {
		*reason = "OpenGL ES 3.2 tile renderer";
	}
	return false;
}
bool RB_ARB2_LightShadowsByStencilPolicy( const viewLight_t * ) { return true; }
void RB_ARB2_StencilShadowPassForLight( const viewDef_t *, viewLight_t *, const drawSurf_t * ) { }
bool RB_ClassicFogBlend_PreflightLinearView( const viewDef_t * ) { return false; }
bool RB_ClassicFogBlend_DrawLinearView( const viewDef_t *, GLuint, GLint, GLint ) { return false; }

#endif /* OPR06_GLES3 */
