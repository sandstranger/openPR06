#include "tr_local.h"
#include "SavePreviewCapture.h"

#include <atomic>
#include <cstdlib>
#include "RendererUpload.h"

#ifndef OPENQ4_RENDERER_VK_MODULE
/*
====================
Save preview

A checkpoint's thumbnail: ordinarily the presented frame is read into a pixel
pack buffer at the swap and mapped three swaps later. With GLES persistent
uploads active, the preview is read directly to CPU memory instead: some mobile
drivers are fragile when a PBO is mapped while the upload ring has persistent
mappings. The direct readback may stall that one save, never normal gameplay.

Three frames: the swap chain holds no more than that in flight, the read is
done long before; were it not, the map waits for it there, once.

The state is the hand-off between the two threads (compare and swap where both
move it): 0 idle, 1 requested (the game), 2 read queued, 3 mapped (the game
reads the bytes), 4 released by the game (the backend unmaps and deletes),
-1 failed (nothing of it left).
====================
*/
enum {
	SAVE_PREVIEW_FAILED = -1,
	SAVE_PREVIEW_IDLE = 0,
	SAVE_PREVIEW_REQUESTED = 1,
	SAVE_PREVIEW_QUEUED = 2,
	SAVE_PREVIEW_MAPPED = 3,
	SAVE_PREVIEW_RELEASED = 4
};
static const int SAVE_PREVIEW_MAP_DELAY = 3;	// swaps from the read to the map

static std::atomic<int> savePreviewState( SAVE_PREVIEW_IDLE );
// the backend's alone, but for the bytes and their size, published by the store of SAVE_PREVIEW_MAPPED
static GLuint savePreviewBuffer = 0;
static bool savePreviewBufferMapped = false;
static byte *savePreviewCpuPixels = NULL;
static const byte *savePreviewMapped = NULL;
static int savePreviewWidth = 0;
static int savePreviewHeight = 0;
static int savePreviewContextGeneration = -1;
static int savePreviewSwaps = 0;			// swaps the backend served
static int savePreviewQueuedSwap = 0;

bool RB_RequestSavePreview() {
	if ( !glConfig.isInitialized || r_frontBuffer.GetBool() ||
		glGenBuffersARB == NULL || glBindBufferARB == NULL || glBufferDataARB == NULL || glDeleteBuffersARB == NULL ||
		glMapBufferRange == NULL || glUnmapBufferARB == NULL || glGetBufferParameterivARB == NULL ) return false;
	int idle = SAVE_PREVIEW_IDLE;
	return savePreviewState.compare_exchange_strong( idle, SAVE_PREVIEW_REQUESTED );
}

// the backend: the buffer and its mapping gone (names of a lost context forgotten without GL)
static void RB_DeleteSavePreviewBuffer() {
	const bool contextAlive = glConfig.isInitialized && savePreviewContextGeneration == tr.glContextGeneration;
	if ( savePreviewBuffer != 0 && contextAlive ) {
		if ( savePreviewBufferMapped ) {
			glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, savePreviewBuffer );
			glUnmapBufferARB( GL_PIXEL_PACK_BUFFER_ARB );
			glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, 0 );
		}
		glDeleteBuffersARB( 1, &savePreviewBuffer );
	}
	savePreviewBuffer = 0;
	savePreviewBufferMapped = false;
	std::free( savePreviewCpuPixels );
	savePreviewCpuPixels = NULL;
	savePreviewMapped = NULL;
	savePreviewContextGeneration = -1;
}

