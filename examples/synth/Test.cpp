/*
 * AudioBox Synth's tests: every engine and model plays in tune and stays finite, every preset makes
 * sound without clipping wildly, and the engine keeps up in real time.
 *
 *   synth-test                  the tests
 *   synth-test --render <dir>   also writes every preset playing a phrase to <dir>/<n> <name>.wav
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Synth.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace Synth;

namespace
{

constexpr double Rate { 48000.0 };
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

struct Note { double at, length; int key; double velocity; };

/// Plays @p notes and renders @p seconds.
std::vector<float> Play(Params &params, const std::vector<Note> &notes, double seconds, int channels = 1)
{
    Engine e(params);
    e.activate(Rate, Frames);
    const int total { int(seconds * Rate) };
    std::vector<float> L(static_cast<size_t>(total)), R(static_cast<size_t>(total)), out;

    for (int at = 0; at < total; at += Frames)
    {
        const int n { std::min(Frames, total - at) };

        for (const Note &note : notes)
        {
            const int on { int(note.at * Rate) }, off { int((note.at + note.length) * Rate) };

            if (on >= at && on < at + n)
                e.noteOn(note.key, note.velocity);

            if (off >= at && off < at + n)
                e.noteOff(note.key);
        }

        e.process(L.data() + at, R.data() + at, n);
    }

    e.deactivate();

    if (channels == 1)
        return L;

    out.resize(size_t(total) * 2);

    for (int i = 0; i < total; i++)
    {
        out[size_t(i) * 2] = L[size_t(i)];
        out[size_t(i) * 2 + 1] = R[size_t(i)];
    }

    return out;
}

/// The fundamental (Hz) by normalized autocorrelation: the first peak near the highest.
double Pitch(const std::vector<float> &x, int from, int length)
{
    const int minLag { int(Rate / 3000.0) }, maxLag { int(Rate / 25.0) };
    std::vector<double> c(size_t(maxLag) + 2, 0.0);
    double e0 { 0.0 };

    for (int i = 0; i < length; i++)
        e0 += double(x[size_t(from + i)]) * x[size_t(from + i)];

    double best { 0.0 };

    for (int lag = minLag; lag <= maxLag + 1; lag++)
    {
        double s { 0.0 }, e1 { 0.0 };

        for (int i = 0; i < length; i++)
        {
            s += double(x[size_t(from + i)]) * x[size_t(from + i + lag)];
            e1 += double(x[size_t(from + i + lag)]) * x[size_t(from + i + lag)];
        }

        c[size_t(lag)] = s / std::sqrt(e0 * e1 + 1e-30);

        if (lag <= maxLag)
            best = std::max(best, c[size_t(lag)]);
    }

    for (int lag = minLag + 1; lag <= maxLag; lag++)
        if (c[size_t(lag)] > 0.9 * best && c[size_t(lag)] >= c[size_t(lag) - 1] && c[size_t(lag)] >= c[size_t(lag) + 1])
        {
            const double a { c[size_t(lag) - 1] }, b { c[size_t(lag)] }, d { c[size_t(lag) + 1] };
            return Rate / (lag + 0.5 * (a - d) / (a - 2.0 * b + d));
        }

    return 0.0;
}

void Tuning()
{
    struct Case { GenType type; const char *model; int lo, hi; };
    const Case cases[] {
        { GenType::Analog, "Classic", 24, 96 }, { GenType::Analog, "Supersaw", 36, 96 }, { GenType::Wavetable, "Basic Shapes", 24, 96 },
        { GenType::FM, nullptr, 24, 96 }, { GenType::Harmonic, "Saw", 24, 96 }, { GenType::Organ, "Tonewheel", 36, 96 },
        { GenType::Organ, "Pipe", 36, 96 }, { GenType::String, "Nylon Guitar", 40, 84 }, { GenType::String, "Harp", 36, 96 },
        { GenType::Bowed, "Violin", 55, 96 }, { GenType::Bowed, "Cello", 36, 76 }, { GenType::Wind, "Flute", 60, 96 },
        { GenType::Wind, "Clarinet", 50, 89 }, { GenType::Wind, "Saxophone", 49, 81 }, { GenType::Wind, "Oboe", 58, 91 },
        { GenType::Wind, "Trumpet", 52, 82 }, { GenType::Wind, "Trombone", 40, 72 }, { GenType::Mallet, "Marimba", 45, 96 },
        { GenType::Mallet, "Vibraphone", 53, 89 }, { GenType::Piano, "Concert Grand", 33, 96 }, { GenType::Piano, "Upright", 33, 96 },
        { GenType::EPiano, "Tine", 28, 96 }, { GenType::EPiano, "Reed", 33, 96 },
    };

    for (const Case &c : cases)
        for (int key = c.lo; key <= c.hi; key += 7)
        {
            Params p;
            p.set(Param::Gen(0, GP::Type), int(c.type));
            ApplyTypeDefaults(p, 0);

            if (c.model)
            {
                const std::vector<std::string> &names { ModelNames(c.type) };

                for (size_t i = 0; i < names.size(); i++)
                    if (names[i] == c.model)
                        p.set(Param::Gen(0, GP::Model), double(i));
            }

            if (c.type == GenType::Organ)
                for (int x = 0; x < 9; x++)
                    p.set(Param::GenX(0, x), x == 2 ? 1.0 : 0.0); // 8' alone

            if (c.type == GenType::Bowed || c.type == GenType::Wind)
                p.set(Param::GenX(0, c.type == GenType::Bowed ? 3 : 4), 0.0); // No vibrato

            p.set(Param::Filter(0, FP::Type), 0);
            p.set(Param::Analog, 0.0);
            const std::vector<float> x { Play(p, { { 0.0, 1.0, key, 0.8 } }, 1.0) };
            const double hz { Pitch(x, int(Rate * 0.45), 4096) }, want { 440.0 * std::exp2((key - 69) / 12.0) };
            const double cents { hz > 0.0 ? 1200.0 * std::log2(hz / want) : 9999.0 };
            const std::string what { std::string(TypeName(c.type)) + " " + (c.model ? c.model : "") + " key " + std::to_string(key) + " (cents)" };
            // Pianos are stretched up high (their partials are)
            const double tolerance { c.type == GenType::Piano && key > 72 ? 40.0 : 15.0 };
            Check(std::abs(cents) < tolerance, what, cents);
        }
}

void Models()
{
    // Every model of every engine: finite, audible, not clipping
    for (int t = 1; t < int(GenType::Count); t++)
        for (size_t m = 0; m < ModelNames(GenType(t)).size(); m++)
            for (int quality = 0; quality < 2; quality++)
            {
                Params p;
                p.set(Param::Gen(0, GP::Type), t);
                ApplyTypeDefaults(p, 0);
                p.set(Param::Gen(0, GP::Model), double(m));
                p.set(Param::Quality, quality);
                const std::vector<float> x { Play(p, { { 0.0, 0.6, 48, 1.0 }, { 0.0, 0.6, 64, 0.5 }, { 0.3, 0.6, 79, 0.9 } }, 1.5) };
                bool finite { true };
                float peak { 0.f };

                for (float v : x)
                {
                    finite = finite && std::isfinite(v);
                    peak = std::max(peak, std::abs(v));
                }

                const std::string what { std::string(TypeName(GenType(t))) + " " + ModelNames(GenType(t))[m] + (quality ? " (2x)" : "") };
                Check(finite && peak > 1e-3f && peak < 2.f, what + " peak", peak);
            }
}

void WriteWav(const std::string &path, const std::vector<float> &stereo)
{
    FILE *f { std::fopen(path.c_str(), "wb") };

    if (!f)
        return;

    const uint32_t frames { uint32_t(stereo.size() / 2) }, bytes { frames * 4 }, rate { uint32_t(Rate) }, byteRate { rate * 4 };
    const uint16_t pcm { 1 }, channels { 2 }, align { 4 }, bits { 16 };
    const uint32_t riff { 36 + bytes }, fmt { 16 };
    std::fwrite("RIFF", 1, 4, f);
    std::fwrite(&riff, 4, 1, f);
    std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&fmt, 4, 1, f);
    std::fwrite(&pcm, 2, 1, f);
    std::fwrite(&channels, 2, 1, f);
    std::fwrite(&rate, 4, 1, f);
    std::fwrite(&byteRate, 4, 1, f);
    std::fwrite(&align, 2, 1, f);
    std::fwrite(&bits, 2, 1, f);
    std::fwrite("data", 1, 4, f);
    std::fwrite(&bytes, 4, 1, f);

    for (float v : stereo)
    {
        const int16_t s { int16_t(std::lround(std::clamp(v, -1.f, 1.f) * 32767.f)) };
        std::fwrite(&s, 2, 1, f);
    }

    std::fclose(f);
}

void AllPresets(const char *renderDir)
{
    const std::vector<Preset> &presets { Presets() };
    Check(presets.size() >= 100, "at least 100 presets", double(presets.size()));

    // A phrase: a chord, then a short melody up high
    const std::vector<Note> phrase {
        { 0.0, 1.2, 48, 0.8 }, { 0.0, 1.2, 55, 0.7 }, { 0.0, 1.2, 64, 0.75 }, { 1.4, 0.25, 60, 0.9 }, { 1.7, 0.25, 64, 0.6 },
        { 2.0, 0.25, 67, 0.8 }, { 2.3, 0.6, 72, 1.0 },
    };

    for (size_t i = 0; i < presets.size(); i++)
    {
        const Preset &preset { presets[i] };
        Params p;
        ApplyPreset(p, preset);
        const std::vector<float> x { Play(p, phrase, 4.5, 2) };
        bool finite { true };
        float peak { 0.f };
        double energy { 0.0 };

        for (float v : x)
        {
            finite = finite && std::isfinite(v);
            peak = std::max(peak, std::abs(v));
            energy += double(v) * v;
        }

        const double rms { std::sqrt(energy / double(x.size())) };
        const std::string what { preset.category + " / " + preset.name };
        Check(finite, what + " finite");
        Check(peak > 0.01f, what + " audible (peak)", peak);
        Check(peak < 1.5f, what + " not clipping (peak)", peak);

        if (std::getenv("LEVELS"))
            std::printf("%-46s peak %6.3f (%+5.1f dB)  rms %+5.1f dB\n", what.c_str(), peak, 20.0 * std::log10(peak + 1e-9),
                        20.0 * std::log10(rms + 1e-9));

        if (renderDir)
        {
            char n[24];
            std::snprintf(n, sizeof(n), "%03zu", i + 1);
            WriteWav(std::string(renderDir) + "/" + n + " " + preset.category + " - " + preset.name + ".wav", x);
        }
    }

    // Names: unique within their category
    for (size_t i = 0; i < presets.size(); i++)
        for (size_t j = i + 1; j < presets.size(); j++)
            if (presets[i].category == presets[j].category && presets[i].name == presets[j].name)
                Check(false, "duplicate preset " + presets[i].name);
}

void Performance()
{
    // Sixteen voices of the heaviest kinds, timed
    const char *heavy[] { "Concert Grand", "Chamber Strings", "Supersaw Lead", "Glass Pad", "Brass Section" };

    for (const char *name : heavy)
        for (const Preset &preset : Presets())
            if (preset.name == name)
            {
                Params p;
                ApplyPreset(p, preset);
                std::vector<Note> notes;

                for (int k = 0; k < 16; k++)
                    notes.push_back({ 0.0, 3.0, 40 + k * 3, 0.8 });

                const auto t0 { std::chrono::steady_clock::now() };
                Play(p, notes, 3.0);
                const double seconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() };
                const double load { seconds / 3.0 * 100.0 };
                std::printf("cpu   %-30s 16 voices: %5.1f%% of one core\n", name, load);
                Check(load < 60.0, std::string(name) + " 16 voices in real time (% of a core)", load);
            }
}

void Behaviour()
{
    // Mono legato: one voice; notes end; an all-sound-off silences
    Params p;
    p.set(Param::VoiceMode, 2);
    Engine e(p);
    e.activate(Rate, Frames);
    std::vector<float> L(Frames), R(Frames);
    e.noteOn(60, 0.8);
    e.noteOn(64, 0.8);
    e.process(L.data(), R.data(), Frames);
    Check(e.voicesNow.load() == 1, "legato plays one voice", e.voicesNow.load());
    e.noteOff(64);
    e.noteOff(60);

    for (int i = 0; i < 200; i++)
        e.process(L.data(), R.data(), Frames);

    Check(e.voicesNow.load() == 0, "voices end after release", e.voicesNow.load());

    // Polyphony limit and stealing
    p.set(Param::VoiceMode, 0);
    p.set(Param::Polyphony, 4);
    e.process(L.data(), R.data(), Frames);

    for (int k = 0; k < 8; k++)
        e.noteOn(60 + k, 0.8);

    for (int i = 0; i < 10; i++)
        e.process(L.data(), R.data(), Frames);

    Check(e.voicesNow.load() <= 4, "polyphony is kept", e.voicesNow.load());
    e.allSoundOff();

    for (int i = 0; i < 10; i++)
        e.process(L.data(), R.data(), Frames);

    Check(e.voicesNow.load() == 0, "all sound off", e.voicesNow.load());

    // Every parameter's text reads back
    for (int i = 0; i < Param::Count; i++)
    {
        const ParamInfo &info { Info(i) };
        double back { 0.0 };
        const std::string text { ValueText(p, i, info.def) };
        const bool ok { TextValue(p, i, text.c_str(), back) };
        Check(!info.key.empty() && ParamByKey(info.key) == i, "parameter key " + info.key);
        if (text == "—")
            continue; // An X its type doesn't use

        Check(ok && std::abs(Norm(i, back) - Norm(i, info.def)) < 0.02, "text round trip " + info.key + " '" + text + "'", back);
    }

    e.deactivate();
}

}

int main(int argc, char **argv)
{
    const char *renderDir { nullptr };

    for (int i = 1; i < argc; i++)
        if (!std::strcmp(argv[i], "--render") && i + 1 < argc)
            renderDir = argv[++i];

    Tuning();
    Models();
    Behaviour();
    AllPresets(renderDir);
    Performance();

    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
