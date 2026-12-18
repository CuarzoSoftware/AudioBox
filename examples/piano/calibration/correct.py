#!/usr/bin/env python3
"""Analysis by synthesis: compare the model's notes with the recordings, both analyzed by analyze.py,
and correct the partials' levels.

    piano-test --calibrate model/          every key at pp, mf and ff, dry
    analyze.py (each file) → model-an/     as for the recordings
    correct.py recordings-an/ model-an/ targets.json [corrections.json] > corrections.json
    make_header.py targets.json corrections.json > ../Calibration.h

The mf and ff notes are compared (the pp recordings are too close to the room's noise). Per key, the
level of the whole note (`level`, dB, relative to the instrument's median), and per key and
half-octave knot the partials' levels against the note's (`gain`). Both are smoothed across keys and
frequencies: one recording is one piano's one note, the smoothing keeps the instrument's character
and leaves its accidents. Corrections add to the ones given (iterate until they settle).
"""
import glob, json, math, sys
import numpy as np


def load(d):
    r = {}
    for f in glob.glob(d + '/*.json'):
        try:
            x = json.load(open(f))[0]
        except Exception:
            continue
        r[(x['key'], x['dyn'])] = x
    return r


rec = load(sys.argv[1])
mod = load(sys.argv[2])
targets = json.load(open(sys.argv[3]))
prev = json.load(open(sys.argv[4])) if len(sys.argv) > 4 else None
keys = np.array(targets['keys'])
knots = np.array(targets['knots'])
K, N = len(keys), len(knots)
step = float(sys.argv[5]) if len(sys.argv) > 5 else 0.8   # How much of the difference to correct


def power_db(values):  # noqa
    return 10 * math.log10(sum(10 ** (v / 10) for v in values) + 1e-30)


def knot_of(f):
    return 2 * math.log2(f / knots[0])


# Per key: the level difference of the whole note; per (key, knot): the partials' difference after it
level = np.full(K, np.nan)
diff_sum = np.zeros((K, N))
diff_w = np.zeros((K, N))

for i, k in enumerate(keys):
    levels = []
    for dyn in ('mf', 'ff'):
        a, b = rec.get((int(k), dyn)), mod.get((int(k), dyn))
        if not a or not b:
            continue
        # A recording more than 40 cents off its name is mislabeled (build_tables.py drops it too)
        f = 440 * 2 ** ((k - 69) / 12)
        if abs(1200 * math.log2(a['f0'] / f)) > 40:
            continue
        pa = {p['n']: p for p in a['partials'] if p.get('L0') is not None}
        pb = {p['n']: p for p in b['partials'] if p.get('L0') is not None}
        common = [n for n in pa if n in pb and pa[n]['L0'] - pa[n]['floor'] > 15]
        if len(common) < 1:
            continue
        la = power_db([pa[n]['L0'] for n in common])
        # The note's level difference: the partials' differences, weighted as below
        ws = [1.0 / (1.0 + math.exp(-(pa[n]['L0'] - la + 30) / 5)) for n in common]
        ds = [pb[n]['L0'] - pa[n]['L0'] for n in common]
        lvl = float(np.average(ds, weights=ws))
        levels.append(lvl)
        for n, w, raw in zip(common, ws, ds):
            # The partial's share of the note, in the model against the recording
            d = raw - lvl
            x = knot_of(pa[n]['f'])
            # Louder partials weigh more (the quiet ones are mostly noise)
            j = int(math.floor(x))
            t = x - j
            for jj, ww in ((j, 1 - t), (j + 1, t)):
                if 0 <= jj < N:
                    diff_sum[i, jj] += w * ww * np.clip(d, -25, 25)
                    diff_w[i, jj] += w * ww
    if levels:
        level[i] = np.mean(levels)


def smooth_keys(values, weights, sigma):
    out = np.zeros_like(values)
    for i in range(len(values)):
        g = np.exp(-0.5 * ((np.arange(len(values)) - i) / sigma) ** 2) * weights
        out[i] = (g * values).sum() / max(g.sum(), 1e-9)
    return out


ok = ~np.isnan(level)
lv = np.where(ok, level, 0.0)
lv = smooth_keys(lv, ok.astype(float), 3.0)
lv -= np.median(lv)
print('level spread (dB): %.1f … %.1f' % (lv.min(), lv.max()), file=sys.stderr)

# Smooth in keys (σ 4 keys) and knots (σ 1 knot)
d = np.where(diff_w > 0, diff_sum / np.maximum(diff_w, 1e-9), 0.0)
ds = np.zeros_like(d)
ws = np.zeros_like(d)
for i in range(K):
    gk = np.exp(-0.5 * ((np.arange(K) - i) / 4.0) ** 2)
    for j in range(N):
        gj = np.exp(-0.5 * ((np.arange(N) - j) / 1.0) ** 2)
        g = np.outer(gk, gj) * diff_w
        ds[i, j] = (g * d).sum() / max(g.sum(), 1e-9)
        ws[i, j] = g.sum()
# Where nothing was measured (above a key's partials, below its fundamental): the nearest knot's
for i in range(K):
    have = np.where(ws[i] > 0.3)[0]
    if len(have) == 0:
        ds[i] = 0
        continue
    for j in range(N):
        if ws[i, j] <= 0.3:
            ds[i, j] = ds[i, have[np.argmin(abs(have - j))]]
    # Each key's corrections average to zero over the partials measured: the level is `level`'s
    ds[i] -= np.average(ds[i, have], weights=ws[i, have])

print('gain spread (dB): %.1f … %.1f, rms %.1f' % (ds.min(), ds.max(), math.sqrt((ds ** 2).mean())), file=sys.stderr)

gain = -step * ds
level_c = -step * lv
if prev:
    gain += np.array(prev['gain'])
    level_c += np.array(prev['level'])
gain = np.clip(gain, -15, 15)
level_c = np.clip(level_c, -15, 15)
hard = np.array(prev['hardness']) if prev else np.zeros(K)

json.dump({'gain': gain.round(2).tolist(), 'level': level_c.round(2).tolist(), 'hardness': hard.round(3).tolist()},
          sys.stdout)
