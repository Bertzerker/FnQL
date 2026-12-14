// Track writes to the working sun atlas. The static atlas never contains
// animated casters. A rectangle belongs to the LAST completed draw of its
// tile, not the current camera or the next pose.
#if defined(__SSE2__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

typedef struct {
	int lo[2], hi[2]; // tile-local GL coordinates, exclusive upper corner
	int size;          // zero means unknown, restore the entire tile
} csmWrites_t;

static csmWrites_t rb_csmWrites[CSM_MAX_CASCADES], rb_csmPending;

#ifdef RENDERER_GLX
#include "../renderer/tr_glx_sun_restore.h"
#endif

static void RB_BeginCSMWrites( int index, qboolean split )
{
	const int size = split && (r_shadowReuse->integer & 1) ? backEnd.viewParms.viewportWidth : 0;
#ifdef RENDERER_GLX
	rb_glxSunPending = &rb_glxSunWrites[index];
	rb_glxSunPending->enabled = size >= 256 && r_glxSunCoverage->integer && !r_shadowCorrectness->integer;
	if ( rb_glxSunPending->enabled ) Com_Memset( rb_glxSunPending->boxes, 0, sizeof( rb_glxSunPending->boxes ) );
#endif
	rb_csmWrites[index].size = 0;
	rb_csmPending.size = size;
	rb_csmPending.lo[0] = rb_csmPending.lo[1] = size;
	rb_csmPending.hi[0] = rb_csmPending.hi[1] = 0;
}

static void RB_EndCSMWrites( int index )
{
	rb_csmWrites[index] = rb_csmPending;
	rb_csmPending.size = 0;
}

// Measure the submitted geometry, including pose corrections, tess overflow
// batches, deforms and reduced IQM casters. No camera visibility assumption.
static void RB_MeasureCSMWrites( float *mins, float *maxs )
{
	int i;
#if defined(__SSE2__) || defined(_M_X64)
	{
		__m128 lo = _mm_loadu_ps( tess.xyz[0] ), hi = lo;
		for ( i = 1; i < tess.numVertexes; ++i ) {
			const __m128 xyzw = _mm_loadu_ps( tess.xyz[i] );
			lo = _mm_min_ps( lo, xyzw );
			hi = _mm_max_ps( hi, xyzw );
		}
		_mm_storeu_ps( mins, lo );
		_mm_storeu_ps( maxs, hi );
	}
#else
	VectorCopy( tess.xyz[0], mins );
	VectorCopy( tess.xyz[0], maxs );
	for ( i = 1; i < tess.numVertexes; ++i ) {
		AddPointToBounds( tess.xyz[i], mins, maxs );
	}
#endif
}

void RB_TrackCSMWrites( csmWriteBounds_t *bounds )
{
	const float *m = backEnd.or.modelMatrix;
	const float *p = backEnd.viewParms.projectionMatrix;
	const int size = rb_csmPending.size;
	csmWriteBounds_t local;
#ifdef RENDERER_GLX
	glxSunBox_t box;
#endif
	float bias;
	int i, j;
#ifdef RB_CSM_MOVING_MASK
	if ( (!size && !rb_recordMask) || tess.numVertexes <= 0 ) {
#else
	if ( !size || tess.numVertexes <= 0 ) {
#endif
		return;
	}
	if ( !bounds || !bounds->valid ) {
		if ( !bounds ) bounds = &local;
		RB_MeasureCSMWrites( bounds->mins, bounds->maxs );
		bounds->valid = qtrue;
	}
	bias = R_ShadowClampCasterNormalBias( r_csmCasterNormalBias->value );
#ifdef RB_CSM_MOVING_MASK
	if ( rb_recordMask ) {
		RB_RecordMovingCaster( bounds, bias );
		return;
	}
#endif
	for ( i = 0; i < 2; ++i ) {
		// Normal bias is normalized in world space, even with scaled
		// entities. Expand after the model transform.
		float lo = m[12+i] - bias, hi = m[12+i] + bias;
		for ( j = 0; j < 3; ++j ) {
			const float s = m[4*j+i];
			lo += s * ( s < 0 ? bounds->maxs[j] : bounds->mins[j] );
			hi += s * ( s < 0 ? bounds->mins[j] : bounds->maxs[j] );
		}
		// Orthographic projection. Leave a rasterization/roundoff guard.
		lo = (lo * p[5*i] + p[12+i] + 1.0f) * (0.5f * size) - 4.0f;
		hi = (hi * p[5*i] + p[12+i] + 1.0f) * (0.5f * size) + 5.0f;
		if ( !(lo <= hi) ) {
			rb_csmPending.size = 0;
			return;
		}
#ifdef RENDERER_GLX
		box.lo[i] = lo <= 0 ? 0 : (lo >= size ? size : (int)lo);
		box.hi[i] = hi <= 0 ? 0 : (hi >= size ? size : (int)hi);
#endif
		if ( lo < rb_csmPending.lo[i] ) {
			rb_csmPending.lo[i] = lo <= 0 ? 0 : (int)lo;
		}
		if ( hi > rb_csmPending.hi[i] ) {
			rb_csmPending.hi[i] = hi >= size ? size : (int)hi;
		}
	}
#ifdef RENDERER_GLX
	if ( rb_glxSunPending->enabled ) GLX_SunRecordBox( rb_glxSunPending, size, &box );
#endif
}

qboolean RB_CSMRestoreRegion( int index, int size, int *x, int *y, int *w, int *h )
{
	const csmWrites_t *prev = &rb_csmWrites[index];
	backEnd.pc.c_csmRestoreTotal += size * size;
	if ( (r_shadowReuse->integer & 1) && prev->size == size ) {
		*x = prev->lo[0];
		*y = prev->lo[1];
		*w = prev->hi[0] - *x;
		*h = prev->hi[1] - *y;
		if ( *w <= 0 || *h <= 0 ) {
			return qfalse;
		}
	} else {
		*x = *y = 0;
		*w = *h = size;
	}
	backEnd.pc.c_csmRestorePixels += *w * *h;
	return qtrue;
}
