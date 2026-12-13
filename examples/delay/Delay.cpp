/*
 * AudioBox Delay: the processing (see Delay.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Delay.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <vector>

namespace Delay
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr int Chunk { 16 };            ///< The control rate: modulation and smoothing every 16 samples
constexpr double WindowMs { 40.0 };    ///< The pitch shifter's window
constexpr double FadeMs { 40.0 };      ///< Stretch mode's crossfade between heads

inline double DbToGain(double db) noexcept { return std::pow(10.0, db / 20.0); }
inline double GainToDb(double g) noexcept { return g > 1e-10 ? 20.0 * std::log10(g) : -200.0; }

/// tanh's shape (a Padé fit, exactly ±1 beyond ±3): the loop's and the filters' saturation.
inline float Sat(float x) noexcept
{
    if (x > 3.f)
        return 1.f;

    if (x < -3.f)
        return -1.f;

    const float x2 { x * x };
    return x * (27.f + x2) / (27.f + 9.f * x2);
}

/// A balance: @p pan -1 keeps only the first, 1 only the second.
inline void Balance(double &a, double &b, double pan) noexcept
{
    if (pan > 0.0)
        a *= 1.0 - pan;
    else
        b *= 1.0 + pan;
}

}

/* --------------------------------------------- Names --------------------------------------------- */

const char *const DivisionNames[DivisionCount] { "1/64", "1/32", "1/16", "1/8", "1/4", "1/2", "1 bar", "2 bars", "4 bars" };
const double DivisionBeats[DivisionCount] { 1.0 / 16.0, 1.0 / 8.0, 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0 };

const char *const LfoDivisionNames[LfoDivisionCount] { "16 bars", "8 bars", "4 bars", "2 bars", "1 bar", "1/2", "1/4", "1/8", "1/16", "1/32", "1/64" };
const double LfoDivisionBeats[LfoDivisionCount] { 64.0, 32.0, 16.0, 8.0, 4.0, 2.0, 1.0, 0.5, 0.25, 0.125, 0.0625 };

const char *ShapeName(Shape shape) noexcept
{
    static const char *const names[int(Shape::Count)] { "Low Pass", "High Pass", "Band Pass", "Bell", "Low Shelf", "High Shelf", "Notch" };
    return shape >= Shape::LowPass && shape < Shape::Count ? names[int(shape)] : "";
}

bool Resonant(Shape shape) noexcept { return shape == Shape::LowPass || shape == Shape::HighPass || shape == Shape::BandPass; }

const char *RoutingName(Routing routing) noexcept
{
    static const char *const names[int(Routing::Count)] { "Serial", "Parallel", "Per Channel" };
    return routing >= Routing::Serial && routing < Routing::Count ? names[int(routing)] : "";
}

const char *CurveName(Curve curve) noexcept
{
    static const char *const names[int(Curve::Count)] { "Linear", "Sqr", "Sqrt", "Sine" };
    return curve >= Curve::Linear && curve < Curve::Count ? names[int(curve)] : "";
}

const char *EgTriggerName(EgTrigger trigger) noexcept
{
    static const char *const names[int(EgTrigger::Count)] { "Input", "Side Chain", "MIDI" };
    return trigger >= EgTrigger::Input && trigger < EgTrigger::Count ? names[int(trigger)] : "";
}

const char *MidiInputName(MidiInput input) noexcept
{
    static const char *const names[int(MidiInput::Count)] { "Velocity", "Pitch Bend", "Mod Wheel", "Aftertouch", "Controller" };
    return input >= MidiInput::Velocity && input < MidiInput::Count ? names[int(input)] : "";
}

const char *MidiCurveName(MidiCurve curve) noexcept
{
    static const char *const names[int(MidiCurve::Count)] { "Linear", "Exponential", "Logarithmic", "Square", "Square Root", "Sine" };
    return curve >= MidiCurve::Linear && curve < MidiCurve::Count ? names[int(curve)] : "";
}

const char *SourceName(int source) noexcept
{
    static const char *const names[Sources] { "XLFO 1", "XLFO 2", "EG", "EF", "MIDI", "XY X", "XY Y" };
    return source >= 0 && source < Sources ? names[source] : "";
}

/* --------------------------------------------- Styles -------------------------------------------- */

namespace
{

/// How a resonant filter's style colors it.
struct Style
{
    const char *name;
    float drive;     ///< Into the filter (and back out)
    int input;       ///< The input's shape: 0 none, 1 soft, 2 tube (asymmetric), 3 hard
    float state;     ///< The resonance's ceiling (0: linear)
    float resonance; ///< Scales Q
    bool selfOsc;    ///< Q's top end self-oscillates
};

const Style Styles[StyleCount] {
    { "Clean",   1.0f, 0, 0.0f, 1.0f, false },
    { "Classic", 1.0f, 0, 1.0f, 1.0f, true },
    { "Gentle",  0.7f, 1, 1.4f, 0.6f, false },
    { "Smooth",  1.0f, 1, 1.6f, 0.85f, true },
    { "Warm",    1.4f, 2, 1.0f, 1.0f, true },
    { "Tube",    2.0f, 2, 0.8f, 1.0f, true },
    { "Raw",     1.6f, 3, 0.7f, 1.1f, true },
    { "Crunchy", 2.5f, 3, 0.6f, 1.0f, true },
    { "Vintage", 1.2f, 1, 0.9f, 0.8f, true },
    { "Dirty",   3.2f, 3, 0.5f, 1.2f, true },
};

}

const char *StyleName(int style) noexcept { return style >= 0 && style < StyleCount ? Styles[style].name : ""; }

/* ------------------------------------------- Parameters ------------------------------------------ */

double FreqFromNorm(double norm) noexcept { return MinFreq * std::pow(MaxFreq / MinFreq, std::clamp(norm, 0.0, 1.0)); }
double NormFromFreq(double hz) noexcept { return std::clamp(std::log(std::max(hz, MinFreq) / MinFreq) / std::log(MaxFreq / MinFreq), 0.0, 1.0); }
double RateFromNorm(double norm) noexcept { return 0.02 * std::pow(25000.0, std::clamp(norm, 0.0, 1.0)); }
double NormFromRate(double hz) noexcept { return std::clamp(std::log(std::max(hz, 0.02) / 0.02) / std::log(25000.0), 0.0, 1.0); }

