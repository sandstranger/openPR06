#!/usr/bin/env python3
"""openPR06: retail Prey AAS files load through openQ4's reference validation.

idAASFileLocal::ValidateReferences refuses an AAS file whose sections do not
index each other. Prey's AAS compiler wrote entry 0 of the edge, face and
cluster lists without initialising it (lotaa.aas48's edge 0 is
( 464569184 464660512 )), and nothing reads those reserved entries. Checked
from entry 0, every one of the 35 retail AAS files was refused, and every
monster lost its navigation. This pins the exemption.

With --retail-pak <pak_data.pk4>, the same checks also run over every AAS file
in that pack (the retail data is not in the repository).
"""
from __future__ import annotations

import argparse
import re
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ENTRY = re.compile(r"^\t(\d+) \(([^)]*)\)", re.M)


def body(text: str, signature: str) -> str:
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
    raise ValueError(signature)


def static_checks() -> list[str]:
    failures = []
    source = (ROOT / "src/aas/AASFile.cpp").read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")
    # openQ4 moved the checks into FindReferenceProblem, which ValidateReferences reports
    validate = body(source, "const char *idAASFileLocal::FindReferenceProblem( int &problemIndex ) const")
    for loop, what in (("for ( i = 1; i < edges.Num() && !problem; i++ )", "edge"),
                       ("for ( i = 1; i < faces.Num() && !problem; i++ )", "face"),
                       ("for ( i = 1; i < clusters.Num() && !problem; i++ )", "cluster"),
                       ("for ( i = 1; i < portals.Num() && !problem; i++ )", "portal")):
        if loop not in validate:
            failures.append(f"FindReferenceProblem checks the reserved {what} 0, which Prey's AAS files leave uninitialised")
    return failures


def read_member(z: zipfile.ZipFile, info: zipfile.ZipInfo) -> bytes:
    # Retail Prey packs store backslash names in their local headers.
    info.orig_filename = info.orig_filename.replace("/", "\\")
    try:
        with z.open(info) as f:
            return f.read()
    except zipfile.BadZipFile:
        info.orig_filename = info.filename
        with z.open(info) as f:
            return f.read()


# an area's reachability: travel type, target area, start, end, edge, travel time
REACH = re.compile(r"^\t\t-?\d+ -?\d+ \([^)]*\) \([^)]*\) (-?\d+) -?\d+\s*$", re.M)


def entries(text: str, name: str, limit: int | None = None) -> list[list[int]]:
    m = re.search(r"\n" + name + r" (\d+) \{\n", text)
    if not m:
        return []
    count = int(m.group(1)) if limit is None else limit
    # the section ends at its own closing brace in column 0 (an area's
    # reachability blocks close indented)
    end = text.find("\n}\n", m.end() - 1)
    section = text[m.end() - 1:end if end >= 0 else len(text)]
    out: list[list[int]] = []
    for e in ENTRY.finditer(section):
        if len(out) == count:
            break
        out.append([int(float(v)) for v in e.group(2).split()])
    return out


def outside(index: int, count: int) -> bool:
    return index >= count or index <= -count


def retail_problem(text: str) -> str | None:
    planes, vertices = entries(text, "planes"), entries(text, "vertices")
    edges, faces = entries(text, "edges"), entries(text, "faces")
    edge_index = [e[0] for e in entries(text, "edgeIndex")]
    face_index = [e[0] for e in entries(text, "faceIndex")]
    areas, nodes = entries(text, "areas"), entries(text, "nodes")
    portals, clusters = entries(text, "portals"), entries(text, "clusters")
    portal_index = [e[0] for e in entries(text, "portalIndex")]
    for i in range(1, len(edges)):
        if any(v < 0 or v >= len(vertices) for v in edges[i][:2]):
            return f"edge {i}"
    if any(outside(v, len(edges)) for v in edge_index):
        return "edge index"
    for i in range(1, len(faces)):
        plane, _, a0, a1, first, count = faces[i][:6]
        if (plane | 1) >= len(planes) or first < 0 or count < 0 or first > len(edge_index) - count \
                or not (0 <= a0 < len(areas) and 0 <= a1 < len(areas)):
            return f"face {i}"
    if any(outside(v, len(faces)) for v in face_index):
        return "face index"
    for i, (_, _, first, count, cluster, cluster_area) in enumerate(a[:6] for a in areas):
        if first < 0 or count < 0 or first > len(face_index) - count:
            return f"area {i}"
        if cluster > 0 and (cluster >= len(clusters) or not 0 <= cluster_area < clusters[cluster][0]):
            return f"area {i} cluster"
        if cluster < 0 and -cluster >= len(portals):
            return f"area {i} portal"
    for i, (plane, c0, c1) in enumerate(n[:3] for n in nodes):
        if (plane | 1) >= len(planes) or any((c >= len(nodes)) if c > 0 else outside(c, len(areas)) for c in (c0, c1)):
            return f"node {i}"
    # openQ4's tree check: a child node follows its parent and has one parent
    has_parent = [False] * len(nodes)
    for i, (_, c0, c1) in enumerate(n[:3] for n in nodes):
        for c in (c0, c1):
            if c > 0 and (c <= i or has_parent[c]):
                return f"node {i} tree"
            if c > 0:
                has_parent[c] = True
    # openQ4's reachability check: every reachability's edge, either sign
    m = re.search(r"\nareas \d+ \{\n", text)
    if m:
        end = text.find("\n}\n", m.end() - 1)
        for r in REACH.finditer(text[m.end():end if end >= 0 else len(text)]):
            if outside(int(r.group(1)), len(edges)):
                return "reachability edge"
    for i in range(1, len(portals)):
        area, c0, c1, ca0, ca1 = portals[i][:5]
        if not 0 <= area < len(areas) or any(not (0 <= c < len(clusters) and 0 <= ca < clusters[c][0]) for c, ca in ((c0, ca0), (c1, ca1))):
            return f"portal {i}"
    if any(not 0 <= v < len(portals) for v in portal_index):
        return "portal index"
    for i in range(1, len(clusters)):
        areas_count, reachable, first, count = clusters[i][:4]
        if areas_count < 0 or reachable < 0 or first < 0 or count < 0 or first > len(portal_index) - count:
            return f"cluster {i}"
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--retail-pak", type=Path, help="retail Prey pak_data.pk4 to validate every AAS file of")
    args = parser.parse_args()
    failures = static_checks()
    if args.retail_pak:
        with zipfile.ZipFile(args.retail_pak) as z:
            files = [i for i in z.infolist() if re.search(r"\.aas\d+$", i.filename.lower())]
            for info in files:
                problem = retail_problem(read_member(z, info).decode("latin-1").replace("\r", ""))
                if problem:
                    failures.append(f"{info.filename}: {problem} refused")
            print(f"aas_prey_dummy_entries: {len(files)} retail AAS files checked")
    for failure in failures:
        print("FAILED:", failure)
    print("aas_prey_dummy_entries:", "ok" if not failures else f"{len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
