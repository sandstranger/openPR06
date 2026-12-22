// Copyright (C) 2026 DarkMatter Productions
//

/*
===============================================================================

	OpenGL GPU animation adapter.

	The shared contract deliberately exposes no OpenGL object names.  This
	adapter uploads one immutable bind-pose stream, the exact four-weight stream,
	and the current joint palette into the renderer's bounded frame ring.  A
	compute dispatch writes a surface-owned idDrawVert cache, so every existing
	ambient, interaction, subview, view-model, and shadow-map draw keeps using
	the established vertex ABI.  Stencil volumes continue to use their CPU
	shadow cache and never enter this path.

	Where the front end stages its frame temps (RendererUpload.cpp: the tile
	renderer always, the OpenGL module with its render thread) there are no
	current joints in any buffer while it runs, and the context may be another
	thread's. A dispatch from there read whatever older frames had left in the
	stream: models tore apart. Those surfaces are queued instead, and the
	backend runs them all before the frame's first pass, so a tile based GPU
	has no compute between its passes either. The bind pose and the weights
	stay in static buffers, only the joints go up each frame, and the skinned
	vertexes land in the frame's own stream, next to the streamed ones.

===============================================================================
*/

#include "../tr_local.h"
#include "../GLStateCache.h"
#include "../GpuSkinning.h"
#include "../RendererUpload.h"
#if defined( OPR06_GLES3 )
#include "../GLES3/gles3_local.h"
#endif

#include <atomic>
#include <limits>
#include <mutex>
#include <vector>