namespace
{

struct Table
{
    ParamInfo info[Param::Count] {};
    Table() noexcept;
};

Table::Table() noexcept
{
    using namespace Param;
    auto set = [this](int i, const char *name, const char *module, double min, double max, double def, bool stepped = false, bool hidden = false) {
        ParamInfo &p { info[i] };
        std::snprintf(p.name, sizeof(p.name), "%s", name);
        std::snprintf(p.module, sizeof(p.module), "%s", module);
        p.min = min;
        p.max = max;
        p.def = def;
        p.stepped = stepped;
        p.hidden = hidden;
    };

    set(Time, "Delay Time", "Delay", MinTimeMs, MaxTimeMs, 300.0);
    set(TimePan, "Delay Time Pan", "Delay", -1.0, 1.0, 0.0);
    set(Sync, "Delay Sync", "Delay", 0.0, 1.0, 1.0, true);
    set(Division, "Delay Note", "Delay", 0.0, DivisionCount - 1, 4.0, true);
    set(Offset, "Delay Offset", "Delay", 0.5, 2.0, 1.0);
    set(Read, "Read Mode", "Delay", 0.0, 1.0, 0.0, true);
    set(Freeze, "Freeze", "Delay", 0.0, 1.0, 0.0, true);
    set(PingPongMode, "Ping Pong", "Delay", 0.0, 2.0, 0.0, true);
    set(Feedback, "Feedback", "Feedback", 0.0, 2.0, 0.4);
    set(FeedbackPan, "Feedback Pan", "Feedback", -1.0, 1.0, 0.0);
    set(CrossFeedback, "Cross Feedback", "Feedback", 0.0, 1.0, 0.0);
    set(InvertL, "Invert Left Feedback", "Feedback", 0.0, 1.0, 0.0, true);
    set(InvertR, "Invert Right Feedback", "Feedback", 0.0, 1.0, 0.0, true);
    set(Width, "Stereo Width", "Output", 0.0, 1.0, 1.0);
    set(Wet, "Wet Level", "Output", WetOff, 12.0, 0.0);
    set(WetPan, "Wet Pan", "Output", -1.0, 1.0, 0.0);
    set(Mix, "Mix", "Output", 0.0, 1.0, 0.5);
    set(DriveOn, "Drive On", "Effects", 0.0, 1.0, 1.0, true);
    set(Drive, "Drive", "Effects", 0.0, 1.0, 0.2);
    set(LofiOn, "Lo-Fi On", "Effects", 0.0, 1.0, 0.0, true);
    set(Lofi, "Lo-Fi", "Effects", 0.0, 1.0, 0.3);
    set(DiffuseOn, "Diffuse On", "Effects", 0.0, 1.0, 0.0, true);
    set(Diffuse, "Diffuse", "Effects", 0.0, 1.0, 0.3);
    set(DynamicsOn, "Dynamics On", "Effects", 0.0, 1.0, 0.0, true);
    set(Dynamics, "Dynamics", "Effects", -1.0, 1.0, 0.3);
    set(PitchOn, "Pitch On", "Effects", 0.0, 1.0, 0.0, true);
    set(Pitch, "Pitch", "Effects", -12.0, 12.0, 0.0);
    set(PitchMirror, "Pitch Mirror", "Effects", 0.0, 1.0, 0.0, true);
    set(PitchInLoop, "Pitch In Feedback", "Effects", 0.0, 1.0, 1.0, true);
    set(FilterRouting, "Filter Routing", "Filters", 0.0, double(int(Routing::Count) - 1), 0.0, true);
    set(ChannelMode, "Channel Mode", "Global", 0.0, 1.0, 0.0, true);
    set(AutoMute, "Auto Mute Self-Osc", "Global", 0.0, 1.0, 1.0, true);
    set(InputGain, "Input Gain", "Global", -36.0, 36.0, 0.0);
    set(InputPan, "Input Pan", "Global", -1.0, 1.0, 0.0);
    set(OutputGain, "Output Gain", "Global", -36.0, 36.0, 0.0);
    set(OutputPan, "Output Pan", "Global", -1.0, 1.0, 0.0);
    set(Bypass, "Bypass", "Global", 0.0, 1.0, 0.0, true);
    set(MainTapOn, "Main Tap On", "Taps", 0.0, 1.0, 1.0, true);
    set(MainTapLevel, "Main Tap Level", "Taps", 0.0, 1.0, 1.0);
    set(MainTapPan, "Main Tap Pan", "Taps", -1.0, 1.0, 0.0);
    set(TapCount, "Taps", "Taps", 0.0, ExtraTaps, 0.0, true);

    char name[48], module[24];

    for (int f = 0; f < MaxFilters; f++)
    {
        std::snprintf(module, sizeof(module), "Filter %d", f + 1);
        auto add = [&](int k, const char *what, double min, double max, double def, bool stepped = false) {
            std::snprintf(name, sizeof(name), "Filter %d %s", f + 1, what);
            set(OfFilter(f, k), name, module, min, max, def, stepped);
        };

        const bool used { f < 2 };
        add(FUsed, "Used", 0.0, 1.0, used ? 1.0 : 0.0, true);
        add(FActive, "Enabled", 0.0, 1.0, 1.0, true);
        add(FShape, "Shape", 0.0, double(int(Shape::Count) - 1), double(int(f == 0 ? Shape::HighPass : f == 1 ? Shape::LowPass : Shape::Bell)), true);
        add(FStyle, "Style", 0.0, StyleCount - 1, 1.0, true);
        add(FFreq, "Frequency", 0.0, 1.0, NormFromFreq(f == 0 ? 150.0 : f == 1 ? 6000.0 : 1000.0));
        add(FGain, "Gain", -FilterDb, FilterDb, 0.0);
        add(FQ, "Q", MinQ, MaxQ, used ? 0.7071 : 1.0);
        add(FSlope, "Slope", 0.0, SlopeCount - 1, 0.0, true);
        add(FPan, "Pan", -1.0, 1.0, 0.0);
    }

    for (int t = 0; t < ExtraTaps; t++)
    {
        std::snprintf(module, sizeof(module), "Tap %d", t + 2);
        std::snprintf(name, sizeof(name), "Tap %d Time", t + 2);
        set(OfTap(t, TTime), name, module, 0.0, 1.0, double(t + 1) / double(ExtraTaps + 1));
        std::snprintf(name, sizeof(name), "Tap %d Level", t + 2);
        set(OfTap(t, TLevel), name, module, 0.0, 1.0, 0.5);
        std::snprintf(name, sizeof(name), "Tap %d Pan", t + 2);
        set(OfTap(t, TPan), name, module, -1.0, 1.0, 0.0);
    }

    for (int l = 0; l < 2; l++)
    {
        std::snprintf(module, sizeof(module), "XLFO %d", l + 1);
        auto add = [&](int k, const char *what, double min, double max, double def, bool stepped = false) {
            std::snprintf(name, sizeof(name), "XLFO %d %s", l + 1, what);
            set(OfLfo(l, k), name, module, min, max, def, stepped);
        };

        add(LSteps, "Steps", 2.0, Steps, 2.0, true);
        add(LRate, "Rate", 0.0, 1.0, NormFromRate(l == 0 ? 1.0 : 0.25));
        add(LSync, "Sync", 0.0, 1.0, 0.0, true);
        add(LDivision, "Note", 0.0, LfoDivisionCount - 1, 4.0, true);
        add(LPhase, "Phase", 0.0, 1.0, 0.0);
        add(LGlide, "Glide", 0.0, 1.0, 1.0);
        add(LCurve, "Curve", 0.0, double(int(Curve::Count) - 1), double(int(Curve::Sine)), true);
        add(LRetrigger, "Retrigger", 0.0, 1.0, 0.0, true);

        for (int s = 0; s < Steps; s++)
        {
            char what[16];
            std::snprintf(what, sizeof(what), "Step %d", s + 1);
            add(LStep0 + s, what, -1.0, 1.0, s == 0 ? 1.0 : s == 1 ? -1.0 : 0.0);
        }
    }

    set(EgStart + ETrigger, "EG Trigger", "EG", 0.0, double(int(EgTrigger::Count) - 1), 0.0, true);
    set(EgStart + EThreshold, "EG Threshold", "EG", -60.0, 0.0, -30.0);
    set(EgStart + EDelay, "EG Delay", "EG", 0.0, 5000.0, 0.0);
    set(EgStart + EAttack, "EG Attack", "EG", 0.0, 10000.0, 10.0);
    set(EgStart + EHold, "EG Hold", "EG", 0.0, 10000.0, 0.0);
    set(EgStart + EDecay, "EG Decay", "EG", 1.0, 10000.0, 200.0);
    set(EgStart + ESustain, "EG Sustain", "EG", 0.0, 1.0, 0.5);
    set(EgStart + ERelease, "EG Release", "EG", 1.0, 10000.0, 300.0);
    set(EgStart + ECurve, "EG Curve", "EG", -1.0, 1.0, 0.0);
    set(EgStart + EBipolar, "EG Bipolar", "EG", 0.0, 1.0, 0.0, true);

    set(EfStart + FfTrigger, "EF Trigger", "EF", 0.0, 1.0, 0.0, true);
    set(EfStart + FfAttack, "EF Attack", "EF", 0.1, 1000.0, 10.0);
    set(EfStart + FfRelease, "EF Release", "EF", 1.0, 5000.0, 200.0);
    set(EfStart + FfGain, "EF Gain", "EF", -24.0, 24.0, 0.0);
    set(EfStart + FfTransient, "EF Transient", "EF", 0.0, 1.0, 0.0, true);

    set(MidiStart + MInput, "MIDI Input", "MIDI", 0.0, double(int(MidiInput::Count) - 1), double(int(MidiInput::ModWheel)), true);
    set(MidiStart + MController, "MIDI Controller", "MIDI", 0.0, 127.0, 1.0, true);
    set(MidiStart + MCurve, "MIDI Curve", "MIDI", 0.0, double(int(MidiCurve::Count) - 1), 0.0, true);

    set(PadStart + PX, "XY X", "XY", 0.0, 1.0, 0.5);
    set(PadStart + PY, "XY Y", "XY", 0.0, 1.0, 0.5);
    set(PadStart + PSlider, "XY Slider Mode", "XY", 0.0, 1.0, 0.0, true);
    set(PadStart + PBipolar, "XY Bipolar", "XY", 0.0, 1.0, 1.0, true);

    for (int s = 0; s < Slots; s++)
    {
        std::snprintf(module, sizeof(module), "Slot %d", s + 1);
        std::snprintf(name, sizeof(name), "Slot %d Source", s + 1);
        set(OfSlot(s, SlotSource), name, module, 0.0, Sources, 0.0, true);
        std::snprintf(name, sizeof(name), "Slot %d Target", s + 1);
        set(OfSlot(s, SlotTarget), name, module, 0.0, Count, 0.0, true);
        std::snprintf(name, sizeof(name), "Slot %d Amount", s + 1);
        set(OfSlot(s, SlotAmount), name, module, -1.0, 1.0, 0.0);
    }
}

const Table &Infos() noexcept
{
    static const Table table;
    return table;
}

enum class Scale { Linear, Log, Log1p, Octaves };

Scale ScaleOf(int index) noexcept
{
    using namespace Param;

    if (index == Time)
        return Scale::Log;

    if (index == Offset)
        return Scale::Octaves;

    if (FilterKind(index) == FQ)
        return Scale::Log;

    if ((index >= EgStart + EDelay && index <= EgStart + EDecay) || index == EgStart + ERelease
        || index == EfStart + FfAttack || index == EfStart + FfRelease)
        return Scale::Log1p;

    return Scale::Linear;
}

}

const ParamInfo &Info(int index) noexcept { return Infos().info[std::clamp(index, 0, Param::Count - 1)]; }

