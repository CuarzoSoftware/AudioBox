/*
 * AudioBox Delay: checks of the processing (meson test delay).
 *
 *  - Echoes land at the delay time (free, synced, with an offset, panned) with the feedback's level;
 *    ping-pong, cross feedback and the polarity switches send them where they say.
 *  - Freeze holds the loop; Mix at 0 % and Bypass give the input back; 200 % feedback stays bounded.
 *  - Tape mode bends the pitch while the time changes, Stretch mode doesn't; Pitch shifts by its
 *    semitones (mirrored on the right when asked).
 *  - Each filter shape, measured in the loop, matches the response the display draws; resonant
 *    styles self-oscillate at the top of Q, and Auto Mute stops it when the input goes silent.
 *  - Extra taps, modulation (an XLFO on the time, the EG from MIDI), mid/side and width.
 *  - Every effect at once, moving, stays finite; the CPU it takes.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Delay.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace Delay;

namespace
{

constexpr double Rate { 48000.0 };
constexpr double Pi { 3.14159265358979323846 };
int Failures { 0 };

void Check(bool ok, const char *what, double got, double expected)
{
    std::printf("%s %-66s got %10.4f expected %10.4f\n", ok ? "  ok  " : "FAILED", what, got, expected);
    Failures += !ok;
}

double Db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

struct Rig
{
    Params params;
    Engine engine { params };
    std::vector<float> ol, or_;

    Rig()
    {
        engine.activate(Rate, 512);

        // A plain delay: wet only, no drive, no filters
        set(Param::Mix, 1.0);
        set(Param::DriveOn, 0.0);
        set(Param::Sync, 0.0);

        for (int f = 0; f < MaxFilters; f++)
            set(Param::OfFilter(f, Param::FUsed), 0.0);
    }

    void set(int param, double value) { params.set(param, value); }

    void run(const std::vector<float> &l, const std::vector<float> &r, bool reset = true, const Transport *transport = nullptr)
    {
        if (reset)
            engine.reset();

        ol.assign(l.size(), 0.f);
        or_.assign(l.size(), 0.f);

        for (size_t i = 0; i < l.size(); i += 256)
        {
            const int n { int(std::min<size_t>(256, l.size() - i)) };
            engine.process(&l[i], &r[i], nullptr, nullptr, &ol[i], &or_[i], n, transport);
        }
    }
};

std::vector<float> Impulse(size_t length, size_t at = 0, float value = 0.1f)
{
    std::vector<float> x(length, 0.f);
    x[at] = value;
    return x;
}

/// Where the largest |sample| is in [from, to).
size_t PeakAt(const std::vector<float> &x, size_t from, size_t to)
{
    size_t best { from };

    for (size_t i = from; i < std::min(to, x.size()); i++)
        if (std::abs(x[i]) > std::abs(x[best]))
            best = i;

    return best;
}

double Rms(const std::vector<float> &x, size_t from, size_t to)
{
    double sum { 0.0 };

    for (size_t i = from; i < to; i++)
        sum += double(x[i]) * x[i];

    return std::sqrt(sum / double(std::max<size_t>(1, to - from)));
}

double Peak(const std::vector<float> &x, size_t from, size_t to)
{
    double peak { 0.0 };

    for (size_t i = from; i < std::min(to, x.size()); i++)
        peak = std::max(peak, double(std::abs(x[i])));

    return peak;
}

/// The frequency from rising zero crossings (interpolated) in [from, to).
double Frequency(const std::vector<float> &x, size_t from, size_t to)
{
    double first { -1.0 }, last { -1.0 };
    int crossings { 0 };

    for (size_t i = from + 1; i < to; i++)
        if (x[i - 1] < 0.f && x[i] >= 0.f)
        {
            const double at { double(i - 1) + double(-x[i - 1]) / double(x[i] - x[i - 1]) };

            if (first < 0.0)
                first = at;
            else
                crossings++;

            last = at;
        }

    return crossings > 0 ? crossings * Rate / (last - first) : 0.0;
}

/// The frequency of the strongest partial within ±10 % of @p near (a Hann-windowed DFT, refined).
double PeakFrequency(const std::vector<float> &x, size_t from, size_t to, double near)
{
    const size_t n { to - from };
    auto power = [&](double hz) {
        double re { 0.0 }, im { 0.0 };

        for (size_t i = 0; i < n; i++)
        {
            const double w { 0.5 - 0.5 * std::cos(2.0 * Pi * double(i) / double(n)) };
            const double ph { 2.0 * Pi * hz * double(i) / Rate };
            re += w * x[from + i] * std::cos(ph);
            im -= w * x[from + i] * std::sin(ph);
        }

        return re * re + im * im;
    };

    double best { near }, bestPower { -1.0 };

    for (double hz = near * 0.9; hz <= near * 1.1; hz += 0.5)
        if (const double p { power(hz) }; p > bestPower)
        {
            bestPower = p;
            best = hz;
        }

    for (double hz = best - 0.5; hz <= best + 0.5; hz += 0.02)
        if (const double p { power(hz) }; p > bestPower)
        {
            bestPower = p;
            best = hz;
        }

    return best;
}

std::vector<float> Sine(size_t length, double hz, double amplitude)
{
    std::vector<float> x(length);

    for (size_t i = 0; i < length; i++)
        x[i] = float(amplitude * std::sin(2.0 * Pi * hz * double(i) / Rate));

    return x;
}

/* ------------------------------------------- The echoes ------------------------------------------ */

