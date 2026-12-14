// Win64 IQM jobs. The render thread reserves disjoint ranges before submission.
// Each list holds local directed edge IDs, never pointers into a draw batch.
// SHADER_MAX_INDEXES is the largest possible number of edges in a section.
#if SHADER_MAX_INDEXES > 65535
#error IQM stencil jobs need wider edge IDs for this index limit
#endif
static unsigned short rb_sideIds[2 * IQM_SKIN_VERTICES];
static int rb_sideUsed;

static void RB_PlanIQMSides( iqmSkin_t *skin ) {
	const int capacity = 3 * skin->surface->num_triangles;
	const trRefEntity_t *ent = skin->entity;
	vec3_t dir;
	if ( skin->sideStart >= 0 || !skin->surface->stencilEdges ||
		capacity > (int)ARRAY_LEN( rb_sideIds ) - rb_sideUsed ) {
		return;
	}
#ifdef USE_VULKAN
	if ( r_dlightMode->integer == 2 )
#else
	if ( R_GetDlightMode() == 2 )
#endif
		VectorCopy( ent->shadowLightDir, dir );
	else
		VectorCopy( ent->lightDir, dir );
	if ( dir[2] > 0.1 ) {
		float scale = (float)( 0.1 / dir[2] );
		VectorScale( dir, scale, dir );
	}
	VectorCopy( dir, skin->sideLight );
	skin->sideStart = rb_sideUsed;
	rb_sideUsed += capacity;
}

// Called inside the existing skin jobs. All data, including the direction,
// was captured by the renderer before any worker was scheduled.
static void RB_BuildIQMSides( iqmSkin_t *skin ) {
	byte front[SHADER_MAX_INDEXES / 3];
	const srfIQModel_t *s = skin->surface;
	const int *tri = s->data->triangles + 3 * s->first_triangle;
	const vec4_t *xyz = rb_skinXYZ + skin->start;
	unsigned short *dst = rb_sideIds + skin->sideStart;
	int i, count = 0;
	for ( i = 0; i < s->num_triangles; ++i, tri += 3 ) {
		vec3_t d1, d2, normal;
		const float *a = xyz[tri[0] - s->first_vertex];
		VectorSubtract( xyz[tri[1] - s->first_vertex], a, d1 );
		VectorSubtract( xyz[tri[2] - s->first_vertex], a, d2 );
		CrossProduct( d1, d2, normal );
		front[i] = DotProduct( normal, skin->sideLight ) > 0;
	}
	for ( i = 0; i < 3 * s->num_triangles; ++i ) {
		const iqmStencilEdge_t *edge = &s->stencilEdges[i];
		if ( front[edge->face] && ( edge->reverse < 0 || !front[edge->reverse] ) ) {
			dst[count++] = (unsigned short)i;
		}
	}
	skin->sideCount = count;
}

// Called only after joining workers and validating the entire IQM batch.
// Check every section before touching tess so fallback still has its indices.
qboolean RB_EmitPreparedIQMSides( const vec3_t lightDir ) {
	const iqmSkin_t *list[ARRAY_LEN( tess.iqmOrder )];
	int i, base = 0;
	if ( !rb_skinUsed ) return qfalse;
	for ( i = 0; i < tess.iqmSections; ++i ) {
		const iqmSkin_t *skin = RB_FindIQMSkin( backEnd.currentEntity, tess.iqmOrder[i], qfalse );
		if ( !skin || skin->sideStart < 0 || !VectorCompare( lightDir, skin->sideLight ) ) {
			return qfalse;
		}
		list[i] = skin;
	}
	tess.numIndexes = 0;
	for ( i = 0; i < tess.iqmSections; ++i ) {
		const iqmSkin_t *skin = list[i];
		const srfIQModel_t *s = skin->surface;
		const unsigned short *ids = rb_sideIds + skin->sideStart;
		int j;
		for ( j = 0; j < skin->sideCount; ++j ) {
			const iqmStencilEdge_t *edge = s->stencilEdges + ids[j];
			if ( tess.numIndexes > ARRAY_LEN( tess.indexes ) - 6 ) return qtrue;
			R_EmitStencilSide( base + edge->from, base + edge->to );
		}
		base += s->num_vertexes;
	}
	return qtrue;
}