// the backend: what the game let go of since the last swap, and the map of a read old enough
static void RB_ServiceSavePreview() {
	savePreviewSwaps++;
	int state = savePreviewState.load( std::memory_order_acquire );
	if ( state == SAVE_PREVIEW_RELEASED ) {
		RB_DeleteSavePreviewBuffer();
		savePreviewState.store( SAVE_PREVIEW_IDLE, std::memory_order_release );
		return;
	}
	if ( state != SAVE_PREVIEW_QUEUED ) {
		return;
	}
	if ( !glConfig.isInitialized || savePreviewContextGeneration != tr.glContextGeneration ) {
		// the context the read was made in is gone, and its buffer with it
		RB_DeleteSavePreviewBuffer();
		if ( !savePreviewState.compare_exchange_strong( state, SAVE_PREVIEW_FAILED ) ) {
			savePreviewState.store( SAVE_PREVIEW_IDLE, std::memory_order_release );	// released meanwhile
		}
		return;
	}
	if ( savePreviewSwaps - savePreviewQueuedSwap < SAVE_PREVIEW_MAP_DELAY ) {
		return;
	}
	glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, savePreviewBuffer );
	savePreviewMapped = static_cast<const byte *>( glMapBufferRange( GL_PIXEL_PACK_BUFFER_ARB, 0,
		(GLsizeiptrARB)( (int64)savePreviewWidth * savePreviewHeight * 4 ), GL_MAP_READ_BIT ) );
	glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, 0 );
	savePreviewBufferMapped = savePreviewMapped != NULL;
	if ( savePreviewMapped == NULL ) {
		RB_DeleteSavePreviewBuffer();
	}
	const int next = savePreviewMapped != NULL ? SAVE_PREVIEW_MAPPED : SAVE_PREVIEW_FAILED;
	if ( !savePreviewState.compare_exchange_strong( state, next, std::memory_order_acq_rel ) ) {
		// the game let it go meanwhile: gone now
		RB_DeleteSavePreviewBuffer();
		savePreviewState.store( SAVE_PREVIEW_IDLE, std::memory_order_release );
	}
}

#if defined( OPENQ4_RENDERER_GLES_MODULE )
/*
====================
RB_QueueSavePreviewReadCpu

The persistent upload ring keeps several GL buffers mapped for the lifetime of
the renderer. Some mobile GLES drivers regress when the save-preview PBO is
mapped for reading alongside those persistent mappings. A save is infrequent,
so read this one image directly to client memory instead: glReadPixels performs
the necessary wait only for the save, and never opens a second buffer mapping.
*/
static bool RB_QueueSavePreviewReadCpu( GLuint framebuffer, int width, int height, int64 pixels ) {
	const size_t bytes = static_cast<size_t>( pixels ) * 4u;
	byte *readback = static_cast<byte *>( std::malloc( bytes ) );
	if ( readback == NULL ) {
		return false;
	}
	std::memset( readback, 0, bytes );

	GLint oldBuffer = 0, oldReadBuffer = 0, oldReadFramebuffer = 0;
	static const int NUM_PACK = 4;
	const GLenum packNames[NUM_PACK] = { GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS };
	GLint oldPack[NUM_PACK];
	for ( int i = 0; i < NUM_PACK; ++i ) glGetIntegerv( packNames[i], &oldPack[i] );
	glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &oldBuffer );
	if ( glBindFramebuffer != NULL ) {
		glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &oldReadFramebuffer );
	}

	// A non-null pointer is a client pointer only with no pixel-pack buffer bound.
	glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, 0 );
	for ( int i = 0; i < NUM_PACK; ++i ) glPixelStorei( packNames[i], i == 0 ? 1 : 0 );
	const bool target = framebuffer != 0;
	if ( glBindFramebuffer != NULL ) {
		glBindFramebuffer( GL_READ_FRAMEBUFFER, framebuffer );
	}
	glGetIntegerv( GL_READ_BUFFER, &oldReadBuffer );
	glReadBuffer( target ? GL_COLOR_ATTACHMENT0 : GL_BACK );
	glReadPixels( 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, readback );
	glReadBuffer( oldReadBuffer );
	if ( glBindFramebuffer != NULL ) {
		glBindFramebuffer( GL_READ_FRAMEBUFFER, static_cast<GLuint>( oldReadFramebuffer ) );
	}
	for ( int i = 0; i < NUM_PACK; ++i ) glPixelStorei( packNames[i], oldPack[i] );
	glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, static_cast<GLuint>( oldBuffer ) );

	savePreviewCpuPixels = readback;
	savePreviewMapped = readback;
	savePreviewBufferMapped = false;
	savePreviewContextGeneration = tr.glContextGeneration;
	int requested = SAVE_PREVIEW_REQUESTED;
	if ( !savePreviewState.compare_exchange_strong( requested, SAVE_PREVIEW_MAPPED,
			std::memory_order_acq_rel ) ) {
		RB_DeleteSavePreviewBuffer();
		return false;
	}
	return true;
}
#endif

