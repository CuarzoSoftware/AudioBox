/*
 * AudioBox EQ: checks of the processing against the analog prototypes, and its cost.
 *
 * Every mode's impulse response is measured (FFT) and compared with what it should be: the analog
 * magnitude (all modes), the analog phase (Natural Phase), a pure delay (Linear Phase).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Engine.h"

#include <pffft/pffft.h>
#include <pffft/pffft_double.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <thread>
#include <vector>

using namespace EQ;

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr double Rate { 48000.0 };
int Failures { 0 };

void Check(bool ok, const char *what, double value, double limit)
{
    std::printf("  %s %-58s %9.4f (limit %g)\n", ok ? "ok  " : "FAIL", what, value, limit);
    std::fflush(stdout);
    Failures += !ok;
}

void SetBand(Params &p, int b, Shape shape, double freq, double gain, double q, int slope = 1, Placement placement = Placement::Stereo)
{
    p.set(Param::Of(b, Param::Used), 1.0);
    p.set(Param::Of(b, Param::Enabled), 1.0);
    p.set(Param::Of(b, Param::Shape), int(shape));
    p.set(Param::Of(b, Param::Slope), slope);
    p.set(Param::Of(b, Param::Freq), NormFromFreq(freq));
    p.set(Param::Of(b, Param::Gain), gain);
    p.set(Param::Of(b, Param::Q), NormFromQ(q));
    p.set(Param::Of(b, Param::Placement), int(placement));
}

/// Runs silence until the designer had time to hand its filter over, then the impulse response.
void Impulse(Engine &e, int length, std::vector<float> &l, std::vector<float> &r, int inChannel = 2)
{
    std::vector<float> zl(512), zr(512), ol(512), orr(512);

    for (int i = 0; i < 40; i++)
    {
        e.process(zl.data(), zr.data(), ol.data(), orr.data(), 512);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }

    e.reset();
    l.assign(size_t(length), 0.0f);
    r.assign(size_t(length), 0.0f);
    std::vector<float> il(size_t(length), 0.0f), ir(size_t(length), 0.0f);

    if (inChannel != 1)
        il[0] = 1.0f;

    if (inChannel != 0)
        ir[0] = 1.0f;

    for (int done = 0; done < length; done += 128)
    {
        const int n { std::min(128, length - done) };
        e.process(il.data() + done, ir.data() + done, l.data() + done, r.data() + done, n);
    }
}

/// The spectrum of @p x (zero padded to a power of two), bins 0 to N/2.
std::vector<Complex> Spectrum(const std::vector<float> &x, int &N)
{
    N = 1;
    while (N < int(x.size()))
        N *= 2;

    PFFFTD_Setup *setup { pffftd_new_setup(N, PFFFT_REAL) };
    auto *in { static_cast<double*>(pffftd_aligned_malloc(size_t(N) * sizeof(double))) };
    auto *out { static_cast<double*>(pffftd_aligned_malloc(size_t(N) * sizeof(double))) };
    auto *work { static_cast<double*>(pffftd_aligned_malloc(size_t(N) * sizeof(double))) };

    for (int i = 0; i < N; i++)
        in[i] = i < int(x.size()) ? x[size_t(i)] : 0.0;

    pffftd_transform_ordered(setup, in, out, work, PFFFT_FORWARD);
    pffftd_destroy_setup(setup);

    std::vector<Complex> s(size_t(N / 2 + 1));
    s[0] = out[0];
    s[size_t(N / 2)] = out[1];

    for (int k = 1; k < N / 2; k++)
        s[size_t(k)] = { out[2 * k], out[2 * k + 1] };

    pffftd_aligned_free(in);
    pffftd_aligned_free(out);
    pffftd_aligned_free(work);
    return s;
}

struct Errors { double magnitude { 0.0 }, phase { 0.0 }, at { 0.0 }; };

/// Compares the measured response with @p expected (a function of the frequency) from @p from to @p to Hz.
template <typename F>
Errors Compare(const std::vector<float> &impulse, int latency, double from, double to, bool phase, F expected)
{
    int N;
    const std::vector<Complex> s { Spectrum(impulse, N) };
    Errors e;

    for (int k = 1; k < N / 2; k++)
    {
        const double f { k * Rate / N };

        if (f < from || f > to)
            continue;

        const Complex want { expected(f) };
        const Complex got { s[size_t(k)] * std::polar(1.0, 2.0 * Pi * f * latency / Rate) };
        const double wantDb { 20.0 * std::log10(std::max(std::abs(want), 1e-9)) };
        const double gotDb { 20.0 * std::log10(std::max(std::abs(got), 1e-9)) };

        if (wantDb < -60.0 && gotDb < -60.0)
            continue;

        if (std::abs(wantDb - gotDb) > e.magnitude)
        {
            e.magnitude = std::abs(wantDb - gotDb);
            e.at = f;
        }

        if (phase && wantDb > -30.0)
        {
            double d { std::arg(got / want) * 180.0 / Pi };
            e.phase = std::max(e.phase, std::abs(d));
        }
    }

    return e;
}

Complex Analog(const Params &p, double f, bool brickwall, int lane = 0)
{
    const Settings s { p.settings() };
    Complex h { 1.0 };

    for (const Band &b : s.bands)
        if (b.active() && b.lane(lane) && !b.midSide())
            h *= AnalogResponse(b, s.gainScale, f, brickwall);

    return h;
}

void Setup(Params &p)
{
    SetBand(p, 0, Shape::LowCut, 40.0, 0.0, 0.7071, 3);
    SetBand(p, 1, Shape::Bell, 250.0, -6.0, 1.5);
    SetBand(p, 2, Shape::Bell, 3000.0, 8.0, 0.8);
    SetBand(p, 3, Shape::HighShelf, 9000.0, 4.0, 0.7071, 1);
    SetBand(p, 4, Shape::HighCut, 17000.0, 0.0, 0.7071, 3);
}

double Benchmark(Params &p, int block, double seconds)
{
    Engine e { p };
    e.activate(Rate, block);
    std::vector<float> l(static_cast<size_t>(block)), r(static_cast<size_t>(block));
    std::mt19937 rng { 1 };
    std::uniform_real_distribution<float> noise { -0.5f, 0.5f };

    // Warm up (and let the designer make its filter)
    for (int i = 0; i < 200; i++)
    {
        for (int j = 0; j < block; j++)
            l[size_t(j)] = r[size_t(j)] = noise(rng);

        e.process(l.data(), r.data(), l.data(), r.data(), block);

        if (i % 20 == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const int blocks { int(seconds * Rate / block) };
    double worst { 0.0 };
    const auto start { std::chrono::steady_clock::now() };

    for (int i = 0; i < blocks; i++)
    {
        for (int j = 0; j < block; j++)
            l[size_t(j)] = r[size_t(j)] = noise(rng);

        const auto t0 { std::chrono::steady_clock::now() };
        e.process(l.data(), r.data(), l.data(), r.data(), block);
        worst = std::max(worst, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }

    const double elapsed { std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() };
    std::printf("    %.2f%% of one core on average, the slowest block %.1f%% of its time\n",
                100.0 * elapsed / seconds, 100.0 * worst / (block / Rate));
    e.deactivate();
    return 100.0 * elapsed / seconds;
}

}

int main()
{
    std::printf("Zero Latency\n");
    {
        Params p;
        Setup(p);
        Engine e { p };
        e.activate(Rate, 512);
        std::vector<float> l, r;
        Impulse(e, 65536, l, r);
        const Errors err { Compare(l, 0, 20.0, 12000.0, false, [&](double f) { return Analog(p, f, false); }) };
        Check(err.magnitude < 0.25, "magnitude vs analog, 20 Hz - 12 kHz (dB)", err.magnitude, 0.25);
        e.deactivate();
    }

    std::printf("Zero Latency, 4x oversampling\n");
    {
        Params p;
        Setup(p);
        p.set(Param::Oversampling, 2);
        Engine e { p };
        e.activate(Rate, 512);
        std::vector<float> l, r;
        Impulse(e, 65536, l, r);
        const int latency { e.latency() };
        const Errors err { Compare(l, latency, 20.0, 18000.0, false, [&](double f) { return Analog(p, f, false); }) };
        std::printf("  latency %d samples\n", latency);
        Check(err.magnitude < 0.25, "magnitude vs analog, 20 Hz - 18 kHz (dB)", err.magnitude, 0.25);
        e.deactivate();
    }

    std::printf("Natural Phase\n");
    {
        Params p;
        Setup(p);
        p.set(Param::Processing, int(Mode::NaturalPhase));
        Engine e { p };
        e.activate(Rate, 512);
        std::vector<float> l, r;
        Impulse(e, 65536, l, r);
        const int latency { e.latency() };
        const Errors err { Compare(l, latency, 20.0, 19000.0, true, [&](double f) { return Analog(p, f, false); }) };
        std::printf("  latency %d samples\n", latency);
        std::printf("  the largest magnitude error at %.0f Hz\n", err.at);
        Check(err.magnitude < 0.25, "magnitude vs analog, 20 Hz - 19 kHz (dB)", err.magnitude, 0.25);
        Check(err.phase < 5.0, "phase vs analog where above -30 dB (degrees)", err.phase, 5.0);
        e.deactivate();
    }

    for (int resolution : { 1, 4 })
    {
        std::printf("Linear Phase, %s\n", ResolutionName(resolution));
        Params p;
        Setup(p);
        p.set(Param::Processing, int(Mode::LinearPhase));
        p.set(Param::Resolution, resolution);
        Engine e { p };
        e.activate(Rate, 512);
        std::vector<float> l, r;
        const int latency { e.latency() };
        Impulse(e, 2 * latency + 4096, l, r);
        int peakAt { 0 };

        for (size_t i = 0; i < l.size(); i++)
            if (std::abs(l[i]) > std::abs(l[size_t(peakAt)]))
                peakAt = int(i);

        std::printf("  latency %d samples (%.1f ms), the impulse's peak at %d\n", latency, 1000.0 * latency / Rate, peakAt);
        const double from { resolution == 4 ? 20.0 : 150.0 };
        const Errors err { Compare(l, latency, from, 20000.0, true, [&](double f) { return Complex(std::abs(Analog(p, f, false))); }) };
        char what[80];
        std::snprintf(what, sizeof(what), "magnitude vs analog, %.0f Hz - 20 kHz (dB)", from);
        Check(err.magnitude < 0.3, what, err.magnitude, 0.3);
        Check(err.phase < 1.0, "phase: none, besides the delay (degrees)", std::abs(err.phase - 0.0), 1.0);
        e.deactivate();
    }

    std::printf("Linear Phase, a Mid band and a Left band together (one 2x2 stage)\n");
    {
        Params p;
        SetBand(p, 0, Shape::Bell, 1000.0, 9.0, 1.0, 1, Placement::Mid);
        SetBand(p, 1, Shape::Bell, 4000.0, -6.0, 2.0, 1, Placement::Left);
        p.set(Param::Processing, int(Mode::LinearPhase));
        p.set(Param::Resolution, 2);
        Engine e { p };
        e.activate(Rate, 512);
        std::vector<float> l, r;
        const int latency { e.latency() };
        Impulse(e, 2 * latency + 4096, l, r, 0); // Only the left input

        const Settings s { p.settings() };
        auto mid = [&](double f) { return std::abs(AnalogResponse(s.bands[0], 1.0, f, false)); };
        auto left = [&](double f) { return std::abs(AnalogResponse(s.bands[1], 1.0, f, false)); };
        // Left in only: L/R stage first (l), then M/S: out L = (m + 1)/2 · l, out R = (m - 1)/2 · l
        const Errors el { Compare(l, latency, 200.0, 20000.0, false, [&](double f) { return (mid(f) + 1.0) * 0.5 * left(f); }) };
        const Errors er { Compare(r, latency, 200.0, 20000.0, false, [&](double f) { return (mid(f) - 1.0) * 0.5 * left(f); }) };
        Check(el.magnitude < 0.3, "left out vs (m + 1)/2 · l (dB)", el.magnitude, 0.3);
        Check(er.magnitude < 0.5, "right out vs (m - 1)/2 · l, where above -60 dB (dB)", er.magnitude, 0.5);
        e.deactivate();
    }

    std::printf("Bypass: the input, delayed by the latency\n");
    {
        Params p;
        Setup(p);
        p.set(Param::Processing, int(Mode::LinearPhase));
        p.set(Param::Bypass, 1.0);
        Engine e { p };
        e.activate(Rate, 512);
        std::vector<float> l, r;
        const int latency { e.latency() };

        // The bypass glides in over a few milliseconds: settled after the warm up
        Impulse(e, latency + 1024, l, r);
        double error { 0.0 };

        for (size_t i = 0; i < l.size(); i++)
            error = std::max(error, double(std::abs(l[i] - (int(i) == latency ? 1.0f : 0.0f))));

        Check(error < 1e-4, "largest difference", error, 1e-4);
        e.deactivate();
    }

    std::printf("Cost: 8 bands, 128 frame blocks at 48 kHz\n");
    {
        auto eight = [](Params &p) {
            Setup(p);
            SetBand(p, 5, Shape::Notch, 60.0, 0.0, 8.0);
            SetBand(p, 6, Shape::LowShelf, 120.0, 3.0, 0.7071, 3);
            SetBand(p, 7, Shape::Bell, 800.0, -2.0, 4.0, 1, Placement::Side);
        };

        struct Case { const char *name; Mode mode; int resolution, oversampling; };
        const Case cases[] {
            { "Zero Latency", Mode::ZeroLatency, 0, 0 },
            { "Zero Latency, 2x", Mode::ZeroLatency, 0, 1 },
            { "Zero Latency, 8x", Mode::ZeroLatency, 0, 3 },
            { "Natural Phase", Mode::NaturalPhase, 0, 0 },
            { "Linear Phase, Medium", Mode::LinearPhase, 1, 0 },
            { "Linear Phase, Maximum", Mode::LinearPhase, 4, 0 },
        };

        for (const Case &c : cases)
        {
            std::printf("  %s\n", c.name);
            Params p;
            eight(p);
            p.set(Param::Processing, int(c.mode));
            p.set(Param::Resolution, c.resolution);
            p.set(Param::Oversampling, c.oversampling);
            Benchmark(p, 128, 4.0);
        }
    }

    std::printf(Failures ? "%d checks failed\n" : "All checks passed\n", Failures);
    return Failures ? 1 : 0;
}
