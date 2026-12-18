/*
 * AudioBox Synth: small DSP building blocks shared by the generators, the voices and the effects.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <vector>

namespace Synth::Dsp
{

constexpr double Pi { 3.14159265358979323846 };
constexpr double TwoPi { 2.0 * Pi };

inline double NoteHz(double note) noexcept { return 440.0 * std::exp2((note - 69.0) / 12.0); }
inline double DbGain(double db) noexcept { return std::pow(10.0, db / 20.0); }
inline float Lerp(float a, float b, float t) noexcept { return a + (b - a) * t; }

/// tanh, cheaper (a Padé approximant, exact enough for saturation; clamps outside ±3).
inline float Tanh(float x) noexcept
{
    if (x > 3.f) return 1.f;
    if (x < -3.f) return -1.f;
    const float x2 { x * x };
    return x * (27.f + x2) / (27.f + 9.f * x2);
}

/* --------------------------------------------- Random -------------------------------------------- */

struct Rng
{
    uint32_t s { 0x12345678u };

    explicit Rng(uint32_t seed = 0x12345678u) noexcept : s(seed ? seed : 1u) {}

    uint32_t next() noexcept
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }

    float uni() noexcept { return float(next() >> 8) * (1.f / 16777216.f); } ///< 0 … 1
    float bi() noexcept { return uni() * 2.f - 1.f; }                       ///< -1 … 1
};

/* -------------------------------------------- Sine table ----------------------------------------- */

/// sin(2π·phase) for a phase in cycles (any value), from a 4096-point table.
struct SineTable
{
    static constexpr int Size { 4096 };
    float t[Size + 1];

    SineTable() noexcept
    {
        for (int i = 0; i <= Size; i++)
            t[i] = float(std::sin(TwoPi * i / Size));
    }

    static const SineTable &Get() noexcept
    {
        static const SineTable table;
        return table;
    }
};

inline float Sin1(double phase) noexcept
{
    const SineTable &s { SineTable::Get() };
    double p { phase - std::floor(phase) };
    const double at { p * SineTable::Size };
    const int i { int(at) };
    const float f { float(at - i) };
    return s.t[i] + (s.t[i + 1] - s.t[i]) * f;
}

/* ---------------------------------------------- BLEP --------------------------------------------- */

/// Residuals of a step of height 1 at a fraction @p x (0 … 1) of a sample before the current one:
/// what the previous sample and the current one need added (2-point polyBLEP, halved).
inline float BlepPrev(float x) noexcept { return 0.5f * x * x; }
inline float BlepNow(float x) noexcept { return -0.5f * (1.f - x) * (1.f - x); }

/// The same for a change of slope of 1 (value per sample) (2-point polyBLAMP).
inline float BlampPrev(float x) noexcept { return x * x * x / 6.f; }
inline float BlampNow(float x) noexcept { const float y { 1.f - x }; return y * y * y / 6.f; }

/* ---------------------------------------------- Lines -------------------------------------------- */

/// A delay line over a power-of-two ring (memory owned elsewhere).
struct Line
{
    float *buf { nullptr };
    int mask { 0 };
    int w { 0 };

    void attach(float *memory, int size) noexcept
    {
        buf = memory;
        mask = size - 1;
        w = 0;
    }

    void clear() noexcept
    {
        if (buf)
            std::memset(buf, 0, sizeof(float) * size_t(mask + 1));
        w = 0;
    }

    void push(float x) noexcept
    {
        buf[w] = x;
        w = (w + 1) & mask;
    }

    /// What was pushed @p d pushes ago (1: the last one).
    float tap(int d) const noexcept { return buf[(w - d) & mask]; }

    /// Fractional, linear.
    float linear(float d) const noexcept
    {
        const int i { int(d) };
        const float f { d - float(i) };
        return tap(i) + (tap(i + 1) - tap(i)) * f;
    }

    /// Fractional, 4-point Hermite (for modulated delays). @p d ≥ 2.
    float hermite(float d) const noexcept
    {
        const int i { int(d) };
        const float f { d - float(i) };
        const float y0 { tap(i - 1) }, y1 { tap(i) }, y2 { tap(i + 1) }, y3 { tap(i + 2) };
        const float c1 { 0.5f * (y2 - y0) }, c2 { y0 - 2.5f * y1 + 2.f * y2 - 0.5f * y3 }, c3 { 0.5f * (y3 - y0) + 1.5f * (y1 - y2) };
        return ((c3 * f + c2) * f + c1) * f + y1;
    }
};

