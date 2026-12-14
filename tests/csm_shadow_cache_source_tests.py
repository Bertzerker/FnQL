from __future__ import annotations

import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def require(text: str, needle: str, label: str, failures: list[str]) -> None:
    if needle not in text:
        failures.append(f"missing {label}: {needle}")


def reject(text: str, needle: str, label: str, failures: list[str]) -> None:
    if needle in text:
        failures.append(f"unexpected {label}: {needle}")


def require_order(text: str, needles: list[str], label: str, failures: list[str]) -> None:
    position = 0
    for needle in needles:
        found = text.find(needle, position)
        if found < 0:
            failures.append(f"missing ordered {label}: {needle}")
            return
        position = found + len(needle)


def section(text: str, start: str, end: str, label: str, failures: list[str]) -> str:
    start_index = text.find(start)
    if start_index < 0:
        failures.append(f"missing section start {label}: {start}")
        return ""
    end_index = text.find(end, start_index)
    if end_index < 0:
        failures.append(f"missing section end {label}: {end}")
        return text[start_index:]
    return text[start_index:end_index]


def check_backend(
    label: str,
    backend_path: str,
    header_path: str,
    mark_rendered: str,
    atlas_ready: str,
    failures: list[str],
) -> None:
    backend = (ROOT / backend_path).read_text(encoding="utf-8")
    header = (ROOT / header_path).read_text(encoding="utf-8")
    end_render = "FBO_EndCSMShadowAtlas();" if label == "OpenGL" else "vk_end_csm_shadow_render_pass();"

    signature = section(
        backend,
        "static qboolean RB_CSMShadowCacheSignature",
        "static void RB_SetCSMShadowProjection",
        f"{label} cache signature",
        failures,
    )
    render = section(
        backend,
        "static void RB_RenderCSMShadowAtlas",
        "static void RB_CSMShadowReceiverPass",
        f"{label} atlas render",
        failures,
    )
    receiver_gate = section(
        backend,
        "static void RB_CSMShadowReceiverPass",
        "static void RB_SetDlightShadowCasterEntity",
        f"{label} receiver gate",
        failures,
    )

    for counter in (
        "c_csmShadowAtlasCacheHits",
        "c_csmShadowAtlasCacheMisses",
        "c_csmShadowAtlasCacheUncacheable",
        "c_csmShadowAtlasMsec",
    ):
        require(header, f"int\t\t{counter};", f"{label} backend counter {counter}", failures)

    require(signature, "RB_DlightShadowCacheHashUInt( hash, (unsigned int)tr.csm.cascadeCount )", f"{label} cascade count hash", failures)
    require(signature, "RB_DlightShadowCacheHashUInt( hash, (unsigned int)tr.csm.resolution )", f"{label} cascade resolution hash", failures)
    require(signature, "RB_DlightShadowCacheHashFloat( hash, cascade->bounds[0][j] )", f"{label} cascade min bounds hash", failures)
    require(signature, "RB_DlightShadowCacheHashFloat( hash, cascade->bounds[1][j] )", f"{label} cascade max bounds hash", failures)
    require(signature, "RB_DlightShadowCacheHashFloat( hash, cascade->axis[0][j] )", f"{label} cascade forward axis hash", failures)
    require(signature, "RB_DlightShadowCacheHashFloat( hash, cascade->axis[1][j] )", f"{label} cascade side axis hash", failures)
    require(signature, "RB_DlightShadowCacheHashFloat( hash, cascade->axis[2][j] )", f"{label} cascade up axis hash", failures)
    if label == "Vulkan":
        # Sun depth is now fixed to the map. All three axes must match exactly.
        require_order(signature, [
            "for ( j = 0; j < 3; j++ ) {",
            "cascade->bounds[0][j]", "cascade->bounds[1][j]",
            "RB_CSMStaticSurface( entityNum, shader, *drawSurf->surface )",
        ], "camera-independent Vulkan depth hash", failures)
        world = section(backend, "static int RB_RenderCSMWorld(", "static int RB_RenderCSMShadowCascade(",
                        "Vulkan static world depth", failures)
        require_order(world, ["world->firstSurface + i", "RB_CSMStaticSurface(",
                              "RB_CSMShadowSurfaceCulledForCascade(", "rb_surfaceTable["],
                      "Vulkan fixed geometry uses the light volume", failures)
        require_order(render, ["vk_csm_world_available()", "old->bounds", "old->axis",
                               "vk_clear_csm_tile(", "RB_RenderCSMWorld(", "vk_load_csm_world();",
                               "RB_RenderCSMShadowCascade("], "restore static tiles before moving casters", failures)
        api = (ROOT / "code/renderervk/vk.c").read_text(encoding="utf-8")
        require_order(api, ["static void vk_copy_csm_world(", "qvkCmdPipelineBarrier(",
                            "qvkCmdCopyImage(", "qvkCmdPipelineBarrier("], "Vulkan depth transfer", failures)
        bsp = (ROOT / "code/renderervk/tr_bsp.c").read_text(encoding="utf-8")
        require(bsp, "RB_InvalidateCSMWorld();", "map change resets Vulkan caches", failures)
    else:
        require(
            backend,
            "static float RB_CSMShadowCacheQuantizeDepth( float value, float texelSize )",
            f"{label} light-depth bound quantize helper",
            failures,
        )
        require(backend, "return floorf( value / texelSize );", f"{label} light-depth bound quantize floor", failures)
        require(
            signature,
            "RB_CSMShadowCacheQuantizeDepth( cascade->bounds[0][0], cascade->texelSize )",
            f"{label} quantized min light-depth bound hash",
            failures,
        )
        require(
            signature,
            "RB_CSMShadowCacheQuantizeDepth( cascade->bounds[1][0], cascade->texelSize )",
            f"{label} quantized max light-depth bound hash",
            failures,
        )
        reject(
            signature,
            "RB_DlightShadowCacheHashFloat( hash, cascade->bounds[0][0] )",
            f"{label} raw min light-depth bound hash defeats the atlas cache",
            failures,
        )
        reject(
            signature,
            "RB_DlightShadowCacheHashFloat( hash, cascade->bounds[1][0] )",
            f"{label} raw max light-depth bound hash defeats the atlas cache",
            failures,
        )
    require_order(
        signature,
        [
            "if ( shader->numDeforms > 0 ) {",
            "return qfalse;",
        ],
        f"{label} deformed surfaces make cache unusable",
        failures,
    )
    require(signature, "RB_DlightShadowCacheHashPtr( hash, drawSurf->surface )", f"{label} surface identity hash", failures)
    require(signature, "RB_DlightShadowCacheHashUInt( hash, (unsigned int)ent->e.frame )", f"{label} entity frame hash", failures)
    require(signature, "RB_DlightShadowCacheHashFloat( hash, ent->e.origin[axis] )", f"{label} entity origin hash", failures)
    require(signature, "RB_DlightShadowCacheHashFloat( hash, ent->e.axis[2][axis] )", f"{label} entity orientation hash", failures)

    require_order(
        render,
        [
            "cacheable = RB_CSMShadowCacheSignature( drawSurfs, numDrawSurfs, &signature );",
            "if ( cacheable && rb_csmShadowCache.valid &&",
            "backEnd.pc.c_csmShadowAtlasCacheHits++;",
            mark_rendered,
            "R_ShadowManagerPublishCSMAtlas( &tr.shadowManager,",
            f"{atlas_ready}, generation );",
            "return;",
            "if ( cacheable ) {",
            "backEnd.pc.c_csmShadowAtlasCacheMisses++;",
            "} else {",
            "backEnd.pc.c_csmShadowAtlasCacheUncacheable++;",
        ],
        f"{label} cache hit/miss/uncacheable accounting",
        failures,
    )
    require_order(
        render,
        [
            end_render,
            "R_ShadowManagerPublishCSMAtlas( &tr.shadowManager,",
            f"{atlas_ready}, generation );",
            "if ( cacheable && surfaces > 0 ) {",
            "rb_csmShadowCache.valid = qtrue;",
            "rb_csmShadowCache.generation = generation;",
            "rb_csmShadowCache.signature = signature;",
            "} else {",
            "rb_csmShadowCache.valid = qfalse;",
        ],
        f"{label} cache publication and invalidation",
        failures,
    )
    require(
        receiver_gate,
        "( !R_ShadowManagerPassScheduled( &tr.shadowManager,\n\t\t\t\t\tSHADOW_MANAGER_PASS_CSM_RECEIVER ) ||\n\t\t\t\t!tr.shadowManager.csmAtlasPublication.published )",
        f"{label} manager publication receiver gate",
        failures,
    )
    require(render, "startMsec = R_ProfileMilliseconds();", f"{label} CSM atlas timer start", failures)
    require(render, "backEnd.pc.c_csmShadowAtlasMsec += R_ProfileMilliseconds() - startMsec;", f"{label} CSM atlas elapsed counter", failures)


