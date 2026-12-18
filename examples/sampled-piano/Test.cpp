/*
 * AudioBox Sampled Piano's tests: the engine with made-up samples (sines whose pitch and level say which
 * sample played), then, when the Salamander Grand Piano is installed, with it.
 *
 *   sampled-piano-test             the tests
 *   sampled-piano-test --download  downloads the samples first (to Library::DefaultDirectory())
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Piano.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

using namespace Piano;

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr double Rate { 48000.0 };
int failures { 0 }, checks { 0 };

void Check(bool ok, const char *what, double value = 0.0)
{
    checks++;

    if (!ok)
        failures++;

    std::printf("%s  %-62s %g\n", ok ? "ok  " : "FAIL", what, value);
}

double KeyFreq(int key) { return 440.0 * std::exp2((key - 69) / 12.0); }

/* Made-up samples: a note is a sine at its region's pitch, as loud as its layer, after a silence as
   long as its attack offset; the right channel is half the left. */
void Generate(const Sample &s, int64_t frame, float &l, float &r)
{
    const double t { double(frame) / SourceRate };

    switch (s.kind)
    {
    case Kind::Note:
    {
        const int64_t start { AttackOffset[s.layer][s.region] };

        if (frame < start)
        {
            l = r = 0.f;
            return;
        }

        const double ts { double(frame - start) / SourceRate };
        l = float(0.05 * (s.layer + 1) * std::sin(2.0 * Pi * KeyFreq(RegionKey(s.region)) * ts) * std::exp(-ts / 4.0));
        r = l * 0.5f;
        return;
    }
    case Kind::Hammer:
        l = r = float(0.3 * std::sin(2.0 * Pi * 3000.0 * t) * std::exp(-t / 0.05));
        return;
    case Kind::PedalDown:
    case Kind::PedalUp:
        l = r = float(0.3 * std::sin(2.0 * Pi * 60.0 * t) * std::exp(-t / 0.1));
        return;
    default:
        l = r = float(0.1 * std::sin(2.0 * Pi * 2.0 * KeyFreq(RegionKey(s.region)) * t) * std::exp(-t / 0.2));
        return;
    }
}

struct Rig
{
    Params params;
    Engine engine;
    std::vector<float> l, r;

    explicit Rig(std::shared_ptr<Library> library, bool quiet = true, bool trim = false) :
        engine(params, std::move(library))
    {
        if (!trim)
            params.set(Param::Volume, -Trim);

        // The made-up samples: at their level (no trim)
        if (quiet)
        {
            params.set(Param::Hammer, 0.0);
            params.set(Param::StringRes, 0.0);
            params.set(Param::PedalNoise, 0.0);
            params.set(Param::Sympathetic, 0.0);
        }

        engine.setOffline(true);
        engine.activate(Rate, 512);
    }

    /// @p seconds more, appended to l and r.
    void run(double seconds, int block = 256)
    {
        const int frames { int(seconds * Rate) };
        const size_t from { l.size() };
        l.resize(from + size_t(frames));
        r.resize(from + size_t(frames));

        for (int at = 0; at < frames; at += block)
        {
            const int n { std::min(block, frames - at) };
            engine.process(l.data() + from + size_t(at), r.data() + from + size_t(at), n);
        }
    }

    double rms(double from, double to, bool right = false) const
    {
        const std::vector<float> &x { right ? r : l };
        const size_t a { size_t(from * Rate) }, b { std::min(x.size(), size_t(to * Rate)) };
        double sum { 0.0 };

        for (size_t i = a; i < b; i++)
            sum += double(x[i]) * double(x[i]);

        return b > a ? std::sqrt(sum / double(b - a)) : 0.0;
    }

    double peak(double from, double to) const
    {
        double p { 0.0 };

        for (size_t i = size_t(from * Rate); i < std::min(l.size(), size_t(to * Rate)); i++)
            p = std::max(p, double(std::abs(l[i])));

        return p;
    }
};

