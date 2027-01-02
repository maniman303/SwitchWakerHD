#!/usr/bin/env python3
"""Offline replica of the sun-shadow mask (needs numpy): rebuilds the mask from a shadowprobe's own
depth, shadow maps and matrices, so a stage can be swapped and measured without the console.

  mask_sim.py PROBE.bin        replica against the captured mask, per cascade
"""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from probe_new import load_new  # noqa: E402

MW, MH = 640, 360


def norm(v):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-20)


class Frame:
    def __init__(self, f):
        s = f['surfs']
        self.st = st = next(x for x in f['states'] if x.get('step') == f['step'] - 1)
        d = s[('F500E000', 0)]
        self.depth = np.frombuffer(d['raw'], '<f4').reshape(d['ih'], d['iw']).astype(np.float64)
        self.maps = [np.frombuffer(s[('218FC800', l)]['raw'], '<u2').reshape(2048, 2048) for l in range(3)]
        self.mask = {k: np.frombuffer(s[(k, 0)]['raw'], 'u1').reshape(s[(k, 0)]['ih'], s[(k, 0)]['iw'], 4)[..., 1] / 255.0
                     for k in ('F415B800', 'F42C2000')}
        self.M = [np.array(st['m%d' % l]).reshape(4, 4) for l in range(3)]
        self.eye = np.array(st['eye'])
        fw = norm(np.array(st['center']) - self.eye)
        r = norm(np.cross(fw, np.array(st['up'])))
        self.R = np.stack([r, np.cross(r, fw), -fw])  # rows: view axes in world space
        self.t = np.tan(np.radians(st['fov']) / 2)
        self.asp, self.near, self.far = st['aspect'], st['near'], st['far']
        self.splits = st['splits']

    def viewz(self, d):
        return self.near / (1 - d * (self.far - self.near) / self.far)

    def view(self, u, v, d):
        z = self.viewz(d)
        return np.stack([(2 * u - 1) * self.asp * self.t * z, (1 - 2 * v) * self.t * z, -z], -1)

    def world(self, P):
        return P @ self.R + self.eye

    def project(self, W):
        P = (W - self.eye) @ self.R.T
        z = -P[..., 2]
        return 0.5 + 0.5 * P[..., 0] / (z * self.asp * self.t), 0.5 - 0.5 * P[..., 1] / (z * self.t), z


def sun_dir(fr):
    """World direction towards the sun: depth grows away from it."""
    return -norm(fr.M[2][2, :3])


def receiver(fr, offset=True):
    """New/Stability mode's receiver: interpolated centre depth, one-texel normal, game normal offset."""
    D = np.pad(fr.depth, ((0, 1), (0, 1)), mode='edge')
    j, i = np.mgrid[0:MH, 0:MW] * 2
    g = lambda a, b: D[np.minimum(j + b, 719), np.minimum(i + a, 1279)]
    c = (g(0, 0) + g(1, 0) + g(0, 1) + g(1, 1)) / 4
    dx = (g(1, 0) + g(2, 0) + g(1, 1) + g(2, 1)) / 4
    dy = (g(0, 1) + g(1, 1) + g(0, 2) + g(1, 2)) / 4
    u, v = (i + 1) / 1280, (j + 1) / 720
    P = fr.view(u, v, c)
    N = norm(np.cross(fr.view(u + 1 / 1280, v, dx) - P, fr.view(u, v + 1 / 720, dy) - P))
    N = np.where((N * P).sum(-1, keepdims=True) > 0, -N, N)  # towards the camera
    L = fr.R @ sun_dir(fr)
    grazing = np.clip(1 - np.abs(N @ L), 0, 1) ** 9
    return P, N, (P + 20 * grazing[..., None] * N if offset else P)


def pcf(mp, size, x, y, ref):
    """Hardware 2x2 depth compare at texel coordinates x, y (texel centres at .5)."""
    x, y = x - .5, y - .5
    x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
    fx, fy = x - x0, y - y0
    r = np.clip(ref, 0, 1) * 65535
    t = lambda a, b: (r <= mp[np.clip(y0 + b, 0, 2047), np.clip(x0 + a, 0, 2047)]).astype(np.float64)
    return (t(0, 0) * (1 - fx) + t(1, 0) * fx) * (1 - fy) + (t(0, 1) * (1 - fx) + t(1, 1) * fx) * fy


def ddx(a):
    d = np.zeros_like(a)
    d[:, 0::2] = d[:, 1::2] = a[:, 1::2] - a[:, 0::2]
    return d


def ddy(a):
    d = np.zeros_like(a)
    d[0::2] = d[1::2] = a[1::2] - a[0::2]
    return d


