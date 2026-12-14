"""Exercise GLX point-shadow and CSM geometry without a GL context."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

RENDERER = Path(__file__).resolve().parents[2] / "code" / "renderer"


def section(filename, begin, end):
    text = (RENDERER / filename).read_text(encoding="utf-8")
    first = text.index(begin)
    return text[first:text.index(end, first)]


class PointShadowTests(unittest.TestCase):
    def test_planner_matches_allocation(self):
        plan = (RENDERER / "tr_main.c").read_text(encoding="utf-8")
        alloc = section("tr_arb.c", "static qboolean FBO_DlightShadowAtlasWanted(",
                        "static qboolean FBO_SpotShadowAtlasWanted(")
        self.assertIn("POINT_SHADOW_TEXTURE_LIMIT", plan)
        self.assertIn("POINT_SHADOW_TEXTURE_LIMIT", alloc)
        self.assertIn("glxPointAtlasLimit / 2", alloc)
        self.assertLess(alloc.index("FBO_CleanDlightShadowAtlas();"),
                        alloc.index("return FBO_CreateDlightShadowAtlas();"))

    def test_world_state_boundaries_and_fallback(self):
        loop = section("tr_backend.c", "static int RB_RenderDlightShadowCasters(",
                       "static float RB_SpotShadowFov(")
        self.assertLess(loop.index("VBO_FlushPointCasters();"), loop.index("RB_SetDlightShadowCasterEntity("))
        self.assertLess(loop.index("VBO_QueuePointCaster("), loop.index("VBO_DrawDepthCasterItem("))
        self.assertLess(loop.index("VBO_FinishDepthCasterDraw();"), loop.index("ARB_DlightShadowCasterVBOEnd();"))
        generic = (RENDERER / "tr_shade.c").read_text(encoding="utf-8").split("void RB_StageIteratorGeneric( void )", 1)[1]
        self.assertLess(generic.index("ARB_DrawIQMLightCaster()"), generic.index("RB_ApplyDlightShadowCasterNormalBias();"))

    def test_actual_layout_and_index_queue(self):
        atlas = section("tr_main.c", "#define DLIGHT_SHADOW_MIN_FACE_SIZE", "qboolean R_SpotShadowAtlasLayout(")
        batch = section("tr_vbo.c", "static int pointCasterIndexes;", "\n#endif\n\nqboolean VBO_DrawDepthCasterItem(")
        self.compile_and_run(STUBS + atlas + batch + CHECKS)

    def test_csm_world_fallback(self):
        world = section("tr_backend.c", "static int RB_RenderCSMWorld(", "static uint64_t RB_CSMWorldTileKey(")
        self.assertIn("r_glxCsmWorldVbo->integer && r_vbo->integer && ARB_CSMCasterAvailable()", world)
        self.assertIn("*surf->data != SF_GRID && surf->shader->isStaticShader", world)
        self.assertLess(world.index("RB_CSMShadowSurfaceCulledForCascade("), world.index("VBO_QueueCSMWorld("))
        self.assertLess(world.index("VBO_QueueCSMWorld("), world.index("rb_surfaceTable["))
        self.assertLess(world.index("RB_EndSurface();"), world.index("ARB_DrawCSMCasterBatch( worldIndexes )"))
        settings = section("tr_backend.c", "static unsigned int RB_CSMDepthSettings(", "static qboolean RB_CSMShadowCacheSignature(")
        self.assertIn("r_glxCsmWorldVbo->integer", settings)

    def test_csm_receiver_bounds(self):
        near = section("tr_local.h", "#define CSM_FADE_START", "\ntypedef struct")
        bounds = (RENDERER.parent / "renderercommon/tr_csm_bounds.h").read_text(encoding="utf-8")
        self.compile_and_run(CSM_STUBS + near + bounds + CSM_CHECKS)

    def test_baked_receiver_layers(self):
        source = (RENDERER.parent / "renderercommon/tr_baked_lighting.inc").read_text(encoding="utf-8")
        code = source[source.index("float R_BakedContactScale("):]
        self.compile_and_run(BAKED_STUBS + code + BAKED_CHECKS)

    def test_forward_receiver_bounds_both_renderers(self):
        bounds = (RENDERER.parent / "renderercommon/tr_light_bounds.h").read_text(encoding="utf-8")
        self.compile_and_run("#include <assert.h>\n" + bounds + r"""
