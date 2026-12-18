/*
 * AudioBox Piano's tests: every key plays in tune and stays finite, the dynamics, dampers and pedals
 * do what a piano's do, every preset sounds without clipping, and the engine keeps up in real time.
 *
 *   piano-test                     the tests
 *   piano-test --render <dir>      also writes every preset playing a phrase to <dir>/<n> <name>.wav
 *   piano-test --note <key> <velocity> <seconds> <out.wav> [preset=<n>] [<param index>=<value>...]
 *                                  one note, at 44.1 kHz (for listening, or comparing with recordings)
 *   piano-test --calibrate <dir> [<param index>=<value>...]
 *                                  writes every key at pp, mf and ff, dry (unless the parameters
 *                                  given say otherwise), as the University of Iowa's recordings are
 *                                  named (<dir>/Piano.ff.Bb0.wav…), for calibration/analyze.py
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Piano.h"
#include "Calibration.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace Piano;

namespace
{

double Rate { 48000.0 };
constexpr int Frames { 256 };
int failures { 0 }, checks { 0 };

void Check(bool ok, const std::string &what, double value = 0.0)
{
    checks++;

    if (!ok)
        failures++;

    if (!ok || std::getenv("VERBOSE"))
        std::printf("%s  %-62s %g\n", ok ? "ok  " : "FAIL", what.c_str(), value);
}

/// Something played: a key (pressed at, released after length) or a pedal (cc at, to value).
struct Event { double at, length; int key; double velocity; int cc { 0 }; };

struct Take { std::vector<float> L, R; };

/// Plays @p events with @p params and renders @p seconds.
Take Play(Params &params, const std::vector<Event> &events, double seconds, double *load = nullptr)
{
    Engine e(params);
    e.activate(Rate, Frames);
    e.waitForSoundboard();
    const int total { int(seconds * Rate) };
    Take t { std::vector<float>(size_t(total)), std::vector<float>(size_t(total)) };
    double busy { 0.0 };

    for (int at = 0; at < total; at += Frames)
    {
        const int n { std::min(Frames, total - at) };

        for (const Event &ev : events)
        {
            const int on { int(ev.at * Rate) }, off { int((ev.at + ev.length) * Rate) };

            if (ev.cc)
            {
                if (on >= at && on < at + n)
                    e.controller(ev.cc, ev.velocity);

                continue;
            }

            if (on >= at && on < at + n)
                e.noteOn(ev.key, ev.velocity);

            if (ev.length > 0.0 && off >= at && off < at + n)
                e.noteOff(ev.key);
        }

        const auto t0 { std::chrono::steady_clock::now() };
        e.process(t.L.data() + at, t.R.data() + at, n);
        busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    e.deactivate();

    if (load)
        *load = 100.0 * busy / seconds;

    return t;
}

/// RMS (dB) of both channels from @p from for @p length seconds.
double Rms(const Take &t, double from, double length)
{
    const size_t a { size_t(from * Rate) }, b { std::min(t.L.size(), size_t((from + length) * Rate)) };
    double s { 0.0 };

    for (size_t i = a; i < b; i++)
        s += double(t.L[i]) * t.L[i] + double(t.R[i]) * t.R[i];

    return 10.0 * std::log10(s / double(2 * (b - a)) + 1e-30);
}

float Peak(const Take &t)
{
    float p { 0.f };

    for (size_t i = 0; i < t.L.size(); i++)
        p = std::max({ p, std::abs(t.L[i]), std::abs(t.R[i]) });

    return p;
}

bool Finite(const Take &t)
{
    for (size_t i = 0; i < t.L.size(); i++)
        if (!std::isfinite(t.L[i]) || !std::isfinite(t.R[i]))
            return false;

    return true;
}

/// The strongest frequency within ±@p cents of @p hz (a windowed DFT scanned in 0.25 cent steps).
double Partial(const Take &t, double from, double length, double hz, double cents = 60.0)
{
    const size_t a { size_t(from * Rate) }, n { size_t(length * Rate) };
    double best { 0.0 }, bestHz { 0.0 };

    for (double c = -cents; c <= cents; c += 0.25)
    {
        const double f { hz * std::exp2(c / 1200.0) }, w { 2.0 * M_PI * f / Rate };
        const std::complex<double> step { std::cos(w), -std::sin(w) };
        std::complex<double> rot { 1.0, 0.0 }, sum { 0.0, 0.0 };

        for (size_t i = 0; i < n; i += 1)
        {
            const double win { 0.5 - 0.5 * std::cos(2.0 * M_PI * double(i) / double(n)) };
            sum += rot * (win * (double(t.L[a + i]) + t.R[a + i]));
            rot *= step;

            if ((i & 1023) == 0)
                rot /= std::abs(rot);
        }

        if (std::abs(sum) > best)
        {
            best = std::abs(sum);
            bestHz = f;
        }
    }

    return bestHz;
}

double EqualHz(int key) { return 440.0 * std::exp2((key - 69) / 12.0); }

/// The level of the partial near @p hz (dB, both channels), from @p from for @p length seconds.
double PartialDb(const Take &t, double from, double length, double hz)
{
    const double f { Partial(t, from, length, hz, 40.0) };
    const double w { 2.0 * M_PI * f / Rate };
    std::complex<double> s { 0.0, 0.0 };

    for (size_t i = 0; i < size_t(length * Rate); i++)
        s += (double(t.L[size_t(from * Rate) + i]) + t.R[size_t(from * Rate) + i]) * std::polar(1.0, -w * double(i));

    return 20.0 * std::log10(std::abs(s) + 1e-30);
}

/// How bright a note of @p key is: its partial 8 against its partial 1 (dB).
double Brightness(const Take &t, int key, double from, double length)
{
    const double f0 { EqualHz(key) };
    return PartialDb(t, from, length, 8.0 * f0 * std::sqrt(1.0 + 1.5e-4 * 64.0)) - PartialDb(t, from, length, f0);
}

std::string KeyName(int key)
{
    static const char *names[] { "C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B" };
    return std::string(names[key % 12]) + std::to_string(key / 12 - 1);
}

/// For tests that listen to the strings: no room, no noises.
void Dry(Params &p)
{
    p.set(Param::Reverb, Info(Param::Reverb).min);
    p.set(Param::HammerNoise, 0.0);
    p.set(Param::ReleaseNoise, 0.0);
    p.set(Param::PedalNoise, 0.0);
    p.set(Param::ActionNoise, 0.0);
}

void WriteWav(const std::string &path, const Take &t, double gain = 1.0)
{
    FILE *f { std::fopen(path.c_str(), "wb") };

    if (!f)
    {
        std::printf("can't write %s\n", path.c_str());
        return;
    }

    const uint32_t frames { uint32_t(t.L.size()) }, rate { uint32_t(Rate) }, bytes { frames * 2 * 3 };
    auto u32 = [f](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [f](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f); u32(36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16); u16(1); u16(2); u32(rate); u32(rate * 6); u16(6); u16(24);
    std::fwrite("data", 1, 4, f); u32(bytes);
    std::vector<uint8_t> out(static_cast<size_t>(bytes));

    for (uint32_t i = 0; i < frames; i++)
        for (int c = 0; c < 2; c++)
        {
            const double v { std::clamp((c ? t.R[i] : t.L[i]) * gain, -1.0, 1.0 - 1.0 / 8388608.0) };
            const int32_t s { int32_t(std::lround(v * 8388608.0)) };
            uint8_t *o { &out[(size_t(i) * 2 + size_t(c)) * 3] };
            o[0] = uint8_t(s); o[1] = uint8_t(s >> 8); o[2] = uint8_t(s >> 16);
        }

    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
}

/* ---------------------------------------------- Tests -------------------------------------------- */

