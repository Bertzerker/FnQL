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

#ifndef TR_SHADOW_BIAS_SIMD_H
#define TR_SHADOW_BIAS_SIMD_H

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>

static ID_INLINE __m128 RB_Dot4x3( __m128 x, __m128 y, __m128 z, float a, float b, float c )
{
	return _mm_add_ps( _mm_add_ps( _mm_mul_ps( x, _mm_set1_ps( a ) ),
		_mm_mul_ps( y, _mm_set1_ps( b ) ) ), _mm_mul_ps( z, _mm_set1_ps( c ) ) );
}

// A null origin selects the directional CSM path. Match VectorNormalize's
// arithmetic (including length = lengthSquared * inverseLength) and apply
// the signed offset in model space. The caller handles remaining vertices.
static ID_INLINE int RB_ApplyShadowBias4( float bias, int count, vec4_t *xyz, const vec4_t *normals,
	const vec3_t *axis, const vec3_t origin, const vec3_t light )
{
	const __m128 zero = _mm_setzero_ps();
	const __m128 one = _mm_set1_ps( 1.0f );
	const __m128 half = _mm_set1_ps( 0.5f );
	const __m128 sign = _mm_set1_ps( -0.0f );
	int i;

	for ( i = 0; i + 4 <= count; i += 4 ) {
		__m128 nx = _mm_loadu_ps( normals[i] );
		__m128 ny = _mm_loadu_ps( normals[i + 1] );
		__m128 nz = _mm_loadu_ps( normals[i + 2] );
		__m128 nw = _mm_loadu_ps( normals[i + 3] );
		__m128 wx, wy, wz, len2, valid, inv, side, amount, scale;
		__m128 x, y, z, w;

		_MM_TRANSPOSE4_PS( nx, ny, nz, nw );
		wx = RB_Dot4x3( nx, ny, nz, axis[0][0], axis[1][0], axis[2][0] );
		wy = RB_Dot4x3( nx, ny, nz, axis[0][1], axis[1][1], axis[2][1] );
		wz = RB_Dot4x3( nx, ny, nz, axis[0][2], axis[1][2], axis[2][2] );
		len2 = _mm_add_ps( _mm_add_ps( _mm_mul_ps( wx, wx ), _mm_mul_ps( wy, wy ) ),
			_mm_mul_ps( wz, wz ) );
		// Avoid division by zero for unused normals and leave those positions intact.
		valid = _mm_cmpgt_ps( len2, zero );
		len2 = _mm_or_ps( _mm_and_ps( valid, len2 ), _mm_andnot_ps( valid, one ) );
		inv = _mm_div_ps( one, _mm_sqrt_ps( len2 ) );
		x = _mm_loadu_ps( xyz[i] );
		y = _mm_loadu_ps( xyz[i + 1] );
		z = _mm_loadu_ps( xyz[i + 2] );
		w = _mm_loadu_ps( xyz[i + 3] );
		_MM_TRANSPOSE4_PS( x, y, z, w );
		if ( origin ) {
			// Preserve the scalar order of the model-to-world transform.
			// Subtracting the light before the transform can flip a grazing normal.
			__m128 d[3], dist2, lit, reciprocal;
			int n;
			for ( n = 0; n < 3; n++ ) {
				__m128 pos = _mm_add_ps( _mm_set1_ps( origin[n] ), _mm_mul_ps( x, _mm_set1_ps( axis[0][n] ) ) );
				pos = _mm_add_ps( pos, _mm_mul_ps( y, _mm_set1_ps( axis[1][n] ) ) );
				pos = _mm_add_ps( pos, _mm_mul_ps( z, _mm_set1_ps( axis[2][n] ) ) );
				d[n] = _mm_sub_ps( pos, _mm_set1_ps( light[n] ) );
			}
			dist2 = _mm_add_ps( _mm_add_ps( _mm_mul_ps( d[0], d[0] ), _mm_mul_ps( d[1], d[1] ) ),
				_mm_mul_ps( d[2], d[2] ) );
			lit = _mm_cmpgt_ps( dist2, zero );
			valid = _mm_and_ps( valid, lit );
			dist2 = _mm_or_ps( _mm_and_ps( lit, dist2 ), _mm_andnot_ps( lit, one ) );
			reciprocal = _mm_div_ps( one, _mm_sqrt_ps( dist2 ) );
			side = _mm_add_ps( _mm_add_ps(
				_mm_mul_ps( _mm_mul_ps( wx, inv ), _mm_mul_ps( d[0], reciprocal ) ),
				_mm_mul_ps( _mm_mul_ps( wy, inv ), _mm_mul_ps( d[1], reciprocal ) ) ),
				_mm_mul_ps( _mm_mul_ps( wz, inv ), _mm_mul_ps( d[2], reciprocal ) ) );
		} else {
			side = RB_Dot4x3( _mm_mul_ps( wx, inv ), _mm_mul_ps( wy, inv ),
				_mm_mul_ps( wz, inv ), -light[0], -light[1], -light[2] );
		}
		amount = _mm_sub_ps( one, _mm_min_ps( one, _mm_andnot_ps( sign, side ) ) );
		amount = _mm_add_ps( _mm_set1_ps( 0.25f ), _mm_mul_ps( half, amount ) );
		scale = _mm_div_ps( _mm_mul_ps( _mm_set1_ps( bias ), amount ), _mm_mul_ps( len2, inv ) );
		scale = _mm_xor_ps( scale, _mm_and_ps( sign, _mm_cmplt_ps( side, zero ) ) );
		scale = _mm_and_ps( valid, scale );

		x = _mm_add_ps( x, _mm_mul_ps( nx, scale ) );
		y = _mm_add_ps( y, _mm_mul_ps( ny, scale ) );
		z = _mm_add_ps( z, _mm_mul_ps( nz, scale ) );
		_MM_TRANSPOSE4_PS( x, y, z, w );
		_mm_storeu_ps( xyz[i], x );
		_mm_storeu_ps( xyz[i + 1], y );
		_mm_storeu_ps( xyz[i + 2], z );
		_mm_storeu_ps( xyz[i + 3], w );
	}
	return i;
}
#endif

#endif
