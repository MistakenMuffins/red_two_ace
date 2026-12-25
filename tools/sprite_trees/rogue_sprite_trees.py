#!/usr/bin/env python3
"""
Rogue Sprite Trees - 2D sprite (billboard / cross-card) tree generator for Red Two.

Every tree is grown as a small 3D point cloud (trunk, branch whorls, needle or leaf
clumps), lit with a sun + ambient + crown occlusion, and rendered side-on into an
RGBA sprite. Because the tree is 3D, one tree can be rendered from 2 or 4 angles
and the views put on crossed cards that agree with each other.

All art is generated from scratch (no game or third-party pixels), so the output is
ours to ship in mods.

Needs: Python 3.9+, numpy, Pillow.   (pip install numpy pillow)

Examples:
  python rogue_sprite_trees.py --preset redwood --count 8 --out out\\redwood
  python rogue_sprite_trees.py --preset pine --count 6 --views 2 --cell 128x512 --out out\\pine
  python rogue_sprite_trees.py --all --out out          (every preset + forest previews)
  python rogue_sprite_trees.py --preset redwood --count 8 --preview forest.png

Output folder per preset:
  <preset>_atlas.png          all variants x views in one power-of-two atlas
  <preset>_atlas.json         uv rects, world size in metres, pivot, preset settings
  <preset>_NN.png             one variant, views side by side
  <preset>_NN.glb             crossed-card model of that variant (alpha MASK, double sided),
                              usable today as a placed custom .glb model
"""
import argparse
import json
import math
import os
import struct
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

# --------------------------------------------------------------------------------------
# Presets. Heights in metres (1 unit = 1 m in Red Two).
# --------------------------------------------------------------------------------------
PRESETS = {
    # Tall Endor-style redwood: long bare trunk, sparse ragged drooping tiers, trunk shows
    # through gaps near the top, narrow spire.
    "redwood": dict(
        kind="conifer", height=(60, 95), trunk_radius=1.6, bare=(0.30, 0.42),
        crown_width=0.085, profile="column", whorl_step=1.55, branches=(3, 6),
        branch_up=0.10, droop=0.55, gap=0.22, clump=(1.8, 3.0), clump_flat=0.75,
        density=1.0, needle=0.55, spire=0.10,
        bark=((86, 54, 40), (28, 18, 14)), broken_top=0.25,
        leaf=((10, 15, 9), (26, 35, 19), (50, 62, 32), (88, 96, 52)),
        cell=(0, 512),
    ),
    # Endor: Rebel Strike-style forest tree for far sprites: full-height trunk, wide flat
    # drooping frond tiers starting low, sparse (lots of see-through), no round crown.
    # Use with --views 16 --alpha cutout --crown-cut 0.85 for RS-style impostors.
    "endor": dict(
        kind="conifer", height=(70, 110), trunk_radius=1.7, bare=(0.12, 0.25),
        crown_width=0.075, profile="column", whorl_step=2.6, branches=(3, 5),
        branch_up=0.05, droop=0.35, gap=0.3, clump=(1.6, 2.6), clump_flat=0.35,
        density=0.55, needle=0.7, spire=0.0,
        bark=((96, 74, 58), (34, 26, 20)),
        leaf=((16, 20, 12), (40, 48, 28), (74, 84, 50), (118, 126, 78)),
        cell=(0, 512),
    ),
    # Pine: shorter, conical, denser, bluer green.
    "pine": dict(
        kind="conifer", height=(24, 34), trunk_radius=0.55, bare=(0.12, 0.22),
        crown_width=0.24, profile="cone", whorl_step=0.75, branches=(4, 7),
        branch_up=0.05, droop=0.35, gap=0.08, clump=(0.9, 1.5), clump_flat=0.6,
        density=1.1, needle=0.28, spire=0.06,
        bark=((104, 72, 50), (44, 30, 22)),
        leaf=((12, 22, 16), (28, 46, 32), (54, 78, 50), (92, 118, 74)),
        cell=(0, 256),
    ),
    # Fir: dense full cone down to the ground (Hoth-edge / mountain style).
    "fir": dict(
        kind="conifer", height=(18, 28), trunk_radius=0.45, bare=(0.02, 0.06),
        crown_width=0.30, profile="cone", whorl_step=0.55, branches=(5, 8),
        branch_up=0.0, droop=0.45, gap=0.03, clump=(0.8, 1.3), clump_flat=0.65,
        density=1.25, needle=0.25, spire=0.05,
        bark=((90, 62, 44), (40, 28, 20)),
        leaf=((10, 20, 14), (24, 42, 28), (46, 70, 44), (84, 108, 66)),
        cell=(0, 256),
    ),
    # Jungle: Yavin-style broadleaf, tall bare trunk with a round clumpy crown.
    "jungle": dict(
        kind="broadleaf", height=(40, 60), trunk_radius=1.1, bare=(0.45, 0.6),
        crown_width=0.26, profile="round", whorl_step=2.2, branches=(3, 5),
        branch_up=0.55, droop=0.15, gap=0.05, clump=(3.0, 4.8), clump_flat=0.75,
        density=1.0, needle=0.7, spire=0.0,
        bark=((128, 116, 96), (58, 52, 44)),
        leaf=((16, 26, 12), (40, 58, 24), (78, 98, 40), (128, 140, 70)),
        cell=(0, 512),
    ),
    # Dead: bare snag with broken branches.
    "dead": dict(
        kind="dead", height=(22, 40), trunk_radius=0.8, bare=(0.25, 0.4),
        crown_width=0.22, profile="cone", whorl_step=1.4, branches=(2, 4),
        branch_up=0.2, droop=0.25, gap=0.35, clump=(0, 0), clump_flat=0.5,
        density=0.0, needle=0.0, spire=0.0,
        bark=((112, 100, 88), (46, 40, 36)),
        leaf=((0, 0, 0),) * 4,
        cell=(0, 256),
    ),
    # Bush: low round shrub for forest floor / edges.
    "bush": dict(
        kind="broadleaf", height=(3, 5), trunk_radius=0.15, bare=(0.0, 0.05),
        crown_width=0.55, profile="round", whorl_step=0.35, branches=(4, 6),
        branch_up=0.6, droop=0.1, gap=0.0, clump=(0.6, 1.0), clump_flat=0.8,
        density=1.0, needle=0.12, spire=0.0,
        bark=((80, 64, 48), (36, 28, 22)),
        leaf=((14, 24, 12), (36, 54, 24), (70, 90, 40), (116, 130, 66)),
        cell=(0, 128),
    ),
}

