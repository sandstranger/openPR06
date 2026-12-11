// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.0 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	Forward multi light interactions (the app's Doom 3 BFG port's LightBatch,
	5514000c): every light draws the surfaces it lights once per light, one
	interaction at a time; the lights whose shadows need no stencil (shadow
	maps, or no shadows) light a surface up to four light stages at a time
	instead, in one draw per interaction, blended one one with depth equal as
	their draws would be.

	- A slot is a light stage: its projection and falloff (localized, its
	  texture matrix baked in), its origin, its colour, its shadow map.
	- The batched lights' interaction surfaces are grouped by model surface
	  and space (the ambient surface every light's triangles index): the same
	  surface of several lights, as the BFG port's DrawForwardLightBatches.
	  One light's surface draws its own triangles. Several lights' draw
	  more than any one light lit: a model's surface whole, a world surface
	  the triangles its lights lit (without the same twice). The world
	  surfaces of a material with the same lights, one light or several,
	  are one draw over the merged world's vertexes. A pixel only gets a slot's light inside the
	  light's volume and, where that light's triangles left out those facing
	  away from it (drawSurf_t::lightBackFaces), not on a triangle facing away
	  from the light (the program tests the plane of the triangle).
	- Its bump / diffuse / specular sets are found as RB_CreateSingleDrawInteractions
	  finds them, the light's colour left out of the stage colours and put in
	  the slot's.

	Not batched, one light at a time as before: fog and blend lights, ambient
	lights, lights of an invisible ink spectrum, lights with stencil shadows
	(the stencil test is the light's), lights with cascaded maps (a slot holds
	one), translucent surfaces, and surfaces with interaction programs of
	their own (skin, hair, ...: per light programs).

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"

idCVar r_gles3LightBatching( "r_gles3LightBatching", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"OpenGL ES 3.0 renderer: lights without stencil shadows light a surface up to four light stages at a time, one draw per interaction instead of one per light" );
idCVar r_gles3ShowLightBatches( "r_gles3ShowLightBatches", "0", CVAR_RENDERER | CVAR_BOOL,
	"print for every view what the multi light interactions drew" );

static const int GLES3_LIGHT_SLOT_VEC4S = 20;
static const int GLES3_LIGHT_BATCH_SLOTS = 4;
static const int GLES3_MAX_BATCH_LIGHTS = 128;

/*
===============================================================================

	Which lights, which surfaces

===============================================================================
*/

static const viewLight_t *	gles3BatchedLights[GLES3_MAX_BATCH_LIGHTS];
static int					gles3NumBatchedLights = 0;
static const viewDef_t *	gles3BatchView = NULL;

static bool RB_GLES3_LightBatchable( const viewLight_t *vLight ) {
	const idMaterial *lightShader = vLight->lightShader;
	if ( lightShader == NULL || lightShader->IsFogLight() || lightShader->IsBlendLight() || lightShader->IsAmbientLight()
			|| lightShader->Spectrum() != 0 ) {
		return false;
	}
	if ( vLight->localInteractions == NULL && vLight->globalInteractions == NULL ) {
		return false;
	}
	if ( RB_GLES3_LightShadowMapped( vLight ) ) {
		// the maps hold every shadow, in one cascade a slot can carry
		return vLight->globalShadowMapStencilSupplements == NULL && vLight->localShadowMapStencilSupplements == NULL
			&& RB_GLES3_LightShadowSlotCompatible( vLight );
	}
	return !r_shadows.GetBool() || ( vLight->globalShadows == NULL && vLight->localShadows == NULL );
}

// a surface whose stages are all bump / diffuse / specular sets: no interaction program of its own
static bool RB_GLES3_SurfaceBatchable( const drawSurf_t *surf ) {
	const idMaterial *shader = surf->material;
	if ( shader == NULL || surf->geo == NULL ) {
		return false;
	}
	for ( int i = 0; i < shader->GetNumStages(); i++ ) {
		const shaderStage_t *stage = shader->GetStage( i );
		if ( stage->lighting == SL_INTERACTION && stage->newStage != NULL ) {
			return false;
		}
	}
	return true;
}

bool RB_GLES3_LightIsBatched( const viewLight_t *vLight ) {
	if ( gles3BatchView != backEnd.viewDef ) {
		return false;
	}
	for ( int i = 0; i < gles3NumBatchedLights; i++ ) {
		if ( gles3BatchedLights[i] == vLight ) {
			return true;
		}
	}
	return false;
}

// whether the per light interactions leave the surface to the batch
bool RB_GLES3_SurfaceDrawnByBatch( const viewLight_t *vLight, const drawSurf_t *surf ) {
	return RB_GLES3_LightIsBatched( vLight ) && RB_GLES3_SurfaceBatchable( surf );
}

/*
===============================================================================

	The entries: a batched light's surface

===============================================================================
*/

struct gles3BatchEntry_t {
	const srfTriangles_t *	geo;			// the light's triangles of the surface
	const srfTriangles_t *	modelGeo;		// the surface they index: what the group draws
	const viewEntity_t *	space;
	const drawSurf_t *		surf;
	const viewLight_t *		vLight;
	bool					localReceiver;
	bool					backFaces;		// the light's triangles keep those facing away from it, or all of them
	int						lightOrder;
};

// the model surface a light's triangles index (their ambient surface), the triangles themselves without one
static const srfTriangles_t *RB_GLES3_ModelGeo( const srfTriangles_t *geo ) {
	const srfTriangles_t *ambient = geo->ambientSurface;
	if ( ambient != NULL && ambient != geo && ambient->numVerts == geo->numVerts && ambient->ambientCache == geo->ambientCache ) {
		return ambient;
	}
	return geo;
}

// grown, never freed: nothing here may run a destructor at exit()
static gles3BatchEntry_t *	gles3BatchEntries = NULL;
static int					gles3BatchEntryCapacity = 0;
static int					gles3NumBatchEntries = 0;

static void RB_GLES3_AddBatchEntry( const drawSurf_t *surf, const viewLight_t *vLight, bool localReceiver, int lightOrder ) {
	if ( gles3NumBatchEntries == gles3BatchEntryCapacity ) {
		const int capacity = Max( 1024, gles3BatchEntryCapacity * 2 );
		gles3BatchEntry_t *entries = static_cast<gles3BatchEntry_t *>( Mem_Alloc( capacity * sizeof( gles3BatchEntry_t ), MA_RENDER ) );
		if ( gles3BatchEntries != NULL ) {
			memcpy( entries, gles3BatchEntries, gles3NumBatchEntries * sizeof( gles3BatchEntry_t ) );
			Mem_Free( gles3BatchEntries );
		}
		gles3BatchEntries = entries;
		gles3BatchEntryCapacity = capacity;
	}
	gles3BatchEntry_t &entry = gles3BatchEntries[ gles3NumBatchEntries++ ];
	entry.geo = surf->geo;
	entry.modelGeo = RB_GLES3_ModelGeo( surf->geo );
	entry.space = surf->space;
	entry.surf = surf;
	entry.vLight = vLight;
	entry.localReceiver = localReceiver;
	entry.backFaces = surf->lightBackFaces || entry.geo == entry.modelGeo
		|| ( entry.geo->indexes != NULL && entry.geo->indexes == entry.modelGeo->indexes );
	entry.lightOrder = lightOrder;
}

static int RB_GLES3_CompareBatchEntries( const void *a, const void *b ) {
	const gles3BatchEntry_t *ea = static_cast<const gles3BatchEntry_t *>( a );
	const gles3BatchEntry_t *eb = static_cast<const gles3BatchEntry_t *>( b );
	if ( ea->modelGeo != eb->modelGeo ) {
		return reinterpret_cast<uintptr_t>( ea->modelGeo ) < reinterpret_cast<uintptr_t>( eb->modelGeo ) ? -1 : 1;
	}
	if ( ea->space != eb->space ) {
		return reinterpret_cast<uintptr_t>( ea->space ) < reinterpret_cast<uintptr_t>( eb->space ) ? -1 : 1;
	}
	return ea->lightOrder - eb->lightOrder;
}

/*
===============================================================================

	The slots

===============================================================================
*/

struct gles3LightSlot_t {
	const viewLight_t *		vLight;
	const shaderStage_t *	lightStage;
	idImage *				falloffImage;
	idVec4					data[GLES3_LIGHT_SLOT_VEC4S];
};

static gles3LightSlot_t	gles3Slots[ GLES3_MAX_BATCH_LIGHTS ];
static int				gles3NumSlots = 0;

// the light's stages of the entry as slots, localized to the surface's space; facing: the draw holds triangles the
// light's own left out, those facing away from it are kept dark
static void RB_GLES3_AddSlots( const gles3BatchEntry_t &entry, bool facing ) {
	const viewLight_t *vLight = entry.vLight;
	const idMaterial *lightShader = vLight->lightShader;
	const float *lightRegs = vLight->shaderRegisters;
	const viewEntity_t *space = entry.space;
	idPlane lightProject[4];
	for ( int i = 0; i < 4; i++ ) {
		R_GlobalPlaneToLocal( space->modelMatrix, vLight->lightProject[i], lightProject[i] );
	}
	idVec3 localLightOrigin;
	R_GlobalPointToLocal( space->modelMatrix, vLight->globalLightOrigin, localLightOrigin );

	for ( int stageNum = 0; stageNum < lightShader->GetNumStages() && gles3NumSlots < GLES3_MAX_BATCH_LIGHTS; stageNum++ ) {
		const shaderStage_t *lightStage = lightShader->GetStage( stageNum );
		if ( !lightRegs[ lightStage->conditionRegister ] ) {
			continue;
		}
		gles3LightSlot_t &slot = gles3Slots[ gles3NumSlots ];
		memset( slot.data, 0, sizeof( slot.data ) );
		slot.vLight = vLight;
		slot.lightStage = lightStage;
		slot.falloffImage = vLight->falloffImage;
		idPlane projection[4];
		memcpy( projection, lightProject, sizeof( projection ) );
		// the light's volume (the program's inside test): S and T as they are, Q and the falloff are not changed
		slot.data[18].Set( projection[0][0], projection[0][1], projection[0][2], projection[0][3] );
		slot.data[19].Set( projection[1][0], projection[1][1], projection[1][2], projection[1][3] );
		if ( lightStage->texture.hasMatrix ) {
			float matrix[16];
			RB_GetShaderTextureMatrix( lightRegs, &lightStage->texture, matrix );
			RB_GLES3_BakeTextureMatrixIntoTexgen( projection, matrix );
		}
		for ( int i = 0; i < 4; i++ ) {
			slot.data[i].Set( projection[i][0], projection[i][1], projection[i][2], projection[i][3] );
		}
		const float color[4] = {
			backEnd.lightScale * lightRegs[ lightStage->color.registers[0] ],
			backEnd.lightScale * lightRegs[ lightStage->color.registers[1] ],
			backEnd.lightScale * lightRegs[ lightStage->color.registers[2] ],
			lightRegs[ lightStage->color.registers[3] ]
		};
		if ( color[0] <= 0.0f && color[1] <= 0.0f && color[2] <= 0.0f ) {
			continue;
		}
		slot.data[5].Set( color[0], color[1], color[2], facing ? 1.0f : 0.0f );
		const int shadowKind = RB_GLES3_ShadowSlot( vLight, entry.localReceiver, space, &slot.data[6] );
		slot.data[4].Set( localLightOrigin.x, localLightOrigin.y, localLightOrigin.z, static_cast<float>( shadowKind ) );
		gles3NumSlots++;
	}
}

/*
===============================================================================

	Drawing a surface for its slots

===============================================================================
*/

// what a batch's draws draw (RB_GLES3_DrawSlots)
enum gles3BatchDrawMode_t {
	GLES3_BATCH_OWN,		// the surface's triangles for its light
	GLES3_BATCH_MODEL,		// the model surface whole
	GLES3_BATCH_WORLD		// world triangles over the merged world's vertexes
};
static gles3BatchDrawMode_t		gles3BatchDrawMode = GLES3_BATCH_OWN;
static bool						gles3BatchHoldsMore = false;	// more than the lights' own triangles: the slots' tests
static const srfTriangles_t *	gles3BatchModelGeo = NULL;
static const glIndex_t *		gles3BatchWorldIndexes = NULL;
static int						gles3BatchNumWorldIndexes = 0;

struct gles3BatchStats_t {
	int	worldMerged;		// world surfaces drawn with others of their material
	int	surfaces;
	int	draws;
	int	slots;
	int	singleDraws;		// what one light at a time would have drawn
};
static gles3BatchStats_t gles3BatchStats;

// one interaction set of the surface for slots [first, first + count)
static void RB_GLES3_DrawSlots( const drawSurf_t *surf, const drawInteraction_t &din, int first, int count ) {
	const int variant = ( din.alphaTestThreshold > 0.0f ? GLES3_VAR_ALPHA_TEST : 0 ) | R_GLES3_NormalMapVariant( din.bumpImage );
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_INTERACTION_MULTI, variant );
	if ( program == NULL ) {
		return;
	}
	R_GLES3_SetParm( RP_LOCAL_VIEW_ORIGIN, din.localViewOrigin.ToFloatPtr() );
	R_GLES3_SetParm( RP_BUMP_MATRIX_S, din.bumpMatrix[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_BUMP_MATRIX_T, din.bumpMatrix[1].ToFloatPtr() );
	R_GLES3_SetParm( RP_DIFFUSE_MATRIX_S, din.diffuseMatrix[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_DIFFUSE_MATRIX_T, din.diffuseMatrix[1].ToFloatPtr() );
	R_GLES3_SetParm( RP_SPECULAR_MATRIX_S, din.specularMatrix[0].ToFloatPtr() );
	R_GLES3_SetParm( RP_SPECULAR_MATRIX_T, din.specularMatrix[1].ToFloatPtr() );
	float specularParms[4];
	R_InteractionSpecularParms( din.specularExponent, din.specularBrightness, specularParms );
	R_GLES3_SetParm( RP_SPECULAR_PARMS, specularParms );
	R_GLES3_SetParm( RP_DIFFUSE_COLOR, din.diffuseColor.ToFloatPtr() );
	// doubled, as the ARB2 path passes it to the mod's interaction program
	R_GLES3_SetParm( RP_SPECULAR_COLOR, din.specularColor[0] * 2.0f, din.specularColor[1] * 2.0f,
		din.specularColor[2] * 2.0f, din.specularColor[3] * 2.0f );
	R_GLES3_SetParm( RP_ALPHA_TEST, din.alphaTestThreshold, 0.0f, 0.0f, 0.0f );
	switch ( din.vertexColor ) {
		case SVC_MODULATE:
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 1.0f, 1.0f, 1.0f, 1.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 0.0f, 0.0f, 0.0f, 0.0f );
			break;
		case SVC_INVERSE_MODULATE:
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, -1.0f, -1.0f, -1.0f, -1.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 1.0f, 1.0f, 1.0f, 1.0f );
			break;
		default:
			R_GLES3_SetParm( RP_VERTEX_COLOR_MODULATE, 0.0f, 0.0f, 0.0f, 0.0f );
			R_GLES3_SetParm( RP_VERTEX_COLOR_ADD, 1.0f, 1.0f, 1.0f, 1.0f );
			break;
	}
	R_GLES3_SetParm( RP_USER_0, static_cast<float>( count ), RB_GLES3_ShadowAtlasTexel( 0 ), RB_GLES3_ShadowAtlasTexel( 1 ),
		RB_GLES3_ShadowLookups() );
	// y: the draw holds more than the lights' own triangles (a model's surface whole, the world's): each slot only
	// inside its light's volume
	R_GLES3_SetParm( RP_USER_1, RB_GLES3_ShadowAtlasTexel( 2 ), gles3BatchHoldsMore ? 1.0f : 0.0f, 0.0f, 0.0f );

	GL_SelectTexture( 0 );
	din.bumpImage->Bind();
	GL_SelectTexture( 1 );
	din.diffuseImage->Bind();
	GL_SelectTexture( 2 );
	din.specularImage->Bind();
	GL_SelectTexture( 3 );
	globalImages->specularTableImage->Bind();
	for ( int i = 0; i < count; i++ ) {
		const gles3LightSlot_t &slot = gles3Slots[ first + i ];
		GL_SelectTexture( 4 + i );
		RB_BindVariableStageImage( &slot.lightStage->texture, slot.vLight->shaderRegisters );
		idImage *falloff = slot.falloffImage != NULL ? slot.falloffImage : globalImages->whiteImage;
		if ( !falloff->IsLoaded() ) {
			falloff->Bind();	// loads it, on the tracked unit
		}
		R_BindUntrackedTextureUnit( 8 + i, GL_TEXTURE_2D, falloff->GetDeviceHandle() );
	}
	R_BindUntrackedTextureUnit( 12, GL_TEXTURE_2D, RB_GLES3_ShadowAtlasTexture( 0 ) );
	R_BindUntrackedTextureUnit( 13, GL_TEXTURE_2D, RB_GLES3_ShadowAtlasTexture( 1 ) );
	R_BindUntrackedTextureUnit( 14, GL_TEXTURE_2D, RB_GLES3_ShadowAtlasTexture( 2 ) );
	GL_SelectTexture( 0 );

	R_GLES3_UseProgram( program );
	const GLint slotsLocation = R_GLES3_ProgramSlotsLocation( program );
	if ( slotsLocation >= 0 ) {
		static float slotData[ GLES3_LIGHT_BATCH_SLOTS * GLES3_LIGHT_SLOT_VEC4S * 4 ];
		for ( int i = 0; i < count; i++ ) {
			memcpy( &slotData[ i * GLES3_LIGHT_SLOT_VEC4S * 4 ], gles3Slots[ first + i ].data, sizeof( gles3Slots[0].data ) );
		}
		glUniform4fv( slotsLocation, count * GLES3_LIGHT_SLOT_VEC4S, slotData );
	}
	switch ( gles3BatchDrawMode ) {
		case GLES3_BATCH_MODEL:
			RB_GLES3_DrawElements( gles3BatchModelGeo );
			break;
		case GLES3_BATCH_WORLD:
			RB_GLES3_DrawWorldIndexes( gles3BatchWorldIndexes, gles3BatchNumWorldIndexes );
			break;
		default:
			RB_GLES3_DrawElements( surf->geo );
			break;
	}
	gles3BatchStats.draws++;
	gles3BatchStats.slots += count;
	if ( gles3BatchDrawMode == GLES3_BATCH_WORLD ) {
		gles3FrameStats.batchWorldDraws++;
	} else {
		gles3FrameStats.batchModelDraws++;
	}
	gles3FrameStats.batchPairs += count;
}

