#!/usr/bin/env python3
"""Render-thread ownership barriers for tic-only and full-front-end overlap.

Only explicitly listed producer entries may use the mode-aware barrier. Device,
resource mutation, debug and teardown paths must still join the worker.
"""
from __future__ import annotations

import sys
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "tests"))
from filesystem_case_segments import function_body, require_order  # noqa: E402

RENDERER = ROOT / "src" / "renderer"
SYNC = "R_RenderThread_Sync("


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def require(text: str, needle: str, context: str) -> None:
    if needle not in text:
        raise AssertionError(f"{context}: missing {needle!r}")


def require_sync(source: str, signature: str, context: str) -> None:
    body = function_body(source, signature)
    producer_entries = {
        "void *R_GetCommandBuffer(", "void *R_FrameAlloc(",
        "void idVertexCache::Alloc(", "void idVertexCache::Free(", "void idVertexCache::Touch(",
        "vertCache_t *idVertexCache::AllocFrameTemp(", "idRenderModel *R_EntityDefDynamicModel(",
        "bool idRenderWorldLocal::ModelTrace(", "bool idRenderWorldLocal::Trace(",
        # openPR06: Prey's 4-arg GuiTrace overload (interactiveMask) holds the barrier.
        "guiPoint_t\tidRenderWorldLocal::GuiTrace( qhandle_t entityHandle, const idVec3 start, const idVec3 end, int interactiveMask ) const {",
        "void idRenderWorldLocal::RenderScene(",
    }
    expected = "R_RenderThread_SyncFrontEnd(" if signature in producer_entries else SYNC
    if expected not in body:
        raise AssertionError(f"{context} ({signature}): missing ownership barrier")


def check_thread() -> None:
    thread = read(RENDERER / "Vulkan" / "vk_RenderThread.cpp")
    require(thread, 'idCVar r_vkRenderThread( "r_vkRenderThread", "0"', "the prototype stays opt-in")
    begin = function_body(thread, "bool R_RenderThread_Begin(")
    require(begin, "R_RenderThread_FrameQualifies()", "hand-off gate")
    require_order(begin, "VK_Backend_PrepareThreadedFrame();", "rt_wake.notify_one();",
                  "the main thread polls the window before the render thread presents")
    require_order(begin, "R_FreeDeferredFrameSurfaces();", "rt_wake.notify_one();",
                  "shared deferred surfaces retire before the worker can append to its list")
    sync = function_body(thread, "void R_RenderThread_Sync(")
    require(sync, "R_RenderThread_OnRenderThread()", "the render thread never waits on itself")
    require_order(sync, "rt_done.wait(", "rt_inFlight.store( false",
                  "ownership ends only after collecting the worker result")
    require_order(sync, "rt_inFlight.store( false", "tr.CompleteBackEndFrame();",
                  "completion can reenter Sync without retiring the frame twice")
    require_order(sync, "tr.CompleteBackEndFrame();", 'common->Error( "render thread: %s", failure );',
                  "a backend error is re-raised on the main thread after the frame completes")
    require(function_body(thread, "static void R_RenderThread_Main("), "catch ( idException &ex )",
            "a backend error unwinds only the render thread")
    require(function_body(thread, "void R_RenderThread_Shutdown("), "R_RenderThread_OnRenderThread()",
            "a fatal error raised on the render thread cannot join it")


