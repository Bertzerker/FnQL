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

#include "tr_svg.h"
#include "tr_vector_font.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SVG_PI
#define SVG_PI 3.14159265358979323846
#endif

/* Cubic Bezier approximation constant for 90-degree circular arcs. */
#define SVG_KAPPA90 0.5522847493f

#define SVG_MAX_ATTRIB_STACK 64
#define SVG_MAX_SCANLINE_SUB 16
#define SVG_MAX_FLATTEN_DEPTH 10

typedef struct {
	char id[64];
	char href[64];
	svgPaintType_t type;
	float x1, y1, x2, y2;
	float cx, cy, r, fx, fy;
	float xform[6];
	int objectBoundingBox;
	svgSpreadMethod_t spread;
	int hasX1, hasY1, hasX2, hasY2;
	int hasCx, hasCy, hasR, hasFx, hasFy;
	int hasSpread, hasUnits, hasXform;
	svgGradientStop_t *stops;
	int numStops;
	int capStops;
} svgGradientDef_t;

typedef struct {
	svgColor_t fillColor;
	svgColor_t strokeColor;
	svgColor_t currentColor;
	char fillUrl[64];
	char strokeUrl[64];
	int hasFill;
	int fillNone;
	int hasStroke;
	int strokeNone;
	float opacity;
	float fillOpacity;
	float strokeOpacity;
	float strokeWidth;
	float strokeMiterlimit;
	svgLineCap_t strokeLinecap;
	svgLineJoin_t strokeLinejoin;
	svgFillRule_t fillRule;
	float xform[6];
	int visible;
	rVectorTextStyle_t textStyle;
} svgAttrib_t;

typedef struct {
	char unicode[8];
	float horizAdvX;
	char *pathData;
} svgEmbeddedGlyph_t;

typedef struct {
	svgDocument_t *doc;
	svgAttrib_t stack[SVG_MAX_ATTRIB_STACK];
	int stackDepth;
	svgGradientDef_t *gradDefs;
	int numGradDefs;
	int capGradDefs;
	int activeGradIdx;
	int defsDepth;
	int textDepth;
	float textPenX;
	float textPenY;
	int textSpanHasExplicitX;
	int textSpanJustStarted;
	float svgFontDefaultAdvX;
	float svgFontUnitsPerEm;
	svgEmbeddedGlyph_t *svgFontGlyphs;
	int numSvgFontGlyphs;
	int capSvgFontGlyphs;
} svgParser_t;

/* ------------------------------------------------------------------------- */
/* Math & small helpers                                                      */
/* ------------------------------------------------------------------------- */

static int svgStricmp( const char *a, const char *b ) {
	while ( *a && *b ) {
		int ca = tolower( (unsigned char)*a );
		int cb = tolower( (unsigned char)*b );
		if ( ca != cb ) return ca - cb;
		++a;
		++b;
	}
	return tolower( (unsigned char)*a ) - tolower( (unsigned char)*b );
}

static int svgStrnicmp( const char *a, const char *b, size_t n ) {
	size_t i;
	for ( i = 0; i < n; ++i ) {
		int ca = tolower( (unsigned char)a[i] );
		int cb = tolower( (unsigned char)b[i] );
		if ( ca != cb ) return ca - cb;
		if ( ca == 0 ) return 0;
	}
	return 0;
}

static void svgCopyStr( char *dst, size_t dstSize, const char *src ) {
	size_t len;
	if ( !dst || dstSize == 0 ) return;
	if ( !src ) {
		dst[0] = '\0';
		return;
	}
	len = strlen( src );
	if ( len >= dstSize ) len = dstSize - 1;
	memcpy( dst, src, len );
	dst[len] = '\0';
}

static float svgClampf( float v, float lo, float hi ) {
	return v < lo ? lo : ( v > hi ? hi : v );
}

static uint8_t svgClampU8( float v ) {
	if ( v <= 0.0f ) return 0;
	if ( v >= 255.0f ) return 255;
	return (uint8_t)( v + 0.5f );
}

static void svgXformIdentity( float *t ) {
	t[0] = 1.0f; t[1] = 0.0f;
	t[2] = 0.0f; t[3] = 1.0f;
	t[4] = 0.0f; t[5] = 0.0f;
}

static void svgXformMultiply( float *t, const float *s ) {
	float t0 = t[0] * s[0] + t[1] * s[2];
	float t2 = t[2] * s[0] + t[3] * s[2];
	float t4 = t[4] * s[0] + t[5] * s[2] + s[4];
	t[1] = t[0] * s[1] + t[1] * s[3];
	t[3] = t[2] * s[1] + t[3] * s[3];
	t[5] = t[4] * s[1] + t[5] * s[3] + s[5];
	t[0] = t0;
	t[2] = t2;
	t[4] = t4;
}

static void svgXformPremultiply( float *t, const float *s ) {
	float tmp[6];
	memcpy( tmp, s, sizeof( tmp ) );
	svgXformMultiply( tmp, t );
	memcpy( t, tmp, sizeof( tmp ) );
}

static int svgXformInverse( float *inv, const float *t ) {
	double det = (double)t[0] * t[3] - (double)t[2] * t[1];
	double invdet;
	if ( det > -1e-12 && det < 1e-12 ) {
		svgXformIdentity( inv );
		return 0;
	}
	invdet = 1.0 / det;
	inv[0] = (float)( (double)t[3] * invdet );
	inv[2] = (float)( -(double)t[2] * invdet );
	inv[4] = (float)( ( (double)t[2] * t[5] - (double)t[3] * t[4] ) * invdet );
	inv[1] = (float)( -(double)t[1] * invdet );
	inv[3] = (float)( (double)t[0] * invdet );
	inv[5] = (float)( ( (double)t[1] * t[4] - (double)t[0] * t[5] ) * invdet );
	return 1;
}

static void svgXformPoint( float *dx, float *dy, float sx, float sy, const float *t ) {
	*dx = sx * t[0] + sy * t[2] + t[4];
	*dy = sx * t[1] + sy * t[3] + t[5];
}

static const char *svgSkipWS( const char *p ) {
	while ( p && *p && isspace( (unsigned char)*p ) ) ++p;
	return p;
}

static const char *svgSkipCommaWS( const char *p ) {
	p = svgSkipWS( p );
	if ( p && *p == ',' ) {
		++p;
		p = svgSkipWS( p );
	}
	return p;
}

static int svgParseNumber( const char **cursor, float *outVal ) {
	const char *p = svgSkipCommaWS( *cursor );
	char *end = NULL;
	double v;
	if ( !p || !*p ) return 0;
	v = strtod( p, &end );
	if ( end == p ) return 0;
	*outVal = (float)v;
	*cursor = end;
	return 1;
}

static float svgParseLength( const char *str, float refSize, int *ok ) {
	char *end = NULL;
	double v;
	const char *p = svgSkipWS( str );
	if ( ok ) *ok = 0;
	if ( !p || !*p ) return 0.0f;
	v = strtod( p, &end );
	if ( end == p ) return 0.0f;
	if ( ok ) *ok = 1;
	p = svgSkipWS( end );
	if ( *p == '%' ) {
		return (float)( v * 0.01 * (double)refSize );
	}
	if ( svgStrnicmp( p, "pt", 2 ) == 0 ) {
		return (float)( v * 1.25 );
	}
	if ( svgStrnicmp( p, "pc", 2 ) == 0 ) {
		return (float)( v * 15.0 );
	}
	if ( svgStrnicmp( p, "mm", 2 ) == 0 ) {
		return (float)( v * 3.543307 );
	}
	if ( svgStrnicmp( p, "cm", 2 ) == 0 ) {
		return (float)( v * 35.43307 );
	}
	if ( svgStrnicmp( p, "in", 2 ) == 0 ) {
		return (float)( v * 90.0 );
	}
	return (float)v;
}

static int svgHexDigit( char c ) {
	if ( c >= '0' && c <= '9' ) return c - '0';
	if ( c >= 'a' && c <= 'f' ) return c - 'a' + 10;
	if ( c >= 'A' && c <= 'F' ) return c - 'A' + 10;
	return -1;
}

typedef struct {
	const char *name;
	uint8_t r, g, b, a;
} svgNamedColor_t;

static const svgNamedColor_t svgNamedColors[] = {
	{ "black", 0, 0, 0, 255 },
	{ "white", 255, 255, 255, 255 },
	{ "red", 255, 0, 0, 255 },
	{ "lime", 0, 255, 0, 255 },
	{ "green", 0, 128, 0, 255 },
	{ "blue", 0, 0, 255, 255 },
	{ "yellow", 255, 255, 0, 255 },
	{ "cyan", 0, 255, 255, 255 },
	{ "aqua", 0, 255, 255, 255 },
	{ "magenta", 255, 0, 255, 255 },
	{ "fuchsia", 255, 0, 255, 255 },
	{ "gray", 128, 128, 128, 255 },
	{ "grey", 128, 128, 128, 255 },
	{ "silver", 192, 192, 192, 255 },
	{ "maroon", 128, 0, 0, 255 },
	{ "olive", 128, 128, 0, 255 },
	{ "navy", 0, 0, 128, 255 },
	{ "teal", 0, 128, 128, 255 },
	{ "purple", 128, 0, 128, 255 },
	{ "orange", 255, 165, 0, 255 },
	{ "gold", 255, 215, 0, 255 },
	{ "transparent", 0, 0, 0, 0 },
};

static int svgParseColor( const char *str, svgColor_t currentColor, svgColor_t *outColor ) {
	const char *p = svgSkipWS( str );
	size_t i;
	if ( !p || !*p ) return 0;

	if ( svgStricmp( p, "currentColor" ) == 0 ) {
		*outColor = currentColor;
		return 1;
	}

	if ( *p == '#' ) {
		int digits[8];
		int count = 0;
		++p;
		while ( count < 8 && isxdigit( (unsigned char)p[count] ) ) {
			digits[count] = svgHexDigit( p[count] );
			++count;
		}
		if ( count == 3 || count == 4 ) {
			outColor->r = (uint8_t)( digits[0] * 17 );
			outColor->g = (uint8_t)( digits[1] * 17 );
			outColor->b = (uint8_t)( digits[2] * 17 );
			outColor->a = ( count == 4 ) ? (uint8_t)( digits[3] * 17 ) : 255;
			return 1;
		}
		if ( count == 6 || count == 8 ) {
			outColor->r = (uint8_t)( ( digits[0] << 4 ) | digits[1] );
			outColor->g = (uint8_t)( ( digits[2] << 4 ) | digits[3] );
			outColor->b = (uint8_t)( ( digits[4] << 4 ) | digits[5] );
			outColor->a = ( count == 8 ) ? (uint8_t)( ( digits[6] << 4 ) | digits[7] ) : 255;
			return 1;
		}
		return 0;
	}

	if ( svgStrnicmp( p, "rgba(", 5 ) == 0 || svgStrnicmp( p, "rgb(", 4 ) == 0 ) {
		int hasAlpha = ( p[3] == 'a' || p[3] == 'A' );
		const char *cur = strchr( p, '(' );
		float vals[4] = { 0, 0, 0, 1 };
		int count = hasAlpha ? 4 : 3;
		int idx;
		if ( !cur ) return 0;
		++cur;
		for ( idx = 0; idx < count; ++idx ) {
			float v = 0.0f;
			cur = svgSkipCommaWS( cur );
			if ( !svgParseNumber( &cur, &v ) ) return 0;
			cur = svgSkipWS( cur );
			if ( *cur == '%' ) {
				++cur;
				v = ( idx < 3 ) ? ( v * 2.55f ) : ( v * 0.01f );
			}
			vals[idx] = v;
		}
		outColor->r = svgClampU8( vals[0] );
		outColor->g = svgClampU8( vals[1] );
		outColor->b = svgClampU8( vals[2] );
		outColor->a = hasAlpha ? svgClampU8( vals[3] * 255.0f ) : 255;
		return 1;
	}

	for ( i = 0; i < sizeof( svgNamedColors ) / sizeof( svgNamedColors[0] ); ++i ) {
		if ( svgStricmp( p, svgNamedColors[i].name ) == 0 ) {
			outColor->r = svgNamedColors[i].r;
			outColor->g = svgNamedColors[i].g;
			outColor->b = svgNamedColors[i].b;
			outColor->a = svgNamedColors[i].a;
			return 1;
		}
	}
	return 0;
}

static int svgParseUrlRef( const char *str, char *outId, size_t outSize ) {
	const char *p = svgSkipWS( str );
	const char *hash;
	size_t len = 0;
	if ( !p || svgStrnicmp( p, "url(", 4 ) != 0 ) return 0;
	p += 4;
	hash = strchr( p, '#' );
	if ( !hash ) return 0;
	++hash;
	while ( hash[len] && hash[len] != ')' && hash[len] != '\'' &&
			hash[len] != '"' && !isspace( (unsigned char)hash[len] ) ) {
		++len;
	}
	if ( len == 0 ) return 0;
	if ( len >= outSize ) len = outSize - 1;
	memcpy( outId, hash, len );
	outId[len] = '\0';
	return 1;
}

static void svgParseTransform( const char *str, float *xform ) {
	const char *p = str;
	float m[6];
	svgXformIdentity( xform );
	while ( p && *p ) {
		const char *lp;
		float args[6];
		int nargs = 0;
		p = svgSkipWS( p );
		if ( !*p ) break;
		lp = strchr( p, '(' );
		if ( !lp ) break;

		{
			const char *cur = lp + 1;
			while ( nargs < 6 ) {
				const char *next = svgSkipCommaWS( cur );
				if ( *next == ')' || !*next ) {
					cur = next;
					break;
				}
				if ( !svgParseNumber( &cur, &args[nargs] ) ) break;
				++nargs;
			}
			while ( *cur && *cur != ')' ) ++cur;
			if ( *cur == ')' ) ++cur;

			svgXformIdentity( m );
			if ( svgStrnicmp( p, "matrix", 6 ) == 0 && nargs == 6 ) {
				memcpy( m, args, sizeof( m ) );
			} else if ( svgStrnicmp( p, "translate", 9 ) == 0 && nargs >= 1 ) {
				m[4] = args[0];
				m[5] = ( nargs >= 2 ) ? args[1] : 0.0f;
			} else if ( svgStrnicmp( p, "scale", 5 ) == 0 && nargs >= 1 ) {
				m[0] = args[0];
				m[3] = ( nargs >= 2 ) ? args[1] : args[0];
			} else if ( svgStrnicmp( p, "rotate", 6 ) == 0 && nargs >= 1 ) {
				double rad = (double)args[0] * ( SVG_PI / 180.0 );
				float cs = (float)cos( rad );
				float sn = (float)sin( rad );
				if ( nargs == 3 ) {
					float t1[6], t2[6];
					svgXformIdentity( t1 );
					t1[4] = -args[1]; t1[5] = -args[2];
					svgXformIdentity( t2 );
					t2[0] = cs; t2[1] = sn; t2[2] = -sn; t2[3] = cs;
					svgXformMultiply( m, t1 );
					svgXformMultiply( m, t2 );
					svgXformIdentity( t1 );
					t1[4] = args[1]; t1[5] = args[2];
					svgXformMultiply( m, t1 );
				} else {
					m[0] = cs; m[1] = sn; m[2] = -sn; m[3] = cs;
				}
			} else if ( svgStrnicmp( p, "skewX", 5 ) == 0 && nargs >= 1 ) {
				m[2] = (float)tan( (double)args[0] * ( SVG_PI / 180.0 ) );
			} else if ( svgStrnicmp( p, "skewY", 5 ) == 0 && nargs >= 1 ) {
				m[1] = (float)tan( (double)args[0] * ( SVG_PI / 180.0 ) );
			}
			svgXformPremultiply( xform, m );
			p = cur;
		}
	}
}

/* ------------------------------------------------------------------------- */
/* Subpath & Shape Builders                                                  */
/* ------------------------------------------------------------------------- */

