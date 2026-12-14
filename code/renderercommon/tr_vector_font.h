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

#ifndef TR_VECTOR_FONT_H
#define TR_VECTOR_FONT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	R_VFONT_SLOT_NORMAL = 0,
	R_VFONT_SLOT_SANS = 1,
	R_VFONT_SLOT_MONO = 2,
	R_VFONT_SLOT_FALLBACK = 3,
	R_VFONT_SLOT_WIN_FALLBACK = 4,
	R_VFONT_SLOT_COUNT = 5
} rVectorFontSlot_t;

typedef enum {
	R_VTEXT_ANCHOR_START = 0,
	R_VTEXT_ANCHOR_MIDDLE = 1,
	R_VTEXT_ANCHOR_END = 2
} rVectorTextAnchor_t;

typedef enum {
	R_VTEXT_BASE_ALPHABETIC = 0,
	R_VTEXT_BASE_MIDDLE = 1,
	R_VTEXT_BASE_CENTRAL = 2,
	R_VTEXT_BASE_HANGING = 3,
	R_VTEXT_BASE_TEXT_TOP = 4,
	R_VTEXT_BASE_TEXT_BOTTOM = 5
} rVectorTextBaseline_t;

typedef struct {
	char fontFamily[128];
	float fontSize;
	int fontWeight;
	int fontStyleItalic;
	float letterSpacing;
	rVectorTextAnchor_t textAnchor;
	rVectorTextBaseline_t baseline;
} rVectorTextStyle_t;

typedef struct {
	void ( *moveTo )( void *userPtr, float x, float y );
	void ( *lineTo )( void *userPtr, float x, float y );
	void ( *quadTo )( void *userPtr, float cx, float cy, float x, float y );
	void ( *cubicTo )( void *userPtr, float c1x, float c1y, float c2x, float c2y, float x, float y );
	void ( *closePath )( void *userPtr );
	void *userPtr;
} rVectorOutlineSink_t;

typedef int ( *rVectorFileReadFn_t )( const char *path, uint8_t **outData, int *outSize );
typedef void ( *rVectorFileFreeFn_t )( uint8_t *data );

/* Returns non-zero if memory begins with the WOFF 1.0 magic signature ('wOFF'). */
int R_VectorFontIsWOFF( const uint8_t *data, int dataSize );

/*
 * Unpacks a WOFF 1.0 font container (.woff, containing either TTF or CFF/OTF
 * tables) into a raw SFNT buffer allocated via malloc(). Uses qcommon puff()
 * for zlib-compressed tables. Caller frees *outSfntData with free().
 */
int R_VectorFontUnpackWOFF( const uint8_t *woffData, int woffSize,
	uint8_t **outSfntData, int *outSfntSize );

/* Lifecycle & face management (safe for both standalone tests and renderer). */
int R_VectorFontInit( void );
void R_VectorFontShutdown( void );
void R_VectorFontClearFaces( void );
void R_VectorFontSetFileLoader( rVectorFileReadFn_t readFn, rVectorFileFreeFn_t freeFn );

/*
 * Registers a memory font (.ttf, .otf, .ttc, or .woff) under a family tag
 * ("normal", "sans", "mono", "fallback", "win-fallback", or custom name).
 * Copies bytes internally (and unpacks WOFF1 automatically) so caller buffer
 * need not persist. Returns registered slot index >= 0 or -1 on error.
 */
int R_VectorFontRegisterMemory( const char *familyTag, int bold,
	const uint8_t *data, int size );
int R_VectorFontLoadFromPath( const char *familyTag, int bold, const char *path );
int R_VectorFontHasSlot( int slotIndex );

/* Outline metrics & SVG <text> path decomposition (requires BUILD_FREETYPE). */
int R_VectorFontMeasureSvgRun( const char *utf8Text, const rVectorTextStyle_t *style,
	float *outAdvance, float *outAscent, float *outDescent );
int R_VectorFontDecomposeSvgRun( const char *utf8Text, const rVectorTextStyle_t *style,
	float originX, float originY, const rVectorOutlineSink_t *sink, float *outNextX );

/* Direct analytical FreeType glyph rasterizer & metrics for scaled UI/HUD text. */
int R_VectorFontGetVertMetrics( int slotIndex, int scaleTenths,
	float *outAscent, float *outDescent, float *outLineHeight );
int R_VectorFontHasCodepoint( int slotIndex, uint32_t codepoint );
float R_VectorFontGetKerning( int slotIndex, uint32_t prevCodepoint,
	uint32_t codepoint, int scaleTenths );
int R_VectorFontMeasureGlyphAdvance( int slotIndex, uint32_t codepoint,
	int scaleTenths, float *outAdvanceX );

/*
 * Rasterizes a glyph using FreeType analytical outline coverage (256-level AA).
 * Caller supplies alphaBuf of capacity >= bufSize; returns 1 on success
 * (even for empty-outline whitespace glyphs with *outWidth == 0).
 */
int R_VectorFontRasterizeGlyph( int slotIndex, uint32_t codepoint, int scaleTenths,
	uint8_t *alphaBuf, int bufSize, int *outWidth, int *outHeight,
	int *outBearingX, int *outBearingY, float *outAdvanceX, int *outGlyphIndex );

#ifdef __cplusplus
}
#endif

#endif /* TR_VECTOR_FONT_H */
