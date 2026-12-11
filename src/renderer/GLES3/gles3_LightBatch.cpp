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
	- The batched lights' interaction surfaces are grouped by geometry and
	  space: the same surface of several lights.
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
	const srfTriangles_t *	geo;
	const viewEntity_t *	space;
	const drawSurf_t *		surf;
	const viewLight_t *		vLight;
	bool					localReceiver;
	int						lightOrder;
};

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
	entry.space = surf->space;
	entry.surf = surf;
	entry.vLight = vLight;
	entry.localReceiver = localReceiver;
	entry.lightOrder = lightOrder;
}

static int RB_GLES3_CompareBatchEntries( const void *a, const void *b ) {
	const gles3BatchEntry_t *ea = static_cast<const gles3BatchEntry_t *>( a );
	const gles3BatchEntry_t *eb = static_cast<const gles3BatchEntry_t *>( b );
	if ( ea->geo != eb->geo ) {
		return reinterpret_cast<uintptr_t>( ea->geo ) < reinterpret_cast<uintptr_t>( eb->geo ) ? -1 : 1;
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

struct gles3BatchStats_t {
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
	const GLint slotsLocation = R_GLES3_ProgramSlotsLocation( program );
	if ( slotsLocation >= 0 ) {
		static float slotData[ GLES3_LIGHT_BATCH_SLOTS * GLES3_LIGHT_SLOT_VEC4S * 4 ];
		for ( int i = 0; i < count; i++ ) {
			memcpy( &slotData[ i * GLES3_LIGHT_SLOT_VEC4S * 4 ], gles3Slots[ first + i ].data, sizeof( gles3Slots[0].data ) );
		}
		glUniform4fv( slotsLocation, count * GLES3_LIGHT_SLOT_VEC4S, slotData );
	}
	RB_GLES3_DrawElements( surf->geo );
	gles3BatchStats.draws++;
	gles3BatchStats.slots += count;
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

The entries [first, first + count) are the same surface of different lights.
====================
*/
static void RB_GLES3_DrawBatchedSurface( int first, int count ) {
	const drawSurf_t *surf = gles3BatchEntries[first].surf;
	const idMaterial *surfaceShader = surf->material;
	const float *surfaceRegs = surf->shaderRegisters;
	gles3NumSlots = 0;
	idScreenRect scissor;
	scissor.Clear();
	for ( int i = first; i < first + count; i++ ) {
		RB_GLES3_AddSlots( gles3BatchEntries[i] );
		scissor.Union( gles3BatchEntries[i].surf->scissorRect );
	}
	if ( gles3NumSlots == 0 || !RB_GLES3_BindDrawVerts( surf->geo, true ) ) {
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
		while ( first + count < gles3NumBatchEntries && gles3BatchEntries[ first + count ].geo == gles3BatchEntries[first].geo
				&& gles3BatchEntries[ first + count ].space == gles3BatchEntries[first].space ) {
			count++;
		}
		RB_GLES3_DrawBatchedSurface( first, count );
		first += count;
	}
	GL_SelectTexture( 0 );
	if ( r_gles3ShowLightBatches.GetBool() ) {
		common->Printf( "light batches: %d lights, %d surfaces, %d draws for %d light stages (one light at a time: %d draws)\n",
			gles3NumBatchedLights, gles3BatchStats.surfaces, gles3BatchStats.draws, gles3BatchStats.slots,
			gles3BatchStats.singleDraws );
	}
}

void R_GLES3_LightBatch_Shutdown( void ) {
	gles3NumBatchEntries = 0;
	gles3NumBatchedLights = 0;
	gles3BatchView = NULL;
}

#endif /* OPR06_GLES3 */
