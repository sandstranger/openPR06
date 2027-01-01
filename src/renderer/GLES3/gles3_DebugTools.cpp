// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The GL module's debug tools (tr_rendertools.cpp, RenderWorld_portals.cpp's
	ShowPortals, tr_trace.cpp's RB_ShowTrace, tr_render.cpp's RB_ShowOverdraw)
	in the tile renderer.

	Their immediate mode becomes streams of coloured lines and triangles in
	world space through the stage program (the surfaces' vertices moved into
	world space here), GL_LINE polygon mode the triangles' edges as lines,
	the line polygon offset a pull of the lines toward the eye; the
	framebuffer readbacks become shader views of a copy of the view
	(r_showDepth, r_showIntensity); the stencil counts, which ES cannot read,
	a colour per stencil value read back as colour. Whatever reads the game's
	world (r_showSurfaceInfo's trace) waits for r_glRenderThread 0: the render
	thread must not touch the world the next front end is building.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "../RenderWorld_local.h"

// plain data, on the heap, never deleted: nothing here may run a destructor at exit()
static idList<gles3StreamVert_t> *	gles3ToolLines = NULL;
static idList<gles3StreamVert_t> *	gles3ToolTris = NULL;

static idList<gles3StreamVert_t> &RB_GLES3_ToolLines( void ) {
	if ( gles3ToolLines == NULL ) {
		gles3ToolLines = new idList<gles3StreamVert_t>();
		gles3ToolLines->SetGranularity( 4096 );
	}
	return *gles3ToolLines;
}

static idList<gles3StreamVert_t> &RB_GLES3_ToolTris( void ) {
	if ( gles3ToolTris == NULL ) {
		gles3ToolTris = new idList<gles3StreamVert_t>();
		gles3ToolTris->SetGranularity( 4096 );
	}
	return *gles3ToolTris;
}

/*
===============================================================================

	Drawing

===============================================================================
*/

static const idVec4 gles3ToolWhite( 1.0f, 1.0f, 1.0f, 1.0f );

// the stage program with a colour per vertex, in world space
static bool RB_GLES3_ToolProgram( void ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_STAGE, GLES3_VAR_VERTEX_COLOR );
	if ( program == NULL ) {
		return false;
	}
	backEnd.currentSpace = &backEnd.viewDef->worldSpace;
	RB_GLES3_SetSpaceMatrices( backEnd.currentSpace );
	R_GLES3_SetParm( RP_COLOR, 1.0f, 1.0f, 1.0f, 1.0f );
	R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
	R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	return true;
}

// the lines and triangles gathered so far, with the state given
static void RB_GLES3_ToolFlush( int state, cullType_t cull ) {
	idList<gles3StreamVert_t> &lines = RB_GLES3_ToolLines();
	idList<gles3StreamVert_t> &tris = RB_GLES3_ToolTris();
	if ( lines.Num() == 0 && tris.Num() == 0 ) {
		return;
	}
	if ( RB_GLES3_ToolProgram() ) {
		GL_State( state );
		GL_Cull( cull );
		glDisable( GL_STENCIL_TEST );
		RB_GLES3_DrawStreamVerts( tris.Ptr(), tris.Num(), GL_TRIANGLES );
		RB_GLES3_DrawStreamVerts( lines.Ptr(), lines.Num(), GL_LINES );
	}
	lines.SetNum( 0, false );
	tris.SetNum( 0, false );
}

static void RB_GLES3_ToolLine( const idVec3 &a, const idVec3 &b, const idVec4 &color ) {
	idList<gles3StreamVert_t> &lines = RB_GLES3_ToolLines();
	RB_GLES3_AppendDebugVert( lines, a, color );
	RB_GLES3_AppendDebugVert( lines, b, color );
}

static void RB_GLES3_ToolTri( const idVec3 &a, const idVec3 &b, const idVec3 &c, const idVec4 &ca, const idVec4 &cb,
		const idVec4 &cc ) {
	idList<gles3StreamVert_t> &tris = RB_GLES3_ToolTris();
	RB_GLES3_AppendDebugVert( tris, a, ca );
	RB_GLES3_AppendDebugVert( tris, b, cb );
	RB_GLES3_AppendDebugVert( tris, c, cc );
}

static idVec3 RB_GLES3_ToWorld( const viewEntity_t *space, const idVec3 &local ) {
	idVec3 world;
	R_LocalPointToGlobal( space->modelMatrix, local, world );
	return world;
}

// a line of GL_LINE polygon mode with GL_POLYGON_OFFSET_LINE: pulled toward the eye so it wins over its surface
static idVec3 RB_GLES3_PullToEye( const idVec3 &world ) {
	return world + ( backEnd.viewDef->renderView.vieworg - world ) * 0.002f;
}

// tr_rendertools.cpp's RB_DrawBounds: the twelve edges of a local box
static void RB_GLES3_ToolBounds( const viewEntity_t *space, const idBounds &bounds, const idVec4 &color ) {
	if ( bounds.IsCleared() ) {
		return;
	}
	idVec3 p[8];
	for ( int i = 0; i < 8; i++ ) {
		p[i] = RB_GLES3_ToWorld( space, idVec3( bounds[ i & 1 ][0], bounds[ ( i >> 1 ) & 1 ][1], bounds[ ( i >> 2 ) & 1 ][2] ) );
	}
	static const int edges[12][2] = { { 0, 1 }, { 1, 3 }, { 3, 2 }, { 2, 0 }, { 4, 5 }, { 5, 7 }, { 7, 6 }, { 6, 4 },
		{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
	for ( int i = 0; i < 12; i++ ) {
		RB_GLES3_ToolLine( p[ edges[i][0] ], p[ edges[i][1] ], color );
	}
}

// the surface's CPU geometry (tr_rendertools.cpp's RB_RendertoolsGetTriDebugGeometry)
static bool RB_GLES3_ToolGeometry( const srfTriangles_t *tri, const idDrawVert *&verts, const glIndex_t *&indexes ) {
	verts = tri != NULL ? tri->verts : NULL;
	indexes = tri != NULL ? tri->indexes : NULL;
	return verts != NULL && indexes != NULL && tri->numIndexes > 0;
}

static void RB_GLES3_ToolViewScissor( void ) {
	backEnd.currentScissor = backEnd.viewDef->scissor;
	glScissor( RB_TileOffsetX() + backEnd.viewDef->viewport.x1 + backEnd.currentScissor.x1,
		RB_TileOffsetY() + backEnd.viewDef->viewport.y1 + backEnd.currentScissor.y1,
		backEnd.currentScissor.x2 + 1 - backEnd.currentScissor.x1, backEnd.currentScissor.y2 + 1 - backEnd.currentScissor.y1 );
	glEnable( GL_SCISSOR_TEST );
}

/*
===============================================================================

	Stencil counts

===============================================================================
*/

// tr_rendertools.cpp's R_ColorByStencilBuffer: 0 black, 1 red, 2 green, 3 blue, 4 cyan, 5 magenta, more white
static void RB_GLES3_ColorByStencil( void ) {
	static const float colors[6][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 1, 1 }, { 1, 0, 1 } };
	gles3Program_t *fill = R_GLES3_Program( GLES3_PROG_FILL, 0 );
	// the colour writes on before the clear: the counting passes left them off, and a masked clear clears nothing
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	glDisable( GL_SCISSOR_TEST );
	glClearColor( 1.0f, 1.0f, 1.0f, 1.0f );
	glClear( GL_COLOR_BUFFER_BIT );
	glEnable( GL_SCISSOR_TEST );
	if ( fill == NULL ) {
		return;
	}
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	glEnable( GL_STENCIL_TEST );
	glStencilOp( GL_KEEP, GL_KEEP, GL_KEEP );
	for ( int i = 0; i < 6; i++ ) {
		R_GLES3_SetParm( RP_COLOR, colors[i][0], colors[i][1], colors[i][2], 1.0f );
		glStencilFunc( GL_EQUAL, i, 255 );
		R_GLES3_UseProgram( fill );
		RB_GLES3_DrawFullscreenTriangle();
	}
	glStencilFunc( GL_ALWAYS, 128, 255 );
	glDisable( GL_STENCIL_TEST );
}

// tr_rendertools.cpp's RB_CountStencilBuffer: the view's average stencil value. ES reads no stencil: each value is
// drawn as its own colour where the stencil holds it, and the colours are read back
static void RB_GLES3_CountStencil( void ) {
	gles3Program_t *fill = R_GLES3_Program( GLES3_PROG_FILL, 0 );
	const int x = RB_TileOffsetX() + backEnd.viewDef->viewport.x1;
	const int y = RB_TileOffsetY() + backEnd.viewDef->viewport.y1;
	const int width = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
	const int height = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
	if ( fill == NULL || width <= 0 || height <= 0 ) {
		return;
	}
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );		// the colour writes on before the clear
	glDisable( GL_SCISSOR_TEST );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	glClear( GL_COLOR_BUFFER_BIT );
	glEnable( GL_SCISSOR_TEST );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	glEnable( GL_STENCIL_TEST );
	glStencilOp( GL_KEEP, GL_KEEP, GL_KEEP );
	for ( int i = 1; i < 256; i++ ) {
		R_GLES3_SetParm( RP_COLOR, static_cast<float>( i ) / 255.0f, 0.0f, 0.0f, 1.0f );
		glStencilFunc( GL_EQUAL, i, 255 );
		R_GLES3_UseProgram( fill );
		RB_GLES3_DrawFullscreenTriangle();
	}
	glStencilFunc( GL_ALWAYS, 128, 255 );
	glDisable( GL_STENCIL_TEST );
	float *rgba = static_cast<float *>( R_StaticAlloc( width * height * 4 * sizeof( float ) ) );
	if ( RB_GLES3_ReadFrameColor( x, y, width, height, rgba ) ) {
		double count = 0.0;
		for ( int i = 0; i < width * height; i++ ) {
			count += idMath::Ftoi( rgba[i * 4] * 255.0f + 0.5f );
		}
		common->Printf( "overdraw: %5.1f\n", static_cast<float>( count / ( width * height ) ) );
	} else {
		common->Printf( "overdraw: the view could not be read back\n" );
	}
	R_StaticFree( rgba );
}

