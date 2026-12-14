/*
===========================================================================
Copyright (C) 2026 FnQL contributors

This file is part of FnQL.

FnQL is free software; you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation; either version 2 of the License, or (at your option) any later
version.
===========================================================================
*/

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"
#include "../renderercommon/tr_public.h"
#include "ql_font_text.h"
#include "tr_svg.h"
#include "tr_vector.h"
#include "tr_vector_font.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if defined( RENDERER_RTX )
#include "../rendererrtx/tr_local.h"
#elif defined( RENDERER_VULKAN )
#include "../renderervk/tr_local.h"
#else
#include "../renderer/tr_local.h"
#endif

#if ( defined( RENDERER_VULKAN ) || defined( RENDERER_RTX ) ) && defined( USE_VULKAN )
extern void vk_upload_image_data( image_t *image, int x, int y, int width,
	int height, int miplevels, byte *pixels, int size, qboolean update );
#endif

extern qboolean R_GetVectorShaderInfo( const shader_t *sh, image_t **outImage, uint64_t *outKey );
extern shader_t *R_CreateVectorAtlasShader( const char *name, const shader_t *templateShader, image_t *atlasImage, qboolean is3D );
extern void R_IssuePendingRenderCommands( void );
extern void RE_SetColor( const float *rgba );
extern void RE_StretchPic( float x, float y, float w, float h,
	float s1, float t1, float s2, float t2, qhandle_t hShader );

#define VECTOR_MAX_ASSETS 1024
#define VECTOR_ATLAS_SIZE 2048
#define VECTOR_ATLAS_MAX_SLOTS 1024
#define VECTOR_MAX_SHADER_VARIANTS 128
#define VECTOR_DEFAULT_FALLBACK_SIZE 64
#define VECTOR_DEFAULT_MAX_SIZE 1024
#define VECTOR_HARD_MAX_SIZE 2040

#define VECTOR_TEXT_ATLAS_WIDTH 2048
#define VECTOR_TEXT_ATLAS_HEIGHT 1024
#define VECTOR_TEXT_CACHE_BUCKETS 1024
#define VECTOR_TEXT_MAX_GLYPHS 2048

typedef struct {
	char strippedName[MAX_QPATH];
	int nextAsset;
	svgDocument_t *doc;
	int defaultWidth;
	int defaultHeight;
	int pngWidth;
	int pngHeight;
	uint64_t sourceHash;
	qboolean failed;
} vectorAsset_t;

/* Map restarts retain the renderer DLL. Keep only a preparation hint per
 * asset slot, never a pointer into the old hunk or a renderer handle.
 * A changed enumeration order simply triggers normal validation again. */
static struct {
	char name[MAX_QPATH];
	uint64_t hash;
	int width, height;
} preparedPNG[VECTOR_MAX_ASSETS];

typedef struct {
	int assetId;
	int width;
	int height;
	int atlasX;
	int atlasY;
	unsigned int lastUsed;
} vectorAtlasSlot_t;

typedef struct {
	uint64_t key;
	shader_t *shader;
} vectorShaderVariant_t;

typedef struct {
	uint32_t codepoint;
	int16_t slotIndex;
	int32_t scaleTenths;
	int16_t width;
	int16_t height;
	int16_t bearingX;
	int16_t bearingY;
	float advanceX;
	float u0, v0, u1, v1;
} vectorGlyphSlot_t;

typedef struct {
	vectorAsset_t assets[VECTOR_MAX_ASSETS];
	int assetBuckets[VECTOR_MAX_ASSETS]; /* Index + 1, zero ends the chain. */
	int numAssets;
	qboolean preparePNGs;
	qboolean pngLocked;
	qboolean pngProfile;
	int pngWrites;
	int pngReused;
	int pngRasters;
	int pngMisses;

	image_t *atlasImage;
	int atlasGeneration;
	int atlasNextX;
	int atlasNextY;
	int atlasRowH;
	unsigned int useCounter;

	vectorAtlasSlot_t slots[VECTOR_ATLAS_MAX_SLOTS];
	int numSlots;

	vectorShaderVariant_t variants[VECTOR_MAX_SHADER_VARIANTS];
	int numVariants;

	/* Vector text atlas state (*vector_font_atlas) */
	qboolean textFontsTried;
	qboolean textFontsReady;
	image_t *textAtlasImage;
	qhandle_t textAtlasShader;
	int textAtlasGeneration;
	int textAtlasNextX;
	int textAtlasNextY;
	int textAtlasRowH;
	vectorGlyphSlot_t textGlyphs[VECTOR_TEXT_MAX_GLYPHS];
	int numTextGlyphs;
} vectorState_t;

cvar_t *r_vectorGraphics = NULL;
cvar_t *r_vectorHud = NULL;
cvar_t *r_vectorCrosshair = NULL;
cvar_t *r_vectorMaxSize = NULL;
cvar_t *r_vectorText = NULL;
/* Engine-owned, non-archived storage survives unloading the renderer DLL. */
static cvar_t *pngRecheck;
cvar_t *r_vectorFontNormal = NULL;
cvar_t *r_vectorFontSans = NULL;
cvar_t *r_vectorFontMono = NULL;

static vectorState_t vecState;

typedef enum {
	VEC_CAT_HUD = 0,
	VEC_CAT_CROSSHAIR = 1,
	VEC_CAT_WORLD3D = 2,
	VEC_CAT_WORLD3D_SHARED = 3,
} vectorAssetCategory_t;