void Tuning()
{
    // Partial 1 of every fifth key, against equal temperament: the stretch measured from the
    // recordings is within ±25 cents, so ±35 leaves room for the measurement, not a wrong octave
    for (int key = FirstKey; key <= LastKey; key += 5)
    {
        Params p;
        Dry(p);
        p.set(Param::Condition, 0.0);
        const Take t { Play(p, { { 0.0, 2.0, key, 0.6 } }, 1.2) };
        const double hz { Partial(t, 0.25, key < 40 ? 0.9 : 0.6, EqualHz(key)) };
        const double cents { 1200.0 * std::log2(hz / EqualHz(key)) };
        Check(std::abs(cents) < 35.0, "key " + KeyName(key) + " in tune (cents)", cents);
        Check(Finite(t), "key " + KeyName(key) + " finite");
    }

    // Tune moves the whole instrument
    Params p;
    Dry(p);
    p.set(Param::Condition, 0.0);
    p.set(Param::Tune, 415.0);
    const Take t { Play(p, { { 0.0, 2.0, 69, 0.6 } }, 1.0) };
    const double hz { Partial(t, 0.25, 0.6, 415.0) };
    Check(std::abs(1200.0 * std::log2(hz / 415.0)) < 8.0, "A4 at 415 Hz", hz);
}