// RB_GLES3_SubmitInteraction's test: the set adds something
static bool RB_GLES3_FinishBatchSet( drawInteraction_t &din ) {
	if ( din.bumpImage == NULL ) {
		return false;
	}
	if ( din.diffuseImage == NULL || r_skipDiffuse.GetBool() ) {
		din.diffuseImage = globalImages->blackImage;
	}
	if ( din.specularImage == NULL || r_skipSpecular.GetBool() ) {
		din.specularImage = globalImages->blackImage;
	}
	if ( r_skipBump.GetBool() ) {
		din.bumpImage = globalImages->flatNormalMap;
	}
	return ( ( din.diffuseColor[0] > 0 || din.diffuseColor[1] > 0 || din.diffuseColor[2] > 0 )
			&& din.diffuseImage != globalImages->blackImage )
		|| ( ( din.specularColor[0] > 0 || din.specularColor[1] > 0 || din.specularColor[2] > 0 )
			&& din.specularImage != globalImages->blackImage );
}

static void RB_GLES3_SubmitBatchSet( const drawSurf_t *surf, drawInteraction_t &din ) {
	if ( !RB_GLES3_FinishBatchSet( din ) ) {
		return;
	}
	for ( int first = 0; first < gles3NumSlots; first += GLES3_LIGHT_BATCH_SLOTS ) {
		RB_GLES3_DrawSlots( surf, din, first, Min( GLES3_LIGHT_BATCH_SLOTS, gles3NumSlots - first ) );
	}
	gles3BatchStats.singleDraws += gles3NumSlots;
}