/*
=================
RB_GLES3_ShowLightCount

tr_rendertools.cpp's RB_ShowLightCount: every surface coloured by how many lights reach it (2: through walls)
=================
*/
static void RB_GLES3_ShowLightCount( void ) {
	if ( !r_showLightCount.GetBool() ) {
		return;
	}
	gles3Program_t *depth = R_GLES3_Program( GLES3_PROG_DEPTH, 0 );
	if ( depth == NULL ) {
		return;
	}
	RB_GLES3_ToolViewScissor();
	glStencilMask( 255 );
	glClearStencil( 0 );
	glClear( GL_STENCIL_BUFFER_BIT );
	glEnable( GL_STENCIL_TEST );
	glStencilOp( GL_KEEP, r_showLightCount.GetInteger() >= 2 ? GL_INCR : GL_KEEP, GL_INCR );
	glStencilFunc( GL_ALWAYS, 1, 255 );
	GL_State( GLS_DEPTHFUNC_EQUAL | GLS_DEPTHMASK | GLS_COLORMASK | GLS_ALPHAMASK );
	GL_Cull( CT_FRONT_SIDED );
	for ( const viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		for ( int i = 0; i < 2; i++ ) {
			for ( const drawSurf_t *surf = i ? vLight->localInteractions : vLight->globalInteractions; surf != NULL;
					surf = surf->nextOnLight ) {
				if ( surf->geo == NULL || !RB_GLES3_BindDrawVerts( surf->geo, false ) ) {
					continue;
				}
				RB_GLES3_SetSurfaceSpace( surf );
				RB_GLES3_EnterDepthHack( surf->space );
				R_GLES3_UseProgram( depth );
				RB_GLES3_DrawElements( surf->geo );
				RB_GLES3_LeaveDepthHack( surf->space );
			}
		}
	}
	if ( r_showLightCount.GetInteger() > 2 ) {
		RB_GLES3_CountStencil();
	}
	RB_GLES3_ColorByStencil();
}

/*
=================
RB_GLES3_ShowShadowCount

tr_rendertools.cpp's RB_ShowShadowCount: the shadow volumes' fill (3 the turbo shadows alone, 4 the static ones)
=================
*/
static void RB_GLES3_ShowShadowCount( void ) {
	if ( !r_showShadowCount.GetBool() ) {
		return;
	}
	RB_GLES3_ToolViewScissor();
	glStencilMask( 255 );
	glClearStencil( 0 );
	glClear( GL_STENCIL_BUFFER_BIT );
	glEnable( GL_STENCIL_TEST );
	glStencilOp( GL_KEEP, GL_INCR, GL_INCR );
	glStencilFunc( GL_ALWAYS, 1, 255 );
	GL_State( GLS_DEPTHMASK | GLS_COLORMASK | GLS_ALPHAMASK );
	GL_Cull( CT_TWO_SIDED );
	for ( const viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		for ( int i = 0; i < 2; i++ ) {
			for ( const drawSurf_t *surf = i ? vLight->localShadows : vLight->globalShadows; surf != NULL;
					surf = surf->nextOnLight ) {
				const srfTriangles_t *tri = surf->geo;
				if ( tri == NULL || tri->shadowCache == NULL ) {
					continue;
				}
				if ( r_showShadowCount.GetInteger() == 3 && tri->numShadowIndexesNoCaps != tri->numIndexes ) {
					continue;	// turbo shadows alone
				}
				if ( r_showShadowCount.GetInteger() == 4 && tri->numShadowIndexesNoCaps == tri->numIndexes ) {
					continue;	// static shadows alone
				}
				glStencilOp( GL_KEEP, GL_INCR, GL_INCR );
				RB_GLES3_DebugShadowVolume( surf, vLight );
			}
		}
	}
	if ( r_showShadowCount.GetInteger() >= 2 ) {
		common->Printf( r_showShadowCount.GetInteger() == 2 ? "all shadows " : r_showShadowCount.GetInteger() == 3 ? "turboShadows " : "static shadows " );
		RB_GLES3_CountStencil();
	}
	RB_GLES3_ColorByStencil();
	GL_Cull( CT_FRONT_SIDED );
}

/*
===============================================================================

	The surfaces' geometry

===============================================================================
*/

/*
=================
RB_GLES3_ShowTexturePolarity, RB_GLES3_ShowUnsmoothedTangents, RB_GLES3_ShowTangentSpace, RB_GLES3_ShowVertexColor

tr_rendertools.cpp's triangle shaders: the texture area's sign, the materials with unsmoothed tangents, the tangent
frame as colour, the vertex colours
=================
*/
static void RB_GLES3_ShowSurfaceColors( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	const int polarity = r_showTexturePolarity.GetBool();
	const int unsmoothed = r_showUnsmoothedTangents.GetBool();
	const int tangentSpace = r_showTangentSpace.GetInteger();
	const int vertexColor = r_showVertexColor.GetBool();
	if ( !polarity && !unsmoothed && !tangentSpace && !vertexColor ) {
		return;
	}
	for ( int pass = 0; pass < 4; pass++ ) {
		if ( ( pass == 0 && !polarity ) || ( pass == 1 && !unsmoothed ) || ( pass == 2 && !tangentSpace ) || ( pass == 3 && !vertexColor ) ) {
			continue;
		}
		for ( int i = 0; i < numDrawSurfs; i++ ) {
			const drawSurf_t *surf = drawSurfs[i];
			const srfTriangles_t *tri = surf->geo;
			const idDrawVert *verts;
			const glIndex_t *indexes;
			if ( surf->space == NULL || !RB_GLES3_ToolGeometry( tri, verts, indexes ) ) {
				continue;
			}
			if ( pass == 1 && ( surf->material == NULL || !surf->material->UseUnsmoothedTangents() ) ) {
				continue;
			}
			for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
				const idDrawVert *v[3] = { &verts[ indexes[j] ], &verts[ indexes[j + 1] ], &verts[ indexes[j + 2] ] };
				idVec4 c[3];
				if ( pass == 0 ) {
					const float area = ( v[1]->st[0] - v[0]->st[0] ) * ( v[2]->st[1] - v[0]->st[1] )
						- ( v[1]->st[1] - v[0]->st[1] ) * ( v[2]->st[0] - v[0]->st[0] );
					c[0] = idMath::Fabs( area ) < 0.0001f ? idVec4( 0, 0, 1, 0.5f ) : area < 0.0f ? idVec4( 1, 0, 0, 0.5f ) : idVec4( 0, 1, 0, 0.5f );
					c[1] = c[2] = c[0];
				} else if ( pass == 1 ) {
					c[0] = c[1] = c[2] = idVec4( 0, 1, 0, 0.5f );
				} else {
					for ( int k = 0; k < 3; k++ ) {
						if ( pass == 3 ) {
							c[k].Set( v[k]->color[0] / 255.0f, v[k]->color[1] / 255.0f, v[k]->color[2] / 255.0f, v[k]->color[3] / 255.0f );
						} else {
							const idVec3 &axis = tangentSpace == 1 ? v[k]->tangents[0] : tangentSpace == 2 ? v[k]->tangents[1] : v[k]->normal;
							c[k].Set( 0.5f + 0.5f * axis[0], 0.5f + 0.5f * axis[1], 0.5f + 0.5f * axis[2], 0.5f );
						}
					}
				}
				RB_GLES3_ToolTri( RB_GLES3_ToWorld( surf->space, v[0]->xyz ), RB_GLES3_ToWorld( surf->space, v[1]->xyz ),
					RB_GLES3_ToWorld( surf->space, v[2]->xyz ), c[0], c[1], c[2] );
			}
		}
		RB_GLES3_ToolFlush( pass == 3 ? 0 : ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ), CT_TWO_SIDED );
	}
}