// Queues the read of a requested preview: the window's back buffer as it is
// bound for the swap (framebuffer 0 here), or a VR eye target's colour.
static void RB_QueueSavePreviewRead( GLuint framebuffer, int width, int height ) {
	if ( savePreviewState.load( std::memory_order_acquire ) != SAVE_PREVIEW_REQUESTED || tr.takingScreenshot
			|| !glConfig.isInitialized ) return;
	const int64 pixels = (int64)width * height;
	bool queued = false;
	if ( width > 0 && height > 0 && pixels <= 33554432 ) {
		savePreviewWidth = width;
		savePreviewHeight = height;
#if defined( OPENQ4_RENDERER_GLES_MODULE )
		if ( R_RendererUpload_Stats().persistentMapped ) {
			// A checkpoint is the only time this synchronous readback is needed.
			// Avoid mapping a PBO while the upload ring has persistent mappings.
			if ( RB_QueueSavePreviewReadCpu( framebuffer, width, height, pixels ) ) {
				return;
			}
			int requested = SAVE_PREVIEW_REQUESTED;
			savePreviewState.compare_exchange_strong( requested, SAVE_PREVIEW_FAILED,
					std::memory_order_acq_rel );
			return;
		}
#endif
		GLint oldBuffer = 0, oldReadBuffer = 0, oldReadFramebuffer = 0;
#if defined( OPENQ4_RENDERER_GLES_MODULE )
		static const int NUM_PACK = 4;
		const GLenum packNames[NUM_PACK] = { GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS };
#else
		static const int NUM_PACK = 6;
		const GLenum packNames[NUM_PACK] = { GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS, GL_PACK_SWAP_BYTES, GL_PACK_LSB_FIRST };
#endif
		GLint oldPack[NUM_PACK];
		for ( int i = 0; i < NUM_PACK; ++i ) glGetIntegerv( packNames[i], &oldPack[i] );
		glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &oldBuffer );
		if ( glBindFramebuffer != NULL ) {
			glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &oldReadFramebuffer );
		}
		glGenBuffersARB( 1, &savePreviewBuffer );
		if ( savePreviewBuffer != 0 ) {
			savePreviewContextGeneration = tr.glContextGeneration;
			glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, savePreviewBuffer );
			glBufferDataARB( GL_PIXEL_PACK_BUFFER_ARB, (GLsizeiptrARB)( pixels * 4 ), NULL, GL_STREAM_READ_ARB );
			GLint allocated = 0;
			glGetBufferParameterivARB( GL_PIXEL_PACK_BUFFER_ARB, GL_BUFFER_SIZE, &allocated );
			if ( allocated == pixels * 4 ) {
				for ( int i = 0; i < NUM_PACK; ++i ) glPixelStorei( packNames[i], i == 0 ? 1 : 0 );
				const bool target = framebuffer != 0;
				if ( glBindFramebuffer != NULL ) {
					glBindFramebuffer( GL_READ_FRAMEBUFFER, framebuffer );
				}
				// the read buffer is per framebuffer: read the one bound now, put it back
				glGetIntegerv( GL_READ_BUFFER, &oldReadBuffer );
				glReadBuffer( target ? GL_COLOR_ATTACHMENT0 : GL_BACK );
				glReadPixels( 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
				glReadBuffer( oldReadBuffer );
				if ( glBindFramebuffer != NULL ) {
					glBindFramebuffer( GL_READ_FRAMEBUFFER, (GLuint)oldReadFramebuffer );
				}
				for ( int i = 0; i < NUM_PACK; ++i ) glPixelStorei( packNames[i], oldPack[i] );
				queued = true;
			}
			glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, oldBuffer );
		}
	}
	if ( !queued ) {
		RB_DeleteSavePreviewBuffer();
	}
	savePreviewQueuedSwap = savePreviewSwaps;
	int requested = SAVE_PREVIEW_REQUESTED;
	if ( !savePreviewState.compare_exchange_strong( requested, queued ? SAVE_PREVIEW_QUEUED : SAVE_PREVIEW_FAILED,
			std::memory_order_acq_rel ) ) {
		// cancelled meanwhile
		RB_DeleteSavePreviewBuffer();
	}
}

