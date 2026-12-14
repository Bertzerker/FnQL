// Partition the previous tile's conservative dirty bounds by batch centre.
// Each bucket retains the full box, including writes across a partition.
// At most one extra blit and only for a substantial depth bandwidth saving.
#define GLX_SUN_BUCKETS 8
typedef struct { int lo[2], hi[2]; } glxSunBox_t;
typedef struct {
	glxSunBox_t boxes[2][GLX_SUN_BUCKETS];
	qboolean enabled;
} glxSunWrites_t;

static glxSunWrites_t rb_glxSunWrites[CSM_MAX_CASCADES], *rb_glxSunPending;

static void GLX_SunUnion( glxSunBox_t *a, const glxSunBox_t *b )
{
	int i;
	if ( !b->hi[0] ) return;
	if ( !a->hi[0] ) {
		*a = *b;
		return;
	}
	for ( i = 0; i < 2; ++i ) {
		if ( b->lo[i] < a->lo[i] ) a->lo[i] = b->lo[i];
		if ( b->hi[i] > a->hi[i] ) a->hi[i] = b->hi[i];
	}
}

static void GLX_SunRecordBox( glxSunWrites_t *writes, int size, const glxSunBox_t *box )
{
	int i;
	if ( box->hi[0] <= box->lo[0] || box->hi[1] <= box->lo[1] ) return;
	for ( i = 0; i < 2; ++i ) {
		const int bin = ( box->lo[i] + box->hi[i] ) * GLX_SUN_BUCKETS / ( 2 * size );
		GLX_SunUnion( &writes->boxes[i][bin], box );
	}
}

static int GLX_SunBoxArea( const glxSunBox_t *box )
{
	return ( box->hi[0] - box->lo[0] ) * ( box->hi[1] - box->lo[1] );
}

static int GLX_SunBestPair( const glxSunWrites_t *writes, int area, glxSunBox_t *pair )
{
	int i, j;
	int best = area;
	if ( !writes->enabled || area <= 32768 ) return area;
	for ( i = 0; i < 2; ++i ) {
		glxSunBox_t left = { 0 }, right[GLX_SUN_BUCKETS];
		right[GLX_SUN_BUCKETS-1] = writes->boxes[i][GLX_SUN_BUCKETS-1];
		for ( j = GLX_SUN_BUCKETS-2; j > 0; --j ) {
			right[j] = right[j+1];
			GLX_SunUnion( &right[j], &writes->boxes[i][j] );
		}
		for ( j = 0; j < GLX_SUN_BUCKETS-1; ++j ) {
			int cost;
			if ( !writes->boxes[i][j].hi[0] ) continue;
			GLX_SunUnion( &left, &writes->boxes[i][j] );
			if ( !right[j+1].hi[0] ) break;
			cost = GLX_SunBoxArea( &left ) + GLX_SunBoxArea( &right[j+1] );
			if ( cost < best && area - cost >= 32768 && area - cost >= area / 4 ) {
				pair[0] = left;
				pair[1] = right[j+1];
				best = cost;
			}
		}
	}
	return best;
}
