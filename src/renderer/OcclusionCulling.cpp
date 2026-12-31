/*
===========================================================================

openPR06 renderer: CPU occlusion culling and screen rect culling of the front end, see OcclusionCulling.h
(a port of the app's Doom 3 BFG version, Classic-RBDOOM-3-BFG neo/renderer/OcclusionCulling.cpp).

===========================================================================
*/

#include "tr_local.h"
#include <algorithm>

idCVar r_useOcclusionCulling( "r_useOcclusionCulling", "1", CVAR_RENDERER | CVAR_INTEGER, "1 = while it is worth the processor's time (the buffer is not drawn where it hides too little, and asked again twice a second), 2 = always, 0 = never: cull entities, surfaces, lights and interactions (light and shadow) hidden behind the opaque static world (CPU depth buffer of the primary view, conservative)" );
idCVar r_useScreenRectCulling( "r_useScreenRectCulling", "1", CVAR_RENDERER | CVAR_BOOL, "cull surfaces whose projected bounds miss the scissor rects of the portals their entity is seen through, and lights whose rect is empty" );
idCVar r_useLightSurfaceCulling( "r_useLightSurfaceCulling", "1", CVAR_RENDERER | CVAR_BOOL, "cull a surface's lighting by a light where the part of it the light reaches projects outside the light's scissor or hides behind the static world (its shadow is still cast)" );
idCVar r_useFacingCulling( "r_useFacingCulling", "1", CVAR_RENDERER | CVAR_BOOL, "cull a static model's one-sided surface, and a surface's lighting by a light, whose triangles all face away from the eye (no deform, up to 256 triangles)" );
idCVar r_showCulling( "r_showCulling", "0", CVAR_RENDERER | CVAR_INTEGER, "1 = print the culling counters of the primary view, 2 = also write its occlusion buffer to occlusion.pgm, 3 = also draw the occlusion buffer a second time by one thread and count the pixels that differ from the threads' buffer" );

// r_showCulling 3
static int	occJobViews, occJobViewsShared, occJobPixelsDiffer;

extern idCVar r_materialOverride;

idOcclusionCulling occlusionCulling;

static const float	OCC_NEAR_CLIP_SCALE = 1.01f;	// occluders are clipped a little beyond the near plane
static const float	OCC_DEPTH_MARGIN = 0.5f;	// units a box must be behind the occluders
static const float	OCC_DEPTH_SCALE = 0.002f;	// plus this fraction of its distance
static const float	OCC_EDGE_EPSILON = 0.01f;	// pixels a covered pixel must be inside each occluder edge
static const int	OCC_MAX_POLY_VERTS = 16;
static const int	OCC_CLUSTER_POLYS = 32;
// The front end's threads share a view's occluders from this many clusters on, in chunks of at least this many, when
// the view before drew this many polygons: below that the threads' wake-up costs what they save (stand, 40 views: up
// to 0.09 ms lost under 350 polygons, 0.1 to 0.36 ms of 0.5 to 0.9 won from 500 on).
static const int	OCC_JOB_MIN_CLUSTERS = 48;
static const int	OCC_JOB_MIN_POLYS = 400;
static const int	OCC_JOB_CHUNK_CLUSTERS = 8;
static const int	OCC_JOB_MAX_CHUNKS = 48;
static const float	OCC_MIN_POLY_AREA = 16.0f;	// square units: smaller polygons rarely cover a whole pixel
static const float	OCC_PLANE_NORMAL_EPSILON = 0.99999f;
static const float	OCC_PLANE_DIST_EPSILON = 0.01f;

// r_useOcclusionCulling 1. What a view's buffer is worth: the draws it saves, by what it hid (the weights are Doom 3
// BFG's, where they were fitted on 96 views with the buffer and without: an entity is six draws, a surface 1.2, a
// light's lighting of a surface 1.4; a light and a shadow count for more than their draws, their volumes fill the
// stencil behind the walls too), each draw at OCC_DRAW_MICROSEC of a phone's core for the front end, the back end and
// the driver together. What it costs: the time of drawing it, measured.
static const float	OCC_DRAWS_ENTITY = 6.0f;
static const float	OCC_DRAWS_SURFACE = 1.25f;
static const float	OCC_DRAWS_INTERACTION = 1.5f;
static const float	OCC_DRAWS_LIGHT = 6.0f;
static const float	OCC_DRAWS_SHADOW = 2.0f;
static const float	OCC_DRAWS_EFFECT = 1.0f;
static const float	OCC_DRAW_MICROSEC = 20.0f;
static const int	OCC_IDLE_VIEWS = 4;		// so many views in a row not worth it: no buffer for the next views
static const int	OCC_SLEEP_VIEWS = 30;	// then one view with a buffer in so many, to ask again

// what the buffer hid so far this frame, in draws (the counters of the things only it hides)
static float R_OccHiddenWorth( void ) {
	const performanceCounters_t &pc = tr.pc;
	return pc.c_cullEntitiesHidden * OCC_DRAWS_ENTITY + pc.c_cullSurfacesHidden * OCC_DRAWS_SURFACE
		+ ( pc.c_cullLightSurfacesHidden + pc.c_cullPartsHidden ) * OCC_DRAWS_INTERACTION + pc.c_cullLightsHidden * OCC_DRAWS_LIGHT
		+ pc.c_cullShadowsHidden * OCC_DRAWS_SHADOW + pc.c_cullEffectsHidden * OCC_DRAWS_EFFECT;
}

static double R_OccMicroseconds( void ) {
	// (the renderer module reaches the clock through the engine's idSys, as idTimer does)
	return idLib::sys->GetClockTicks() * 1000000.0 / idLib::sys->ClockTicksPerSecond();
}

/*
==================
R_OccMatrixForSpace
==================
*/
void R_OccMatrixForSpace( const float modelViewMatrix[16], occMatrix_t &mvp ) {
	// both column major (OpenGL): element ( row r, column c ) at [c * 4 + r]
	const float *p = tr.viewDef->projectionMatrix;
	for ( int r = 0; r < 4; r++ ) {
		for ( int c = 0; c < 4; c++ ) {
			mvp.m[r][c] = p[0 * 4 + r] * modelViewMatrix[c * 4 + 0] + p[1 * 4 + r] * modelViewMatrix[c * 4 + 1]
				+ p[2 * 4 + r] * modelViewMatrix[c * 4 + 2] + p[3 * 4 + r] * modelViewMatrix[c * 4 + 3];
		}
	}
}

static ID_INLINE idVec4 R_OccTransform( const occMatrix_t &mvp, const idVec3 &p ) {
	idVec4 c;
	for ( int r = 0; r < 4; r++ ) {
		c[r] = mvp.m[r][0] * p.x + mvp.m[r][1] * p.y + mvp.m[r][2] * p.z + mvp.m[r][3];
	}
	return c;
}

// all corners outside one side of the clip volume (the near plane at w = 0)
static bool R_OccCullBounds( const occMatrix_t &mvp, const idBounds &bounds ) {
	idVec3 corners[8];
	bounds.ToPoints( corners );
	int outside = 0x1f;
	for ( int k = 0; k < 8; k++ ) {
		const idVec4 c = R_OccTransform( mvp, corners[k] );
		int bits = 0;
		bits |= ( c.x > -c.w ) ? 0 : 1;
		bits |= ( c.x < c.w ) ? 0 : 2;
		bits |= ( c.y > -c.w ) ? 0 : 4;
		bits |= ( c.y < c.w ) ? 0 : 8;
		bits |= ( c.w > 0.0f ) ? 0 : 16;
		outside &= bits;
	}
	return outside != 0;
}

/*
==================
R_OccClippedBoxExtent

A box crossing the near plane (a corner closer than clip w = nearW). Taking all of the view for it, as for a box that
reaches the eye, gave up on most of the boxes the culling meets: the floor, the ceiling and the walls of the room around
the eye, the trims along them, cross the near plane out of the view (measured on the stand, 2026-12-17: 20-60% of the
surface tests). The part of the box in the view frustum is what can be seen: its faces clipped to the frustum's planes
in clip space (linear there), the vertices of the clipped box but those inside it, which are only the corners of the
near plane's rect (the frustum's edges meet nowhere else in front of the eye). A box holding one of those corners holds
the eye's own pixels: OCC_EXTENT_EYE, nothing can hide it and it may cover the view. Else OCC_EXTENT_PART with the
extent (NDC) and the nearest w of the clipped box, or OCC_EXTENT_OUTSIDE when no part of it is in the frustum.
==================
*/
enum occExtent_t {
	OCC_EXTENT_OUTSIDE,
	OCC_EXTENT_PART,
	OCC_EXTENT_EYE
};

static ID_INLINE float R_OccFrustumSide( int plane, const idVec4 &c, float nearW ) {
	switch ( plane ) {
		case 0:		return c.w - nearW;
		case 1:		return c.w + c.x;
		case 2:		return c.w - c.x;
		case 3:		return c.w + c.y;
		default:	return c.w - c.y;
	}
}

// the near plane rect's corners (clip ( +-nearW, +-nearW, w = nearW )) in the space of mvp: rows 0, 1 and 3 of mvp
// ( m [p 1] = c ) solved for p; false where they can't be (no perspective view)
static bool R_OccNearCorners( const occMatrix_t &mvp, float nearW, idVec3 corners[4] ) {
	idMat3 a;
	idVec3 b;
	static const int rows[3] = { 0, 1, 3 };
	for ( int i = 0; i < 3; i++ ) {
		for ( int j = 0; j < 3; j++ ) {
			a[i][j] = mvp.m[ rows[i] ][j];
		}
		b[i] = mvp.m[ rows[i] ][3];
	}
	if ( !a.InverseSelf() ) {
		return false;
	}
	for ( int corner = 0; corner < 4; corner++ ) {
		const idVec3 target( ( ( corner & 1 ) ? nearW : -nearW ) - b[0], ( ( corner & 2 ) ? nearW : -nearW ) - b[1], nearW - b[2] );
		for ( int i = 0; i < 3; i++ ) {
			corners[corner][i] = a[i][0] * target[0] + a[i][1] * target[1] + a[i][2] * target[2];
		}
	}
	return true;
}

