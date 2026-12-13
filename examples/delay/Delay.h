/*
 * AudioBox Delay: the processing.
 *
 * A tape-style stereo delay in the manner of FabFilter Timeless 3:
 *
 *  - Two delay lines (left and right, or mid and side), free or synced to the host's tempo (with an
 *    offset), the delay time panned between the channels (up to 400 % of it on one side). Tape
 *    mode glides the read heads when the time changes (the pitch bends like a tape echo); Stretch
 *    mode crossfades between two heads, so the pitch never changes.
 *  - Feedback up to 200 % through an internal saturation, feedback pan, cross feedback, per-channel
 *    polarity, ping-pong (from the left or the right), freeze (the loop holds what it has).
 *  - Everything that shapes the repeats sits inside the loop, before the signal is written to the
 *    tape: Drive, Pitch (or after the loop: once on the wet signal), Diffuse, Lo-Fi and up to six
 *    filters (serial, parallel or per channel). Resonant low pass, high pass and band pass filters
 *    in ten styles saturate and can self-oscillate; bell, shelf and notch filters are clean.
 *  - Up to 15 more taps, each at a fraction of the delay time with its own level and pan.
 *  - Dynamics on the wet signal (gating below 0, pumping compression above), stereo width, wet
 *    level and pan, mix, input and output gain and pan, mid/side.
 *  - Modulation: two XLFOs (16-step sequences with glide, or LFOs), an envelope generator (from the
 *    input, the side chain or MIDI notes), an envelope follower, a MIDI source and an XY pad drive
 *    up to 32 slots; each slot moves one parameter (on its knob's 0 … 1 scale) by an amount.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <atomic>
#include <complex>
#include <cstdint>

namespace Delay
{

/* -------------------------------------------- Constants ------------------------------------------ */

constexpr double MinTimeMs { 5.0 }, MaxTimeMs { 2000.0 }; ///< The free delay time
constexpr double PitchMinTimeMs { 45.0 };                 ///< With Pitch on: room for its window
constexpr double MaxSeconds { 16.0 };                     ///< The longest a channel's delay can be
constexpr double MinFreq { 20.0 }, MaxFreq { 20000.0 };
constexpr double MinQ { 0.1 }, MaxQ { 18.0 };
constexpr double WetOff { -60.0 };                        ///< Wet at its minimum: silent
constexpr double FilterDb { 30.0 };                       ///< A filter's gain: ±30 dB

constexpr int MaxFilters { 6 };
constexpr int ExtraTaps { 15 }; ///< Besides the main one
constexpr int Steps { 16 };     ///< An XLFO's steps
constexpr int Slots { 32 };

enum class Shape : int { LowPass, HighPass, BandPass, Bell, LowShelf, HighShelf, Notch, Count };
constexpr int StyleCount { 10 };
constexpr int SlopeCount { 4 };
constexpr int Slopes[SlopeCount] { 12, 24, 36, 48 }; ///< dB/oct (low and high pass)
enum class Routing : int { Serial, Parallel, PerChannel, Count };
enum class ReadMode : int { Tape, Stretch };
enum class PingPong : int { Off, Left, Right };

const char *ShapeName(Shape shape) noexcept;
const char *StyleName(int style) noexcept;
const char *RoutingName(Routing routing) noexcept;
bool Resonant(Shape shape) noexcept; ///< Low pass, high pass, band pass: styles, resonance

/// The synced delay's note values, and how many beats each is.
constexpr int DivisionCount { 9 };
extern const char *const DivisionNames[DivisionCount];
extern const double DivisionBeats[DivisionCount];

/// An XLFO's cycle when synced: 16 bars … 1/64.
constexpr int LfoDivisionCount { 11 };
extern const char *const LfoDivisionNames[LfoDivisionCount];
extern const double LfoDivisionBeats[LfoDivisionCount];

enum class Curve : int { Linear, Sqr, Sqrt, Sine, Count };              ///< An XLFO's glide
enum class EgTrigger : int { Input, SideChain, Midi, Count };
enum class MidiInput : int { Velocity, PitchBend, ModWheel, Aftertouch, Controller, Count };
enum class MidiCurve : int { Linear, Exponential, Logarithmic, Square, SquareRoot, Sine, Count };

