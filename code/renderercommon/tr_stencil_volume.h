// Shared by the GLX and Vulkan stencil passes after silhouette selection.
// Only tess scratch is changed. Each emitted side stores its two original
// endpoints at offsets 0 and 3, independent of the renderer's winding.
#ifndef TR_STENCIL_VOLUME_H
#define TR_STENCIL_VOLUME_H

static inline int R_MapStencilVertices( vec4_t *xyz, int count, glIndex_t *indexes,
	int n, qboolean share ) {
	unsigned short map[SHADER_MAX_VERTEXES];
	int i, used = 0;
	if ( count <= 0 || count > SHADER_MAX_VERTEXES || !n || n % 6 ) return count;
	Com_Memset( map, 0, count * sizeof( *map ) );
	for ( i = 0; i < n; i += 6 ) {
		map[indexes[i]] = 1;
		map[indexes[i+3]] = 1;
	}

	// Ascending source order ensures we never overwrite a later source.
	// Copy the complete tuple even for the three-component path so the
	// fallback can use the regular tess layout at any point.
	if ( share ) {
		unsigned short last[1024];
		Com_Memset( last, 0, sizeof( last ) );
		for ( i = 0; i < count; ++i ) {
			unsigned int bits[3], h;
			int prior;
			if ( !map[i] ) continue;
			memcpy( bits, xyz[i], sizeof( bits ) );
			h = ( bits[0]*31u + bits[1] )*31u + bits[2];
			h = ( h ^ ( h >> 10 ) ^ ( h >> 20 ) ) & 1023u;
			prior = last[h] - 1;
			// Compare actual post-skin positions. Never remove triangles
			// or merge merely nearby endpoints. Collisions just miss.
			if ( prior >= 0 && !memcmp( xyz[prior], xyz[i], sizeof( bits ) ) ) {
				map[i] = (unsigned short)prior;
			} else {
				if ( i != used ) memcpy( xyz[used], xyz[i], sizeof( vec4_t ) );
				map[i] = (unsigned short)used++;
				last[h] = (unsigned short)used;
			}
		}
	} else {
		// Avoid a branch on the individual silhouette membership bits.
		for ( i = 0; i < count; ++i ) {
			const int live = map[i];
			if ( used != i ) memcpy( xyz[used], xyz[i], sizeof( vec4_t ) );
			map[i] = (unsigned short)used;
			used += live;
		}
	}
	if ( used != count ) {
		for ( i = 0; i < n; i += 6 ) {
			R_WriteStencilSide( indexes+i, map[indexes[i]], map[indexes[i+3]], used );
		}
	}
	return used;
}

static inline void RB_ProjectStencilVolume( const vec3_t lightDir ) {
	int i;
	const int count = tess.numVertexes;
	if ( !tess.numIndexes ) return;
	if ( R_StencilTransferMode() & STENCIL_REMAP ) {
		tess.numVertexes = R_MapStencilVertices( tess.xyz, count, tess.indexes, tess.numIndexes,
			( R_StencilTransferMode() & STENCIL_SHARE ) ? qtrue : qfalse );
	}
	// Delay extrusion until after the remap. A referenced vertex and its
	// extruded partner remain exactly one compacted vertex range apart.
	for ( i = 0; i < tess.numVertexes; ++i ) {
		VectorMA( tess.xyz[i], -512, lightDir, tess.xyz[i+tess.numVertexes] );
	}
	if ( rb_stencilProfile ) {
		rb_stencilProfile->sourceVerts += 2 * count;
		rb_stencilProfile->drawVerts += 2 * tess.numVertexes;
		rb_stencilProfile->sides += tess.numIndexes / 6;
	}
}
#endif
