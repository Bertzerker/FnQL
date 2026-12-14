#include "tr_light_bounds.h"

// Only the forward-light list uses this test. Never remove an off-screen
// shadow caster on account of its distance from the visible receivers.
static qboolean R_OutsideReceiverRange( const surfaceType_t *surface, const dlight_t *light )
{
	const vec3_t *bounds;
	switch ( *surface ) {
	case SF_FACE: bounds = ((const srfSurfaceFace_t *)surface)->bounds; break;
	case SF_GRID: bounds = ((const srfGridMesh_t *)surface)->meshBounds; break;
	case SF_TRIANGLES: bounds = ((const srfTriangles_t *)surface)->bounds; break;
	default: return qfalse;
	}
	return R_OutsideLightRange( light->transformed,
		light->linear ? light->transformed2 : light->transformed,
		light->radius, bounds[0], bounds[1] ) ? qtrue : qfalse;
}
