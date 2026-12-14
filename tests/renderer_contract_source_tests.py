from __future__ import annotations

import json
import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
RENDERERS = ("glx", "vk", "rtx")


class RendererContractSourceTests(unittest.TestCase):
    def test_glx_iqm_passes_and_client_array_fallback(self) -> None:
        renderer = ROOT / "code/renderer"
        backend = (renderer / "tr_backend.c").read_text(encoding="utf-8")
        view = backend.split("static const void *RB_DrawSurfs(", 1)[1].split("\n}", 1)[0]
        self.assertLess(view.index("RB_ResetIQMPoses()"), view.index("RB_PrepareIQMSkins("))
        self.assertLess(view.index("RB_PrepareIQMSkins("), view.index("RB_RunScheduledShadowManagerPreMainPasses("))
        shade = (renderer / "tr_shade.c").read_text(encoding="utf-8")
        self.assertIn("tess.numVertexes == tess.iqmVertexes", shade)
        self.assertIn("!tess.shader->numDeforms", shade)
        self.assertIn("tess.iqmVertexes = 0;", shade)
        wrapper = shade.split("qboolean GLX_DrawIQM(", 1)[1].split("\n}", 1)[0]
        self.assertIn("GLX_IQMBatch() && !GLX_CompatStreamDrawEnabled()", wrapper)
        self.assertIn("GLX_DrawBufferedArrays( arrays, count, indexes, materialFlags, lightMask, "
                      "tess.svars.texcoordPtr[0], qfalse )", wrapper)
        self.assertIn("if ( !drawn && rb_deferredCasters ) RB_ExpandDeferredCasters();", wrapper)
        self.assertIn("return drawn;", wrapper)
        draw = shade.split("static qboolean GLX_DrawBufferedArrays(", 1)[1].split("\n}", 1)[0]
        # Both the shadow-binding miss and the ordinary path must be able to
        # fail before either buffer binding is changed.
        before_bind = draw[:min(draw.index("GLX_CompatBindStreamArrayBuffer("),
                                draw.index("GLX_CompatBindStreamElementArrayBuffer("))]
        self.assertEqual(len(re.findall(r"if \( !GLX_CompatIQMRanges\( &draw \) \) \{\s+return qfalse;",
                                        before_bind)), 2)
        restore = draw.split("GLX_CompatRestoreStreamElementArrayBuffer( oldElements );", 1)[1]
        for op in ("GLX_CompatRestoreStreamArrayBuffer( 0 )", "qglVertexPointer(", "qglColorPointer(",
                   "qglNormalPointer(", "qglTexCoordPointer(", "GLX_CompatRestoreStreamArrayBuffer( oldArray )"):
            self.assertIn(op, restore)
        arb = (renderer / "tr_arb.c").read_text(encoding="utf-8")
        self.assertIn("GLX_DrawIQM( CLS_TEXCOORD_ARRAY | CLS_NORMAL_ARRAY, numIndexes, indexes", arb)
        self.assertIn("GLX_DrawIQM( CLS_NORMAL_ARRAY, tess.numIndexes", arb)
        self.assertIn("GLX_DrawIQM( CLS_NONE, tess.numIndexes", arb)
        iqm = (renderer / "tr_model_iqm.c").read_text(encoding="utf-8")
        self.assertIn("tess.dlightPass && rb_skinUsed && RB_IQMOutsideLight(", iqm)
        self.assertIn("tess.iqmVertexes += surf->num_vertexes;", iqm)

    def test_vertex_cache_static_binding_keys_cover_the_whole_iqm_batch(self) -> None:
        renderer = ROOT / "code/renderervk"
        source = (renderer / "vk.c").read_text(encoding="utf-8")
        key = source.split("static vk_iqm_batch_t *vk_iqm_batch(", 1)[1].split("\n}", 1)[0]
        for token in ("!vertex_cache.mapped", "tess.iqmSections <= 0",
                      "tess.iqmSections > ARRAY_LEN( tess.iqmOrder )",
                      "tess.iqmIndexes != tess.numIndexes", "batch->count != tess.iqmSections",
                      "memcmp( batch->order, tess.iqmOrder", "batch->indices = batch->uv = ~0U;"):
            self.assertIn(token, key)
        reset = source.split("static void vk_reset_iqm_cache(", 1)[1].split("\n}", 1)[0]
        self.assertIn("Com_Memset( iqm_stream.batches", reset)
        self.assertIn("tess.iqmIndexes = tess.iqmSections = 0;",
                      (renderer / "tr_shade.c").read_text(encoding="utf-8"))
        self.assertIn("tess.iqmOrder[tess.iqmSections] = surf;",
                      (renderer / "tr_model_iqm.c").read_text(encoding="utf-8"))

    def test_vertex_cache_has_bounded_allocations_and_streaming_fallback(self) -> None:
        source = (ROOT / "code/renderervk/vk.c").read_text(encoding="utf-8")
        create = source.split("static void vk_create_vertex_cache(", 1)[1].split("\n}", 1)[0]
        for token in ("!r_vkVertexCache->integer", "!vk.tess[0].geometry_source",
                      "tr_vertex_budget_mib( largest >> 20, NUM_COMMAND_BUFFERS, r_vkVertexCacheMegs->integer )",
                      "if ( vk_try_vertex_cache( slotMiB ) ) return;",
                      "slotMiB > 24 && vk_try_vertex_cache( 24 )"):
            self.assertIn(token, create)
        attempt = source.split("static qboolean vk_try_vertex_cache(", 1)[1].split("\n}", 1)[0]
        for token in ("vertex_cache.slotBytes = slotMiB << 20;", "HOST_VISIBLE_BIT", "HOST_CACHED_BIT",
                      "HOST_COHERENT_BIT", "DEVICE_LOCAL_BIT", "qvkMapMemory("):
            self.assertIn(token, attempt)
        self.assertRegex(attempt, r"vk_release_vertex_cache\(\);\s+return qfalse;")
        allocate = source.split("static qboolean vk_vertex_cache_buffer(", 1)[1].split("\n}", 1)[0]
        self.assertIn("desc.size = vertex_cache.slotBytes * NUM_COMMAND_BUFFERS;", allocate)
        self.assertLess(allocate.index("requirements.size <= heaps.memoryHeaps[heaps.memoryTypes[type].heapIndex].size / 64"),
                        allocate.index("vk_try_allocate_memory("))
        bind = source.split("static void vk_bind_attr(", 1)[1].split("\n}", 1)[0]
        self.assertIn("base = slot * vertex_cache.slotBytes;", bind)
        self.assertLess(bind.index("vk_cache_iqm_stream("), bind.index("tr_vertex_cache_store_sized( "
                        "&vertex_cache.slot[slot], vertex_cache.mapped + base, src, size, vertex_cache.slotBytes )"))
        self.assertLess(bind.index("vertex_cache.device"), bind.index("= vk.cmd->vertex_buffer;"))

    def test_vertex_cache_slot_lifetime_and_visibility(self) -> None:
        source = (ROOT / "code/renderervk/vk.c").read_text(encoding="utf-8")
        begin = source.split("void vk_begin_frame(", 1)[1].split("\n}", 1)[0]
        self.assertLess(begin.index("qvkWaitForFences("), begin.index("vk_reset_frame_resource_arena("))
        upload = source.split("static void vk_upload_vertex_cache(", 1)[1].split("\n}", 1)[0]
        for token in ("cmd - vk.tess", "base = slot * vertex_cache.slotBytes;", "base + cache->uploaded",
                      "base + vertex_cache.slotBytes - cache->transient", "added + cache->transient",
                      "record_buffer_memory_barrier( cmd->geometry_commands, vertex_cache.device, vertex_cache.slotBytes, base,",
                      "VK_ACCESS_TRANSFER_WRITE_BIT", "VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT"):
            self.assertIn(token, upload)
        self.assertLess(upload.index("qvkCmdCopyBuffer("), upload.index("record_buffer_memory_barrier("))
        self.assertNotIn("qvkWait", upload)
        end = source.split("void vk_end_frame(", 1)[1].split("\n}", 1)[0]
        self.assertLess(end.index("qvkQueueSubmit("), end.index("cache->uploaded = cache->used;"))
        release = source.split("void vk_release_resources(", 1)[1].split("\n}", 1)[0]
        self.assertLess(release.index("vk_wait_idle()"), release.index("Com_Memset( vertex_cache.slot"))

    def test_vulkan_iqm_streams_only_reuse_identical_static_data(self) -> None:
        renderer = ROOT / "code/renderervk"
        source = (renderer / "vk.c").read_text(encoding="utf-8")
        for file, operation in (("tr_shade.c", "tess.iqmVertexes = 0;"),
                                ("tr_model_iqm.c", "tess.iqmVertexes += surf->num_vertexes;")):
            self.assertIn(operation, (renderer / file).read_text(encoding="utf-8"))
        for guard in ("!r_vkIQMCache->integer", "tess.numVertexes == tess.iqmVertexes",
                      "!tess.shader->numDeforms", "src == tess.texCoords[0]",
                      "indexes == tess.indexes && numIndexes == tess.numIndexes"):
            self.assertIn(guard, source)
        store = source.split("static uint32_t vk_cache_iqm_stream(", 1)[1].split("\n}", 1)[0]
        self.assertIn("entry->size == size && !memcmp(", store)
        self.assertIn("bytes > IQM_STREAM_BYTES - iqm_stream.used", store)
        self.assertIn("return ~0U;", store)
        self.assertEqual(source.count("vk.cmd->attr_buffer + bind_base"), 2)

    def test_vulkan_iqm_upload_is_append_only_and_committed_on_submit(self) -> None:
        source = (ROOT / "code/renderervk/vk.c").read_text(encoding="utf-8")
        upload = source.split("static void vk_upload_iqm_cache(", 1)[1].split("\n}", 1)[0]
        self.assertIn("at = iqm_stream.uploaded;", upload)
        self.assertIn("MIN( iqm_stream.used - at, 65536u )", upload)
        self.assertLess(upload.index("qvkCmdUpdateBuffer("), upload.index("record_buffer_memory_barrier("))
        for flag in ("TRANSFER_WRITE", "VERTEX_ATTRIBUTE_READ", "INDEX_READ"):
            self.assertIn(f"VK_ACCESS_{flag}_BIT", upload)
        self.assertNotIn("iqm_stream.uploaded =", upload)
        self.assertNotIn("qvkWait", upload)
        end = source.split("void vk_end_frame( void )", 1)[1].split("\n}", 1)[0]
        self.assertLess(end.index("qvkQueueSubmit("), end.index("iqm_stream.uploaded = iqm_stream.used;"))
        release = source.split("void vk_release_resources(", 1)[1].split("\n}", 1)[0]
        self.assertLess(release.index("vk_wait_idle()"), release.index("vk_reset_iqm_cache()"))

    def test_vulkan_geometry_copy_shares_frame_fence(self) -> None:
        source = (ROOT / "code/renderervk/vk.c").read_text(encoding="utf-8")
        upload = source.split("static void vk_finish_geometry_upload(", 1)[1].split("\n}", 1)[0]
        self.assertIn("PAD( cmd->vertex_buffer_offset, 4 )", upload)
        self.assertLess(upload.index("qvkCmdCopyBuffer("), upload.index("record_buffer_memory_barrier("))
        for flag in ("TRANSFER_WRITE", "VERTEX_ATTRIBUTE_READ", "INDEX_READ", "UNIFORM_READ"):
            self.assertIn(f"VK_ACCESS_{flag}_BIT", upload)
        end = source.split("void vk_end_frame( void )", 1)[1].split("\n}", 1)[0]
        order = [end.index(x) for x in (
            "if ( vk.geometry_buffer_size_new )", "if ( vk.cmd->geometry_source )",
            "vk_finish_geometry_upload( vk.cmd )", "= vk.cmd->geometry_commands;",
            "= vk.cmd->command_buffer;", "qvkQueueSubmit(", "vk.cmd->waitForFence = qtrue",
        )]
        self.assertEqual(order, sorted(order))
        self.assertEqual(end.count("qvkQueueSubmit("), 1)
        self.assertNotIn("WaitIdle", upload + end)
        self.assertNotIn("WaitForFences", upload + end)
        begin = source.split("void vk_begin_frame( void )", 1)[1].split("\n}", 1)[0]
        self.assertLess(begin.index("qvkWaitForFences("), begin.index("vk_report_frame_timestamps("))
        self.assertLess(begin.index("vk_report_frame_timestamps("), begin.index("vk_reset_command_pool_for_reuse("))

    def test_vulkan_optional_upload_and_index_fallbacks(self) -> None:
        source = (ROOT / "code/renderervk/vk.c").read_text(encoding="utf-8")
        stage = source.split("static void vk_try_stage_geometry(", 1)[1].split("\n}", 1)[0]
        for guard in ("!r_vkGeometryUpload->integer", "VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU",
                      "VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT", "vk_try_allocate_memory("):
            self.assertIn(guard, stage)
        self.assertLess(stage.index("qvkBindBufferMemory("), stage.index(".geometry_source ="))
        fallback = stage.split("fallback:", 1)[1]
        self.assertIn("qvkDestroyBuffer(", fallback)
        self.assertIn("vk_free_memory_allocation( &vk.geometry_device_allocation )", fallback)
        self.assertNotIn("vk.geometry_buffer_allocation", fallback)
        compact = source.split("void vk_bind_index_ext(", 1)[1].split("\n}", 1)[0]
        self.assertLess(compact.index("high >> 16"), compact.index("VK_INDEX_TYPE_UINT16"))
        self.assertIn("curr_index_buffer = VK_NULL_HANDLE", compact)
        self.assertLess(compact.index("VK_INDEX_TYPE_UINT16"), compact.index("vk_tess_index("))

    def test_vulkan_light_rejection_is_receiver_only(self) -> None:
        iqm = (ROOT / "code/renderervk/tr_model_iqm.c").read_text(encoding="utf-8").replace(
            '#include "../renderercommon/tr_iqm_skin.h"',
            (ROOT / "code" / "renderercommon/tr_iqm_skin.h").read_text(encoding="utf-8"))
        bounds = iqm.split("static qboolean RB_IQMOutsideLight(", 1)[1].split("\n}", 1)[0]
        for guard in ("r_nocull", "numDeforms", "entityMergable", "forceMergeEntities",
                      "!RB_IQMSkinBounds", "light->linear", "light->transformed2"):
            self.assertIn(guard, bounds)
        self.assertIn("tess.dlightPass && rb_skinUsed && RB_IQMOutsideLight(", iqm)

    def test_vertex_light_collapse_precedes_white_lightmap_simplification(self) -> None:
        shader_paths = (
            "code/renderer/tr_shader.c",
            "code/renderervk/tr_shader.c",
            "code/rendererrtx/tr_shader.c",
        )

        for relative_path in shader_paths:
            with self.subTest(renderer=relative_path):
                source = (ROOT / relative_path).read_text(encoding="utf-8")
                finish = source.index("static shader_t *FinishShader( void )")
                collapse = source.index("VertexLightingCollapse();", finish)
                white_simplification = source.index(
                    '// whiteimage + "filter" texture == texture', finish
                )

                # Vertex mode also substitutes white for $lightmap. Collapsing
                # after this algebraic simplification would leave a fullbright
                # one-stage texture that can no longer acquire vertex colors.
                self.assertLess(collapse, white_simplification)
                mode_assignment = source.index("vertexLightMode =", finish)
                collapse_guard = source.index(
                    "if ( stage > 1 && vertexLightMode", mode_assignment
                )
                # Retail still performs vertex collapse when r_fullbright and
                # r_vertexLight are enabled together; WHITEIMAGE must not
                # suppress the active vertex-light mode.
                self.assertNotIn(
                    "LIGHTMAP_WHITEIMAGE",
                    source[mode_assignment:collapse_guard],
                )
                self.assertIn(
                    "if ( stage > 1 && vertexLightMode && !shader.noVLcollapse )",
                    source[finish:white_simplification],
                )

                self.assertIn(
                    "stages[0].bundle[0].lightmap = LIGHTMAP_INDEX_NONE;",
                    source[source.rfind("static void VertexLightingCollapse", 0, finish):finish],
                )
                self.assertIn(
                    "stages[0].bundle[0].vertexLightmap = qtrue;",
                    source[source.rfind("static void VertexLightingCollapse", 0, finish):finish],
                )
                collapse_body = source[
                    source.rfind("static void VertexLightingCollapse", 0, finish):finish
                ]
                self.assertIn("CGEN_EXACT_VERTEX", collapse_body)
                self.assertNotIn("qboolean vertexColors", collapse_body)
                self.assertNotIn("detect missing vertex colors", collapse_body)
                self.assertIn("!qlRendererCvars.uiFullscreen->integer", source[finish:white_simplification])

    def test_default_fullbright_preserves_retail_two_stage_structure(self) -> None:
        shader_paths = (
            "code/renderer/tr_shader.c",
            "code/renderervk/tr_shader.c",
            "code/rendererrtx/tr_shader.c",
        )

        for relative_path in shader_paths:
            with self.subTest(renderer=relative_path):
                source = (ROOT / relative_path).read_text(encoding="utf-8")
                fullbright = source.index(
                    "else if ( shader.lightmapIndex == LIGHTMAP_WHITEIMAGE )"
                )
                next_branch = source.index("\n\t} else {", fullbright)
                branch = source[fullbright:next_branch]

                self.assertIn("stages[0].bundle[0].image[0] = tr.whiteImage;", branch)
                self.assertIn("stages[1].bundle[0].image[0] = image;", branch)
                self.assertIn(
                    "GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO", branch
                )

    def test_fullbright_selects_white_world_lightmap_in_every_renderer(self) -> None:
        bsp_paths = (
            "code/renderer/tr_bsp.c",
            "code/renderervk/tr_bsp.c",
            "code/rendererrtx/tr_bsp.c",
        )

        for relative_path in bsp_paths:
            with self.subTest(renderer=relative_path):
                source = (ROOT / relative_path).read_text(encoding="utf-8")
                shader_for_num = source.index("static shader_t *ShaderForShaderNum")
                find_shader = source.index("R_FindShader", shader_for_num)
                selection = source[shader_for_num:find_shader]
                vertex = selection.index("lightmapNum = LIGHTMAP_BY_VERTEX;")
                fullbright = selection.index("lightmapNum = LIGHTMAP_WHITEIMAGE;")

                # This selects fullbright's white lightmap structure. When both
                # cvars are set, FinishShader subsequently performs the retail
                # vertex collapse on that structure.
                self.assertLess(vertex, fullbright)

    def test_retail_novlcollapse_directive_is_honored_by_every_renderer(self) -> None:
        shader_paths = (
            "code/renderer/tr_shader.c",
            "code/renderervk/tr_shader.c",
            "code/rendererrtx/tr_shader.c",
        )

        for relative_path in shader_paths:
            with self.subTest(renderer=relative_path):
                source = (ROOT / relative_path).read_text(encoding="utf-8")
                self.assertIn('!Q_stricmp( token, "novlcollapse" )', source)
                self.assertIn("vertexLightMode && !shader.noVLcollapse", source)

    def test_map_transition_clears_retail_ui_gate_before_hunk_restart(self) -> None:
        client = (ROOT / "code/client/cl_main.cpp").read_text(encoding="utf-8")
        downloads = client.index("void CL_DownloadsComplete( void )")
        clear_gate = client.index('Cvar_Set( "r_uiFullScreen", "0" );', downloads)
        flush = client.index("CL_FlushMemory();", clear_gate)
        self.assertLess(clear_gate, flush)

    def test_meson_exposes_exactly_three_renderers(self) -> None:
        options = (ROOT / "meson_options.txt").read_text(encoding="utf-8")
        match = re.search(
            r"option\('renderers'.*?choices:\s*\[(?P<choices>[^]]+)\]",
            options,
            re.DOTALL,
        )
        self.assertIsNotNone(match)
        assert match is not None
        self.assertEqual(
            tuple(re.findall(r"'([^']+)'", match.group("choices"))), RENDERERS
        )
        self.assertIsNotNone(
            re.search(
                r"option\('renderer-default'.*?value:\s*'glx'", options, re.DOTALL
            )
        )

    def test_cmake_exposes_exactly_three_renderers(self) -> None:
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("set(FNQL_CMAKE_RENDERERS glx vk rtx)", cmake)
        for renderer in RENDERERS:
            self.assertIn(f"${{RENDERER_PREFIX}}_{renderer}${{RENDEXT}}", cmake)

    def test_make_exposes_exactly_three_renderers(self) -> None:
        makefile = (ROOT / "Makefile").read_text(encoding="utf-8")
        self.assertRegex(makefile, r"(?m)^RENDERER_DEFAULT\s*=\s*glx$")
        self.assertRegex(makefile, r"(?m)^USE_GLX\s*=\s*1$")
        self.assertRegex(makefile, r"(?m)^USE_VK\s*=\s*1$")
        self.assertRegex(makefile, r"(?m)^USE_RTX\s*=\s*1$")
        for renderer in RENDERERS:
            self.assertIn(f"ifeq ($(RENDERER_DEFAULT),{renderer})", makefile)

    def test_client_accepts_only_exact_renderer_selectors(self) -> None:
        client = (ROOT / "code" / "client" / "cl_main.cpp").read_text(
            encoding="utf-8"
        )
        allowlist = re.search(
            r"static bool isValidRenderer\( const char \*s \) \{(?P<body>.*?)\n\}",
            client,
            re.DOTALL,
        )
        self.assertIsNotNone(allowlist)
        assert allowlist is not None
        self.assertEqual(
            tuple(
                re.findall(
                    r'strcmp\( s, "([^"]+)" \) == 0', allowlist.group("body")
                )
            ),
            RENDERERS,
        )
        self.assertIn(
            'Cvar_Get( "cl_renderer", "glx", CVAR_ARCHIVE | CVAR_LATCH )', client
        )

    def test_vscode_entry_points_use_exact_renderer_selectors(self) -> None:
        build_script = (ROOT / ".vscode" / "build-release.ps1").read_text(
            encoding="utf-8"
        )
        launch_script = (ROOT / ".vscode" / "launch-release.ps1").read_text(
            encoding="utf-8"
        )
        self.assertIn("ValidateSet('all', 'glx', 'vk', 'rtx')", build_script)
        self.assertIn("else { 'glx,vk,rtx' }", build_script)
        self.assertIn("ValidateSet('glx', 'vk', 'rtx')", launch_script)

        tasks = json.loads((ROOT / ".vscode" / "tasks.json").read_text(encoding="utf-8"))
        build_tasks = [
            task
            for task in tasks["tasks"]
            if "-Renderers" in task.get("args", [])
        ]
        self.assertTrue(build_tasks)
        for task in build_tasks:
            renderer_option = task["args"].index("-Renderers")
            self.assertEqual(task["args"][renderer_option + 1], ",".join(RENDERERS))

        launch = json.loads(
            (ROOT / ".vscode" / "launch.json").read_text(encoding="utf-8")
        )
        selectors = set()
        for configuration in launch["configurations"]:
            args = configuration.get("args", [])
            if "cl_renderer" in args:
                selectors.add(args[args.index("cl_renderer") + 1])
        self.assertEqual(selectors, set(RENDERERS))

    def test_web_settings_use_exact_renderer_selectors(self) -> None:
        settings = (ROOT / "code" / "client" / "webui" / "fnql-settings.js").read_text(
            encoding="utf-8"
        )
        renderer_setting = re.search(
            r"name: 'cl_renderer'.*?options:\s*\[(?P<options>.*?)\]\s*,\s*help:",
            settings,
            re.DOTALL,
        )
        self.assertIsNotNone(renderer_setting)
        assert renderer_setting is not None
        self.assertEqual(
            tuple(
                re.findall(
                    r"\['([^']+)',\s*'[^']+'\]",
                    renderer_setting.group("options"),
                )
            ),
            RENDERERS,
        )
        self.assertNotIn("experimental", renderer_setting.group(0).lower())

    def test_removed_renderer2_tree_is_absent(self) -> None:
        self.assertFalse((ROOT / "code" / "renderer2").exists())
        for path in (
            ROOT / "code" / "renderercommon" / "tr_font.c",
            ROOT / "code" / "renderercommon" / "tr_font_stash.c",
        ):
            source = path.read_text(encoding="utf-8")
            self.assertNotIn("RENDERER_OPENGL2", source)
            self.assertNotIn("../renderer2/", source)

    def test_visual_studio_surfaces_match_the_public_contract(self) -> None:
        legacy = ROOT / "code" / "win32" / "msvc2005"
        self.assertEqual(
            {path.stem for path in legacy.glob("renderer*.vcproj")},
            {"rendererglx", "renderervk", "rendererrtx"},
        )
        legacy_solution = (legacy / "fnql.sln").read_text(encoding="utf-8")
        for renderer in RENDERERS:
            self.assertIn(f'"renderer{renderer}"', legacy_solution)
            renderer_project = (legacy / f"renderer{renderer}.vcproj").read_text(
                encoding="utf-8"
            )
            self.assertIn("BUILD_FONTSTASH", renderer_project)
            self.assertIn("tr_font_stash.c", renderer_project)
        self.assertNotIn('"renderer"', legacy_solution)
        self.assertNotIn('"renderer2"', legacy_solution)

        modern = ROOT / "code" / "win32" / "msvc2017"
        project = (modern / "fnql.vcxproj").read_text(encoding="utf-8")
        self.assertNotIn("RENDERER_DEFAULT=opengl", project)
        self.assertGreaterEqual(project.count("RENDERER_DEFAULT=glx"), 6)
        self.assertEqual(
            {path.stem for path in modern.glob("renderer*.vcxproj")},
            {"rendererglx", "renderervk", "rendererrtx"},
        )

    def test_static_vulkan_family_renderers_keep_shared_display_queries(self) -> None:
        linux_glimp = (ROOT / "code" / "unix" / "linux_glimp.cpp").read_text(
            encoding="utf-8"
        )
        shared_start = linux_glimp.index("static void InitCvars")
        query = linux_glimp.index("void GLimp_QueryDisplayOutput")
        opengl_guard = linux_glimp.index("#ifdef USE_OPENGL_API", shared_start)
        self.assertLess(shared_start, query)
        self.assertLess(query, opengl_guard)

        win_glimp = (ROOT / "code" / "win32" / "win_glimp.cpp").read_text(
            encoding="utf-8"
        )
        query = win_glimp.index("void GLimp_QueryDisplayOutput")
        opengl_loader_guard = win_glimp.index(
            "#ifdef USE_OPENGL_API\n/*\n** GLW_LoadOpenGL"
        )
        self.assertLess(query, opengl_loader_guard)

        meson = (ROOT / "meson.build").read_text(encoding="utf-8")
        self.assertIn("static_library('renderer_static_vk'", meson)
        self.assertIn("static_library('renderer_static_rtx'", meson)

    def test_static_renderers_isolate_host_font_symbols(self) -> None:
        meson = (ROOT / "meson.build").read_text(encoding="utf-8")
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        makefile = (ROOT / "Makefile").read_text(encoding="utf-8")
        for private_prefix in ("GLX", "VK", "RTX"):
            for symbol in ("DrawScaledText", "MeasureScaledText"):
                definition = f"RE_{symbol}=R_{private_prefix}_{symbol}"
                self.assertIn(definition, meson)
                self.assertIn(definition, cmake)
                self.assertIn(definition, makefile)

    def test_rtx_sources_follow_project_gplv2_license(self) -> None:
        license_text = (ROOT / "LICENSE").read_text(encoding="utf-8")
        self.assertIn("GNU GENERAL PUBLIC LICENSE", license_text)
        self.assertIn("Version 2, June 1991", license_text)
        rtx_license = (ROOT / "code" / "rendererrtx" / "LICENSE.md").read_text(
            encoding="utf-8"
        )
        self.assertIn("GNU General Public License, version 2", rtx_license)
        notices = "\n".join(
            path.read_text(encoding="utf-8", errors="ignore")
            for path in (ROOT / "code" / "rendererrtx").rglob("*")
            if path.is_file()
        )
        self.assertNotRegex(notices, r"GPL(?:-|\s).*?3|Version 3")


if __name__ == "__main__":
    unittest.main()