void Echoes()
{
    std::printf("Echoes\n");
    const size_t length { size_t(Rate * 1.0) };

    {
        Rig rig;
        rig.set(Param::Time, 100.0);
        rig.set(Param::Feedback, 0.5);
        const std::vector<float> in { Impulse(length) };
        rig.run(in, in);
        const size_t a { PeakAt(rig.ol, 1, 7000) }, b { PeakAt(rig.ol, 7000, 12000) };
        Check(a == 4800, "first echo at 100 ms (samples)", double(a), 4800.0);
        Check(b == 9600, "second echo at 200 ms (samples)", double(b), 9600.0);
        Check(std::abs(rig.ol[a] - 0.1) < 0.002, "first echo's level", rig.ol[a], 0.1);
        Check(std::abs(rig.ol[b] / rig.ol[a] - 0.5) < 0.01, "50 % feedback: the second echo at half", rig.ol[b] / rig.ol[a], 0.5);
        Check(std::abs(rig.or_[a] - 0.1) < 0.002, "the right channel too", rig.or_[a], 0.1);
    }

    {
        // Synced: 1/4 at 120 BPM is 500 ms, Offset 150 % (dotted) 750 ms
        Rig rig;
        rig.set(Param::Sync, 1.0);
        rig.set(Param::Division, 4.0);
        rig.set(Param::Offset, 1.5);
        rig.set(Param::Feedback, 0.0);
        Transport transport;
        transport.tempo = 120.0;
        const std::vector<float> in { Impulse(size_t(Rate * 1.2)) };
        rig.run(in, in, true, &transport);
        const size_t a { PeakAt(rig.ol, 1, rig.ol.size()) };
        Check(a == 36000, "1/4 synced at 120 BPM, offset 150 %: 750 ms", double(a), 36000.0);
    }

    {
        // Time pan fully right: the right channel's time 400 %
        Rig rig;
        rig.set(Param::Time, 50.0);
        rig.set(Param::TimePan, 1.0);
        rig.set(Param::Feedback, 0.0);
        const std::vector<float> in { Impulse(length) };
        rig.run(in, in);
        Check(PeakAt(rig.ol, 1, length) == 2400, "time pan right: left at 50 ms", double(PeakAt(rig.ol, 1, length)), 2400.0);
        Check(PeakAt(rig.or_, 1, length) == 9600, "time pan right: right at 200 ms", double(PeakAt(rig.or_, 1, length)), 9600.0);
    }

    {
        // Ping-pong from the left: left, right, left
        Rig rig;
        rig.set(Param::Time, 100.0);
        rig.set(Param::Feedback, 0.8);
        rig.set(Param::PingPongMode, 1.0);
        const std::vector<float> in { Impulse(length) };
        rig.run(in, in);
        Check(std::abs(rig.ol[4800]) > 0.05 && std::abs(rig.or_[4800]) < 1e-4, "ping-pong: the first echo on the left only", rig.or_[4800], 0.0);
        Check(std::abs(rig.or_[9600]) > 0.04 && std::abs(rig.ol[9600]) < 1e-4, "ping-pong: the second on the right only", rig.ol[9600], 0.0);
        Check(std::abs(rig.ol[14400]) > 0.03 && std::abs(rig.or_[14400]) < 1e-4, "ping-pong: the third on the left again", rig.or_[14400], 0.0);
    }

    {
        // Cross feedback: an echo on the left comes back on the right; inverted polarity
        Rig rig;
        rig.set(Param::Time, 100.0);
        rig.set(Param::Feedback, 0.5);
        rig.set(Param::CrossFeedback, 1.0);
        rig.set(Param::InvertL, 1.0);
        const std::vector<float> l { Impulse(length) }, r(length, 0.f);
        rig.run(l, r);
        Check(std::abs(rig.or_[9600] - 0.05) < 0.002, "cross feedback: the left's echo repeats on the right", rig.or_[9600], 0.05);
        Check(std::abs(rig.ol[9600]) < 1e-4, "cross feedback: not on the left", rig.ol[9600], 0.0);
        Check(rig.ol[14400] < -0.02, "inverted left feedback: the third echo upside down", rig.ol[14400], -0.025);
    }
}

