#!/usr/bin/env python3
# Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
"""Curved Prey steel-glass HUD plates for MultiPrey (obituaries, top-right
mini scoreboard, HUD chat ribbons, vote/state banners and quick-chat prompt).

    python tools/ui/mp_hud_plates.py              write the textures and materials
    python tools/ui/mp_hud_plates.py --check      exit 1 if any texture or material is stale
    python tools/ui/mp_hud_plates.py --preview out.png
                                                  contact sheet over a bright/dark grid

All silhouettes derive directly from Prey's authentic organic Bezier furniture
(tools/ui/retained_traces/menu/button/{corner,invcorner}.svg,
menu/textbar_{corner,invcorner}.svg and menu/text_titlebar_corner.svg): fluid
cubic curves with lush lobes and swept flanks — never plain 90-degree boxes and
never rigid 45-degree chamfers.

Textures are rasterised at TEXEL texels per 640x480 unit with SSxSS coverage
supersampling, composited premultiplied in float64 and saved as straight-alpha
TGA with RGB edge bleed so bilinear filtering never darkens pale curved rims.
Nothing is random, so --check compares exact pixel bytes.
"""

from __future__ import annotations

import argparse
import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageChops, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
TEXTURES = ROOT / "content" / "basepr" / "pak1" / "guis" / "assets" / "hud" / "mp"
MATERIALS = ROOT / "content" / "basepr" / "pak0" / "materials" / "openpr06_mphud.mtr"
MATERIAL_PREFIX = "guis/assets/hud/mp"

TEXEL = 4    # output texels per 640x480 virtual unit
SS = 4       # supersampling factor per output texel (16x virtual units)


# -------------------------------------------------------------------- colours

def rgba(hex_code: str, alpha: float = 1.0) -> tuple[float, float, float, float]:
    h = hex_code.lstrip("#")
    return (int(h[0:2], 16) / 255.0, int(h[2:4], 16) / 255.0, int(h[4:6], 16) / 255.0, alpha)


# ------------------------------------------------------------------- geometry

def cubic_pts(p0, p1, p2, p3, n: int = 28) -> list[tuple[float, float]]:
    pts = []
    for i in range(1, n + 1):
        t = i / n
        u = 1.0 - t
        a, b, c, d = u * u * u, 3.0 * u * u * t, 3.0 * u * t * t, t * t * t
        pts.append((
            a * p0[0] + b * p1[0] + c * p2[0] + d * p3[0],
            a * p0[1] + b * p1[1] + c * p2[1] + d * p3[1],
        ))
    return pts


def rounded_rect_pts(x: float, y: float, w: float, h: float, r: float, n: int = 10) -> list[tuple[float, float]]:
    r = max(0.0, min(r, w * 0.5, h * 0.5))
    x0, y0, x1, y1 = x, y, x + w, y + h
    pts = []
    for cx, cy, a0 in ((x1 - r, y0 + r, -90.0), (x1 - r, y1 - r, 0.0),
                       (x0 + r, y1 - r, 90.0), (x0 + r, y0 + r, 180.0)):
        for i in range(n + 1):
            ang = math.radians(a0 + 90.0 * i / n)
            pts.append((cx + r * math.cos(ang), cy + r * math.sin(ang)))
    return pts


def prey_row_hull_pts(x: float, y: float, w: float, h: float, *,
                      lobe: float = 10.5, sweep: float = 7.2,
                      shoulder_pad: float = 2.6) -> list[tuple[float, float]]:
    """Organic asymmetric Prey textbar silhouette (textbar_corner +
    textbar_invcorner): lush curved top-left shoulder sweeping smoothly inward
    toward the foot on the leading edge, paired with a smooth upper sweep
    expanding outward into a lush bottom-right lobe."""
    x0, y0, x1, y1 = x, y, x + w, y + h
    lb = min(lobe, h * 0.44, w * 0.24)
    sw = min(sweep, w * 0.18)
    sp = min(shoulder_pad, w * 0.08)
    k = 0.56
    pts = [(x0 + lb, y0), (x1 - sw - sp, y0)]
    pts += cubic_pts((x1 - sw - sp, y0), (x1 - sw * 0.22, y0),
                     (x1, y0 + (h - lb) * 0.40), (x1, y1 - lb))
    pts += cubic_pts((x1, y1 - lb), (x1, y1 - lb * (1.0 - k)),
                     (x1 - lb * (1.0 - k), y1), (x1 - lb, y1))
    pts.append((x0 + sw + sp, y1))
    pts += cubic_pts((x0 + sw + sp, y1), (x0 + sw * 0.22, y1),
                     (x0, y1 - (h - lb) * 0.40), (x0, y0 + lb))
    pts += cubic_pts((x0, y0 + lb), (x0, y0 + lb * (1.0 - k)),
                     (x0 + lb * (1.0 - k), y0), (x0 + lb, y0))
    return pts


def prey_button_hull_pts(x: float, y: float, w: float, h: float, *,
                         top_inset: float = 9.0, top_r: float = 5.5,
                         bot_r: float = 10.5) -> list[tuple[float, float]]:
    """Organic symmetric Prey button silhouette (button/corner + invcorner):
    narrower rounded top crown with steeply swept fluid Bezier flanks widening
    gracefully into lush rounded bottom lobes."""
    x0, y0, x1, y1 = x, y, x + w, y + h
    ti = min(top_inset, w * 0.16)
    tr = min(top_r, w * 0.12, h * 0.34)
    br = min(bot_r, h * 0.44, w * 0.22)
    k = 0.56
    pts = [(x0 + ti + tr, y0), (x1 - ti - tr, y0)]
    pts += cubic_pts((x1 - ti - tr, y0), (x1 - ti * 0.35, y0),
                     (x1, y0 + (h - br) * 0.36), (x1, y1 - br))
    pts += cubic_pts((x1, y1 - br), (x1, y1 - br * (1.0 - k)),
                     (x1 - br * (1.0 - k), y1), (x1 - br, y1))
    pts.append((x0 + br, y1))
    pts += cubic_pts((x0 + br, y1), (x0 + br * (1.0 - k), y1),
                     (x0, y1 - br * (1.0 - k)), (x0, y1 - br))
    pts += cubic_pts((x0, y1 - br), (x0, y0 + (h - br) * 0.36),
                     (x0 + ti * 0.35, y0), (x0 + ti + tr, y0))
    return pts