namespace {

static const int GPU_SKINNING_GL_WORKGROUP_SIZE = 64;

struct gpuSkinningGLState_t {
	GLuint	program;
	GLint	sourceWordOffset;
	GLint	skinWordOffset;
	GLint	jointWordOffset;
	GLint	outputWordOffset;
	GLint	vertexCount;
	GLint	jointCount;
	bool	available;
	GLuint	jointBuffer;	// the queued surfaces' palettes, respecified for every run
};

static gpuSkinningGLState_t gpuSkinningGL;

// A model's bind pose and weights on the GPU, by the number the model gave them. The numbers are handed out in a row
// and a level's meshes are built together, so the table is indexed by them directly; two models that do meet in an
// entry take turns in it. The entries stay put: the vertex cache clears the pointers when it purges the blocks.
struct gpuSkinningSource_t {
	uint32			id;
	int				numVerts;
	int				lastFrame;
	vertCache_t *	verts;
	vertCache_t *	skin;
};

static const int GPU_SKINNING_SOURCES = 1024;
static const int GPU_SKINNING_SOURCE_FRAMES = 3600;	// unused for so long: its buffers go
static gpuSkinningSource_t gpuSkinningSources[ GPU_SKINNING_SOURCES ];

struct gpuSkinningJob_t {
	GLuint	verts;
	GLuint	skin;
	GLuint	output;			// 0: cancelled
	int		outputOffset;	// bytes
	int		numVerts;
	int		numJoints;
	int		firstJoint;		// in the queue's palettes
};

struct gpuSkinningQueue_t {
	std::vector<gpuSkinningJob_t>	jobs;
	std::vector<float>				joints;
};

// A queue for each slot of the frame stream, whose surfaces live as long as the slot's frame, and one for the surfaces
// with a static block: those outlive the frame that queued them, so the next one the backend runs skins them even if
// theirs is never drawn. Allocated once and never freed: nothing here may run a destructor at exit while the render
// thread lives.
static const int GPU_SKINNING_FRAME_QUEUES = 8;		// RENDERER_UPLOAD_MAX_FRAME_BUFFERS
static const int GPU_SKINNING_STATIC_QUEUE = GPU_SKINNING_FRAME_QUEUES;
struct gpuSkinningQueues_t {
	std::mutex				mutex;
	std::atomic<int>		numJobs{ 0 };
	gpuSkinningQueue_t		queues[ GPU_SKINNING_FRAME_QUEUES + 1 ];
	gpuSkinningQueue_t		running;	// the backend's
};

static gpuSkinningQueues_t &R_GpuSkinningGL_Queues( void ) {
	static gpuSkinningQueues_t *queues = new gpuSkinningQueues_t;
	return *queues;
}

static GLuint R_GpuSkinningGL_CompileShader( const char *source, bool esProfile ) {
	if ( glCreateShader == NULL || glShaderSource == NULL || glCompileShader == NULL
			|| glGetShaderiv == NULL || glDeleteShader == NULL ) {
		return 0;
	}

	GLuint shader = glCreateShader( GL_COMPUTE_SHADER );
	if ( shader == 0 ) {
		return 0;
	}
	// The compute body uses the common GL 4.3 / ES 3.1 feature set. Select the
	// language from the actual context, including explicit ES float precision.
	const char *sources[] = {
		esProfile ? "#version 310 es\nprecision highp float;\nprecision highp int;\n" : "#version 430\n",
		source
	};
	glShaderSource( shader, 2, sources, NULL );
	glCompileShader( shader );

	GLint compiled = GL_FALSE;
	glGetShaderiv( shader, GL_COMPILE_STATUS, &compiled );
	if ( compiled != GL_TRUE ) {
		char log[2048];
		memset( log, 0, sizeof( log ) );
		if ( glGetShaderInfoLog != NULL ) {
			glGetShaderInfoLog( shader, sizeof( log ) - 1, NULL, log );
		}
		common->Warning( "GPU skinning: OpenGL compute shader compilation failed: %s", log );
		glDeleteShader( shader );
		return 0;
	}
	return shader;
}

static GLuint R_GpuSkinningGL_CreateProgram( bool esProfile ) {
	static const char *computeSource =
		"layout(local_size_x = 64) in;\n"
		"layout(std430, binding = 0) readonly buffer SourceWords { uint words[]; } sourceData;\n"
		"layout(std430, binding = 1) readonly buffer SkinWords { uint words[]; } skinData;\n"
		"layout(std430, binding = 2) readonly buffer JointWords { uint words[]; } jointData;\n"
		"layout(std430, binding = 3) writeonly buffer OutputWords { uint words[]; } outputData;\n"
		"uniform uint uSourceWordOffset;\n"
		"uniform uint uSkinWordOffset;\n"
		"uniform uint uJointWordOffset;\n"
		"uniform uint uOutputWordOffset;\n"
		"uniform uint uVertexCount;\n"
		"uniform uint uJointCount;\n"
		"vec4 LoadJointRow(uint jointIndex, uint row) {\n"
		"  uint base = uJointWordOffset + jointIndex * 12u + row * 4u;\n"
		"  return vec4(uintBitsToFloat(jointData.words[base + 0u]),\n"
		"              uintBitsToFloat(jointData.words[base + 1u]),\n"
		"              uintBitsToFloat(jointData.words[base + 2u]),\n"
		"              uintBitsToFloat(jointData.words[base + 3u]));\n"
		"}\n"
		"vec3 TransformBasis(vec4 row0, vec4 row1, vec4 row2, vec3 value, float w) {\n"
		"  vec4 source = vec4(value, w);\n"
		"  return vec3(dot(row0, source), dot(row1, source), dot(row2, source));\n"
		"}\n"
		"void StoreVec3(uint base, uint member, vec3 value) {\n"
		"  outputData.words[base + member + 0u] = floatBitsToUint(value.x);\n"
		"  outputData.words[base + member + 1u] = floatBitsToUint(value.y);\n"
		"  outputData.words[base + member + 2u] = floatBitsToUint(value.z);\n"
		"}\n"
		"void main() {\n"
		"  uint vertex = gl_GlobalInvocationID.x;\n"
		"  if (vertex >= uVertexCount) { return; }\n"
		"  uint sourceBase = uSourceWordOffset + vertex * 16u;\n"
		"  uint outputBase = uOutputWordOffset + vertex * 16u;\n"
		"  outputData.words[outputBase + 3u] = sourceData.words[sourceBase + 3u];\n"
		"  outputData.words[outputBase + 7u] = sourceData.words[sourceBase + 7u];\n"
		"  outputData.words[outputBase + 14u] = sourceData.words[sourceBase + 14u];\n"
		"  outputData.words[outputBase + 15u] = sourceData.words[sourceBase + 15u];\n"
		"  uint skinBase = uSkinWordOffset + vertex * 8u;\n"
		"  vec4 row0 = vec4(0.0);\n"
		"  vec4 row1 = vec4(0.0);\n"
		"  vec4 row2 = vec4(0.0);\n"
		"  for (uint influence = 0u; influence < 4u; ++influence) {\n"
		"    float weight = uintBitsToFloat(skinData.words[skinBase + 4u + influence]);\n"
		"    if (weight == 0.0) { continue; }\n"
		"    uint jointIndex = skinData.words[skinBase + influence];\n"
		"    if (jointIndex >= uJointCount) {\n"
		"      row0 = vec4(1.0, 0.0, 0.0, 0.0);\n"
		"      row1 = vec4(0.0, 1.0, 0.0, 0.0);\n"
		"      row2 = vec4(0.0, 0.0, 1.0, 0.0);\n"
		"      break;\n"
		"    }\n"
		"    row0 += LoadJointRow(jointIndex, 0u) * weight;\n"
		"    row1 += LoadJointRow(jointIndex, 1u) * weight;\n"
		"    row2 += LoadJointRow(jointIndex, 2u) * weight;\n"
		"  }\n"
		"  vec3 position = vec3(uintBitsToFloat(sourceData.words[sourceBase + 0u]),\n"
		"                       uintBitsToFloat(sourceData.words[sourceBase + 1u]),\n"
		"                       uintBitsToFloat(sourceData.words[sourceBase + 2u]));\n"
		"  vec3 normal = vec3(uintBitsToFloat(sourceData.words[sourceBase + 4u]),\n"
		"                     uintBitsToFloat(sourceData.words[sourceBase + 5u]),\n"
		"                     uintBitsToFloat(sourceData.words[sourceBase + 6u]));\n"
		"  vec3 tangent0 = vec3(uintBitsToFloat(sourceData.words[sourceBase + 8u]),\n"
		"                       uintBitsToFloat(sourceData.words[sourceBase + 9u]),\n"
		"                       uintBitsToFloat(sourceData.words[sourceBase + 10u]));\n"
		"  vec3 tangent1 = vec3(uintBitsToFloat(sourceData.words[sourceBase + 11u]),\n"
		"                       uintBitsToFloat(sourceData.words[sourceBase + 12u]),\n"
		"                       uintBitsToFloat(sourceData.words[sourceBase + 13u]));\n"
		"  StoreVec3(outputBase, 0u, TransformBasis(row0, row1, row2, position, 1.0));\n"
		"  StoreVec3(outputBase, 4u, TransformBasis(row0, row1, row2, normal, 0.0));\n"
		"  StoreVec3(outputBase, 8u, TransformBasis(row0, row1, row2, tangent0, 0.0));\n"
		"  StoreVec3(outputBase, 11u, TransformBasis(row0, row1, row2, tangent1, 0.0));\n"
		"}\n";

	if ( glCreateProgram == NULL || glAttachShader == NULL || glLinkProgram == NULL
			|| glGetProgramiv == NULL || glDeleteProgram == NULL ) {
		return 0;
	}

	GLuint shader = R_GpuSkinningGL_CompileShader( computeSource, esProfile );
	if ( shader == 0 ) {
		return 0;
	}
	GLuint program = glCreateProgram();
	if ( program == 0 ) {
		glDeleteShader( shader );
		return 0;
	}
	glAttachShader( program, shader );
	glLinkProgram( program );
	if ( glDetachShader != NULL ) {
		glDetachShader( program, shader );
	}
	glDeleteShader( shader );

	GLint linked = GL_FALSE;
	glGetProgramiv( program, GL_LINK_STATUS, &linked );
	if ( linked != GL_TRUE ) {
		char log[2048];
		memset( log, 0, sizeof( log ) );
		if ( glGetProgramInfoLog != NULL ) {
			glGetProgramInfoLog( program, sizeof( log ) - 1, NULL, log );
		}
		common->Warning( "GPU skinning: OpenGL compute program link failed: %s", log );
		glDeleteProgram( program );
		return 0;
	}
	return program;
}

static bool R_GpuSkinningGL_AllocationValid( const rendererUploadAllocation_t &allocation ) {
	return allocation.vbo != 0 && allocation.offset >= 0 && allocation.size > 0
			&& ( allocation.offset & 3 ) == 0;
}

static void R_GpuSkinningGL_FreeSource( gpuSkinningSource_t &source ) {
	if ( source.verts != NULL ) {
		vertexCache.Free( source.verts );
	}
	if ( source.skin != NULL ) {
		vertexCache.Free( source.skin );
	}
	memset( &source, 0, sizeof( source ) );
}

/*
====================
R_GpuSkinningGL_Source

The surface's bind pose and weights in static buffers, uploaded once for each
model. NULL when there is no memory for them.
====================
*/
static gpuSkinningSource_t *R_GpuSkinningGL_Source( uint32 id, const gpuSkinningSurface_t &surface ) {
	if ( id == 0 ) {
		return NULL;
	}
	// one old entry a frame: the models of the levels before do not stay
	static int sweep = 0;
	static int sweptFrame = 0;
	if ( sweptFrame != tr.frameCount ) {
		sweptFrame = tr.frameCount;
		sweep = ( sweep + 1 ) % GPU_SKINNING_SOURCES;
		gpuSkinningSource_t &old = gpuSkinningSources[ sweep ];
		if ( old.id != 0 && tr.frameCount - old.lastFrame > GPU_SKINNING_SOURCE_FRAMES ) {
			R_GpuSkinningGL_FreeSource( old );
		}
	}

	gpuSkinningSource_t &source = gpuSkinningSources[ id % GPU_SKINNING_SOURCES ];
	if ( source.id != id || source.numVerts < surface.numVerts || source.verts == NULL || source.skin == NULL ) {
		R_GpuSkinningGL_FreeSource( source );
		vertexCache.Alloc( const_cast<idDrawVert *>( surface.bindPoseVerts ),
				surface.numVerts * static_cast<int>( sizeof( idDrawVert ) ), &source.verts );
		vertexCache.Alloc( const_cast<gpuSkinningVertex_t *>( surface.skinVerts ),
				surface.numVerts * static_cast<int>( sizeof( gpuSkinningVertex_t ) ), &source.skin );
		if ( source.verts == NULL || source.skin == NULL || source.verts->vbo == 0 || source.skin->vbo == 0 ) {
			R_GpuSkinningGL_FreeSource( source );
			return NULL;
		}
		source.id = id;
		source.numVerts = surface.numVerts;
	}
	source.lastFrame = tr.frameCount;
	return &source;
}

/*
====================
R_GpuSkinningGL_QueueAmbientCache

The front end reserves a frame-slot output range and records the surface job.
The backend fills it before anything draws from it. No per-surface GL call is made.
====================
*/
static bool R_GpuSkinningGL_QueueAmbientCache( srfTriangles_t *tri, const gpuSkinningSurface_t &surface ) {
	if ( R_RenderThread_OnRenderThread() ) {
		// the frame's skinning has run by now
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_UNSUPPORTED_PASS );
		return false;
	}
	const gpuSkinningSource_t *source = R_GpuSkinningGL_Source( tri->gpuSkinningSourceId, surface );
	if ( source == NULL ) {
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_PALETTE_ALLOCATION );
		return false;
	}

	// the same lifetime as the CPU's vertexes (R_CreateAmbientCache); a packed surface's are the frame's always
	const int outputBytes = surface.numVerts * static_cast<int>( sizeof( idDrawVert ) );
	const bool packed = R_TriHasPrimBatchMesh( tri );
	int queueIndex = GPU_SKINNING_STATIC_QUEUE;
	if ( packed || R_DeformedSurfaceUsesFrameTemp( tri ) ) {
		tri->ambientCache = vertexCache.ReserveFrameTemp( outputBytes );
		if ( tri->ambientCache != NULL ) {
			queueIndex = R_RendererUpload_FrameBufferIndex();
		}
	}
	if ( tri->ambientCache == NULL && !packed ) {
		vertexCache.Alloc( NULL, outputBytes, &tri->ambientCache );
		if ( tri->ambientCache != NULL && tri->ambientCache->vbo == 0 ) {
			vertexCache.Free( tri->ambientCache );
			tri->ambientCache = NULL;
		}
	}
	if ( tri->ambientCache == NULL ) {
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_PALETTE_ALLOCATION );
		return false;
	}
	tri->tempAmbientCache = queueIndex != GPU_SKINNING_STATIC_QUEUE;
	tri->tempAmbientCacheFrame = tri->tempAmbientCache ? tr.frameCount : 0;

	gpuSkinningQueues_t &queued = R_GpuSkinningGL_Queues();
	std::lock_guard<std::mutex> lock( queued.mutex );
	gpuSkinningQueue_t &queue = queued.queues[ queueIndex ];
	gpuSkinningJob_t job;
	job.verts = source->verts->vbo;
	job.skin = source->skin->vbo;
	job.output = tri->ambientCache->vbo;
	job.outputOffset = tri->ambientCache->offset;
	job.numVerts = surface.numVerts;
	job.numJoints = surface.palette.numJoints;
	job.firstJoint = static_cast<int>( queue.joints.size() ) / GPU_SKINNING_JOINT_FLOATS;
	queue.jobs.push_back( job );
	queue.joints.insert( queue.joints.end(), surface.palette.matrices,
			surface.palette.matrices + surface.palette.numJoints * GPU_SKINNING_JOINT_FLOATS );
	queued.numJobs.fetch_add( 1, std::memory_order_relaxed );
	return true;
}

} // namespace

