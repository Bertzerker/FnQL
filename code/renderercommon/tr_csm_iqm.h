/* Shared GLX/Vulkan backend. The visible mesh and the receiver always use the
 * original IQM. Only a complete opaque caster can share the depth mesh already
 * checked against its skeleton by R_LoadPointShadowIQM. */
typedef struct {
	const iqmData_t *depth;
	uint64_t missing;
	const csmCascadePlan_t *drawn;
} csmIQMCaster_t;

static csmIQMCaster_t rb_csmIQMCasters[MAX_REFENTITIES];

// Both the atlas and receiver passes only need to know whether any eligible
// surface exists. Do not rescan the entire map to compute an unused count.
static qboolean RB_CSMHasDrawSurfs( const drawSurf_t *surfs, int count )
{
	int i, entityNum, fogNum, dlighted;
	shader_t *shader;

	for ( i = 0; i < count; ++i ) {
		if ( !surfs[i].surface ) {
			continue;
		}
		R_DecomposeSort( surfs[i].sort, &entityNum, &shader, &fogNum, &dlighted );
		if ( RB_CSMShadowEntityAllowed( entityNum ) &&
			RB_CSMShadowSurfaceAllowed( shader, surfs[i].surface ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static void RB_PrepareCSMIQMCasters( const drawSurf_t *surfs, int count )
{
	int i;
	Com_Memset( rb_csmIQMCasters, 0, backEnd.refdef.num_entities * sizeof( rb_csmIQMCasters[0] ) );
	if ( !r_csmFastPath->integer ) {
		return;
	}

	for ( i = 0; i < count; ++i ) {
		int entityNum, fogNum, dlighted;
		shader_t *shader;
		const srfIQModel_t *surf;
		const model_t *model;
		const iqmData_t *data;
		csmIQMCaster_t *entry;

		if ( !surfs[i].surface || *surfs[i].surface != SF_IQM ) {
			continue;
		}
		R_DecomposeSort( surfs[i].sort, &entityNum, &shader, &fogNum, &dlighted );
		if ( entityNum == REFENTITYNUM_WORLD || !RB_CSMShadowEntityAllowed( entityNum ) ||
			!RB_CSMShadowSurfaceAllowed( shader, surfs[i].surface ) || shader->numDeforms ) {
			continue;
		}
		surf = (const srfIQModel_t *)surfs[i].surface;
		data = surf->data;
		model = R_GetModelByHandle( backEnd.refdef.entities[entityNum].e.hModel );
		if ( !model || model->type != MOD_IQM || model->modelData != data ||
			!model->pointShadowIQM || data->num_surfaces <= 0 || data->num_surfaces > 64 ||
			model->pointShadowIQM->num_triangles >= data->num_triangles ) {
			continue;
		}
		entry = &rb_csmIQMCasters[entityNum];
		if ( !entry->depth ) {
			entry->depth = model->pointShadowIQM;
			entry->missing = ~(uint64_t)0 >> ( 64 - data->num_surfaces );
		}
		// Track sections, not draw calls. Outline passes can repeat a section.
		entry->missing &= ~( (uint64_t)1 << ( surf - data->surfaces ) );
	}
}

// Conservative distance interval of the transformed IQM box. Only receivers
// use the radial split: geometry outside it can still cast into the split.
static qboolean RB_CSMReceiverOutsideSplit( const surfaceType_t *surface, int index )
{
	const csmCascadePlan_t *cascade = &tr.csm.cascades[index];
	const float inner = MAX( 0.0f, R_CSMReceiverNear( cascade, index ) - 1.0f );
	const float outer = cascade->splitFar + 1.0f;
	vec3_t mins, maxs, delta;
	float minSq = 0.0f, maxSq = 0.0f;
	int i, j;

	if ( r_nocull->integer || *surface != SF_IQM ) {
		return qfalse;
	}
	// The base pass may already have the exact corrected section.
	// Frame bounds alone do not include procedural pose corrections.
#ifdef USE_VULKAN
	if ( !RB_IQMSkinBounds( (const srfIQModel_t *)surface, mins, maxs ) )
#elif defined( RENDERER_GLX )
	if ( !r_glxCsmReceiverFastPath->integer ||
		!RB_IQMSkinBounds( (const srfIQModel_t *)surface, mins, maxs ) )
#endif
	{
		if ( backEnd.currentEntity->iqmCorrections ||
			!RB_DlightShadowIQMBounds( (const srfIQModel_t *)surface, mins, maxs ) ) {
			return qfalse;
		}
	}
	VectorSubtract( backEnd.or.origin, backEnd.viewParms.or.origin, delta );
	for ( i = 0; i < 3; ++i ) {
		float lo = delta[i], hi = delta[i], nearest, farthest;
		for ( j = 0; j < 3; ++j ) {
			const float axis = backEnd.or.axis[j][i];
			lo += axis * ( axis < 0 ? maxs[j] : mins[j] );
			hi += axis * ( axis < 0 ? mins[j] : maxs[j] );
		}
		nearest = MAX( 0.0f, MAX( lo, -hi ) );
		farthest = MAX( fabsf( lo ), fabsf( hi ) );
		minSq += nearest * nearest;
		maxSq += farthest * farthest;
	}
	return maxSq < inner * inner || minSq > outer * outer;
}