bool Modulatable(int index) noexcept
{
    using namespace Param;

    switch (index)
    {
    case Time: case TimePan: case Offset: case Freeze:
    case Feedback: case FeedbackPan: case CrossFeedback:
    case Width: case Wet: case WetPan: case Mix:
    case Drive: case Lofi: case Diffuse: case Dynamics: case Pitch:
    case InputGain: case InputPan: case OutputGain: case OutputPan:
    case MainTapLevel: case MainTapPan:
        return true;
    default:
        break;
    }

    if (const int k { FilterKind(index) }; k >= 0)
        return k == FFreq || k == FGain || k == FQ || k == FPan;

    if (TapKind(index) >= 0)
        return true;

    if (const int k { LfoKind(index) }; k >= 0)
        return k == LRate || k == LPhase || k == LGlide;

    return index == EgStart + EThreshold || index == EfStart + FfGain || index == PadStart + PX || index == PadStart + PY;
}

double Norm(int index, double value) noexcept
{
    const ParamInfo &info { Info(index) };

    switch (ScaleOf(index))
    {
    case Scale::Log: return std::clamp(std::log(std::max(value, info.min) / info.min) / std::log(info.max / info.min), 0.0, 1.0);
    case Scale::Octaves: return std::clamp((std::log2(std::max(value, info.min)) + 1.0) / 2.0, 0.0, 1.0);
    case Scale::Log1p:
        return std::clamp((std::log1p(std::max(value, info.min)) - std::log1p(info.min)) / (std::log1p(info.max) - std::log1p(info.min)), 0.0, 1.0);
    default: return info.max > info.min ? std::clamp((value - info.min) / (info.max - info.min), 0.0, 1.0) : 0.0;
    }
}

double Value(int index, double norm) noexcept
{
    const ParamInfo &info { Info(index) };
    norm = std::clamp(norm, 0.0, 1.0);

    switch (ScaleOf(index))
    {
    case Scale::Log: return info.min * std::pow(info.max / info.min, norm);
    case Scale::Octaves: return std::pow(2.0, norm * 2.0 - 1.0);
    case Scale::Log1p: return std::expm1(std::log1p(info.min) + norm * (std::log1p(info.max) - std::log1p(info.min)));
    default:
    {
        const double v { info.min + norm * (info.max - info.min) };
        return info.stepped ? std::round(v) : v;
    }
    }
}

Params::Params() noexcept
{
    for (int i = 0; i < Param::Count; i++)
        m_values[i].store(Info(i).def, std::memory_order_relaxed);
}

void Params::set(int index, double value) noexcept
{
    if (index < 0 || index >= Param::Count || !std::isfinite(value))
        return;

    const ParamInfo &info { Info(index) };
    value = std::clamp(value, info.min, info.max);

    if (info.stepped)
        value = std::round(value);

    if (m_values[index].exchange(value, std::memory_order_relaxed) != value)
        m_generation.fetch_add(1, std::memory_order_release);
}

/* ------------------------------------------ Building blocks -------------------------------------- */

namespace
{

/// A delay line read anywhere (4-point Hermite) at least 2 samples back.
struct Line
{
    std::vector<float> buf;
    int mask { 0 }, w { 0 };

    void init(int size)
    {
        int n { 1 };

        while (n < size)
            n <<= 1;

        buf.assign(size_t(n), 0.f);
        mask = n - 1;
        w = 0;
    }

    void clear() noexcept
    {
        std::fill(buf.begin(), buf.end(), 0.f);
        w = 0;
    }

    void push(float x) noexcept
    {
        buf[size_t(w)] = x;
        w = (w + 1) & mask;
    }

    float at(int delay) const noexcept { return buf[size_t((w - delay) & mask)]; }

    float read(double delay) const noexcept
    {
        delay = std::clamp(delay, 2.0, double(mask - 4));
        const int di { int(delay) };
        const float t { 1.f - float(delay - di) };
        const int i { w - di - 1 };
        const float xm1 { buf[size_t((i - 1) & mask)] }, x0 { buf[size_t(i & mask)] };
        const float x1 { buf[size_t((i + 1) & mask)] }, x2 { buf[size_t((i + 2) & mask)] };
        const float c1 { 0.5f * (x1 - xm1) };
        const float c2 { xm1 - 2.5f * x0 + 2.f * x1 - 0.5f * x2 };
        const float c3 { 0.5f * (x2 - xm1) + 1.5f * (x0 - x1) };
        return ((c3 * t + c2) * t + c1) * t + x0;
    }
};

/**
 * A pitch shifter: grains (Hann windows, half overlapped) read the input at the new speed. Each new
 * grain starts where the input best matches what the grain fading out is reading (a normalized
 * cross-correlation over ±5 ms, the way WSOLA splices), so the phases line up and tones stay pure.
 * Delays by latency() samples on average.
 */
struct Shifter
{
    struct Grain
    {
        double delay { 0.0 };
        int age { 0 };
        bool on { false };
    };

    Line line;
    std::vector<float> window;
    Grain grain[2];
    int length { 1920 }, search { 240 }, next { 0 }, which { 0 };
    double center { 1200.0 };
    bool running { false };

    void init(double rate)
    {
        length = 2 * std::max(16, int(std::lround(WindowMs / 2000.0 * rate)));
        search = std::max(4, int(std::lround(0.005 * rate)));
        center = 0.5 * length + search + 4.0;
        line.init(int(center + length + search) + 16);
        window.resize(size_t(length));

        for (int i = 0; i < length; i++)
            window[size_t(i)] = float(0.5 - 0.5 * std::cos(2.0 * Pi * i / length));

        clear();
    }

    void clear() noexcept
    {
        line.clear();
        grain[0] = grain[1] = {};
        next = which = 0;
        running = false;
    }

    /// It reads after writing: its newest sample is 1 back but heard now
    double latency() const noexcept { return center - 1.0; }

    /// A new grain on head @p h: its start, lined up with the other head's.
    void start(int h, double ratio) noexcept
    {
        const double nominal { center - (1.0 - ratio) * 0.5 * length };
        const Grain &other { grain[h ^ 1] };
        int best { 0 };

        if (other.on)
        {
            // The input both will read, from now on: compare a stretch of it
            const int from { int(std::lround(other.delay)) };
            const int base { int(std::lround(nominal)) };
            const int span { std::min(length / 4, std::min(from, base - search) - 3) };
            double bestScore { -1e30 };

            auto score = [&](int shift, int step) {
                double cross { 0.0 }, energy { 1e-12 };

                for (int j = 0; j < span; j += step)
                {
                    const float a { line.at(from - j) }, b { line.at(base + shift - j) };
                    cross += double(a) * b;
                    energy += double(b) * b;
                }

                return cross / std::sqrt(energy);
            };

            if (span > 8)
            {
                // Coarse, then around the best
                for (int shift = -search; shift <= search; shift += 4)
                    if (const double sc { score(shift, 4) }; sc > bestScore)
                    {
                        bestScore = sc;
                        best = shift;
                    }

                const int coarse { best };
                bestScore = -1e30;

                for (int shift = std::max(-search, coarse - 4); shift <= std::min(search, coarse + 4); shift++)
                    if (const double sc { score(shift, 1) }; sc > bestScore)
                    {
                        bestScore = sc;
                        best = shift;
                    }
            }
        }

        grain[h] = { nominal + best, 0, true };
    }

    float process(float x, double ratio, float blend) noexcept
    {
        line.push(x);
        const float dry { line.read(center) };

        if (blend <= 0.f)
        {
            running = false;
            return dry;
        }

        if (!running)
        {
            grain[0] = grain[1] = {};
            next = which = 0;
            running = true;
        }

        if (next <= 0)
        {
            start(which, ratio);
            which ^= 1;
            next = length / 2;
        }

        next--;
        float y { 0.f };

        for (Grain &g : grain)
        {
            if (!g.on)
                continue;

            y += window[size_t(g.age)] * line.read(g.delay);
            g.delay += 1.0 - ratio;

            if (++g.age >= length)
                g.on = false;
        }

        return dry + (y - dry) * blend;
    }
};

/// Schroeder all-passes in series: blurs, then (with feedback) a reverb-like wash.
struct Diffuser
{
    struct Stage
    {
        std::vector<float> buf;
        size_t at { 0 };
    };

    Stage stage[4];

    void init(double rate, int channel)
    {
        static const double ms[2][4] { { 3.1, 4.7, 7.3, 11.9 }, { 3.4, 5.3, 6.9, 12.7 } };

        for (int s = 0; s < 4; s++)
        {
            stage[s].buf.assign(size_t(std::max(1.0, ms[channel][s] / 1000.0 * rate)), 0.f);
            stage[s].at = 0;
        }
    }

    void clear() noexcept
    {
        for (Stage &s : stage)
        {
            std::fill(s.buf.begin(), s.buf.end(), 0.f);
            s.at = 0;
        }
    }

    float process(float x, float amount) noexcept
    {
        const float g { 0.72f * amount };
        float y { x };

        for (Stage &s : stage)
        {
            const float z { s.buf[s.at] };
            const float v { y + g * z };
            s.buf[s.at] = v;
            s.at = s.at + 1 == s.buf.size() ? 0 : s.at + 1;
            y = z - g * v;
        }

        return x + (y - x) * std::min(1.f, 2.f * amount);
    }
};

/// Lo-Fi: a lower sample rate (held samples) and fewer bits.
struct Crusher
{
    double phase { 1.0 };
    float held { 0.f };

