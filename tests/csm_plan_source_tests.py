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


def check_source(label: str, relative_path: str, failures: list[str]) -> None:
    source = (ROOT / relative_path).read_text(encoding="utf-8")
    snap = section(
        source,
        "static float R_CSMSnapLightCoord",
        "static void R_CSMBuildLightAxis",
        f"{label} CSM snap helper",
        failures,
    )
    cascade = section(
        source,
        "static void R_CSMPlanCascade",
        "static void R_PlanCascadedShadows",
        f"{label} CSM cascade planner",
        failures,
    )
    planner = section(
        source,
        "static void R_PlanCascadedShadows",
        "/*\n=============\nR_PlaneForSurface",
        f"{label} CSM planner",
        failures,
    )

    require(snap, "return floorf( value / texelSize + 0.5f ) * texelSize;", f"{label} texel snap rounding", failures)
    if label in ("OpenGL", "Vulkan"):
        reject(planner, "tr.viewParms.zFar", "camera-dependent split distance", failures)
        reject(cascade, "tr.viewParms.or.axis", "camera-dependent sun basis", failures)
        require_order(cascade, [
            "cascade->radius = splitFar;",
            "resolution - cellTexels - 4",
            "cell = cellTexels * cascade->texelSize;",
            "DotProduct( tr.viewParms.or.origin, lightAxis[i] )",
            "R_CSMSnapLightCoord( lightCenter[1], cell )",
            "R_CSMSnapLightCoord( lightCenter[2], cell )",
            "const bmodel_t *world = &tr.world->bmodels[0];",
            "lightCenter[0] = DotProduct( center, lightAxis[0] );",
            "depthHalfExtent = radius + 128.0f;",
            "VectorClear( cascade->origin );",
        ], "stable world grid and sun-ray coverage", failures)
    else:
        check_fitted_cascade(cascade, label, failures)
    if label == "OpenGL":
        arb = (ROOT / "code/renderer/tr_arb.c").read_text(encoding="utf-8")
        require_order(arb, [
            "inner = R_CSMReceiverNear( cascade, cascadeIndex );",
            "fadeStart = cascade->splitFar * CSM_FADE_START;",
            "SUB eyeDelta, worldPos, eye;",
            "DP3 mask.z, fragment.texcoord[1], fragment.texcoord[1];",
            "MIN mask.w, mask.y, mask.z;",
            "POW factor.x, factor.x, mask.w;",
        ], "radial distance and multiplicative cascade overlap", failures)
    elif label == "Vulkan":
        shader = (ROOT / "code/renderervk/shaders/csm_shadow.frag").read_text(encoding="utf-8")
        shade = (ROOT / "code/renderervk/tr_shade.c").read_text(encoding="utf-8")
        require(shade, "VectorCopy( backEnd.viewParms.or.origin, uniform.csmView );", "world eye position", failures)
        require_order(shader, [
            "distance(world_pos, csmView.xyz)",
            "smoothstep(0.9 * inner, inner, radius)",
            "smoothstep(0.9 * outer, outer, radius)",
            "pow(tint, vec3(weight))",
        ], "Vulkan radial distance and multiplicative cascade overlap", failures)
    check_bounds(cascade, planner, label, failures)


def check_fitted_cascade(cascade: str, label: str, failures: list[str]) -> None:
    require_order(
        cascade,
        [
            "cascade->texelSize = ( cascade->radius * 2.0f ) / (float)resolution;",
            "halfExtent = ceilf( ( cascade->radius + cascade->texelSize * 0.5f ) /",
            "cascade->texelSize ) * cascade->texelSize;",
            "cascade->texelSize = ( halfExtent * 2.0f ) / (float)resolution;",
            "depthHalfExtent = halfExtent * 2.0f;",
        ],
        f"{label} padded stable cascade extent",
        failures,
    )
    reject(
        cascade,
        "lightCenter[0] = R_CSMSnapLightCoord( lightCenter[0], cascade->texelSize );",
        f"{label} light-depth snap",
        failures,
    )
    require_order(
        cascade,
        [
            "lightCenter[i] = DotProduct( center, lightAxis[i] );",
            "VectorCopy( lightAxis[i], cascade->axis[i] );",
            "lightCenter[1] = R_CSMSnapLightCoord( lightCenter[1], cascade->texelSize );",
            "lightCenter[2] = R_CSMSnapLightCoord( lightCenter[2], cascade->texelSize );",
            "VectorClear( cascade->origin );",
        ],
        f"{label} atlas light-space coordinates snapped before origin/bounds",
        failures,
    )


