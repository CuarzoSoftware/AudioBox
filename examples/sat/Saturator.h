/*
 * AudioBox Sat: the processing.
 *
 * A multiband saturation in the manner of FabFilter Saturn 2:
 *
 *  - Up to six bands, split by Linkwitz-Riley crossovers (6, 12, 24 or 48 dB/oct). The bands below
 *    each split go through that split's all-pass, so the bands always add up to a flat response.
 *  - Each band distorts in one of 25 styles (Tube, Tape, Saturation, Transformer, Amp and FX
 *    families) with Drive (and its left/right or mid/side balance), Feedback (a tuned delay from
 *    the band's output back into its input), Dynamics (pumping compression or gating after the
 *    distortion), Tone (bass, mid, treble, presence), Level (and its balance) and Mix. Drive's level
 *    change is compensated, so it changes the character and not the loudness.
 *  - Everything runs oversampled (Off, 2x, 4x, 8x, AudioBox EQ's HIIR oversampler), crossovers and
 *    dry signal included, so mixing never shifts phases.
 *  - Modulation: two LFOs and two envelope followers drive up to 16 slots; each slot moves one
 *    parameter (on its knob's 0 … 1 scale) by an amount.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "../eq/Design.h"
#include "../eq/Engine.h"

#include <atomic>
#include <cstdint>

namespace Sat
{

using EQ::V2;

/* --------------------------------------------- Styles -------------------------------------------- */

enum class Family : int { Tube, Tape, Saturation, Transformer, Amp, FX, Count };

enum class Style : int
{
    SubtleTube, CleanTube, WarmTube, HeavyTube,
    SubtleTape, CleanTape, WarmTape, WornTape,
    SubtleSaturation, GentleSaturation, HeavySaturation,
    SubtleTransformer, GentleTransformer, WarmTransformer,
    CleanAmp, CrunchyAmp, BritishAmp, AmericanAmp, ScreamingAmp, SmoothLead,
    Smudge, Breakdown, Foldback, Rectify, Destroy,
    Count
};

const char *StyleName(Style style) noexcept;
const char *FamilyName(Family family) noexcept;
Family StyleFamily(Style style) noexcept;

/* ------------------------------------------- Parameters ------------------------------------------ */

constexpr int MaxBands { 6 };
constexpr int Splits { MaxBands - 1 };
constexpr int SlopeCount { 4 };
constexpr int SplitSlopes[SlopeCount] { 6, 12, 24, 48 }; ///< dB/oct
constexpr int OversamplingCount { 4 };                    ///< Off, 2x, 4x, 8x
constexpr double LevelOff { -60.0 };                      ///< A band's Level at its minimum: silent
constexpr double MinFreq { 20.0 }, MaxFreq { 20000.0 };

constexpr int Sources { 4 };   ///< LFO 1, LFO 2, Follower 1, Follower 2
constexpr int Slots { 16 };
enum class Shape : int { Sine, Triangle, SawUp, SawDown, Square, Random, SmoothRandom, Count };
constexpr int DivisionCount { 12 };
extern const char *const DivisionNames[DivisionCount];
extern const double DivisionBeats[DivisionCount];

const char *ShapeName(Shape shape) noexcept;
const char *SourceName(int source) noexcept; ///< "LFO 1"…
bool SourceIsLfo(int source) noexcept;

namespace Param
{
    enum Global : int
    {
        InputGain, OutputGain, OutputPan, Mix, ChannelMode, Oversampling, Unrestricted, Bypass, BandCount,
        Split0, SplitLast = Split0 + Splits - 1,
        Slope0, SlopeLast = Slope0 + Splits - 1,
        Globals
    };

    enum PerBand : int
    {
        Enabled, Solo, Mute, Style, Drive, DrivePan, Feedback, FeedbackFreq, Dynamics,
        Bass, MidTone, Treble, Presence, Level, LevelPan, BandMix, BandParams
    };