def check_frame() -> None:
    system = read(RENDERER / "RenderSystem.cpp")
    begin = function_body(system, "void idRenderSystemLocal::BeginFrame(")
    require_order(begin, 'R_RenderThread_SyncFrontEnd( "frame" );', "frameCount++;",
                  "the next front end checks submitted ownership before using its own arena")
    end = function_body(system, "void idRenderSystemLocal::EndFrame(")
    require(end, "R_IssueRenderCommandsOnRenderThread()", "EndFrame hand-off")
    require(end, "CompleteBackEndFrame();", "inline frames complete in EndFrame")
    require_order(function_body(system, "static bool R_IssueRenderCommandsOnRenderThread("),
                  "if ( !R_RenderThread_Begin(", "R_ScenePackets_SealFrame();",
                  "inline reconstruction keeps previous history until retirement")
    # EndFrame reports the back-end time CompleteBackEndFrame kept on the main
    # thread: backEnd.pc is the worker's once the frame is handed over, and
    # CompleteBackEndFrame clears it before an inline EndFrame could read it
    # (com_speeds' back-end column was zero on every renderer).
    if "backEnd.pc.msec" in end:
        raise AssertionError("timing readback must not race the worker's counters, or read them once cleared")
    if end.count("*backEndMsec = r_completedBackEndMsec;") != 2:
        raise AssertionError("both EndFrame paths report the completed frame's back-end time")
    complete_frame = function_body(system, "void idRenderSystemLocal::CompleteBackEndFrame(")
    require_order(complete_frame, "r_completedBackEndMsec = backEnd.pc.msec;", "R_PerformanceCounters();",
                  "the back-end time is kept before the counters are cleared")
    debug = read(RENDERER / "tr_rendertools.cpp")
    for name in ("ClearDebugText", "AddDebugText", "ClearDebugLines", "AddDebugLine", "ClearDebugPolygons", "AddDebugPolygon"):
        require_sync(debug, "void RB_" + name + "(", "debug primitives shared with the backend")
    complete = function_body(system, "void idRenderSystemLocal::CompleteBackEndFrame(")
    require_order(complete, "R_ToggleSmpFrame();", "ApplyPendingDefOps();",
                  "queued render-world changes apply after the frame's memory is released")
    gate = function_body(system, "bool R_RenderThread_FrameQualifies(")
    for needle in ("tr.takingScreenshot", "!tr.vrFrame.active", "tr.tiledViewport[0]", "R_LoadingScreenActive()",
                   "SPECIAL_EFFECT_AL", "R_ImagePolicyActive()", "!view->frameSnapshot"):
        require(gate, needle, "frames that read back, load or walk live lights stay inline")
    # A ray-traced frame stays inline, and its scene dedupes drawn surfaces by
    # live model geometry, which a snapshot copy would replace.
    require(function_body(read(RENDERER / "FrameSnapshot.cpp"), "void R_SnapshotRenderView("),
            "R_RayTracing_IsActiveInFrontEnd()", "ray-traced views are not snapshotted")
    require_sync(system, "void *R_GetCommandBuffer(", "the command chain")
    require_sync(system, "static void R_IssueRenderCommands(", "inline flushes")
    for signature in ("bool idRenderSystemLocal::BeginSavePreview(", "int idRenderSystemLocal::PollSavePreview(",
                      "void idRenderSystemLocal::CancelSavePreview(", "bool idRenderSystemLocal::UploadImage(",
                      "idImage* idRenderSystemLocal::CreateImage(", "bool idRenderSystemLocal::ResizeRenderTexture(",
                      "void idRenderSystemLocal::DestroyRenderTexture(", "void idRenderSystemLocal::FreeRenderWorld("):
        require_sync(system, signature, "render system entry")

    main = read(RENDERER / "tr_main.cpp")
    require_sync(main, "void *R_FrameAlloc(", "frame memory")
    require_sync(main, "void R_ToggleSmpFrame(", "frame memory reset")
    cache = read(RENDERER / "VertexCache.cpp")
    for signature in ("void idVertexCache::Alloc(", "void idVertexCache::Free(", "void idVertexCache::Touch(",
                      "vertCache_t *idVertexCache::AllocFrameTemp(", "void idVertexCache::PurgeAll("):
        require_sync(cache, signature, "the vertex cache")
    require_sync(read(RENDERER / "tr_light.cpp"), "idRenderModel *R_EntityDefDynamicModel(",
                 "dynamic snapshots rebuilt in place")


