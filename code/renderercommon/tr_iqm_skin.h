// View-local IQM pose and skin preparation shared by GLX and Vulkan.
// Included after ComputePoseMats in each backend.
// An entity can have many IQM sections drawn again for depth and lighting.
// The backend refdef (including procedural corrections) is immutable for one
// draw-surfaces command. Invalidate these keys for every view, even portals.
#define IQM_POSE_SLOTS 128
static struct {
	const trRefEntity_t *entity;
	const iqmData_t *model;
	int frame, oldframe;
	float backlerp;
} rb_poseKeys[IQM_POSE_SLOTS];

#ifdef USE_PMLIGHT
// Scratch for one draw-surfaces command. Store model-space results before
// shader deformations and shadow bias, never pointers into the tessellator.
// Depth proxies and visible surfaces occupy separate entries. If the arena
// or a hash bucket fills, the normal skinning path remains available.
#define IQM_SKIN_VERTICES (512 * 1024)
#define IQM_SKIN_BUCKETS 1024
typedef struct {
	const trRefEntity_t *entity;
	const srfIQModel_t *surface;
	int frame, oldframe, start;
	float backlerp;
	qboolean bounded;
#if defined(_WIN64)
	int sideStart, sideCount;
	vec3_t sideLight;
#endif
	vec3_t mins, maxs;
} iqmSkin_t;

static iqmSkin_t rb_skins[IQM_SKIN_BUCKETS][4];
static vec4_t rb_skinXYZ[IQM_SKIN_VERTICES];
static vec4_t rb_skinNormals[IQM_SKIN_VERTICES];
static int rb_skinUsed;

static iqmSkin_t *RB_FindIQMSkin( const trRefEntity_t *ent, const srfIQModel_t *surf, qboolean reserve ) {
	const uintptr_t hash = (uintptr_t)ent / sizeof( *ent ) +
		37 * ( (uintptr_t)surf / sizeof( *surf ) );
	iqmSkin_t *bucket = rb_skins[hash % IQM_SKIN_BUCKETS];
	int i;

	for ( i = 0; i < ARRAY_LEN( rb_skins[0] ); ++i ) {
		iqmSkin_t *slot = &bucket[i];
		if ( !slot->surface ) {
			if ( !reserve || surf->num_vertexes <= 0 ||
				surf->num_vertexes > IQM_SKIN_VERTICES - rb_skinUsed ) {
				return NULL;
			}
			slot->surface = surf;
			slot->entity = ent;
			slot->frame = ent->e.frame;
			slot->oldframe = ent->e.oldframe;
			slot->backlerp = ent->e.backlerp;
			slot->start = rb_skinUsed;
#if defined(_WIN64)
			slot->sideStart = -1;
#endif
			rb_skinUsed += surf->num_vertexes;
			return slot;
		}
		if ( slot->surface == surf && slot->entity == ent &&
			slot->frame == ent->e.frame && slot->oldframe == ent->e.oldframe &&
			slot->backlerp == ent->e.backlerp ) {
			return slot;
		}
	}
	return NULL;
}

qboolean RB_IQMSkinBounds( const srfIQModel_t *surf, vec3_t mins, vec3_t maxs ) {
	iqmSkin_t *skin = RB_FindIQMSkin( backEnd.currentEntity, surf, qfalse );
	if ( !skin ) {
		return qfalse;
	}
	if ( !skin->bounded ) {
		const vec4_t *positions = rb_skinXYZ + skin->start;
		int i;
#if defined(__SSE2__) || defined(_M_X64)
		__m128 lo = _mm_loadu_ps( positions[0] );
		__m128 hi = lo;
		vec4_t low, high;
		for ( i = 1; i < surf->num_vertexes; ++i ) {
			const __m128 p = _mm_loadu_ps( positions[i] );
			lo = _mm_min_ps( lo, p );
			hi = _mm_max_ps( hi, p );
		}
		_mm_storeu_ps( low, lo );
		_mm_storeu_ps( high, hi );
		VectorCopy( low, skin->mins );
		VectorCopy( high, skin->maxs );
#else
		VectorCopy( positions[0], skin->mins );
		VectorCopy( positions[0], skin->maxs );
		for ( i = 1; i < surf->num_vertexes; ++i ) {
			AddPointToBounds( positions[i], skin->mins, skin->maxs );
		}
#endif
		skin->bounded = qtrue;
	}
	VectorCopy( skin->mins, mins );
	VectorCopy( skin->maxs, maxs );
	return qtrue;
}

