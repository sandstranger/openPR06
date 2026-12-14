#!/usr/bin/env python3
# Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
"""Pins how retained image nodes blend, mirror, wrap and filter.

The retained menus compose the stock menu art from image nodes
(docs/dev/prey-ui-visual-design.md, Construction):

- `image-blend: glow` adds the picture's colour weighted by its alpha and
  leaves the target's alpha alone: q4-glow/ in the runtime, _retainedGlow/
  in the host, blend gl_src_alpha, gl_one with maskAlpha in the material.
  `additive` maps to q4-add/ and _retainedAdd/ the same way.
- A negative `image-scale-x` or `image-scale-y` mirrors the picture: the
  texture coordinates run from .5 + offset - .5 * scale to that plus scale,
  so -1 runs them backwards over the same quad.
- An image whose coordinates stay inside 0..1 (a mirror included) samples
  clamped, so its edge never picks up the texture's opposite side; one that
  reaches outside them, or has an authored offset (a scroll), repeats
  (_repeat/, a material without clamp).
- The traced art under guis/assets/retained/ keeps mipmaps (the material's
  default filter); every other retained image samples one level (linear).

The second half checks the generated documents: every mirrored stock piece
stays clamped under the rule above, and the menus use the glow blend.
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from filesystem_case_segments import function_body  # noqa: E402


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8", errors="replace")


def squash(text: str) -> str:
    return re.sub(r"\s+", "", text)


def repeats(offset_x: float, offset_y: float, scale_x: float, scale_y: float) -> bool:
    """Document.cpp's ImageCoordinatesRepeat, as pinned below."""
    def outside(offset: float, scale: float) -> bool:
        start = .5 + offset - .5 * scale
        end = start + scale
        return min(start, end) < 0 or max(start, end) > 1
    return outside(offset_x, scale_x) or outside(offset_y, scale_y)


def nodes(node: dict):
    yield node
    for child in node.get("children", []) or []:
        yield from nodes(child)
    for value in node.values():
        if isinstance(value, dict) and "children" in value and value is not node:
            yield from nodes(value)


def document(path: Path) -> dict:
    text = "\n".join(line for line in path.read_text(encoding="utf-8").splitlines() if not line.startswith("//"))
    return json.loads(text)


