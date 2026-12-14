// Standalone x64 fixture for the actual shared backend helpers.
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include <stdint.h>
#define ARRAY_LEN(x) ((int)(sizeof(x)/sizeof((x)[0])))
#define Com_Memset memset
typedef int qboolean, surfaceType_t, shadowPointLightPlan_t;
typedef struct { int numDeforms; } shader_t;
typedef struct { int linear; } dlight_t;
typedef float vec3_t[3];
typedef struct { int integer; float value; } cvar_t;
typedef struct { int type, num_vertexes; } srfIQModel_t;
typedef struct { const surfaceType_t *surface; } litSurf_t;
typedef struct { vec3_t normal; float dist; } cplane_t;
typedef struct { int viewportWidth; float projectionMatrix[16]; cplane_t frustum[4]; } viewParms_t;
typedef struct { struct { vec3_t origin, axis[3]; } e; int iqmCorrections; } trRefEntity_t;
enum { qfalse, qtrue, CSM_MAX_CASCADES=4, DLIGHT_SHADOW_FACES=6,
	RB_DLIGHT_CASTER_BOUNDS_MEMO_SLOTS=2, REFENTITYNUM_WORLD=9, SF_IQM=1 };
#define RB_DLIGHT_SHADOW_FACE_CULL_BASE_EPSILON 0.125f
#define VectorCopy(a,b) memcpy((b),(a),sizeof(vec3_t))
#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
#define VectorMA(a,b,c,d) do { int n; for(n=0;n<3;n++) (d)[n]=(a)[n]+(b)*(c)[n]; } while(0)
#define R_ShadowClampCasterNormalBias(x) (x)
static cvar_t reuse = {7,0}, testBias = {0,0.5f}, nocull;
static cvar_t *r_shadowReuse=&reuse, *r_nocull=&nocull;
static cvar_t *r_dlightShadowCasterNormalBias=&testBias, *r_csmCasterNormalBias=&testBias;
static struct {
	int numVertexes, numIndexes, iqmVertexes, iqmIndexes, iqmSections;
	const srfIQModel_t *iqmOrder[16];
	shader_t *shader;
	float xyz[4][4];
} tess;
static struct { trRefEntity_t worldEntity; shader_t *defaultShader; } tr;
static struct {
	struct { float modelMatrix[16]; } or;
	struct { trRefEntity_t entities[1]; } refdef;
	struct { int c_csmRestorePixels, c_csmRestoreTotal; } pc;
	const trRefEntity_t *currentEntity;
	viewParms_t viewParms;
} backEnd;

#if !defined(__SSE2__) && !defined(_M_X64)
static void AddPointToBounds(const float *v,float *lo,float *hi) {
	int i;
	for(i=0;i<3;i++){ if(v[i]<lo[i]) lo[i]=v[i]; if(v[i]>hi[i]) hi[i]=v[i]; }
}
#endif
#include "../code/renderercommon/tr_shadow_write_bounds.h"
#include "../code/renderercommon/tr_shadow_restore.h"

static void test_restore(void) {
	int x,y,w,h;
	float *m=backEnd.or.modelMatrix;
	float *p=backEnd.viewParms.projectionMatrix;
	backEnd.viewParms.viewportWidth=1024;
	m[0]=m[5]=p[0]=p[5]=1;
	tess.numVertexes=2;
	tess.xyz[0][0]=-0.1f;
	tess.xyz[1][0]=0.1f;
	testBias.value=0;
	assert(RB_CSMRestoreRegion(0,1024,&x,&y,&w,&h) && w==1024 && h==1024);
	RB_BeginCSMWrites(0,1);
	m[12]=-0.4f; m[13]=0.5f;
	csmWriteBounds_t bounds = {0};
	RB_TrackCSMWrites(&bounds);
	assert(bounds.valid && bounds.mins[0]==-0.1f && bounds.maxs[0]==0.1f);
	m[12]=0.5f;
	// Replay from a bound GPU range can leave the CPU arrays untouched.
	tess.xyz[0][0]=-99.0f;
	RB_TrackCSMWrites(&bounds);
	tess.xyz[0][0]=-0.1f;
	RB_EndCSMWrites(0);
	// A disappearing model still has to be erased at its last position.
	m[12]=m[13]=0;
	assert(RB_CSMRestoreRegion(0,1024,&x,&y,&w,&h));
	assert(x<=256 && x+w>=820 && w<600 && y<=768 && y+h>768);
	assert(1024-y-h<=256 && 1024-y>=256);
	assert(RB_CSMRestoreRegion(0,512,&x,&y,&w,&h) && w==512);
	assert(RB_CSMRestoreRegion(1,1024,&x,&y,&w,&h) && w==1024);
	RB_BeginCSMWrites(0,1);
	RB_EndCSMWrites(0);
	assert(!RB_CSMRestoreRegion(0,1024,&x,&y,&w,&h));
	RB_BeginCSMWrites(0,1);
	m[0]=-2; m[12]=0.94f; testBias.value=0.1f;
	RB_TrackCSMWrites(NULL);
	RB_EndCSMWrites(0);
	assert(RB_CSMRestoreRegion(0,1024,&x,&y,&w,&h) && x+w==1024 && x<842);
	reuse.integer=0;
	assert(RB_CSMRestoreRegion(0,1024,&x,&y,&w,&h) && w==1024);
	RB_BeginCSMWrites(0,0);
	RB_EndCSMWrites(0);
	reuse.integer=7;
	assert(RB_CSMRestoreRegion(0,1024,&x,&y,&w,&h) && w==1024);
}