/*
====================
R_GpuSkinningGL_TakeQueued

The backend of the frame owning that slot, before it applies deferred static
buffers. Persistent and CPU-staged slots both queue here.
====================
*/
bool R_GpuSkinningGL_TakeQueued( int frameBufferIndex ) {
	gpuSkinningQueues_t &queued = R_GpuSkinningGL_Queues();
	if ( queued.numJobs.load( std::memory_order_relaxed ) == 0 ) {
		return false;
	}
	gpuSkinningQueue_t &running = queued.running;
	running.jobs.clear();
	running.joints.clear();
	std::lock_guard<std::mutex> lock( queued.mutex );
	if ( frameBufferIndex >= 0 && frameBufferIndex < GPU_SKINNING_FRAME_QUEUES ) {
		std::swap( running.jobs, queued.queues[ frameBufferIndex ].jobs );
		std::swap( running.joints, queued.queues[ frameBufferIndex ].joints );
	}
	gpuSkinningQueue_t &lasting = queued.queues[ GPU_SKINNING_STATIC_QUEUE ];
	const int firstJoint = static_cast<int>( running.joints.size() ) / GPU_SKINNING_JOINT_FLOATS;
	for ( gpuSkinningJob_t job : lasting.jobs ) {
		job.firstJoint += firstJoint;
		running.jobs.push_back( job );
	}
	running.joints.insert( running.joints.end(), lasting.joints.begin(), lasting.joints.end() );
	lasting.jobs.clear();
	lasting.joints.clear();
	queued.numJobs.fetch_sub( static_cast<int>( running.jobs.size() ), std::memory_order_relaxed );
	return !running.jobs.empty();
}

