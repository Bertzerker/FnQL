// The forward light attenuates to zero at the radius. The axis intervals
// of a linear light enclose its entire segment, so this lower bound also
// works when neither endpoint is close to the receiver. Keep a little
// slack for interpolation and attenuator precision at the boundary.
static int R_OutsideLightRange( const float *a, const float *b, float radius,
	const float *mins, const float *maxs )
{
	float distanceSq = 0.0f;
	int i;
	const float range = radius + 1.0f + radius * (1.0f / 32.0f);
	for ( i = 0; i < 3; ++i ) {
		const float lo = a[i] < b[i] ? a[i] : b[i];
		const float hi = a[i] > b[i] ? a[i] : b[i];
		const float d = lo > maxs[i] ? lo - maxs[i] : (hi < mins[i] ? mins[i] - hi : 0.0f);
		distanceSq += d * d;
	}
	return distanceSq > range * range;
}