def check_upload_shutdown_admission() -> None:
    upload = read(RENDERER / "RendererUpload.cpp")
    begin_frame = function_body(upload, "void R_RendererUpload_BeginFrame(")
    require(begin_frame, "rg_uploadFrameAdmissionOpen.load(", "a slot acquire cannot start after shutdown closes admission")
    shutdown = function_body(upload, "void R_RendererUpload_BeginShutdown(")
    require(shutdown, "rg_uploadFrameAdmissionOpen.store( false", "shutdown closes upload admission")
    if "condition_variable" in upload or "rg_uploadFrameAdmissionCondition.wait" in upload:
        raise AssertionError("upload shutdown admission must not wait on a BeginFrame stack that may be inside FatalError")
    init = read(RENDERER / "RenderSystem_init.cpp")
    for signature in ("void idRenderSystemLocal::Shutdown( void )",
                      "static void R_ShutdownDeviceForRestart( void )",
                      "void idRenderSystemLocal::ShutdownOpenGL( void )"):
        body = function_body(init, signature)
        require_order(body, "R_RendererUpload_BeginShutdown();", "R_RenderThread_Shutdown();",
                      f"{signature} closes admission before stopping the GL render thread")

    gl_thread = read(RENDERER / "OpenGL" / "gl_RenderThread.cpp")
    job = function_body(gl_thread, "bool R_GLRenderThread_RunOnThreadWithContext(")
    require_order(job, "R_RenderThread_Sync(", "GLimp_ReleaseContextOnThisThread();",
                  "complete the backend before releasing a context that completion may reacquire")
    require_order(job, "GLimp_ReleaseContextOnThisThread();", "R_RenderThread_RunOnThread(",
                  "release the context immediately before waking the worker")


def check_gles3_upload_policy() -> None:
    upload = read(RENDERER / "RendererUpload.cpp")
    quirks = read(RENDERER / "RendererCaps.cpp")
    require(quirks, "RENDERER_DRIVER_QUIRK_DISABLE_PERSISTENT_UPLOADS",
            "ANGLE keeps its driver-specific opt-out for persistent mapped buffers")

    init = function_body(upload, "void idUploadManager::Init(")
    require(init, "!driverQuirkPersistentDisabled;",
            "native GLES can select persistent storage while known-bad drivers retain the quirk fallback")
    if "persistentUploadsAllowedForPlatform = false" in init:
        raise AssertionError("GLES3 must not disable persistent mapping at compile time")

    staged = function_body(upload, "bool idUploadManager::StagingWanted(")
    require(staged, "path != UPLOAD_PATH_PERSISTENT",
            "persistent GLES3 writes directly to the mapped slot instead of an intermediate CPU copy")

    alloc = function_body(upload, "bool idUploadManager::AllocFrameTemp(")
    require(alloc, "const bool persistentWrite = path == UPLOAD_PATH_PERSISTENT && frame.mapped != NULL;",
            "persistent allocations use the mapped VBO directly")
    require(alloc, "SIMDProcessor->Memcpy( frame.mapped + offset, data, bytes );",
            "persistent allocations copy once into their final GPU-visible storage")
    require_order(alloc, "const bool persistentWrite = path == UPLOAD_PATH_PERSISTENT && frame.mapped != NULL;",
                  "SIMDProcessor->Memcpy( frame.mapped + offset, data, bytes );",
                  "the direct persistent write path is selected before any GL map/unmap call")

    create = function_body(upload, "bool idUploadManager::CreateFrameBuffers(")
    require(create, "const GLbitfield persistentFlags = persistentBaseFlags |",
            "immutable storage uses only storage flags")
    storage_flags_start = create.index("const GLbitfield persistentFlags")
    map_flags_start = create.index("const GLbitfield mapFlags")
    storage_flags = create[storage_flags_start:map_flags_start]
    map_flags = create[map_flags_start:create.index("if (!R_RendererUpload_StorageErrorsClear())")]
    if "GL_MAP_FLUSH_EXPLICIT_BIT" in storage_flags:
        raise AssertionError("GL_MAP_FLUSH_EXPLICIT_BIT belongs only to MapBufferRange flags")
    require(map_flags, "GL_MAP_FLUSH_EXPLICIT_BIT",
            "non-coherent persistent mappings request explicit range flushes")
    if "GL_DYNAMIC_STORAGE_BIT" in storage_flags:
        raise AssertionError("persistent upload storage must not request BufferSubData access")

    flush = function_body(upload, "void idUploadManager::FlushPersistentFrame(")
    require(flush, "glBindBuffer( GL_COPY_WRITE_BUFFER, frame.vbo );",
            "persistent range flushes use the copy target and do not disturb VAO/array-buffer state")
    require(flush, "glFlushMappedBufferRange( GL_COPY_WRITE_BUFFER,",
            "the written range is explicitly published on the copy target")
    if "idVertexCache::" in flush or "R_GLStateCache_" in flush:
        raise AssertionError("persistent flush must not invalidate ARRAY_BUFFER binding caches")

    fence = function_body(upload, "bool idUploadManager::RetireFrameFence(")
    require(fence, "frameFence.fence, 0, RENDERER_UPLOAD_FENCE_WAIT_NS",
            "fence polling must not force GL_SYNC_FLUSH_COMMANDS_BIT on the tile renderer")
    if "GL_SYNC_FLUSH_COMMANDS_BIT" in fence:
        raise AssertionError("fence polling must not force a command flush")

    flush_staged = function_body(upload, "void idUploadManager::FlushStagedFrame(")
    if "path == UPLOAD_PATH_PERSISTENT" in flush_staged or "frame.mapped +" in flush_staged:
        raise AssertionError("persistent slots must never be filled through a staging copy")
    require(flush_staged, "glBufferDataARB( GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)stats.ringSizeBytes, NULL, GL_STREAM_DRAW_ARB );",
            "the non-persistent map-range fallback still orphans storage before staged upload")
    require_order(flush_staged,
                  "glBufferDataARB( GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)stats.ringSizeBytes, NULL, GL_STREAM_DRAW_ARB );",
                  "glBufferSubDataARB( GL_ARRAY_BUFFER_ARB, slot.flushed",
                  "fallback bytes are uploaded after fresh storage is established")

    backend = function_body(upload, "void idUploadManager::BackEndFrameBegin(")
    require_order(backend, "FlushStagedFrame( frameBufferIndex );", "FlushPersistentFrame( frameBufferIndex );",
                  "backend uploads staged fallbacks and publishes direct persistent writes before draws")
    vertex_cache = read(RENDERER / "VertexCache.cpp")
    alloc_cache = function_body(vertex_cache, "vertCache_t *idVertexCache::AllocFrameTemp(")
    require(alloc_cache, "#if !defined( OPR06_GLES3 )",
            "GLES3 does not flush every individual frame-temp allocation")
    geometry = read(RENDERER / "GLES3" / "gles3_Geometry.cpp")
    bind = function_body(geometry, "bool RB_GLES3_BindDrawVerts( const srfTriangles_t *tri, bool needsLighting )")
    require_order(bind, "R_CreatePackedSurfaceFrameCaches(", "R_RendererUpload_FlushFrameWrites();",
                  "backend-generated packed geometry is flushed after creation and before it is consumed")