struct occClipExtent_t {
	float	minX, maxX, minY, maxY;		// NDC
	float	nearestW;
	bool	inside;
	occClipExtent_t() : minX( 1e30f ), maxX( -1e30f ), minY( 1e30f ), maxY( -1e30f ), nearestW( 1e30f ), inside( false ) {}
};

// a face of a convex volume (clip space, at most 8 vertices) clipped to the frustum, its vertices added to the extent
static void R_OccClipFace( const idVec4 *face, int numVerts, float nearW, occClipExtent_t &extent ) {
	idVec4 poly[2][16];
	int num = numVerts;
	int cur = 0;
	for ( int k = 0; k < numVerts; k++ ) {
		poly[0][k] = face[k];
	}
	for ( int plane = 0; plane < 5 && num > 0; plane++ ) {
		const idVec4 *in = poly[cur];
		idVec4 *out = poly[cur ^ 1];
		float side[16];
		for ( int i = 0; i < num; i++ ) {
			side[i] = R_OccFrustumSide( plane, in[i], nearW );
		}
		int kept = 0;
		for ( int i = 0; i < num; i++ ) {
			const int j = ( i + 1 ) % num;
			if ( side[i] >= 0.0f ) {
				out[ kept++ ] = in[i];
			}
			if ( ( side[i] >= 0.0f ) != ( side[j] >= 0.0f ) ) {
				const float t = side[i] / ( side[i] - side[j] );
				out[ kept++ ] = in[i] + ( in[j] - in[i] ) * t;
			}
		}
		num = kept;
		cur ^= 1;
	}
	for ( int i = 0; i < num; i++ ) {
		const idVec4 &c = poly[cur][i];
		const float w = Max( c.w, nearW );
		extent.minX = Min( extent.minX, c.x / w );
		extent.maxX = Max( extent.maxX, c.x / w );
		extent.minY = Min( extent.minY, c.y / w );
		extent.maxY = Max( extent.maxY, c.y / w );
		extent.nearestW = Min( extent.nearestW, w );
		extent.inside = true;
	}
}

static occExtent_t R_OccClippedBoxExtent( const occMatrix_t &mvp, const idBounds &bounds, const idVec4 clip[8], float nearW,
		float &minX, float &maxX, float &minY, float &maxY, float &nearestW ) {
	idVec3 nearCorners[4];
	if ( !R_OccNearCorners( mvp, nearW, nearCorners ) ) {
		return OCC_EXTENT_EYE;	// (no perspective view: give up)
	}
	const idVec3 size = bounds[1] - bounds[0];
	idBounds grown = bounds;
	grown.ExpandSelf( 0.001f * Max( size.x, Max( size.y, size.z ) ) + 0.01f );
	for ( int corner = 0; corner < 4; corner++ ) {
		if ( grown.ContainsPoint( nearCorners[corner] ) ) {
			return OCC_EXTENT_EYE;
		}
	}
	// the corner order of idBounds::ToPoints: bit 0 ^ bit 1 picks x, bit 1 y, bit 2 z
	static const int faces[6][4] = { { 0, 1, 2, 3 }, { 4, 5, 6, 7 }, { 0, 1, 5, 4 }, { 1, 2, 6, 5 }, { 2, 3, 7, 6 }, { 3, 0, 4, 7 } };
	occClipExtent_t extent;
	for ( int f = 0; f < 6; f++ ) {
		const idVec4 face[4] = { clip[ faces[f][0] ], clip[ faces[f][1] ], clip[ faces[f][2] ], clip[ faces[f][3] ] };
		R_OccClipFace( face, 4, nearW, extent );
	}
	minX = extent.minX;
	maxX = extent.maxX;
	minY = extent.minY;
	maxY = extent.maxY;
	nearestW = extent.nearestW;
	return extent.inside ? OCC_EXTENT_PART : OCC_EXTENT_OUTSIDE;
}

/*
===============================================================================

Occluder polygons of a static world model

===============================================================================
*/

class idOccluderModel {
public:
	struct poly_t {
		int				firstVert;
		int				numVerts;
		idPlane			plane;			// normal toward the drawn side
		bool			twoSided;
	};
	struct cluster_t {
		idBounds		bounds;
		int				firstPoly;
		int				numPolys;
	};

	const idRenderModel *	model;
	unsigned int		signature;
	idList<idVec3>		verts;
	// per polygon vertex k: the polygon across its edge k -> k + 1 when that edge is a seam the neighbour covers past
	// conservatively (the same edge in both, the neighbour in the plane or rising in front of this one), else -1
	idList<int>			edgeNeighbor;
	idList<poly_t>		polys;
	idList<cluster_t>	clusters;

	void				Build( const idRenderModel *model );
	static unsigned int	Signature( const idRenderModel *model );
};

/*
==================
idOccluderModel::Signature

Changes when the model's surfaces do (a reloaded model, another model at the same address).
==================
*/
unsigned int idOccluderModel::Signature( const idRenderModel *model ) {
	unsigned int sig = ( unsigned int )model->NumSurfaces() * 2654435761u;
	for ( int i = 0; i < model->NumSurfaces(); i++ ) {
		const modelSurface_t *surf = model->Surface( i );
		const unsigned long long tri = ( unsigned long long )( uintptr_t )surf->geometry;
		const unsigned long long shader = ( unsigned long long )( uintptr_t )surf->shader;
		sig = sig * 31u + ( unsigned int )( tri ^ ( tri >> 32 ) );
		sig = sig * 31u + ( unsigned int )( shader ^ ( shader >> 32 ) );
		if ( surf->geometry != NULL ) {
			sig = sig * 31u + ( unsigned int )surf->geometry->numIndexes * 7u + ( unsigned int )surf->geometry->numVerts;
		}
	}
	return sig;
}

