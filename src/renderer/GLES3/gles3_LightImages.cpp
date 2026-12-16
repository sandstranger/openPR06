// Copyright (C) 2026 DarkMatter Productions
// PREY's own OpenGL ES 3.2 tile renderer: com.mobilerpgpack.phone (android/GLES3_RENDERER.md).
//
/*
===============================================================================

	The light images in arrays

	A room's lights share their falloff image and little else: each kind of
	light projects an image of its own (a round one, a square one, a grate),
	and a draw of many lights' interactions (gles3_Passes.cpp's light
	instances) can bind only one of them. A surface material lit by five
	kinds of light was five draws; a view has two to a dozen images.

	The images of one size, mip count and sampling are the layers of one
	GL_TEXTURE_2D_ARRAY, its parameters theirs. An instance names its light's
	layer. The game's light images come in two kinds of storage, compressed
	and RGBA8: the array is RGBA8, a compressed image's every level drawn into
	its layer once texel for texel (texelFetch: what its own texture would
	give), an RGBA8 one copied (glCopyImageSubData, core in ES 3.2). A 5-6-5
	image gets a 5-6-5 array (8 bits would round it), formats with more to lose
	(float, sRGB, 10 bit) arrays of their own format.

	An image is known by its storage generation (idImage::GetStorageGeneration:
	a reloaded image is another one), and the sampling by the cvars it comes
	from. Images written while the game runs (captures, render targets) and
	cube maps are bound as before.

===============================================================================
*/

#if defined( OPR06_GLES3 )

#include "../../idlib/precompiled.h"
#pragma hdrstop

#include "gles3_local.h"
#include "../GLStateCache.h"

static idCVar r_gles3LightImageArrays( "r_gles3LightImageArrays", "1", CVAR_RENDERER | CVAR_BOOL,
	"OpenGL ES 3.2 renderer: the lights' projection and falloff images as layers of texture arrays, so that one draw takes "
	"lights of different images (the light instances)" );
extern idCVar image_anisotropy;
extern idCVar image_filter;

// what the images of one array share
struct gles3LightArrayKey_t {
	GLint	width;
	GLint	height;
	GLint	levels;
	GLint	format;			// the sized internal format
	GLint	minFilter;
	GLint	magFilter;
	GLint	wrapS;
	GLint	wrapT;
	GLint	swizzle[4];
	float	border[4];
	float	anisotropy;
};

struct gles3LightArray_t {
	gles3LightArrayKey_t	key;
	GLuint					texture;
	int						layers;
	int						capacity;
};

struct gles3LightImage_t {
	const idImage *	image;
	int				name;		// its hash: another image may come to an old one's address
	uint64_t		generation;
	int				array;		// -1: it cannot be a layer
	int				layer;
};

static const int			GLES3_MAX_LIGHT_ARRAYS = 32;
static const int			GLES3_MAX_LIGHT_IMAGES = 512;
static const int			GLES3_LIGHT_ARRAY_MAX_LAYERS = 256;		// GL_MAX_ARRAY_TEXTURE_LAYERS's floor in ES 3
static gles3LightArray_t	gles3LightArrays[GLES3_MAX_LIGHT_ARRAYS];
static int					gles3NumLightArrays = 0;
static gles3LightImage_t	gles3LightImages[GLES3_MAX_LIGHT_IMAGES];
static int					gles3NumLightImages = 0;
static int					gles3LightImageGeneration = -1;
static int					gles3LightImageAnisotropy = 0;
static char					gles3LightImageFilter[64];

static void R_GLES3_ForgetLightImages( void ) {
	gles3NumLightArrays = 0;
	gles3NumLightImages = 0;
	gles3LightImageGeneration = -1;
}

void R_GLES3_LightImages_PurgeGL( void ) {
	if ( gles3LightImageGeneration == tr.glContextGeneration && glConfig.isInitialized ) {
		for ( int i = 0; i < gles3NumLightArrays; i++ ) {
			// (a unit of the tracker may name it: that binding is forgotten with the name)
			GL_SelectTexture( 0 );
			R_BindTextureForDirectAccess( GL_TEXTURE_2D_ARRAY, 0 );
			R_GLStateCache().NotifyTextureDeleted( gles3LightArrays[i].texture );
			glDeleteTextures( 1, &gles3LightArrays[i].texture );
		}
		if ( gles3NumLightArrays > 0 ) {
			for ( int unit = 0; unit < MAX_MULTITEXTURE_UNITS; unit++ ) {
				backEnd.glState.tmu[unit].current2DArrayMap = -1;
			}
		}
	}
	R_GLES3_ForgetLightImages();
}