/* -------------------------------------- Freeze, mix, bypass -------------------------------------- */

void Holding()
{
    std::printf("Freeze, mix, bypass, feedback\n");
    std::mt19937 rng { 7 };
    std::normal_distribution<float> noise { 0.f, 0.1f };
    const size_t length { size_t(Rate * 4.0) };

    {
        // Freeze after 0.5 s of noise; the input goes on: the loop ignores it and holds
        Rig rig;
        rig.set(Param::Time, 250.0);
        rig.set(Param::Feedback, 0.3);
        std::vector<float> l(length), r(length);

        for (size_t i = 0; i < length; i++)
        {
            l[i] = noise(rng);
            r[i] = noise(rng);
        }

        rig.engine.reset();
        std::vector<float> ol(length), or_(length);

        for (size_t i = 0; i < length; i += 256)
        {
            if (i >= size_t(Rate * 0.5))
                rig.set(Param::Freeze, 1.0);

            rig.engine.process(&l[i], &r[i], &ol[i], &or_[i], 256);
        }

        const double early { Rms(ol, size_t(Rate * 0.75), size_t(Rate * 1.0)) }, late { Rms(ol, size_t(Rate * 3.75), size_t(Rate * 4.0)) };
        Check(std::abs(Db(late / early)) < 0.3, "freeze holds the loop's level (dB, 3 s later)", Db(late / early), 0.0);

        // The loop repeats itself every 250 ms exactly
        double diff { 0.0 }, sum { 0.0 };

        for (size_t i = size_t(Rate * 3.0); i < size_t(Rate * 3.25); i++)
        {
            diff += std::pow(double(ol[i]) - ol[i - 12000], 2.0);
            sum += double(ol[i]) * ol[i];
        }

        Check(Db(std::sqrt(diff / sum)) < -60.0, "frozen: each pass is the last one (difference, dB)", Db(std::sqrt(diff / sum)), -120.0);
    }

    {
        Rig rig;
        rig.set(Param::Mix, 0.0);
        std::vector<float> in(size_t(Rate * 0.5));

        for (float &x : in)
            x = noise(rng);

        rig.run(in, in);
        double worst { 0.0 };

        for (size_t i = 0; i < in.size(); i++)
            worst = std::max(worst, double(std::abs(rig.ol[i] - in[i])));

        Check(worst < 1e-6, "Mix 0 %: the input, untouched", worst, 0.0);

        rig.set(Param::Mix, 1.0);
        rig.set(Param::Bypass, 1.0);
        rig.run(in, in);
        worst = 0.0;

        for (size_t i = 0; i < in.size(); i++)
            worst = std::max(worst, double(std::abs(rig.or_[i] - in[i])));

        Check(worst < 1e-6, "Bypass: the input, untouched", worst, 0.0);
    }

    {
        // 200 % feedback: the saturation holds it
        Rig rig;
        rig.set(Param::Time, 80.0);
        rig.set(Param::Feedback, 2.0);
        rig.set(Param::DriveOn, 1.0);
        rig.set(Param::Drive, 1.0);
        std::vector<float> in(size_t(Rate * 10.0));

        for (size_t i = 0; i < size_t(Rate); i++)
            in[i] = noise(rng);

        rig.run(in, in);
        const double peak { Peak(rig.ol, 0, rig.ol.size()) };
        Check(std::isfinite(peak) && peak < 4.0 && peak > 0.1, "200 % feedback for 10 s: bounded (peak)", peak, 2.0);
    }
}