SUPERSAMPLE = 3
ALPHA_CUTOFF = 0.3  # .glb alphaMode MASK cut-off (Red Two: alpha test, pixels at or under it are not drawn)
# Set from the command line: crown_cut (0 = keep the crown, else cut the tree at this
# fraction of its height so a canopy layer can be the roof, like Rebel Strike's Endor),
# bright (colour multiplier: 1 = dark finished look, ~2 = light base for the game to tint).
OPTS = dict(crown_cut=0.0, bright=1.0)
SUN = np.array([-0.55, 0.65, 0.52])  # x right, y up, z toward the viewer
SUN = SUN / np.linalg.norm(SUN)


def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0.0, 1.0)
    return t * t * (3 - 2 * t)


def crown_profile(kind, t):
    """Relative branch length (0..1) at crown position t (0 = crown base, 1 = top)."""
    t = np.clip(t, 0.0, 1.0)
    if kind == "cone":
        return (1.0 - t) ** 0.95 * 0.95 + 0.05
    if kind == "column":
        # Redwood: grows in from the crown base, long even column, narrowing to a spire.
        return (0.55 + 0.45 * smoothstep(0.0, 0.18, t)) * (1.0 - t) ** 0.55
    if kind == "round":
        return np.sqrt(np.clip(1.0 - (2 * t - 0.85) ** 2, 0.0, 1.0)) * 0.9 + 0.1
    return 1.0 - t


# --------------------------------------------------------------------------------------
# Tree growth: returns a list of primitive arrays in tree space (x, y up, z).
# --------------------------------------------------------------------------------------
STYLES = ("normal", "long", "dense", "bare")


def apply_style(p, style):
    """Per-tree variety inside one preset.
    long  = long hanging fronds / leaves, branches reach further and droop more
    dense = covered in foliage: no gaps, foliage starts lower, more clumps
    bare  = same tree with no foliage at all (branches only)"""
    if p["kind"] == "dead" or style == "normal":
        return
    if style == "long":
        p["needle"] *= 3.2
        p["droop"] *= 2.0
        p["clump"] = (p["clump"][0] * 1.35, p["clump"][1] * 1.6)
        p["clump_flat"] *= 0.8
        p["crown_width"] *= 1.2
        p["gap"] *= 0.8
    elif style == "dense":
        p["gap"] = 0.0
        p["density"] *= 1.7
        p["whorl_step"] *= 0.65
        p["bare"] = (p["bare"][0] * 0.45, p["bare"][1] * 0.45)
        p["clump"] = (p["clump"][0] * 1.2, p["clump"][1] * 1.25)
        p["clump_flat"] = min(1.0, p["clump_flat"] * 1.3)
        p["broken_top"] = 0.0
    elif style == "bare":
        p["kind"] = "dead"
        p["density"] = 0.0
        p["spire"] = 0.0
        p["broken_top"] = 0.6
        p["gap"] = max(p["gap"], 0.25)


def style_for(i, count, styles):
    """styles: 'mix' (default) = normal/long/dense in turn with exactly one bare tree at the
    end of a set of 3 or more; or a comma list cycled over the variants."""
    if styles == "mix":
        if count >= 3 and i == count - 1:
            return "bare"
        return ("normal", "long", "dense")[i % 3]
    lst = [x.strip() for x in styles.split(",") if x.strip()]
    return lst[i % len(lst)]