static qboolean RB_DlightShadowSurfaceBounds(const int *s,vec3_t lo,vec3_t hi) {
	int i;
	for(i=0;i<3;i++){ lo[i]=-1; hi[i]=1; }
	return *s>=0;
}
static qboolean RB_IQMSkinBounds(const srfIQModel_t *s,vec3_t lo,vec3_t hi) {
	(void)s; (void)lo; (void)hi; return 0;
}
static void RB_BuildDlightShadowView(const dlight_t *dl,const int *plan,int face,int height,viewParms_t *view) {
	int i;
	(void)dl; (void)plan; (void)height;
	memset(view,0,sizeof(*view));
	for(i=0;i<4;i++){
		view->frustum[i].normal[face/2]=(face&1)?-0.707107f:0.707107f;
		view->frustum[i].normal[(face/2+1+i/2)%3]=(i&1)?-0.707107f:0.707107f;
	}
}
#include "../code/renderercommon/tr_point_shadow_list.h"

static void test_faces(void) {
	int i, type=0;
	dlight_t dl={0};
	srfIQModel_t model={SF_IQM,3};
	litSurf_t surf={&type};
	trRefEntity_t *ent=&backEnd.refdef.entities[0];
	for(i=0;i<3;i++) ent->e.axis[i][i]=1;
	ent->e.origin[0]=20;
	RB_BeginPointList(&dl,NULL,1024);
	assert(RB_QueuePointCaster(&surf,NULL,REFENTITYNUM_WORLD));
	assert(rb_pointList.moving==0 && rb_pointList.casters[0].faces==63);
	assert(RB_QueuePointCaster(&surf,NULL,0));
	assert(rb_pointList.moving==1 && backEnd.currentEntity==NULL);
	ent->e.origin[1]=20;
	assert(RB_PointCasterFaces(&type,0)==5); // seam between +X and +Y
	ent->e.origin[1]=30;
	assert(RB_PointCasterFaces(&type,0)==4);
	ent->e.axis[0][0]=-14;
	assert(RB_PointCasterFaces(&type,0)==5);
	ent->iqmCorrections=1;
	assert(RB_PointCasterFaces(&model.type,0)==63);
	nocull.integer=1;
	assert(RB_PointCasterFaces(&type,0)==63);
	assert(!RB_QueuePointCaster(&surf,NULL,0) && !rb_pointList.active);
}

#ifdef USE_VULKAN
typedef uintptr_t VkBuffer;
typedef uint64_t VkDeviceSize;
#else
#define RENDERER_GLX
#endif
#include "../code/renderercommon/tr_shadow_bindings.h"

static void test_bindings(void) {
	srfIQModel_t parts[3]={{1,3},{1,3},{1,3}};
	shader_t shader={0};
	shadowBinding_t *entry;
	backEnd.currentEntity=&backEnd.refdef.entities[0];
	tr.defaultShader=tess.shader=&shader;
	tess.numVertexes=tess.iqmVertexes=tess.numIndexes=tess.iqmIndexes=6;
	tess.iqmSections=2;
	tess.iqmOrder[0]=&parts[0]; tess.iqmOrder[1]=&parts[1];
	RB_ShadowBindingScope(qtrue);
	entry=RB_ShadowBinding();
	assert(entry && !entry->buffer);
	entry->buffer=5;
	entry->bounds.valid=qtrue;
	assert(RB_ShadowBinding()->buffer==5);
	assert(RB_ShadowBinding()->bounds.valid);
	tess.iqmOrder[1]=&parts[2];
	assert(!RB_ShadowBinding()->buffer);
	assert(!RB_ShadowBinding()->bounds.valid);
	RB_ShadowBinding()->buffer=1;
	RB_ShadowBinding()->bounds.valid=qtrue;
	RB_ShadowBindingScope(qfalse);
	assert(!RB_ShadowBinding());
	RB_ShadowBindingScope(qtrue);
	assert(!RB_ShadowBinding()->buffer);
	assert(!RB_ShadowBinding()->bounds.valid);
	RB_ShadowBinding()->buffer=2;
	backEnd.currentEntity=&tr.worldEntity;
	assert(!RB_ShadowBinding()->buffer);
	tess.iqmSections=17;
	assert(!RB_ShadowBinding());
	tess.iqmSections=2;
	tess.numIndexes++;
	assert(!RB_ShadowBinding());
	tess.numIndexes--;
	shader.numDeforms=1;
	assert(!RB_ShadowBinding());
	shader.numDeforms=0;
	reuse.integer=0;
	RB_ShadowBindingScope(qtrue);
	assert(!RB_ShadowBinding());
}

int main(void) {
	test_restore();
	test_faces();
	test_bindings();
	puts("Shadow restore and cube-face coverage passed");
	return 0;
}