def prey_arch_hull_pts(x: float, y: float, w: float, h: float, *,
                       bot_inset: float = 9.0, bot_r: float = 5.5,
                       top_r: float = 9.0) -> list[tuple[float, float]]:
    """Inverted Prey header-bar arch (text_titlebar_corner): broad rounded top
    shoulders tapering smoothly inward to a slimmer curved foot rail so a
    docked telemetry pod cradles neatly beneath a standings card."""
    pts = prey_button_hull_pts(x, y, w, h, top_inset=bot_inset, top_r=bot_r, bot_r=top_r)
    cy = y + h * 0.5
    return [(px, 2.0 * cy - py) for px, py in reversed(pts)]


def prey_chat_hull_pts(x: float, y: float, w: float, h: float, *,
                       lobe: float = 5.2, sweep: float = 3.8) -> list[tuple[float, float]]:
    """Open-trailing Prey textbar ribbon: curved textbar_corner shoulder on
    the leading edge, straight parallel top/foot rails running right."""
    x0, y0, x1, y1 = x, y, x + w, y + h
    lb = min(lobe, h * 0.44)
    sw = min(sweep, w * 0.16)
    k = 0.56
    pts = [(x0 + lb, y0), (x1, y0), (x1, y1), (x0 + sw + 2.0, y1)]
    pts += cubic_pts((x0 + sw + 2.0, y1), (x0 + sw * 0.22, y1),
                     (x0, y1 - (h - lb) * 0.40), (x0, y0 + lb))
    pts += cubic_pts((x0, y0 + lb), (x0, y0 + lb * (1.0 - k)),
                     (x0 + lb * (1.0 - k), y0), (x0 + lb, y0))
    return pts


def inset_loop(pts: list[tuple[float, float]], amount: float) -> list[tuple[float, float]]:
    """Inward normal offset of a clockwise 2D polygon loop (screen Y-down)."""
    # Deduplicate near-coincident consecutive vertices first.
    clean: list[tuple[float, float]] = []
    for p in pts:
        if not clean or math.hypot(p[0] - clean[-1][0], p[1] - clean[-1][1]) > 1e-4:
            clean.append(p)
    if len(clean) > 1 and math.hypot(clean[0][0] - clean[-1][0], clean[0][1] - clean[-1][1]) <= 1e-4:
        clean.pop()
    n = len(clean)
    # Signed area in Y-down coordinates: positive means clockwise.
    area2 = sum(clean[i][0] * clean[(i + 1) % n][1] - clean[(i + 1) % n][0] * clean[i][1] for i in range(n))
    sign = 1.0 if area2 >= 0.0 else -1.0
    out = []
    for i in range(n):
        prev = clean[(i - 1) % n]
        curr = clean[i]
        nxt = clean[(i + 1) % n]
        e1x, e1y = curr[0] - prev[0], curr[1] - prev[1]
        e2x, e2y = nxt[0] - curr[0], nxt[1] - curr[1]
        l1 = math.hypot(e1x, e1y) or 1.0
        l2 = math.hypot(e2x, e2y) or 1.0
        # Inward normals for clockwise Y-down loop: (-ey, ex) * sign
        n1x, n1y = -e1y / l1 * sign, e1x / l1 * sign
        n2x, n2y = -e2y / l2 * sign, e2x / l2 * sign
        bx, by = n1x + n2x, n1y + n2y
        bl = math.hypot(bx, by)
        if bl < 1e-4:
            nx, ny = n1x, n1y
            scale = amount
        else:
            nx, ny = bx / bl, by / bl
            cos_half = max(0.35, nx * n1x + ny * n1y)
            scale = amount / cos_half
        out.append((curr[0] + nx * scale, curr[1] + ny * scale))
    return out


# ------------------------------------------------------------------ canvas