/*
====================
RB_GLES3_DrawBatchedSurface

The entries [first, first + count) are the same surface of different lights,
drawn as the mode says (its triangles: gles3BatchModelGeo, gles3BatchWorldIndexes);
scissorUnion: the scissor of the world surfaces merged with them.
====================
*/
static void RB_GLES3_DrawBatchedSurface( int first, int count, gles3BatchDrawMode_t mode, const idScreenRect *scissorUnion ) {
	const drawSurf_t *surf = gles3BatchEntries[first].surf;
	const idMaterial *surfaceShader = surf->material;
	const float *surfaceRegs = surf->shaderRegisters;
	gles3NumSlots = 0;
	idScreenRect scissor;
	scissor.Clear();
	// one light's world triangles are its own: as the one light draw has them, without the slots' tests
	const bool holdsMore = mode == GLES3_BATCH_MODEL || ( mode == GLES3_BATCH_WORLD && count > 1 );
	for ( int i = first; i < first + count; i++ ) {
		RB_GLES3_AddSlots( gles3BatchEntries[i], holdsMore && !gles3BatchEntries[i].backFaces );
		scissor.Union( gles3BatchEntries[i].surf->scissorRect );
	}
	gles3BatchHoldsMore = holdsMore;
	if ( scissorUnion != NULL ) {
		scissor.Union( *scissorUnion );
	}
	gles3BatchDrawMode = mode;
	gles3BatchModelGeo = gles3BatchEntries[first].modelGeo;
	// the world's triangles bind the merged world's vertexes when drawn (RB_GLES3_DrawWorldIndexes)
	if ( gles3NumSlots == 0 || ( mode != GLES3_BATCH_WORLD
			&& !RB_GLES3_BindDrawVerts( mode == GLES3_BATCH_MODEL ? gles3BatchModelGeo : surf->geo, true ) ) ) {
		return;
	}
	gles3BatchStats.surfaces++;
	RB_GLES3_SetSurfaceSpace( surf );
	RB_GLES3_SetScissor( scissor );
	if ( surfaceShader->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glEnable( GL_POLYGON_OFFSET_FILL );
		glPolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * surfaceShader->GetPolygonOffset() );
	}
	RB_GLES3_EnterDepthHack( surf->space );

	drawInteraction_t inter;
	memset( &inter, 0, sizeof( inter ) );
	inter.surf = surf;
	inter.alphaTestThreshold = -1.0f;
	R_GlobalPointToLocal( surf->space->modelMatrix, backEnd.viewDef->renderView.vieworg, inter.localViewOrigin.ToVec3() );
	inter.localViewOrigin[3] = 1;
	R_ResetInteractionSpecular( &inter );

	// the surface's sets, as RB_CreateSingleDrawInteractions finds them, without the light's colour
	for ( int stageNum = 0; stageNum < surfaceShader->GetNumStages(); stageNum++ ) {
		const shaderStage_t *surfaceStage = surfaceShader->GetStage( stageNum );
		if ( !surfaceRegs[ surfaceStage->conditionRegister ] ) {
			continue;
		}
		switch ( surfaceStage->lighting ) {
			case SL_BUMP:
				RB_GLES3_SubmitBatchSet( surf, inter );
				inter.diffuseImage = NULL;
				inter.specularImage = NULL;
				inter.alphaTestThreshold = -1.0f;
				R_SetDrawInteraction( surfaceStage, surfaceRegs, &inter.bumpImage, inter.bumpMatrix, NULL );
				break;
			case SL_DIFFUSE:
				if ( inter.diffuseImage ) {
					RB_GLES3_SubmitBatchSet( surf, inter );
					inter.alphaTestThreshold = -1.0f;
				}
				R_SetDrawInteraction( surfaceStage, surfaceRegs, &inter.diffuseImage, inter.diffuseMatrix,
					inter.diffuseColor.ToFloatPtr() );
				RB_ApplyFlatDiffuseStage( surf, &inter.diffuseImage, inter.diffuseColor.ToFloatPtr(), inter.flatDiffuseParams );
				if ( surfaceStage->hasAlphaTest ) {
					inter.alphaTestThreshold = surfaceRegs[ surfaceStage->alphaTestRegister ] + ( 1.0f / 255.0f );
				}
				inter.vertexColor = surfaceStage->vertexColor;
				break;
			case SL_SPECULAR:
				if ( inter.specularImage ) {
					RB_GLES3_SubmitBatchSet( surf, inter );
				}
				R_SetDrawInteraction( surfaceStage, surfaceRegs, &inter.specularImage, inter.specularMatrix,
					inter.specularColor.ToFloatPtr() );
				R_SetInteractionSpecularStage( &inter, surfaceStage );
				inter.vertexColor = surfaceStage->vertexColor;
				break;
			default:
				break;
		}
	}
	RB_GLES3_SubmitBatchSet( surf, inter );

	if ( surfaceShader->TestMaterialFlag( MF_POLYGONOFFSET ) ) {
		glDisable( GL_POLYGON_OFFSET_FILL );
	}
	RB_GLES3_LeaveDepthHack( surf->space );
}

