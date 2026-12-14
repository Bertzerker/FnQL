// Standalone test of projected receiver coverage and conservatively padded
// caster boxes. No OpenGL context is required.
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
typedef int qboolean;
enum { qfalse, qtrue };
typedef float vec3_t[3];
typedef struct { vec3_t axis[3], bounds[2]; } csmCascadePlan_t;
#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
#include "../../code/renderer/tr_glx_sun.h"
enum { CSM_MAX_CASCADES=4 };
#include "../../code/renderer/tr_glx_sun_restore.h"

static int contains(const glxSunBox_t *a, const glxSunBox_t *b)
{
	return a->lo[0]<=b->lo[0] && a->lo[1]<=b->lo[1] &&
		a->hi[0]>=b->hi[0] && a->hi[1]>=b->hi[1];
}

static void check_restore(void)
{
	glxSunBox_t boxes[80], pair[2];
	int run, axis, n, splits=0;
	rb_glxSunPending=&rb_glxSunWrites[1];
	srand(173);
	for(run=0;run<1000;run++) {
		glxSunBox_t full={0};
		int area, cost;
		const int size=256<<(run%5);
		const int count=2+rand()%79;
		memset(rb_glxSunPending,0,sizeof(*rb_glxSunPending));
		rb_glxSunPending->enabled=qtrue;
		for(n=0;n<count;n++) {
			for(axis=0;axis<2;axis++) {
				int lo=rand()%size;
				if((run%3)==axis) lo=rand()%(size/8)+(n%2)*size*7/8;
				boxes[n].lo[axis]=lo;
				boxes[n].hi[axis]=lo+1+rand()%(size/10);
				if(boxes[n].hi[axis]>size) boxes[n].hi[axis]=size;
			}
			GLX_SunRecordBox(rb_glxSunPending,size,&boxes[n]);
			GLX_SunUnion(&full,&boxes[n]);
		}
		area=GLX_SunBoxArea(&full);
		cost=GLX_SunBestPair(rb_glxSunPending,area,pair);
		if(cost==area) continue;
		assert(area-cost>=32768 && area-cost>=area/4);
		assert(cost==GLX_SunBoxArea(&pair[0])+GLX_SunBoxArea(&pair[1]));
		for(n=0;n<count;n++) assert(contains(&pair[0],&boxes[n])||contains(&pair[1],&boxes[n]));
		rb_glxSunPending->enabled=qfalse;
		assert(GLX_SunBestPair(rb_glxSunPending,area,pair)==area);
		splits++;
	}
	assert(splits>300);
	printf("GLX sun depth restore: all writes covered, %d/1000 splits\n", splits);
}

static void check_receiver_bounds(void)
{
	csmCascadePlan_t c = {{{0,0,1},{1,0,0},{0,1,0}},{{-80,-120,-50},{80,120,50}}};
	int run;
	assert(GLX_SunInsideFade(4,99*99,2,99));
	assert(!GLX_SunInsideFade(3.99f,99*99,2,99));
	assert(!GLX_SunInsideFade(4,99*99+1,2,99));
	assert(!GLX_SunInsideFade(4,9,3,2));
	srand(337);
	for(run=0;run<1000;run++){
		const float t=run*0.017453293f;
		vec3_t lo,hi;
		int i,j,corner;
		qboolean visible=qtrue, interior=qtrue, actual=qtrue;
		c.axis[1][0]=cosf(t); c.axis[1][1]=sinf(t);
		c.axis[2][0]=-sinf(t); c.axis[2][1]=cosf(t);
		for(i=0;i<3;i++){
			lo[i]=(float)(rand()%320-160);
			hi[i]=lo[i]+(float)(rand()%50);
		}
		for(i=0;i<3;i++){
			float first=1e9f,last=-1e9f;
			for(corner=0;corner<8;corner++){
				vec3_t p;
				float d;
				for(j=0;j<3;j++) p[j]=(corner&(1<<j))?hi[j]:lo[j];
				d=DotProduct(p,c.axis[i]);
				if(d<first) first=d;
				if(d>last) last=d;
			}
			if(last<c.bounds[0][i]-4 || first>c.bounds[1][i]+4) visible=qfalse;
			if(first<c.bounds[0][i]+1 || last>c.bounds[1][i]-1) interior=qfalse;
		}
		assert(GLX_SunWorldVisible(&c,lo,hi,4,&actual)==visible);
		if(visible) assert(actual==interior);
		actual=qfalse; // An existing fade exclusion must survive the box test.
		GLX_SunWorldVisible(&c,lo,hi,4,&actual);
		assert(!actual);
	}
}

