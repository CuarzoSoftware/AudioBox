/*
 * AudioBox Verb: checks of the processing (meson test verb).
 *
 *  - The decay time measured per octave (Schroeder's backward integration, T30) follows T60(f),
 *    what the display draws, for each style, Decay Rate, Brightness and a decay rate EQ band.
 *  - Mix at 0 % and Bypass give the input back; the predelay delays the reverb's start.
 *  - Freeze keeps the tail; Width at 0 makes it mono; ducking lowers it under the input; the auto
 *    gate cuts it after the hold time.
 *  - Extreme settings stay finite and bounded; the CPU each style takes.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Reverb.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace Verb;

namespace
{

constexpr double Rate { 48000.0 };
constexpr double Pi { 3.14159265358979323846 };
int Failures { 0 };

void Check(bool ok, const char *what, double got, double expected)
{
    std::printf("%s %-64s got %9.3f expected %9.3f\n", ok ? "  ok  " : "FAILED", what, got, expected);
    Failures += !ok;
}

struct Rig
{
    Params params;
    Engine engine { params };
    std::vector<float> l, r, ol, or_;

    explicit Rig(bool wetOnly = true)
    {
        // The reverb alone unless asked: no dry, no early reflections, no modulation
        if (wetOnly)
        {
            set(Param::Mix, 1.0);
            set(Param::Character, 0.0);
            set(Param::Distance, 0.0);
            set(Param::Thickness, 0.0);
        }

        engine.activate(Rate, 512);
    }

    void set(int param, double value) { params.set(param, value); }

    /// From silence, the settings in place (unless @p fresh is false: it goes on gliding)
    void run(const std::vector<float> &left, const std::vector<float> &right, bool fresh = true)
    {
        if (fresh)
            engine.reset();

        l = left;
        r = right;
        ol.assign(l.size(), 0.f);
        or_.assign(l.size(), 0.f);

        for (size_t i = 0; i < l.size(); i += 512)
        {
            const int n { int(std::min<size_t>(512, l.size() - i)) };
            engine.process(&l[i], &r[i], &ol[i], &or_[i], n);
        }
    }

    void run(const std::vector<float> &x, bool fresh = true) { run(x, x, fresh); }
};

double Db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

double Rms(const std::vector<float> &x, size_t from, size_t to)
{
    double sum { 0.0 };
    to = std::min(to, x.size());

    for (size_t i = from; i < to; i++)
        sum += double(x[i]) * x[i];

    return std::sqrt(sum / double(std::max<size_t>(1, to - from)));
}

std::vector<float> Noise(double seconds, double amplitude, unsigned seed = 1)
{
    std::mt19937 rng { seed };
    std::uniform_real_distribution<float> u { -1.f, 1.f };
    std::vector<float> x(size_t(seconds * Rate));

    for (float &v : x)
        v = float(amplitude) * u(rng);

    return x;
}

std::vector<float> Impulse(double seconds)
{
    std::vector<float> x(size_t(seconds * Rate), 0.f);
    x[0] = 1.f;
    return x;
}

/// The decay time of @p ir in the octave around @p freq: T30 from Schroeder's integral.
double MeasureT60(const std::vector<float> &ir, double freq)
{
    // A third of an octave around it (two RBJ band passes): wider, the neighbors' longer decays
    // would take over the end of the curve
    const double w { 2.0 * Pi * freq / Rate }, alpha { std::sin(w) / (2.0 * 4.3) }, a0 { 1.0 + alpha };
    const double b0 { alpha / a0 }, b2 { -alpha / a0 }, a1 { -2.0 * std::cos(w) / a0 }, a2 { (1.0 - alpha) / a0 };
    std::vector<double> y(ir.begin(), ir.end());

    for (int pass = 0; pass < 2; pass++)
    {
        double z1 { 0.0 }, z2 { 0.0 };

        for (double &v : y)
        {
            const double x { v }, o { b0 * x + z1 };
            z1 = -a1 * o + z2;
            z2 = b2 * x - a2 * o;
            v = o;
        }
    }

    std::vector<double> edc(y.size());
    double sum { 0.0 };

    for (size_t i = y.size(); i-- > 0;)
    {
        sum += y[i] * y[i];
        edc[i] = sum;
    }

    // The line through -5 and -35 dB (least squares), extrapolated to -60
    const double top { edc[0] };
    double sx { 0.0 }, sy { 0.0 }, sxx { 0.0 }, sxy { 0.0 };
    int n { 0 };

    for (size_t i = 0; i < edc.size(); i++)
    {
        const double db { 10.0 * std::log10(std::max(edc[i] / top, 1e-30)) };

        if (db > -5.0)
            continue;

        if (db < -35.0)
            break;

        const double t { double(i) / Rate };
        sx += t;
        sy += db;
        sxx += t * t;
        sxy += t * db;
        n++;
    }

    if (n < 10)
        return 0.0;

    const double slope { (n * sxy - sx * sy) / (n * sxx - sx * sx) };
    return -60.0 / slope;
}

void Decay(const char *name, Rig &rig, double tolerance)
{
    const Settings s { rig.params.settings() };
    const double longest { T60(s, 125.0) > T60(s, 8000.0) ? T60(s, 125.0) : T60(s, 8000.0) };
    rig.engine.reset();
    rig.run(Impulse(std::max(1.0, 1.0 * std::max(longest, T60(s, 1000.0))) + 0.3));

    std::vector<float> ir(rig.ol.size());

    for (size_t i = 0; i < ir.size(); i++)
        ir[i] = 0.5f * (rig.ol[i] + rig.or_[i]);

    for (double f : { 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0 })
    {
        const double expected { T60(s, f) }, got { MeasureT60(ir, f) };
        char what[96];
        std::snprintf(what, sizeof(what), "%s: decay at %5.0f Hz (s)", name, f);
        Check(std::abs(got / expected - 1.0) < tolerance, what, got, expected);
    }
}

void DecayTimes()
{
    {
        Rig rig;
        Decay("Modern, Hall", rig, 0.15);
    }
    {
        Rig rig;
        rig.set(Param::Space, 0.15);
        Decay("Modern, small room", rig, 0.2);
    }
    {
        Rig rig;
        rig.set(Param::DecayRate, 2.0);
        rig.set(Param::Brightness, 0.9);
        Decay("Modern, Decay Rate 200 %, Brightness 90 %", rig, 0.15);
    }
    {
        Rig rig;
        rig.set(Param::Brightness, 0.1);
        rig.set(Param::OfDecay(0, Param::DUsed), 1.0);
        rig.set(Param::OfDecay(0, Param::DFreq), EQ::NormFromFreq(2000.0));
        rig.set(Param::OfDecay(0, Param::DRate), 0.35);
        rig.set(Param::OfDecay(0, Param::DQ), EQ::NormFromQ(0.8));
        rig.set(Param::OfDecay(1, Param::DUsed), 1.0);
        rig.set(Param::OfDecay(1, Param::DShape), double(DecayShape::LowShelf));
        rig.set(Param::OfDecay(1, Param::DFreq), EQ::NormFromFreq(200.0));
        rig.set(Param::OfDecay(1, Param::DRate), 1.8);
        Decay("Modern, decay EQ (2 kHz × 0.35, low shelf × 1.8)", rig, 0.2);
    }
    {
        Rig rig;
        rig.set(Param::StyleParam, double(Style::Vintage));
        rig.set(Param::Character, 0.3);
        rig.set(Param::Thickness, 0.3);
        Decay("Vintage", rig, 0.2);
    }
    {
        Rig rig;
        rig.set(Param::StyleParam, double(Style::Plate));
        rig.set(Param::Space, 0.4);
        rig.set(Param::Thickness, 0.3);
        Decay("Plate", rig, 0.2);
    }
}

void Transparent()
{
    const std::vector<float> x { Noise(0.5, 0.5) };

    {
        Rig rig(false);
        rig.set(Param::Mix, 0.0);
        rig.engine.reset();
        rig.run(x);
        double worst { 0.0 };

        for (size_t i = 0; i < x.size(); i++)
            worst = std::max(worst, double(std::abs(rig.ol[i] - x[i])));

        Check(worst < 1e-6, "Mix 0 %: the input back (largest difference)", worst, 0.0);
    }
    {
        Rig rig(false);
        rig.set(Param::Bypass, 1.0);
        rig.engine.reset();
        rig.run(x);
        double worst { 0.0 };

        for (size_t i = 0; i < x.size(); i++)
            worst = std::max(worst, double(std::abs(rig.ol[i] - x[i])));

        Check(worst < 1e-6, "Bypass: the input back (largest difference)", worst, 0.0);
    }
    {
        // The reverb at the default mix, against the dry level (sustained noise)
        Rig rig(false);
        const std::vector<float> n { Noise(3.0, 0.25) };
        rig.run(n);
        const double in { Rms(n, size_t(1.0 * Rate), n.size()) };
        Rig wet;
        wet.set(Param::Character, 0.3);
        wet.set(Param::Distance, 0.3);
        wet.set(Param::Thickness, 0.25);
        wet.run(n);
        const double level { Db(Rms(wet.ol, size_t(1.0 * Rate), n.size()) / in) };
        Check(level > -9.0 && level < 1.0, "Default reverb, 100 % wet, against its input (dB)", level, -4.0);
    }
}

void Predelay()
{
    Rig rig;
    rig.set(Param::Predelay, 120.0);
    rig.engine.reset();
    rig.run(Impulse(0.5));
    size_t first { 0 };

    for (size_t i = 0; i < rig.ol.size(); i++)
        if (std::abs(rig.ol[i]) > 1e-6 || std::abs(rig.or_[i]) > 1e-6)
        {
            first = i;
            break;
        }

    Check(first >= size_t(0.120 * Rate) - 2, "Predelay 120 ms: the reverb's first sample (ms)", first * 1000.0 / Rate, 120.0);

    Rig synced;
    synced.set(Param::PredelaySync, 3.0); // 1/16 at 120 BPM: 125 ms
    const Transport t { 120.0 };
    synced.engine.reset();
    std::vector<float> x { Impulse(0.5) }, l(x.size()), r(x.size());

    for (size_t i = 0; i < x.size(); i += 512)
        synced.engine.process(&x[i], &x[i], &l[i], &r[i], int(std::min<size_t>(512, x.size() - i)), &t);

    first = 0;

    for (size_t i = 0; i < l.size(); i++)
        if (std::abs(l[i]) > 1e-6)
        {
            first = i;
            break;
        }

    Check(first >= size_t(0.125 * Rate) - 2 && first < size_t(0.130 * Rate), "Predelay synced to 1/16 at 120 BPM (ms)", first * 1000.0 / Rate, 125.0);
}

void Freeze()
{
    Rig rig;
    rig.engine.reset();
    std::vector<float> x { Noise(1.0, 0.3) };
    x.resize(size_t(7.0 * Rate), 0.f);
    rig.l = x;
    rig.r = x;
    rig.ol.assign(x.size(), 0.f);
    rig.or_.assign(x.size(), 0.f);

    for (size_t i = 0; i < x.size(); i += 512)
    {
        if (i >= size_t(0.95 * Rate))
            rig.set(Param::Freeze, 1.0);

        rig.engine.process(&rig.l[i], &rig.r[i], &rig.ol[i], &rig.or_[i], int(std::min<size_t>(512, x.size() - i)));
    }

    const double early { Rms(rig.ol, size_t(1.5 * Rate), size_t(2.0 * Rate)) };
    const double late { Rms(rig.ol, size_t(6.5 * Rate), size_t(7.0 * Rate)) };
    Check(std::abs(Db(late / early)) < 3.0, "Freeze: the tail after 5 more seconds (dB)", Db(late / early), 0.0);
}

void Width()
{
    Rig rig;
    rig.set(Param::Width, 0.0);
    rig.run(Noise(1.0, 0.3, 1), Noise(1.0, 0.3, 2));
    double worst { 0.0 };

    for (size_t i = 0; i < rig.ol.size(); i++)
        worst = std::max(worst, double(std::abs(rig.ol[i] - rig.or_[i])));

    Check(worst < 1e-5, "Width 0 %: left and right the same (largest difference)", worst, 0.0);

    Rig wide;
    wide.run(Noise(1.0, 0.3, 1), Noise(1.0, 0.3, 2));
    double lr { 0.0 }, ll { 0.0 }, rr { 0.0 };

    for (size_t i = size_t(0.3 * Rate); i < wide.ol.size(); i++)
    {
        lr += double(wide.ol[i]) * wide.or_[i];
        ll += double(wide.ol[i]) * wide.ol[i];
        rr += double(wide.or_[i]) * wide.or_[i];
    }

    const double correlation { lr / std::sqrt(ll * rr) };
    Check(std::abs(correlation) < 0.3, "Width 100 %: left and right decorrelated (correlation)", correlation, 0.0);
}

void DuckingAndGate()
{
    const std::vector<float> x { Noise(2.0, 0.5) };
    Rig plain, ducked;
    ducked.set(Param::Ducking, 1.0);
    plain.run(x);
    ducked.run(x);
    const double under { Db(Rms(ducked.ol, size_t(1.0 * Rate), x.size()) / Rms(plain.ol, size_t(1.0 * Rate), x.size())) };
    Check(under < -10.0, "Ducking 100 %: the reverb under the input (dB)", under, -15.0);

    std::vector<float> burst { Noise(0.5, 0.5) };
    burst.resize(size_t(2.0 * Rate), 0.f);
    Rig open, gated;
    gated.set(Param::AutoGate, 1.0);
    gated.set(Param::GateHold, 200.0);
    open.run(burst);
    gated.run(burst);
    const size_t from { size_t((0.5 + 0.2 + 0.05 + 0.5) * Rate) };
    const double tail { Db(Rms(gated.ol, from, from + size_t(0.2 * Rate))) };
    const double kept { Db(Rms(open.ol, from, from + size_t(0.2 * Rate))) };
    Check(tail < -80.0 && kept > -60.0, "Auto gate: the tail half a second after the hold (dB)", tail, -80.0);
    const double held { Db(Rms(gated.ol, size_t(0.55 * Rate), size_t(0.65 * Rate)) / Rms(open.ol, size_t(0.55 * Rate), size_t(0.65 * Rate))) };
    Check(std::abs(held) < 0.5, "Auto gate: untouched during the hold (dB)", held, 0.0);
}

void Everything()
{
    for (int st = 0; st < int(Style::Count); st++)
    {
        Rig rig(false);
        rig.set(Param::StyleParam, st);
        rig.set(Param::Space, 1.0);
        rig.set(Param::DecayRate, 4.0);
        rig.set(Param::Character, 1.0);
        rig.set(Param::Thickness, 1.0);
        rig.set(Param::Width, 1.5);
        rig.set(Param::Brightness, 1.0);
        rig.set(Param::OfDecay(0, Param::DUsed), 1.0);
        rig.set(Param::OfDecay(0, Param::DRate), 4.0);
        rig.set(Param::OfPost(0, EQ::Param::Used), 1.0);
        rig.set(Param::OfPost(0, EQ::Param::Gain), 12.0);
        rig.set(Param::OfPost(0, EQ::Param::Shape), double(EQ::Shape::LowShelf));

        const std::vector<float> x { Noise(6.0, 0.7, unsigned(st + 3)) };
        const auto start { std::chrono::steady_clock::now() };
        rig.run(x);
        const double seconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / 6.0 };

        // Moving everything while it plays
        std::mt19937 rng { 7u };
        std::uniform_real_distribution<double> u { 0.0, 1.0 };
        bool finite { true };
        double peak { 0.0 };

        for (int round = 0; round < 40; round++)
        {
            for (int p : { int(Param::Space), int(Param::DecayRate), int(Param::Predelay), int(Param::Character), int(Param::Distance), int(Param::Thickness), int(Param::Brightness) })
                rig.set(p, Info(p).min + u(rng) * (Info(p).max - Info(p).min));

            rig.run(std::vector<float>(x.begin(), x.begin() + 4800), false);

            for (float v : rig.ol)
            {
                finite &= std::isfinite(v);
                peak = std::max(peak, double(std::abs(v)));
            }
        }

        char what[96];
        std::snprintf(what, sizeof(what), "%-8s extreme and moving: finite, peak (CPU %.2f%%)", StyleName(Style(st)), 100.0 * seconds);
        Check(finite && peak < 16.0, what, peak, 1.0);
    }
}

}

int main()
{
    DecayTimes();
    Transparent();
    Predelay();
    Freeze();
    Width();
    DuckingAndGate();
    Everything();

    if (Failures)
    {
        std::printf("%d failed\n", Failures);
        return 1;
    }

    std::printf("All passed\n");
    return 0;
}