/*
===============================================================================

	The world's surfaces of several lights

	The triangles the lights lit of a world surface, each once, over the
	merged world's vertexes; the world surfaces of a material with the same
	lights (and the same light triangles' facing rule) are one draw.

===============================================================================
*/
struct gles3WorldBatchGroup_t {
	int				first;			// its entries
	int				count;
	unsigned int	lightsHash;		// its lights, receivers and facing rules
};

// grown, never freed: nothing here may run a destructor at exit()
static gles3WorldBatchGroup_t *	gles3WorldBatchGroups = NULL;
static int						gles3NumWorldBatchGroups = 0;
static int						gles3WorldBatchGroupCapacity = 0;
static glIndex_t *				gles3WorldBatchTris = NULL;		// three indexes a triangle, rebased
static int						gles3WorldBatchTriCapacity = 0;

static bool RB_GLES3_WorldBatchGroup( int first, int count ) {
	const gles3BatchEntry_t &head = gles3BatchEntries[first];
	if ( RB_GLES3_WorldBase( head.modelGeo ) < 0 || head.surf->material->TestMaterialFlag( MF_POLYGONOFFSET )
			|| head.space->weaponDepthHack || head.space->modelDepthHack != 0.0f ) {
		return false;
	}
	for ( int i = first; i < first + count; i++ ) {
		if ( gles3BatchEntries[i].geo->indexes == NULL ) {
			return false;
		}
	}
	return true;
}

