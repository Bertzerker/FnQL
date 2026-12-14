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

#ifndef TR_VECTOR_H
#define TR_VECTOR_H

#include "../qcommon/q_shared.h"

#ifdef __cplusplus
extern "C" {
#endif

struct image_s;
struct shader_s;

extern cvar_t *r_vectorGraphics;
extern cvar_t *r_vectorHud;
extern cvar_t *r_vectorCrosshair;
extern cvar_t *r_vectorMaxSize;
extern cvar_t *r_vectorText;
extern cvar_t *r_vectorFontNormal;
extern cvar_t *r_vectorFontSans;
extern cvar_t *r_vectorFontMono;

void R_InitVector( void );
/* Validate the exact bytes that the decoder will consume, even when an
 * earlier registration already checked this source and resolution. */
qboolean R_VectorCheckCachedPNGTag( const byte *data, int len,
	int expectW, int expectH, const char *expectTag );
void R_LoadTaggedPNG( const char *name, byte **pic, int *width, int *height,
	int expectW, int expectH, const char *expectTag );
/* AfterLive validates PNGs after video setup and freezes their dimensions
 * after asset registration. R_InitVector reopens on map/video restart. */
void R_PrepareVectorPNGs( void );
void R_EndVectorRegistration( void );
/* Optional CPU timings during registration. Never waits for GPU completion. */
int64_t R_VectorPNGProfileStart( const char *name );
void R_VectorPNGProfileImage( const char *renderer, const char *name, int64_t start, int64_t uploadUs );
void R_ShutdownVector( void );
void R_VectorResetAtlas( void );

/* Vector scaled text dispatch (used by tr_font_stash.c when r_vectorText is active). */
qboolean R_VectorTextTryGetMetrics( int fontHandle, float scale,
	float *outAscent, float *outDescent, float *outLineHeight );
qboolean R_VectorTextTryMeasure( const char *text, const char *end, int fontHandle,
	float scale, int limit, float *bounds );
qboolean R_VectorTextTryDraw( int x, int y, const char *text, int fontHandle,
	float scale, int limit, float *maxX, qboolean forceColor );

/* Standard image loader entry for .svg assets. */
void R_LoadSVG( const char *name, unsigned char **pic, int *width, int *height );

/*
 * Check if a vector (.svg) asset exists for `name` (stripping any extension
 * and appending .svg). When found, parses the SVG, rasterizes an initial
 * fallback RGBA buffer, and returns its asset id (>= 0); otherwise -1.
 */
int R_VectorTryLoadImage( const char *name, unsigned char **pic, int *width, int *height );

/*
 * Resolution-aware SVG/PNG loader for R_FindImageFile:
 * - 3D-space SVGs (flags, sprites, simple items / IMGFLAG_MIPMAP) always
 *   convert to a high-quality resolution-scaled RGBA PNG cached on disk.
 * - Crosshairs and 2D HUD/UI follow r_vectorCrosshair / r_vectorHud (0 = Off,
 *   1 = Live Vector SVG, 2 = Converted High-Res PNG).
 * - If fallbackOnly is qtrue, converts an SVG -> PNG only as a fallback when
 *   no raster bitmap (.png/.tga/.jpg) exists on disk.
 * Returns qtrue when *pic was populated; *outAssetId is >= 0 only when live
 * 2D vector scaling (*vector_atlas) should be used for StretchPic draws.
 */
qboolean R_VectorTryLoadImageEx( const char *name, int flags, qboolean fallbackOnly,
	unsigned char **pic, int *width, int *height, int *outAssetId );

/*
 * Return renderer image upload flags adjusted for vector-derived assets
 * (crosshairs stay uncompressed, unscaled, lightscale-free, and clamped).
 */
int R_VectorAdjustImageFlags( const char *name, int flags );

/*
 * Alpha-weighted RGBA mipmap generator shared across renderers so transparent
 * borders do not darken thin anti-aliased strokes across mip levels.
 */
void R_VectorMipMapRGBA( unsigned char *out, unsigned char *in,
	int width, int height, qboolean simple );

/*
 * Resolve a 2D vector draw at exact target pixel dimensions (drawW, drawH).
 * Returns qtrue and outputs the atlas shader and adjusted UVs when `shader`
 * is backed by a vector asset and dynamic vector scaling is enabled.
 */
qboolean R_VectorResolveStretchPic( struct shader_s *shader,
	float drawW, float drawH,
	float s1, float t1, float s2, float t2,
	struct shader_s **outShader,
	float *outS1, float *outT1, float *outS2, float *outT2 );

/*
 * Resolve a 3D world-space sprite (RT_SPRITE) at its projected pixel size.
 * Returns qtrue and outputs a depth-tested atlas shader and atlas UVs when
 * `shader` is backed by a vector asset and dynamic vector scaling is enabled.
 */
qboolean R_VectorResolveSprite( struct shader_s *shader,
	float worldRadius, float viewDist,
	qboolean isOrthographic, float projScaleX, float projScaleY,
	int viewportW, int viewportH,
	struct shader_s **outShader,
	float *outS1, float *outT1, float *outS2, float *outT2,
	int *outRasterSize );

#ifdef __cplusplus
}
#endif

#endif /* TR_VECTOR_H */