    void clear() noexcept { phase = 1.0; held = 0.f; }

    float process(float x, double step, float levels) noexcept
    {
        phase += step;

        if (phase >= 1.0)
        {
            phase -= std::floor(phase);
            held = std::round(x * levels) / levels;
        }

        return held;
    }
};

/// A trapezoidal state variable filter's coefficients (Andrew Simper's form).
struct SvfCoefs
{
    float a1 { 1.f }, a2 { 0.f }, a3 { 0.f }, m0 { 1.f }, m1 { 0.f }, m2 { 0.f };
    double g { 0.0 }, k { 1.0 }; // For the response
};

/// A filter's stages (up to four for 48 dB/oct), designed from its parameters.
struct Design
{
    SvfCoefs stage[4];
    int stages { 1 };
};

Design MakeDesign(Shape shape, int style, int slope, double freq, double q, double gainDb, double rate, bool selfOsc) noexcept
{
    Design d;
    freq = std::clamp(freq, 5.0, 0.45 * rate);
    const double t { std::tan(Pi * freq / rate) };
    const Style &st { Styles[std::clamp(style, 0, StyleCount - 1)] };

    auto finish = [](SvfCoefs &c, double g, double k) {
        const double a1 { 1.0 / (1.0 + g * (g + k)) };
        c.a1 = float(a1);
        c.a2 = float(g * a1);
        c.a3 = float(g * g * a1);
        c.g = g;
        c.k = k;
    };

    if (Resonant(shape))
    {
        const int n { shape == Shape::BandPass ? 1 : std::clamp(slope, 0, SlopeCount - 1) + 1 };
        d.stages = n;

        for (int i = 0; i < n; i++)
        {
            const double bw { 1.0 / (2.0 * std::cos((2.0 * i + 1.0) * Pi / (4.0 * n))) };
            double k { 1.0 / bw };

            if (i == n - 1)
            {
                const double qs { std::max(0.05, (shape == Shape::BandPass ? q : bw * q / 0.70710678) * st.resonance) };
                k = 1.0 / qs;

                // Self-oscillation: the damping goes negative at the top of Q (the state's saturation holds it)
                if (selfOsc && st.selfOsc && q > 10.0)
                    k -= std::clamp((q - 10.0) / (MaxQ - 10.0), 0.0, 1.0) * (1.0 / (std::max(1.0, bw / 0.70710678) * MaxQ) + 0.02);

                if (!selfOsc || !st.selfOsc)
                    k = std::max(k, 0.01);
            }

            SvfCoefs &c { d.stage[i] };
            finish(c, t, k);

            switch (shape)
            {
            case Shape::HighPass: c.m0 = 1.f; c.m1 = float(-k); c.m2 = -1.f; break;
            case Shape::BandPass: c.m0 = 0.f; c.m1 = 1.f; c.m2 = 0.f; break;
            default: c.m0 = 0.f; c.m1 = 0.f; c.m2 = 1.f; break;
            }
        }

        return d;
    }

    const double A { std::pow(10.0, gainDb / 40.0) };
    SvfCoefs &c { d.stage[0] };

    switch (shape)
    {
    case Shape::Bell:
    {
        const double k { 1.0 / (q * A) };
        finish(c, t, k);
        c.m0 = 1.f; c.m1 = float(k * (A * A - 1.0)); c.m2 = 0.f;
        break;
    }
    case Shape::LowShelf:
    {
        const double k { 1.0 / q };
        finish(c, t / std::sqrt(A), k);
        c.m0 = 1.f; c.m1 = float(k * (A - 1.0)); c.m2 = float(A * A - 1.0);
        break;
    }
    case Shape::HighShelf:
    {
        const double k { 1.0 / q };
        finish(c, t * std::sqrt(A), k);
        c.m0 = float(A * A); c.m1 = float(k * (1.0 - A) * A); c.m2 = float(1.0 - A * A);
        break;
    }
    default: // Notch
    {
        const double k { 1.0 / q };
        finish(c, t, k);
        c.m0 = 1.f; c.m1 = float(-k); c.m2 = 0.f;
        break;
    }
    }

    return d;
}

/// One filter of the six, both channels.
struct Filter
{
    Design design[2];
    float ic1[2][4] {}, ic2[2][4] {};
    Shape shape { Shape::Bell };
    int style { 0 };
    bool resonant { false };
    float active { 0.f }; // Its enabled state, smoothed (a bypassed filter fades out)
    bool used { false };

    void clear() noexcept
    {
        std::memset(ic1, 0, sizeof(ic1));
        std::memset(ic2, 0, sizeof(ic2));
    }

    float process(int ch, float x) noexcept
    {
        const Design &d { design[ch] };
        float y { x };

        if (resonant)
        {
            const Style &st { Styles[style] };
            y *= st.drive;

            switch (st.input)
            {
            case 1: y = Sat(y); break;
            case 2: { const float s { Sat(y) }; y = s + 0.12f * s * s; break; }
            case 3: y = y / std::pow(1.f + y * y * y * y, 0.25f); break;
            default: break;
            }

            for (int s = 0; s < d.stages; s++)
            {
                const SvfCoefs &c { d.stage[s] };
                float &i1 { ic1[ch][s] }, &i2 { ic2[ch][s] };
                const float v3 { y - i2 };
                const float v1 { c.a1 * i1 + c.a2 * v3 };
                const float v2 { i2 + c.a2 * i1 + c.a3 * v3 };
                i1 = 2.f * v1 - i1;
                i2 = 2.f * v2 - i2;

                if (st.state > 0.f)
                    i1 = st.state * Sat(i1 / st.state);

                y = c.m0 * y + c.m1 * v1 + c.m2 * v2;
            }

            y /= st.drive;
        }
        else
        {
            const SvfCoefs &c { d.stage[0] };
            float &i1 { ic1[ch][0] }, &i2 { ic2[ch][0] };
            const float v3 { y - i2 };
            const float v1 { c.a1 * i1 + c.a2 * v3 };
            const float v2 { i2 + c.a2 * i1 + c.a3 * v3 };
            i1 = 2.f * v1 - i1;
            i2 = 2.f * v2 - i2;
            y = c.m0 * y + c.m1 * v1 + c.m2 * v2;
        }

        return y;
    }
};

/// A value smoothed at the control rate and ramped across each chunk.
struct Smooth
{
    double prev { 0.0 }, now { 0.0 };

    void set(double v) noexcept { prev = now = v; }
    void go(double target, double a) noexcept
    {
        prev = now;
        now += (target - now) * a;

        if (a >= 1.0) // A jump (after a reset): no ramp from the old value
            prev = now;
    }
    float at(float t) const noexcept { return float(prev + (now - prev) * t); }
};

/// An envelope segment's shape: @p curve 0 is linear, above bends it fast-then-slow, below slow-then-fast.
double Bend(double s, double curve) noexcept
{
    s = std::clamp(s, 0.0, 1.0);
    return curve >= 0.0 ? 1.0 - std::pow(1.0 - s, 1.0 + 3.0 * curve) : std::pow(s, 1.0 - 3.0 * curve);
}

double MidiShape(MidiCurve curve, double v) noexcept
{
    const double sign { v < 0.0 ? -1.0 : 1.0 };
    const double a { std::clamp(std::abs(v), 0.0, 1.0) };
    double y;

    switch (curve)
    {
    case MidiCurve::Exponential: y = (std::exp(3.0 * a) - 1.0) / (std::exp(3.0) - 1.0); break;
    case MidiCurve::Logarithmic: y = std::log1p((std::exp(3.0) - 1.0) * a) / 3.0; break;
    case MidiCurve::Square: y = a * a; break;
    case MidiCurve::SquareRoot: y = std::sqrt(a); break;
    case MidiCurve::Sine: y = 0.5 - 0.5 * std::cos(Pi * a); break;
    default: y = a; break;
    }

    return sign * y;
}

}

double LfoValue(const Params &p, int l, double position, double glide) noexcept
{
    using namespace Param;
    const int steps { std::clamp(int(p.get(OfLfo(l, LSteps))), 2, Steps) };
    const double x { std::clamp(position - std::floor(position), 0.0, 1.0) * steps };
    const int i { std::min(int(x), steps - 1) };
    const double u { x - i };
    const double from { p.get(OfLfo(l, LStep0 + (i + steps - 1) % steps)) }, to { p.get(OfLfo(l, LStep0 + i)) };
    double s { glide <= 1e-6 ? 1.0 : std::clamp(u / glide, 0.0, 1.0) };

    switch (Curve(int(p.get(OfLfo(l, LCurve)))))
    {
    case Curve::Sqr: s = s * s; break;
    case Curve::Sqrt: s = std::sqrt(s); break;
    case Curve::Sine: s = 0.5 - 0.5 * std::cos(Pi * s); break;
    default: break;
    }

    return from + (to - from) * s;
}

