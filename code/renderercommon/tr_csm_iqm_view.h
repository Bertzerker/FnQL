/* The CSM plan is made after entity submission. A model outside the camera
 * frustum can still shadow a visible floor. Intersect the interval swept by
 * its oriented bounds along sunlight with the four camera half-spaces. Use
 * the configured receiver distance, never the pitch-dependent camera zFar. */
static qboolean R_IQMSunShadowInView( const iqmData_t *data, const trRefEntity_t *ent )
{
	vec3_t mins, maxs, extent, center, delta, ray;
	float first = 0.0f, last, pad;
	int i, j;

	if ( !r_csmShadows || !r_csmShadows->integer ||
		( tr.refdef.rdflags & RDF_NOWORLDMODEL ) ||
		( ent->e.renderfx & ( RF_NOSHADOW | RF_DEPTHHACK ) ) ||
		!tr.worldSun.valid || !tr.sunParmsValid || tr.sunIntensity <= 0.0f ||
		( r_shadowCorrectness && r_shadowCorrectness->integer ) ||
		VectorNormalize2( tr.worldSun.lightDirection, ray ) <= 0.0f ) {
		return qfalse;
	}

	if ( !R_IQMModelBounds( data, ent, mins, maxs ) ) {
		return qtrue;
	}
	VectorCopy( tr.or.origin, center );
	for ( j = 0; j < 3; j++ ) {
		extent[j] = 0.5f * ( maxs[j] - mins[j] );
		VectorMA( center, 0.5f * ( mins[j] + maxs[j] ), tr.or.axis[j], center );
	}
	// Include the shadow filter footprint even at the edge of the far tile.
	pad = 1.0f + 6.0f * r_csmMaxDistance->value / MAX( 1, r_csmResolution->integer );
	VectorSubtract( tr.viewParms.or.origin, center, delta );
	last = DotProduct( delta, ray ) + r_csmMaxDistance->value + pad;
	for ( j = 0; j < 3; j++ ) {
		last += extent[j] * fabsf( DotProduct( ray, tr.or.axis[j] ) );
	}

	for ( i = 0; i < 4; i++ ) {
		const cplane_t *plane = &tr.viewParms.frustum[i];
		const float slope = DotProduct( plane->normal, ray );
		float d = DotProduct( plane->normal, center ) - plane->dist + pad;
		for ( j = 0; j < 3; j++ ) {
			d += extent[j] * fabsf( DotProduct( plane->normal, tr.or.axis[j] ) );
		}
		if ( slope > 0.0f ) {
			first = MAX( first, -d / slope );
		} else if ( slope < 0.0f ) {
			last = MIN( last, -d / slope );
		} else if ( d < 0.0f ) {
			return qfalse;
		}
		if ( first > last ) {
			return qfalse;
		}
	}
	return qtrue;
}