void DriveKeepsTheLoop()
{
    // Drive pushes the input, not the loop: 40 % feedback at 100 % drive still dies away
    Rig rig;
    rig.set(Param::Time, 100.0);
    rig.set(Param::Feedback, 0.4);
    rig.set(Param::DriveOn, 1.0);
    rig.set(Param::Drive, 1.0);
    const std::vector<float> in { Impulse(size_t(Rate * 2.0), 0, 0.001f) };
    rig.run(in, in);
    const double first { std::abs(rig.ol[4800]) }, fifth { std::abs(rig.ol[24000]) };
    Check(std::abs(first / 0.001 / std::pow(10.0, 18.0 / 20.0) - 1.0) < 0.002, "Drive 100 %: a quiet input 18 dB hotter", first / 0.001, std::pow(10.0, 18.0 / 20.0));
    Check(std::abs(fifth / first - std::pow(0.4, 4.0)) < 0.002, "Drive 100 %: the repeats still fall by the feedback (5th/1st)", fifth / first, std::pow(0.4, 4.0));
}

/* ------------------------------------------ Time and pitch --------------------------------------- */

void TimeAndPitch()
{
    std::printf("Tape, Stretch, Pitch\n");
    const size_t length { size_t(Rate * 2.0) };
    const std::vector<float> in { Sine(length, 500.0, 0.25) };

    for (int mode = 0; mode < 2; mode++)
    {
        // The time grows from 100 ms to 300 ms at 1 s: Tape's pitch drops while it moves, Stretch's doesn't
        Rig rig;
        rig.set(Param::Time, 100.0);
        rig.set(Param::Feedback, 0.0);
        rig.set(Param::Read, mode);
        rig.engine.reset();
        std::vector<float> ol(length), or_(length);

        for (size_t i = 0; i < length; i += 256)
        {
            if (i >= size_t(Rate))
                rig.set(Param::Time, 300.0);

            rig.engine.process(&in[i], &in[i], &ol[i], &or_[i], 256);
        }

        const double during { Frequency(ol, size_t(Rate * 1.02), size_t(Rate * 1.08)) };

        if (mode == 0)
            Check(during < 400.0 && during > 100.0, "Tape: the pitch drops while the time grows (Hz)", during, 125.0);
        else
        {
            // Stretch's crossfades: away from them, exactly the input's pitch
            Check(std::abs(Frequency(ol, size_t(Rate * 1.3), size_t(Rate * 1.9)) - 500.0) < 0.5, "Stretch: the pitch never changes (Hz)",
                  Frequency(ol, size_t(Rate * 1.3), size_t(Rate * 1.9)), 500.0);
        }

        const size_t settled { size_t(Rate * 1.6) };
        Check(std::abs(Frequency(ol, settled, length) - 500.0) < 0.5, mode ? "Stretch: settled, the input's pitch (Hz)" : "Tape: settled, the input's pitch (Hz)",
              Frequency(ol, settled, length), 500.0);
    }

    for (int inLoop = 0; inLoop < 2; inLoop++)
    {
        Rig rig;
        rig.set(Param::Time, 100.0);
        rig.set(Param::Feedback, 0.0);
        rig.set(Param::PitchOn, 1.0);
        rig.set(Param::Pitch, 12.0);
        rig.set(Param::PitchMirror, 1.0);
        rig.set(Param::PitchInLoop, inLoop);
        const std::vector<float> sine { Sine(length, 440.0, 0.25) };
        rig.run(sine, sine);

        const size_t from { size_t(Rate * 0.5) }, to { from + 32768 };
        const double left { PeakFrequency(rig.ol, from, to, 880.0) }, right { PeakFrequency(rig.or_, from, to, 220.0) };
        Check(std::abs(left - 880.0) < 1.0, inLoop ? "Pitch +12 in the loop: an octave up (Hz)" : "Pitch +12 after the loop: an octave up (Hz)", left, 880.0);
        Check(std::abs(right - 220.0) < 1.0, "Pitch mirrored: the right an octave down (Hz)", right, 220.0);
    }

    {
        // The pitch shifter's own delay is taken from the heads: the echo stays at the time
        Rig rig;
        rig.set(Param::Time, 100.0);
        rig.set(Param::Feedback, 0.0);
        rig.set(Param::PitchOn, 1.0);
        rig.set(Param::Pitch, 0.0);
        const std::vector<float> imp { Impulse(size_t(Rate * 0.3)) };
        rig.run(imp, imp);
        const size_t a { PeakAt(rig.ol, 1, rig.ol.size()) };
        Check(a == 4800, "Pitch on: the echo still at 100 ms (samples)", double(a), 4800.0);
    }
}