class Canvas:
    """High-resolution premultiplied float64 canvas in virtual 640x480 units."""

    def __init__(self, wu: float, hu: float, texel: int = TEXEL, ss: int = SS):
        self.wu = wu
        self.hu = hu
        self.texel = texel
        self.ss = ss
        self.scale = texel * ss
        self.out_w = int(round(wu * texel))
        self.out_h = int(round(hu * texel))
        self.w = self.out_w * ss
        self.h = self.out_h * ss
        self.rgb = np.zeros((self.h, self.w, 3), dtype=np.float64)
        self.a = np.zeros((self.h, self.w), dtype=np.float64)

    def _px(self, pts: list[tuple[float, float]]) -> list[tuple[float, float]]:
        s = self.scale
        return [(x * s, y * s) for x, y in pts]

    def _poly_mask(self, pts: list[tuple[float, float]]) -> np.ndarray:
        img = Image.new("1", (self.w, self.h), 0)
        ImageDraw.Draw(img).polygon(self._px(pts), fill=1)
        return np.asarray(img, dtype=bool)

    def _stroke_mask(self, pts: list[tuple[float, float]], width_u: float, closed: bool = True) -> np.ndarray:
        """Uniform anti-aliased stroke mask built from quad segments + round join discs."""
        img = Image.new("1", (self.w, self.h), 0)
        draw = ImageDraw.Draw(img)
        r = max(0.5, width_u * self.scale * 0.5)
        px = self._px(pts)
        count = len(px) if closed else len(px) - 1
        for i in range(count):
            x0, y0 = px[i]
            x1, y1 = px[(i + 1) % len(px)]
            dx, dy = x1 - x0, y1 - y0
            dist = math.hypot(dx, dy)
            if dist > 1e-4:
                nx, ny = -dy / dist * r, dx / dist * r
                draw.polygon([
                    (x0 + nx, y0 + ny), (x1 + nx, y1 + ny),
                    (x1 - nx, y1 - ny), (x0 - nx, y0 - ny),
                ], fill=1)
            draw.ellipse((x0 - r, y0 - r, x0 + r, y0 + r), fill=1)
        if not closed and px:
            x1, y1 = px[-1]
            draw.ellipse((x1 - r, y1 - r, x1 + r, y1 + r), fill=1)
        return np.asarray(img, dtype=bool)

    def over_solid(self, mask: np.ndarray, col: tuple[float, float, float, float]) -> None:
        sa = col[3]
        if sa <= 0.0:
            return
        alpha_m = mask.astype(np.float64) * sa
        inv = 1.0 - alpha_m
        self.rgb = np.array(col[:3], dtype=np.float64) * alpha_m[..., None] + self.rgb * inv[..., None]
        self.a = alpha_m + self.a * inv

    def over_vgrad(self, mask: np.ndarray, y0_u: float, y1_u: float,
                   stops: list[tuple[float, tuple[float, float, float, float]]]) -> None:
        ys = (np.arange(self.h, dtype=np.float64) + 0.5) / self.scale
        t = np.clip((ys - y0_u) / max(1e-6, y1_u - y0_u), 0.0, 1.0)
        grad = self._eval_stops(t, stops)  # (h, 4)
        sa = grad[:, None, 3] * mask
        inv = 1.0 - sa
        self.rgb = grad[:, None, :3] * sa[..., None] + self.rgb * inv[..., None]
        self.a = sa + self.a * inv

    def over_hgrad(self, mask: np.ndarray, x0_u: float, x1_u: float,
                   stops: list[tuple[float, tuple[float, float, float, float]]]) -> None:
        xs = (np.arange(self.w, dtype=np.float64) + 0.5) / self.scale
        t = np.clip((xs - x0_u) / max(1e-6, x1_u - x0_u), 0.0, 1.0)
        grad = self._eval_stops(t, stops)  # (w, 4)
        sa = grad[None, :, 3] * mask
        inv = 1.0 - sa
        self.rgb = grad[None, :, :3] * sa[..., None] + self.rgb * inv[..., None]
        self.a = sa + self.a * inv

    @staticmethod
    def _eval_stops(t: np.ndarray, stops: list[tuple[float, tuple[float, float, float, float]]]) -> np.ndarray:
        out = np.zeros((t.shape[0], 4), dtype=np.float64)
        positions = [s[0] for s in stops]
        colours = np.array([s[1] for s in stops], dtype=np.float64)
        for ch in range(4):
            out[:, ch] = np.interp(t, positions, colours[:, ch])
        return out

    def fill_vgrad(self, pts, y0_u, y1_u, stops):
        self.over_vgrad(self._poly_mask(pts), y0_u, y1_u, stops)

    def fill_hgrad(self, pts, x0_u, x1_u, stops):
        self.over_hgrad(self._poly_mask(pts), x0_u, x1_u, stops)

    def fill_solid(self, pts, col):
        self.over_solid(self._poly_mask(pts), col)

    def stroke_solid(self, pts, width_u: float, col, closed: bool = True):
        self.over_solid(self._stroke_mask(pts, width_u, closed=closed), col)

    def stroke_vgrad(self, pts, width_u: float, y0_u: float, y1_u: float, stops, closed: bool = True):
        self.over_vgrad(self._stroke_mask(pts, width_u, closed=closed), y0_u, y1_u, stops)

    def stroke_hgrad(self, pts, width_u: float, x0_u: float, x1_u: float, stops, closed: bool = True):
        self.over_hgrad(self._stroke_mask(pts, width_u, closed=closed), x0_u, x1_u, stops)

    def add_rivets(self, cx: float, cy: float, count: int = 3, pitch: float = 5.2,
                   scale: float = 1.0) -> None:
        """Prey bottombar-style 3-rivet steel cluster along a foot rail."""
        start = -0.5 * (count - 1) * pitch
        for i in range(count):
            rx = cx + start + i * pitch
            self.fill_solid(rounded_rect_pts(rx - 1.45 * scale, cy - 1.45 * scale,
                                             2.9 * scale, 2.9 * scale, 1.0 * scale),
                            (0.0, 0.0, 0.0, 0.78))
            self.fill_solid(rounded_rect_pts(rx - 0.85 * scale, cy - 0.75 * scale,
                                             1.7 * scale, 1.5 * scale, 0.55 * scale),
                            rgba("#94AECB", 0.90))

    def multiply_h_alpha(self, x0_u: float, x1_u: float, power: float = 1.35) -> None:
        """Multiply premultiplied RGB and alpha by a smooth fade from 1 at x0_u to 0 at x1_u."""
        xs = (np.arange(self.w, dtype=np.float64) + 0.5) / self.scale
        t = np.clip((xs - x0_u) / max(1e-6, x1_u - x0_u), 0.0, 1.0)
        fade = (1.0 - t * t * (3.0 - 2.0 * t)) ** power
        self.rgb *= fade[None, :, None]
        self.a *= fade[None, :]

    def finish(self, crop_u: tuple[float, float, float, float] | None = None) -> Image.Image:
        """Box-filter SSxSS -> output texels, un-premultiply with 8-pass RGB edge bleed."""
        ss = self.ss
        rgb = self.rgb.reshape(self.out_h, ss, self.out_w, ss, 3).mean(axis=(1, 3))
        a = self.a.reshape(self.out_h, ss, self.out_w, ss).mean(axis=(1, 3))
        if crop_u is not None:
            cx0 = int(round(crop_u[0] * self.texel))
            cy0 = int(round(crop_u[1] * self.texel))
            cx1 = int(round(crop_u[2] * self.texel))
            cy1 = int(round(crop_u[3] * self.texel))
            rgb = rgb[cy0:cy1, cx0:cx1]
            a = a[cy0:cy1, cx0:cx1]
        straight = np.where(a[..., None] > 1e-6, rgb / np.maximum(a, 1e-6)[..., None], 0.0)
        # Edge bleed into transparent pixels so bilinear mip filtering never darkens rims.
        known = a > 1e-6
        for _ in range(8):
            total = np.zeros_like(straight)
            count = np.zeros(a.shape, dtype=np.float64)
            for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
                shifted_k = np.roll(known, (dy, dx), axis=(0, 1))
                # Zero out wrap-around borders.
                if dy == 1:
                    shifted_k[0, :] = False
                elif dy == -1:
                    shifted_k[-1, :] = False
                if dx == 1:
                    shifted_k[:, 0] = False
                elif dx == -1:
                    shifted_k[:, -1] = False
                total += np.roll(straight, (dy, dx), axis=(0, 1)) * shifted_k[..., None]
                count += shifted_k
            grow = ~known & (count > 0)
            if not np.any(grow):
                break
            straight[grow] = total[grow] / count[grow][:, None]
            known |= grow
        out = np.dstack([np.clip(straight, 0.0, 1.0), np.clip(a, 0.0, 1.0)])
        return Image.fromarray(np.round(out * 255.0).astype(np.uint8))