/* --------------------------------------------- Filters ------------------------------------------- */

struct OnePole
{
    float a { 0.f }, z { 0.f };

    /// A low pass at @p hz (matched pole).
    void lowpass(double hz, double rate) noexcept { a = float(std::exp(-TwoPi * std::min(hz, rate * 0.49) / rate)); }
    float lp(float x) noexcept { z = x + a * (z - x); return z; }
    float hp(float x) noexcept { return x - lp(x); }
    void clear() noexcept { z = 0.f; }
};

struct DcBlock
{
    float x1 { 0.f }, y1 { 0.f }, r { 0.995f };

    void setup(double hz, double rate) noexcept { r = float(1.0 - TwoPi * hz / rate); }
    float run(float x) noexcept { const float y { x - x1 + r * y1 }; x1 = x; y1 = y; return y; }
    void clear() noexcept { x1 = y1 = 0.f; }
};

/// RBJ biquad (direct form I, float).
struct Biquad
{
    float b0 { 1.f }, b1 { 0.f }, b2 { 0.f }, a1 { 0.f }, a2 { 0.f };
    float x1 { 0.f }, x2 { 0.f }, y1 { 0.f }, y2 { 0.f };

    void clear() noexcept { x1 = x2 = y1 = y2 = 0.f; }

    float run(float x) noexcept
    {
        const float y { b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2 };
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        return y;
    }

    void set(double nb0, double nb1, double nb2, double na0, double na1, double na2) noexcept
    {
        b0 = float(nb0 / na0); b1 = float(nb1 / na0); b2 = float(nb2 / na0); a1 = float(na1 / na0); a2 = float(na2 / na0);
    }

    void lowpass(double hz, double q, double rate) noexcept
    {
        const double w { TwoPi * std::min(hz, rate * 0.49) / rate }, c { std::cos(w) }, al { std::sin(w) / (2.0 * q) };
        set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al);
    }

    void highpass(double hz, double q, double rate) noexcept
    {
        const double w { TwoPi * std::min(hz, rate * 0.49) / rate }, c { std::cos(w) }, al { std::sin(w) / (2.0 * q) };
        set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al);
    }

    /// Band pass with a peak gain of 1.
    void bandpass(double hz, double q, double rate) noexcept
    {
        const double w { TwoPi * std::min(hz, rate * 0.49) / rate }, c { std::cos(w) }, al { std::sin(w) / (2.0 * q) };
        set(al, 0, -al, 1 + al, -2 * c, 1 - al);
    }

    void peak(double hz, double q, double db, double rate) noexcept
    {
        const double A { std::pow(10.0, db / 40.0) }, w { TwoPi * std::min(hz, rate * 0.49) / rate }, c { std::cos(w) },
            al { std::sin(w) / (2.0 * q) };
        set(1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
    }

    void lowShelf(double hz, double db, double rate) noexcept
    {
        const double A { std::pow(10.0, db / 40.0) }, w { TwoPi * std::min(hz, rate * 0.49) / rate }, c { std::cos(w) },
            al { std::sin(w) / 2.0 * std::sqrt(2.0) }, s { 2.0 * std::sqrt(A) * al };
        set(A * ((A + 1) - (A - 1) * c + s), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - s),
            (A + 1) + (A - 1) * c + s, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - s);
    }

    void highShelf(double hz, double db, double rate) noexcept
    {
        const double A { std::pow(10.0, db / 40.0) }, w { TwoPi * std::min(hz, rate * 0.49) / rate }, c { std::cos(w) },
            al { std::sin(w) / 2.0 * std::sqrt(2.0) }, s { 2.0 * std::sqrt(A) * al };
        set(A * ((A + 1) + (A - 1) * c + s), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - s),
            (A + 1) - (A - 1) * c + s, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - s);
    }
};

/// Zero-delay-feedback state variable filter (Simper's form). Outputs low, band and high pass.
struct Svf
{
    float ic1 { 0.f }, ic2 { 0.f };
    float a1 { 0.f }, a2 { 0.f }, a3 { 0.f }, k { 2.f };

