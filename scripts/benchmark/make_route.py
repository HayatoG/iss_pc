#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Writes the benchmark's scripted routes (TLG_PAD_REPLAY format: "ms buttons lx ly rx ry l2 r2",
one line per state change). The routes are generated, not recorded, so they stay readable and
the same on every machine. Run it after editing a segment; the .route files are committed.

A recorded route works too: TLG_PAD_RECORD=<file> TLG_PAD_RECORD_SECONDS=90 records 90 s from the
moment gameplay starts, the same moment the benchmark starts replaying.
"""
from pathlib import Path

# runtime_pad.c button bits
CROSS, CIRCLE, SQUARE, TRIANGLE = 0x4000, 0x2000, 0x8000, 0x1000
L2, R2, L1, R1 = 0x100, 0x200, 0x400, 0x800
C = 128  # stick centre

def seg(seconds, buttons=0, lx=C, ly=C, rx=C, ry=C, l2=0, r2=0, tap=None):
    """One segment; tap=(button, period_s, hold_s) presses a button repeatedly on top."""
    return seconds, buttons, (lx, ly, rx, ry), l2, r2, tap

# The 100% save starts in Seattle on foot (autosave). About 100 s.
CITY_RUN = [
    seg(2),                                         # settle
    seg(12, rx=255),                                # 1.5 camera turns in place
    seg(10, ly=0),                                  # run down the street (no camera drift:
    seg(10, CIRCLE, ly=0),                          #   it steers Delsin into walls); power dash
    seg(8, ly=0, tap=(CROSS, 1.5, 0.2)),            # run and jump (parkour)
    seg(3, ly=0, rx=0),                             # U-turn while running
    seg(12, CIRCLE, ly=0),                          # dash back up the street
    seg(3, L2, ry=90, l2=255),                      # aim slightly down
    seg(4, L2 | R2, ry=90, l2=255, r2=255),         # fire: GPU particles
    seg(8, rx=0),                                   # spin left in place
    seg(12, CIRCLE, ly=0),                          # dash
    seg(5),                                         # stand still
]

def expand(route):
    t, lines, last = 0, [], None
    def put(ms, buttons, axes, l2, r2):
        nonlocal last
        state = (buttons, *axes, l2, r2)
        if state != last:
            lines.append(f'{ms} {buttons} {axes[0]} {axes[1]} {axes[2]} {axes[3]} {l2} {r2}')
            last = state
    for seconds, buttons, axes, l2, r2, tap in route:
        end = t + int(seconds * 1000)
        if tap:
            button, period, hold = tap
            p, h = int(period * 1000), int(hold * 1000)
            for start in range(t, end, p):
                put(start, buttons | button, axes, l2, r2)
                put(min(start + h, end), buttons, axes, l2, r2)
        else:
            put(t, buttons, axes, l2, r2)
        t = end
    put(t, 0, (C, C, C, C), 0, 0)  # release everything at the end
    return lines

def main():
    out = Path(__file__).resolve().parent / 'routes'
    out.mkdir(exist_ok=True)
    for name, route in {'city_run': CITY_RUN}.items():
        lines = expand(route)
        (out / f'{name}.route').write_text('\n'.join(lines) + '\n')
        print(f'{name}.route: {len(lines)} samples, {int(lines[-1].split()[0]) / 1000:.0f} s')

if __name__ == '__main__':
    main()