/* --------------------------------------------- Filters ------------------------------------------- */

void Filters()
{
    std::printf("Filters (measured in the loop vs the drawn response)\n");

    struct Case { Shape shape; int style, slope; double freq, q, gain, at; const char *what; };
    const Case cases[] {
        { Shape::LowPass, 0, 0, 1000.0, 0.7071, 0.0, 2000.0, "low pass 12 dB/oct, 1 kHz, at 2 kHz" },
        { Shape::LowPass, 0, 3, 1000.0, 0.7071, 0.0, 1500.0, "low pass 48 dB/oct, 1 kHz, at 1.5 kHz" },
        { Shape::LowPass, 0, 1, 1000.0, 4.0, 0.0, 1000.0, "low pass 24 dB/oct, Q 4, at its peak" },
        { Shape::HighPass, 0, 1, 1000.0, 0.7071, 0.0, 500.0, "high pass 24 dB/oct, 1 kHz, at 500 Hz" },
        { Shape::BandPass, 0, 0, 1000.0, 2.0, 0.0, 1500.0, "band pass Q 2, at 1.5 kHz" },
        { Shape::Bell, 0, 0, 1000.0, 1.0, 9.0, 1000.0, "bell +9 dB" },
        { Shape::Bell, 0, 0, 1000.0, 2.0, -12.0, 1300.0, "bell -12 dB Q 2, at 1.3 kHz" },
        { Shape::LowShelf, 0, 0, 300.0, 0.7071, 6.0, 100.0, "low shelf +6 dB at 300 Hz, at 100 Hz" },
        { Shape::HighShelf, 0, 0, 3000.0, 0.7071, -8.0, 10000.0, "high shelf -8 dB at 3 kHz, at 10 kHz" },
        { Shape::Notch, 0, 0, 1000.0, 1.0, 0.0, 800.0, "notch 1 kHz, at 800 Hz" },
        { Shape::LowPass, 1, 0, 1000.0, 2.0, 0.0, 1300.0, "Classic low pass, Q 2, quiet, at 1.3 kHz" },
    };

    for (const Case &c : cases)
    {
        Rig rig;
        rig.set(Param::Time, 50.0);
        rig.set(Param::Feedback, 0.0);
        rig.set(Param::OfFilter(0, Param::FUsed), 1.0);
        rig.set(Param::OfFilter(0, Param::FShape), double(int(c.shape)));
        rig.set(Param::OfFilter(0, Param::FStyle), c.style);
        rig.set(Param::OfFilter(0, Param::FSlope), c.slope);
        rig.set(Param::OfFilter(0, Param::FFreq), NormFromFreq(c.freq));
        rig.set(Param::OfFilter(0, Param::FQ), c.q);
        rig.set(Param::OfFilter(0, Param::FGain), c.gain);
        const double amplitude { 0.01 };
        const std::vector<float> in { Sine(size_t(Rate * 0.6), c.at, amplitude) };
        rig.run(in, in);
        const double measured { Db(Rms(rig.ol, size_t(Rate * 0.3), size_t(Rate * 0.6)) * std::sqrt(2.0) / amplitude) };
        const double drawn { Engine::Response(c.shape, c.style, c.slope, FreqFromNorm(NormFromFreq(c.freq)), c.q, c.gain, c.at, Rate) };
        Check(std::abs(measured - drawn) < 0.25, c.what, measured, drawn);
    }

    for (int mute = 0; mute < 2; mute++)
    {
        // Classic at the top of Q rings on its own; Auto Mute stops it once the input is silent
        Rig rig;
        rig.set(Param::Time, 50.0);
        rig.set(Param::Feedback, 0.0);
        rig.set(Param::AutoMute, mute);
        rig.set(Param::OfFilter(0, Param::FUsed), 1.0);
        rig.set(Param::OfFilter(0, Param::FShape), double(int(Shape::LowPass)));
        rig.set(Param::OfFilter(0, Param::FStyle), 1.0);
        rig.set(Param::OfFilter(0, Param::FFreq), NormFromFreq(800.0));
        rig.set(Param::OfFilter(0, Param::FQ), MaxQ);
        const std::vector<float> in { Impulse(size_t(Rate * 3.0), 0, 0.5f) };
        rig.run(in, in);
        const double late { Rms(rig.ol, size_t(Rate * 2.5), size_t(Rate * 3.0)) };

        if (mute)
            Check(Db(late) < -80.0, "Auto Mute: the self-oscillation stops (dB)", Db(late), -120.0);
        else
        {
            Check(Db(late) > -35.0, "Classic at the top of Q self-oscillates, 2.5 s later (dB)", Db(late), -20.0);
            Check(std::abs(Frequency(rig.ol, size_t(Rate * 2.5), size_t(Rate * 3.0)) / 800.0 - 1.0) < 0.1, "at its frequency (Hz)",
                  Frequency(rig.ol, size_t(Rate * 2.5), size_t(Rate * 3.0)), 800.0);
        }
    }

    {
        // Per channel routing: filter 1 on the left only, filter 2 on the right only
        Rig rig;
        rig.set(Param::Time, 50.0);
        rig.set(Param::Feedback, 0.0);
        rig.set(Param::FilterRouting, double(int(Routing::PerChannel)));
        rig.set(Param::OfFilter(0, Param::FUsed), 1.0);
        rig.set(Param::OfFilter(0, Param::FShape), double(int(Shape::Bell)));
        rig.set(Param::OfFilter(0, Param::FGain), -12.0);
        rig.set(Param::OfFilter(0, Param::FFreq), NormFromFreq(1000.0));
        const std::vector<float> in { Sine(size_t(Rate * 0.5), 1000.0, 0.01) };
        rig.run(in, in);
        const double l { Db(Rms(rig.ol, size_t(Rate * 0.3), size_t(Rate * 0.5)) * std::sqrt(2.0) / 0.01) };
        const double r { Db(Rms(rig.or_, size_t(Rate * 0.3), size_t(Rate * 0.5)) * std::sqrt(2.0) / 0.01) };
        Check(std::abs(l + 12.0) < 0.3 && std::abs(r) < 0.1, "per channel: filter 1 on the left only (left dB)", l, -12.0);
    }
}