// Procedural joint corrections invalidate file bounds. After parallel skinning
// we can reject an individual section using its actual posed vertices. Never
// apply camera planes to a shadow caster: its shadow can reach into the view.
static qboolean RB_IQMOutsideCamera( const srfIQModel_t *surf )
{
	vec3_t mins, maxs;
	int i, j;
	if ( !backEnd.currentEntity->iqmCorrections || r_nocull->integer ||
		r_shadowCorrectness->integer || tess.csmCasterPass ||
		( backEnd.viewParms.passFlags & VPF_DLIGHT_SHADOW ) ||
		( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) ||
		( backEnd.currentEntity->e.renderfx & RF_DEPTHHACK ) ||
		!tess.shader || tess.shader == tr.shadowShader || tess.shader == tr.projectionShadowShader ||
		tess.shader->numDeforms || tess.shader->remappedShader || tess.shader->entityMergable ||
		qlRendererCvars.forceMergeEntities->integer ||
		!RB_IQMSkinBounds( surf, mins, maxs ) ) {
		return qfalse;
	}
	// R_EnemyHighlightOffset clamps the expanded outline to 8 model units.
	// Pad before applying the entity axes, including nonuniform scales.
	if ( tess.shader == tr.enemyOutlineShader ||
		( r_celShading->integer && R_CelOutlineActive( backEnd.currentEntity, tess.shader ) ) ) {
		for ( i = 0; i < 3; ++i ) {
			mins[i] -= 8.125f;
			maxs[i] += 8.125f;
		}
	}
	for ( i = 0; i < 4; ++i ) {
		const cplane_t *plane = &backEnd.viewParms.frustum[i];
		float farthest = DotProduct( plane->normal, backEnd.or.origin ) - plane->dist;
		for ( j = 0; j < 3; ++j ) {
			const float s = DotProduct( plane->normal, backEnd.or.axis[j] );
			farthest += s * ( s < 0.0f ? mins[j] : maxs[j] );
		}
		// Allow for edge rasterization and rounding on large maps.
		if ( farthest < -2.0f ) return qtrue;
	}
	return qfalse;
}

// Test only receivers against the light in the same model space as the
// fragment shader. The segment box encloses a linear light's entire axis.
static qboolean RB_IQMOutsideLight( const srfIQModel_t *surf, const dlight_t *light ) {
	vec3_t mins, maxs;
	float distance2 = 0.0f;
	int i;
	if ( r_nocull->integer || !light || light->radius <= 0.0f || tess.shader->numDeforms ||
		tess.shader->entityMergable || qlRendererCvars.forceMergeEntities->integer ||
		!RB_IQMSkinBounds( surf, mins, maxs ) ) {
		return qfalse;
	}
	for ( i = 0; i < 3; ++i ) {
		const float a = light->transformed[i];
		const float b = light->linear ? light->transformed2[i] : a;
		const float gap = MAX( 0.0f, MAX( mins[i] - MAX( a, b ), MIN( a, b ) - maxs[i] ) );
		distance2 += gap * gap;
	}
	// Keep a one-unit margin at the attenuation boundary.
	return distance2 > Square( light->radius + 1.0f );
}

#endif

void RB_ResetIQMPoses( void ) {
	Com_Memset( rb_poseKeys, 0, sizeof( rb_poseKeys ) );
#ifdef USE_PMLIGHT
	if ( rb_skinUsed ) {
		Com_Memset( rb_skins, 0, sizeof( rb_skins ) );
		rb_skinUsed = 0;
	}
#endif
}

static void RB_BuildPose( const trRefEntity_t *ent, iqmData_t *data,
	int frame, int oldframe, float backlerp, float *pose ) {
	int i;
	ComputePoseMats( data, frame, oldframe, backlerp, data->num_poses, pose );
	if ( ent->iqmCorrections && data->num_poses == ent->iqmCorrectionJoints ) {
		for ( i = 0; i < data->num_poses; ++i ) {
			float corrected[12];
			Matrix34Multiply( ent->iqmCorrections + 12*i, pose + 12*i, corrected );
			memcpy( pose + 12*i, corrected, sizeof( corrected ) );
		}
	}
}

