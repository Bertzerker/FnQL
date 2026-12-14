"""Vulkan SSAO interface and projection checks without a driver or shader SDK."""

import re
import struct
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1] / "code" / "renderervk"


class SSAOTests(unittest.TestCase):
    def test_embedded_shader_interfaces(self):
        source = (ROOT / "shaders/spirv/shader_data.c").read_text(encoding="utf-8")
        for name, sets in (("ssao", {0}), ("ssao_resolve", {0, 1})):
            with self.subTest(shader=name):
                block = re.search(
                    rf"const unsigned char {name}_frag_spv\[(\d+)\] = \{{([^}}]*)\}}",
                    source,
                )
                self.assertIsNotNone(block)
                data = bytes(int(x, 16) for x in re.findall(r"0x(\w\w)", block[2]))
                self.assertEqual(len(data), int(block[1]))
                words = struct.unpack(f"<{len(data) // 4}I", data)
                self.assertEqual(words[0], 0x07230203)
                index = 5
                descriptors, bindings = {}, {}
                while index < len(words):
                    count, opcode = divmod(words[index], 65536)
                    self.assertGreater(count, 0)
                    self.assertLessEqual(index + count, len(words))
                    if opcode == 71 and count == 4:  # OpDecorate
                        target, decoration, value = words[index + 1:index + 4]
                        if decoration == 34:  # DescriptorSet
                            descriptors[target] = value
                        if decoration == 33:  # Binding
                            bindings[target] = value
                    index += count
                self.assertEqual(set(descriptors.values()), sets)
                self.assertEqual(bindings, {target: 0 for target in descriptors})

    def test_depth_conventions(self):
        shaders = [
            (ROOT / "shaders" / name).read_text(encoding="utf-8")
            for name in ("ssao.frag", "ssao_resolve.frag")
        ]
        helpers = [s.split("float distanceAt", 1)[1].split("}", 1)[0] for s in shaders]
        self.assertEqual(helpers[0], helpers[1])
        self.assertIn("pc.projection.z / (d + pc.projection.w)", helpers[0])
        self.assertIn("d > 0.0 && d < 0.6", helpers[0])
        self.assertIn("d > 0.3 && d < 1.0", helpers[0])
        near, far = 4, 8192
        for reverse in (True, False):
            # R_SetupProjectionZ uses -z for the view-space point's coordinate.
            p10 = (near if reverse else -far) / (far - near)
            p14 = (1 if reverse else -1) * near * far / (far - near)
            for z in (8, 24, 127, 2048, 8191):
                depth = (p14 - p10 * z) / z
                self.assertTrue(0 < depth < 0.6 if reverse else 0.3 < depth < 1)
                self.assertAlmostEqual(p14 / (depth + p10), z)

    def test_opaque_boundary_and_runtime_bypass(self):
        backend = (ROOT / "tr_backend.c").read_text(encoding="utf-8")
        opaque = backend.split("shader->sort > SS_OPAQUE", 1)[1].split("#endif", 1)[0]
        self.assertLess(opaque.index("vk_copy_depth_fade();"), opaque.index("vk_draw_ssao();"))
        vk = (ROOT / "vk.c").read_text(encoding="utf-8")
        draw = vk.split("void vk_draw_ssao( void )", 1)[1].split("\n}", 1)[0]
        self.assertLess(draw.index("r_ssaoStrength->value <= 0.0f"), draw.index("return;"))
        self.assertLess(draw.index("return;"), draw.index("vk_end_render_pass();"))
        self.assertIn("vk_begin_main_render_pass_load();", draw)
        self.assertIn("vk_update_mvp( NULL );", draw)
        self.assertIn("if ( !vk.ssao_reported )", draw)
        self.assertLess(draw.index("qvkCmdDraw("), draw.index("Vulkan SSAO active:"))

    def test_odd_targets_preserve_the_unused_border(self):
        source = (ROOT / "vk.c").read_text(encoding="utf-8")
        draw = source.split("void vk_draw_ssao( void )", 1)[1].split("\n}", 1)[0]
        self.assertIn("viewportY != glConfig.vidHeight - backEnd.viewParms.viewportHeight", draw)
        for index, axis in enumerate(("Width", "Height"), start=6):
            self.assertIn(f"viewport{axis} != ( glConfig.vid{axis} & ~1 )", draw)
            self.assertIn(f"constants[{index}] = (float)backEnd.viewParms.viewport{axis};", draw)
        half = (ROOT / "shaders/ssao.frag").read_text(encoding="utf-8")
        resolve = (ROOT / "shaders/ssao_resolve.frag").read_text(encoding="utf-8")
        self.assertIn("ivec2 extent = ivec2(pc.settings.zw)", half)
        self.assertIn("ivec2 fullExtent = ivec2(pc.settings.zw)", resolve)
        self.assertLess(resolve.index("greaterThanEqual(p, fullExtent)"), resolve.index("distanceAt(p)"))
        for target in (974, 975, 1800, 1801):
            for scene in (target, target & ~1):
                # The menu pyramid is floor-sized, even when the viewport isn't.
                half_extent = min(target // 2, (scene + 1) // 2)
                self.assertLess((half_extent - 1) * 2, scene)
                self.assertIn(target - scene, (0, 1))


if __name__ == "__main__":
    unittest.main()
