"""Check GLX IQM grouping on x64 without OpenGL. Use --source PATH for another tr_model_iqm.c."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[2] / "code" / "renderer" / "tr_model_iqm.c"


class IQMGroupTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        text = SOURCE.read_text(encoding="utf-8")
        start = text.index("qboolean RB_IQMOutfitLayers(")
        append = text.index("static qboolean RB_IQMCanAppend(", start)
        helpers = text[start:text.index("\n}", append) + 2]
        compiler = shutil.which("cl" if os.name == "nt" else "cc")
        if not compiler:
            raise unittest.SkipTest("C compiler required for GLX IQM grouping fixture")
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        src = Path(temp.name) / "iqm_group.c"
        cls.exe = src.with_suffix(".exe")
        src.write_text(STUBS + helpers + CHECKS, encoding="utf-8")
        args = ([compiler, "/nologo", "/W4", "/Fe:" + str(cls.exe), str(src)]
                if os.name == "nt" else [compiler, "-std=c99", str(src), "-o", str(cls.exe)])
        cls.flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
        subprocess.run(args, cwd=temp.name, creationflags=cls.flags, check=True)

    def check_case(self, case):
        result = subprocess.run([str(self.exe), case], cwd=self.exe.parent, capture_output=True,
                                text=True, creationflags=self.flags)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_outfit_layers(self):
        self.check_case("layers")

    def test_group_modes(self):
        self.check_case("modes")

    def test_batch_boundaries(self):
        self.check_case("bounds")

    def test_pass_fallbacks(self):
        self.check_case("passes")


STUBS = r"""
#include <stdio.h>
#include <string.h>
#if !defined(_M_X64) && !defined(__x86_64__)
#error This fixture requires an x64 compiler
#endif
#define ARRAY_LEN(a) (sizeof(a)/sizeof(*(a)))
typedef int qboolean;
enum { qfalse, qtrue, SS_OPAQUE=3, ACFF_NONE=0, DFT_NONE=0, TCGEN_TEXTURE=3,
       CGEN_IDENTITY_LIGHTING=1, CGEN_ENTITY=3, AGEN_IDENTITY=0, AGEN_CONST=9,
       VPF_DLIGHT_SHADOW=0x20, TESS_DRAW_VERTS=8000, TESS_DRAW_INDEXES=48000,
       GLS_DEFAULT=0x100, GLS_SRCBLEND_DST_COLOR=3, GLS_SRCBLEND_SRC_ALPHA=5,
       GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA=0x60 };
typedef struct { int *data; int num_vertexes, num_triangles; } srfIQModel_t;
typedef struct {
    int *image[1];
    int vertexLightmap, isVideoMap, isScreenMap, numImageAnimations, tcGen, numTexMods;
} textureBundle_t;
typedef struct {
    unsigned stateBits;
    int active, mtEnv, depthFragment, adjustColorsForFog, rgbGen, alphaGen;
    textureBundle_t bundle[2];
} shaderStage_t;
typedef struct shader_s {
    int sort, entityMergable, numDeforms, polygonOffset, dfType;
    struct shader_s *remappedShader;
    void (*optimalStageIteratorFunc)(void);
} shader_t;
static struct {
    shader_t *shader;
    shaderStage_t **xstages;
    const srfIQModel_t *iqmOrder[16];
    int iqmOutfitBlocked, iqmSections, numPasses, numVertexes, iqmVertexes, numIndexes, iqmIndexes;
    int vboIndex, fogNum, liquidSort, dlightPass, csmShadowPass, csmCasterPass;
} tess;
static struct { struct { int passFlags; } viewParms; } backEnd;
static struct {
    struct { int enabled; } csm;
    shader_t *shadowShader, *enemyOutlineShader, *enemyRimShader, *whiteShader, *defaultShader;
} tr;
typedef struct { int integer; } cvar_t;
#define CVAR(name) static cvar_t name##Value, *name = &name##Value
CVAR(r_glxIQMGroup); CVAR(r_glxIQMDrawBatch); CVAR(r_glxLightShadowFastPath);
CVAR(r_celShading); CVAR(r_showtris); CVAR(r_shownormals);
static cvar_t debug[4];
static struct { cvar_t *skipSmallBatches, *skipLargeBatches, *debugShaderIndex, *forceMergeEntities; }
    qlRendererCvars = {debug, debug+1, debug+2, debug+3};