static void RB_GLES3_AddWorldBatchGroup( int first, int count ) {
	if ( gles3NumWorldBatchGroups == gles3WorldBatchGroupCapacity ) {
		const int capacity = Max( 256, gles3WorldBatchGroupCapacity * 2 );
		gles3WorldBatchGroup_t *groups = static_cast<gles3WorldBatchGroup_t *>( Mem_Alloc( capacity * sizeof( gles3WorldBatchGroup_t ), MA_RENDER ) );
		if ( gles3WorldBatchGroups != NULL ) {
			memcpy( groups, gles3WorldBatchGroups, gles3NumWorldBatchGroups * sizeof( gles3WorldBatchGroup_t ) );
			Mem_Free( gles3WorldBatchGroups );
		}
		gles3WorldBatchGroups = groups;
		gles3WorldBatchGroupCapacity = capacity;
	}
	gles3WorldBatchGroup_t &group = gles3WorldBatchGroups[ gles3NumWorldBatchGroups++ ];
	group.first = first;
	group.count = count;
	unsigned int hash = 2166136261u;
	for ( int i = first; i < first + count; i++ ) {	// by light order within the group
		const gles3BatchEntry_t &entry = gles3BatchEntries[i];
		hash = ( hash ^ static_cast<unsigned int>( reinterpret_cast<uintptr_t>( entry.vLight ) ) ) * 16777619u;
		hash = ( hash ^ static_cast<unsigned int>( ( entry.localReceiver ? 1 : 0 ) | ( entry.backFaces ? 2 : 0 ) ) ) * 16777619u;
	}
	group.lightsHash = hash ^ static_cast<unsigned int>( count );
}

