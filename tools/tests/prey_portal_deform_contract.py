#!/usr/bin/env python3
"""openPR06: portal entities run retail PREY's portal deform on their models.

`object_portal` sets `"deformType" "20"` (DEFORMTYPE_PORTAL), and
`object_glowportal` and `object_portal_64x72` inherit it. Retail PREY.exe runs
that deform whenever it instantiates the entity's model, so a portal's dish
(20 units deep behind the glow portal's ring) flattens unless the viewer is
close to it. Without it the view through the portal showed beside the ring
when seen nearly edge-on, and as a black crescent from behind.

This script pins how the deform is hooked up:

- tr_deform.cpp has the deform and its two tests, and the entity test honours
  r_skipDeformations;
- an md5 portal's surface gets the view, runs the deform after skinning, is
  skinned on the CPU and is updated every time the model is instantiated;
- a static portal model is copied per entity, each copy deformed and bounded
  again, and any other deform on a static model is still an error;
- R_EntityDefDynamicModel builds a portal's model again every frame, static
  or md5, but leaves tic-time traces on the model as it is;
- a static model deformed per entity keeps no static index cache.

Each check is also run against a broken copy of its source, to show that it
can fail.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")


def strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    return re.sub(r"//[^\n]*", "", source)


def body(source: str, signature: str) -> str | None:
    start = source.find(signature)
    if start < 0:
        return None
    open_brace = source.find("{", start)
    if open_brace < 0:
        return None
    depth = 0
    for i in range(open_brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[open_brace:i + 1]
    return None


def squash(text: str) -> str:
    return re.sub(r"\s+", "", text)


def check_deform(src: dict[str, str]) -> list[str]:
    errors = []
    deform = strip_comments(src["tr_deform"])
    for sig in ("int R_PreyEntityDeformType(", "bool R_PreyDeformPortalApplies(", "void R_PreyDeformPortal("):
        if body(deform, sig) is None:
            errors.append(f"tr_deform.cpp: {sig.rstrip('(')} is missing")
    entity_type = body(deform, "int R_PreyEntityDeformType(") or ""
    if "r_skipDeformations" not in entity_type:
        errors.append("R_PreyEntityDeformType does not honour r_skipDeformations")
    if "SHADERPARM_ANY_DEFORM" not in entity_type:
        errors.append("R_PreyEntityDeformType does not read SHADERPARM_ANY_DEFORM")
    applies = body(deform, "bool R_PreyDeformPortalApplies(") or ""
    if "DEFORMTYPE_PORTAL" not in applies:
        errors.append("R_PreyDeformPortalApplies does not test for DEFORMTYPE_PORTAL")
    header = strip_comments(src["tr_local"])
    for decl in ("R_PreyEntityDeformType(", "R_PreyDeformPortalApplies(", "R_PreyDeformPortal("):
        if decl not in header:
            errors.append(f"tr_local.h does not declare {decl.rstrip('(')}")
    return errors


def check_md5(src: dict[str, str]) -> list[str]:
    errors = []
    md5 = strip_comments(src["md5"])
    update = body(md5, "void idMD5Mesh::UpdateSurface(") or ""
    if not update:
        return ["idMD5Mesh::UpdateSurface is missing"]
    flat = squash(update)
    if "R_PreyDeformPortalApplies(ent,shader)" not in flat or "view!=NULL" not in flat:
        errors.append("idMD5Mesh::UpdateSurface does not test the portal deform for a view")
    if "R_PreyDeformPortal(view,ent,tri)" not in flat:
        errors.append("idMD5Mesh::UpdateSurface does not run R_PreyDeformPortal on the skinned surface")
    if not re.search(r"\|\|preyDeformPortal\)\{R_GpuSkinning_ClearSurfaceContract", flat):
        errors.append("an md5 portal surface is not skinned on the CPU")
    skin = flat.find("R_GpuSkinning_ClearSurfaceContract")
    run = flat.find("R_PreyDeformPortal(view,ent,tri)")
    if skin >= 0 and run >= 0 and run < skin:
        errors.append("the portal deform runs before skinning")
    instantiate = squash(body(md5, "idRenderModel *idRenderModelMD5::InstantiateDynamicModelInternal(") or "")
    if "R_PreyDeformPortalApplies(ent,mesh->shader)" not in instantiate:
        errors.append("InstantiateDynamicModelInternal does not update a portal surface every time")
    if instantiate.count(",view)") < 2:
        errors.append("InstantiateDynamicModelInternal does not pass the view to UpdateSurface")
    return errors


def check_static(src: dict[str, str]) -> list[str]:
    errors = []
    model = strip_comments(src["model"])
    inst = body(model, "idRenderModel *idRenderModelStatic::InstantiateDynamicModel(") or ""
    if not inst:
        return ["idRenderModelStatic::InstantiateDynamicModel is missing"]
    flat = squash(inst)
    if "R_PreyEntityDeformType(ent)!=DEFORMTYPE_PORTAL" not in flat or "common->Error(" not in flat:
        errors.append("a static model with another deform no longer stops with an error")
    if "R_PreyDeformPortal(view,ent,tri)" not in flat:
        errors.append("the static copy does not run R_PreyDeformPortal")
    run = flat.find("R_PreyDeformPortal(view,ent,tri)")
    bound = flat.find("R_BoundTriSurf(tri)")
    if bound < 0 or (run >= 0 and bound < run):
        errors.append("the static copy is not bounded again after the deform, as retail's is")
    if "staticModel->bounds.AddBounds(tri->bounds)" not in flat:
        errors.append("the static copy's model bounds are not those of its surfaces")
    return errors


def check_light(src: dict[str, str]) -> list[str]:
    errors = []
    light = strip_comments(src["tr_light"])
    edm = squash(body(light, "idRenderModel *R_EntityDefDynamicModel(") or "")
    if not edm:
        return ["R_EntityDefDynamicModel is missing"]
    if not re.search(r"preyDeformedStatic&&collisionOnly\)\{returnmodel;", edm):
        errors.append("a tic-time trace no longer uses a static portal model as it is")
    follows = re.search(r"constboolpreyDeformFollowsView=(.*?);", edm)
    if not follows:
        errors.append("R_EntityDefDynamicModel has no preyDeformFollowsView")
    else:
        cond = follows.group(1)
        if "!collisionOnly" not in cond or "DEFORMTYPE_PORTAL" not in cond:
            errors.append("preyDeformFollowsView is not limited to portals outside traces")
        if "DM_STATIC" not in cond or "DM_CACHED" not in cond:
            errors.append("preyDeformFollowsView does not cover both static and md5 portal models")
    if "dynamicType=preyDeformFollowsView?DM_CONTINUOUS:model->IsDynamicModel()" not in edm:
        errors.append("a portal's model is not built again every frame")
    if edm.count("dynamicType==DM_CONTINUOUS&&def->dynamicModelFrameCount!=tr.frameCount") < 2:
        errors.append("the rebuild tests read the model's own type instead of dynamicType")
    cache = squash(body(light, "bool R_StaticIndexCacheAllowed(") or "")
    if "def->dynamicModel==NULL" not in cache:
        errors.append("a static model deformed per entity may keep a static index cache")
    return errors


CHECKS = (check_deform, check_md5, check_static, check_light)

MUTATIONS = (
    ("tr_deform", "ent == NULL || r_skipDeformations.GetBool()", "ent == NULL", check_deform),
    ("md5", "R_PreyDeformPortal( view, ent, tri );", "", check_md5),
    ("md5", "|| R_PreyDeformPortalApplies( ent, mesh->shader )", "", check_md5),
    ("model", "R_BoundTriSurf( tri );", "", check_static),
    ("tr_light", "|| model->IsDynamicModel() == DM_CACHED", "", check_light),
    ("tr_light", "const bool preyDeformFollowsView = !collisionOnly &&", "const bool preyDeformFollowsView =", check_light),
)


def main() -> int:
    src = {
        "tr_deform": read("src/renderer/tr_deform.cpp"),
        "tr_local": read("src/renderer/tr_local.h"),
        "md5": read("src/renderer/Model_md5.cpp"),
        "model": read("src/renderer/Model.cpp"),
        "tr_light": read("src/renderer/tr_light.cpp"),
    }
    errors = [e for check in CHECKS for e in check(src)]
    if errors:
        for e in errors:
            print("FAIL:", e)
        return 1
    for key, old, new, check in MUTATIONS:
        if old not in src[key]:
            print(f"FAIL: mutation target not found in {key}: {old!r}")
            return 1
        broken = dict(src)
        broken[key] = src[key].replace(old, new, 1)
        result = check(broken)
        if not result:
            print(f"FAIL: check_{check.__name__[6:]} passed with {old!r} removed")
            return 1
        print(f"broken {key}: rejected ({result[0]})")
    print("prey_portal_deform_contract: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