def check_bounds(cascade: str, planner: str, label: str, failures: list[str]) -> None:
    require_order(
        cascade,
        [
            "cascade->bounds[0][0] = lightCenter[0] - depthHalfExtent;",
            "cascade->bounds[1][0] = lightCenter[0] + depthHalfExtent;",
            "cascade->bounds[0][1] = lightCenter[1] - halfExtent;",
            "cascade->bounds[1][1] = lightCenter[1] + halfExtent;",
            "cascade->bounds[0][2] = lightCenter[2] - halfExtent;",
            "cascade->bounds[1][2] = lightCenter[2] + halfExtent;",
        ],
        f"{label} bounds use expanded depth and snapped atlas center",
        failures,
    )
    require(planner, "R_CSMBuildLightAxis( lightDirection, lightAxis );", f"{label} light axis planning", failures)
    require(planner, "tr.csmDebugPlan = tr.csm;", f"{label} debug plan publication", failures)


def check_backend_culling(label: str, relative_path: str, failures: list[str]) -> None:
    source = (ROOT / relative_path).read_text(encoding="utf-8")
    cull = section(
        source,
        "static qboolean RB_CSMShadowSurfaceCulledForCascade",
        "static qboolean RB_CSMShadowDrawSurfAllowed" if label == "RTX"
        else '#include "../renderercommon/tr_csm_iqm.h"',
        f"{label} CSM cascade surface culling",
        failures,
    )
    require_order(
        cull,
        [
            "float cullMargin;",
            "cullMargin = cascade->texelSize * 2.0f;",
            "float bound = cascade->bounds[side][axis] + ( side ? cullMargin : -cullMargin );",
        ],
        f"{label} two-texel CSM cull margin",
        failures,
    )
    if label == "RTX":
        return
    directory = (ROOT / relative_path).parent
    local = (directory / "tr_local.h").read_text(encoding="utf-8")
    iqm = (directory / "tr_model_iqm.c").read_text(encoding="utf-8")
    require_order(local, [
        "#define CSM_FADE_START 0.9f",
        "cascade->splitNear * CSM_FADE_START",
    ], f"{label} CPU receiver includes the shader fade", failures)
    require_order(source, [
        "caster->drawn = cascade;",
        "caster->depth->surfaces[part].surfaceType",
        "RB_PrepareCSMIQMCasters( drawSurfs, numDrawSurfs );",
        "RB_CSMReceiverOutsideSplit( drawSurf->surface, cascadeIndex )",
    ], f"{label} depth-only IQM and full-detail receiver", failures)
    require_order(iqm, [
        "if ( cull == CULL_OUT )",
        "R_IQMSunShadowInView( data, ent )",
        "personalShadowCaster = qtrue;",
        "DSF_SHADOW_CASTER_ONLY",
    ], f"{label} offscreen sun casters", failures)