/*
==================
idOccluderModel::Build

The triangles of the opaque surfaces (idMaterial::IsStaticOccluder), with their GPU facing: a front sided material
is drawn where the triangle appears clockwise, so the drawn side is the one (c - a) x (b - a) points to. Triangles
whose vertex normals disagree are left out. Coplanar triangles sharing an edge are merged greedily into convex polygons
(a slightly concave merge still rasterizes inside the polygon: the edge half planes of a polygon only meet inside it).
==================
*/
void idOccluderModel::Build( const idRenderModel *m ) {
	const double startTime = R_OccMicroseconds();
	model = m;
	signature = Signature( m );
	verts.Clear();
	edgeNeighbor.Clear();
	polys.Clear();
	clusters.Clear();
	idList<int> vertWeld;	// the welded position of each polygon vertex

	struct occTri_t {
		int			v[3];
		idVec3		normal;		// drawn side
		float		dist;
		float		area;
		bool		twoSided;
		bool		used;
	};

	idList<idVec3> pos;
	idHashIndex posHash( 16384, 16384 );
	idList<occTri_t> tris;
	int numAgainstNormals = 0;

	auto weld = [&]( const idVec3 &p ) -> int {
		unsigned int bits[3];
		memcpy( bits, p.ToFloatPtr(), sizeof( bits ) );
		const int key = ( int )( ( bits[0] * 73856093u ^ bits[1] * 19349663u ^ bits[2] * 83492791u ) & 0x7fffffffu );
		for ( int i = posHash.First( key ); i != -1; i = posHash.Next( i ) ) {
			if ( pos[i] == p ) {
				return i;
			}
		}
		const int index = pos.Append( p );
		posHash.Add( key, index );
		return index;
	};

	for ( int s = 0; s < m->NumSurfaces(); s++ ) {
		const modelSurface_t *surf = m->Surface( s );
		const srfTriangles_t *tri = surf->geometry;
		if ( surf->shader == NULL || !surf->shader->IsStaticOccluder() || tri == NULL || tri->verts == NULL || tri->indexes == NULL ) {
			continue;
		}
		const bool twoSided = ( surf->shader->GetCullType() == CT_TWO_SIDED );
		for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
			const idDrawVert &va = tri->verts[tri->indexes[j + 0]];
			const idDrawVert &vb = tri->verts[tri->indexes[j + 1]];
			const idDrawVert &vc = tri->verts[tri->indexes[j + 2]];
			idVec3 normal = ( vc.xyz - va.xyz ).Cross( vb.xyz - va.xyz );
			const float length = normal.Normalize();
			if ( length < 0.1f ) {
				continue;	// degenerate
			}
			if ( !twoSided ) {
				const idVec3 vertexNormals = va.normal + vb.normal + vc.normal;
				if ( vertexNormals * normal < 1.5f ) {
					numAgainstNormals++;
					continue;	// the vertex normals don't say the same: leave it out
				}
			}
			occTri_t t;
			t.v[0] = weld( va.xyz );
			t.v[1] = weld( vb.xyz );
			t.v[2] = weld( vc.xyz );
			if ( t.v[0] == t.v[1] || t.v[1] == t.v[2] || t.v[2] == t.v[0] ) {
				continue;
			}
			t.normal = normal;
			t.dist = normal * va.xyz;
			t.area = length * 0.5f;
			t.twoSided = twoSided;
			t.used = false;
			tris.Append( t );
		}
	}
	if ( tris.Num() == 0 ) {
		return;
	}
	const int numTris = tris.Num();

	// directed edges: the triangle with the edge v0 -> v1 in its winding
	struct edge_t {
		int		v0, v1;
		int		tri;
	};
	idList<edge_t> edges;
	edges.SetNum( tris.Num() * 3 );
	idHashIndex edgeHash( 16384, tris.Num() * 3 );
	for ( int i = 0; i < tris.Num(); i++ ) {
		for ( int k = 0; k < 3; k++ ) {
			edge_t &e = edges[i * 3 + k];
			e.v0 = tris[i].v[k];
			e.v1 = tris[i].v[( k + 1 ) % 3];
			e.tri = i;
			edgeHash.Add( edgeHash.GenerateKey( e.v0, e.v1 ), i * 3 + k );
		}
	}

	// largest triangles first: they make the polygons
	idList<int> order;
	order.SetNum( tris.Num() );
	for ( int i = 0; i < tris.Num(); i++ ) {
		order[i] = i;
	}
	std::sort( order.Ptr(), order.Ptr() + order.Num(), [&]( int a, int b ) {
		return tris[a].area > tris[b].area;
	} );

	int loop[OCC_MAX_POLY_VERTS];
	for ( int oi = 0; oi < order.Num(); oi++ ) {
		occTri_t &start = tris[order[oi]];
		if ( start.used ) {
			continue;
		}
		start.used = true;
		int numLoop = 3;
		loop[0] = start.v[0];
		loop[1] = start.v[1];
		loop[2] = start.v[2];
		// the loop's winding normal: (b - a) x (c - a), the opposite of the drawn side
		const idVec3 winding = -start.normal;

		bool grown = true;
		while ( grown && numLoop < OCC_MAX_POLY_VERTS ) {
			grown = false;
			for ( int i = 0; i < numLoop && !grown; i++ ) {
				const int a = loop[i];
				const int b = loop[( i + 1 ) % numLoop];
				// the neighbour has the edge b -> a
				for ( int e = edgeHash.First( edgeHash.GenerateKey( b, a ) ); e != -1; e = edgeHash.Next( e ) ) {
					if ( edges[e].v0 != b || edges[e].v1 != a ) {
						continue;
					}
					occTri_t &n = tris[edges[e].tri];
					if ( n.used || n.twoSided != start.twoSided || n.normal * start.normal < OCC_PLANE_NORMAL_EPSILON
							|| idMath::Fabs( n.dist - start.dist ) > OCC_PLANE_DIST_EPSILON ) {
						continue;
					}
					int q = -1;
					for ( int k = 0; k < 3; k++ ) {
						if ( n.v[k] != a && n.v[k] != b ) {
							q = n.v[k];
						}
					}
					bool inLoop = ( q == -1 );
					for ( int k = 0; k < numLoop && !inLoop; k++ ) {
						inLoop = ( loop[k] == q );
					}
					if ( inLoop ) {
						continue;
					}
					// convex at a, q and b with q between a and b
					const idVec3 &pPrev = pos[loop[( i + numLoop - 1 ) % numLoop]];
					const idVec3 &pA = pos[a];
					const idVec3 &pQ = pos[q];
					const idVec3 &pB = pos[b];
					const idVec3 &pNext = pos[loop[( i + 2 ) % numLoop]];
					auto convex = [&]( const idVec3 &p0, const idVec3 &p1, const idVec3 &p2 ) {
						const idVec3 e0 = p1 - p0;
						const idVec3 e1 = p2 - p1;
						return e0.Cross( e1 ) * winding >= -1e-4f * e0.Length() * e1.Length();
					};
					if ( !convex( pPrev, pA, pQ ) || !convex( pA, pQ, pB ) || !convex( pQ, pB, pNext ) ) {
						continue;
					}
					for ( int k = numLoop; k > i + 1; k-- ) {
						loop[k] = loop[k - 1];
					}
					loop[i + 1] = q;
					numLoop++;
					n.used = true;
					grown = true;
					break;
				}
			}
		}

		// area of the polygon
		idVec3 areaVec = vec3_zero;
		for ( int k = 1; k + 1 < numLoop; k++ ) {
			areaVec += ( pos[loop[k]] - pos[loop[0]] ).Cross( pos[loop[k + 1]] - pos[loop[0]] );
		}
		if ( areaVec.Length() * 0.5f < OCC_MIN_POLY_AREA ) {
			continue;
		}

		poly_t &p = polys.Alloc();
		p.firstVert = verts.Num();
		p.numVerts = numLoop;
		p.plane.SetNormal( start.normal );
		p.plane.SetDist( start.dist );
		p.twoSided = start.twoSided;
		for ( int k = 0; k < numLoop; k++ ) {
			verts.Append( pos[loop[k]] );
			vertWeld.Append( loop[k] );
		}
	}

	// clusters of nearby polygons (Morton order of the centers) for culling them together
	idBounds bounds;
	bounds.Clear();
	for ( int i = 0; i < verts.Num(); i++ ) {
		bounds.AddPoint( verts[i] );
	}
	const idVec3 size = bounds[1] - bounds[0];
	auto spread = []( unsigned int x ) {
		x &= 0x3ff;
		x = ( x | ( x << 16 ) ) & 0x030000ff;
		x = ( x | ( x << 8 ) ) & 0x0300f00f;
		x = ( x | ( x << 4 ) ) & 0x030c30c3;
		x = ( x | ( x << 2 ) ) & 0x09249249;
		return x;
	};
	idList<unsigned int> codes;
	codes.SetNum( polys.Num() );
	for ( int i = 0; i < polys.Num(); i++ ) {
		idVec3 center = vec3_zero;
		for ( int k = 0; k < polys[i].numVerts; k++ ) {
			center += verts[polys[i].firstVert + k];
		}
		center /= ( float )polys[i].numVerts;
		unsigned int c[3];
		for ( int k = 0; k < 3; k++ ) {
			c[k] = ( size[k] > 0.0f ) ? ( unsigned int )idMath::ClampFloat( 0.0f, 1023.0f, ( center[k] - bounds[0][k] ) / size[k] * 1023.0f ) : 0;
		}
		codes[i] = spread( c[0] ) | ( spread( c[1] ) << 1 ) | ( spread( c[2] ) << 2 );
	}
	idList<int> polyOrder;
	polyOrder.SetNum( polys.Num() );
	for ( int i = 0; i < polys.Num(); i++ ) {
		polyOrder[i] = i;
	}
	std::sort( polyOrder.Ptr(), polyOrder.Ptr() + polyOrder.Num(), [&]( int a, int b ) {
		return codes[a] < codes[b];
	} );
	idList<poly_t> sorted;
	sorted.SetNum( polys.Num() );
	for ( int i = 0; i < polys.Num(); i++ ) {
		sorted[i] = polys[polyOrder[i]];
	}
	polys = sorted;

	// The seams: the polygons are made of the model's triangles, so two polygons that meet share whole triangle edges,
	// in opposite windings. A pixel across such an edge is covered by the two of them (when both are drawn: the
	// neighbour seen from the front), and where the neighbour lies in the plane or rises in front of it (a valley, a
	// room's corner) the plane carried past the edge is as far as the neighbour or farther: its depth stays
	// conservative. A ridge (the neighbour falling away) is left as an outline.
	edgeNeighbor.SetNum( verts.Num() );
	{
		idHashIndex seamHash( 16384, verts.Num() );
		for ( int pi = 0; pi < polys.Num(); pi++ ) {
			const poly_t &p = polys[pi];
			for ( int k = 0; k < p.numVerts; k++ ) {
				const int a = vertWeld[p.firstVert + k];
				const int b = vertWeld[p.firstVert + ( k + 1 ) % p.numVerts];
				seamHash.Add( seamHash.GenerateKey( a, b ), p.firstVert + k );
			}
		}
		// the polygon of each vertex slot
		idList<int> slotPoly;
		slotPoly.SetNum( verts.Num() );
		for ( int pi = 0; pi < polys.Num(); pi++ ) {
			for ( int k = 0; k < polys[pi].numVerts; k++ ) {
				slotPoly[polys[pi].firstVert + k] = pi;
			}
		}
		for ( int pi = 0; pi < polys.Num(); pi++ ) {
			const poly_t &p = polys[pi];
			for ( int k = 0; k < p.numVerts; k++ ) {
				const int slot = p.firstVert + k;
				edgeNeighbor[slot] = -1;
				const int a = vertWeld[slot];
				const int b = vertWeld[p.firstVert + ( k + 1 ) % p.numVerts];
				for ( int s = seamHash.First( seamHash.GenerateKey( b, a ) ); s != -1; s = seamHash.Next( s ) ) {
					const int qi = slotPoly[s];
					const poly_t &q = polys[qi];
					if ( qi == pi || vertWeld[s] != b || vertWeld[q.firstVert + ( s - q.firstVert + 1 ) % q.numVerts] != a ) {
						continue;
					}
					if ( p.twoSided || q.twoSided ) {
						break;	// no front to tell a valley from a ridge
					}
					// how far the neighbour reaches in front of ( > 0 ) or behind this polygon's plane
					float rise = 0.0f;
					for ( int j = 0; j < q.numVerts; j++ ) {
						const float d = p.plane.Distance( verts[q.firstVert + j] );
						if ( idMath::Fabs( d ) > idMath::Fabs( rise ) ) {
							rise = d;
						}
					}
					if ( rise >= -OCC_PLANE_DIST_EPSILON ) {
						edgeNeighbor[slot] = qi;
					}
					break;
				}
			}
		}
	}

	for ( int first = 0; first < polys.Num(); first += OCC_CLUSTER_POLYS ) {
		cluster_t &c = clusters.Alloc();
		c.firstPoly = first;
		c.numPolys = Min( OCC_CLUSTER_POLYS, polys.Num() - first );
		c.bounds.Clear();
		for ( int i = first; i < first + c.numPolys; i++ ) {
			for ( int k = 0; k < polys[i].numVerts; k++ ) {
				c.bounds.AddPoint( verts[polys[i].firstVert + k] );
			}
		}
	}

	verts.Condense();
	edgeNeighbor.Condense();
	polys.Condense();
	clusters.Condense();

	if ( r_showCulling.GetBool() ) {
		common->Printf( "occluders of %s: %i triangles (%i left out against their vertex normals) -> %i polygons, %i clusters in %i us\n",
			m->Name(), numTris, numAgainstNormals, polys.Num(), clusters.Num(), ( int )( R_OccMicroseconds() - startTime ) );
	}
}

/*
===============================================================================

idOcclusionCulling

===============================================================================
*/

idOcclusionCulling::idOcclusionCulling() :
	activeView( NULL ),
	activeViewCount( -1 ),
	judgedView( NULL ),
	viewMicroSec( 0 ),
	beginWorth( 0.0f ),
	idleViews( 0 ),
	sleepViews( 0 ),
	lastCostMicroSec( 0 ),
	lastDrawsSaved( 0 ),
	lastDrawn( false ),
	asleep( false ),
	nearW( 1.0f ),
	width( 0 ),
	height( 0 ),
	blocksWide( 0 ),
	blocksHigh( 0 ),
	occluderClipW( 1.0f ),
	lastOccluderPolys( 0 ),
	modelHash( 256, 256 ) {
	memset( &worldMVP, 0, sizeof( worldMVP ) );
	memset( targets, 0, sizeof( targets ) );
}

