/*
 * AudioBox Comp: the processing.
 *
 * A compressor with fourteen styles in the manner of FabFilter Pro-C 3 (Modern: Clean, Versatile,
 * Smooth, Punch, Upward, TTM; Classic: Op-El, Vari-Mu, Classic, Opto; Utility: Vocal, Mastering, Bus,
 * Pumping). Each style is a set of choices over one engine:
 *
 *  - Detection: peak or RMS, on the side chain (feedforward) or on the output (feedback).
 *  - The static curve, in dB (Giannoulis, Massberg & Reiss, "Digital Dynamic Range Compressor
 *    Design — A Tutorial and Analysis", JAES 2012): threshold, ratio and a quadratic soft knee, the
 *    gain change limited by Range. Upward styles raise what's under the threshold instead; Vocal sets
 *    its own ratio and knee, Vari-Mu's ratio grows with the level.
 *  - Ballistics on the gain (dB): attack when it goes down, release when it comes back, each
 *    program dependent in the style's way (faster attacks for bigger overshoots, slower releases
 *    after sustained reduction, an opto cell's two stage release, a pumping release that starts
 *    slow and accelerates), Hold, Auto Release, and a second smoothing pole for the smooth styles.
 *  - Lookahead: the audio is delayed and the detection sees the coming peaks (a moving minimum of
 *    the wanted gain), so the gain is already down when they arrive.
 *  - TTM: three bands (Linkwitz-Riley crossovers at 90 Hz and 2.5 kHz), each compressed down above
 *    the threshold and up below it.
 *
 * Around it: the side chain (internal or external, its level, a six band EQ made of AudioBox EQ's
 * filters, audition), stereo link up to 100% and beyond into mid/side (Mid, Side, M>S, S>M), Auto
 * Threshold (relative to the program's loudness), Character (Tube, Diode or Bright saturation with
 * Drive, before or after the compression, oversampled with the gain when Oversampling is on), wet
 * gain with Auto Gain and a mid/side balance, dry gain for parallel compression, input and output
 * gain and a bypass that keeps the latency.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "../eq/Design.h"
#include "../eq/Engine.h"

#include <atomic>
#include <cstdint>

namespace Comp
{

using EQ::V2;

/* --------------------------------------------- Styles -------------------------------------------- */

enum class Style : int { Clean, Versatile, Smooth, Punch, Upward, TTM, OpEl, VariMu, Classic, Opto, Vocal, Mastering, Bus, Pumping, Count };
enum class Character : int { Off, Tube, Diode, Bright, Count };
enum class LinkMode : int { Mid, Side, MidToSide, SideToMid, Count };
enum class ScInput : int { Internal, External, Count };

const char *StyleName(Style style) noexcept;
const char *StyleCategory(Style style) noexcept;   ///< "Modern", "Classic" or "Utility"
const char *StyleDescription(Style style) noexcept;
const char *CharacterName(Character character) noexcept;
const char *LinkModeName(LinkMode mode) noexcept;
const char *ScInputName(ScInput input) noexcept;

/// How a style behaves (see the top of this file).
struct StyleModel
{
    bool feedback { false };      ///< Detects on the output
    double rmsMs { 0.0 };         ///< 0: peak detection
    double kneeAdd { 0.0 };       ///< dB added to the Knee
    double programAttack { 0.0 }; ///< 0 … 1: bigger overshoots, faster attack
    double programRelease { 0.0 };///< 0 … 1: sustained reduction releases slower, transients faster
    double smoothMs { 0.0 };      ///< A second smoothing pole (0: none)
    double attackScale { 1.0 }, releaseScale { 1.0 };
    double color { 0.0 };         ///< Built-in tube coloring (Op-El, Vari-Mu)
    bool opto { false }, pumping { false }, upward { false }, multiband { false }, autoRatio { false }, variMu { false };
};

const StyleModel &Model(Style style) noexcept;

/* ------------------------------------------- Parameters ------------------------------------------ */

constexpr int ScBands { 6 };
constexpr int OversamplingCount { 4 }; ///< Off, 2x, 4x, 8x
constexpr double MaxRatio { 100.0 };   ///< Shown as ∞
constexpr double DryOff { -60.0 };     ///< Dry Gain at its minimum: no dry signal
constexpr int LookaheadMaxCount { 6 };
constexpr double LookaheadMaxMs[LookaheadMaxCount] { 0.0, 1.0, 2.0, 5.0, 10.0, 20.0 };