// a surface's triangle edges (tr_rendertools.cpp's RB_T_RenderTriangleSurfaceAsLines; the silhouette indexes where
// there are some), frontOnly: those facing the eye, pulled: toward the eye
static void RB_GLES3_ToolSurfaceEdges( const drawSurf_t *surf, const idVec4 &color, bool frontOnly, bool pulled ) {
	const srfTriangles_t *tri = surf->geo;
	const idDrawVert *verts;
	const glIndex_t *indexes;
	if ( surf->space == NULL || !RB_GLES3_ToolGeometry( tri, verts, indexes ) ) {
		return;
	}
	const glIndex_t *lineIndexes = tri->silIndexes != NULL ? tri->silIndexes : indexes;
	idVec3 localEye;
	R_GlobalPointToLocal( surf->space->modelMatrix, backEnd.viewDef->renderView.vieworg, localEye );
	for ( int i = 0; i + 2 < tri->numIndexes; i += 3 ) {
		const idVec3 &a = verts[ lineIndexes[i] ].xyz;
		const idVec3 &b = verts[ lineIndexes[i + 1] ].xyz;
		const idVec3 &c = verts[ lineIndexes[i + 2] ].xyz;
		if ( frontOnly && ( ( b - a ).Cross( c - a ) ) * ( localEye - a ) < 0.0f ) {
			continue;
		}
		idVec3 p[3] = { RB_GLES3_ToWorld( surf->space, a ), RB_GLES3_ToWorld( surf->space, b ), RB_GLES3_ToWorld( surf->space, c ) };
		if ( pulled ) {
			for ( int k = 0; k < 3; k++ ) {
				p[k] = RB_GLES3_PullToEye( p[k] );
			}
		}
		RB_GLES3_ToolLine( p[0], p[1], color );
		RB_GLES3_ToolLine( p[1], p[2], color );
		RB_GLES3_ToolLine( p[2], p[0], color );
	}
}

/*
=================
RB_GLES3_ShowTris

tr_rendertools.cpp's RB_ShowTris: 1 the visible edges, 2 those facing the eye through everything, 3 all
=================
*/
static void RB_GLES3_ShowTris( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	const int mode = r_showTris.GetInteger();
	if ( mode == 0 ) {
		return;
	}
	const int state = GLS_DEPTHMASK | ( mode == 1 ? 0 : GLS_DEPTHFUNC_ALWAYS );
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		const drawSurf_t *surf = drawSurfs[i];
		const bool hacked = surf->space != NULL && ( surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f );
		if ( hacked && mode == 1 ) {
			// the view weapon's depth range: its edges alone, tested against its own depth (the others' before it)
			RB_GLES3_ToolFlush( state, CT_TWO_SIDED );
			RB_GLES3_ToolSurfaceEdges( surf, gles3ToolWhite, false, true );
			RB_GLES3_EnterDepthHack( surf->space );
			RB_GLES3_ToolFlush( state, CT_TWO_SIDED );
			RB_GLES3_LeaveDepthHack( surf->space );
			continue;
		}
		RB_GLES3_ToolSurfaceEdges( surf, gles3ToolWhite, mode == 2, mode == 1 );
	}
	RB_GLES3_ToolFlush( state, CT_TWO_SIDED );
}

/*
=================
RB_GLES3_ShowSilhouette

tr_rendertools.cpp's RB_ShowSilhouette: every edge black, then the edges the shadow volumes extend from added in red
(doubled edges show brighter)
=================
*/
static void RB_GLES3_ShowSilhouette( void ) {
	if ( !r_showSilhouette.GetBool() ) {
		return;
	}
	const idVec4 black( 0.0f, 0.0f, 0.0f, 1.0f );
	for ( int i = 0; i < backEnd.viewDef->numDrawSurfs; i++ ) {
		RB_GLES3_ToolSurfaceEdges( backEnd.viewDef->drawSurfs[i], black, false, false );
	}
	RB_GLES3_ToolFlush( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK, CT_TWO_SIDED );
	const idVec4 red( 0.5f, 0.0f, 0.0f, 1.0f );
	for ( const viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		for ( int i = 0; i < 2; i++ ) {
			for ( const drawSurf_t *surf = i ? vLight->localShadows : vLight->globalShadows; surf != NULL; surf = surf->nextOnLight ) {
				const srfTriangles_t *tri = surf->geo;
				if ( tri == NULL || tri->shadowVertexes == NULL || tri->indexes == NULL || surf->space == NULL ) {
					continue;
				}
				for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
					const int i1 = tri->indexes[j], i2 = tri->indexes[j + 1], i3 = tri->indexes[j + 2];
					if ( ( i1 & 1 ) + ( i2 & 1 ) + ( i3 & 1 ) != 1 ) {
						continue;
					}
					int a = -1, b = -1;
					if ( ( i1 & 1 ) + ( i2 & 1 ) == 0 ) {
						a = i1;
						b = i2;
					} else if ( ( i1 & 1 ) + ( i3 & 1 ) == 0 ) {
						a = i1;
						b = i3;
					}
					if ( a >= 0 ) {
						RB_GLES3_ToolLine( RB_GLES3_ToWorld( surf->space, tri->shadowVertexes[a].xyz.ToVec3() ),
							RB_GLES3_ToWorld( surf->space, tri->shadowVertexes[b].xyz.ToVec3() ), red );
					}
				}
			}
		}
	}
	RB_GLES3_ToolFlush( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK, CT_TWO_SIDED );
}

/*
=================
RB_GLES3_ShowViewEntitys

tr_rendertools.cpp's RB_ShowViewEntitys: each entity's reference bounds in yellow, its model's in white (2: their
numbers on the console)
=================
*/
static void RB_GLES3_ShowViewEntitys( void ) {
	if ( !r_showViewEntitys.GetBool() ) {
		return;
	}
	if ( r_showViewEntitys.GetInteger() == 2 ) {
		common->Printf( "view entities: " );
		for ( const viewEntity_t *vModel = backEnd.viewDef->viewEntitys; vModel != NULL; vModel = vModel->next ) {
			common->Printf( "%i ", vModel->entityDef != NULL ? vModel->entityDef->index : -1 );
		}
		common->Printf( "\n" );
		return;
	}
	const idVec4 yellow( 1.0f, 1.0f, 0.0f, 1.0f );
	for ( const viewEntity_t *vModel = backEnd.viewDef->viewEntitys; vModel != NULL; vModel = vModel->next ) {
		const idRenderEntityLocal *def = vModel->entityDef;
		if ( def == NULL ) {
			continue;
		}
		RB_GLES3_ToolBounds( vModel, def->referenceBounds, yellow );
		// the model this view instantiated (the front end's: the render thread reads what it made, it makes nothing)
		const idRenderModel *model = def->dynamicModel != NULL ? def->dynamicModel : def->parms.hModel;
		if ( model != NULL ) {
			RB_GLES3_ToolBounds( vModel, model->Bounds( &def->parms ), gles3ToolWhite );
		}
	}
	glDisable( GL_SCISSOR_TEST );
	RB_GLES3_ToolFlush( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK, CT_TWO_SIDED );
	RB_GLES3_ToolViewScissor();
}