def draw_steel_rim(c: Canvas, hull: list[tuple[float, float]], y0: float, y1: float, *,
                   bright: bool = False, key_w: float = 1.8, body_w: float = 1.15,
                   crest_w: float = 0.55, inner_inset: float = 1.15) -> None:
    """Prey sculpted steel-glass rim: dark keyline, mid-steel rail, top-lit
    specular highlight crest, and delicate inner glass bevel."""
    c.stroke_solid(hull, key_w, (0.0, 0.0, 0.0, 0.84))
    if bright:
        c.stroke_vgrad(hull, body_w, y0, y1, [
            (0.0, rgba("#8EACCF", 0.98)),
            (0.55, rgba("#6E8CAE", 0.95)),
            (1.0, rgba("#7B9AB9", 0.96)),
        ])
        c.stroke_vgrad(hull, crest_w, y0, y1, [
            (0.0, rgba("#E4F1FF", 0.96)),
            (0.5, rgba("#B3CBE8", 0.78)),
            (1.0, rgba("#CBE0FA", 0.88)),
        ])
        inner = inset_loop(hull, inner_inset)
        c.stroke_solid(inner, 0.60, rgba("#9EC0E6", 0.44))
    else:
        c.stroke_vgrad(hull, body_w, y0, y1, [
            (0.0, rgba("#6E859E", 0.96)),
            (0.55, rgba("#53677D", 0.92)),
            (1.0, rgba("#5E738B", 0.94)),
        ])
        c.stroke_vgrad(hull, crest_w, y0, y1, [
            (0.0, rgba("#C2D5EE", 0.90)),
            (0.55, rgba("#8AA3C0", 0.68)),
            (1.0, rgba("#A4BBD8", 0.78)),
        ])
        inner = inset_loop(hull, inner_inset)
        c.stroke_solid(inner, 0.55, rgba("#6F86A1", 0.28))


# ----------------------------------------------------------- plate builders

def build_obit_strips(bright: bool) -> dict[str, Image.Image]:
    """3-slice curved Prey textbar HUD strip (17 u tall, 10 u curved ends)."""
    W, H, CAP = 140.0, 17.0, 10.0
    c = Canvas(W, H)
    hull = prey_row_hull_pts(0.95, 0.95, W - 1.9, H - 1.9, lobe=5.6, sweep=4.0, shoulder_pad=2.0)
    if bright:
        c.fill_vgrad(hull, 1.0, H - 1.0, [
            (0.0, rgba("#2A425E", 0.85)),
            (0.45, rgba("#1A2B3F", 0.80)),
            (1.0, rgba("#132030", 0.83)),
        ])
        # Subtle leading rollover glint contained inside CAP so splice is seamless.
        c.fill_hgrad(hull, 1.0, CAP - 0.6, [
            (0.0, rgba("#9BC0EC", 0.34)),
            (0.55, rgba("#7B9EC7", 0.14)),
            (1.0, rgba("#7B9EC7", 0.0)),
        ])
    else:
        c.fill_vgrad(hull, 1.0, H - 1.0, [
            (0.0, rgba("#182534", 0.78)),
            (0.45, rgba("#0C141E", 0.72)),
            (1.0, rgba("#091019", 0.76)),
        ])
        c.fill_hgrad(hull, 1.0, CAP - 0.6, [
            (0.0, rgba("#6F86A1", 0.24)),
            (0.6, rgba("#6F86A1", 0.08)),
            (1.0, rgba("#6F86A1", 0.0)),
        ])
    draw_steel_rim(c, hull, 1.0, H - 1.0, bright=bright, key_w=1.65, body_w=1.05, crest_w=0.50, inner_inset=1.05)

    prefix = "strip_self" if bright else "strip"
    return {
        f"{prefix}_lead": c.finish((0.0, 0.0, CAP, H)),
        f"{prefix}_mid": c.finish((68.0, 0.0, 72.0, H)),
        f"{prefix}_trail": c.finish((W - CAP, 0.0, W, H)),
    }