def check_upload_frame_isolation() -> None:
    upload = read(RENDERER / "RendererUpload.cpp")
    header = read(RENDERER / "RendererUpload.h")
    require(header, "idRingBuffer\t\t\tring[RENDERER_UPLOAD_MAX_FRAME_BUFFERS];",
            "each frame slot owns an independent allocation ring")
    require(header, "bool\t\t\tactive;", "staging admission belongs to each slot")
    active = function_body(upload, "int idUploadManager::ActiveFrameBufferIndex(")
    require(active, "R_BackEndFrameData()", "the backend resolves the immutable submitted frame")
    require(active, "backEndFrame->uploadFrameBuffer", "the backend never uses the producer's next slot")
    alloc = function_body(upload, "bool idUploadManager::AllocFrameTemp(")
    require(alloc, "ring[frameBufferIndex]", "dynamic allocations use the caller's frame ring")
    reserve = function_body(upload, "bool idUploadManager::ReserveFrameTemp(")
    require(reserve, "ring[frameBufferIndex]", "GPU-owned ranges use the caller's frame ring")
    require(alloc, "staged[frameBufferIndex].active", "staging state is selected by frame ownership")
    require(function_body(upload, "void R_RendererUpload_FlushFrameWrites("),
            "ActiveFrameBufferIndex()", "persistent flush targets the executing frame slot")
    require(function_body(upload, "bool R_RendererUpload_CanQueueGpuSkinning("),
            "ActiveFrameBufferIndex()", "GPU skinning queue eligibility uses the executing frame slot")