/*
====================
R_GpuSkinningGL_RunQueued

With the context, after the buffers the jobs name have their storage and
before the frame's first pass: one upload of all the palettes, one program,
one barrier.
====================
*/
void R_GpuSkinningGL_RunQueued( void ) {
	gpuSkinningQueue_t &running = R_GpuSkinningGL_Queues().running;
	if ( !gpuSkinningGL.available || running.jobs.empty() ) {
		return;
	}
	const int jointBytes = static_cast<int>( running.joints.size() * sizeof( float ) );
#if defined( OPR06_GLES3 )
	R_GLES3_UnbindProgram();	// the tile renderer keeps track of its own
	// the palettes in the backend's storage stream (persistently mapped, flushed explicitly): no glBufferData a frame
	GLuint jointStream = 0;
	const int jointOffset = R_GLES3_StreamStorage( running.joints.data(), jointBytes, jointStream );
	if ( jointOffset >= 0 ) {
		glBindBufferRange( GL_SHADER_STORAGE_BUFFER, 2, jointStream, jointOffset, jointBytes );
	} else
#endif
	{
		glBindBuffer( GL_SHADER_STORAGE_BUFFER, gpuSkinningGL.jointBuffer );
		glBufferData( GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>( jointBytes ), running.joints.data(), GL_STREAM_DRAW );
		glBindBufferBase( GL_SHADER_STORAGE_BUFFER, 2, gpuSkinningGL.jointBuffer );
	}
	glUseProgram( gpuSkinningGL.program );
	glUniform1ui( gpuSkinningGL.sourceWordOffset, 0 );
	glUniform1ui( gpuSkinningGL.skinWordOffset, 0 );
	GLuint verts = 0, skin = 0, output = 0;
	for ( const gpuSkinningJob_t &job : running.jobs ) {
		if ( job.output == 0 ) {
			continue;
		}
		if ( job.verts != verts ) {
			verts = job.verts;
			glBindBufferBase( GL_SHADER_STORAGE_BUFFER, 0, verts );
		}
		if ( job.skin != skin ) {
			skin = job.skin;
			glBindBufferBase( GL_SHADER_STORAGE_BUFFER, 1, skin );
		}
		if ( job.output != output ) {
			output = job.output;
			glBindBufferBase( GL_SHADER_STORAGE_BUFFER, 3, output );
		}
		glUniform1ui( gpuSkinningGL.jointWordOffset, static_cast<GLuint>( job.firstJoint * GPU_SKINNING_JOINT_FLOATS ) );
		glUniform1ui( gpuSkinningGL.outputWordOffset, static_cast<GLuint>( job.outputOffset / 4 ) );
		glUniform1ui( gpuSkinningGL.vertexCount, static_cast<GLuint>( job.numVerts ) );
		glUniform1ui( gpuSkinningGL.jointCount, static_cast<GLuint>( job.numJoints ) );
		glDispatchCompute( static_cast<GLuint>(
				( job.numVerts + GPU_SKINNING_GL_WORKGROUP_SIZE - 1 ) / GPU_SKINNING_GL_WORKGROUP_SIZE ), 1, 1 );
	}
	// drawn from, and copied from (the tile renderer's geometry pool)
	glMemoryBarrier( GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT );
	for ( GLuint binding = 0; binding < 4; ++binding ) {
		glBindBufferBase( GL_SHADER_STORAGE_BUFFER, binding, 0 );
	}
	glUseProgram( 0 );
	R_GLStateCache_InvalidateAll( "gpu skinning" );
	running.jobs.clear();
	running.joints.clear();
}