/*
=================
RB_GLES3_ShowNormals

tr_rendertools.cpp's RB_ShowNormals: each vertex's normal (blue) and tangents (red, green) at r_showNormals' length;
negative: the vertex and triangle numbers too
=================
*/
static void RB_GLES3_ShowNormals( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	float size = r_showNormals.GetFloat();
	if ( size == 0.0f ) {
		return;
	}
	const bool numbers = size < 0.0f;
	size = idMath::Fabs( size );
	const idVec4 blue( 0, 0, 1, 1 ), red( 1, 0, 0, 1 ), green( 0, 1, 0, 1 ), cyan( 0, 1, 1, 1 );
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		const drawSurf_t *surf = drawSurfs[i];
		const srfTriangles_t *tri = surf->geo;
		const idDrawVert *verts;
		const glIndex_t *indexes;
		if ( surf->space == NULL || !RB_GLES3_ToolGeometry( tri, verts, indexes ) ) {
			continue;
		}
		for ( int j = 0; j < tri->numVerts; j++ ) {
			const idVec3 p = RB_GLES3_ToWorld( surf->space, verts[j].xyz );
			RB_GLES3_ToolLine( p, RB_GLES3_ToWorld( surf->space, verts[j].xyz + verts[j].normal * size ), blue );
			RB_GLES3_ToolLine( p, RB_GLES3_ToWorld( surf->space, verts[j].xyz + verts[j].tangents[0] * size ), red );
			RB_GLES3_ToolLine( p, RB_GLES3_ToWorld( surf->space, verts[j].xyz + verts[j].tangents[1] * size ), green );
		}
		if ( numbers ) {
			const idMat3 &axis = backEnd.viewDef->renderView.viewaxis;
			for ( int j = 0; j < tri->numVerts; j++ ) {
				RB_GLES3_AppendDebugText( RB_GLES3_ToolLines(), va( "%d", j ),
					RB_GLES3_ToWorld( surf->space, verts[j].xyz + verts[j].tangents[0] + verts[j].normal * 0.2f ), 0.01f,
					gles3ToolWhite, axis, 1 );
			}
			for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
				const idVec3 mid = ( verts[ indexes[j] ].xyz + verts[ indexes[j + 1] ].xyz + verts[ indexes[j + 2] ].xyz ) * ( 1.0f / 3.0f )
					+ verts[ indexes[j] ].normal * 0.2f;
				RB_GLES3_AppendDebugText( RB_GLES3_ToolLines(), va( "%d", j / 3 ), RB_GLES3_ToWorld( surf->space, mid ), 0.01f, cyan,
					axis, 1 );
			}
		}
	}
	RB_GLES3_ToolFlush( GLS_DEPTHMASK | ( r_debugLineDepthTest.GetBool() ? 0 : GLS_DEPTHFUNC_ALWAYS ), CT_TWO_SIDED );
}

/*
=================
RB_GLES3_ShowTextureVectors

tr_rendertools.cpp's RB_ShowTextureVectors: each triangle's texture S (red) and T (green) vectors from its centre
=================
*/
static void RB_GLES3_ShowTextureVectors( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	const float length = r_showTextureVectors.GetFloat();
	if ( length == 0.0f ) {
		return;
	}
	const idVec4 red( 1, 0, 0, 1 ), green( 0, 1, 0, 1 );
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		const drawSurf_t *surf = drawSurfs[i];
		const srfTriangles_t *tri = surf->geo;
		const idDrawVert *verts;
		const glIndex_t *indexes;
		if ( surf->space == NULL || !RB_GLES3_ToolGeometry( tri, verts, indexes ) ) {
			continue;
		}
		for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
			const idDrawVert *a = &verts[ indexes[j] ], *b = &verts[ indexes[j + 1] ], *c = &verts[ indexes[j + 2] ];
			// the face planes exist only where stencil volumes were made (shadow maps make none): else the triangle's own
			idVec3 faceNormal = tri->facePlanes != NULL ? tri->facePlanes[ j / 3 ].Normal() : ( c->xyz - a->xyz ).Cross( b->xyz - a->xyz );
			faceNormal.Normalize();
			const idVec3 mid = ( a->xyz + b->xyz + c->xyz ) * ( 1.0f / 3.0f ) + 0.1f * faceNormal;
			const idVec3 d0 = b->xyz - a->xyz, d1 = c->xyz - a->xyz;
			const float s0 = b->st[0] - a->st[0], t0 = b->st[1] - a->st[1];
			const float s1 = c->st[0] - a->st[0], t1 = c->st[1] - a->st[1];
			const float area = s0 * t1 - t0 * s1;
			if ( area == 0.0f ) {
				continue;
			}
			const float inva = 1.0f / area;
			idVec3 tangentS = ( d0 * t1 - d1 * t0 ) * inva;
			idVec3 tangentT = ( d1 * s0 - d0 * s1 ) * inva;
			tangentS.Normalize();
			tangentT.Normalize();
			const idVec3 m = RB_GLES3_ToWorld( surf->space, mid );
			RB_GLES3_ToolLine( m, RB_GLES3_ToWorld( surf->space, mid + tangentS * length ), red );
			RB_GLES3_ToolLine( m, RB_GLES3_ToWorld( surf->space, mid + tangentT * length ), green );
		}
	}
	RB_GLES3_ToolFlush( 0, CT_TWO_SIDED );
}

/*
=================
RB_GLES3_ShowDominantTris

tr_rendertools.cpp's RB_ShowDominantTris: a line from each vertex to its dominant triangle's centre
=================
*/
static void RB_GLES3_ShowDominantTris( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	if ( !r_showDominantTri.GetBool() ) {
		return;
	}
	const idVec4 yellow( 1, 1, 0, 1 );
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		const drawSurf_t *surf = drawSurfs[i];
		const srfTriangles_t *tri = surf->geo;
		const idDrawVert *verts;
		const glIndex_t *indexes;
		if ( surf->space == NULL || !RB_GLES3_ToolGeometry( tri, verts, indexes ) || tri->dominantTris == NULL ) {
			continue;
		}
		for ( int j = 0; j < tri->numVerts; j++ ) {
			const idVec3 mid = ( verts[j].xyz + verts[ tri->dominantTris[j].v2 ].xyz + verts[ tri->dominantTris[j].v3 ].xyz ) * ( 1.0f / 3.0f );
			RB_GLES3_ToolLine( RB_GLES3_PullToEye( RB_GLES3_ToWorld( surf->space, mid ) ),
				RB_GLES3_PullToEye( RB_GLES3_ToWorld( surf->space, verts[j].xyz ) ), yellow );
		}
	}
	RB_GLES3_ToolFlush( 0, CT_TWO_SIDED );
}

/*
=================
RB_GLES3_ShowEdges

tr_rendertools.cpp's RB_ShowEdges: the edges no other triangle shares backwards in yellow, the dangling silhouette edges
in red
=================
*/
static void RB_GLES3_ShowEdges( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	if ( !r_showEdges.GetBool() ) {
		return;
	}
	const idVec4 yellow( 1, 1, 0, 1 ), red( 1, 0, 0, 1 );
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		const drawSurf_t *surf = drawSurfs[i];
		const srfTriangles_t *tri = surf->geo;
		const idDrawVert *verts;
		const glIndex_t *indexes;
		if ( surf->space == NULL || !RB_GLES3_ToolGeometry( tri, verts, indexes ) ) {
			continue;
		}
		for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
			for ( int k = 0; k < 3; k++ ) {
				const int i1 = indexes[j + k];
				const int i2 = indexes[j + ( k == 2 ? 0 : k + 1 )];
				bool shared = false;
				for ( int m = 0; m + 2 < tri->numIndexes && !shared; m += 3 ) {
					for ( int n = 0; n < 3; n++ ) {
						if ( indexes[m + n] == i2 && indexes[m + ( n == 2 ? 0 : n + 1 )] == i1 ) {
							shared = true;
							break;
						}
					}
				}
				if ( !shared ) {
					RB_GLES3_ToolLine( RB_GLES3_ToWorld( surf->space, verts[i1].xyz ), RB_GLES3_ToWorld( surf->space, verts[i2].xyz ), yellow );
				}
			}
		}
		if ( tri->silEdges != NULL ) {
			const int danglePlane = tri->numIndexes / 3;
			for ( int j = 0; j < tri->numSilEdges; j++ ) {
				const silEdge_t &edge = tri->silEdges[j];
				if ( edge.p1 == danglePlane || edge.p2 == danglePlane ) {
					RB_GLES3_ToolLine( RB_GLES3_ToWorld( surf->space, verts[ edge.v1 ].xyz ), RB_GLES3_ToWorld( surf->space, verts[ edge.v2 ].xyz ), red );
				}
			}
		}
	}
	RB_GLES3_ToolFlush( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK, CT_TWO_SIDED );
}

/*
===============================================================================

	Lights, portals, the light grid, the trace

===============================================================================
*/