void R_GLES3_LightImages_Shutdown( void ) {
	R_GLES3_ForgetLightImages();	// the context went with its textures
}

static bool RB_GLES3_LightImageLayerable( const idImage *image ) {
	return image->IsLoaded() && !image->IsScratchImage() && image->GetOpts().textureType == TT_2D && !image->GetOpts().isPersistant
		&& image->GetOpts().numMSAASamples == 0 && image != globalImages->currentRenderImage && image != globalImages->currentDepthImage;
}

// a format whose texels RGBA8 holds as they are sampled: 8 bits a channel, linear (the unsized ones are the 5-6-5 images',
// which keep theirs, and 8 bit ones': what has more bits names its size)
static bool R_GLES3_LightFormatFitsRGBA8( GLint format ) {
	switch ( format ) {
		case GL_RGB:
		case GL_RGBA:
		case GL_RGBA8:
		case GL_RGB8:
		case GL_RG8:
		case GL_R8:
		case 0x83F0:	// GL_COMPRESSED_RGB_S3TC_DXT1_EXT .. GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
		case 0x83F1:
		case 0x83F2:
		case 0x83F3:
		case 0x8E8C:	// GL_COMPRESSED_RGBA_BPTC_UNORM_EXT
			return true;
		default:
			return format >= 0x93B0 && format <= 0x93BD;	// GL_COMPRESSED_RGBA_ASTC_4x4_KHR .. _12x12_KHR
	}
}

// the bound 2D texture's levels drawn into the array's layer, texel for texel (swizzled as it is sampled)
static bool RB_GLES3_DrawLightLayer( const gles3LightArray_t &array, int layer ) {
	gles3Program_t *program = R_GLES3_Program( GLES3_PROG_BLIT, GLES3_VAR_PROGRAM_B );
	if ( program == NULL ) {
		return false;
	}
	static GLuint framebuffer = 0;
	static int framebufferGeneration = -1;
	if ( framebuffer == 0 || framebufferGeneration != tr.glContextGeneration ) {
		glGenFramebuffers( 1, &framebuffer );
		framebufferGeneration = tr.glContextGeneration;
	}
	GLint previous = 0;
	glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &previous );
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, framebuffer );
	glDisable( GL_SCISSOR_TEST );
	glDisable( GL_STENCIL_TEST );
	backEnd.glState.forceGlState = true;
	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK );
	glDisable( GL_DEPTH_TEST );
	GL_Cull( CT_TWO_SIDED );
	bool drawn = true;
	for ( int level = 0; level < array.key.levels && drawn; level++ ) {
		glFramebufferTextureLayer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, array.texture, level, layer );
		if ( level == 0 ) {
			drawn = glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
		}
		if ( drawn ) {
			glViewport( 0, 0, Max( 1, array.key.width >> level ), Max( 1, array.key.height >> level ) );
			R_GLES3_SetParm( RP_USER_0, static_cast<float>( level ), 0.0f, 0.0f, 0.0f );
			R_GLES3_UseProgram( program );
			RB_GLES3_DrawFullscreenTriangle();
		}
	}
	glFramebufferTextureLayer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0 );
	R_GLStateCache().BindFramebuffer( GL_FRAMEBUFFER, static_cast<GLuint>( previous ) );
	// (the view sets its viewport, scissor and depth test as it begins: RB_GLES3_BeginDrawingView)
	glEnable( GL_SCISSOR_TEST );
	glEnable( GL_DEPTH_TEST );
	backEnd.glState.forceGlState = true;
	backEnd.glState.faceCulling = -1;
	backEnd.currentScissor.Clear();
	return drawn;
}

static const gles3LightImage_t *RB_GLES3_FindLightImage( const idImage *image ) {
	for ( int i = 0; i < gles3NumLightImages; i++ ) {
		if ( gles3LightImages[i].image == image ) {
			return gles3LightImages[i].generation == image->GetStorageGeneration() && gles3LightImages[i].name == idStr::Hash( image->GetName() )
				? &gles3LightImages[i] : NULL;
		}
	}
	return NULL;
}

