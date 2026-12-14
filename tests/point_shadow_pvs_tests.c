// Standalone regression test for GLX and Vulkan point-light caster visibility.
#undef NDEBUG
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef unsigned char byte;
typedef enum { qfalse, qtrue } qboolean;
typedef float vec3_t[3];
typedef struct { vec3_t normal; float dist; } cplane_t;
typedef struct mnode_s {
	int contents;
	const cplane_t *plane;
	struct mnode_s *children[2];
	int cluster;
} mnode_t;

#ifdef _MSC_VER
#define ID_INLINE __inline
#else
#define ID_INLINE inline
#endif
#define CONTENTS_NODE 0xFFFFFFFFu
#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
#include "../code/renderercommon/tr_point_shadow_pvs.h"

static void check_direction_and_stride( void )
{
	// 17 clusters require three bytes. The two padding bytes are part
	// of the row stride but must not be interpreted as more clusters.
	enum { count = 17, stride = 5 };
	byte vis[count * stride] = {0};
	mnode_t left = {0, NULL, {NULL, NULL}, 7};
	mnode_t right = {0, NULL, {NULL, NULL}, 16};
	cplane_t plane = {{1, 0, 0}, 12};
	mnode_t root = {-1, &plane, {&right, &left}, -1};
	vec3_t origin = {10, 0, 0};
	const byte *row;
	int i;

	// Light in 7 sees 16. Light in 16 cannot see 7.
	vis[7 * stride] = 0x81;
	vis[7 * stride + 1] = 0x01;
	vis[7 * stride + 2] = 0x01;
	vis[16 * stride + 1] = 0x80;
	vis[16 * stride + 2] = 0x01;
	row = R_PointShadowPVSRow( &root, origin, vis, count, stride );
	assert( row == vis + 7 * stride );
	for ( i = 0; i < count; ++i ) {
		const int visible = i == 0 || i == 7 || i == 8 || i == 16;
		assert( R_PointShadowLeafHidden( row, count, i ) == (visible ? qfalse : qtrue) );
	}
	origin[0] = 14;
	row = R_PointShadowPVSRow( &root, origin, vis, count, stride );
	assert( row == vis + 16 * stride );
	assert( R_PointShadowLeafHidden( row, count, 7 ) );
	assert( !R_PointShadowLeafHidden( row, count, 15 ) );
	assert( !R_PointShadowLeafHidden( row, count, 16 ) );
	assert( !R_PointShadowLeafHidden( row, count, count ) );
	assert( !R_PointShadowLeafHidden( row, count, 24 ) );
}

static void check_split_guard( void )
{
	const byte vis[] = {1, 2};
	cplane_t x = {{1, 0, 0}, 0}, y = {{0, -1, 0}, 4};
	mnode_t a = {0, NULL, {NULL, NULL}, 0};
	mnode_t b = {0, NULL, {NULL, NULL}, 1};
	mnode_t inner = {-1, &y, {&a, &b}, -1};
	mnode_t root = {-1, &x, {&inner, &b}, -1};
	vec3_t origin = {0, -6, 0};
	int i;

	// Both endpoints of the one-unit band must keep all casters.
	for ( i = -2; i <= 2; ++i ) {
		origin[0] = 0.5f * i;
		assert( !R_PointShadowPVSRow( &root, origin, vis, 2, 1 ) );
		origin[0] = 2;
		origin[1] = -4 + 0.5f * i;
		assert( !R_PointShadowPVSRow( &root, origin, vis, 2, 1 ) );
		origin[1] = -6;
	}
	origin[0] = -1.01f;
	assert( R_PointShadowPVSRow( &root, origin, vis, 2, 1 ) == vis + 1 );
	origin[0] = 1.01f;
	origin[1] = -5.01f;
	assert( R_PointShadowPVSRow( &root, origin, vis, 2, 1 ) == vis );
	origin[1] = -2.99f;
	assert( R_PointShadowPVSRow( &root, origin, vis, 2, 1 ) == vis + 1 );
	inner.children[1] = NULL;
	assert( !R_PointShadowPVSRow( &root, origin, vis, 2, 1 ) );
	inner.plane = NULL;
	assert( !R_PointShadowPVSRow( &root, origin, vis, 2, 1 ) );
}

static void check_fallbacks( void )
{
	byte vis[9 * 2] = {1};
	mnode_t leaf = {0, NULL, {NULL, NULL}, 0};
	const vec3_t origin = {0, 0, 0};

	assert( !R_PointShadowPVSRow( NULL, origin, vis, 9, 2 ) );
	assert( !R_PointShadowPVSRow( &leaf, origin, NULL, 9, 2 ) );
	assert( !R_PointShadowPVSRow( &leaf, origin, vis, 0, 2 ) );
	assert( !R_PointShadowPVSRow( &leaf, origin, vis, -1, 2 ) );
	assert( !R_PointShadowPVSRow( &leaf, origin, vis, 9, 0 ) );
	assert( !R_PointShadowPVSRow( &leaf, origin, vis, 9, -1 ) );
	assert( !R_PointShadowPVSRow( &leaf, origin, vis, 9, 1 ) );
	assert( !R_PointShadowPVSRow( &leaf, origin, vis, INT_MAX, 2 ) );
	assert( R_PointShadowPVSRow( &leaf, origin, vis, 8, 1 ) == vis );
	leaf.cluster = -1;
	assert( !R_PointShadowPVSRow( &leaf, origin, vis, 9, 2 ) );
	leaf.cluster = 9;
	assert( !R_PointShadowPVSRow( &leaf, origin, vis, 9, 2 ) );
	leaf.cluster = 8;
	vis[16] = 0xff;
	assert( !R_PointShadowPVSRow( &leaf, origin, vis, 9, 2 ) );
	vis[17] = 1;
	assert( R_PointShadowPVSRow( &leaf, origin, vis, 9, 2 ) == vis + 16 );

	assert( !R_PointShadowLeafHidden( NULL, 9, 1 ) );
	assert( !R_PointShadowLeafHidden( vis, 9, -1 ) );
	assert( !R_PointShadowLeafHidden( vis, 0, 0 ) );
	assert( !R_PointShadowLeafHidden( vis, 9, INT_MAX ) );
}

int main( void )
{
	check_direction_and_stride();
	check_split_guard();
	check_fallbacks();
	puts( "Point shadow PVS direction, stride, split guards and fallbacks passed" );
	return 0;
}