static int svgSubpathEnsure( svgSubpath_t *sp, int extraPts ) {
	int needed = sp->numPts + extraPts;
	float *newPts;
	int newCap;
	if ( needed <= sp->capPts ) return 1;
	newCap = sp->capPts ? sp->capPts * 2 : 16;
	while ( newCap < needed ) newCap *= 2;
	newPts = (float *)realloc( sp->pts, (size_t)newCap * 2u * sizeof( float ) );
	if ( !newPts ) return 0;
	sp->pts = newPts;
	sp->capPts = newCap;
	return 1;
}

static svgSubpath_t *svgShapeAddSubpath( svgShape_t *shape ) {
	svgSubpath_t *sp;
	if ( shape->numPaths >= shape->capPaths ) {
		int newCap = shape->capPaths ? shape->capPaths * 2 : 4;
		svgSubpath_t *newArr = (svgSubpath_t *)realloc( shape->paths, (size_t)newCap * sizeof( svgSubpath_t ) );
		if ( !newArr ) return NULL;
		shape->paths = newArr;
		shape->capPaths = newCap;
	}
	sp = &shape->paths[shape->numPaths++];
	memset( sp, 0, sizeof( *sp ) );
	return sp;
}

static void svgSubpathMoveTo( svgSubpath_t *sp, float x, float y ) {
	if ( !svgSubpathEnsure( sp, 1 ) ) return;
	sp->pts[0] = x;
	sp->pts[1] = y;
	sp->numPts = 1;
}

static void svgSubpathCubicTo( svgSubpath_t *sp, float cx1, float cy1,
	float cx2, float cy2, float x, float y ) {
	int idx;
	if ( sp->numPts <= 0 ) {
		svgSubpathMoveTo( sp, x, y );
		return;
	}
	if ( !svgSubpathEnsure( sp, 3 ) ) return;
	idx = sp->numPts * 2;
	sp->pts[idx + 0] = cx1;
	sp->pts[idx + 1] = cy1;
	sp->pts[idx + 2] = cx2;
	sp->pts[idx + 3] = cy2;
	sp->pts[idx + 4] = x;
	sp->pts[idx + 5] = y;
	sp->numPts += 3;
}

static void svgSubpathLineTo( svgSubpath_t *sp, float x, float y ) {
	float x0, y0;
	if ( sp->numPts <= 0 ) {
		svgSubpathMoveTo( sp, x, y );
		return;
	}
	x0 = sp->pts[( sp->numPts - 1 ) * 2 + 0];
	y0 = sp->pts[( sp->numPts - 1 ) * 2 + 1];
	svgSubpathCubicTo( sp,
		x0 + ( x - x0 ) / 3.0f, y0 + ( y - y0 ) / 3.0f,
		x0 + 2.0f * ( x - x0 ) / 3.0f, y0 + 2.0f * ( y - y0 ) / 3.0f,
		x, y );
}

static void svgSubpathQuadTo( svgSubpath_t *sp, float qx, float qy, float x, float y ) {
	float x0, y0;
	if ( sp->numPts <= 0 ) {
		svgSubpathMoveTo( sp, x, y );
		return;
	}
	x0 = sp->pts[( sp->numPts - 1 ) * 2 + 0];
	y0 = sp->pts[( sp->numPts - 1 ) * 2 + 1];
	svgSubpathCubicTo( sp,
		x0 + ( 2.0f / 3.0f ) * ( qx - x0 ), y0 + ( 2.0f / 3.0f ) * ( qy - y0 ),
		x + ( 2.0f / 3.0f ) * ( qx - x ), y + ( 2.0f / 3.0f ) * ( qy - y ),
		x, y );
}

static double svgVecAngle( double ux, double uy, double vx, double vy ) {
	double dot = ux * vx + uy * vy;
	double len = sqrt( ( ux * ux + uy * uy ) * ( vx * vx + vy * vy ) );
	double ang;
	if ( len < 1e-12 ) return 0.0;
	ang = acos( fmax( -1.0, fmin( 1.0, dot / len ) ) );
	if ( ux * vy - uy * vx < 0.0 ) ang = -ang;
	return ang;
}

static void svgSubpathArcTo( svgSubpath_t *sp, float rxIn, float ryIn,
	float xAxisRotationDeg, int largeArcFlag, int sweepFlag, float x, float y ) {
	double x1, y1, x2, y2, dx2, dy2;
	double phi, cosPhi, sinPhi;
	double x1p, y1p, rx, ry, lambda;
	double rx2, ry2, x1p2, y1p2, num, den, sq, coef, cxp, cyp;
	double cx, cy, ux, uy, vx, vy, theta1, dtheta;
	int segs, i;
	double prevX, prevY, prevDx, prevDy;

	if ( sp->numPts <= 0 ) {
		svgSubpathMoveTo( sp, x, y );
		return;
	}
	x1 = sp->pts[( sp->numPts - 1 ) * 2 + 0];
	y1 = sp->pts[( sp->numPts - 1 ) * 2 + 1];
	x2 = x;
	y2 = y;

	if ( fabs( x1 - x2 ) < 1e-6 && fabs( y1 - y2 ) < 1e-6 ) {
		return;
	}
	rx = fabs( (double)rxIn );
	ry = fabs( (double)ryIn );
	if ( rx < 1e-6 || ry < 1e-6 ) {
		svgSubpathLineTo( sp, x, y );
		return;
	}

	phi = (double)xAxisRotationDeg * ( SVG_PI / 180.0 );
	cosPhi = cos( phi );
	sinPhi = sin( phi );

	dx2 = ( x1 - x2 ) * 0.5;
	dy2 = ( y1 - y2 ) * 0.5;
	x1p = cosPhi * dx2 + sinPhi * dy2;
	y1p = -sinPhi * dx2 + cosPhi * dy2;

	rx2 = rx * rx;
	ry2 = ry * ry;
	x1p2 = x1p * x1p;
	y1p2 = y1p * y1p;
	lambda = x1p2 / rx2 + y1p2 / ry2;
	if ( lambda > 1.0 ) {
		double s = sqrt( lambda );
		rx *= s;
		ry *= s;
		rx2 = rx * rx;
		ry2 = ry * ry;
	}

	num = fmax( 0.0, rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2 );
	den = rx2 * y1p2 + ry2 * x1p2;
	sq = ( den > 1e-12 ) ? sqrt( num / den ) : 0.0;
	coef = ( largeArcFlag == sweepFlag ) ? -sq : sq;
	cxp = coef * ( ( rx * y1p ) / ry );
	cyp = coef * ( -( ry * x1p ) / rx );

	cx = cosPhi * cxp - sinPhi * cyp + ( x1 + x2 ) * 0.5;
	cy = sinPhi * cxp + cosPhi * cyp + ( y1 + y2 ) * 0.5;

	ux = ( x1p - cxp ) / rx;
	uy = ( y1p - cyp ) / ry;
	vx = ( -x1p - cxp ) / rx;
	vy = ( -y1p - cyp ) / ry;

	theta1 = svgVecAngle( 1.0, 0.0, ux, uy );
	dtheta = svgVecAngle( ux, uy, vx, vy );
	if ( !sweepFlag && dtheta > 0.0 ) dtheta -= 2.0 * SVG_PI;
	if ( sweepFlag && dtheta < 0.0 ) dtheta += 2.0 * SVG_PI;

	segs = (int)ceil( fabs( dtheta ) / ( SVG_PI * 0.5 ) );
	if ( segs < 1 ) segs = 1;

	prevX = x1;
	prevY = y1;
	{
		double sinT = sin( theta1 );
		double cosT = cos( theta1 );
		prevDx = ( -cosPhi * rx * sinT - sinPhi * ry * cosT );
		prevDy = ( -sinPhi * rx * sinT + cosPhi * ry * cosT );
	}

	for ( i = 1; i <= segs; ++i ) {
		double t = theta1 + dtheta * ( (double)i / (double)segs );
		double sinT = sin( t );
		double cosT = cos( t );
		double ex = cx + cosPhi * rx * cosT - sinPhi * ry * sinT;
		double ey = cy + sinPhi * rx * cosT + cosPhi * ry * sinT;
		double edx = ( -cosPhi * rx * sinT - sinPhi * ry * cosT );
		double edy = ( -sinPhi * rx * sinT + cosPhi * ry * cosT );
		double halfSeg = dtheta / (double)segs * 0.5;
		double alpha = sin( dtheta / (double)segs ) * ( sqrt( 4.0 + 3.0 * tan( halfSeg ) * tan( halfSeg ) ) - 1.0 ) / 3.0;
		double cp1x = prevX + alpha * prevDx;
		double cp1y = prevY + alpha * prevDy;
		double cp2x = ex - alpha * edx;
		double cp2y = ey - alpha * edy;
		if ( i == segs ) {
			ex = x2;
			ey = y2;
		}
		svgSubpathCubicTo( sp, (float)cp1x, (float)cp1y, (float)cp2x, (float)cp2y, (float)ex, (float)ey );
		prevX = ex;
		prevY = ey;
		prevDx = edx;
		prevDy = edy;
	}
}

/* Parse a path token (next single non-whitespace/comma character or number). */
static const char *svgPathSkipSep( const char *p ) {
	while ( p && *p && ( isspace( (unsigned char)*p ) || *p == ',' ) ) ++p;
	return p;
}

static int svgPathNextNumber( const char **cursor, float *out ) {
	const char *p = svgPathSkipSep( *cursor );
	char *end = NULL;
	double v;
	if ( !p || !*p ) return 0;
	if ( isalpha( (unsigned char)*p ) ) return 0;
	v = strtod( p, &end );
	if ( end == p ) return 0;
	*out = (float)v;
	*cursor = end;
	return 1;
}

static int svgPathNextFlag( const char **cursor, int *out ) {
	const char *p = svgPathSkipSep( *cursor );
	if ( !p || ( *p != '0' && *p != '1' ) ) return 0;
	*out = *p - '0';
	*cursor = p + 1;
	return 1;
}

static void svgParsePathData( svgShape_t *shape, const char *d ) {
	const char *p = d;
	char cmd = '\0';
	float cpx = 0.0f, cpy = 0.0f;
	float spx = 0.0f, spy = 0.0f;
	float prevCpx = 0.0f, prevCpy = 0.0f;
	char prevCmd = '\0';
	svgSubpath_t *curPath = NULL;

	while ( p && *p ) {
		p = svgPathSkipSep( p );
		if ( !*p ) break;

		if ( isalpha( (unsigned char)*p ) ) {
			cmd = *p++;
		} else if ( cmd == '\0' ) {
			break;
		} else if ( cmd == 'M' ) {
			cmd = 'L';
		} else if ( cmd == 'm' ) {
			cmd = 'l';
		}

		switch ( cmd ) {
		case 'M':
		case 'm': {
			float x, y;
			if ( !svgPathNextNumber( &p, &x ) || !svgPathNextNumber( &p, &y ) ) { p = ""; break; }
			if ( cmd == 'm' ) { x += cpx; y += cpy; }
			curPath = svgShapeAddSubpath( shape );
			if ( !curPath ) return;
			svgSubpathMoveTo( curPath, x, y );
			cpx = spx = x;
			cpy = spy = y;
			prevCmd = cmd;
			cmd = ( cmd == 'm' ) ? 'l' : 'L';
			break;
		}
		case 'L':
		case 'l': {
			float x, y;
			if ( !svgPathNextNumber( &p, &x ) || !svgPathNextNumber( &p, &y ) ) { p = ""; break; }
			if ( cmd == 'l' ) { x += cpx; y += cpy; }
			if ( !curPath ) {
				curPath = svgShapeAddSubpath( shape );
				if ( !curPath ) return;
				svgSubpathMoveTo( curPath, cpx, cpy );
			}
			svgSubpathLineTo( curPath, x, y );
			cpx = x; cpy = y;
			prevCmd = cmd;
			break;
		}
		case 'H':
		case 'h': {
			float x;
			if ( !svgPathNextNumber( &p, &x ) ) { p = ""; break; }
			if ( cmd == 'h' ) x += cpx;
			if ( !curPath ) {
				curPath = svgShapeAddSubpath( shape );
				if ( !curPath ) return;
				svgSubpathMoveTo( curPath, cpx, cpy );
			}
			svgSubpathLineTo( curPath, x, cpy );
			cpx = x;
			prevCmd = cmd;
			break;
		}
		case 'V':
		case 'v': {
			float y;
			if ( !svgPathNextNumber( &p, &y ) ) { p = ""; break; }
			if ( cmd == 'v' ) y += cpy;
			if ( !curPath ) {
				curPath = svgShapeAddSubpath( shape );
				if ( !curPath ) return;
				svgSubpathMoveTo( curPath, cpx, cpy );
			}
			svgSubpathLineTo( curPath, cpx, y );
			cpy = y;
			prevCmd = cmd;
			break;
		}
		case 'C':
		case 'c': {
			float x1, y1, x2, y2, x, y;
			if ( !svgPathNextNumber( &p, &x1 ) || !svgPathNextNumber( &p, &y1 ) ||
				!svgPathNextNumber( &p, &x2 ) || !svgPathNextNumber( &p, &y2 ) ||
				!svgPathNextNumber( &p, &x ) || !svgPathNextNumber( &p, &y ) ) { p = ""; break; }
			if ( cmd == 'c' ) {
				x1 += cpx; y1 += cpy;
				x2 += cpx; y2 += cpy;
				x += cpx; y += cpy;
			}
			if ( !curPath ) {
				curPath = svgShapeAddSubpath( shape );
				if ( !curPath ) return;
				svgSubpathMoveTo( curPath, cpx, cpy );
			}
			svgSubpathCubicTo( curPath, x1, y1, x2, y2, x, y );
			prevCpx = x2; prevCpy = y2;
			cpx = x; cpy = y;
			prevCmd = cmd;
			break;
		}
		case 'S':
		case 's': {
			float x1, y1, x2, y2, x, y;
			if ( !svgPathNextNumber( &p, &x2 ) || !svgPathNextNumber( &p, &y2 ) ||
				!svgPathNextNumber( &p, &x ) || !svgPathNextNumber( &p, &y ) ) { p = ""; break; }
			if ( cmd == 's' ) {
				x2 += cpx; y2 += cpy;
				x += cpx; y += cpy;
			}
			if ( prevCmd == 'C' || prevCmd == 'c' || prevCmd == 'S' || prevCmd == 's' ) {
				x1 = 2.0f * cpx - prevCpx;
				y1 = 2.0f * cpy - prevCpy;
			} else {
				x1 = cpx;
				y1 = cpy;
			}
			if ( !curPath ) {
				curPath = svgShapeAddSubpath( shape );
				if ( !curPath ) return;
				svgSubpathMoveTo( curPath, cpx, cpy );
			}
			svgSubpathCubicTo( curPath, x1, y1, x2, y2, x, y );
			prevCpx = x2; prevCpy = y2;
			cpx = x; cpy = y;
			prevCmd = cmd;
			break;
		}
		case 'Q':
		case 'q': {
			float qx, qy, x, y;
			if ( !svgPathNextNumber( &p, &qx ) || !svgPathNextNumber( &p, &qy ) ||
				!svgPathNextNumber( &p, &x ) || !svgPathNextNumber( &p, &y ) ) { p = ""; break; }
			if ( cmd == 'q' ) {
				qx += cpx; qy += cpy;
				x += cpx; y += cpy;
			}
			if ( !curPath ) {
				curPath = svgShapeAddSubpath( shape );
				if ( !curPath ) return;
				svgSubpathMoveTo( curPath, cpx, cpy );
			}
			svgSubpathQuadTo( curPath, qx, qy, x, y );
			prevCpx = qx; prevCpy = qy;
			cpx = x; cpy = y;
			prevCmd = cmd;
			break;
		}
		case 'T':
		case 't': {
			float qx, qy, x, y;
			if ( !svgPathNextNumber( &p, &x ) || !svgPathNextNumber( &p, &y ) ) { p = ""; break; }
			if ( cmd == 't' ) { x += cpx; y += cpy; }
			if ( prevCmd == 'Q' || prevCmd == 'q' || prevCmd == 'T' || prevCmd == 't' ) {
				qx = 2.0f * cpx - prevCpx;
				qy = 2.0f * cpy - prevCpy;
			} else {
				qx = cpx;
				qy = cpy;
			}
			if ( !curPath ) {
				curPath = svgShapeAddSubpath( shape );
				if ( !curPath ) return;
				svgSubpathMoveTo( curPath, cpx, cpy );
			}
			svgSubpathQuadTo( curPath, qx, qy, x, y );
			prevCpx = qx; prevCpy = qy;
			cpx = x; cpy = y;
			prevCmd = cmd;
			break;
		}
		case 'A':
		case 'a': {
			float rx, ry, rot, x, y;
			int largeArc, sweep;
			if ( !svgPathNextNumber( &p, &rx ) || !svgPathNextNumber( &p, &ry ) ||
				!svgPathNextNumber( &p, &rot ) ||
				!svgPathNextFlag( &p, &largeArc ) || !svgPathNextFlag( &p, &sweep ) ||
				!svgPathNextNumber( &p, &x ) || !svgPathNextNumber( &p, &y ) ) { p = ""; break; }
			if ( cmd == 'a' ) { x += cpx; y += cpy; }
			if ( !curPath ) {
				curPath = svgShapeAddSubpath( shape );
				if ( !curPath ) return;
				svgSubpathMoveTo( curPath, cpx, cpy );
			}
			svgSubpathArcTo( curPath, rx, ry, rot, largeArc, sweep, x, y );
			cpx = x; cpy = y;
			prevCmd = cmd;
			break;
		}
		case 'Z':
		case 'z': {
			if ( curPath && curPath->numPts > 0 ) {
				if ( fabs( cpx - spx ) > 1e-5f || fabs( cpy - spy ) > 1e-5f ) {
					svgSubpathLineTo( curPath, spx, spy );
				}
				curPath->closed = 1;
				cpx = spx;
				cpy = spy;
			}
			prevCmd = cmd;
			cmd = '\0';
			break;
		}
		default:
			p = "";
			break;
		}
	}
}