int main(void) {
    float lo[3] = {0,0,0}, hi[3] = {32,32,32}, p[3] = {0,0,0};
    float a[3] = {-60,16,16}, b[3] = {96,16,16};
    int x,y,z;
    assert(!R_OutsideLightRange(p,p,0,lo,hi));    // touches corner
    assert(!R_OutsideLightRange(a,a,60,lo,hi));  // exact tangent
    assert(!R_OutsideLightRange(a,a,59,lo,hi));  // conservative margin
    assert(!R_OutsideLightRange(a,b,1,lo,hi));   // segment crosses box
    a[1] = b[1] = -30;
    assert(R_OutsideLightRange(b,a,10,lo,hi));
    a[0] = a[1] = -9;
    assert(R_OutsideLightRange(a,a,10,lo,hi));   // cube hits, sphere misses
    for (x=-50;x<80;x+=3) for (y=-50;y<80;y+=5) for (z=-50;z<80;z+=7) {
        int i;
        p[0]=(float)x; p[1]=(float)y; p[2]=(float)z;
        for (i=0;i<=100;++i) {
            int j;
            float d=0;
            for (j=0;j<3;++j) {
                float v=p[j]+(b[j]-p[j])*(i*0.01f);
                float e=v<0 ? -v : (v>32 ? v-32 : 0);
                d+=e*e;
            }
            if (d<=100) {
                assert(!R_OutsideLightRange(p,b,10,lo,hi));
                assert(!R_OutsideLightRange(b,p,10,lo,hi));
            }
        }
    }
    return 0;
}
""")

    def compile_and_run(self, fixture):
        compiler = shutil.which("cl" if os.name == "nt" else "cc")
        if not compiler:
            self.skipTest("C compiler required for GLX shadow fixture")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "point_shadow.c"
            exe = Path(tmp) / "point_shadow.exe"
            src.write_text(fixture, encoding="utf-8")
            args = ([compiler, "/nologo", "/W4", "/Fe:" + str(exe), str(src)]
                    if os.name == "nt" else [compiler, "-std=c99", str(src), "-o", str(exe)])
            subprocess.run(args, cwd=tmp, check=True)
            subprocess.run([str(exe)], cwd=tmp, check=True)


STUBS = r"""
#include <stdint.h>
#include <string.h>
#include <assert.h>
#define RENDERER_GLX 1
#define DLIGHT_SHADOW_FACES 6
#define MAX_DLIGHTS 32
#define Com_Memset memset
#define MIN(a,b) ((a)<(b)?(a):(b))
#define Com_Clamp(a,b,v) ((v)<(a)?(a):MIN(v,b))
typedef int qboolean, cullType_t;
enum {qfalse, qtrue};
typedef struct { int maxLights, totalFaces, faceSize, columns, rows, width, height; } dlightShadowAtlasLayout_t;
typedef uint32_t glIndex_t;
typedef void GLvoid;
typedef struct { int vboOffset, normalOffset, iboOffset; } shader_t;
enum {BAKED_TOWARD_SUN=1, BAKED_AWAY_FROM_SUN=2};
typedef struct { int index_offset, soft_offset, num_indexes, bakedFacing; } vbo_item_t;
static struct { int worldNormalOffset, items_count, ibo_size; vbo_item_t *items;
    unsigned char *ibo_buffer; glIndex_t *soft_buffer; } world_vbo;
