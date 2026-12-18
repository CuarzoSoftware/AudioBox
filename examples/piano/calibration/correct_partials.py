#!/usr/bin/env python3
"""Analysis by synthesis, partial by partial: every key's partials as loud as the recordings' at pp,
mf and ff, decaying as theirs.

    correct_partials.py recordings-an/ [model-an/ partials.json] > partials.json

Without the model's analyses: the decays measured from the recordings (each partial of each key,
the median of the dynamics whose fit is good) and no level corrections. With them: each partial's
level correction moves by the difference (model − recording, after one offset for the whole
instrument, printed: the output's trim), and each decay by the ratio of the times measured from
the recording and from the model. Partials the recording has under its noise only come down if
the model's are above it.
"""
import glob, json, math, sys
import numpy as np

KEYS = list(range(21, 109))
P = 96
DYNS = ['pp', 'mf', 'ff']
STEP = 0.85  # Of each difference, per pass


def load(d):
    r = {}
    for f in glob.glob(d + '/*.json'):
        try:
            x = json.load(open(f))[0]
        except Exception:
            continue
        r[(x['key'], x['dyn'])] = x
    return r


def labeled(x):
    f = 440 * 2 ** ((x['key'] - 69) / 12)
    return abs(1200 * math.log2(x['f0'] * math.sqrt(1 + x['B']) / f)) < 40


def good_fit(p, strict=True):
    return (p.get('t60a') and p.get('err') is not None and p['err'] < (5 if strict else 8)
            and p['usable'] >= (0.5 if strict else 0.3) and p['L0'] > p['floor'] + (25 if strict else 12) and p['t60a'] < 120)


rec = load(sys.argv[1])
mod = load(sys.argv[2]) if len(sys.argv) > 3 else None
prev = json.load(open(sys.argv[3])) if len(sys.argv) > 3 else None

if prev is None:
    t60a = np.zeros((88, P)); t60b = np.zeros((88, P)); after = np.zeros((88, P))
    for i, k in enumerate(KEYS):
        for n in range(1, P + 1):
            fits = []
            for d in DYNS:
                x = rec.get((k, d))
                if not x or not labeled(x):
                    continue
            if n in px and good_fit(px[n], False) and good_fit(py[n], False):
                for p in x['partials']:
                    if p['n'] == n and good_fit(p):
                        fits.append(p)
            if not fits:
                continue
            a = float(np.median([p['t60a'] for p in fits]))
            withb = [p for p in fits if p.get('after') is not None and p['t60b'] < 150]
            if withb:
                b = float(np.median([p['t60b'] for p in withb]))
                aft = float(np.median([p['after'] for p in withb]))
            else:
                b, aft = a * 1.5, -40.0
            t60a[i, n - 1] = min(max(a, 0.1), 40.0)
            t60b[i, n - 1] = min(max(b, t60a[i, n - 1] * 1.05), 90.0)
            after[i, n - 1] = min(max(aft, -45.0), -1.0)
    out = {'t60a': t60a.round(3).tolist(), 't60b': t60b.round(3).tolist(), 'after': after.round(1).tolist(),
           'db': np.zeros((3, 88, P)).tolist(), 'velocity': [0.3, 0.6, 0.9]}
    print('measured decays: %d partials' % int((t60a > 0).sum()), file=sys.stderr)
    json.dump(out, sys.stdout)
    sys.exit(0)

t60a = np.array(prev['t60a']); t60b = np.array(prev['t60b']); after = np.array(prev['after'])
db = np.array(prev['db'])

# One offset for the whole instrument: the median difference of the partials both have clearly
diffs = []
for (k, d), x in rec.items():
    y = mod.get((k, d))
    if not y or not labeled(x):
        continue
    py = {p['n']: p for p in y['partials']}
    for p in x['partials']:
        if p['n'] in py and p['L0'] > p['floor'] + 20:
            diffs.append(py[p['n']]['L0'] - p['L0'])
offset = float(np.median(diffs))
print('offset (model − recordings): %+.2f dB' % offset, file=sys.stderr)

errs = []
ratios_a = {}; ratios_b = {}; after_d = {}
for di, d in enumerate(DYNS):
    for i, k in enumerate(KEYS):
        x, y = rec.get((k, d)), mod.get((k, d))
        if not x or not y or not labeled(x):
            continue
        px = {p['n']: p for p in x['partials']}
        py = {p['n']: p for p in y['partials']}
        change = np.full(P, np.nan)
        for n in range(1, P + 1):
            if n not in py:
                continue
            m = py[n]['L0'] - offset
            if n in px and px[n]['L0'] > px[n]['floor'] + 10:
                change[n - 1] = m - px[n]['L0']
                errs.append(abs(change[n - 1]))
            else:
                # The recording has it under its noise: only too loud is wrong
                floor = px[n]['floor'] if n in px else (x['partials'][-1]['floor'] if x['partials'] else -100)
                if m > floor + 5:
                    change[n - 1] = m - (floor + 5)
            # Decays, where both fits are good
            # Not measured before (the knots' decays): from now on, the recording's own
            if n in px and good_fit(px[n], False) and t60a[i, n - 1] == 0:
                t60a[i, n - 1] = min(max(px[n]['t60a'], 0.1), 40.0)
                b = px[n]['t60b'] if px[n].get('after') is not None and px[n]['t60b'] < 150 else px[n]['t60a'] * 1.5
                t60b[i, n - 1] = min(max(b, t60a[i, n - 1] * 1.05), 90.0)
                after[i, n - 1] = min(max(px[n]['after'] if px[n].get('after') is not None else -40.0, -45.0), -1.0)
            # Measured: by how much the model's decays differ, where both fits are good
            elif n in px and good_fit(px[n], False) and good_fit(py[n], False):
                ratios_a.setdefault((i, n - 1), []).append(math.log(px[n]['t60a'] / py[n]['t60a']))
                if px[n].get('after') is not None and py[n].get('after') is not None and px[n]['t60b'] < 150 and py[n]['t60b'] < 150:
                    ratios_b.setdefault((i, n - 1), []).append(math.log(px[n]['t60b'] / py[n]['t60b']))
                    after_d.setdefault((i, n - 1), []).append(px[n]['after'] - py[n]['after'])
        ok = ~np.isnan(change)
        db[di, i, ok] -= STEP * np.clip(change[ok], -30, 30)

db = np.clip(db, -40, 25)

for (i, n), v in ratios_a.items():
    if t60a[i, n] > 0:
        t60a[i, n] = min(max(t60a[i, n] * math.exp(STEP * np.clip(np.median(v), -1.5, 1.5)), 0.1), 40.0)
for (i, n), v in ratios_b.items():
    if t60b[i, n] > 0:
        t60b[i, n] = min(max(t60b[i, n] * math.exp(STEP * np.clip(np.median(v), -1.5, 1.5)), t60a[i, n] * 1.05), 90.0)
for (i, n), v in after_d.items():
    if t60a[i, n] > 0:
        after[i, n] = min(max(after[i, n] + STEP * np.clip(np.median(v), -15, 15), -45.0), -1.0)

print('partials compared: %d, mean |difference| %.2f dB, median %.2f dB, within 3 dB: %.1f %%' %
      (len(errs), np.mean(errs), np.median(errs), 100 * np.mean(np.array(errs) <= 3)), file=sys.stderr)
json.dump({'t60a': t60a.round(3).tolist(), 't60b': t60b.round(3).tolist(), 'after': after.round(1).tolist(),
           'db': db.round(2).tolist(), 'velocity': prev['velocity'], 'offset': offset}, sys.stdout)