/* ------------------------------------------------------------------------- */
/* Attributes, CSS Style & XML Parsing                                       */
/* ------------------------------------------------------------------------- */

static void svgInitRootAttrib( svgAttrib_t *a ) {
	memset( a, 0, sizeof( *a ) );
	a->fillColor.r = 0; a->fillColor.g = 0; a->fillColor.b = 0; a->fillColor.a = 255;
	a->hasFill = 1;
	a->currentColor.r = 255; a->currentColor.g = 255; a->currentColor.b = 255; a->currentColor.a = 255;
	a->opacity = 1.0f;
	a->fillOpacity = 1.0f;
	a->strokeOpacity = 1.0f;
	a->strokeWidth = 1.0f;
	a->strokeMiterlimit = 4.0f;
	a->strokeLinecap = SVG_CAP_BUTT;
	a->strokeLinejoin = SVG_JOIN_MITER;
	a->fillRule = SVG_FILL_NONZERO;
	a->visible = 1;
	svgXformIdentity( a->xform );
	svgCopyStr( a->textStyle.fontFamily, sizeof( a->textStyle.fontFamily ), "sans" );
	a->textStyle.fontSize = 16.0f;
	a->textStyle.fontWeight = 400;
	a->textStyle.fontStyleItalic = 0;
	a->textStyle.letterSpacing = 0.0f;
	a->textStyle.textAnchor = R_VTEXT_ANCHOR_START;
	a->textStyle.baseline = R_VTEXT_BASE_ALPHABETIC;
}

static void svgApplyStyleProp( svgParser_t *parser, const char *name, const char *val ) {
	svgAttrib_t *attr = &parser->stack[parser->stackDepth];
	const char *v = svgSkipWS( val );
	if ( !v ) return;

	if ( svgStricmp( name, "color" ) == 0 ) {
		svgColor_t col;
		if ( svgParseColor( v, attr->currentColor, &col ) ) {
			attr->currentColor = col;
		}
	} else if ( svgStricmp( name, "fill" ) == 0 ) {
		if ( svgStricmp( v, "none" ) == 0 ) {
			attr->hasFill = 0;
			attr->fillNone = 1;
			attr->fillUrl[0] = '\0';
		} else if ( svgParseUrlRef( v, attr->fillUrl, sizeof( attr->fillUrl ) ) ) {
			attr->hasFill = 1;
			attr->fillNone = 0;
		} else if ( svgParseColor( v, attr->currentColor, &attr->fillColor ) ) {
			attr->hasFill = 1;
			attr->fillNone = 0;
			attr->fillUrl[0] = '\0';
		}
	} else if ( svgStricmp( name, "fill-opacity" ) == 0 ) {
		attr->fillOpacity = svgClampf( (float)atof( v ), 0.0f, 1.0f );
	} else if ( svgStricmp( name, "fill-rule" ) == 0 ) {
		if ( svgStricmp( v, "evenodd" ) == 0 ) attr->fillRule = SVG_FILL_EVENODD;
		else attr->fillRule = SVG_FILL_NONZERO;
	} else if ( svgStricmp( name, "stroke" ) == 0 ) {
		if ( svgStricmp( v, "none" ) == 0 ) {
			attr->hasStroke = 0;
			attr->strokeNone = 1;
			attr->strokeUrl[0] = '\0';
		} else if ( svgParseUrlRef( v, attr->strokeUrl, sizeof( attr->strokeUrl ) ) ) {
			attr->hasStroke = 1;
			attr->strokeNone = 0;
		} else if ( svgParseColor( v, attr->currentColor, &attr->strokeColor ) ) {
			attr->hasStroke = 1;
			attr->strokeNone = 0;
			attr->strokeUrl[0] = '\0';
		}
	} else if ( svgStricmp( name, "stroke-opacity" ) == 0 ) {
		attr->strokeOpacity = svgClampf( (float)atof( v ), 0.0f, 1.0f );
	} else if ( svgStricmp( name, "stroke-width" ) == 0 ) {
		int ok = 0;
		float w = svgParseLength( v, parser->doc->viewWidth, &ok );
		if ( ok && w >= 0.0f ) attr->strokeWidth = w;
	} else if ( svgStricmp( name, "stroke-linecap" ) == 0 ) {
		if ( svgStricmp( v, "round" ) == 0 ) attr->strokeLinecap = SVG_CAP_ROUND;
		else if ( svgStricmp( v, "square" ) == 0 ) attr->strokeLinecap = SVG_CAP_SQUARE;
		else attr->strokeLinecap = SVG_CAP_BUTT;
	} else if ( svgStricmp( name, "stroke-linejoin" ) == 0 ) {
		if ( svgStricmp( v, "round" ) == 0 ) attr->strokeLinejoin = SVG_JOIN_ROUND;
		else if ( svgStricmp( v, "bevel" ) == 0 ) attr->strokeLinejoin = SVG_JOIN_BEVEL;
		else attr->strokeLinejoin = SVG_JOIN_MITER;
	} else if ( svgStricmp( name, "stroke-miterlimit" ) == 0 ) {
		float ml = (float)atof( v );
		if ( ml >= 1.0f ) attr->strokeMiterlimit = ml;
	} else if ( svgStricmp( name, "opacity" ) == 0 ) {
		attr->opacity = svgClampf( (float)atof( v ), 0.0f, 1.0f );
	} else if ( svgStricmp( name, "display" ) == 0 ) {
		if ( svgStricmp( v, "none" ) == 0 ) attr->visible = 0;
	} else if ( svgStricmp( name, "visibility" ) == 0 ) {
		if ( svgStricmp( v, "hidden" ) == 0 || svgStricmp( v, "collapse" ) == 0 ) attr->visible = 0;
		else attr->visible = 1;
	} else if ( svgStricmp( name, "transform" ) == 0 ) {
		float xform[6];
		svgParseTransform( v, xform );
		svgXformPremultiply( attr->xform, xform );
	} else if ( svgStricmp( name, "font-family" ) == 0 ) {
		svgCopyStr( attr->textStyle.fontFamily, sizeof( attr->textStyle.fontFamily ), v );
	} else if ( svgStricmp( name, "font-size" ) == 0 ) {
		int ok = 0;
		float fs = svgParseLength( v, parser->doc->viewHeight, &ok );
		if ( ok && fs > 0.0f ) attr->textStyle.fontSize = fs;
	} else if ( svgStricmp( name, "font-weight" ) == 0 ) {
		if ( svgStricmp( v, "bold" ) == 0 || svgStricmp( v, "bolder" ) == 0 ) {
			attr->textStyle.fontWeight = 700;
		} else if ( svgStricmp( v, "normal" ) == 0 || svgStricmp( v, "lighter" ) == 0 ) {
			attr->textStyle.fontWeight = 400;
		} else {
			int w = atoi( v );
			if ( w >= 100 && w <= 900 ) attr->textStyle.fontWeight = w;
		}
	} else if ( svgStricmp( name, "font-style" ) == 0 ) {
		attr->textStyle.fontStyleItalic = ( svgStricmp( v, "italic" ) == 0 || svgStricmp( v, "oblique" ) == 0 );
	} else if ( svgStricmp( name, "letter-spacing" ) == 0 ) {
		int ok = 0;
		float ls = svgParseLength( v, parser->doc->viewWidth, &ok );
		if ( ok ) attr->textStyle.letterSpacing = ls;
	} else if ( svgStricmp( name, "text-anchor" ) == 0 ) {
		if ( svgStricmp( v, "middle" ) == 0 ) attr->textStyle.textAnchor = R_VTEXT_ANCHOR_MIDDLE;
		else if ( svgStricmp( v, "end" ) == 0 ) attr->textStyle.textAnchor = R_VTEXT_ANCHOR_END;
		else attr->textStyle.textAnchor = R_VTEXT_ANCHOR_START;
	} else if ( svgStricmp( name, "dominant-baseline" ) == 0 || svgStricmp( name, "alignment-baseline" ) == 0 ) {
		if ( svgStricmp( v, "middle" ) == 0 ) attr->textStyle.baseline = R_VTEXT_BASE_MIDDLE;
		else if ( svgStricmp( v, "central" ) == 0 ) attr->textStyle.baseline = R_VTEXT_BASE_CENTRAL;
		else if ( svgStricmp( v, "hanging" ) == 0 ) attr->textStyle.baseline = R_VTEXT_BASE_HANGING;
		else if ( svgStricmp( v, "text-before-edge" ) == 0 || svgStricmp( v, "text-top" ) == 0 ) attr->textStyle.baseline = R_VTEXT_BASE_TEXT_TOP;
		else if ( svgStricmp( v, "text-after-edge" ) == 0 || svgStricmp( v, "text-bottom" ) == 0 ) attr->textStyle.baseline = R_VTEXT_BASE_TEXT_BOTTOM;
		else attr->textStyle.baseline = R_VTEXT_BASE_ALPHABETIC;
	}
}

static void svgParseStyleAttr( svgParser_t *parser, const char *styleStr ) {
	const char *p = styleStr;
	while ( p && *p ) {
		const char *colon;
		const char *semi;
		char prop[64], val[256];
		size_t nlen, vlen;

		p = svgSkipWS( p );
		if ( !*p ) break;
		colon = strchr( p, ':' );
		if ( !colon ) break;
		semi = strchr( colon + 1, ';' );

		nlen = (size_t)( colon - p );
		while ( nlen > 0 && isspace( (unsigned char)p[nlen - 1] ) ) --nlen;
		if ( nlen >= sizeof( prop ) ) nlen = sizeof( prop ) - 1;
		memcpy( prop, p, nlen );
		prop[nlen] = '\0';

		{
			const char *vstart = svgSkipWS( colon + 1 );
			const char *vend = semi ? semi : ( vstart + strlen( vstart ) );
			while ( vend > vstart && isspace( (unsigned char)vend[-1] ) ) --vend;
			vlen = (size_t)( vend - vstart );
			if ( vlen >= sizeof( val ) ) vlen = sizeof( val ) - 1;
			memcpy( val, vstart, vlen );
			val[vlen] = '\0';
			svgApplyStyleProp( parser, prop, val );
		}

		p = semi ? ( semi + 1 ) : "";
	}
}

static int svgFindOrCreateGradIndex( const svgParser_t *parser, const char *id ) {
	int i;
	if ( !id || !id[0] ) return -1;
	for ( i = 0; i < parser->doc->numGradients; ++i ) {
		if ( strcmp( parser->doc->gradients[i].id, id ) == 0 ) {
			return i;
		}
	}
	return -1;
}

static void svgResolvePaint( const svgParser_t *parser, int hasPaint, int isNone,
	svgColor_t col, const char *urlId, float paintOpacity, float groupOpacity,
	svgPaint_t *outPaint ) {
	if ( !hasPaint || isNone ) {
		outPaint->type = SVG_PAINT_NONE;
		memset( &outPaint->color, 0, sizeof( outPaint->color ) );
		outPaint->gradientIndex = -1;
		return;
	}
	if ( urlId && urlId[0] ) {
		int idx = svgFindOrCreateGradIndex( parser, urlId );
		if ( idx >= 0 ) {
			outPaint->type = parser->doc->gradients[idx].type;
			outPaint->gradientIndex = idx;
			outPaint->color.r = 255;
			outPaint->color.g = 255;
			outPaint->color.b = 255;
			outPaint->color.a = svgClampU8( 255.0f * paintOpacity * groupOpacity );
			return;
		}
	}
	outPaint->type = SVG_PAINT_COLOR;
	outPaint->gradientIndex = -1;
	outPaint->color = col;
	outPaint->color.a = svgClampU8( (float)col.a * paintOpacity * groupOpacity );
}

static svgShape_t *svgCreateShape( svgParser_t *parser ) {
	svgDocument_t *doc = parser->doc;
	svgAttrib_t *attr = &parser->stack[parser->stackDepth];
	svgShape_t *shape;

	if ( parser->defsDepth > 0 || !attr->visible ) {
		return NULL;
	}
	if ( doc->numShapes >= doc->capShapes ) {
		int newCap = doc->capShapes ? doc->capShapes * 2 : 16;
		svgShape_t *newArr = (svgShape_t *)realloc( doc->shapes, (size_t)newCap * sizeof( svgShape_t ) );
		if ( !newArr ) return NULL;
		doc->shapes = newArr;
		doc->capShapes = newCap;
	}
	shape = &doc->shapes[doc->numShapes++];
	memset( shape, 0, sizeof( *shape ) );
	shape->opacity = attr->opacity;
	shape->fillOpacity = attr->fillOpacity;
	shape->strokeOpacity = attr->strokeOpacity;
	shape->strokeWidth = attr->strokeWidth;
	shape->strokeMiterlimit = attr->strokeMiterlimit;
	shape->strokeLinecap = attr->strokeLinecap;
	shape->strokeLinejoin = attr->strokeLinejoin;
	shape->fillRule = attr->fillRule;
	shape->visible = attr->visible;
	memcpy( shape->xform, attr->xform, sizeof( shape->xform ) );
	svgResolvePaint( parser, attr->hasFill, attr->fillNone, attr->fillColor,
		attr->fillUrl, attr->fillOpacity, attr->opacity, &shape->fill );
	svgResolvePaint( parser, attr->hasStroke, attr->strokeNone, attr->strokeColor,
		attr->strokeUrl, attr->strokeOpacity, attr->opacity, &shape->stroke );
	if ( attr->hasFill && !attr->fillNone && attr->fillUrl[0] ) {
		svgCopyStr( shape->fillUrl, sizeof( shape->fillUrl ), attr->fillUrl );
	}
	if ( attr->hasStroke && !attr->strokeNone && attr->strokeUrl[0] ) {
		svgCopyStr( shape->strokeUrl, sizeof( shape->strokeUrl ), attr->strokeUrl );
	}
	return shape;
}