// a light's frustum triangles (world space): its planes blended, its edges
static void RB_GLES3_ToolFrustum( const srfTriangles_t *tri, bool planes, bool edges ) {
	if ( tri == NULL || tri->verts == NULL || tri->indexes == NULL ) {
		return;
	}
	const idVec4 plane( 0.0f, 0.0f, 1.0f, 0.25f );
	for ( int i = 0; i + 2 < tri->numIndexes; i += 3 ) {
		const idVec3 &a = tri->verts[ tri->indexes[i] ].xyz, &b = tri->verts[ tri->indexes[i + 1] ].xyz, &c = tri->verts[ tri->indexes[i + 2] ].xyz;
		if ( planes ) {
			RB_GLES3_ToolTri( a, b, c, plane, plane, plane );
		}
		if ( edges ) {
			RB_GLES3_ToolLine( a, b, gles3ToolWhite );
			RB_GLES3_ToolLine( b, c, gles3ToolWhite );
			RB_GLES3_ToolLine( c, a, gles3ToolWhite );
		}
	}
}

/*
=================
RB_GLES3_ShowLights

tr_rendertools.cpp's RB_ShowLights: 1 the volumes' numbers (bracketed: the view inside), 2 their planes, 3 their edges
=================
*/
static void RB_GLES3_ShowLights( void ) {
	if ( !r_showLights.GetInteger() ) {
		return;
	}
	common->Printf( "volumes: " );
	int count = 0;
	for ( const viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		count++;
		if ( r_showLights.GetInteger() >= 2 ) {
			RB_GLES3_ToolFrustum( vLight->frustumTris, true, false );
			RB_GLES3_ToolFlush( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHMASK, CT_TWO_SIDED );
		}
		if ( r_showLights.GetInteger() >= 3 ) {
			RB_GLES3_ToolFrustum( vLight->frustumTris, false, true );
			RB_GLES3_ToolFlush( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK, CT_TWO_SIDED );
		}
		const int index = vLight->lightDef != NULL ? vLight->lightDef->index : -1;
		common->Printf( vLight->viewInsideLight ? "[%i] " : "%i ", index );
	}
	common->Printf( " = %i total\n", count );
}

/*
=================
RB_GLES3_ShowPortals

RenderWorld_portals.cpp's idRenderWorldLocal::ShowPortals: each portal of the view's areas, green where the view sees
through it, red where not (the view's connected areas: the front end's verdict for this view)
=================
*/
static void RB_GLES3_ShowPortals( void ) {
	if ( !r_showPortals.GetBool() || backEnd.viewDef->renderWorld == NULL || backEnd.viewDef->connectedAreas == NULL ) {
		return;
	}
	const idRenderWorldLocal *world = backEnd.viewDef->renderWorld;
	const bool *connected = backEnd.viewDef->connectedAreas;
	const idVec4 red( 1, 0, 0, 1 ), green( 0, 1, 0, 1 );
	for ( int i = 0; i < world->numPortalAreas; i++ ) {
		if ( !connected[i] ) {
			continue;
		}
		for ( const portal_t *p = world->portalAreas[i].portals; p != NULL; p = p->next ) {
			const idWinding *w = p->w;
			if ( w == NULL ) {
				continue;
			}
			const idVec4 &color = connected[ p->intoArea ] ? green : red;
			const int points = w->GetNumPoints();
			for ( int j = 0; j < points; j++ ) {
				RB_GLES3_ToolLine( ( *w )[j].ToVec3(), ( *w )[ ( j + 1 ) % points ].ToVec3(), color );
			}
		}
	}
	RB_GLES3_ToolFlush( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK, CT_TWO_SIDED );
}

/*
=================
RB_GLES3_ShowLightGrid

tr_rendertools.cpp's RB_ShowLightGrid: the grid's probes (1 the view's area, 2 every area, 3 the invalid ones too), as
small crosses: the stage program sets no point size
=================
*/
static void RB_GLES3_ShowLightGrid( void ) {
	const int mode = r_showLightGrid.GetInteger();
	idRenderWorldLocal *world = backEnd.viewDef->renderWorld;
	if ( mode <= 0 || world == NULL || world->portalAreas == NULL ) {
		return;
	}
	for ( int areaIndex = 0; areaIndex < world->numPortalAreas; areaIndex++ ) {
		if ( mode == 1 && areaIndex != backEnd.viewDef->areaNum ) {
			continue;
		}
		const LightGrid &grid = world->portalAreas[areaIndex].lightGrid;
		const int stepY = Max( grid.lightGridBounds[0], 1 );
		const int stepZ = Max( grid.lightGridBounds[0] * grid.lightGridBounds[1], 1 );
		for ( int probe = 0; probe < grid.lightGridPoints.Num(); probe++ ) {
			const lightGridPoint_t &point = grid.lightGridPoints[probe];
			if ( point.valid == 0 && mode < 3 ) {
				continue;
			}
			idVec3 color( 0.35f, 0.0f, 0.0f );
			if ( point.valid != 0 ) {
				int coord[3] = { probe % stepY, ( probe / stepY ) % Max( grid.lightGridBounds[1], 1 ), probe / stepZ };
				color = grid.GetGridCoordDebugColor( coord );
				if ( point.valid == LIGHTGRID_POINT_RELOCATED || point.valid == LIGHTGRID_POINT_RELOCATED_NEAR_SOLID ) {
					color = idVec3( 1.0f, 0.45f, 0.0f );
				}
				if ( point.valid == LIGHTGRID_POINT_NEAR_SOLID || point.valid == LIGHTGRID_POINT_RELOCATED_NEAR_SOLID ) {
					color = idVec3( 1.0f, 1.0f, 0.0f );
				}
			}
			const idVec4 c( color.x, color.y, color.z, 1.0f );
			for ( int axis = 0; axis < 3; axis++ ) {
				idVec3 d = vec3_origin;
				d[axis] = 2.0f;
				RB_GLES3_ToolLine( point.origin - d, point.origin + d, c );
			}
		}
	}
	RB_GLES3_ToolFlush( 0, CT_TWO_SIDED );
}

