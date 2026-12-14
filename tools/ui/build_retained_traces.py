#!/usr/bin/env python3
# Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
"""The retained menus' traced stock art, rasterised from its SVG sources.

    python tools/ui/build_retained_traces.py            write the 39 textures
    python tools/ui/build_retained_traces.py --check    exit 1 if any texture is stale
    python tools/ui/build_retained_traces.py --compare  report how far each texture
                                                        is from the file on disk

The retained menus (ui_retained 1) draw PREY's stock menu furniture: the home
arc and item bars, frame corners, title and header bars, buttons, setting
rows, tabs, picture frames, the check box, the slider and the scroll bar cap.
Each of those textures was traced by hand as vector art over the retail
image, keeping its size in stock units, and the traces are the sources here:
tools/ui/retained_traces/<path>.svg, one per texture, at the retail image's
size. This script draws each one at SCALE times that size into
content/basepr/pak1/guis/assets/retained/<path>.tga, where the retained
documents read it (`material:guis/assets/retained/...`). The stock GUIs keep
the retail art from the user's own PREY install.

The sources use a small part of SVG, and anything outside it stops the
script instead of drawing wrong: rect, circle, ellipse, line, polyline,
polygon and path (M, L, H, V, C, Z), solid and userSpaceOnUse linear
gradient fills, fill-rule, fill and stroke opacity, and strokes with round
or miter joins and round, square or butt caps. Shapes are drawn in document
order, fill before stroke.

Coverage is sampled on a SS x SS grid in each pixel, with the winding rule
applied at every sample, so it has 257 levels and needs no floating-point
accumulation: the counts are exact integers and the result is the same on
every platform, which is what lets --check compare bytes. A stroke becomes
one polygon per segment, join and cap, all wound the same way, so the
non-zero rule draws their union once. Colours are composited premultiplied
in float64 and written as straight alpha. The engine samples these textures
with mipmaps, filtering and shrinking straight alpha, so no texel may be
black just because it is transparent: a texture that the menus tint as one
colour carries that colour in every pixel (a colour in TRACES), and in the
others each transparent texel takes the colour of the drawn texels nearest
it (bleed).

Needs numpy.
"""
from __future__ import annotations

import argparse
import math
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
SOURCES = ROOT / "tools" / "ui" / "retained_traces"
OUTPUT = ROOT / "content" / "basepr" / "pak1" / "guis" / "assets" / "retained"

SCALE = 4           # output texels per source unit
SS = 16             # samples per output pixel, each way
BAND = 16           # output rows rasterised together
FLATNESS = 0.02     # largest gap between a curve and its chords, in output pixels

# Every traced texture, by its path under OUTPUT without the extension. A
# colour marks a texture the menus tint as one colour: its alpha is the
# drawing and every pixel's RGB is that colour.
TRACES: dict[str, str | None] = {
    "menu/bar": None,
    "menu/bar2": None,
    "menu/bar3": None,
    "menu/bar4": None,
    "menu/button/corner": "#6f86a1",
    "menu/button/invcorner": "#6f86a1",
    "menu/button/rollover_corner": "#6f86a1",
    "menu/button/rollover_invcorner": "#6f86a1",
    "menu/button/rollover_strip": "#6f86a1",
    "menu/button/strip": "#6f86a1",
    "menu/checkbox": None,
    "menu/curve_ig": None,
    "menu/fadebg": None,
    "menu/fadebg_top": None,
    "menu/pictureframe_corner": None,
    "menu/pictureframe_left": None,
    "menu/pictureframe_strip": None,
    "menu/tabbottom": None,
    "menu/tabbottomactive": None,
    "menu/tabhstrip": "#3f4b62",
    "menu/tabhstripactive": None,
    "menu/tabtop": None,
    "menu/tabtopactive": None,
    "menu/text_titlebar_corner": None,
    "menu/text_titlebarstrip": None,
    "menu/text_titlebox": None,
    "menu/text_titlebox_left": None,
    "menu/text_titlebox_right": None,
    "menu/textbar_corner": "#546579",
    "menu/textbar_invcorner": "#546579",
    "menu/textbarstrip": "#546579",
    "menu/titlebar_corner": None,
    "menu/titlebar_corner_inv": None,
    "menu/titlebarstrip": None,
    "menu/window_cornerul": None,
    "menu/window_top": None,
    "scrollbarv_cap": None,
    "sliderbackground": None,
    "sliderbutton": None,
}