/* --------------------------------------------- Engine -------------------------------------------- */

struct Engine::Impl
{
    Line line[2];
    Shifter shifter[2];
    Diffuser diffuser[2];
    Crusher crusher[2];
    Filter filter[MaxFilters];

    /* The heads (samples, before the pitch shifter's compensation) */
    double target[2] {}, targetPrev[2] {};
    double tapeHead[2] {};
    double headA[2] {}, headB[2] {}, fade[2] {};
    bool fading[2] {};
    double comp { 0.0 };
    bool pitchActive { false };
    bool first { true };

    Smooth feedback, feedbackPan, cross, invertL, invertR, width, wet, wetPan, mix;
    Smooth drive, lofi, diffuse, pitchBlend, pingPong;
    Smooth inGain, inPan, outGain, outPan, mainLevel, mainPan, freeze, bypass, dynGain;
    Smooth tapTime[ExtraTaps], tapLevel[ExtraTaps], tapPan[ExtraTaps];
    int tapCount { 0 };
    bool mainOn { true };
    int pingSide { 0 };
    bool midSide { false };
    bool stretch { false };
    bool pitchInLoop { true };
    double ratio[2] { 1.0, 1.0 };
    double lofiStep { 1.0 };
    float drivePre { 0.5f }, drivePost { 2.f }, driveIn { 1.f };
    float lofiLevels { 32768.f };
    Routing routing { Routing::Serial };

    /* The wet signal's dynamics */
    double dynEnv { 0.0 }, dynAttack { 0.0 }, dynRelease { 0.0 };

    /* A DC blocker in the loop */
    double dcX[2] {}, dcY[2] {}, dcR { 0.9995 };

    /* Modulation */
    double sourceValue[Sources] {};
    double lfoPhase[2] {};
    double modSum[Param::Count] {};
    bool modTouched[Param::Count] {};
    std::vector<int> touched;

    struct
    {
        int stage { 0 };
        double level { 0.0 }, t { 0.0 }, from { 0.0 };
        bool gate { false }, released { false };
    } eg;

    double efEnv[2] { -120.0, -120.0 };
    double chunkIn { 0.0 }, chunkSc { 0.0 };
    int notesHeld { 0 };
    bool noteTriggered { false };
    double velocity { 0.0 }, bend { 0.0 }, pressure { 0.0 };
    double cc[128] {};
    double midiSmoothed { 0.0 };

    /* Self-oscillation's auto mute */
    double silentFor { 0.0 };
    bool muted { false };

    /* What the user interface reads */
    uint32_t analyzerPos { 0 };
    int tapeCount { 0 };
    float tapePeak[2] {};
    uint32_t tapePos { 0 };
};

Engine::Engine(Params &params) : m_params(params), m_impl(new Impl)
{
    for (auto &m : modNorm)
        m.store(-1.f, std::memory_order_relaxed);

    m_impl->cc[1] = 0.0;
}

Engine::~Engine()
{
    delete m_impl;
}

void Engine::activate(double sampleRate, int)
{
    Impl &d { *m_impl };
    m_sampleRate = sampleRate;

    for (int c = 0; c < 2; c++)
    {
        d.shifter[c].init(sampleRate);
        d.line[c].init(int(MaxSeconds * sampleRate) + 64);
        d.diffuser[c].init(sampleRate, c);
    }

    tapeBlock = std::max(1, int(std::lround(sampleRate / 400.0)));
    d.dcR = std::exp(-2.0 * Pi * 5.0 / sampleRate);
    d.dynAttack = std::exp(-1.0 / (0.002 * sampleRate));
    d.dynRelease = std::exp(-1.0 / (0.12 * sampleRate));
    m_active = true;
    reset();
}

void Engine::deactivate()
{
    m_active = false;
}

void Engine::reset() noexcept
{
    Impl &d { *m_impl };

    for (int c = 0; c < 2; c++)
    {
        d.line[c].clear();
        d.shifter[c].clear();
        d.diffuser[c].clear();
        d.crusher[c].clear();
        d.dcX[c] = d.dcY[c] = 0.0;
        d.efEnv[c] = -120.0;
        d.fading[c] = false;
    }

    for (Filter &f : d.filter)
        f.clear();

    d.dynEnv = 0.0;
    d.eg = {};
    d.first = true;
    d.silentFor = 0.0;
    d.analyzerPos = 0;
    d.tapeCount = 0;
    d.tapePeak[0] = d.tapePeak[1] = 0.f;
}

double Engine::Response(Shape shape, int style, int slope, double freq, double q, double gainDb, double hz, double rate) noexcept
{
    return GainToDb(std::abs(ResponseAt(shape, style, slope, freq, q, gainDb, hz, rate)));
}

std::complex<double> Engine::ResponseAt(Shape shape, int style, int slope, double freq, double q, double gainDb, double hz, double rate) noexcept
{
    const Design d { MakeDesign(shape, style, slope, freq, q, gainDb, rate, false) };
    const double w { std::tan(Pi * std::min(hz, 0.4999 * rate) / rate) };
    std::complex<double> h { 1.0, 0.0 };

    for (int s = 0; s < d.stages; s++)
    {
        const SvfCoefs &c { d.stage[s] };
        const std::complex<double> sj { 0.0, w / c.g };
        const std::complex<double> den { sj * sj + c.k * sj + 1.0 };
        h *= double(c.m0) + (double(c.m1) * sj + double(c.m2)) / den;
    }

    return h;
}

/* ----------------------------------------------- MIDI -------------------------------------------- */

void Engine::noteOn(int, double velocity) noexcept
{
    Impl &d { *m_impl };
    d.notesHeld++;
    d.noteTriggered = true;
    d.velocity = std::clamp(velocity, 0.0, 1.0);
}

void Engine::noteOff(int) noexcept
{
    Impl &d { *m_impl };
    d.notesHeld = std::max(0, d.notesHeld - 1);
}

void Engine::controller(int number, double value) noexcept
{
    if (number >= 0 && number < 128)
        m_impl->cc[number] = std::clamp(value, 0.0, 1.0);
}

void Engine::pitchBend(double value) noexcept { m_impl->bend = std::clamp(value, -1.0, 1.0); }
void Engine::pressure(double value) noexcept { m_impl->pressure = std::clamp(value, 0.0, 1.0); }

/* --------------------------------------------- Process ------------------------------------------- */

void Engine::process(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames,
                     const Transport *transport) noexcept
{
    if (transport)
        m_transport = *transport;

    externalConnected.store(scL != nullptr, std::memory_order_relaxed);

    for (int done = 0; done < frames; )
    {
        const int n { std::min(Chunk, frames - done) };
        chunk(inL + done, inR + done, scL ? scL + done : nullptr, scR ? scR + done : nullptr, outL + done, outR + done, n);
        done += n;

        if (m_transport.playing)
            m_transport.beats += m_transport.tempo / 60.0 * n / m_sampleRate;
    }
}