def main() -> int:
    failures: list[str] = []

    def need(condition: bool, message: str) -> None:
        if not condition:
            failures.append(message)

    doc = read("src/ui/retained/Document.cpp")
    need('{"image-blend",{"normal","additive","glow"}}' in squash(doc),
         "Document.cpp no longer accepts image-blend normal, additive and glow")
    need(re.search(r'name\s*==\s*"image-scale-x"\s*\|\|\s*name\s*==\s*"image-scale-y"\)\s*valid\s*=\s*value\.type\s*==\s*ValueType::Number\s*&&\s*value\.data\[0\]\s*!=\s*0',
                   doc) is not None,
         "Document.cpp no longer accepts a negative image-scale (any non-zero number)")
    decorator = function_body(doc, "std::string ImageDecorator(") or ""
    need('blend=="additive"?"material:q4-add/":blend=="glow"?"material:q4-glow/":"material:"' in squash(decorator),
         "ImageDecorator no longer maps image-blend glow to q4-glow/ and additive to q4-add/")
    rule = squash(function_body(doc, "bool ImageCoordinatesRepeat(double offsetX") or "")
    need("constdoublestart=.5+offset-.5*scale,end=start+scale;" in rule and "returnstd::min(start,end)<0||std::max(start,end)>1;" in rule
         and "returnoutside(offsetX,scaleX)||outside(offsetY,scaleY);" in rule,
         "ImageCoordinatesRepeat no longer repeats exactly when the coordinates leave 0..1")
    authored = squash(function_body(doc, "bool ImageCoordinatesRepeat(const Node& node)") or "")
    need('if(node.properties.contains("image-offset-x")||node.properties.contains("image-offset-y"))returntrue;' in authored,
         "an authored image offset (a scroll) no longer repeats")

    element = read("src/ui/retained/VectorElement.cpp")
    flat = squash(element)
    need("constfloatu0=float(.5+(*imageCoordinates)[0]-.5*(*imageCoordinates)[2]),v0=float(.5+(*imageCoordinates)[1]-.5*(*imageCoordinates)[3]);" in flat
         and "constfloatu1=float(u0+(*imageCoordinates)[2]),v1=float(v0+(*imageCoordinates)[3]);" in flat,
         "VectorElement no longer maps image-scale to texture coordinates that a negative scale mirrors")
    need('(additiveImage?"q4-add/":glowImage?"q4-glow/":"")+(repeatImage?"_repeat/":"")+imageSource' in flat,
         "VectorElement no longer names its texture by blend (q4-add/, q4-glow/) and wrap (_repeat/)")
    need('glowImage=node.properties.contains("image-blend")&&node.properties.at("image-blend").text=="glow";' in flat,
         "VectorElement no longer reads image-blend glow")
    need("repeatImage=ImageCoordinatesRepeat(node);" in flat,
         "VectorElement no longer decides clamp or repeat with ImageCoordinatesRepeat")

    host = squash(read("src/ui/RetainedUI.cpp"))
    need('declManager->FindMaterial(((additive?"_retainedAdd/":glow?"_retainedGlow/":"_retained/")+source).c_str());' in host,
         "RetainedUI no longer loads q4-glow/ and q4-add/ images through _retainedGlow/ and _retainedAdd/")

    material = squash(read("src/renderer/Material.cpp"))
    need('retainedAdditive?"add":retainedGlow?"gl_src_alpha,gl_onemaskAlpha":"blend"' in material,
         "the _retainedGlow/ material no longer blends gl_src_alpha, gl_one with maskAlpha")
    need('repeat?"":"clamp"' in material, "retained materials no longer clamp unless the image repeats")
    need('constboolmipmapped=idStr::Icmpn(imageName,"guis/assets/retained/",21)==0;' in material
         and 'mipmapped?"":"linear"' in material,
         "the traced art (guis/assets/retained/) no longer keeps mipmaps, or other retained images gained them")

    # The rule, on the cases the menus rely on.
    need(not repeats(0, 0, 1, 1), "an unscaled image would repeat")
    need(not repeats(0, 0, -1, 1) and not repeats(0, 0, 1, -1), "a mirrored image would repeat")
    need(repeats(0, 0, 2, 1) and repeats(.25, 0, 1, 1), "an image reaching outside its texture would clamp")

    mirrored = glow = traced = 0
    for path in sorted((ROOT / "content/basepr/pak0/guis/menu").glob("*.rui")):
        for node in nodes(document(path)):
            props = node.get("properties") or {}
            if not isinstance(props, dict) or "image" not in props:
                continue
            value = lambda name, default: (props.get(name) or {}).get("value", default)
            source = value("image", "")
            if isinstance(source, str) and source.startswith("guis/assets/retained/"):
                traced += 1
            if value("image-blend", "normal") == "glow":
                glow += 1
            sx, sy = value("image-scale-x", 1), value("image-scale-y", 1)
            if sx < 0 or sy < 0:
                mirrored += 1
                if "image-offset-x" in props or "image-offset-y" in props or repeats(0, 0, sx, sy):
                    failures.append(f"{path.name}: mirrored image {node.get('id')} would repeat and pick up the texture's opposite edge")
    need(traced > 0, "no menu document draws the traced art under guis/assets/retained/")
    need(mirrored > 0, "no menu document mirrors a stock piece with a negative image-scale")
    need(glow > 0, "no menu document uses image-blend glow")

    if failures:
        for failure in failures:
            print(f"FAILED: {failure}")
        return 1
    print(f"ui_retained_image_contract: ok ({traced} traced images, {mirrored} mirrored, {glow} glowing)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