def build_chat_ribbon() -> dict[str, Image.Image]:
    """3-slice curved Prey leading-shoulder chat ribbon with smooth trailing fade."""
    W, H = 96.0, 15.0
    LEAD, MID, TRAIL = 10.0, 4.0, 24.0
    c = Canvas(W, H)
    hull = prey_chat_hull_pts(0.85, 0.85, W - 0.85, H - 1.7, lobe=4.8, sweep=3.4)
    c.fill_vgrad(hull, 0.9, H - 0.9, [
        (0.0, rgba("#152130", 0.62)),
        (0.5, rgba("#0A111A", 0.56)),
        (1.0, rgba("#080E16", 0.58)),
    ])
    c.fill_hgrad(hull, 0.9, LEAD - 0.6, [
        (0.0, rgba("#7B96B5", 0.24)),
        (0.6, rgba("#6F86A1", 0.08)),
        (1.0, rgba("#6F86A1", 0.0)),
    ])
    # Sculpted curved leading shoulder + subtle horizontal top/foot rails.
    # Draw full hull outline first at hairline weight, then reinforce the curved leading shoulder.
    top_rail = [(0.85 + 4.8, 0.85), (W, 0.85)]
    bot_rail = [(0.85 + 3.4 + 2.0, H - 0.85), (W, H - 0.85)]
    c.stroke_solid(top_rail, 1.25, (0.0, 0.0, 0.0, 0.55), closed=False)
    c.stroke_solid(top_rail, 0.65, rgba("#8FA9C9", 0.52), closed=False)
    c.stroke_solid(bot_rail, 1.15, (0.0, 0.0, 0.0, 0.45), closed=False)
    c.stroke_solid(bot_rail, 0.55, rgba("#647C98", 0.36), closed=False)

    # Leading curved steel shoulder arc fading smoothly into the horizontal rails before LEAD.
    lb, sw = 4.8, 3.4
    x0, y0, y1 = 0.85, 0.85, H - 0.85
    k = 0.56
    shoulder = [(LEAD - 0.8, y1), (x0 + sw + 2.0, y1)]
    shoulder += cubic_pts((x0 + sw + 2.0, y1), (x0 + sw * 0.22, y1),
                          (x0, y1 - (y1 - y0 - lb) * 0.40), (x0, y0 + lb))
    shoulder += cubic_pts((x0, y0 + lb), (x0, y0 + lb * (1.0 - k)),
                          (x0 + lb * (1.0 - k), y0), (x0 + lb, y0))
    shoulder.append((LEAD - 0.8, y0))
    c.stroke_hgrad(shoulder, 1.55, x0, LEAD - 0.6, [
        (0.0, (0.0, 0.0, 0.0, 0.80)),
        (0.55, (0.0, 0.0, 0.0, 0.72)),
        (1.0, (0.0, 0.0, 0.0, 0.0)),
    ], closed=False)
    c.stroke_hgrad(shoulder, 1.0, x0, LEAD - 0.6, [
        (0.0, rgba("#6C84A0", 0.94)),
        (0.55, rgba("#6C84A0", 0.82)),
        (1.0, rgba("#6C84A0", 0.0)),
    ], closed=False)
    c.stroke_hgrad(shoulder, 0.48, x0, LEAD - 0.6, [
        (0.0, rgba("#C2D6F0", 0.90)),
        (0.55, rgba("#C2D6F0", 0.72)),
        (1.0, rgba("#C2D6F0", 0.0)),
    ], closed=False)

    lead_img = c.finish((0.0, 0.0, LEAD, H))
    mid_img = c.finish((24.0, 0.0, 24.0 + MID, H))

    # Build trailing fade slice directly from the clean uniform tail region.
    c.multiply_h_alpha(W - TRAIL, W, power=1.45)
    trail_img = c.finish((W - TRAIL, 0.0, W, H))
    return {"chat_lead": lead_img, "chat_mid": mid_img, "chat_trail": trail_img}


def build_standings_dm(rows: int) -> Image.Image:
    """Organic curved Prey DM standings card (152 u wide, 1..4 rows, portraits inside)."""
    W = 152.0
    ROW_H = 17.0
    PAD_Y = 4.5
    H = PAD_Y * 2.0 + rows * ROW_H
    c = Canvas(W, H)
    hull = prey_row_hull_pts(1.0, 1.0, W - 2.0, H - 2.0,
                             lobe=min(10.5, (H - 2.0) * 0.42),
                             sweep=min(7.2, (H - 2.0) * 0.30),
                             shoulder_pad=2.8)
    c.fill_hgrad(hull, 1.0, W - 1.0, [
        (0.0, rgba("#152232", 0.80)),
        (0.45, rgba("#0C141E", 0.74)),
        (1.0, rgba("#080E16", 0.68)),
    ])
    c.fill_hgrad(hull, 1.0, W * 0.65, [
        (0.0, rgba("#6F86A1", 0.22)),
        (0.5, rgba("#6F86A1", 0.07)),
        (1.0, rgba("#6F86A1", 0.0)),
    ])

    # Subtle internal portrait sockets (x=10..24, 14x14 centered in each 17 u row).
    for r in range(rows):
        py = PAD_Y + r * ROW_H + 1.5
        socket = rounded_rect_pts(10.0, py, 14.0, 14.0, 2.0)
        c.fill_solid(socket, (0.015, 0.025, 0.04, 0.72))
        c.stroke_solid(socket, 0.75, rgba("#7B95B4", 0.52))

    # Tapered horizontal row dividers (never hard full-width grid lines).
    for r in range(1, rows):
        dy = PAD_Y + r * ROW_H
        c.stroke_hgrad([(10.0, dy), (W - 10.0, dy)], 0.65, 10.0, W - 10.0, [
            (0.0, rgba("#8BA4C4", 0.0)),
            (0.14, rgba("#8BA4C4", 0.34)),
            (0.86, rgba("#8BA4C4", 0.34)),
            (1.0, rgba("#8BA4C4", 0.0)),
        ], closed=False)

    # Soft vertical score column separator (x=118).
    c.stroke_vgrad([(118.0, PAD_Y), (118.0, H - PAD_Y)], 0.65, PAD_Y, H - PAD_Y, [
        (0.0, rgba("#8BA4C4", 0.0)),
        (0.18, rgba("#8BA4C4", 0.30)),
        (0.82, rgba("#8BA4C4", 0.30)),
        (1.0, rgba("#8BA4C4", 0.0)),
    ], closed=False)

    draw_steel_rim(c, hull, 1.0, H - 1.0, bright=False, key_w=1.85, body_w=1.20, crest_w=0.58, inner_inset=1.25)
    c.add_rivets(W * 0.5, H - 1.9, count=3, pitch=5.2, scale=0.88)
    return c.finish()