/*
=================
RB_GLES3_ReportViewLights

tr_rendertools.cpp's RB_ReportViewLights and RB_DrawCachedViewLightDebugVisuals: the lights containing the view's
origin on the console (2 every r_showViewLightsInterval frames, 3 every visible light), with r_showViewLightsVisuals
each a cross at its origin, its box and its label
=================
*/
static void RB_GLES3_ReportViewLights( void ) {
	static int lastReportFrame = -1;
	static unsigned int lastHash = 0;
	static int lastCount = -1;
	static bool wasEnabled = false;
	const int mode = idMath::ClampInt( 0, 3, r_showViewLights.GetInteger() );
	if ( mode <= 0 ) {
		wasEnabled = false;
		return;
	}
	// the primary view of the frame being drawn: tr.primaryView is already the next frame's on the render thread
	if ( backEnd.viewDef != R_SubmittedPrimaryView() || backEnd.viewDef->renderWorld == NULL ) {
		return;
	}
	const idVec3 &origin = backEnd.viewDef->renderView.vieworg;
	int visible = 0, affecting = 0;
	unsigned int hash = 2166136261u;
	for ( const viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		visible++;
		if ( vLight->viewInsideLight ) {
			affecting++;
			hash = ( hash ^ static_cast<unsigned int>( vLight->lightDef != NULL ? vLight->lightDef->index : -1 ) ) * 16777619u;
		}
	}
	const bool changed = !wasEnabled || affecting != lastCount || hash != lastHash;
	bool report = true;
	if ( mode == 1 && !changed ) {
		report = false;
	}
	if ( mode >= 2 && wasEnabled && lastReportFrame >= 0 && backEnd.frameCount - lastReportFrame < Max( 1, r_showViewLightsInterval.GetInteger() ) ) {
		report = false;
	}
	if ( report ) {
		lastReportFrame = backEnd.frameCount;
		lastHash = hash;
		lastCount = affecting;
		wasEnabled = true;
		common->Printf( "ViewLights frame=%d origin=(%.1f %.1f %.1f) area=%d affecting=%d visible=%d\n", backEnd.frameCount,
			origin.x, origin.y, origin.z, backEnd.viewDef->areaNum, affecting, visible );
		for ( const viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
			if ( !vLight->viewInsideLight && mode < 3 ) {
				continue;
			}
			const idRenderLightLocal *light = vLight->lightDef;
			const renderLight_t *parms = light != NULL ? &light->parms : NULL;
			common->Printf( "  %s[%d] %s shader=%s rgb=(%.2f %.2f %.2f) radius=(%.1f %.1f %.1f) shadows=%s\n",
				vLight->viewInsideLight ? "affect" : "visible", light != NULL ? light->index : -1,
				vLight->lightShader == NULL ? "<null>" : vLight->lightShader->IsFogLight() ? "fog" : vLight->lightShader->IsBlendLight() ? "blend"
					: vLight->lightShader->IsAmbientLight() ? "ambient" : vLight->pointLight ? "point" : "projected",
				vLight->lightShader != NULL ? vLight->lightShader->GetName() : "<null>",
				parms != NULL ? parms->shaderParms[0] : 0.0f, parms != NULL ? parms->shaderParms[1] : 0.0f,
				parms != NULL ? parms->shaderParms[2] : 0.0f, parms != NULL ? parms->lightRadius[0] : 0.0f,
				parms != NULL ? parms->lightRadius[1] : 0.0f, parms != NULL ? parms->lightRadius[2] : 0.0f,
				parms != NULL && parms->noShadows ? "off" : RB_GLES3_LightShadowMapped( vLight ) ? "map" : "stencil" );
		}
	}
	if ( !r_showViewLightsVisuals.GetBool() ) {
		return;
	}
	for ( const viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next ) {
		if ( !vLight->viewInsideLight && mode < 3 ) {
			continue;
		}
		const idRenderLightLocal *light = vLight->lightDef;
		if ( light == NULL ) {
			continue;
		}
		const renderLight_t &parms = light->parms;
		idVec4 color( parms.shaderParms[0], parms.shaderParms[1], parms.shaderParms[2], 1.0f );
		float peak = Max( color.x, Max( color.y, color.z ) );
		if ( peak <= 0.0f ) {
			color.Set( 1.0f, 0.25f, 0.25f, 1.0f );
		} else {
			color.ToVec3() *= ( peak > 1.0f ? 1.0f / peak : 1.0f );
			peak = Max( color.x, Max( color.y, color.z ) );
			if ( peak < 0.25f ) {
				color.ToVec3() *= 0.25f / peak;
			}
		}
		const idVec3 &lightOrigin = light->globalLightOrigin;
		const float maxRadius = Max( parms.lightRadius[0], Max( parms.lightRadius[1], parms.lightRadius[2] ) );
		const float cross = idMath::ClampFloat( 8.0f, 64.0f, maxRadius * 0.15f );
		for ( int axis = 0; axis < 3; axis++ ) {
			idVec3 d = vec3_origin;
			d[axis] = cross;
			RB_GLES3_ToolLine( lightOrigin - d, lightOrigin + d, color );
		}
		if ( parms.lightRadius.LengthSqr() > 0.0f ) {
			idVec3 points[8];
			idBox( parms.origin, parms.lightRadius, parms.axis ).ToPoints( points );
			for ( int i = 0; i < 4; i++ ) {
				RB_GLES3_ToolLine( points[i], points[ ( i + 1 ) & 3 ], color );
				RB_GLES3_ToolLine( points[4 + i], points[ 4 + ( ( i + 1 ) & 3 ) ], color );
				RB_GLES3_ToolLine( points[i], points[4 + i], color );
			}
		}
		if ( ( parms.origin - lightOrigin ).LengthSqr() > 1.0f ) {
			RB_GLES3_ToolLine( lightOrigin, parms.origin, color );
		}
		RB_GLES3_AppendDebugText( RB_GLES3_ToolLines(), va( "%s[%d] rgb=(%.2f %.2f %.2f) radius=(%.1f %.1f %.1f)",
			vLight->viewInsideLight ? "affect" : "visible", light->index, parms.shaderParms[0], parms.shaderParms[1],
			parms.shaderParms[2], parms.lightRadius[0], parms.lightRadius[1], parms.lightRadius[2] ),
			lightOrigin + idVec3( 0.0f, 0.0f, idMath::ClampFloat( 10.0f, 96.0f, maxRadius * 0.25f ) ),
			idMath::ClampFloat( 0.015f, 0.05f, maxRadius * 0.00025f ), color, backEnd.viewDef->renderView.viewaxis, 1 );
	}
	RB_GLES3_ToolFlush( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK, CT_TWO_SIDED );
}

/*
=================
RB_GLES3_ShowTrace

tr_trace.cpp's RB_ShowTrace: the surfaces a ray along the view crosses highlighted, their bounds, the expanded
triangles (2: a radius of 5) and the hit
=================
*/
static void RB_GLES3_ShowTrace( drawSurf_t **drawSurfs, int numDrawSurfs ) {
	if ( r_showTrace.GetInteger() == 0 ) {
		return;
	}
	const float radius = r_showTrace.GetInteger() == 2 ? 5.0f : 0.0f;
	const idVec3 start = backEnd.viewDef->renderView.vieworg;
	const idVec3 end = start + 4000.0f * backEnd.viewDef->renderView.viewaxis[0];
	const idVec4 highlight( 1.0f, 0.0f, 0.0f, 0.25f ), expanded( 0.5f, 0.5f, 1.0f, 1.0f );
	for ( int i = 0; i < numDrawSurfs; i++ ) {
		const drawSurf_t *surf = drawSurfs[i];
		const srfTriangles_t *tri = surf->geo;
		const idDrawVert *verts;
		const glIndex_t *indexes;
		if ( surf->space == NULL || !RB_GLES3_ToolGeometry( tri, verts, indexes ) ) {
			continue;
		}
		idVec3 localStart, localEnd;
		R_GlobalPointToLocal( surf->space->modelMatrix, start, localStart );
		R_GlobalPointToLocal( surf->space->modelMatrix, end, localEnd );
		if ( !tri->bounds.Expand( radius ).LineIntersection( localStart, localEnd ) ) {
			continue;
		}
		for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
			RB_GLES3_ToolTri( RB_GLES3_ToWorld( surf->space, verts[ indexes[j] ].xyz ), RB_GLES3_ToWorld( surf->space, verts[ indexes[j + 1] ].xyz ),
				RB_GLES3_ToWorld( surf->space, verts[ indexes[j + 2] ].xyz ), highlight, highlight, highlight );
		}
		RB_GLES3_ToolFlush( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA, CT_TWO_SIDED );
		RB_GLES3_ToolBounds( surf->space, tri->bounds, gles3ToolWhite );
		if ( radius != 0.0f ) {
			// tr_trace.cpp's RB_DrawExpandedTriangles: each triangle facing the start grown by the radius
			for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
				const idVec3 p[3] = { verts[ indexes[j] ].xyz, verts[ indexes[j + 1] ].xyz, verts[ indexes[j + 2] ].xyz };
				idVec3 dir[6];
				dir[0] = p[0] - p[1];
				dir[1] = p[1] - p[2];
				dir[2] = p[2] - p[0];
				const idVec3 normal = dir[0].Cross( dir[1] );
				if ( normal * p[0] < normal * localStart ) {
					continue;
				}
				for ( int k = 0; k < 3; k++ ) {
					dir[k] = normal.Cross( dir[k] );
					dir[k].Normalize();
				}
				idVec3 loop[15];
				int count = 0;
				for ( int k = 0; k < 3; k++ ) {
					const int l = ( k + 1 ) % 3;
					dir[4] = ( dir[k] + dir[l] ) * 0.5f;
					dir[4].Normalize();
					dir[3] = ( dir[k] + dir[4] ) * 0.5f;
					dir[3].Normalize();
					dir[5] = ( dir[4] + dir[l] ) * 0.5f;
					dir[5].Normalize();
					loop[count++] = p[l] + dir[k] * radius;
					loop[count++] = p[l] + dir[3] * radius;
					loop[count++] = p[l] + dir[4] * radius;
					loop[count++] = p[l] + dir[5] * radius;
					loop[count++] = p[l] + dir[l] * radius;
				}
				for ( int k = 0; k < count; k++ ) {
					RB_GLES3_ToolLine( RB_GLES3_ToWorld( surf->space, loop[k] ), RB_GLES3_ToWorld( surf->space, loop[ ( k + 1 ) % count ] ), expanded );
				}
			}
		}
		const localTrace_t hit = R_LocalTrace( localStart, localEnd, radius, tri );
		if ( hit.fraction < 1.0f ) {
			RB_GLES3_ToolBounds( surf->space, idBounds( hit.point ).Expand( 1.0f ), gles3ToolWhite );
		}
		RB_GLES3_ToolFlush( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK, CT_TWO_SIDED );
	}
}

/*
===============================================================================

	The screen's tools

===============================================================================
*/

// a view of a copy of the view (debugView): PROGRAM_A r_showIntensity's colour ramp, else the depth as grey
static void RB_GLES3_DrawDebugView( int variant ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_DEBUG_VIEW, variant );
	if ( program == NULL ) {
		return;
	}
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
}

// tr_rendertools.cpp's RB_ShowDepthBuffer: the depth as grey, from a copy of the view's
static void RB_GLES3_ShowDepth( void ) {
	if ( !r_showDepth.GetBool() || globalImages->currentDepthImage == NULL ) {
		return;
	}
	if ( !backEnd.currentDepthCopied ) {
		RB_GLES3_CaptureCurrentDepth();
	}
	if ( !backEnd.currentDepthCopied ) {
		return;
	}
	GL_SelectTexture( 0 );
	globalImages->currentDepthImage->Bind();
	RB_GLES3_DrawDebugView( 0 );
}

