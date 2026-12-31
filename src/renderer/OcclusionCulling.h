/*
===========================================================================

openPR06 renderer: CPU occlusion culling and screen rect culling of the front end
(a port of the app's Doom 3 BFG version, Classic-RBDOOM-3-BFG neo/renderer/OcclusionCulling).

===========================================================================
*/

#ifndef __OCCLUSIONCULLING_H__
#define __OCCLUSIONCULLING_H__

/*
===============================================================================

CPU occlusion culling

The portal flood only knows areas: everything in a visible area is drawn, lit and shadowed, even behind a column, a
machine or the corner of an L shaped room. R_CullViewEntities rasterizes the opaque static world (the _area and
_staticbatch_ models of the view) into a small depth buffer: per static world model the coplanar triangles are merged
into convex polygons once, a view draws those of its visible world models, clustered, frustum and back face culled,
each one limited to the scissor rect its model is seen through.

The coverage is conservative: a pixel is written only where an occluder covers all of it, with the farthest depth the
occluder has in it, so cracks between polygons only lose culling. A box is hidden when every pixel it touches holds a
depth nearer than the nearest corner of the box (with a margin): nothing that could show a pixel is ever culled.

Tested: entities, world and model surfaces, lights (the whole light volume behind the world: no interactions and no
shadows), interactions (the region the entity can light and shadow hidden: no light surfaces, no shadow volume, no
shadow map draw of a live caster; static casters stay in their lights' cached maps, as the view frustum keeps them).

Only the primary view uses it: subviews (mirrors, portals, cameras) keep the portal and screen rect culling.

Screen rect culling (r_useScreenRectCulling, every view): the portal flood gives an entity the rects of the portals
its areas are seen through, a surface is drawn only where its projected bounds meet them (the world surfaces of a
room seen through a door: only those inside the door's rect).

===============================================================================
*/

class idRenderModel;
class idOccluderModel;
struct viewDef_s;

// a model-view-projection matrix, rows (clip = m * point)
struct occMatrix_t {
	float	m[4][4];
};

// the view's projection times a space's model-view matrix (tr.viewDef)
void R_OccMatrixForSpace( const float modelViewMatrix[16], occMatrix_t &mvp );

class idOcclusionCulling {
public:
	static const int	MAX_WIDTH = 256;
	static const int	MAX_HEIGHT = 192;
	static const int	BLOCK_SHIFT = 3;					// the hidden test skips 8x8 blocks by their nearest depth
	static const int	BLOCK_SIZE = 1 << BLOCK_SHIFT;

						idOcclusionCulling();

	// drops the occluder polygons (renderer shutdown)
	void				Clear( void );

	// drops the occluder polygons of a model that is freed (idRenderWorldLocal::FreeWorld)
	void				ForgetModel( const idRenderModel *model );

	// after the portal flood: rasterizes the occluders of the view's visible static world models, does nothing (and
	// IsActive() stays false) when the view can't use it
	void				BeginView( const viewDef_s *viewDef );

	// R_RenderView, when nothing asks the view's buffer any more: was it worth its time (r_useOcclusionCulling 1)
	void				EndView( const viewDef_s *viewDef );

	// the last primary view: had it a buffer, what the buffer took (microseconds) and saved (draws, by estimate);
	// asleep: not drawn for the next views, the last ones were not worth it
	bool				LastDrawn( void ) const { return lastDrawn; }
	bool				IsAsleep( void ) const { return asleep; }
	int					LastCostMicroSec( void ) const { return lastCostMicroSec; }
	int					LastDrawsSaved( void ) const { return lastDrawsSaved; }

	bool				IsActive( void ) const;

	// a box through a model-view-projection matrix (world or model space): true if no pixel of it can be seen
	bool				BoxHidden( const occMatrix_t &mvp, const idBounds &bounds ) const;

	// world space points (a light's frustum corners): true if their hull can't be seen
	bool				PointsHidden( const idVec3 *points, int numPoints ) const;

	// a convex volume (a light's frustumTris, world space) and its outward planes: true if no pixel of it can be seen
	bool				HullHidden( const srfTriangles_t *hull, const idPlane *planes, int numPlanes ) const;

	// r_showCulling 2: the buffer of the last view as a grey image (savepath/occlusion.pgm, near = white)
	void				WriteDebugImage( const char *name ) const;

private:
	struct screenVert_t {
		float			x, y;		// buffer pixels
		float			d;			// 1/w
	};

	// a visible occluder model of the view, and a run of its clusters: a job of the front end's threads
	struct occluderDraw_t {
		const idOccluderModel *om;
		occMatrix_t		mvp;
		idVec3			localViewOrigin;
		int				rx1, ry1, rx2, ry2;
	};
	struct occluderChunk_t {
		int				draw;
		int				firstCluster;
		int				numClusters;
	};
	// what a thread of a run draws into: the caller into the buffer itself, a worker into its own, which is all zero
	// outside the rows it has written
	struct occluderTarget_t {
		float *			depth;
		int				minY, maxY;		// the rows written this view
		int				polys;
	};