namespace Param
{
    enum Global : int
    {
        Style, Threshold, Ratio, Knee, Range, Attack, Release, AutoRelease, Lookahead, Hold,
        Character, Drive, CharacterPost, WetGain, AutoGain, WetBalance, DryGain,
        AutoThreshold, ScInput, ScLevel, ScAudition, StereoLink, LinkMode,
        InputGain, OutputGain, LookaheadMax, Oversampling, Bypass,
        Globals
    };

    /// The side chain EQ's bands: AudioBox EQ's band parameters (EQ::Param::PerBand).
    constexpr int Count { Globals + ScBands * EQ::Param::BandParams };
    constexpr int Of(int band, int param) noexcept { return Globals + band * EQ::Param::BandParams + param; }
}

/// The description of parameter @p index (CLAP's params extension).
const EQ::ParamInfo &Info(int index) noexcept;

/// Attack and release are saved in ms; knobs move them on a logarithmic scale.
double NormFromTime(double ms, double min, double max) noexcept;
double TimeFromNorm(double norm, double min, double max) noexcept;
double NormFromRatio(double ratio) noexcept;
double RatioFromNorm(double norm) noexcept;

/// Everything the processing needs, at a moment.
struct Settings
{
    Style style { Style::Clean };
    double threshold { -18.0 }, ratio { 4.0 }, knee { 12.0 }, range { 60.0 };
    double attack { 10.0 }, release { 80.0 }, lookahead { 0.0 }, hold { 0.0 }; // ms
    bool autoRelease { false };
    Character character { Character::Off };
    double drive { 0.5 };
    bool characterPost { true };
    double wetGain { 0.0 }, wetBalance { 0.0 }, dryGain { DryOff };
    bool autoGain { false }, autoThreshold { false };
    ScInput scInput { ScInput::Internal };
    double scLevel { 0.0 };
    bool audition { false };
    double stereoLink { 1.0 }; ///< 0 … 2 (100 % … 200 % goes into mid/side)
    LinkMode linkMode { LinkMode::Mid };
    double inputGain { 0.0 }, outputGain { 0.0 };
    int lookaheadMax { 5 }, oversampling { 0 };
    bool bypass { false };
    EQ::Band scBands[ScBands];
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
    EQ::Band band(int index) const noexcept;

private:
    std::atomic<double> m_values[Param::Count];
    std::atomic<uint32_t> m_generation { 1 };
};

/**
 * The static curve: the gain change (dB, negative down, positive up) for a steady level @p levelDb at
 * the detector, with @p thresholdDb (the one in effect). What the knee display draws; a feedback
 * style's detector sees its output, but settles on the same curve.
 */
double StaticGain(const Settings &settings, double levelDb, double thresholdDb) noexcept;

/// Auto Gain's make-up (dB): an educated guess from the threshold, ratio, knee, range and attack.
double AutoGainDb(const Settings &settings) noexcept;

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

    /// Processing thread. @p inR may be @p inL and @p outR @p outL (mono). @p scL / @p scR: the
    /// external side chain (null: none).
    void process(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames) noexcept;

    /// The latency of the settings, in samples.
    int latency(int lookaheadMax, int oversampling) const noexcept;
    int latency() const noexcept;
    double sampleRate() const noexcept { return m_sampleRate; }

    /* What the user interface shows (written by the processing) */

    /// The level display's history: a point every 1/PointsPerSecond s.
    struct Point { float in, out, gain, sc; }; ///< Peaks in dB; gain: the most it changed, in dB
    static constexpr int PointsPerSecond { 120 };
    static constexpr uint32_t HistorySize { 4096 };
    Point history[HistorySize] {};
    std::atomic<uint32_t> historyWritten { 0 };

    std::atomic<float> inPeak[2] {}, outPeak[2] {}; ///< Linear, since the user interface took them
    std::atomic<float> gainNow { 0.f };             ///< dB, the most the channels change now
    std::atomic<float> levelNow { -100.f };         ///< dB at the detector (the knee display's dot)
    std::atomic<float> thresholdNow { -18.f };      ///< The threshold in effect (Auto Threshold moves it)
    std::atomic<bool> externalConnected { false };

    /// The side chain after its EQ, for the side chain panel's analyzer.
    static constexpr uint32_t ScRingSize { 16384 };
    float scRing[ScRingSize] {};
    std::atomic<uint32_t> scWritten { 0 };

