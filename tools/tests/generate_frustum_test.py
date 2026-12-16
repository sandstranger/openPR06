#!/usr/bin/env python3
"""Expose production idFrustum constraint methods to the dependency-light native test."""
from pathlib import Path
import sys

from async_drop_client_contract import function_body


def append_functions(source: str, path: Path, signatures: tuple[str, ...]) -> str:
    chunks: list[str] = []
    resolved = path.resolve().as_posix()
    for signature in signatures:
        index = source.index(signature)
        line = source.count("\n", 0, index) + 1
        chunks.append(f'#line {line} "{resolved}"\n{function_body(source, signature)}\n')
    return "\n".join(chunks)


def generate(bounds_impl: Path, frustum_impl: Path, output: Path) -> None:
    bounds_source = bounds_impl.read_text(encoding="utf-8")
    frustum_source = frustum_impl.read_text(encoding="utf-8")

    generated = append_functions(
        bounds_source,
        bounds_impl,
        (
            "void idBounds::FromTransformedBounds(",
        ),
    )
    generated += "\n"
    generated += append_functions(
        frustum_source,
        frustum_impl,
        (
            "static bool Frustum_CanMoveFarDistance(",
            "static bool Frustum_IsValidBounds(",
            "static bool Frustum_IsValidBox(",
            "static bool Frustum_IsValidSphere(",
            "static bool Frustum_IsValidFrustum(",
            "bool idFrustum::ConstrainToBounds(",
            "bool idFrustum::ConstrainToBox(",
            "bool idFrustum::ConstrainToSphere(",
            "bool idFrustum::ConstrainToFrustum(",
            "void idFrustum::ToIndexPointsAndCornerVecs(",
            "void idFrustum::AxisProjection( const idVec3 indexPoints[8],",
            "void idFrustum::AxisProjection( const idVec3 &dir,",
        ),
    )
    output.write_text(generated, encoding="utf-8")


if __name__ == "__main__":
    generate(*map(Path, sys.argv[1:]))
