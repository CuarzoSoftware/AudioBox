/*
 * AudioBox Synth: the built-in wavetables. Each frame is defined as a waveform or as a spectrum, turned
 * into a spectrum of up to 1024 harmonics and resynthesized once per octave with the harmonics that
 * octave can play without aliasing (PFFFT).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Voice.h"

#include <pffft/pffft.h>

#include <complex>
#include <mutex>

namespace Synth
{

namespace
{

using namespace Dsp;
using Spectrum = std::vector<std::complex<double>>; // Harmonics 0 … 1024

constexpr int H { 1024 };
constexpr int N { Wavetables::TopSize };

double Saw(double p) noexcept { return 2.0 * (p - std::floor(p)) - 1.0; }

/// Harmonic amplitudes as a spectrum of sines.
Spectrum FromAmplitudes(const std::vector<double> &amp)
{
    Spectrum s(H + 1);

    for (size_t k = 1; k < amp.size() && k <= H; k++)
        s[k] = std::complex<double>(0.0, -amp[k]); // sin

    return s;
}

/// A formant envelope: peaks at @p f (in harmonics of a 130 Hz voice) with gains @p g (dB).
double Formants(double harmonic, const double *f, const double *bw, const double *g, int count)
{
    const double hz { harmonic * 130.0 };
    double sum { 0.0 };

    for (int i = 0; i < count; i++)
    {
        const double d { (hz - f[i]) / (bw[i] * 1.6) };
        sum += DbGain(g[i]) / (1.0 + d * d);
    }

    return sum;
}

struct Builder
{
    PFFFT_Setup *forward { nullptr };
    float *in { nullptr }, *out { nullptr }, *work { nullptr };

    Builder()
    {
        forward = pffft_new_setup(N, PFFFT_REAL);
        in = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * N));
        out = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * N));
        work = static_cast<float*>(pffft_aligned_malloc(sizeof(float) * N));
    }

    ~Builder()
    {
        pffft_destroy_setup(forward);
        pffft_aligned_free(in);
        pffft_aligned_free(out);
        pffft_aligned_free(work);
    }

    template<class F>
    Spectrum fromWave(F wave)
    {
        for (int i = 0; i < N; i++)
            in[i] = float(wave(double(i) / N));

        pffft_transform_ordered(forward, in, out, work, PFFFT_FORWARD);
        Spectrum s(H + 1);

        for (int k = 1; k <= H; k++)
            s[size_t(k)] = std::complex<double>(out[2 * k], out[2 * k + 1]) * (2.0 / N);

        return s;
    }
};

/// Frame @p f (0 … 1 across the table) of table @p t.
Spectrum Frame(Builder &b, int t, double f)
{
    switch (t)
    {
    case 0: // Basic shapes: sine › triangle › saw › square
    {
        const double x { f * 3.0 };
        const int a { std::min(2, int(x)) };
        const double m { x - a };

        auto shape = [](int k, double p) {
            switch (k)
            {
            case 0: return std::sin(TwoPi * p);
            case 1: return p < 0.25 ? 4.0 * p : p < 0.75 ? 2.0 - 4.0 * p : 4.0 * p - 4.0;
            case 2: return Saw(p + 0.5);
            default: return p < 0.5 ? 1.0 : -1.0;
            }
        };

        return b.fromWave([&](double p) { return shape(a, p) * (1.0 - m) + shape(a + 1, p) * m; });
    }
    case 1: // Pulse width
    {
        const double w { 0.5 - f * 0.47 };
        return b.fromWave([&](double p) { return p < w ? 1.0 : -1.0; });
    }
    case 2: // Harmonic sweep: from a sine to a bright saw
    {
        const double count { 1.0 + f * f * 160.0 };
        std::vector<double> a(H + 1);

        for (int k = 1; k <= H; k++)
            a[size_t(k)] = (1.0 / k) * std::clamp(count - k + 1.0, 0.0, 1.0);

        return FromAmplitudes(a);
    }
    case 3: // Formant vowels: a e i o u over a saw
    case 14: // Vocal choir: soprano o › a › e
    {
        static const double bassF[5][5] { { 600, 1040, 2250, 2450, 2750 }, { 400, 1620, 2400, 2800, 3100 }, { 250, 1750, 2600, 3050, 3340 },
                                           { 400, 750, 2400, 2600, 2900 }, { 350, 600, 2400, 2675, 2950 } };
        static const double sopF[3][5] { { 450, 800, 2830, 3800, 4950 }, { 800, 1150, 2900, 3900, 4950 }, { 350, 2000, 2800, 3600, 4950 } };
        static const double bwB[5] { 60, 70, 110, 120, 130 }, bwS[5] { 70, 80, 120, 130, 140 };
        static const double gB[5] { 0, -7, -9, -9, -20 }, gS[5] { 0, -8, -10, -12, -20 };
        const int count { t == 3 ? 5 : 3 };
        const double x { f * (count - 1) };
        const int a { std::min(count - 2, int(x)) };
        const double m { x - a };
        double freqs[5];

        for (int i = 0; i < 5; i++)
            freqs[i] = t == 3 ? bassF[a][i] * std::pow(bassF[a + 1][i] / bassF[a][i], m) : sopF[a][i] * std::pow(sopF[a + 1][i] / sopF[a][i], m);

        std::vector<double> amp(H + 1);

        for (int k = 1; k <= 64; k++)
            amp[size_t(k)] = Formants(t == 3 ? k : k * 1.8, freqs, t == 3 ? bwB : bwS, t == 3 ? gB : gS, 5) / std::sqrt(double(k));

        return FromAmplitudes(amp);
    }
    case 4: // Sync sweep
    {
        const double r { 1.0 + f * 7.0 };
        return b.fromWave([&](double p) { return Saw(p * r + 0.5) * (1.0 - p * 0.3); });
    }
    case 5: // FM sweep (a 2:1 modulator)
    {
        const double index { f * 7.0 };
        return b.fromWave([&](double p) { return std::sin(TwoPi * p + index * std::sin(TwoPi * 2.0 * p)); });
    }
    case 6: // Resonant (phase distortion's resonance: a window times a fast cosine)
    {
        const double r { 1.0 + f * 15.0 };
        return b.fromWave([&](double p) { return (1.0 - p) * (1.0 - std::cos(TwoPi * r * p)) - 0.5; });
    }
    case 7: // Organ registrations (8' 4' 2⅔' 2' 1⅗' 1⅓' 1')
    {
        static const int regs[6][7] { { 8, 0, 0, 0, 0, 0, 0 }, { 8, 6, 0, 0, 0, 0, 0 }, { 8, 8, 0, 0, 0, 0, 0 }, { 8, 8, 8, 0, 0, 0, 0 },
                                      { 8, 8, 8, 8, 0, 0, 0 }, { 8, 8, 8, 8, 8, 8, 8 } };
        static const int harm[7] { 1, 2, 3, 4, 5, 6, 8 };
        const double x { f * 5.0 };
        const int a { std::min(4, int(x)) };
        const double m { x - a };
        std::vector<double> amp(H + 1);

        for (int i = 0; i < 7; i++)
        {
            auto g = [](int level) { return level ? DbGain(-3.0 * (8 - level)) : 0.0; };
            amp[size_t(harm[i])] += g(regs[a][i]) * (1.0 - m) + g(regs[a + 1][i]) * m;
        }

        return FromAmplitudes(amp);
    }
    case 8: // Digital: random spectra, moving
    {
        std::vector<double> amp(H + 1);
        Rng r1 { 1234u + uint32_t(std::floor(f * 7.0)) }, r2 { 1234u + uint32_t(std::floor(f * 7.0)) + 1u };
        const double m { f * 7.0 - std::floor(f * 7.0) };

        for (int k = 1; k <= 48; k++)
            amp[size_t(k)] = (r1.uni() * (1.0 - m) + r2.uni() * m) / std::pow(k, 0.8);

        return FromAmplitudes(amp);
    }
    case 9: // Metallic: clusters of high harmonics
    {
        std::vector<double> amp(H + 1);
        amp[1] = 1.0;
        const int centers[4] { 7, 11, 17, 23 };

        for (int c : centers)
            for (int k = c - 1; k <= c + 1; k++)
                amp[size_t(k)] = f * 0.8 * (k == c ? 1.0 : 0.5);

        return FromAmplitudes(amp);
    }
    case 10: // Glass: sparse partials
    {
        std::vector<double> amp(H + 1);
        const int ks[5] { 1, 3, 7, 13, 19 };

        for (int i = 0; i < 5; i++)
            amp[size_t(ks[i])] = i == 0 ? 1.0 : 0.6 * std::pow(f, 0.5 + i * 0.3) / i;

        return FromAmplitudes(amp);
    }
    case 11: // Bit steps: a sine quantized from 6 bits down to 1
    {
        const double levels { std::exp2(6.0 - f * 5.0) };
        return b.fromWave([&](double p) { return std::round(std::sin(TwoPi * p) * levels) / levels; });
    }
    case 12: // Spectral comb moving through a saw
    {
        std::vector<double> amp(H + 1);

        for (int k = 1; k <= H; k++)
            amp[size_t(k)] = (1.0 / k) * (0.5 + 0.5 * std::cos(TwoPi * (k / 6.0 + f)));

        return FromAmplitudes(amp);
    }
    case 13: // Saw phase: two saws drifting apart (the PWM saw)
    {
        const double d { f * 0.5 };
        return b.fromWave([&](double p) { return 0.5 * (Saw(p + 0.5) + Saw(p + 0.5 + d)); });
    }
    default: // Fold: a sine folded more and more
    {
        const double g { 1.0 + f * 7.0 };
        return b.fromWave([&](double p) { return std::sin(Pi * 0.5 * g * std::sin(TwoPi * p)); });
    }
    }
}

}

const Wavetables &Wavetables::Get()
{
    static Wavetables tables;
    static std::once_flag once;

    std::call_once(once, [] {
        Builder b;
        PFFFT_Setup *inverse[Mips] {};
        float *spec { static_cast<float*>(pffft_aligned_malloc(sizeof(float) * N)) };
        float *wave { static_cast<float*>(pffft_aligned_malloc(sizeof(float) * N)) };
        float *work { static_cast<float*>(pffft_aligned_malloc(sizeof(float) * N)) };

        size_t total { 0 };

        for (int m = 0; m < Mips; m++)
        {
            inverse[m] = m == 0 || MipSize(m) != MipSize(m - 1) ? pffft_new_setup(MipSize(m), PFFFT_REAL) : inverse[m - 1];
            total += size_t(MipSize(m) + 1);
        }

        tables.data.assign(total * Tables * Frames, 0.f);
        size_t at { 0 };

        for (int t = 0; t < Tables; t++)
            for (int fr = 0; fr < Frames; fr++)
            {
                const Spectrum s { Frame(b, t, double(fr) / (Frames - 1)) };
                double peak { 0.0 };

                for (int m = 0; m < Mips; m++)
                {
                    const int size { MipSize(m) }, harmonics { std::min(MipHarmonics(m), size / 2 - 1) };
                    std::fill(spec, spec + size, 0.f);

                    for (int k = 1; k <= harmonics; k++)
                    {
                        // Fade the top quarter of the octave's harmonics (no step between mips)
                        const double fade { std::clamp((harmonics - k) / (harmonics * 0.25) + 0.0, 0.0, 1.0) };
                        const double g { harmonics < 4 ? 1.0 : std::min(1.0, fade + 0.25) };
                        spec[2 * k] = float(s[size_t(k)].real() * g * 0.5);
                        spec[2 * k + 1] = float(s[size_t(k)].imag() * g * 0.5);
                    }

                    pffft_transform_ordered(inverse[m], spec, wave, work, PFFFT_BACKWARD);
                    tables.offset[t][fr][m] = at;
                    float *dst { tables.data.data() + at };

                    for (int i = 0; i < size; i++)
                        dst[i] = wave[i];

                    dst[size] = dst[0];

                    if (m == 0)
                        for (int i = 0; i < size; i++)
                            peak = std::max(peak, double(std::abs(dst[i])));

                    at += size_t(size + 1);
                }

                // Every mip of the frame scaled as the full one
                const float scale { peak > 1e-9 ? float(1.0 / peak) : 1.f };

                for (int m = 0; m < Mips; m++)
                {
                    float *dst { tables.data.data() + tables.offset[t][fr][m] };

                    for (int i = 0; i <= MipSize(m); i++)
                        dst[i] *= scale;
                }
            }

        for (int m = 0; m < Mips; m++)
            if (m == 0 || inverse[m] != inverse[m - 1])
                pffft_destroy_setup(inverse[m]);

        pffft_aligned_free(spec);
        pffft_aligned_free(wave);
        pffft_aligned_free(work);
    });

    return tables;
}

}