static const float *RB_IQMPose( iqmData_t *data, int frame, int oldframe, float backlerp ) {
	static float matrices[IQM_POSE_SLOTS][IQM_MAX_JOINTS * 12];
	const trRefEntity_t *ent = backEnd.currentEntity;
	const unsigned slot = (unsigned)( ( (uintptr_t)ent / sizeof( *ent ) ) ^
		( (uintptr_t)data >> 6 ) ) % IQM_POSE_SLOTS;
	float *pose = matrices[slot];

	if ( rb_poseKeys[slot].entity == ent && rb_poseKeys[slot].model == data &&
		rb_poseKeys[slot].frame == frame && rb_poseKeys[slot].oldframe == oldframe &&
		rb_poseKeys[slot].backlerp == backlerp ) {
		return pose;
	}

	RB_BuildPose( ent, data, frame, oldframe, backlerp, pose );
	rb_poseKeys[slot].entity = ent;
	rb_poseKeys[slot].model = data;
	rb_poseKeys[slot].frame = frame;
	rb_poseKeys[slot].oldframe = oldframe;
	rb_poseKeys[slot].backlerp = backlerp;
	return pose;
}

// Keep the large scratch matrices off the stack. Each worker owns a
// separate scratch block and writes a disjoint span of the view arena.
typedef struct {
	float vertices[SHADER_MAX_VERTEXES * 12];
	float normals[SHADER_MAX_VERTEXES * 9];
} iqmScratch_t;
static iqmScratch_t rb_skinScratch;