def check_gpu_skinning_persistent_queue() -> None:
    upload = read(RENDERER / "RendererUpload.cpp")
    queue = function_body(upload, "bool idUploadManager::CanQueueGpuSkinning(")
    require(queue, "staged[frameBufferIndex].active", "staged streaming can queue GPU skinning")
    require(queue, "path == UPLOAD_PATH_PERSISTENT", "persistent GLES slots can queue GPU skinning")
    prepare = function_body(read(RENDERER / "OpenGL" / "GpuSkinningGL.cpp"),
                            "bool R_BackendGpuSkinning_PrepareAmbientCache(")
    require(prepare, "R_RendererUpload_CanQueueGpuSkinning()",
            "persistent mapping retains cached bind-pose and weight buffers")
    require(prepare, "R_GpuSkinningGL_QueueAmbientCache( tri, surface )",
            "per-surface uploads are queued for the backend batch")
    queue_body = function_body(read(RENDERER / "OpenGL" / "GpuSkinningGL.cpp"),
                               "static bool R_GpuSkinningGL_QueueAmbientCache(")
    require(queue_body, "vertexCache.ReserveFrameTemp( outputBytes )",
            "GPU writes into the retired frame slot without CPU-uploading output")
    backend = function_body(upload, "void idUploadManager::BackEndFrameBegin(")
    require_order(backend, "FlushPersistentFrame( frameBufferIndex );", "R_GpuSkinningGL_RunQueued();",
                  "persistent inputs are visible before batched skinning dispatch")


def check_multiple_backend_batches_share_frame_fence() -> None:
    upload = read(RENDERER / "RendererUpload.cpp")
    fence = function_body(upload, "void idUploadManager::FenceFrame(")
    require(fence, "const bool sameFrameReceipt = frameFence.frame == frameSerial && publishedFrame == frameSerial;",
            "a second backend batch in the same frontend frame is recognized as the same slot generation")
    require(fence, "if ( !sameFrameReceipt && ( frameFence.fence != NULL ||",
            "only a different or inconsistent frame receipt is an ownership violation")
    require(fence, "GLsync nextFence = glFenceSync( GL_SYNC_GPU_COMMANDS_COMPLETE, 0 );",
            "each later backend batch publishes a fence after its own commands")
    require_order(fence, "GLsync nextFence = glFenceSync( GL_SYNC_GPU_COMMANDS_COMPLETE, 0 );",
                  "glDeleteSync( frameFence.fence );",
                  "the old same-frame fence is retained until its later replacement exists")
    require(fence, "if ( !sameFrameReceipt ) {",
            "an empty later batch preserves an earlier same-frame receipt")
    require(fence, "glFinish();",
            "fence creation failure drains all same-frame backend batches before publishing completion")



def check_persistent_save_preview_readback() -> None:
    capture = read(RENDERER / "SavePreviewCapture.cpp")
    direct = function_body(capture, "static bool RB_QueueSavePreviewReadCpu(")
    require(direct, "glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, 0 )",
            "direct save readback never maps a second PBO alongside persistent buffers")
    require(direct, "glReadPixels( 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, readback )",
            "save preview pixels are read directly to CPU memory")
    require(direct, "SAVE_PREVIEW_MAPPED", "the game sees only a completed CPU readback")
    queue = function_body(capture, "static void RB_QueueSavePreviewRead(")
    require(queue, "R_RendererUpload_Stats().persistentMapped",
            "the direct readback is limited to the persistent-mapped path")
    require(queue, "RB_QueueSavePreviewReadCpu(", "persistent saves avoid the PBO map path")


