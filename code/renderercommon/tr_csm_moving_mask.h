// Project submitted caster bounds into light space. Unlike the GLX
// receiver mask, this records depth writes for subsequent BSP draws.
// Store the masks with the atlas: a cache hit must retain the previous mask.
#include "../renderer/tr_glx_sun.h"
static glxSunMask_t rb_movingMasks[CSM_MAX_CASCADES];
static glxSunMask_t *rb_recordMask;
static unsigned rb_movingRejected;

static void RB_RecordMovingCaster( const csmWriteBounds_t *box, float bias )
{
	glxSunRect_t rect;
	if ( !GLX_SunMaskRect( rb_recordMask, box->mins, box->maxs, backEnd.or.origin,
			backEnd.or.axis, bias + 0.125f, &rect ) ) {
		rb_recordMask->cascade = NULL;
		rb_recordMask = NULL;
		return;
	}
	GLX_SunMaskMark( rb_recordMask, &rect );
}

static qboolean RB_OutsideMovingCasters( const csmCascadePlan_t *cascade,
	const vec3_t mins, const vec3_t maxs )
{
	const glxSunMask_t *mask = &rb_movingMasks[cascade - tr.csm.cascades];
	glxSunRect_t rect;
	if ( mask->cascade != cascade || !GLX_SunMaskRect( mask, mins, maxs, NULL, NULL, 0.125f, &rect ) ||
		GLX_SunMaskTouches( mask, &rect ) ) return qfalse;
	++rb_movingRejected;
	return qtrue;
}

#define RB_CSM_MOVING_MASK

static void RB_BeginMovingMask( int index, int size, qboolean enabled )
{
	glxSunMask_t *mask = &rb_movingMasks[index];
	rb_recordMask = NULL;
	mask->cascade = NULL;
	if ( enabled && R_BakedSunActive() && r_csmFastPath->integer && !r_nocull->integer &&
			!r_shadowCorrectness->integer && GLX_SunMaskBegin( mask, &tr.csm.cascades[index], size ) ) {
		rb_recordMask = mask;
	}
}