// the array's storage for capacity layers, the layers it has copied over
static bool RB_GLES3_GrowLightArray( gles3LightArray_t &array, int capacity ) {
	const gles3LightArrayKey_t &key = array.key;
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	R_BindTextureForDirectAccess( GL_TEXTURE_2D_ARRAY, texture );
	glTexStorage3D( GL_TEXTURE_2D_ARRAY, key.levels, static_cast<GLenum>( key.format ), key.width, key.height, capacity );
	GLint immutable = 0;
	glGetTexParameteriv( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_IMMUTABLE_FORMAT, &immutable );
	if ( !immutable ) {
		R_BindTextureForDirectAccess( GL_TEXTURE_2D_ARRAY, 0 );
		glDeleteTextures( 1, &texture );
		( void )glGetError();	// (once an array that could not be made)
		return false;
	}
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, key.minFilter );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, key.magFilter );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, key.wrapS );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, key.wrapT );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_R, key.swizzle[0] );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_G, key.swizzle[1] );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_B, key.swizzle[2] );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SWIZZLE_A, key.swizzle[3] );
	glTexParameterfv( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_BORDER_COLOR, key.border );
	if ( glConfig.anisotropicAvailable ) {
		glTexParameterf( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY_EXT, key.anisotropy );
	}
	if ( array.texture != 0 ) {
		for ( int level = 0; level < key.levels; level++ ) {
			glCopyImageSubData( array.texture, GL_TEXTURE_2D_ARRAY, level, 0, 0, 0, texture, GL_TEXTURE_2D_ARRAY, level, 0, 0, 0,
				Max( 1, key.width >> level ), Max( 1, key.height >> level ), array.layers );
		}
		R_GLStateCache().NotifyTextureDeleted( array.texture );
		glDeleteTextures( 1, &array.texture );
		for ( int unit = 0; unit < MAX_MULTITEXTURE_UNITS; unit++ ) {
			backEnd.glState.tmu[unit].current2DArrayMap = -1;
		}
	}
	array.texture = texture;
	array.capacity = capacity;
	return true;
}

/*
====================
RB_GLES3_PoolLightImage

Before a view's first pass: the image a layer of its array. Its size, format
and sampling are asked of GL once, when it is first seen.
====================
*/
static void RB_GLES3_PoolLightImage( idImage *image ) {
	if ( image == NULL || !RB_GLES3_LightImageLayerable( image ) || RB_GLES3_FindLightImage( image ) != NULL ) {
		return;
	}
	gles3LightImage_t *entry = NULL;
	for ( int i = 0; i < gles3NumLightImages && entry == NULL; i++ ) {
		if ( gles3LightImages[i].image == image ) {
			entry = &gles3LightImages[i];		// reloaded: its old layer stays unused
		}
	}
	if ( entry == NULL ) {
		if ( gles3NumLightImages == GLES3_MAX_LIGHT_IMAGES ) {
			return;
		}
		entry = &gles3LightImages[ gles3NumLightImages++ ];
	}
	entry->image = image;
	entry->name = idStr::Hash( image->GetName() );
	entry->generation = image->GetStorageGeneration();
	entry->array = -1;
	entry->layer = 0;

	gles3LightArrayKey_t key;
	memset( &key, 0, sizeof( key ) );
	GL_SelectTexture( 0 );
	image->Bind();
	glGetTexLevelParameteriv( GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &key.width );
	glGetTexLevelParameteriv( GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &key.height );
	glGetTexLevelParameteriv( GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &key.format );
	key.levels = Max( 1, image->GetOpts().numLevels );
	glGetTexParameteriv( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &key.minFilter );
	glGetTexParameteriv( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &key.magFilter );
	glGetTexParameteriv( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &key.wrapS );
	glGetTexParameteriv( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &key.wrapT );
	glGetTexParameteriv( GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, &key.swizzle[0] );
	glGetTexParameteriv( GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, &key.swizzle[1] );
	glGetTexParameteriv( GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, &key.swizzle[2] );
	glGetTexParameteriv( GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, &key.swizzle[3] );
	glGetTexParameterfv( GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, key.border );
	key.anisotropy = 1.0f;
	if ( glConfig.anisotropicAvailable ) {
		glGetTexParameterfv( GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &key.anisotropy );
	}
	if ( key.width <= 0 || key.height <= 0 || key.format == 0 ) {
		return;
	}
	const GLint swizzled[4] = { GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA };
	const bool is565 = key.format == GL_RGB565 || ( key.format == GL_RGB && image->GetOpts().format == FMT_RGB565 );
	const bool draw = is565 || ( R_GLES3_LightFormatFitsRGBA8( key.format )
		&& ( key.format != GL_RGBA8 || memcmp( key.swizzle, swizzled, sizeof( swizzled ) ) != 0 ) );
	if ( draw ) {
		key.format = is565 ? GL_RGB565 : GL_RGBA8;
		memcpy( key.swizzle, swizzled, sizeof( swizzled ) );
	}

	int index = 0;
	while ( index < gles3NumLightArrays && memcmp( &gles3LightArrays[index].key, &key, sizeof( key ) ) != 0 ) {
		index++;
	}
	if ( index == gles3NumLightArrays ) {
		if ( gles3NumLightArrays == GLES3_MAX_LIGHT_ARRAYS ) {
			return;
		}
		gles3LightArray_t &array = gles3LightArrays[index];
		array.key = key;
		array.texture = 0;
		array.layers = 0;
		array.capacity = 0;
		if ( !RB_GLES3_GrowLightArray( array, 8 ) ) {
			return;
		}
		gles3NumLightArrays++;
	}
	gles3LightArray_t &array = gles3LightArrays[index];
	if ( array.layers == array.capacity && ( array.capacity * 2 > GLES3_LIGHT_ARRAY_MAX_LAYERS || !RB_GLES3_GrowLightArray( array, array.capacity * 2 ) ) ) {
		return;
	}
	if ( draw ) {
		GL_SelectTexture( 0 );
		image->Bind();
		if ( !RB_GLES3_DrawLightLayer( array, array.layers ) ) {
			return;
		}
	}
	for ( int level = 0; level < key.levels && !draw; level++ ) {
		glCopyImageSubData( image->GetDeviceHandle(), GL_TEXTURE_2D, level, 0, 0, 0, array.texture, GL_TEXTURE_2D_ARRAY, level, 0, 0, array.layers,
			Max( 1, key.width >> level ), Max( 1, key.height >> level ), 1 );
	}
	entry->array = index;
	entry->layer = array.layers++;
}

