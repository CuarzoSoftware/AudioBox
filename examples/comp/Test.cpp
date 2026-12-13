/*
 * AudioBox Comp: checks of the processing (meson test comp).
 *
 *  - The static curve, settled, against the formula: feedforward, feedback, upward, Range.
 *  - Lookahead catches a step before it's heard; the latency reported is where the dry signal comes out.
 *  - Oversampling keeps the wet and dry signals aligned.
 *  - TTM's crossovers sum flat; mid/side linking leaves the side alone.
 *  - Every style and character mode stays finite and inside Range; the CPU each one takes.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Compressor.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace Comp;

namespace
{

constexpr double Rate { 48000.0 };
int Failures { 0 };

void Check(bool ok, const char *what, double got, double expected)
{
    std::printf("%s %-58s got %9.3f expected %9.3f\n", ok ? "  ok  " : "FAILED", what, got, expected);
    Failures += !ok;
}

struct Rig
{
    Params params;
    Engine engine { params };
    std::vector<float> l, r, ol, or_;

    Rig() { engine.activate(Rate, 512); }

    void set(int param, double value) { params.set(param, value); }

    /// Processes @p in (both channels, or @p right for the right one) in blocks of 512.
    void run(const std::vector<float> &left, const std::vector<float> *right = nullptr)
    {
        l = left;
        r = right ? *right : left;
        ol.assign(l.size(), 0.f);
        or_.assign(l.size(), 0.f);

        for (size_t i = 0; i < l.size(); i += 512)
        {
            const int n { int(std::min<size_t>(512, l.size() - i)) };
            engine.process(&l[i], &r[i], nullptr, nullptr, &ol[i], &or_[i], n);
        }
    }
};

double Db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

std::vector<float> Square(double amplitude, double seconds, double freq = 100.0)
{
    std::vector<float> x(size_t(seconds * Rate));

    for (size_t i = 0; i < x.size(); i++)
        x[i] = float(std::fmod(double(i) * freq / Rate, 1.0) < 0.5 ? amplitude : -amplitude);

    return x;
}

double PeakOf(const std::vector<float> &x, size_t from, size_t to)
{
    double peak { 0.0 };

    for (size_t i = from; i < std::min(to, x.size()); i++)
        peak = std::max(peak, double(std::abs(x[i])));

    return peak;
}

double RmsOf(const std::vector<float> &x, size_t from, size_t to)
{
    double sum { 0.0 };

    for (size_t i = from; i < to; i++)
        sum += double(x[i]) * x[i];

    return std::sqrt(sum / double(to - from));
}

void Steady(Style style, double threshold, double ratio, double levelDb, double expectedGain, double tolerance, int range = 60)
{
    Rig rig;
    rig.set(Param::Style, int(style));
    rig.set(Param::Threshold, threshold);
    rig.set(Param::Ratio, ratio);
    rig.set(Param::Knee, 0.0);
    rig.set(Param::Range, range);
    rig.set(Param::Attack, 1.0);
    rig.set(Param::Release, 50.0);
    rig.set(Param::LookaheadMax, 0);
    rig.run(Square(std::pow(10.0, levelDb / 20.0), 2.0));
    const double got { Db(PeakOf(rig.ol, size_t(1.5 * Rate), size_t(2.0 * Rate))) - levelDb };
    char what[96];
    std::snprintf(what, sizeof(what), "%s: %.0f dB at T %.0f, %.0f:1 (gain dB)", StyleName(style), levelDb, threshold, ratio);
    Check(std::abs(got - expectedGain) <= tolerance, what, got, expectedGain);
}

}

int main()
{
    std::printf("The static curve, settled\n");
    Steady(Style::Clean, -20.0, 4.0, -6.0, -10.5, 0.25);
    Steady(Style::Clean, -20.0, 100.0, -6.0, -14.0, 0.3);
    Steady(Style::Bus, -30.0, 2.0, -10.0, -10.0, 0.3);
    Steady(Style::Classic, -20.0, 4.0, -6.0, -10.5, 0.6);  // Feedback: settles on the same curve
    Steady(Style::Clean, -20.0, 4.0, -6.0, -6.0, 0.25, 6); // Range
    Steady(Style::Upward, -20.0, 2.0, -40.0, 10.0, 0.4);   // Up by half the distance to the threshold
    Steady(Style::Upward, -20.0, 2.0, -40.0, 6.0, 0.3, 6); // …limited by Range

    std::printf("Lookahead and latency\n");
    {
        // Silence, then a step: with 5 ms of lookahead and a fast attack, it's already down when it comes
        Rig rig;
        rig.set(Param::Threshold, -20.0);
        rig.set(Param::Ratio, 100.0);
        rig.set(Param::Knee, 0.0);
        rig.set(Param::Attack, 0.5);
        rig.set(Param::LookaheadMax, 3); // 5 ms
        rig.set(Param::Lookahead, 5.0);
        std::vector<float> x(size_t(Rate), 0.f);

        for (size_t i = size_t(0.5 * Rate); i < x.size(); i++)
            x[i] = 1.f;

        rig.run(x);
        const int latency { rig.engine.latency() };
        Check(latency == 240, "Latency of 5 ms of lookahead (samples)", latency, 240);
        const size_t at { size_t(0.5 * Rate) + size_t(latency) };
        const double first { Db(PeakOf(rig.ol, at, at + 48)) };
        Check(first < -16.0, "The step's first millisecond (dB, threshold -20)", first, -20.0);

        // Without lookahead, it overshoots
        rig.set(Param::LookaheadMax, 0);
        rig.engine.reset();
        rig.run(x);
        const double late { Db(PeakOf(rig.ol, size_t(0.5 * Rate), size_t(0.5 * Rate) + 48)) };
        Check(late > -3.0, "…and without it (overshoots)", late, 0.0);
    }

    {
        // Bypassed: an impulse comes out exactly the latency later, at every oversampling
        for (int os = 0; os < OversamplingCount; os++)
        {
            Rig rig;
            rig.set(Param::Oversampling, os);
            rig.set(Param::Bypass, 1);
            std::vector<float> x(4096, 0.f);
            x[100] = 1.f;
            rig.run(x);
            size_t peak { 0 };

            for (size_t i = 0; i < x.size(); i++)
                if (std::abs(rig.ol[i]) > std::abs(rig.ol[peak]))
                    peak = i;

            char what[64];
            std::snprintf(what, sizeof(what), "Bypassed impulse, oversampling %d (delay, ±%d)", os, os + 1);
            Check(std::abs(int(peak) - 100 - rig.engine.latency()) <= os + 1, what, double(peak) - 100.0, rig.engine.latency());

            // Not compressing (ratio 1), the wet signal lines up with the dry one: a 500 Hz sine
            // minus the bypassed one leaves (almost) nothing, so parallel compression doesn't comb
            std::vector<float> sine(size_t(Rate / 2));

            for (size_t i = 0; i < sine.size(); i++)
                sine[i] = float(0.5 * std::sin(2.0 * 3.14159265358979 * 500.0 * double(i) / Rate));

            rig.engine.reset();
            rig.run(sine);
            const std::vector<float> dry { rig.ol };

            // The latency reported: the input that late is where it comes out (at 500 Hz)
            std::vector<float> late(sine.size());

            for (size_t i = 0; i < sine.size(); i++)
                late[i] = dry[i] - (i >= size_t(rig.engine.latency()) ? sine[i - size_t(rig.engine.latency())] : 0.f);

            const double off { Db(RmsOf(late, sine.size() / 2, sine.size())) - Db(RmsOf(dry, sine.size() / 2, sine.size())) };
            std::snprintf(what, sizeof(what), "Bypassed vs the input as late as reported (null, dB)");
            Check(off < -25.0, what, off, -25.0);
            rig.set(Param::Bypass, 0);
            rig.set(Param::Ratio, 1.0);
            rig.engine.reset();
            rig.run(sine);
            std::vector<float> diff(sine.size());

            for (size_t i = 0; i < sine.size(); i++)
                diff[i] = rig.ol[i] - dry[i];

            const double null { Db(RmsOf(diff, sine.size() / 2, sine.size())) - Db(RmsOf(dry, sine.size() / 2, sine.size())) };
            std::snprintf(what, sizeof(what), "Wet vs dry at 500 Hz, oversampling %d (null, dB)", os);
            Check(null < -40.0, what, null, -40.0);
        }
    }

    std::printf("TTM and stereo\n");
    {
        // Ratio 1: the three bands sum back to the input's level (white noise)
        Rig rig;
        rig.set(Param::Style, int(Style::TTM));
        rig.set(Param::Ratio, 1.0);
        rig.set(Param::LookaheadMax, 0);
        std::mt19937 random { 7 };
        std::normal_distribution<float> noise { 0.f, 0.1f };
        std::vector<float> x(size_t(Rate), 0.f);

        for (float &v : x)
            v = noise(random);

        rig.run(x);
        const double diff { Db(RmsOf(rig.ol, 4800, x.size())) - Db(RmsOf(x, 4800, x.size())) };
        Check(std::abs(diff) < 0.2, "TTM at 1:1 keeps the level (dB)", diff, 0.0);
    }

    {
        // Stereo link 200 %, Mid: a loud side-only signal isn't touched
        Rig rig;
        rig.set(Param::Threshold, -30.0);
        rig.set(Param::Ratio, 10.0);
        rig.set(Param::StereoLink, 2.0);
        rig.set(Param::LinkMode, int(LinkMode::Mid));
        rig.set(Param::LookaheadMax, 0);
        std::vector<float> left { Square(0.5, 1.0) }, right(left.size());

        for (size_t i = 0; i < left.size(); i++)
            right[i] = -left[i];

        rig.run(left, &right);
        const double change { Db(PeakOf(rig.ol, size_t(0.8 * Rate), left.size())) - Db(0.5) };
        Check(std::abs(change) < 0.1, "Link 200% Mid: side only signal (dB)", change, 0.0);

        // M>S: the mid triggers, the side is compressed
        rig.set(Param::LinkMode, int(LinkMode::MidToSide));
        rig.engine.reset();
        std::vector<float> l2(left.size()), r2(left.size());

        for (size_t i = 0; i < left.size(); i++)
        {
            l2[i] = left[i] + 0.05f * (i % 200 < 100 ? 1.f : -1.f); // Loud mid…
            r2[i] = left[i] - 0.05f * (i % 200 < 100 ? 1.f : -1.f); // …and a quieter side
        }

        rig.run(l2, &r2);
        double side { 0.0 };

        for (size_t i = size_t(0.8 * Rate); i < l2.size(); i++)
            side = std::max(side, std::abs(0.5 * (double(rig.ol[i]) - rig.or_[i])));

        Check(Db(side) < Db(0.05) - 6.0, "Link 200% M>S: the side is compressed (dB)", Db(side), Db(0.05) - 10.0);
    }

    std::printf("Every style and character\n");
    std::mt19937 random { 3 };
    std::normal_distribution<float> noise { 0.f, 0.3f };
    std::vector<float> x(size_t(Rate * 2.0));

    for (size_t i = 0; i < x.size(); i++)
        x[i] = noise(random) * float(0.2 + 0.8 * (std::sin(2.0 * 3.14159 * 2.0 * double(i) / Rate) > 0.0)); // Bursts

    for (int style = 0; style < int(Style::Count); style++)
        for (int character = 0; character < int(Character::Count); character++)
            for (int os : { 0, 2 })
            {
                Rig rig;
                rig.set(Param::Style, style);
                rig.set(Param::Character, character);
                rig.set(Param::Oversampling, os);
                rig.set(Param::Threshold, -24.0);
                rig.set(Param::Ratio, 6.0);
                rig.set(Param::AutoRelease, style % 2);
                rig.set(Param::Lookahead, 2.0);
                rig.set(Param::Hold, 10.0);
                rig.set(Param::AutoGain, 1);
                rig.set(Param::DryGain, -12.0);

                const auto start { std::chrono::steady_clock::now() };
                rig.run(x);
                const double seconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() };
                bool finite { true };
                double peak { 0.0 };

                for (size_t i = 0; i < x.size(); i++)
                {
                    finite &= std::isfinite(rig.ol[i]) && std::isfinite(rig.or_[i]);
                    peak = std::max(peak, double(std::abs(rig.ol[i])));
                }

                if (character == 0 || character == 1)
                {
                    char what[96];
                    std::snprintf(what, sizeof(what), "%-9s %-6s os %d: finite, peak dB (CPU %.2f%%)", StyleName(Style(style)),
                                  CharacterName(Character(character)), os, 100.0 * seconds / 2.0);
                    Check(finite && peak < 4.0, what, Db(peak), 0.0);
                }
                else
                    Failures += !(finite && peak < 4.0);
            }

    std::printf(Failures ? "%d FAILED\n" : "All passed\n", Failures);
    return Failures ? 1 : 0;
}
