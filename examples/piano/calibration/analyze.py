#!/usr/bin/env python3
"""Analyze Iowa MIS piano notes: f0, B, per-partial level and two-stage decay.

usage: analyze.py out.json file.aiff [file.aiff ...]
"""
import json, math, subprocess, sys, os
import numpy as np

NAMES = {'C': 0, 'Db': 1, 'D': 2, 'Eb': 3, 'E': 4, 'F': 5, 'Gb': 6, 'G': 7, 'Ab': 8, 'A': 9, 'Bb': 10, 'B': 11}


def key_of(name):
    # Piano.ff.Bb0.aiff
    note = name.split('.')[2]
    octave = int(note[-1])
    pitch = NAMES[note[:-1]]
    return 12 * (octave + 1) + pitch


def load(path):
    raw = subprocess.run(['sox', path, '-t', 'raw', '-e', 'float', '-b', '32', '-c', '2', '-r', '44100', '-'],
                         capture_output=True, check=True).stdout
    x = np.frombuffer(raw, dtype=np.float32).reshape(-1, 2).astype(np.float64)
    return x, 44100.0


def onset(m, fs):
    """Where the note starts: the first sample at a tenth of the peak, backed up (30 ms at most) to
    where it rises from the noise. Over 80 Hz only: some recordings start with a rumble that would
    hide where (the backing up walked through it, hundreds of ms early)."""
    n = min(len(m), int(10 * fs))
    X = np.fft.rfft(m[:n])
    X[np.fft.rfftfreq(n, 1 / fs) < 80] = 0
    env = np.abs(np.fft.irfft(X, n))
    w = max(1, int(0.001 * fs))
    env = np.convolve(env, np.ones(w) / w, mode='same')
    peak = env.max()
    idx = int(np.argmax(env > peak * 0.1))
    start, limit, thr = idx, max(0, idx - int(0.03 * fs)), peak * 0.01
    while start > limit and env[start] > thr:
        start -= 1
    return max(0, start - int(0.001 * fs))


def fit_f0_B(m, fs, key):
    f_nom = 440.0 * 2 ** ((key - 69) / 12)
    seg = m[int(0.05 * fs): int(0.05 * fs) + int(min(3.0, max(1.0, 400 / f_nom)) * fs)]
    n = len(seg)
    nfft = 1 << int(math.ceil(math.log2(n * 4)))
    spec = np.abs(np.fft.rfft(seg * np.hanning(n), nfft))
    freqs = np.fft.rfftfreq(nfft, 1 / fs)
    db = 20 * np.log10(spec + 1e-12)
    # Comb search: the f0 and B whose partials land on the most energy (log spectrum, smoothed)
    from numpy.lib.stride_tricks import sliding_window_view
    lsp = np.log(spec + spec.max() * 1e-6)
    K = int(min(40, 8000 / f_nom))
    ks = np.arange(1, max(K, 2) + 1, dtype=float)
    best = None
    for B in np.exp(np.linspace(np.log(2e-5), np.log(6e-2), 160)):
        stretch = ks * np.sqrt(1 + B * ks * ks)
        for c in np.linspace(-45, 45, 91):
            f = f_nom * 2 ** (c / 1200) / math.sqrt(1 + B)  # f1 = f_nom * 2^(c/1200)
            fk = f * stretch
            sel = fk < min(9000, fs * 0.45)
            if sel.sum() < 2:
                continue
            idx = np.round(fk[sel] / (freqs[1] - freqs[0])).astype(int)
            score = np.mean(np.maximum(np.maximum(lsp[idx], lsp[idx - 1]), lsp[idx + 1]))
            if best is None or score > best[0]:
                best = (score, f, B)
    _, f0, B = best
    found = []
    maxn = int(min(60, 0.45 * fs / f_nom))
    for it in range(3):
        found = []
        for k in range(1, maxn + 1):
            fk = k * f0 * math.sqrt(1 + B * k * k)
            if fk > 16000:
                break
            win = fk * 0.004 + 1.5
            lo, hi = np.searchsorted(freqs, fk - win), np.searchsorted(freqs, fk + win)
            if hi <= lo + 2:
                continue
            j = lo + int(np.argmax(spec[lo:hi]))
            if j <= 0 or j >= len(spec) - 1:
                continue
            # parabolic interpolation on dB
            a, b, c = db[j - 1], db[j], db[j + 1]
            d = 0.5 * (a - c) / (a - 2 * b + c) if (a - 2 * b + c) != 0 else 0
            fpk = freqs[j] + d * (freqs[1] - freqs[0])
            # significance: peak above local median
            loc = np.median(db[max(0, lo - 20): hi + 20])
            if b - loc > 15:
                found.append((k, fpk, b))
        if len(found) < 3:
            break
        ks = np.array([f[0] for f in found], dtype=float)
        fs_ = np.array([f[1] for f in found])
        # (f/k)^2 = f0^2 + f0^2 B k^2  -> linear in k^2
        A = np.vstack([np.ones_like(ks), ks ** 2]).T
        w = 1.0 / ks  # trust low partials more
        sol, *_ = np.linalg.lstsq(A * w[:, None], (fs_ / ks) ** 2 * w, rcond=None)
        f0 = math.sqrt(max(sol[0], 1.0))
        B = max(sol[1] / sol[0], 1e-6)
    return f0, B, found