/* ------------------------------------- Taps, modulation, stereo ---------------------------------- */

void Taps()
{
    std::printf("Taps, modulation, stereo\n");
    const size_t length { size_t(Rate * 1.0) };

    {
        Rig rig;
        rig.set(Param::Time, 200.0);
        rig.set(Param::Feedback, 0.0);
        rig.set(Param::TapCount, 2.0);
        rig.set(Param::OfTap(0, Param::TTime), 0.25);
        rig.set(Param::OfTap(0, Param::TLevel), 0.5);
        rig.set(Param::OfTap(0, Param::TPan), 1.0);
        rig.set(Param::OfTap(1, Param::TTime), 0.5);
        rig.set(Param::OfTap(1, Param::TLevel), 0.25);
        const std::vector<float> in { Impulse(length) };
        rig.run(in, in);
        Check(std::abs(rig.or_[2400] - 0.05) < 0.002 && std::abs(rig.ol[2400]) < 1e-4, "tap 2 at 25 %, 50 % level, panned right", rig.or_[2400], 0.05);
        Check(std::abs(rig.ol[4800] - 0.025) < 0.002, "tap 3 at 50 %, 25 % level", rig.ol[4800], 0.025);
        Check(std::abs(rig.ol[9600] - 0.1) < 0.002, "the main tap at 100 %", rig.ol[9600], 0.1);
    }

    {
        // XLFO 1 on the time: the delay moves around its value
        Rig rig;
        rig.set(Param::Time, 100.0);
        rig.set(Param::OfLfo(0, Param::LRate), NormFromRate(4.0));
        rig.set(Param::OfSlot(0, Param::SlotSource), Lfo1 + 1);
        rig.set(Param::OfSlot(0, Param::SlotTarget), Param::Time + 1);
        rig.set(Param::OfSlot(0, Param::SlotAmount), 0.1);
        std::vector<float> in(256 * 94, 0.f), ol(in.size()), or_(in.size());
        double lo { 1e9 }, hi { 0.0 };
        rig.engine.reset();

        for (size_t i = 0; i < in.size(); i += 256)
        {
            rig.engine.process(&in[i], &in[i], &ol[i], &or_[i], 256);
            lo = std::min(lo, rig.engine.delaySeconds(0));
            hi = std::max(hi, rig.engine.delaySeconds(0));
        }

        // ±10 % of the knob's scale (5 ms … 2 s, logarithmic) around 100 ms: 55 … 182 ms
        Check(std::abs(lo * 1000.0 - 100.0 / std::pow(400.0, 0.1)) < 3.0 && std::abs(hi * 1000.0 - 100.0 * std::pow(400.0, 0.1)) < 3.0,
              "XLFO on the time: it swings ±10 % of the knob (low, ms)", lo * 1000.0, 100.0 / std::pow(400.0, 0.1));
    }

    {
        // The EG from MIDI: attack while held, release after
        Rig rig;
        rig.set(Param::EgStart + Param::ETrigger, double(int(EgTrigger::Midi)));
        rig.set(Param::EgStart + Param::EAttack, 10.0);
        rig.set(Param::EgStart + Param::ESustain, 0.5);
        std::vector<float> in(256, 0.f), ol(256), or_(256);
        rig.engine.reset();
        rig.engine.process(in.data(), in.data(), ol.data(), or_.data(), 256);
        const double before { rig.engine.sourceNow[Eg].load() };
        rig.engine.noteOn(60, 1.0);

        for (int k = 0; k < 40; k++)
            rig.engine.process(in.data(), in.data(), ol.data(), or_.data(), 256);

        const double held { rig.engine.sourceNow[Eg].load() };
        rig.engine.noteOff(60);

        for (int k = 0; k < 200; k++)
            rig.engine.process(in.data(), in.data(), ol.data(), or_.data(), 256);

        Check(before == 0.0 && std::abs(held - 0.5) < 0.02, "EG from MIDI: at its sustain while the note is held", held, 0.5);
        Check(rig.engine.sourceNow[Eg].load() == 0.0, "EG: back to 0 after its release", rig.engine.sourceNow[Eg].load(), 0.0);
    }

    {
        // Mid/side: a mono input with the time panned stays mono (only the mid's time counts)
        Rig rig;
        rig.set(Param::ChannelMode, 1.0);
        rig.set(Param::Time, 100.0);
        rig.set(Param::TimePan, 0.6);
        const std::vector<float> in { Impulse(length) };
        rig.run(in, in);
        double worst { 0.0 };

        for (size_t i = 0; i < length; i++)
            worst = std::max(worst, double(std::abs(rig.ol[i] - rig.or_[i])));

        Check(worst < 1e-6, "mid/side: a mono input stays mono", worst, 0.0);
    }

    {
        // Width 0: the wet signal in mono, even with the times panned
        Rig rig;
        rig.set(Param::Width, 0.0);
        rig.set(Param::Time, 100.0);
        rig.set(Param::TimePan, 0.5);
        const std::vector<float> l { Impulse(length) }, r(length, 0.f);
        rig.run(l, r);
        double worst { 0.0 };

        for (size_t i = 0; i < length; i++)
            worst = std::max(worst, double(std::abs(rig.ol[i] - rig.or_[i])));

        Check(worst < 1e-6, "width 0 %: mono", worst, 0.0);
    }
}

