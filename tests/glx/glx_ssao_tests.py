"""Run with the verified project Python. Independent of a window or GL driver."""
from math import hypot, sin, cos, pi
from pathlib import Path
import unittest

CODE = Path(__file__).resolve().parents[2] / "code"
ARB = (CODE / "renderer/tr_ssao.inc").read_text()
SHADER = (CODE / "rendererglx/glx_ssao.inc").read_text()
BACKEND = (CODE / "renderer/tr_backend.c").read_text()


class ScreenSpaceAO(unittest.TestCase):
    def test_projection_roundtrip(self):
        self.assertIn("-matrix[14], 1.0f-matrix[10]", SHADER)
        self.assertIn("uProjection.w - 2.0*d", SHADER)
        for near, far in [(4, 8192), (.5, 12000), (8, 2400)]:
            m10 = -(far + near) / (far - near)
            m14 = -2 * near * far / (far - near)
            for z in [near * 2, near * 4, far / 2]:
                d = 0.5 * (1 + (-z*m10 + m14) / z)
                self.assertGreater(d, .3)
                self.assertAlmostEqual(-m14 / (1 - m10 - 2*d), z, places=6)
        self.assertIn("d <= 0.30001 || d >= 0.9999999", SHADER)
        self.assertIn("if (t <= 0.0) continue;", SHADER)

    def test_odd_viewport_upsampling(self):
        self.assertIn("(width + 1)/2", ARB)
        self.assertIn("(height + 1)/2", ARB)
        self.assertIn("float((width+1)/2)", SHADER)
        for width in [1, 2, 501, 975, 1800]:
            half = (width+1) // 2
            for i in range(half):
                pixel = int((i + .5) * width / half)
                self.assertIn(pixel, range(width))

    def test_cgame_even_height_in_odd_window(self):
        # cg_view.c rounds down and GL inverts the top-left origin.
        height = 975
        h = height & ~1
        bottom = height - (height-h)//2 - h
        self.assertEqual((bottom,h), (1,974))
        self.assertIn("view->viewportY + view->viewportHeight > height", ARB)
        self.assertNotIn("view->viewportHeight != height", ARB)
        self.assertIn("uv-uViewport.xy", SHADER)
        self.assertIn("xy.y>=uViewport.w", SHADER)
        normalized = [((j+.5)/height - bottom/height) / (h/height) for j in range(height)]
        self.assertLess(normalized[0], 0)
        self.assertTrue(all(0 < y < 1 for y in normalized[1:]))
        self.assertAlmostEqual(normalized[1], 1-normalized[-1])

    def test_estimator_reference(self):
        self.assertIn("sum*0.375", SHADER)
        self.assertIn("inversesqrt(d2)-0.07", SHADER)
        def estimate(step):
            # A flat wall normal points towards the eye at negative view Z.
            total = 0
            for i in range(8):
                angle = pi/8 + i*2.39996323
                x, y = 3*(i+1)*cos(angle), 3*(i+1)*sin(angle)
                z = -step if x > 0 else 0
                distance = hypot(x,y,z)
                total += max(-z/distance-.07, 0) * max(1-(distance/24)**2, 0)
            return min(1.0, total*.375)
        self.assertEqual(estimate(0), 0)
        self.assertGreater(estimate(9), .1)
        self.assertEqual(estimate(1000), 0)

    def test_separate_destination_and_context_release(self):
        self.assertIn("!frameBufferMultiSampling && depthFadeTextureShared", ARB)
        self.assertIn("if ( ssaoSceneColor ) FBO_Bind( GL_FRAMEBUFFER, ssaoSceneColor )", ARB)
        self.assertIn("FBO_Clean( &ssaoHalf )", ARB)
        self.assertIn("qglDeleteFramebuffers( 1, &ssaoSceneColor )", ARB)
        self.assertNotIn("qglDeleteTextures", ARB)
        self.assertIn("FreeSsaoPrograms( deletePrograms )",
                      (CODE / "rendererglx/glx_post_shader.cpp").read_text())

    def test_disabled_default_and_stage(self):
        init = (CODE / "renderer/tr_init.c").read_text()
        for name, value in [("r_ssao","0"), ("r_ssaoStrength","0.35"), ("r_ssaoRadius","24")]:
            self.assertIn(f'Cvar_Get( "{name}", "{value}", CVAR_ARCHIVE_ND )', init)
        self.assertIn("r_ssao->integer && r_ssaoStrength->value > 0.0f", BACKEND)
        self.assertIn("RDF_NOWORLDMODEL", ARB)
        self.assertIn("R_ViewPassIsPortal( view )", ARB)
        self.assertLess(BACKEND.index("FBO_DrawSSAO();"), BACKEND.index("FBO_DrawWorldCelOutline();"))
        self.assertIn("GLS_SRCBLEND_ZERO | GLS_DSTBLEND_SRC_COLOR", ARB)


if __name__ == "__main__":
    unittest.main()