/// The strongest frequency between @p lo and @p hi (a DFT scan, then refined).
double Pitch(const std::vector<float> &x, double from, double to, double lo, double hi)
{
    const size_t a { size_t(from * Rate) }, b { std::min(x.size(), size_t(to * Rate)) };

    auto power = [&](double f) {
        double re { 0.0 }, im { 0.0 };

        for (size_t i = a; i < b; i++)
        {
            const double w { 0.5 - 0.5 * std::cos(2.0 * Pi * double(i - a) / double(b - a)) };
            re += x[i] * w * std::cos(2.0 * Pi * f * double(i) / Rate);
            im += x[i] * w * std::sin(2.0 * Pi * f * double(i) / Rate);
        }

        return re * re + im * im;
    };

    double best { lo }, bestPower { -1.0 };

    for (double step : { 0.5, 0.02, 0.002 })
    {
        const double l0 { bestPower < 0.0 ? lo : best - step * 50.0 }, h0 { bestPower < 0.0 ? hi : best + step * 50.0 };

        for (double f = l0; f <= h0; f += step)
            if (const double p { power(f) }; p > bestPower)
            {
                bestPower = p;
                best = f;
            }
    }

    return best;
}

double Db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

std::shared_ptr<Library> Synthetic() { return Library::Synthetic(Generate, 200000, 20000); }