class Tree:
    def __init__(self, preset, seed, style="normal"):
        self.p = dict(PRESETS[preset])
        self.name = preset
        self.seed = seed
        self.style = style
        self.rng = np.random.default_rng(seed)
        r = self.rng
        p = self.p
        apply_style(p, style)
        self.H = r.uniform(*p["height"])
        self.bare = r.uniform(*p["bare"])
        self.R = p["trunk_radius"] * (self.H / np.mean(p["height"])) ** 0.8
        self.crownW = p["crown_width"] * self.H  # max branch length
        self.lean = r.normal(0, 0.012, 2)
        # Broken top (old redwoods): bare trunk stub pokes out above the last foliage.
        self.broken = r.random() < p.get("broken_top", 0.0)
        self.top = self.H * (r.uniform(0.93, 0.97) if self.broken else 1.0)
        # Trunk drawn up to here (broken: a short stub above the last foliage).
        self.trunk_top = self.H * (1.0 if self.broken else 0.96)  # slight trunk lean (x, z per metre of height)
        self.grow()
        cut = OPTS.get("crown_cut", 0.0)
        if cut and cut < 1.0:
            ycut = cut * self.H
            if len(self.pads):
                self.pads = self.pads[self.pads[:, 1] + self.pads[:, 4] * 0.5 < ycut]
            if len(self.wood):
                self.wood = self.wood[np.maximum(self.wood[:, 1], self.wood[:, 4]) < ycut]
            self.trunk_top = min(self.trunk_top, ycut)

    def trunk_at(self, y):
        """Trunk centre (x, z) and radius at height y."""
        y = np.asarray(y, dtype=float)
        x = self.lean[0] * y + 0.25 * self.R * np.sin(y * 0.11 + self.seed)
        z = self.lean[1] * y + 0.25 * self.R * np.cos(y * 0.09 + self.seed * 1.7)
        t = y / self.H
        rad = self.R * (1.0 - 0.85 * t) * (1.0 + 0.45 * np.exp(-y / (0.03 * self.H)))
        return x, z, rad

    def grow(self):
        p, r = self.p, self.rng
        H = self.H
        y0 = self.bare * H
        wood = []  # (x0,y0,z0,x1,y1,z1,width_m)
        pads = []  # clump centres + radii: (cx, cy, cz, rx, ry, rz, t, crownR)
        y = y0
        while y < self.top * (1.0 - p["spire"] * 0.5):
            t = (y - y0) / max(1e-3, self.top - y0)
            if r.random() < p["gap"] * (0.6 + 0.8 * t):
                y += p["whorl_step"] * r.uniform(0.6, 1.4)
                continue
            Lrel = crown_profile(p["profile"], t)
            n = r.integers(p["branches"][0], p["branches"][1] + 1)
            base_az = r.uniform(0, 2 * math.pi)
            tx, tz, trad = self.trunk_at(y)
            for b in range(n):
                az = base_az + 2 * math.pi * b / n + r.normal(0, 0.35)
                L = self.crownW * Lrel * r.uniform(0.45, 1.25)
                if L < 0.3:
                    continue
                d = np.array([math.cos(az), 0.0, math.sin(az)])
                up = p["branch_up"] * r.uniform(0.5, 1.5)
                droop = p["droop"] * r.uniform(0.6, 1.4)
                segs = 5
                prev = np.array([tx, y, tz])
                for s in range(1, segs + 1):
                    u = s / segs
                    pt = np.array([tx, y, tz]) + d * (u * L)
                    pt[1] += (up * u - droop * u * u) * L
                    w = max(0.08, trad * 0.35 * (1 - u))
                    wood.append((*prev, *pt, w))
                    prev = pt
                if p["kind"] == "dead":
                    continue
                # Foliage clumps along the outer part of the branch.
                k = max(1, int(L / (np.mean(p["clump"]) * 0.7)) + 1)
                for c in range(k):
                    u = r.uniform(0.08, 1.0) if c else r.uniform(0.85, 1.0)
                    pt = np.array([tx, y, tz]) + d * (u * L)
                    pt[1] += (up * u - droop * u * u) * L
                    pt += r.normal(0, 0.3, 3) * np.mean(p["clump"])
                    rc = r.uniform(*p["clump"]) * (0.55 + 0.45 * min(1.0, L / (self.crownW * 0.6)))
                    pads.append((*pt, rc * 1.1, rc * p["clump_flat"], rc * 1.1, t, max(L, 0.5)))
            y += p["whorl_step"] * r.uniform(0.5, 1.5)

        # Spire: small stacked tufts above the last whorl.
        if p["spire"] > 0 and p["kind"] == "conifer" and not self.broken:
            ys = np.linspace(H * (1 - p["spire"]), H, 6)
            for i, yy in enumerate(ys):
                tx, tz, _ = self.trunk_at(yy)
                rc = np.mean(p["clump"]) * (0.75 - 0.1 * i)
                pads.append((tx, yy, tz, rc * 0.8, rc * 0.7, rc * 0.8, 1.0, rc))

        # Jungle/bush: put extra clumps on the crown shell so the top reads round.
        if p["kind"] == "broadleaf":
            m = int(40 * (self.crownW / 10) + 30)
            for _ in range(m):
                t = r.uniform(0.15, 1.0)
                yy = y0 + t * (H - y0)
                Lrel = crown_profile(p["profile"], t)
                az = r.uniform(0, 2 * math.pi)
                rr = self.crownW * Lrel * r.uniform(0.55, 1.0)
                tx, tz, _ = self.trunk_at(yy)
                rc = r.uniform(*p["clump"])
                pads.append((tx + rr * math.cos(az), yy, tz + rr * math.sin(az),
                             rc, rc * p["clump_flat"], rc, t, max(rr, 0.5)))

        self.wood = np.array(wood, dtype=float) if wood else np.zeros((0, 7))
        self.pads = np.array(pads, dtype=float) if pads else np.zeros((0, 8))
        self.y0 = y0

    # ----------------------------------------------------------------------------------
    def primitives(self, view_az, px_per_m):
        """Build drawable strokes for one view. Returns arrays sorted far -> near.

        Each stroke: x0,y0,x1,y1 (metres, view plane), z (toward viewer), width_px, r,g,b
        """
        p, H = self.p, self.H
        r = np.random.default_rng(self.seed * 7919 + int(view_az * 1000) + 1)
        ca, sa = math.cos(view_az), math.sin(view_az)

        def rot(x, z):
            return x * ca + z * sa, -x * sa + z * ca

        out = []

        # --- Trunk: vertical bark strokes over the visible half cylinder.
        ys = np.arange(0.0, self.trunk_top, 0.35 / max(0.5, px_per_m / 6.0))
        nth = 13
        band = r.uniform(0.8, 1.1, 64)  # vertical bark ridges (same across heights)
        for yy in ys:
            tx, tz, rad = self.trunk_at(yy)
            vx, vz = rot(tx, tz)
            th = np.linspace(-1.35, 1.35, nth) + r.normal(0, 0.06, nth)
            sx = vx + rad * np.sin(th)
            sz = vz + rad * np.cos(th)
            nx, nz = np.sin(th), np.cos(th)
            lam = np.clip(nx * SUN[0] + nz * SUN[2], 0, 1)
            fib = r.uniform(0.85, 1.1, nth) * band[(np.arange(nth) * 5 + int(view_az * 10)) % 64]
            light = (0.32 + 0.8 * lam) * fib
            # Lower trunk under the crown is shadowed.
            if yy > self.y0 * 0.6:
                light *= 0.8
            if yy > self.y0 and yy < self.top:
                light *= 0.6  # inside the crown: in shade
            light = np.clip(light, 0, 1.3)
            seg = 0.35 / max(0.5, px_per_m / 6.0) * 1.3
            for i in range(nth):
                c = _lerp3(p["bark"][1], p["bark"][0], min(1.0, light[i]))
                if light[i] > 1.0:
                    c = tuple(min(255, int(ch * light[i])) for ch in c)
                out.append((sx[i], yy, sx[i] + r.normal(0, 0.03), yy + seg, sz[i],
                            max(1.0, rad * 2 * px_per_m / nth * 2.4), *c))

        # --- Branch wood.
        for w in self.wood:
            x0, z0 = rot(w[0], w[2])
            x1, z1 = rot(w[3], w[5])
            if p["kind"] == "dead":
                c = _lerp3(p["bark"][1], p["bark"][0], 0.9 * r.uniform(0.6, 1.0))
                wpx = max(1.0, w[6] * 2 * px_per_m)
            else:
                c = _lerp3(p["bark"][1], p["bark"][0], 0.3 * r.uniform(0.5, 1.0))
                wpx = max(0.6, w[6] * 1.2 * px_per_m)
            out.append((x0, w[1], x1, w[4], (z0 + z1) * 0.5, wpx, *c))

        prims = np.array(out, dtype=float) if out else np.zeros((0, 9))

        # --- Foliage (vectorised).
        if len(self.pads) and p["density"] > 0:
            leaf = self._foliage(r, rot, px_per_m)
            prims = np.concatenate([prims, leaf], axis=0)

        order = np.argsort(prims[:, 4])
        return prims[order]

    def _foliage(self, r, rot, px_per_m):
        p = self.p
        pads = self.pads
        # Needles per pad ~ projected area in px.
        area_px = math.pi * pads[:, 3] * pads[:, 4] * px_per_m * px_per_m
        needle_px = max(1.5, p["needle"] * px_per_m)
        per = np.clip(area_px / (needle_px * 1.1) * p["density"], 12, 2500).astype(int)
        idx = np.repeat(np.arange(len(pads)), per)
        n = len(idx)
        P = pads[idx]
        # Point inside the ellipsoid, biased toward the shell (foliage lives outside).
        u = r.normal(size=(n, 3))
        u /= np.linalg.norm(u, axis=1, keepdims=True) + 1e-9
        rad = r.random(n) ** 0.33
        off = u * rad[:, None]
        pos = P[:, 0:3] + off * P[:, 3:6]
        # Shading normal: blend of pad shell normal and crown-axis outward direction.
        tx, tz, _ = self.trunk_at(pos[:, 1])
        outw = np.stack([pos[:, 0] - tx, np.zeros(n), pos[:, 2] - tz], axis=1)
        outw /= np.linalg.norm(outw, axis=1, keepdims=True) + 1e-6
        nrm = off * 0.65 + outw * 0.45 + np.array([0, 0.35, 0])
        nrm /= np.linalg.norm(nrm, axis=1, keepdims=True) + 1e-6
        # Rotate into the view.
        vx, vz = rot(pos[:, 0], pos[:, 2])
        nx, nz = rot(nrm[:, 0], nrm[:, 2])
        ny = nrm[:, 1]
        lam = np.clip(nx * SUN[0] + ny * SUN[1] + nz * SUN[2], 0, 1)
        # Occlusion: deep inside the pad and the crown is darker; lower crown darker.
        dist_axis = np.hypot(pos[:, 0] - tx, pos[:, 2] - tz)
        crown_occ = np.clip(dist_axis / np.maximum(P[:, 7], 0.5), 0.0, 1.0) ** 0.6
        pad_occ = rad ** 1.4
        height_occ = 0.6 + 0.4 * np.clip(P[:, 6], 0, 1)
        back = np.clip(0.55 + 0.45 * (nz * 0.5 + 0.5), 0, 1)
        light = (0.12 + 0.95 * lam) * (0.35 + 0.65 * pad_occ) * (0.45 + 0.55 * crown_occ)
        light *= height_occ * back
        light *= r.uniform(0.55, 1.4, n)
        light = np.clip(light, 0.0, 1.05)
        # Palette ramp: deep shadow -> mid -> light -> tip highlight.
        pal = np.array(p["leaf"], dtype=float)
        x = light * 3.0
        i0 = np.clip(x.astype(int), 0, 2)
        f = (x - i0)[:, None]
        col = pal[i0] * (1 - f) + pal[i0 + 1] * f
        # Per-pad hue drift (some pads browner, some bluer), like photo foliage.
        drift = r.normal(0, 1, (len(pads), 3)) * np.array([7, 5, 4])
        col += drift[idx]
        col = np.clip(col, 0, 255)
        # Stroke direction.
        if p["kind"] == "conifer":
            # Needle sprays hang down and outward.
            ang = np.arctan2(-0.9 + r.normal(0, 0.45, n), np.sign(vx - rot(tx, tz)[0] + 1e-6) * r.uniform(0.2, 1.0, n))
            ln = p["needle"] * r.uniform(0.6, 1.4, n)
            width = np.full(n, 0.6)
        else:
            ang = r.uniform(0, 2 * math.pi, n)
            ln = p["needle"] * r.uniform(0.3, 0.7, n)
            width = np.full(n, max(1.5, p["needle"] * px_per_m * 0.8))
        dx = np.cos(ang) * ln
        dy = np.sin(ang) * ln
        y = pos[:, 1]
        return np.stack([vx - dx * 0.5, y - dy * 0.5, vx + dx * 0.5, y + dy * 0.5, vz, width,
                         col[:, 0], col[:, 1], col[:, 2]], axis=1)

    def top_y(self):
        """Highest point of the tree (foliage can sit above the trunk top)."""
        t = self.trunk_top
        if len(self.pads):
            t = max(t, float((self.pads[:, 1] + self.pads[:, 4]).max()))
        if len(self.wood):
            t = max(t, float(self.wood[:, 4].max()))
        return t * 1.02

    def extent(self):
        """Max horizontal reach from the trunk axis (for card width)."""
        w = 0.0
        if len(self.pads):
            tx, tz, _ = self.trunk_at(self.pads[:, 1])
            d = np.hypot(self.pads[:, 0] - tx, self.pads[:, 2] - tz) + self.pads[:, 3]
            w = max(w, float(d.max()))
        if len(self.wood):
            tx, tz, _ = self.trunk_at(self.wood[:, 4])
            d = np.hypot(self.wood[:, 3] - tx, self.wood[:, 5] - tz)
            w = max(w, float(d.max()))
        return max(w, self.R * 2) * 1.04