// a slot's next frame begins: surfaces still queued for it belong to a frame that was never drawn
void R_GpuSkinningGL_DropFrame( int frameBufferIndex ) {
	gpuSkinningQueues_t &queued = R_GpuSkinningGL_Queues();
	if ( frameBufferIndex < 0 || frameBufferIndex >= GPU_SKINNING_FRAME_QUEUES
			|| queued.numJobs.load( std::memory_order_relaxed ) == 0 ) {
		return;
	}
	std::lock_guard<std::mutex> lock( queued.mutex );
	gpuSkinningQueue_t &queue = queued.queues[ frameBufferIndex ];
	queued.numJobs.fetch_sub( static_cast<int>( queue.jobs.size() ), std::memory_order_relaxed );
	queue.jobs.clear();
	queue.joints.clear();
}

// the name may go to another surface at once: nothing queued may write to it or read from it any more
void R_GpuSkinningGL_BufferFreed( unsigned int vbo ) {
	gpuSkinningQueues_t &queued = R_GpuSkinningGL_Queues();
	if ( queued.numJobs.load( std::memory_order_relaxed ) == 0 ) {
		return;
	}
	std::lock_guard<std::mutex> lock( queued.mutex );
	for ( gpuSkinningQueue_t &queue : queued.queues ) {
		for ( gpuSkinningJob_t &job : queue.jobs ) {
			if ( job.output == vbo || job.verts == vbo || job.skin == vbo ) {
				job.output = 0;
			}
		}
	}
}