void Dynamics()
{
    // Every key at pp, mf and ff: finite, audible, not clipping, louder as it's struck harder
    for (int key = FirstKey; key <= LastKey; key += 3)
    {
        double last { -999.0 };

        for (double v : { 0.2, 0.6, 1.0 })
        {
            Params p;
            Dry(p);
            const Take t { Play(p, { { 0.0, 1.0, key, v } }, 0.6) };
            const float peak { Peak(t) };
            const double rms { Rms(t, 0.0, 0.5) };
            const std::string what { "key " + KeyName(key) + " v" + std::to_string(int(v * 100)) };
            Check(Finite(t), what + " finite");
            Check(peak > 1e-4f && peak < 1.f, what + " peak", double(peak));
            Check(rms > last + 3.0, what + " louder than softer (dB)", rms - last);
            last = rms;
        }
    }

    // About 30 dB from pp to ff in the middle (the recordings: 26 dB)
    Params p;
    Dry(p);
    const double pp { Rms(Play(p, { { 0.0, 1.0, 60, 0.15 } }, 0.5), 0.0, 0.5) };
    const double ff { Rms(Play(p, { { 0.0, 1.0, 60, 1.0 } }, 0.5), 0.0, 0.5) };
    Check(ff - pp > 20.0 && ff - pp < 50.0, "C4 dynamic range (dB)", ff - pp);
}

void Timbre()
{
    // Harder strikes are brighter: partial 8 grows faster than partial 1
    auto ratio = [](double v) {
        Params p;
        Dry(p);
        p.set(Param::Condition, 0.0);
        const Take t { Play(p, { { 0.0, 1.0, 48, v } }, 0.4) };
        return Brightness(t, 48, 0.05, 0.3);
    };

    const double soft { ratio(0.25) }, hard { ratio(1.0) };
    Check(hard > soft + 3.0, "harder strikes are brighter (dB, partial 8 against 1)", hard - soft);
}

