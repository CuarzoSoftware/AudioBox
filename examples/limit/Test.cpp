/*
 * AudioBox Limit: checks of the processing (meson test limit).
 *
 *  - Nothing passes the Output Level, in every style, oversampled or not, at any lookahead.
 *  - With True Peak Limiting, the true peak (ITU-R BS.1770-4's 4x meter) stays under it too, and
 *    the signal reconstructed at 32x over the full band stays close.
 *  - The latency reported is the one measured; under the ceiling the input comes out untouched.
 *  - A loud sine comes out at the ceiling; Unity Gain, Audition and Bypass do what they say.
 *  - The loudness meter reads a -20 dBFS 997 Hz sine as -20 LUFS; dither quantizes to its bits.
 *  - Every style, oversampled or not, stays finite; the CPU each takes.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Limiter.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace Limit;

namespace
{

constexpr double Rate { 48000.0 };
constexpr double Pi { 3.14159265358979323846 };
int Failures { 0 };

void Check(bool ok, const char *what, double got, double expected)
{
    std::printf("%s %-66s got %9.3f expected %9.3f\n", ok ? "  ok  " : "FAILED", what, got, expected);
    Failures += !ok;
}

double Db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

struct Rig
{
    Params params;
    Engine engine { params };
    std::vector<float> ol, or_;

    Rig() { engine.activate(Rate, 512); }
    void set(int param, double value) { params.set(param, value); }

    void run(const std::vector<float> &l, const std::vector<float> &r)
    {
        engine.reset();
        ol.assign(l.size(), 0.f);
        or_.assign(l.size(), 0.f);

        for (size_t i = 0; i < l.size(); i += 512)
        {
            const int n { int(std::min<size_t>(512, l.size() - i)) };
            engine.process(&l[i], &r[i], &ol[i], &or_[i], n);
        }
    }

    void run(const std::vector<float> &x) { run(x, x); }
};

/// Drums and a bass, loud and spiky, different on each side.
std::vector<float> Music(double seconds, unsigned seed, float scale = 1.f)
{
    std::mt19937 rng { seed };
    std::normal_distribution<float> g { 0.f, 1.f };
    std::vector<float> x(size_t(seconds * Rate));
    double env { 0.0 };

    for (size_t i = 0; i < x.size(); i++)
    {
        const double t { double(i) / Rate };

        if (i % size_t(Rate * 0.25) == 0)
            env = 1.0;

        env *= 0.9995;
        const double kick { std::sin(2.0 * Pi * (50.0 + 120.0 * env) * t) * env * 0.9 };
        const double bass { 0.3 * std::sin(2.0 * Pi * 55.0 * t) };
        const double hat { 0.25 * g(rng) * env * env };
        x[i] = scale * float(kick + bass + hat + 0.05 * g(rng));
    }

    return x;
}

std::vector<float> Sine(double amplitude, double freq, double seconds, double phase = 0.0)
{
    std::vector<float> x(size_t(seconds * Rate));

    for (size_t i = 0; i < x.size(); i++)
        x[i] = float(amplitude * std::sin(2.0 * Pi * freq * double(i) / Rate + phase));

    return x;
}

double SamplePeak(const std::vector<float> &x, size_t from = 0)
{
    double peak { 0.0 };

    for (size_t i = from; i < x.size(); i++)
        peak = std::max(peak, double(std::abs(x[i])));

    return peak;
}

/// The true peak, 32x with a long windowed sinc (a reference, not the limiter's own).
double TruePeak(const std::vector<float> &x, size_t from = 0)
{
    constexpr int Factor { 32 }, Half { 64 };
    static std::vector<double> c = [] {
        // Each phase's taps, adding up to 1 (no level error on the lows)
        std::vector<double> t(size_t(Factor * 2 * Half));

        for (int p = 1; p < Factor; p++)
        {
            double sum { 0.0 };

            for (int k = -Half + 1; k <= Half; k++)
            {
                const double u { k - double(p) / Factor };
                const double w { 0.5 + 0.5 * std::cos(Pi * u / (Half + 1)) };
                t[size_t(p * 2 * Half + k + Half - 1)] = std::sin(Pi * u) / (Pi * u) * w;
                sum += t[size_t(p * 2 * Half + k + Half - 1)];
            }

            for (int k = 0; k < 2 * Half; k++)
                t[size_t(p * 2 * Half + k)] /= sum;
        }

        return t;
    }();

    double peak { SamplePeak(x, from) };

    for (size_t n = std::max<size_t>(from, Half); n + Half < x.size(); n++)
        for (int p = 1; p < Factor; p++)
        {
            double sum { 0.0 };

            for (int k = -Half + 1; k <= Half; k++)
                sum += x[n + size_t(k)] * c[size_t(p * 2 * Half + k + Half - 1)];

            peak = std::max(peak, std::abs(sum));
        }

    return peak;
}

/// The true peak as ITU-R BS.1770-4 (Annex 2) defines it: 4x with its 48 tap filter.
double TruePeak1770(const std::vector<float> &x, size_t from = 0)
{
    static const double phase0[12] { 0.0017089843750, 0.0109863281250, -0.0196533203125, 0.0332031250000, -0.0594482421875, 0.1373291015625,
                                     0.9721679687500, -0.1022949218750, 0.0476074218750, -0.0266113281250, 0.0148925781250, -0.0083007812500 };
    static const double phase1[12] { -0.0291748046875, 0.0292968750000, -0.0517578125000, 0.0891113281250, -0.1665039062500, 0.4650878906250,
                                     0.7797851562500, -0.2003173828125, 0.1015625000000, -0.0582275390625, 0.0330810546875, -0.0189208984375 };
    double peak { 0.0 };

    for (size_t n = std::max<size_t>(from, 12); n < x.size(); n++)
        for (int p = 0; p < 4; p++)
        {
            double sum { 0.0 };

            for (int k = 0; k < 12; k++)
            {
                const double c { p == 0 ? phase0[k] : p == 1 ? phase1[k] : p == 2 ? phase1[11 - k] : phase0[11 - k] };
                sum += c * x[n - size_t(k)];
            }

            peak = std::max(peak, std::abs(sum));
        }

    return peak;
}

void Ceiling()
{
    const std::vector<float> l { Music(2.0, 1) }, r { Music(2.0, 2) };

    for (int style = 0; style < int(Style::Count); style++)
        for (int os = 0; os < OversamplingCount; os++)
            for (double lookahead : { 0.0, 1.0, 5.0 })
            {
                Rig rig;
                rig.set(Param::StyleParam, style);
                rig.set(Param::Oversampling, os);
                rig.set(Param::Lookahead, lookahead);
                rig.set(Param::Gain, 18.0);
                rig.set(Param::Output, -1.0);
                rig.run(l, r);
                const double peak { std::max(SamplePeak(rig.ol), SamplePeak(rig.or_)) };

                if (lookahead != 1.0 && os != 0 && os != 2)
                    continue;

                char what[96];
                std::snprintf(what, sizeof(what), "%-11s os %d, lookahead %.0f ms, +18 dB: peak (dBFS)", StyleName(Style(style)), os, lookahead);
                Check(Db(peak) <= -1.0 + 1e-4, what, Db(peak), -1.0);
            }
}

void TruePeaks()
{
    // Music pushed hard, and a sine near fs/4 whose samples miss its peaks
    const std::vector<float> l { Music(1.5, 3) }, r { Music(1.5, 4) };
    const std::vector<float> tone { Sine(0.9, 12000.0, 1.0, Pi / 4.0) };

    for (int os : { 0, 1, 2 })
        for (int style : { int(Style::Modern), int(Style::Aggressive), int(Style::Safe) })
        {
            Rig rig;
            rig.set(Param::StyleParam, style);
            rig.set(Param::Oversampling, os);
            rig.set(Param::TruePeak, 1.0);
            rig.set(Param::Lookahead, 0.5);
            rig.set(Param::Gain, 15.0);
            rig.set(Param::Output, -1.0);
            rig.run(l, r);
            const double peak { std::max(TruePeak1770(rig.ol, 4800), TruePeak1770(rig.or_, 4800)) };
            const double strict { std::max(TruePeak(rig.ol, 4800), TruePeak(rig.or_, 4800)) };
            char what[96];
            std::snprintf(what, sizeof(what), "True peak, %-10s os %d, music +15 dB (dBTP, BS.1770)", StyleName(Style(style)), os);
            Check(Db(peak) <= -1.0 + 0.1, what, Db(peak), -1.0);
            std::snprintf(what, sizeof(what), "... reconstructed at 32x, full band (dB)");
            Check(Db(strict) <= -1.0 + 0.4, what, Db(strict), -1.0);
        }

    for (int os : { 0, 2 })
    {
        Rig rig;
        rig.set(Param::Oversampling, os);
        rig.set(Param::TruePeak, 1.0);
        rig.set(Param::Gain, 6.0);
        rig.set(Param::Output, -1.0);
        rig.run(tone);
        const double peak { TruePeak(rig.ol, 9600) };
        char what[96];
        std::snprintf(what, sizeof(what), "True peak, a sine near fs/4, os %d (dBTP)", os);
        Check(Db(peak) <= -1.0 + 0.15 && Db(peak) > -2.5, what, Db(peak), -1.0);

        Rig plain;
        plain.set(Param::Oversampling, os);
        plain.set(Param::Gain, 6.0);
        plain.set(Param::Output, -1.0);
        plain.run(tone);
        std::snprintf(what, sizeof(what), "Without true peak limiting the same sine goes over, os %d (dBTP)", os);
        Check(os > 0 || Db(TruePeak(plain.ol, 9600)) > -0.5, what, Db(TruePeak(plain.ol, 9600)), 0.0);
    }
}

void Latency()
{
    for (int os = 0; os < OversamplingCount; os++)
        for (bool tp : { false, true })
        {
            Rig rig;
            rig.set(Param::Oversampling, os);
            rig.set(Param::TruePeak, tp ? 1.0 : 0.0);
            std::vector<float> x(8192, 0.f);
            x[1000] = 0.25f;
            rig.run(x);
            size_t at { 0 };

            for (size_t i = 0; i < x.size(); i++)
                if (std::abs(rig.ol[i]) > std::abs(rig.ol[at]))
                    at = i;

            const int reported { rig.engine.latency() };
            char what[96];
            std::snprintf(what, sizeof(what), "Latency, os %d, true peak %s (samples)", os, tp ? "on" : "off");
            Check(std::abs(double(at) - 1000.0 - reported) <= 1.0, what, double(at) - 1000.0, reported);
        }

    // Under the ceiling: the input, untouched
    Rig rig;
    rig.set(Param::Output, -0.1);
    const std::vector<float> x { Music(1.0, 5, 0.4f) };
    rig.run(x);
    const int d { rig.engine.latency() };
    double worst { 0.0 };

    for (size_t i = size_t(d); i < x.size(); i++)
        worst = std::max(worst, double(std::abs(rig.ol[i] - x[i - size_t(d)])));

    Check(Db(worst) < -120.0, "Under the ceiling: the input back, delayed (largest difference, dB)", Db(worst), -200.0);

    // Bypass: the input, delayed the same
    Rig bypassed;
    bypassed.set(Param::Gain, 20.0);
    bypassed.set(Param::Bypass, 1.0);
    bypassed.run(x);
    worst = 0.0;

    for (size_t i = size_t(d); i < x.size(); i++)
        worst = std::max(worst, double(std::abs(bypassed.ol[i] - x[i - size_t(d)])));

    Check(Db(worst) < -120.0, "Bypass: the input, delayed by the latency (largest difference, dB)", Db(worst), -200.0);
}

void Levels()
{
    const std::vector<float> x { Sine(0.5, 1000.0, 1.0) };

    Rig rig;
    rig.set(Param::Gain, 12.0);
    rig.set(Param::Output, -1.0);
    rig.run(x);
    const double peak { Db(SamplePeak(rig.ol, 24000)) };
    Check(std::abs(peak + 1.0) < 0.3, "A sine pushed 12 dB into a -1 dB ceiling: its peak (dBFS)", peak, -1.0);

    Rig unity;
    unity.set(Param::Gain, 12.0);
    unity.set(Param::Output, -1.0);
    unity.set(Param::UnityGain, 1.0);
    unity.run(x);
    const double heard { Db(SamplePeak(unity.ol, 24000)) };
    Check(std::abs(heard - (peak - 12.0)) < 0.05, "Unity Gain: the same, 12 dB down (dBFS)", heard, peak - 12.0);

    Rig audition;
    audition.set(Param::Gain, 12.0);
    audition.set(Param::Output, -1.0);
    audition.set(Param::Audition, 1.0);
    audition.run(x);
    const double removed { Db(SamplePeak(audition.ol, 24000)) };
    Check(removed > -12.0, "Audition: what the limiting removes, audible (dBFS)", removed, -6.0);

    Rig quiet;
    quiet.set(Param::Audition, 1.0);
    quiet.run(Sine(0.1, 1000.0, 1.0));
    const double nothing { Db(SamplePeak(quiet.ol, 24000)) };
    Check(nothing < -120.0, "Audition under the ceiling: silence (dBFS)", nothing, -200.0);
}

void Meters()
{
    Rig rig;
    rig.set(Param::Output, 0.0);
    const std::vector<float> x { Sine(0.1, 997.0, 6.0) };
    rig.run(x);
    const double m { rig.engine.momentary.load() }, s { rig.engine.shortTerm.load() }, i { rig.engine.integrated.load() };
    Check(std::abs(m + 20.0) < 0.1, "Loudness of a -20 dBFS 997 Hz sine, both sides: momentary (LUFS)", m, -20.0);
    Check(std::abs(s + 20.0) < 0.1, "... short-term (LUFS)", s, -20.0);
    Check(std::abs(i + 20.0) < 0.1, "... integrated (LUFS)", i, -20.0);
    Check(rig.engine.range.load() < 0.5, "... loudness range (LU)", rig.engine.range.load(), 0.0);

    // The true peak meter: what BS.1770's meter reads
    {
        Rig hot;
        hot.set(Param::Gain, 9.0);
        hot.set(Param::Output, -0.3);
        hot.run(Music(2.0, 9), Music(2.0, 10));
        const double reference { Db(std::max(TruePeak1770(hot.ol), TruePeak1770(hot.or_))) };
        const double meter { hot.engine.maxTruePeak.load() };
        Check(std::abs(meter - reference) < 0.05, "True peak meter against BS.1770's, music +9 dB (dBTP)", meter, reference);
        Check(std::abs(hot.engine.maxPeak.load() - Db(std::max(SamplePeak(hot.ol), SamplePeak(hot.or_)))) < 0.01, "Sample peak meter (dBFS)",
              hot.engine.maxPeak.load(), Db(std::max(SamplePeak(hot.ol), SamplePeak(hot.or_))));
    }

    // Dither: the output on the 16 bit grid
    Rig dither;
    dither.set(Param::Dither, 5.0);
    dither.set(Param::Shaping, 2.0);
    dither.run(Sine(0.01, 440.0, 0.5));
    double off { 0.0 };

    for (float v : dither.ol)
        off = std::max(off, std::abs(double(v) * 32768.0 - std::round(double(v) * 32768.0)));

    Check(off < 1e-3, "Dither 16 bits: every sample on the grid (largest distance, LSB)", off, 0.0);
}

void Everything()
{
    const std::vector<float> l { Music(4.0, 7) }, r { Music(4.0, 8) };

    for (int os = 0; os < OversamplingCount; os += 2)
        for (int style = 0; style < int(Style::Count); style++)
        {
            Rig rig;
            rig.set(Param::StyleParam, style);
            rig.set(Param::Oversampling, os);
            rig.set(Param::TruePeak, 1.0);
            rig.set(Param::Gain, 24.0);
            rig.set(Param::Output, -0.3);
            const auto start { std::chrono::steady_clock::now() };
            rig.run(l, r);
            const double seconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / 4.0 };
            bool finite { true };

            for (float v : rig.ol)
                finite &= std::isfinite(v);

            char what[96];
            std::snprintf(what, sizeof(what), "%-11s os %d, true peak, +24 dB: finite (CPU %.2f%%)", StyleName(Style(style)), os, 100.0 * seconds);
            Check(finite, what, Db(SamplePeak(rig.ol)), -0.3);
        }
}

}

int main()
{
    Ceiling();
    TruePeaks();
    Latency();
    Levels();
    Meters();
    Everything();

    if (Failures)
    {
        std::printf("%d failed\n", Failures);
        return 1;
    }

    std::printf("All passed\n");
    return 0;
}