def check_world() -> None:
    for path, signature in (("RenderWorld_load.cpp", "void idRenderWorldLocal::FreeDefs("),
                            ("tr_lightrun.cpp", "void R_FreeDerivedData("),
                            ("ModelManager.cpp", "void idRenderModelManagerLocal::FreeModelVertexCaches("),
                            ("RenderSystem_init.cpp", "void R_VidRestart_f("),
                            ("RenderSystem_init.cpp", "static bool R_TryFullVidRestartInternal(")):
        body = function_body(read(RENDERER / path), signature)
        require_sync(read(RENDERER / path), signature, "bulk teardown retires before clearing live owners")
        first = body[body.index("{") + 1:]
        first = re.sub(r"//[^\n]*", "", first).strip()
        assert first.startswith("R_RenderThread_Sync("), signature
    world = read(RENDERER / "RenderWorld.cpp")
    for signature, op in (("void idRenderWorldLocal::UpdateEntityDef(", "PENDING_UPDATE_ENTITY"),
                          ("void idRenderWorldLocal::FreeEntityDef(", "PENDING_FREE_ENTITY"),
                          ("void idRenderWorldLocal::UpdateLightDef(", "PENDING_UPDATE_LIGHT"),
                          ("void idRenderWorldLocal::FreeLightDef(", "PENDING_FREE_LIGHT"),
                          ("void idRenderWorldLocal::ProjectDecalOntoWorld(", "PENDING_DECAL_ONTO_WORLD"),
                          ("void idRenderWorldLocal::ProjectDecal(", "PENDING_DECAL"),
                          ("void idRenderWorldLocal::ProjectOverlay(", "PENDING_OVERLAY"),
                          ("void idRenderWorldLocal::RemoveDecals(", "PENDING_REMOVE_DECALS")):
        require(function_body(world, signature), f"QueueDefOp( {op}", f"{signature} queues while a frame is in flight")
    for signature in ("bool idRenderWorldLocal::ModelTrace(", "bool idRenderWorldLocal::Trace(",
                      "guiPoint_t\tidRenderWorldLocal::GuiTrace( qhandle_t entityHandle, const idVec3 start, const idVec3 end, int interactiveMask ) const {",
                      "void idRenderWorldLocal::RenderScene("):
        require_sync(world, signature, "traces see what the game last wrote")
    for signature in ("bool idRenderWorldLocal::UpdateEffectDef(", "void idRenderWorldLocal::FreeEffectDef("):
        body = function_body(world, signature)
        require(body, "DeleteEffectModel(", f"{signature} defers effect snapshots")
        if "delete def->dynamicModel" in body or "delete effectsDef[effectHandle]->dynamicModel" in body:
            raise AssertionError(f"{signature} deletes an effect snapshot the frame in flight may draw")
    require(function_body(world, "void idRenderWorldLocal::FreeEntityDef("), "deferredFreeEntityDefs.Append( def );",
            "an entity def the frame in flight drew outlives it")


def check_registry_lock_scopes(manager: str) -> None:
    # Nothing under the image registry lock raises an error or prints: a
    # main-thread error stops the session before it unwinds, and that stop looks
    # images up again on the same thread, which the non-recursive lock does not
    # survive (Linux and macOS hang instead of dropping to the menu).
    # Any lock type that names the mutex; idLib's reports forward to common. Nor
    # does anything join under it: the render thread may be waiting on the lock.
    locks = list(re.finditer(r"\bstd::(?:lock_guard|unique_lock|scoped_lock)\b[^;]*\bimageRegistryMutex\b[^;]*;", manager))
    reentrant = re.compile(r"(?:common->|idLib::)(?:Error|FatalError|Printf|DPrintf|Warning|DWarning)\s*\(|MediaPrint\s*\("
                           r"|R_RenderThread_Sync\w*\s*\(")
    if not locks:
        raise AssertionError("image registry: lock not found")
    for lock in locks:
        depth, end = 0, lock.end()
        while end < len(manager):
            if manager[end] == "{":
                depth += 1
            elif manager[end] == "}":
                if depth == 0:
                    break
                depth -= 1
            end += 1
        found = reentrant.search(manager, lock.start(), end)
        if found:
            line = manager.count("\n", 0, found.start()) + 1
            raise AssertionError(f"image registry: {found.group(0)!r} under the registry lock (ImageManager.cpp:{line})")