	idOccluderModel *	OccluderModelFor( const idRenderModel *model );
	void				DrawOccluderClusters( occluderTarget_t &target, const occluderDraw_t &draw, int firstCluster, int numClusters ) const;
	void				DrawPolygon( occluderTarget_t &target, const screenVert_t *verts, const bool *seam, int numVerts, int rx1, int ry1, int rx2, int ry2 ) const;
	static void			DrawChunkJob( int index, int thread, void *data );
	bool				RectHidden( int x1, int y1, int x2, int y2, float nearestW ) const;
	bool				ClipPointsHidden( const idVec4 *clip, int numPoints ) const;
	bool				ExtentHidden( float minX, float maxX, float minY, float maxY, float nearestW ) const;
	void				BuildBlocks( void );

	const viewDef_s *	activeView;			// the view the buffer was drawn for
	int					activeViewCount;	// tr.viewCount when it was drawn
	const viewDef_s *	judgedView;			// the view EndView has still to judge
	int					viewMicroSec;		// what drawing it took
	float				beginWorth;			// R_OccHiddenWorth when it was drawn
	int					idleViews;			// views in a row whose buffer was not worth its time
	int					sleepViews;			// views to go without a buffer
	int					lastCostMicroSec;	// the last view with a buffer: its time, the draws it saved by estimate
	int					lastDrawsSaved;
	bool				lastDrawn;			// the last primary view had a buffer
	bool				asleep;				// or went without one, the views before it not worth theirs
	occMatrix_t			worldMVP;
	float				nearW;				// the view's near plane (clip w): nothing closer is drawn
	int					width;
	int					height;
	int					blocksWide;
	int					blocksHigh;
	float				depth[MAX_WIDTH * MAX_HEIGHT];		// 1/w of the farthest occluder point in the pixel, 0 = nothing
	float				blockDepth[( MAX_WIDTH >> BLOCK_SHIFT ) * ( MAX_HEIGHT >> BLOCK_SHIFT )];	// the smallest of the block

	float				occluderClipW;		// the view's: nothing of an occluder closer than this is drawn
	int					lastOccluderPolys;	// the polygons the last view drew: what this one will cost
	idList<occluderDraw_t>	draws;			// the view's
	idList<occluderChunk_t>	chunks;
	occluderTarget_t	targets[MAX_FRONT_END_JOB_THREADS];

	idList<idOccluderModel *>	models;
	idHashIndex			modelHash;
};

extern idOcclusionCulling	occlusionCulling;

extern idCVar r_useOcclusionCulling;
extern idCVar r_useScreenRectCulling;
extern idCVar r_showCulling;

// R_RenderView, after the portal flood: tightens the rect of each visible entity to its projected bounds (boundsRect,
// the drawing scissor stays the portals'), culls the entities outside it or hidden behind the static world, prepares
// the per surface culling
void R_CullViewEntities( void );

// the screen rect of a box through mvp, in the view's pixels: false if the box is outside the view frustum; a box
// reaching behind the eye gets the whole view
bool R_ScreenRectForBounds( const occMatrix_t &mvp, const idBounds &bounds, idScreenRect &rect );

// the region a caster can shadow (and light) inside a light: its global bounds carried away from the light origin to
// the light's bounds
void R_ShadowRegionBounds( const idBounds &globalCasterBounds, const idBounds &globalLightBounds, const idVec3 &lightOrigin, idBounds &shadowBounds );

// The part of a light's scissor rect the shadow region of a caster (global bounds) projects to, empty if none (zmin /
// zmax the light's): a shadow volume drawn with it counts the same for every lit pixel (a pixel outside isn't in that
// volume's shadow, the volume crosses it as many times in as out), and the volume's sides that run to infinity stay
// out of the tiles they would be binned into. The light's rect for a parallel light or without r_useScreenRectCulling.
idScreenRect R_ShadowReachRect( const idBounds &globalCasterBounds, const viewLight_t *vLight );

// a surface of a model can leave its bounds (sprites, flares, tubes, expand / move deforms...)
bool R_ShaderDeformLeavesBounds( const idMaterial *shader );

// every box (local, through mvp) outside the view frustum, outside rect (with r_useScreenRectCulling) or hidden behind
// the static world: false at the first that is not
bool R_BoxesHidden( const occMatrix_t &mvp, const idBounds *boxes, int numBoxes, const idScreenRect &rect );

// r_showCulling: the primary view's culling counters
void R_PrintCullingCounters( void );

#endif /* !__OCCLUSIONCULLING_H__ */