static void svgComputeShapeBounds( svgShape_t *shape ) {
	int p, i;
	float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
	int any = 0;
	for ( p = 0; p < shape->numPaths; ++p ) {
		const svgSubpath_t *sp = &shape->paths[p];
		for ( i = 0; i < sp->numPts; ++i ) {
			float tx, ty;
			svgXformPoint( &tx, &ty, sp->pts[i * 2], sp->pts[i * 2 + 1], shape->xform );
			if ( tx < minx ) minx = tx;
			if ( ty < miny ) miny = ty;
			if ( tx > maxx ) maxx = tx;
			if ( ty > maxy ) maxy = ty;
			any = 1;
		}
	}
	if ( any ) {
		shape->bounds[0] = minx;
		shape->bounds[1] = miny;
		shape->bounds[2] = maxx;
		shape->bounds[3] = maxy;
	} else {
		shape->bounds[0] = shape->bounds[1] = shape->bounds[2] = shape->bounds[3] = 0.0f;
	}
}

static void svgResolveGradients( svgParser_t *parser ) {
	int i;
	svgDocument_t *doc = parser->doc;
	if ( parser->numGradDefs == 0 ) return;
	doc->gradients = (svgGradient_t *)calloc( (size_t)parser->numGradDefs, sizeof( svgGradient_t ) );
	if ( !doc->gradients ) return;
	doc->numGradients = parser->numGradDefs;
	doc->capGradients = parser->numGradDefs;

	for ( i = 0; i < parser->numGradDefs; ++i ) {
		const svgGradientDef_t *def = &parser->gradDefs[i];
		const svgGradientDef_t *ref = NULL;
		svgGradient_t *out = &doc->gradients[i];
		int j;

		if ( def->href[0] ) {
			for ( j = 0; j < parser->numGradDefs; ++j ) {
				if ( j != i && strcmp( parser->gradDefs[j].id, def->href ) == 0 ) {
					ref = &parser->gradDefs[j];
					break;
				}
			}
		}

		svgCopyStr( out->id, sizeof( out->id ), def->id );
		out->type = def->type;
		out->objectBoundingBox = def->hasUnits ? def->objectBoundingBox : ( ref && ref->hasUnits ? ref->objectBoundingBox : 1 );
		out->spread = def->hasSpread ? def->spread : ( ref && ref->hasSpread ? ref->spread : SVG_SPREAD_PAD );
		if ( def->hasXform ) memcpy( out->xform, def->xform, sizeof( out->xform ) );
		else if ( ref && ref->hasXform ) memcpy( out->xform, ref->xform, sizeof( out->xform ) );
		else svgXformIdentity( out->xform );

		out->x1 = def->hasX1 ? def->x1 : ( ref && ref->hasX1 ? ref->x1 : 0.0f );
		out->y1 = def->hasY1 ? def->y1 : ( ref && ref->hasY1 ? ref->y1 : 0.0f );
		out->x2 = def->hasX2 ? def->x2 : ( ref && ref->hasX2 ? ref->x2 : 1.0f );
		out->y2 = def->hasY2 ? def->y2 : ( ref && ref->hasY2 ? ref->y2 : 0.0f );
		out->cx = def->hasCx ? def->cx : ( ref && ref->hasCx ? ref->cx : 0.5f );
		out->cy = def->hasCy ? def->cy : ( ref && ref->hasCy ? ref->cy : 0.5f );
		out->r = def->hasR ? def->r : ( ref && ref->hasR ? ref->r : 0.5f );
		out->fx = def->hasFx ? def->fx : ( ref && ref->hasFx ? ref->fx : out->cx );
		out->fy = def->hasFy ? def->fy : ( ref && ref->hasFy ? ref->fy : out->cy );

		{
			const svgGradientDef_t *stopSrc = ( def->numStops > 0 ) ? def : ref;
			if ( stopSrc && stopSrc->numStops > 0 ) {
				out->stops = (svgGradientStop_t *)malloc( (size_t)stopSrc->numStops * sizeof( svgGradientStop_t ) );
				if ( out->stops ) {
					memcpy( out->stops, stopSrc->stops, (size_t)stopSrc->numStops * sizeof( svgGradientStop_t ) );
					out->numStops = stopSrc->numStops;
					out->capStops = stopSrc->numStops;
				}
			}
		}
	}
}

typedef struct {
	const char *name;
	const char *value;
} svgXmlAttr_t;

static const char *svgFindAttr( const svgXmlAttr_t *attrs, int count, const char *name ) {
	int i;
	for ( i = 0; i < count; ++i ) {
		if ( svgStricmp( attrs[i].name, name ) == 0 ) {
			return attrs[i].value;
		}
	}
	return NULL;
}

static void svgHandleElementStart( svgParser_t *parser, const char *tag,
	const svgXmlAttr_t *attrs, int numAttrs ) {
	int i;
	svgDocument_t *doc = parser->doc;

	if ( svgStricmp( tag, "defs" ) == 0 ) {
		++parser->defsDepth;
		return;
	}

	if ( svgStricmp( tag, "linearGradient" ) == 0 || svgStricmp( tag, "radialGradient" ) == 0 ) {
		svgGradientDef_t *gd;
		const char *val;
		if ( parser->numGradDefs >= parser->capGradDefs ) {
			int newCap = parser->capGradDefs ? parser->capGradDefs * 2 : 8;
			svgGradientDef_t *newArr = (svgGradientDef_t *)realloc( parser->gradDefs, (size_t)newCap * sizeof( svgGradientDef_t ) );
			if ( !newArr ) return;
			parser->gradDefs = newArr;
			parser->capGradDefs = newCap;
		}
		parser->activeGradIdx = parser->numGradDefs++;
		gd = &parser->gradDefs[parser->activeGradIdx];
		memset( gd, 0, sizeof( *gd ) );
		gd->type = ( svgStricmp( tag, "linearGradient" ) == 0 ) ? SVG_PAINT_LINEAR_GRADIENT : SVG_PAINT_RADIAL_GRADIENT;
		gd->objectBoundingBox = 1;
		svgXformIdentity( gd->xform );

		if ( ( val = svgFindAttr( attrs, numAttrs, "id" ) ) != NULL ) svgCopyStr( gd->id, sizeof( gd->id ), val );
		if ( ( val = svgFindAttr( attrs, numAttrs, "href" ) ) != NULL ||
			( val = svgFindAttr( attrs, numAttrs, "xlink:href" ) ) != NULL ) {
			if ( val[0] == '#' ) ++val;
			svgCopyStr( gd->href, sizeof( gd->href ), val );
		}
		if ( ( val = svgFindAttr( attrs, numAttrs, "gradientUnits" ) ) != NULL ) {
			gd->hasUnits = 1;
			gd->objectBoundingBox = ( svgStricmp( val, "userSpaceOnUse" ) != 0 );
		}
		if ( ( val = svgFindAttr( attrs, numAttrs, "gradientTransform" ) ) != NULL ) {
			gd->hasXform = 1;
			svgParseTransform( val, gd->xform );
		}
		if ( ( val = svgFindAttr( attrs, numAttrs, "spreadMethod" ) ) != NULL ) {
			gd->hasSpread = 1;
			if ( svgStricmp( val, "reflect" ) == 0 ) gd->spread = SVG_SPREAD_REFLECT;
			else if ( svgStricmp( val, "repeat" ) == 0 ) gd->spread = SVG_SPREAD_REPEAT;
			else gd->spread = SVG_SPREAD_PAD;
		}
		{
			float refW = gd->objectBoundingBox ? 1.0f : doc->viewWidth;
			float refH = gd->objectBoundingBox ? 1.0f : doc->viewHeight;
			if ( ( val = svgFindAttr( attrs, numAttrs, "x1" ) ) != NULL ) { gd->x1 = svgParseLength( val, refW, &gd->hasX1 ); }
			if ( ( val = svgFindAttr( attrs, numAttrs, "y1" ) ) != NULL ) { gd->y1 = svgParseLength( val, refH, &gd->hasY1 ); }
			if ( ( val = svgFindAttr( attrs, numAttrs, "x2" ) ) != NULL ) { gd->x2 = svgParseLength( val, refW, &gd->hasX2 ); }
			if ( ( val = svgFindAttr( attrs, numAttrs, "y2" ) ) != NULL ) { gd->y2 = svgParseLength( val, refH, &gd->hasY2 ); }
			if ( ( val = svgFindAttr( attrs, numAttrs, "cx" ) ) != NULL ) { gd->cx = svgParseLength( val, refW, &gd->hasCx ); }
			if ( ( val = svgFindAttr( attrs, numAttrs, "cy" ) ) != NULL ) { gd->cy = svgParseLength( val, refH, &gd->hasCy ); }
			if ( ( val = svgFindAttr( attrs, numAttrs, "r" ) ) != NULL ) { gd->r = svgParseLength( val, refW, &gd->hasR ); }
			if ( ( val = svgFindAttr( attrs, numAttrs, "fx" ) ) != NULL ) { gd->fx = svgParseLength( val, refW, &gd->hasFx ); }
			if ( ( val = svgFindAttr( attrs, numAttrs, "fy" ) ) != NULL ) { gd->fy = svgParseLength( val, refH, &gd->hasFy ); }
		}
		return;
	}

	if ( svgStricmp( tag, "stop" ) == 0 && parser->activeGradIdx >= 0 ) {
		svgGradientDef_t *gd = &parser->gradDefs[parser->activeGradIdx];
		svgGradientStop_t stop;
		const char *val;
		float stopOpacity = 1.0f;
		memset( &stop, 0, sizeof( stop ) );
		stop.color.a = 255;

		if ( ( val = svgFindAttr( attrs, numAttrs, "offset" ) ) != NULL ) {
			const char *end = NULL;
			double off = strtod( val, (char **)&end );
			if ( end && *end == '%' ) off *= 0.01;
			stop.offset = svgClampf( (float)off, 0.0f, 1.0f );
		}
		if ( ( val = svgFindAttr( attrs, numAttrs, "stop-color" ) ) != NULL ) {
			svgParseColor( val, parser->stack[parser->stackDepth].currentColor, &stop.color );
		}
		if ( ( val = svgFindAttr( attrs, numAttrs, "stop-opacity" ) ) != NULL ) {
			stopOpacity = svgClampf( (float)atof( val ), 0.0f, 1.0f );
		}
		if ( ( val = svgFindAttr( attrs, numAttrs, "style" ) ) != NULL ) {
			const char *p = val;
			while ( p && *p ) {
				const char *colon = strchr( p, ':' );
				const char *semi;
				char k[32], vbuf[64];
				size_t kl, vl;
				if ( !colon ) break;
				semi = strchr( colon + 1, ';' );
				p = svgSkipWS( p );
				kl = (size_t)( colon - p );
				while ( kl > 0 && isspace( (unsigned char)p[kl - 1] ) ) --kl;
				if ( kl >= sizeof( k ) ) kl = sizeof( k ) - 1;
				memcpy( k, p, kl ); k[kl] = '\0';
				{
					const char *vs = svgSkipWS( colon + 1 );
					const char *ve = semi ? semi : vs + strlen( vs );
					while ( ve > vs && isspace( (unsigned char)ve[-1] ) ) --ve;
					vl = (size_t)( ve - vs );
					if ( vl >= sizeof( vbuf ) ) vl = sizeof( vbuf ) - 1;
					memcpy( vbuf, vs, vl ); vbuf[vl] = '\0';
					if ( svgStricmp( k, "stop-color" ) == 0 ) {
						svgParseColor( vbuf, parser->stack[parser->stackDepth].currentColor, &stop.color );
					} else if ( svgStricmp( k, "stop-opacity" ) == 0 ) {
						stopOpacity = svgClampf( (float)atof( vbuf ), 0.0f, 1.0f );
					}
				}
				p = semi ? semi + 1 : "";
			}
		}
		stop.color.a = svgClampU8( (float)stop.color.a * stopOpacity );
		if ( gd->numStops >= gd->capStops ) {
			int newCap = gd->capStops ? gd->capStops * 2 : 4;
			svgGradientStop_t *newArr = (svgGradientStop_t *)realloc( gd->stops, (size_t)newCap * sizeof( svgGradientStop_t ) );
			if ( !newArr ) return;
			gd->stops = newArr;
			gd->capStops = newCap;
		}
		gd->stops[gd->numStops++] = stop;
		return;
	}

	/* Apply presentation attributes for all shape/group/svg nodes. */
	if ( svgStricmp( tag, "svg" ) == 0 ) {
		const char *val;
		int okW = 0, okH = 0;
		float w = 0.0f, h = 0.0f;
		if ( ( val = svgFindAttr( attrs, numAttrs, "width" ) ) != NULL ) w = svgParseLength( val, 100.0f, &okW );
		if ( ( val = svgFindAttr( attrs, numAttrs, "height" ) ) != NULL ) h = svgParseLength( val, 100.0f, &okH );
		if ( okW && w > 0.0f ) doc->width = w;
		if ( okH && h > 0.0f ) doc->height = h;
		if ( ( val = svgFindAttr( attrs, numAttrs, "viewBox" ) ) != NULL ) {
			const char *cur = val;
			float vx, vy, vw, vh;
			if ( svgParseNumber( &cur, &vx ) && svgParseNumber( &cur, &vy ) &&
				svgParseNumber( &cur, &vw ) && svgParseNumber( &cur, &vh ) &&
				vw > 0.0f && vh > 0.0f ) {
				doc->viewMinX = vx;
				doc->viewMinY = vy;
				doc->viewWidth = vw;
				doc->viewHeight = vh;
				doc->hasViewBox = 1;
			}
		}
		if ( ( val = svgFindAttr( attrs, numAttrs, "preserveAspectRatio" ) ) != NULL ) {
			if ( svgStricmp( svgSkipWS( val ), "none" ) == 0 ) {
				doc->preserveAspectNone = 1;
			}
		}
		if ( !doc->hasViewBox ) {
			doc->viewWidth = ( doc->width > 0.0f ) ? doc->width : 64.0f;
			doc->viewHeight = ( doc->height > 0.0f ) ? doc->height : 64.0f;
		}
		if ( doc->width <= 0.0f ) doc->width = doc->viewWidth;
		if ( doc->height <= 0.0f ) doc->height = doc->viewHeight;
	}

	for ( i = 0; i < numAttrs; ++i ) {
		if ( svgStricmp( attrs[i].name, "style" ) == 0 ) {
			svgParseStyleAttr( parser, attrs[i].value );
		} else {
			svgApplyStyleProp( parser, attrs[i].name, attrs[i].value );
		}
	}

	if ( svgStricmp( tag, "path" ) == 0 ) {
		const char *d = svgFindAttr( attrs, numAttrs, "d" );
		if ( d ) {
			svgShape_t *shape = svgCreateShape( parser );
			if ( shape ) {
				svgParsePathData( shape, d );
				svgComputeShapeBounds( shape );
			}
		}
	} else if ( svgStricmp( tag, "rect" ) == 0 ) {
		const char *sx = svgFindAttr( attrs, numAttrs, "x" );
		const char *sy = svgFindAttr( attrs, numAttrs, "y" );
		const char *sw = svgFindAttr( attrs, numAttrs, "width" );
		const char *sh = svgFindAttr( attrs, numAttrs, "height" );
		const char *srx = svgFindAttr( attrs, numAttrs, "rx" );
		const char *sry = svgFindAttr( attrs, numAttrs, "ry" );
		float x = sx ? svgParseLength( sx, doc->viewWidth, NULL ) : 0.0f;
		float y = sy ? svgParseLength( sy, doc->viewHeight, NULL ) : 0.0f;
		float w = sw ? svgParseLength( sw, doc->viewWidth, NULL ) : 0.0f;
		float h = sh ? svgParseLength( sh, doc->viewHeight, NULL ) : 0.0f;
		int hasRx = 0, hasRy = 0;
		float rx = srx ? svgParseLength( srx, doc->viewWidth, &hasRx ) : 0.0f;
		float ry = sry ? svgParseLength( sry, doc->viewHeight, &hasRy ) : 0.0f;
		if ( hasRx && !hasRy ) ry = rx;
		if ( hasRy && !hasRx ) rx = ry;
		if ( w > 0.0f && h > 0.0f ) {
			svgShape_t *shape = svgCreateShape( parser );
			if ( shape ) {
				svgSubpath_t *sp = svgShapeAddSubpath( shape );
				if ( sp ) {
					if ( rx > w * 0.5f ) rx = w * 0.5f;
					if ( ry > h * 0.5f ) ry = h * 0.5f;
					if ( rx <= 0.0001f || ry <= 0.0001f ) {
						svgSubpathMoveTo( sp, x, y );
						svgSubpathLineTo( sp, x + w, y );
						svgSubpathLineTo( sp, x + w, y + h );
						svgSubpathLineTo( sp, x, y + h );
						svgSubpathLineTo( sp, x, y );
						sp->closed = 1;
					} else {
						float kx = rx * ( 1.0f - SVG_KAPPA90 );
						float ky = ry * ( 1.0f - SVG_KAPPA90 );
						svgSubpathMoveTo( sp, x + rx, y );
						svgSubpathLineTo( sp, x + w - rx, y );
						svgSubpathCubicTo( sp, x + w - kx, y, x + w, y + ky, x + w, y + ry );
						svgSubpathLineTo( sp, x + w, y + h - ry );
						svgSubpathCubicTo( sp, x + w, y + h - ky, x + w - kx, y + h, x + w - rx, y + h );
						svgSubpathLineTo( sp, x + rx, y + h );
						svgSubpathCubicTo( sp, x + kx, y + h, x, y + h - ky, x, y + h - ry );
						svgSubpathLineTo( sp, x, y + ry );
						svgSubpathCubicTo( sp, x, y + ky, x + kx, y, x + rx, y );
						sp->closed = 1;
					}
					svgComputeShapeBounds( shape );
				}
			}
		}
	} else if ( svgStricmp( tag, "circle" ) == 0 || svgStricmp( tag, "ellipse" ) == 0 ) {
		const char *scx = svgFindAttr( attrs, numAttrs, "cx" );
		const char *scy = svgFindAttr( attrs, numAttrs, "cy" );
		const char *sr = svgFindAttr( attrs, numAttrs, "r" );
		const char *srx = svgFindAttr( attrs, numAttrs, "rx" );
		const char *sry = svgFindAttr( attrs, numAttrs, "ry" );
		float cx = scx ? svgParseLength( scx, doc->viewWidth, NULL ) : 0.0f;
		float cy = scy ? svgParseLength( scy, doc->viewHeight, NULL ) : 0.0f;
		float rx = 0.0f, ry = 0.0f;
		if ( svgStricmp( tag, "circle" ) == 0 ) {
			rx = ry = sr ? svgParseLength( sr, doc->viewWidth, NULL ) : 0.0f;
		} else {
			rx = srx ? svgParseLength( srx, doc->viewWidth, NULL ) : 0.0f;
			ry = sry ? svgParseLength( sry, doc->viewHeight, NULL ) : 0.0f;
		}
		if ( rx > 0.0f && ry > 0.0f ) {
			svgShape_t *shape = svgCreateShape( parser );
			if ( shape ) {
				svgSubpath_t *sp = svgShapeAddSubpath( shape );
				if ( sp ) {
					float kx = rx * SVG_KAPPA90;
					float ky = ry * SVG_KAPPA90;
					svgSubpathMoveTo( sp, cx + rx, cy );
					svgSubpathCubicTo( sp, cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry );
					svgSubpathCubicTo( sp, cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy );
					svgSubpathCubicTo( sp, cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry );
					svgSubpathCubicTo( sp, cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy );
					sp->closed = 1;
					svgComputeShapeBounds( shape );
				}
			}
		}
	} else if ( svgStricmp( tag, "line" ) == 0 ) {
		const char *sx1 = svgFindAttr( attrs, numAttrs, "x1" );
		const char *sy1 = svgFindAttr( attrs, numAttrs, "y1" );
		const char *sx2 = svgFindAttr( attrs, numAttrs, "x2" );
		const char *sy2 = svgFindAttr( attrs, numAttrs, "y2" );
		float x1 = sx1 ? svgParseLength( sx1, doc->viewWidth, NULL ) : 0.0f;
		float y1 = sy1 ? svgParseLength( sy1, doc->viewHeight, NULL ) : 0.0f;
		float x2 = sx2 ? svgParseLength( sx2, doc->viewWidth, NULL ) : 0.0f;
		float y2 = sy2 ? svgParseLength( sy2, doc->viewHeight, NULL ) : 0.0f;
		svgShape_t *shape = svgCreateShape( parser );
		if ( shape ) {
			svgSubpath_t *sp = svgShapeAddSubpath( shape );
			if ( sp ) {
				shape->fill.type = SVG_PAINT_NONE;
				svgSubpathMoveTo( sp, x1, y1 );
				svgSubpathLineTo( sp, x2, y2 );
				svgComputeShapeBounds( shape );
			}
		}
	} else if ( svgStricmp( tag, "polyline" ) == 0 || svgStricmp( tag, "polygon" ) == 0 ) {
		const char *pts = svgFindAttr( attrs, numAttrs, "points" );
		int isPolygon = ( svgStricmp( tag, "polygon" ) == 0 );
		if ( pts ) {
			svgShape_t *shape = svgCreateShape( parser );
			if ( shape ) {
				svgSubpath_t *sp = svgShapeAddSubpath( shape );
				if ( sp ) {
					const char *cur = pts;
					float x, y;
					float sx = 0.0f, sy = 0.0f;
					int first = 1;
					while ( svgParseNumber( &cur, &x ) && svgParseNumber( &cur, &y ) ) {
						if ( first ) {
							svgSubpathMoveTo( sp, x, y );
							sx = x; sy = y;
							first = 0;
						} else {
							svgSubpathLineTo( sp, x, y );
						}
					}
					if ( isPolygon && sp->numPts > 0 ) {
						float lx = sp->pts[( sp->numPts - 1 ) * 2 + 0];
						float ly = sp->pts[( sp->numPts - 1 ) * 2 + 1];
						if ( fabs( lx - sx ) > 1e-5f || fabs( ly - sy ) > 1e-5f ) {
							svgSubpathLineTo( sp, sx, sy );
						}
						sp->closed = 1;
					}
					svgComputeShapeBounds( shape );
				}
			}
		}
	} else if ( svgStricmp( tag, "font" ) == 0 ) {
		const char *adv = svgFindAttr( attrs, numAttrs, "horiz-adv-x" );
		parser->svgFontDefaultAdvX = adv ? (float)atof( adv ) : 500.0f;
	} else if ( svgStricmp( tag, "font-face" ) == 0 ) {
		const char *upm = svgFindAttr( attrs, numAttrs, "units-per-em" );
		if ( upm ) {
			float v = (float)atof( upm );
			if ( v > 0.0f ) parser->svgFontUnitsPerEm = v;
		}
	} else if ( svgStricmp( tag, "glyph" ) == 0 ) {
		const char *uni = svgFindAttr( attrs, numAttrs, "unicode" );
		const char *d = svgFindAttr( attrs, numAttrs, "d" );
		const char *adv = svgFindAttr( attrs, numAttrs, "horiz-adv-x" );
		if ( uni && uni[0] && d && d[0] ) {
			svgEmbeddedGlyph_t *eg;
			if ( parser->numSvgFontGlyphs >= parser->capSvgFontGlyphs ) {
				int newCap = parser->capSvgFontGlyphs ? parser->capSvgFontGlyphs * 2 : 16;
				svgEmbeddedGlyph_t *newArr = (svgEmbeddedGlyph_t *)realloc( parser->svgFontGlyphs, (size_t)newCap * sizeof( svgEmbeddedGlyph_t ) );
				if ( newArr ) {
					parser->svgFontGlyphs = newArr;
					parser->capSvgFontGlyphs = newCap;
				}
			}
			if ( parser->numSvgFontGlyphs < parser->capSvgFontGlyphs ) {
				size_t dlen = strlen( d );
				eg = &parser->svgFontGlyphs[parser->numSvgFontGlyphs++];
				memset( eg, 0, sizeof( *eg ) );
				svgCopyStr( eg->unicode, sizeof( eg->unicode ), uni );
				eg->horizAdvX = adv ? (float)atof( adv ) : ( parser->svgFontDefaultAdvX > 0.0f ? parser->svgFontDefaultAdvX : 500.0f );
				eg->pathData = (char *)malloc( dlen + 1 );
				if ( eg->pathData ) memcpy( eg->pathData, d, dlen + 1 );
			}
		}
	} else if ( svgStricmp( tag, "text" ) == 0 || svgStricmp( tag, "tspan" ) == 0 ) {
		const char *sx = svgFindAttr( attrs, numAttrs, "x" );
		const char *sy = svgFindAttr( attrs, numAttrs, "y" );
		const char *sdx = svgFindAttr( attrs, numAttrs, "dx" );
		const char *sdy = svgFindAttr( attrs, numAttrs, "dy" );
		int isRootText = ( svgStricmp( tag, "text" ) == 0 );

		++parser->textDepth;
		if ( isRootText ) {
			parser->textPenX = sx ? svgParseLength( sx, doc->viewWidth, NULL ) : 0.0f;
			parser->textPenY = sy ? svgParseLength( sy, doc->viewHeight, NULL ) : 0.0f;
			parser->textSpanHasExplicitX = 1;
		} else {
			parser->textSpanHasExplicitX = 0;
			if ( sx ) {
				parser->textPenX = svgParseLength( sx, doc->viewWidth, NULL );
				parser->textSpanHasExplicitX = 1;
			}
			if ( sy ) {
				parser->textPenY = svgParseLength( sy, doc->viewHeight, NULL );
			}
		}
		if ( sdx ) parser->textPenX += svgParseLength( sdx, doc->viewWidth, NULL );
		if ( sdy ) parser->textPenY += svgParseLength( sdy, doc->viewHeight, NULL );
		parser->textSpanJustStarted = 1;
	}
}