void Dampers()
{
    // Released keys stop, the top keys (no dampers) keep sounding
    for (int key : { 33, 48, 60, 72, 84 })
    {
        Params p;
        Dry(p);
        const Take t { Play(p, { { 0.0, 0.5, key, 0.7 } }, 1.6) };
        const double held { Rms(t, 0.35, 0.1) }, after { Rms(t, 1.4, 0.2) };
        Check(held - after > 35.0, "key " + KeyName(key) + " damped (dB)", held - after);
    }

    {
        Params p;
        Dry(p);
        const Take t { Play(p, { { 0.0, 0.3, 100, 0.7 } }, 1.0) };
        const double held { Rms(t, 0.2, 0.1) }, after { Rms(t, 0.8, 0.1) };
        Check(held - after < 25.0, "E7 has no damper (dB lost)", held - after);
    }

    // Sustain: released keys keep sounding while it is down, stop when it comes up
    {
        Params p;
        Dry(p);
        const Take t { Play(p, { { 0.0, 0.0, 0, 1.0, 64 }, { 0.05, 0.3, 60, 0.7 }, { 1.2, 0.0, 0, 0.0, 64 } }, 2.4) };
        const double held { Rms(t, 0.3, 0.1) }, pedal { Rms(t, 1.0, 0.1) }, after { Rms(t, 2.2, 0.2) };
        // C4's prompt sound falls about 25 dB a second: with the dampers on, it would be gone
        Check(held - pedal < 25.0, "sustain pedal holds (dB lost)", held - pedal);
        Check(pedal - after > 35.0, "sustain pedal up damps (dB)", pedal - after);
    }

    // Half pedal: in between
    {
        auto lost = [](double pedal) {
            Params p;
            Dry(p);
            const Take t { Play(p, { { 0.0, 0.0, 0, pedal, 64 }, { 0.05, 0.3, 48, 0.7 } }, 1.6) };
            return Rms(t, 0.3, 0.1) - Rms(t, 1.3, 0.1);
        };
        const double up { lost(0.0) }, half { lost(0.5) }, down { lost(1.0) };
        Check(half < up - 5.0 && half > down + 3.0, "half pedal damps partly (dB lost)", half);
    }

    // Sostenuto: holds the key down when it went down, not the ones played after
    {
        Params p;
        Dry(p);
        const Take t { Play(p, {
            { 0.0, 0.5, 48, 0.7 }, { 0.2, 0.0, 0, 1.0, 66 },       // C3 held by the sostenuto
            { 1.0, 0.3, 72, 0.7 },                                 // C5 after: damped
        }, 2.4) };
        const double c3 { Rms(t, 0.9, 0.05) }, later { Rms(t, 2.1, 0.2) };
        Check(c3 - later < 20.0, "sostenuto holds (dB lost)", c3 - later);

        Params q;
        Dry(q);
        const Take u { Play(q, { { 0.0, 0.5, 48, 0.7 }, { 0.2, 0.0, 0, 1.0, 66 } }, 2.4) };
        Check(std::abs(Rms(u, 2.1, 0.2) - later) < 3.0, "sostenuto: keys played after are damped (dB)", Rms(u, 2.1, 0.2) - later);
    }
}

void Pedals()
{
    // Una corda: duller, and its prompt sound softer (the hammer gives the same momentum to two
    // strings, the third rings from the bridge: the aftersound takes more of the note)
    {
        Params p;
        Dry(p);
        const Take normal { Play(p, { { 0.0, 1.0, 60, 0.7 } }, 0.5) };
        const Take soft { Play(p, { { 0.0, 0.0, 0, 1.0, 67 }, { 0.02, 1.0, 60, 0.7 } }, 0.52) };
        const double prompt { Rms(normal, 0.0, 0.1) - Rms(soft, 0.02, 0.1) };
        const double duller { Brightness(normal, 60, 0.05, 0.3) - Brightness(soft, 60, 0.07, 0.3) };
        Check(prompt > 0.0 && prompt < 15.0, "una corda: the prompt sound is softer (dB)", prompt);
        Check(duller > 1.0, "una corda is duller (dB, partial 8 against 1)", duller);
        Check(Rms(normal, 0.0, 0.5) - Rms(soft, 0.02, 0.5) > -1.0, "una corda is not louder (dB)", Rms(normal, 0.0, 0.5) - Rms(soft, 0.02, 0.5));
    }

    // Sympathetic resonance: with the dampers lifted, the other strings ring along, a halo well under
    // the notes played (the difference the strings make, against the sound)
    {
        auto take = [](double sympathetic) {
            Params p;
            Dry(p);
            p.set(Param::Condition, 0.0);
            p.set(Param::Sympathetic, sympathetic);
            p.set(Param::Duplex, 0.0);
            return Play(p, { { 0.0, 0.0, 0, 1.0, 64 }, { 0.02, 0.3, 60, 0.8 }, { 0.02, 0.3, 64, 0.8 }, { 0.02, 0.3, 67, 0.8 } }, 1.5);
        };
        const Take with { take(Info(Param::Sympathetic).def) }, without { take(0.0) };
        Take halo { with };

        for (size_t i = 0; i < halo.L.size(); i++)
        {
            halo.L[i] -= without.L[i];
            halo.R[i] -= without.R[i];
        }

        const double level { Rms(halo, 0.5, 1.0) - Rms(with, 0.5, 1.0) };
        Check(level > -45.0 && level < -12.0, "sympathetic halo under the chord (dB)", level);
    }

    // A key struck again while it sounds: no click, no blow-up
    {
        Params p;
        Dry(p);
        const Take t { Play(p, { { 0.0, 0.2, 60, 0.9 }, { 0.1, 0.5, 60, 0.9 }, { 0.12, 0.5, 60, 0.3 }, { 0.3, 0.3, 60, 1.0 } }, 1.0) };
        Check(Finite(t) && Peak(t) < 1.f, "restrikes stay finite", double(Peak(t)));
    }

    // Every key at once, ff, with the pedal: loud but bounded
    {
        Params p;
        std::vector<Event> all { { 0.0, 0.0, 0, 1.0, 64 } };

        // Two forearms on the keys: within 30 ms, not on one sample
        for (int key = FirstKey; key <= LastKey; key++)
            all.push_back({ 0.01 + 0.03 * double((key * 37) % 88) / 88.0, 1.0, key, 1.0 });

        const Take t { Play(p, all, 1.5) };
        Check(Finite(t), "every key at once finite");
        Check(Peak(t) < 4.f, "every key at once bounded (peak)", double(Peak(t)));
    }
}