static void RB_SkinSection( const srfIQModel_t *surf, const float *poseMats,
	vec4_t *outXYZ, vec4_t *outNormal, qboolean positionOnly, iqmScratch_t *scratch ) {
	const iqmData_t *data = surf->data;
	const float *xyz = data->positions + surf->first_vertex * 3;
	const float *normal = data->normals + surf->first_vertex * 3;
	float *influenceVtxMat = scratch->vertices;
	float *influenceNrmMat = scratch->normals;
	int i;
	// Compute vertex blend influence matrices.
	for( i = 0; i < surf->num_influences; i++ ) {
		int influence = surf->first_influence + i;
		float *vtxMat = &influenceVtxMat[12*i];
		float *nrmMat = &influenceNrmMat[9*i];
		int	j;
		float	blendWeights[4];

		if ( data->blendWeightsType == IQM_FLOAT ) {
			blendWeights[0] = data->influenceBlendWeights.f[4*influence + 0];
			blendWeights[1] = data->influenceBlendWeights.f[4*influence + 1];
			blendWeights[2] = data->influenceBlendWeights.f[4*influence + 2];
			blendWeights[3] = data->influenceBlendWeights.f[4*influence + 3];
		} else {
			blendWeights[0] = (float)data->influenceBlendWeights.b[4*influence + 0] / 255.0f;
			blendWeights[1] = (float)data->influenceBlendWeights.b[4*influence + 1] / 255.0f;
			blendWeights[2] = (float)data->influenceBlendWeights.b[4*influence + 2] / 255.0f;
			blendWeights[3] = (float)data->influenceBlendWeights.b[4*influence + 3] / 255.0f;
		}

		if ( blendWeights[0] <= 0.0f ) {
			// no blend joint, use identity matrix.
			vtxMat[0] = identityMatrix[0];
			vtxMat[1] = identityMatrix[1];
			vtxMat[2] = identityMatrix[2];
			vtxMat[3] = identityMatrix[3];
			vtxMat[4] = identityMatrix[4];
			vtxMat[5] = identityMatrix[5];
			vtxMat[6] = identityMatrix[6];
			vtxMat[7] = identityMatrix[7];
			vtxMat[8] = identityMatrix[8];
			vtxMat[9] = identityMatrix[9];
			vtxMat[10] = identityMatrix[10];
			vtxMat[11] = identityMatrix[11];
		} else {
			// compute the vertex matrix by blending the up to
			// four blend weights
			vtxMat[0] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 0];
			vtxMat[1] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 1];
			vtxMat[2] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 2];
			vtxMat[3] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 3];
			vtxMat[4] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 4];
			vtxMat[5] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 5];
			vtxMat[6] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 6];
			vtxMat[7] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 7];
			vtxMat[8] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 8];
			vtxMat[9] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 9];
			vtxMat[10] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 10];
			vtxMat[11] = blendWeights[0] * poseMats[12 * data->influenceBlendIndexes[4*influence + 0] + 11];

			for ( j = 1; j < ARRAY_LEN( blendWeights ); j++ ) {
				if ( blendWeights[j] <= 0.0f ) {
					break;
				}

				vtxMat[0] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 0];
				vtxMat[1] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 1];
				vtxMat[2] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 2];
				vtxMat[3] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 3];
				vtxMat[4] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 4];
				vtxMat[5] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 5];
				vtxMat[6] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 6];
				vtxMat[7] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 7];
				vtxMat[8] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 8];
				vtxMat[9] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 9];
				vtxMat[10] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 10];
				vtxMat[11] += blendWeights[j] * poseMats[12 * data->influenceBlendIndexes[4*influence + j] + 11];
			}
		}

		if ( positionOnly ) {
			continue;
		}
		// compute the normal matrix as transpose of the adjoint
		// of the vertex matrix
		nrmMat[ 0] = vtxMat[ 5]*vtxMat[10] - vtxMat[ 6]*vtxMat[ 9];
		nrmMat[ 1] = vtxMat[ 6]*vtxMat[ 8] - vtxMat[ 4]*vtxMat[10];
		nrmMat[ 2] = vtxMat[ 4]*vtxMat[ 9] - vtxMat[ 5]*vtxMat[ 8];
		nrmMat[ 3] = vtxMat[ 2]*vtxMat[ 9] - vtxMat[ 1]*vtxMat[10];
		nrmMat[ 4] = vtxMat[ 0]*vtxMat[10] - vtxMat[ 2]*vtxMat[ 8];
		nrmMat[ 5] = vtxMat[ 1]*vtxMat[ 8] - vtxMat[ 0]*vtxMat[ 9];
		nrmMat[ 6] = vtxMat[ 1]*vtxMat[ 6] - vtxMat[ 2]*vtxMat[ 5];
		nrmMat[ 7] = vtxMat[ 2]*vtxMat[ 4] - vtxMat[ 0]*vtxMat[ 6];
		nrmMat[ 8] = vtxMat[ 0]*vtxMat[ 5] - vtxMat[ 1]*vtxMat[ 4];
	}

	// transform vertexes and fill other data
	for( i = 0; i < surf->num_vertexes;
	     i++, xyz+=3, normal+=3,
	     outXYZ++, outNormal++ ) {
		int influence = data->influences[surf->first_vertex + i] - surf->first_influence;
		float *vtxMat = &influenceVtxMat[12*influence];
		float *nrmMat = &influenceNrmMat[9*influence];

		(*outXYZ)[0] =
			vtxMat[ 0] * xyz[0] +
			vtxMat[ 1] * xyz[1] +
			vtxMat[ 2] * xyz[2] +
			vtxMat[ 3];
		(*outXYZ)[1] =
			vtxMat[ 4] * xyz[0] +
			vtxMat[ 5] * xyz[1] +
			vtxMat[ 6] * xyz[2] +
			vtxMat[ 7];
		(*outXYZ)[2] =
			vtxMat[ 8] * xyz[0] +
			vtxMat[ 9] * xyz[1] +
			vtxMat[10] * xyz[2] +
			vtxMat[11];

		if ( positionOnly ) {
			continue;
		}
		(*outNormal)[0] =
			nrmMat[ 0] * normal[0] +
			nrmMat[ 1] * normal[1] +
			nrmMat[ 2] * normal[2];
		(*outNormal)[1] =
			nrmMat[ 3] * normal[0] +
			nrmMat[ 4] * normal[1] +
			nrmMat[ 5] * normal[2];
		(*outNormal)[2] =
			nrmMat[ 6] * normal[0] +
			nrmMat[ 7] * normal[1] +
			nrmMat[ 8] * normal[2];
	}
}

#if defined(_WIN64) && defined(USE_PMLIGHT)
typedef struct {
	iqmSkin_t *section;
	int next;
} iqmSkinJob_t;

static iqmSkinJob_t rb_jobs[IQM_SKIN_BUCKETS * 4];
static int rb_heads[MAX_REFENTITIES], rb_entities[MAX_REFENTITIES];
static LONG rb_entityCount;
static volatile LONG rb_nextEntity;
#include "tr_iqm_stencil_jobs.h"