def _lerp3(a, b, t):
    t = float(np.clip(t, 0, 1))
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


# --------------------------------------------------------------------------------------
# Rendering
# --------------------------------------------------------------------------------------
def render_view(tree, view_az, cell_w, cell_h, half_width_m, height_m):
    ss = SUPERSAMPLE
    W, Hh = cell_w * ss, cell_h * ss
    px_per_m_final = min(cell_h / height_m, cell_w / (2 * half_width_m))
    s = px_per_m_final * ss
    prims = tree.primitives(view_az, px_per_m_final)
    img = Image.new("RGBA", (W, Hh), (0, 0, 0, 0))
    dr = ImageDraw.Draw(img)
    cx = W * 0.5
    base = Hh - 1
    X0 = cx + prims[:, 0] * s
    Y0 = base - prims[:, 1] * s
    X1 = cx + prims[:, 2] * s
    Y1 = base - prims[:, 3] * s
    Wd = np.maximum(1, np.round(prims[:, 5] * ss)).astype(int)
    C = np.clip(prims[:, 6:9] * OPTS.get("bright", 1.0), 0, 255).astype(int)
    for i in range(len(prims)):
        dr.line([(X0[i], Y0[i]), (X1[i], Y1[i])], fill=(C[i, 0], C[i, 1], C[i, 2], 255), width=int(Wd[i]))
    return downsample(img, ss), px_per_m_final