typedef struct {
	svgShape_t *shape;
	svgSubpath_t *cur;
} svgTextSinkCtx_t;

static void svgTextSinkMoveTo( void *userPtr, float x, float y ) {
	svgTextSinkCtx_t *ctx = (svgTextSinkCtx_t *)userPtr;
	ctx->cur = svgShapeAddSubpath( ctx->shape );
	if ( ctx->cur ) {
		svgSubpathMoveTo( ctx->cur, x, y );
	}
}

static void svgTextSinkLineTo( void *userPtr, float x, float y ) {
	svgTextSinkCtx_t *ctx = (svgTextSinkCtx_t *)userPtr;
	if ( ctx->cur ) svgSubpathLineTo( ctx->cur, x, y );
}

static void svgTextSinkQuadTo( void *userPtr, float cx, float cy, float x, float y ) {
	svgTextSinkCtx_t *ctx = (svgTextSinkCtx_t *)userPtr;
	if ( ctx->cur ) svgSubpathQuadTo( ctx->cur, cx, cy, x, y );
}

static void svgTextSinkCubicTo( void *userPtr, float c1x, float c1y, float c2x, float c2y, float x, float y ) {
	svgTextSinkCtx_t *ctx = (svgTextSinkCtx_t *)userPtr;
	if ( ctx->cur ) svgSubpathCubicTo( ctx->cur, c1x, c1y, c2x, c2y, x, y );
}

static void svgTextSinkClosePath( void *userPtr ) {
	svgTextSinkCtx_t *ctx = (svgTextSinkCtx_t *)userPtr;
	if ( ctx->cur ) {
		ctx->cur->closed = 1;
		ctx->cur = NULL;
	}
}

static int svgEmitEmbeddedSvgFontRun( svgParser_t *parser, svgShape_t *shape,
	const char *utf8Text, const rVectorTextStyle_t *style ) {
	float upm = ( parser->svgFontUnitsPerEm > 0.0f ) ? parser->svgFontUnitsPerEm : 1000.0f;
	float scale = ( style && style->fontSize > 0.0f ? style->fontSize : 16.0f ) / upm;
	float totalAdv = 0.0f;
	float penX = parser->textPenX;
	float penY = parser->textPenY;
	const char *p;

	if ( parser->numSvgFontGlyphs <= 0 ) return 0;

	/* Measure embedded glyphs first for anchor alignment. */
	for ( p = utf8Text; *p; ++p ) {
		int i;
		for ( i = 0; i < parser->numSvgFontGlyphs; ++i ) {
			if ( parser->svgFontGlyphs[i].unicode[0] == *p && parser->svgFontGlyphs[i].unicode[1] == '\0' ) {
				totalAdv += parser->svgFontGlyphs[i].horizAdvX * scale + ( p[1] ? style->letterSpacing : 0.0f );
				break;
			}
		}
	}
	if ( style->textAnchor == R_VTEXT_ANCHOR_MIDDLE ) penX -= totalAdv * 0.5f;
	else if ( style->textAnchor == R_VTEXT_ANCHOR_END ) penX -= totalAdv;

	for ( p = utf8Text; *p; ++p ) {
		int i;
		for ( i = 0; i < parser->numSvgFontGlyphs; ++i ) {
			svgEmbeddedGlyph_t *eg = &parser->svgFontGlyphs[i];
			if ( eg->unicode[0] == *p && eg->unicode[1] == '\0' && eg->pathData ) {
				int startPath = shape->numPaths;
				int k, pt;
				svgParsePathData( shape, eg->pathData );
				for ( k = startPath; k < shape->numPaths; ++k ) {
					svgSubpath_t *sp = &shape->paths[k];
					for ( pt = 0; pt < sp->numPts; ++pt ) {
						sp->pts[pt * 2 + 0] = penX + sp->pts[pt * 2 + 0] * scale;
						sp->pts[pt * 2 + 1] = penY - sp->pts[pt * 2 + 1] * scale;
					}
				}
				penX += eg->horizAdvX * scale + style->letterSpacing;
				break;
			}
		}
	}
	parser->textPenX = penX;
	return 1;
}

