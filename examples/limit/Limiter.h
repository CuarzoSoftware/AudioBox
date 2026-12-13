/*
 * AudioBox Limit: the processing, a brickwall limiter.
 *
 * Two stages, like FabFilter Pro-L 2's:
 *  - The release stage follows the average dynamics: an envelope (in dB) of the reduction the
 *    signal needs, with Attack and Release, taking part of the work (how much is the style's).
 *  - The transient stage does what's left, with lookahead: the reduction each sample needs, held
 *    over the lookahead window (a running maximum) and smoothed by two box filters as long as the
 *    window together. The smoothed curve reaches each peak's reduction before the peak comes out,
 *    so nothing passes the ceiling (after Signalsmith's "Lookahead limiter" article).
 *
 * The limiter runs at the oversampled rate (AudioBox EQ's oversampler, up to 8x). True Peak Limiting
 * detects the peaks between samples (a polyphase interpolator) and adds a second stage after the
 * downsampling that removes what the reconstruction would still put over the ceiling (ITU-R BS.1770
 * true peaks, 4x). Around them: the styles' clipping and transient emphasis, channel linking for
 * each stage, a DC filter, the external side chain, Unity Gain, Audition (what's removed), TPDF dither
 * with noise shaping, and the meters: peaks, gain reduction, BS.1770 loudness (momentary,
 * short-term, integrated, range) and the output's true peak.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Engine.h"

#include <atomic>
#include <cstdint>

namespace Limit
{

using EQ::V2;

enum class Style : int { Transparent, Punchy, Dynamic, Allround, Aggressive, Modern, Bus, Safe, Count };
const char *StyleName(Style style) noexcept;
const char *StyleDescription(Style style) noexcept;

constexpr int OversamplingCount { 4 }; ///< Off, 2x, 4x, 8x
constexpr int DitherCount { 6 };       ///< Off, 24, 22, 20, 18, 16 bits
constexpr int ShapingCount { 3 };      ///< Basic, Optimized, Weighted
extern const int DitherBits[DitherCount];
const char *ShapingName(int shaping) noexcept;
const char *ShapingLetter(int shaping) noexcept;

constexpr double MaxLookaheadMs { 5.0 };
constexpr double MinAttackMs { 0.0 }, MaxAttackMs { 10000.0 };
constexpr double MinReleaseMs { 10.0 }, MaxReleaseMs { 10000.0 };

/* ------------------------------------------- Parameters ------------------------------------------ */

namespace Param
{
    enum Global : int
    {
        Gain, Output, StyleParam, Lookahead, Attack, Release, LinkTransients, LinkRelease, TruePeak, Oversampling,
        DcFilter, SideChain, Dither, Shaping, UnityGain, Audition, Bypass, Count
    };
}

const EQ::ParamInfo &Info(int index) noexcept;

/// Everything the processing needs, at a moment.
struct Settings
{
    double gainDb { 0.0 }, outputDb { 0.0 };
    Style style { Style::Modern };
    double lookaheadMs { 1.0 }, attackMs { 100.0 }, releaseMs { 1000.0 };
    double linkTransients { 0.75 }, linkRelease { 1.0 };
    bool truePeak { false };
    int oversampling { 0 };
    bool dcFilter { false }, sideChain { false };
    int dither { 0 }, shaping { 0 };
    bool unityGain { false }, audition { false }, bypass { false };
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

private:
    std::atomic<double> m_values[Param::Count];
    std::atomic<uint32_t> m_generation { 1 };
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

    /// Processing thread. @p inR may be @p inL and @p outR @p outL (mono); @p scL / @p scR: the
    /// external side chain (null: none).
    void process(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames) noexcept;
    void process(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept { process(inL, inR, nullptr, nullptr, outL, outR, frames); }

    /// The latency of the settings, in samples.
    int latency(int oversampling, bool truePeak) const noexcept;
    int latency() const noexcept;
    double sampleRate() const noexcept { return m_sampleRate; }

    /* What the user interface shows (written by the processing) */

    /// The history the display scrolls: one frame every FrameMs.
    struct Frame
    {
        float in { -200.f }, out { -200.f }; ///< Peaks (dBFS), the input's after the gain
        float reduction { 0.f };              ///< The most gain reduction (dB, positive)
        float loudness { -200.f };            ///< Momentary loudness (LUFS)
    };

    static constexpr double FrameMs { 5.0 };
    static constexpr uint32_t Frames { 16384 };
    Frame frames[Frames];
    std::atomic<uint32_t> framesWritten { 0 };

    std::atomic<float> outPeak[2] {}, outRms[2] {}; ///< Linear, since the user interface took them (RMS: 400 ms)
    std::atomic<float> reductionNow { 0.f };         ///< dB, since the user interface took it

    /* Loudness (ITU-R BS.1770-4, of the output), and the maxima since the last reset */
    std::atomic<float> momentary { -200.f }, shortTerm { -200.f }, integrated { -200.f }, range { 0.f };
    std::atomic<float> maxMomentary { -200.f }, maxShortTerm { -200.f };
    std::atomic<float> maxPeak { -200.f }, maxTruePeak { -200.f }, maxReduction { 0.f };
    std::atomic<bool> resetMeters { false }, pauseLoudness { false };
    std::atomic<bool> externalConnected { false };

    struct Impl; ///< The state (Limiter.cpp)

private:
    void update() noexcept;
    void block(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames) noexcept;
    void meter(const float *outL, const float *outR, const float *reduction, int count) noexcept;

    Params &m_params;
    double m_sampleRate { 48000.0 };
    bool m_active { false };
    uint32_t m_lastGeneration { 0 };
    int m_oversamplingLatency[OversamplingCount] {};
    Impl *m_impl { nullptr };
};

}