const char *CurveName(Curve curve) noexcept;
const char *EgTriggerName(EgTrigger trigger) noexcept;
const char *MidiInputName(MidiInput input) noexcept;
const char *MidiCurveName(MidiCurve curve) noexcept;

/// The modulation's outputs: what a slot's source is.
enum Source : int { Lfo1, Lfo2, Eg, Ef, Midi, PadX, PadY, Sources };
const char *SourceName(int source) noexcept;

/* ------------------------------------------- Parameters ------------------------------------------ */

namespace Param
{
    enum Global : int
    {
        Time, TimePan, Sync, Division, Offset, Read, Freeze, PingPongMode,
        Feedback, FeedbackPan, CrossFeedback, InvertL, InvertR,
        Width, Wet, WetPan, Mix,
        DriveOn, Drive, LofiOn, Lofi, DiffuseOn, Diffuse, DynamicsOn, Dynamics,
        PitchOn, Pitch, PitchMirror, PitchInLoop,
        FilterRouting, ChannelMode, AutoMute,
        InputGain, InputPan, OutputGain, OutputPan, Bypass,
        MainTapOn, MainTapLevel, MainTapPan, TapCount,
        Globals
    };

    enum PerFilter : int { FUsed, FActive, FShape, FStyle, FFreq, FGain, FQ, FSlope, FPan, FilterParams };
    enum PerTap : int { TTime, TLevel, TPan, TapParams };
    enum PerLfo : int { LSteps, LRate, LSync, LDivision, LPhase, LGlide, LCurve, LRetrigger, LStep0, LfoParams = LStep0 + Steps };
    enum PerEg : int { ETrigger, EThreshold, EDelay, EAttack, EHold, EDecay, ESustain, ERelease, ECurve, EBipolar, EgParams };
    enum PerEf : int { FfTrigger, FfAttack, FfRelease, FfGain, FfTransient, EfParams };
    enum PerMidi : int { MInput, MController, MCurve, MidiParams };
    enum PerPad : int { PX, PY, PSlider, PBipolar, PadParams };
    enum PerSlot : int { SlotSource, SlotTarget, SlotAmount, SlotParams }; ///< Source 0: none; target: parameter + 1

    constexpr int FiltersStart { Globals };
    constexpr int TapsStart { FiltersStart + MaxFilters * FilterParams };
    constexpr int LfosStart { TapsStart + ExtraTaps * TapParams };
    constexpr int EgStart { LfosStart + 2 * LfoParams };
    constexpr int EfStart { EgStart + EgParams };
    constexpr int MidiStart { EfStart + EfParams };
    constexpr int PadStart { MidiStart + MidiParams };
    constexpr int SlotsStart { PadStart + PadParams };
    constexpr int Count { SlotsStart + Slots * SlotParams };

    constexpr int OfFilter(int filter, int param) noexcept { return FiltersStart + filter * FilterParams + param; }
    constexpr int OfTap(int tap, int param) noexcept { return TapsStart + tap * TapParams + param; }
    constexpr int OfLfo(int lfo, int param) noexcept { return LfosStart + lfo * LfoParams + param; }
    constexpr int OfSlot(int slot, int param) noexcept { return SlotsStart + slot * SlotParams + param; }