// the same lights, receivers and facing rules, in the same order
static bool RB_GLES3_SameBatchLights( const gles3WorldBatchGroup_t &a, const gles3WorldBatchGroup_t &b ) {
	if ( a.count != b.count || a.lightsHash != b.lightsHash ) {
		return false;
	}
	for ( int i = 0; i < a.count; i++ ) {
		const gles3BatchEntry_t &ea = gles3BatchEntries[ a.first + i ];
		const gles3BatchEntry_t &eb = gles3BatchEntries[ b.first + i ];
		if ( ea.vLight != eb.vLight || ea.localReceiver != eb.localReceiver || ea.backFaces != eb.backFaces ) {
			return false;
		}
	}
	return true;
}

static int RB_GLES3_CompareWorldBatchGroups( const void *pa, const void *pb ) {
	const gles3WorldBatchGroup_t *a = static_cast<const gles3WorldBatchGroup_t *>( pa );
	const gles3WorldBatchGroup_t *b = static_cast<const gles3WorldBatchGroup_t *>( pb );
	const drawSurf_t *sa = gles3BatchEntries[ a->first ].surf;
	const drawSurf_t *sb = gles3BatchEntries[ b->first ].surf;
	if ( sa->material != sb->material ) {
		return reinterpret_cast<uintptr_t>( sa->material ) < reinterpret_cast<uintptr_t>( sb->material ) ? -1 : 1;
	}
	if ( sa->shaderRegisters != sb->shaderRegisters && sa->shaderRegisters != NULL && sb->shaderRegisters != NULL ) {
		const int c = memcmp( sa->shaderRegisters, sb->shaderRegisters, sa->material->GetNumRegisters() * sizeof( float ) );
		if ( c != 0 ) {
			return c;
		}
	}
	if ( a->lightsHash != b->lightsHash ) {
		return a->lightsHash < b->lightsHash ? -1 : 1;
	}
	return a->first - b->first;
}