def lookup(fr, l, V, footprint=True, bias_scale=1.0):
    """wwhdShadowKernel of area_sample.h for layer l at view-space receivers V (MH x MW x 3)."""
    M, size = fr.M[l], 2048 if l == 0 else 1024
    W = fr.world(V)
    q = W @ M[:3, :3].T + M[:3, 3]
    x, y, w = q[..., 0] * size, q[..., 1] * size, q[..., 2]
    strength, taps = (1.25, 12) if l == 0 else (1.5, 8)
    dxx, dxy, dyx, dyy, wx, wy = ddx(x), ddx(y), ddy(x), ddy(y), ddx(w), ddy(w)
    for a, b in ((dxx, dxy), (dyx, dyy)):
        k = np.minimum(1, (taps + 1) / np.maximum(np.hypot(a, b), 1e-9))
        a *= k
        b *= k
    det = dxx * dyy - dxy * dyx
    tr = dxx**2 + dxy**2 + dyx**2 + dyy**2
    disc = np.sqrt(np.maximum(tr * tr - 4 * det * det, 0))
    lmax = (tr + disc) / 2
    smax, smin = np.sqrt(lmax), np.sqrt(np.maximum((tr - disc) / 2, 0))
    rad = np.full_like(smax, 1.0 if l == 0 else 1.5)
    rad = np.where(smax > 2, np.maximum(rad, 1 + strength * (smax - 2) / 2), rad)
    if l < 2:
        rad = np.where(smax <= 5, np.maximum(rad, 2), rad)
    sdet = np.where(np.abs(det) < 1e-12, 1, det)
    gu, gv = (dyy * wx - dxy * wy) / sdet, (dxx * wy - dyx * wx) / sdet
    bias = np.where(np.abs(det) < 1e-12, 2 / 65535, np.minimum((np.abs(gu) + np.abs(gv)) * rad + 2 / 65535, .005))
    ref = w - bias * bias_scale
    tap = lambda ox, oy: pcf(fr.maps[l], size, x + ox, y + oy, ref)
    box5 = (tap(0, 0) + tap(-1, 0) + tap(1, 0) + tap(0, -1) + tap(0, 1)) / 5
    box4 = (tap(-.5, -.5) + tap(.5, -.5) + tap(-.5, .5) + tap(.5, .5)) / 4
    if not footprint:
        return (box5 if l < 2 else box4), W, (x, y), smax
    m00, m01, m11 = dxx**2 + dyx**2, dxx * dxy + dyx * dyy, dxy**2 + dyy**2
    v0, v1 = np.stack([m01, lmax - m00], -1), np.stack([lmax - m11, m01], -1)
    ax = norm(np.where(((v1**2).sum(-1) > (v0**2).sum(-1))[..., None], v1, v0))
    d1 = np.clip(strength * (smax - 2) / (taps - 1), 0, 1)
    d2 = np.where(smin > 2, np.clip(strength * (smin - 2), 0, 1), 0)
    wide = 0
    for o2 in (-.5, .5):
        for n in range(taps):
            o1 = (n - (taps - 1) / 2) * d1
            wide = wide + tap(ax[..., 0] * o1 - ax[..., 1] * o2 * d2, ax[..., 1] * o1 + ax[..., 0] * o2 * d2)
    wide = wide / (2 * taps)
    lim = 4.5 if l < 2 else 2 + 1 / strength
    s = np.clip(smax - (lim - .5), 0, 1)
    s = s * s * (3 - 2 * s)
    return (box5 if l < 2 else box4) * (1 - s) + wide * s, W, (x, y), smax


def raw_mask(fr, footprint=True, offset=True, bias_scale=1.0, crossfade=True):
    P, _, V = receiver(fr, offset)
    z = -P[..., 2]
    s1, s2 = fr.splits[1], fr.splits[2]
    lit = [lookup(fr, l, V, footprint, bias_scale)[0] for l in range(3)]
    half = max(2, .1 * s1)
    w = np.clip((z - (s1 - half)) / (2 * half), 0, 1)
    w = w * w * (3 - 2 * w) if crossfade else (z > s1).astype(float)
    out = np.where(z <= s2, lit[0] * (1 - w) + lit[1] * w, lit[2])
    layer = (z > s1).astype(int) + (z > s2)
    return out, layer, z


def blur(m):
    """The game's separable 3-tap Gaussian: taps 0, +-1.3636 (bilinear), weights 5/17, 6/17."""
    for ax in (1, 0):
        sh = lambda k: np.take(m, np.clip(np.arange(m.shape[ax]) + k, 0, m.shape[ax] - 1), ax)
        f = 15 / 11 - 1
        m = m * 5 / 17 + 6 / 17 * (sh(1) * (1 - f) + sh(2) * f + sh(-1) * (1 - f) + sh(-2) * f)
    return m


def bilinear(img, u, v):
    h, w = img.shape
    x, y = u * w - .5, v * h - .5
    x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
    fx, fy = x - x0, y - y0
    t = lambda a, b: img[np.clip(y0 + b, 0, h - 1), np.clip(x0 + a, 0, w - 1)]
    return (t(0, 0) * (1 - fx) + t(1, 0) * fx) * (1 - fy) + (t(0, 1) * (1 - fx) + t(1, 1) * fx) * fy


def report(name, a, b, sel):
    e = np.abs(a - b)[sel]
    print('  %-34s mean|err| %.4f  >0.1: %.2f%%  >0.25: %.2f%%' % (name, e.mean(), 100 * (e > .1).mean(), 100 * (e > .25).mean()))


if __name__ == '__main__':
    frames = [Frame(f) for f in load_new(sys.argv[1])[:2]]
    for k, fr in enumerate(frames):
        raw, layer, z = raw_mask(fr)
        ok = z < 3000
        print('frame', k, 'pixels per layer', np.bincount(layer.ravel(), minlength=3))
        report('raw vs F42C', raw, fr.mask['F42C2000'], ok)
        report('raw vs F415', raw, fr.mask['F415B800'], ok)
        b = blur(raw)
        report('blurred vs F42C', b, fr.mask['F42C2000'], ok)
        report('blurred vs F415', b, fr.mask['F415B800'], ok)
        for l in range(3):
            report('blurred vs F415, layer %d' % l, b, fr.mask['F415B800'], ok & (layer == l))
        report('no change reference (0.5)', np.full_like(raw, .5), fr.mask['F415B800'], ok)