    void setup(double hz, double q, double rate) noexcept
    {
        const double g { std::tan(Pi * std::clamp(hz, 5.0, rate * 0.48) / rate) };
        k = float(1.0 / q);
        a1 = float(1.0 / (1.0 + g * (g + k)));
        a2 = float(g * a1);
        a3 = float(g * a2);
    }

    void clear() noexcept { ic1 = ic2 = 0.f; }

    /// @p lp, @p bp: outputs; returns the high pass.
    float run(float v0, float &lp, float &bp) noexcept
    {
        const float v3 { v0 - ic2 };
        const float v1 { a1 * ic1 + a2 * v3 };
        const float v2 { ic2 + a2 * ic1 + a3 * v3 };
        ic1 = 2.f * v1 - ic1;
        ic2 = 2.f * v2 - ic2;
        lp = v2;
        bp = v1;
        return v0 - k * v1 - v2;
    }
};

/// A resonator: a decaying complex phasor (stable under modulation), excited by x.
struct Mode
{
    float re { 0.f }, im { 0.f };
    float cr { 1.f }, ci { 0.f }; ///< r·e^{jω}

    void setup(double hz, double t60, double rate) noexcept
    {
        const double r { t60 > 0.0 ? std::exp(-6.907755 / (t60 * rate)) : 0.0 }, w { TwoPi * std::min(hz, rate * 0.49) / rate };
        cr = float(r * std::cos(w));
        ci = float(r * std::sin(w));
    }

    float run(float x) noexcept
    {
        const float nr { re * cr - im * ci + x }, ni { re * ci + im * cr };
        re = nr;
        im = ni;
        return ni;
    }

    void clear() noexcept { re = im = 0.f; }
};

/* --------------------------------------- Waveguide helpers --------------------------------------- */

/// Phase delay (samples) of a first-order allpass (a + z^-1)/(1 + a z^-1) at @p w (radians/sample).
inline double AllpassDelay(double a, double w) noexcept
{
    const std::complex<double> z1 { std::polar(1.0, -w) };
    const std::complex<double> h { (a + z1) / (1.0 + a * z1) };
    return -std::arg(h) / w;
}

/// A loop's loss filter g(1+a)/(1 + a z^-1) (Välimäki): a loop of period 1/f0 decays in @p t60Low
/// at f0 and in @p t60High at @p highW (radians per sample).
struct LossFilter
{
    float g { 0.99f }, a { 0.f }, z { 0.f };

    void design(double f0, double t60Low, double highW, double t60High) noexcept
    {
        t60Low = std::max(t60Low, 0.005);
        t60High = std::clamp(t60High, 0.002, t60Low);
        const double gl { std::pow(10.0, -3.0 / (t60Low * f0)) }, gh { std::pow(10.0, -3.0 / (t60High * f0)) };
        const double r { std::clamp(gh / gl, 0.0, 0.99999) }, r2 { r * r }, c { std::cos(std::min(highW, Pi * 0.98)) };
        // (1+a)^2 = r^2 (1 + 2a cos w + a^2), solved for a in (-1, 0]
        const double A { 1.0 - r2 }, B { 2.0 * (1.0 - r2 * c) };
        g = float(gl);
        a = A < 1e-9 ? 0.f : float(std::clamp((-B + std::sqrt(std::max(0.0, B * B - 4.0 * A * A))) / (2.0 * A), -0.95, 0.0));
    }

    float run(float x) noexcept
    {
        z = g * (1.f + a) * x - a * z;
        return z;
    }

    /// Its phase delay (samples) at @p w.
    double delay(double w) const noexcept
    {
        return -std::atan2(double(a) * std::sin(w), 1.0 + double(a) * std::cos(w)) / w;
    }

    void clear() noexcept { z = 0.f; }
};

/// First-order allpass (a + z^-1)/(1 + a z^-1).
struct Allpass1
{
    float a { 0.f }, x1 { 0.f }, y1 { 0.f };

    float run(float x) noexcept
    {
        const float y { a * x + x1 - a * y1 };
        x1 = x;
        y1 = y;
        return y;
    }

    void clear() noexcept { x1 = y1 = 0.f; }
};

