#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""What Delsin sees along a route: the view scan (ISS_BENCH_VIEWSCAN=<file> while the walks of an
actions file run) classified per heading, the best camera heading per point, and a map.

    python scripts/benchmark/viewmap.py viewscan.txt --navmesh navmesh.txt --png view.png [--out view.txt]

Scan lines: "v x y z heading left centre right": three parallel rays (1 m apart) at eye height,
distance in cm to the first static surface, -1 = nothing within 150 m. Per heading:
  wall   all three rays hit within 5 m: a wall, a building's side, a fence
  thin   one or two rays hit within 8 m, another goes over twice as far: a tree, a pole, a bush
  open   no ray hits: sea, sky, a very long open stretch (no city to render)
  near   a surface within 5-15 m
  city   all three hit between 15 and 150 m: facades across a street or square
Score per heading (city 3, near 1, open 0, thin -2, wall -3), averaged over the heading and its
neighbours (+-15 deg); the best camera heading is the highest score, preferring the walking
direction (+1 within 45 deg of it). --out writes "look x y z heading score class-mix" per point.
"""
import argparse
import math
from collections import defaultdict

CLS_COL = {'city': (200, 200, 210), 'near': (150, 150, 90), 'open': (60, 120, 255), 'thin': (60, 220, 90),
           'wall': (230, 60, 60)}
SCORE = {'city': 3, 'near': 1, 'open': 0, 'thin': -2, 'wall': -3}


def classify(l, c, r):
    d = [l, c, r]
    hits = [x for x in d if x >= 0]
    if not hits:
        return 'open'
    if len(hits) == 3 and max(hits) < 500:
        return 'wall'
    far = [x if x >= 0 else 15000 for x in d]
    if min(far) < 800 and max(far) > 2 * min(far):
        return 'thin'
    if len(hits) == 3 and min(hits) >= 1500:
        return 'city'
    return 'near' if min(far) < 1500 else 'city'


def load(path):
    pts = defaultdict(dict)
    order = []
    for line in open(path, encoding='utf-8'):
        w = line.split()
        if len(w) != 8 or w[0] != 'v':
            continue
        x, y, z, h, l, c, r = (float(v) for v in w[1:])
        key = (x, y, z)
        if key not in pts:
            order.append(key)
        pts[key][int(h)] = classify(l, c, r)
    return [(k, pts[k]) for k in order]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('scan')
    ap.add_argument('--navmesh', help='draw over this navmesh (navmap exports)')
    ap.add_argument('--png')
    ap.add_argument('--out')
    a = ap.parse_args()
    pts = load(a.scan)
    total = defaultdict(int)
    looks = []
    for i, (p, heads) in enumerate(pts):
        for c in heads.values():
            total[c] += 1
        nxt = pts[i + 1][0] if i + 1 < len(pts) else None
        walk = math.degrees(math.atan2(nxt[1] - p[1], nxt[0] - p[0])) % 360 if nxt else None
        best = None
        for h in heads:
            s = sum(SCORE[heads.get((h + dh) % 360, 'open')] for dh in (-15, 0, 15)) / 3.0
            if walk is not None and min(abs(h - walk), 360 - abs(h - walk)) <= 45:
                s += 1.0
            if best is None or s > best[1]:
                best = (h, s)
        mix = {c: sum(1 for v in heads.values() if v == c) for c in CLS_COL}
        looks.append((p, best[0], best[1], mix, walk))
    n = sum(total.values())
    print(f'{len(pts)} points, {n} headings: ' + ', '.join(f'{c} {100 * total[c] / n:.0f}%' for c in CLS_COL))
    bad = [(p, mix) for p, _, s, mix, _ in looks if s < 1.0]
    print(f'points whose best view is poor (score < 1): {len(bad)}')
    for p, mix in bad:
        print(f'  {p[0]:.0f} {p[1]:.0f} {p[2]:.0f}: ' + ' '.join(f'{c} {v}' for c, v in mix.items() if v))
    if a.out:
        with open(a.out, 'w', encoding='utf-8') as f:
            f.write('# look x y z best_heading score  (viewmap.py)\n')
            for p, h, s, mix, _ in looks:
                f.write(f'look {p[0]:.0f} {p[1]:.0f} {p[2]:.0f} {h} {s:.1f}\n')
        print(f'{a.out}: best heading per point')
    if a.png:
        from PIL import Image, ImageDraw
        polys = []
        if a.navmesh:
            from navmap import load as load_nav
            polys = load_nav(a.navmesh)
        xs = [p[0] for p, _ in pts]
        ys = [p[1] for p, _ in pts]
        m = 6000
        x0, x1, y0, y1 = min(xs) - m, max(xs) + m, min(ys) - m, max(ys) + m
        s = 2000 / max(x1 - x0, y1 - y0)
        img = Image.new('RGB', (int((x1 - x0) * s) + 1, int((y1 - y0) * s) + 1), (18, 18, 22))
        d = ImageDraw.Draw(img)
        px = lambda x, y: ((x - x0) * s, (y1 - y) * s)
        for poly in polys:
            if all(x0 <= q[0] <= x1 and y0 <= q[1] <= y1 for q in poly):
                d.polygon([px(q[0], q[1]) for q in poly], fill=(40, 70, 66))
        for p, heads in pts:
            for h, c in heads.items():
                r = 1800 if c in ('open', 'city') else 700
                e = (p[0] + r * math.cos(math.radians(h)), p[1] + r * math.sin(math.radians(h)))
                d.line([px(p[0], p[1]), px(*e)], fill=CLS_COL[c], width=2)
        for p, h, sc, _, _ in looks:
            e = (p[0] + 3000 * math.cos(math.radians(h)), p[1] + 3000 * math.sin(math.radians(h)))
            d.line([px(p[0], p[1]), px(*e)], fill=(255, 220, 40), width=5)
            x, y = px(p[0], p[1])
            d.ellipse([x - 5, y - 5, x + 5, y + 5], fill=(255, 255, 255))
        d.text((10, 10), 'city grey | near olive | open/sea blue | tree/pole green | wall red | best view yellow',
               fill=(255, 255, 255))
        img.save(a.png)
        print(f'{a.png}')


if __name__ == '__main__':
    main()