/*
==================
idOcclusionCulling::Clear
==================
*/
void idOcclusionCulling::Clear( void ) {
	activeView = NULL;
	models.DeleteContents( true );
	modelHash.Clear();
}

/*
==================
idOcclusionCulling::ForgetModel
==================
*/
void idOcclusionCulling::ForgetModel( const idRenderModel *model ) {
	const int key = modelHash.GenerateKey( ( int )( ( uintptr_t )model >> 4 ), 0 );
	for ( int i = modelHash.First( key ); i != -1; i = modelHash.Next( i ) ) {
		if ( models[i]->model == model ) {
			// (the slot stays, a freed model never matches it again)
			models[i]->model = NULL;
			models[i]->verts.Clear();
			models[i]->edgeNeighbor.Clear();
			models[i]->polys.Clear();
			models[i]->clusters.Clear();
		}
	}
	activeView = NULL;
}

/*
==================
idOcclusionCulling::IsActive
==================
*/
bool idOcclusionCulling::IsActive( void ) const {
	return activeView != NULL && activeView == tr.viewDef && activeViewCount == tr.viewCount;
}

/*
==================
idOcclusionCulling::OccluderModelFor
==================
*/
idOccluderModel *idOcclusionCulling::OccluderModelFor( const idRenderModel *model ) {
	const int key = modelHash.GenerateKey( ( int )( ( uintptr_t )model >> 4 ), 0 );
	for ( int i = modelHash.First( key ); i != -1; i = modelHash.Next( i ) ) {
		if ( models[i]->model == model ) {
			if ( models[i]->signature != idOccluderModel::Signature( model ) ) {
				models[i]->Build( model );
			}
			return models[i];
		}
	}
	idOccluderModel *om = new idOccluderModel;
	om->Build( model );
	modelHash.Add( key, models.Append( om ) );
	return om;
}

/*
==================
idOcclusionCulling::BeginView
==================
*/
void idOcclusionCulling::BeginView( const viewDef_t *viewDef ) {
	activeView = NULL;
	judgedView = NULL;
	if ( !viewDef->isSubview ) {
		lastDrawn = false;
		asleep = false;
	}
	if ( r_useOcclusionCulling.GetInteger() == 0 || viewDef->isSubview || viewDef->isMirror || viewDef->obliqueNearPlane
			|| viewDef->areaNum < 0 || viewDef->renderWorld == NULL || R_ShouldDisableEntityCullingForLevelshot()
			|| tr.primaryRenderView.globalMaterial != NULL || r_materialOverride.GetString()[0] != '\0' ) {
		return;
	}

	// r_useOcclusionCulling 1: the last views' buffers were not worth their time (EndView); set again, it asks again
	if ( r_useOcclusionCulling.IsModified() ) {
		r_useOcclusionCulling.ClearModified();
		idleViews = 0;
		sleepViews = 0;
	}
	if ( r_useOcclusionCulling.GetInteger() == 1 && sleepViews > 0 ) {
		sleepViews--;
		asleep = true;
		return;
	}

	const double startTime = R_OccMicroseconds();

	// the GPU clips everything closer than the near plane: occluders there are no occluders (a camera against a
	// wall), a box reaching it counts as seen. The projection's [14] is -2 zNear (R_SetupProjection).
	nearW = Max( -viewDef->projectionMatrix[14] * 0.5f, 0.01f );
	occluderClipW = nearW * OCC_NEAR_CLIP_SCALE;

	const float viewWidth = ( float )viewDef->viewport.x2 - ( float )viewDef->viewport.x1;
	const float viewHeight = ( float )viewDef->viewport.y2 - ( float )viewDef->viewport.y1;
	if ( viewWidth < 1.0f || viewHeight < 1.0f ) {
		return;
	}
	width = MAX_WIDTH;
	height = idMath::FtoiFast( width * viewHeight / viewWidth );
	height = idMath::ClampInt( BLOCK_SIZE * 4, MAX_HEIGHT, ( height + BLOCK_SIZE - 1 ) & ~( BLOCK_SIZE - 1 ) );
	blocksWide = width >> BLOCK_SHIFT;
	blocksHigh = height >> BLOCK_SHIFT;
	memset( depth, 0, width * height * sizeof( depth[0] ) );

	const float toBufferX = ( float )width / viewWidth;
	const float toBufferY = ( float )height / viewHeight;

	R_OccMatrixForSpace( viewDef->worldSpace.modelViewMatrix, worldMVP );

	// The view's occluders first (a model seen for the first time builds its polygons here), then their clusters
	// drawn in chunks by the front end's threads. A pixel keeps the largest 1/w written to it, whatever the order,
	// so a worker draws into a buffer of its own and the buffers are joined by the larger value: the same buffer
	// as one thread draws.
	draws.SetNum( 0, false );
	int numClusters = 0;
	for ( const viewEntity_t *vEnt = viewDef->viewEntitys; vEnt != NULL; vEnt = vEnt->next ) {
		if ( vEnt->scissorRect.IsEmpty() ) {
			continue;
		}
		// the static world and the static models of entities big enough to hide something (rocks, machines,
		// walls made of models): drawn where they are this view, so a mover or an open door is no occluder elsewhere
		const idRenderEntityLocal *def = vEnt->entityDef;
		const renderEntity_t &parms = def->parms;
		if ( parms.hModel == NULL || parms.hModel->IsDynamicModel() != DM_STATIC
				|| parms.customShader != NULL || parms.customSkin != NULL || parms.weaponDepthHack || parms.modelDepthHack != 0.0f
				|| vEnt->weaponDepthHack || parms.suppressSurfaceInViewID != 0 || parms.allowSurfaceInViewID != 0 || parms.suppressSurfaceMask != 0
				|| parms.onlyVisibleInSpirit || parms.onlyInvisibleInSpirit ) {
			continue;
		}
		if ( !parms.hModel->IsStaticWorldModel() ) {
			const idBounds &b = def->referenceBounds;
			if ( b.IsCleared() || Max( b[1].x - b[0].x, Max( b[1].y - b[0].y, b[1].z - b[0].z ) ) < 48.0f ) {
				continue;
			}
		}
		const idOccluderModel *om = OccluderModelFor( parms.hModel );
		if ( om->polys.Num() == 0 ) {
			continue;
		}

		occluderDraw_t draw;
		draw.om = om;
		R_OccMatrixForSpace( vEnt->modelViewMatrix, draw.mvp );
		R_GlobalPointToLocal( vEnt->modelMatrix, viewDef->renderView.vieworg, draw.localViewOrigin );

		// only where the model is seen through the portals (anything elsewhere is behind the walls around them)
		const int rx1 = Max( 0, idMath::FtoiFast( idMath::Floor( vEnt->scissorRect.x1 * toBufferX ) ) - 1 );
		const int ry1 = Max( 0, idMath::FtoiFast( idMath::Floor( vEnt->scissorRect.y1 * toBufferY ) ) - 1 );
		const int rx2 = Min( width - 1, idMath::FtoiFast( idMath::Ceil( ( vEnt->scissorRect.x2 + 1 ) * toBufferX ) ) );
		const int ry2 = Min( height - 1, idMath::FtoiFast( idMath::Ceil( ( vEnt->scissorRect.y2 + 1 ) * toBufferY ) ) );
		if ( rx1 > rx2 || ry1 > ry2 ) {
			continue;
		}
		draw.rx1 = rx1;
		draw.ry1 = ry1;
		draw.rx2 = rx2;
		draw.ry2 = ry2;
		draws.Append( draw );
		numClusters += om->clusters.Num();
	}

	// a few dozen chunks a view: a worker on a slow core holds one small chunk, the rest goes to the others
	const int threads = ( numClusters >= OCC_JOB_MIN_CLUSTERS && ( lastOccluderPolys >= OCC_JOB_MIN_POLYS || r_showCulling.GetInteger() >= 3 ) )
		? R_FrontEndJobThreads() : 1;
	const int chunkClusters = ( threads > 1 ) ? Max( OCC_JOB_CHUNK_CLUSTERS, ( numClusters + OCC_JOB_MAX_CHUNKS - 1 ) / OCC_JOB_MAX_CHUNKS ) : numClusters;
	chunks.SetNum( 0, false );
	for ( int i = 0; i < draws.Num(); i++ ) {
		const int modelClusters = draws[i].om->clusters.Num();
		for ( int first = 0; first < modelClusters; first += chunkClusters ) {
			occluderChunk_t chunk;
			chunk.draw = i;
			chunk.firstCluster = first;
			chunk.numClusters = Min( chunkClusters, modelClusters - first );
			chunks.Append( chunk );
		}
	}
	targets[0].depth = depth;
	for ( int i = 0; i < MAX_FRONT_END_JOB_THREADS; i++ ) {
		targets[i].minY = height;
		targets[i].maxY = -1;
		targets[i].polys = 0;
	}
	if ( threads > 1 ) {
		for ( int i = 1; i < threads; i++ ) {
			if ( targets[i].depth == NULL ) {
				targets[i].depth = ( float * )Mem_ClearedAlloc( MAX_WIDTH * MAX_HEIGHT * sizeof( float ) );
			}
		}
		R_RunFrontEndJobs( chunks.Num(), DrawChunkJob, this );
		// join the workers' rows into the buffer and leave them zero for the next view
		for ( int i = 1; i < threads; i++ ) {
			occluderTarget_t &target = targets[i];
			for ( int y = target.minY; y <= target.maxY; y++ ) {
				float *to = &depth[y * width];
				float *from = &target.depth[y * width];
				for ( int x = 0; x < width; x++ ) {
					to[x] = from[x] > to[x] ? from[x] : to[x];
				}
				memset( from, 0, width * sizeof( from[0] ) );
			}
		}
	} else {
		for ( int i = 0; i < chunks.Num(); i++ ) {
			DrawChunkJob( i, 0, this );
		}
	}
	int polys = 0;
	for ( int i = 0; i < MAX_FRONT_END_JOB_THREADS; i++ ) {
		polys += targets[i].polys;
	}
	tr.pc.c_occluderPolys += polys;
	lastOccluderPolys = polys;
	if ( threads > 1 && r_showCulling.GetInteger() >= 3 ) {
		// the check: the same chunks drawn by this thread alone give the same buffer, bit for bit
		static float *alone;
		if ( alone == NULL ) {
			alone = ( float * )Mem_ClearedAlloc( MAX_WIDTH * MAX_HEIGHT * sizeof( float ) );
		}
		memset( alone, 0, width * height * sizeof( alone[0] ) );
		occluderTarget_t target;
		target.depth = alone;
		target.minY = height;
		target.maxY = -1;
		target.polys = 0;
		for ( int i = 0; i < chunks.Num(); i++ ) {
			DrawOccluderClusters( target, draws[chunks[i].draw], chunks[i].firstCluster, chunks[i].numClusters );
		}
		int differ = ( target.polys != polys ) ? 1 : 0;
		for ( int i = 0; i < width * height; i++ ) {
			differ += ( memcmp( &alone[i], &depth[i], sizeof( alone[0] ) ) != 0 ) ? 1 : 0;
		}
		bool shared = false;
		for ( int i = 1; i < threads; i++ ) {
			shared |= ( targets[i].polys > 0 );
		}
		occJobViews++;
		occJobViewsShared += shared ? 1 : 0;
		occJobPixelsDiffer += differ;
	}

	BuildBlocks();
	activeView = viewDef;
	activeViewCount = tr.viewCount;
	if ( r_showCulling.GetInteger() >= 2 ) {
		WriteDebugImage( "occlusion.pgm" );
	}

	viewMicroSec = ( int )( R_OccMicroseconds() - startTime );
	beginWorth = R_OccHiddenWorth();
	judgedView = viewDef;
	lastDrawn = true;
	tr.pc.c_occlusionMicroSec += viewMicroSec;
}

