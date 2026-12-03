# Full readable module. See verification/compile_sources.py for exact frozen topology.
# BEGIN FROZEN BASE SOURCE
# SPDX-License-Identifier: GPL-2.0-or-later
# BC3 encoder adapted from Liondarkz/issn_pc scripts/infamous_prompts.py.
# https://github.com/Liondarkz/issn_pc/blob/issn/scripts/infamous_prompts.py
import struct
def encode_bc3(pixels):
    """16 bytes of BC3 for 16 (r, g, b, a) pixels in rows."""
    alphas = [p[3] for p in pixels]
    a0, a1 = max(alphas), min(alphas)
    abits = 0
    if a0 != a1:
        for i, a in enumerate(alphas):
            t = (2 * (a - a1) * 7 + (a0 - a1)) // (2 * (a0 - a1))  # 0..7, rounded
            abits |= (0 if t == 7 else 1 if t == 0 else 8 - t) << (3 * i)
    points = [p[:3] for p in pixels if p[3] >= 16] or [p[:3] for p in pixels]
    n = len(points)
    mean = [sum(p[c] for p in points) / n for c in range(3)]
    cov = [[sum((p[i] - mean[i]) * (p[j] - mean[j]) for p in points) for j in range(3)] for i in range(3)]
    axis = [1.0, 1.0, 1.0]
    for _ in range(8):
        axis = [sum(cov[i][j] * axis[j] for j in range(3)) for i in range(3)]
        norm = max(abs(v) for v in axis)
        if norm < 1e-9:
            axis = [1.0, 1.0, 1.0]
            break
        axis = [v / norm for v in axis]
    proj = [sum((p[c] - mean[c]) * axis[c] for c in range(3)) for p in points]
    lo, hi = points[proj.index(min(proj))], points[proj.index(max(proj))]
    inset = [(hi[c] - lo[c]) / 16 for c in range(3)]
    hi = [hi[c] - inset[c] for c in range(3)]
    lo = [lo[c] + inset[c] for c in range(3)]

    def pack(c):
        r, g, b = (min(max(int(round(v)), 0), 255) for v in c)
        return ((r * 31 + 127) // 255) << 11 | ((g * 63 + 127) // 255) << 5 | (b * 31 + 127) // 255

    def unpack(v):
        r, g, b = v >> 11, (v >> 5) & 63, v & 31
        return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))

    c0, c1 = pack(hi), pack(lo)
    if c0 < c1:
        c0, c1 = c1, c0
    e0, e1 = unpack(c0), unpack(c1)
    palette = [e0, e1, tuple((2 * e0[c] + e1[c]) // 3 for c in range(3)),
               tuple((e0[c] + 2 * e1[c]) // 3 for c in range(3))]
    cbits = 0
    if c0 != c1:
        for i, p in enumerate(pixels):
            best = min(range(4), key=lambda k: sum((p[c] - palette[k][c]) ** 2 for c in range(3)))
            cbits |= best << (2 * i)
    return bytes((a0, a1)) + abits.to_bytes(6, 'little') + struct.pack('<HHI', c0, c1, cbits)
# END FROZEN BASE SOURCE
