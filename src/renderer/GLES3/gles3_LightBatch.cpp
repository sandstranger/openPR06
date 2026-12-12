// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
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
	  A light's triangles are the model surface's that it lights, in their
	  order (R_CreateLightTris): one walk gives every triangle of the surface
	  the lights that light it, and the triangles of the same lights are one
	  draw with those lights' slots, no other. Every triangle is lit by
	  exactly the lights that light it one light at a time, and drawn once
	  (the BFG port drew a model's surface whole and tested each light's
	  volume and facing per pixel: the light past the volume a clamped light
	  image leaves on the light's own triangles went, and triangles the light
	  had left out got lit). A surface lit the same by all its lights draws
	  its own indexes. World surfaces are drawn as models are, from their
	  own vertexes: drawn over the merged world's vertexes and merged by
	  material, the multi light draws left floors and walls black on the
	  phone (2026-12-11), with and without the render thread, while every
	  other merged pass lit them right.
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

// Off by default. Measured on the Adreno 830 (ANGLE, 3168x1440, the roadhouse, MSAA 4x, 2026-12-12): no shadows, 1613
// draws a frame with it against 1490 without (lighting 1031 against 909: the lights drawn alone are grouped as
// instances, and its own estimate of 2258 counts none of that), the back end 10.3 ms against 7.6; shadow maps on, 45
// fps against 60, 3824 draws against 3700, 12.5 ms against 11.2. It halves the lighting's triangles and nothing else.
// gles3_Backend.cpp puts a saved 1 back to 0 once.
idCVar r_gles3LightBatching( "r_gles3LightBatching", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: lights without stencil shadows light a surface up to four light stages at a time, one draw per interaction instead of one per light" );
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
	if ( RB_GLES3_ShadowDebugMode() != 0 ) {
		return false;	// r_shadowMapDebugMode's views are the single light programs'
	}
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

// the light's stages of the entry as slots, localized to the surface's space
static void RB_GLES3_AddSlots( const gles3BatchEntry_t &entry ) {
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
		slot.data[5].Set( color[0], color[1], color[2], color[3] );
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
	GLES3_BATCH_OWN,		// the one light's own triangles
	GLES3_BATCH_MODEL,		// the model surface's own indexes: every light of the draw lights every triangle of it
	GLES3_BATCH_INDEXES		// the model surface's triangles that the draw's lights light, and no other light
};
static gles3BatchDrawMode_t		gles3BatchDrawMode = GLES3_BATCH_OWN;
static const srfTriangles_t *	gles3BatchModelGeo = NULL;
static const glIndex_t *		gles3BatchIndexes = NULL;
static int						gles3BatchNumIndexes = 0;

struct gles3BatchStats_t {
	int	partitioned;		// surfaces split by the lights of their triangles
	int	surfaces;			// the draws' surfaces
	int	draws;
	int	slots;
	int	singleDraws;		// what one light at a time would have drawn
};
static gles3BatchStats_t gles3BatchStats;

// one interaction set of the surface for slots [first, first + count)
static void RB_GLES3_DrawSlots( const drawSurf_t *surf, const drawInteraction_t &din, int first, int count ) {
	// the slots, and whether any of them reads a shadow map, are constants of the program (gles3InteractionMultiFS:
	// SLOTS, PROGRAM_A): every pixel of a draw had paid for four slots' shadow filters
	static const int slotsVariant[GLES3_LIGHT_BATCH_SLOTS + 1] = { 0, 0, GLES3_VAR_PROGRAM_B, GLES3_VAR_PROGRAM_C, GLES3_VAR_PROGRAM_D };
	int shapeVariant = slotsVariant[ idMath::ClampInt( 1, GLES3_LIGHT_BATCH_SLOTS, count ) ];
	for ( int i = 0; i < count; i++ ) {
		if ( gles3Slots[ first + i ].data[4].w > 0.5f ) {
			shapeVariant |= GLES3_VAR_PROGRAM_A;
			break;
		}
	}
	const int variant = ( din.alphaTestThreshold > 0.0f ? GLES3_VAR_ALPHA_TEST : 0 ) | R_GLES3_NormalMapVariant( din.bumpImage )
		| ( RB_GLES3_SetCelParms( surf ) ? GLES3_VAR_CEL : 0 ) | RB_GLES3_EnhancedVariant() | shapeVariant;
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
	R_GLES3_SetParm( RP_USER_0, static_cast<float>( count ), RB_GLES3_ShadowAtlasTexel( 0 ), RB_GLES3_ShadowAtlasTexel( 1 ), 0.0f );
	R_GLES3_SetParm( RP_USER_1, RB_GLES3_ShadowAtlasTexel( 2 ), 0.0f, 0.0f, 0.0f );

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
	if ( R_GLES3_ProgramSlotsLocation( program ) >= 0 ) {
		static float slotData[ GLES3_LIGHT_BATCH_SLOTS * GLES3_LIGHT_SLOT_VEC4S * 4 ];
		for ( int i = 0; i < count; i++ ) {
			memcpy( &slotData[ i * GLES3_LIGHT_SLOT_VEC4S * 4 ], gles3Slots[ first + i ].data, sizeof( gles3Slots[0].data ) );
		}
		R_GLES3_UploadSlots( program, slotData, count * GLES3_LIGHT_SLOT_VEC4S );
	}
	switch ( gles3BatchDrawMode ) {
		case GLES3_BATCH_MODEL:
			RB_GLES3_DrawElements( gles3BatchModelGeo );
			break;
		case GLES3_BATCH_INDEXES:
			RB_GLES3_DrawIndexList( gles3BatchIndexes, gles3BatchNumIndexes );
			break;
		default:
			RB_GLES3_DrawElements( surf->geo );
			break;
	}
	gles3BatchStats.draws++;
	gles3BatchStats.slots += count;
	gles3FrameStats.batchModelDraws++;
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

The entries (indexes into gles3BatchEntries) are the same surface of
different lights, drawn as the mode says (its triangles: gles3BatchModelGeo,
gles3BatchIndexes).
====================
*/
static void RB_GLES3_DrawBatchedSurface( const int *entries, int numEntries, gles3BatchDrawMode_t mode ) {
	const gles3BatchEntry_t &head = gles3BatchEntries[ entries[0] ];
	const drawSurf_t *surf = head.surf;
	const idMaterial *surfaceShader = surf->material;
	const float *surfaceRegs = surf->shaderRegisters;
	gles3NumSlots = 0;
	idScreenRect scissor;
	scissor.Clear();
	for ( int i = 0; i < numEntries; i++ ) {
		const gles3BatchEntry_t &entry = gles3BatchEntries[ entries[i] ];
		RB_GLES3_AddSlots( entry );
		scissor.Union( entry.surf->scissorRect );
	}
	gles3BatchDrawMode = mode;
	gles3BatchModelGeo = head.modelGeo;
	if ( gles3NumSlots == 0 ) {
		return;
	}
	if ( !RB_GLES3_BindDrawVerts( mode == GLES3_BATCH_OWN ? surf->geo : head.modelGeo, true ) ) {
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

	The lights of every triangle

	R_CreateLightTris copies the model surface's triangles a light lights in
	their order (or references them all): one walk along the surface finds
	each light's triangles in it. A triangle's byte holds a bit for every
	light of the group (at most eight) that lights it; the triangles of the
	same byte are one draw with those lights' slots.

===============================================================================
*/
static const int GLES3_PARTITION_LIGHTS = 8;

// grown, never freed: nothing here may run a destructor at exit()
static byte *		gles3TriLights = NULL;
static int			gles3TriLightsCapacity = 0;
static glIndex_t *	gles3PartIndexes = NULL;		// the surface's triangles by their lights
static int			gles3PartIndexCapacity = 0;

template<class T> static T *R_GLES3_GrowArray( T *array, int &capacity, int needed, int keep ) {
	if ( needed <= capacity ) {
		return array;
	}
	const int grown = Max( needed, Max( 1024, capacity * 2 ) );
	T *bigger = static_cast<T *>( Mem_Alloc( grown * sizeof( T ), MA_RENDER ) );
	if ( array != NULL ) {
		if ( keep > 0 ) {
			memcpy( bigger, array, keep * sizeof( T ) );
		}
		Mem_Free( array );
	}
	capacity = grown;
	return bigger;
}

/*
====================
RB_GLES3_MarkTriangleLights

The bits of the entries [first, first + count) in every triangle of model
they light. The entries whose triangles are not found in the model's (a
packed surface's) are left out; their bits are returned.
====================
*/
static int RB_GLES3_MarkTriangleLights( const srfTriangles_t *model, int first, int count ) {
	const int numTris = model->numIndexes / 3;
	gles3TriLights = R_GLES3_GrowArray( gles3TriLights, gles3TriLightsCapacity, numTris, 0 );
	memset( gles3TriLights, 0, numTris );
	const glIndex_t *m = model->indexes;
	int unmatched = 0;
	for ( int e = 0; e < count; e++ ) {
		const srfTriangles_t *geo = gles3BatchEntries[ first + e ].geo;
		const byte bit = static_cast<byte>( 1 << e );
		if ( m != NULL && geo->indexes == m && geo->numIndexes == model->numIndexes ) {
			for ( int k = 0; k < numTris; k++ ) {
				gles3TriLights[k] |= bit;
			}
			continue;
		}
		const glIndex_t *l = geo->indexes;
		const int numLit = geo->numIndexes / 3;
		bool matched = m != NULL && l != NULL && numLit <= numTris;
		for ( int j = 0, k = 0; matched && j < numLit; j++, k++ ) {
			const glIndex_t a = l[ j * 3 ], b = l[ j * 3 + 1 ], c = l[ j * 3 + 2 ];
			while ( k < numTris && ( m[ k * 3 ] != a || m[ k * 3 + 1 ] != b || m[ k * 3 + 2 ] != c ) ) {
				k++;
			}
			if ( k == numTris ) {
				matched = false;
				break;
			}
			gles3TriLights[k] |= bit;
		}
		if ( !matched ) {
			for ( int k = 0; k < numTris; k++ ) {
				gles3TriLights[k] &= static_cast<byte>( ~bit );
			}
			unmatched |= bit;
		}
	}
	return unmatched;
}

// the model's lit triangles by their lights into gles3PartIndexes, every index plus base: counts[lights] triangles from
// starts[lights]
static void RB_GLES3_PartitionTriangles( const srfTriangles_t *model, int base, int counts[256], int starts[256] ) {
	const int numTris = model->numIndexes / 3;
	memset( counts, 0, 256 * sizeof( int ) );
	for ( int k = 0; k < numTris; k++ ) {
		counts[ gles3TriLights[k] ]++;
	}
	int numIndexes = 0;
	starts[0] = 0;
	for ( int lights = 1; lights < 256; lights++ ) {
		starts[lights] = numIndexes;
		numIndexes += counts[lights] * 3;
	}
	gles3PartIndexes = R_GLES3_GrowArray( gles3PartIndexes, gles3PartIndexCapacity, numIndexes, 0 );
	int fill[256];
	memcpy( fill, starts, sizeof( fill ) );
	const glIndex_t *m = model->indexes;
	const glIndex_t offset = static_cast<glIndex_t>( base );
	for ( int k = 0; k < numTris; k++ ) {
		const int lights = gles3TriLights[k];
		if ( lights == 0 ) {
			continue;
		}
		glIndex_t *out = gles3PartIndexes + fill[lights];
		out[0] = m[ k * 3 ] + offset;
		out[1] = m[ k * 3 + 1 ] + offset;
		out[2] = m[ k * 3 + 2 ] + offset;
		fill[lights] += 3;
	}
}

// the entries of the light bits
static int RB_GLES3_EntriesOfLights( int first, int lights, int *entries ) {
	int n = 0;
	for ( int e = 0; e < GLES3_PARTITION_LIGHTS; e++ ) {
		if ( lights & ( 1 << e ) ) {
			entries[ n++ ] = first + e;
		}
	}
	return n;
}

/*
====================
RB_GLES3_DrawModelGroup

The entries [first, first + count) (at most eight) are a model surface of
several lights: the triangles of the same lights one draw.
====================
*/
static void RB_GLES3_DrawModelGroup( int first, int count ) {
	int entries[ GLES3_PARTITION_LIGHTS ];
	if ( count == 1 ) {
		entries[0] = first;
		RB_GLES3_DrawBatchedSurface( entries, 1, GLES3_BATCH_OWN );
		return;
	}
	const srfTriangles_t *model = gles3BatchEntries[first].modelGeo;
	const int unmatched = RB_GLES3_MarkTriangleLights( model, first, count );
	for ( int e = 0; e < count; e++ ) {
		if ( unmatched & ( 1 << e ) ) {
			entries[0] = first + e;
			RB_GLES3_DrawBatchedSurface( entries, 1, GLES3_BATCH_OWN );
		}
	}
	const int matched = ( ( 1 << count ) - 1 ) & ~unmatched;
	if ( matched == 0 ) {
		return;
	}
	int counts[256];
	int starts[256];
	RB_GLES3_PartitionTriangles( model, 0, counts, starts );
	if ( counts[matched] == model->numIndexes / 3 ) {
		// every triangle lit by every light: the surface's own indexes
		RB_GLES3_DrawBatchedSurface( entries, RB_GLES3_EntriesOfLights( first, matched, entries ), GLES3_BATCH_MODEL );
		return;
	}
	gles3BatchStats.partitioned++;
	for ( int lights = 1; lights < 256; lights++ ) {
		if ( counts[lights] == 0 ) {
			continue;
		}
		const int n = RB_GLES3_EntriesOfLights( first, lights, entries );
		if ( n == 1 && counts[lights] * 3 == gles3BatchEntries[ entries[0] ].geo->numIndexes ) {
			// one light's triangles, all of them: its own indexes
			RB_GLES3_DrawBatchedSurface( entries, 1, GLES3_BATCH_OWN );
			continue;
		}
		gles3BatchIndexes = gles3PartIndexes + starts[lights];
		gles3BatchNumIndexes = counts[lights] * 3;
		RB_GLES3_DrawBatchedSurface( entries, n, GLES3_BATCH_INDEXES );
	}
	gles3BatchIndexes = NULL;
	gles3BatchNumIndexes = 0;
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
	for ( int first = 0; first < gles3NumBatchEntries; ) {
		int count = 1;
		while ( first + count < gles3NumBatchEntries && gles3BatchEntries[ first + count ].modelGeo == gles3BatchEntries[first].modelGeo
				&& gles3BatchEntries[ first + count ].space == gles3BatchEntries[first].space ) {
			count++;
		}
		for ( int chunk = 0; chunk < count; chunk += GLES3_PARTITION_LIGHTS ) {
			RB_GLES3_DrawModelGroup( first + chunk, Min( GLES3_PARTITION_LIGHTS, count - chunk ) );
		}
		first += count;
	}
	gles3BatchDrawMode = GLES3_BATCH_OWN;
	GL_SelectTexture( 0 );
	gles3FrameStats.batchedLights += gles3NumBatchedLights;
	if ( r_gles3ShowLightBatches.GetBool() ) {
		common->Printf( "light batches: %d lights, %d draws' surfaces (%d split by their triangles' lights), "
			"%d draws for %d light stages (one light at a time: %d draws)\n",
			gles3NumBatchedLights, gles3BatchStats.surfaces, gles3BatchStats.partitioned,
			gles3BatchStats.draws, gles3BatchStats.slots, gles3BatchStats.singleDraws );
	}
}

void R_GLES3_LightBatch_Shutdown( void ) {
	gles3NumBatchEntries = 0;
	gles3NumBatchedLights = 0;
	gles3BatchView = NULL;
}

#endif /* OPR06_GLES3 */