def downsample(img, ss):
    a = np.asarray(img, dtype=np.float32) / 255.0
    h, w = a.shape[0] // ss, a.shape[1] // ss
    a = a[: h * ss, : w * ss].reshape(h, ss, w, ss, 4)
    alpha = a[..., 3]
    rgb = a[..., :3] * alpha[..., None]
    alpha = alpha.mean(axis=(1, 3))
    rgb = rgb.sum(axis=(1, 3)) / np.maximum(alpha[..., None] * ss * ss, 1e-6)
    out = np.concatenate([rgb, alpha[..., None]], axis=2)
    return Image.fromarray(np.clip(out * 255 + 0.5, 0, 255).astype(np.uint8), "RGBA")


def finish_alpha(img, mode):
    """mode 'soft' keeps coverage alpha, 'cutout' snaps to 0/255 (GX alpha test style).
    Colour is bled into transparent pixels so mipmaps don't get dark halos."""
    a = np.asarray(img, dtype=np.float32)
    alpha = a[..., 3] / 255.0
    if mode == "cutout":
        alpha = (alpha >= 0.45).astype(np.float32)
    rgb = a[..., :3].copy()
    known = alpha > 0.02
    # Bleed: repeated 3x3 average of known colours into unknown pixels.
    acc = rgb * known[..., None]
    k = known.astype(np.float32)
    for _ in range(12):
        if k.all():
            break
        pa = np.pad(acc, ((1, 1), (1, 1), (0, 0)))
        pk = np.pad(k, 1)
        sa = sum(pa[1 + dy: pa.shape[0] - 1 + dy, 1 + dx: pa.shape[1] - 1 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1))
        sk = sum(pk[1 + dy: pk.shape[0] - 1 + dy, 1 + dx: pk.shape[1] - 1 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1))
        new = (k == 0) & (sk > 0)
        acc[new] = sa[new] / sk[new][:, None]
        k[new] = 1.0
    if not k.all():
        mean = acc[k > 0].mean(axis=0) if (k > 0).any() else np.zeros(3)
        acc[k == 0] = mean
    rgb = np.where(known[..., None], rgb, acc)
    out = np.concatenate([rgb, (alpha * 255)[..., None]], axis=2)
    return Image.fromarray(np.clip(out + 0.5, 0, 255).astype(np.uint8), "RGBA")


def view_angle(k, views):
    """Degrees. Up to 4 views are crossed cards (half circle: 0/90 or 0/45/90/135); 8 or 16
    views are impostor angles round the full circle (16 = every 22.5 deg, like Rebel Strike)."""
    return (180.0 if views <= 4 else 360.0) * k / views