def check_vulkan() -> None:
    backend = read(RENDERER / "Vulkan" / "vk_Backend.cpp")
    swap = function_body(backend, "void GLimp_SwapBuffers(")
    require(swap, "R_RenderThread_OnRenderThread()", "SDL and recovery stay on the main thread")
    poll = function_body(backend, "static bool VK_PollWindowAndReconcileSwapchain(")
    require(poll, "R_RenderThread_OnRenderThread()", "the window poll knows which thread it runs on")
    require(poll, "vkThreadedWindowInfo", "a threaded frame uses the hand-off's window poll")
    require(swap, "VK_PollWindowAndReconcileSwapchain()", "the swap polls the window")
    require(function_body(backend, "void VK_Backend_CompleteThreadedFrame("), "VK_Device_CompleteThreadedRecovery();",
            "window/surface recovery runs after collecting the worker")
    # The hand-off resolves every ARB program family on the main thread, so the
    # backend reads cached verdicts and never reads or hashes glprogs sources.
    require(function_body(backend, "void VK_Backend_PrepareThreadedFrame("), "VK_ResolveMaterialProgramFamilies();",
            "the threaded hand-off resolves ARB program families on the main thread")
    for signature in ("vkMaterialProgramFamily_t R_GetARBProgramFamily(", "bool R_IsARBProgramValid("):
        lookup = function_body(backend, signature)
        require(lookup, "VK_MaterialProgramVerdict(", f"{signature} reads the cached verdict")
        if "VK_MaterialPrograms_NativeARBFamily(" in lookup or "VK_MaterialPrograms_ARBTranslatable(" in lookup:
            raise AssertionError(f"{signature} must not resolve program sources on every lookup")
    require_sync(backend, "bool GLimp_SetScreenParms(", "screen parameters")
    require_sync(backend, "bool idRenderTexture::Resize(", "render textures")
    image = read(RENDERER / "Vulkan" / "vk_Image.cpp")
    for signature in ("void idImage::PurgeImage(", "void idImage::AllocImage(", "void idImage::SubImageUpload(",
                      "void idImage::SetTexParameters(", "void idImage::Resize("):
        require_sync(image, signature, "images")
    device = read(RENDERER / "Vulkan" / "VulkanDevice.cpp")
    for signature in ("bool VK_Device_RecreateSwapchain(", "bool VK_Device_RecoverSurface("):
        recovery = function_body(device, signature)
        require_order(recovery, "R_RenderThread_OnRenderThread()", "vkDeviceWaitIdle(",
                      "the worker defers recovery without window calls or device teardown")
        require(recovery, "vkThreadedRecreatePending = true;", "deferred recovery receipt")
    for signature in ("void VK_Device_WaitUploadBatch(", "void VK_Device_FlushUploadBatch(",
                      "bool VK_Device_BatchedUpload(", "void VK_Device_DeferDestroy(",
                      "void VK_Device_WaitIdleForTiming(", "bool VK_Device_RecreateSwapchain("):
        require_sync(device, signature, "the queue, command pool and upload batch")
    executor = read(RENDERER / "Vulkan" / "vk_GuiExecutor.cpp")
    for signature in ("bool VK_GuiExecutor_BeginFrame( void ) {", "bool VK_Exec_SetRenderTarget( idRenderTexture",
                      "bool VK_GuiExecutor_ReadPixels(", "bool VK_GuiExecutor_EndFrameAndPresent( void ) {"):
        require_sync(executor, signature, "main-thread recording")
    manager = read(RENDERER / "ImageManager.cpp")
    for signature in ("idImage *idImageManager::ImageFromFunction(",
                      "idImage\t*idImageManager::GetImageWithParameters(",
                      "idImage\t*idImageManager::ImageFromFile(",
                      "idImage *idImageManager::ImageHandleDeferred(",
                      "idImage * idImageManager::ScratchImage("):
        require_sync(manager, signature, "registry access joins backend scratch creation")
    require_order(function_body(manager, "idImage *idImageManager::GetImage("),
                  "registryLock( imageRegistryMutex )", "imageHash.First(", "name-only registry lookup is locked")
    require_order(function_body(manager, "idImage *idImageManager::AllocImage("),
                  'R_RenderThread_Sync( "image" )', "registryLock( imageRegistryMutex )", "never join while holding the registry lock")
    check_registry_lock_scopes(manager)
    image_load = read(RENDERER / "Image_load.cpp")
    for signature in ("void idImage::ActuallyLoadImage(", "void idImage::SetSamplerState("):
        require_sync(image_load, signature, "content barriers precede shared-image mutation")
    require_sync(read(RENDERER / "Material.cpp"), "void idMaterial::FreeData(", "material lifetime")
    cvars = read(ROOT / "src/framework/CVarSystem.cpp")
    for signature in ("void idInternalCVar::Set(", "void idInternalCVar::Reset("):
        require_order(function_body(cvars, signature), "R_RendererModule_SyncConfiguration();",
                      "CVar_AssignString(", "renderer settings retire their reader before mutation")
    require(function_body(read(RENDERER / "RendererGLModule.cpp"), "static void RGM_SyncConfiguration("),
            'R_RenderThread_Sync( "renderer configuration" );', "module configuration barrier")
    require(read(RENDERER / "RenderModuleAPI.h"), "(*SyncConfiguration)(void)", "configuration export")
    local = read(RENDERER / "tr_local.h")
    require(local, "ID_INLINE void	R_RenderThread_Sync( const char * ) {}", "other modules run the backend inline")