def check_glx_gpu_pass(failures: list[str]) -> None:
    public = (ROOT / "code/renderercommon/tr_glx_public.h").read_text(encoding="utf-8")
    profiler = (ROOT / "code/rendererglx/glx_profiler.cpp").read_text(encoding="utf-8")
    backend = (ROOT / "code/renderer/tr_backend.c").read_text(encoding="utf-8")
    render = section(
        backend,
        "static void RB_RenderCSMShadowAtlas",
        "static void RB_CSMShadowReceiverPass",
        "OpenGL CSM atlas render for GLX timing",
        failures,
    )

    require(public, "#define GLX_GPU_PASS_CSM_SHADOW 15", "GLX CSM GPU pass enum", failures)
    require(public, "#define GLX_GPU_PASS_CSM_RECEIVER 16", "GLX CSM receiver timer", failures)
    require(public, "#define GLX_GPU_PASS_STENCIL 17", "GLX stencil timer", failures)
    require(public, "#define GLX_GPU_PASS_COUNT 18", "GLX GPU pass count includes stencil", failures)
    require(profiler, 'return "stencil";', "GLX stencil GPU pass name", failures)
    require(profiler, 'glx: gpu stencil frame %u %.3f ms', "GLX stencil timer result", failures)
    for api, begin, end in [
        ("renderer", "GLX_CompatBeginGpuPassTimer( GLX_GPU_PASS_STENCIL )",
         "GLX_CompatEndGpuPassTimer( GLX_GPU_PASS_STENCIL )"),
        ("renderervk", 'vk_light_timestamp( "stencil begin" )', 'vk_light_timestamp( "stencil end" )'),
    ]:
        source = (ROOT / "code" / api / "tr_backend.c").read_text(encoding="utf-8")
        draw = section(source, "static qboolean RB_RenderDrawSurfList(", "static void RB_BeginDrawingLitSurfs(",
                       f"{api} stencil profiling", failures)
        require_order(draw, [
            "RB_EndSurface();", "timingStencil && shader != tr.shadowShader", end,
            "rb_stencilProfile && !timingStencil && shader == tr.shadowShader", begin,
            "RB_BeginSurface( shader, fogNum );", "RB_EndSurface();", "if ( timingStencil )", end,
        ], f"{api} stencil timing at shader boundaries and final flush", failures)
    require(profiler, 'return "csm-receiver";', "GLX CSM receiver pass name", failures)
    require(profiler, 'return "csm-shadow-atlas";', "GLX CSM GPU pass name", failures)
    arb = (ROOT / "code/renderer/tr_arb.c").read_text(encoding="utf-8")
    bsp = (ROOT / "code/renderer/tr_bsp.c").read_text(encoding="utf-8")
    shade = (ROOT / "code/renderer/tr_shade.c").read_text(encoding="utf-8")
    require(bsp, "RB_InvalidateCSMWorld();", "map change resets both caches", failures)
    require(backend, "entityNum == REFENTITYNUM_WORLD && !shader->numDeforms",
            "exclude brush entities and deformed world geometry", failures)
    require(backend, "if ( ent->iqmCorrections )", "procedural pose invalidation", failures)
    world = section(backend, "static int RB_RenderCSMWorld(", "static uint64_t RB_CSMWorldTileKey(",
                    "OpenGL static sun occluders", failures)
    require(world, "world->firstSurface + i", "BSP surface enumeration", failures)
    require(world, "RB_CSMShadowSurfaceCulledForCascade", "light-space culling", failures)
    if "drawSurfs" in world or "vcVisible" in world:
        failures.append("Sun occluders cannot depend on the camera's visible surface list")
    require_order(render, [
        "&tr.world->bmodels[0]",
        "r_csmWorldCache->integer && FBO_CSMWorldAvailable()",
        "RB_CSMWorldTileKey( worldKey, cascade )",
        "tile->generation == generation && tile->signature == key",
        "FBO_CopyCSMWorldTile( cascadeIndex, qtrue )",
        "tile->surfaces = RB_RenderCSMWorld( world, cascade, originalTime )",
        "FBO_CopyCSMWorldTile( cascadeIndex, qfalse )",
        "surfaces += RB_RenderCSMWorld( world, cascade, originalTime )",
        "cascade, originalTime, world != NULL",
    ], "restore or save static depth before any moving caster", failures)
    require(arb, "GL_DEPTH_BUFFER_BIT, GL_NEAREST", "unfiltered depth blit", failures)
    require(arb, "qglDeleteRenderbuffers( 1, &csmWorldDepth )", "release BSP depth", failures)
    require_order(shade, ["tess.csmCasterPass && ARB_DrawCSMCaster()",
                          "RB_ApplyDlightShadowCasterNormalBias();"],
                  "optional depth program with CPU fallback", failures)
    require_order(
        render,
        [
            "startMsec = R_ProfileMilliseconds();",
            "GLX_CompatBeginGpuPassTimer( GLX_GPU_PASS_CSM_SHADOW );",
            "GLX_CompatEndGpuPassTimer( GLX_GPU_PASS_CSM_SHADOW );",
            "backEnd.pc.c_csmShadowAtlasMsec += R_ProfileMilliseconds() - startMsec;",
        ],
        "OpenGL CSM CPU/GPU timer order",
        failures,
    )