def column_quads(img, columns=8, max_quads=8, ref=0.4):
    """Rebel Strike-style overdraw trim: split the sprite into vertical columns and give, per
    column, up to max_quads row runs that hold pixels. Returned in 0..1 card units
    (x0, y0, x1, y1), y down from the top of the card."""
    a = np.asarray(img)[..., 3] >= int(ref * 255)
    h, w = a.shape
    out = []
    for c in range(columns):
        x0, x1 = c * w // columns, (c + 1) * w // columns
        rows = a[:, x0:x1].any(axis=1)
        runs, y = [], 0
        while y < h:
            if rows[y]:
                y2 = y
                while y2 < h and rows[y2]:
                    y2 += 1
                runs.append([y, y2])
                y = y2
            else:
                y += 1
        while len(runs) > max_quads:  # merge the closest runs until few enough
            gaps = [runs[i + 1][0] - runs[i][1] for i in range(len(runs) - 1)]
            i = int(np.argmin(gaps))
            runs[i] = [runs[i][0], runs[i + 1][1]]
            del runs[i + 1]
        for r0, r1 in runs:
            out.append([round(x0 / w, 5), round(r0 / h, 5), round(x1 / w, 5), round(r1 / h, 5)])
    return out


def make_variant(preset, seed, views, cell, alpha_mode, style="normal"):
    tree = Tree(preset, seed, style)
    half = tree.extent()
    height = tree.top_y()
    # Keep the cell aspect: widen the world rect to match the cell so pixels stay square.
    # Fit the whole tree in the cell (square pixels). Tall presets are tuned so the height
    # is what limits; if the crown is wider than the cell allows, the tree gets smaller
    # in the cell instead of being clipped.
    cw, ch = cell
    if half * 2 / height > cw / ch:
        height = half * 2 * ch / cw
    else:
        half = height * cw / ch / 2
    imgs = []
    for v in range(views):
        az = math.radians(view_angle(v, views))
        img, ppm = render_view(tree, az, cw, ch, half, height)
        imgs.append(finish_alpha(img, alpha_mode))
    info = dict(seed=seed, height_m=round(tree.H, 2), card_height_m=round(height, 2),
                card_width_m=round(half * 2, 2), trunk_radius_m=round(tree.R, 2),
                bare_trunk_m=round(tree.bare * tree.H, 2))
    return imgs, info


# --------------------------------------------------------------------------------------
# Atlas + JSON + GLB
# --------------------------------------------------------------------------------------
def pow2(n):
    p = 1
    while p < n:
        p *= 2
    return p


