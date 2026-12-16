#!/usr/bin/env python3
"""Draw a mirror or portal view's material stages unclipped, as retail does.

Retail PREY clips a mirror or portal view only in its depth fill: the
alpha-notch texgen is bound in RB_STD_FillDepthBuffer, and
RB_STD_DrawShaderPasses binds nothing to that unit (the 1.4 Mac build).
openPR06 clips with an oblique near plane instead, which cuts every pass. A
particle lying on the plane was cut into hard-edged pieces: the energy cores in
the slot the Thin Thing's portal runs through in game/salvage showed as torn
shards. The material stages of such a view that do not test EQUAL draw with
depth clamp on both backends, so what lies on the camera side gets the nearest
depth instead of being clipped. The depth fill stays clipped.

A stage that tests EQUAL must stay clipped like the depth fill. Drawn
unclipped, its depth can differ from the clipped fill by a rounding step where
a triangle crosses the plane, and it fails the test in patches: through the
inverted-lift portal in game/harvesterb, the wall-walk's glow strips were
missing on the far side and the edge moved as the player strafed.
"""

import re
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
DRAW_COMMON = ROOT / "src" / "renderer" / "draw_common.cpp"
DRAW_ARB2 = ROOT / "src" / "renderer" / "draw_arb2.cpp"
TR_LOCAL = ROOT / "src" / "renderer" / "tr_local.h"
VK_EXEC = ROOT / "src" / "renderer" / "Vulkan" / "vk_GuiExecutor.cpp"


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def function_body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for pos in range(brace, len(source)):
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
            if depth == 0:
                return source[brace:pos + 1]
    raise AssertionError("unterminated function " + signature)