void RB_QueueSavePreview() {
	RB_ServiceSavePreview();
	RB_QueueSavePreviewRead( 0, glConfig.vidWidth, glConfig.vidHeight );
}

void RB_QueueSavePreviewFromFramebuffer( unsigned int framebuffer, int width, int height ) {
	if ( framebuffer != 0 ) {
		RB_QueueSavePreviewRead( (GLuint)framebuffer, width, height );
	}
}

// the game's thread: no GL, no wait
int RB_PollSavePreview( const byte *&pixels, int &width, int &height, bool &topDown, bool &bgra ) {
	const int state = savePreviewState.load( std::memory_order_acquire );
	if ( state == SAVE_PREVIEW_REQUESTED || state == SAVE_PREVIEW_QUEUED ) return 0;
	if ( state != SAVE_PREVIEW_MAPPED || savePreviewMapped == NULL ) return -1;
	pixels = savePreviewMapped;
	width = savePreviewWidth;
	height = savePreviewHeight;
	topDown = bgra = false;
	return 1;
}

// the game's thread: no GL, the backend unmaps and deletes at its next swap
void RB_ReleaseSavePreview() {
	for ( ;; ) {
		int state = savePreviewState.load( std::memory_order_acquire );
		int next;
		switch ( state ) {
			case SAVE_PREVIEW_QUEUED:
			case SAVE_PREVIEW_MAPPED:
				next = SAVE_PREVIEW_RELEASED;
				break;
			case SAVE_PREVIEW_REQUESTED:
			case SAVE_PREVIEW_FAILED:
				next = SAVE_PREVIEW_IDLE;	// nothing of it made, or nothing left
				break;
			default:
				return;		// idle, or released already
		}
		if ( savePreviewState.compare_exchange_strong( state, next, std::memory_order_acq_rel ) ) {
			return;
		}
	}
}

/*
====================
Video capture ring

Four pixel-pack buffers, reused while the size holds: a 60 Hz capture keeps
about three frames in flight, so the read of a frame is mapped two or three
frames after it was queued, when the GPU has long finished it.
====================
*/
static const int RB_VIDEO_RING = 4;
static struct {
	GLuint buffer;
	GLsync fence;
	int64 allocated;
	int width, height;
	int64 tag;
	const byte *mapped;
	int state;	// 0 free, 1 queued, 2 mapped
} videoSlots[ RB_VIDEO_RING ];
static int videoHead = 0;
static int videoCount = 0;
static bool videoRequested = false;
static int64 videoRequestTag = 0;
static int videoContextGeneration = -1;

static bool RB_VideoCaptureSupported() {
	return glConfig.isInitialized && !r_frontBuffer.GetBool() &&
		glGenBuffersARB != NULL && glBindBufferARB != NULL && glBufferDataARB != NULL && glDeleteBuffersARB != NULL &&
		glFenceSync != NULL && glClientWaitSync != NULL && glDeleteSync != NULL &&
		glMapBufferRange != NULL && glUnmapBufferARB != NULL &&
		glGetBufferParameterivARB != NULL;
}