def build_standings_tdm() -> Image.Image:
    """Organic curved Prey Team DM 2-row standings card (152 x 44 u)."""
    W, H = 152.0, 44.0
    PAD_Y = 4.0
    c = Canvas(W, H)
    hull = prey_row_hull_pts(1.0, 1.0, W - 2.0, H - 2.0, lobe=10.5, sweep=7.2, shoulder_pad=2.8)
    c.fill_hgrad(hull, 1.0, W - 1.0, [
        (0.0, rgba("#152232", 0.80)),
        (0.45, rgba("#0C141E", 0.74)),
        (1.0, rgba("#080E16", 0.68)),
    ])
    c.fill_hgrad(hull, 1.0, W * 0.65, [
        (0.0, rgba("#6F86A1", 0.22)),
        (0.5, rgba("#6F86A1", 0.07)),
        (1.0, rgba("#6F86A1", 0.0)),
    ])
    # Center row divider.
    dy = H * 0.5
    c.stroke_hgrad([(10.0, dy), (W - 10.0, dy)], 0.70, 10.0, W - 10.0, [
        (0.0, rgba("#8BA4C4", 0.0)),
        (0.14, rgba("#8BA4C4", 0.38)),
        (0.86, rgba("#8BA4C4", 0.38)),
        (1.0, rgba("#8BA4C4", 0.0)),
    ], closed=False)
    # Score divider at x=116.
    c.stroke_vgrad([(116.0, PAD_Y), (116.0, H - PAD_Y)], 0.65, PAD_Y, H - PAD_Y, [
        (0.0, rgba("#8BA4C4", 0.0)),
        (0.20, rgba("#8BA4C4", 0.32)),
        (0.80, rgba("#8BA4C4", 0.32)),
        (1.0, rgba("#8BA4C4", 0.0)),
    ], closed=False)
    draw_steel_rim(c, hull, 1.0, H - 1.0, bright=False, key_w=1.85, body_w=1.20, crest_w=0.58, inner_inset=1.25)
    c.add_rivets(W * 0.5, H - 1.9, count=3, pitch=5.2, scale=0.88)
    return c.finish()


def build_standings_self() -> Image.Image:
    """Curved Prey rollover highlight plate for the local player's standings row."""
    W, H = 136.0, 15.0
    c = Canvas(W, H)
    hull = prey_row_hull_pts(0.6, 0.6, W - 1.2, H - 1.2, lobe=4.6, sweep=3.2, shoulder_pad=1.6)
    c.fill_hgrad(hull, 0.6, W - 0.6, [
        (0.0, rgba("#8BB0DC", 0.34)),
        (0.5, rgba("#6F8EB3", 0.20)),
        (1.0, rgba("#546579", 0.08)),
    ])
    c.stroke_hgrad(hull, 0.75, 0.6, W - 0.6, [
        (0.0, rgba("#D4E6FF", 0.68)),
        (0.6, rgba("#98B5D8", 0.42)),
        (1.0, rgba("#7B95B4", 0.20)),
    ])
    return c.finish()


def build_standings_team_accent() -> Image.Image:
    """Curved miniature team-colour chevron/pip tinted via matcolor (10 x 14 u)."""
    W, H = 10.0, 14.0
    c = Canvas(W, H)
    hull = prey_row_hull_pts(2.4, 1.4, 4.6, H - 2.8, lobe=2.0, sweep=1.4, shoulder_pad=0.5)
    c.stroke_solid(hull, 1.1, (0.0, 0.0, 0.0, 0.70))
    c.fill_vgrad(hull, 1.4, H - 1.4, [
        (0.0, (1.0, 1.0, 1.0, 0.96)),
        (0.5, (0.88, 0.88, 0.88, 0.90)),
        (1.0, (0.72, 0.72, 0.72, 0.85)),
    ])
    return c.finish()


def build_standings_meta() -> Image.Image:
    """Complementary inverted-arch Prey steel-glass meta pod (152 x 22 u) for
    rank, fraglimit and timer directly beneath the standings card."""
    W, H = 152.0, 22.0
    c = Canvas(W, H)
    hull = prey_arch_hull_pts(1.0, 1.0, W - 2.0, H - 2.0, bot_inset=7.5, bot_r=4.6, top_r=7.0)
    c.fill_vgrad(hull, 1.0, H - 1.0, [
        (0.0, rgba("#162332", 0.80)),
        (0.5, rgba("#0B121C", 0.74)),
        (1.0, rgba("#080E16", 0.76)),
    ])
    c.fill_hgrad(hull, 1.0, W * 0.55, [
        (0.0, rgba("#6F86A1", 0.16)),
        (1.0, rgba("#6F86A1", 0.0)),
    ])
    draw_steel_rim(c, hull, 1.0, H - 1.0, bright=False, key_w=1.75, body_w=1.10, crest_w=0.54, inner_inset=1.15)
    c.add_rivets(W * 0.5, H - 1.85, count=3, pitch=4.8, scale=0.80)
    return c.finish()


def build_banner_vote() -> Image.Image:
    """Symmetric curved Prey button-arch active-vote notification banner (364 x 42 u)."""
    W, H = 364.0, 42.0
    c = Canvas(W, H)
    hull = prey_button_hull_pts(1.2, 1.2, W - 2.4, H - 2.4, top_inset=12.0, top_r=6.5, bot_r=12.0)
    c.fill_vgrad(hull, 1.2, H - 1.2, [
        (0.0, rgba("#182738", 0.84)),
        (0.45, rgba("#0C141E", 0.78)),
        (1.0, rgba("#080E16", 0.82)),
    ])
    c.fill_vgrad(hull, 1.2, 18.0, [
        (0.0, rgba("#7B98BA", 0.20)),
        (1.0, rgba("#6F86A1", 0.0)),
    ])
    # Recessed tally progress bar channel (x=22..342, y=21.5..25.5) with Prey end ticks.
    track = rounded_rect_pts(22.0, 21.5, 320.0, 4.0, 1.8)
    c.fill_solid(track, (0.015, 0.025, 0.045, 0.84))
    c.stroke_solid(track, 0.75, rgba("#6F86A1", 0.55))
    # Subtle Prey bar-end rings flanking the tally track.
    for rx in (16.5, W - 16.5):
        ring = rounded_rect_pts(rx - 2.0, 21.5, 4.0, 4.0, 2.0)
        c.stroke_solid(ring, 0.75, rgba("#9AB1CA", 0.68))

    draw_steel_rim(c, hull, 1.2, H - 1.2, bright=False, key_w=2.0, body_w=1.28, crest_w=0.62, inner_inset=1.35)
    c.add_rivets(W * 0.5, H - 2.0, count=3, pitch=5.6, scale=0.92)
    return c.finish()