private:
    struct Envelope
    {
        double gain { 0.0 }, smooth { 0.0 };  ///< dB
        double rms { 0.0 };                   ///< Mean square at the detector
        double sustain { 0.0 }, optoPeak { 0.0 }, releasePhase { 0.0 };
        int hold { 0 };
        void reset() noexcept { *this = {}; }
    };

    /// The minimum of the last n values pushed (the lookahead), without allocating.
    struct MovingMin
    {
        static constexpr int Capacity { 8192 };
        double value[Capacity];
        int64_t index[Capacity];
        int head { 0 }, tail { 0 };
        int64_t count { 0 };
        void reset() noexcept { head = tail = 0; count = 0; }
        double push(double v, int window) noexcept;
    };

    /// A biquad on both channels (the crossovers).
    struct Biquad2
    {
        V2 b0 {}, b1 {}, b2 {}, a1 {}, a2 {}, s1 {}, s2 {};
        void set(const EQ::Biquad &bq) noexcept;
        V2 run(V2 x) noexcept
        {
            const V2 y { b0 * x + s1 };
            s1 = b1 * x - a1 * y + s2;
            s2 = b2 * x - a2 * y;
            return y;
        }
        void reset() noexcept { s1 = s2 = V2 { 0.0, 0.0 }; }
    };

    /// Three bands: low, mid, high; Linkwitz-Riley 24 dB/oct, the low band all-passed to stay in phase.
    struct Crossover
    {
        Biquad2 lp1[2], hp1[2], lp2[2], hp2[2], ap[2];
        void design(double sampleRate) noexcept;
        void split(V2 x, V2 bands[3]) noexcept;
        void reset() noexcept;
    };

    /// The saturation of the Character modes (at the oversampled rate).
    struct Saturator
    {
        double rate { 48000.0 };
        V2 dc { 0.0, 0.0 }, dcIn { 0.0, 0.0 }, pre { 0.0, 0.0 }, de { 0.0, 0.0 };
        double dcCoef { 0.0 }, shelf { 0.0 };
        void prepare(double sampleRate) noexcept;
        void reset() noexcept { dc = dcIn = pre = de = V2 { 0.0, 0.0 }; }
        void process(V2 *x, int frames, Character character, double drive, double color) noexcept;
    };

    void chunk(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames) noexcept;
    void update() noexcept;
    double detect(Envelope &env, double x, double coef) const noexcept;
    double step(Envelope &env, double target, double attackCoefFeedback) noexcept;
    double targetGain(double levelDb, double thresholdDb) const noexcept;

    Params &m_params;
    double m_sampleRate { 48000.0 };
    int m_maxFrames { 0 };
    bool m_active { false };
    int m_oversamplingLatency[OversamplingCount] {};

    /* Processing thread */
    uint32_t m_generation { 0 };
    Settings m_s;
    StyleModel m_model;
    EQ::Iir m_scEq;
    EQ::Oversampler m_oversampler, m_dryOversampler; ///< The dry one only matches the wet one's phase
    int m_stages { -1 };                 ///< Oversampling stages prepared (-1: none yet)
    V2 m_lastGain { 1.0, 1.0 };          ///< The previous chunk's last gain (where interpolation starts)
    Crossover m_xoAudio, m_xoSc;
    Saturator m_saturator;

    Envelope m_env[2], m_bandEnv[3][2];
    MovingMin m_window[2], m_bandWindow[3][2];
    int m_lookahead { 0 }, m_lookaheadMax { 0 }, m_holdSamples { 0 };
    double m_attackMs { 10.0 }, m_releaseMs { 80.0 }, m_kneeDb { 12.0 };
    double m_rmsCoef { 0.0 }, m_sustainCoef { 0.0 }, m_optoCoef { 0.0 }, m_smoothCoef { 0.0 };
    double m_loudness { 0.0 }, m_loudnessCoef { 0.0 };
    double m_feedback[2] { 0.0, 0.0 }; ///< The last output's level, for feedback styles

    // Delay lines: the audio (lookahead), the gain (when the lookahead is shorter than its maximum),
    // the dry signal (everything's latency)
    static constexpr int DelaySize { 16384 };
    V2 *m_audioDelay { nullptr }, *m_dryDelay { nullptr }, *m_gainDelay { nullptr };
    int m_audioPos { 0 }, m_dryPos { 0 }, m_gainPos { 0 };

    // Per chunk
    V2 *m_x { nullptr }, *m_sc { nullptr }, *m_dry { nullptr }, *m_gain { nullptr }, *m_wet { nullptr };

    // Smoothed gains (linear)
    double m_inGain { 1.0 }, m_wetGain { 1.0 }, m_dryGain { 0.0 }, m_outGain { 1.0 }, m_scGain { 1.0 }, m_bypass { 0.0 };
    double m_balanceM { 1.0 }, m_balanceS { 1.0 };

    // The history being gathered
    Point m_point { -100.f, -100.f, 0.f, -100.f };
    int m_pointFrames { 0 };
    uint32_t m_scPos { 0 };
};

}