static uint64_t R_VectorHashBytes( const uint8_t *data, int len ) {
	uint64_t h = 14695981039346656037ULL;
	int i;
	for ( i = 0; i < len; ++i ) {
		h ^= (uint64_t)data[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static vectorAssetCategory_t R_VectorClassifyPath( const char *strippedName, int flags ) {
	if ( !strippedName || !strippedName[0] ) {
		return VEC_CAT_HUD;
	}
	if ( !Q_stricmpn( strippedName, "gfx/2d/crosshair", 16 ) ) {
		return VEC_CAT_CROSSHAIR;
	}
	if ( !Q_stricmpn( strippedName, "models/flag3/", 13 ) ||
		!Q_stricmpn( strippedName, "sprites/", 8 ) ) {
		return VEC_CAT_WORLD3D;
	}
	if ( !Q_stricmpn( strippedName, "icons/", 6 ) ) {
		return VEC_CAT_WORLD3D_SHARED;
	}
	if ( flags & IMGFLAG_MIPMAP ) {
		return VEC_CAT_WORLD3D;
	}
	return VEC_CAT_HUD;
}

static qboolean R_VectorIsEligiblePath( const char *name, int flags ) {
	const char *ext;
	if ( !name || !name[0] || name[0] == '*' || ( flags & IMGFLAG_LIGHTMAP ) ) {
		return qfalse;
	}
	ext = COM_GetExtension( name );
	if ( !( flags & IMGFLAG_MIPMAP ) ||
		!Q_stricmp( ext, "svg" ) ||
		!Q_stricmpn( name, "gfx/", 4 ) ||
		!Q_stricmpn( name, "icons/", 6 ) ||
		!Q_stricmpn( name, "ui/", 3 ) ||
		!Q_stricmpn( name, "menu/", 5 ) ||
		!Q_stricmpn( name, "sprites/", 8 ) ||
		!Q_stricmpn( name, "models/flag3/", 13 ) ) {
		return qtrue;
	}
	return qfalse;
}

static int R_VectorFSReadFile( const char *path, uint8_t **outData, int *outSize ) {
	void *buf = NULL;
	int len;
	if ( outData ) *outData = NULL;
	if ( outSize ) *outSize = 0;
	if ( !path || !path[0] || !ri.FS_ReadFile ) return 0;
	len = ri.FS_ReadFile( path, &buf );
	if ( !buf || len <= 0 ) {
		if ( buf && ri.FS_FreeFile ) ri.FS_FreeFile( buf );
		return 0;
	}
	*outData = (uint8_t *)buf;
	*outSize = len;
	return 1;
}

static void R_VectorFSFreeFile( uint8_t *data ) {
	if ( data && ri.FS_FreeFile ) {
		ri.FS_FreeFile( data );
	}
}

static int R_VectorGetMaxRasterSize( void ) {
	int maxDim = VECTOR_DEFAULT_MAX_SIZE;
	if ( r_vectorMaxSize && r_vectorMaxSize->integer == 0 ) {
		/* Automatic cap matches the world/HUD raster tier. */
		const int h = glConfig.vidHeight > 0 ? glConfig.vidHeight : 1080;
		return h <= 768 ? 256 : ( h <= 1440 ? 512 : 1024 );
	}
	if ( r_vectorMaxSize ) {
		maxDim = r_vectorMaxSize->integer;
	}
	if ( maxDim < 64 ) maxDim = 64;
	if ( maxDim > VECTOR_HARD_MAX_SIZE ) maxDim = VECTOR_HARD_MAX_SIZE;
	return maxDim;
}

static int R_VectorGetResolutionTargetSize( vectorAssetCategory_t cat ) {
	int vidH = glConfig.vidHeight;
	int maxDim = R_VectorGetMaxRasterSize();
	int target;

	if ( vidH <= 0 ) {
		vidH = 1080;
	}
	if ( cat == VEC_CAT_CROSSHAIR ) {
		if ( vidH <= 768 ) {
			target = 128;
		} else if ( vidH <= 1440 ) {
			target = 256;
		} else {
			target = 512;
		}
	} else {
		if ( vidH <= 768 ) {
			target = 256;
		} else if ( vidH <= 1440 ) {
			target = 512;
		} else {
			target = 1024;
		}
	}

	if ( target > maxDim ) {
		target = maxDim;
	}
	if ( target < 64 ) {
		target = 64;
	}
	return target;
}

static void R_VectorUploadAtlasSubRect( image_t *image, byte *pixels,
	int x, int y, int width, int height ) {
#if ( defined( RENDERER_VULKAN ) || defined( RENDERER_RTX ) ) && defined( USE_VULKAN )
	vk_upload_image_data( image, x, y, width, height, 1, pixels,
		width * height * 4, qtrue );
#else
	R_UploadSubImage( pixels, x, y, width, height, image );
#endif
}

static qboolean R_VectorEnsureAtlasImage( void ) {
	byte *zeroRGBA;
	char name[MAX_QPATH];
	const imgFlags_t flags = IMGFLAG_CLAMPTOEDGE | IMGFLAG_NO_COMPRESSION |
		IMGFLAG_NOLIGHTSCALE | IMGFLAG_NOSCALE;

	if ( vecState.atlasImage ) {
		return qtrue;
	}

	zeroRGBA = (byte *)ri.Malloc( VECTOR_ATLAS_SIZE * VECTOR_ATLAS_SIZE * 4 );
	if ( !zeroRGBA ) {
		return qfalse;
	}
	Com_Memset( zeroRGBA, 0, VECTOR_ATLAS_SIZE * VECTOR_ATLAS_SIZE * 4 );

	if ( vecState.atlasGeneration == 0 ) {
		Q_strncpyz( name, "*vector_atlas", sizeof( name ) );
	} else {
		Com_sprintf( name, sizeof( name ), "*vector_atlas_%d", vecState.atlasGeneration );
	}

	vecState.atlasImage = R_CreateImage( name, NULL, zeroRGBA,
		VECTOR_ATLAS_SIZE, VECTOR_ATLAS_SIZE, flags );
	ri.Free( zeroRGBA );
	if ( !vecState.atlasImage ) {
		return qfalse;
	}

	++vecState.atlasGeneration;
	vecState.atlasNextX = 0;
	vecState.atlasNextY = 0;
	vecState.atlasRowH = 0;
	vecState.numSlots = 0;
	vecState.numVariants = 0;
	return qtrue;
}

static void R_VectorFreeAssets( void ) {
	int i;
	for ( i = 0; i < vecState.numAssets; ++i ) {
		if ( vecState.assets[i].doc ) {
			R_SVGFree( vecState.assets[i].doc );
			vecState.assets[i].doc = NULL;
		}
	}
	vecState.numAssets = 0;
	Com_Memset( vecState.assetBuckets, 0, sizeof( vecState.assetBuckets ) );
}

static void R_VectorTryLoadSlotCandidates( const char *familyTag,
	const cvar_t *overrideCvar, const char *woffPath, const char *otfPath, const char *ttfPath ) {
	if ( overrideCvar && overrideCvar->string[0] ) {
		if ( R_VectorFontLoadFromPath( familyTag, 0, overrideCvar->string ) >= 0 ) {
			return;
		}
	}
	if ( woffPath && R_VectorFontLoadFromPath( familyTag, 0, woffPath ) >= 0 ) return;
	if ( otfPath && R_VectorFontLoadFromPath( familyTag, 0, otfPath ) >= 0 ) return;
	if ( ttfPath ) R_VectorFontLoadFromPath( familyTag, 0, ttfPath );
}

static qboolean R_VectorEnsureTextFonts( void ) {
	int i;
	if ( vecState.textFontsTried ) {
		return vecState.textFontsReady;
	}
	vecState.textFontsTried = qtrue;
	if ( !R_VectorFontInit() ) {
		return qfalse;
	}
	R_VectorFontSetFileLoader( R_VectorFSReadFile, R_VectorFSFreeFile );

	R_VectorTryLoadSlotCandidates( "normal", r_vectorFontNormal,
		"fonts/handelgothic.woff", "fonts/handelgothic.otf", "fonts/handelgothic.ttf" );
	R_VectorTryLoadSlotCandidates( "sans", r_vectorFontSans,
		"fonts/notosans-regular.woff", "fonts/notosans-regular.otf", "fonts/notosans-regular.ttf" );
	R_VectorTryLoadSlotCandidates( "mono", r_vectorFontMono,
		"fonts/droidsansmono.woff", "fonts/droidsansmono.otf", "fonts/droidsansmono.ttf" );
	R_VectorFontLoadFromPath( "fallback", 0, "fonts/droidsansfallbackfull.ttf" );

	/* Optional host bold faces if supplied alongside regular fonts. */
	R_VectorFontLoadFromPath( "sans", 1, "fonts/notosans-bold.woff" );
	R_VectorFontLoadFromPath( "sans", 1, "fonts/notosans-bold.otf" );
	R_VectorFontLoadFromPath( "sans", 1, "fonts/notosans-bold.ttf" );

#if defined( _WIN32 )
	{
		char winDir[MAX_PATH];
		char winFontPath[MAX_PATH + 64];
		UINT len = GetWindowsDirectoryA( winDir, sizeof( winDir ) );
		if ( len > 0 && len < sizeof( winDir ) ) {
			Com_sprintf( winFontPath, sizeof( winFontPath ), "%s\\Fonts\\segoeui.ttf", winDir );
			R_VectorFontSetFileLoader( NULL, NULL );
			R_VectorFontLoadFromPath( "win-fallback", 0, winFontPath );
			R_VectorFontSetFileLoader( R_VectorFSReadFile, R_VectorFSFreeFile );
		}
	}
#endif

	for ( i = 0; i < R_VFONT_SLOT_COUNT; ++i ) {
		if ( R_VectorFontHasSlot( i ) ) {
			vecState.textFontsReady = qtrue;
			break;
		}
	}
	return vecState.textFontsReady;
}

void R_InitVector( void ) {
	vecState.preparePNGs = !Q_stricmp( ri.Cvar_VariableString( "fs_game" ), "afterlive" );
	pngRecheck = vecState.preparePNGs ? ri.Cvar_Get( "r_pngRecheck", "",
		CVAR_TEMP | CVAR_ROM | CVAR_PRIVATE | CVAR_NOTABCOMPLETE ) : NULL;
	vecState.pngLocked = qfalse;
	vecState.pngProfile = vecState.preparePNGs && ri.Microseconds &&
		ri.Cvar_VariableIntegerValue( "developer" );
	vecState.pngWrites = vecState.pngRasters = vecState.pngMisses = vecState.pngReused = 0;
	r_vectorGraphics = ri.Cvar_Get( "r_vectorGraphics", "1", CVAR_ARCHIVE );
	r_vectorHud = ri.Cvar_Get( "r_vectorHud", "1", CVAR_ARCHIVE );
	r_vectorCrosshair = ri.Cvar_Get( "r_vectorCrosshair", "1", CVAR_ARCHIVE );
	r_vectorMaxSize = ri.Cvar_Get( "r_vectorMaxSize", "1024", CVAR_ARCHIVE );
	r_vectorText = ri.Cvar_Get( "r_vectorText", "1", CVAR_ARCHIVE );
	r_vectorFontNormal = ri.Cvar_Get( "r_vectorFontNormal", "", CVAR_ARCHIVE );
	r_vectorFontSans = ri.Cvar_Get( "r_vectorFontSans", "", CVAR_ARCHIVE );
	r_vectorFontMono = ri.Cvar_Get( "r_vectorFontMono", "", CVAR_ARCHIVE );
	ri.Cvar_CheckRange( r_vectorGraphics, "0", "1", qtrue );
	ri.Cvar_CheckRange( r_vectorHud, "0", "2", qtrue );
	ri.Cvar_CheckRange( r_vectorCrosshair, "0", "2", qtrue );
	ri.Cvar_CheckRange( r_vectorMaxSize, "0", "2040", qtrue );
	ri.Cvar_SetDescription( r_vectorMaxSize, "SVG raster limit in pixels. 0 selects a resolution-dependent limit. Positive limits are clamped to 64-2040." );
	ri.Cvar_CheckRange( r_vectorText, "0", "1", qtrue );
	R_VectorResetAtlas();
	R_VectorEnsureTextFonts();
}

void R_VectorResetAtlas( void ) {
	vecState.atlasImage = NULL;
	vecState.atlasNextX = 0;
	vecState.atlasNextY = 0;
	vecState.atlasRowH = 0;
	vecState.numSlots = 0;
	vecState.numVariants = 0;

	vecState.textAtlasImage = NULL;
	vecState.textAtlasShader = 0;
	vecState.textAtlasNextX = 0;
	vecState.textAtlasNextY = 0;
	vecState.textAtlasRowH = 0;
	vecState.numTextGlyphs = 0;
}

void R_ShutdownVector( void ) {
	int i;
	/* CL_ShutdownAll can be followed by another REF_KEEP_CONTEXT shutdown
	 * before the next registration. Only snapshot a populated asset list. */
	if ( vecState.preparePNGs && vecState.numAssets > 0 ) {
		Com_Memset( preparedPNG, 0, sizeof( preparedPNG ) );
		for ( i = 0; i < vecState.numAssets; ++i ) {
			const vectorAsset_t *a = &vecState.assets[i];
			if ( !a->pngWidth ) continue;
			Q_strncpyz( preparedPNG[i].name, a->strippedName, sizeof( preparedPNG[i].name ) );
			preparedPNG[i].hash = a->sourceHash;
			preparedPNG[i].width = a->pngWidth;
			preparedPNG[i].height = a->pngHeight;
		}
	}
	if ( vecState.pngLocked ) {
		ri.Printf( PRINT_ALL, "Vector PNG shutdown: %d rasters, %d writes, %d late misses\n",
			vecState.pngRasters, vecState.pngWrites, vecState.pngMisses );
		vecState.pngLocked = qfalse;
	}
	R_VectorResetAtlas();
	R_VectorFreeAssets();
	R_VectorFontShutdown();
	vecState.textFontsTried = qfalse;
	vecState.textFontsReady = qfalse;
}

static int R_VectorFindOrLoadAsset( const char *name, qboolean live ) {
	char strippedName[MAX_QPATH];
	char svgPath[MAX_QPATH];
	void *fileData = NULL;
	int fileLen;
	vectorAsset_t *asset;
	int bucket, link;
	int maxDim;

	if ( !name || !name[0] || name[0] == '*' ) {
		return -1;
	}

	COM_StripExtension( name, strippedName, sizeof( strippedName ) );
	if ( !strippedName[0] ) {
		return -1;
	}

	bucket = (int)Com_GenerateHashValue( strippedName, ARRAY_LEN( vecState.assetBuckets ) );
	for ( link = vecState.assetBuckets[bucket]; link; link = asset->nextAsset ) {
		asset = &vecState.assets[link - 1];
		if ( !Q_stricmp( asset->strippedName, strippedName ) ) {
			return asset->failed ? -1 : link - 1;
		}
	}

	if ( ( vecState.pngLocked && !live ) || vecState.numAssets >= VECTOR_MAX_ASSETS ) {
		return -1;
	}

	if ( strlen( strippedName ) + 5 > sizeof( svgPath ) ) {
		return -1;
	}
	Com_sprintf( svgPath, sizeof( svgPath ), "%s.svg", strippedName );

	fileLen = ri.FS_ReadFile( svgPath, &fileData );
	if ( !fileData || fileLen <= 0 ) {
		if ( fileData ) {
			ri.FS_FreeFile( fileData );
		}
		return -1;
	}

	asset = &vecState.assets[vecState.numAssets];
	Com_Memset( asset, 0, sizeof( *asset ) );
	asset->nextAsset = vecState.assetBuckets[bucket];
	vecState.assetBuckets[bucket] = vecState.numAssets + 1;
	Q_strncpyz( asset->strippedName, strippedName, sizeof( asset->strippedName ) );
	asset->sourceHash = R_VectorHashBytes( (const uint8_t *)fileData, fileLen );
	maxDim = R_VectorGetMaxRasterSize();
	if ( vecState.preparePNGs && !live ) {
		/* Read only the root element. A valid PNG needs no SVG geometry. */
		asset->failed = !R_SVGReadDimensions( fileData, fileLen, VECTOR_DEFAULT_FALLBACK_SIZE,
			maxDim, &asset->defaultWidth, &asset->defaultHeight );
	} else {
		asset->doc = R_SVGParse( fileData, fileLen );
		asset->failed = !asset->doc;
		if ( asset->doc ) {
			R_SVGGetDimensions( asset->doc, VECTOR_DEFAULT_FALLBACK_SIZE, maxDim,
				&asset->defaultWidth, &asset->defaultHeight );
		}
	}
	ri.FS_FreeFile( fileData );

	if ( asset->failed ) {
		++vecState.numAssets;
		ri.Printf( PRINT_WARNING, "R_LoadSVG: failed to parse %s\n", svgPath );
		return -1;
	}

	return vecState.numAssets++;
}

static qboolean R_VectorEnsureDocument( vectorAsset_t *asset ) {
	char path[MAX_QPATH];
	uint8_t *data;
	int len;
	if ( asset->doc ) return qtrue;
	Com_sprintf( path, sizeof( path ), "%s.svg", asset->strippedName );
	if ( !R_VectorFSReadFile( path, &data, &len ) ) return qfalse;
	if ( R_VectorHashBytes( data, len ) == asset->sourceHash ) {
		asset->doc = R_SVGParse( (const char *)data, len );
	}
	R_VectorFSFreeFile( data );
	return asset->doc != NULL;
}

void R_LoadSVG( const char *name, unsigned char **pic, int *width, int *height ) {
	/* Extension probing can reach this loader between the live-vector
	   check and the final bitmap fallback. Respect the same mode and PNG
	   cache here as well. This loader never publishes a live atlas ID. */
	R_VectorTryLoadImageEx( name, 0, qtrue, pic, width, height, NULL );
}

static void R_VectorComputePNGDimensions( const vectorAsset_t *asset, int resTarget,
	int *outW, int *outH ) {
	int srcW = asset->defaultWidth > 0 ? asset->defaultWidth : VECTOR_DEFAULT_FALLBACK_SIZE;
	int srcH = asset->defaultHeight > 0 ? asset->defaultHeight : VECTOR_DEFAULT_FALLBACK_SIZE;
	int srcMajor = ( srcW > srcH ) ? srcW : srcH;
	int maxDim = R_VectorGetMaxRasterSize();
	int wantMajor = ( srcMajor > resTarget ) ? srcMajor : resTarget;
	int tw, th;

	if ( wantMajor > maxDim ) {
		wantMajor = maxDim;
	}
	if ( wantMajor < 16 ) {
		wantMajor = 16;
	}
	if ( srcMajor <= 0 ) {
		srcMajor = 64;
	}

	if ( srcW >= srcH ) {
		tw = wantMajor;
		th = (int)floorf( (float)wantMajor * (float)srcH / (float)srcW + 0.5f );
	} else {
		th = wantMajor;
		tw = (int)floorf( (float)wantMajor * (float)srcW / (float)srcH + 0.5f );
	}
	if ( tw < 1 ) tw = 1;
	if ( th < 1 ) th = 1;
	*outW = tw;
	*outH = th;
}

int64_t R_VectorPNGProfileStart( const char *name ) {
	if ( !vecState.pngProfile || !name ) return 0;
	if ( !Q_stricmpn( name, "vc/", 3 ) ) name += 3;
	if ( Q_stricmpn( name, "icons/", 6 ) && Q_stricmpn( name, "menu/medals/", 12 ) ) return 0;
	if ( !Q_stristr( name, "rampage" ) && !Q_stristr( name, "headshot" ) &&
		!Q_stristr( name, "quadgod" ) && !Q_stristr( name, "modified" ) ) return 0;
	return ri.Microseconds();
}

void R_VectorPNGProfileImage( const char *renderer, const char *name, int64_t start, int64_t uploadUs ) {
	const int64_t total = ri.Microseconds() - start;
	/* R_CreateImage bookkeeping excludes the measured upload call. Neither
	   figure claims to measure asynchronous GPU execution. */
	ri.Printf( PRINT_DEVELOPER, "Vector PNG profile: %s %s register_cpu_us=%d upload_cpu_us=%d\n",
		name, renderer, (int)( total - uploadUs ), (int)uploadUs );
}

static void R_VectorPNGProfileStage( const char *name, const char *stage, int64_t start, qboolean ok ) {
	int elapsed = (int)( ri.Microseconds() - start );
	ri.Printf( PRINT_DEVELOPER, "Vector PNG profile: %s %s_us=%d ok=%d\n", name, stage, elapsed, ok );
}

/* A structurally valid PNG can still fail to inflate. Remember only failed
   source hashes across map loads and vid_restart. Never cache file paths from
   a previous filesystem session or overwrite an entry that has been fixed. */
static qboolean R_VectorNeedsPNGRecheck( const char *tag ) {
	return pngRecheck && ( pngRecheck->string[0] == '*' || strstr( pngRecheck->string, tag ) );
}

static void R_VectorQueuePNGRecheck( const char *tag ) {
	char pending[MAX_CVAR_VALUE_STRING];
	if ( !pngRecheck || R_VectorNeedsPNGRecheck( tag ) ) return;
	/* In case of widespread damage, verify all entries on the next load. */
	if ( strlen( pngRecheck->string ) + strlen( tag ) + 2 > sizeof( pending ) ) {
		ri.Cvar_Set( pngRecheck->name, "*" );
		return;
	}
	Com_sprintf( pending, sizeof( pending ), "%s %s", pngRecheck->string, tag );
	ri.Cvar_Set( pngRecheck->name, pending );
}

/* Preparing a warm entry only validates it. The regular image loader decodes
   the PNG once when it needs pixels, preserving explicit bitmap aliases. */
static byte *R_VectorConvertOrLoadPNG( vectorAsset_t *asset, vectorAssetCategory_t cat,
	qboolean prepareOnly, int *outW, int *outH ) {
	int targetW = 0, targetH = 0;
	char cachePath[MAX_QPATH] = { 0 };
	char hashTag[32];
	void *cachedFile = NULL;
	int cachedLen = 0;
	byte *rgba = NULL;
	int pngW = 0, pngH = 0;
	int64_t profile;
	qboolean ok;

	*outW = 0;
	*outH = 0;
	if ( vecState.pngLocked ) {
		/* A cvar changed mid-match takes effect at the next vid_restart. */
		if ( !asset->pngWidth ) {
			++vecState.pngMisses;
			return NULL;
		}
		targetW = asset->pngWidth;
		targetH = asset->pngHeight;
	} else {
		R_VectorComputePNGDimensions( asset, R_VectorGetResolutionTargetSize( cat ), &targetW, &targetH );
	}
	Com_sprintf( hashTag, sizeof( hashTag ), "%016llx", (unsigned long long)asset->sourceHash );

	profile = R_VectorPNGProfileStart( asset->strippedName );
	if ( strlen( asset->strippedName ) + 8 <= sizeof( cachePath ) ) {
		Com_sprintf( cachePath, sizeof( cachePath ), "vc/%s.png", asset->strippedName );
		if ( prepareOnly && !asset->pngWidth ) {
			const int idx = (int)( asset - vecState.assets );
			if ( preparedPNG[idx].hash == asset->sourceHash &&
				preparedPNG[idx].width == targetW && preparedPNG[idx].height == targetH &&
				!strcmp( preparedPNG[idx].name, asset->strippedName ) &&
				!R_VectorNeedsPNGRecheck( hashTag ) && ri.FS_FileExists( cachePath ) ) {
				++vecState.pngReused;
				asset->pngWidth = targetW;
				asset->pngHeight = targetH;
				return NULL;
			}
		}
		if ( asset->pngWidth != targetW || asset->pngHeight != targetH ) {
			if ( profile ) profile = ri.Microseconds();
			cachedLen = ri.FS_ReadFile( cachePath, &cachedFile );
			ok = R_VectorCheckCachedPNGTag( cachedFile, cachedLen, targetW, targetH, hashTag );
			if ( ok ) {
				asset->pngWidth = targetW;
				asset->pngHeight = targetH;
			} else if ( cachedLen < 0 && ri.FS_FileExists( cachePath ) ) {
				/* A pure server may hide an otherwise valid loose cache. */
				cachePath[0] = '\0';
			}
			if ( cachedFile ) ri.FS_FreeFile( cachedFile );
			if ( profile ) R_VectorPNGProfileStage( asset->strippedName, "verify", profile, ok );
		}
		if ( asset->pngWidth == targetW && asset->pngHeight == targetH ) {
			if ( prepareOnly && !R_VectorNeedsPNGRecheck( hashTag ) ) return NULL;
			if ( profile ) profile = ri.Microseconds();
			R_LoadTaggedPNG( cachePath, &rgba, &pngW, &pngH, targetW, targetH, hashTag );
			ok = rgba && pngW == targetW && pngH == targetH;
			if ( profile ) R_VectorPNGProfileStage( asset->strippedName, "load_decode", profile, ok );
			if ( ok ) {
				*outW = pngW;
				*outH = pngH;
				return rgba;
			}
			if ( rgba ) ri.Free( rgba );
			if ( vecState.pngLocked ) {
				R_VectorQueuePNGRecheck( hashTag );
				ri.Printf( PRINT_DEVELOPER, "Vector PNG: will recheck %s on next load\n", cachePath );
			} else if ( ri.FS_FileExists( cachePath ) && ri.FS_ReadFile( cachePath, NULL ) < 0 ) {
				/* A cached hint never authorizes replacing a file hidden by pure mode. */
				cachePath[0] = '\0';
			}
			asset->pngWidth = asset->pngHeight = 0;
		}
	}

	/* Never repair or resize PNGs from the regular frame loop. */
	if ( vecState.pngLocked ) {
		++vecState.pngMisses;
		return NULL;
	}
	if ( prepareOnly && !cachePath[0] ) return NULL;
	if ( profile ) profile = ri.Microseconds();
	ok = R_VectorEnsureDocument( asset );
	if ( profile ) R_VectorPNGProfileStage( asset->strippedName, "svg_document", profile, ok );
	if ( !ok ) return NULL;
	++vecState.pngRasters;
	rgba = (byte *)ri.Malloc( (size_t)targetW * (size_t)targetH * 4u );
	if ( !rgba ) return NULL;
	if ( profile ) profile = ri.Microseconds();
	ok = R_SVGRasterize( asset->doc, targetW, targetH, rgba, targetW * 4 );
	if ( profile ) R_VectorPNGProfileStage( asset->strippedName, "raster", profile, ok );
	if ( !ok ) {
		ri.Free( rgba );
		return NULL;
	}

	if ( cachePath[0] ) {
		if ( profile ) profile = ri.Microseconds();
		ok = R_SavePNGRGBA( cachePath, targetW, targetH, rgba, "fnql_svg", hashTag );
		if ( profile ) R_VectorPNGProfileStage( asset->strippedName, "save", profile, ok );
		if ( ok ) {
			++vecState.pngWrites;
			asset->pngWidth = targetW;
			asset->pngHeight = targetH;
		}
	}
	*outW = targetW;
	*outH = targetH;
	return rgba;
}

static int R_VectorImageMode( vectorAssetCategory_t cat ) {
	if ( cat == VEC_CAT_WORLD3D || cat == VEC_CAT_WORLD3D_SHARED ) {
		/* 3D world SVGs (simple items, flags, sprites) always convert to res-scaled PNGs. */
		return 2;
	}
	if ( r_vectorGraphics && !r_vectorGraphics->integer ) return 0;
	if ( cat == VEC_CAT_CROSSHAIR ) return r_vectorCrosshair ? r_vectorCrosshair->integer : 1;
	return r_vectorHud ? r_vectorHud->integer : 1;
}

void R_PrepareVectorPNGs( void ) {
	static const char *const paths[] = { "gfx/", "ui/", "menu/", "icons/", "sprites/", "models/flag3/" };
	int d, i, count, ready = 0, failed = 0;
	int64_t start;
	if ( !vecState.preparePNGs ) return;
	start = ri.Microseconds ? ri.Microseconds() : (int64_t)ri.Milliseconds() * 1000;
	for ( d = 0; d < (int)ARRAY_LEN( paths ); ++d ) {
		char **list = ri.FS_ListFiles( paths[d], ".svg", &count );
		if ( !list ) continue;
		for ( i = 0; i < count; ++i ) {
			char path[MAX_QPATH];
			int id, width, height;
			vectorAssetCategory_t cat;
			vectorAsset_t *asset;
			byte *pixels;
			if ( strlen( paths[d] ) + strlen( list[i] ) >= sizeof( path ) ||
				strstr( list[i], ".." ) || strchr( list[i], ':' ) ) continue;
			Com_sprintf( path, sizeof( path ), "%s%s", paths[d], list[i] );
			cat = R_VectorClassifyPath( path, 0 );
			if ( R_VectorImageMode( cat ) == 1 ) continue;
			id = R_VectorFindOrLoadAsset( path, qfalse );
			if ( id < 0 ) {
				++failed;
				continue;
			}
			asset = &vecState.assets[id];
			if ( asset->pngWidth ) continue;
			pixels = R_VectorConvertOrLoadPNG( asset, cat, qtrue, &width, &height );
			if ( pixels ) ri.Free( pixels );
			if ( asset->pngWidth ) ++ready;
			else ++failed;
			/* Retain the content hash and dimensions, not the path geometry. */
			R_SVGFree( asset->doc );
			asset->doc = NULL;
		}
		ri.FS_FreeFileList( list );
	}
	if ( pngRecheck && pngRecheck->string[0] ) ri.Cvar_Set( pngRecheck->name, "" );
	if ( vecState.pngReused ) ri.Printf( PRINT_DEVELOPER, "Vector PNG: reused %d preparation hints\n", vecState.pngReused );
	ri.Printf( PRINT_ALL, "Vector PNG preparation: %d ready, %d cached, %d written, %d unavailable in %d ms\n",
		ready, ready - vecState.pngWrites, vecState.pngWrites, failed,
		(int)( ( ( ri.Microseconds ? ri.Microseconds() : (int64_t)ri.Milliseconds() * 1000 ) - start ) / 1000 ) );
}

void R_EndVectorRegistration( void ) {
	vecState.pngProfile = qfalse;
	if ( !vecState.preparePNGs ) return;
	vecState.pngLocked = qtrue;
	ri.Printf( PRINT_ALL, "Vector PNG registration complete: %d rasters, %d writes\n",
		vecState.pngRasters, vecState.pngWrites );
}

qboolean R_VectorTryLoadImageEx( const char *name, int flags, qboolean fallbackOnly,
	unsigned char **pic, int *width, int *height, int *outAssetId ) {
	char strippedName[MAX_QPATH];
	vectorAssetCategory_t cat;
	int mode;
	int assetId;
	vectorAsset_t *asset;
	byte *rgba = NULL;
	int w = 0, h = 0;

	*pic = NULL;
	if ( width ) *width = 0;
	if ( height ) *height = 0;
	if ( outAssetId ) *outAssetId = -1;

	if ( !R_VectorIsEligiblePath( name, flags ) ) {
		return qfalse;
	}

	COM_StripExtension( name, strippedName, sizeof( strippedName ) );
	cat = R_VectorClassifyPath( strippedName, flags );
	mode = R_VectorImageMode( cat );

	if ( mode == 0 && !fallbackOnly ) {
		return qfalse;
	}

	assetId = R_VectorFindOrLoadAsset( name, mode == 1 );
	if ( assetId < 0 ) {
		return qfalse;
	}
	asset = &vecState.assets[assetId];

	if ( mode == 1 ) {
		if ( !R_VectorEnsureDocument( asset ) ) return qfalse;
		w = asset->defaultWidth;
		h = asset->defaultHeight;
		rgba = (byte *)ri.Malloc( (size_t)w * (size_t)h * 4u );
		if ( !rgba || !R_SVGRasterize( asset->doc, w, h, rgba, w * 4 ) ) {
			if ( rgba ) ri.Free( rgba );
			return qfalse;
		}
		if ( outAssetId ) *outAssetId = assetId;
	} else {
		/* Resolution-dependent PNG conversion (for 3D world, mode == 2, or missing-bitmap fallback). */
		rgba = R_VectorConvertOrLoadPNG( asset, cat, qfalse, &w, &h );
		if ( !rgba ) {
			return qfalse;
		}
		/* Allow optional 2D live vector scaling on shared icons/ when HUD vector mode == 1. */
		if ( cat == VEC_CAT_WORLD3D_SHARED &&
			( !r_vectorGraphics || r_vectorGraphics->integer ) &&
			r_vectorHud && r_vectorHud->integer == 1 ) {
			if ( outAssetId && R_VectorEnsureDocument( asset ) ) *outAssetId = assetId;
		} else if ( outAssetId ) {
			*outAssetId = -1;
		}
	}

	*pic = rgba;
	if ( width ) *width = w;
	if ( height ) *height = h;
	return qtrue;
}

int R_VectorTryLoadImage( const char *name, unsigned char **pic, int *width, int *height ) {
	int assetId = -1;
	if ( R_VectorTryLoadImageEx( name, 0, qfalse, pic, width, height, &assetId ) ) {
		return assetId;
	}
	return -1;
}

static shader_t *R_VectorGetAtlasShader( const shader_t *templateShader, uint64_t key, qboolean is3D ) {
	int i;
	char variantName[MAX_QPATH];
	shader_t *sh;
	uint64_t variantKey = key ^ ( is3D ? 0x9e3779b97f4a7c15ULL : 0ULL );

	for ( i = 0; i < vecState.numVariants; ++i ) {
		if ( vecState.variants[i].key == variantKey && vecState.variants[i].shader ) {
			return vecState.variants[i].shader;
		}
	}

	if ( vecState.numVariants >= VECTOR_MAX_SHADER_VARIANTS ) {
		return NULL;
	}

	Com_sprintf( variantName, sizeof( variantName ), "*vector_atlas_sh_%d", vecState.numVariants );
	sh = R_CreateVectorAtlasShader( variantName, templateShader, vecState.atlasImage, is3D );
	if ( !sh ) {
		return NULL;
	}

	vecState.variants[vecState.numVariants].key = variantKey;
	vecState.variants[vecState.numVariants].shader = sh;
	++vecState.numVariants;
	return sh;
}

static const vectorAtlasSlot_t *R_VectorFindOrAllocateSlot( int assetId, int targetW, int targetH ) {
	int i;
	int allocW = targetW + 2;
	int allocH = targetH + 2;
	vectorAtlasSlot_t *slot;
	byte *scratch;
	const vectorAsset_t *asset;

	for ( i = 0; i < vecState.numSlots; ++i ) {
		if ( vecState.slots[i].assetId == assetId &&
			vecState.slots[i].width == targetW &&
			vecState.slots[i].height == targetH ) {
			vecState.slots[i].lastUsed = ++vecState.useCounter;
			return &vecState.slots[i];
		}
	}

	if ( !R_VectorEnsureAtlasImage() ) {
		return NULL;
	}

	if ( vecState.atlasNextX + allocW > VECTOR_ATLAS_SIZE ) {
		vecState.atlasNextY += vecState.atlasRowH;
		vecState.atlasNextX = 0;
		vecState.atlasRowH = 0;
	}

	if ( vecState.atlasNextY + allocH > VECTOR_ATLAS_SIZE ||
		vecState.numSlots >= VECTOR_ATLAS_MAX_SLOTS ) {
		/* Drain any queued draws referencing prior atlas tiles before reusing pixels. */
		R_IssuePendingRenderCommands();
		vecState.atlasNextX = 0;
		vecState.atlasNextY = 0;
		vecState.atlasRowH = 0;
		vecState.numSlots = 0;
	}

	asset = &vecState.assets[assetId];
	if ( !asset->doc ) {
		return NULL;
	}

	scratch = (byte *)ri.Malloc( allocW * allocH * 4 );
	if ( !scratch ) {
		return NULL;
	}
	Com_Memset( scratch, 0, allocW * allocH * 4 );
	if ( !R_SVGRasterize( asset->doc, targetW, targetH,
		scratch + ( allocW + 1 ) * 4, allocW * 4 ) ) {
		ri.Free( scratch );
		return NULL;
	}

	/* Replicate edge RGB (with alpha 0) into the 1px atlas gutter so bilinear taps stay halo-free. */
	{
		int rx, ry;
		for ( ry = 1; ry <= targetH; ++ry ) {
			byte *row = scratch + ry * allocW * 4;
			row[0] = row[4]; row[1] = row[5]; row[2] = row[6]; row[3] = 0;
			row[( allocW - 1 ) * 4 + 0] = row[( allocW - 2 ) * 4 + 0];
			row[( allocW - 1 ) * 4 + 1] = row[( allocW - 2 ) * 4 + 1];
			row[( allocW - 1 ) * 4 + 2] = row[( allocW - 2 ) * 4 + 2];
			row[( allocW - 1 ) * 4 + 3] = 0;
		}
		{
			byte *top = scratch;
			const byte *first = scratch + allocW * 4;
			byte *bot = scratch + ( allocH - 1 ) * allocW * 4;
			const byte *last = scratch + ( allocH - 2 ) * allocW * 4;
			for ( rx = 0; rx < allocW; ++rx ) {
				top[rx * 4 + 0] = first[rx * 4 + 0];
				top[rx * 4 + 1] = first[rx * 4 + 1];
				top[rx * 4 + 2] = first[rx * 4 + 2];
				top[rx * 4 + 3] = 0;
				bot[rx * 4 + 0] = last[rx * 4 + 0];
				bot[rx * 4 + 1] = last[rx * 4 + 1];
				bot[rx * 4 + 2] = last[rx * 4 + 2];
				bot[rx * 4 + 3] = 0;
			}
		}
	}

	R_VectorUploadAtlasSubRect( vecState.atlasImage, scratch,
		vecState.atlasNextX, vecState.atlasNextY, allocW, allocH );
	ri.Free( scratch );

	slot = &vecState.slots[vecState.numSlots++];
	slot->assetId = assetId;
	slot->width = targetW;
	slot->height = targetH;
	slot->atlasX = vecState.atlasNextX;
	slot->atlasY = vecState.atlasNextY;
	slot->lastUsed = ++vecState.useCounter;

	vecState.atlasNextX += allocW;
	if ( allocH > vecState.atlasRowH ) {
		vecState.atlasRowH = allocH;
	}
	return slot;
}

qboolean R_VectorResolveStretchPic( shader_t *shader,
	float drawW, float drawH,
	float s1, float t1, float s2, float t2,
	shader_t **outShader,
	float *outS1, float *outT1, float *outS2, float *outT2 ) {
	image_t *img = NULL;
	uint64_t shaderKey = 0;
	float spanS, spanT, fullW, fullH;
	int maxDim, targetW, targetH;
	const vectorAtlasSlot_t *slot;
	shader_t *atlasShader;
	float u0, v0, u1, v1;

	if ( !r_vectorGraphics || !r_vectorGraphics->integer || !shader ) {
		return qfalse;
	}

	if ( !R_GetVectorShaderInfo( shader, &img, &shaderKey ) ) {
		return qfalse;
	}
	if ( !img || img->vectorAssetId < 0 || img->vectorAssetId >= vecState.numAssets ) {
		return qfalse;
	}
	if ( !Q_stricmpn( img->imgName, "gfx/2d/crosshair", 16 ) ) {
		if ( !r_vectorCrosshair || r_vectorCrosshair->integer != 1 ) {
			return qfalse;
		}
	} else {
		if ( !r_vectorHud || r_vectorHud->integer != 1 ) {
			return qfalse;
		}
	}

	spanS = fabsf( s2 - s1 );
	spanT = fabsf( t2 - t1 );
	if ( spanS > 1.01f || spanT > 1.01f ||
		s1 < -0.01f || s1 > 1.01f || s2 < -0.01f || s2 > 1.01f ||
		t1 < -0.01f || t1 > 1.01f || t2 < -0.01f || t2 > 1.01f ) {
		return qfalse;
	}
	if ( spanS < 0.001f ) spanS = 1.0f;
	if ( spanT < 0.001f ) spanT = 1.0f;

	fullW = fabsf( drawW ) / spanS;
	fullH = fabsf( drawH ) / spanT;
	if ( fullW < 1.0f ) fullW = 1.0f;
	if ( fullH < 1.0f ) fullH = 1.0f;

	maxDim = R_VectorGetMaxRasterSize();
	targetW = (int)ceilf( fullW );
	targetH = (int)ceilf( fullH );
	if ( targetW < 1 ) targetW = 1;
	if ( targetH < 1 ) targetH = 1;
	if ( targetW > maxDim ) targetW = maxDim;
	if ( targetH > maxDim ) targetH = maxDim;

	if ( !R_VectorEnsureAtlasImage() ) {
		return qfalse;
	}

	atlasShader = R_VectorGetAtlasShader( shader, shaderKey, qfalse );
	if ( !atlasShader ) {
		return qfalse;
	}

	slot = R_VectorFindOrAllocateSlot( img->vectorAssetId, targetW, targetH );
	if ( !slot ) {
		return qfalse;
	}

	u0 = (float)( slot->atlasX + 1 ) / (float)VECTOR_ATLAS_SIZE;
	v0 = (float)( slot->atlasY + 1 ) / (float)VECTOR_ATLAS_SIZE;
	u1 = (float)( slot->atlasX + 1 + targetW ) / (float)VECTOR_ATLAS_SIZE;
	v1 = (float)( slot->atlasY + 1 + targetH ) / (float)VECTOR_ATLAS_SIZE;

	*outShader = atlasShader;
	*outS1 = u0 + s1 * ( u1 - u0 );
	*outT1 = v0 + t1 * ( v1 - v0 );
	*outS2 = u0 + s2 * ( u1 - u0 );
	*outT2 = v0 + t2 * ( v1 - v0 );
	return qtrue;
}

int R_VectorAdjustImageFlags( const char *name, int flags ) {
	if ( name && !Q_stricmpn( name, "gfx/2d/crosshair", 16 ) ) {
		flags |= IMGFLAG_NO_COMPRESSION | IMGFLAG_NOLIGHTSCALE |
			IMGFLAG_NOSCALE | IMGFLAG_CLAMPTOEDGE;
	}
	return flags;
}

static void R_VectorMipMap4x4Alpha( byte *out, const byte *in, int inWidth, int inHeight ) {
	int i, j;
	int outWidth = inWidth >> 1;
	int outHeight = inHeight >> 1;
	int inWidthMask = inWidth - 1;
	int inHeightMask = inHeight - 1;
	byte *temp = ( out == in )
		? (byte *)ri.Hunk_AllocateTempMemory( outWidth * outHeight * 4 )
		: out;

	for ( i = 0; i < outHeight; ++i ) {
		for ( j = 0; j < outWidth; ++j ) {
			byte *outpix = temp + ( i * outWidth + j ) * 4;
			unsigned int sumR = 0, sumG = 0, sumB = 0, sumA = 0;
			unsigned int wSumR = 0, wSumG = 0, wSumB = 0;
			qboolean allOpaque = qtrue;
			int dy, dx;
			static const int wy[4] = { 1, 2, 2, 1 };
			static const int wx[4] = { 1, 2, 2, 1 };

			for ( dy = 0; dy < 4; ++dy ) {
				int sy = ( i * 2 - 1 + dy ) & inHeightMask;
				const byte *row = in + sy * inWidth * 4;
				for ( dx = 0; dx < 4; ++dx ) {
					int sx = ( j * 2 - 1 + dx ) & inWidthMask;
					const byte *p = row + sx * 4;
					unsigned int w = (unsigned int)( wy[dy] * wx[dx] );
					unsigned int a = p[3];
					if ( a != 255 ) {
						allOpaque = qfalse;
					}
					sumR += w * p[0];
					sumG += w * p[1];
					sumB += w * p[2];
					sumA += w * a;
					wSumR += w * p[0] * a;
					wSumG += w * p[1] * a;
					wSumB += w * p[2] * a;
				}
			}

			if ( allOpaque || sumA == 0 ) {
				outpix[0] = (byte)( sumR / 36u );
				outpix[1] = (byte)( sumG / 36u );
				outpix[2] = (byte)( sumB / 36u );
			} else {
				outpix[0] = (byte)( ( wSumR + sumA / 2u ) / sumA );
				outpix[1] = (byte)( ( wSumG + sumA / 2u ) / sumA );
				outpix[2] = (byte)( ( wSumB + sumA / 2u ) / sumA );
			}
			outpix[3] = (byte)( sumA / 36u );
		}
	}

	if ( out == in ) {
		Com_Memcpy( out, temp, outWidth * outHeight * 4 );
		ri.Hunk_FreeTempMemory( temp );
	}
}

void R_VectorMipMapRGBA( unsigned char *out, unsigned char *in,
	int width, int height, qboolean simple ) {
	int i, j, row;

	if ( !in ) {
		return;
	}
	if ( !simple ) {
		R_VectorMipMap4x4Alpha( out, in, width, height );
		return;
	}
	if ( width == 1 && height == 1 ) {
		return;
	}

	row = width * 4;
	width >>= 1;
	height >>= 1;

	if ( width == 0 || height == 0 ) {
		width += height;
		for ( i = 0; i < width; ++i, out += 4, in += 8 ) {
			unsigned int a0 = in[3], a1 = in[7];
			unsigned int aSum = a0 + a1;
			if ( aSum == 0 || aSum == 510u ) {
				out[0] = (byte)( ( in[0] + in[4] ) >> 1 );
				out[1] = (byte)( ( in[1] + in[5] ) >> 1 );
				out[2] = (byte)( ( in[2] + in[6] ) >> 1 );
			} else {
				out[0] = (byte)( ( in[0] * a0 + in[4] * a1 + aSum / 2u ) / aSum );
				out[1] = (byte)( ( in[1] * a0 + in[5] * a1 + aSum / 2u ) / aSum );
				out[2] = (byte)( ( in[2] * a0 + in[6] * a1 + aSum / 2u ) / aSum );
			}
			out[3] = (byte)( aSum >> 1 );
		}
		return;
	}

	for ( i = 0; i < height; ++i, in += row ) {
		for ( j = 0; j < width; ++j, out += 4, in += 8 ) {
			unsigned int a0 = in[3], a1 = in[7], a2 = in[row + 3], a3 = in[row + 7];
			unsigned int aSum = a0 + a1 + a2 + a3;
			if ( aSum == 0 || aSum == 1020u ) {
				out[0] = (byte)( ( in[0] + in[4] + in[row + 0] + in[row + 4] ) >> 2 );
				out[1] = (byte)( ( in[1] + in[5] + in[row + 1] + in[row + 5] ) >> 2 );
				out[2] = (byte)( ( in[2] + in[6] + in[row + 2] + in[row + 6] ) >> 2 );
			} else {
				out[0] = (byte)( ( in[0] * a0 + in[4] * a1 + in[row + 0] * a2 + in[row + 4] * a3 + aSum / 2u ) / aSum );
				out[1] = (byte)( ( in[1] * a0 + in[5] * a1 + in[row + 1] * a2 + in[row + 5] * a3 + aSum / 2u ) / aSum );
				out[2] = (byte)( ( in[2] * a0 + in[6] * a1 + in[row + 2] * a2 + in[row + 6] * a3 + aSum / 2u ) / aSum );
			}
			out[3] = (byte)( aSum >> 2 );
		}
	}
}

qboolean R_VectorResolveSprite( shader_t *shader,
	float worldRadius, float viewDist,
	qboolean isOrthographic, float projScaleX, float projScaleY,
	int viewportW, int viewportH,
	shader_t **outShader,
	float *outS1, float *outT1, float *outS2, float *outT2,
	int *outRasterSize ) {
	(void)shader;
	(void)worldRadius;
	(void)viewDist;
	(void)isOrthographic;
	(void)projScaleX;
	(void)projScaleY;
	(void)viewportW;
	(void)viewportH;
	(void)outShader;
	(void)outS1;
	(void)outT1;
	(void)outS2;
	(void)outT2;
	(void)outRasterSize;
	/* 3D world sprites & simple items always render from resolution-scaled PNG textures. */
	return qfalse;
}

/* ------------------------------------------------------------------------- */
/* Vector Scaled Text Renderer (FreeType CFF/TTF/TTC/WOFF glyph atlas)       */
/* ------------------------------------------------------------------------- */

static qboolean R_VectorTextIsEnabled( void ) {
#ifdef BUILD_FREETYPE
	if ( !r_vectorText || !r_vectorText->integer ) {
		return qfalse;
	}
	if ( !R_VectorEnsureTextFonts() ) {
		return qfalse;
	}
	return qtrue;
#else
	return qfalse;
#endif
}

static int R_VectorTextMapHandle( int fontHandle ) {
	int primary = R_VFONT_SLOT_NORMAL;
	if ( fontHandle == 1 ) primary = R_VFONT_SLOT_SANS;
	else if ( fontHandle == 2 ) primary = R_VFONT_SLOT_MONO;

	if ( R_VectorFontHasSlot( primary ) ) return primary;
	if ( R_VectorFontHasSlot( R_VFONT_SLOT_SANS ) ) return R_VFONT_SLOT_SANS;
	if ( R_VectorFontHasSlot( R_VFONT_SLOT_NORMAL ) ) return R_VFONT_SLOT_NORMAL;
	if ( R_VectorFontHasSlot( R_VFONT_SLOT_MONO ) ) return R_VFONT_SLOT_MONO;
	if ( R_VectorFontHasSlot( R_VFONT_SLOT_FALLBACK ) ) return R_VFONT_SLOT_FALLBACK;
	if ( R_VectorFontHasSlot( R_VFONT_SLOT_WIN_FALLBACK ) ) return R_VFONT_SLOT_WIN_FALLBACK;
	return -1;
}

static const vectorGlyphSlot_t *R_VectorTextFindCachedGlyph( int slotIndex,
	uint32_t codepoint, int scaleTenths ) {
	int i;
	for ( i = 0; i < vecState.numTextGlyphs; ++i ) {
		if ( vecState.textGlyphs[i].slotIndex == slotIndex &&
			vecState.textGlyphs[i].codepoint == codepoint &&
			vecState.textGlyphs[i].scaleTenths == scaleTenths ) {
			return &vecState.textGlyphs[i];
		}
	}
	return NULL;
}

static int R_VectorTextResolveSlotForCodepoint( int requestedSlot,
	uint32_t codepoint, int scaleTenths ) {
	const int fallbackSlots[3] = {
		R_VFONT_SLOT_SANS,
		R_VFONT_SLOT_FALLBACK,
		R_VFONT_SLOT_WIN_FALLBACK
	};
	unsigned char cached[3] = { 0, 0, 0 };
	unsigned char supported[3] = { 0, 0, 0 };
	int i, chosen;

	if ( R_VectorTextFindCachedGlyph( requestedSlot, codepoint, scaleTenths ) ||
		R_VectorFontHasCodepoint( requestedSlot, codepoint ) ) {
		return requestedSlot;
	}
	for ( i = 0; i < 3; ++i ) {
		if ( R_VectorFontHasSlot( fallbackSlots[i] ) ) {
			cached[i] = R_VectorTextFindCachedGlyph( fallbackSlots[i], codepoint, scaleTenths ) != NULL;
			supported[i] = R_VectorFontHasCodepoint( fallbackSlots[i], codepoint ) != 0;
		}
	}
	chosen = QL_FontSelectFallbackFace( 3, cached, supported );
	if ( chosen >= 0 ) {
		return fallbackSlots[chosen];
	}
	return requestedSlot;
}

static qboolean R_VectorTextEnsureAtlas( void ) {
	byte *rgba;
	char name[MAX_QPATH];
	image_t *img;
	qhandle_t sh;
	int i;
	const imgFlags_t flags = IMGFLAG_CLAMPTOEDGE | IMGFLAG_NO_COMPRESSION |
		IMGFLAG_NOLIGHTSCALE | IMGFLAG_NOSCALE;

	if ( vecState.textAtlasImage && vecState.textAtlasShader ) {
		return qtrue;
	}

	rgba = (byte *)ri.Malloc( VECTOR_TEXT_ATLAS_WIDTH * VECTOR_TEXT_ATLAS_HEIGHT * 4 );
	if ( !rgba ) return qfalse;
	for ( i = 0; i < VECTOR_TEXT_ATLAS_WIDTH * VECTOR_TEXT_ATLAS_HEIGHT; ++i ) {
		rgba[i * 4 + 0] = 255;
		rgba[i * 4 + 1] = 255;
		rgba[i * 4 + 2] = 255;
		rgba[i * 4 + 3] = 0;
	}

	if ( vecState.textAtlasGeneration == 0 ) {
		Q_strncpyz( name, "*vector_font_atlas", sizeof( name ) );
	} else {
		Com_sprintf( name, sizeof( name ), "*vector_font_atlas_%d", vecState.textAtlasGeneration );
	}
	img = R_CreateImage( name, NULL, rgba,
		VECTOR_TEXT_ATLAS_WIDTH, VECTOR_TEXT_ATLAS_HEIGHT, flags );
	ri.Free( rgba );
	if ( !img ) return qfalse;

	sh = RE_RegisterShaderFromImage( name, LIGHTMAP_2D, img, qfalse );
	if ( !sh ) return qfalse;

	vecState.textAtlasImage = img;
	vecState.textAtlasShader = sh;
	++vecState.textAtlasGeneration;
	vecState.textAtlasNextX = 0;
	vecState.textAtlasNextY = 0;
	vecState.textAtlasRowH = 0;
	vecState.numTextGlyphs = 0;
	return qtrue;
}

static const vectorGlyphSlot_t *R_VectorTextGetGlyph( int requestedSlot,
	uint32_t codepoint, int scaleTenths ) {
	int slotIndex = R_VectorTextResolveSlotForCodepoint( requestedSlot, codepoint, scaleTenths );
	const vectorGlyphSlot_t *existing = R_VectorTextFindCachedGlyph( slotIndex, codepoint, scaleTenths );
	int w = 0, h = 0, bx = 0, by = 0, glyphIdx = 0;
	float advX = 0.0f;
	static byte alphaScratch[512 * 512];
	int allocW, allocH;
	byte *tile;
	int y, x;
	vectorGlyphSlot_t *out;

	if ( existing ) {
		return existing;
	}
	if ( !R_VectorTextEnsureAtlas() ) {
		return NULL;
	}
	if ( !R_VectorFontRasterizeGlyph( slotIndex, codepoint, scaleTenths,
			alphaScratch, sizeof( alphaScratch ), &w, &h, &bx, &by, &advX, &glyphIdx ) ) {
		return NULL;
	}

	if ( w > 510 || h > 510 ) {
		w = 0;
		h = 0;
	}

	allocW = ( w > 0 ) ? ( w + 2 ) : 2;
	allocH = ( h > 0 ) ? ( h + 2 ) : 2;

	if ( vecState.textAtlasNextX + allocW > VECTOR_TEXT_ATLAS_WIDTH ) {
		vecState.textAtlasNextY += vecState.textAtlasRowH;
		vecState.textAtlasNextX = 0;
		vecState.textAtlasRowH = 0;
	}
	if ( vecState.textAtlasNextY + allocH > VECTOR_TEXT_ATLAS_HEIGHT ||
		vecState.numTextGlyphs >= VECTOR_TEXT_MAX_GLYPHS ) {
		R_IssuePendingRenderCommands();
		vecState.textAtlasNextX = 0;
		vecState.textAtlasNextY = 0;
		vecState.textAtlasRowH = 0;
		vecState.numTextGlyphs = 0;
	}

	if ( w > 0 && h > 0 ) {
		tile = (byte *)ri.Malloc( allocW * allocH * 4 );
		if ( !tile ) return NULL;
		for ( y = 0; y < allocH; ++y ) {
			for ( x = 0; x < allocW; ++x ) {
				int idx = ( y * allocW + x ) * 4;
				byte a = 0;
				if ( x >= 1 && x <= w && y >= 1 && y <= h ) {
					a = alphaScratch[( y - 1 ) * w + ( x - 1 )];
				}
				tile[idx + 0] = 255;
				tile[idx + 1] = 255;
				tile[idx + 2] = 255;
				tile[idx + 3] = a;
			}
		}
		R_VectorUploadAtlasSubRect( vecState.textAtlasImage, tile,
			vecState.textAtlasNextX, vecState.textAtlasNextY, allocW, allocH );
		ri.Free( tile );
	}

	out = &vecState.textGlyphs[vecState.numTextGlyphs++];
	out->codepoint = codepoint;
	out->slotIndex = (int16_t)slotIndex;
	out->scaleTenths = scaleTenths;
	out->width = (int16_t)w;
	out->height = (int16_t)h;
	out->bearingX = (int16_t)bx;
	out->bearingY = (int16_t)by;
	out->advanceX = advX;
	if ( w > 0 && h > 0 ) {
		out->u0 = (float)( vecState.textAtlasNextX + 1 ) / (float)VECTOR_TEXT_ATLAS_WIDTH;
		out->v0 = (float)( vecState.textAtlasNextY + 1 ) / (float)VECTOR_TEXT_ATLAS_HEIGHT;
		out->u1 = (float)( vecState.textAtlasNextX + 1 + w ) / (float)VECTOR_TEXT_ATLAS_WIDTH;
		out->v1 = (float)( vecState.textAtlasNextY + 1 + h ) / (float)VECTOR_TEXT_ATLAS_HEIGHT;
	} else {
		out->u0 = out->v0 = out->u1 = out->v1 = 0.0f;
	}

	vecState.textAtlasNextX += allocW;
	if ( allocH > vecState.textAtlasRowH ) {
		vecState.textAtlasRowH = allocH;
	}
	return out;
}

qboolean R_VectorTextTryGetMetrics( int fontHandle, float scale,
	float *outAscent, float *outDescent, float *outLineHeight ) {
	int slot, scaleTenths;
	if ( !R_VectorTextIsEnabled() || scale <= 0.0f ) {
		return qfalse;
	}
	slot = R_VectorTextMapHandle( fontHandle );
	if ( slot < 0 ) return qfalse;
	scaleTenths = QL_FontScaleTenths( scale );
	return R_VectorFontGetVertMetrics( slot, scaleTenths,
		outAscent, outDescent, outLineHeight ) ? qtrue : qfalse;
}

qboolean R_VectorTextTryMeasure( const char *text, const char *end, int fontHandle,
	float scale, int limit, float *bounds ) {
	int slot, scaleTenths;
	const char *cursor;
	float penX = 0.0f, minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;
	uint32_t prevCodepoint = 0;
	int prevSlot = -1;
	int remaining = limit;
	float ascent = 0.0f;

	if ( !R_VectorTextIsEnabled() || !text || scale <= 0.0f ) {
		return qfalse;
	}
	slot = R_VectorTextMapHandle( fontHandle );
	if ( slot < 0 ) return qfalse;
	scaleTenths = QL_FontScaleTenths( scale );
	if ( !end ) end = text + strlen( text );
	cursor = text;

	while ( cursor < end && remaining != 0 ) {
		int colorIdx = 0;
		int colorBytes = QL_FontColorEscape( cursor, end, &colorIdx );
		qlFontUtf8Result_t dec;
		const vectorGlyphSlot_t *g;
		if ( colorBytes ) {
			cursor += colorBytes;
			continue;
		}
		dec = QL_FontDecodeUtf8( cursor, end );
		if ( !dec.bytes ) break;
		cursor += dec.bytes;
		if ( remaining > 0 ) --remaining;

		g = R_VectorTextGetGlyph( slot, dec.codepoint, scaleTenths );
		if ( g ) {
			if ( prevCodepoint && prevSlot == g->slotIndex ) {
				penX += R_VectorFontGetKerning( g->slotIndex, prevCodepoint, dec.codepoint, scaleTenths );
			}
			if ( g->width > 0 && g->height > 0 ) {
				float x0 = floorf( penX + (float)g->bearingX + 0.5f );
				float y0 = floorf( -(float)g->bearingY + 0.5f );
				float x1 = x0 + (float)g->width;
				float y1 = y0 + (float)g->height;
				if ( x0 < minX ) minX = x0;
				if ( x1 > maxX ) maxX = x1;
				if ( y0 < minY ) minY = y0;
				if ( y1 > maxY ) maxY = y1;
			}
			penX += g->advanceX;
			if ( penX > maxX ) maxX = penX;
			prevCodepoint = dec.codepoint;
			prevSlot = g->slotIndex;
		}
	}

	R_VectorFontGetVertMetrics( slot, scaleTenths, &ascent, NULL, NULL );
	if ( bounds ) {
		bounds[0] = minX;
		bounds[1] = minY;
		bounds[2] = maxX;
		bounds[3] = maxY;
		bounds[4] = ascent;
	}
	return qtrue;
}

qboolean R_VectorTextTryDraw( int x, int y, const char *text, int fontHandle,
	float scale, int limit, float *maxX, qboolean forceColor ) {
	int slot, scaleTenths;
	const char *cursor;
	const char *end;
	float penX = (float)x;
	float baselineY = (float)y;
	uint32_t prevCodepoint = 0;
	int prevSlot = -1;
	int remaining = limit;

	if ( !R_VectorTextIsEnabled() || !text || scale <= 0.0f ) {
		return qfalse;
	}
	slot = R_VectorTextMapHandle( fontHandle );
	if ( slot < 0 ) return qfalse;
	scaleTenths = QL_FontScaleTenths( scale );
	end = text + strlen( text );
	cursor = text;

	while ( cursor < end && remaining != 0 ) {
		int colorIdx = 0;
		int colorBytes = QL_FontColorEscape( cursor, end, &colorIdx );
		qlFontUtf8Result_t dec;
		const vectorGlyphSlot_t *g;
		if ( colorBytes ) {
			if ( !forceColor ) {
				RE_SetColor( g_color_table[colorIdx] );
			}
			cursor += colorBytes;
			continue;
		}
		dec = QL_FontDecodeUtf8( cursor, end );
		if ( !dec.bytes ) break;
		cursor += dec.bytes;
		if ( remaining > 0 ) --remaining;

		g = R_VectorTextGetGlyph( slot, dec.codepoint, scaleTenths );
		if ( g ) {
			float oldX = penX;
			if ( prevCodepoint && prevSlot == g->slotIndex ) {
				penX += R_VectorFontGetKerning( g->slotIndex, prevCodepoint, dec.codepoint, scaleTenths );
			}
			if ( maxX && *maxX < penX + g->advanceX ) {
				*maxX = oldX;
				break;
			}
			if ( g->width > 0 && g->height > 0 && vecState.textAtlasShader ) {
				float gx = floorf( penX + (float)g->bearingX + 0.5f );
				float gy = floorf( baselineY - (float)g->bearingY + 0.5f );
				RE_StretchPic( gx, gy, (float)g->width, (float)g->height,
					g->u0, g->v0, g->u1, g->v1, vecState.textAtlasShader );
			}
			penX += g->advanceX;
			prevCodepoint = dec.codepoint;
			prevSlot = g->slotIndex;
		}
	}
	return qtrue;
}