def build_banner_state() -> dict[str, Image.Image]:
    """3-slice symmetric curved Prey button-arch state banner (26 u tall, 16 u caps).
    Trail reuses banner_state_lead mirrored via matscalex -1."""
    W, H, CAP = 180.0, 26.0, 16.0
    c = Canvas(W, H)
    hull = prey_button_hull_pts(1.0, 1.0, W - 2.0, H - 2.0, top_inset=8.0, top_r=5.0, bot_r=8.5)
    c.fill_vgrad(hull, 1.0, H - 1.0, [
        (0.0, rgba("#182738", 0.82)),
        (0.5, rgba("#0B131D", 0.76)),
        (1.0, rgba("#080E16", 0.80)),
    ])
    c.fill_vgrad(hull, 1.0, 12.0, [
        (0.0, rgba("#7B98BA", 0.22)),
        (1.0, rgba("#6F86A1", 0.0)),
    ])
    draw_steel_rim(c, hull, 1.0, H - 1.0, bright=False, key_w=1.85, body_w=1.18, crest_w=0.58, inner_inset=1.20)
    return {
        "banner_state_lead": c.finish((0.0, 0.0, CAP, H)),
        "banner_state_mid": c.finish((88.0, 0.0, 92.0, H)),
    }


def build_banner_tall() -> dict[str, Image.Image]:
    """3-slice symmetric curved Prey button-arch tall banner (42 u tall, 22 u caps)
    for taller top notifications (SP quickload keycap prompt and 2-line MP spectator pill).
    Trail reuses banner_tall_lead mirrored via matscalex -1."""
    W, H, CAP = 240.0, 42.0, 22.0
    c = Canvas(W, H)
    hull = prey_button_hull_pts(1.2, 1.2, W - 2.4, H - 2.4, top_inset=12.0, top_r=6.5, bot_r=12.0)
    c.fill_vgrad(hull, 1.2, H - 1.2, [
        (0.0, rgba("#182738", 0.84)),
        (0.45, rgba("#0C141E", 0.78)),
        (1.0, rgba("#080E16", 0.82)),
    ])
    c.fill_vgrad(hull, 1.2, 18.0, [
        (0.0, rgba("#7B98BA", 0.22)),
        (1.0, rgba("#6F86A1", 0.0)),
    ])
    draw_steel_rim(c, hull, 1.2, H - 1.2, bright=False, key_w=2.0, body_w=1.28, crest_w=0.62, inner_inset=1.35)
    return {
        "banner_tall_lead": c.finish((0.0, 0.0, CAP, H)),
        "banner_tall_mid": c.finish((118.0, 0.0, 122.0, H)),
    }


def build_chat_prompt() -> dict[str, Image.Image]:
    """Curved Prey steel-glass quick-chat card & inset input well for mpmsgmode.gui."""
    W, H = 400.0, 44.0
    c = Canvas(W, H)
    hull = prey_row_hull_pts(1.2, 1.2, W - 2.4, H - 2.4, lobe=11.0, sweep=7.5, shoulder_pad=3.0)
    c.fill_hgrad(hull, 1.2, W - 1.2, [
        (0.0, rgba("#152334", 0.90)),
        (0.45, rgba("#0C141F", 0.86)),
        (1.0, rgba("#080E16", 0.82)),
    ])
    c.fill_hgrad(hull, 1.2, W * 0.55, [
        (0.0, rgba("#6F86A1", 0.22)),
        (1.0, rgba("#6F86A1", 0.0)),
    ])
    draw_steel_rim(c, hull, 1.2, H - 1.2, bright=False, key_w=2.0, body_w=1.25, crest_w=0.60, inner_inset=1.30)
    c.add_rivets(W * 0.5, H - 2.0, count=3, pitch=5.6, scale=0.90)
    bg_img = c.finish()

    IW, IH = 380.0, 22.0
    ci = Canvas(IW, IH)
    ihull = prey_row_hull_pts(0.9, 0.9, IW - 1.8, IH - 1.8, lobe=6.0, sweep=4.4, shoulder_pad=2.0)
    ci.fill_vgrad(ihull, 0.9, IH - 0.9, [
        (0.0, rgba("#05090F", 0.94)),
        (1.0, rgba("#0B131E", 0.92)),
    ])
    draw_steel_rim(ci, ihull, 0.9, IH - 0.9, bright=True, key_w=1.55, body_w=0.95, crest_w=0.45, inner_inset=0.95)
    well_img = ci.finish()
    return {"chat_prompt_bg": bg_img, "chat_input_well": well_img}


def build_all() -> dict[str, Image.Image]:
    out: dict[str, Image.Image] = {}
    out.update(build_obit_strips(bright=False))
    out.update(build_obit_strips(bright=True))
    out.update(build_chat_ribbon())
    for rows in range(1, 5):
        out[f"standings_dm_{rows}"] = build_standings_dm(rows)
    out["standings_tdm"] = build_standings_tdm()
    out["standings_self"] = build_standings_self()
    out["standings_team_accent"] = build_standings_team_accent()
    out["standings_meta"] = build_standings_meta()
    out["banner_vote"] = build_banner_vote()
    out.update(build_banner_state())
    out.update(build_banner_tall())
    out.update(build_chat_prompt())
    return out


def material_text(names: list[str]) -> str:
    lines = [
        "// Curved Prey steel-glass HUD plates for MultiPrey (obituaries, top-right",
        "// mini scoreboard, HUD chat ribbons, vote/state banners and quick-chat).",
        "// Written by tools/ui/mp_hud_plates.py.",
        "",
    ]
    for name in names:
        lines += [
            f"{MATERIAL_PREFIX}/{name} {{",
            "\tnoshadows",
            "\tsort gui",
            "\t{",
            "\t\tblend blend",
            f"\t\tmap {MATERIAL_PREFIX}/{name}.tga",
            "\t\tclamp",
            "\t\tnopicmip",
            "\t\thighquality",
            "\t\tcolored",
            "\t}",
            "}",
            "",
        ]
    return "\n".join(lines)