/*
==================
idOcclusionCulling::EndView

When nothing asks the view's buffer any more: was it worth the processor's time. With r_useOcclusionCulling 1 the
buffer is not drawn for the next views after a few that were not, but for one in OCC_SLEEP_VIEWS to ask again.
==================
*/
void idOcclusionCulling::EndView( const viewDef_t *viewDef ) {
	if ( judgedView == NULL || judgedView != viewDef ) {
		return;
	}
	judgedView = NULL;
	const float drawsSaved = R_OccHiddenWorth() - beginWorth;
	lastCostMicroSec = viewMicroSec;
	lastDrawsSaved = idMath::FtoiFast( drawsSaved );
	if ( drawsSaved * OCC_DRAW_MICROSEC >= ( float )viewMicroSec ) {
		idleViews = 0;
	} else if ( ++idleViews >= OCC_IDLE_VIEWS ) {
		// (the view after the sleep asks again: worth it, and the buffer is back; not, and the sleep goes on)
		idleViews = OCC_IDLE_VIEWS;
		sleepViews = OCC_SLEEP_VIEWS;
	}
}

/*
==================
idOcclusionCulling::DrawChunkJob

A job of R_RunFrontEndJobs: thread 0 is the thread that began the view.
==================
*/
void idOcclusionCulling::DrawChunkJob( int index, int thread, void *data ) {
	idOcclusionCulling *self = ( idOcclusionCulling * )data;
	const occluderChunk_t &chunk = self->chunks[index];
	self->DrawOccluderClusters( self->targets[thread], self->draws[chunk.draw], chunk.firstCluster, chunk.numClusters );
}

/*
==================
idOcclusionCulling::DrawOccluderClusters
==================
*/
void idOcclusionCulling::DrawOccluderClusters( occluderTarget_t &target, const occluderDraw_t &draw, int firstCluster, int numClusters ) const {
	const idOccluderModel *om = draw.om;
	const occMatrix_t &mvp = draw.mvp;
	const idVec3 &localViewOrigin = draw.localViewOrigin;
	const float clipW = occluderClipW;
	const int rx1 = draw.rx1, ry1 = draw.ry1, rx2 = draw.rx2, ry2 = draw.ry2;
	idVec4 clip[OCC_MAX_POLY_VERTS * 2];
	idVec4 clipped[OCC_MAX_POLY_VERTS * 2];
	bool seam[OCC_MAX_POLY_VERTS * 2];			// the edge from vertex k is a seam its neighbour covers past
	bool clippedSeam[OCC_MAX_POLY_VERTS * 2];
	screenVert_t screen[OCC_MAX_POLY_VERTS * 2];

	// the matrix by columns: a vertex is then three multiplications and additions of four numbers at a time
	float col[4][4];
	for ( int r = 0; r < 4; r++ ) {
		for ( int j = 0; j < 4; j++ ) {
			col[j][r] = mvp.m[r][j];
		}
	}

	for ( int c = firstCluster; c < firstCluster + numClusters; c++ ) {
		const idOccluderModel::cluster_t &cluster = om->clusters[c];
		if ( R_OccCullBounds( mvp, cluster.bounds ) ) {
			continue;
		}
		for ( int pi = cluster.firstPoly; pi < cluster.firstPoly + cluster.numPolys; pi++ ) {
			const idOccluderModel::poly_t &poly = om->polys[pi];
			if ( !poly.twoSided && poly.plane.Distance( localViewOrigin ) <= 0.01f ) {
				continue;	// seen from behind: the GPU culls it
			}
			const idVec3 *v = &om->verts[poly.firstVert];
			int outside = 0x3f;
			bool behind = false;
			for ( int k = 0; k < poly.numVerts; k++ ) {
				// a seam only where the neighbour is drawn too: seen from its front
				const int neighbor = om->edgeNeighbor[poly.firstVert + k];
				seam[k] = neighbor >= 0 && om->polys[neighbor].plane.Distance( localViewOrigin ) > 0.01f;
				idVec4 &cv = clip[k];
				float *cvr = cv.ToFloatPtr();
				const float vx = v[k].x, vy = v[k].y, vz = v[k].z;
				for ( int r = 0; r < 4; r++ ) {
					cvr[r] = col[0][r] * vx + col[1][r] * vy + col[2][r] * vz + col[3][r];
				}
				int bits = 0;
				bits |= ( cv.x > -cv.w ) ? 0 : 1;
				bits |= ( cv.x < cv.w ) ? 0 : 2;
				bits |= ( cv.y > -cv.w ) ? 0 : 4;
				bits |= ( cv.y < cv.w ) ? 0 : 8;
				bits |= ( cv.w >= clipW ) ? 0 : 16;
				outside &= bits;
				behind |= ( cv.w < clipW );
			}
			if ( outside != 0 ) {
				continue;	// all corners outside one plane
			}

			// clip to w >= clipW: what is left of an edge keeps its seam, the cut along the near plane is an outline
			const idVec4 *in = clip;
			const bool *inSeam = seam;
			int numIn = poly.numVerts;
			if ( behind ) {
				int numOut = 0;
				for ( int k = 0; k < numIn; k++ ) {
					const idVec4 &a = in[k];
					const idVec4 &b = in[( k + 1 ) % numIn];
					const float da = a.w - clipW;
					const float db = b.w - clipW;
					if ( da >= 0.0f ) {
						clippedSeam[numOut] = seam[k];
						clipped[numOut++] = a;
					}
					if ( ( da >= 0.0f ) != ( db >= 0.0f ) ) {
						const float f = da / ( da - db );
						clipped[numOut] = a + ( b - a ) * f;
						clipped[numOut].w = clipW;
						clippedSeam[numOut] = ( da < 0.0f ) ? seam[k] : false;
						numOut++;
					}
				}
				if ( numOut < 3 ) {
					continue;
				}
				in = clipped;
				inSeam = clippedSeam;
				numIn = numOut;
			}

			for ( int k = 0; k < numIn; k++ ) {
				const float invW = 1.0f / in[k].w;
				screen[k].x = ( in[k].x * invW * 0.5f + 0.5f ) * width;
				screen[k].y = ( in[k].y * invW * 0.5f + 0.5f ) * height;
				screen[k].d = invW;
			}
			DrawPolygon( target, screen, inSeam, numIn, rx1, ry1, rx2, ry2 );
		}
	}
}