def check_iqm_shadow_bounds(failures: list[str]) -> None:
    shared = ROOT / "code/renderercommon"
    caster = (shared / "tr_csm_iqm.h").read_text(encoding="utf-8")
    view = (shared / "tr_csm_iqm_view.h").read_text(encoding="utf-8")
    require_order(caster, [
        "data->num_surfaces > 64",
        "entry->missing &=",
        "R_CSMReceiverNear( cascade, index )",
        "backEnd.currentEntity->iqmCorrections",
    ], "complete IQM sections and conservative receiver bounds", failures)
    require_order(view, [
        "tr.worldSun.lightDirection",
        "r_csmMaxDistance->value",
        "tr.viewParms.frustum[i]",
        "if ( first > last )",
    ], "sun sweep into camera frustum", failures)
    reject(view, "tr.viewParms.zFar", "camera-dependent caster reach", failures)


def check_vk_skinning(failures: list[str]) -> None:
    vk = ROOT / "code/renderervk"
    backend = (vk / "tr_backend.c").read_text(encoding="utf-8")
    iqm = (vk / "tr_model_iqm.c").read_text(encoding="utf-8").replace(
        '#include "../renderercommon/tr_iqm_skin.h"',
        (vk.parent / "renderercommon/tr_iqm_skin.h").read_text(encoding="utf-8"))
    shade = (vk / "tr_shade.c").read_text(encoding="utf-8")
    pipelines = (vk / "vk.c").read_text(encoding="utf-8")
    require_order(backend, [
        "backEnd.refdef = cmd->refdef;", "RB_ResetIQMPoses();",
        "tr.csm = managerCSM", "RB_PrepareIQMSkins( cmd->drawSurfs",
        "RB_RunScheduledShadowManagerPreMainPasses( cmd->drawSurfs",
    ], "view-local IQM lifetime", failures)
    require_order(iqm, [
        "static qboolean RB_IQMOutsideCamera", "r_nocull->integer", "tess.csmCasterPass",
        "VPF_DLIGHT_SHADOW", "RF_DEPTHHACK", "tr.shadowShader", "tr.projectionShadowShader",
        "tess.shader->numDeforms", "!RB_IQMSkinBounds(", "backEnd.viewParms.frustum",
        "RB_IQMOutsideCamera( surf )", "RB_CHECKOVERFLOW(",
    ], "posed section culling protects shadow casters and view models", failures)
    require_order(backend, [
        "split = !R_BakedSunActive()", "vk_begin_csm_shadow_render_pass( dirty != 0, split )",
        "RB_BeginMovingMask( cascadeIndex,", "RB_RenderCSMShadowCascade(", "rb_recordMask = NULL;",
    ], "moving caster coverage follows the last atlas draw", failures)
    coverage = (vk.parent / "renderercommon/tr_csm_moving_mask.h").read_text(encoding="utf-8")
    require_order(coverage, [
        "RB_BeginMovingMask(", "mask->cascade = NULL;", "R_BakedSunActive()",
        "!r_nocull->integer", "!r_shadowCorrectness->integer", "GLX_SunMaskBegin(", "rb_recordMask = mask;",
    ], "moving coverage disabled on invalid projection or reference path", failures)
    gl = (vk.parent / "renderer/tr_backend.c").read_text(encoding="utf-8")
    require_order(gl, [
        "tr_csm_moving_mask.h", "tr_shadow_restore.h", "tr_csm_bounds.h",
        "RB_BeginMovingMask( cascadeIndex,", "RB_RenderCSMShadowCascade(", "rb_recordMask = NULL;",
        "if ( planned && rb_movingMasks", "RB_OutsideMovingCasters(", "if ( !planned && RB_CSMWorldReceiverCulled(",
        "VBO_QueueCSMWorld(",
    ], "GLX moving-only receivers with and without a precomputed plan", failures)
    require_order(pipelines, [
        "qboolean vk_begin_csm_shadow_render_pass(", "useWorld && !updateWorld",
        "vk_copy_csm_world();", "vk_begin_render_pass(",
    ], "skip unused world copy for baked sun", failures)
    require_order(iqm, [
        "IQM_SKIN_VERTICES - rb_skinUsed", "slot->surface == surf && slot->entity == ent",
        "slot->frame == ent->e.frame", "slot->oldframe == ent->e.oldframe",
        "slot->backlerp == ent->e.backlerp", "void RB_ResetIQMPoses",
        "Com_Memset( rb_skins", "rb_skinUsed = 0;",
    ], "bounded pose-sensitive IQM cache", failures)
    worker = section(iqm, "static void RB_RunSkinJobs", "static void RB_QueueIQMSection",
                     "IQM worker", failures)
    require_order(worker, ["InterlockedIncrement", "RB_BuildPose(", "RB_SkinSection("],
                  "per-entity skinning", failures)
    for token in ("backEnd.", "tess.", "ri.", "vk_", "rb_skinScratch"):
        reject(worker, token, "shared renderer state in IQM worker", failures)
    require_order(iqm, [
        "void RB_PrepareIQMSkins", "!r_iqmWorkers->integer", "DSF_SHADOW_CASTER_ONLY",
        "RB_QueueIQMSection(", "!plan->atlasAllocated", "LSF_SHADOW_CASTER_ONLY",
        "RB_QueueIQMSection(", "rb_skinUsed < 32768",
        "CreateThreadpoolWork(", "SubmitThreadpoolWork(", "RB_RunSkinJobs( &rb_skinScratch )",
        "WaitForThreadpoolWorkCallbacks(", "CloseThreadpoolWork(",
    ], "synchronous fallback and worker join", failures)
    require_order(shade, [
        "qboolean RB_UsesDepthOnlyCaster( void )", "VPF_DLIGHT_SHADOW",
        "tess.shader == tr.defaultShader && !tess.dlightPass",
        "RENDER_PASS_DLIGHT_SHADOW", "RENDER_PASS_SPOT_SHADOW", "RENDER_PASS_CSM_SHADOW",
        "const qboolean depthOnly = RB_UsesDepthOnlyCaster();", "depthOnly ? RB_ShadowBinding() : NULL",
        "if ( !entry || !entry->buffer )", "RB_ApplyDlightShadowCasterNormalBias();", "if ( depthOnly )",
        "vk_bind_pipeline( vk.caster_depth_pipeline[cull] )", "vk_rebind_shadow_xyz(", "vk_bind_geometry( TESS_XYZ )",
    ], "opaque shadow geometry only", failures)
    require_order(iqm, [
        "void RB_IQMSurfaceAnim(", "if ( !positionOnly )", "Com_Memcpy( outNormal,",
        "attributes:", "!RB_UsesDepthOnlyCaster() || tess.shader->numDeforms",
        "Com_Memcpy( outTexCoord,", "RB_CopyIQMIndexes( ptr, tri,",
    ], "IQM shadow bias retains normals before skipping material attributes", failures)
    require_order(pipelines, [
        "create_info.stageCount = ARRAY_LEN(shader_stages);", "TYPE_COLOR_WHITE",
        "RENDER_PASS_DLIGHT_SHADOW", "RENDER_PASS_SPOT_SHADOW", "RENDER_PASS_CSM_SHADOW",
        "create_info.stageCount = 1;",
    ], "vertex-only shadow pipeline", failures)


def main() -> int:
    failures: list[str] = []
    check_iqm_shadow_bounds(failures)
    check_vk_skinning(failures)
    for label, relative_path in (
        ("OpenGL", "code/renderer/tr_main.c"),
        ("Vulkan", "code/renderervk/tr_main.c"),
        ("RTX", "code/rendererrtx/tr_main.c"),
    ):
        check_source(label, relative_path, failures)
    for label, relative_path in (
        ("OpenGL", "code/renderer/tr_backend.c"),
        ("Vulkan", "code/renderervk/tr_backend.c"),
        ("RTX", "code/rendererrtx/tr_backend.c"),
    ):
        check_backend_culling(label, relative_path, failures)

    if failures:
        print("CSM planning source contract violations:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1

    print("Checked CSM planning source contract.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
