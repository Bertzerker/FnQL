// The caller supplies an identity world transform. Testing the two
// supporting vertices of an AABB is equivalent to projecting all 8 corners.
static qboolean RB_CSMWorldBoxCulled( const vec3_t mins, const vec3_t maxs,
	const csmCascadePlan_t *cascade )
{
	const float margin = cascade->texelSize * 2.0f;
	int i, j;
	for ( i = 0; i < 3; ++i ) {
		const float *axis = cascade->axis[i];
		vec3_t lo, hi;
		for ( j = 0; j < 3; ++j ) {
			lo[j] = axis[j] < 0.0f ? maxs[j] : mins[j];
			hi[j] = axis[j] < 0.0f ? mins[j] : maxs[j];
		}
		if ( DotProduct( hi, axis ) < cascade->bounds[0][i] - margin ||
			DotProduct( lo, axis ) > cascade->bounds[1][i] + margin ) {
			return qtrue;
		}
	}
	return qfalse;
}

// World receivers use an identity model transform. Reject a cascade only
// when the entire box misses its radial interval (including the fade) or
// a light-space slab. Never apply the radial test to shadow casters.
static qboolean RB_CSMWorldReceiverCulled( const surfaceType_t *surface,
	const csmCascadePlan_t *cascade, float innerSq, float outerSq )
{
	vec3_t mins, maxs;
	float minSq = 0.0f, maxSq = 0.0f;
	int i;
	if ( r_nocull->integer || !RB_DlightShadowSurfaceBounds( surface, mins, maxs ) ) {
		return qfalse;
	}
	// In moving-only tiles most BSP receivers miss all casters. Avoid
	// computing three additional slab projections for these empty regions.
#ifdef RB_CSM_MOVING_MASK
	if ( !r_shadowCorrectness->integer && RB_OutsideMovingCasters( cascade, mins, maxs ) ) return qtrue;
#endif
	for ( i = 0; i < 3; ++i ) {
		const float eye = backEnd.viewParms.or.origin[i];
		const float nearest = MAX( 0.0f, MAX( mins[i] - eye, eye - maxs[i] ) );
		const float farthest = MAX( fabsf( mins[i] - eye ), fabsf( maxs[i] - eye ) );
		minSq += nearest * nearest;
		maxSq += farthest * farthest;
	}
	if ( maxSq < innerSq || minSq > outerSq ) {
		return qtrue;
	}
	return RB_CSMWorldBoxCulled( mins, maxs, cascade );
}