void R_BackendGpuSkinning_Init( const renderBackendCaps_t &caps ) {
	if ( gpuSkinningGL.program != 0 ) {
		R_BackendGpuSkinning_Shutdown();
	}
	memset( &gpuSkinningGL, 0, sizeof( gpuSkinningGL ) );
	if ( !caps.hasCompute || !caps.hasSSBO || glBindBufferBase == NULL
			|| glDispatchCompute == NULL || glMemoryBarrier == NULL
			|| glUniform1ui == NULL || glGetUniformLocation == NULL ) {
		return;
	}

	gpuSkinningGL.program = R_GpuSkinningGL_CreateProgram( caps.profile == RENDERER_CONTEXT_PROFILE_ES );
	if ( gpuSkinningGL.program == 0 ) {
		return;
	}
	gpuSkinningGL.sourceWordOffset = glGetUniformLocation( gpuSkinningGL.program, "uSourceWordOffset" );
	gpuSkinningGL.skinWordOffset = glGetUniformLocation( gpuSkinningGL.program, "uSkinWordOffset" );
	gpuSkinningGL.jointWordOffset = glGetUniformLocation( gpuSkinningGL.program, "uJointWordOffset" );
	gpuSkinningGL.outputWordOffset = glGetUniformLocation( gpuSkinningGL.program, "uOutputWordOffset" );
	gpuSkinningGL.vertexCount = glGetUniformLocation( gpuSkinningGL.program, "uVertexCount" );
	gpuSkinningGL.jointCount = glGetUniformLocation( gpuSkinningGL.program, "uJointCount" );
	gpuSkinningGL.available = gpuSkinningGL.sourceWordOffset >= 0
			&& gpuSkinningGL.skinWordOffset >= 0 && gpuSkinningGL.jointWordOffset >= 0
			&& gpuSkinningGL.outputWordOffset >= 0 && gpuSkinningGL.vertexCount >= 0
			&& gpuSkinningGL.jointCount >= 0;
	if ( gpuSkinningGL.available ) {
		glGenBuffers( 1, &gpuSkinningGL.jointBuffer );
		gpuSkinningGL.available = gpuSkinningGL.jointBuffer != 0;
	}
	if ( !gpuSkinningGL.available ) {
		R_BackendGpuSkinning_Shutdown();
	}
}