static void svgHandleTextContent( svgParser_t *parser, const char *rawStart, const char *rawEnd ) {
	char *decoded;
	const char *s;
	char *d;
	int lastWasWS = 1;
	svgAttrib_t *attr;
	rVectorTextStyle_t style;
	svgShape_t *shape;
	svgTextSinkCtx_t ctx;
	rVectorOutlineSink_t sink;
	float nextX;

	if ( parser->textDepth <= 0 || !rawStart || rawEnd <= rawStart ) {
		return;
	}
	decoded = (char *)malloc( (size_t)( rawEnd - rawStart ) + 1u );
	if ( !decoded ) return;

	s = rawStart;
	d = decoded;
	while ( s < rawEnd ) {
		unsigned char c = (unsigned char)*s;
		if ( c == '&' ) {
			if ( s + 5 <= rawEnd && strncmp( s, "&amp;", 5 ) == 0 ) { c = '&'; s += 5; }
			else if ( s + 4 <= rawEnd && strncmp( s, "&lt;", 4 ) == 0 ) { c = '<'; s += 4; }
			else if ( s + 4 <= rawEnd && strncmp( s, "&gt;", 4 ) == 0 ) { c = '>'; s += 4; }
			else if ( s + 6 <= rawEnd && strncmp( s, "&quot;", 6 ) == 0 ) { c = '"'; s += 6; }
			else if ( s + 6 <= rawEnd && strncmp( s, "&apos;", 6 ) == 0 ) { c = '\''; s += 6; }
			else if ( s + 4 <= rawEnd && s[1] == '#' ) {
				char *endNum = NULL;
				long cp = ( s[2] == 'x' || s[2] == 'X' ) ? strtol( s + 3, &endNum, 16 ) : strtol( s + 2, &endNum, 10 );
				if ( endNum && endNum < rawEnd && *endNum == ';' && cp > 0 && cp <= 0x10ffff ) {
					s = endNum + 1;
					if ( cp < 0x80 ) {
						*d++ = (char)cp;
						lastWasWS = 0;
						continue;
					} else if ( cp < 0x800 ) {
						*d++ = (char)( 0xC0 | ( cp >> 6 ) );
						*d++ = (char)( 0x80 | ( cp & 0x3F ) );
						lastWasWS = 0;
						continue;
					} else if ( cp < 0x10000 ) {
						*d++ = (char)( 0xE0 | ( cp >> 12 ) );
						*d++ = (char)( 0x80 | ( ( cp >> 6 ) & 0x3F ) );
						*d++ = (char)( 0x80 | ( cp & 0x3F ) );
						lastWasWS = 0;
						continue;
					} else {
						*d++ = (char)( 0xF0 | ( cp >> 18 ) );
						*d++ = (char)( 0x80 | ( ( cp >> 12 ) & 0x3F ) );
						*d++ = (char)( 0x80 | ( ( cp >> 6 ) & 0x3F ) );
						*d++ = (char)( 0x80 | ( cp & 0x3F ) );
						lastWasWS = 0;
						continue;
					}
				}
				++s;
			} else {
				++s;
			}
		} else {
			++s;
		}
		if ( c == '\r' || c == '\n' || c == '\t' || c == ' ' ) {
			if ( !lastWasWS ) {
				*d++ = ' ';
				lastWasWS = 1;
			}
		} else {
			*d++ = (char)c;
			lastWasWS = 0;
		}
	}
	while ( d > decoded && d[-1] == ' ' ) --d;
	*d = '\0';
	if ( decoded[0] == '\0' ) {
		free( decoded );
		return;
	}

	attr = &parser->stack[parser->stackDepth];
	shape = svgCreateShape( parser );
	if ( !shape ) {
		free( decoded );
		return;
	}

	style = attr->textStyle;
	if ( !parser->textSpanHasExplicitX && parser->textDepth > 1 ) {
		style.textAnchor = R_VTEXT_ANCHOR_START;
	}

	ctx.shape = shape;
	ctx.cur = NULL;
	sink.moveTo = svgTextSinkMoveTo;
	sink.lineTo = svgTextSinkLineTo;
	sink.quadTo = svgTextSinkQuadTo;
	sink.cubicTo = svgTextSinkCubicTo;
	sink.closePath = svgTextSinkClosePath;
	sink.userPtr = &ctx;

	nextX = parser->textPenX;
	if ( parser->numSvgFontGlyphs > 0 && svgEmitEmbeddedSvgFontRun( parser, shape, decoded, &style ) ) {
		svgComputeShapeBounds( shape );
	} else if ( R_VectorFontDecomposeSvgRun( decoded, &style, parser->textPenX, parser->textPenY, &sink, &nextX ) ) {
		parser->textPenX = nextX;
		svgComputeShapeBounds( shape );
	}
	parser->textSpanJustStarted = 0;
	free( decoded );
}

static void svgHandleElementEnd( svgParser_t *parser, const char *tag ) {
	if ( svgStricmp( tag, "defs" ) == 0 ) {
		if ( parser->defsDepth > 0 ) --parser->defsDepth;
		return;
	}
	if ( svgStricmp( tag, "linearGradient" ) == 0 || svgStricmp( tag, "radialGradient" ) == 0 ) {
		parser->activeGradIdx = -1;
		return;
	}
	if ( svgStricmp( tag, "text" ) == 0 || svgStricmp( tag, "tspan" ) == 0 ) {
		if ( parser->textDepth > 0 ) --parser->textDepth;
		return;
	}
}

static void svgPushAttrib( svgParser_t *parser ) {
	if ( parser->stackDepth + 1 < SVG_MAX_ATTRIB_STACK ) {
		parser->stack[parser->stackDepth + 1] = parser->stack[parser->stackDepth];
		++parser->stackDepth;
	}
}

static void svgPopAttrib( svgParser_t *parser ) {
	if ( parser->stackDepth > 0 ) {
		--parser->stackDepth;
	}
}

static svgDocument_t *svgParseDocument( const char *data, int dataLength, int dimensionsOnly ) {
	svgParser_t parser;
	char *buf;
	char *p;
	char *end;
	int i;
	int sawSvg = 0;

	if ( !data || dataLength <= 0 ) return NULL;

	/* Strip UTF-8 BOM if present. */
	if ( dataLength >= 3 &&
		(unsigned char)data[0] == 0xEF &&
		(unsigned char)data[1] == 0xBB &&
		(unsigned char)data[2] == 0xBF ) {
		data += 3;
		dataLength -= 3;
	}

	buf = (char *)malloc( (size_t)dataLength + 1u );
	if ( !buf ) return NULL;
	memcpy( buf, data, (size_t)dataLength );
	buf[dataLength] = '\0';

	memset( &parser, 0, sizeof( parser ) );
	parser.activeGradIdx = -1;
	parser.doc = (svgDocument_t *)calloc( 1, sizeof( svgDocument_t ) );
	if ( !parser.doc ) {
		free( buf );
		return NULL;
	}
	parser.doc->viewWidth = 64.0f;
	parser.doc->viewHeight = 64.0f;
	svgInitRootAttrib( &parser.stack[0] );

	p = buf;
	end = buf + dataLength;

	while ( p < end ) {
		char *lt = strchr( p, '<' );
		if ( !lt ) break;
		if ( parser.textDepth > 0 && lt > p ) {
			svgHandleTextContent( &parser, p, lt );
		}
		p = lt + 1;
		if ( p >= end ) break;

		if ( strncmp( p, "!--", 3 ) == 0 ) {
			char *closeComment = strstr( p + 3, "-->" );
			if ( !closeComment ) break;
			p = closeComment + 3;
			continue;
		}
		if ( strncmp( p, "![CDATA[", 8 ) == 0 ) {
			char *closeCdata = strstr( p + 8, "]]>" );
			if ( !closeCdata ) break;
			p = closeCdata + 3;
			continue;
		}
		if ( *p == '?' || *p == '!' ) {
			char *gt = strchr( p, '>' );
			if ( !gt ) break;
			p = gt + 1;
			continue;
		}
		if ( *p == '/' ) {
			char *tagStart = p + 1;
			char *tagEnd;
			char *gt;
			while ( tagStart < end && isspace( (unsigned char)*tagStart ) ) ++tagStart;
			tagEnd = tagStart;
			while ( tagEnd < end && *tagEnd != '>' && !isspace( (unsigned char)*tagEnd ) ) ++tagEnd;
			gt = strchr( tagEnd, '>' );
			if ( !gt ) break;
			*tagEnd = '\0';
			svgHandleElementEnd( &parser, tagStart );
			if ( svgStricmp( tagStart, "defs" ) != 0 &&
				svgStricmp( tagStart, "linearGradient" ) != 0 &&
				svgStricmp( tagStart, "radialGradient" ) != 0 &&
				svgStricmp( tagStart, "stop" ) != 0 ) {
				svgPopAttrib( &parser );
			}
			p = gt + 1;
			continue;
		}

		/* Start tag */
		{
			char *tagStart = p;
			char *tagEnd = tagStart;
			svgXmlAttr_t attrs[64];
			int numAttrs = 0;
			int selfClosing = 0;
			int isMetaTag;

			while ( tagEnd < end && !isspace( (unsigned char)*tagEnd ) &&
					*tagEnd != '>' && *tagEnd != '/' ) {
				++tagEnd;
			}
			if ( tagEnd >= end ) break;
			{
				char saved = *tagEnd;
				*tagEnd = '\0';
				p = tagEnd + ( saved == '\0' ? 0 : 1 );

				if ( saved == '/' ) {
					selfClosing = 1;
					while ( p < end && *p != '>' ) ++p;
					if ( p < end && *p == '>' ) ++p;
				} else if ( saved != '>' ) {
					while ( p < end ) {
						char *attrName;
						char *attrNameEnd;
						char *attrVal;
						char quote;

						while ( p < end && isspace( (unsigned char)*p ) ) ++p;
						if ( p >= end ) break;
						if ( *p == '>' ) { ++p; break; }
						if ( *p == '/' ) {
							selfClosing = 1;
							++p;
							while ( p < end && *p != '>' ) ++p;
							if ( p < end && *p == '>' ) ++p;
							break;
						}

						attrName = p;
						attrNameEnd = p;
						while ( attrNameEnd < end && *attrNameEnd != '=' &&
								*attrNameEnd != '>' && !isspace( (unsigned char)*attrNameEnd ) ) {
							++attrNameEnd;
						}
						p = attrNameEnd;
						while ( p < end && isspace( (unsigned char)*p ) ) ++p;
						if ( p >= end || *p != '=' ) {
							*attrNameEnd = '\0';
							continue;
						}
						*attrNameEnd = '\0';
						++p;
						while ( p < end && isspace( (unsigned char)*p ) ) ++p;
						if ( p >= end ) break;
						quote = *p;
						if ( quote == '"' || quote == '\'' ) {
							++p;
							attrVal = p;
							while ( p < end && *p != quote ) ++p;
							if ( p < end ) {
								*p = '\0';
								++p;
							}
						} else {
							attrVal = p;
							while ( p < end && !isspace( (unsigned char)*p ) &&
									*p != '>' && *p != '/' ) {
								++p;
							}
							if ( p < end ) {
								char ch = *p;
								*p = '\0';
								if ( ch == '>' ) {
									if ( numAttrs < 64 ) {
										attrs[numAttrs].name = attrName;
										attrs[numAttrs].value = attrVal;
										++numAttrs;
									}
									++p;
									break;
								}
								if ( ch == '/' ) {
									selfClosing = 1;
								}
								++p;
							}
						}

						if ( numAttrs < 64 ) {
							attrs[numAttrs].name = attrName;
							attrs[numAttrs].value = attrVal;
							++numAttrs;
						}
					}
				} else if ( tagEnd > tagStart && tagEnd[-1] == '/' ) {
					selfClosing = 1;
					tagEnd[-1] = '\0';
				}

				if ( svgStricmp( tagStart, "svg" ) == 0 ) {
					sawSvg = 1;
				}
				isMetaTag = ( svgStricmp( tagStart, "defs" ) == 0 ||
					svgStricmp( tagStart, "linearGradient" ) == 0 ||
					svgStricmp( tagStart, "radialGradient" ) == 0 ||
					svgStricmp( tagStart, "stop" ) == 0 );
				if ( !isMetaTag ) {
					svgPushAttrib( &parser );
				}
				svgHandleElementStart( &parser, tagStart, attrs, numAttrs );
				/* The PNG cache only needs the viewport to check raster size.
				   Do not flatten any paths or build glyphs on a warm load. */
				if ( dimensionsOnly && sawSvg ) break;
				if ( selfClosing ) {
					svgHandleElementEnd( &parser, tagStart );
					if ( !isMetaTag ) {
						svgPopAttrib( &parser );
					}
				}
			}
		}
	}

	svgResolveGradients( &parser );
	for ( i = 0; i < parser.doc->numShapes; ++i ) {
		svgShape_t *s = &parser.doc->shapes[i];
		if ( s->fillUrl[0] ) {
			int idx = svgFindOrCreateGradIndex( &parser, s->fillUrl );
			if ( idx >= 0 ) {
				s->fill.type = parser.doc->gradients[idx].type;
				s->fill.gradientIndex = idx;
				s->fill.color.r = 255;
				s->fill.color.g = 255;
				s->fill.color.b = 255;
				s->fill.color.a = svgClampU8( 255.0f * s->fillOpacity * s->opacity );
			} else {
				s->fill.type = SVG_PAINT_NONE;
			}
		}
		if ( s->strokeUrl[0] ) {
			int idx = svgFindOrCreateGradIndex( &parser, s->strokeUrl );
			if ( idx >= 0 ) {
				s->stroke.type = parser.doc->gradients[idx].type;
				s->stroke.gradientIndex = idx;
				s->stroke.color.r = 255;
				s->stroke.color.g = 255;
				s->stroke.color.b = 255;
				s->stroke.color.a = svgClampU8( 255.0f * s->strokeOpacity * s->opacity );
			} else {
				s->stroke.type = SVG_PAINT_NONE;
			}
		}
	}

	for ( i = 0; i < parser.numGradDefs; ++i ) {
		free( parser.gradDefs[i].stops );
	}
	free( parser.gradDefs );
	for ( i = 0; i < parser.numSvgFontGlyphs; ++i ) {
		free( parser.svgFontGlyphs[i].pathData );
	}
	free( parser.svgFontGlyphs );
	free( buf );

	if ( !sawSvg ) {
		R_SVGFree( parser.doc );
		return NULL;
	}
	return parser.doc;
}

svgDocument_t *R_SVGParse( const char *data, int dataLength ) {
	return svgParseDocument( data, dataLength, 0 );
}

int R_SVGReadDimensions( const char *data, int dataLength, int defaultSize, int maxDim,
	int *width, int *height ) {
	svgDocument_t *header = svgParseDocument( data, dataLength, 1 );
	if ( !header ) return 0;
	R_SVGGetDimensions( header, defaultSize, maxDim, width, height );
	R_SVGFree( header );
	return 1;
}

void R_SVGFree( svgDocument_t *doc ) {
	int i, j;
	if ( !doc ) return;
	for ( i = 0; i < doc->numShapes; ++i ) {
		for ( j = 0; j < doc->shapes[i].numPaths; ++j ) {
			free( doc->shapes[i].paths[j].pts );
		}
		free( doc->shapes[i].paths );
	}
	free( doc->shapes );
	for ( i = 0; i < doc->numGradients; ++i ) {
		free( doc->gradients[i].stops );
	}
	free( doc->gradients );
	free( doc );
}

void R_SVGGetDimensions( const svgDocument_t *doc, int defaultSize, int maxDim,
	int *outWidth, int *outHeight ) {
	float w, h;
	int iw, ih;
	if ( defaultSize < 1 ) defaultSize = 64;
	if ( maxDim < 1 ) maxDim = 1024;
	if ( !doc ) {
		if ( outWidth ) *outWidth = defaultSize;
		if ( outHeight ) *outHeight = defaultSize;
		return;
	}
	w = ( doc->width > 0.0f ) ? doc->width : ( doc->viewWidth > 0.0f ? doc->viewWidth : (float)defaultSize );
	h = ( doc->height > 0.0f ) ? doc->height : ( doc->viewHeight > 0.0f ? doc->viewHeight : (float)defaultSize );
	iw = (int)ceilf( w );
	ih = (int)ceilf( h );
	if ( iw < 1 ) iw = 1;
	if ( ih < 1 ) ih = 1;
	if ( iw > maxDim || ih > maxDim ) {
		float scale = (float)maxDim / (float)( iw > ih ? iw : ih );
		iw = (int)floorf( (float)iw * scale + 0.5f );
		ih = (int)floorf( (float)ih * scale + 0.5f );
		if ( iw < 1 ) iw = 1;
		if ( ih < 1 ) ih = 1;
	}
	if ( outWidth ) *outWidth = iw;
	if ( outHeight ) *outHeight = ih;
}

/* ------------------------------------------------------------------------- */
/* Flattening, Stroke Expansion & Analytical Scanline Rasterizer             */
/* ------------------------------------------------------------------------- */

typedef struct {
	float x, y;
} svgPt_t;

typedef struct {
	svgPt_t *pts;
	int numPts;
	int capPts;
	int closed;
} svgPoly_t;