bool RB_RequestVideoFrame( int64 tag ) {
	if ( !RB_VideoCaptureSupported() ) return false;
	if ( videoRequested ) {
		// the frame asked for earlier was never presented: this one replaces it
		videoRequestTag = tag;
		return true;
	}
	if ( videoCount >= RB_VIDEO_RING ) return false;
	videoRequested = true;
	videoRequestTag = tag;
	return true;
}

void RB_QueueVideoFrame() {
	if ( !videoRequested || tr.takingScreenshot || videoCount >= RB_VIDEO_RING || !RB_VideoCaptureSupported() ) return;
	videoRequested = false;
	if ( videoContextGeneration != tr.glContextGeneration ) {
		// Stale buffer names from a destroyed context must be forgotten, not reused.
		for ( int i = 0; i < RB_VIDEO_RING; ++i ) {
			videoSlots[i].buffer = 0;
			videoSlots[i].fence = NULL;
			videoSlots[i].allocated = 0;
			videoSlots[i].mapped = NULL;
			videoSlots[i].state = 0;
		}
		videoHead = videoCount = 0;
		videoContextGeneration = tr.glContextGeneration;
	}
	const int width = glConfig.vidWidth;
	const int height = glConfig.vidHeight;
	const int64 bytes = (int64)width * height * 4;
	if ( width <= 0 || height <= 0 || bytes > 33554432LL * 4 ) return;
	const int index = ( videoHead + videoCount ) % RB_VIDEO_RING;
	GLint oldBuffer = 0, oldReadBuffer = 0, oldReadFramebuffer = 0;
#if defined( OPENQ4_RENDERER_GLES_MODULE )
	static const int NUM_PACK = 4;
	const GLenum packNames[NUM_PACK] = { GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS };
#else
	static const int NUM_PACK = 6;
	const GLenum packNames[NUM_PACK] = { GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS, GL_PACK_SWAP_BYTES, GL_PACK_LSB_FIRST };
#endif
	GLint oldPack[NUM_PACK];
	for ( int i = 0; i < NUM_PACK; ++i ) glGetIntegerv( packNames[i], &oldPack[i] );
	glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &oldBuffer );
	if ( glBindFramebuffer != NULL ) {
		glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &oldReadFramebuffer );
	}
	if ( videoSlots[index].buffer == 0 ) {
		glGenBuffersARB( 1, &videoSlots[index].buffer );
		videoSlots[index].allocated = 0;
	}
	if ( videoSlots[index].buffer == 0 ) return;
	glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, videoSlots[index].buffer );
	if ( videoSlots[index].allocated != bytes ) {
		glBufferDataARB( GL_PIXEL_PACK_BUFFER_ARB, (GLsizeiptrARB)bytes, NULL, GL_STREAM_READ_ARB );
		GLint allocated = 0;
		glGetBufferParameterivARB( GL_PIXEL_PACK_BUFFER_ARB, GL_BUFFER_SIZE, &allocated );
		videoSlots[index].allocated = allocated;
		if ( allocated != bytes ) {
			glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, oldBuffer );
			return;
		}
	}
	for ( int i = 0; i < NUM_PACK; ++i ) glPixelStorei( packNames[i], i == 0 ? 1 : 0 );
	if ( glBindFramebuffer != NULL ) {
		glBindFramebuffer( GL_READ_FRAMEBUFFER, 0 );
	}
	// the window's back buffer, read as the swap has it bound
	glGetIntegerv( GL_READ_BUFFER, &oldReadBuffer );
	glReadBuffer( GL_BACK );
	glReadPixels( 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
	videoSlots[index].fence = glFenceSync( GL_SYNC_GPU_COMMANDS_COMPLETE, 0 );
	glReadBuffer( oldReadBuffer );
	if ( glBindFramebuffer != NULL ) {
		glBindFramebuffer( GL_READ_FRAMEBUFFER, (GLuint)oldReadFramebuffer );
	}
	glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, oldBuffer );
	for ( int i = 0; i < NUM_PACK; ++i ) glPixelStorei( packNames[i], oldPack[i] );
	if ( videoSlots[index].fence == NULL ) return;
	videoSlots[index].width = width;
	videoSlots[index].height = height;
	videoSlots[index].tag = videoRequestTag;
	videoSlots[index].state = 1;
	videoCount++;
}