static int RB_GLES3_CompareTriangles( const void *pa, const void *pb ) {
	const glIndex_t *a = static_cast<const glIndex_t *>( pa );
	const glIndex_t *b = static_cast<const glIndex_t *>( pb );
	for ( int i = 0; i < 3; i++ ) {
		if ( a[i] != b[i] ) {
			return a[i] < b[i] ? -1 : 1;
		}
	}
	return 0;
}

// a group's lit triangles, each once (in a rotation that starts at its smallest index), rebased; their count
static int RB_GLES3_AppendWorldBatchTris( const gles3WorldBatchGroup_t &group, int used ) {
	const int base = RB_GLES3_WorldBase( gles3BatchEntries[ group.first ].modelGeo );
	int needed = used;
	for ( int i = group.first; i < group.first + group.count; i++ ) {
		needed += gles3BatchEntries[i].geo->numIndexes;
	}
	if ( needed > gles3WorldBatchTriCapacity ) {
		const int capacity = Max( needed, Max( 65536, gles3WorldBatchTriCapacity * 2 ) );
		glIndex_t *tris = static_cast<glIndex_t *>( Mem_Alloc( capacity * sizeof( glIndex_t ), MA_RENDER ) );
		if ( gles3WorldBatchTris != NULL ) {
			memcpy( tris, gles3WorldBatchTris, used * sizeof( glIndex_t ) );
			Mem_Free( gles3WorldBatchTris );
		}
		gles3WorldBatchTris = tris;
		gles3WorldBatchTriCapacity = capacity;
	}
	glIndex_t *out = gles3WorldBatchTris + used;
	int numIndexes = 0;
	for ( int i = group.first; i < group.first + group.count; i++ ) {
		const srfTriangles_t *tri = gles3BatchEntries[i].geo;
		for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
			const glIndex_t a = tri->indexes[j] + static_cast<glIndex_t>( base );
			const glIndex_t b = tri->indexes[j + 1] + static_cast<glIndex_t>( base );
			const glIndex_t c = tri->indexes[j + 2] + static_cast<glIndex_t>( base );
			glIndex_t *t = out + numIndexes;
			if ( a <= b && a <= c ) {
				t[0] = a; t[1] = b; t[2] = c;
			} else if ( b <= a && b <= c ) {
				t[0] = b; t[1] = c; t[2] = a;
			} else {
				t[0] = c; t[1] = a; t[2] = b;
			}
			numIndexes += 3;
		}
	}
	if ( group.count > 1 && numIndexes > 3 ) {
		qsort( out, numIndexes / 3, 3 * sizeof( glIndex_t ), RB_GLES3_CompareTriangles );
		int unique = 3;
		for ( int k = 3; k < numIndexes; k += 3 ) {
			if ( RB_GLES3_CompareTriangles( out + k, out + unique - 3 ) != 0 ) {
				memcpy( out + unique, out + k, 3 * sizeof( glIndex_t ) );
				unique += 3;
			}
		}
		numIndexes = unique;
	}
	return numIndexes;
}

// the world groups: one draw for those of a material with the same lights
static void RB_GLES3_DrawWorldBatchGroups( void ) {
	if ( gles3NumWorldBatchGroups == 0 ) {
		return;
	}
	qsort( gles3WorldBatchGroups, gles3NumWorldBatchGroups, sizeof( gles3WorldBatchGroup_t ), RB_GLES3_CompareWorldBatchGroups );
	for ( int first = 0; first < gles3NumWorldBatchGroups; ) {
		const gles3WorldBatchGroup_t &head = gles3WorldBatchGroups[first];
		const drawSurf_t *headSurf = gles3BatchEntries[ head.first ].surf;
		int run = 1;
		idScreenRect scissor;
		scissor.Clear();
		int numIndexes = RB_GLES3_AppendWorldBatchTris( head, 0 );
		while ( first + run < gles3NumWorldBatchGroups ) {
			const gles3WorldBatchGroup_t &next = gles3WorldBatchGroups[ first + run ];
			const drawSurf_t *nextSurf = gles3BatchEntries[ next.first ].surf;
			if ( nextSurf->material != headSurf->material || !RB_GLES3_SameBatchLights( head, next )
					|| ( nextSurf->shaderRegisters != headSurf->shaderRegisters && ( nextSurf->shaderRegisters == NULL
						|| headSurf->shaderRegisters == NULL || memcmp( nextSurf->shaderRegisters, headSurf->shaderRegisters,
							headSurf->material->GetNumRegisters() * sizeof( float ) ) != 0 ) ) ) {
				break;
			}
			numIndexes += RB_GLES3_AppendWorldBatchTris( next, numIndexes );
			for ( int i = next.first; i < next.first + next.count; i++ ) {
				scissor.Union( gles3BatchEntries[i].surf->scissorRect );
			}
			run++;
		}
		gles3BatchWorldIndexes = gles3WorldBatchTris;
		gles3BatchNumWorldIndexes = numIndexes;
		if ( numIndexes > 0 ) {
			RB_GLES3_DrawBatchedSurface( head.first, head.count, GLES3_BATCH_WORLD, &scissor );
			gles3BatchStats.worldMerged += run;
		}
		first += run;
	}
	gles3BatchWorldIndexes = NULL;
	gles3BatchNumWorldIndexes = 0;
}