static struct { float xyz[1][4], normal[1][4]; } tess;
static struct { struct { int c_dlightShadowAtlasDraws; } pc; } backEnd;
static int depthCasterVertexOffset = -1, depthCasterNormalOffset = -1, bound = 1, mode;
static unsigned draws, lengths[8], modes[8], submitted[8][6];
static int dataBound;
static const void *vertex, *normal;
static int VBO_BeginDepthCasterDraw(void) { return 1; }
#define VBO_UnBind() (dataBound = bound = 0)
#define VBO_BindData() (dataBound = 1)
#define VBO_BindIndex(v) (bound = (v))
#define GL_Cull(v) (mode = (v))
#define qglVertexPointer(size,type,stride,addr) (vertex = (addr))
#define qglNormalPointer(type,stride,addr) (normal = (addr))
#define GLX_CompatDrawElements(a,count,b,source,c,d) capture(count,source)
static void capture(int n, const glIndex_t *indices) {
    assert(!bound && n > 0 && n <= 6 && draws < 8);
    if (draws >= 3) {
        assert(dataBound && !vertex);
        if (draws == 3) assert((intptr_t)normal == world_vbo.worldNormalOffset);
        else assert(normal == tess.normal);
    }
    lengths[draws] = n;
    modes[draws] = mode;
    memcpy(submitted[draws++], indices, n*sizeof(*indices));
}
"""

CHECKS = r"""
int main(void) {
    dlightShadowAtlasLayout_t a;
    int lights, size, cap;
    glIndex_t ibo[] = {0,2,1, 1,0,2}, scratch[6];
    vbo_item_t items[] = {{0,0,0,0}, {0,0,3,0}, {0,12,3,0}, {0,24,3,0}};
    shader_t first = {0,160,0}, second = {48,208,12}, bad = {48,208,24};
    assert(R_DlightShadowAtlasLayout(4,1024,2048,&a) && a.faceSize == 256);
    assert(R_DlightShadowAtlasLayout(4,512,8192,&a) && a.faceSize == 512 && a.width*a.height == 24*512*512);
    assert(R_DlightShadowAtlasLayout(4,1024,8192,&a) && a.faceSize == 1024 && a.width*a.height == 24*1024*1024);
    for(lights=1;lights<=32;++lights) for(size=64;size<=1024;size*=2) for(cap=256;cap<=8192;cap*=2) {
        int ok = R_DlightShadowAtlasLayout(lights,size,cap,&a);
        if (!ok) { assert((cap/64)*(cap/64) < lights*6); continue; }
        assert(a.width <= cap && a.height <= cap && a.columns*a.rows >= lights*6);
        assert(a.faceSize <= size && a.faceSize >= 64);
        assert(a.faceSize == size || (cap/(2*a.faceSize))*(cap/(2*a.faceSize)) < lights*6);
    }
    world_vbo.worldNormalOffset = 160;
    world_vbo.items_count = 3;
    world_vbo.items = items;
    world_vbo.ibo_buffer = (unsigned char *)ibo;
    world_vbo.ibo_size = sizeof(ibo);
    world_vbo.soft_buffer = scratch;
    assert(!VBO_QueuePointCaster(&first,0,0) && !VBO_QueuePointCaster(&bad,3,0));
    assert(!VBO_QueuePointCaster(&second,1,0));
    assert(VBO_QueuePointCaster(&first,1,0) && VBO_QueuePointCaster(&second,2,0));
    assert(!draws && VBO_QueuePointCaster(&first,1,0)); /* capacity */
    assert(draws == 1 && lengths[0] == 6 && modes[0] == 0);
    assert(submitted[0][1] == 2 && submitted[0][3] == 4 && submitted[0][4] == 3 && submitted[0][5] == 5);
    assert(VBO_QueuePointCaster(&second,2,1)); /* cull switch */
    assert(draws == 2 && lengths[1] == 3 && modes[1] == 0);
    VBO_FlushPointCasters();
    VBO_FlushPointCasters();
    assert(draws == 3 && modes[2] == 1 && backEnd.pc.c_dlightShadowAtlasDraws == 3);
    {
        int count = 0;
        assert(!VBO_QueueCSMWorld(&bad,3,&count,NULL,qfalse) && count == 0);
        assert(VBO_QueueCSMWorld(&first,1,&count,NULL,qfalse) && count == 3);
        assert(VBO_QueueCSMWorld(&second,2,&count,NULL,qfalse) && count == 6);
        assert(!VBO_QueueCSMWorld(&first,1,&count,NULL,qfalse) && count == 6);
        assert(!memcmp(scratch, submitted[0], sizeof(scratch)) && draws == 3);
        VBO_DrawCSMWorld(count,qtrue,qfalse);
        assert(!dataBound && vertex == tess.xyz && normal == tess.normal);
        VBO_DrawCSMWorld(count,qfalse,qfalse);
        assert(!dataBound && vertex == tess.xyz && draws == 5);
        assert(!memcmp(submitted[3], submitted[4], sizeof(scratch)));
    }
    {
        int count=0, tail=0;
        assert(VBO_QueueCSMWorld(&second,2,&count,&tail,qtrue) && tail==3 && !count);
        assert(VBO_QueueCSMWorld(&first,1,&count,&tail,qfalse) && count==3);
        assert(!VBO_QueueCSMWorld(&first,1,&count,&tail,qfalse));
        assert(!VBO_QueueCSMWorld(&second,2,&count,&tail,qtrue));
        assert(count==3 && tail==3);
        VBO_DrawCSMWorld(count,qfalse,qfalse);
        VBO_DrawCSMWorld(tail,qfalse,qtrue);
        assert(!memcmp(submitted[5],ibo,3*sizeof(glIndex_t)));
        assert(!memcmp(submitted[6],submitted[4]+3,3*sizeof(glIndex_t)));
        assert(!dataBound && vertex==tess.xyz && draws==7);
    }
    {
        int count=0, tail=0;
        items[1].bakedFacing=BAKED_AWAY_FROM_SUN;
        assert(VBO_QueueCSMWorld(&first,1,&count,&tail,qtrue) && !count && !tail);
        items[1].bakedFacing|=BAKED_TOWARD_SUN;
        assert(!VBO_QueueCSMWorld(&first,1,&count,&tail,qfalse) && !count && !tail);
        assert(VBO_QueueCSMWorld(&first,1,&count,NULL,qfalse) && count==3);
    }
    return 0;
}
"""

BAKED_STUBS = r"""
#include <assert.h>
#include <stddef.h>
#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
#define VectorSubtract(a,b,r) do {int k; for(k=0;k<3;k++) (r)[k]=(a)[k]-(b)[k];} while(0)
#define CrossProduct(a,b,r) do {int k; for(k=0;k<3;k++) (r)[k]=(a)[(k+1)%3]*(b)[(k+2)%3]-(a)[(k+2)%3]*(b)[(k+1)%3];} while(0)
typedef float vec3_t[3];
typedef int qboolean, surfaceType_t;
typedef unsigned glIndex_t;
enum {qfalse,qtrue,SF_FACE,CT_FRONT_SIDED,CT_BACK_SIDED,CT_TWO_SIDED};
enum {BAKED_TOWARD_SUN=1, BAKED_AWAY_FROM_SUN=2};
typedef struct {int numDeforms,remappedShader,cullType;} shader_t;
typedef struct {surfaceType_t type; struct {vec3_t normal;float dist;} plane;} srfSurfaceFace_t;
static struct {int ready;} baked;
static struct {int worldEntity; struct {vec3_t directionToSun;} worldSun;} tr;
static struct {int *currentEntity;struct {struct {vec3_t origin;} or;} viewParms;} backEnd;
static struct {int numIndexes; glIndex_t indexes[6]; vec3_t xyz[6];} tess =
    {6,{0,1,2,3,4,5},{{0,0,1},{0,1,1},{1,0,1},{0,0,-1},{0,1,-1},{1,0,-1}}};