def check_console() -> None:
    common = read(ROOT / "src" / "framework" / "Common.cpp")
    vprintf = function_body(common, "void idCommonLocal::VPrintf(")
    require_order(vprintf, "Common_QueueOffMainThread( false, msg )", "console->Print( msg );",
                  "prints from the render thread queue for the main thread")
    require(function_body(common, "void idCommonLocal::Warning("), "Common_QueueOffMainThread( true, msg )",
            "warnings from the render thread queue for the main thread")
    error = function_body(common, "void idCommonLocal::Error(")
    require_order(error, "throw idException( msg );", "com_refreshOnPrint = false;",
                  "an error off the main thread unwinds before touching main-thread state")


def check_idle_entries() -> None:
    # The engine clears the VR frame on every frame without a headset. An
    # unconditional join there removed all overlap in modes 1 and 2 from
    # 6 to 23 November; a real frame, or one releasing images, still joins.
    vr = function_body(read(RENDERER / "RenderSystem_vr.cpp"), "void idRenderSystemLocal::SetVRFrame(")
    require_order(vr, "if ( !vrFrame.active && ( frame == NULL || ( !frame->active && !frame->releaseImages ) ) ) {",
                  'R_RenderThread_Sync( "vr frame" );',
                  "clearing an already clear VR frame returns before the render-thread join")
    require_order(vr, 'R_RenderThread_Sync( "vr frame" );', "memset( &vrFrame, 0, sizeof( vrFrame ) );",
                  "a VR frame change still joins before the backend's frame state changes")


def check_backend_image_loads() -> None:
    # Only front-end overlap (mode 2) stops the render thread loading images:
    # R_PrepareRenderFrameResources materialises them on the main thread before
    # that hand-off and runs for no other frame. Mode 1 lost its light-grid
    # lighting when EnsureLightGridAreaImages skipped the load on any render
    # thread (7 to 12 December 2026).
    gate = "if ( R_RenderThread_OnRenderThread() && R_RenderThread_FrontEndMayOverlap() ) {"
    grid = read(RENDERER / "RenderWorld_lightgrid.cpp")
    for signature in ("bool idRenderWorldLocal::EnsureLightGridAreaImages(",
                      "bool idRenderWorldLocal::AnyLightGridAvailable("):
        require(function_body(grid, signature), gate, f"{signature} defers to the main thread only during overlap")
    require(function_body(read(RENDERER / "Image_load.cpp"), "void idImage::ActuallyLoadImage("), gate,
            "a backend image load defers to the main thread only during overlap")
    issue = function_body(read(RENDERER / "RenderSystem.cpp"), "static bool R_IssueRenderCommandsOnRenderThread(")
    require_order(issue, "if ( R_RenderThread_OverlapRequested() ) R_PrepareRenderFrameResources(",
                  "if ( !R_RenderThread_Begin(", "overlapped frames materialise their images before the hand-off")


def main() -> int:
    check_thread()
    check_frame()
    check_upload_shutdown_admission()
    check_gles3_upload_policy()
    check_upload_frame_isolation()
    check_multiple_backend_batches_share_frame_fence()
    check_gpu_skinning_persistent_queue()
    check_persistent_save_preview_readback()
    check_world()
    check_vulkan()
    check_console()
    check_idle_entries()
    check_backend_image_loads()
    print("renderer_render_thread_contract: ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
