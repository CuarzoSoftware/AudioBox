#!/usr/bin/env python3
"""Smooth the per-recording analyses into per-key tables (targets.json).

Per key 21..108: cents (from equal temperament, A4 = 440), B, and at frequency knots (half octaves
from 27.5 Hz): the prompt and aftersound T60 (s), the aftersound's level (dB under the total) and the
partials' level at pp, mf and ff (dB, as recorded).
"""
import glob, json, math, sys
import numpy as np

src = sys.argv[1] if len(sys.argv) > 1 else 'an'
out = sys.argv[2] if len(sys.argv) > 2 else 'targets.json'
rs = [json.load(open(f))[0] for f in sorted(glob.glob(src + '/*.json'))]
KEYS = np.arange(21, 109)
KNOTS = 27.5 * 2 ** (np.arange(20) / 2.0)  # 27.5 Hz … 15.5 kHz
DYNS = ['pp', 'mf', 'ff']


def cents(r):
    return 1200 * math.log2(r['f0'] * math.sqrt(1 + r['B']) / (440 * 2 ** ((r['key'] - 69) / 12)))


def robust_smooth(x, y, w, xs, width, iters=3):
    """Weighted local-linear fit with a Gaussian kernel and Tukey reweighting of outliers."""
    x, y, w = np.asarray(x, float), np.asarray(y, float), np.asarray(w, float)
    rw = np.ones_like(y)
    res = np.zeros(len(xs))
    for it in range(iters):
        fitted = np.zeros_like(y)
        for target, store in ((x, fitted), (xs, res)):
            for i, t in enumerate(target):
                k = np.exp(-0.5 * ((x - t) / width) ** 2) * w * rw
                if k.sum() < 1e-9:
                    store[i] = np.nan
                    continue
                A = np.vstack([np.ones_like(x), x - t]).T
                Wk = k[:, None]
                sol, *_ = np.linalg.lstsq(A * np.sqrt(Wk), y * np.sqrt(k), rcond=None)
                store[i] = sol[0]
        r = y - fitted
        s = np.median(np.abs(r)) * 1.4826 + 1e-9
        u = r / (4.685 * s)
        rw = np.where(np.abs(u) < 1, (1 - u * u) ** 2, 0.0)
    return res


# ---- tuning and inharmonicity: keep the recordings whose pitch agrees with their label ----
kx, cy, by, wy = [], [], [], []
for r in rs:
    c = cents(r)
    if abs(c) > 40:
        continue
    npart = sum(1 for p in r['partials'] if p.get('t60a'))
    kx.append(r['key']); cy.append(c); by.append(math.log10(r['B'])); wy.append(1.0 if r['key'] < 96 else 0.4)
cents_s = robust_smooth(kx, cy, wy, KEYS, 2.0)
logB_s = robust_smooth(kx, by, wy, KEYS, 2.5)

# ---- decays and levels: points (key, log2 f) ----
pts = {'t60a': [], 't60b': [], 'after': []}
lv = {d: [] for d in DYNS}
for r in rs:
    if abs(cents(r)) > 40:
        continue
    for p in r['partials']:
        lf = math.log2(p['f'] / 27.5)
        if p['L0'] > p['floor'] + 12:
            lv[r['dyn']].append((r['key'], lf, p['L0'], 1.0))
        if not p.get('t60a') or p.get('err') is None:
            continue
        if p['usable'] < 0.3 or p['err'] > 30 or p['L0'] < p['floor'] + 25:
            continue
        w = 1.0 / (1.0 + p['err'] / 5.0) * min(1.0, p['usable'] / 2.0)
        a, b = p['t60a'], p['t60b']
        # a decay the note never finished (rate at the grid's bottom) says only "long"
        if b > 120:
            b = None
        if a > 120:
            a = None
        if a:
            pts['t60a'].append((r['key'], lf, math.log(a), w))
        if b and p.get('after') is not None and p['after'] > -50:
            pts['t60b'].append((r['key'], lf, math.log(b), w))
            pts['after'].append((r['key'], lf, p['after'], w))


