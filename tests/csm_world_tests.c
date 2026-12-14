// Standalone regression test for the shared GLX/Vulkan outer sun cascade.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "../code/renderercommon/tr_csm_world.h"

int main(void) {
	float box[2][3] = { {-7000,-1500,-120}, {1800,3900,870} };
	int step, c, i, j;
	for (step = 0; step < 360; ++step) {
		const float rad = step * 0.017453293f;
		const float s = sinf(rad), t = cosf(rad);
		const float axis[3][3] = {{0.6f*t,0.6f*s,0.8f},{-s,t,0},{-0.8f*t,-0.8f*s,0.6f}};
		float a[3] = {321,5,6}, b[3] = {321,-9000,4700};
		float extent, texel, e, size;
		assert(R_CSMFitWorld(box,axis,1024,a,&extent,&texel));
		assert(R_CSMFitWorld(box,axis,1024,b,&e,&size));
		assert(a[0]==321 && b[0]==321 && extent==e && texel==size);
		assert(a[1]==b[1] && a[2]==b[2] && extent==512*texel);
		for(c=0;c<8;++c) for(i=1;i<=2;++i) {
			float dot=0;
			for(j=0;j<3;++j) dot+=axis[i][j]*box[(c>>j)&1][j];
			assert(fabsf(dot-a[i])+2*texel+127.99f <= extent);
		}
		assert(!R_CSMFitWorld(box,axis,4,a,&extent,&texel));
		if (step==359) {
			box[1][0]=-7001;
			assert(!R_CSMFitWorld(box,axis,1024,a,&extent,&texel));
		}
	}
	puts("CSM world fit: 360 sun orientations, camera invariance and bounds OK");
	return 0;
}