void Presets(const char *renderDir)
{
    Check(PresetCount() >= 16, "presets", PresetCount());
    const std::vector<Event> phrase {
        { 0.0, 0.0, 0, 1.0, 64 },
        { 0.05, 1.6, 48, 0.55 }, { 0.05, 1.6, 55, 0.5 }, { 0.05, 1.6, 64, 0.55 }, { 0.05, 1.6, 72, 0.7 },
        { 0.8, 0.4, 76, 0.6 }, { 1.2, 0.4, 79, 0.65 }, { 1.6, 0.0, 0, 0.0, 64 },
        { 1.7, 0.0, 0, 1.0, 64 }, { 1.75, 2.0, 36, 0.9 }, { 1.75, 2.0, 43, 0.8 }, { 1.75, 2.0, 67, 0.8 },
        { 1.75, 2.0, 71, 0.8 }, { 1.75, 2.0, 74, 0.85 }, { 3.0, 0.0, 0, 0.0, 64 },
    };

    for (int i = 0; i < PresetCount(); i++)
    {
        double values[Param::Count];
        PresetValues(i, values);
        Params p;

        for (int k = 0; k < Param::Count; k++)
            p.set(k, values[k]);

        const Take t { Play(p, phrase, 4.5) };
        const std::string what { std::string("preset ") + PresetAt(i).name };
        Check(Finite(t), what + " finite");
        Check(Peak(t) > 0.02f, what + " audible (peak)", double(Peak(t)));
        Check(Peak(t) < 1.f, what + " not clipping (peak)", double(Peak(t)));

        for (int j = 0; j < i; j++)
            if (!std::strcmp(PresetAt(i).name, PresetAt(j).name))
                Check(false, "duplicate preset " + std::string(PresetAt(i).name));

        if (renderDir)
            WriteWav(std::string(renderDir) + "/" + std::to_string(i + 1) + " " + PresetAt(i).name + ".wav", t);
    }
}

void Texts()
{
    for (int i = 0; i < Param::Count; i++)
    {
        const ParamInfo &info { Info(i) };
        Check(info.min < info.max && info.def >= info.min && info.def <= info.max, std::string("range ") + info.name);
        Check(std::abs(Value(i, Norm(i, info.def)) - info.def) < 1e-6 * std::max(1.0, std::abs(info.def)), std::string("norm ") + info.name);

        for (double n : { 0.0, 0.37, 1.0 })
        {
            const double v { Value(i, n) };
            const std::string text { ValueText(i, v) };
            double back { 0.0 };
            const bool ok { TextValue(i, text.c_str(), back) };
            Check(ok && std::abs(Norm(i, back) - Norm(i, v)) < 0.02, std::string("text round trip ") + info.name + " '" + text + "'", back);
        }
    }
}

