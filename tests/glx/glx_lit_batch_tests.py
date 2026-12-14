"""Exercise the GLX world-light batcher on x64 without a GL context."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

RENDERER = Path(__file__).resolve().parents[2] / "code" / "renderer"


class LitBatchTests(unittest.TestCase):
    def test_world_index_runs(self):
        text = (RENDERER / "tr_vbo.c").read_text(encoding="utf-8")
        world = text[text.index("static const vbo_item_t *VBO_WorldItem("):
                     text.index("qboolean VBO_QueuePointCaster(")]
        lit = text[text.index("static const image_t *VBO_LitImage("):
                   text.index("qboolean RB_StageIteratorVBODlight(")]
        compiler = shutil.which("cl" if os.name == "nt" else "cc")
        if not compiler:
            self.skipTest("C compiler required for GLX world-light fixture")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "lit_batch.c"
            exe = Path(tmp) / "lit_batch.exe"
            src.write_text(STUBS + world + lit + CHECKS, encoding="utf-8")
            args = ([compiler, "/nologo", "/W4", "/Fe:" + str(exe), str(src)]
                    if os.name == "nt" else [compiler, "-std=c99", str(src), "-o", str(exe)])
            flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
            subprocess.run(args, cwd=tmp, creationflags=flags, check=True)
            subprocess.run([str(exe)], cwd=tmp, creationflags=flags, check=True)


STUBS = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if !defined(_M_X64) && !defined(__x86_64__)
#error This fixture requires an x64 compiler
#endif
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MIN_IBO_RUN 15  /* Five triangles would require the original device path. */
enum { MAX_VBO_STAGES=2, SS_OPAQUE=3, TESS_ST0=1, TESS_ST1=2, LSF_SHADOW_CASTER_ONLY=1 };
typedef uint32_t glIndex_t;
typedef int image_t;
typedef struct { int isVideoMap, isScreenMap, numImageAnimations; image_t *image[1]; } textureBundle_t;
typedef struct { int tessFlags; textureBundle_t bundle[2]; } shaderStage_t;
typedef struct {
    int vboOffset, normalOffset, iboOffset, isStaticShader, sort, cullType;
    int remappedShader, polygonOffset, numDeforms, lightingStage, lightingBundle;
    shaderStage_t *stages[MAX_VBO_STAGES];
} shader_t;
typedef struct { int index_offset, soft_offset, num_indexes, num_vertexes; } vbo_item_t;
typedef struct {
    int worldNormalOffset, worldLightOffset, ibo_size, items_count;
    int mergedLightIndexes, mergedLightItems, items_queue_vertexes, items_queue_count;
    vbo_item_t *items;
    unsigned char *ibo_buffer;
    glIndex_t *soft_buffer;
    int *items_queue;
} vbo_t;
typedef struct litSurf_s { int surface, sort, flags; struct litSurf_s *next; } litSurf_t;
static int VBO_WorldSurfaceItemIndex(int surface) { return surface; }
static vbo_t world_vbo;
static struct { float xyz[1][4]; shader_t *shader; } tess;
static struct { struct { int c_litWorldMerged; } pc; } backEnd;
typedef struct { int integer; } cvar_t;
static cvar_t debug[6], *r_debugSort=debug, *r_showtris=debug+1, *r_shownormals=debug+2;
static struct { cvar_t *debugShaderIndex, *skipSmallBatches, *skipLargeBatches; }
    qlRendererCvars = {debug+3, debug+4, debug+5};
"""