static void RB_RunSkinJobs( iqmScratch_t *scratch ) {
	LONG n;
	while ( ( n = InterlockedIncrement( &rb_nextEntity ) ) < rb_entityCount ) {
		const int entityNum = rb_entities[n];
		float pose[IQM_MAX_JOINTS * 12];
		iqmData_t *previous = NULL;
		int job;
		for ( job = rb_heads[entityNum]; job >= 0; job = rb_jobs[job].next ) {
			iqmSkin_t *skin = rb_jobs[job].section;
			iqmData_t *data = skin->surface->data;
			if ( previous != data ) {
				RB_BuildPose( skin->entity, data, skin->frame, skin->oldframe, skin->backlerp, pose );
				previous = data;
			}
			RB_SkinSection( skin->surface, pose, rb_skinXYZ + skin->start,
				rb_skinNormals + skin->start, qfalse, scratch );
			if ( skin->sideStart >= 0 ) RB_BuildIQMSides( skin );
		}
	}
}

static void CALLBACK RB_SkinWorker( PTP_CALLBACK_INSTANCE instance, void *context, PTP_WORK work ) {
	(void)instance;
	(void)work;
	RB_RunSkinJobs( (iqmScratch_t *)context );
}

static void RB_QueueIQMSection( int num, const srfIQModel_t *surf, int *jobs ) {
	const trRefEntity_t *ent;
	iqmSkin_t *skin;
	if ( num < 0 || num >= backEnd.refdef.num_entities || num >= MAX_REFENTITIES ||
		*jobs >= ARRAY_LEN( rb_jobs ) ) {
		return;
	}
	ent = &backEnd.refdef.entities[num];
	if ( !surf->data->num_poses || ent->e.frame < 0 || ent->e.oldframe < 0 ||
		ent->e.frame >= surf->data->num_frames || ent->e.oldframe >= surf->data->num_frames ||
		RB_FindIQMSkin( ent, surf, qfalse ) ) {
		return;
	}
	skin = RB_FindIQMSkin( ent, surf, qtrue );
	if ( !skin ) {
		return;
	}
	if ( rb_heads[num] == -1 ) {
		rb_entities[rb_entityCount++] = num;
	}
	rb_jobs[*jobs].section = skin;
	rb_jobs[*jobs].next = rb_heads[num];
	rb_heads[num] = (*jobs)++;
}