def surface(points, kw=3.0, fw=0.5, iters=2):
    P = np.array(points)
    grid = np.full((len(KEYS), len(KNOTS)), np.nan)
    rw = np.ones(len(P))
    for it in range(iters):
        fitted = np.zeros(len(P))
        for i, (k, lf) in enumerate(P[:, :2]):
            wt = np.exp(-0.5 * ((P[:, 0] - k) / kw) ** 2 - 0.5 * ((P[:, 1] - lf) / fw) ** 2) * P[:, 3] * rw
            fitted[i] = np.sum(wt * P[:, 2]) / max(np.sum(wt), 1e-12)
        r = P[:, 2] - fitted
        s = np.median(np.abs(r)) * 1.4826 + 1e-9
        u = r / (4.685 * s)
        rw = np.where(np.abs(u) < 1, (1 - u * u) ** 2, 0.0)
    for i, k in enumerate(KEYS):
        for j, f in enumerate(KNOTS):
            lf = math.log2(f / 27.5)
            wt = np.exp(-0.5 * ((P[:, 0] - k) / kw) ** 2 - 0.5 * ((P[:, 1] - lf) / fw) ** 2) * P[:, 3] * rw
            if wt.sum() > 0.05:
                grid[i, j] = np.sum(wt * P[:, 2]) / np.sum(wt)
    return grid


t60a = np.exp(surface(pts['t60a']))
t60b = np.exp(surface(pts['t60b']))
after = surface(pts['after'])
levels = {d: surface(lv[d], kw=1.5, fw=0.35, iters=1) for d in DYNS}


def fill(grid, log=False):
    """NaNs: the nearest value along the frequency axis, then along keys."""
    g = np.log(grid) if log else grid.copy()
    for i in range(g.shape[0]):
        row = g[i]
        ok = ~np.isnan(row)
        if ok.any():
            g[i] = np.interp(np.arange(len(row)), np.where(ok)[0], row[ok])
    for j in range(g.shape[1]):
        col = g[:, j]
        ok = ~np.isnan(col)
        if ok.any():
            g[:, j] = np.interp(np.arange(len(col)), np.where(ok)[0], col[ok])
    return np.exp(g) if log else g


res = {
    'keys': KEYS.tolist(), 'knots': KNOTS.tolist(),
    'cents': cents_s.tolist(), 'B': (10 ** logB_s).tolist(),
    't60a': fill(t60a, True).tolist(), 't60b': fill(t60b, True).tolist(), 'after': fill(after).tolist(),
    'levels': {d: levels[d].tolist() for d in DYNS},
}
json.dump(res, open(out, 'w'))

# A summary
print('key  cents     B      | prompt T60 at knots f0..   | after T60 | after dB')
for i, k in enumerate(KEYS):
    if k % 6 != 0 and k not in (21, 108):
        continue
    f0 = 440 * 2 ** ((k - 69) / 12)
    js = [j for j, f in enumerate(KNOTS) if f >= f0 * 0.9][:6]
    print(f"{k:3d} {cents_s[i]:+6.1f} {10 ** logB_s[i]:.2e} | "
          + ' '.join(f"{res['t60a'][i][j]:5.1f}" for j in js) + ' | '
          + ' '.join(f"{res['t60b'][i][j]:5.1f}" for j in js) + ' | '
          + ' '.join(f"{res['after'][i][j]:5.1f}" for j in js))
print('levels (dB) at the first knots, pp / mf / ff')
for i, k in enumerate(KEYS):
    if k % 12 != 0:
        continue
    f0 = 440 * 2 ** ((k - 69) / 12)
    js = [j for j, f in enumerate(KNOTS) if f >= f0 * 0.9][:8]
    for d in DYNS:
        print(f"{k:3d} {d}: " + ' '.join('  nan' if np.isnan(levels[d][i][j]) else f"{levels[d][i][j]:5.0f}" for j in js))