/*
==================
idOcclusionCulling::DrawPolygon

Writes the pixels the convex polygon covers completely, each with the smallest 1/w its plane has in it. Across a seam
(seam[k]: the edge from vertex k, which the neighbouring polygon covers past) a pixel whose center is inside counts:
the two of them cover it, and the plane carried past the edge is not nearer than the neighbour there.
==================
*/
void idOcclusionCulling::DrawPolygon( occluderTarget_t &target, const screenVert_t *v, const bool *seam, int numVerts, int rx1, int ry1, int rx2, int ry2 ) const {
	float minX = v[0].x, maxX = v[0].x, minY = v[0].y, maxY = v[0].y, maxD = v[0].d;
	double area2 = 0.0;
	for ( int j = numVerts - 1, k = 0; k < numVerts; j = k++ ) {
		const screenVert_t &a = v[j];
		const screenVert_t &b = v[k];
		minX = Min( minX, b.x );
		maxX = Max( maxX, b.x );
		minY = Min( minY, b.y );
		maxY = Max( maxY, b.y );
		maxD = Max( maxD, b.d );
		area2 += ( double )a.x * b.y - ( double )b.x * a.y;
	}
	bool anySeam = false;
	for ( int k = 0; k < numVerts; k++ ) {
		anySeam |= seam[k];
	}
	// Covers no whole pixel: smaller than one, or thinner than one. (A convex polygon of the area A and the longest
	// chord D is nowhere wider than 2 A / D across, and one that holds a pixel is at least a pixel across; D is at
	// least the longer side of its bounds.) One with a seam may still take a pixel by its center.
	if ( idMath::Fabs( ( float )area2 ) < 1e-3f || ( !anySeam && ( maxX - minX < 1.0f || maxY - minY < 1.0f || idMath::Fabs( ( float )area2 ) < 2.0f
			|| idMath::Fabs( ( float )area2 ) < Max( maxX - minX, maxY - minY ) ) ) ) {
		return;
	}
	const int y0 = Max( ry1, ( int )floorf( minY ) );
	const int y1 = Min( ry2, ( int )ceilf( maxY ) - 1 );
	const int x0 = Max( rx1, ( int )floorf( minX ) );
	const int x1 = Min( rx2, ( int )ceilf( maxX ) - 1 );
	if ( y0 > y1 || x0 > x1 ) {
		return;
	}

	// Edge functions, positive inside: a x + b y + c, not normalized. Inside an edge: the pixel's worst corner by
	// OCC_EDGE_EPSILON pixels (that times the edge's length, here |dx| + |dy|, never less than the length), or its
	// center across a seam (a hair inclusive, so that a center on the seam is taken by both polygons). Solved for x in
	// a row an edge is a line x = slope * y + icpt: a left edge (a > 0) is the least x of the row, a right one the
	// greatest. So a row takes the largest of the left lines and the smallest of the right ones and rounds twice (it
	// took a square root an edge, and a division and a rounding an edge a row). A horizontal edge bounds the rows.
	const double orientation = ( area2 > 0.0 ) ? 1.0 : -1.0;
	double leftSlope[OCC_MAX_POLY_VERTS * 2], leftIcpt[OCC_MAX_POLY_VERTS * 2];
	double rightSlope[OCC_MAX_POLY_VERTS * 2], rightIcpt[OCC_MAX_POLY_VERTS * 2];
	int numLeft = 0, numRight = 0;
	int yFirst = y0, yLast = y1;
	for ( int j = numVerts - 1, k = 0; k < numVerts; j = k++ ) {
		// the edge from the vertex j: its seam is seam[j]
		const screenVert_t &a = v[j];
		const screenVert_t &b = v[k];
		const double dx = ( double )b.x - a.x;
		const double dy = ( double )b.y - a.y;
		const double length = fabs( dx ) + fabs( dy );
		if ( length < 1e-6 ) {
			continue;
		}
		const double ea = -dy * orientation;
		const double eb = dx * orientation;
		double ox, oy, epsilon;
		if ( seam[j] ) {
			ox = oy = 0.5;
			epsilon = -1e-4 * length;
		} else {
			ox = ( ea < 0.0 ) ? 1.0 : 0.0;
			oy = ( eb < 0.0 ) ? 1.0 : 0.0;
			epsilon = OCC_EDGE_EPSILON * length;
		}
		// a x + ( b y + c ) >= 0 for the pixel x, y
		const double ec = -( ea * a.x + eb * a.y ) + ea * ox + eb * oy - epsilon;
		if ( fabs( ea ) > 1e-9 * length ) {
			const double toX = -1.0 / ea;
			if ( ea > 0.0 ) {
				leftSlope[numLeft] = eb * toX;
				leftIcpt[numLeft++] = ec * toX;
			} else {
				rightSlope[numRight] = eb * toX;
				rightIcpt[numRight++] = ec * toX;
			}
		} else {
			// b y + c >= 0 (b is not zero: the edge has a length)
			const double yEdge = -ec / eb;
			if ( eb > 0.0 ) {
				if ( yEdge > yFirst ) {
					yFirst = ( yEdge > y1 ) ? ( y1 + 1 ) : ( int )ceil( yEdge );
				}
			} else if ( yEdge < yLast ) {
				yLast = ( yEdge < y0 ) ? ( y0 - 1 ) : ( int )floor( yEdge );
			}
		}
	}

	// 1/w over the screen: the plane through three vertices spanning a large triangle (the farthest vertex from the
	// first one, then the one farthest from the line between them)
	const int i0 = 0;
	int i1 = 1;
	double best = -1.0;
	for ( int k = 1; k < numVerts; k++ ) {
		const double dx = ( double )v[k].x - v[i0].x, dy = ( double )v[k].y - v[i0].y;
		if ( dx * dx + dy * dy > best ) {
			best = dx * dx + dy * dy;
			i1 = k;
		}
	}
	int i2 = ( i1 == 1 ) ? 2 : 1;
	best = -1.0;
	for ( int k = 1; k < numVerts; k++ ) {
		if ( k == i1 ) {
			continue;
		}
		const double t = fabs( ( ( double )v[i1].x - v[i0].x ) * ( ( double )v[k].y - v[i0].y ) - ( ( double )v[k].x - v[i0].x ) * ( ( double )v[i1].y - v[i0].y ) );
		if ( t > best ) {
			best = t;
			i2 = k;
		}
	}
	const double ax = v[i1].x - v[i0].x, ay = v[i1].y - v[i0].y, ad = v[i1].d - v[i0].d;
	const double bx = v[i2].x - v[i0].x, by = v[i2].y - v[i0].y, bd = v[i2].d - v[i0].d;
	const double det = ax * by - bx * ay;
	if ( idMath::Fabs( ( float )det ) < 0.5f ) {
		return;
	}
	const double planeA = ( ad * by - bd * ay ) / det;
	const double planeB = ( ax * bd - bx * ad ) / det;
	const double planeC = v[i0].d - planeA * v[i0].x - planeB * v[i0].y;
	// the corner of a pixel with the smallest 1/w
	const double cornerX = ( planeA < 0.0 ) ? 1.0 : 0.0;
	const double cornerY = ( planeB < 0.0 ) ? 1.0 : 0.0;

	target.minY = Min( target.minY, y0 );
	target.maxY = Max( target.maxY, y1 );
	float *const targetDepth = target.depth;
	const float rowA = ( float )planeA;
	for ( int y = yFirst; y <= yLast; y++ ) {
		// the pixels x with lo <= x <= hi
		const double yd = y;
		double lo = x0, hi = x1;
		for ( int e = 0; e < numLeft; e++ ) {
			lo = Max( lo, leftSlope[e] * yd + leftIcpt[e] );
		}
		for ( int e = 0; e < numRight; e++ ) {
			hi = Min( hi, rightSlope[e] * yd + rightIcpt[e] );
		}
		if ( !( hi >= lo ) ) {
			continue;
		}
		// (neither is negative here, so the casts round down)
		int xLo = ( int )lo;
		xLo += ( ( double )xLo < lo ) ? 1 : 0;
		const int xHi = ( int )hi;
		if ( xLo > xHi ) {
			continue;
		}
		// (single precision from here: a part in ten million of 1/w, the hidden test's margin is two in a thousand)
		float *row = &targetDepth[y * width];
		const float rowD = ( float )( planeA * cornerX + planeB * ( y + cornerY ) + planeC );
		if ( xHi - xLo >= 3 ) {
			// Four pixels a step, and the last four of the row again where its length is not a multiple of four:
			// a pixel written twice gets the same number. (It went a pixel at a time, each from the one before.)
			int x = xLo;
			for ( ; x + 3 <= xHi; x += 4 ) {
				for ( int i = 0; i < 4; i++ ) {
					float d = rowA * ( float )( x + i ) + rowD;
					d = ( d < maxD ) ? d : maxD;
					row[x + i] = ( row[x + i] > d ) ? row[x + i] : d;
				}
			}
			if ( x <= xHi ) {
				x = xHi - 3;
				for ( int i = 0; i < 4; i++ ) {
					float d = rowA * ( float )( x + i ) + rowD;
					d = ( d < maxD ) ? d : maxD;
					row[x + i] = ( row[x + i] > d ) ? row[x + i] : d;
				}
			}
		} else {
			for ( int x = xLo; x <= xHi; x++ ) {
				float d = rowA * ( float )x + rowD;
				d = ( d < maxD ) ? d : maxD;
				row[x] = ( row[x] > d ) ? row[x] : d;
			}
		}
	}
	target.polys++;
}

/*
==================
idOcclusionCulling::BuildBlocks
==================
*/
void idOcclusionCulling::BuildBlocks( void ) {
	// A pixel left open with an occluder on all four sides: where three or more polygons meet at a corner inside it,
	// or a seam was an outline on one side only. It gets the farthest of the four: an opening narrower than a pixel
	// every way (a pixel of this buffer is several of the screen's) is no window to anything behind it.
	for ( int y = 1; y + 1 < height; y++ ) {
		float *row = &depth[y * width];
		for ( int x = 1; x + 1 < width; x++ ) {
			if ( row[x] > 0.0f ) {
				continue;
			}
			const float l = row[x - 1], r = row[x + 1], u = row[x - width], d = row[x + width];
			if ( l > 0.0f && r > 0.0f && u > 0.0f && d > 0.0f ) {
				row[x] = -Min( Min( l, r ), Min( u, d ) );	// (negative: not a neighbour of the next pixels' test)
			}
		}
	}
	for ( int i = 0; i < width * height; i++ ) {
		if ( depth[i] < 0.0f ) {
			depth[i] = -depth[i];
		}
	}
	if ( r_showCulling.GetBool() ) {
		int covered = 0;
		for ( int i = 0; i < width * height; i++ ) {
			covered += ( depth[i] > 0.0f ) ? 1 : 0;
		}
		tr.pc.c_occluderPixels += covered;
	}
	for ( int by = 0; by < blocksHigh; by++ ) {
		for ( int bx = 0; bx < blocksWide; bx++ ) {
			float m = depth[( by * BLOCK_SIZE ) * width + bx * BLOCK_SIZE];
			for ( int y = 0; y < BLOCK_SIZE; y++ ) {
				const float *row = &depth[( by * BLOCK_SIZE + y ) * width + bx * BLOCK_SIZE];
				for ( int x = 0; x < BLOCK_SIZE; x++ ) {
					m = Min( m, row[x] );
				}
			}
			blockDepth[by * blocksWide + bx] = m;
		}
	}
}

/*
==================
idOcclusionCulling::WriteDebugImage
==================
*/
void idOcclusionCulling::WriteDebugImage( const char *name ) const {
	if ( width <= 0 || height <= 0 ) {
		return;
	}
	idStr header = va( "P5\n%d %d\n255\n", width, height );
	idList<byte> data;
	data.SetNum( header.Length() + width * height );
	memcpy( data.Ptr(), header.c_str(), header.Length() );
	byte *pixels = data.Ptr() + header.Length();
	for ( int y = 0; y < height; y++ ) {
		const float *row = &depth[( height - 1 - y ) * width];
		for ( int x = 0; x < width; x++ ) {
			// 1/w: brighter is nearer, nothing drawn is black
			const float d = row[x];
			pixels[y * width + x] = ( d <= 0.0f ) ? 0 : ( byte )idMath::ClampInt( 16, 255, idMath::FtoiFast( 16.0f + 239.0f * idMath::Sqrt( Min( 1.0f, d * nearW ) ) ) );
		}
	}
	fileSystem->WriteFile( name, data.Ptr(), data.Num(), "fs_savepath" );
}

