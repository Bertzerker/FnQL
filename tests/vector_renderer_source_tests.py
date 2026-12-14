from __future__ import annotations

import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class VectorRendererSourceTests(unittest.TestCase):
    def test_all_three_renderers_wire_vector_graphics_support(self) -> None:
        renderers = ("renderer", "renderervk", "rendererrtx")
        for rdir in renderers:
            with self.subTest(renderer=rdir):
                local_h = (ROOT / "code" / rdir / "tr_local.h").read_text(encoding="utf-8")
                image_c = (ROOT / "code" / rdir / "tr_image.c").read_text(encoding="utf-8")
                shader_c = (ROOT / "code" / rdir / "tr_shader.c").read_text(encoding="utf-8")
                cmds_c = (ROOT / "code" / rdir / "tr_cmds.c").read_text(encoding="utf-8")
                main_c = (ROOT / "code" / rdir / "tr_main.c").read_text(encoding="utf-8")
                surface_c = (ROOT / "code" / rdir / "tr_surface.c").read_text(encoding="utf-8")
                init_c = (ROOT / "code" / rdir / "tr_init.c").read_text(encoding="utf-8")

                self.assertIn("tr_vector.h", local_h)
                self.assertIn("vectorAssetId", local_h)
                self.assertIn("hasVectorUV", local_h)
                self.assertIn('{ "svg",  R_LoadSVG }', image_c)
                self.assertIn("R_VectorTryLoadImageEx", image_c)
                self.assertIn("R_VectorResetAtlas();", image_c)
                self.assertIn("R_GetVectorShaderInfo", shader_c)
                self.assertIn("R_CreateVectorAtlasShader", shader_c)
                self.assertIn("R_VectorResolveStretchPic", cmds_c)
                self.assertIn("R_VectorResolveSprite", main_c)
                self.assertIn("hasVectorUV", surface_c)
                self.assertIn("R_InitVector();", init_c)
                self.assertIn("R_ShutdownVector();", init_c)
                self.assertLess(init_c.index("R_InitImages();"), init_c.index("R_PrepareVectorPNGs();"))
                self.assertLess(init_c.index("R_PrepareVectorPNGs();"), init_c.index("R_InitShaders();"))
                self.assertIn("R_EndVectorRegistration();", init_c.split("static void RE_EndRegistration( void ) {", 1)[1].split("}", 1)[0])

    def test_png_cache_is_sealed_before_gameplay(self) -> None:
        vec = (ROOT / "code" / "renderercommon" / "tr_vector.c").read_text(encoding="utf-8")
        lookup = vec.split("static int R_VectorFindOrLoadAsset(", 1)[1].split("static qboolean R_VectorEnsureDocument(", 1)[0]
        self.assertLess(lookup.index("vecState.pngLocked && !live"), lookup.index("ri.FS_ReadFile("))
        self.assertIn("R_SVGReadDimensions(", lookup)
        convert = vec.split("static byte *R_VectorConvertOrLoadPNG(", 1)[1].split("static int R_VectorImageMode(", 1)[0]
        lock = convert.rindex("if ( vecState.pngLocked )")
        self.assertLess(convert.index("R_VectorCheckCachedPNGTag("), lock)
        self.assertLess(convert.index("prepareOnly && !R_VectorNeedsPNGRecheck( hashTag )"), convert.index("R_LoadTaggedPNG("))
        self.assertLess(convert.index("R_LoadTaggedPNG("), lock)
        self.assertLess(convert.index("R_LoadTaggedPNG("), convert.index("R_VectorQueuePNGRecheck( hashTag )"))
        self.assertIn("preparedPNG[idx].hash == asset->sourceHash", convert)
        self.assertIn("preparedPNG[idx].width == targetW && preparedPNG[idx].height == targetH", convert)
        self.assertIn("!strcmp( preparedPNG[idx].name, asset->strippedName )", convert)
        self.assertLess(convert.index("R_VectorQueuePNGRecheck( hashTag )"), lock)
        self.assertIn("CVAR_TEMP | CVAR_ROM | CVAR_PRIVATE | CVAR_NOTABCOMPLETE", vec)
        self.assertIn('ri.Cvar_Set( pngRecheck->name, "" )', vec)
        self.assertIn("return NULL;", convert[lock:].split("}", 1)[0])
        for operation in ("R_VectorEnsureDocument(", "R_SVGRasterize(", "R_SavePNGRGBA("):
            self.assertLess(lock, convert.index(operation))

    def test_3d_png_conversion_and_optional_2d_modes(self) -> None:
        vec_c = (ROOT / "code" / "renderercommon" / "tr_vector.c").read_text(encoding="utf-8")
        png_c = (ROOT / "code" / "renderercommon" / "tr_image_png.c").read_text(encoding="utf-8")

        self.assertIn("r_vectorHud", vec_c)
        self.assertIn("r_vectorCrosshair", vec_c)
        self.assertIn("VEC_CAT_WORLD3D", vec_c)
        self.assertIn("R_SavePNGRGBA", vec_c)
        self.assertIn("R_SavePNGRGBA", png_c)
        self.assertIn("PNG_ColourType_TrueAlpha", png_c)
        self.assertIn('"models/flag3/"', vec_c)
        self.assertIn('"sprites/"', vec_c)
        self.assertIn('"icons/"', vec_c)

    def test_build_files_compile_svg_and_vector_modules(self) -> None:
        meson = (ROOT / "meson.build").read_text(encoding="utf-8")
        makefile = (ROOT / "Makefile").read_text(encoding="utf-8")

        self.assertIn("'code/renderercommon/tr_svg.c'", meson)
        self.assertIn("'code/renderercommon/tr_vector.c'", meson)
        self.assertIn("'code/renderercommon/tr_vector_font.c'", meson)
        self.assertIn("$(B)/rendx/tr_svg.o", makefile)
        self.assertIn("$(B)/rendx/tr_vector.o", makefile)
        self.assertIn("$(B)/rendx/tr_vector_font.o", makefile)
        self.assertIn("$(B)/rendv/tr_svg.o", makefile)
        self.assertIn("$(B)/rendv/tr_vector.o", makefile)
        self.assertIn("$(B)/rendv/tr_vector_font.o", makefile)

    def test_vector_text_and_woff_hooks_present(self) -> None:
        vfont_c = (ROOT / "code" / "renderercommon" / "tr_vector_font.c").read_text(encoding="utf-8")
        vec_c = (ROOT / "code" / "renderercommon" / "tr_vector.c").read_text(encoding="utf-8")
        svg_c = (ROOT / "code" / "renderercommon" / "tr_svg.c").read_text(encoding="utf-8")
        stash_c = (ROOT / "code" / "renderercommon" / "tr_font_stash.c").read_text(encoding="utf-8")

        self.assertIn("R_VectorFontUnpackWOFF", vfont_c)
        self.assertIn("FT_Outline_Decompose", vfont_c)
        self.assertIn("r_vectorText", vec_c)
        self.assertIn("R_VectorTextTryDraw", stash_c)
        self.assertIn("R_VectorFontDecomposeSvgRun", svg_c)


if __name__ == "__main__":
    unittest.main()