def stft_power(m, fs, frame, hop):
    win = np.hanning(frame)
    n = 1 + max(0, (len(m) - frame) // hop)
    idx = np.arange(frame)[None, :] + hop * np.arange(n)[:, None]
    frames = m[idx] * win
    return np.abs(np.fft.rfft(frames, axis=1)) ** 2 / (win.sum() ** 2 / 4), np.fft.rfftfreq(frame, 1 / fs)


def partial_track(P, freqs, fk, halfwidth):
    lo, hi = np.searchsorted(freqs, fk - halfwidth), np.searchsorted(freqs, fk + halfwidth) + 1
    return P[:, lo:hi].sum(axis=1)


R_GRID = np.exp(np.linspace(np.log(0.02), np.log(150.0), 60))  # power decay rates (1/s): t60 = 13.8/r


def fit_two(t, p, floor):
    """p(t) ~ a e^{-r1 t} + b e^{-r2 t} (+ floor), r1 >= r2. Error in dB. Returns a, r1, b, r2, err."""
    best = None
    lp = 10 * np.log10(p)
    E = np.exp(-np.outer(R_GRID, t))  # [R, T]
    w = 1.0 / p
    for i in range(len(R_GRID)):
        for j in range(i + 1):
            e1, e2 = E[i], E[j]  # r_i >= r_j
            # weighted LS for a, b with weights 1/p (relative error)
            A11 = np.sum(w * w * e1 * e1); A12 = np.sum(w * w * e1 * e2); A22 = np.sum(w * w * e2 * e2)
            y = p - floor
            b1 = np.sum(w * w * e1 * y); b2 = np.sum(w * w * e2 * y)
            det = A11 * A22 - A12 * A12
            if i != j and det > 1e-30 * A11 * A22:
                a = (b1 * A22 - b2 * A12) / det
                b = (A11 * b2 - A12 * b1) / det
            else:
                a, b = 0.0, b2 / A22
            if a < 0 or b < 0:
                # one-exponential fallback
                a, b = 0.0, max(b2 / A22, 1e-20)
            model = a * e1 + b * e2 + floor
            err = np.mean((10 * np.log10(np.maximum(model, 1e-30)) - lp) ** 2)
            if best is None or err < best[4]:
                best = (a, R_GRID[i], b, R_GRID[j], err)
    return best


def analyze(path):
    x, fs = load(path)
    m = x.mean(axis=1)
    s = onset(m, fs)
    x = x[s:]
    m = m[s:]
    key = key_of(os.path.basename(path))
    dyn = os.path.basename(path).split('.')[1]
    f0, B, found = fit_f0_B(m, fs, key)
    out = {'key': key, 'dyn': dyn, 'f0': f0, 'B': B, 'len': len(m) / fs,
           'peak': float(20 * np.log10(np.abs(m).max() + 1e-12)), 'partials': []}
    maxn = 1
    while maxn < 90 and (maxn + 1) * f0 * math.sqrt(1 + B * (maxn + 1) ** 2) < 12000:
        maxn += 1
    seconds = min(len(m) / fs, 45.0)
    frame = 8192 if f0 < 70 else 4096 if f0 < 260 else 2048
    hop = 441
    P, freqs = stft_power(m[: int(seconds * fs)], fs, frame, hop)
    PL, _ = stft_power(x[: int(min(seconds, 2.0) * fs), 0], fs, frame, hop)
    PR, _ = stft_power(x[: int(min(seconds, 2.0) * fs), 1], fs, frame, hop)
    t = (np.arange(P.shape[0]) * hop + frame / 2) / fs
    t -= t[0]
    halfwidth = max(2.5 * fs / frame, min(0.35 * f0, 40.0))
    for k in range(1, maxn + 1):
        fk = k * f0 * math.sqrt(1 + B * k * k)
        p = partial_track(P, freqs, fk, halfwidth) + 1e-20
        db = 10 * np.log10(p)
        # floor: the same band in the quietest stretch (last 2 s)
        floor = float(np.median(p[-int(2.0 * fs / hop):]))
        pk = int(np.argmax(db[: int(0.3 * fs / hop)]))
        L0 = float(db[pk])
        # usable: from the peak + 30 ms until 3 dB above the floor
        start = pk + int(0.03 * fs / hop)
        above = np.where(db[start:] < 10 * np.log10(floor) + 3)[0]  # the fit has the floor in it
        end = start + (above[0] if len(above) else len(db) - start)
        rec = {'n': k, 'f': fk, 'L0': L0, 'floor': float(10 * np.log10(floor)),
               'usable': float(t[end - 1] - t[start]) if end > start else 0.0}
        if end - start >= 12:
            tt = t[start:end] - t[start]
            # smooth beats: 60 ms
            # the beats' peaks: a rolling maximum over 0.3 s (centered)
            w = max(1, int(0.15 * fs / hop))
            seg = p[start:end]
            pad = np.concatenate([np.full(w, seg[0]), seg, np.full(w, seg[-1])])
            from numpy.lib.stride_tricks import sliding_window_view
            ps = sliding_window_view(pad, 2 * w + 1).max(axis=1)
            ps[: w] = np.maximum.accumulate(seg[: w]) if w > 0 else ps[: w]
            a, r1, b, r2, err = fit_two(tt, ps, floor)
            tot = a + b
            rec.update({'t60a': 13.8155 / r1, 't60b': 13.8155 / r2,
                        'prompt': float(10 * np.log10(a / tot)) if a > 0 else None,
                        'after': float(10 * np.log10(b / tot)) if b > 0 else None,
                        'L30': float(10 * np.log10(tot)), 'err': float(err)})
            # beating: spectrum of the detrended dB envelope over the first 3 s
            n3 = min(end - start, int(3.0 * fs / hop))
            if n3 > 40:
                d = db[start:start + n3]
                d = d - np.polyval(np.polyfit(np.arange(n3), d, 2), np.arange(n3))
                sp = np.abs(np.fft.rfft(d * np.hanning(n3), 4096))
                fr = np.fft.rfftfreq(4096, hop / fs)
                sel = (fr > 0.25) & (fr < 15)
                j = np.argmax(sp[sel])
                rec['beat'] = float(fr[sel][j])
                rec['beatDepth'] = float(np.std(d))
        # stereo balance over the first 0.5 s
        nl = min(PL.shape[0], int(0.5 * fs / hop))
        el = partial_track(PL[:nl], freqs, fk, halfwidth).sum()
        er = partial_track(PR[:nl], freqs, fk, halfwidth).sum()
        rec['bal'] = float(10 * np.log10((er + 1e-20) / (el + 1e-20)))
        out['partials'].append(rec)

    def bands(sig):
        n = len(sig)
        sp = np.abs(np.fft.rfft(sig * np.hanning(n), 1 << 15)) ** 2
        fr = np.fft.rfftfreq(1 << 15, 1 / fs)
        res = []
        f = 50.0
        while f < 16000:
            lo, hi = f / 2 ** (1 / 6), f * 2 ** (1 / 6)
            sel = (fr >= lo) & (fr < hi)
            res.append((f, float(10 * np.log10(sp[sel].sum() + 1e-12))))
            f *= 2 ** (1 / 3)
        return res
    out['attack_bands'] = bands(m[: int(0.04 * fs)])
    out['steady_bands'] = bands(m[int(0.2 * fs): int(0.24 * fs)])
    return out


def main():
    out = sys.argv[1]
    files = sys.argv[2:]
    res = []
    for f in files:
        try:
            r = analyze(f)
            res.append(r)
            print(f"{os.path.basename(f)}: key {r['key']} f0 {r['f0']:.3f} B {r['B']:.2e} partials {len(r['partials'])}", flush=True)
        except Exception as e:
            print(f"{f}: failed {e}", flush=True)
    with open(out, 'w') as fp:
        json.dump(res, fp)


if __name__ == '__main__':
    main()
