// Build the six point-shadow lists together. All faces see the same
// surface eligibility, but an animated caster only invalidates faces it
// touches. No dynamic geometry is ever stored as a static cache entry.
typedef struct {
	const litSurf_t *surf;
	shader_t *shader;
	int entityNum;
	unsigned int faces;
} pointCaster_t;

static struct {
	viewParms_t views[DLIGHT_SHADOW_FACES];
	pointCaster_t casters[RB_DLIGHT_CASTER_BOUNDS_MEMO_SLOTS];
	int count;
	unsigned int moving;
	qboolean active;
} rb_pointList;

static void RB_BeginPointList( const dlight_t *dl, const shadowPointLightPlan_t *plan, int height )
{
	int face;
	rb_pointList.count = 0;
	rb_pointList.moving = 0;
	rb_pointList.active = (r_shadowReuse->integer & 2) && !dl->linear;
	if ( rb_pointList.active ) {
		for ( face = 0; face < DLIGHT_SHADOW_FACES; ++face ) {
			RB_BuildDlightShadowView( dl, plan, face, height, &rb_pointList.views[face] );
		}
	}
}

// Use each plane's support point in the original local box. This also
// handles rotations and nonuniform scales without expanding to a world AABB.
static unsigned int RB_PointCasterFaces( const surfaceType_t *surface, int entityNum )
{
	const unsigned int all = (1u << DLIGHT_SHADOW_FACES) - 1;
	const trRefEntity_t *saved = backEnd.currentEntity;
	const trRefEntity_t *ent = entityNum == REFENTITYNUM_WORLD ? NULL : &backEnd.refdef.entities[entityNum];
	vec3_t mins, maxs;
	const float epsilon = RB_DLIGHT_SHADOW_FACE_CULL_BASE_EPSILON +
		0.75f * R_ShadowClampCasterNormalBias( r_dlightShadowCasterNormalBias->value );
	unsigned int mask = 0;
	qboolean bounded;
	int f, i, j;
	if ( r_nocull->integer ) {
		return all;
	}
	backEnd.currentEntity = ent ? ent : &tr.worldEntity;
	if ( ent && *surface == SF_IQM && ((const srfIQModel_t *)surface)->num_vertexes > 0 ) {
		bounded = RB_IQMSkinBounds( (const srfIQModel_t *)surface, mins, maxs );
		if ( !bounded && !ent->iqmCorrections ) {
			bounded = RB_DlightShadowSurfaceBounds( surface, mins, maxs );
		}
	} else {
		bounded = RB_DlightShadowSurfaceBounds( surface, mins, maxs );
	}
	backEnd.currentEntity = saved;
	if ( !bounded ) {
		return all;
	}
	for ( f = 0; f < DLIGHT_SHADOW_FACES; ++f ) {
		for ( i = 0; i < 4; ++i ) {
			const cplane_t *plane = &rb_pointList.views[f].frustum[i];
			vec3_t corner;
			if ( ent ) {
				VectorCopy( ent->e.origin, corner );
				for ( j = 0; j < 3; ++j ) {
					const float s = DotProduct( ent->e.axis[j], plane->normal ) < 0 ? mins[j] : maxs[j];
					VectorMA( corner, s, ent->e.axis[j], corner );
				}
			} else {
				for ( j = 0; j < 3; ++j ) {
					corner[j] = plane->normal[j] < 0 ? mins[j] : maxs[j];
				}
			}
			if ( DotProduct( corner, plane->normal ) < plane->dist - epsilon ) {
				break;
			}
		}
		if ( i == 4 ) {
			mask |= 1u << f;
		}
	}
	return mask;
}

static qboolean RB_QueuePointCaster( const litSurf_t *surf, shader_t *shader, int entityNum )
{
	pointCaster_t *item;
	if ( rb_pointList.count >= RB_DLIGHT_CASTER_BOUNDS_MEMO_SLOTS ) {
		// Abort both list rendering and reuse. Walk the complete original
		// chain on every face, including entries beyond the capacity.
		rb_pointList.active = qfalse;
		return qfalse;
	}
	item = &rb_pointList.casters[rb_pointList.count++];
	item->surf = surf;
	item->shader = shader;
	item->entityNum = entityNum;
	item->faces = RB_PointCasterFaces( surf->surface, entityNum );
	if ( entityNum != REFENTITYNUM_WORLD ) {
		rb_pointList.moving |= item->faces;
	}
	return qtrue;
}
