// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The world merged (the app's Doom 3 BFG port's world merge, cda0c683 and
	WorldMergePass): the visible world surfaces of a pass drawn in a few draws
	instead of one each -- in the depth pre-pass all of them, in the material
	stages those of a material, for every light those it lights of a
	material, for a fog or blend light all it reaches, for every shadow map
	tile its casters.

	Every static world surface of the level (the area models of the render
	world) has its idDrawVerts once in one vertex buffer of its own, made when
	the level is first drawn and never written again (no write into a buffer
	the GPU may be reading, Mali's rule): a few MB for a level. A merged draw is
	the surfaces' indexes, shifted to their place in it, through the backend's
	stream; a light's triangles of a surface (lightTris) index its ambient
	surface's vertexes.

	The vertexes are the surfaces' own and every program transforms them with
	the same expression (the world's model rows are the identity's,
	TRANSFORM_POSITION), so the depth a merged draw leaves is the one the
	GL_EQUAL passes after it find.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include <unordered_map>

#include "gles3_local.h"
#include "../RenderWorld_local.h"

idCVar r_gles3WorldMerge( "r_gles3WorldMerge", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"OpenGL ES 3.0 renderer: the depth pre-pass, the material stages, the lights, the fog and blend lights and the shadow map casters draw the visible world surfaces merged, a few draws instead of one each" );

// a world surface in the buffer: its first vertex, and whether its normals and tangents were in its vertexes when
// they were copied (the front end derives them when the surface is first lit, R_CreateAmbientCache)
struct gles3WorldSurf_t {
	const srfTriangles_t *	tri;
	int						base;
	bool					lit;
};

// the level's world vertexes: heap allocated, never destroyed (nothing here may run a destructor at exit())
static std::unordered_map<const srfTriangles_t *, int> *	gles3WorldBases = NULL;	// a surface's gles3WorldSurfs index
static gles3WorldSurf_t *			gles3WorldSurfs = NULL;
static int							gles3NumWorldSurfs = 0;
static int							gles3WorldSurfCapacity = 0;
static int							gles3WorldUnlit = 0;		// surfaces copied before their tangents were derived
static int							gles3WorldCheckFrame = 0;
static GLuint						gles3WorldVbo = 0;
static int							gles3WorldGeneration = -1;
static const idRenderWorldLocal *	gles3WorldWorld = NULL;
static ID_TIME_T					gles3WorldStamp = 0;
static int							gles3WorldModels = 0;
static const void *					gles3WorldModelList = NULL;
static int							gles3WorldVerts = 0;

// grown, never freed
static glIndex_t *	gles3MergeIndexes = NULL;
static int			gles3MergeIndexCapacity = 0;

static void R_GLES3_ForgetWorld( void ) {
	if ( gles3WorldBases != NULL ) {
		gles3WorldBases->clear();
	}
	gles3NumWorldSurfs = 0;
	gles3WorldUnlit = 0;
	gles3WorldVbo = 0;
	gles3WorldWorld = NULL;
	gles3WorldVerts = 0;
}

// every world surface's vertexes as they are now into the buffer: fresh storage, the draws of the old one keep it
static void RB_GLES3_UploadWorldVerts( void ) {
	idDrawVert *verts = static_cast<idDrawVert *>( Mem_Alloc( gles3WorldVerts * sizeof( idDrawVert ), MA_RENDER ) );
	gles3WorldUnlit = 0;
	for ( int i = 0; i < gles3NumWorldSurfs; i++ ) {
		gles3WorldSurf_t &surf = gles3WorldSurfs[i];
		surf.lit = surf.tri->tangentsCalculated;	// read before the vertexes: they are complete once it is set
		memcpy( verts + surf.base, surf.tri->verts, surf.tri->numVerts * sizeof( idDrawVert ) );
		if ( !surf.lit ) {
			gles3WorldUnlit++;
		}
	}
	if ( gles3WorldVbo == 0 ) {
		glGenBuffers( 1, &gles3WorldVbo );
	}
	idVertexCache::BindArrayBuffer( gles3WorldVbo );
	glBufferData( GL_ARRAY_BUFFER, gles3WorldVerts * sizeof( idDrawVert ), verts, GL_STATIC_DRAW );
	Mem_Free( verts );
	RB_GLES3_InvalidateGeometryState();
}

/*
====================
RB_GLES3_EnsureWorldPositions

The vertexes of the view's world, made the first time its level is drawn.
A surface's normals and tangents are derived when the front end first
lights it: the passes that read them merge only the surfaces whose
vertexes had them when copied (RB_GLES3_WorldBaseLit), and the buffer is
made again, every few frames at most, when more of them have them.
====================
*/
static bool RB_GLES3_EnsureWorldPositions( void ) {
	const idRenderWorldLocal *world = static_cast<const idRenderWorldLocal *>( backEnd.viewDef->renderWorld );
	if ( world == NULL ) {
		return false;
	}
	if ( gles3WorldGeneration != tr.glContextGeneration ) {
		R_GLES3_ForgetWorld();
		gles3WorldGeneration = tr.glContextGeneration;
	}
	if ( gles3WorldVbo != 0 && gles3WorldWorld == world && gles3WorldStamp == world->mapTimeStamp
			&& gles3WorldModels == world->localModels.Num() && gles3WorldModelList == world->localModels.Ptr() ) {
		// the surfaces lit since: their normals and tangents in the buffer
		if ( gles3WorldUnlit > 0 && ( backEnd.frameCount - gles3WorldCheckFrame >= 8 || backEnd.frameCount < gles3WorldCheckFrame ) ) {
			gles3WorldCheckFrame = backEnd.frameCount;
			for ( int i = 0; i < gles3NumWorldSurfs; i++ ) {
				if ( !gles3WorldSurfs[i].lit && gles3WorldSurfs[i].tri->tangentsCalculated ) {
					RB_GLES3_UploadWorldVerts();
					break;
				}
			}
		}
		return true;
	}
	if ( gles3WorldBases == NULL ) {
		gles3WorldBases = new std::unordered_map<const srfTriangles_t *, int>();
	}
	gles3WorldBases->clear();
	gles3NumWorldSurfs = 0;
	int numVerts = 0;
	for ( int i = 0; i < world->localModels.Num(); i++ ) {
		const idRenderModel *model = world->localModels[i];
		for ( int s = 0; model != NULL && s < model->NumSurfaces(); s++ ) {
			const srfTriangles_t *tri = model->Surface( s )->geometry;
			if ( tri != NULL && tri->verts != NULL && tri->indexes != NULL && tri->numVerts > 0 ) {
				if ( gles3NumWorldSurfs == gles3WorldSurfCapacity ) {
					const int capacity = Max( 1024, gles3WorldSurfCapacity * 2 );
					gles3WorldSurf_t *surfs = static_cast<gles3WorldSurf_t *>( Mem_Alloc( capacity * sizeof( gles3WorldSurf_t ), MA_RENDER ) );
					if ( gles3WorldSurfs != NULL ) {
						memcpy( surfs, gles3WorldSurfs, gles3NumWorldSurfs * sizeof( gles3WorldSurf_t ) );
						Mem_Free( gles3WorldSurfs );
					}
					gles3WorldSurfs = surfs;
					gles3WorldSurfCapacity = capacity;
				}
				gles3WorldSurf_t &surf = gles3WorldSurfs[ gles3NumWorldSurfs ];
				surf.tri = tri;
				surf.base = numVerts;
				surf.lit = false;
				( *gles3WorldBases )[tri] = gles3NumWorldSurfs++;
				numVerts += tri->numVerts;
			}
		}
	}
	gles3WorldWorld = world;
	gles3WorldStamp = world->mapTimeStamp;
	gles3WorldModels = world->localModels.Num();
	gles3WorldModelList = world->localModels.Ptr();
	gles3WorldVerts = numVerts;
	gles3WorldCheckFrame = backEnd.frameCount;
	if ( numVerts == 0 ) {
		if ( gles3WorldVbo != 0 ) {
			glDeleteBuffers( 1, &gles3WorldVbo );
			gles3WorldVbo = 0;
		}
		return false;
	}
	RB_GLES3_UploadWorldVerts();
	common->Printf( "GLES3: the world's vertexes for merged draws, %d (%.1f MB), %d of %d surfaces without their tangents yet\n",
		numVerts, numVerts * static_cast<float>( sizeof( idDrawVert ) ) / ( 1024.0f * 1024.0f ), gles3WorldUnlit, gles3NumWorldSurfs );
	return true;
}

static const gles3WorldSurf_t *RB_GLES3_FindWorldSurf( const srfTriangles_t *tri ) {
	if ( gles3WorldBases == NULL || tri == NULL ) {
		return NULL;
	}
	auto found = gles3WorldBases->find( R_GLES3_SourceTri( tri ) );
	if ( found == gles3WorldBases->end() && tri->ambientSurface != NULL && tri->ambientSurface != tri
			&& tri->numVerts == tri->ambientSurface->numVerts ) {
		found = gles3WorldBases->find( R_GLES3_SourceTri( tri->ambientSurface ) );
	}
	return found != gles3WorldBases->end() ? &gles3WorldSurfs[ found->second ] : NULL;
}

// the surface's first vertex in the world's vertexes; -1 if it is not a static world surface. A light's triangles
// of a surface (lightTris) index its ambient surface's vertexes. The render thread draws copies: they are known by
// the triangles they copy.
int RB_GLES3_WorldBase( const srfTriangles_t *tri ) {
	const gles3WorldSurf_t *surf = RB_GLES3_FindWorldSurf( tri );
	return surf != NULL ? surf->base : -1;
}

// as RB_GLES3_WorldBase, for the draws that read normals and tangents: -1 while the buffer lacks the surface's
int RB_GLES3_WorldBaseLit( const srfTriangles_t *tri ) {
	const gles3WorldSurf_t *surf = RB_GLES3_FindWorldSurf( tri );
	return surf != NULL && surf->lit ? surf->base : -1;
}

// whether merged draws can be made for this view (its level's positions ready)
bool RB_GLES3_BeginWorldMerge( void ) {
	return r_gles3WorldMerge.GetBool() && backEnd.viewDef != NULL && backEnd.viewDef->viewEntitys != NULL
		&& RB_GLES3_EnsureWorldPositions();
}

/*
====================
RB_GLES3_DrawMergedWorld

The surfaces' triangles in one draw over the world's vertexes (every
attribute). False: nothing drawn (the caller draws them one at a time).
====================
*/
bool RB_GLES3_DrawMergedWorld( const drawSurf_t *const *surfs, int count ) {
	if ( count <= 0 || gles3WorldVbo == 0 ) {
		return false;
	}
	// at most what the stream takes at once in a draw
	static const int MAX_MERGED_INDEXES = ( 2 * 1024 * 1024 ) / sizeof( glIndex_t );
	RB_GLES3_PointDrawVertsBuffer( gles3WorldVbo );
	R_GLES3_CommitParms();
	bool drawn = true;
	for ( int first = 0; first < count; ) {
		int numIndexes = 0;
		int numVerts = 0;
		int last = first;
		while ( last < count && ( last == first || numIndexes + surfs[last]->geo->numIndexes <= MAX_MERGED_INDEXES ) ) {
			numIndexes += surfs[last]->geo->numIndexes;
			numVerts += surfs[last]->geo->numVerts;
			last++;
		}
		if ( numIndexes > MAX_MERGED_INDEXES ) {
			return false;	// one surface past the stream: the caller draws what is left alone
		}
		if ( gles3MergeIndexCapacity < numIndexes ) {
			if ( gles3MergeIndexes != NULL ) {
				Mem_Free( gles3MergeIndexes );
			}
			gles3MergeIndexCapacity = Max( numIndexes, Max( 65536, gles3MergeIndexCapacity * 2 ) );
			gles3MergeIndexes = static_cast<glIndex_t *>( Mem_Alloc( gles3MergeIndexCapacity * sizeof( glIndex_t ), MA_RENDER ) );
		}
		glIndex_t *out = gles3MergeIndexes;
		for ( int i = first; i < last; i++ ) {
			const srfTriangles_t *tri = surfs[i]->geo;
			const glIndex_t base = static_cast<glIndex_t>( RB_GLES3_WorldBase( tri ) );
			for ( int k = 0; k < tri->numIndexes; k++ ) {
				out[k] = tri->indexes[k] + base;
			}
			out += tri->numIndexes;
		}
		backEnd.pc.c_drawElements++;
		backEnd.pc.c_drawIndexes += numIndexes;
		backEnd.pc.c_drawVertexes += numVerts;
		drawn &= RB_GLES3_DrawStreamIndexes( gles3MergeIndexes, numIndexes );
		first = last;
	}
	return drawn;
}

// indexes of the bound vertexes through the stream, in one draw or in pieces it takes; the parms committed first
void RB_GLES3_DrawIndexList( const glIndex_t *indexes, int numIndexes ) {
	if ( indexes == NULL || numIndexes <= 0 ) {
		return;
	}
	static const int MAX_DRAW_INDEXES = ( ( 2 * 1024 * 1024 ) / sizeof( glIndex_t ) / 3 ) * 3;
	R_GLES3_CommitParms();
	for ( int first = 0; first < numIndexes; first += MAX_DRAW_INDEXES ) {
		const int count = Min( MAX_DRAW_INDEXES, numIndexes - first );
		backEnd.pc.c_drawElements++;
		backEnd.pc.c_drawIndexes += count;
		RB_GLES3_DrawStreamIndexes( indexes + first, count );
	}
}

// indexes of the world's vertexes (rebased already)
void RB_GLES3_DrawWorldIndexes( const glIndex_t *indexes, int numIndexes ) {
	if ( gles3WorldVbo == 0 || indexes == NULL || numIndexes <= 0 ) {
		return;
	}
	RB_GLES3_PointDrawVertsBuffer( gles3WorldVbo );
	RB_GLES3_DrawIndexList( indexes, numIndexes );
}

void R_GLES3_WorldMerge_PurgeGL( void ) {
	if ( gles3WorldGeneration == tr.glContextGeneration && gles3WorldVbo != 0 && glConfig.isInitialized ) {
		glDeleteBuffers( 1, &gles3WorldVbo );
	}
	R_GLES3_ForgetWorld();
}

void R_GLES3_WorldMerge_Shutdown( void ) {
	R_GLES3_ForgetWorld();
	gles3WorldGeneration = -1;
}

#endif /* OPR06_GLES3 */