    /// For filter (tap, XLFO) parameters: which one and which of its parameters (-1 otherwise).
    constexpr int FilterOf(int index) noexcept { return index >= FiltersStart && index < TapsStart ? (index - FiltersStart) / FilterParams : -1; }
    constexpr int FilterKind(int index) noexcept { return index >= FiltersStart && index < TapsStart ? (index - FiltersStart) % FilterParams : -1; }
    constexpr int TapOf(int index) noexcept { return index >= TapsStart && index < LfosStart ? (index - TapsStart) / TapParams : -1; }
    constexpr int TapKind(int index) noexcept { return index >= TapsStart && index < LfosStart ? (index - TapsStart) % TapParams : -1; }
    constexpr int LfoOf(int index) noexcept { return index >= LfosStart && index < EgStart ? (index - LfosStart) / LfoParams : -1; }
    constexpr int LfoKind(int index) noexcept { return index >= LfosStart && index < EgStart ? (index - LfosStart) % LfoParams : -1; }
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

/// Whether modulation can move it.
bool Modulatable(int index) noexcept;

/// A parameter on its knob's 0 … 1 scale (times, frequencies, Q logarithmic), and back.
double Norm(int index, double value) noexcept;
double Value(int index, double norm) noexcept;

/// Filter frequencies and XLFO rates are saved normalized.
double FreqFromNorm(double norm) noexcept;
double NormFromFreq(double hz) noexcept;
double RateFromNorm(double norm) noexcept; ///< 0.02 … 500 Hz
double NormFromRate(double hz) noexcept;

/// The parameters, shared by every thread: written by the main thread or the host's events.
class Params
{
public:
    Params() noexcept;
    double get(int index) const noexcept { return m_values[index].load(std::memory_order_relaxed); }
    void set(int index, double value) noexcept; ///< Clamped
    uint32_t generation() const noexcept { return m_generation.load(std::memory_order_acquire); }

private:
    std::atomic<double> m_values[Param::Count];
    std::atomic<uint32_t> m_generation { 1 };
};

/// An XLFO's value (-1 … 1) at @p position (0 … 1 through its steps), with its glide @p glide.
double LfoValue(const Params &params, int lfo, double position, double glide) noexcept;

/// The host's transport: the synced delay and XLFOs follow its tempo (and, playing, its position).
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

    /**
     * Processing thread. @p inR may be @p inL and @p outR @p outL (mono); the side chain (@p scL,
     * @p scR) may be null. @p transport may be null (the last one stays).
     */
    void process(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames,
                 const Transport *transport = nullptr) noexcept;
    void process(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept
    {
        process(inL, inR, nullptr, nullptr, outL, outR, frames);
    }

    /* MIDI (processing thread, between process() calls): the EG, the XLFOs' retrigger, the MIDI source */
    void noteOn(int key, double velocity) noexcept;  ///< Velocity 0 … 1
    void noteOff(int key) noexcept;
    void controller(int number, double value) noexcept; ///< 0 … 1
    void pitchBend(double value) noexcept;           ///< -1 … 1
    void pressure(double value) noexcept;            ///< 0 … 1

    int latency() const noexcept { return 0; }
    double sampleRate() const noexcept { return m_sampleRate; }

    /// A filter's response (dB) at @p hz, as drawn: its linear part (saturation aside).
    static double Response(Shape shape, int style, int slope, double freq, double q, double gainDb, double hz, double rate) noexcept;
    static std::complex<double> ResponseAt(Shape shape, int style, int slope, double freq, double q, double gainDb, double hz, double rate) noexcept;

    /// The delay a channel would have with these parameters now (seconds), for the display.
    double delaySeconds(int channel) const noexcept { return delayNow[channel].load(std::memory_order_relaxed); }

    /* What the user interface shows (written by the processing) */
    static constexpr uint32_t AnalyzerSize { 32768 };
    float wetRing[AnalyzerSize] {};
    std::atomic<uint32_t> analyzerWritten { 0 };

    /// The tape: the peak written to each channel's line every TapeBlock samples (about 2.5 ms).
    static constexpr uint32_t TapeSize { 8192 };
    float tape[2][TapeSize] {};
    std::atomic<uint32_t> tapeWritten { 0 };
    int tapeBlock { 120 };

    std::atomic<float> inPeak[2] {}, outPeak[2] {}; ///< Linear, since the user interface took them
    std::atomic<double> delayNow[2] {};              ///< Seconds
    std::atomic<float> sourceNow[Sources] {};
    std::atomic<float> lfoPosition[2] {};            ///< 0 … 1 through the sequence
    std::atomic<float> egStage { 0.f };              ///< 0 idle, 1 delay … 5 release
    std::atomic<float> triggerLevel { -120.f };      ///< The EG's trigger level (dB)
    std::atomic<float> modNorm[Param::Count];        ///< Modulated parameters on their 0 … 1 scale (-1: not modulated)
    std::atomic<bool> externalConnected { false };

    struct Impl;

private:
    void chunk(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames) noexcept;
    void control(int frames) noexcept;

    Params &m_params;
    double m_sampleRate { 48000.0 };
    bool m_active { false };
    Transport m_transport;
    Impl *m_impl { nullptr };
};

}