def write_preview(path: Path, images: dict[str, Image.Image]) -> None:
    """Assemble every generated plate over a split dark/light preview canvas."""
    pad = 24
    col_w = 820
    canvas_w = col_w * 2 + pad * 3
    canvas_h = 1120
    bg = Image.new("RGBA", (canvas_w, canvas_h), (26, 32, 42, 255))
    draw = ImageDraw.Draw(bg)
    # Right half lighter slate so both dark and bright backgrounds test contrast.
    draw.rectangle((canvas_w // 2, 0, canvas_w, canvas_h), fill=(116, 128, 146, 255))

    def paste_assembled(x: int, y: int, img: Image.Image, label: str):
        bg.alpha_composite(img, (x, y))
        draw.text((x, y - 14), label, fill=(235, 244, 255, 255))

    # Left column: 3-slice assemblies and banners.
    y = 32
    for title, prefix in (("Obituary Normal (assembled)", "strip"), ("Obituary Self (assembled)", "strip_self")):
        lead, mid, trail = images[f"{prefix}_lead"], images[f"{prefix}_mid"], images[f"{prefix}_trail"]
        mw = 420
        assembled = Image.new("RGBA", (lead.width + mw + trail.width, lead.height), (0, 0, 0, 0))
        assembled.alpha_composite(lead, (0, 0))
        assembled.alpha_composite(mid.resize((mw, mid.height), Image.Resampling.BILINEAR), (lead.width, 0))
        assembled.alpha_composite(trail, (lead.width + mw, 0))
        paste_assembled(pad, y, assembled, title)
        y += assembled.height + 34

    cl, cm, ct = images["chat_lead"], images["chat_mid"], images["chat_trail"]
    chat_w = 380
    chat_row = Image.new("RGBA", (cl.width + chat_w + ct.width, cl.height), (0, 0, 0, 0))
    chat_row.alpha_composite(cl, (0, 0))
    chat_row.alpha_composite(cm.resize((chat_w, cm.height), Image.Resampling.BILINEAR), (cl.width, 0))
    chat_row.alpha_composite(ct, (cl.width + chat_w, 0))
    paste_assembled(pad, y, chat_row, "Chat Ribbon (assembled)")
    y += chat_row.height + 34

    sl, sm = images["banner_state_lead"], images["banner_state_mid"]
    st_w = 360
    st = Image.new("RGBA", (sl.width * 2 + st_w, sl.height), (0, 0, 0, 0))
    st.alpha_composite(sl, (0, 0))
    st.alpha_composite(sm.resize((st_w, sm.height), Image.Resampling.BILINEAR), (sl.width, 0))
    st.alpha_composite(sl.transpose(Image.Transpose.FLIP_LEFT_RIGHT), (sl.width + st_w, 0))
    paste_assembled(pad, y, st, "GameState Banner (assembled)")
    y += st.height + 34

    bv = images["banner_vote"].resize((728, 84), Image.Resampling.LANCZOS)
    paste_assembled(pad, y, bv, "Vote Banner (0.5x)")
    y += bv.height + 34

    cp = images["chat_prompt_bg"].resize((600, 66), Image.Resampling.LANCZOS)
    cw = images["chat_input_well"].resize((570, 33), Image.Resampling.LANCZOS)
    cp.alpha_composite(cw, (15, 16))
    paste_assembled(pad, y, cp, "Quick-Chat Prompt + Well (0.375x)")

    # Right column: DM 4-row + Meta, TDM + Meta.
    rx = canvas_w // 2 + pad
    ry = 32
    dm4 = images["standings_dm_4"].copy()
    dm4.alpha_composite(images["standings_self"], (28, 22))
    paste_assembled(rx, ry, dm4, "DM 4-Row Standings + Self Highlight")
    ry += dm4.height + 16
    paste_assembled(rx, ry, images["standings_meta"], "Meta Pod")
    ry += images["standings_meta"].height + 42

    tdm = images["standings_tdm"].copy()
    tdm.alpha_composite(images["standings_self"], (28, 20))
    paste_assembled(rx, ry, tdm, "Team DM Standings + Self Highlight")
    ry += tdm.height + 42

    paste_assembled(rx, ry, images["standings_dm_2"], "DM 2-Row Standings")
    path.parent.mkdir(parents=True, exist_ok=True)
    bg.save(path)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="exit 1 if any texture or material is stale")
    parser.add_argument("--preview", type=Path, help="write a contact sheet PNG for visual review")
    args = parser.parse_args()

    images = build_all()
    if args.preview:
        write_preview(args.preview, images)
        print(f"wrote preview {args.preview}")
        return 0

    mtr = material_text(list(images.keys()))
    stale = 0
    for name, img in images.items():
        path = TEXTURES / f"{name}.tga"
        if args.check:
            if not path.exists():
                print(f"missing: {path.relative_to(ROOT)}")
                stale += 1
                continue
            with Image.open(path) as current:
                current = current.convert("RGBA")
                if current.size != img.size or ImageChops.difference(current, img).getbbox():
                    print(f"stale: {path.relative_to(ROOT)}")
                    stale += 1
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            img.save(path)
            print(f"wrote {path.relative_to(ROOT)}")

    if args.check:
        if not MATERIALS.exists() or MATERIALS.read_text(encoding="utf-8") != mtr:
            print(f"stale: {MATERIALS.relative_to(ROOT)}")
            stale += 1
    else:
        MATERIALS.parent.mkdir(parents=True, exist_ok=True)
        MATERIALS.write_text(mtr, encoding="utf-8", newline="\n")
        print(f"wrote {MATERIALS.relative_to(ROOT)}")

    return 1 if stale else 0


if __name__ == "__main__":
    sys.exit(main())