def main() -> None:
    common = DRAW_COMMON.read_text(encoding="utf-8")
    arb2 = DRAW_ARB2.read_text(encoding="utf-8")
    local = TR_LOCAL.read_text(encoding="utf-8")
    vk = VK_EXEC.read_text(encoding="utf-8")

    # OpenGL: the shader passes of an oblique view run with depth clamp, and
    # the depth fill does not.
    require("bool RB_DepthClampAvailable( void );" in local,
            "tr_local.h must declare RB_DepthClampAvailable")
    require(re.search(r"bool RB_DepthClampAvailable\( void \) \{\s*return RB_ShadowMapDepthClampAvailable\(\);", arb2),
            "RB_DepthClampAvailable must report the probed GL depth clamp")
    passes = function_body(common, "int RB_STD_DrawShaderPasses( drawSurf_t **drawSurfs, int numDrawSurfs")
    set_view = passes.find("rb_obliqueStageDepthClampView = backEnd.viewDef != NULL && backEnd.viewDef->obliqueNearPlane")
    loop = passes.find("RB_STD_T_RenderShaderPasses( drawSurfs[i] );")
    clear_view = passes.find("rb_obliqueStageDepthClampView = false;")
    reset = passes.find("RB_SetObliqueStageDepthClamp( true );")
    require(set_view >= 0 and "RB_DepthClampAvailable()" in passes,
            "RB_STD_DrawShaderPasses must clamp only an oblique view, when the driver can")
    require(0 <= set_view < loop < clear_view < reset,
            "RB_STD_DrawShaderPasses must arm the clamp before its stage walk, then clear it and turn it off")
    require("return" not in passes[set_view:reset],
            "RB_STD_DrawShaderPasses must not return with depth clamp left on")
    require("GL_DEPTH_CLAMP" not in passes,
            "RB_STD_DrawShaderPasses must leave the clamp to RB_SetObliqueStageDepthClamp, per stage")
    helper = function_body(common, "static void RB_SetObliqueStageDepthClamp( bool testsDepthFill )")
    require("const bool clamp = rb_obliqueStageDepthClampView && !testsDepthFill;" in helper,
            "a stage that tests the depth fill exactly must not be clamped")
    require("glEnable( GL_DEPTH_CLAMP_NV );" in helper and "glDisable( GL_DEPTH_CLAMP_NV );" in helper,
            "RB_SetObliqueStageDepthClamp must switch GL_DEPTH_CLAMP both ways")
    shader_passes = function_body(common, "void RB_STD_T_RenderShaderPasses( const drawSurf_t *surf )")
    pbr = shader_passes.find("RB_GLPBR_DrawEnvironment( surf );")
    surf_clamp = shader_passes.find("RB_SetObliqueStageDepthClamp( shader->Coverage() != MC_TRANSLUCENT );")
    require(0 <= surf_clamp < pbr,
            "the surface-level environment draw must follow the material's coverage")
    walk = shader_passes.find("for ( stage = 0; stage < stageCount ; stage++ )")
    stage_clamp = shader_passes.find("RB_SetObliqueStageDepthClamp( ( pStage->drawStateBits & GLS_DEPTHFUNC_EQUAL ) != 0 );")
    first_draw = min(i for i in (shader_passes.find("GL_State( pStage->drawStateBits )", walk),
                                 shader_passes.find("RB_GLPBR_DrawEmissionStage", walk)) if i >= 0)
    require(0 <= walk < stage_clamp < first_draw,
            "each stage must set the clamp from its own depth test before it draws")
    for name in ("void RB_STD_FillDepthBuffer(", "static void RB_STD_FillDepthBuffer("):
        if name in common:
            fill = function_body(common, name)
            require("GL_DEPTH_CLAMP" not in fill, "the depth fill must stay clipped by the oblique plane")

    # Vulkan: the pipeline target carries the clamp, every cache compares it,
    # and the stage walk sets it for an oblique view only.
    target = vk[vk.index("typedef struct vkPipelineTarget_s"):vk.index("} vkPipelineTarget_t;")]
    require("bool\t\t\t\tdepthClamp;" in target, "vkPipelineTarget_t must carry depthClamp")
    match = function_body(vk, "static bool VK_Exec_PipelineTargetsMatch(")
    require("a.depthClamp == b.depthClamp" in match,
            "pipelines built with depth clamp must not be reused without it")
    current = function_body(vk, "static vkPipelineTarget_t VK_Exec_CurrentPipelineTarget(")
    require("target.depthClamp = vkExec.stageDepthClamp;" in current,
            "the current pipeline target must follow the stage walk's clamp")
    create = function_body(vk, "static VkPipeline VK_Exec_CreatePipeline(")
    require("raster.depthClampEnable = ( enableDepthClamp || target.depthClamp ) ? VK_TRUE : VK_FALSE;" in create,
            "VK_Exec_CreatePipeline must clamp a target that asks for it")
    stages = function_body(vk, "static void VK_Exec_DrawAmbientStages( const viewDef_t *viewDef")
    require("const bool obliqueDepthClamp = viewDef != NULL && viewDef->obliqueNearPlane && vkCtx.depthClampSupported;" in stages,
            "VK_Exec_DrawAmbientStages must clamp only an oblique view, when the device can")
    # one function: the flag is set before the stage walk, per stage inside it,
    # and restored after it, and nothing returns in between
    set_at = stages.find("vkExec.stageDepthClamp = obliqueDepthClamp && shader->Coverage() == MC_TRANSLUCENT;")
    walk_at = stages.find("for ( int stageNum = 0; stageNum < shader->GetNumStages(); stageNum++ )")
    stage_at = stages.find("vkExec.stageDepthClamp = obliqueDepthClamp && ( pStage->drawStateBits & GLS_DEPTHFUNC_EQUAL ) == 0;")
    ambient_at = stages.find("pStage->lighting != SL_AMBIENT", walk_at)
    restore_at = stages.find("vkExec.stageDepthClamp = previousClamp;")
    require(0 <= set_at < walk_at < ambient_at < stage_at < restore_at,
            "VK_Exec_DrawAmbientStages must set the clamp per stage from its depth test, then restore it")
    require(len(re.findall(r"vkExec\.stageDepthClamp = ", stages)) == 3,
            "VK_Exec_DrawAmbientStages must set the clamp only at its top, per stage, and on restore")
    require(stages[restore_at:].strip() == "vkExec.stageDepthClamp = previousClamp;\n}".strip(),
            "VK_Exec_DrawAmbientStages must restore the clamp as its last statement")
    require(re.search(r"\breturn\b", stages) is None,
            "VK_Exec_DrawAmbientStages must not return before it restores the clamp")

    print("oblique view stage depth clamp contract: PASS")


if __name__ == "__main__":
    main()