/* -------------------------------------------- Stress, CPU ---------------------------------------- */

void Stress()
{
    std::printf("Everything at once\n");
    Rig rig;
    rig.set(Param::Mix, 0.5);
    rig.set(Param::Feedback, 1.2);
    rig.set(Param::CrossFeedback, 0.4);
    rig.set(Param::DriveOn, 1.0);
    rig.set(Param::Drive, 0.7);
    rig.set(Param::LofiOn, 1.0);
    rig.set(Param::DiffuseOn, 1.0);
    rig.set(Param::Diffuse, 0.9);
    rig.set(Param::DynamicsOn, 1.0);
    rig.set(Param::PitchOn, 1.0);
    rig.set(Param::Pitch, 7.0);
    rig.set(Param::TapCount, ExtraTaps);

    for (int f = 0; f < MaxFilters; f++)
    {
        rig.set(Param::OfFilter(f, Param::FUsed), 1.0);
        rig.set(Param::OfFilter(f, Param::FShape), f % 3 == 0 ? 0.0 : double(f % int(Shape::Count)));
        rig.set(Param::OfFilter(f, Param::FStyle), double(f * 2 % StyleCount));
        rig.set(Param::OfFilter(f, Param::FSlope), 3.0);
        rig.set(Param::OfFilter(f, Param::FQ), 12.0);
        rig.set(Param::OfFilter(f, Param::FFreq), 0.2 + 0.12 * f);
    }

    for (int s = 0; s < 6; s++)
    {
        rig.set(Param::OfSlot(s, Param::SlotSource), (s % Sources) + 1);
        rig.set(Param::OfSlot(s, Param::SlotTarget), (s % 2 ? Param::OfFilter(s, Param::FFreq) : Param::Time) + 1);
        rig.set(Param::OfSlot(s, Param::SlotAmount), 0.5);
    }

    std::mt19937 rng { 3 };
    std::normal_distribution<float> noise { 0.f, 0.3f };
    std::vector<float> in(size_t(Rate * 10.0));

    for (float &x : in)
        x = noise(rng);

    for (int stretch = 0; stretch < 2; stretch++)
    {
        rig.set(Param::Read, stretch);
        const auto start { std::chrono::steady_clock::now() };
        rig.run(in, in);
        const double seconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() };
        const double peak { Peak(rig.ol, 0, rig.ol.size()) };
        Check(std::isfinite(peak) && peak < 16.0, stretch ? "Stretch, everything on, moving: finite (peak)" : "Tape, everything on, moving: finite (peak)", peak, 4.0);
        std::printf("        CPU: %.2f %% of one core (15 taps, 6 filters at 48 dB/oct, every effect)\n", 100.0 * seconds / 10.0);
    }

    Rig plain;
    plain.set(Param::Feedback, 0.5);
    const auto start { std::chrono::steady_clock::now() };
    plain.run(in, in);
    std::printf("        CPU: %.2f %% of one core (the defaults)\n", 100.0 * std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / 10.0);
}

}

int main()
{
    Echoes();
    Holding();
    DriveKeepsTheLoop();
    TimeAndPitch();
    Filters();
    Taps();
    Stress();

    std::printf(Failures ? "%d FAILED\n" : "All passed\n", Failures);
    return Failures ? 1 : 0;
}