void R_BackendGpuSkinning_Shutdown( void ) {
	if ( gpuSkinningGL.program != 0 && glConfig.isInitialized && glDeleteProgram != NULL ) {
		glDeleteProgram( gpuSkinningGL.program );
		R_GLStateCache().NotifyProgramDeleted( gpuSkinningGL.program );
	}
	if ( gpuSkinningGL.jointBuffer != 0 && glConfig.isInitialized && glDeleteBuffers != NULL ) {
		glDeleteBuffers( 1, &gpuSkinningGL.jointBuffer );
	}
	memset( &gpuSkinningGL, 0, sizeof( gpuSkinningGL ) );

	// the buffers the queued surfaces name go with the context, and so do the models'
	gpuSkinningQueues_t &queued = R_GpuSkinningGL_Queues();
	{
		std::lock_guard<std::mutex> lock( queued.mutex );
		for ( gpuSkinningQueue_t &queue : queued.queues ) {
			queue.jobs.clear();
			queue.joints.clear();
		}
		queued.numJobs.store( 0, std::memory_order_relaxed );
	}
	for ( int i = 0; i < GPU_SKINNING_SOURCES; ++i ) {
		R_GpuSkinningGL_FreeSource( gpuSkinningSources[i] );
	}
}

bool R_BackendGpuSkinning_PrepareAmbientCache( srfTriangles_t *tri, bool needsLighting ) {
	(void)needsLighting;
	if ( tri == NULL ) {
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_VERTEX_COUNT );
		return false;
	}
	if ( tri->ambientCache != NULL ) {
		return true;
	}
	if ( !gpuSkinningGL.available ) {
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_BACKEND_UNAVAILABLE );
		return false;
	}

	gpuSkinningSurface_t surface;
	if ( !R_GpuSkinning_GetSurface( tri, surface ) ) {
		R_GpuSkinning_RecordFallback( surface.fallbackReason );
		return false;
	}
	if ( surface.numVerts <= 0 || surface.numVerts > ( std::numeric_limits<int>::max )() / static_cast<int>( sizeof( idDrawVert ) )
			|| surface.palette.matrixStrideFloats != GPU_SKINNING_JOINT_FLOATS ) {
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_VERTEX_COUNT );
		return false;
	}
	if ( surface.palette.numJoints <= 0 ) {
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_JOINT_COUNT );
		return false;
	}
	if ( R_RendererUpload_CanQueueGpuSkinning() ) {
		return R_GpuSkinningGL_QueueAmbientCache( tri, surface );
	}

	const int sourceBytes = surface.numVerts * static_cast<int>( sizeof( idDrawVert ) );
	const int skinBytes = surface.numVerts * static_cast<int>( sizeof( gpuSkinningVertex_t ) );
	if ( surface.palette.numJoints > ( std::numeric_limits<int>::max )() / ( GPU_SKINNING_JOINT_FLOATS * static_cast<int>( sizeof( float ) ) ) ) {
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_JOINT_COUNT );
		return false;
	}
	const int jointBytes = surface.palette.numJoints * GPU_SKINNING_JOINT_FLOATS * static_cast<int>( sizeof( float ) );

	rendererUploadAllocation_t sourceAllocation;
	rendererUploadAllocation_t skinAllocation;
	rendererUploadAllocation_t jointAllocation;
	if ( !R_RendererUpload_AllocFrameTemp( const_cast<idDrawVert *>( surface.bindPoseVerts ), sourceBytes, 16, sourceAllocation )
			|| !R_RendererUpload_AllocFrameTemp( const_cast<gpuSkinningVertex_t *>( surface.skinVerts ), skinBytes, 16, skinAllocation )
			|| !R_RendererUpload_AllocFrameTemp( const_cast<float *>( surface.palette.matrices ), jointBytes, 16, jointAllocation )
			|| !R_GpuSkinningGL_AllocationValid( sourceAllocation )
			|| !R_GpuSkinningGL_AllocationValid( skinAllocation )
			|| !R_GpuSkinningGL_AllocationValid( jointAllocation ) ) {
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_PALETTE_ALLOCATION );
		return false;
	}

	// A dynamic model snapshot can survive many render frames when its pose
	// stops changing (including pause, screenshots and animation LOD). Keeping
	// a frame-ring allocation on that snapshot leaves a recycled header/buffer
	// after EndFrame. Match the CPU skinning cache lifetime: reserve VBO space
	// without redundantly uploading bindPoseVerts since compute overwrites it.
	vertexCache.Alloc( NULL, sourceBytes, &tri->ambientCache );
	R_GLStateCache().InvalidateBufferBinding( GL_ARRAY_BUFFER, "gpu skinning alloc" );
	vertCache_t *outputCache = tri->ambientCache;
	if ( outputCache == NULL || outputCache->vbo == 0 || outputCache->offset < 0
			|| ( outputCache->offset & 3 ) != 0 ) {
		if ( outputCache != NULL ) {
			vertexCache.Free( outputCache );
		}
		tri->ambientCache = NULL;
		R_GpuSkinning_RecordFallback( GPU_SKINNING_FALLBACK_PALETTE_ALLOCATION );
		return false;
	}

	// Preserve the GLSL program the caller's loop had active before invoking
	// R_CreateAmbientCache. The legacy GLSL loops bind theirs behind the state
	// cache, so ask GL, and put a stale cache record back in step: one that
	// names the compute program would skip its bind below. SSBO bindings are
	// restored from the cache, and to 0 where it does not track them.
	GLint queriedProgram = 0;
	glGetIntegerv( GL_CURRENT_PROGRAM, &queriedProgram );
	const GLuint prevProgram = static_cast<GLuint>( Max( 0, queriedProgram ) );
	GLuint cachedProgram = 0;
	if ( R_GLStateCache().TryGetProgram( cachedProgram ) && cachedProgram != prevProgram ) {
		R_GLStateCache().UseProgram( prevProgram );
	}
	struct savedSSBO_t {
		bool valid;
		GLuint buffer;
		GLintptr offset;
		GLsizeiptr size;
		bool range;
	};
	savedSSBO_t savedSSBOs[4] = {};
	for ( GLuint binding = 0; binding < 4; ++binding ) {
		savedSSBOs[binding].valid = R_GLStateCache().TryGetBufferBase(
			GL_SHADER_STORAGE_BUFFER, binding,
			savedSSBOs[binding].buffer, savedSSBOs[binding].offset,
			savedSSBOs[binding].size, savedSSBOs[binding].range );
	}

	// These palette/source/weight writes happen during backend execution, after the
	// frame-start flush. Publish them before the compute shader reads the upload ring.
	R_RendererUpload_FlushFrameWrites();
	R_GLStateCache().UseProgram( gpuSkinningGL.program );
	R_GLStateCache().BindBufferBase( GL_SHADER_STORAGE_BUFFER, 0, sourceAllocation.vbo );
	R_GLStateCache().BindBufferBase( GL_SHADER_STORAGE_BUFFER, 1, skinAllocation.vbo );
	R_GLStateCache().BindBufferBase( GL_SHADER_STORAGE_BUFFER, 2, jointAllocation.vbo );
	R_GLStateCache().BindBufferBase( GL_SHADER_STORAGE_BUFFER, 3, outputCache->vbo );
	glUniform1ui( gpuSkinningGL.sourceWordOffset, static_cast<GLuint>( sourceAllocation.offset / 4 ) );
	glUniform1ui( gpuSkinningGL.skinWordOffset, static_cast<GLuint>( skinAllocation.offset / 4 ) );
	glUniform1ui( gpuSkinningGL.jointWordOffset, static_cast<GLuint>( jointAllocation.offset / 4 ) );
	glUniform1ui( gpuSkinningGL.outputWordOffset, static_cast<GLuint>( outputCache->offset / 4 ) );
	glUniform1ui( gpuSkinningGL.vertexCount, static_cast<GLuint>( surface.numVerts ) );
	glUniform1ui( gpuSkinningGL.jointCount, static_cast<GLuint>( surface.palette.numJoints ) );
	glDispatchCompute( static_cast<GLuint>(
			( surface.numVerts + GPU_SKINNING_GL_WORKGROUP_SIZE - 1 ) / GPU_SKINNING_GL_WORKGROUP_SIZE ), 1, 1 );
	glMemoryBarrier( GL_SHADER_STORAGE_BARRIER_BIT | GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT
			| GL_BUFFER_UPDATE_BARRIER_BIT );
	for ( GLuint binding = 0; binding < 4; ++binding ) {
		if ( savedSSBOs[binding].valid && savedSSBOs[binding].buffer != 0 ) {
			if ( savedSSBOs[binding].range ) {
				R_GLStateCache().BindBufferRange( GL_SHADER_STORAGE_BUFFER, binding,
					savedSSBOs[binding].buffer, savedSSBOs[binding].offset, savedSSBOs[binding].size );
			} else {
				R_GLStateCache().BindBufferBase( GL_SHADER_STORAGE_BUFFER, binding, savedSSBOs[binding].buffer );
			}
		} else {
			R_GLStateCache().BindBufferBase( GL_SHADER_STORAGE_BUFFER, binding, 0 );
		}
	}
	R_GLStateCache().UseProgram( prevProgram );

	tri->tempAmbientCache = false;
	return true;
}

void R_BackendGpuSkinning_PrintGfxInfo( void ) {
	common->Printf( "GPU skinning compute (OpenGL): %s\n",
			gpuSkinningGL.available ? "available" : "unavailable" );
}
