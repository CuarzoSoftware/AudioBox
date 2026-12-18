#!/usr/bin/env python3
"""Write Calibration.h from targets.json (build_tables.py) and, when given, corrections.json (compare.py).

usage: make_header.py targets.json [corrections.json [partials.json [residual.json]]] > ../Calibration.h

partials.json (correct.py --partials): per key and partial, the measured decays (0: not measured, the
knots' then) and the level corrections as recorded at pp, mf and ff, and the velocities that play
them.
"""
import json, math, sys
import numpy as np

t = json.load(open(sys.argv[1]))
corr = json.load(open(sys.argv[2])) if len(sys.argv) > 2 else None
part = json.load(open(sys.argv[3])) if len(sys.argv) > 3 else None
res = json.load(open(sys.argv[4])) if len(sys.argv) > 4 else None
keys = np.array(t['keys'])
knots = np.array(t['knots'])
cents = np.array(t['cents'])
logB = np.log10(np.array(t['B']))

# The top keys have two or three partials to measure: their tuning and inharmonicity continue the
# trend of the octave below (a straight line in log B, a gentle curve in cents).
fit = (keys >= 84) & (keys <= 98)
pb = np.polyfit(keys[fit], logB[fit], 1)
pc = np.polyfit(keys[fit], cents[fit], 1)
for i, k in enumerate(keys):
    if k > 98:
        logB[i] = np.polyval(pb, k)
        cents[i] = np.polyval(pc, k)
# The two lowest keys likewise (their fundamentals are too weak to place)
fitb = (keys >= 23) & (keys <= 30)
pbb = np.polyfit(keys[fitb], logB[fitb], 1)
pcb = np.polyfit(keys[fitb], cents[fitb], 1)
for i, k in enumerate(keys):
    if k < 23:
        logB[i] = np.polyval(pbb, k)
        cents[i] = np.polyval(pcb, k)
# A4 is the reference: the stretch is relative to it
cents -= cents[list(keys).index(69)]

t60a = np.array(t['t60a'])
t60b = np.array(t['t60b'])
after = np.array(t['after'])
# Physical bounds: the aftersound is no faster than the prompt sound, the prompt no slower than 40 s
t60a = np.clip(t60a, 0.15, 40.0)
t60b = np.clip(np.maximum(t60b, t60a * 1.05), 0.3, 90.0)
after = np.clip(after, -45.0, -1.0)

gain = np.zeros_like(t60a) if corr is None else np.array(corr['gain'])
hard = np.zeros(len(keys)) if corr is None else np.array(corr['hardness'])
level = np.zeros(len(keys)) if corr is None else np.array(corr['level'])


def residual_drive(res, offset, nb, fs=44100.0):
    """The drive per band (dB) that gives the measured power per bin (8192-point Hann) per band,
    in the model's scale (offset: model − recordings, dB). The bands leak into each other: solved
    by Levenberg–Marquardt on the error in dB."""
    n = 8192
    f = np.fft.rfftfreq(n, 1 / fs)[1:]
    edges = [62.5 * 2 ** i for i in range(nb + 1)]
    theta = 2 * np.pi * f / fs
    M = np.zeros((nb, nb))
    for b in range(nb):
        def side(fc, hp):  # Eighth-order Linkwitz–Riley: a fourth-order Butterworth, twice
            g = np.tan(np.pi * min(fc, fs * 0.48) / fs)
            s = 1j * np.tan(theta / 2) / g
            out = 1
            for q in (0.5412, 1.3066):
                out = out * np.abs((s * s if hp else 1) / (s * s + s / q + 1)) ** 4
            return out
        h2 = side(edges[b], True) * side(edges[b + 1], False)
        for i in range(nb):
            sel = (f >= edges[i]) & (f < edges[i + 1])
            M[i, b] = h2[sel].mean() * (1 / 3) * (np.hanning(n) ** 2).sum()
    out = np.full((3, len(res['db'][0]), nb), -200.0)
    for d in range(3):
        for k in range(len(res['db'][d])):
            db = np.array(res['db'][d][k], float)
            use = db > -150
            if not use.any():
                continue
            # Levenberg–Marquardt on the error in dB, over the drives' dB (so they stay positive)
            t = db[use] + offset
            Mu = M[use]
            u = np.where(use, db + offset, t.min() - 20) - 10 * np.log10(np.diag(M))
            def err(u):
                return 10 * np.log10(Mu @ 10 ** (u / 10) + 1e-30) - t
            lam = 1e-2
            e = err(u)
            for _ in range(200):
                P = Mu * 10 ** (u / 10)  # Each band's share, per measured band
                J = P / P.sum(axis=1, keepdims=True)  # d(dB_i)/d(u_b)
                step = np.linalg.solve(J.T @ J + lam * np.eye(nb), -J.T @ e)
                e2 = err(u + step)
                if (e2 ** 2).sum() < (e ** 2).sum():
                    u, e, lam = u + step, e2, lam * 0.5
                else:
                    lam *= 4
            # Bands with nothing recorded stay silent (only leaks bound them: the solver may raise them)
            gsq = np.where(use, 10 ** (np.minimum(u, (db + offset) - 10 * np.log10(np.diag(M)) + 20) / 10), 0.0)
            out[d, k] = np.where(gsq > 1e-30, 10 * np.log10(gsq + 1e-30), -200.0)
    return out.round(1)

