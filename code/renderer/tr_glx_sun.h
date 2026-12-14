// A conservative mask of the shadow texels that the current view can read.
// Use only for dynamic depth in this view. The static atlas must stay complete.
#define SUN_MASK_SIDE 256
#define SUN_MASK_WORDS (SUN_MASK_SIDE / 64)
typedef struct {
	uint64_t rows[SUN_MASK_SIDE][SUN_MASK_WORDS];
	float offset[2], scale[2], border;
	const csmCascadePlan_t *cascade;
} glxSunMask_t;

typedef struct {
	int lo[2], hi[2];
} glxSunRect_t;

// Same supporting vertices as RB_CSMWorldBoxCulled. Classify the
// interior only if the entire box clears all six light-space planes.
static qboolean GLX_SunWorldVisible( const csmCascadePlan_t *c, const float *mins,
	const float *maxs, float margin, qboolean *interior )
{
	int i, j;
	for ( i = 0; i < 3; ++i ) {
		const float *axis = c->axis[i];
		vec3_t lo, hi;
		float first, last;
		for ( j = 0; j < 3; ++j ) {
			lo[j] = axis[j] < 0 ? maxs[j] : mins[j];
			hi[j] = axis[j] < 0 ? mins[j] : maxs[j];
		}
		first = DotProduct( lo, axis );
		last = DotProduct( hi, axis );
		if ( last < c->bounds[0][i] - margin || first > c->bounds[1][i] + margin ) {
			return qfalse;
		}
		if ( !( first >= c->bounds[0][i] + 1.0f && last <= c->bounds[1][i] - 1.0f ) ) {
			*interior = qfalse;
		}
	}
	return qtrue;
}

static qboolean GLX_SunInsideFade( float nearSq, float farSq, float inner, float outer )
{
	return outer > inner && nearSq >= inner * inner && farSq <= outer * outer ? qtrue : qfalse;
}

static qboolean GLX_SunMaskBegin( glxSunMask_t *mask, const csmCascadePlan_t *c, int size )
{
	int i;
	if ( size < 128 ) return qfalse;
	for ( i = 0; i < 2; ++i ) {
		const float span = c->bounds[1][i+1] - c->bounds[0][i+1];
		if ( !(span >= 1.0f) ) return qfalse;
		mask->offset[i] = c->bounds[0][i+1];
		mask->scale[i] = SUN_MASK_SIDE / span;
	}
	mask->cascade = c;
	// Include the complete filter footprint, nearest-texel rounding and
	// projection error. Never reject a caster near an adjacent atlas tile.
	mask->border = 3.0f * SUN_MASK_SIDE / size;
	memset( mask->rows, 0, sizeof( mask->rows ) );
	return qtrue;
}

// Transform the box using support points in the source space. A caster
// can be rotated or scaled. Bias is bounded in world units after rotation.
static qboolean GLX_SunMaskRect( const glxSunMask_t *mask, const float *mins, const float *maxs,
	const float *origin, const vec3_t *basis, float bias, glxSunRect_t *rect )
{
	int i, j;
	for ( i = 0; i < 2; ++i ) {
		const float *axis = mask->cascade->axis[i+1];
		float lo = origin ? DotProduct( origin, axis ) : 0.0f, hi = lo;
		for ( j = 0; j < 3; ++j ) {
			const float s = basis ? DotProduct( basis[j], axis ) : axis[j];
			lo += s * ( s < 0 ? maxs[j] : mins[j] );
			hi += s * ( s < 0 ? mins[j] : maxs[j] );
		}
		lo = (lo - mask->offset[i] - bias) * mask->scale[i] - mask->border;
		hi = (hi - mask->offset[i] + bias) * mask->scale[i] + mask->border;
		if ( !(lo <= hi) ) return qfalse;
		rect->lo[i] = lo <= 0 ? 0 : (lo >= SUN_MASK_SIDE ? SUN_MASK_SIDE-1 : (int)lo);
		rect->hi[i] = hi <= 0 ? 0 : (hi >= SUN_MASK_SIDE ? SUN_MASK_SIDE-1 : (int)hi);
	}
	return qtrue;
}

static uint64_t GLX_SunMaskBits( const glxSunRect_t *r, int word )
{
	const int first = word == (r->lo[0] >> 6) ? (r->lo[0] & 63) : 0;
	const int last = word == (r->hi[0] >> 6) ? (r->hi[0] & 63) : 63;
	return (~(uint64_t)0 << first) & (~(uint64_t)0 >> (63-last));
}

static void GLX_SunMaskMark( glxSunMask_t *mask, const glxSunRect_t *r )
{
	int word, row;
	for ( word = r->lo[0] >> 6; word <= (r->hi[0] >> 6); ++word ) {
		const uint64_t bits = GLX_SunMaskBits( r, word );
		for ( row = r->lo[1]; row <= r->hi[1]; ++row )
			mask->rows[row][word] |= bits;
	}
}

static qboolean GLX_SunMaskTouches( const glxSunMask_t *mask, const glxSunRect_t *r )
{
	int word, row;
	// The horizontal tile edges can be sampled by the neighbouring split.
	if ( !r->lo[0] || r->hi[0] == SUN_MASK_SIDE-1 ) return qtrue;
	for ( word = r->lo[0] >> 6; word <= (r->hi[0] >> 6); ++word ) {
		const uint64_t bits = GLX_SunMaskBits( r, word );
		for ( row = r->lo[1]; row <= r->hi[1]; ++row ) {
			if ( mask->rows[row][word] & bits ) return qtrue;
		}
	}
	return qfalse;
}
