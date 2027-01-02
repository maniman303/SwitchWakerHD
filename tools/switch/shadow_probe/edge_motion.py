#!/usr/bin/env python3
"""How far do static shadow edges move over the world between captured frames? (needs numpy)

  edge_motion.py PROBE.bin [--near-link]

For every world point visible in two consecutive frames, the captured mask F415B800 is read at the
point's own screen position in each. On an edge (mask near 0.5) the change divided by the mask's
screen gradient is the edge's movement in 1280x720 pixels: 0 for a shadow fixed to the world.
Link's own moving shadow (200 units around the camera's target) is left out unless --near-link.
"""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mask_sim import Frame, bilinear  # noqa: E402
from probe_new import load_new  # noqa: E402


def motion(a, b, near_link=False):
    j, i = np.mgrid[2:718, 2:1278]
    u, v, d = (i + .5) / 1280, (j + .5) / 720, a.depth[2:718, 2:1278]
    W, z = a.world(a.view(u, v, d)), a.viewz(d)
    u1, v1, z1 = b.project(W)
    ok = (z < 9000) & (u1 > .003) & (u1 < .997) & (v1 > .003) & (v1 < .997)
    zb = b.viewz(bilinear(b.depth, np.clip(u1, 0, 1), np.clip(v1, 0, 1)))
    ok &= np.abs(zb - z1) < np.maximum(.3, z1 * .0008)  # the same surface in both frames
    if not near_link:
        ok &= np.linalg.norm(W - np.array(a.st['center']), axis=-1) > 200
    Fa, Fb = bilinear(a.mask['F415B800'], u, v), bilinear(b.mask['F415B800'], u1, v1)
    gy, gx = np.gradient(Fa)
    g = np.hypot(gx, gy)
    edge = ok & (np.abs(Fa - .5) < .25) & (g > .03)
    edge[:2] = edge[-2:] = edge[:, :2] = edge[:, -2:] = False
    return np.abs(Fb - Fa) / np.maximum(g, 1e-6), edge, z


if __name__ == '__main__':
    frames = [Frame(f) for f in load_new(sys.argv[1])]
    bands = ((0, 500), (500, 1000), (1000, 3400), (3400, 9000))
    print('pair  camera  split1  grid resized      edge movement in screen px: rms (share moving > 1 px)')
    for k, (a, b) in enumerate(zip(frames, frames[1:])):
        sizes = [[1 / np.linalg.norm(f.M[l][0, :3]) for l in range(3)] for f in (a, b)]
        resized = ','.join(n for n, p, q in zip(('near', 'middle', 'far'), *sizes) if abs(p / q - 1) > 1e-4) or '-'
        m, edge, z = motion(a, b, '--near-link' in sys.argv)
        out = []
        for lo, hi in bands:
            e = m[edge & (z >= lo) & (z < hi)]
            out.append('%d-%d: %.2f (%2.0f%%) n%d' % (lo, hi, np.sqrt(np.mean(np.minimum(e, 8)**2)), 100 * (e > 1).mean(), e.size)
                       if e.size > 50 else '%d-%d: -' % (lo, hi))
        print('%d-%d  %5.1f  %7.1f  %-12s ' % (k, k + 1, np.linalg.norm(b.eye - a.eye), b.splits[1], resized), ' | '.join(out))