void SyntheticTests()
{
    std::printf("\n-- Made-up samples --\n");

    {
        Rig rig { Synthetic() };
        rig.engine.noteOn(60, 0.8);
        rig.run(1.5);
        const double f { Pitch(rig.l, 0.1, 1.2, 240.0, 290.0) };
        Check(std::abs(f - KeyFreq(60)) < 0.05, "C4 sounds at 261.63 Hz", f);

        // Continuity across the head's end (streamed from there): a sine's two-step prediction
        const double w { 2.0 * Pi * f / Rate };
        double worst { 0.0 };

        for (size_t i = size_t(0.1 * Rate); i < size_t(1.2 * Rate); i++)
            worst = std::max(worst, std::abs(double(rig.l[i]) - 2.0 * std::cos(w) * rig.l[i - 1] + rig.l[i - 2]));

        Check(worst < 2e-3 * rig.peak(0.1, 0.3), "No break where the stream takes over from memory", worst);
        Check(rig.engine.underruns.load() == 0, "No underruns", rig.engine.underruns.load());
        Check(std::abs(rig.rms(0.1, 0.2, true) / rig.rms(0.1, 0.2) - 0.5) < 0.01, "Stereo as sampled (right half the left)");
    }

    {
        Rig rig { Synthetic() };
        rig.engine.noteOn(61, 0.8);
        rig.run(0.6);
        const double f { Pitch(rig.l, 0.05, 0.6, 260.0, 300.0) };
        Check(std::abs(f - KeyFreq(61)) < 0.05, "C#4 (C4's sample a semitone up): 277.18 Hz", f);
    }

    {
        Rig rig { Synthetic() };
        rig.engine.noteOn(57, 0.8);
        rig.engine.noteOn(59, 0.8);
        rig.run(0.6);
        Check(std::abs(Pitch(rig.l, 0.05, 0.6, 210.0, 230.0) - KeyFreq(57)) < 0.05, "A3: 220 Hz");
        Check(std::abs(Pitch(rig.l, 0.05, 0.6, 240.0, 255.0) - KeyFreq(59)) < 0.05, "B3 (C4 a semitone down): 246.94 Hz");
    }

    // Velocity: the layer and Dynamics (amp_veltrack 73 %)
    for (const auto &[velocity, layer] : { std::pair { 0.1, 0 }, std::pair { 0.5, 7 }, std::pair { 1.0, 15 } })
    {
        Rig rig { Synthetic() };
        rig.engine.noteOn(60, velocity);
        rig.run(0.15);
        const int vel { int(std::lrint(velocity * 127.0)) };
        const double expected { 0.05 * (layer + 1) * ((1.0 - 0.73) + 0.73 * (vel / 127.0) * (vel / 127.0)) };
        const double got { rig.peak(0.05, 0.15) };
        char what[96];
        std::snprintf(what, sizeof(what), "Velocity %.0f: layer %d, its level", velocity * 127.0, layer + 1);
        Check(std::abs(Db(got) - Db(expected)) < 0.3, what, Db(got) - Db(expected));
    }

    {
        Rig rig { Synthetic() };
        rig.params.set(Param::Touch, -1.0);
        rig.engine.noteOn(60, 0.5);
        rig.run(0.15);
        Rig normal { Synthetic() };
        normal.engine.noteOn(60, 0.5);
        normal.run(0.15);
        Check(rig.peak(0.05, 0.15) > normal.peak(0.05, 0.15) * 1.5, "Light touch: louder at the same velocity");
    }

    // Dampers
    {
        Rig rig { Synthetic() };
        rig.engine.noteOn(60, 0.8);
        rig.run(0.5);
        rig.engine.noteOff(60);
        rig.run(1.0);
        const double before { rig.rms(0.4, 0.5) }, after { rig.rms(1.0, 1.1) };
        Check(Db(after / before) < -55.0, "Released: the damper stops it (Release 0.5 s)", Db(after / before));
    }

    {
        Rig rig { Synthetic() };
        rig.engine.controller(64, 1.0);
        rig.engine.noteOn(60, 0.8);
        rig.run(0.5);
        rig.engine.noteOff(60);
        rig.run(1.0);
        const double natural { Db(std::exp(-0.6 / 4.0)) };
        const double got { Db(rig.rms(1.0, 1.1) / rig.rms(0.4, 0.5)) };
        Check(std::abs(got - natural) < 0.5, "Sustain pedal: it rings on", got);
        rig.engine.controller(64, 0.0);
        rig.run(1.0);
        Check(Db(rig.rms(2.3, 2.4) / rig.rms(0.4, 0.5)) < -55.0, "Pedal up: the dampers fall");
    }

    {
        auto decayWith = [](double pedal) {
            Rig rig { Synthetic() };
            rig.engine.controller(64, pedal);
            rig.engine.noteOn(60, 0.8);
            rig.run(0.5);
            rig.engine.noteOff(60);
            rig.run(0.4);
            return Db(rig.rms(0.8, 0.9) / rig.rms(0.4, 0.5));
        };

        const double none { decayWith(0.0) }, half { decayWith(0.5) }, full { decayWith(1.0) };
        Check(none < half && half < full - 3.0, "Half pedaling: between damped and free", half);
    }

    {
        Rig rig { Synthetic() };
        rig.engine.noteOn(48, 0.8);
        rig.run(0.1);
        rig.engine.controller(66, 1.0);
        rig.engine.noteOff(48);
        rig.engine.noteOn(64, 0.8);
        rig.run(0.2);
        rig.engine.noteOff(64);
        rig.run(0.8);
        rig.engine.keyLevel[48].exchange(0.f);
        rig.engine.keyLevel[64].exchange(0.f);
        rig.run(0.2);
        const double c3 { Pitch(rig.l, 1.0, 1.3, 120.0, 140.0) };
        Check(std::abs(c3 - KeyFreq(48)) < 0.1, "Sostenuto: the key held when it went down rings", c3);
        Check(rig.engine.keyLevel[64].exchange(0.f) < 1e-3f && rig.engine.keyLevel[48].exchange(0.f) > 0.05f, "Sostenuto: a later key doesn't");
    }

    {
        Rig rig { Synthetic() };
        rig.engine.noteOn(84, 0.8);
        rig.run(0.2);
        rig.engine.noteOff(84);
        rig.run(0.5);
        Rig top { Synthetic() };
        top.engine.noteOn(96, 0.8);
        top.run(0.2);
        top.engine.noteOff(96);
        top.run(0.5);
        const double damped { Db(rig.rms(0.6, 0.7) / rig.rms(0.1, 0.2)) }, undamped { Db(top.rms(0.6, 0.7) / top.rms(0.1, 0.2)) };
        Check(undamped > damped + 20.0 && undamped < -3.0, "The top keys have no dampers (3.5 s release)", undamped);
    }

    {
        Rig rig { Synthetic() };
        rig.params.set(Param::Release, 2.0);
        rig.engine.noteOn(60, 0.8);
        rig.run(0.5);
        rig.engine.noteOff(60);
        rig.run(0.5);
        const double got { Db(rig.rms(0.95, 1.0) / rig.rms(0.45, 0.5)) };
        Check(got > -20.0 && got < -12.0, "Release 2 s: slower (-15 dB after half a second)", got);
    }

    // Noises
    {
        Rig rig { Synthetic(), false };
        rig.params.set(Param::Sympathetic, 0.0);
        rig.engine.noteOn(60, 0.8);
        rig.run(0.3);
        Check(rig.engine.voicesNow.load() == 1, "A note: one voice", rig.engine.voicesNow.load());
        rig.engine.noteOff(60);
        rig.run(0.01);
        Check(rig.engine.voicesNow.load() == 4, "Released: + hammer noise, string resonance (two layers)", rig.engine.voicesNow.load());
    }

    {
        Rig rig { Synthetic(), false };
        rig.params.set(Param::Sympathetic, 0.0);
        rig.engine.controller(64, 1.0);
        rig.run(0.01);
        Check(rig.engine.voicesNow.load() == 1, "Pedal down: its noise", rig.engine.voicesNow.load());
        rig.engine.noteOn(60, 0.3);
        rig.run(0.3);
        rig.engine.noteOff(60);
        rig.run(0.01);
        Check(rig.engine.voicesNow.load() == 3, "Released with the pedal down: only the hammer noise joins", rig.engine.voicesNow.load());
        rig.engine.controller(64, 0.0);
        rig.run(0.01);
        // The pedal-down noise fades (0.1 s) as the pedal-up one starts; the strings' resonance: soft layer + V3
        Check(rig.engine.voicesNow.load() == 6, "Pedal up: its noise, the strings' resonance", rig.engine.voicesNow.load());
    }

    {
        Rig quiet { Synthetic() }, noisy { Synthetic() };
        noisy.params.set(Param::Hammer, 2.0);

        for (Rig *rig : { &quiet, &noisy })
        {
            rig->engine.controller(64, 1.0);
            rig->engine.noteOn(60, 1.0);
            rig->run(0.3);
            rig->engine.noteOff(60);
            rig->run(0.1);
        }

        double diff { 0.0 };

        for (size_t i = size_t(0.3 * Rate); i < size_t(0.35 * Rate); i++)
            diff = std::max(diff, double(std::abs(noisy.l[i] - quiet.l[i])));

        const double expected { 2.0 * 0.3 * std::pow(10.0, (-37.0 - 0.6) / 20.0) * (0.18 + 0.82) };
        Check(std::abs(Db(diff) - Db(expected)) < 1.0, "Hammer noise: -37 dB, as loud as the key was played", Db(diff) - Db(expected));
    }

    // Repeated notes, polyphony
    {
        Rig rig { Synthetic() };
        rig.engine.noteOn(60, 0.8);
        rig.run(0.2);
        rig.engine.noteOn(60, 0.8);
        rig.run(0.01);
        Check(rig.engine.voicesNow.load() == 2, "Repeated: both sound", rig.engine.voicesNow.load());
        rig.run(1.0);
        Check(rig.engine.voicesNow.load() == 1, "…the first fades out", rig.engine.voicesNow.load());
    }

    {
        Rig rig { Synthetic() };
        rig.params.set(Param::Polyphony, 16.0);
        rig.engine.controller(64, 1.0);

        for (int k = 30; k < 90; k++)
        {
            rig.engine.noteOn(k, 0.7);
            rig.run(0.002);
        }

        rig.run(0.2);
        Check(rig.engine.voicesNow.load() <= 16, "Polyphony 16: the quietest notes give way", rig.engine.voicesNow.load());
    }

    // Tuning
    {
        Rig rig { Synthetic() };
        rig.params.set(Param::Tune, 442.0);
        rig.engine.noteOn(69, 0.8);
        rig.run(0.6);
        Check(std::abs(Pitch(rig.l, 0.05, 0.6, 430.0, 450.0) - 442.0) < 0.05, "Tune: A4 = 442 Hz");
    }

    {
        Rig rig { Synthetic() };
        rig.params.set(Param::Transpose, 12.0);
        rig.engine.noteOn(60, 0.8);
        rig.run(0.6);
        Check(std::abs(Pitch(rig.l, 0.05, 0.6, 500.0, 540.0) - KeyFreq(72)) < 0.05, "Transpose +12: C4 plays C5");
    }

    {
        Rig rig { Synthetic() };
        rig.params.set(Param::Tuning, 1.0);
        rig.engine.noteOn(60, 0.8);
        rig.run(0.6);
        const double expected { KeyFreq(60) * std::exp2(RetuneCents[NoteRegion(60)] / 1200.0) };
        Check(std::abs(Pitch(rig.l, 0.05, 0.6, 240.0, 290.0) - expected) < 0.05, "Retuned: the region's correction (-6 cents)");
    }

    {
        Rig rig { Synthetic() };
        rig.engine.setOffline(true);
        rig.engine.activate(44100.0, 512);
        rig.engine.noteOn(69, 0.8);
        std::vector<float> l(size_t(44100 * 0.6)), r(l.size());

        for (size_t at = 0; at < l.size(); at += 256)
            rig.engine.process(l.data() + at, r.data() + at, int(std::min<size_t>(256, l.size() - at)));

        // Measured at 44.1 kHz: Pitch() assumes 48 kHz, so scale
        const double f { Pitch(l, 0.05, 0.55, 460.0, 500.0) * 44100.0 / Rate };
        Check(std::abs(f - 440.0) < 0.05, "At 44.1 kHz: A4 still 440 Hz", f);
    }

    // The attack offset
    {
        auto onset = [](bool fast) {
            Rig rig { Synthetic() };
            rig.params.set(Param::FastAttack, fast ? 1.0 : 0.0);
            rig.engine.noteOn(60, 0.8);
            rig.run(0.1);

            for (size_t i = 0; i < rig.l.size(); i++)
                if (std::abs(rig.l[i]) > 1e-4f)
                    return int(i);

            return -1;
        };

        const int slow { onset(false) }, fast { onset(true) };
        Check(std::abs(slow - AttackOffset[12][NoteRegion(60)]) <= 2, "Fast Attack off: the sample from its start", slow);
        Check(fast <= 2, "Fast Attack: from the attack (the SFZ's offsets)", fast);
    }

    // Stereo, tone
    {
        Rig rig { Synthetic() };
        rig.params.set(Param::Perspective, 1.0);
        rig.engine.noteOn(60, 0.8);
        rig.run(0.2);
        Check(std::abs(rig.rms(0.1, 0.2) / rig.rms(0.1, 0.2, true) - 0.5) < 0.01, "Audience perspective: left and right swapped");
        Rig mono { Synthetic() };
        mono.params.set(Param::Width, 0.0);
        mono.engine.noteOn(60, 0.8);
        mono.run(0.2);
        Check(std::abs(mono.rms(0.1, 0.2) - mono.rms(0.1, 0.2, true)) < 1e-6, "Width 0: mono");
    }

    {
        Rig flat { Synthetic() }, bright { Synthetic() };
        bright.params.set(Param::Brightness, 12.0);

        for (Rig *rig : { &flat, &bright })
        {
            rig->engine.noteOn(108, 0.8);
            rig->run(0.3);
        }

        const double gain { Db(bright.rms(0.1, 0.3) / flat.rms(0.1, 0.3)) };
        Check(gain > 8.0 && gain < 12.5, "Brightness +12: the treble up (shelf at 2.5 kHz)", gain);
    }

    // Sympathetic resonance
    {
        Rig dry { Synthetic() }, wet { Synthetic() };
        wet.params.set(Param::Sympathetic, 1.0);

        for (Rig *rig : { &dry, &wet })
        {
            rig->engine.controller(64, 1.0);
            rig->engine.noteOn(48, 1.0);
            rig->engine.noteOn(55, 1.0);
            rig->run(4.0);
        }

        double diff { 0.0 }, late { 0.0 };

        for (size_t i = size_t(0.5 * Rate); i < size_t(1.5 * Rate); i++)
            diff += double(wet.l[i] - dry.l[i]) * double(wet.l[i] - dry.l[i]);

        for (size_t i = size_t(3.0 * Rate); i < size_t(4.0 * Rate); i++)
            late += double(wet.l[i] - dry.l[i]) * double(wet.l[i] - dry.l[i]);

        const double level { Db(std::sqrt(diff / Rate) / dry.rms(0.5, 1.5)) };
        Check(level > -36.0 && level < -14.0, "Sympathetic: the other strings ring along, below the notes", level);
        Check(late < diff, "…and die away (no feedback build-up)", Db(std::sqrt(late / diff)));
        bool finite { true };

        for (float x : wet.l)
            finite &= std::isfinite(x);

        Check(finite, "…finite");
    }

    {
        Rig rig { Synthetic() };
        rig.params.set(Param::Sympathetic, 1.0);
        rig.engine.noteOn(48, 1.0);
        rig.run(0.5);
        rig.engine.noteOff(48);
        rig.run(1.0);
        // What's left: the top strings, which have no dampers
        Check(Db(rig.rms(1.3, 1.5) / rig.rms(0.3, 0.5)) < -60.0, "Dampers down: the resonance stops", Db(rig.rms(1.3, 1.5) / rig.rms(0.3, 0.5)));
    }

    // Everything at once
    {
        Rig rig { Synthetic(), false };
        rig.params.set(Param::Polyphony, 128.0);
        rig.engine.controller(64, 1.0);

        for (int k = FirstKey; k <= LastKey; k++)
            rig.engine.noteOn(k, 0.3 + 0.7 * double(k % 7) / 6.0);

        const auto start { std::chrono::steady_clock::now() };
        rig.run(3.0);
        const double seconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() };
        bool finite { true };

        for (float x : rig.l)
            finite &= std::isfinite(x);

        Check(finite, "88 keys with the pedal: finite");
        Check(rig.engine.underruns.load() == 0, "…no underruns (offline: it waits for the disk)", rig.engine.underruns.load());
        std::printf("      CPU: 88 voices with sympathetic resonance: %.1f %% of one core\n", 100.0 * seconds / 3.0);
    }

    {
        Rig rig { Synthetic() };
        rig.engine.noteOn(60, 0.8);
        rig.engine.uiNote(64, 0.8);
        rig.engine.uiPedal(0, 1.0);
        rig.run(0.1);
        Check(rig.engine.keyHeld[64].load() && rig.engine.pedalNow[0].load() > 0.9f, "The interface's notes and pedals");
        rig.engine.uiNote(64, 0.0);
        rig.engine.uiPedal(0, 0.0);
        rig.run(0.1);
        Check(!rig.engine.keyHeld[64].load() && rig.engine.pedalNow[0].load() < 0.1f, "…and off");
    }

    {
        Params params;
        Engine engine { params, std::make_shared<Library>("/nonexistent/audiobox-piano") };
        engine.activate(Rate, 256);
        engine.noteOn(60, 1.0);
        std::vector<float> l(256), r(256);
        engine.process(l.data(), r.data(), 256);
        double sum { 0.0 };

        for (float x : l)
            sum += std::abs(x);

        Check(engine.library().state() == Library::State::Missing && sum == 0.0, "No samples: silence");
    }
}

