from __future__ import annotations

import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
QFILES = ROOT / "code" / "qcommon" / "qfiles.h"
RENDERER_DIRS = ("renderer", "renderervk", "rendererrtx")

# Retail Quake Live doubled Quake III's per-surface tessellator budget; QLSRP
# qcommon/qfiles.h carries SHADER_MAX_VERTEXES 2000 and retail's R_LoadMD3
# rejects on `>`, so a surface sitting exactly on the cap still loads there.
RETAIL_SHADER_MAX_VERTEXES = 2000


def _define(source: str, name: str) -> str:
    match = re.search(rf"(?m)^#define\s+{name}\s+(?P<value>\S+)", source)
    assert match is not None, f"{name} is not defined"
    return match.group("value")


class SurfaceGeometryLimitsSourceTests(unittest.TestCase):
    def setUp(self) -> None:
        self.qfiles = QFILES.read_text(encoding="utf-8")

    def test_batch_covers_every_surface_retail_accepts(self) -> None:
        verts = int(_define(self.qfiles, "SHADER_MAX_VERTEXES"))
        self.assertEqual(verts, RETAIL_SHADER_MAX_VERTEXES)
        self.assertEqual(
            _define(self.qfiles, "SHADER_MAX_INDEXES"), "(6*SHADER_MAX_VERTEXES)"
        )
        # 4000 triangles is the retail per-surface companion cap.
        self.assertEqual(6 * verts, 3 * 4000)

    def test_batch_capacity_preserves_simd_member_alignment(self) -> None:
        verts = int(_define(self.qfiles, "SHADER_MAX_VERTEXES"))
        indexes = 6 * verts
        # shaderCommands_t starts with the index array, followed by vec4
        # vertex arrays. Every variable-sized member must end on a 16-byte
        # boundary on 32-bit builds; an odd spare vertex breaks this contract.
        self.assertEqual((indexes * 4) % 16, 0)
        self.assertEqual((verts * 16) % 16, 0)
        self.assertEqual((verts * 8) % 16, 0)
        self.assertEqual((verts * 4) % 16, 0)

    def test_batch_stays_within_the_md3_format_caps(self) -> None:
        verts = int(_define(self.qfiles, "SHADER_MAX_VERTEXES"))
        self.assertLessEqual(verts, int(_define(self.qfiles, "MD3_MAX_VERTS")) + 1)

    def test_renderers_derive_batch_arrays_from_the_shared_limits(self) -> None:
        for renderer in RENDERER_DIRS:
            local = (ROOT / "code" / renderer / "tr_local.h").read_text(
                encoding="utf-8"
            )
            with self.subTest(renderer=renderer):
                verts, indices = "SHADER_MAX_VERTEXES", "SHADER_MAX_INDEXES"
                if renderer == "renderer":
                    self.assertIn("#define TESS_DRAW_VERTS (GLX_IQM_BATCH_SCALE * SHADER_MAX_VERTEXES)", local)
                    self.assertIn("#define TESS_DRAW_INDEXES (GLX_IQM_BATCH_SCALE * SHADER_MAX_INDEXES)", local)
                    self.assertIn("#define TESS_DRAW_VERTS SHADER_MAX_VERTEXES", local)
                    self.assertIn("#define TESS_DRAW_INDEXES SHADER_MAX_INDEXES", local)
                    verts, indices = "TESS_DRAW_VERTS", "TESS_DRAW_INDEXES"
                self.assertIn(f"indexes[{indices}]", local)
                self.assertIn(f"xyz[{verts}*2]", local)
                self.assertIn(f"normal[{verts}]", local)
                self.assertIn(f"vertexColors[{verts}]", local)
                # a literal budget here would silently desync from qfiles.h
                self.assertNotRegex(local, r"\[\s*(?:1000|2000|2001)\s*\]")

    def test_glx_expansion_is_local_to_compatible_iqm_sections(self) -> None:
        renderer = ROOT / "code/renderer"
        iqm = (renderer / "tr_model_iqm.c").read_text(encoding="utf-8")
        guard = iqm.split("static qboolean RB_IQMCanAppend(", 1)[1].split("\n}", 1)[0]
        for condition in ("!r_glxIQMDrawBatch->integer", "r_glxIQMDrawBatch->integer == 1 && !tr.csm.enabled",
                          "tess.numVertexes != tess.iqmVertexes",
                          "tess.numIndexes != tess.iqmIndexes", "tess.fogNum", "shader->numDeforms",
                          "r_celShading", "tess.liquidSort == SS_OPAQUE", "shader->sort == SS_OPAQUE",
                          "tess.numPasses == 1", "tess.dlightPass", "tess.csmShadowPass",
                          "tess.csmCasterPass", "VPF_DLIGHT_SHADOW", "skipSmallBatches", "skipLargeBatches",
                          "tess.numVertexes + surf->num_vertexes > TESS_DRAW_VERTS",
                          "tess.numIndexes + surf->num_triangles * 3 > TESS_DRAW_INDEXES"):
            self.assertIn(condition, guard)
        self.assertIn("mesh->num_vertexes > SHADER_MAX_VERTEXES", iqm)
        self.assertIn("mesh->num_triangles*3 > SHADER_MAX_INDEXES", iqm)
        self.assertIn("!RB_IQMCanAppend( surf )", iqm)
        shade = (renderer / "tr_shade.c").read_text(encoding="utf-8")
        self.assertIn("input->numIndexes > TESS_DRAW_INDEXES", shade)
        self.assertIn("input->numVertexes > TESS_DRAW_VERTS", shade)

    def test_overflow_predicates_allow_the_exact_retail_capacity(self) -> None:
        for renderer in RENDERER_DIRS:
            surface = (ROOT / "code" / renderer / "tr_surface.c").read_text(
                encoding="utf-8"
            )
            model = (ROOT / "code" / renderer / "tr_model.c").read_text(
                encoding="utf-8"
            )
            with self.subTest(renderer=renderer):
                self.assertIn(
                    "tess.numVertexes + verts <= SHADER_MAX_VERTEXES", surface
                )
                self.assertIn(
                    "tess.numIndexes + indexes <= SHADER_MAX_INDEXES", surface
                )
                self.assertIn("surf->numVerts > SHADER_MAX_VERTEXES", model)
                self.assertIn(
                    "surf->numTriangles*3 > SHADER_MAX_INDEXES", model
                )

    def test_iqm_influence_scratch_stays_off_the_stack(self) -> None:
        for renderer in RENDERER_DIRS:
            iqm = (ROOT / "code" / renderer / "tr_model_iqm.c").read_text(
                encoding="utf-8"
            )
            with self.subTest(renderer=renderer):
                if renderer in ("renderer", "renderervk"):
                    include = '#include "../renderercommon/tr_iqm_skin.h"'
                    self.assertIn(include, iqm)
                    iqm = iqm.replace(include, (ROOT / "code/renderercommon/tr_iqm_skin.h").read_text(encoding="utf-8"))
                    self.assertIn("float vertices[SHADER_MAX_VERTEXES * 12];", iqm)
                    self.assertIn("float normals[SHADER_MAX_VERTEXES * 9];", iqm)
                    self.assertIn("static iqmScratch_t rb_skinScratch;", iqm)
                    self.assertIn("static iqmScratch_t scratch[3];", iqm)
                    self.assertIn("float *influenceVtxMat = scratch->vertices;", iqm)
                    self.assertIn("float *influenceNrmMat = scratch->normals;", iqm)
                    self.assertNotRegex(iqm, r"(?m)^\s*iqmScratch_t\s+\w+")
                    if renderer == "renderervk":
                        continue
                self.assertIn(
                    "static float\tinfluenceVtxMat[SHADER_MAX_VERTEXES * 12];", iqm
                )
                self.assertIn(
                    "static float\tinfluenceNrmMat[SHADER_MAX_VERTEXES * 9];", iqm
                )


if __name__ == "__main__":
    unittest.main()
