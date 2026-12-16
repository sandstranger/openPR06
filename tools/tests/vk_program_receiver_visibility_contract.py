#!/usr/bin/env python3
"""Vulkan program receivers take a mapped light's shadow through destination alpha.

PREY's per-light ARB programs ("blend shader" stages, VK_DrawPreyInteractionProgramStage)
cannot sample a shadow map. OpenGL shadows them from the light's map anyway
(r_shadowMapProgramReceivers, RB_ShadowMapDrawVisibilityMaskedReceivers): it writes
the map's visibility to destination alpha and turns the stage's additive source
factor to DST_ALPHA. Vulkan used to send every such surface to stencil instead,
which kept the volumes of, and took the map away from, every light that touched
the first-person hands. This pins the Vulkan port of the visibility pass, the
narrower stencil verdict, and the level-0 parse when the ARB translation is off.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VK = ROOT / "src/renderer/Vulkan"
SHADERS = {
    "projected": (VK / "shaders/interaction_shadow.frag", "SampleTranslucentShadow()"),
    "point": (VK / "shaders/interaction_shadow_point.frag", "SamplePointTranslucentShadow()"),
}


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8").replace("\r\n", "\n")


def body(text: str, signature: str) -> str:
    start = text.find(signature)
    if start < 0:
        raise AssertionError(f"missing {signature}")
    brace = text.index("{", start)
    depth = 0
    for index in range(brace, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[brace:index + 1]
    raise AssertionError(f"unterminated {signature}")


def require(text: str, pattern: str, label: str) -> re.Match:
    match = re.search(pattern, text, re.S)
    if match is None:
        raise AssertionError(label)
    return match


def main() -> int:
    for label, (path, translucent) in SHADERS.items():
        shader = read(path)
        main_body = body(shader, "void main()")
        branch = require(main_body, r"if \(pc\.c\.z < -0\.5\) \{(.*?)return;\s*\}",
                         f"the {label} shadow shader has no visibility mode (push c.z < 0)")
        require(branch.group(1), r"outColor = vec4\(0\.0, 0\.0, 0\.0,\s*SampleShadowFactor\(\) \* dot\("
                + re.escape(translucent) + r", vec3\(1\.0 / 3\.0\)\)\);",
                f"the {label} visibility mode must write the map's opaque and translucent visibility to alpha")
        if main_body.find("pc.c.z < -0.5") > main_body.find("pc.d.x > 2.5"):
            raise AssertionError(f"the {label} visibility mode must come before the PBR branches")

    executor = read(VK / "vk_GuiExecutor.cpp")
    pipeline = body(executor, "VkPipeline VK_Exec_ShadowVisibilityPipeline( bool pointLight )")
    require(pipeline, r"GLS_SRCBLEND_ONE \| GLS_DSTBLEND_ZERO \| GLS_COLORMASK",
            "the visibility pipeline must replace destination alpha and write nothing else")
    require(pipeline, r"VK_HDRScene_Shader\( pointLight \? VK_HDR_POINT_INTERACTION : VK_HDR_SHADOW_INTERACTION \)",
            "the visibility pipeline must use the HDR scene's shaders on the HDR target")
    translation = body(executor, "int VK_Exec_ARBTranslationMode( void )")
    require(translation, r"return r_vkARBTranslation\.GetInteger\(\);", "the translation mode accessor")

    interactions = read(VK / "vk_Interactions.cpp")
    single = body(interactions, "static void VK_DrawSingleInteractionMode(")
    require(single, r"if \( interPass\.programVisibility \) \{[^}]*push\.c\[ 2 \] = -1\.0f;",
            "the visibility draw must select the shaders' visibility mode")
    visibility = body(interactions, "static bool VK_DrawProgramReceiverVisibility(")
    require(visibility, r"interPass\.shadowMode != 1 && interPass\.shadowMode != 2",
            "only projected and point maps have a visibility mode")
    require(visibility, r"VK_Exec_ShadowVisibilityPipeline\( interPass\.shadowMode == 2 \)", "the visibility pipeline")
    require(visibility, r"interPass\.programVisibility = true;\s*VK_DrawSingleInteractionMode\( &din, false, 0\.0f, 0\.0f, false \);\s*"
            r"interPass\.programVisibility = false;", "the visibility draw goes through the shadowed interaction")
    require(visibility, r"(?:VK_Exec_CmdBindPipeline|vkCmdBindPipeline)\([^;]*interPass\.pipelinePointShadowed : interPass\.pipelineShadowed \);",
            "the stock shadowed pipeline is bound again after the visibility draw")
    require(visibility, r"return interPass\.drawCount > drawsBefore;", "false when the visibility did not draw")
    stage = body(interactions, "static void VK_DrawPreyInteractionProgramStage(")
    require(stage, r"if \( modulate \) \{\s*stateBits = \( stateBits & ~GLS_SRCBLEND_BITS \) \| GLS_SRCBLEND_DST_ALPHA;",
            "a modulated stage must take destination alpha as its source factor")
    require(stage, r"stateBits \| GLS_DEPTHMASK \)", "the stage binds the modulated state")
    walk = require(interactions, r"case SL_INTERACTION: \{(.*?)break;\s*\}\s*\}\s*\}",
                   "the SL_INTERACTION case").group(1)
    # Without the visibility the stage is skipped, unless the RT shadow ring
    # overflowed: then it draws unshadowed (06d4fdb01).
    require(walk, r"bool modulate = interPass\.shadowActive;\s*"
            r"if \( modulate \) \{\s*bool rtOverflow = false;\s*"
            r"if \( !VK_DrawProgramReceiverVisibility\( &inter, lightColor, &rtOverflow \) \) \{\s*"
            r"if \( !rtOverflow \) \{\s*break;\s*\}\s*modulate = false;\s*\}\s*\}\s*"
            r"VK_DrawPreyInteractionProgramStage\( &inter, surfaceStage, surfaceRegs, lightColor, modulate \);",
            "a mapped light must draw the visibility before the program stage and skip the stage without it, "
            "unless the RT shadow ring overflowed")
    chain = body(interactions, "static void VK_DrawInteractionChain(")
    # Ray-traced shadows have their own visibility pass (06d4fdb01), so program
    # receivers no longer keep the stencil chain under them.
    require(visibility, r"\( interPass\.shadowMode == 3 \)\s*\?\s*VK_RayTracing_ShadowVisibilityPipeline\(\)",
            "ray-traced lights must draw the RT shadow visibility")
    require(visibility, r"if \( interPass\.shadowMode == 3 && interPass\.shadowSliceOffset < 0 \) \{[^}]*\*rtOverflowFallback = true;",
            "an overflowed RT shadow ring must report the unshadowed fallback")
    if re.search(r"interPass\.rtShadowsActive && surf->material != NULL\s*&& surf->material->HasActiveInteractionProgramStage", chain):
        raise AssertionError("ray-traced program receivers must use the RT visibility, not the stencil chain")

    programs = read(VK / "vk_MaterialPrograms.cpp")
    maskable = body(programs, "bool VK_MaterialPrograms_ProgramReceiverMaskable(")
    require(maskable, r"!r_shadowMapProgramReceivers\.GetBool\(\)", "r_shadowMapProgramReceivers decides it")
    require(maskable, r"\( GLS_SRCBLEND_ONE \| GLS_DSTBLEND_ONE \)", "only additive stages can be scaled")
    needs = body(programs, "bool VK_MaterialPrograms_NeedsStencil(")
    require(needs, r"material->HasActiveInteractionProgramStage\( registers \)\s*"
            r"&& !VK_MaterialPrograms_ProgramReceiverMaskable\( material, registers \) \) \{ return true; \}",
            "a program receiver the visibility pass covers must not keep the light on stencil")
    generation = body(programs, "int VK_MaterialPrograms_NeedsStencilGeneration()")
    require(generation, r"nativeFamilyGeneration \* 2 \+ \( r_shadowMapProgramReceivers\.GetBool\(\) \? 1 : 0 \)",
            "a change of r_shadowMapProgramReceivers must invalidate the cached verdicts")

    material = read(ROOT / "src/renderer/Material.cpp")
    level = body(material, "static int R_EffectiveShaderLevel( void )")
    require(level, r"#(?:ifdef OPENQ4_RENDERER_VK_MODULE|elif defined\( OPENQ4_RENDERER_VK_MODULE \))\s*if \( VK_Exec_ARBTranslationMode\(\) == 0 \) \{\s*return 0;",
            "with the ARB translation off Vulkan must parse at level 0 so the fallback stages load")

    print("vk_program_receiver_visibility_contract: ok")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as error:
        print(f"vk_program_receiver_visibility_contract: FAIL: {error}")
        sys.exit(1)