def build_atlas(cells, cw, ch):
    n = len(cells)
    best = None
    for cols in range(1, n + 1):
        rows = math.ceil(n / cols)
        W, H = pow2(cols * cw), pow2(rows * ch)
        score = (W * H, abs(W - H))
        if best is None or score < best[0]:
            best = (score, cols, W, H)
    _, cols, W, H = best
    atlas = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    rects = []
    for i, im in enumerate(cells):
        x, y = (i % cols) * cw, (i // cols) * ch
        atlas.paste(im, (x, y))
        rects.append([x / W, y / H, (x + cw) / W, (y + ch) / H])
    # Bleed colour into the empty atlas parts too.
    return finish_alpha(atlas, "soft"), rects


def write_glb(path, png_bytes, views, card_w, card_h, name):
    """Crossed-card model. Card k uses the k-th horizontal slice of the texture."""
    pos, nrm, uv, idx = [], [], [], []
    for k in range(views):
        az = math.radians(view_angle(k, views))
        # Card plane faces the view direction used when rendering view k.
        # Matches primitives(): view k's screen-right axis is (cos a, 0, sin a) and the
        # viewer looks back along (-sin a, 0, cos a).
        ax, az_ = math.cos(az), math.sin(az)
        nx, nz = -math.sin(az), math.cos(az)
        u0, u1 = k / views, (k + 1) / views
        hw = card_w / 2
        b = len(pos)
        for (sx, sy, uu, vv) in ((-hw, 0, u0, 1), (hw, 0, u1, 1), (hw, card_h, u1, 0), (-hw, card_h, u0, 0)):
            pos.append((sx * ax, sy, sx * az_))
            nrm.append((nx, 0.0, nz))
            uv.append((uu, vv))
        idx += [b, b + 1, b + 2, b, b + 2, b + 3]
    pos = np.array(pos, np.float32)
    nrm = np.array(nrm, np.float32)
    uv = np.array(uv, np.float32)
    col = np.ones((len(pos), 4), np.float32)  # COLOR_0 white: Red Two draws the baked light as it is (no sun on top)
    idx = np.array(idx, np.uint16)

    def pad4(b, fill=b"\x00"):
        return b + fill * ((4 - len(b) % 4) % 4)

    chunks = [pos.tobytes(), nrm.tobytes(), uv.tobytes(), pad4(idx.tobytes()), pad4(png_bytes), col.tobytes()]
    offs, o = [], 0
    for c in chunks:
        offs.append(o)
        o += len(c)
    binbuf = b"".join(chunks)
    gltf = {
        "asset": {"version": "2.0", "generator": "rogue_sprite_trees"},
        "scene": 0, "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": name}],
        "meshes": [{"name": name, "primitives": [{
            "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2, "COLOR_0": 4}, "indices": 3,
            "material": 0}]}],
        "materials": [{"name": name, "doubleSided": True, "alphaMode": "MASK", "alphaCutoff": ALPHA_CUTOFF,
                       "pbrMetallicRoughness": {"baseColorTexture": {"index": 0},
                                                "metallicFactor": 0.0, "roughnessFactor": 1.0}}],
        "textures": [{"source": 0, "sampler": 0}],
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 33071, "wrapT": 33071}],
        "images": [{"bufferView": 4, "mimeType": "image/png"}],
        "buffers": [{"byteLength": len(binbuf)}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": offs[0], "byteLength": len(chunks[0]), "target": 34962},
            {"buffer": 0, "byteOffset": offs[1], "byteLength": len(chunks[1]), "target": 34962},
            {"buffer": 0, "byteOffset": offs[2], "byteLength": len(chunks[2]), "target": 34962},
            {"buffer": 0, "byteOffset": offs[3], "byteLength": idx.nbytes, "target": 34963},
            {"buffer": 0, "byteOffset": offs[4], "byteLength": len(png_bytes)},
            {"buffer": 0, "byteOffset": offs[5], "byteLength": len(chunks[5]), "target": 34962},
        ],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": len(pos), "type": "VEC3",
             "min": pos.min(0).tolist(), "max": pos.max(0).tolist()},
            {"bufferView": 1, "componentType": 5126, "count": len(nrm), "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": len(uv), "type": "VEC2"},
            {"bufferView": 3, "componentType": 5123, "count": len(idx), "type": "SCALAR"},
            {"bufferView": 5, "componentType": 5126, "count": len(col), "type": "VEC4"},
        ],
    }
    js = pad4(json.dumps(gltf, separators=(",", ":")).encode(), b" ")
    total = 12 + 8 + len(js) + 8 + len(binbuf)
    with open(path, "wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, total))
        f.write(struct.pack("<II", len(js), 0x4E4F534A) + js)
        f.write(struct.pack("<II", len(binbuf), 0x004E4942) + binbuf)


def generate(preset, count, views, cell, seed0, out, alpha_mode, quiet=False, styles="mix"):
    import io
    os.makedirs(out, exist_ok=True)
    cw, ch = cell
    if cw <= 0:
        # Auto width: the narrowest multiple of 32 px that fits every variant's crown.
        asp = 0.0
        for i in range(count):
            t = Tree(preset, seed0 + i, style_for(i, count, styles))
            asp = max(asp, t.extent() * 2 / t.top_y())
        cw = max(32, int(math.ceil(asp * ch / 32.0)) * 32)
        cell = (cw, ch)
    cells, meta = [], []
    for i in range(count):
        seed = seed0 + i
        style = style_for(i, count, styles)
        imgs, info = make_variant(preset, seed, views, cell, alpha_mode, style)
        info["style"] = style
        strip = Image.new("RGBA", (cw * views, ch))
        for k, im in enumerate(imgs):
            strip.paste(im, (k * cw, 0))
        name = f"{preset}_{i:02d}"
        strip.save(os.path.join(out, name + ".png"))
        buf = io.BytesIO()
        strip.save(buf, "PNG")
        if views <= 4:  # impostor sets (8/16 views) are picked by camera angle, not crossed
            write_glb(os.path.join(out, "sprite_" + name + ".glb"), buf.getvalue(), views,
                      info["card_width_m"], info["card_height_m"], name)
        info["name"] = name
        info["model"] = "sprite_" + name if views <= 4 else None
        info["views"] = []
        for k, im in enumerate(imgs):
            a = np.asarray(im)[..., 3]
            info["views"].append({"angle_deg": view_angle(k, views), "cell": len(cells),
                                  "coverage": round(float((a >= 102).mean()), 4),
                                  "quads": column_quads(im)})
            cells.append(im)
        meta.append(info)
        if not quiet:
            print(f"  {name} ({style}): {info['height_m']} m tall, card {info['card_width_m']} x {info['card_height_m']} m")
    atlas, rects = build_atlas(cells, cw, ch)
    atlas.save(os.path.join(out, f"{preset}_atlas.png"))
    for m in meta:
        for v in m["views"]:
            v["uv"] = [round(x, 6) for x in rects[v["cell"]]]
    doc = dict(generator="rogue_sprite_trees", preset=preset, settings=PRESETS[preset],
               cell_px=[cw, ch], atlas_px=list(atlas.size), views_per_tree=views, alpha=alpha_mode,
               pivot="bottom centre of each cell = trunk base", variants=meta)
    with open(os.path.join(out, f"{preset}_atlas.json"), "w") as f:
        json.dump(doc, f, indent=1)
    return meta, cells


# --------------------------------------------------------------------------------------
# Forest preview: perspective render of many sprites with distance haze.
# --------------------------------------------------------------------------------------
def forest_preview(path, sets, size=(1600, 900), seed=1, n_trees=3000, cam_h=62.0, pitch_deg=-9.0,
                   fog_dist=1500.0, near=50.0, sink=0.38):
    """Perspective test render: camera flying just over the tree tops, trees on flat ground,
    distance haze, alpha test like the game. sets: list of (meta, cells, weight)."""
    W, H = size
    rng = np.random.default_rng(seed)
    f = W * 0.62  # ~78 deg horizontal FOV
    cp, sp = math.cos(math.radians(pitch_deg)), math.sin(math.radians(pitch_deg))

    def proj(x, y, z):  # world (x right, y up, z forward) -> screen
        yc = y - cam_h
        y2 = yc * cp - z * sp
        z2 = yc * sp + z * cp
        return W / 2 + x * f / z2, H / 2 - y2 * f / z2, z2

    fog = np.array([158, 174, 180], float)
    img = np.zeros((H, W, 3), np.float32)
    _, hy, _ = proj(0, cam_h, 1e7)
    for yy in range(H):
        t = np.clip((yy - (hy - 400)) / 400.0, 0, 1)
        img[yy, :] = np.array([128, 150, 162]) * (1 - t) + np.array([192, 206, 208]) * t
        if yy > hy:
            # ground distance for this row
            a = math.atan2(yy - H / 2, f) - math.radians(pitch_deg)
            d = cam_h / max(math.tan(a), 1e-4)
            haze = 1 - math.exp(-d / fog_dist)
            img[yy, :] = np.array([30, 36, 22]) * (1 - haze) + fog * haze
    canvas = Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).convert("RGBA")

    weights = np.array([s[2] for s in sets], float)
    weights /= weights.sum()
    pts = []
    zmax = 4000.0
    while len(pts) < n_trees:
        z = near + (rng.random() ** 1.35) * zmax
        x = rng.uniform(-1, 1) * (z * W / (2 * f) * 1.1 + 40)
        pts.append((z, x, rng.choice(len(sets), p=weights)))
    pts.sort(key=lambda p: -p[0])
    cache = {}
    for z, x, si in pts:
        meta, cells, _ = sets[si]
        m = meta[rng.integers(len(meta))]
        v = m["views"][rng.integers(len(m["views"]))]
        spr = cells[v["cell"]]
        sc = rng.uniform(0.6, 1.15)
        hm = m["card_height_m"] * sc
        wm = m["card_width_m"] * sc
        # Yavin-style raised forest floor: the lower part of each tree is "in the ground",
        # so bare trunks don't show and fewer trees are needed.
        base = -sink * m["height_m"] * sc
        bx, by, zz = proj(x, base, z)
        tx_, ty, _ = proj(x, base + hm, z)
        _, gy, _ = proj(x, 0, z)
        hpx = by - ty
        if hpx < 2 or zz <= 1:
            continue
        wpx = wm * f / zz
        key = (si, v["cell"], int(wpx), int(hpx))
        s_ = spr.resize((max(1, int(wpx)), max(1, int(hpx))), Image.LANCZOS)
        if rng.random() < 0.5:
            s_ = s_.transpose(Image.FLIP_LEFT_RIGHT)
        a = np.asarray(s_, np.float32).copy()
        haze = 1 - math.exp(-zz / fog_dist)
        a[..., :3] = a[..., :3] * (1 - haze) + fog * haze
        a[..., 3] = np.where(a[..., 3] > 100, 255, 0)  # alpha test like the game
        s_ = Image.fromarray(a.astype(np.uint8), "RGBA")
        keep = int(gy - (by - s_.height))  # rows above the ground line
        if keep <= 0:
            continue
        s_ = s_.crop((0, 0, s_.width, min(s_.height, keep)))
        canvas.alpha_composite(s_, (int(bx - s_.width / 2), int(round(by - hpx))))
    canvas.convert("RGB").save(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--preset", choices=sorted(PRESETS), default="redwood")
    ap.add_argument("--all", action="store_true", help="every preset into <out>/<preset>/ plus previews")
    ap.add_argument("--count", type=int, default=8, help="variants (different trees)")
    ap.add_argument("--views", type=int, default=2, choices=(1, 2, 4, 8, 16),
                    help="1 = single camera-facing billboard, 2 = cross (0/90), 4 = star (0/45/90/135), "
                         "8/16 = impostor views round the full circle (16 = Rebel Strike style)")
    ap.add_argument("--styles", default="mix",
                    help="per-tree variety: 'mix' (normal/long/dense + one bare tree per set) or a comma list "
                         "of normal,long,dense,bare cycled over the trees")
    ap.add_argument("--crown-cut", type=float, default=0.0,
                    help="cut the tree at this fraction of its height (e.g. 0.85) so a canopy layer is the roof")
    ap.add_argument("--bright", type=float, default=1.0,
                    help="colour multiplier: 1 = dark finished look, ~2 = light base for the game to tint")
    ap.add_argument("--cell", default=None, help="sprite size WxH in px (default: preset height, auto width; e.g. 128x512)")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--alpha", choices=("soft", "cutout"), default="soft")
    ap.add_argument("--supersample", type=int, default=3)
    ap.add_argument("--out", default="sprite_trees")
    ap.add_argument("--preview", default=None, help="also write a forest preview PNG")
    ap.add_argument("--models", default=None,
                    help="also copy every sprite_*.glb here (Red Two: build\\windows\\leveleditor\\models, where the "
                         "level editor's TREES brush finds sprite trees)")
    a = ap.parse_args()
    global SUPERSAMPLE
    SUPERSAMPLE = max(1, a.supersample)
    OPTS["crown_cut"] = a.crown_cut
    OPTS["bright"] = a.bright

    def cell_for(p):
        if a.cell:
            w, h = a.cell.lower().split("x")
            return int(w), int(h)
        return PRESETS[p]["cell"]

    def copy_models():
        if not a.models:
            return
        import glob
        import shutil
        os.makedirs(a.models, exist_ok=True)
        n = 0
        for f in glob.glob(os.path.join(a.out, "**", "sprite_*.glb"), recursive=True):
            shutil.copy2(f, os.path.join(a.models, os.path.basename(f)))
            n += 1
        print(f"{n} sprite models copied to {a.models}")

    if a.all:
        sets = {}
        for p in PRESETS:
            print(p)
            sets[p] = generate(p, a.count, a.views, cell_for(p), a.seed, os.path.join(a.out, p), a.alpha, styles=a.styles)
        forest_preview(os.path.join(a.out, "preview_redwood_forest.png"),
                       [(*sets["redwood"], 1.0)])
        forest_preview(os.path.join(a.out, "preview_mixed_forest.png"),
                       [(*sets["redwood"], 0.5), (*sets["pine"], 0.3), (*sets["fir"], 0.2)], seed=2)
        forest_preview(os.path.join(a.out, "preview_endor_forest.png"),
                       [(*sets["endor"], 0.6), (*sets["redwood"], 0.4)], seed=4)
        forest_preview(os.path.join(a.out, "preview_jungle.png"),
                       [(*sets["jungle"], 0.8), (*sets["bush"], 0.2)], seed=3, cam_h=50.0)
        copy_models()
        return
    print(a.preset)
    meta, cells = generate(a.preset, a.count, a.views, cell_for(a.preset), a.seed, a.out, a.alpha, styles=a.styles)
    if a.preview:
        forest_preview(a.preview, [(meta, cells, 1.0)])
    copy_models()


if __name__ == "__main__":
    main()
