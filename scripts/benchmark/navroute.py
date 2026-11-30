#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Plans a long walk for Delsin over the exported navmesh, and checks teleport points.

    python scripts/benchmark/navroute.py navmesh.txt --length 900 --out actions/city_walk.txt --png map.png
    python scripts/benchmark/navroute.py navmesh.txt --check x,y,z --check-file cameras/district_tour.cam

The navmesh file can hold several exports ("navmap t" after warps to different places append to
the same file); duplicate polygons are merged. A polygon is "open" when no other walkable polygon
lies above it (1.5-80 m higher at its centre): interiors and the floors under walkways are not.
Open polygons sharing a vertex form the walking graph. The route goes from A to B along the
shortest path between them, where A and B are picked in the largest connected area so that the
path is about --length metres; it is written as "walk" lines every --step metres: Delsin walks
them one after another (each starts when the previous ends), so he keeps walking from A until he
reaches B. At about 4 m/s jog, 900 m lasts about 225 s: match the benchmark's route length.
"""
import argparse
import heapq
import math
from collections import defaultdict

from navmap import load


def centre(p):
    return (sum(q[0] for q in p) / len(p), sum(q[1] for q in p) / len(p), sum(q[2] for q in p) / len(p))


def inside(x, y, p):
    c = False
    n = len(p)
    for i in range(n):
        x1, y1 = p[i][0], p[i][1]
        x2, y2 = p[(i + 1) % n][0], p[(i + 1) % n][1]
        if (y1 > y) != (y2 > y) and x < (x2 - x1) * (y - y1) / (y2 - y1 + 1e-9) + x1:
            c = not c
    return c


class Mesh:
    CELL = 1000.0  # 10 m

    def __init__(self, path):
        seen, self.polys = set(), []
        for p in load(path):
            key = tuple(sorted((round(q[0] / 20), round(q[1] / 20), round(q[2] / 20)) for q in p))
            if key not in seen:
                seen.add(key)
                self.polys.append(p)
        self.c = [centre(p) for p in self.polys]
        self.grid = defaultdict(list)
        for i, p in enumerate(self.polys):
            xs, ys = [q[0] for q in p], [q[1] for q in p]
            for gx in range(int(min(xs) // self.CELL), int(max(xs) // self.CELL) + 1):
                for gy in range(int(min(ys) // self.CELL), int(max(ys) // self.CELL) + 1):
                    self.grid[gx, gy].append(i)

    def at(self, x, y):
        """Polygons containing (x, y), with their surface height there (the polygon's mean z)."""
        cell = self.grid.get((int(x // self.CELL), int(y // self.CELL)), ())
        return [(i, self.c[i][2]) for i in cell if inside(x, y, self.polys[i])]

    def covered(self, x, y, z):
        return any(z + 150 < hz < z + 8000 for _, hz in self.at(x, y))

    def check(self, x, y, z):
        here = [(i, hz) for i, hz in self.at(x, y) if abs(hz - z) < 400]
        if not here:
            return 'NOT walkable (no navmesh polygon within 4 m of that height)'
        hz = min(here, key=lambda t: abs(t[1] - z))[1]
        if self.covered(x, y, hz):
            return f'walkable at z {hz:.0f} but COVERED (inside a building or under something)'
        return f'OK: walkable and open to the sky, ground z {hz:.0f}'


def graph(mesh):
    open_ = [not mesh.covered(*mesh.c[i]) for i in range(len(mesh.polys))]
    # vertices within ~60 cm link polygons: the navmesh tiles' border vertices do not coincide
    by_vertex = defaultdict(list)
    for i, p in enumerate(mesh.polys):
        if open_[i]:
            for q in p:
                by_vertex[int(q[0] // 60), int(q[1] // 60)].append((i, q[2]))
    adj = defaultdict(set)
    for (cx, cy), items in by_vertex.items():
        near = [it for dx in (-1, 0, 1) for dy in (-1, 0, 1) for it in by_vertex.get((cx + dx, cy + dy), ())]
        for a, za in items:
            for b, zb in near:
                if a != b and abs(za - zb) < 80 and abs(mesh.c[a][2] - mesh.c[b][2]) < 200:
                    adj[a].add(b)
                    adj[b].add(a)
    return open_, adj


def dijkstra(mesh, adj, src):
    dist, prev, heap = {src: 0.0}, {}, [(0.0, src)]
    while heap:
        d, u = heapq.heappop(heap)
        if d > dist[u]:
            continue
        for v in adj[u]:
            nd = d + math.dist(mesh.c[u], mesh.c[v])
            if nd < dist.get(v, 1e30):
                dist[v], prev[v] = nd, u
                heapq.heappush(heap, (nd, v))
    return dist, prev


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('navmesh')
    ap.add_argument('--check', action='append', default=[], help='x,y,z (cm) to check')
    ap.add_argument('--check-file', help='check every warp/teleport/walk line of an actions file')
    ap.add_argument('--start', help='x,y (cm): A near here (default: the far end of the largest area)')
    ap.add_argument('--length', type=float, default=900.0, help='walk length in metres')
    ap.add_argument('--step', type=float, default=40.0, help='metres between walk points')
    ap.add_argument('--t0', type=float, default=2.0, help='route time of the first walk (s)')
    ap.add_argument('--out', help='actions file to write')
    ap.add_argument('--png', help='map with the route')
    a = ap.parse_args()

    mesh = Mesh(a.navmesh)
    print(f'{len(mesh.polys)} polygons (merged)')
    pts = [tuple(float(v) for v in s.split(',')) for s in a.check]
    if a.check_file:
        for line in open(a.check_file, encoding='utf-8'):
            w = line.split()
            if w and w[0] in ('warp', 'teleport', 'walk') and len(w) >= 5:
                pts.append((float(w[2]), float(w[3]), float(w[4])))
    for x, y, z in pts:
        # warp targets are given above the ground: look for the floor up to 6 m below
        best = min(mesh.at(x, y), key=lambda t: abs(t[1] - z) if t[1] <= z + 400 else 1e9, default=None)
        zz = best[1] if best and best[1] <= z + 400 and z - best[1] < 600 else z
        print(f'check {x:.0f} {y:.0f} {z:.0f}: {mesh.check(x, y, zz)}')
    if not (a.out or a.png):
        return

    open_, adj = graph(mesh)
    print(f'{sum(open_)} open polygons, {sum(1 for _ in adj)} connected')
    # largest connected component
    comp, best = {}, []
    for s in adj:
        if s in comp:
            continue
        stack, cur = [s], []
        comp[s] = s
        while stack:
            u = stack.pop()
            cur.append(u)
            for v in adj[u]:
                if v not in comp:
                    comp[v] = s
                    stack.append(v)
        if len(cur) > len(best):
            best = cur
    print(f'largest walkable area: {len(best)} polygons')
    if a.start:
        sx, sy = (float(v) for v in a.start.split(','))
        src = min(best, key=lambda i: math.dist(mesh.c[i][:2], (sx, sy)))
    else:
        d0, _ = dijkstra(mesh, adj, best[0])
        src = max(d0, key=d0.get)              # one end of the area
    dist, prev = dijkstra(mesh, adj, src)
    target = a.length * 100.0
    dst = min(dist, key=lambda i: abs(dist[i] - target))
    path = [dst]
    while path[-1] != src:
        path.append(prev[path[-1]])
    path.reverse()
    pc = [mesh.c[i] for i in path]
    total = sum(math.dist(pc[k], pc[k + 1]) for k in range(len(pc) - 1)) / 100.0
    straight = math.dist(pc[0][:2], pc[-1][:2]) / 100.0
    print(f'route: A {pc[0][0]:.0f} {pc[0][1]:.0f} {pc[0][2]:.0f} -> B {pc[-1][0]:.0f} {pc[-1][1]:.0f} {pc[-1][2]:.0f}: '
          f'{total:.0f} m walked ({straight:.0f} m apart), {len(path)} polygons')

    # walk points every --step metres along the path
    wps, acc = [pc[0]], 0.0
    for k in range(1, len(pc)):
        acc += math.dist(pc[k - 1], pc[k]) / 100.0
        if acc >= a.step or k == len(pc) - 1:
            wps.append(pc[k])
            acc = 0.0
    if a.out:
        with open(a.out, 'w', encoding='utf-8') as f:
            f.write(f'# navroute.py: {total:.0f} m walk from A to B over the navmesh ({len(wps)} points); '
                    f'about {total / 4:.0f} s at a jog\n')
            if not a.start:   # --start: A is where Delsin already is (the save's start), no warp
                f.write(f'warp {a.t0:.0f} {wps[0][0]:.0f} {wps[0][1]:.0f} {wps[0][2] + 150:.0f} 0\n')
            for p in wps[1:]:
                f.write(f'walk {a.t0:.0f} {p[0]:.0f} {p[1]:.0f} {p[2]:.0f}\n')
            f.write(f'where {a.t0:.0f}\n')
        print(f'{a.out}: warp to A, then {len(wps) - 1} walks')
    if a.png:
        from PIL import Image, ImageDraw
        xs = [q[0] for p in mesh.polys for q in p]
        ys = [q[1] for p in mesh.polys for q in p]
        x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
        s = 2000 / max(x1 - x0, y1 - y0)
        img = Image.new('RGB', (int((x1 - x0) * s) + 1, int((y1 - y0) * s) + 1), (18, 18, 22))
        d = ImageDraw.Draw(img)
        px = lambda x, y: ((x - x0) * s, (y1 - y) * s)
        for i, p in enumerate(mesh.polys):
            col = (60, 150, 140) if open_[i] else (90, 60, 60)
            if i in comp and comp[i] == comp.get(best[0]):
                col = (70, 190, 170)
            d.polygon([px(q[0], q[1]) for q in p], fill=col)
        d.line([px(p[0], p[1]) for p in pc], fill=(255, 220, 40), width=5)
        for p in wps:
            x, y = px(p[0], p[1])
            d.ellipse([x - 4, y - 4, x + 4, y + 4], fill=(255, 255, 255))
        for (p, lab) in ((pc[0], 'A'), (pc[-1], 'B')):
            x, y = px(p[0], p[1])
            d.ellipse([x - 12, y - 12, x + 12, y + 12], outline=(255, 60, 60), width=4)
            d.text((x + 14, y - 14), lab, fill=(255, 255, 255))
        for x, y, z in pts:
            x, y = px(x, y)
            d.rectangle([x - 7, y - 7, x + 7, y + 7], outline=(80, 160, 255), width=3)
        img.save(a.png)
        print(f'{a.png}: open walkable (teal), covered (red-brown), route (yellow), A/B, checked points (blue)')


if __name__ == '__main__':
    main()
