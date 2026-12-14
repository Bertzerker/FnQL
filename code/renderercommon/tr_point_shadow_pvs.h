/*
 * Conservative light-to-leaf PVS for static point-shadow casters.
 * Part of FnQL, distributed under the GNU GPL v2 or later.
 */
#ifndef TR_POINT_SHADOW_PVS_H
#define TR_POINT_SHADOW_PVS_H

// The BSP loader validates the row storage. Reject a partial cluster
// matrix, bad source leaves and any row that cannot see its own source.
// Keep a one-unit guard at splits, including lights placed on impact planes.
static ID_INLINE const byte *R_PointShadowPVSRow( const mnode_t *node,
	const vec3_t origin, const byte *vis, int clusters, int stride )
{
	const byte *row;
	int cluster;

	if ( !vis || clusters <= 0 || stride <= ( ( clusters - 1 ) >> 3 ) ) {
		return NULL;
	}
	while ( node && (unsigned int)node->contents == CONTENTS_NODE ) {
		const cplane_t *plane = node->plane;
		float distance;
		if ( !plane ) {
			return NULL;
		}
		distance = DotProduct( origin, plane->normal ) - plane->dist;
		if ( distance > 1.0f ) {
			node = node->children[0];
		} else if ( distance < -1.0f ) {
			node = node->children[1];
		} else {
			return NULL;
		}
	}
	if ( !node || node->cluster < 0 || node->cluster >= clusters ) {
		return NULL;
	}
	cluster = node->cluster;
	row = vis + (size_t)cluster * stride;
	return ( row[cluster >> 3] & ( 1u << ( cluster & 7 ) ) ) ? row : NULL;
}

static ID_INLINE qboolean R_PointShadowLeafHidden( const byte *row, int clusters, int cluster )
{
	if ( !row || cluster < 0 || cluster >= clusters ) {
		return qfalse;
	}
	return ( row[cluster >> 3] & ( 1u << ( cluster & 7 ) ) ) ? qfalse : qtrue;
}
#endif
