// Shared by the IQM loader and the stencil pass. The model owns topology only.
// Positions, facing and the final silhouette always belong to the current draw.
#ifndef TR_IQM_STENCIL_H
#define TR_IQM_STENCIL_H

#define MAX_EDGE_DEFS 32

typedef struct iqmStencilEdge_s {
	unsigned short from, to, face;
	short reverse; // -1 for a boundary edge
} iqmStencilEdge_t;

#if defined(RENDERER_GLX) || defined(USE_VULKAN)
static inline size_t R_IQMStencilBytes( int numTriangles ) {
	// Keep toggling r_stencilEdges independent of model registration order.
	return glConfig.stencilBits >= 4 ? (size_t)numTriangles * 3 * sizeof( iqmStencilEdge_t ) : 0;
}

static inline qboolean R_BuildIQMStencilSection( const srfIQModel_t *s, iqmStencilEdge_t *edges ) {
	int starts[SHADER_MAX_VERTEXES + 1], cursor[SHADER_MAX_VERTEXES];
	const int *tri = s->data->triangles + 3 * s->first_triangle;
	int i, count = 3 * s->num_triangles;

	// Counting sort by first vertex, stable in triangle and edge order. The
	// same order matters even when the output index buffer fills mid-volume.
	Com_Memset( starts, 0, ( s->num_vertexes + 1 ) * sizeof( starts[0] ) );
	for ( i = 0; i < count; ++i ) {
		int v = tri[i] - s->first_vertex;
		if ( (unsigned)v >= (unsigned)s->num_vertexes || ++starts[v + 1] > MAX_EDGE_DEFS ) {
			return qfalse;
		}
	}
	for ( i = 0; i < s->num_vertexes; ++i ) {
		cursor[i] = starts[i];
		starts[i + 1] += starts[i];
	}
	for ( i = 0; i < count; ++i ) {
		int from = tri[i] - s->first_vertex;
		int next = ( i % 3 == 2 ) ? i - 2 : i + 1;
		iqmStencilEdge_t *edge = &edges[cursor[from]++];
		edge->from = (unsigned short)from;
		edge->to = (unsigned short)( tri[next] - s->first_vertex );
		edge->face = (unsigned short)( i / 3 );
		edge->reverse = -1;
	}
	for ( i = 0; i < count; ++i ) {
		iqmStencilEdge_t *edge = &edges[i];
		int j;
		for ( j = starts[edge->to]; j < starts[edge->to + 1]; ++j ) {
			if ( edges[j].to != edge->from ) {
				continue;
			}
			// The original search handles multiple reverse faces. A single
			// cached neighbor would be insufficient for such a mesh.
			if ( edge->reverse != -1 ) {
				return qfalse;
			}
			edge->reverse = (short)edges[j].face;
		}
	}
	return qtrue;
}

// Optional load-time seam pairing for the shadow mesh only. The IQM loader
// has already deduplicated blend indices and weights within this section.
// Distinct UVs or normals never affect the position of a shadow vertex.
static inline void R_PairStencilSeams( iqmStencilEdge_t *edges, int count,
	const float *positions, const int *influences, int vertices ) {
	unsigned short canonical[SHADER_MAX_VERTEXES];
	int heads[4096], next[SHADER_MAX_INDEXES];
	int i;
	if ( !positions || !influences ) return;
	Com_Memset( heads, -1, sizeof( heads ) );
	for ( i = 0; i < vertices; ++i ) {
		const float *p = positions + 3*i;
		unsigned int key[3], bucket;
		int j;
		memcpy( key, p, sizeof( key ) );
		bucket = ( ( key[0]*31u + key[1] )*31u + key[2] ) ^ (unsigned int)influences[i];
		bucket = ( bucket ^ ( bucket >> 12 ) ) & 4095u;
		for ( j = heads[bucket]; j >= 0; j = next[j] ) {
			if ( influences[i] == influences[j] && !memcmp( positions + 3*j, p, sizeof( key ) ) ) break;
		}
		if ( j < 0 ) {
			next[i] = heads[bucket];
			heads[bucket] = j = i;
		}
		canonical[i] = (unsigned short)j;
	}
	// Include already paired edges in the uniqueness test. Never cancel
	// coincident boundaries if three or more faces share the same line.
	Com_Memset( heads, -1, sizeof( heads ) );
	for ( i = 0; i < count; ++i ) {
		const int a = canonical[edges[i].from], b = canonical[edges[i].to];
		const int bucket = ( a < b ? a*31 + b : b*31 + a ) & 4095;
		next[i] = heads[bucket];
		heads[bucket] = i;
	}
	for ( i = 0; i < count; ++i ) {
		const int a = canonical[edges[i].from], b = canonical[edges[i].to];
		const int bucket = ( a < b ? a*31 + b : b*31 + a ) & 4095;
		int j, other = -1;
		if ( a == b || edges[i].reverse >= 0 ) continue;
		for ( j = heads[bucket]; j >= 0; j = next[j] ) {
			const int x = canonical[edges[j].from], y = canonical[edges[j].to];
			if ( i == j ) continue;
			if ( a == x && b == y ) break;
			if ( a == y && b == x ) {
				if ( other >= 0 || edges[j].reverse >= 0 || edges[j].face == edges[i].face ) break;
				other = j;
			}
		}
		if ( j < 0 && other >= 0 ) {
			edges[i].reverse = (short)edges[other].face;
			edges[other].reverse = (short)edges[i].face;
		}
	}
}