"""
BAKED_CHECKS = r"""
int main(void) {
    shader_t shader={0,0,CT_FRONT_SIDED};
    srfSurfaceFace_t roof={SF_FACE,{{0,0,-1},-1}};
    vec3_t eye={0,0,0};
    tr.worldSun.directionToSun[2]=1;
    assert(!R_BakedSunBackface(&roof.type,&shader,eye) && !R_BakedContactScale(4000));
    baked.ready=1;
    assert(R_BakedContactScale(4000)==100);
    assert(R_BakedSunBackface(&roof.type,&shader,eye));
    shader.cullType=CT_TWO_SIDED;
    assert(R_BakedSunBackface(&roof.type,&shader,eye));
    eye[2]=2;
    assert(!R_BakedSunBackface(&roof.type,&shader,eye));
    R_FilterBakedReceivers();
    assert(tess.numIndexes==6); // models keep their own indices
    backEnd.currentEntity=&tr.worldEntity;
    baked.ready=0;
    R_FilterBakedReceivers();
    assert(tess.numIndexes==6);
    baked.ready=1;
    R_FilterBakedReceivers();
    assert(tess.numIndexes==3 && tess.indexes[0]==3 && tess.indexes[1]==4 && tess.indexes[2]==5);
    return 0;
}
"""

CSM_STUBS = r"""
#include <assert.h>
#include <math.h>
#include <string.h>
#define ID_INLINE inline
#define MAX(a,b) ((a)>(b)?(a):(b))
#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
typedef int qboolean;
enum {qfalse, qtrue};
typedef float vec3_t[3];
typedef struct { vec3_t lo, hi; } surfaceType_t;
typedef struct { vec3_t axis[3], bounds[2]; float texelSize, splitNear; } csmCascadePlan_t;
static struct { struct { struct { vec3_t origin; } or; } viewParms; } backEnd;
static struct { int integer; } nocull, *r_nocull = &nocull;
static int RB_DlightShadowSurfaceBounds(const surfaceType_t *s, vec3_t lo, vec3_t hi) {
    if (!s) return 0;
    memcpy(lo,s->lo,sizeof(vec3_t));
    memcpy(hi,s->hi,sizeof(vec3_t));
    return 1;
}
"""

CSM_CHECKS = r"""
int main(void) {
    csmCascadePlan_t c = {{{1,0,0},{0,1,0},{0,0,1}}, {{-300,-300,-300},{300,300,300}}, 1, 100};
    surfaceType_t slab = {{-250,-250,10},{250,250,11}}, box = {{0,0,0},{1,0,0}};
    float inner = R_CSMReceiverNear(&c,1);
    int x, y, i;
    assert(inner == 90 && R_CSMReceiverNear(&c,0) == 0);
    assert(!RB_CSMWorldReceiverCulled(&slab,&c,0,10000)); /* all corners outside */
    assert(!RB_CSMWorldReceiverCulled(NULL,&c,8100,10000));
    assert(RB_CSMWorldReceiverCulled(&box,&c,8100,10000));
    nocull.integer = 1;
    assert(!RB_CSMWorldReceiverCulled(&box,&c,8100,10000));
    nocull.integer = 0;
    backEnd.viewParms.or.origin[0] = -89;
    assert(!RB_CSMWorldReceiverCulled(&box,&c,8100,10000)); /* start of fade */
    backEnd.viewParms.or.origin[0] = -100;
    assert(!RB_CSMWorldReceiverCulled(&box,&c,8100,10000));
    backEnd.viewParms.or.origin[0] = -101;
    assert(RB_CSMWorldReceiverCulled(&box,&c,8100,10000));
    /* Verify mixed signs and the two-texel guard against eight corners. */
    c.axis[0][0] = -0.6f; c.axis[0][1] = 0.8f;
    c.axis[1][0] = 0.8f; c.axis[1][1] = 0.6f;
    c.bounds[0][0] = -5; c.bounds[1][0] = 7;
    for (x=-20; x<=20; ++x) for (y=-20; y<=20; ++y) {
        float lo=1000, hi=-1000;
        box.hi[2]=4; box.lo[0]=(float)x; box.hi[0]=(float)x+3;
        box.lo[1]=(float)y; box.hi[1]=(float)y+8;
        for (i=0;i<8;++i) {
            vec3_t p = {(i&1)?box.lo[0]:box.hi[0], (i&2)?box.lo[1]:box.hi[1], (float)(i&4)};
            float d=DotProduct(p,c.axis[0]);
            if (d<lo) lo=d;
            if (d>hi) hi=d;
        }
        assert(RB_CSMWorldReceiverCulled(&box,&c,0,40000) == (hi < -7 || lo > 9));
    }
    return 0;
}
"""

if __name__ == "__main__":
    unittest.main()
