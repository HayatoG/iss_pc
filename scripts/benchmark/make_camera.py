#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Writes the benchmark's camera paths (cameras/*.cam), GTA V style flythroughs on rails.

Path format (port/src/iss_bench_camera.h): "t x y z look_x look_y look_z" per line (seconds of
game time, the camera's position and the point it looks at, centimetres, Z up), Catmull-Rom
between points; "scene <name>" names the stretch that follows (shown on the benchmark panel).

World coordinates come from the game: ISS_BENCH_CAMERA_RECORD=<file> writes the camera every
0.5 s while you play (scripts/benchmark/README.md). The 100% save starts in Queen Anne, Delsin's
head at about (-89047, -59784, 2389).
"""
import math
from pathlib import Path

START = (-89047.0, -59784.0, 2389.0)  # Delsin at the 100% save's start (head height)
HEAVY = (-46043.0, -57076.0, 760.0)   # Delsin at the heavy save's start (ISS_BENCH_CAMERA_RECORD)
DIR = (0.649, 0.761)                  # the game camera's heading there (along the street)


def orbit(t0, seconds, centre, radius, height, turns=1.0, start_angle=0.0, step=1.0):
    """Points circling `centre` at `radius`, `height` above it, looking at it."""
    out = []
    n = max(2, int(seconds / step))
    for i in range(n + 1):
        a = start_angle + 2 * math.pi * turns * i / n
        p = (centre[0] + radius * math.cos(a), centre[1] + radius * math.sin(a), centre[2] + height)
        out.append((t0 + seconds * i / n, p, centre))
    return out


def line(t0, seconds, a, b, look_ahead=3000.0, look_drop=600.0, step=1.0):
    """Points flying from a to b, looking ahead along the way (and a little down)."""
    out = []
    n = max(2, int(seconds / step))
    d = [b[k] - a[k] for k in range(3)]
    length = math.sqrt(sum(x * x for x in d)) or 1.0
    f = [x / length for x in d]
    for i in range(n + 1):
        u = i / n
        p = tuple(a[k] + d[k] * u for k in range(3))
        look = (p[0] + f[0] * look_ahead, p[1] + f[1] * look_ahead, p[2] + f[2] * look_ahead - look_drop)
        out.append((t0 + seconds * i / n, p, look))
    return out


def write(name, scenes, actions=()):
    """scenes: [(name, points)]; actions: extra lines (warp/spawn/...) for the same file, which the
    benchmark also passes as --actions (each loader skips the other's lines)."""
    _write(name, scenes)
    if actions:
        out = Path(__file__).resolve().parent / 'cameras' / f'{name}.cam'
        with open(out, 'a') as f:
            f.write('# Delsin\'s actions (benchmark --actions with this same file)\n')
            for line in actions:
                f.write(line + '\n')


def _write(name, scenes):
    lines = [f'# {name}: inFAMOUS Second Son benchmark camera (make_camera.py)',
             '# t x y z look_x look_y look_z (s, cm, Z up)']
    last_t = -1.0
    for scene, points in scenes:
        lines.append(f'scene {scene}')
        for t, p, l in points:
            if t <= last_t:
                continue
            last_t = t
            lines.append(f'{t:.2f} {p[0]:.1f} {p[1]:.1f} {p[2]:.1f} {l[0]:.1f} {l[1]:.1f} {l[2]:.1f}')
    out = Path(__file__).resolve().parent / 'cameras' / f'{name}.cam'
    out.parent.mkdir(exist_ok=True)
    out.write_text('\n'.join(lines) + '\n')
    print(f'{out.name}: {last_t:.0f} s, {len(scenes)} scenes')


def main():
    x, y, z = START
    # A first test: orbit close, rise over the rooftops, fly down the avenue and back.
    t = 0.0
    scenes = []
    a = orbit(t, 12, START, 600, 150, turns=1.0)
    scenes.append(('Delsin, close orbit', a)); t = a[-1][0]
    b = orbit(t, 14, START, 2500, 2000, turns=0.75)
    scenes.append(('Queen Anne from above', b)); t = b[-1][0]
    p0 = b[-1][1]
    c = line(t, 16, p0, (x + 15000, y - 6000, z + 1200))
    scenes.append(('Flying over the street', c)); t = c[-1][0]
    d = line(t, 16, c[-1][1], (x - 8000, y + 9000, z + 600))
    scenes.append(('Low pass back', d))
    write('city_flythrough', scenes)

    # The heavy save (saves/heavy.zip, a bright market street in daytime with traffic, where the
    # port has trouble): Delsin at about HEAVY, the game camera looking along the street (DIR).
    hx, hy, hz = HEAVY
    fx, fy = DIR
    t = 0.0
    scenes = []
    a = line(t, 8, (hx - 466 * fx, hy - 466 * fy, hz + 60), (hx - 250 * fx, hy - 250 * fy, hz + 40),
             look_ahead=600, look_drop=60)
    scenes.append(('Market street, over the shoulder', a)); t = a[-1][0]
    b = orbit(t, 15, HEAVY, 800, 150, turns=1.0, start_angle=math.atan2(-fy, -fx))
    scenes.append(('Street level orbit, traffic', b)); t = b[-1][0]
    c = orbit(t, 15, HEAVY, 2500, 3000, turns=0.75, start_angle=b[-1][0] and math.atan2(-fy, -fx))
    scenes.append(('Above the market', c)); t = c[-1][0]
    d = line(t, 20, c[-1][1], (hx + 15000 * fx, hy + 15000 * fy, hz + 2500), look_ahead=3000, look_drop=1500)
    scenes.append(('Over the rooftops along the street', d)); t = d[-1][0]
    e = line(t, 14, d[-1][1], (hx - 3000 * fx, hy - 3000 * fy, hz + 6000), look_ahead=4000, look_drop=4000)
    scenes.append(('High pass back over the street', e))
    write('heavy_market', scenes)

    # GTA V style tour of the heavy save's district: four street-level scenes; between them the
    # camera flies high to the next one while Delsin is warped there over walkable ground. The
    # points are street-level navmesh polygons (navmap.py over the exported navmesh).
    stops = [HEAVY, (-38948.0, -71740.0, 423.0 + 150), (-53894.0, -68223.0, 577.0 + 150),
             (-46340.0, -40968.0, 266.0 + 150)]
    transits = [16.0, 16.0, 26.0]   # seconds of flight before each next scene (the warp takes about as long)
    t = 0.0
    scenes, actions = [], []
    for i, stop in enumerate(stops):
        o = orbit(t, 14, stop, 800, 180, turns=0.6)
        scenes.append((f'Scene {i + 1}: street level', o))
        t = o[-1][0]
        if i + 1 < len(stops):
            nxt = stops[i + 1]
            actions.append(f'warp {t:.1f} {nxt[0]:.0f} {nxt[1]:.0f} {nxt[2]:.0f} 0')
            high_a = (o[-1][1][0], o[-1][1][1], o[-1][1][2] + 3000)
            high_b = (nxt[0] - 800, nxt[1], nxt[2] + 3000)
            fly = line(t, transits[i], high_a, high_b, look_ahead=4000, look_drop=3000)
            scenes.append((f'Flying to scene {i + 2}', fly))
            t = fly[-1][0]
    write('district_tour', scenes, actions)


if __name__ == '__main__':
    main()
