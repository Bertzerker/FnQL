// Fit a square sun projection to the static BSP in light space.
// The two texels on each side protect filtered samples at the map edge.
#ifndef TR_CSM_WORLD_H
#define TR_CSM_WORLD_H
#include <math.h>
static inline int R_CSMFitWorld( const float bounds[2][3], const float axis[3][3],
	int resolution, float lightCenter[3], float *halfExtent, float *texelSize )
{
	float center[3], half[3], projected[3], extent = 0.0f;
	int i, j;
	if ( resolution <= 4 ) return 0;
	for ( i = 0; i < 3; ++i ) {
		center[i] = 0.5f * (bounds[1][i] + bounds[0][i]);
		half[i] = 0.5f * (bounds[1][i] - bounds[0][i]);
		if ( !(half[i] >= 0.0f) || !isfinite(center[i]) ) return 0;
	}
	for ( i = 1; i < 3; ++i ) {
		float span = 0.0f;
		projected[i] = 0.0f;
		for ( j = 0; j < 3; ++j ) {
			projected[i] += axis[i][j] * center[j];
			span += fabsf(axis[i][j]) * half[j];
		}
		if ( !isfinite(projected[i]) || !isfinite(span) ) return 0;
		if ( span > extent ) extent = span;
	}
	if ( !(extent > 0.0f) ) return 0;
	// Allow overhanging movers and characters at the edge of the BSP.
	*texelSize = 2.0f * (extent + 128.0f) / (resolution - 4);
	*halfExtent = 0.5f * resolution * *texelSize;
	lightCenter[1] = projected[1];
	lightCenter[2] = projected[2];
	return 1;
}
#endif