void RealTests()
{
    const std::string directory { Library::DefaultDirectory() };
    auto library { std::make_shared<Library>(directory, false) };

    if (!library->complete())
    {
        std::printf("\n-- The Salamander Grand Piano isn't in %s: skipped (sampled-piano-test --download) --\n", directory.c_str());
        return;
    }

    std::printf("\n-- Salamander Grand Piano V3 (%s) --\n", directory.c_str());
    const auto start { std::chrono::steady_clock::now() };
    const bool loaded { library->loadNow() };
    const double seconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() };
    Check(loaded, "Loads", seconds);
    std::printf("      %d samples, %.1f MB in memory, %.2f s\n", library->filesLoaded(), library->memoryBytes() / 1e6, seconds);

    if (!loaded)
        return;

    {
        Rig rig { library };
        rig.engine.noteOn(60, 0.6);
        rig.run(2.0);
        const double f { Pitch(rig.l, 0.1, 1.9, 250.0, 275.0) };
        Check(std::abs(f - KeyFreq(60)) < 1.5, "C4", f);
        Check(rig.engine.underruns.load() == 0, "…streamed without underruns", rig.engine.underruns.load());
        Check(rig.rms(1.0, 1.9) > 1e-3, "…and it still sounds after the head", Db(rig.rms(1.0, 1.9)));
    }

    {
        Rig rig { library };
        rig.engine.noteOn(69, 0.6);
        rig.run(1.0);
        const double f { Pitch(rig.l, 0.1, 0.9, 430.0, 450.0) };
        Check(std::abs(f - 440.0) < 2.0, "A4", f);
    }

    {
        Rig rig { library, true, true };

        for (int k : { 36, 48, 55, 60, 64, 67, 72, 76 })
            rig.engine.noteOn(k, 1.0);

        rig.run(1.0);
        std::printf("      A full chord (8 keys, ff): peak %.1f dBFS\n", Db(rig.peak(0.0, 1.0)));
        Check(rig.peak(0.0, 1.0) < 1.0, "A full chord fortissimo doesn't clip", Db(rig.peak(0.0, 1.0)));
    }

    {
        Rig rig { library, true, true };
        rig.engine.noteOn(60, 0.03);
        rig.run(0.5);
        std::printf("      C4 pianissimo: %.1f dBFS (RMS)\n", Db(rig.rms(0.0, 0.5)));
        Check(rig.rms(0.0, 0.5) > 1e-4, "Pianissimo is audible", Db(rig.rms(0.0, 0.5)));
        Rig mf { library, true, true };
        mf.engine.noteOn(60, 0.6);
        mf.run(0.5);
        std::printf("      C4 mezzo forte: %.1f dBFS (RMS), %.1f dBFS peak\n", Db(mf.rms(0.0, 0.5)), Db(mf.peak(0.0, 0.5)));
    }

    {
        Rig dry { library }, wet { library };
        wet.params.set(Param::Sympathetic, 1.0);

        for (Rig *rig : { &dry, &wet })
        {
            rig->engine.controller(64, 1.0);
            rig->engine.noteOn(48, 1.0);
            rig->engine.noteOn(55, 1.0);
            rig->run(2.0);
        }

        double diff { 0.0 };

        for (size_t i = size_t(0.5 * Rate); i < size_t(2.0 * Rate); i++)
            diff += double(wet.l[i] - dry.l[i]) * double(wet.l[i] - dry.l[i]);

        const double level { Db(std::sqrt(diff / (1.5 * Rate)) / dry.rms(0.5, 2.0)) };
        Check(level > -30.0 && level < -12.0, "Sympathetic resonance with the real piano: below the notes", level);
    }

    // In real time: the streaming thread keeps up with many voices
    {
        Params params;
        params.set(Param::Polyphony, 128.0);
        Engine engine { params, library };
        engine.activate(Rate, 256);
        std::vector<float> l(256), r(256);
        engine.controller(64, 1.0);

        auto next { std::chrono::steady_clock::now() };
        const auto block { std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(256.0 / Rate)) };
        int played { 0 };

        for (int b = 0; b < int(4.0 * Rate / 256.0); b++)
        {
            // A new chord every 0.3 s: up to 100 voices sounding
            if (b % 56 == 0)
                for (int i = 0; i < 8; i++)
                    engine.noteOn(FirstKey + (played++ * 7) % 88, 0.5 + 0.5 * double(i) / 7.0);

            engine.process(l.data(), r.data(), 256);
            next += block;
            std::this_thread::sleep_until(next);
        }

        std::printf("      In real time, %d notes with the pedal: %d voices at the end\n", played, engine.voicesNow.load());
        Check(engine.underruns.load() == 0, "In real time: the disk keeps up", engine.underruns.load());
    }
}

}

int main(int argc, char **argv)
{
    if (argc > 1 && !std::strcmp(argv[1], "--download"))
    {
        Library library { Library::DefaultDirectory(), false };
        std::printf("Downloading to %s\n", library.directory().c_str());
        const bool ok { library.downloadNow([](int64_t done, int64_t total) {
            std::printf("\r%.1f / %.1f MB", double(done) / 1e6, double(total) / 1e6);
            std::fflush(stdout);
        }) };
        std::printf("\n%s %s\n", ok ? "Done." : "Failed:", library.message().c_str());

        if (!ok)
            return 1;
    }

    SyntheticTests();
    RealTests();
    std::printf("\n%d of %d checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