typedef struct {
	svgPoly_t *polys;
	int numPolys;
	int capPolys;
} svgPolyList_t;

typedef struct {
	float x0, y0, x1, y1;
	int dir; /* +1 downward, -1 upward */
} svgEdge_t;

typedef struct {
	float *samples; /* premultiplied RGBA float buffer: width * height * 4 */
	int width;
	int height;
	svgEdge_t *edges;
	int numEdges;
	int capEdges;
	float *activeX;
	int *activeDir;
	int capActive;
	float *coverage; /* width */
} svgRasterizer_t;

static int svgPolyAppendPt( svgPoly_t *poly, float x, float y ) {
	if ( poly->numPts > 0 ) {
		svgPt_t prev = poly->pts[poly->numPts - 1];
		if ( fabsf( prev.x - x ) < 1e-4f && fabsf( prev.y - y ) < 1e-4f ) {
			return 1;
		}
	}
	if ( poly->numPts >= poly->capPts ) {
		int newCap = poly->capPts ? poly->capPts * 2 : 32;
		svgPt_t *newArr = (svgPt_t *)realloc( poly->pts, (size_t)newCap * sizeof( svgPt_t ) );
		if ( !newArr ) return 0;
		poly->pts = newArr;
		poly->capPts = newCap;
	}
	poly->pts[poly->numPts].x = x;
	poly->pts[poly->numPts].y = y;
	++poly->numPts;
	return 1;
}

static svgPoly_t *svgPolyListAdd( svgPolyList_t *list ) {
	svgPoly_t *p;
	if ( list->numPolys >= list->capPolys ) {
		int newCap = list->capPolys ? list->capPolys * 2 : 8;
		svgPoly_t *newArr = (svgPoly_t *)realloc( list->polys, (size_t)newCap * sizeof( svgPoly_t ) );
		if ( !newArr ) return NULL;
		list->polys = newArr;
		list->capPolys = newCap;
	}
	p = &list->polys[list->numPolys++];
	memset( p, 0, sizeof( *p ) );
	return p;
}

static void svgPolyListFree( svgPolyList_t *list ) {
	int i;
	for ( i = 0; i < list->numPolys; ++i ) {
		free( list->polys[i].pts );
	}
	free( list->polys );
	memset( list, 0, sizeof( *list ) );
}

static void svgFlattenCubic( svgPoly_t *poly, float x1, float y1,
	float x2, float y2, float x3, float y3, float x4, float y4,
	float tolSq, int depth ) {
	float dx = x4 - x1;
	float dy = y4 - y1;
	float d2 = fabsf( ( x2 - x4 ) * dy - ( y2 - y4 ) * dx );
	float d3 = fabsf( ( x3 - x4 ) * dy - ( y3 - y4 ) * dx );
	float d = d2 + d3;

	if ( depth >= SVG_MAX_FLATTEN_DEPTH || d * d <= tolSq * ( dx * dx + dy * dy + 1e-6f ) ) {
		svgPolyAppendPt( poly, x4, y4 );
		return;
	}

	{
		float x12 = ( x1 + x2 ) * 0.5f;
		float y12 = ( y1 + y2 ) * 0.5f;
		float x23 = ( x2 + x3 ) * 0.5f;
		float y23 = ( y2 + y3 ) * 0.5f;
		float x34 = ( x3 + x4 ) * 0.5f;
		float y34 = ( y3 + y4 ) * 0.5f;
		float x123 = ( x12 + x23 ) * 0.5f;
		float y123 = ( y12 + y23 ) * 0.5f;
		float x234 = ( x23 + x34 ) * 0.5f;
		float y234 = ( y23 + y34 ) * 0.5f;
		float x1234 = ( x123 + x234 ) * 0.5f;
		float y1234 = ( y123 + y234 ) * 0.5f;

		svgFlattenCubic( poly, x1, y1, x12, y12, x123, y123, x1234, y1234, tolSq, depth + 1 );
		svgFlattenCubic( poly, x1234, y1234, x234, y234, x34, y34, x4, y4, tolSq, depth + 1 );
	}
}

static void svgBuildFlattenedPolys( const svgShape_t *shape, const float *viewXform,
	svgPolyList_t *outList ) {
	float combined[6];
	int p, i;
	const float tolSq = 0.15f * 0.15f;

	memcpy( combined, shape->xform, sizeof( combined ) );
	svgXformMultiply( combined, viewXform );

	for ( p = 0; p < shape->numPaths; ++p ) {
		const svgSubpath_t *sp = &shape->paths[p];
		svgPoly_t *poly;
		float sx, sy;
		if ( sp->numPts <= 0 ) continue;
		poly = svgPolyListAdd( outList );
		if ( !poly ) return;
		poly->closed = sp->closed;
		svgXformPoint( &sx, &sy, sp->pts[0], sp->pts[1], combined );
		svgPolyAppendPt( poly, sx, sy );
		for ( i = 1; i + 2 < sp->numPts; i += 3 ) {
			float x1, y1, x2, y2, x3, y3, x4, y4;
			x1 = poly->pts[poly->numPts - 1].x;
			y1 = poly->pts[poly->numPts - 1].y;
			svgXformPoint( &x2, &y2, sp->pts[( i + 0 ) * 2], sp->pts[( i + 0 ) * 2 + 1], combined );
			svgXformPoint( &x3, &y3, sp->pts[( i + 1 ) * 2], sp->pts[( i + 1 ) * 2 + 1], combined );
			svgXformPoint( &x4, &y4, sp->pts[( i + 2 ) * 2], sp->pts[( i + 2 ) * 2 + 1], combined );
			svgFlattenCubic( poly, x1, y1, x2, y2, x3, y3, x4, y4, tolSq, 0 );
		}
		if ( poly->closed && poly->numPts > 1 ) {
			if ( fabsf( poly->pts[0].x - poly->pts[poly->numPts - 1].x ) < 1e-4f &&
				fabsf( poly->pts[0].y - poly->pts[poly->numPts - 1].y ) < 1e-4f ) {
				--poly->numPts;
			}
		}
	}
}

/* Emit a round arc fan into poly around center (cx, cy) from angle a0 to a1. */
static void svgStrokeAddArc( svgPoly_t *poly, float cx, float cy, float r,
	double a0, double a1 ) {
	double da = a1 - a0;
	int steps, i;
	while ( da > SVG_PI ) da -= 2.0 * SVG_PI;
	while ( da < -SVG_PI ) da += 2.0 * SVG_PI;
	steps = (int)ceil( fabs( da ) * (double)fmaxf( r, 1.0f ) / 1.25 );
	if ( steps < 2 ) steps = 2;
	if ( steps > 64 ) steps = 64;
	for ( i = 1; i < steps; ++i ) {
		double a = a0 + da * ( (double)i / (double)steps );
		svgPolyAppendPt( poly, cx + r * (float)cos( a ), cy + r * (float)sin( a ) );
	}
}

static void svgStrokeAddCap( svgPoly_t *poly, svgPt_t p, float nx, float ny,
	float dx, float dy, float hw, svgLineCap_t cap ) {
	if ( cap == SVG_CAP_SQUARE ) {
		svgPolyAppendPt( poly, p.x + nx * hw + dx * hw, p.y + ny * hw + dy * hw );
		svgPolyAppendPt( poly, p.x - nx * hw + dx * hw, p.y - ny * hw + dy * hw );
	} else if ( cap == SVG_CAP_ROUND ) {
		double a0 = atan2( (double)ny, (double)nx );
		double a1 = atan2( (double)-ny, (double)-nx );
		double cross = (double)nx * (double)dy - (double)ny * (double)dx;
		svgPolyAppendPt( poly, p.x + nx * hw, p.y + ny * hw );
		if ( cross > 0.0 ) {
			if ( a1 < a0 ) a1 += 2.0 * SVG_PI;
		} else {
			if ( a1 > a0 ) a1 -= 2.0 * SVG_PI;
		}
		svgStrokeAddArc( poly, p.x, p.y, hw, a0, a1 );
		svgPolyAppendPt( poly, p.x - nx * hw, p.y - ny * hw );
	} else {
		svgPolyAppendPt( poly, p.x + nx * hw, p.y + ny * hw );
		svgPolyAppendPt( poly, p.x - nx * hw, p.y - ny * hw );
	}
}

static void svgStrokeEmitJoin( svgPoly_t *poly, svgPt_t p,
	float n0x, float n0y, float n1x, float n1y,
	float hw, svgLineJoin_t join, float miterLimit, int isOuterSide ) {
	float cross = n0x * n1y - n0y * n1x;
	float dot = n0x * n1x + n0y * n1y;
	int isOuter = isOuterSide ? ( cross > 1e-4f ) : ( cross < -1e-4f );
	if ( !isOuter ) {
		svgPolyAppendPt( poly, p.x + n0x * hw, p.y + n0y * hw );
		svgPolyAppendPt( poly, p.x + n1x * hw, p.y + n1y * hw );
		return;
	}
	svgPolyAppendPt( poly, p.x + n0x * hw, p.y + n0y * hw );
	if ( join == SVG_JOIN_ROUND ) {
		double a0 = atan2( (double)n0y, (double)n0x );
		double a1 = atan2( (double)n1y, (double)n1x );
		if ( isOuterSide ) {
			if ( a1 < a0 ) a1 += 2.0 * SVG_PI;
		} else {
			if ( a1 > a0 ) a1 -= 2.0 * SVG_PI;
		}
		svgStrokeAddArc( poly, p.x, p.y, hw, a0, a1 );
	} else if ( join == SVG_JOIN_MITER ) {
		float denom = 1.0f + dot;
		if ( denom > 1e-4f ) {
			float mx = ( n0x + n1x ) / denom;
			float my = ( n0y + n1y ) / denom;
			float miterLen = sqrtf( mx * mx + my * my );
			if ( miterLen <= miterLimit ) {
				svgPolyAppendPt( poly, p.x + mx * hw, p.y + my * hw );
			}
		}
	}
	svgPolyAppendPt( poly, p.x + n1x * hw, p.y + n1y * hw );
}

static void svgExpandStrokePolys( const svgPolyList_t *src, float strokeWidthPx,
	svgLineCap_t cap, svgLineJoin_t join, float miterLimit, svgPolyList_t *out ) {
	float hw = strokeWidthPx * 0.5f;
	int p;
	if ( hw <= 0.0f ) return;

	for ( p = 0; p < src->numPolys; ++p ) {
		const svgPoly_t *sp = &src->polys[p];
		int n = sp->numPts;
		svgPt_t *dirs;
		int i;

		if ( n < 1 ) continue;
		if ( n == 1 ) {
			if ( cap == SVG_CAP_ROUND ) {
				svgPoly_t *dot = svgPolyListAdd( out );
				if ( dot ) {
					dot->closed = 1;
					svgPolyAppendPt( dot, sp->pts[0].x + hw, sp->pts[0].y );
					svgStrokeAddArc( dot, sp->pts[0].x, sp->pts[0].y, hw, 0.0, 2.0 * SVG_PI );
				}
			}
			continue;
		}

		dirs = (svgPt_t *)malloc( (size_t)n * sizeof( svgPt_t ) );
		if ( !dirs ) return;
		for ( i = 0; i < ( sp->closed ? n : n - 1 ); ++i ) {
			int j = ( i + 1 ) % n;
			float dx = sp->pts[j].x - sp->pts[i].x;
			float dy = sp->pts[j].y - sp->pts[i].y;
			float len = sqrtf( dx * dx + dy * dy );
			if ( len > 1e-6f ) {
				dirs[i].x = dx / len;
				dirs[i].y = dy / len;
			} else {
				dirs[i].x = ( i > 0 ) ? dirs[i - 1].x : 1.0f;
				dirs[i].y = ( i > 0 ) ? dirs[i - 1].y : 0.0f;
			}
		}

		if ( sp->closed ) {
			svgPoly_t *outer = svgPolyListAdd( out );
			svgPoly_t *inner = svgPolyListAdd( out );
			if ( outer && inner ) {
				outer->closed = 1;
				inner->closed = 1;
				for ( i = 0; i < n; ++i ) {
					int prev = ( i + n - 1 ) % n;
					float n0x = -dirs[prev].y, n0y = dirs[prev].x;
					float n1x = -dirs[i].y, n1y = dirs[i].x;
					svgStrokeEmitJoin( outer, sp->pts[i], n0x, n0y, n1x, n1y, hw, join, miterLimit, 1 );
				}
				for ( i = n - 1; i >= 0; --i ) {
					int prev = ( i + n - 1 ) % n;
					float n0x = dirs[i].y, n0y = -dirs[i].x;
					float n1x = dirs[prev].y, n1y = -dirs[prev].x;
					svgStrokeEmitJoin( inner, sp->pts[i], n0x, n0y, n1x, n1y, hw, join, miterLimit, 1 );
				}
			}
		} else {
			svgPoly_t *poly = svgPolyListAdd( out );
			if ( poly ) {
				poly->closed = 1;
				/* Forward side */
				for ( i = 1; i < n - 1; ++i ) {
					float n0x = -dirs[i - 1].y, n0y = dirs[i - 1].x;
					float n1x = -dirs[i].y, n1y = dirs[i].x;
					svgStrokeEmitJoin( poly, sp->pts[i], n0x, n0y, n1x, n1y, hw, join, miterLimit, 1 );
				}
				/* End cap at n-1 */
				svgStrokeAddCap( poly, sp->pts[n - 1],
					-dirs[n - 2].y, dirs[n - 2].x, dirs[n - 2].x, dirs[n - 2].y, hw, cap );
				/* Backward side */
				for ( i = n - 2; i >= 1; --i ) {
					float n0x = dirs[i].y, n0y = -dirs[i].x;
					float n1x = dirs[i - 1].y, n1y = -dirs[i - 1].x;
					svgStrokeEmitJoin( poly, sp->pts[i], n0x, n0y, n1x, n1y, hw, join, miterLimit, 1 );
				}
				/* Start cap at 0 */
				svgStrokeAddCap( poly, sp->pts[0],
					dirs[0].y, -dirs[0].x, -dirs[0].x, -dirs[0].y, hw, cap );
			}
		}
		free( dirs );
	}
}

static int svgRastAddEdge( svgRasterizer_t *r, float x0, float y0, float x1, float y1 ) {
	svgEdge_t *e;
	if ( fabsf( y0 - y1 ) < 1e-5f ) return 1;
	if ( r->numEdges >= r->capEdges ) {
		int newCap = r->capEdges ? r->capEdges * 2 : 128;
		svgEdge_t *newArr = (svgEdge_t *)realloc( r->edges, (size_t)newCap * sizeof( svgEdge_t ) );
		if ( !newArr ) return 0;
		r->edges = newArr;
		r->capEdges = newCap;
	}
	e = &r->edges[r->numEdges++];
	if ( y0 < y1 ) {
		e->x0 = x0; e->y0 = y0;
		e->x1 = x1; e->y1 = y1;
		e->dir = 1;
	} else {
		e->x0 = x1; e->y0 = y1;
		e->x1 = x0; e->y1 = y0;
		e->dir = -1;
	}
	return 1;
}

static void svgRastBuildEdges( svgRasterizer_t *r, const svgPolyList_t *list ) {
	int p, i;
	r->numEdges = 0;
	for ( p = 0; p < list->numPolys; ++p ) {
		const svgPoly_t *poly = &list->polys[p];
		int n = poly->numPts;
		if ( n < 2 ) continue;
		for ( i = 0; i < n; ++i ) {
			int j = ( i + 1 ) % n;
			svgRastAddEdge( r, poly->pts[i].x, poly->pts[i].y, poly->pts[j].x, poly->pts[j].y );
		}
	}
}