void Performance()
{
    // Twenty keys sounding through the pedal, in the default quality and the highest
    for (double quality : { 1.0, 2.0 })
    {
        Params p;
        p.set(Param::Quality, quality);
        std::vector<Event> events { { 0.0, 0.0, 0, 1.0, 64 } };

        for (int i = 0; i < 20; i++)
            events.push_back({ 0.1 * i, 0.2, 36 + i * 2, 0.7 });

        double load { 0.0 };
        Play(p, events, 4.0, &load);
        const std::string what { "20 keys with the pedal, " + ValueText(Param::Quality, quality) + " (% of a core)" };
        Check(load < 70.0, what, load);
        std::printf("%-68s %.1f\n", what.c_str(), load);
    }
}

/// Every key at pp, mf and ff, dry, mono-centered, at 44.1 kHz, as the recordings are.
void Calibrate(const char *dir, int only, const std::vector<std::pair<int, double>> &overrides)
{
    Rate = 44100.0;
    const struct { const char *name; double velocity; } dynamics[] {
        { "pp", double(Calibration::DynamicVelocity[0]) }, { "mf", double(Calibration::DynamicVelocity[1]) }, { "ff", double(Calibration::DynamicVelocity[2]) }
    };

    for (int key = FirstKey; key <= LastKey; key++)
    {
        if (only && key != only)
            continue;

        for (const auto &d : dynamics)
        {
            Params p;
            Dry(p);
            p.set(Param::HammerNoise, Info(Param::HammerNoise).def); // The hammer's knock and the strike's sound are recorded
            p.set(Param::Condition, 0.0);
            p.set(Param::Width, 0.0);

            for (const auto &[index, value] : overrides)
                p.set(index, value);

            const double seconds { key < 40 ? 24.0 : key < 60 ? 16.0 : key < 84 ? 10.0 : 6.0 };
            const Take t { Play(p, { { 0.3, seconds + 5.0, key, d.velocity } }, seconds) };
            WriteWav(std::string(dir) + "/Piano." + d.name + "." + KeyName(key) + ".wav", t);
            std::printf("%s %s peak %.1f dB\n", d.name, KeyName(key).c_str(), 20.0 * std::log10(Peak(t) + 1e-30));
            std::fflush(stdout);
        }
    }
}

}

int main(int argc, char **argv)
{
    const char *renderDir { nullptr }, *calibrateDir { nullptr };
    int only { 0 };
    std::vector<std::pair<int, double>> overrides;

    for (int i = 1; i < argc; i++)
        if (!std::strcmp(argv[i], "--render") && i + 1 < argc)
            renderDir = argv[++i];
        else if (!std::strcmp(argv[i], "--calibrate") && i + 1 < argc)
            calibrateDir = argv[++i];
        else if (!std::strcmp(argv[i], "--key") && i + 1 < argc)
            only = std::atoi(argv[++i]);
        else
        {
            int index { -1 };
            double value { 0.0 };

            if (std::sscanf(argv[i], "%d=%lf", &index, &value) == 2 && index >= 0 && index < Param::Count)
                overrides.emplace_back(index, value);
        }

    if (argc >= 6 && !std::strcmp(argv[1], "--note"))
    {
        Rate = 44100.0;
        Params p;

        for (int i = 6; i < argc; i++)
        {
            int index { 0 };
            double value { 0.0 };

            if (std::sscanf(argv[i], "preset=%d", &index) == 1)
            {
                double values[Param::Count];
                PresetValues(index, values);

                for (int k = 0; k < Param::Count; k++)
                    p.set(k, values[k]);
            }
            else if (std::sscanf(argv[i], "%d=%lf", &index, &value) == 2 && index >= 0 && index < Param::Count)
                p.set(index, value);
        }

        const double seconds { std::atof(argv[4]) };
        const Take t { Play(p, { { 0.1, seconds, std::atoi(argv[2]), std::atof(argv[3]) } }, seconds + 0.6) };
        WriteWav(argv[5], t);
        std::printf("peak %.1f dB\n", 20.0 * std::log10(Peak(t) + 1e-30));
        return 0;
    }

    if (calibrateDir)
    {
        Calibrate(calibrateDir, only, overrides);
        return 0;
    }

    Tuning();
    Dynamics();
    Timbre();
    Dampers();
    Pedals();
    Presets(renderDir);
    Texts();
    Performance();

    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
