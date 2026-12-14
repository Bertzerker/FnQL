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

#ifndef TR_SVG_H
#define TR_SVG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	SVG_PAINT_NONE = 0,
	SVG_PAINT_COLOR = 1,
	SVG_PAINT_LINEAR_GRADIENT = 2,
	SVG_PAINT_RADIAL_GRADIENT = 3,
} svgPaintType_t;

typedef enum {
	SVG_FILL_NONZERO = 0,
	SVG_FILL_EVENODD = 1,
} svgFillRule_t;

typedef enum {
	SVG_CAP_BUTT = 0,
	SVG_CAP_ROUND = 1,
	SVG_CAP_SQUARE = 2,
} svgLineCap_t;

typedef enum {
	SVG_JOIN_MITER = 0,
	SVG_JOIN_ROUND = 1,
	SVG_JOIN_BEVEL = 2,
} svgLineJoin_t;

typedef enum {
	SVG_SPREAD_PAD = 0,
	SVG_SPREAD_REFLECT = 1,
	SVG_SPREAD_REPEAT = 2,
} svgSpreadMethod_t;

typedef struct {
	uint8_t r;
	uint8_t g;
	uint8_t b;
	uint8_t a;
} svgColor_t;

typedef struct {
	float offset;
	svgColor_t color;
} svgGradientStop_t;

typedef struct {
	char id[64];
	svgPaintType_t type;
	float x1, y1, x2, y2;
	float cx, cy, r, fx, fy;
	float xform[6];
	int objectBoundingBox;
	svgSpreadMethod_t spread;
	svgGradientStop_t *stops;
	int numStops;
	int capStops;
} svgGradient_t;

typedef struct {
	svgPaintType_t type;
	svgColor_t color;
	int gradientIndex;
} svgPaint_t;

typedef struct {
	float *pts; /* 2 floats per point: 1 initial + 3*numSegs (cp1, cp2, end). */
	int numPts;
	int capPts;
	int closed;
} svgSubpath_t;

typedef struct {
	svgPaint_t fill;
	svgPaint_t stroke;
	char fillUrl[64];
	char strokeUrl[64];
	float opacity;
	float fillOpacity;
	float strokeOpacity;
	float strokeWidth;
	float strokeMiterlimit;
	svgLineCap_t strokeLinecap;
	svgLineJoin_t strokeLinejoin;
	svgFillRule_t fillRule;
	float xform[6];
	float bounds[4]; /* minx, miny, maxx, maxy in document coordinates */
	int visible;
	svgSubpath_t *paths;
	int numPaths;
	int capPaths;
} svgShape_t;

typedef struct {
	float width;
	float height;
	float viewMinX;
	float viewMinY;
	float viewWidth;
	float viewHeight;
	int hasViewBox;
	int preserveAspectNone;
	svgShape_t *shapes;
	int numShapes;
	int capShapes;
	svgGradient_t *gradients;
	int numGradients;
	int capGradients;
} svgDocument_t;

/*
 * Parse an SVG document from memory (does not need to be NUL-terminated).
 * Returns NULL on parse error or invalid/empty SVG.
 */
svgDocument_t *R_SVGParse( const char *data, int dataLength );

/* Read the root viewport using the same units and clamping as a full parse. */
int R_SVGReadDimensions( const char *data, int dataLength, int defaultSize, int maxDim,
	int *width, int *height );

/* Free an svgDocument_t returned by R_SVGParse. */
void R_SVGFree( svgDocument_t *doc );

/*
 * Return intrinsic SVG dimensions clamped to [1, maxDim]. Falls back to
 * defaultSize when neither width/height nor viewBox specifies a positive size.
 */
void R_SVGGetDimensions( const svgDocument_t *doc, int defaultSize, int maxDim,
	int *outWidth, int *outHeight );

/*
 * Rasterize an SVG document into caller-provided straight RGBA8 memory.
 * rgbaOut must have size >= strideBytes * height. When strideBytes <= 0,
 * tightly packed width * 4 is used.
 */
int R_SVGRasterize( const svgDocument_t *doc, int width, int height,
	uint8_t *rgbaOut, int strideBytes );

#ifdef __cplusplus
}
#endif

#endif /* TR_SVG_H */