/// Once per chunk: the modulation sources and slots, and the processing's targets.
void Engine::control(int frames) noexcept
{
    Impl &d { *m_impl };
    const Params &p { m_params };
    const double rate { m_sampleRate }, dt { frames / rate };
    const double tempo { std::max(m_transport.tempo, 1.0) };
    using namespace Param;

    /* XLFOs */
    for (int l = 0; l < 2; l++)
    {
        const bool sync { p.get(OfLfo(l, LSync)) > 0.5 }, retrigger { p.get(OfLfo(l, LRetrigger)) > 0.5 };
        const double beats { LfoDivisionBeats[std::clamp(int(p.get(OfLfo(l, LDivision))), 0, LfoDivisionCount - 1)] };
        double &phase { d.lfoPhase[l] };

        if (retrigger && d.noteTriggered)
            phase = 0.0;

        // The rate is a modulation target: the previous chunk's modulation moves it
        const double rateNorm { d.modTouched[OfLfo(l, LRate)] ? Norm(OfLfo(l, LRate), p.get(OfLfo(l, LRate))) + d.modSum[OfLfo(l, LRate)]
                                                              : p.get(OfLfo(l, LRate)) };

        if (sync && m_transport.playing && !retrigger)
            phase = m_transport.beats / beats;
        else if (sync)
            phase += tempo / 60.0 / beats * dt;
        else
            phase += RateFromNorm(rateNorm) * dt;

        if (phase > 1e6 || phase < 0.0)
            phase -= std::floor(phase);

        auto modded = [&](int k) {
            const int i { OfLfo(l, k) };
            return d.modTouched[i] ? Value(i, Norm(i, p.get(i)) + d.modSum[i]) : p.get(i);
        };

        const double at { phase + modded(LPhase) };
        const double pos { at - std::floor(at) };
        d.sourceValue[Lfo1 + l] = LfoValue(p, l, pos, modded(LGlide));
        lfoPosition[l].store(float(pos), std::memory_order_relaxed);
    }

    /* The envelope generator */
    {
        const EgTrigger trigger { EgTrigger(int(p.get(EgStart + ETrigger))) };
        const double threshold { d.modTouched[EgStart + EThreshold] ? Value(EgStart + EThreshold, Norm(EgStart + EThreshold, p.get(EgStart + EThreshold)) + d.modSum[EgStart + EThreshold])
                                                                     : p.get(EgStart + EThreshold) };
        auto &eg { d.eg };
        bool trig { false }, gate { eg.gate };

        if (trigger == EgTrigger::Midi)
        {
            trig = d.noteTriggered;
            gate = d.notesHeld > 0;
            triggerLevel.store(gate ? 0.f : -120.f, std::memory_order_relaxed);
        }
        else
        {
            const double level { GainToDb(trigger == EgTrigger::SideChain ? d.chunkSc : d.chunkIn) };
            triggerLevel.store(float(level), std::memory_order_relaxed);

            if (!eg.gate && level > threshold)
            {
                gate = true;
                trig = true;
            }
            else if (eg.gate && level < threshold - 3.0)
                gate = false;
        }

        const double delay { p.get(EgStart + EDelay) / 1000.0 }, attack { p.get(EgStart + EAttack) / 1000.0 };
        const double hold { p.get(EgStart + EHold) / 1000.0 }, decay { p.get(EgStart + EDecay) / 1000.0 };
        const double sustain { p.get(EgStart + ESustain) }, release { p.get(EgStart + ERelease) / 1000.0 };
        const double curve { p.get(EgStart + ECurve) };

        if (trig)
        {
            eg.stage = delay > 0.0 ? 1 : 2;
            eg.t = 0.0;
            eg.from = eg.level;
            eg.released = false;
        }

        if (eg.gate && !gate)
        {
            eg.released = true;

            if (eg.stage == 4)
            {
                eg.stage = 5;
                eg.from = eg.level;
                eg.t = 0.0;
            }
        }

        eg.gate = gate;
        eg.t += dt;

        switch (eg.stage)
        {
        case 1:
            if (eg.t >= delay)
            {
                eg.stage = 2;
                eg.t = 0.0;
                eg.from = eg.level;
            }
            break;
        case 2:
        {
            const double s { attack > 0.0 ? eg.t / attack : 1.0 };
            eg.level = eg.from + (1.0 - eg.from) * Bend(s, curve);

            if (s >= 1.0)
            {
                eg.stage = 3;
                eg.t = 0.0;
            }
            break;
        }
        case 3:
            eg.level = 1.0;

            if (eg.t >= hold)
            {
                eg.stage = eg.released ? 5 : 4;
                eg.from = 1.0;
                eg.t = 0.0;
            }
            break;
        case 4:
            eg.level = 1.0 + (sustain - 1.0) * Bend(eg.t / std::max(decay, 1e-4), curve);
            break;
        case 5:
        {
            const double s { eg.t / std::max(release, 1e-4) };
            eg.level = eg.from * (1.0 - Bend(s, curve));

            if (s >= 1.0)
            {
                eg.stage = 0;
                eg.level = 0.0;
            }
            break;
        }
        default:
            eg.level = 0.0;
            break;
        }

        d.sourceValue[Eg] = p.get(EgStart + EBipolar) > 0.5 ? eg.level - sustain : eg.level;
        egStage.store(float(eg.stage), std::memory_order_relaxed);
    }

    /* The envelope follower */
    {
        const double level { GainToDb(p.get(EfStart + FfTrigger) > 0.5 ? d.chunkSc : d.chunkIn) };
        const double attack { p.get(EfStart + FfAttack) / 1000.0 }, release { p.get(EfStart + FfRelease) / 1000.0 };
        const double gain { d.modTouched[EfStart + FfGain] ? Value(EfStart + FfGain, Norm(EfStart + FfGain, p.get(EfStart + FfGain)) + d.modSum[EfStart + FfGain])
                                                           : p.get(EfStart + FfGain) };
        auto follow = [&](double &e, double a, double r) {
            const double coef { std::exp(-dt / std::max(level > e ? a : r, 1e-5)) };
            e = std::max(level + (e - level) * coef, -120.0);
        };

        if (p.get(EfStart + FfTransient) > 0.5)
        {
            follow(d.efEnv[0], attack, 0.03);
            follow(d.efEnv[1], 0.05, release);
            d.sourceValue[Ef] = std::clamp((d.efEnv[0] - d.efEnv[1] + gain) / 18.0, 0.0, 1.0);
        }
        else
        {
            follow(d.efEnv[0], attack, release);
            d.sourceValue[Ef] = std::clamp((d.efEnv[0] + gain + 48.0) / 48.0, 0.0, 1.0);
        }
    }

    /* The MIDI source */
    {
        double raw;

        switch (MidiInput(int(p.get(MidiStart + MInput))))
        {
        case MidiInput::Velocity: raw = d.velocity; break;
        case MidiInput::PitchBend: raw = d.bend; break;
        case MidiInput::Aftertouch: raw = d.pressure; break;
        case MidiInput::Controller: raw = d.cc[std::clamp(int(p.get(MidiStart + MController)), 0, 127)]; break;
        default: raw = d.cc[1]; break;
        }

        const double shaped { MidiShape(MidiCurve(int(p.get(MidiStart + MCurve))), raw) };
        d.midiSmoothed += (shaped - d.midiSmoothed) * (1.0 - std::exp(-dt / 0.01));
        d.sourceValue[Midi] = d.midiSmoothed;
    }

    /* The XY pad */
    {
        const bool bipolar { p.get(PadStart + PBipolar) > 0.5 };
        const double x { p.get(PadStart + PX) }, y { p.get(PadStart + PY) };
        d.sourceValue[PadX] = bipolar ? 2.0 * x - 1.0 : x;
        d.sourceValue[PadY] = bipolar ? 2.0 * y - 1.0 : y;
    }

    d.noteTriggered = false;

    for (int s = 0; s < Sources; s++)
        sourceNow[s].store(float(d.sourceValue[s]), std::memory_order_relaxed);

    /* Slots */
    for (int i : d.touched)
    {
        d.modSum[i] = 0.0;
        d.modTouched[i] = false;
    }

    std::vector<int> previous;
    previous.swap(d.touched);
    d.touched.clear();

    for (int s = 0; s < Slots; s++)
    {
        const int source { int(p.get(OfSlot(s, SlotSource))) - 1 };
        const int target { int(p.get(OfSlot(s, SlotTarget))) - 1 };

        if (source < 0 || source >= Sources || target < 0 || target >= Count || !Modulatable(target))
            continue;

        d.modSum[target] += p.get(OfSlot(s, SlotAmount)) * d.sourceValue[source];

        if (!d.modTouched[target])
        {
            d.modTouched[target] = true;
            d.touched.push_back(target);
        }
    }

    auto mod = [&](int index) {
        const double base { p.get(index) };
        return d.modTouched[index] ? Value(index, Norm(index, base) + d.modSum[index]) : base;
    };

    for (int i : previous)
        if (!d.modTouched[i])
            modNorm[i].store(-1.f, std::memory_order_relaxed);

    for (int i : d.touched)
        modNorm[i].store(float(Norm(i, mod(i))), std::memory_order_relaxed);

    /* Smoothing */
    const double a { d.first ? 1.0 : 1.0 - std::exp(-dt / 0.015) };
    auto on = [&](int index) { return p.get(index) > 0.5 ? 1.0 : 0.0; };

    if (d.first)
        d.dynGain.set(1.0);

    d.feedback.go(mod(Feedback), a);
    d.feedbackPan.go(mod(FeedbackPan), a);
    d.cross.go(mod(CrossFeedback), a);
    d.invertL.go(on(InvertL) > 0.5 ? -1.0 : 1.0, a);
    d.invertR.go(on(InvertR) > 0.5 ? -1.0 : 1.0, a);
    d.width.go(mod(Width), a);
    d.wet.go(mod(Wet) <= WetOff + 1e-6 ? 0.0 : DbToGain(mod(Wet)), a);
    d.wetPan.go(mod(WetPan), a);
    d.mix.go(mod(Mix), a);
    d.drive.go(on(DriveOn) * mod(Drive), a);
    d.lofi.go(on(LofiOn) * mod(Lofi), a);
    d.diffuse.go(on(DiffuseOn) * mod(Diffuse), a);
    d.inGain.go(DbToGain(mod(InputGain)), a);
    d.inPan.go(mod(InputPan), a);
    d.outGain.go(DbToGain(mod(OutputGain)), a);
    d.outPan.go(mod(OutputPan), a);
    d.mainLevel.go(on(MainTapOn) * mod(MainTapLevel), a);
    d.mainPan.go(mod(MainTapPan), a);
    d.freeze.go(mod(Freeze) > 0.5 ? 1.0 : 0.0, d.first ? 1.0 : 1.0 - std::exp(-dt / 0.008));
    d.bypass.go(on(Bypass), d.first ? 1.0 : 1.0 - std::exp(-dt / 0.006));

    const int ping { std::clamp(int(p.get(PingPongMode)), 0, 2) };

    if (ping)
        d.pingSide = ping == 2 ? 1 : 0;

    d.pingPong.go(ping ? 1.0 : 0.0, a);
    d.midSide = p.get(ChannelMode) > 0.5;
    d.stretch = p.get(Read) > 0.5;
    d.routing = Routing(std::clamp(int(p.get(FilterRouting)), 0, int(Routing::Count) - 1));
    d.tapCount = std::clamp(int(p.get(TapCount)), 0, ExtraTaps);
    d.mainOn = p.get(MainTapOn) > 0.5;

    for (int t = 0; t < ExtraTaps; t++)
    {
        d.tapTime[t].go(mod(OfTap(t, TTime)), a);
        d.tapLevel[t].go(t < d.tapCount ? mod(OfTap(t, TLevel)) : 0.0, a);
        d.tapPan[t].go(mod(OfTap(t, TPan)), a);
    }

    /* Pitch: it delays by half its window, which the heads take back */
    const bool pitchOn { p.get(PitchOn) > 0.5 };
    d.pitchBlend.go(pitchOn ? std::clamp(std::abs(mod(Pitch)) / 0.1, 0.0, 1.0) : 0.0, a);

    if (pitchOn && !d.pitchActive)
    {
        d.pitchActive = true;

        for (int c = 0; c < 2; c++)
            d.shifter[c].clear();
    }
    else if (!pitchOn && d.pitchActive && d.pitchBlend.now < 1e-3)
        d.pitchActive = false;

    d.pitchInLoop = p.get(PitchInLoop) > 0.5;
    d.comp = d.pitchActive ? d.shifter[0].latency() : 0.0;
    const double semitones { mod(Pitch) };
    d.ratio[0] = std::pow(2.0, semitones / 12.0);
    d.ratio[1] = p.get(PitchMirror) > 0.5 ? 1.0 / d.ratio[0] : d.ratio[0];

    /* Drive: the input up to 18 dB hotter, the loop's saturation (unity for small signals, so the loop's
       gain stays the feedback's) from +6 dBFS down to -6 dBFS */
    d.driveIn = float(DbToGain(18.0 * d.drive.now));
    d.drivePre = float(0.5 * DbToGain(12.0 * d.drive.now));
    d.drivePost = 1.f / d.drivePre;

    /* Lo-Fi: down to 1.5 kHz and 4 bits */
    {
        const double amount { d.lofi.now };
        d.lofiStep = std::pow(1500.0 / rate, amount);
        d.lofiLevels = float(std::pow(2.0, 15.0 - 11.0 * amount));
    }

    /* The delay times */
    {
        double base;

        if (p.get(Sync) > 0.5)
            base = DivisionBeats[std::clamp(int(p.get(Division)), 0, DivisionCount - 1)] * 60.0 / tempo * mod(Offset);
        else
            base = mod(Time) / 1000.0;

        const double pan { mod(TimePan) };
        const double factor[2] { 1.0 + 3.0 * std::max(0.0, -pan), 1.0 + 3.0 * std::max(0.0, pan) };
        const double minimum { (d.pitchActive ? PitchMinTimeMs : MinTimeMs) / 1000.0 };

        for (int c = 0; c < 2; c++)
        {
            const double seconds { std::clamp(base * factor[c], minimum, MaxSeconds) };
            delayNow[c].store(seconds, std::memory_order_relaxed);
            d.targetPrev[c] = d.target[c];
            d.target[c] = seconds * rate - d.comp;

            if (d.first)
            {
                d.targetPrev[c] = d.target[c];
                d.tapeHead[c] = d.headA[c] = d.headB[c] = d.target[c];
                d.fading[c] = false;
            }
        }
    }

    /* Dynamics: gating below 0, pumping compression above (from the wet signal's level) */
    {
        const double amount { p.get(DynamicsOn) > 0.5 ? mod(Dynamics) : 0.0 };
        const double env { GainToDb(d.dynEnv) };
        double gainDb { 0.0 };

        if (amount > 0.0)
        {
            const double threshold { -8.0 - 28.0 * amount }, ratio { 1.0 + 19.0 * amount };

            if (env > threshold)
                gainDb = -(env - threshold) * (1.0 - 1.0 / ratio);

            gainDb += -threshold * (1.0 - 1.0 / ratio) * 0.35;
        }
        else if (amount < 0.0)
        {
            const double b { -amount }, threshold { -55.0 + 35.0 * b }, ratio { 1.0 + 9.0 * b };

            if (env < threshold)
                gainDb = std::max((env - threshold) * (ratio - 1.0), -80.0);
        }

        d.dynGain.go(DbToGain(gainDb), d.first ? 1.0 : 1.0 - std::exp(-dt / (gainDb < GainToDb(d.dynGain.now) ? 0.002 : 0.04)));
    }

    /* Self-oscillation's auto mute: a silent input for 300 ms */
    if (p.get(AutoMute) > 0.5)
    {
        d.silentFor = d.chunkIn < 3e-5 ? d.silentFor + dt : 0.0;
        d.muted = d.silentFor > 0.3;
    }
    else
        d.muted = false;

    /* Filters */
    for (int f = 0; f < MaxFilters; f++)
    {
        Filter &filter { d.filter[f] };
        const bool used { p.get(OfFilter(f, FUsed)) > 0.5 };
        const bool active { used && p.get(OfFilter(f, FActive)) > 0.5 };
        const Shape shape { Shape(std::clamp(int(p.get(OfFilter(f, FShape))), 0, int(Shape::Count) - 1)) };
        const int style { std::clamp(int(p.get(OfFilter(f, FStyle))), 0, StyleCount - 1) };

        if (!filter.used && used)
            filter.clear();

        if (shape != filter.shape || style != filter.style)
            filter.clear();

        filter.used = used;
        filter.shape = shape;
        filter.style = style;
        filter.resonant = Resonant(shape);
        filter.active = float(d.first ? (active ? 1.0 : 0.0) : filter.active + ((active ? 1.0 : 0.0) - filter.active) * a);

        if (!used)
            continue;

        const double freq { FreqFromNorm(mod(OfFilter(f, FFreq))) }, pan { mod(OfFilter(f, FPan)) };
        const double q { mod(OfFilter(f, FQ)) }, gain { mod(OfFilter(f, FGain)) };
        const int slope { std::clamp(int(p.get(OfFilter(f, FSlope))), 0, SlopeCount - 1) };

        for (int c = 0; c < 2; c++)
            filter.design[c] = MakeDesign(shape, style, slope, freq * std::pow(2.0, c == 0 ? -pan : pan), q, gain, rate, !d.muted);
    }

    d.first = false;
}