SVG_NS = "{http://www.w3.org/2000/svg}"
SHAPES = {"rect", "circle", "ellipse", "line", "polyline", "polygon", "path"}
IGNORED = {"title", "desc", "defs", "linearGradient", "stop"}
INHERITED = ("fill", "fill-opacity", "fill-rule", "stroke", "stroke-width", "stroke-opacity",
             "stroke-linejoin", "stroke-linecap", "stroke-miterlimit")


class TraceError(Exception):
    pass


# ----------------------------------------------------------------- parsing
def number(value: str | None, default: float = 0.0) -> float:
    if value is None:
        return default
    value = value.strip()
    if value.endswith("px"):
        value = value[:-2]
    return float(value)


def colour(value: str) -> tuple[float, float, float]:
    match = re.fullmatch(r"#([0-9a-fA-F]{6})", value.strip())
    if not match:
        raise TraceError(f"unsupported colour {value!r}")
    text = match.group(1)
    return tuple(int(text[i:i + 2], 16) / 255.0 for i in (0, 2, 4))


def gradients(root: ET.Element) -> dict[str, dict]:
    found = {}
    for node in root.iter(SVG_NS + "linearGradient"):
        if node.get("gradientUnits") != "userSpaceOnUse":
            raise TraceError(f"gradient {node.get('id')} is not userSpaceOnUse")
        for name in ("gradientTransform", "spreadMethod", "href", "{http://www.w3.org/1999/xlink}href"):
            if node.get(name) is not None:
                raise TraceError(f"gradient {node.get('id')} uses {name}")
        stops = []
        for stop in node.findall(SVG_NS + "stop"):
            stops.append((number(stop.get("offset")), colour(stop.get("stop-color", "#000000")),
                          number(stop.get("stop-opacity"), 1.0)))
        found[node.get("id")] = {"start": (number(node.get("x1")), number(node.get("y1"))),
                                 "end": (number(node.get("x2"), 1.0), number(node.get("y2"))),
                                 "stops": stops}
    return found


def paint(value: str | None, opacity: float, found: dict[str, dict]):
    if value is None or value == "none" or opacity <= 0.0:
        return None
    match = re.fullmatch(r"url\(#([^)]+)\)", value.strip())
    if match:
        if match.group(1) not in found:
            raise TraceError(f"unknown gradient {match.group(1)}")
        return ("gradient", found[match.group(1)], opacity)
    return ("solid", colour(value), opacity)


# ------------------------------------------------------------ geometry
def cubic(p0, p1, p2, p3) -> list[tuple[float, float]]:
    """The points after p0 along a cubic, its chords at most FLATNESS from it."""
    ddx = max(abs(p0[0] - 2 * p1[0] + p2[0]), abs(p1[0] - 2 * p2[0] + p3[0]))
    ddy = max(abs(p0[1] - 2 * p1[1] + p2[1]), abs(p1[1] - 2 * p2[1] + p3[1]))
    steps = max(1, math.ceil(math.sqrt(3.0 * math.hypot(ddx, ddy) / (4.0 * FLATNESS))))
    out = []
    for i in range(1, steps + 1):
        t = i / steps
        u = 1.0 - t
        a, b, c, d = u * u * u, 3 * u * u * t, 3 * u * t * t, t * t * t
        out.append((a * p0[0] + b * p1[0] + c * p2[0] + d * p3[0],
                    a * p0[1] + b * p1[1] + c * p2[1] + d * p3[1]))
    return out


def arc_steps(radius: float) -> int:
    if radius <= FLATNESS:
        return 8
    return max(8, math.ceil(math.pi / math.acos(1.0 - FLATNESS / radius)))


def ellipse_points(cx, cy, rx, ry) -> list[tuple[float, float]]:
    steps = arc_steps(max(rx, ry))
    return [(cx + rx * math.cos(2 * math.pi * i / steps), cy + ry * math.sin(2 * math.pi * i / steps))
            for i in range(steps)]