def check_debug(label: str, path: str, failures: list[str]) -> None:
    source = (ROOT / path).read_text(encoding="utf-8")
    cascade_call = (
        'R_PrintCSMCascadeDebug( csm, "glx", qfalse, qfalse, qfalse, qfalse );'
        if label == "OpenGL"
        else 'R_PrintCSMCascadeDebug( csm, "vulkan", qtrue, qtrue, qtrue, qtrue );'
    )
    debug = section(
        source,
        '"csm shadows sky:%s',
        "backEnd.pc.c_csmShadowReceiverEntitySurfaces );",
        f"{label} debug print",
        failures,
    )
    require(debug, "cache h/m/u:%i/%i/%i", f"{label} cache debug label", failures)
    require(debug, "depth center:%.0f %.0f %.0f %.0f", f"{label} light-depth center debug label", failures)
    require(debug, "depthCenter[0], depthCenter[1], depthCenter[2], depthCenter[3]", f"{label} light-depth center debug args", failures)
    require(debug, "cpu:%ims", f"{label} CSM CPU debug label", failures)
    require(debug, "backEnd.pc.c_csmShadowAtlasCacheHits", f"{label} cache hit debug arg", failures)
    require(debug, "backEnd.pc.c_csmShadowAtlasCacheMisses", f"{label} cache miss debug arg", failures)
    require(debug, "backEnd.pc.c_csmShadowAtlasCacheUncacheable", f"{label} cache uncacheable debug arg", failures)
    require(debug, "backEnd.pc.c_csmShadowAtlasMsec", f"{label} CSM CPU debug arg", failures)
    require(source, "static void R_PrintCSMCascadeDebug", f"{label} per-cascade debug helper", failures)
    require(
        source,
        '"csm cascade backend:%s index:%i split:%.0f..%.0f',
        f"{label} per-cascade debug label",
        failures,
    )
    require(
        source,
        "sample-y:%s clip-y:%s depth:forward ndc:%s clear:1.0 compare:lequal",
        f"{label} CSM convention debug label",
        failures,
    )
    require(source, cascade_call, f"{label} backend-specific CSM convention debug call", failures)


def main() -> int:
    failures: list[str] = []
    check_backend(
        "OpenGL",
        "code/renderer/tr_backend.c",
        "code/renderer/tr_local.h",
        "FBO_MarkCSMShadowAtlasRendered();",
        "FBO_CSMShadowsReady()",
        failures,
    )
    check_backend(
        "Vulkan",
        "code/renderervk/tr_backend.c",
        "code/renderervk/tr_local.h",
        "vk_mark_csm_shadow_atlas_rendered();",
        "vk_csm_shadow_atlas_ready()",
        failures,
    )
    check_backend(
        "RTX",
        "code/rendererrtx/tr_backend.c",
        "code/rendererrtx/tr_local.h",
        "vk_mark_csm_shadow_atlas_rendered();",
        "vk_csm_shadow_atlas_ready()",
        failures,
    )
    check_debug("OpenGL", "code/renderer/tr_cmds.c", failures)
    check_debug("Vulkan", "code/renderervk/tr_cmds.c", failures)
    check_debug("RTX", "code/rendererrtx/tr_cmds.c", failures)
    check_glx_gpu_pass(failures)

    if failures:
        print("CSM shadow cache source contract violations:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1

    print("Checked CSM shadow cache source contract.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