int RB_PollVideoFrame( renderVideoFrame_t &frame, bool wait ) {
	if ( videoCount == 0 ) return -1;
	const int index = videoHead;
	if ( videoSlots[index].state == 1 ) {
		const GLenum result = glClientWaitSync( videoSlots[index].fence, wait ? GL_SYNC_FLUSH_COMMANDS_BIT : 0,
			wait ? (GLuint64)2000000000ULL : 0 );
		if ( result == GL_TIMEOUT_EXPIRED ) return wait ? -1 : 0;
		if ( result != GL_ALREADY_SIGNALED && result != GL_CONDITION_SATISFIED ) {
			RB_ReleaseVideoFrame();
			return -1;
		}
		GLint oldBuffer = 0;
		glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &oldBuffer );
		glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, videoSlots[index].buffer );
		frame.pixels = static_cast<const byte *>( glMapBufferRange( GL_PIXEL_PACK_BUFFER_ARB, 0,
			(GLsizeiptrARB)( (int64)videoSlots[index].width * videoSlots[index].height * 4 ), GL_MAP_READ_BIT ) );
		glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, oldBuffer );
		if ( frame.pixels == NULL ) {
			RB_ReleaseVideoFrame();
			return -1;
		}
		videoSlots[index].mapped = frame.pixels;
		videoSlots[index].state = 2;
	} else {
		frame.pixels = videoSlots[index].mapped;
	}
	frame.width = videoSlots[index].width;
	frame.height = videoSlots[index].height;
	frame.tag = videoSlots[index].tag;
	frame.topDown = frame.bgra = false;
	return 1;
}

void RB_ReleaseVideoFrame() {
	if ( videoCount == 0 ) return;
	const int index = videoHead;
	const bool contextAlive = glConfig.isInitialized && videoContextGeneration == tr.glContextGeneration;
	if ( videoSlots[index].state == 2 && contextAlive && glBindBufferARB != NULL && glUnmapBufferARB != NULL ) {
		GLint oldBuffer = 0;
		glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &oldBuffer );
		glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, videoSlots[index].buffer );
		glUnmapBufferARB( GL_PIXEL_PACK_BUFFER_ARB );
		glBindBufferARB( GL_PIXEL_PACK_BUFFER_ARB, oldBuffer );
	}
	if ( videoSlots[index].fence != NULL && contextAlive && glDeleteSync != NULL ) glDeleteSync( videoSlots[index].fence );
	videoSlots[index].fence = NULL;
	videoSlots[index].mapped = NULL;
	videoSlots[index].state = 0;
	videoHead = ( videoHead + 1 ) % RB_VIDEO_RING;
	videoCount--;
}

void RB_ShutdownVideoCapture() {
	while ( videoCount > 0 ) RB_ReleaseVideoFrame();
	const bool contextAlive = glConfig.isInitialized && videoContextGeneration == tr.glContextGeneration;
	for ( int i = 0; i < RB_VIDEO_RING; ++i ) {
		if ( videoSlots[i].buffer != 0 && contextAlive && glDeleteBuffersARB != NULL ) {
			glDeleteBuffersARB( 1, &videoSlots[i].buffer );
		}
		videoSlots[i].buffer = 0;
		videoSlots[i].allocated = 0;
	}
	videoHead = videoCount = 0;
	videoRequested = false;
	videoContextGeneration = -1;
}
#endif