static void svgSortActiveEdges( float *xs, int *dirs, int count ) {
	int i, j;
	for ( i = 1; i < count; ++i ) {
		float kx = xs[i];
		int kd = dirs[i];
		j = i - 1;
		while ( j >= 0 && xs[j] > kx ) {
			xs[j + 1] = xs[j];
			dirs[j + 1] = dirs[j];
			--j;
		}
		xs[j + 1] = kx;
		dirs[j + 1] = kd;
	}
}

static svgColor_t svgSampleGradient( const svgGradient_t *grad, const float *shapeBounds,
	const float *invTotalXform, float px, float py ) {
	float ux, uy, gx, gy, t = 0.0f;
	svgColor_t out = { 0, 0, 0, 255 };
	int i;

	if ( !grad || grad->numStops <= 0 ) return out;
	if ( grad->numStops == 1 ) return grad->stops[0].color;

	svgXformPoint( &ux, &uy, px, py, invTotalXform );
	if ( grad->objectBoundingBox ) {
		float bw = shapeBounds[2] - shapeBounds[0];
		float bh = shapeBounds[3] - shapeBounds[1];
		ux = ( bw > 1e-5f ) ? ( ux - shapeBounds[0] ) / bw : 0.0f;
		uy = ( bh > 1e-5f ) ? ( uy - shapeBounds[1] ) / bh : 0.0f;
	}
	{
		float invG[6];
		svgXformInverse( invG, grad->xform );
		svgXformPoint( &gx, &gy, ux, uy, invG );
	}

	if ( grad->type == SVG_PAINT_LINEAR_GRADIENT ) {
		float dx = grad->x2 - grad->x1;
		float dy = grad->y2 - grad->y1;
		float lenSq = dx * dx + dy * dy;
		t = ( lenSq > 1e-8f ) ? ( ( gx - grad->x1 ) * dx + ( gy - grad->y1 ) * dy ) / lenSq : 0.0f;
	} else {
		float dx = gx - grad->cx;
		float dy = gy - grad->cy;
		t = ( grad->r > 1e-6f ) ? sqrtf( dx * dx + dy * dy ) / grad->r : 0.0f;
	}

	if ( grad->spread == SVG_SPREAD_REPEAT ) {
		t = t - floorf( t );
	} else if ( grad->spread == SVG_SPREAD_REFLECT ) {
		float s = fmodf( fabsf( t ), 2.0f );
		t = ( s > 1.0f ) ? ( 2.0f - s ) : s;
	} else {
		t = svgClampf( t, 0.0f, 1.0f );
	}

	if ( t <= grad->stops[0].offset ) return grad->stops[0].color;
	if ( t >= grad->stops[grad->numStops - 1].offset ) return grad->stops[grad->numStops - 1].color;
	for ( i = 0; i < grad->numStops - 1; ++i ) {
		const svgGradientStop_t *s0 = &grad->stops[i];
		const svgGradientStop_t *s1 = &grad->stops[i + 1];
		if ( t >= s0->offset && t <= s1->offset ) {
			float span = s1->offset - s0->offset;
			float f = ( span > 1e-6f ) ? ( t - s0->offset ) / span : 0.0f;
			out.r = svgClampU8( (float)s0->color.r + f * ( (float)s1->color.r - (float)s0->color.r ) );
			out.g = svgClampU8( (float)s0->color.g + f * ( (float)s1->color.g - (float)s0->color.g ) );
			out.b = svgClampU8( (float)s0->color.b + f * ( (float)s1->color.b - (float)s0->color.b ) );
			out.a = svgClampU8( (float)s0->color.a + f * ( (float)s1->color.a - (float)s0->color.a ) );
			return out;
		}
	}
	return grad->stops[grad->numStops - 1].color;
}

static void svgFillSpanCov( float *cov, int width, float x0, float x1, float weight ) {
	int ix0, ix1, x;
	if ( x1 <= 0.0f || x0 >= (float)width || x1 <= x0 ) return;
	if ( x0 < 0.0f ) x0 = 0.0f;
	if ( x1 > (float)width ) x1 = (float)width;
	ix0 = (int)floorf( x0 );
	ix1 = (int)floorf( x1 );
	if ( ix0 == ix1 ) {
		if ( ix0 >= 0 && ix0 < width ) {
			cov[ix0] += ( x1 - x0 ) * weight;
		}
		return;
	}
	if ( ix0 >= 0 && ix0 < width ) {
		cov[ix0] += ( (float)( ix0 + 1 ) - x0 ) * weight;
	}
	for ( x = ix0 + 1; x < ix1; ++x ) {
		if ( x >= 0 && x < width ) {
			cov[x] += weight;
		}
	}
	if ( ix1 >= 0 && ix1 < width ) {
		cov[ix1] += ( x1 - (float)ix1 ) * weight;
	}
}

static void svgRasterizeEdges( svgRasterizer_t *r, const svgDocument_t *doc,
	const svgShape_t *shape, const svgPaint_t *paint, svgFillRule_t fillRule,
	const float *invTotalXform ) {
	int y, sub, e, x;
	int minY = r->height, maxY = -1;
	const float subWeight = 1.0f / (float)SVG_MAX_SCANLINE_SUB;
	const svgGradient_t *grad = NULL;

	if ( r->numEdges == 0 || paint->type == SVG_PAINT_NONE ) return;
	if ( paint->type == SVG_PAINT_LINEAR_GRADIENT || paint->type == SVG_PAINT_RADIAL_GRADIENT ) {
		if ( paint->gradientIndex >= 0 && paint->gradientIndex < doc->numGradients ) {
			grad = &doc->gradients[paint->gradientIndex];
		}
	}

	for ( e = 0; e < r->numEdges; ++e ) {
		int ey0 = (int)floorf( r->edges[e].y0 );
		int ey1 = (int)ceilf( r->edges[e].y1 );
		if ( ey0 < minY ) minY = ey0;
		if ( ey1 > maxY ) maxY = ey1;
	}
	if ( minY < 0 ) minY = 0;
	if ( maxY >= r->height ) maxY = r->height - 1;
	if ( minY > maxY ) return;

	if ( r->numEdges > r->capActive ) {
		float *nx = (float *)realloc( r->activeX, (size_t)r->numEdges * sizeof( float ) );
		int *nd = (int *)realloc( r->activeDir, (size_t)r->numEdges * sizeof( int ) );
		if ( !nx || !nd ) {
			free( nx );
			free( nd );
			return;
		}
		r->activeX = nx;
		r->activeDir = nd;
		r->capActive = r->numEdges;
	}

	for ( y = minY; y <= maxY; ++y ) {
		memset( r->coverage, 0, (size_t)r->width * sizeof( float ) );
		for ( sub = 0; sub < SVG_MAX_SCANLINE_SUB; ++sub ) {
			float sy = (float)y + ( (float)sub + 0.5f ) / (float)SVG_MAX_SCANLINE_SUB;
			int activeCount = 0;
			int winding = 0;
			int i;

			for ( e = 0; e < r->numEdges; ++e ) {
				const svgEdge_t *edge = &r->edges[e];
				if ( sy >= edge->y0 && sy < edge->y1 ) {
					float t = ( sy - edge->y0 ) / ( edge->y1 - edge->y0 );
					r->activeX[activeCount] = edge->x0 + t * ( edge->x1 - edge->x0 );
					r->activeDir[activeCount] = edge->dir;
					++activeCount;
				}
			}
			if ( activeCount < 2 ) continue;
			svgSortActiveEdges( r->activeX, r->activeDir, activeCount );

			for ( i = 0; i < activeCount - 1; ++i ) {
				int inside;
				if ( fillRule == SVG_FILL_EVENODD ) {
					winding ^= 1;
					inside = winding;
				} else {
					winding += r->activeDir[i];
					inside = ( winding != 0 );
				}
				if ( inside ) {
					svgFillSpanCov( r->coverage, r->width, r->activeX[i], r->activeX[i + 1], subWeight );
				}
			}
		}

		/* Composite scanline over premultiplied accumulation buffer. */
		{
			float *row = &r->samples[(size_t)y * (size_t)r->width * 4u];
			for ( x = 0; x < r->width; ++x ) {
				float cov = r->coverage[x];
				svgColor_t col;
				float srcA, invA, sr, sg, sb;
				if ( cov <= 1e-5f ) continue;
				if ( cov > 1.0f ) cov = 1.0f;

				if ( grad ) {
					col = svgSampleGradient( grad, shape->bounds, invTotalXform,
						(float)x + 0.5f, (float)y + 0.5f );
					srcA = ( (float)col.a / 255.0f ) * ( (float)paint->color.a / 255.0f ) * cov;
				} else {
					col = paint->color;
					srcA = ( (float)col.a / 255.0f ) * cov;
				}
				if ( srcA <= 1e-5f ) continue;

				sr = ( (float)col.r / 255.0f ) * srcA;
				sg = ( (float)col.g / 255.0f ) * srcA;
				sb = ( (float)col.b / 255.0f ) * srcA;
				invA = 1.0f - srcA;

				row[x * 4 + 0] = sr + row[x * 4 + 0] * invA;
				row[x * 4 + 1] = sg + row[x * 4 + 1] * invA;
				row[x * 4 + 2] = sb + row[x * 4 + 2] * invA;
				row[x * 4 + 3] = srcA + row[x * 4 + 3] * invA;
			}
		}
	}
}

int R_SVGRasterize( const svgDocument_t *doc, int width, int height,
	uint8_t *rgbaOut, int strideBytes ) {
	float viewXform[6];
	float sx, sy, uniformScale, tx, ty;
	svgRasterizer_t r;
	int i, x, y;

	if ( !doc || width <= 0 || height <= 0 || !rgbaOut ) return 0;
	if ( strideBytes <= 0 ) strideBytes = width * 4;
	if ( strideBytes < width * 4 ) return 0;

	memset( &r, 0, sizeof( r ) );
	r.width = width;
	r.height = height;
	r.samples = (float *)calloc( (size_t)width * (size_t)height * 4u, sizeof( float ) );
	r.coverage = (float *)malloc( (size_t)width * sizeof( float ) );
	if ( !r.samples || !r.coverage ) {
		free( r.samples );
		free( r.coverage );
		return 0;
	}

	{
		float vbW = ( doc->viewWidth > 0.0f ) ? doc->viewWidth : 64.0f;
		float vbH = ( doc->viewHeight > 0.0f ) ? doc->viewHeight : 64.0f;
		if ( doc->preserveAspectNone ) {
			sx = (float)width / vbW;
			sy = (float)height / vbH;
			tx = -doc->viewMinX * sx;
			ty = -doc->viewMinY * sy;
			uniformScale = ( sx + sy ) * 0.5f;
		} else {
			float s = ( (float)width / vbW < (float)height / vbH )
				? ( (float)width / vbW )
				: ( (float)height / vbH );
			sx = sy = uniformScale = s;
			tx = ( (float)width - vbW * s ) * 0.5f - doc->viewMinX * s;
			ty = ( (float)height - vbH * s ) * 0.5f - doc->viewMinY * s;
		}
		viewXform[0] = sx; viewXform[1] = 0.0f;
		viewXform[2] = 0.0f; viewXform[3] = sy;
		viewXform[4] = tx; viewXform[5] = ty;
	}

	for ( i = 0; i < doc->numShapes; ++i ) {
		const svgShape_t *shape = &doc->shapes[i];
		svgPolyList_t fillPolys;
		float totalXform[6], invTotalXform[6];

		if ( !shape->visible || shape->numPaths == 0 ) continue;
		memset( &fillPolys, 0, sizeof( fillPolys ) );

		memcpy( totalXform, shape->xform, sizeof( totalXform ) );
		svgXformMultiply( totalXform, viewXform );
		svgXformInverse( invTotalXform, totalXform );

		svgBuildFlattenedPolys( shape, viewXform, &fillPolys );

		if ( shape->fill.type != SVG_PAINT_NONE ) {
			svgRastBuildEdges( &r, &fillPolys );
			svgRasterizeEdges( &r, doc, shape, &shape->fill, shape->fillRule, invTotalXform );
		}

		if ( shape->stroke.type != SVG_PAINT_NONE && shape->strokeWidth > 0.0f ) {
			svgPolyList_t strokePolys;
			float xformScale;
			{
				float x0 = shape->xform[0], x1 = shape->xform[1];
				float y0 = shape->xform[2], y1 = shape->xform[3];
				float sxLen = sqrtf( x0 * x0 + x1 * x1 );
				float syLen = sqrtf( y0 * y0 + y1 * y1 );
				xformScale = ( sxLen + syLen ) * 0.5f;
			}
			memset( &strokePolys, 0, sizeof( strokePolys ) );
			svgExpandStrokePolys( &fillPolys, shape->strokeWidth * xformScale * uniformScale,
				shape->strokeLinecap, shape->strokeLinejoin, shape->strokeMiterlimit, &strokePolys );
			svgRastBuildEdges( &r, &strokePolys );
			svgRasterizeEdges( &r, doc, shape, &shape->stroke, SVG_FILL_NONZERO, invTotalXform );
			svgPolyListFree( &strokePolys );
		}

		svgPolyListFree( &fillPolys );
	}

	/* Convert premultiplied RGBA floats to straight RGBA8 bytes. */
	for ( y = 0; y < height; ++y ) {
		const float *src = &r.samples[(size_t)y * (size_t)width * 4u];
		uint8_t *dst = rgbaOut + (size_t)y * (size_t)strideBytes;
		for ( x = 0; x < width; ++x ) {
			float a = src[x * 4 + 3];
			if ( a <= 1e-5f ) {
				dst[x * 4 + 0] = 0;
				dst[x * 4 + 1] = 0;
				dst[x * 4 + 2] = 0;
				dst[x * 4 + 3] = 0;
			} else {
				float invA = 255.0f / a;
				dst[x * 4 + 0] = svgClampU8( src[x * 4 + 0] * invA );
				dst[x * 4 + 1] = svgClampU8( src[x * 4 + 1] * invA );
				dst[x * 4 + 2] = svgClampU8( src[x * 4 + 2] * invA );
				dst[x * 4 + 3] = svgClampU8( a * 255.0f );
			}
		}
	}

	/*
	 * Bleed adjacent opaque/semi-opaque RGB into fully transparent (a == 0)
	 * border pixels so bilinear filtering and mipmapping do not pull black
	 * fringes into bright vector edges. Writing only RGB on a == 0 pixels is
	 * order-independent in place.
	 */
	for ( y = 0; y < height; ++y ) {
		uint8_t *dst = rgbaOut + (size_t)y * (size_t)strideBytes;
		for ( x = 0; x < width; ++x ) {
			unsigned int sumR = 0, sumG = 0, sumB = 0, sumA = 0;
			int dy, dx;
			if ( dst[x * 4 + 3] != 0 ) continue;
			for ( dy = -1; dy <= 1; ++dy ) {
				int ny = y + dy;
				const uint8_t *nrow;
				if ( ny < 0 || ny >= height ) continue;
				nrow = rgbaOut + (size_t)ny * (size_t)strideBytes;
				for ( dx = -1; dx <= 1; ++dx ) {
					int nx = x + dx;
					unsigned int na;
					if ( ( dx == 0 && dy == 0 ) || nx < 0 || nx >= width ) continue;
					na = nrow[nx * 4 + 3];
					if ( na > 0 ) {
						sumR += nrow[nx * 4 + 0] * na;
						sumG += nrow[nx * 4 + 1] * na;
						sumB += nrow[nx * 4 + 2] * na;
						sumA += na;
					}
				}
			}
			if ( sumA > 0 ) {
				dst[x * 4 + 0] = (uint8_t)( ( sumR + sumA / 2u ) / sumA );
				dst[x * 4 + 1] = (uint8_t)( ( sumG + sumA / 2u ) / sumA );
				dst[x * 4 + 2] = (uint8_t)( ( sumB + sumA / 2u ) / sumA );
			}
		}
	}

	free( r.samples );
	free( r.coverage );
	free( r.edges );
	free( r.activeX );
	free( r.activeDir );
	return 1;
}