static inline void R_BuildIQMStencilEdges( iqmData_t *data, iqmStencilEdge_t *edges, qboolean seams ) {
	int i, remaining = data->num_triangles;
	for ( i = 0; i < data->num_surfaces; ++i ) {
		srfIQModel_t *s = &data->surfaces[i];
		s->stencilEdges = NULL;
		// Meshes can reference overlapping triangle ranges. Never spend
		// more than the model's total triangle budget on the cache.
		if ( !edges || s->num_triangles <= 0 || s->num_triangles > remaining ||
			s->num_triangles > SHADER_MAX_INDEXES / 3 || s->num_triangles > 32767 ||
			s->num_vertexes <= 0 || s->num_vertexes > SHADER_MAX_VERTEXES || s->num_vertexes > 65535 ||
			s->first_triangle < 0 || s->first_triangle > data->num_triangles - s->num_triangles ) {
			continue;
		}
		if ( R_BuildIQMStencilSection( s, edges ) ) {
			if ( seams && data->positions && data->influences ) {
				R_PairStencilSeams( edges, 3 * s->num_triangles, data->positions + s->first_vertex * 3,
					data->influences + s->first_vertex, s->num_vertexes );
			}
			s->stencilEdges = edges;
			edges += 3 * s->num_triangles;
			remaining -= s->num_triangles;
		}
	}
}
#endif

static inline qboolean R_UseIQMStencilEdges( void ) {
#if defined(RENDERER_GLX) || defined(USE_VULKAN)
	int i;
	if ( !r_stencilEdges || !r_stencilEdges->integer ||
		tess.iqmSections <= 0 || tess.iqmSections > ARRAY_LEN( tess.iqmOrder ) ||
		tess.iqmVertexes != tess.numVertexes || tess.iqmIndexes != tess.numIndexes ) {
		return qfalse;
	}
	for ( i = 0; i < tess.iqmSections; ++i ) {
		if ( !tess.iqmOrder[i]->stencilEdges ) {
			return qfalse;
		}
	}
	return qtrue;
#else
	return qfalse;
#endif
}

// Both paths use the same winding and capacity limit.
static inline void R_WriteStencilSide( glIndex_t *dst, int from, int to, int base ) {
	dst[0] = from;
#ifdef USE_VULKAN
	dst[1] = to;
	dst[2] = from + base;
	dst[3] = to;
	dst[4] = to + base;
	dst[5] = from + base;
#else
	dst[1] = from + base;
	dst[2] = to;
	dst[3] = to;
	dst[4] = from + base;
	dst[5] = to + base;
#endif
}

static inline void R_EmitStencilSide( int from, int to ) {
	R_WriteStencilSide( tess.indexes + tess.numIndexes, from, to, tess.numVertexes );
	tess.numIndexes += 6;
}

static inline void R_CalcIQMStencilEdges( const int *facing ) {
#if defined(RENDERER_GLX) || defined(USE_VULKAN)
	int i, base = 0;
	tess.numIndexes = 0;
	for ( i = 0; i < tess.iqmSections; ++i ) {
		const srfIQModel_t *s = tess.iqmOrder[i];
		const iqmStencilEdge_t *edge = s->stencilEdges;
		const iqmStencilEdge_t *end = edge + 3 * s->num_triangles;
		for ( ; edge < end; ++edge ) {
			if ( facing[edge->face] && ( edge->reverse < 0 || !facing[edge->reverse] ) ) {
				if ( tess.numIndexes > ARRAY_LEN( tess.indexes ) - 6 ) {
					return;
				}
				R_EmitStencilSide( base + edge->from, base + edge->to );
			}
		}
		base += s->num_vertexes;
		facing += s->num_triangles;
	}
#else
	(void)facing;
#endif
}
#endif
