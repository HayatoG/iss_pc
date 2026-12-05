#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A camera on rails that follows Delsin along a walk route (GTA V style chase camera).

    python scripts/benchmark/followcam.py actions/city_walk.txt run.log --view viewlook.txt --name city_walk

Timing: a benchmark log of the route (each "walk N issued at route T s" is the moment Delsin
reached the previous walk's target), so the camera knows where he is at every moment. The
camera stays BACK metres behind and UP metres above him, looking along the street he runs
(the direction to the point 2 ahead); where that direction is a wall or a tree close by (the view
scan of viewmap.py, --view), it turns toward that point's best city heading. Headings are
smoothed so the camera does not jerk. Writes cameras/<name>.cam with the walk lines appended,
so the same file is both --camera and --actions.
"""
import argparse
import math
import re
from pathlib import Path


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('actions')
    ap.add_argument('log')
    ap.add_argument('--view', help='viewmap.py --out file (best heading per scanned point)')
    ap.add_argument('--name', default='city_walk')
    ap.add_argument('--back', type=float, default=6.0)
    ap.add_argument('--up', type=float, default=4.0)
    a = ap.parse_args()

    lines = open(a.actions, encoding='utf-8').read().splitlines()
    walks = [tuple(float(v) for v in l.split()[2:5]) for l in lines if l.startswith('walk ')]
    issued = {}
    for l in open(a.log, encoding='utf-8', errors='replace'):
        m = re.search(r'walk (\d+) issued at route ([\d.]+) s', l)
        if m:
            issued.setdefault(int(m.group(1)), float(m.group(2)))
    # action indices of the walks (the log numbers actions, not walks)
    idx = [i for i, l in enumerate(l for l in lines if l.strip() and not l.startswith('#')) if l.startswith('walk ')]
    times = [issued.get(i) for i in idx]
    if None in times:
        raise SystemExit(f'the log lacks some walks ({sum(t is None for t in times)} of {len(times)})')
    # Delsin at time times[k] is at the previous target (the start for the first walk)
    first = walks[0]
    keys = [(times[0], first)]
    for k in range(1, len(walks)):
        keys.append((times[k], walks[k - 1]))
    end_t = times[-1] + math.dist(walks[-2][:2], walks[-1][:2]) / 1200.0   # ~12 m/s
    keys.append((end_t, walks[-1]))

    looks = []
    if a.view:
        for l in open(a.view, encoding='utf-8'):
            w = l.split()
            if w and w[0] == 'look':
                looks.append(((float(w[1]), float(w[2])), float(w[4]), float(w[5])))

    def heading(k):
        p = keys[k][1]
        q = keys[min(k + 2, len(keys) - 1)][1]
        if q == p:
            q = keys[max(k - 1, 0)][1]
            return math.atan2(p[1] - q[1], p[0] - q[0])
        h = math.atan2(q[1] - p[1], q[0] - p[0])
        if looks:
            (lx, ly), best, score = min(looks, key=lambda t: math.dist(t[0], p[:2]))
            # the scan's best heading only when it is far from the walking direction (that one is
            # then blocked): turn at most 60 degrees toward it
            b = math.radians(best)
            diff = (b - h + math.pi) % (2 * math.pi) - math.pi
            if abs(diff) > math.radians(60) and math.dist((lx, ly), p[:2]) < 1500:
                h += math.copysign(math.radians(60), diff)
        return h

    hs = [heading(k) for k in range(len(keys))]
    # smooth (unwrap, then a 5-tap average)
    for k in range(1, len(hs)):
        while hs[k] - hs[k - 1] > math.pi:
            hs[k] -= 2 * math.pi
        while hs[k] - hs[k - 1] < -math.pi:
            hs[k] += 2 * math.pi
    sm = [sum(hs[max(0, k - 2):k + 3]) / len(hs[max(0, k - 2):k + 3]) for k in range(len(hs))]

    out = [f'# {a.name}: chase camera over {a.actions} (followcam.py)', '# t x y z look_x look_y look_z (s, cm, Z up)',
           'scene Start: the market']
    t0 = keys[0][0]
    p0 = keys[0][1]
    # before the first walk: behind him, already in place
    c = (p0[0] - a.back * 100 * math.cos(sm[0]), p0[1] - a.back * 100 * math.sin(sm[0]), p0[2] + a.up * 100)
    look = (p0[0] + 2000 * math.cos(sm[0]), p0[1] + 2000 * math.sin(sm[0]), p0[2] + 150)
    out.append(f'0.00 {c[0]:.1f} {c[1]:.1f} {c[2]:.1f} {look[0]:.1f} {look[1]:.1f} {look[2]:.1f}')
    for k, (t, p) in enumerate(keys):
        if k == len(keys) // 3:
            out.append('scene Running through the districts')
        if k == 2 * len(keys) // 3:
            out.append('scene Northern district')
        h = sm[k]
        c = (p[0] - a.back * 100 * math.cos(h), p[1] - a.back * 100 * math.sin(h), p[2] + a.up * 100)
        look = (p[0] + 2000 * math.cos(h), p[1] + 2000 * math.sin(h), p[2] + 150)
        out.append(f'{max(t, 0.01):.2f} {c[0]:.1f} {c[1]:.1f} {c[2]:.1f} {look[0]:.1f} {look[1]:.1f} {look[2]:.1f}')
    path = Path(__file__).resolve().parent / 'cameras' / f'{a.name}.cam'
    out.append("# Delsin's actions (benchmark --actions with this same file)")
    out += [l for l in lines if l.strip() and not l.startswith('#')]
    path.write_text('\n'.join(out) + '\n')
    print(f'{path.name}: {len(keys)} keys, {end_t:.0f} s; walk times from the log, {len(looks)} view headings')


if __name__ == '__main__':
    main()