def literal(v, fmt):
    # A float literal: '9f' isn't one, '9.f' is
    text = fmt.format(v)
    if text.endswith('f') and not any(c in text for c in '.e'):
        text = text[:-1] + '.f'
    return text


def row(values, fmt):
    return '{ ' + ', '.join(literal(v, fmt) for v in values) + ' }'


def table(name, values, fmt, comment):
    out = [f'/// {comment}', f'constexpr float {name}[Keys][Knots] {{']
    for i, k in enumerate(keys):
        out.append('    ' + row(values[i], fmt) + ',')
    out.append('};')
    return '\n'.join(out)


print('''/*
 * AudioBox Piano: what was measured (generated by calibration/make_header.py, don't edit).
 *
 * From the University of Iowa Electronic Music Studios' recordings of a grand piano (every key at
 * pp, mf and ff): each key's tuning and inharmonicity, and at frequency knots (half octaves from
 * 27.5 Hz) its partials' prompt and aftersound decay times and the aftersound's level. Then the
 * corrections that make the model's partials as loud as the recordings' (analysis by synthesis).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

namespace Piano::Calibration
{
''')
print('constexpr int Knots { %d };' % len(knots))
print('constexpr float FirstKnot { 27.5f }; ///< Hz, then half an octave each\n')
print('/// Each key\'s tuning (cents from equal temperament, A4 at 0): the stretch')
print('constexpr float Cents[Keys] ' + row(cents, '{:.2f}f') + ';\n')
print('/// Each key\'s inharmonicity, log10(B)')
print('constexpr float LogB[Keys] ' + row(logB, '{:.4f}f') + ';\n')
print(table('PromptT60', t60a, '{:.3g}f', 'The prompt sound\'s decay (T60, seconds)') + '\n')
print(table('AfterT60', t60b, '{:.3g}f', 'The aftersound\'s decay (T60, seconds)') + '\n')
print(table('AfterDb', after, '{:.1f}f', 'The aftersound\'s level under the sound\'s (dB)') + '\n')
print(table('GainDb', gain, '{:.1f}f', 'The partials\' level correction (dB)') + '\n')
print('/// Each key\'s hammer hardness correction (log10 of its stiffness)')
print('constexpr float Hardness[Keys] ' + row(hard, '{:.3f}f') + ';\n')
print('/// Each key\'s level correction (dB)')
print('constexpr float LevelDb[Keys] ' + row(level, '{:.2f}f') + ';\n')
PARTIALS = 96
if part:
    pa, pb, pd, pdb, vel = (np.array(part['t60a']), np.array(part['t60b']), np.array(part['after']), np.array(part['db']),
                            part['velocity'])
else:
    pa = pb = pd = np.zeros((len(keys), PARTIALS))
    pdb = np.zeros((3, len(keys), PARTIALS))
    vel = [0.3, 0.6, 0.9]


def ptable(name, values, fmt, comment):
    out = [f'/// {comment}', f'constexpr float {name}[Keys][Partials] {{']
    for i in range(len(keys)):
        out.append('    ' + row(values[i], fmt) + ',')
    out.append('};')
    return '\n'.join(out)


print('constexpr int Partials { %d }; ///< Measured per partial: the first ones of each key\n' % PARTIALS)
print('/// The velocities (0 … 1) that play as the recordings\' pp, mf and ff')
print('constexpr float DynamicVelocity[3] ' + row(vel, '{:.3f}f') + ';\n')
print(ptable('PartialPromptT60', pa, '{:.3g}f', 'Each partial\'s prompt decay (T60, s; 0: the knots\')') + '\n')
print(ptable('PartialAfterT60', pb, '{:.3g}f', 'Each partial\'s aftersound decay (T60, s; 0: the knots\')') + '\n')
print(ptable('PartialAfterDb', pd, '{:.1f}f', 'Each partial\'s aftersound level (dB under it; with its decays)') + '\n')
print('/// Each partial\'s level correction (dB) at pp, mf and ff')
print('constexpr float PartialDb[3][Keys][Partials] {')
for d in range(3):
    print('    {')
    for i in range(len(keys)):
        print('        ' + row(pdb[d][i], '{:.1f}f') + ',')
    print('    },')
print('};\n')
NB = 8
offset = part.get('offset', 0.0) if part else 0.0
print('constexpr int ResidualBands { %d }; ///< Octaves from 62.5 Hz\n' % NB)
drive = residual_drive(res, offset, NB) if res else np.full((3, len(keys), NB), -200.0)
rt60 = np.array(res['t60']) if res else np.full((len(keys), NB), 0.3)
print('/// The strike\'s broadband sound (the soundboard and the case answering the hammer), per octave')
print('/// band: the level of the white noise (-1…1) that drives the band\'s filter (an eighth-order')
print('/// Linkwitz–Riley high pass and low pass at its edges) as the hammer hits (dB) at pp, mf and ff, so that the bands')
print('/// together, leaks included, have what the recordings have between their partials')
print('constexpr float ResidualDb[3][Keys][ResidualBands] {')
for d in range(3):
    print('    {')
    for i in range(len(keys)):
        print('        ' + row(drive[d][i], '{:.1f}f') + ',')
    print('    },')
print('};\n')
print('/// How fast it fades (T60, s)')
print('constexpr float ResidualT60[Keys][ResidualBands] {')
for i in range(len(keys)):
    print('    ' + row(rt60[i], '{:.2f}f') + ',')
print('};\n')
print('}')