def path_subpaths(d: str) -> list[tuple[list, list, bool]]:
    """Each subpath as (points, corner flags, closed), in output pixels. A
    corner flag marks a point the source names, where a join is drawn as the
    stroke asks; points between them come from flattening a curve."""
    tokens = re.findall(r"[MLHVCZmlhvcz]|[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?", d)
    if re.sub(r"[MLHVCZmlhvcz\s,.\deE+-]", "", d):
        raise TraceError(f"unsupported path data in {d[:60]!r}")
    subpaths, points, corners, closed = [], [], [], False
    index, command, cursor, start = 0, None, (0.0, 0.0), (0.0, 0.0)

    def take(count):
        nonlocal index
        values = [float(v) for v in tokens[index:index + count]]
        if len(values) != count:
            raise TraceError("truncated path data")
        index += count
        return values

    def flush():
        nonlocal points, corners, closed
        if points:
            subpaths.append((points, corners, closed))
        points, corners, closed = [], [], False

    while index < len(tokens):
        token = tokens[index]
        if token.isalpha():
            command = token
            index += 1
            if command in "Zz":
                closed = True
                cursor = start
                flush()
                continue
        elif command is None:
            raise TraceError("path data without a command")
        relative = command.islower()
        kind = command.upper()
        ox, oy = cursor if relative else (0.0, 0.0)
        if kind == "M":
            x, y = take(2)
            flush()
            cursor = start = (ox + x, oy + y)
            points, corners = [(cursor[0] * SCALE, cursor[1] * SCALE)], [True]
            command = "l" if relative else "L"
        elif kind in "LHV":
            if kind == "L":
                x, y = take(2)
                cursor = (ox + x, oy + y)
            elif kind == "H":
                (x,) = take(1)
                cursor = (ox + x if relative else x, cursor[1])
            else:
                (y,) = take(1)
                cursor = (cursor[0], oy + y if relative else y)
            if not points:
                points, corners = [(start[0] * SCALE, start[1] * SCALE)], [True]
            points.append((cursor[0] * SCALE, cursor[1] * SCALE))
            corners.append(True)
        elif kind == "C":
            x1, y1, x2, y2, x, y = take(6)
            p0 = (cursor[0] * SCALE, cursor[1] * SCALE)
            p1 = ((ox + x1) * SCALE, (oy + y1) * SCALE)
            p2 = ((ox + x2) * SCALE, (oy + y2) * SCALE)
            cursor = (ox + x, oy + y)
            p3 = (cursor[0] * SCALE, cursor[1] * SCALE)
            if not points:
                points, corners = [p0], [True]
            flat = cubic(p0, p1, p2, p3)
            points.extend(flat)
            corners.extend([False] * (len(flat) - 1) + [True])
        else:
            raise TraceError(f"unsupported path command {command}")
    flush()
    return subpaths


