/*
 * AudioBox Verb: the processing, an algorithmic reverb.
 *
 * The late reverb is a feedback delay network: 16 delay lines, modulated and read with Hermite
 * interpolation, mixed by a Hadamard matrix (lossless), each line followed by an absorption filter
 * that removes exactly what the decay time asks per trip: -60 dB · length / (rate · T60(f)). The
 * filters are a gain and ten octave bells fitted to that target with an interaction matrix (after
 * Välimäki and Liski, "Accurate Cascade Graphic Equalizer", 2017, and Prawda, Schlecht and Välimäki,
 * "Improved Reverberation Time Control for Feedback Delay Networks", 2019), so the decay rate EQ and
 * Brightness set the decay time of each frequency, what the display draws.
 *
 * Around it: a predelay (synced to the tempo, optionally), early reflections whose level and color
 * follow the distance, input diffusion (allpasses, denser with Thickness and Distance), allpasses
 * inside the loop (the Plate's density), soft saturation in the loop (Thickness), the stereo width,
 * ducking, an auto gate, freeze, a post EQ on the reverb (AudioBox EQ's filters) and the mix.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Engine.h"

#include <atomic>
#include <cstdint>
#include <memory>

namespace Verb
{

using EQ::V2;

enum class Style : int { Modern, Vintage, Plate, Count };
const char *StyleName(Style style) noexcept;

/// The decay rate EQ's shapes.
enum class DecayShape : int { Bell, LowShelf, HighShelf, Notch, Count };
const char *DecayShapeName(DecayShape shape) noexcept;

constexpr int DecayBands { 6 }, PostBands { 6 };
constexpr int SyncCount { 5 };
extern const char *const SyncNames[SyncCount]; ///< Off, 1/4, 1/8, 1/16, 1/32
extern const double SyncBeats[SyncCount];

constexpr double MinRate { 0.25 }, MaxRate { 4.0 }; ///< Decay rates (multipliers of the decay time)
constexpr double MaxPredelayMs { 500.0 };

/* ------------------------------------------- Parameters ------------------------------------------ */

namespace Param
{
    enum Global : int
    {
        Space, DecayRate, StyleParam, Predelay, PredelaySync, PredelayOffset, Character, Brightness, Distance,
        Thickness, Width, Ducking, AutoGate, GateHold, Freeze, Mix, InputGain, OutputGain, OutputPan, PostAutoGain,
        Bypass, Globals
    };

    enum PerDecay : int { DUsed, DEnabled, DShape, DFreq, DRate, DQ, DecayParams };

    constexpr int DecayStart { Globals };
    constexpr int PostStart { DecayStart + DecayBands * DecayParams };

    /// The post EQ's bands: AudioBox EQ's band parameters (EQ::Param::PerBand).
    constexpr int Count { PostStart + PostBands * EQ::Param::BandParams };

    constexpr int OfDecay(int band, int param) noexcept { return DecayStart + band * DecayParams + param; }
    constexpr int OfPost(int band, int param) noexcept { return PostStart + band * EQ::Param::BandParams + param; }
}

const EQ::ParamInfo &Info(int index) noexcept;

/// A decay rate EQ band as the user set it.
struct DecayBand
{
    bool used { false }, enabled { true };
    DecayShape shape { DecayShape::Bell };
    double freq { 1000.0 }, rate { 1.0 }, q { 1.0 };
    bool active() const noexcept { return used && enabled; }
};

/// Everything the processing needs, at a moment.
struct Settings
{
    double space { 0.5 }, decayRate { 1.0 };
    Style style { Style::Modern };
    double predelayMs { 10.0 };
    int sync { 0 };
    double offset { 1.0 };
    double character { 0.3 }, brightness { 0.5 }, distance { 0.3 }, thickness { 0.3 }, width { 1.0 }, ducking { 0.0 };
    bool autoGate { false };
    double gateHoldMs { 200.0 };
    bool freeze { false };
    double mix { 0.3 }, inputDb { 0.0 }, outputDb { 0.0 }, pan { 0.0 };
    bool postAutoGain { false }, bypass { false };
    DecayBand decay[DecayBands];
    EQ::Band post[PostBands];
};

/// The parameters, shared by every thread: written by the main thread or the host's events.
class Params
{
public:
    Params() noexcept;
    double get(int index) const noexcept { return m_values[index].load(std::memory_order_relaxed); }
    void set(int index, double value) noexcept; ///< Clamped; bumps the generation
    uint32_t generation() const noexcept { return m_generation.load(std::memory_order_acquire); }
    Settings settings() const noexcept;
    DecayBand decayBand(int index) const noexcept;
    EQ::Band postBand(int index) const noexcept;

private:
    std::atomic<double> m_values[Param::Count];
    std::atomic<uint32_t> m_generation { 1 };
};

/* ---------------------------------------- What it sounds like ------------------------------------ */

/// Space's decay time (seconds): 0.2 s to 10 s.
double SpaceSeconds(double space) noexcept;
double SpaceFromSeconds(double seconds) noexcept;

/// What a space of that size is called ("Small Room" … "Cathedral").
const char *RoomName(double space) noexcept;

/// The decay time Space and Decay Rate set (seconds), before Brightness and the EQ.
double DecaySeconds(const Settings &s) noexcept;

/// The decay rate EQ's multiplier of the decay time at @p freq (log2: 1 is twice as long).
double DecayEqLog2(const Settings &s, double freq) noexcept;

/// Brightness and the style's own coloring of the decay at @p freq (log2).
double BrightnessLog2(const Settings &s, double freq) noexcept;

/// The decay time at @p freq (seconds): what the late reverb does.
double T60(const Settings &s, double freq) noexcept;

/// The post EQ's response (dB) at @p freq, its automatic gain included.
double PostEqDb(const Settings &s, double freq) noexcept;
double PostAutoGainDb(const Settings &s) noexcept;

/// The predelay (ms), at @p tempo when synced.
double PredelayMs(const Settings &s, double tempo) noexcept;

/// The host's transport: the synced predelay follows its tempo.
struct Transport
{
    double tempo { 120.0 };
};

/* -------------------------------------------- Engine --------------------------------------------- */

class Engine
{
public:
    explicit Engine(Params &params);
    ~Engine();

    /// Main thread, not processing.
    void activate(double sampleRate, int maxFrames);
    void deactivate();
    void reset() noexcept;

    /// Processing thread. @p inR may be @p inL and @p outR @p outL (mono). @p transport may be null.
    void process(const float *inL, const float *inR, float *outL, float *outR, int frames, const Transport *transport = nullptr) noexcept;

    int latency() const noexcept { return 0; }
    double sampleRate() const noexcept { return m_sampleRate; }

    /* What the user interface shows (written by the processing) */
    static constexpr uint32_t AnalyzerSize { 32768 };
    float preRing[AnalyzerSize] {}, wetRing[AnalyzerSize] {}, postRing[AnalyzerSize] {};
    std::atomic<uint32_t> analyzerWritten { 0 };
    std::atomic<float> inPeak[2] {}, outPeak[2] {}; ///< Linear, since the user interface took them
    std::atomic<float> duckDb { 0.f };              ///< The ducking's reduction now
    std::atomic<bool> gateOpen { true };
    std::atomic<double> tempo { 120.0 };

    struct Impl; ///< The state (Reverb.cpp)

private:
    void update() noexcept;
    void chunk(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept;

    Params &m_params;
    double m_sampleRate { 48000.0 };
    bool m_active { false };
    Transport m_transport;
    uint32_t m_lastGeneration { 0 };
    Impl *m_impl { nullptr };
};

}