static int dlightMode = 2, casterAvailable = 1;
static int R_GetDlightMode(void) { return dlightMode; }
static int ARB_CSMCasterAvailable(void) { return casterAvailable; }
static void RB_StageIteratorGeneric(void) {}
"""

CHECKS = r"""
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)
#define GROUP() RB_IQMCanGroupLayers(&part)
#define APPEND() RB_IQMCanAppend(&part)
#define REJECT(field,bad,good) do { field = (bad); CHECK(!APPEND()); field = (good); } while (0)
#define EXCLUDE(field,bad,good) do { \
    field = (bad); CHECK(!RB_IQMOutfitLayers() && !GROUP() && !APPEND()); field = (good); \
} while (0)

int main(int argc, char **argv) {
    int i, data, other, images[3];
    shader_t shader = {0}, white, depth;
    srfIQModel_t prior[16], part = {&data, 1200, 1900};
    shaderStage_t stages[4] = {0}, *stageList[5] = {0};
    const unsigned states[] = {0x100, 0x63, 0x65, 0x65};
    const int rgb[] = {CGEN_IDENTITY_LIGHTING, CGEN_ENTITY, CGEN_IDENTITY_LIGHTING, CGEN_ENTITY};
    const int alpha[] = {AGEN_IDENTITY, AGEN_IDENTITY, AGEN_IDENTITY, AGEN_CONST};
    CHECK(argc == 2);
    shader.sort = tess.liquidSort = SS_OPAQUE;
    shader.optimalStageIteratorFunc = RB_StageIteratorGeneric;
    tess.shader = &shader;
    tess.xstages = stageList;
    white = depth = shader;
    tr.whiteShader = &white;
    tr.defaultShader = &depth;
    r_glxIQMDrawBatch->integer = r_glxIQMGroup->integer = 1;
    tess.numPasses = 4;
    tess.numVertexes = tess.iqmVertexes = 2400;
    tess.numIndexes = tess.iqmIndexes = 11400;
    tess.iqmSections = 2;
    for (i=0; i<16; ++i) {
        prior[i] = part;
        tess.iqmOrder[i] = &prior[i];
    }
    for (i=0; i<4; ++i) {
        tess.xstages[i] = &stages[i];
        stages[i].active = 1;
        stages[i].stateBits = states[i];
        stages[i].rgbGen = rgb[i];
        stages[i].alphaGen = alpha[i];
        stages[i].bundle[0].tcGen = TCGEN_TEXTURE;
        stages[i].bundle[0].image[0] = &images[i%3];
    }
    CHECK(RB_IQMOutfitLayers() && GROUP() && APPEND());
    if (!strcmp(argv[1],"layers")) {
        EXCLUDE(tess.numPasses,3,4); EXCLUDE(tess.numPasses,5,4);
        EXCLUDE(tess.xstages,NULL,stageList); EXCLUDE(stageList[4],&stages[0],NULL);
        EXCLUDE(tess.shader,NULL,&shader);
        EXCLUDE(shader.polygonOffset,1,0); EXCLUDE(shader.remappedShader,&white,NULL);
        EXCLUDE(shader.dfType,1,DFT_NONE); EXCLUDE(shader.numDeforms,1,0);
        EXCLUDE(tess.iqmOutfitBlocked,1,0);
        EXCLUDE(tess.vboIndex,1,0); EXCLUDE(tess.fogNum,1,0);
        EXCLUDE(tess.liquidSort,0,SS_OPAQUE); EXCLUDE(shader.sort,0,SS_OPAQUE);
        EXCLUDE(shader.entityMergable,1,0); EXCLUDE(dlightMode,0,2);
        EXCLUDE(r_celShading->integer,1,0); EXCLUDE(qlRendererCvars.forceMergeEntities->integer,1,0);
        EXCLUDE(stages[3].bundle[0].image[0],&images[1],&images[0]);
        for (i=0; i<4; ++i) {
            shaderStage_t *s = &stages[i];
            textureBundle_t *b = &s->bundle[0];
            EXCLUDE(tess.xstages[i],NULL,s);
            EXCLUDE(s->active,0,1); EXCLUDE(s->mtEnv,1,0);
            EXCLUDE(s->depthFragment,1,0); EXCLUDE(s->adjustColorsForFog,1,ACFF_NONE);
            EXCLUDE(s->rgbGen,rgb[i^1],rgb[i]); EXCLUDE(s->alphaGen,alpha[i==3 ? 0 : 3],alpha[i]);
            EXCLUDE(s->stateBits,states[i]^GLS_DEFAULT,states[i]);
            EXCLUDE(b->vertexLightmap,1,0);
            EXCLUDE(b->isVideoMap,1,0); EXCLUDE(b->isScreenMap,1,0);
            EXCLUDE(b->numImageAnimations,2,0); EXCLUDE(b->image[0],NULL,&images[i%3]);
            EXCLUDE(b->tcGen,0,TCGEN_TEXTURE); EXCLUDE(b->numTexMods,1,0);
        }
        CHECK(APPEND());
    } else if (!strcmp(argv[1],"modes")) {
        int csm, mode;
        /* Mode 2 recognizes the same material but keeps distinct section batches. */
        for (csm=0; csm<=1; ++csm) {
            tr.csm.enabled = csm;
            for (mode=0; mode<=2; ++mode) {
                r_glxIQMGroup->integer = mode;
                CHECK(RB_IQMOutfitLayers() && GROUP());
                r_glxIQMDrawBatch->integer = 0;
                CHECK(!APPEND());
                r_glxIQMDrawBatch->integer = 1;
                CHECK(APPEND() == (mode == 1));
                r_glxIQMDrawBatch->integer = 2;
                CHECK(APPEND() == (mode == 1));
            }
        }
    } else if (!strcmp(argv[1],"bounds")) {
        REJECT(tess.iqmSections,0,2);
        REJECT(tess.iqmOrder[1],NULL,&prior[1]); REJECT(tess.iqmOrder[1],&part,&prior[1]);
        REJECT(prior[1].data,&other,&data);
        tess.iqmSections = 15;
        CHECK(APPEND());
        REJECT(tess.iqmSections,16,15);
        tess.numVertexes = tess.iqmVertexes = TESS_DRAW_VERTS - part.num_vertexes;
        tess.numIndexes = tess.iqmIndexes = TESS_DRAW_INDEXES - 3*part.num_triangles;
        CHECK(APPEND());
        REJECT(part.num_vertexes,1201,1200); REJECT(part.num_triangles,1901,1900);
        REJECT(tess.iqmVertexes,0,tess.numVertexes); REJECT(tess.iqmIndexes,0,tess.numIndexes);
        REJECT(shader.optimalStageIteratorFunc,NULL,RB_StageIteratorGeneric);
        REJECT(tr.shadowShader,&shader,NULL); REJECT(tr.enemyOutlineShader,&shader,NULL);
        REJECT(tr.enemyRimShader,&shader,NULL);
        REJECT(r_showtris->integer,1,0); REJECT(r_shownormals->integer,1,0);
        for (i=0; i<3; ++i) REJECT(debug[i].integer,1,0);
        CHECK(APPEND());
    } else if (!strcmp(argv[1],"passes")) {
        REJECT(r_glxIQMDrawBatch->integer,0,1);
        tess.dlightPass = 1;
        CHECK(!GROUP() && !APPEND());
        tr.csm.enabled = 1;
        CHECK(!GROUP() && APPEND());
        tess.dlightPass = 0;
        REJECT(r_glxIQMGroup->integer,0,1);
        tess.csmShadowPass = 1;
        CHECK(!GROUP() && !APPEND());
        tess.shader = tr.whiteShader;
        CHECK(APPEND());
        tess.csmShadowPass = 0;
        tess.csmCasterPass = 1;
        CHECK(!GROUP() && !APPEND());
        tess.shader = tr.defaultShader;
        CHECK(APPEND());
        REJECT(casterAvailable,0,1);
        tess.csmCasterPass = 0;
        backEnd.viewParms.passFlags = VPF_DLIGHT_SHADOW;
        CHECK(!GROUP() && !APPEND());
        r_glxLightShadowFastPath->integer = 1;
        CHECK(APPEND());
        REJECT(tess.shader,&shader,tr.defaultShader);
        backEnd.viewParms.passFlags = 0;
        tess.shader = &shader;
        tess.numPasses = 1;
        r_glxIQMGroup->integer = 0;
        CHECK(APPEND());
        REJECT(stages[0].depthFragment,1,0);
        tr.csm.enabled = 0;
        CHECK(!APPEND());
        r_glxIQMDrawBatch->integer = 2;
        CHECK(APPEND());
        REJECT(tess.numPasses,2,1);
    } else {
        return 2;
    }
    return 0;
}
"""


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, add_help=False)
    parser.add_argument("--source", type=Path, default=SOURCE)
    options, remaining = parser.parse_known_args()
    SOURCE = options.source
    unittest.main(argv=[sys.argv[0], *remaining])