/// The dispersion allpasses' coefficient for a string of inharmonicity @p B at @p f0, @p M sections
/// (Rauhala & Välimäki, "Tunable dispersion filter design for piano synthesis", 2006).
inline double DispersionCoefficient(double B, double f0, int M, double rate) noexcept
{
    const double Bc { std::max(B, 1e-6) }, lB { std::log(Bc) };
    const double k1 { -0.00179 }, k2 { -0.0233 }, k3 { -2.93 }, m1 { 0.0126 }, m2 { 0.0606 }, m3 { -0.00825 }, m4 { 1.97 };
    const double kd { std::exp(k1 * lB * lB + k2 * lB + k3) };
    const double Cd { std::exp((m1 * std::log(double(M)) + m2) * lB + m3 * std::log(double(M)) + m4) };
    // The formula is for 44.1 kHz: Ikey counts semitones from A0 as if at that rate
    const double fEq { f0 * 44100.0 / rate };
    const double Ikey { std::log(fEq * std::exp2(1.0 / 12.0) / 27.5) / std::log(std::exp2(1.0 / 12.0)) };
    const double D { std::exp(Cd - Ikey * kd) };
    return std::clamp((1.0 - D) / (1.0 + D), -0.95, 0.0);
}

/// Thiran first-order fractional delay: chooses the integer part and the allpass so that the
/// loop's delay at @p w is @p total samples. Returns the integer part.
struct Thiran
{
    Allpass1 ap;
    int n { 1 };

    void design(double total, double w) noexcept
    {
        n = std::max(1, int(std::floor(total - 0.5)));
        double d { total - n };

        for (int it = 0; it < 3; it++)
        {
            ap.a = float((1.0 - d) / (1.0 + d));
            const double err { total - n - AllpassDelay(ap.a, w) };
            d = std::clamp(d + err, 0.1, 2.5);
        }

        ap.a = float((1.0 - d) / (1.0 + d));
    }
};

/* -------------------------------------------- Envelopes ------------------------------------------ */

/// An analog-style ADSR (exponential segments aiming past their targets, EarLevel's method).
struct Adsr
{
    enum Stage : uint8_t { Idle, Attack, Decay, Sustain, Release };
    Stage stage { Idle };
    float out { 0.f };
    float attackCoef { 0.f }, attackBase { 0.f }, decayCoef { 0.f }, decayBase { 0.f }, releaseCoef { 0.f }, releaseBase { 0.f };
    float sustain { 1.f };
    float ratioA { 0.3f }, ratioDR { 0.001f };
    double rate { 48000.0 };

    static float Coef(double seconds, double ratio, double rate) noexcept
    {
        if (seconds <= 0.0)
            return 0.f;

        return float(std::exp(-std::log((1.0 + ratio) / ratio) / (seconds * rate)));
    }

    /// The times in seconds, sustain 0 … 1, curves -1 … 1 (positive: more exponential).
    void set(double a, double d, double s, double r, double aCurve, double dCurve) noexcept
    {
        ratioA = float(0.3 * std::pow(10.0, -aCurve * 1.5));
        ratioDR = float(std::pow(10.0, -3.0 - 1.5 * dCurve));
        sustain = float(s);
        attackCoef = Coef(std::max(a, 0.0005), ratioA, rate);
        attackBase = (1.f + ratioA) * (1.f - attackCoef);
        decayCoef = Coef(d, ratioDR, rate);
        decayBase = (sustain - ratioDR) * (1.f - decayCoef);
        releaseCoef = Coef(std::max(r, 0.0008), ratioDR, rate);
        releaseBase = -ratioDR * (1.f - releaseCoef);
    }

    void gate(bool on) noexcept
    {
        if (on)
            stage = Attack; // From where it is
        else if (stage != Idle)
            stage = Release;
    }

    float run() noexcept
    {
        switch (stage)
        {
        case Attack:
            out = attackBase + out * attackCoef;

            if (out >= 1.f || attackCoef == 0.f)
            {
                out = 1.f;
                stage = Decay;
            }
            break;
        case Decay:
            out = decayBase + out * decayCoef;

            if (out <= sustain || decayCoef == 0.f)
            {
                out = sustain;
                stage = Sustain;
            }
            break;
        case Sustain:
            out = sustain;
            break;
        case Release:
            out = releaseBase + out * releaseCoef;

            if (out <= 0.f)
            {
                out = 0.f;
                stage = Idle;
            }
            break;
        default:
            break;
        }

        return out;
    }
};

}