// tr_rendertools.cpp's RB_ShowIntensity: the brightest channel of each pixel, red through green to blue
static void RB_GLES3_ShowIntensity( void ) {
	if ( !r_showIntensity.GetBool() || globalImages->currentRenderImage == NULL ) {
		return;
	}
	RB_GLES3_CaptureCurrentRender();
	GL_SelectTexture( 0 );
	globalImages->currentRenderImage->Bind();
	RB_GLES3_DrawDebugView( GLES3_VAR_PROGRAM_A );
}

// a texture of the tools' own (the gamma charts), made on first use, never deleted
static GLuint	gles3ToolTexture = 0;
static int		gles3ToolTextureGeneration = -1;

// an RGBA image at pixel x, y of the view (1:1, as glDrawPixels drew it), flipped: the image's first row at the bottom
static void RB_GLES3_DrawPixels( const byte *rgba, int width, int height, int x, int y ) {
	if ( gles3ToolTexture == 0 || gles3ToolTextureGeneration != tr.glContextGeneration ) {
		glGenTextures( 1, &gles3ToolTexture );
		gles3ToolTextureGeneration = tr.glContextGeneration;
		GL_SelectTexture( 0 );
		R_BindTextureForDirectAccess( GL_TEXTURE_2D, gles3ToolTexture );
		glTexStorage2D( GL_TEXTURE_2D, 1, GL_RGBA8, width, height );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_BLIT, 0 );
	if ( program == NULL ) {
		return;
	}
	GL_SelectTexture( 0 );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, gles3ToolTexture );
	glPixelStorei( GL_UNPACK_ALIGNMENT, 1 );
	glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba );
	const int viewX = RB_TileOffsetX() + backEnd.viewDef->viewport.x1;
	const int viewY = RB_TileOffsetY() + backEnd.viewDef->viewport.y1;
	glViewport( viewX + x, viewY + y, width, height );
	glScissor( viewX + x, viewY + y, width, height );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	GL_Cull( CT_TWO_SIDED );
	glDisable( GL_STENCIL_TEST );
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, 1.0f, 0.0f, 0.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	R_BindTextureForDirectAccess( GL_TEXTURE_2D, 0 );
	glViewport( viewX, viewY, backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1,
		backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1 );
	RB_GLES3_ToolViewScissor();
}

static const int GLES3_GAMMA_WIDTH = 512;
static const int GLES3_GAMMA_HEIGHT = 512;
static const int GLES3_GAMMA_BAR = 64;

/*
=================
RB_GLES3_TestGamma

tr_rendertools.cpp's RB_TestGamma: each channel mask's solid and dithered bars, the bottom row's geometric steps
=================
*/
static void RB_GLES3_TestGamma( void ) {
	if ( r_testGamma.GetInteger() <= 0 ) {
		return;
	}
	byte *image = static_cast<byte *>( R_ClearedStaticAlloc( GLES3_GAMMA_WIDTH * GLES3_GAMMA_HEIGHT * 4 ) );
	for ( int mask = 0; mask < 8; mask++ ) {
		const int y = mask * GLES3_GAMMA_BAR;
		for ( int c = 0; c < 4; c++ ) {
			const int v = c * 64 + 32;
			for ( int i = 0; i < GLES3_GAMMA_BAR / 2; i++ ) {
				for ( int j = 0; j < GLES3_GAMMA_WIDTH / 4; j++ ) {
					byte *solid = &image[ ( ( y + i ) * GLES3_GAMMA_WIDTH + c * GLES3_GAMMA_WIDTH / 4 + j ) * 4 ];
					byte *dithered = &image[ ( ( y + GLES3_GAMMA_BAR / 2 + i ) * GLES3_GAMMA_WIDTH + c * GLES3_GAMMA_WIDTH / 4 + j ) * 4 ];
					const int dither = ( ( i ^ j ) & 1 ) ? c * 64 : c * 64 + 63;
					for ( int comp = 0; comp < 3; comp++ ) {
						if ( mask & ( 1 << comp ) ) {
							solid[comp] = static_cast<byte>( v );
							dithered[comp] = static_cast<byte>( dither );
						}
					}
					solid[3] = dithered[3] = 255;
				}
			}
		}
	}
	float scale = 1.0f;
	for ( int c = 0; c < 4; c++ ) {
		const byte v = static_cast<byte>( idMath::ClampInt( 0, 255, static_cast<int>( 64 * scale ) ) );
		scale *= 1.5f;
		for ( int i = 0; i < GLES3_GAMMA_BAR; i++ ) {
			for ( int j = 0; j < GLES3_GAMMA_WIDTH / 4; j++ ) {
				byte *p = &image[ ( i * GLES3_GAMMA_WIDTH + c * GLES3_GAMMA_WIDTH / 4 + j ) * 4 ];
				p[0] = p[1] = p[2] = v;
				p[3] = 255;
			}
		}
	}
	const int viewWidth = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
	const int viewHeight = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
	RB_GLES3_DrawPixels( image, GLES3_GAMMA_WIDTH, GLES3_GAMMA_HEIGHT, idMath::Ftoi( viewWidth * 0.01f ), idMath::Ftoi( viewHeight * 0.01f ) );
	R_StaticFree( image );
}

// tr_rendertools.cpp's RB_TestGammaBias: the geometric steps at biases -40 to 30
static void RB_GLES3_TestGammaBias( void ) {
	if ( r_testGammaBias.GetInteger() <= 0 ) {
		return;
	}
	byte *image = static_cast<byte *>( R_ClearedStaticAlloc( GLES3_GAMMA_WIDTH * GLES3_GAMMA_HEIGHT * 4 ) );
	int y = 0;
	for ( int bias = -40; bias < 40; bias += 10, y += GLES3_GAMMA_BAR ) {
		float scale = 1.0f;
		for ( int c = 0; c < 4; c++ ) {
			const byte v = static_cast<byte>( idMath::ClampInt( 0, 255, static_cast<int>( 64 * scale + bias ) ) );
			scale *= 1.5f;
			for ( int i = 0; i < GLES3_GAMMA_BAR; i++ ) {
				for ( int j = 0; j < GLES3_GAMMA_WIDTH / 4; j++ ) {
					byte *p = &image[ ( ( y + i ) * GLES3_GAMMA_WIDTH + c * GLES3_GAMMA_WIDTH / 4 + j ) * 4 ];
					p[0] = p[1] = p[2] = v;
					p[3] = 255;
				}
			}
		}
	}
	const int viewWidth = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
	const int viewHeight = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
	RB_GLES3_DrawPixels( image, GLES3_GAMMA_WIDTH, GLES3_GAMMA_HEIGHT, idMath::Ftoi( viewWidth * 0.01f ), idMath::Ftoi( viewHeight * 0.01f ) );
	R_StaticFree( image );
}

/*
=================
RB_GLES3_TestImage

tr_rendertools.cpp's RB_TestImage: tr.testImage (or the test video's frame) over the bottom middle of the view
=================
*/
static void RB_GLES3_TestImage( void ) {
	idImage *image = tr.testImage;
	if ( image == NULL ) {
		return;
	}
	float w, h;
	if ( tr.testVideo != NULL ) {
		const cinData_t cin = tr.testVideo->ImageForTime( static_cast<int>( 1000 * ( backEnd.viewDef->floatTime - tr.testVideoStartTime ) ) );
		if ( cin.image == NULL ) {
			tr.testImage = NULL;
			return;
		}
		image->UploadScratch( cin.image, cin.imageWidth, cin.imageHeight );
		w = 0.25f;
		h = 0.25f;
	} else {
		const int largest = Max( image->GetOpts().width, image->GetOpts().height );
		if ( largest <= 0 ) {
			return;
		}
		w = 0.25f * image->GetOpts().width / largest;
		h = 0.25f * image->GetOpts().height / largest;
		w *= static_cast<float>( glConfig.vidHeight ) / glConfig.vidWidth;
	}
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_BLIT, 0 );
	if ( program == NULL ) {
		return;
	}
	const int viewX = RB_TileOffsetX() + backEnd.viewDef->viewport.x1;
	const int viewY = RB_TileOffsetY() + backEnd.viewDef->viewport.y1;
	const int viewWidth = backEnd.viewDef->viewport.x2 - backEnd.viewDef->viewport.x1 + 1;
	const int viewHeight = backEnd.viewDef->viewport.y2 - backEnd.viewDef->viewport.y1 + 1;
	const int x = viewX + idMath::Ftoi( ( 0.5f - w ) * viewWidth );
	const int width = idMath::Ftoi( 2.0f * w * viewWidth );
	const int height = idMath::Ftoi( 2.0f * h * viewHeight );
	glViewport( x, viewY, width, height );
	glScissor( x, viewY, width, height );
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA );
	GL_Cull( CT_TWO_SIDED );
	GL_SelectTexture( 0 );
	image->Bind();
	// the quad's texture coordinates: t 1 at the bottom, 0 at the top
	R_GLES3_SetParm( RP_TEXMATRIX_S, 1.0f, -1.0f, 0.0f, 1.0f );
	R_GLES3_UseProgram( program );
	RB_GLES3_DrawFullscreenTriangle();
	glViewport( viewX, viewY, viewWidth, viewHeight );
	RB_GLES3_ToolViewScissor();
}

