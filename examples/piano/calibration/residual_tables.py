#!/usr/bin/env python3
"""The strike's broadband sound (the soundboard and the case answering the hammer): per key, octave
band and dynamic, its level when the hammer hits and how fast it fades, from the energy the
recordings have between their partials, above their background noise.

    residual_tables.py residual_rec.json [residual_model.json] > residual.json

residual_rec.json: per recording, that energy per octave band (62.5 Hz … 16 kHz) and time span, as
the tools measured it (power per bin of 8192-point Hann windows, as recorded).
residual_model.json: the same, measured in the model's renders without it (in the recordings'
scale): what the model already has there is left out.
"""
import json, math, sys
import numpy as np

SPANS = [(0, .05), (.05, .2), (.2, .5), (.5, 1), (1, 2), (2, 4)]
WIN = 8192 / 44100.0
DYNS = ['pp', 'mf', 'ff']
KEYS = list(range(21, 109))
NB = 8

rec = json.load(open(sys.argv[1]))
if len(sys.argv) > 2:  # What the model already has: only the rest is added
    have = {(r['key'], r['dyn']): r['res'] for r in json.load(open(sys.argv[2]))}
    for r in rec:
        m = have.get((r['key'], r['dyn']))
        if m is None:
            continue
        r['res'] = [[(10 * math.log10(10 ** (v / 10) - 10 ** (m[s][b] / 10)) if v is not None and v > m[s][b] + 1 else None)
                     for b, v in enumerate(row)] for s, row in enumerate(r['res'])]
l0 = {d: np.full((88, NB), np.nan) for d in DYNS}
t60 = np.full((88, NB), np.nan)
t60w = np.zeros((88, NB))
for r in rec:
    i = r['key'] - 21
    for b in range(NB):
        pts = [((a + c) / 2 + WIN / 2, r['res'][s][b]) for s, (a, c) in enumerate(SPANS[:4]) if r['res'][s][b] is not None]
        if not pts:
            continue
        if len(pts) >= 2:
            t = np.array([p[0] for p in pts]); y = np.array([p[1] for p in pts])
            slope, icpt = np.polyfit(t, y, 1)
            if slope < -1:
                T = min(max(-60 / slope, 0.05), 3.0)
                t60[i, b] = T if np.isnan(t60[i, b]) else (t60[i, b] * t60w[i, b] + T) / (t60w[i, b] + 1)
                t60w[i, b] += 1
            l0[r['dyn']][i, b] = pts[0][1] + (-slope * (pts[0][0]) if slope < -1 else 0.0)
        else:
            l0[r['dyn']][i, b] = pts[0][1]

def smooth(a, width=3):
    out = np.full_like(a, np.nan)
    for i in range(a.shape[0]):
        for b in range(a.shape[1]):
            v = [a[j, b] for j in range(max(0, i - width), min(a.shape[0], i + width + 1)) if not np.isnan(a[j, b])]
            if v: out[i, b] = np.median(v)
    return out

T = smooth(t60, 4)
for b in range(NB):  # Keys with nothing: the band's median
    med = np.nanmedian(T[:, b]) if not np.all(np.isnan(T[:, b])) else 0.3
    T[np.isnan(T[:, b]), b] = med
L = {}
for d in DYNS:
    L[d] = smooth(l0[d], 3)
    known = np.where(~np.all(np.isnan(L[d]), axis=1))[0]
    for i in np.where(np.all(np.isnan(L[d]), axis=1))[0]:  # Keys with no recording: the nearest that has one
        if len(known):
            L[d][i] = L[d][known[np.argmin(np.abs(known - i))]]
    L[d][np.isnan(L[d])] = -200.0
json.dump({'t60': np.round(T, 3).tolist(), 'db': [np.round(L[d], 1).tolist() for d in DYNS]}, sys.stdout)
for d in DYNS:
    print(d, 'C4 band levels (dB):', np.round(L[d][39], 1), file=sys.stderr)
print('C4 T60 (s):', np.round(T[39], 2), file=sys.stderr)
print('C2 T60 (s):', np.round(T[15], 2), file=sys.stderr)