int main(void)
{
	glxSunMask_t m;
	glxSunRect_t a, b;
	csmCascadePlan_t c = {{{0,0,1},{1,0,0},{0,1,0}},{{-400,-512,-512},{400,512,512}}};
	vec3_t p = {0,0,0}, q = {0,0,0};
	int i,j,k;
	check_restore();
	check_receiver_bounds();
	assert(!GLX_SunMaskBegin(&m,&c,0));
	assert(GLX_SunMaskBegin(&m,&c,1024));
	// Tile boundaries are conservative, including neighbouring splits.
	a.lo[0]=a.hi[0]=a.lo[1]=a.hi[1]=0;
	assert(GLX_SunMaskTouches(&m,&a));
	a.lo[0]=a.hi[0]=255;
	assert(GLX_SunMaskTouches(&m,&a));
	// Exercise all word boundaries and the all-ones case.
	for(i=1;i<255;++i) for(j=i;j<255;j+=13) {
		memset(m.rows[40],0,sizeof(m.rows[40]));
		a.lo[0]=i; a.hi[0]=j; a.lo[1]=a.hi[1]=40;
		GLX_SunMaskMark(&m,&a);
		b.lo[1]=b.hi[1]=40;
		for(k=1;k<255;++k) {
			b.lo[0]=b.hi[0]=k;
			assert(GLX_SunMaskTouches(&m,&b)==(i<=k && k<=j));
		}
	}
	assert(GLX_SunMaskBegin(&m,&c,1024));
	assert(GLX_SunMaskRect(&m,p,p,NULL,NULL,0,&a));
	GLX_SunMaskMark(&m,&a);
	q[0]=2; q[1]=-2; q[2]=390;
	assert(GLX_SunMaskRect(&m,q,q,NULL,NULL,1,&b));
	assert(GLX_SunMaskTouches(&m,&b)); // far above the receiver and inside filter
	q[0]=90;
	assert(GLX_SunMaskRect(&m,q,q,NULL,NULL,1,&b));
	assert(!GLX_SunMaskTouches(&m,&b));
	// Compare against the eight world-space corners with moving, rotated
	// and reflected instances. Every caster touching a corner must survive.
	for(i=0;i<360;++i) {
		const float t=i*0.017453293f, x=cosf(t), y=sinf(t);
		vec3_t axes[3]={{-x,-y,0},{-y*2,x*2,0},{0,0,3}};
		vec3_t origin={23*y,100*x,27}, lo={-5,-8,-1}, hi={4,16,5};
		c.axis[1][0]=y; c.axis[1][1]=x; c.axis[2][0]=-x; c.axis[2][1]=y;
		assert(GLX_SunMaskBegin(&m,&c,1024));
		assert(GLX_SunMaskRect(&m,lo,hi,origin,axes,0.5f,&a));
		GLX_SunMaskMark(&m,&a);
		for(k=0;k<8;++k) {
			int n;
			for(n=0;n<3;++n) {
				p[n]=origin[n];
				for(j=0;j<3;++j) p[n]+=axes[j][n]*((k&(1<<j))?hi[j]:lo[j]);
			}
			assert(GLX_SunMaskRect(&m,p,p,NULL,NULL,0,&b));
			assert(GLX_SunMaskTouches(&m,&b));
		}
	}
	puts("GLX sun mask: word boundaries, filter guard and all transformed corners OK");
	return 0;
}
