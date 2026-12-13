/*
 * AudioBox Sat: checks of the processing (meson test sat).
 *
 *  - The crossovers add up flat, for every slope and number of bands, oversampled or not.
 *  - A band switched off, Mix at 0 and Bypass give the input back, delayed by the latency reported.
 *  - Drive's compensation keeps a -18 dBFS sine near its level in every style; the subtle styles
 *    stay clean at 0 % drive.
 *  - Feedback rings and, unless unrestricted, dies away once the input stops.
 *  - An LFO moving a band's level moves the output.
 *  - Every style, oversampled or not, with feedback and dynamics, stays finite; the CPU each takes.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Saturator.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace Sat;

namespace
{

constexpr double Rate { 48000.0 };
constexpr double Pi { 3.14159265358979323846 };
int Failures { 0 };

void Check(bool ok, const char *what, double got, double expected)
{
    std::printf("%s %-62s got %9.3f expected %9.3f\n", ok ? "  ok  " : "FAILED", what, got, expected);
    Failures += !ok;
}

struct Rig
{
    Params params;
    Engine engine { params };
    std::vector<float> l, r, ol, or_;

    Rig() { engine.activate(Rate, 512); }

    void set(int param, double value) { params.set(param, value); }

    void run(const std::vector<float> &left)
    {
        l = left;
        r = left;
        ol.assign(l.size(), 0.f);
        or_.assign(l.size(), 0.f);

        for (size_t i = 0; i < l.size(); i += 512)
        {
            const int n { int(std::min<size_t>(512, l.size() - i)) };
            engine.process(&l[i], &r[i], &ol[i], &or_[i], n);
        }
    }
};

double Db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

std::vector<float> Sine(double amplitude, double freq, double seconds)
{
    std::vector<float> x(size_t(seconds * Rate));

    for (size_t i = 0; i < x.size(); i++)
        x[i] = float(amplitude * std::sin(2.0 * Pi * freq * double(i) / Rate));

    return x;
}

double Rms(const std::vector<float> &x, size_t from, size_t to)
{
    double sum { 0.0 };
    to = std::min(to, x.size());

    for (size_t i = from; i < to; i++)
        sum += double(x[i]) * double(x[i]);

    return std::sqrt(sum / double(std::max<size_t>(1, to - from)));
}

/// What's left of @p x once its component at @p freq is taken out, relative to it (THD + noise).
double Residual(const std::vector<float> &x, double freq, size_t from, size_t to)
{
    double s { 0.0 }, c { 0.0 };

    for (size_t i = from; i < to; i++)
    {
        s += x[i] * std::sin(2.0 * Pi * freq * double(i) / Rate);
        c += x[i] * std::cos(2.0 * Pi * freq * double(i) / Rate);
    }

    const double n { double(to - from) };
    s *= 2.0 / n;
    c *= 2.0 / n;
    double rest { 0.0 };

    for (size_t i = from; i < to; i++)
    {
        const double e { x[i] - s * std::sin(2.0 * Pi * freq * double(i) / Rate) - c * std::cos(2.0 * Pi * freq * double(i) / Rate) };
        rest += e * e;
    }

    return std::sqrt(rest / n) / std::max(std::sqrt((s * s + c * c) * 0.5), 1e-12);
}

/// The worst difference between the output and the input delayed by the latency (dB re the input).
double Null(Rig &rig, const std::vector<float> &x)
{
    rig.run(x);
    const int latency { rig.engine.latency() };
    double worst { 0.0 };

    for (size_t i = 4800 + size_t(latency); i < x.size(); i++)
        worst = std::max(worst, double(std::abs(rig.ol[i] - x[i - size_t(latency)])));

    return Db(worst / 0.5);
}

void Crossovers()
{
    for (int os : { 0, 2 })
        for (int slope = 0; slope < SlopeCount; slope++)
            for (int bands : { 2, 4, 6 })
            {
                Rig rig;
                rig.set(Param::Oversampling, os);
                rig.set(Param::BandCount, bands);

                for (int j = 0; j < Splits; j++)
                    rig.set(Param::Slope0 + j, slope);

                for (int b = 0; b < MaxBands; b++)
                    rig.set(Param::Of(b, Param::BandMix), 0.0);

                double worst { 0.0 };

                for (double f : { 40.0, 130.0, 600.0, 1900.0, 5200.0, 9000.0, 15000.0 })
                {
                    rig.engine.reset();
                    rig.run(Sine(0.5, f, 0.4));
                    worst = std::max(worst, std::abs(Db(Rms(rig.ol, 9600, 19200) / Rms(rig.l, 9600, 19200))));
                }

                char what[96];
                std::snprintf(what, sizeof(what), "%d bands, %2d dB/oct, os %d: flat (worst dB)", bands, SplitSlopes[slope], os);
                Check(worst < 0.05, what, worst, 0.0);
            }
}

void Transparent()
{
    // Low tones: the latency is rounded to whole samples, so the null is about the content well
    // under Nyquist
    std::vector<float> x(size_t(Rate * 0.5));

    for (size_t i = 0; i < x.size(); i++)
        for (double f : { 100.0, 310.0, 730.0 })
            x[i] += float(0.15 * std::sin(2.0 * Pi * f * double(i) / Rate + f));

    for (int os = 0; os < OversamplingCount; os++)
    {
        const double limit { os == 0 ? -120.0 : -25.0 }; // HIIR's halfbands aren't perfectly flat near Nyquist
        char what[96];

        Rig off;
        off.set(Param::Oversampling, os);
        off.set(Param::Of(0, Param::Enabled), 0.0);
        const double a { Null(off, x) };
        std::snprintf(what, sizeof(what), "os %d: band off nulls with the input at the latency (dB)", os);
        Check(a < limit, what, a, limit);

        Rig dry;
        dry.set(Param::Oversampling, os);
        dry.set(Param::Mix, 0.0);
        dry.set(Param::Of(0, Param::Drive), 1.0);
        const double b { Null(dry, x) };
        std::snprintf(what, sizeof(what), "os %d: Mix 0 %% nulls with the input (dB)", os);
        Check(b < limit, what, b, limit);

        Rig bypass;
        bypass.set(Param::Oversampling, os);
        bypass.set(Param::Bypass, 1.0);
        bypass.set(Param::OutputGain, 12.0);
        const double c { Null(bypass, x) };
        std::snprintf(what, sizeof(what), "os %d: Bypass nulls with the input (dB)", os);
        Check(c < limit, what, c, limit);
    }

    // Oversampled, a band at Mix 0 sits exactly on the dry signal (both through the same filters)
    std::vector<float> tone { Sine(0.5, 3000.0, 0.3) };
    Rig a, b;
    a.set(Param::Oversampling, 2);
    a.set(Param::Of(0, Param::BandMix), 0.0);
    b.set(Param::Oversampling, 2);
    b.set(Param::Mix, 0.0);
    a.run(tone);
    b.run(tone);
    double worst { 0.0 };

    for (size_t i = 4800; i < tone.size(); i++)
        worst = std::max(worst, double(std::abs(a.ol[i] - b.ol[i])));

    Check(Db(worst) < -100.0, "os 2: a band's dry and the global dry are in phase (dB)", Db(worst), -100.0);
}

void Compensation()
{
    for (int s = 0; s < int(Style::Count); s++)
    {
        Rig rig;
        rig.set(Param::Of(0, Param::Style), s);
        rig.set(Param::Of(0, Param::Drive), 0.5);
        const std::vector<float> x { Sine(0.125, 1000.0, 0.5) };
        rig.run(x);
        const double change { Db(Rms(rig.ol, 12000, 24000) / Rms(x, 12000, 24000)) };
        char what[96];
        std::snprintf(what, sizeof(what), "%-18s drive 50 %%: level change at -18 dBFS (dB)", StyleName(Style(s)));
        Check(std::abs(change) < 9.0, what, change, 0.0);
    }

    for (Style s : { Style::SubtleTube, Style::SubtleTape, Style::SubtleSaturation, Style::SubtleTransformer })
    {
        Rig rig;
        rig.set(Param::Of(0, Param::Style), int(s));
        rig.set(Param::Of(0, Param::Drive), 0.0);
        const std::vector<float> x { Sine(0.125, 1000.0, 0.5) };
        rig.run(x);
        const double thd { 100.0 * Residual(rig.ol, 1000.0, 12000, 24000) };
        char what[96];
        std::snprintf(what, sizeof(what), "%-18s drive 0 %%: THD+N at -18 dBFS (%%)", StyleName(s));
        Check(thd < 1.0, what, thd, 0.0);
    }

    // More drive, more harmonics
    Rig low, high;
    for (Rig *r : { &low, &high })
    {
        r->set(Param::Of(0, Param::Style), int(Style::WarmTube));
        r->set(Param::Of(0, Param::Drive), r == &low ? 0.2 : 0.9);
        r->run(Sine(0.125, 1000.0, 0.5));
    }

    const double a { 100.0 * Residual(low.ol, 1000.0, 12000, 24000) }, b { 100.0 * Residual(high.ol, 1000.0, 12000, 24000) };
    Check(b > a * 3.0, "Warm Tube: THD at drive 90 % over drive 20 % (ratio)", b / std::max(a, 1e-9), 3.0);
}

void Feedback()
{
    for (bool unrestricted : { false, true })
    {
        Rig rig;
        rig.set(Param::Unrestricted, unrestricted ? 1.0 : 0.0);
        rig.set(Param::Of(0, Param::Style), int(Style::HeavySaturation));
        rig.set(Param::Of(0, Param::Drive), 0.6);
        rig.set(Param::Of(0, Param::Feedback), 1.0);
        rig.set(Param::Of(0, Param::FeedbackFreq), NormFromFreq(440.0));
        std::vector<float> x { Sine(0.3, 220.0, 0.3) };
        x.resize(size_t(Rate * 2.0), 0.f);
        rig.run(x);
        const double tail { Db(Rms(rig.ol, size_t(Rate * 1.5), size_t(Rate * 2.0))) };
        bool finite { true };

        for (float v : rig.ol)
            finite &= std::isfinite(v) && std::abs(v) < 8.f;

        Check(finite, unrestricted ? "Unrestricted feedback stays bounded" : "Feedback stays bounded", finite, 1.0);

        if (unrestricted)
            Check(tail > -40.0, "Unrestricted feedback keeps ringing after the input (dB)", tail, -40.0);
        else
            Check(tail < -80.0, "Feedback dies away once the input stops (dB)", tail, -80.0);
    }
}

void Modulation()
{
    Rig rig;
    rig.set(Param::OfSource(0, Param::A), int(Shape::Sine));
    rig.set(Param::OfSource(0, Param::B), std::log(2.0 / 0.02) / std::log(2500.0)); // 2 Hz
    rig.set(Param::OfSlot(0, Param::SlotSource), 1);
    rig.set(Param::OfSlot(0, Param::SlotTarget), Param::Of(0, Param::Level) + 1);
    rig.set(Param::OfSlot(0, Param::SlotAmount), 0.25);
    rig.run(Sine(0.125, 1000.0, 1.0));
    double lo { 1e9 }, hi { 0.0 };

    for (size_t i = 4800; i + 960 < rig.ol.size(); i += 960)
    {
        const double v { Db(Rms(rig.ol, i, i + 960)) };
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }

    Check(hi - lo > 12.0, "LFO 1 on Band 1 Level: the output's swing (dB)", hi - lo, 12.0);
    Check(rig.engine.modNorm[Param::Of(0, Param::Level)].load() >= 0.f, "The modulated level is published", rig.engine.modNorm[Param::Of(0, Param::Level)].load(), 0.5);
}

void Everything()
{
    std::mt19937 rng { 2 };
    std::uniform_real_distribution<float> noise { -1.f, 1.f };
    std::vector<float> x(size_t(Rate * 1.0));

    for (size_t i = 0; i < x.size(); i++)
        x[i] = 0.7f * noise(rng) * float(std::exp(-double(i % 12000) / 3000.0)) + 0.3f * float(std::sin(2.0 * Pi * 110.0 * double(i) / Rate));

    for (int s = 0; s < int(Style::Count); s++)
        for (int os : { 0, 2 })
        {
            Rig rig;
            rig.set(Param::Oversampling, os);
            rig.set(Param::BandCount, 3);

            for (int b = 0; b < 3; b++)
            {
                rig.set(Param::Of(b, Param::Style), s);
                rig.set(Param::Of(b, Param::Drive), 0.8);
                rig.set(Param::Of(b, Param::Feedback), 0.6);
                rig.set(Param::Of(b, Param::Dynamics), b == 1 ? -0.5 : 0.5);
                rig.set(Param::Of(b, Param::Treble), 6.0);
            }

            const auto t0 { std::chrono::steady_clock::now() };
            rig.run(x);
            const double seconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() };
            double peak { 0.0 };
            bool finite { true };

            for (float v : rig.ol)
            {
                finite &= std::isfinite(v);
                peak = std::max(peak, double(std::abs(v)));
            }

            char what[96];
            std::snprintf(what, sizeof(what), "%-18s os %d, 3 bands: finite, peak (CPU %.2f%%)", StyleName(Style(s)), os, 100.0 * seconds);
            Check(finite && peak < 8.0, what, peak, 1.0);
        }
}

}

int main()
{
    Crossovers();
    Transparent();
    Compensation();
    Feedback();
    Modulation();
    Everything();

    if (Failures)
    {
        std::printf("%d failed\n", Failures);
        return 1;
    }

    std::printf("All passed\n");
    return 0;
}