    /// A source's parameters. LFOs: Shape, Rate, Sync, Division, Phase. Followers: Attack, Release,
    /// Gain, Mode (Envelope, Transient), and one left unused.
    enum PerSource : int { A, B, C, D, E, SourceParams };
    enum PerSlot : int { SlotSource, SlotTarget, SlotAmount, SlotParams }; ///< Source 0: none; target: parameter + 1

    constexpr int BandsStart { Globals };
    constexpr int SourcesStart { BandsStart + MaxBands * BandParams };
    constexpr int SlotsStart { SourcesStart + Sources * SourceParams };
    constexpr int Count { SlotsStart + Slots * SlotParams };

    constexpr int Of(int band, int param) noexcept { return BandsStart + band * BandParams + param; }
    constexpr int OfSource(int source, int param) noexcept { return SourcesStart + source * SourceParams + param; }
    constexpr int OfSlot(int slot, int param) noexcept { return SlotsStart + slot * SlotParams + param; }

    /// For band parameters: which band and which of its parameters (-1 otherwise).
    constexpr int BandOf(int index) noexcept { return index >= BandsStart && index < SourcesStart ? (index - BandsStart) / BandParams : -1; }
    constexpr int KindOf(int index) noexcept { return index >= BandsStart && index < SourcesStart ? (index - BandsStart) % BandParams : -1; }
}

/// The description of a parameter (CLAP's params extension).
struct ParamInfo
{
    char name[48];
    char module[24];
    double min, max, def;
    bool stepped, hidden;
};

const ParamInfo &Info(int index) noexcept;

/// Whether modulation can move it (continuous parameters of the bands, splits, the output).
bool Modulatable(int index) noexcept;

/// A parameter on its knob's 0 … 1 scale (frequencies and times logarithmic), and back.
double Norm(int index, double value) noexcept;
double Value(int index, double norm) noexcept;

/// Frequencies are saved normalized (20 Hz … 20 kHz, logarithmic), like AudioBox EQ's.
double FreqFromNorm(double norm) noexcept;
double NormFromFreq(double hz) noexcept;
double RateFromNorm(double norm) noexcept; ///< LFO rate: 0.02 … 50 Hz

/// The parameters, shared by every thread: written by the main thread or the host's events.
class Params
{
public:
    Params() noexcept;
    double get(int index) const noexcept { return m_values[index].load(std::memory_order_relaxed); }
    void set(int index, double value) noexcept; ///< Clamped; bumps the generation
    uint32_t generation() const noexcept { return m_generation.load(std::memory_order_acquire); }
    int bandCount() const noexcept;

private:
    std::atomic<double> m_values[Param::Count];
    std::atomic<uint32_t> m_generation { 1 };
};

/// The host's transport, for the LFOs' sync (playing: they follow the song position).
struct Transport
{
    double tempo { 120.0 }, beats { 0.0 };
    bool playing { false };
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

    int latency(int oversampling) const noexcept;
    int latency() const noexcept;
    double sampleRate() const noexcept { return m_sampleRate; }

    /* What the user interface shows (written by the processing) */
    static constexpr uint32_t AnalyzerSize { 32768 };
    float preRing[AnalyzerSize] {}, postRing[AnalyzerSize] {};
    std::atomic<uint32_t> analyzerWritten { 0 };
    std::atomic<float> inPeak[2] {}, outPeak[2] {}; ///< Linear, since the user interface took them
    std::atomic<float> sourceNow[Sources] {};       ///< LFOs -1 … 1, followers 0 … 1
    std::atomic<float> modNorm[Param::Count];        ///< Modulated parameters on their 0 … 1 scale (-1: not modulated)

    /// Drive's static curve (what the display's band shows): output for an input @p x of style @p style.
    static double Curve(Style style, double drive, double x) noexcept;

private:
    struct Impl;
    void chunk(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept;
    void control(int frames) noexcept;

    Params &m_params;
    double m_sampleRate { 48000.0 };
    bool m_active { false };
    int m_oversamplingLatency[OversamplingCount] {};
    Transport m_transport;
    Impl *m_impl { nullptr };
};

}