CHECKS = r"""
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)
int main(void) {
    glIndex_t ibo[] = {0,2,1, 1,0,2, 5,3,4, 2,1,0, 3,4,5}, scratch[15];
    const glIndex_t expected[] = {1,3,2, 5,4,6, 9,7,8, 12,11,10};
    vbo_item_t items[] = {{0}, {0,0,3,3}, {0,12,3,3}, {3,24,3,3}, {0,36,3,3}, {3,48,3,3}};
    int queue[] = {1}, i;
    image_t image, other;
    shaderStage_t a = {0}, b = {0};
    shader_t first = {16,272,0,1,SS_OPAQUE}, second = {64,320,12,1,SS_OPAQUE};
    shader_t third = {160,416,36,1,SS_OPAQUE}, bad;
    litSurf_t tail = {5,3,0,NULL}, next = {4,3,0,&tail};
    litSurf_t last = {3,2,0,&next}, head = {2,2,0,&last};
    vbo_t *v = &world_vbo;
    v->worldNormalOffset = 256; v->worldLightOffset = 512;
    v->items = items; v->items_count = 5; v->items_queue = queue; v->items_queue_count = 1;
    v->ibo_buffer = (unsigned char *)ibo; v->ibo_size = sizeof(ibo); v->soft_buffer = scratch;
    tess.shader = &first;
    first.stages[0] = third.stages[0] = &a;
    second.lightingStage = second.lightingBundle = 1;
    second.stages[1] = &b;
    a.tessFlags = TESS_ST0; b.tessFlags = TESS_ST1;
    a.bundle[0].image[0] = b.bundle[1].image[0] = &image;

#define REJECT(field,value) do { bad = second; bad.field = (value); CHECK(!VBO_MergeLitRun(&bad,&head)); } while (0)
    REJECT(cullType,1); REJECT(sort,4); REJECT(isStaticShader,0); REJECT(remappedShader,1);
    REJECT(polygonOffset,1); REJECT(numDeforms,1); REJECT(lightingStage,-1);
    REJECT(lightingStage,MAX_VBO_STAGES); REJECT(lightingBundle,2); REJECT(stages[1],NULL);
    REJECT(normalOffset,321); REJECT(iboOffset,0);
#define REJECT_STATE(field,value,reset) do { field = (value); CHECK(!VBO_MergeLitRun(&second,&head)); field = (reset); } while (0)
    REJECT_STATE(b.bundle[1].image[0],&other,&image);
    REJECT_STATE(b.bundle[1].numImageAnimations,2,0);
    REJECT_STATE(b.bundle[1].isVideoMap,1,0); REJECT_STATE(b.bundle[1].isScreenMap,1,0);
    REJECT_STATE(b.tessFlags,TESS_ST0,TESS_ST1); REJECT_STATE(a.tessFlags,0,TESS_ST0);
    REJECT_STATE(v->worldLightOffset,0,512); REJECT_STATE(v->items_queue_count,0,1);
    for (i=0; i<6; ++i) REJECT_STATE(debug[i].integer,1,0);
    REJECT_STATE(queue[0],0,1); REJECT_STATE(last.surface,6,3);
    REJECT_STATE(last.flags,LSF_SHADOW_CASTER_ONLY,0);
    CHECK(!v->mergedLightIndexes && !v->mergedLightItems && !backEnd.pc.c_litWorldMerged);
    CHECK(v->items_queue_count == 1 && queue[0] == 1);

    /* Stop before the other sort. Its first item fits but its second hits the limit. */
    CHECK(VBO_MergeLitRun(&second,&head) == &last);
    CHECK(!VBO_MergeLitRun(&third,&next));
    tail.surface = 0;
    CHECK(!VBO_MergeLitRun(&third,&next));
    CHECK(v->mergedLightIndexes == 9 && v->mergedLightItems == 3 && v->items_queue_vertexes == 9);
    CHECK(backEnd.pc.c_litWorldMerged == 1 && !memcmp(scratch,expected,9*sizeof(*scratch)));
    next.next = NULL;
    CHECK(VBO_MergeLitRun(&third,&next) == &next);
    CHECK(v->mergedLightIndexes == 12 && v->mergedLightItems == 4 && v->items_queue_vertexes == 12);
    CHECK(backEnd.pc.c_litWorldMerged == 2 && !memcmp(scratch,expected,sizeof(expected)));
    return 0;
}
"""


if __name__ == "__main__":
    unittest.main()