/*
===============================================================================

	The debug lines' cvars

===============================================================================
*/

/*
=================
RB_GLES3_ShowOverdraw

tr_render.cpp's RB_ShowOverdraw, before the view draws: every surface (1), every interaction (2) or both (3) with
_overdrawtest (Prey's textures/common/overdrawtest filters by an image no retail pack has)
=================
*/
void RB_GLES3_ShowOverdraw( void ) {
	if ( r_showOverDraw.GetInteger() == 0 ) {
		return;
	}
	// resolved by R_InitMaterials on the main thread: _overdrawtest, a tenth of white added per layer
	const idMaterial *material = tr.overdrawMaterial;
	if ( material == NULL ) {
		return;
	}
	viewDef_t *view = const_cast<viewDef_t *>( backEnd.viewDef );
	const int numDrawSurfs = view->numDrawSurfs;
	int interactions = 0;
	for ( viewLight_t *vLight = view->viewLights; vLight != NULL; vLight = vLight->next ) {
		for ( const drawSurf_t *surf = vLight->localInteractions; surf != NULL; surf = surf->nextOnLight ) {
			interactions++;
		}
		for ( const drawSurf_t *surf = vLight->globalInteractions; surf != NULL; surf = surf->nextOnLight ) {
			interactions++;
		}
	}
	// the list and the material's registers in the back end's own storage (heap, never freed: nothing runs at exit):
	// R_FrameAlloc is the front end's, which on the render thread is filling the next frame
	static drawSurf_t **overdrawSurfs = NULL;
	static int overdrawCapacity = 0;
	static float *overdrawRegisters = NULL;
	static int overdrawRegisterCount = 0;
	if ( numDrawSurfs + interactions > overdrawCapacity ) {
		delete[] overdrawSurfs;
		overdrawCapacity = numDrawSurfs + interactions + 1024;
		overdrawSurfs = new drawSurf_t *[ overdrawCapacity ];
	}
	if ( material->GetNumRegisters() > overdrawRegisterCount ) {
		delete[] overdrawRegisters;
		overdrawRegisterCount = material->GetNumRegisters();
		overdrawRegisters = new float[ overdrawRegisterCount ];
	}
	// the surfaces' registers are their own material's: the stages' conditions and colour read the overdraw
	// material's registers by its own indexes (with the old ones a stage drew white or not at all)
	float entityParms[MAX_ENTITY_SHADER_PARMS];
	memset( entityParms, 0, sizeof( entityParms ) );
	material->EvaluateRegisters( overdrawRegisters, entityParms, view, NULL );
	drawSurf_t **newDrawSurfs = overdrawSurfs;
	int i = 0;
	for ( ; i < numDrawSurfs; i++ ) {
		drawSurf_t *surf = view->drawSurfs[i];
		if ( surf->material != NULL ) {
			surf->material = material;
			surf->shaderRegisters = overdrawRegisters;
		}
		newDrawSurfs[i] = surf;
	}
	for ( viewLight_t *vLight = view->viewLights; vLight != NULL; vLight = vLight->next ) {
		for ( int list = 0; list < 2; list++ ) {
			for ( const drawSurf_t *surf = list ? vLight->globalInteractions : vLight->localInteractions; surf != NULL; surf = surf->nextOnLight ) {
				const_cast<drawSurf_t *>( surf )->material = material;
				const_cast<drawSurf_t *>( surf )->shaderRegisters = overdrawRegisters;
				newDrawSurfs[i++] = const_cast<drawSurf_t *>( surf );
			}
		}
		vLight->localInteractions = NULL;
		vLight->globalInteractions = NULL;
	}
	switch ( r_showOverDraw.GetInteger() ) {
		case 1:
			view->drawSurfs = newDrawSurfs;
			view->numDrawSurfs = numDrawSurfs;
			break;
		case 2:
			view->drawSurfs = &newDrawSurfs[numDrawSurfs];
			view->numDrawSurfs = interactions;
			break;
		case 3:
			view->drawSurfs = newDrawSurfs;
			view->numDrawSurfs += interactions;
			break;
	}
}

// whether a tool draws over the view (or reads it): the view keeps its own target and depth for it (the game's debug
// lines, text and polygons: RB_GLES3_DebugGeometryWaits)
bool RB_GLES3_DebugToolsWanted( void ) {
	static const char *const names[] = {
		"r_showDepth", "r_showDominantTri", "r_showEdges", "r_showIntensity",
		"r_showLightCount", "r_showLightGrid", "r_showLights", "r_showNormals",
		"r_showPortals", "r_showShadowCount", "r_showSilhouette", "r_showSurfaceInfo",
		"r_showTangentSpace", "r_showTexturePolarity", "r_showTextureVectors", "r_showTrace",
		"r_showTris", "r_showUnsmoothedTangents", "r_showVertexColor", "r_showViewEntitys",
		"r_showViewLights", "r_testGamma", "r_testGammaBias", "r_testImage",
		"r_shadowMapDebugOverlay",
	};
	static idCVar *cvars[ sizeof( names ) / sizeof( names[0] ) ];
	static bool found = false;
	if ( !found ) {
		for ( int i = 0; i < static_cast<int>( sizeof( names ) / sizeof( names[0] ) ); i++ ) {
			cvars[i] = cvarSystem->Find( names[i] );
		}
		found = true;
	}
	for ( const idCVar *cvar : cvars ) {
		if ( cvar != NULL && cvar->GetString()[0] != '\0' && idStr::Cmp( cvar->GetString(), "0" ) != 0 ) {
			return true;
		}
	}
	return false;
}

/*
=================
RB_GLES3_ClassicDebugTools

tr_rendertools.cpp's RB_RenderDebugTools, before the debug lines, text and polygons (RB_GLES3_RenderDebugTools draws
those): every tool in its order; after: r_showTrace
=================
*/
void RB_GLES3_ClassicDebugTools( bool afterDebugGeometry ) {
	if ( backEnd.viewDef->viewEntitys == NULL ) {
		return;
	}
	drawSurf_t **drawSurfs = backEnd.viewDef->drawSurfs;
	const int numDrawSurfs = backEnd.viewDef->numDrawSurfs;
	RB_GLES3_ToolViewScissor();
	if ( afterDebugGeometry ) {
		RB_GLES3_ShowTrace( drawSurfs, numDrawSurfs );
		backEnd.currentSpace = NULL;
		return;
	}
	RB_GLES3_ShowLightCount();
	RB_GLES3_ShowShadowCount();
	RB_GLES3_ShowSurfaceColors( drawSurfs, numDrawSurfs );
	RB_GLES3_ShowTris( drawSurfs, numDrawSurfs );
	// r_showSurfaceInfo: traced by the front end (RenderWorld.cpp), its text drawn with the debug text
	RB_GLES3_ShowEdges( drawSurfs, numDrawSurfs );
	RB_GLES3_ShowNormals( drawSurfs, numDrawSurfs );
	RB_GLES3_ShowViewEntitys();
	RB_GLES3_ShowLights();
	RB_GLES3_ReportViewLights();
	RB_GLES3_ShowLightGrid();
	RB_GLES3_ShowTextureVectors( drawSurfs, numDrawSurfs );
	RB_GLES3_ShowDominantTris( drawSurfs, numDrawSurfs );
	RB_GLES3_TestGamma();
	RB_GLES3_TestGammaBias();
	RB_GLES3_TestImage();
	RB_GLES3_ShowPortals();
	RB_GLES3_ShowSilhouette();
	RB_GLES3_ShowDepth();
	RB_GLES3_ShowIntensity();
	backEnd.currentSpace = NULL;
	backEnd.glState.forceGlState = true;
}

#endif /* OPR06_GLES3 */