void Engine::chunk(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int n) noexcept
{
    Impl &d { *m_impl };

    if (!m_active)
    {
        for (int i = 0; i < n; i++)
        {
            outL[i] = inL[i];
            outR[i] = inR[i];
        }

        return;
    }

    // The input's (and the side chain's) peaks, for the EG and the EF
    {
        float peak { 0.f }, sc { 0.f };

        for (int i = 0; i < n; i++)
        {
            peak = std::max(peak, std::max(std::abs(inL[i]), std::abs(inR[i])));

            if (scL)
                sc = std::max(sc, std::max(std::abs(scL[i]), std::abs(scR[i])));
        }

        d.chunkIn = peak;
        d.chunkSc = sc;
    }

    control(n);

    const double rate { m_sampleRate };
    const double tapeCoef { 1.0 - std::exp(-1.0 / (0.03 * rate)) };
    const double fadeStep { 1.0 / (FadeMs / 1000.0 * rate) };
    const double maxHead { MaxSeconds * rate };
    float inPk[2] {}, outPk[2] {};
    const bool anyFilter { [&] { for (const Filter &f : d.filter) if (f.used) return true; return false; }() };

    for (int i = 0; i < n; i++)
    {
        const float t { float(i + 1) / float(n) };

        /* The input: its gain and pan, then the loop's input (mid/side, width, ping-pong) */
        double dryL { inL[i] * d.inGain.at(t) }, dryR { inR[i] * d.inGain.at(t) };
        const double inPan { d.inPan.at(t) };

        if (d.midSide)
        {
            double m { 0.5 * (dryL + dryR) }, s { 0.5 * (dryL - dryR) };
            Balance(m, s, inPan);
            dryL = m + s;
            dryR = m - s;
        }
        else
            Balance(dryL, dryR, inPan);

        const double width { d.width.at(t) };
        const double inWidth { std::clamp(2.0 * width - 1.0, 0.0, 1.0) }, outWidth { std::clamp(2.0 * width, 0.0, 1.0) };
        double xl, xr;

        {
            const double m { 0.5 * (dryL + dryR) }, s { 0.5 * (dryL - dryR) * inWidth };

            if (d.midSide)
            {
                xl = m;
                xr = s;
            }
            else
            {
                xl = m + s;
                xr = m - s;
            }

            const double pp { d.pingPong.at(t) };

            if (pp > 0.0)
            {
                xl = xl * (1.0 - pp) + (d.pingSide == 0 ? m * pp : 0.0);
                xr = xr * (1.0 - pp) + (d.pingSide == 1 ? m * pp : 0.0);
            }
        }

        /* The heads */
        double weightA[2], weightB[2], dA[2], dB[2];

        for (int c = 0; c < 2; c++)
        {
            const double target { d.targetPrev[c] + (d.target[c] - d.targetPrev[c]) * t };

            if (!d.stretch)
            {
                // Tape: the head glides (the pitch bends), at most 0.75 samples per sample
                d.tapeHead[c] += std::clamp((target - d.tapeHead[c]) * tapeCoef, -0.75, 0.75);
                d.headA[c] = d.tapeHead[c];
                d.fading[c] = false;
                weightA[c] = 1.0;
                weightB[c] = 0.0;
            }
            else
            {
                // Stretch: a second head starts at the new time, crossfaded in
                if (!d.fading[c] && std::abs(target - d.headA[c]) > std::max(0.5, 1e-4 * d.headA[c]))
                {
                    d.fading[c] = true;
                    d.fade[c] = 0.0;
                    d.headB[c] = target;
                }

                if (d.fading[c])
                {
                    d.fade[c] += fadeStep;

                    if (d.fade[c] >= 1.0)
                    {
                        d.fading[c] = false;
                        d.headA[c] = d.headB[c];
                    }
                }

                const double phase { d.fading[c] ? d.fade[c] : 0.0 };
                weightB[c] = std::sin(0.5 * Pi * phase);
                weightB[c] *= weightB[c];
                weightA[c] = 1.0 - weightB[c];
                d.tapeHead[c] = d.headA[c];
            }

            dA[c] = std::clamp(d.headA[c], 2.0, maxHead);
            dB[c] = std::clamp(d.headB[c], 2.0, maxHead);
        }

        auto read = [&](int c, double fraction) {
            const double comp { d.comp };
            double y { weightA[c] * d.line[c].read(fraction * (dA[c] + comp) - comp) };

            if (weightB[c] > 0.0)
                y += weightB[c] * d.line[c].read(fraction * (dB[c] + comp) - comp);

            return y;
        };

        const double mainL { read(0, 1.0) }, mainR { read(1, 1.0) };

        /* The wet signal: the main tap and the others */
        double wetL, wetR;

        {
            double l { mainL * d.mainLevel.at(t) }, r { mainR * d.mainLevel.at(t) };
            Balance(l, r, d.mainPan.at(t));
            wetL = l;
            wetR = r;

            for (int k = 0; k < ExtraTaps; k++)
            {
                const double level { d.tapLevel[k].at(t) };

                if (level < 1e-6 && k >= d.tapCount)
                    continue;

                const double u { std::max(d.tapTime[k].at(t), 0.0f) };
                double tl { read(0, u) * level }, tr { read(1, u) * level };
                Balance(tl, tr, d.tapPan[k].at(t));
                wetL += tl;
                wetR += tr;
            }
        }

        /* Feedback */
        const double pp { d.pingPong.at(t) };
        const double cross { std::clamp(double(d.cross.at(t)) + (1.0 - d.cross.at(t)) * pp, 0.0, 1.0) };
        double fbL { (1.0 - cross) * mainL + cross * mainR }, fbR { (1.0 - cross) * mainR + cross * mainL };
        const double feedback { d.feedback.at(t) };
        fbL *= feedback * d.invertL.at(t);
        fbR *= feedback * d.invertR.at(t);
        Balance(fbL, fbR, d.feedbackPan.at(t));

        const double freeze { d.freeze.at(t) };
        const double in { (1.0 - freeze) * d.driveIn };
        float w[2] { float(xl * in + fbL), float(xr * in + fbR) };

        /* The loop: drive and the internal saturation, pitch, diffusion, lo-fi, filters */
        const float pre { d.drivePre }, post { d.drivePost };
        const float diffuse { d.diffuse.at(t) }, lofi { d.lofi.at(t) }, blend { d.pitchBlend.at(t) };

        for (int c = 0; c < 2; c++)
        {
            float y { Sat(w[c] * pre) * post };

            if (d.pitchActive && d.pitchInLoop)
                y = d.shifter[c].process(y, d.ratio[c], blend);

            if (diffuse > 1e-4f)
                y = d.diffuser[c].process(y, diffuse);

            if (lofi > 1e-4f)
            {
                const float crushed { d.crusher[c].process(y, d.lofiStep, d.lofiLevels) };
                y += (crushed - y) * std::min(1.f, lofi * 8.f);
            }

            if (anyFilter)
            {
                switch (d.routing)
                {
                case Routing::Parallel:
                {
                    // Each filter of the input, summed (switched off: it adds nothing; none on: the input)
                    float sum { 0.f }, weight { 0.f };

                    for (Filter &f : d.filter)
                        if (f.used)
                        {
                            const float filtered { f.process(c, y) };
                            sum += filtered * f.active;
                            weight += f.active;
                        }

                    y = sum + y * std::max(0.f, 1.f - weight);
                    break;
                }
                case Routing::PerChannel:
                    for (int f = c; f < MaxFilters; f += 2)
                        if (d.filter[f].used)
                            y += (d.filter[f].process(c, y) - y) * d.filter[f].active;
                    break;
                default:
                    for (Filter &f : d.filter)
                        if (f.used)
                            y += (f.process(c, y) - y) * f.active;
                    break;
                }
            }

            // No DC in the loop
            const double dc { double(y) - d.dcX[c] + d.dcR * d.dcY[c] };
            d.dcX[c] = y;
            d.dcY[c] = dc;
            y = float(dc);

            // Freeze: the loop writes back what it reads, untouched (a whole number of samples: no blur)
            if (freeze > 0.0)
            {
                const int loop { std::max(2, int(std::lround(dA[c] + d.comp))) };
                y = float(y * (1.0 - freeze) + d.line[c].at(loop) * freeze);
            }

            if (!std::isfinite(y))
                y = 0.f;

            w[c] = y;
            d.line[c].push(y);
            d.tapePeak[c] = std::max(d.tapePeak[c], std::abs(y));
        }

        if (++d.tapeCount >= tapeBlock)
        {
            const uint32_t at { d.tapePos & (TapeSize - 1) };
            tape[0][at] = d.tapePeak[0];
            tape[1][at] = d.tapePeak[1];
            d.tapePos++;
            tapeWritten.store(d.tapePos, std::memory_order_release);
            d.tapeCount = 0;
            d.tapePeak[0] = d.tapePeak[1] = 0.f;
        }

        /* The wet signal: pitch (after the loop), dynamics, width, level, pan */
        if (d.pitchActive && !d.pitchInLoop)
        {
            wetL = d.shifter[0].process(float(wetL), d.ratio[0], blend);
            wetR = d.shifter[1].process(float(wetR), d.ratio[1], blend);
        }

        {
            const double level { std::max(std::abs(wetL), std::abs(wetR)) };
            d.dynEnv = level + (d.dynEnv - level) * (level > d.dynEnv ? d.dynAttack : d.dynRelease);
            const double g { d.dynGain.at(t) };
            wetL *= g;
            wetR *= g;
        }

        {
            const double wetPan { d.wetPan.at(t) };
            double m, s;

            if (d.midSide)
            {
                m = wetL;
                s = wetR;
                Balance(m, s, wetPan);
            }
            else
            {
                Balance(wetL, wetR, wetPan);
                m = 0.5 * (wetL + wetR);
                s = 0.5 * (wetL - wetR);
            }

            s *= outWidth;
            const double gain { d.wet.at(t) };
            wetL = (m + s) * gain;
            wetR = (m - s) * gain;
        }

        d.analyzerPos++;
        wetRing[d.analyzerPos & (AnalyzerSize - 1)] = float(0.5 * (wetL + wetR));

        /* The mix, the output */
        const double mix { d.mix.at(t) };
        const double dryGain { std::min(1.0, 2.0 * (1.0 - mix)) }, wetGain { std::min(1.0, 2.0 * mix) };
        double ol { dryL * dryGain + wetL * wetGain }, orr { dryR * dryGain + wetR * wetGain };
        const double outGain { d.outGain.at(t) }, outPan { d.outPan.at(t) };
        ol *= outGain;
        orr *= outGain;

        if (d.midSide)
        {
            double m { 0.5 * (ol + orr) }, s { 0.5 * (ol - orr) };
            Balance(m, s, outPan);
            ol = m + s;
            orr = m - s;
        }
        else
            Balance(ol, orr, outPan);

        const double bypass { d.bypass.at(t) };
        const float yl { float(ol + (inL[i] - ol) * bypass) }, yr { float(orr + (inR[i] - orr) * bypass) };
        inPk[0] = std::max(inPk[0], std::abs(inL[i]));
        inPk[1] = std::max(inPk[1], std::abs(inR[i]));
        outL[i] = yl;
        outR[i] = yr;
        outPk[0] = std::max(outPk[0], std::abs(yl));
        outPk[1] = std::max(outPk[1], std::abs(yr));
    }

    analyzerWritten.store(d.analyzerPos, std::memory_order_release);

    for (int c = 0; c < 2; c++)
    {
        if (inPk[c] > inPeak[c].load(std::memory_order_relaxed))
            inPeak[c].store(inPk[c], std::memory_order_relaxed);

        if (outPk[c] > outPeak[c].load(std::memory_order_relaxed))
            outPeak[c].store(outPk[c], std::memory_order_relaxed);
    }
}

}