def element_subpaths(node: ET.Element, tag: str) -> list[tuple[list, list, bool]]:
    s = SCALE
    if tag == "rect":
        if node.get("rx") or node.get("ry"):
            raise TraceError("rounded rect")
        x, y = number(node.get("x")) * s, number(node.get("y")) * s
        w, h = number(node.get("width")) * s, number(node.get("height")) * s
        if w <= 0 or h <= 0:
            return []
        return [([(x, y), (x + w, y), (x + w, y + h), (x, y + h)], [True] * 4, True)]
    if tag in ("circle", "ellipse"):
        cx, cy = number(node.get("cx")) * s, number(node.get("cy")) * s
        if tag == "circle":
            rx = ry = number(node.get("r")) * s
        else:
            rx, ry = number(node.get("rx")) * s, number(node.get("ry")) * s
        if rx <= 0 or ry <= 0:
            return []
        points = ellipse_points(cx, cy, rx, ry)
        return [(points, [False] * len(points), True)]
    if tag == "line":
        a = (number(node.get("x1")) * s, number(node.get("y1")) * s)
        b = (number(node.get("x2")) * s, number(node.get("y2")) * s)
        return [([a, b], [True, True], False)]
    if tag in ("polyline", "polygon"):
        values = [float(v) for v in re.findall(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?", node.get("points", ""))]
        points = [(values[i] * s, values[i + 1] * s) for i in range(0, len(values) - 1, 2)]
        return [(points, [True] * len(points), tag == "polygon")] if points else []
    return path_subpaths(node.get("d", ""))


def signed_area(points: np.ndarray) -> float:
    x, y = points[:, 0], points[:, 1]
    return 0.5 * float(np.sum(x * np.roll(y, -1) - np.roll(x, -1) * y))


def oriented(points) -> np.ndarray:
    array = np.asarray(points, dtype=np.float64)
    return array[::-1].copy() if signed_area(array) < 0 else array


def dedupe(points, corners, closed):
    out_p, out_c = [], []
    for p, c in zip(points, corners):
        if out_p and abs(p[0] - out_p[-1][0]) < 1e-9 and abs(p[1] - out_p[-1][1]) < 1e-9:
            out_c[-1] = out_c[-1] or c
            continue
        out_p.append(p)
        out_c.append(c)
    if closed and len(out_p) > 1 and abs(out_p[0][0] - out_p[-1][0]) < 1e-9 and abs(out_p[0][1] - out_p[-1][1]) < 1e-9:
        out_p.pop()
        out_c[0] = out_c[0] or out_c.pop()
    return out_p, out_c


def stroke_polygons(subpaths, width: float, join: str, cap: str, limit: float) -> list[np.ndarray]:
    """The stroke's outline as polygons wound the same way, whose union is
    the stroke."""
    half = width * SCALE / 2.0
    polys: list[np.ndarray] = []

    def disc(p):
        polys.append(oriented(ellipse_points(p[0], p[1], half, half)))

    for points, corners, closed in subpaths:
        points, corners = dedupe(points, corners, closed)
        count = len(points)
        if count == 1:
            if cap == "round":
                disc(points[0])
            elif cap == "square":
                x, y = points[0]
                polys.append(oriented([(x - half, y - half), (x + half, y - half), (x + half, y + half), (x - half, y + half)]))
            continue
        segments = count if closed else count - 1
        normals = []
        for i in range(segments):
            (x0, y0), (x1, y1) = points[i], points[(i + 1) % count]
            length = math.hypot(x1 - x0, y1 - y0)
            dx, dy = (x1 - x0) / length, (y1 - y0) / length
            nx, ny = -dy * half, dx * half
            normals.append((dx, dy, nx, ny))
            a0, a1 = (x0, y0), (x1, y1)
            if not closed and cap == "square":
                if i == 0:
                    a0 = (x0 - dx * half, y0 - dy * half)
                if i == segments - 1:
                    a1 = (x1 + dx * half, y1 + dy * half)
            polys.append(oriented([(a0[0] + nx, a0[1] + ny), (a1[0] + nx, a1[1] + ny),
                                   (a1[0] - nx, a1[1] - ny), (a0[0] - nx, a0[1] - ny)]))
        joints = range(count) if closed else range(1, count - 1)
        for v in joints:
            before, after = normals[(v - 1) % segments], normals[v % segments]
            x, y = points[v]
            cross = before[0] * after[1] - before[1] * after[0]
            dot = before[0] * after[0] + before[1] * after[1]
            if abs(cross) < 1e-12 and dot > 0:
                continue
            style = join if corners[v] else "miter"
            if style == "round":
                disc((x, y))
                continue
            side = -1.0 if cross > 0 else 1.0          # the outer side of the turn
            p1 = (x + side * before[2], y + side * before[3])
            p2 = (x + side * after[2], y + side * after[3])
            cos_half = math.sqrt(max(0.0, (1.0 + dot) / 2.0))
            if style == "miter" and cos_half > 1e-9 and 1.0 / cos_half <= limit:
                bx, by = before[2] + after[2], before[3] + after[3]
                norm = math.hypot(bx, by)
                reach = half / cos_half
                tip = (x + side * bx / norm * reach, y + side * by / norm * reach)
                polys.append(oriented([(x, y), p1, tip, p2]))
            else:
                polys.append(oriented([(x, y), p1, p2]))
        if not closed and cap == "round":
            disc(points[0])
            disc(points[-1])
    return polys


# ------------------------------------------------------------ rasteriser
def coverage(polys: list[np.ndarray], evenodd: bool, width: int, height: int):
    """Sample counts (0..SS*SS) per pixel of the polygons' inside, and the
    pixel box they fill, or None for nothing."""
    polys = [p for p in polys if len(p) >= 3]
    if not polys:
        return None
    x0 = np.concatenate([p[:, 0] for p in polys]) * SS
    y0 = np.concatenate([p[:, 1] for p in polys]) * SS
    x1 = np.concatenate([np.roll(p[:, 0], -1) for p in polys]) * SS
    y1 = np.concatenate([np.roll(p[:, 1], -1) for p in polys]) * SS
    keep = y0 != y1
    x0, y0, x1, y1 = x0[keep], y0[keep], x1[keep], y1[keep]
    if x0.size == 0:
        return None
    rows_total, cols_total = height * SS, width * SS
    direction = np.where(y1 > y0, 1.0, -1.0)
    low, high = np.minimum(y0, y1), np.maximum(y0, y1)
    first = np.clip(np.ceil(low - 0.5), 0, rows_total).astype(np.int64)
    last = np.clip(np.ceil(high - 0.5), 0, rows_total).astype(np.int64)
    count = last - first
    live = count > 0
    if not live.any():
        return None
    x0, y0, x1, y1, direction, first, count = (a[live] for a in (x0, y0, x1, y1, direction, first, count))
    edge = np.repeat(np.arange(count.size), count)
    offset = np.arange(edge.size) - np.repeat(np.cumsum(count) - count, count)
    row = first[edge] + offset
    centre = row + 0.5
    x = x0[edge] + (centre - y0[edge]) * (x1[edge] - x0[edge]) / (y1[edge] - y0[edge])

    px_lo = max(0, int(math.floor(min(float(x0.min()), float(x1.min())) / SS)))
    px_hi = min(width, int(math.ceil(max(float(x0.max()), float(x1.max())) / SS)) + 1)
    if px_hi <= px_lo:
        return None
    col_lo, col_hi = px_lo * SS, px_hi * SS
    column = np.clip(np.ceil(x - 0.5), col_lo, col_hi).astype(np.int64) - col_lo
    ncols = col_hi - col_lo
    row_lo = int(row.min()) // SS * SS
    row_hi = min(rows_total, -(-(int(row.max()) + 1) // SS) * SS)
    order = np.argsort(row, kind="stable")
    row, column, weight = row[order], column[order], direction[edge][order]

    counts = np.zeros(((row_hi - row_lo) // SS, ncols // SS), dtype=np.int64)
    band = BAND * SS
    for start in range(row_lo, row_hi, band):
        stop = min(start + band, row_hi)
        a, b = np.searchsorted(row, start), np.searchsorted(row, stop)
        if a == b:
            continue
        flat = (row[a:b] - start) * (ncols + 1) + column[a:b]
        delta = np.bincount(flat, weights=weight[a:b], minlength=(stop - start) * (ncols + 1))
        winding = np.cumsum(delta.reshape(stop - start, ncols + 1)[:, :ncols], axis=1)
        inside = (np.abs(winding) % 2 == 1) if evenodd else (winding != 0)
        sums = inside.reshape((stop - start) // SS, SS, ncols // SS, SS).sum(axis=(1, 3))
        r = (start - row_lo) // SS
        counts[r:r + sums.shape[0]] = sums
    return counts, (row_lo // SS, px_lo, row_hi // SS, px_hi)


def composite(canvas: np.ndarray, spec, counts_box) -> None:
    counts, (top, left, bottom, right) = counts_box
    alpha = counts.astype(np.float64) / (SS * SS)
    kind, data, opacity = spec
    if kind == "solid":
        rgb = np.broadcast_to(np.array(data, dtype=np.float64), alpha.shape + (3,))
        a = alpha * opacity
    else:
        (gx0, gy0), (gx1, gy1) = data["start"], data["end"]
        ys = (np.arange(top, bottom, dtype=np.float64) + 0.5) / SCALE
        xs = (np.arange(left, right, dtype=np.float64) + 0.5) / SCALE
        vx, vy = gx1 - gx0, gy1 - gy0
        span = vx * vx + vy * vy
        t = ((xs[None, :] - gx0) * vx + (ys[:, None] - gy0) * vy) / span if span > 0 else np.zeros(alpha.shape)
        t = np.clip(t, 0.0, 1.0)
        stops = data["stops"]
        offsets = np.maximum.accumulate(np.array([s[0] for s in stops], dtype=np.float64))
        channels = [np.interp(t, offsets, [s[1][c] for s in stops]) for c in range(3)]
        rgb = np.stack(channels, axis=-1)
        a = alpha * opacity * np.interp(t, offsets, [s[2] for s in stops])
    region = canvas[top:bottom, left:right]
    keep = 1.0 - a
    region[..., :3] = rgb * a[..., None] + region[..., :3] * keep[..., None]
    region[..., 3] = a + region[..., 3] * keep


# ------------------------------------------------------------ documents
def render(source: Path) -> np.ndarray:
    root = ET.parse(source).getroot()
    if root.tag != SVG_NS + "svg":
        raise TraceError(f"{source}: not an SVG")
    box = [float(v) for v in root.get("viewBox", "").split()]
    if len(box) != 4 or box[0] != 0 or box[1] != 0:
        raise TraceError(f"{source}: viewBox must start at 0 0")
    width, height = round(box[2] * SCALE), round(box[3] * SCALE)
    canvas = np.zeros((height, width, 4), dtype=np.float64)
    found = gradients(root)

    def walk(node: ET.Element, inherited: dict):
        tag = node.tag.replace(SVG_NS, "")
        if tag in IGNORED:
            return
        for name in ("transform", "opacity", "style", "clip-path", "mask", "filter"):
            if node.get(name) is not None:
                raise TraceError(f"{source}: <{tag}> uses {name}")
        attrs = dict(inherited)
        for name in INHERITED:
            if node.get(name) is not None:
                attrs[name] = node.get(name)
        if tag in ("svg", "g"):
            for child in node:
                walk(child, attrs)
            return
        if tag not in SHAPES:
            raise TraceError(f"{source}: unsupported element <{tag}>")
        subpaths = element_subpaths(node, tag)
        if not subpaths:
            return
        fill = paint(attrs.get("fill", "#000000"), number(attrs.get("fill-opacity"), 1.0), found)
        if fill and tag != "line":
            # An open subpath fills as if closed, as SVG fills one.
            box_counts = coverage([np.asarray(p, dtype=np.float64) for p, _, _ in subpaths],
                                  attrs.get("fill-rule") == "evenodd", width, height)
            if box_counts:
                composite(canvas, fill, box_counts)
        stroke = paint(attrs.get("stroke"), number(attrs.get("stroke-opacity"), 1.0), found)
        stroke_width = number(attrs.get("stroke-width"), 1.0)
        if stroke and stroke_width > 0:
            polys = stroke_polygons(subpaths, stroke_width, attrs.get("stroke-linejoin", "miter"),
                                    attrs.get("stroke-linecap", "butt"), number(attrs.get("stroke-miterlimit"), 4.0))
            box_counts = coverage(polys, False, width, height)
            if box_counts:
                composite(canvas, stroke, box_counts)

    walk(root, {})
    return canvas


def texels(canvas: np.ndarray, solid: str | None) -> np.ndarray:
    """Straight-alpha RGBA bytes, top row first."""
    alpha = canvas[..., 3]
    a8 = np.floor(np.clip(alpha, 0.0, 1.0) * 255.0 + 0.5)
    out = np.zeros(canvas.shape, dtype=np.uint8)
    out[..., 3] = a8.astype(np.uint8)
    if solid is not None:
        out[..., :3] = np.array([round(c * 255) for c in colour(solid)], dtype=np.uint8)
    else:
        seen = a8 > 0
        straight = np.zeros(canvas.shape[:2] + (3,))
        straight[seen] = canvas[seen][:, :3] / alpha[seen][:, None]
        out[..., :3] = np.floor(np.clip(straight, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)
        out[..., :3] = bleed(out[..., :3], out[..., 3])
    return out


def bleed(rgb: np.ndarray, alpha: np.ndarray) -> np.ndarray:
    """Gives every transparent texel the alpha-weighted colour of the nearest
    drawn ones, by pushing colour down a pyramid and pulling it back up. The
    engine filters and builds mipmaps from straight alpha, so a transparent
    texel left black would darken the edge it borders."""
    weight = alpha.astype(np.float64)
    if not (weight == 0).any() or not weight.any():
        return rgb
    levels = [(rgb.astype(np.float64) * weight[..., None], weight)]
    while max(levels[-1][1].shape) > 1:
        colour, w = levels[-1]
        h, wd = w.shape
        ph, pw = h + h % 2, wd + wd % 2
        c = np.zeros((ph, pw, 3)); c[:h, :wd] = colour
        m = np.zeros((ph, pw)); m[:h, :wd] = w
        levels.append((c.reshape(ph // 2, 2, pw // 2, 2, 3).sum(axis=(1, 3)), m.reshape(ph // 2, 2, pw // 2, 2).sum(axis=(1, 3))))
    filled = levels[-1][0] / levels[-1][1][..., None]
    for colour, w in reversed(levels[:-1]):
        h, wd = w.shape
        coarse = np.repeat(np.repeat(filled, 2, axis=0), 2, axis=1)[:h, :wd]
        here = np.where(w[..., None] > 0, colour / np.maximum(w, 1e-300)[..., None], coarse)
        filled = here
    out = rgb.copy()
    empty = alpha == 0
    out[empty] = np.floor(np.clip(filled[empty], 0.0, 255.0) + 0.5).astype(np.uint8)
    return out


def tga(pixels: np.ndarray) -> bytes:
    """An uncompressed 32-bit TGA, bottom row first, with the TGA 2.0 footer."""
    height, width = pixels.shape[:2]
    header = bytes([0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, width & 255, width >> 8, height & 255, height >> 8, 32, 8])
    body = pixels[::-1][..., [2, 1, 0, 3]].tobytes()
    return header + body + bytes(8) + b"TRUEVISION-XFILE.\x00"


def build(name: str) -> bytes:
    return tga(texels(render(SOURCES / f"{name}.svg"), TRACES[name]))


def read_tga(data: bytes) -> np.ndarray:
    width, height = data[12] | data[13] << 8, data[14] | data[15] << 8
    pixels = np.frombuffer(data, dtype=np.uint8, count=width * height * 4, offset=18).reshape(height, width, 4)
    return pixels[::-1][..., [2, 1, 0, 3]] if not data[17] & 0x20 else pixels[..., [2, 1, 0, 3]]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--check", action="store_true", help="exit 1 if any texture is stale")
    parser.add_argument("--compare", action="store_true", help="report the difference from the files on disk")
    parser.add_argument("names", nargs="*", help="only these textures (paths under the output folder)")
    args = parser.parse_args()
    names = args.names or list(TRACES)
    unknown = [n for n in names if n not in TRACES]
    if unknown:
        parser.error(f"unknown texture(s): {', '.join(unknown)}")
    sources = {p.relative_to(SOURCES).with_suffix("").as_posix() for p in SOURCES.rglob("*.svg")}
    if not args.names and sources != set(TRACES):
        print(f"sources and TRACES differ: {sorted(sources ^ set(TRACES))}", file=sys.stderr)
        return 1
    stale = []
    for name in names:
        try:
            data = build(name)
        except TraceError as error:
            print(f"{name}: {error}", file=sys.stderr)
            return 1
        target = OUTPUT / f"{name}.tga"
        current = target.read_bytes() if target.exists() else None
        if args.compare:
            if current is None:
                print(f"{name}: missing")
                continue
            a, b = read_tga(data).astype(int), read_tga(current).astype(int)
            if a.shape != b.shape:
                print(f"{name}: size {a.shape[1]}x{a.shape[0]}, file {b.shape[1]}x{b.shape[0]}")
                continue
            da = np.abs(a[..., 3] - b[..., 3])
            seen = (a[..., 3] > 16) & (b[..., 3] > 16)
            dc = np.abs(a[..., :3] - b[..., :3]).max(axis=-1)
            print(f"{name:32s} alpha max {da.max():3d} mean {da.mean():.3f}  "
                  f"colour max {int(dc[seen].max()) if seen.any() else 0:3d} mean {dc[seen].mean() if seen.any() else 0:.3f}")
        elif args.check:
            if current != data:
                stale.append(name)
        else:
            if current != data:
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
                print(f"wrote {target.relative_to(ROOT).as_posix()}")
    if args.check:
        if stale:
            print("stale traced textures (run tools/ui/build_retained_traces.py): " + ", ".join(stale), file=sys.stderr)
            return 1
        print("traced textures are current")
    return 0


if __name__ == "__main__":
    sys.exit(main())