void RB_PrepareIQMSkins( const drawSurf_t *surfs, int count ) {
	static iqmScratch_t scratch[3];
	PTP_WORK work[ARRAY_LEN( scratch )];
	int i, jobs = 0, workers = 0;
	const int64_t start = rb_stencilProfile ? ri.Microseconds() : 0;
	int64_t joinStart;
	if ( !r_iqmWorkers->integer ||
		!backEnd.refdef.num_entities || ( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) ) {
		return;
	}

	// Do all scene traversal, key allocation and validation on the renderer.
	// Threads only read immutable entity/model data. No graphics API or engine calls.
	memset( rb_heads, -1, sizeof( rb_heads ) );
	rb_entityCount = 0;
	rb_nextEntity = -1;
	rb_sideUsed = 0;
	for ( i = 0; i < count; ++i ) {
		shader_t *shader;
		int num, fog, lit;
		if ( !surfs[i].surface || *surfs[i].surface != SF_IQM ||
			( surfs[i].flags & DSF_SHADOW_CASTER_ONLY ) ) {
			continue;
		}
		R_DecomposeSort( surfs[i].sort, &num, &shader, &fog, &lit );
		RB_QueueIQMSection( num, (const srfIQModel_t *)surfs[i].surface, &jobs );
		if ( shader == tr.shadowShader && r_stencilEdges->integer >= 2 && r_shadows->integer == 2 &&
			num >= 0 && num < backEnd.refdef.num_entities && num < MAX_REFENTITIES ) {
			iqmSkin_t *skin = RB_FindIQMSkin( &backEnd.refdef.entities[num],
				(const srfIQModel_t *)surfs[i].surface, qfalse );
			if ( skin ) RB_PlanIQMSides( skin );
		}
	}

	// Point lights can draw a separate low-detail mesh on several cube
	// faces. Queue only sections submitted to allocated shadow maps. Keep
	// their keys distinct from the visible mesh even on the same entity.
	for ( i = 0; tr.shadowManager.planned && i < tr.shadowManager.pointPlanCount; ++i ) {
		const shadowPointLightPlan_t *plan = &tr.shadowManager.pointPlans[i];
		const litSurf_t *lit;
		if ( !plan->atlasAllocated || plan->atlasFaceSize <= 0 || !backEnd.viewParms.dlights ||
			(unsigned int)plan->dlightIndex >= backEnd.viewParms.num_dlights ) {
			continue;
		}
		for ( lit = backEnd.viewParms.dlights[plan->dlightIndex].head; lit; lit = lit->next ) {
			shader_t *shader;
			int num, fog;
			if ( !( lit->flags & LSF_SHADOW_CASTER_ONLY ) || !lit->surface || *lit->surface != SF_IQM ) {
				continue;
			}
			R_DecomposeLitSort( lit->sort, &num, &shader, &fog );
			RB_QueueIQMSection( num, (const srfIQModel_t *)lit->surface, &jobs );
		}
	}

	// With point lights alone a small scene is cheaper to skin inline.
	if ( !tr.csm.enabled && ( rb_skinUsed < 32768 || rb_entityCount < 2 ) ) {
		RB_ResetIQMPoses();
		return;
	}

	// The renderer also consumes work. If the pool is unavailable or the
	// scene is small it finishes the entire queue itself. Join before any
	// draw, view reset, resource release or potential renderer error exit.
	while ( workers < r_iqmWorkers->integer && workers < ARRAY_LEN( work ) &&
		workers + 1 < rb_entityCount && rb_skinUsed >= 32768 * ( workers + 1 ) ) {
		work[workers] = CreateThreadpoolWork( RB_SkinWorker, &scratch[workers], NULL );
		if ( !work[workers] ) {
			break;
		}
		SubmitThreadpoolWork( work[workers++] );
	}
	RB_RunSkinJobs( &rb_skinScratch );
	joinStart = rb_stencilProfile ? ri.Microseconds() : 0;
	for ( i = 0; i < workers; ++i ) {
		WaitForThreadpoolWorkCallbacks( work[i], TRUE );
		CloseThreadpoolWork( work[i] );
	}
	if ( rb_stencilProfile ) {
		const int64_t end = ri.Microseconds();
		rb_stencilProfile->prepUs = end - start;
		rb_stencilProfile->joinUs = end - joinStart;
		rb_stencilProfile->jobs = jobs;
		rb_stencilProfile->workers = workers;
		rb_stencilProfile->vertices = rb_skinUsed;
	}
}
#endif

// IQM indices are model-relative. Adjust them for this tessellator batch
// without changing the order, including a final incomplete SIMD group.
static void RB_CopyIQMIndexes( glIndex_t *dst, const int *src, int count, int delta )
{
	int i = 0;
	if ( !delta ) {
		Com_Memcpy( dst, src, count * sizeof( *dst ) );
		return;
	}
#if defined(__SSE2__) || defined(_M_X64)
	{
		const __m128i shift = _mm_set1_epi32( delta );
		for ( ; i + 4 <= count; i += 4 ) {
			const __m128i indices = _mm_loadu_si128( (const __m128i *)( src + i ) );
			_mm_storeu_si128( (__m128i *)( dst + i ), _mm_add_epi32( indices, shift ) );
		}
	}
#endif
	for ( ; i < count; ++i ) {
		dst[i] = (glIndex_t)src[i] + delta;
	}
}

// Rigid IQMs store packed triples. Expand them to the tessellator's
// four-float stride with deterministic padding for exact stream comparisons.
static void RB_CopyRigidIQM( vec4_t *dst, const float *src, int count )
{
	int i = 0;
#if defined(__SSE2__) || defined(_M_X64)
	const __m128 xyz = _mm_castsi128_ps( _mm_set_epi32( 0, -1, -1, -1 ) );
	// The unaligned fourth word must stay inside the source array.
	for ( ; i + 1 < count; ++i, src += 3 ) {
		_mm_storeu_ps( dst[i], _mm_and_ps( xyz, _mm_loadu_ps( src ) ) );
	}
#endif
	for ( ; i < count; ++i, src += 3 ) {
		VectorCopy( src, dst[i] );
		dst[i][3] = 0.0f;
	}
}
