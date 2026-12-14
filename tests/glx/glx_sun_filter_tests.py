"""Verify GLX sun receiver taps and clipping without a GL context."""
from ctypes import c_float
from itertools import product
from pathlib import Path
import re
import unittest


SOURCE = (Path(__file__).resolve().parents[2] / "code/renderer/tr_arb.c").read_text(encoding="utf-8")


def fragment(packed, interior=False):
    """Select the C string literals used by the ARB fragment program builder."""
    source = SOURCE.split("static const char *ARB_BuildCSMShadowFP(", 1)[1].split("return program;", 1)[0]
    enabled = True
    boundary = False
    for line in source.splitlines():
        line = line.strip()
        if line.startswith("if ( !interior )"):
            boundary = True
        if line == "}":
            boundary = False
        if interior and boundary:
            continue
        if line.startswith("if ( !packed )"):
            enabled = not packed
        if line.endswith("packed ?"):
            enabled = packed
        if enabled and line.startswith('"'):
            yield line.split('"')[1].split(";")[0]
        if line.endswith('" :'):
            enabled = not packed
        if line.endswith(");"):
            enabled = True


def f32(n):
    return c_float(n).value


class SunFilterTests(unittest.TestCase):
    def test_select_at_init_and_fallback(self):
        init = SOURCE.split("void QGL_InitARB( void )", 1)[1].split("ARB_UpdatePrograms();", 1)[0]
        self.assertIn('ri.Cvar_Get( "r_glxSunFilterFast", "1", CVAR_TEMP )', init)
        compile_shaders = SOURCE.split("qboolean ARB_UpdatePrograms( void )", 1)[1]
        self.assertLess(compile_shaders.index("glxSunFilterPacked = qfalse"), compile_shaders.index("if ( glxSunFilterRequested )"))
        self.assertRegex(compile_shaders, r"ARB_BuildCSMShadowFP\( buf, sizeof\( buf \), qtrue, qfalse \);\s+"
                                          r"glxSunFilterPacked = ARB_CompileProgramInternal\([^;]+;\s+"
                                          r"csmShadowProgramsCompiled = glxSunFilterPacked;")
        self.assertRegex(compile_shaders, r"if \( !csmShadowProgramsCompiled \) \{\s+"
                                          r"program = ARB_BuildCSMShadowFP\( buf, sizeof\( buf \), qfalse, qfalse \);")
        self.assertIn("ARB_BuildCSMShadowFP( buf, sizeof( buf ), qtrue, qtrue )", compile_shaders)
        self.assertIn("tail && glxSunInteriorCompiled && glxSunFilterPacked", SOURCE)

    def test_interior_preserves_projection_filter_and_tint(self):
        standard = list(fragment(True))
        short = list(fragment(True, True))
        self.assertNotEqual(standard, short)
        self.assertFalse(any(op.startswith(("POW ", "KIL ", "MUL_SAT mask")) for op in short))
        self.assertEqual(sum(op.startswith("TEX ") for op in short), 4)
        # Removing the clip/fade block and exponentiation is the only change.
        a = standard.index("SUB kill.xyz, one, lightCoord")
        b = standard.index("MAD uv.x, lightCoord.y, splitAtlas.w, splitAtlas.z")
        self.assertEqual(short, [op for op in standard[:a]+standard[b:] if not op.startswith("POW ")])
        self.assertIn("MAX factor.xyz, factor, 0.0001", short)

    def test_filter_coordinates(self):
        setup = SOURCE.split("static qboolean ARB_SetupCSMReceiverCascade(", 1)[1].split("return qtrue;", 1)[0]
        self.assertIn("if ( glxSunFilterPacked )", setup)
        self.assertIn("invWidth = 1.0f / (float)atlasWidth", setup)
        self.assertIn("invHeight = 1.0f / (float)atlasHeight", setup)
        packed = setup.split("GL_FRAGMENT_PROGRAM_ARB, 6,", 1)[1].split(");", 1)[0]
        fields = re.findall(r"(-?)filter(Outer|Inner) \* inv(Width|Height)", packed)
        self.assertEqual(len(fields), 4)
        shader = "\n".join(fragment(True))
        taps = re.findall(r"(ADD|SUB) offset.xy, uv, atlas\.(xyxy|zwzw)\n"
                          r"TEX sample, offset, texture\[1\], 2D\nSLT occ\.([xyzw]), sample.x, receiver.x", shader)
        self.assertEqual("".join(channel for _, _, channel in taps), "xyzw")
        for size, count in product((64, 512, 1024, 2048), (1, 2, 3, 4)):
            inv = {"Width": f32(1 / (size * count)), "Height": f32(1 / size)}
            for inner, outer in ((0, 0), (0.5, 0.5), (0.25, 0.75)):
                mode = {"Inner": inner, "Outer": outer}
                atlas = [f32((-1 if sign else 1) * mode[term] * inv[axis]) for sign, term, axis in fields]
                actual = [tuple((1 if op == "ADD" else -1) * atlas["xyzw".index(c)] for c in swizzle[:2])
                          for op, swizzle, _ in taps]
                legacy = [(-outer, -inner), (inner, -outer), (-inner, outer), (outer, inner)]
                self.assertEqual(actual, [(f32(x * inv["Width"]), f32(y * inv["Height"])) for x, y in legacy])

    def test_clip_and_fade(self):
        glx, legacy = list(fragment(True)), list(fragment(False))
        self.assertEqual([op for op in glx if "kill" in op and not op.startswith("TEMP")], [
            "SUB kill.xyz, one, lightCoord", "MIN kill.xyz, kill, lightCoord",
            "SLT kill.w, zero.x, mask.w", "SUB kill.w, kill.w, half.x", "KIL kill"])
        for xyz in product((-0.0001, 0, 0.5, 1, 1.0001), repeat=3):
            for weight in (0, 0.0001, 0.5, 1):
                kill = [min(1 - v, v) for v in xyz] + [float(weight > 0) - 0.5]
                self.assertEqual(min(kill) >= 0, all(0 <= v <= 1 for v in xyz) and weight > 0)
        for program in (glx, legacy):
            self.assertEqual(sum(op.startswith("TEX ") for op in program), 4)
            self.assertEqual(sum(op.startswith("POW ") for op in program), 3)
        self.assertIn("KIL kill.x", legacy)
        self.assertIn("MOV offset, off0", legacy)
        self.assertLess(len(glx), len(legacy))


if __name__ == "__main__":
    unittest.main()
