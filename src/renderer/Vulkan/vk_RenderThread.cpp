// Copyright (C) 2026 DarkMatter Productions
#ifdef OPENQ4_RENDERER_VK_MODULE
#include "../../idlib/precompiled.h"
#pragma hdrstop
#include "../tr_local.h"
#include "../RendererMetrics.h"

/*
===============================================================================

	Vulkan render thread (HF-07, REN-07 in docs/dev/roadmap.md): the shared
	core (RenderThreadCore.inl) with the Vulkan module's hooks.

===============================================================================
*/

idCVar r_vkRenderThread( "r_vkRenderThread", "0", CVAR_RENDERER | CVAR_INTEGER,
	"0 runs inline; 1 overlaps the game tic; 2 also overlaps the next front end (experimental; REN-07).", 0, 2 );

// glConfig is thread_local under OPENQ4_RENDERER_VK_MODULE so front-end overlap
// cannot race with the worker's display/viewport state; hand off a snapshot on
// every frame so the worker sees glConfig.isInitialized and the submitted
// frame's window/viewport metrics. Written before the frame is published under
// the core's mutex, read after the worker took it.
static glconfig_t rt_config;

// vk_Backend.cpp: main-thread window poll and recovery around a threaded frame
void VK_Backend_PrepareThreadedFrame( void );
void VK_Backend_CompleteThreadedFrame( void );

static idCVar &RT_ModeCvar( void ) { return r_vkRenderThread; }
static void RT_Module_PrepareFrame( void ) { VK_Backend_PrepareThreadedFrame(); rt_config = glConfig; }
static void RT_Module_HandOff( void ) {}
static void RT_Module_CompleteFrame( void ) { VK_Backend_CompleteThreadedFrame(); }
static void RT_Module_ThreadBeginFrame( void ) { glConfig = rt_config; }
static void RT_Module_ThreadExit( void ) {}

#include "../RenderThreadCore.inl"

#endif // OPENQ4_RENDERER_VK_MODULE