/*
====================
RB_GLES3_DrawLightBatches

Before the lights one at a time: the batched lights' interactions on every
surface they share.
====================
*/
void RB_GLES3_DrawLightBatches( void ) {
	gles3NumBatchedLights = 0;
	gles3NumBatchEntries = 0;
	gles3BatchView = backEnd.viewDef;
	memset( &gles3BatchStats, 0, sizeof( gles3BatchStats ) );
	if ( !r_gles3LightBatching.GetBool() || r_skipInteractions.GetBool() ) {
		return;
	}
	int lightOrder = 0;
	for ( const viewLight_t *vLight = backEnd.viewDef->viewLights; vLight != NULL; vLight = vLight->next, lightOrder++ ) {
		if ( gles3NumBatchedLights >= GLES3_MAX_BATCH_LIGHTS || !RB_GLES3_LightBatchable( vLight ) ) {
			continue;
		}
		gles3BatchedLights[ gles3NumBatchedLights++ ] = vLight;
		for ( const drawSurf_t *surf = vLight->localInteractions; surf != NULL; surf = surf->nextOnLight ) {
			if ( RB_GLES3_SurfaceBatchable( surf ) ) {
				RB_GLES3_AddBatchEntry( surf, vLight, true, lightOrder );
			}
		}
		for ( const drawSurf_t *surf = vLight->globalInteractions; surf != NULL; surf = surf->nextOnLight ) {
			if ( RB_GLES3_SurfaceBatchable( surf ) ) {
				RB_GLES3_AddBatchEntry( surf, vLight, false, lightOrder );
			}
		}
	}
	if ( gles3NumBatchEntries == 0 ) {
		return;
	}
	qsort( gles3BatchEntries, gles3NumBatchEntries, sizeof( gles3BatchEntry_t ), RB_GLES3_CompareBatchEntries );

	// lit where the depth pass put the nearest surface, added to what is there; no stencil
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
	glStencilFunc( GL_ALWAYS, 128, 255 );
	backEnd.currentSpace = NULL;
	const bool worldMerge = RB_GLES3_BeginWorldMerge();
	gles3NumWorldBatchGroups = 0;
	for ( int first = 0; first < gles3NumBatchEntries; ) {
		int count = 1;
		while ( first + count < gles3NumBatchEntries && gles3BatchEntries[ first + count ].modelGeo == gles3BatchEntries[first].modelGeo
				&& gles3BatchEntries[ first + count ].space == gles3BatchEntries[first].space ) {
			count++;
		}
		// a world surface, of one light or more: with the others of its material and lights
		if ( worldMerge && RB_GLES3_WorldBatchGroup( first, count ) ) {
			RB_GLES3_AddWorldBatchGroup( first, count );
		} else if ( count == 1 ) {
			RB_GLES3_DrawBatchedSurface( first, 1, GLES3_BATCH_OWN, NULL );
		} else {
			RB_GLES3_DrawBatchedSurface( first, count, GLES3_BATCH_MODEL, NULL );
		}
		first += count;
	}
	RB_GLES3_DrawWorldBatchGroups();
	gles3BatchDrawMode = GLES3_BATCH_OWN;
	gles3BatchHoldsMore = false;
	GL_SelectTexture( 0 );
	gles3FrameStats.batchedLights += gles3NumBatchedLights;
	if ( r_gles3ShowLightBatches.GetBool() ) {
		common->Printf( "light batches: %d lights, %d surfaces (%d world ones merged), %d draws for %d light stages (one light at a time: %d draws)\n",
			gles3NumBatchedLights, gles3BatchStats.surfaces, gles3BatchStats.worldMerged, gles3BatchStats.draws, gles3BatchStats.slots,
			gles3BatchStats.singleDraws );
	}
}

void R_GLES3_LightBatch_Shutdown( void ) {
	gles3NumBatchEntries = 0;
	gles3NumBatchedLights = 0;
	gles3BatchView = NULL;
}

#endif /* OPR06_GLES3 */