// before the view's first pass (RB_GLES3_PoolView): its lights' images
void RB_GLES3_PoolLightImages( const viewDef_t *view ) {
	if ( !r_gles3LightImageArrays.GetBool() || glCopyImageSubData == NULL || glTexStorage3D == NULL ) {
		return;
	}
	if ( gles3LightImageGeneration != tr.glContextGeneration ) {
		R_GLES3_ForgetLightImages();
		gles3LightImageGeneration = tr.glContextGeneration;
		gles3LightImageAnisotropy = image_anisotropy.GetInteger();
		idStr::Copynz( gles3LightImageFilter, image_filter.GetString(), sizeof( gles3LightImageFilter ) );
	} else if ( gles3LightImageAnisotropy != image_anisotropy.GetInteger() || idStr::Cmp( gles3LightImageFilter, image_filter.GetString() ) != 0 ) {
		// the images are sampled otherwise now
		R_GLES3_LightImages_PurgeGL();
		gles3LightImageGeneration = tr.glContextGeneration;
		gles3LightImageAnisotropy = image_anisotropy.GetInteger();
		idStr::Copynz( gles3LightImageFilter, image_filter.GetString(), sizeof( gles3LightImageFilter ) );
	}
	for ( const viewLight_t *vLight = view->viewLights; vLight != NULL; vLight = vLight->next ) {
		const idMaterial *lightShader = vLight->lightShader;
		if ( lightShader == NULL || lightShader->IsFogLight() || lightShader->IsBlendLight()
				|| ( vLight->localInteractions == NULL && vLight->globalInteractions == NULL ) ) {
			continue;
		}
		RB_GLES3_PoolLightImage( const_cast<idImage *>( vLight->falloffImage ) );
		for ( int i = 0; i < lightShader->GetNumStages(); i++ ) {
			RB_GLES3_PoolLightImage( lightShader->GetStage( i )->texture.image );
		}
	}
}

// the image's array and its layer there; false: it is bound by itself
bool RB_GLES3_LightImageLayer( const idImage *image, GLuint &array, int &layer ) {
	array = 0;
	layer = 0;
	if ( image == NULL || !r_gles3LightImageArrays.GetBool() || gles3LightImageGeneration != tr.glContextGeneration ) {
		return false;
	}
	const gles3LightImage_t *entry = RB_GLES3_FindLightImage( image );
	if ( entry == NULL || entry->array < 0 ) {
		return false;
	}
	array = gles3LightArrays[ entry->array ].texture;
	layer = entry->layer;
	return true;
}

#endif /* OPR06_GLES3 */