/*
==================
idOcclusionCulling::RectHidden

Every pixel of the rect holds an occluder nearer than nearestW (with the margin).
==================
*/
bool idOcclusionCulling::RectHidden( int x1, int y1, int x2, int y2, float nearestW ) const {
	const float limitW = nearestW - ( OCC_DEPTH_MARGIN + OCC_DEPTH_SCALE * nearestW );
	if ( limitW < nearW ) {
		return false;
	}
	const float limitD = 1.0f / limitW;
	for ( int by = y1 >> BLOCK_SHIFT; by <= ( y2 >> BLOCK_SHIFT ); by++ ) {
		for ( int bx = x1 >> BLOCK_SHIFT; bx <= ( x2 >> BLOCK_SHIFT ); bx++ ) {
			if ( blockDepth[by * blocksWide + bx] > limitD ) {
				continue;	// all of the block is nearer
			}
			const int px1 = Max( x1, bx << BLOCK_SHIFT );
			const int px2 = Min( x2, ( bx << BLOCK_SHIFT ) + BLOCK_SIZE - 1 );
			const int py1 = Max( y1, by << BLOCK_SHIFT );
			const int py2 = Min( y2, ( by << BLOCK_SHIFT ) + BLOCK_SIZE - 1 );
			for ( int y = py1; y <= py2; y++ ) {
				const float *row = &depth[y * width];
				for ( int x = px1; x <= px2; x++ ) {
					if ( row[x] <= limitD ) {
						return false;
					}
				}
			}
		}
	}
	return true;
}

/*
==================
idOcclusionCulling::ClipPointsHidden
==================
*/
bool idOcclusionCulling::ClipPointsHidden( const idVec4 *clip, int numPoints ) const {
	float minX = 1e30f, maxX = -1e30f, minY = 1e30f, maxY = -1e30f;
	float nearestW = 1e30f;
	for ( int k = 0; k < numPoints; k++ ) {
		const idVec4 &c = clip[k];
		if ( c.w < nearW ) {
			return false;	// reaches the eye
		}
		const float invW = 1.0f / c.w;
		minX = Min( minX, c.x * invW );
		maxX = Max( maxX, c.x * invW );
		minY = Min( minY, c.y * invW );
		maxY = Max( maxY, c.y * invW );
		nearestW = Min( nearestW, c.w );
	}
	return ExtentHidden( minX, maxX, minY, maxY, nearestW );
}

// an NDC extent no nearer than nearestW
bool idOcclusionCulling::ExtentHidden( float minX, float maxX, float minY, float maxY, float nearestW ) const {
	// the pixels the projection touches
	const int x1 = Max( 0, ( int )floorf( ( minX * 0.5f + 0.5f ) * width ) );
	const int x2 = Min( width - 1, ( int )ceilf( ( maxX * 0.5f + 0.5f ) * width ) - 1 );
	const int y1 = Max( 0, ( int )floorf( ( minY * 0.5f + 0.5f ) * height ) );
	const int y2 = Min( height - 1, ( int )ceilf( ( maxY * 0.5f + 0.5f ) * height ) - 1 );
	if ( x1 > x2 || y1 > y2 ) {
		return false;	// off the view: not this test's business
	}
	return RectHidden( x1, y1, x2, y2, nearestW );
}

/*
==================
idOcclusionCulling::BoxHidden
==================
*/
bool idOcclusionCulling::BoxHidden( const occMatrix_t &mvp, const idBounds &bounds ) const {
	if ( !IsActive() || bounds.IsCleared() ) {
		return false;
	}
	idVec3 corners[8];
	bounds.ToPoints( corners );
	idVec4 clip[8];
	bool crossesNear = false;
	for ( int k = 0; k < 8; k++ ) {
		clip[k] = R_OccTransform( mvp, corners[k] );
		crossesNear |= ( clip[k].w < nearW );
	}
	if ( !crossesNear ) {
		return ClipPointsHidden( clip, 8 );
	}
	// the part of it in the frustum
	float minX, maxX, minY, maxY, nearestW;
	if ( R_OccClippedBoxExtent( mvp, bounds, clip, nearW, minX, maxX, minY, maxY, nearestW ) != OCC_EXTENT_PART ) {
		return false;	// the eye's pixels, or outside the frustum (not this test's business)
	}
	return ExtentHidden( minX, maxX, minY, maxY, nearestW );
}

/*
==================
idOcclusionCulling::HullHidden

A light's volume: its triangles (world space, frustumTris) and the outward planes that bound it. One crossing the near
plane is tested by its part in the frustum (R_OccClippedBoxExtent), unless it holds a corner of the near plane's rect.
==================
*/
bool idOcclusionCulling::HullHidden( const srfTriangles_t *hull, const idPlane *planes, int numPlanes ) const {
	if ( !IsActive() || hull == NULL || hull->verts == NULL || hull->indexes == NULL || hull->numVerts <= 0 || hull->numVerts > 64 ) {
		return false;
	}
	idVec4 clip[64];
	bool crossesNear = false;
	for ( int k = 0; k < hull->numVerts; k++ ) {
		clip[k] = R_OccTransform( worldMVP, hull->verts[k].xyz );
		crossesNear |= ( clip[k].w < nearW );
	}
	if ( !crossesNear ) {
		return ClipPointsHidden( clip, hull->numVerts );
	}
	if ( planes == NULL || numPlanes <= 0 ) {
		return false;
	}
	idVec3 nearCorners[4];
	if ( !R_OccNearCorners( worldMVP, nearW, nearCorners ) ) {
		return false;
	}
	for ( int corner = 0; corner < 4; corner++ ) {
		bool inside = true;
		for ( int p = 0; p < numPlanes && inside; p++ ) {
			inside = planes[p].Distance( nearCorners[corner] ) <= 1.0f;
		}
		if ( inside ) {
			return false;	// the eye's pixels
		}
	}
	occClipExtent_t extent;
	for ( int i = 0; i + 2 < hull->numIndexes; i += 3 ) {
		const idVec4 face[3] = { clip[ hull->indexes[i] ], clip[ hull->indexes[i + 1] ], clip[ hull->indexes[i + 2] ] };
		R_OccClipFace( face, 3, nearW, extent );
	}
	if ( !extent.inside ) {
		return false;	// outside the frustum: not this test's business
	}
	return ExtentHidden( extent.minX, extent.maxX, extent.minY, extent.maxY, extent.nearestW );
}

/*
==================
idOcclusionCulling::PointsHidden
==================
*/
bool idOcclusionCulling::PointsHidden( const idVec3 *points, int numPoints ) const {
	if ( !IsActive() || numPoints <= 0 || numPoints > 64 ) {
		return false;
	}
	idVec4 clip[64];
	for ( int k = 0; k < numPoints; k++ ) {
		clip[k] = R_OccTransform( worldMVP, points[k] );
	}
	return ClipPointsHidden( clip, numPoints );
}

/*
===============================================================================

Front end culling

===============================================================================
*/

/*
==================
R_ScreenRectForBounds
==================
*/
bool R_ScreenRectForBounds( const occMatrix_t &mvp, const idBounds &bounds, idScreenRect &rect ) {
	const viewDef_t *viewDef = tr.viewDef;
	const float screenWidth = ( float )viewDef->viewport.x2 - ( float )viewDef->viewport.x1;
	const float screenHeight = ( float )viewDef->viewport.y2 - ( float )viewDef->viewport.y1;

	if ( R_OccCullBounds( mvp, bounds ) ) {
		return false;	// outside a side of the frustum
	}

	// all corners in front of the near plane: the projection is the hull of the projected corners, clamped to the view
	// (it may be a little larger than the fully clipped bounds, never smaller); a box crossing it: the extent of its part
	// in the frustum (R_OccClippedBoxExtent), the whole view where it holds the eye's pixels or the near plane is oblique
	idVec3 corners[8];
	bounds.ToPoints( corners );
	idVec4 clip[8];
	const float nearW = Max( -viewDef->projectionMatrix[14] * 0.5f, 0.01f );
	bool crossesNear = false;
	for ( int k = 0; k < 8; k++ ) {
		clip[k] = R_OccTransform( mvp, corners[k] );
		crossesNear |= ( clip[k].w < nearW );
	}
	float minX = 1e30f, maxX = -1e30f, minY = 1e30f, maxY = -1e30f;
	if ( crossesNear ) {
		float nearestW;
		const occExtent_t extent = viewDef->obliqueNearPlane ? OCC_EXTENT_EYE
			: R_OccClippedBoxExtent( mvp, bounds, clip, nearW, minX, maxX, minY, maxY, nearestW );
		if ( extent == OCC_EXTENT_OUTSIDE ) {
			return false;
		}
		if ( extent == OCC_EXTENT_EYE ) {
			rect = viewDef->scissor;
			return true;
		}
	} else {
		for ( int k = 0; k < 8; k++ ) {
			const float invW = 1.0f / clip[k].w;
			minX = Min( minX, clip[k].x * invW );
			maxX = Max( maxX, clip[k].x * invW );
			minY = Min( minY, clip[k].y * invW );
			maxY = Max( maxY, clip[k].y * invW );
		}
	}
	if ( minX >= 1.0f || maxX <= -1.0f || minY >= 1.0f || maxY <= -1.0f ) {
		return false;
	}
	minX = Max( minX, -1.0f );
	maxX = Min( maxX, 1.0f );
	minY = Max( minY, -1.0f );
	maxY = Min( maxY, 1.0f );
	rect.x1 = idMath::FtoiFast( ( minX * 0.5f + 0.5f ) * screenWidth );
	rect.x2 = idMath::FtoiFast( ( maxX * 0.5f + 0.5f ) * screenWidth );
	rect.y1 = idMath::FtoiFast( ( minY * 0.5f + 0.5f ) * screenHeight );
	rect.y2 = idMath::FtoiFast( ( maxY * 0.5f + 0.5f ) * screenHeight );
	rect.zmin = 0.0f;
	rect.zmax = 1.0f;
	rect.Expand();
	return true;
}

