#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Draws the navmesh exported by the benchmark ("navmap t" action, ISS_BENCH_NAVMAP=<file>) as a
top view: the walkable polygons (streets, sidewalks, rooftops Delsin can stand on) coloured by
height; everything else (building interiors, solids, water, open air) stays dark.

    python scripts/benchmark/navmap.py navmesh.txt navmap.png [--mark x,y ...] [--size 2000]

Also prints the bounds and, with --points N, N walkable sample points (polygon centres spread
over the map) that can be used as teleport / walk targets in actions files.
Needs Pillow.
"""
import argparse
import random

from PIL import Image, ImageDraw


def load(path):
    polys = []
    for line in open(path, encoding='utf-8'):
        if not line.startswith('p '):
            continue
        v = [float(x) for x in line.split()[1:]]
        pts = [(v[i], v[i + 1], v[i + 2]) for i in range(0, len(v) - 2, 3)]
        if len(pts) >= 3:
            polys.append(pts)
    return polys


def colour(z, z0, z1):
    t = 0.0 if z1 <= z0 else max(0.0, min(1.0, (z - z0) / (z1 - z0)))
    # low = teal (streets), high = orange (rooftops)
    return (int(40 + 215 * t), int(170 - 60 * t), int(160 - 130 * t))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('navmesh')
    ap.add_argument('png')
    ap.add_argument('--size', type=int, default=2000, help='image size in pixels (longest side)')
    ap.add_argument('--mark', action='append', default=[], help='x,y (cm) to mark, e.g. Delsin')
    ap.add_argument('--points', type=int, default=0, help='print N walkable sample points')
    a = ap.parse_args()
    polys = load(a.navmesh)
    if not polys:
        raise SystemExit('no polygons')
    xs = [p[0] for poly in polys for p in poly]
    ys = [p[1] for poly in polys for p in poly]
    zs = sorted(p[2] for poly in polys for p in poly)
    x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
    z0, z1 = zs[len(zs) // 50], zs[-len(zs) // 50 - 1]   # 2%..98% for the colours
    scale = a.size / max(x1 - x0, y1 - y0)
    w, h = int((x1 - x0) * scale) + 1, int((y1 - y0) * scale) + 1
    img = Image.new('RGB', (w, h), (18, 18, 22))
    d = ImageDraw.Draw(img)
    to_px = lambda x, y: ((x - x0) * scale, (y1 - y) * scale)   # north (+y) up
    for poly in sorted(polys, key=lambda p: sum(q[2] for q in p) / len(p)):  # higher on top
        z = sum(q[2] for q in poly) / len(poly)
        d.polygon([to_px(q[0], q[1]) for q in poly], fill=colour(z, z0, z1))
    step = 10000.0  # 100 m grid
    gx = (x0 // step + 1) * step
    while gx < x1:
        d.line([to_px(gx, y0), to_px(gx, y1)], fill=(70, 70, 80))
        gx += step
    gy = (y0 // step + 1) * step
    while gy < y1:
        d.line([to_px(x0, gy), to_px(x1, gy)], fill=(70, 70, 80))
        gy += step
    for m in a.mark:
        x, y = (float(v) for v in m.split(','))
        px, py = to_px(x, y)
        d.ellipse([px - 8, py - 8, px + 8, py + 8], outline=(255, 255, 255), width=3)
    img.save(a.png)
    print(f'{len(polys)} polygons; x {x0:.0f}..{x1:.0f}, y {y0:.0f}..{y1:.0f}, z {zs[0]:.0f}..{zs[-1]:.0f} cm; '
          f'{(x1 - x0) / 100:.0f} x {(y1 - y0) / 100:.0f} m; grid 100 m; {a.png}')
    if a.points:
        rng = random.Random(1)
        big = [p for p in polys if len(p) >= 3]
        for poly in rng.sample(big, min(a.points, len(big))):
            cx = sum(q[0] for q in poly) / len(poly)
            cy = sum(q[1] for q in poly) / len(poly)
            cz = sum(q[2] for q in poly) / len(poly)
            print(f'walkable {cx:.0f} {cy:.0f} {cz:.0f}')


if __name__ == '__main__':
    main()