/*
==================
R_BoundsInsideFrustum

All corners inside the clip volume.
==================
*/
static bool R_BoundsInsideFrustum( const occMatrix_t &mvp, const idBounds &bounds ) {
	idVec3 corners[8];
	bounds.ToPoints( corners );
	for ( int k = 0; k < 8; k++ ) {
		const idVec4 c = R_OccTransform( mvp, corners[k] );
		if ( !( c.x > -c.w && c.x < c.w && c.y > -c.w && c.y < c.w && c.z > -c.w && c.w > 0.0f ) ) {
			return false;
		}
	}
	return true;
}

/*
==================
R_ShaderDeformLeavesBounds
==================
*/
bool R_ShaderDeformLeavesBounds( const idMaterial *shader ) {
	if ( shader == NULL ) {
		return false;
	}
	switch ( shader->Deform() ) {
		case DFRM_NONE:
		case DFRM_TURB:		// the texture coordinates
		case DFRM_EYEBALL:	// the texture coordinates of the skinned vertices
			return false;
		default:
			return true;
	}
}

/*
==================
R_EntityLeavesBounds

Particles, beams, liquids and surfaces with a deform that moves their vertices: the reference bounds may not hold
what is drawn, such an entity keeps the portal flood's culling.
==================
*/
static bool R_EntityLeavesBounds( const renderEntity_t &parms ) {
	if ( parms.hModel->IsDynamicModel() == DM_CONTINUOUS ) {
		return true;
	}
	if ( parms.customShader != NULL ) {
		return R_ShaderDeformLeavesBounds( parms.customShader );
	}
	const idRenderModel *model = parms.hModel;
	for ( int i = 0; i < model->NumSurfaces(); i++ ) {
		const idMaterial *shader = R_RemapShaderBySkin( model->Surface( i )->shader, parms.customSkin, NULL );
		if ( R_ShaderDeformLeavesBounds( shader ) ) {
			return true;
		}
	}
	return false;
}

/*
==================
R_CullViewEntities
==================
*/
void R_CullViewEntities( void ) {
	viewDef_t *viewDef = tr.viewDef;

	// the occluders: the static world models seen through the portals
	occlusionCulling.BeginView( viewDef );

	const bool rectCulling = r_useScreenRectCulling.GetBool() && !R_ShouldDisableEntityCullingForLevelshot();
	const bool occlusion = occlusionCulling.IsActive();
	if ( !rectCulling && !occlusion ) {
		return;
	}

	for ( viewEntity_t *vEnt = viewDef->viewEntitys; vEnt != NULL; vEnt = vEnt->next ) {
		if ( vEnt->scissorRect.IsEmpty() ) {
			continue;
		}
		const idRenderEntityLocal *def = vEnt->entityDef;
		const renderEntity_t &parms = def->parms;
		if ( parms.hModel == NULL || vEnt->weaponDepthHack || parms.weaponDepthHack || parms.modelDepthHack != 0.0f
				|| def->referenceBounds.IsCleared() ) {
			continue;
		}
		// the world's areas are what the view sees: their surfaces are tested one by one
		const bool worldModel = parms.hModel->IsStaticWorldModel();
		if ( !worldModel && R_EntityLeavesBounds( parms ) ) {
			continue;
		}

		occMatrix_t mvp;
		R_OccMatrixForSpace( vEnt->modelViewMatrix, mvp );
		const idBounds &bounds = def->referenceBounds;

		vEnt->boundsRect = vEnt->scissorRect;
		if ( rectCulling ) {
			idScreenRect rect;
			if ( !R_ScreenRectForBounds( mvp, bounds, rect ) ) {
				if ( !worldModel ) {
					vEnt->scissorRect.Clear();
					tr.pc.c_cullEntitiesRect++;
					continue;
				}
				rect.Clear();
			}
			vEnt->boundsRect.Intersect( rect );
			if ( vEnt->boundsRect.IsEmpty() && !worldModel ) {
				vEnt->scissorRect.Clear();
				tr.pc.c_cullEntitiesRect++;
				continue;
			}
			// the whole model inside the frustum and the portals: its surfaces need neither test
			const idScreenRect &portalRect = vEnt->scissorRect;
			vEnt->surfacesInside = !vEnt->boundsRect.IsEmpty()
				&& ( rect.x1 >= portalRect.x1 && rect.x2 <= portalRect.x2 && rect.y1 >= portalRect.y1 && rect.y2 <= portalRect.y2 )
				&& R_BoundsInsideFrustum( mvp, bounds );
		}

		if ( occlusion && !worldModel && occlusionCulling.BoxHidden( mvp, bounds ) ) {
			vEnt->scissorRect.Clear();
			vEnt->surfacesInside = false;
			tr.pc.c_cullEntitiesHidden++;
			continue;
		}

		vEnt->surfaceCulling = true;
	}
}

/*
==================
R_ShadowRegionBounds
==================
*/
void R_ShadowRegionBounds( const idBounds &modelBounds, const idBounds &lightBounds, const idVec3 &lightOrigin, idBounds &shadowBounds ) {
	for ( int i = 0; i < 3; i++ ) {
		shadowBounds[0][i] = ( modelBounds[0][i] - lightOrigin[i] >= 0.0f ) ? modelBounds[0][i] : lightBounds[0][i];
		shadowBounds[1][i] = ( lightOrigin[i] - modelBounds[1][i] >= 0.0f ) ? modelBounds[1][i] : lightBounds[1][i];
	}
}

/*
==================
R_ShadowReachRect
==================
*/
idScreenRect R_ShadowReachRect( const idBounds &globalCasterBounds, const viewLight_t *vLight ) {
	idScreenRect rect = vLight->scissorRect;
	const idRenderLightLocal *light = vLight->lightDef;
	if ( !r_useScreenRectCulling.GetBool() || light == NULL || light->parms.parallel || light->parms.globalLight
			|| light->frustumTris == NULL || globalCasterBounds.IsCleared() || R_ShouldDisableEntityCullingForLevelshot() ) {
		return rect;
	}
	idBounds regionBounds;
	R_ShadowRegionBounds( globalCasterBounds, light->frustumTris->bounds, light->globalLightOrigin, regionBounds );
	occMatrix_t mvp;
	R_OccMatrixForSpace( tr.viewDef->worldSpace.modelViewMatrix, mvp );
	idScreenRect reach;
	if ( !R_ScreenRectForBounds( mvp, regionBounds, reach ) ) {
		rect.x1 = rect.y1 = 32000;
		rect.x2 = rect.y2 = -32000;
		return rect;
	}
	reach.zmin = rect.zmin;
	reach.zmax = rect.zmax;
	reach.Intersect( rect );
	return reach;
}

/*
==================
R_BoxesHidden
==================
*/
bool R_BoxesHidden( const occMatrix_t &mvp, const idBounds *boxes, int numBoxes, const idScreenRect &rect ) {
	const bool rectCulling = r_useScreenRectCulling.GetBool();
	bool anyHidden = false;
	for ( int i = 0; i < numBoxes; i++ ) {
		const idBounds &box = boxes[i];
		if ( box.IsCleared() || R_OccCullBounds( mvp, box ) ) {
			continue;	// (no triangle, or outside a side of the frustum)
		}
		if ( rectCulling ) {
			idScreenRect boxRect;
			if ( !R_ScreenRectForBounds( mvp, box, boxRect ) ) {
				continue;
			}
			boxRect.Intersect( rect );
			if ( boxRect.IsEmpty() ) {
				continue;
			}
		}
		if ( !occlusionCulling.BoxHidden( mvp, box ) ) {
			return false;
		}
		anyHidden = true;
	}
	if ( anyHidden ) {
		tr.pc.c_cullPartsHidden++;	// (the buffer's work, for idOcclusionCulling::EndView)
	}
	return true;
}

/*
==================
R_PrintCullingCounters
==================
*/
void R_PrintCullingCounters( void ) {
	const performanceCounters_t &pc = tr.pc;
	common->Printf( "culling: entities %i rect %i hidden, surfaces %i rect %i hidden, lights %i rect %i hidden, interactions %i hidden, lit surfaces %i rect %i hidden %i in parts %i facing away, surfaces %i facing away, effects %i hidden, %i occluder polygons, %i pixels in %i us\n",
		pc.c_cullEntitiesRect, pc.c_cullEntitiesHidden, pc.c_cullSurfacesRect, pc.c_cullSurfacesHidden,
		pc.c_cullLightsRect, pc.c_cullLightsHidden, pc.c_cullShadowsHidden, pc.c_cullLightSurfacesRect, pc.c_cullLightSurfacesHidden, pc.c_cullLightSurfacesParts, pc.c_cullLightSurfacesFacing, pc.c_cullSurfacesFacing,
		pc.c_cullEffectsHidden, pc.c_occluderPolys, pc.c_occluderPixels, pc.c_occlusionMicroSec );
	if ( r_shadowLodDistance.GetFloat() > 0.0f || r_shadowLodDynamicDistance.GetFloat() > 0.0f ) {
		common->Printf( "shadows hidden farther than %g units, those made every frame farther than %g: of %i lights, of %i entities (%i of them changing)\n",
			r_shadowLodDistance.GetFloat(), r_shadowLodDynamicDistance.GetFloat(),
			pc.c_shadowLodLights, pc.c_shadowLodEntities, pc.c_shadowLodChanging );
	}
	common->Printf( "occlusion buffer %s: %i us for about %i draws\n", occlusionCulling.LastDrawn() ? "drawn" : ( occlusionCulling.IsAsleep() ? "asleep" : "off" ),
		occlusionCulling.LastDrawn() ? occlusionCulling.LastCostMicroSec() : 0, occlusionCulling.LastDrawn() ? occlusionCulling.LastDrawsSaved() : 0 );
	if ( r_showCulling.GetInteger() >= 3 ) {
		common->Printf( "occlusion buffer by the threads against one thread: %i views checked, %i with a worker's polygons, %i pixels differ\n",
			occJobViews, occJobViewsShared, occJobPixelsDiffer );
	}
}
