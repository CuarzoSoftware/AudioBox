/*
 * AudioBox Sat: the processing (see Saturator.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Saturator.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace Sat
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr int Chunk { 32 }; // Base rate frames per control update

inline double DbToGain(double db) noexcept { return std::pow(10.0, db / 20.0); }
inline double GainToDb(double g) noexcept { return g > 1e-10 ? 20.0 * std::log10(g) : -200.0; }
inline V2 Splat(double v) noexcept { return V2 { v, v }; }
inline V2 ToMidSide(V2 x) noexcept { return V2 { (x[0] + x[1]) * 0.5, (x[0] - x[1]) * 0.5 }; }
inline V2 ToLeftRight(V2 x) noexcept { return V2 { x[0] + x[1], x[0] - x[1] }; }

/// tanh, a Padé approximant (error under 1e-6 up to |x| = 4.97, then clamped to ±1).
inline double Tanh(double x) noexcept
{
    if (x > 4.97) return 1.0;
    if (x < -4.97) return -1.0;
    const double x2 { x * x };
    return x * (135135.0 + x2 * (17325.0 + x2 * (378.0 + x2))) / (135135.0 + x2 * (62370.0 + x2 * (3150.0 + 28.0 * x2)));
}

/* --------------------------------------------- Filters ------------------------------------------- */

struct Coefs { double b0 { 1.0 }, b1 { 0.0 }, b2 { 0.0 }, a1 { 0.0 }, a2 { 0.0 }; };

/// RBJ cookbook sections (kind: 0 LP, 1 HP, 2 AP, 3 peak, 4 low shelf, 5 high shelf).
Coefs Rbj(int kind, double freq, double q, double db, double rate) noexcept
{
    freq = std::clamp(freq, 5.0, rate * 0.48);
    const double w { 2.0 * Pi * freq / rate }, c { std::cos(w) }, s { std::sin(w) }, alpha { s / (2.0 * q) };
    const double A { std::pow(10.0, db / 40.0) };
    double b0, b1, b2, a0, a1, a2;

    switch (kind)
    {
    case 0: b0 = (1.0 - c) * 0.5; b1 = 1.0 - c; b2 = b0; a0 = 1.0 + alpha; a1 = -2.0 * c; a2 = 1.0 - alpha; break;
    case 1: b0 = (1.0 + c) * 0.5; b1 = -(1.0 + c); b2 = b0; a0 = 1.0 + alpha; a1 = -2.0 * c; a2 = 1.0 - alpha; break;
    case 2: b0 = 1.0 - alpha; b1 = -2.0 * c; b2 = 1.0 + alpha; a0 = 1.0 + alpha; a1 = -2.0 * c; a2 = 1.0 - alpha; break;
    case 3: b0 = 1.0 + alpha * A; b1 = -2.0 * c; b2 = 1.0 - alpha * A; a0 = 1.0 + alpha / A; a1 = -2.0 * c; a2 = 1.0 - alpha / A; break;
    default:
    {
        const double sq { 2.0 * std::sqrt(A) * alpha };
        if (kind == 4)
        {
            b0 = A * ((A + 1.0) - (A - 1.0) * c + sq); b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * c); b2 = A * ((A + 1.0) - (A - 1.0) * c - sq);
            a0 = (A + 1.0) + (A - 1.0) * c + sq; a1 = -2.0 * ((A - 1.0) + (A + 1.0) * c); a2 = (A + 1.0) + (A - 1.0) * c - sq;
        }
        else
        {
            b0 = A * ((A + 1.0) + (A - 1.0) * c + sq); b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * c); b2 = A * ((A + 1.0) + (A - 1.0) * c - sq);
            a0 = (A + 1.0) - (A - 1.0) * c + sq; a1 = 2.0 * ((A - 1.0) - (A + 1.0) * c); a2 = (A + 1.0) - (A - 1.0) * c - sq;
        }
        break;
    }
    }

    return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

/// First order sections by the bilinear transform (kind: 0 LP, 1 HP, 2 AP): they add up exactly.
Coefs FirstOrder(int kind, double freq, double rate) noexcept
{
    freq = std::clamp(freq, 5.0, rate * 0.48);
    const double K { 1.0 / std::tan(Pi * freq / rate) }, c { (1.0 - K) / (1.0 + K) };

    switch (kind)
    {
    case 0: return { 1.0 / (1.0 + K), 1.0 / (1.0 + K), 0.0, c, 0.0 };
    case 1: return { K / (1.0 + K), -K / (1.0 + K), 0.0, c, 0.0 };
    default: return { c, 1.0, 0.0, c, 0.0 };
    }
}

/// A biquad on both lanes (transposed direct form II): changing its coefficients keeps its state.
struct Biquad2
{
    V2 b0 { 1.0, 1.0 }, b1 {}, b2 {}, a1 {}, a2 {}, s1 {}, s2 {};

    void set(const Coefs &c) noexcept
    {
        b0 = Splat(c.b0); b1 = Splat(c.b1); b2 = Splat(c.b2); a1 = Splat(c.a1); a2 = Splat(c.a2);
    }

    V2 run(V2 x) noexcept
    {
        const V2 y { b0 * x + s1 };
        s1 = b1 * x - a1 * y + s2;
        s2 = b2 * x - a2 * y;
        return y;
    }

    void reset() noexcept { s1 = s2 = V2 { 0.0, 0.0 }; }
};

/* ---------------------------------------------- Styles ------------------------------------------- */

/// What a style does around its nonlinearity (see Band::design()).
struct Model
{
    Family family;
    double driveMin, driveMax; ///< dB at Drive 0 % and 100 %
    double bias;               ///< Tube and amp asymmetry
    double k;                  ///< Tape: hysteresis; transformer: how much harder the lows saturate
    double stageDb;            ///< Amps: the second stage's gain (0: one stage)
};

const Model &ModelOf(Style style) noexcept
{
    static const Model models[] {
        { Family::Tube, -12.0, 12.0, 0.05, 0.0, 0.0 },        // Subtle Tube
        { Family::Tube, -9.0, 18.0, 0.12, 0.0, 0.0 },         // Clean Tube
        { Family::Tube, -6.0, 24.0, 0.25, 0.0, 0.0 },         // Warm Tube
        { Family::Tube, 0.0, 36.0, 0.40, 0.0, 8.0 },          // Heavy Tube
        { Family::Tape, -12.0, 12.0, 0.0, 0.15, 0.0 },        // Subtle Tape
        { Family::Tape, -9.0, 18.0, 0.0, 0.25, 0.0 },         // Clean Tape
        { Family::Tape, -6.0, 24.0, 0.0, 0.35, 0.0 },         // Warm Tape
        { Family::Tape, 0.0, 30.0, 0.0, 0.50, 0.0 },          // Worn Tape
        { Family::Saturation, -12.0, 12.0, 0.0, 0.0, 0.0 },   // Subtle Saturation
        { Family::Saturation, -6.0, 24.0, 0.0, 0.0, 0.0 },    // Gentle Saturation
        { Family::Saturation, 0.0, 36.0, 0.0, 0.0, 0.0 },     // Heavy Saturation
        { Family::Transformer, -12.0, 12.0, 0.0, 1.5, 0.0 },  // Subtle Transformer
        { Family::Transformer, -9.0, 18.0, 0.0, 2.5, 0.0 },   // Gentle Transformer
        { Family::Transformer, -6.0, 24.0, 0.08, 3.5, 0.0 },  // Warm Transformer
        { Family::Amp, -6.0, 24.0, 0.15, 0.0, 0.0 },          // Clean Amp
        { Family::Amp, 0.0, 30.0, 0.20, 0.0, 8.0 },           // Crunchy Amp
        { Family::Amp, 0.0, 36.0, 0.20, 0.0, 14.0 },          // British Amp
        { Family::Amp, 0.0, 36.0, 0.15, 0.0, 10.0 },          // American Amp
        { Family::Amp, 6.0, 42.0, 0.25, 0.0, 22.0 },          // Screaming Amp
        { Family::Amp, 3.0, 36.0, 0.20, 0.0, 18.0 },          // Smooth Lead
        { Family::FX, 0.0, 24.0, 0.0, 0.0, 0.0 },             // Smudge
        { Family::FX, 0.0, 30.0, 0.0, 0.0, 0.0 },             // Breakdown
        { Family::FX, 0.0, 24.0, 0.0, 0.0, 0.0 },             // Foldback
        { Family::FX, 0.0, 24.0, 0.0, 0.0, 0.0 },             // Rectify
        { Family::FX, 0.0, 18.0, 0.0, 0.0, 0.0 },             // Destroy
    };

    return models[std::clamp(int(style), 0, int(Style::Count) - 1)];
}

/// A tube stage: asymmetric (biased) tanh, its slope at rest kept at 1.
inline double TubeStage(double x, double bias) noexcept
{
    const double t { Tanh(bias) };
    return (Tanh(x + bias) - t) / (1.0 - t * t);
}

/// An amp's gain stage: the negative half clips later and softer (grid conduction on the other side).
inline double AmpStage(double x, double bias) noexcept
{
    auto f = [](double v) { return v > 0.0 ? Tanh(v) : Tanh(0.6 * v) / 0.6; };
    return f(x + bias) - f(bias);
}

/// The nonlinearity without its memory (the display's curve and the level compensation).
double StaticCore(Style style, double x, double amount) noexcept
{
    const Model &m { ModelOf(style) };

    switch (style)
    {
    case Style::SubtleSaturation: return x / std::sqrt(1.0 + x * x);
    case Style::GentleSaturation: return Tanh(x);
    case Style::HeavySaturation: return x / std::sqrt(std::sqrt(1.0 + x * x * x * x));
    case Style::Smudge: return Tanh(x);
    case Style::Breakdown: return Tanh(x);
    case Style::Foldback: return std::sin(x);
    case Style::Rectify: return Tanh(std::abs(x));
    case Style::Destroy:
    {
        const double q { std::pow(2.0, 12.0 - 10.0 * amount) };
        return std::clamp(std::round(x * q) / q, -1.0, 1.0);
    }
    default: break;
    }

    switch (m.family)
    {
    case Family::Tube:
        return m.stageDb > 0.0 ? TubeStage(TubeStage(x, m.bias) * DbToGain(m.stageDb), m.bias) : TubeStage(x, m.bias);
    case Family::Tape:
        return Tanh(x);
    case Family::Transformer:
        return Tanh((x * 0.5 + Tanh(m.k * x * 0.5) / m.k) * 0.9) / 0.9;
    case Family::Amp:
        return m.stageDb > 0.0 ? AmpStage(AmpStage(x, m.bias) * DbToGain(m.stageDb), m.bias) : AmpStage(x, m.bias);
    default:
        return Tanh(x);
    }
}

double DriveDb(Style style, double drive) noexcept
{
    const Model &m { ModelOf(style) };
    return m.driveMin + (m.driveMax - m.driveMin) * std::clamp(drive, 0.0, 1.0);
}

/// 1 / the level change of a -18 dBFS sine through the drive and the nonlinearity.
double Compensation(Style style, double drive) noexcept
{
    constexpr int N { 64 };
    constexpr double A { 0.125 };
    const double g { DbToGain(DriveDb(style, drive)) };
    double in { 0.0 }, out { 0.0 }, mean { 0.0 }, y[N];

    for (int i = 0; i < N; i++)
    {
        const double x { A * std::sin(2.0 * Pi * (i + 0.5) / N) };
        y[i] = StaticCore(style, g * x, drive);
        mean += y[i] / N;
        in += x * x;
    }

    // Without its DC: the output's DC blocker takes it away
    for (int i = 0; i < N; i++)
        out += (y[i] - mean) * (y[i] - mean);

    return out > 1e-12 ? std::clamp(std::sqrt(in / out), 0.01, 100.0) : 1.0;
}

} // namespace

/* ------------------------------------------- Names ----------------------------------------------- */

const char *StyleName(Style style) noexcept
{
    static const char *const names[] {
        "Subtle Tube", "Clean Tube", "Warm Tube", "Heavy Tube",
        "Subtle Tape", "Clean Tape", "Warm Tape", "Worn Tape",
        "Subtle Saturation", "Gentle Saturation", "Heavy Saturation",
        "Subtle Transformer", "Gentle Transformer", "Warm Transformer",
        "Clean Amp", "Crunchy Amp", "British Amp", "American Amp", "Screaming Amp", "Smooth Lead",
        "Smudge", "Breakdown", "Foldback", "Rectify", "Destroy" };
    return names[std::clamp(int(style), 0, int(Style::Count) - 1)];
}

const char *FamilyName(Family family) noexcept
{
    static const char *const names[] { "Tube", "Tape", "Saturation", "Transformer", "Amp", "FX" };
    return names[std::clamp(int(family), 0, int(Family::Count) - 1)];
}

Family StyleFamily(Style style) noexcept { return ModelOf(style).family; }

const char *ShapeName(Shape shape) noexcept
{
    static const char *const names[] { "Sine", "Triangle", "Saw Up", "Saw Down", "Square", "Random", "Smooth Random" };
    return names[std::clamp(int(shape), 0, int(Shape::Count) - 1)];
}

const char *const DivisionNames[DivisionCount] { "4 bars", "2 bars", "1 bar", "1/2", "1/2T", "1/4", "1/4T", "1/8", "1/8T", "1/16", "1/16T", "1/32" };
const double DivisionBeats[DivisionCount] { 16.0, 8.0, 4.0, 2.0, 4.0 / 3.0, 1.0, 2.0 / 3.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125 };

const char *SourceName(int source) noexcept
{
    static const char *const names[] { "LFO 1", "LFO 2", "Follower 1", "Follower 2" };
    return names[std::clamp(source, 0, Sources - 1)];
}

bool SourceIsLfo(int source) noexcept { return source < 2; }

/* ------------------------------------------- Parameters ------------------------------------------ */

double FreqFromNorm(double norm) noexcept { return MinFreq * std::pow(MaxFreq / MinFreq, std::clamp(norm, 0.0, 1.0)); }
double NormFromFreq(double hz) noexcept { return std::clamp(std::log(std::max(hz, MinFreq) / MinFreq) / std::log(MaxFreq / MinFreq), 0.0, 1.0); }
double RateFromNorm(double norm) noexcept { return 0.02 * std::pow(2500.0, std::clamp(norm, 0.0, 1.0)); }

const ParamInfo &Info(int index) noexcept
{
    static const std::vector<ParamInfo> table = [] {
        std::vector<ParamInfo> t(Param::Count);
        auto set = [&](int i, const char *name, const char *module, double min, double max, double def, bool stepped, bool hidden = false) {
            ParamInfo &p { t[size_t(i)] };
            std::snprintf(p.name, sizeof(p.name), "%s", name);
            std::snprintf(p.module, sizeof(p.module), "%s", module);
            p.min = min;
            p.max = max;
            p.def = def;
            p.stepped = stepped;
            p.hidden = hidden;
        };

        set(Param::InputGain, "Input", "Output", -36.0, 36.0, 0.0, false);
        set(Param::OutputGain, "Output", "Output", -36.0, 36.0, 0.0, false);
        set(Param::OutputPan, "Output Pan", "Output", -1.0, 1.0, 0.0, false);
        set(Param::Mix, "Mix", "Output", 0.0, 1.0, 1.0, false);
        set(Param::ChannelMode, "Channel Mode", "Output", 0.0, 1.0, 0.0, true);
        set(Param::Oversampling, "High Quality", "Output", 0.0, OversamplingCount - 1, 1.0, true);
        set(Param::Unrestricted, "Unrestricted Feedback", "Output", 0.0, 1.0, 0.0, true);
        set(Param::Bypass, "Bypass", "Output", 0.0, 1.0, 0.0, true);
        set(Param::BandCount, "Bands", "Bands", 1.0, MaxBands, 1.0, true);

        static const double splitDefaults[Splits] { 120.0, 600.0, 2000.0, 5000.0, 10000.0 };
        char name[48];

        for (int j = 0; j < Splits; j++)
        {
            std::snprintf(name, sizeof(name), "Crossover %d", j + 1);
            set(Param::Split0 + j, name, "Bands", 0.0, 1.0, NormFromFreq(splitDefaults[j]), false);
            std::snprintf(name, sizeof(name), "Crossover %d Slope", j + 1);
            set(Param::Slope0 + j, name, "Bands", 0.0, SlopeCount - 1, 2.0, true);
        }

        static const char *const bandNames[Param::BandParams] { "Enabled", "Solo", "Mute", "Style", "Drive", "Drive Pan", "Feedback",
            "Feedback Frequency", "Dynamics", "Bass", "Mid", "Treble", "Presence", "Level", "Level Pan", "Mix" };
        char module[24];

        for (int b = 0; b < MaxBands; b++)
        {
            std::snprintf(module, sizeof(module), "Band %d", b + 1);

            for (int k = 0; k < Param::BandParams; k++)
            {
                std::snprintf(name, sizeof(name), "Band %d %s", b + 1, bandNames[k]);
                const int i { Param::Of(b, k) };

                switch (k)
                {
                case Param::Enabled: set(i, name, module, 0.0, 1.0, 1.0, true); break;
                case Param::Solo:
                case Param::Mute: set(i, name, module, 0.0, 1.0, 0.0, true); break;
                case Param::Style: set(i, name, module, 0.0, int(Style::Count) - 1, int(Style::WarmTube), true); break;
                case Param::Drive: set(i, name, module, 0.0, 1.0, 0.3, false); break;
                case Param::Feedback: set(i, name, module, 0.0, 1.0, 0.0, false); break;
                case Param::FeedbackFreq: set(i, name, module, 0.0, 1.0, NormFromFreq(440.0), false); break;
                case Param::Bass:
                case Param::MidTone:
                case Param::Treble:
                case Param::Presence: set(i, name, module, -12.0, 12.0, 0.0, false); break;
                case Param::Level: set(i, name, module, LevelOff, 36.0, 0.0, false); break;
                case Param::BandMix: set(i, name, module, 0.0, 1.0, 1.0, false); break;
                default: set(i, name, module, -1.0, 1.0, 0.0, false); break; // Pans, Dynamics
                }
            }
        }

        for (int s = 0; s < Sources; s++)
        {
            std::snprintf(module, sizeof(module), "%s", SourceName(s));
            auto src = [&](int k, const char *what, double min, double max, double def, bool stepped, bool hidden = false) {
                std::snprintf(name, sizeof(name), "%s %s", SourceName(s), what);
                set(Param::OfSource(s, k), name, module, min, max, def, stepped, hidden);
            };

            if (SourceIsLfo(s))
            {
                src(Param::A, "Shape", 0.0, int(Shape::Count) - 1, 0.0, true);
                src(Param::B, "Rate", 0.0, 1.0, std::log(1.0 / 0.02) / std::log(2500.0), false);
                src(Param::C, "Sync", 0.0, 1.0, 0.0, true);
                src(Param::D, "Division", 0.0, DivisionCount - 1, 5.0, true);
                src(Param::E, "Phase", 0.0, 1.0, 0.0, false);
            }
            else
            {
                src(Param::A, "Attack", 0.1, 500.0, 10.0, false);
                src(Param::B, "Release", 5.0, 2000.0, 150.0, false);
                src(Param::C, "Gain", -24.0, 24.0, 0.0, false);
                src(Param::D, "Mode", 0.0, 1.0, 0.0, true);
                src(Param::E, "Unused", 0.0, 1.0, 0.0, false, true);
            }
        }

        for (int s = 0; s < Slots; s++)
        {
            std::snprintf(module, sizeof(module), "Modulation %d", s + 1);
            std::snprintf(name, sizeof(name), "Modulation %d Source", s + 1);
            set(Param::OfSlot(s, Param::SlotSource), name, module, 0.0, Sources, 0.0, true, true);
            std::snprintf(name, sizeof(name), "Modulation %d Target", s + 1);
            set(Param::OfSlot(s, Param::SlotTarget), name, module, 0.0, Param::Count, 0.0, true, true);
            std::snprintf(name, sizeof(name), "Modulation %d Amount", s + 1);
            set(Param::OfSlot(s, Param::SlotAmount), name, module, -1.0, 1.0, 0.0, false);
        }

        return t;
    }();

    return table[size_t(std::clamp(index, 0, Param::Count - 1))];
}

bool Modulatable(int index) noexcept
{
    if (index == Param::InputGain || index == Param::OutputGain || index == Param::OutputPan || index == Param::Mix)
        return true;

    if (index >= Param::Split0 && index <= Param::SplitLast)
        return true;

    const int k { Param::KindOf(index) };
    return k >= Param::Drive && k != Param::Style;
}

namespace
{
bool IsTime(int index) noexcept
{
    if (index < Param::SourcesStart || index >= Param::SlotsStart)
        return false;

    const int s { (index - Param::SourcesStart) / Param::SourceParams }, k { (index - Param::SourcesStart) % Param::SourceParams };
    return !SourceIsLfo(s) && (k == Param::A || k == Param::B);
}
}

double Norm(int index, double value) noexcept
{
    const ParamInfo &info { Info(index) };

    if (IsTime(index))
        return std::clamp(std::log(std::max(value, info.min) / info.min) / std::log(info.max / info.min), 0.0, 1.0);

    return std::clamp((value - info.min) / (info.max - info.min), 0.0, 1.0);
}

double Value(int index, double norm) noexcept
{
    const ParamInfo &info { Info(index) };
    norm = std::clamp(norm, 0.0, 1.0);

    if (IsTime(index))
        return info.min * std::pow(info.max / info.min, norm);

    return info.min + norm * (info.max - info.min);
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

int Params::bandCount() const noexcept { return std::clamp(int(get(Param::BandCount)), 1, MaxBands); }

/* --------------------------------------------- Engine -------------------------------------------- */

namespace
{

/// A linear ramp over a chunk, per lane.
struct Ramp
{
    V2 now { 0.0, 0.0 }, step { 0.0, 0.0 };
    void to(V2 target, int frames) noexcept { step = (target - now) / Splat(double(frames)); }
    void jump(V2 target) noexcept { now = target; step = V2 { 0.0, 0.0 }; }
    V2 next() noexcept { now += step; return now; }
};

/// One crossover: lows and highs of the same order, and the all-pass they add up to.
struct Split
{
    int slope { -1 };
    double freq { 0.0 };
    int count { 0 }, apCount { 0 };
    bool complement { false }; // 6 dB/oct: the highs are the input minus the lows
    double sign { 1.0 };       // 12 dB/oct: the highs are inverted to add up flat
    Biquad2 lp[4], hp[4];
    Coefs ap[2];

    void design(int slopeIndex, double hz, double rate) noexcept
    {
        slope = slopeIndex;
        freq = hz;
        complement = false;
        sign = 1.0;

        switch (SplitSlopes[slopeIndex])
        {
        case 6:
            count = 1;
            complement = true;
            lp[0].set(FirstOrder(0, hz, rate));
            apCount = 0;
            break;
        case 12:
            count = 2;
            sign = -1.0;
            for (int i = 0; i < 2; i++)
            {
                lp[i].set(FirstOrder(0, hz, rate));
                hp[i].set(FirstOrder(1, hz, rate));
            }
            ap[0] = FirstOrder(2, hz, rate);
            apCount = 1;
            break;
        case 24:
            count = 2;
            for (int i = 0; i < 2; i++)
            {
                lp[i].set(Rbj(0, hz, 0.70710678118654752, 0.0, rate));
                hp[i].set(Rbj(1, hz, 0.70710678118654752, 0.0, rate));
            }
            ap[0] = Rbj(2, hz, 0.70710678118654752, 0.0, rate);
            apCount = 1;
            break;
        default: // 48: a 4th order Butterworth, twice
        {
            const double qs[2] { 0.54119610014619698, 1.3065629648763766 };
            count = 4;
            for (int i = 0; i < 4; i++)
            {
                lp[i].set(Rbj(0, hz, qs[i & 1], 0.0, rate));
                hp[i].set(Rbj(1, hz, qs[i & 1], 0.0, rate));
            }
            ap[0] = Rbj(2, hz, qs[0], 0.0, rate);
            ap[1] = Rbj(2, hz, qs[1], 0.0, rate);
            apCount = 2;
            break;
        }
        }
    }

    void run(V2 x, V2 &low, V2 &high) noexcept
    {
        V2 l { x };

        for (int i = 0; i < count; i++)
            l = lp[i].run(l);

        if (complement)
        {
            low = l;
            high = x - l;
            return;
        }

        V2 h { x };

        for (int i = 0; i < count; i++)
            h = hp[i].run(h);

        low = l;
        high = h * Splat(sign);
    }

    void reset() noexcept
    {
        for (int i = 0; i < 4; i++)
        {
            lp[i].reset();
            hp[i].reset();
        }
    }
};

/// The memory of a style's nonlinearity, per lane.
struct Core
{
    double lag { 0.0 }, sub { 1.0 }, prev { 0.0 }, slew { 0.0 }, hold { 0.0 };
    int count { 0 };
};

struct Band
{
    /* Design (what the filters were made for) */
    Style style { Style::Count };
    double rate { 0.0 };
    double tone[4] { 1e9, 1e9, 1e9, 1e9 };
    bool toneOn { false };
    Biquad2 pre[2], inter[3], post[5], toneQ[4], ap[Splits][2];
    int preCount { 0 }, interCount { 0 }, postCount { 0 };
    double lagCoef { 0.0 }, lowCoef { 0.0 }, slewMax { 0.0 }, dcCoef { 0.0 }, envAttack { 0.0 }, envRelease { 0.0 }, quietCoef { 0.0 };
    int holdScale { 1 };
    double stageGain { 1.0 };
    Style compStyle { Style::Count };
    double compDrive { -1.0 }, compValue { 1.0 };
    int dynCount { 0 };
    double dynGain { 1.0 };

    /* State */
    Core core[2];
    V2 dcX {}, dcY {};
    double env { 0.0 }, quiet { 0.0 };
    double dynDb { 0.0 };
    V2 *delay { nullptr };
    int delayPos { 0 }, delaySize { 0 };
    double feedbackLength { 100.0 };

    /* Smoothed per chunk */
    Ramp drive, level, comp, mix, audible, wet, feedback;
    double amount { 0.0 }, dynamics { 0.0 };

    void design(Style s, double fs) noexcept
    {
        const bool restyle { s != style || fs != rate };

        if (!restyle)
            return;

        style = s;
        rate = fs;
        const Model &m { ModelOf(s) };
        preCount = interCount = postCount = 0;

        auto add = [](Biquad2 *list, int &count, const Coefs &c) { list[count++].set(c); };

        switch (m.family)
        {
        case Family::Tube:
            if (s == Style::WarmTube)
                add(post, postCount, Rbj(5, 9000.0, 0.7, -2.0, fs));
            if (s == Style::HeavyTube)
                add(post, postCount, Rbj(0, 12000.0, 0.7, 0.0, fs));
            break;
        case Family::Tape:
        {
            static const double loss[] { 22000.0, 18000.0, 12000.0, 7000.0 };
            const int which { int(s) - int(Style::SubtleTape) };
            add(pre, preCount, Rbj(5, 3000.0, 0.7, 4.0, fs));
            add(post, postCount, Rbj(5, 3000.0, 0.7, -4.0, fs));
            add(post, postCount, Rbj(3, 70.0, 1.0, which == 0 ? 1.0 : 2.0, fs));
            if (loss[which] < fs * 0.45)
                add(post, postCount, Rbj(0, loss[which], 0.6, 0.0, fs));
            break;
        }
        case Family::Transformer:
            if (s == Style::WarmTransformer)
                add(post, postCount, Rbj(0, 15000.0, 0.7, 0.0, fs));
            break;
        case Family::Amp:
        {
            struct AmpVoice { double hp, interLp, mid1Hz, mid1Db, mid1Q, mid2Hz, mid2Db, cabLp; };
            static const AmpVoice voices[] {
                { 60.0, 8000.0, 0.0, 0.0, 1.0, 0.0, 0.0, 7000.0 },          // Clean Amp
                { 90.0, 7000.0, 800.0, 3.0, 0.8, 0.0, 0.0, 5500.0 },        // Crunchy Amp
                { 90.0, 6000.0, 1200.0, 5.0, 0.8, 3000.0, 2.0, 5500.0 },    // British Amp
                { 80.0, 7000.0, 500.0, -5.0, 0.7, 3000.0, 3.0, 6000.0 },    // American Amp
                { 100.0, 5000.0, 1000.0, 6.0, 0.9, 0.0, 0.0, 5000.0 },      // Screaming Amp
                { 90.0, 2800.0, 900.0, 3.0, 0.8, 0.0, 0.0, 5000.0 },        // Smooth Lead
            };
            const AmpVoice &v { voices[int(s) - int(Style::CleanAmp)] };
            add(pre, preCount, Rbj(1, v.hp, 0.7, 0.0, fs));
            add(inter, interCount, Rbj(0, v.interLp, 0.7, 0.0, fs));
            if (v.mid1Db != 0.0)
                add(inter, interCount, Rbj(3, v.mid1Hz, v.mid1Q, v.mid1Db, fs));
            if (v.mid2Db != 0.0)
                add(inter, interCount, Rbj(5, v.mid2Hz, 0.7, v.mid2Db, fs));
            // The cabinet: low end tightened, a resonance, the top rolled off steeply
            add(post, postCount, Rbj(1, 75.0, 0.7, 0.0, fs));
            add(post, postCount, Rbj(3, 110.0, 1.2, 3.0, fs));
            add(post, postCount, Rbj(0, v.cabLp, 0.8, 0.0, fs));
            add(post, postCount, Rbj(0, v.cabLp, 0.8, 0.0, fs));
            break;
        }
        case Family::FX:
            if (s == Style::Smudge)
                add(post, postCount, Rbj(0, 9000.0, 0.7, 0.0, fs));
            if (s == Style::Breakdown)
                add(post, postCount, Rbj(0, 6000.0, 0.7, 0.0, fs));
            break;
        default:
            break;
        }

        lagCoef = 1.0 - std::exp(-2.0 * Pi * 3000.0 / fs);
        lowCoef = 1.0 - std::exp(-2.0 * Pi * (s == Style::Breakdown ? 500.0 : 150.0) / fs);
        slewMax = 0.15 * 48000.0 / fs;
        holdScale = std::max(1, int(std::lround(fs / 48000.0)));
        stageGain = DbToGain(m.stageDb);
        dcCoef = std::exp(-2.0 * Pi * 8.0 / fs);
        envAttack = 1.0 - std::exp(-1.0 / (0.002 * fs));
        envRelease = 1.0 - std::exp(-1.0 / (0.15 * fs));
        quietCoef = 1.0 - std::exp(-1.0 / (0.05 * fs));

        for (Biquad2 &q : pre) q.reset();
        for (Biquad2 &q : inter) q.reset();
        for (Biquad2 &q : post) q.reset();

        for (Core &c : core)
            c = {};
    }

    double compensation(Style s, double drive) noexcept
    {
        if (s != compStyle || std::abs(drive - compDrive) > 1e-4)
        {
            compStyle = s;
            compDrive = drive;
            compValue = Compensation(s, drive);
        }

        return compValue;
    }

    void designTone(const double db[4], double fs) noexcept
    {
        bool same { true };

        for (int i = 0; i < 4; i++)
            same &= std::abs(db[i] - tone[i]) < 0.01;

        if (same && fs == rate)
            return;

        static const int kinds[4] { 4, 3, 5, 3 };
        static const double freqs[4] { 100.0, 1000.0, 8000.0, 4000.0 }, qs[4] { 0.7, 0.7, 0.7, 1.2 };
        toneOn = false;

        for (int i = 0; i < 4; i++)
        {
            tone[i] = db[i];
            toneQ[i].set(Rbj(kinds[i], freqs[i], qs[i], db[i], fs));
            toneOn |= std::abs(db[i]) > 0.01;
        }
    }

    void reset() noexcept
    {
        for (Biquad2 &q : pre) q.reset();
        for (Biquad2 &q : inter) q.reset();
        for (Biquad2 &q : post) q.reset();
        for (Biquad2 &q : toneQ) q.reset();
        for (auto &pair : ap) for (Biquad2 &q : pair) q.reset();
        for (Core &c : core) c = {};
        dcX = dcY = V2 { 0.0, 0.0 };
        env = quiet = dynDb = 0.0;

        if (delay)
            std::fill(delay, delay + delaySize, V2 { 0.0, 0.0 });
    }

    /// The nonlinearity of one lane, with its memory.
    double shape(double x, Core &c, const Model &m) noexcept
    {
        switch (style)
        {
        case Style::Smudge:
            c.slew += std::clamp(x - c.slew, -slewMax, slewMax);
            return Tanh(c.slew);
        case Style::Breakdown:
        {
            // An octave down: a flip-flop on the lows' rising zero crossings, shaped by the level
            c.lag += lowCoef * (x - c.lag);
            if (c.prev <= 0.0 && c.lag > 0.0)
                c.sub = -c.sub;
            c.prev = c.lag;
            return 0.5 * Tanh(x) + 0.7 * c.sub * Tanh(3.0 * std::abs(c.lag));
        }
        case Style::Destroy:
        {
            const int n { 1 + int(amount * amount * 30.0) * holdScale };
            if (++c.count >= n)
            {
                c.count = 0;
                c.hold = x;
            }
            return StaticCore(style, c.hold, amount);
        }
        default: break;
        }

        switch (m.family)
        {
        case Family::Tape:
        {
            // A lagging copy of the input pulls rising and falling halves apart: a narrow loop
            c.lag += lagCoef * (x - c.lag);
            double v { x + m.k * (c.lag - x) };
            if (style == Style::WornTape)
                v = v * v * v / (v * v + 0.0009); // Under-biased: a small dead zone at the crossings
            return Tanh(v);
        }
        case Family::Transformer:
        {
            // The core saturates on the lows: they go through a harder curve than the rest
            c.lag += lowCoef * (x - c.lag);
            const double y { (x - c.lag) + Tanh(m.k * (c.lag + m.bias)) / m.k - Tanh(m.k * m.bias) / m.k };
            return Tanh(y * 0.9) / 0.9;
        }
        default:
            return StaticCore(style, x, amount);
        }
    }

    /// One oversampled sample of the band.
    V2 run(V2 x, bool unrestricted) noexcept
    {
        const Model &m { ModelOf(style) };
        const V2 dry { x };

        // Its level: the dynamics' envelope and, unless unrestricted, what lets feedback ring
        const double peak { std::max(std::abs(x[0]), std::abs(x[1])) };
        env += (peak > env ? envAttack : envRelease) * (peak - env);
        quiet += quietCoef * (peak - quiet);

        // Feedback: the output of a period ago (fractional), back into the input
        const V2 fb { feedback.next() };

        if (delay && fb[0] > 0.0)
        {
            const double at { double(delayPos) - feedbackLength };
            const double whole { std::floor(at) };
            const double t { at - whole };
            const int i0 { (int(whole) % delaySize + delaySize) % delaySize }, i1 { (i0 + 1) % delaySize };
            V2 d { delay[i0] + (delay[i1] - delay[i0]) * Splat(t) };
            d = V2 { Tanh(d[0]), Tanh(d[1]) };
            const double scale { unrestricted ? 1.0 : std::min(1.0, quiet / 0.003) };
            x += d * fb * Splat(scale);
        }

        for (int i = 0; i < preCount; i++)
            x = pre[i].run(x);

        x *= drive.next();
        V2 y;

        if (m.family == Family::Amp)
        {
            const double stage { stageGain };
            y = V2 { AmpStage(x[0], m.bias), AmpStage(x[1], m.bias) };

            if (m.stageDb > 0.0)
            {
                for (int i = 0; i < interCount; i++)
                    y = inter[i].run(y);

                y *= Splat(stage);
                y = V2 { AmpStage(y[0], m.bias), AmpStage(y[1], m.bias) };
            }
        }
        else
            y = V2 { shape(x[0], core[0], m), shape(x[1], core[1], m) };

        y *= comp.next();

        if (delay)
        {
            delay[delayPos] = y;
            delayPos = (delayPos + 1) % delaySize;
        }

        for (int i = 0; i < postCount; i++)
            y = post[i].run(y);

        // No DC (asymmetric styles, rectification)
        const V2 dc { y - dcX + Splat(dcCoef) * dcY };
        dcX = y;
        dcY = dc;
        y = dc;

        // Dynamics: pumping compression to the right, gating to the left
        // (the gain is worked out every 8 samples: the envelope is far slower than that)
        if (dynamics != 0.0)
        {
            if (++dynCount >= 8)
            {
                dynCount = 0;
                const double envDb { GainToDb(env) };
                double target { 0.0 };

                if (dynamics > 0.0)
                    target = -dynamics * std::max(0.0, envDb + 36.0) * 0.7;
                else
                    target = std::max(-60.0, dynamics * std::max(0.0, -24.0 - envDb) * 1.5);

                dynDb += (target - dynDb) * std::min(1.0, 8.0 * (target < dynDb ? envAttack * 4.0 : envRelease * 4.0));
                dynGain = DbToGain(dynDb);
            }

            y *= Splat(dynGain);
        }
        else
            dynDb = 0.0, dynGain = 1.0;

        if (toneOn)
            for (Biquad2 &q : toneQ)
                y = q.run(y);

        const V2 w { wet.next() }; // Mix × enabled
        V2 out { dry + (y - dry) * w };
        out *= level.next();
        return out * audible.next();
    }
};

}

struct Engine::Impl
{
    EQ::Oversampler oversampler, dryOversampler;
    int stages { -1 };
    double rate { 48000.0 };   // The oversampled rate
    int count { 0 };           // Bands in use
    Split split[Splits];
    Band band[MaxBands];
    std::vector<V2> in, dry, sum, bands[MaxBands];
    Ramp inGain, mixRamp, bypassRamp;
    double outGain[2] { 1.0, 1.0 };
    bool midSide { false };

    /* Modulation */
    double lfoPhase[2] { 0.0, 0.0 }, lfoRandom[2][2] {};
    int64_t lfoCycle[2] { 0, 0 };
    double followerEnv[2][2] {};
    double sourceValue[Sources] {};
    double modSum[Param::Count] {};
    bool modTouched[Param::Count] {};
    std::vector<int> touched;
    std::mt19937 random { 12345 };
    double chunkPeak { 0.0 };
};

Engine::Engine(Params &params) : m_params(params), m_impl(new Impl)
{
    for (auto &m : modNorm)
        m.store(-1.f, std::memory_order_relaxed);
}

Engine::~Engine()
{
    deactivate();

    for (Band &b : m_impl->band)
        delete[] b.delay;

    delete m_impl;
}

void Engine::activate(double sampleRate, int)
{
    m_sampleRate = sampleRate;
    Impl &d { *m_impl };
    d.oversampler.prepare(sampleRate, Chunk);
    d.dryOversampler.prepare(sampleRate, Chunk);
    d.stages = -1;

    for (int i = 0; i < OversamplingCount; i++)
        m_oversamplingLatency[i] = i == 0 ? 0 : int(std::lround(EQ::Oversampler::Latency(sampleRate, i)));

    const size_t frames { size_t(Chunk) * 8 };
    d.in.assign(frames, V2 { 0.0, 0.0 });
    d.dry.assign(frames, V2 { 0.0, 0.0 });
    d.sum.assign(frames, V2 { 0.0, 0.0 });

    for (auto &b : d.bands)
        b.assign(frames, V2 { 0.0, 0.0 });

    // Feedback down to 20 Hz at the highest rate
    const int size { int(sampleRate * 8.0 / MinFreq) + 4 };

    for (Band &b : d.band)
    {
        if (b.delaySize != size)
        {
            delete[] b.delay;
            b.delay = new V2[size_t(size)];
            b.delaySize = size;
        }

        b.style = Style::Count; // Designed again for the rate
        b.rate = 0.0;
        b.tone[0] = 1e9;
    }

    for (Split &s : d.split)
        s.slope = -1;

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
    d.oversampler.reset();
    d.dryOversampler.reset();

    for (Split &s : d.split)
        s.reset();

    for (Band &b : d.band)
        b.reset();

    d.lfoPhase[0] = d.lfoPhase[1] = 0.0;
    std::memset(d.followerEnv, 0, sizeof(d.followerEnv));
    d.stages = -1; // Ramps jump to their targets at the next chunk
}

int Engine::latency(int oversampling) const noexcept
{
    return m_oversamplingLatency[std::clamp(oversampling, 0, OversamplingCount - 1)];
}

int Engine::latency() const noexcept { return latency(int(m_params.get(Param::Oversampling))); }

double Engine::Curve(Style style, double drive, double x) noexcept
{
    return StaticCore(style, DbToGain(DriveDb(style, drive)) * x, drive) * Compensation(style, drive);
}

void Engine::process(const float *inL, const float *inR, float *outL, float *outR, int frames, const Transport *transport) noexcept
{
    if (transport)
        m_transport = *transport;

    for (int done = 0; done < frames; )
    {
        const int n { std::min(Chunk, frames - done) };
        chunk(inL + done, inR + done, outL + done, outR + done, n);
        done += n;

        if (m_transport.playing)
            m_transport.beats += m_transport.tempo / 60.0 * n / m_sampleRate;
    }
}

/// Once per chunk: the modulation sources and slots, and every band's targets.
void Engine::control(int frames) noexcept
{
    Impl &d { *m_impl };
    const Params &p { m_params };
    const double dt { frames / m_sampleRate };

    /* Sources */
    for (int l = 0; l < 2; l++)
    {
        const Shape shape { Shape(int(p.get(Param::OfSource(l, Param::A)))) };
        const bool sync { p.get(Param::OfSource(l, Param::C)) > 0.5 };
        const double beats { DivisionBeats[std::clamp(int(p.get(Param::OfSource(l, Param::D))), 0, DivisionCount - 1)] };
        double &phase { d.lfoPhase[l] };

        if (sync && m_transport.playing)
            phase = m_transport.beats / beats;
        else if (sync)
            phase += m_transport.tempo / 60.0 / beats * dt;
        else
            phase += RateFromNorm(p.get(Param::OfSource(l, Param::B))) * dt;

        if (!sync && phase > 1e6)
            phase -= std::floor(phase);

        const double at { phase + p.get(Param::OfSource(l, Param::E)) };
        const int64_t cycle { int64_t(std::floor(at)) };
        const double t { at - std::floor(at) };

        if (cycle != d.lfoCycle[l])
        {
            d.lfoCycle[l] = cycle;
            d.lfoRandom[l][0] = d.lfoRandom[l][1];
            d.lfoRandom[l][1] = std::uniform_real_distribution<double>(-1.0, 1.0)(d.random);
        }

        double v;

        switch (shape)
        {
        case Shape::Triangle: v = t < 0.5 ? 4.0 * t - 1.0 : 3.0 - 4.0 * t; break;
        case Shape::SawUp: v = 2.0 * t - 1.0; break;
        case Shape::SawDown: v = 1.0 - 2.0 * t; break;
        case Shape::Square: v = t < 0.5 ? 1.0 : -1.0; break;
        case Shape::Random: v = d.lfoRandom[l][1]; break;
        case Shape::SmoothRandom:
        {
            const double k { 0.5 - 0.5 * std::cos(Pi * t) };
            v = d.lfoRandom[l][0] + (d.lfoRandom[l][1] - d.lfoRandom[l][0]) * k;
            break;
        }
        default: v = std::sin(2.0 * Pi * t); break;
        }

        d.sourceValue[l] = v;
    }

    const double peakDb { GainToDb(d.chunkPeak) };
    d.chunkPeak = 0.0;

    for (int f = 0; f < 2; f++)
    {
        const int s { 2 + f };
        const double attack { p.get(Param::OfSource(s, Param::A)) / 1000.0 }, release { p.get(Param::OfSource(s, Param::B)) / 1000.0 };
        const double gain { p.get(Param::OfSource(s, Param::C)) };
        const bool transient { p.get(Param::OfSource(s, Param::D)) > 0.5 };
        double *env { d.followerEnv[f] };
        auto follow = [&](double &e, double a, double r) {
            const double coef { std::exp(-dt / std::max(peakDb > e ? a : r, 1e-5)) };
            e = peakDb + (e - peakDb) * coef;
            e = std::max(e, -120.0);
        };

        if (transient)
        {
            follow(env[0], attack, 0.03);
            follow(env[1], 0.05, release);
            d.sourceValue[s] = std::clamp((env[0] - env[1]) / 18.0, 0.0, 1.0);
        }
        else
        {
            follow(env[0], attack, release);
            d.sourceValue[s] = std::clamp((env[0] + gain + 48.0) / 48.0, 0.0, 1.0);
        }
    }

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
        const int source { int(p.get(Param::OfSlot(s, Param::SlotSource))) - 1 };
        const int target { int(p.get(Param::OfSlot(s, Param::SlotTarget))) - 1 };
        const double amount { p.get(Param::OfSlot(s, Param::SlotAmount)) };

        if (source < 0 || target < 0 || target >= Param::Count || !Modulatable(target))
            continue;

        d.modSum[target] += amount * d.sourceValue[source];

        if (!d.modTouched[target])
        {
            d.modTouched[target] = true;
            d.touched.push_back(target);
        }
    }

    auto mod = [&](int index) {
        const double base { p.get(index) };

        if (!d.modTouched[index])
            return base;

        return Value(index, Norm(index, base) + d.modSum[index]);
    };

    for (int i : previous)
        if (!d.modTouched[i])
            modNorm[i].store(-1.f, std::memory_order_relaxed);

    for (int i : d.touched)
        modNorm[i].store(float(Norm(i, mod(i))), std::memory_order_relaxed);

    /* The structure */
    const int stages { std::clamp(int(p.get(Param::Oversampling)), 0, OversamplingCount - 1) };
    const bool first { d.stages != stages };

    if (first)
    {
        d.stages = stages;
        d.oversampler.setStages(std::max(stages, 1));
        d.dryOversampler.setStages(std::max(stages, 1));
        d.oversampler.reset();
        d.dryOversampler.reset();
        d.rate = m_sampleRate * double(1 << stages);

        for (Split &s : d.split)
        {
            s.slope = -1;
            s.reset();
        }

        for (Band &b : d.band)
        {
            b.style = Style::Count;
            b.reset();
        }
    }

    const int os { 1 << stages };
    const int n { frames * os };
    d.count = p.bandCount();
    d.midSide = p.get(Param::ChannelMode) > 0.5;

    for (int j = 0; j < d.count - 1; j++)
    {
        const int slope { std::clamp(int(p.get(Param::Slope0 + j)), 0, SlopeCount - 1) };
        const double hz { FreqFromNorm(mod(Param::Split0 + j)) };

        if (slope != d.split[j].slope || std::abs(hz - d.split[j].freq) > d.split[j].freq * 1e-4)
        {
            const bool changedSlope { slope != d.split[j].slope };
            d.split[j].design(slope, hz, d.rate);

            // The bands under it carry its all-pass
            for (int b = 0; b < j; b++)
            {
                for (int k = 0; k < d.split[j].apCount; k++)
                    d.band[b].ap[j][k].set(d.split[j].ap[k]);

                if (changedSlope)
                    for (Biquad2 &q : d.band[b].ap[j])
                        q.reset();
            }
        }
    }

    bool anySolo { false };

    for (int b = 0; b < d.count; b++)
        anySolo |= p.get(Param::Of(b, Param::Solo)) > 0.5;

    const double driveBalance { 12.0 };

    for (int b = 0; b < MaxBands; b++)
    {
        Band &band { d.band[b] };
        const Style style { Style(std::clamp(int(p.get(Param::Of(b, Param::Style))), 0, int(Style::Count) - 1)) };
        const bool restyled { style != band.style };
        band.design(style, d.rate);

        const double drive { mod(Param::Of(b, Param::Drive)) }, drivePan { mod(Param::Of(b, Param::DrivePan)) };
        const double driveDb { DriveDb(style, drive) };
        const V2 driveGain { DbToGain(driveDb - driveBalance * drivePan), DbToGain(driveDb + driveBalance * drivePan) };
        const double levelDb { mod(Param::Of(b, Param::Level)) }, levelPan { mod(Param::Of(b, Param::LevelPan)) };
        const double level { levelDb <= LevelOff + 1e-6 ? 0.0 : DbToGain(levelDb) };
        const V2 levelGain { level * (levelPan > 0.0 ? 1.0 - levelPan : 1.0), level * (levelPan < 0.0 ? 1.0 + levelPan : 1.0) };
        const bool enabled { p.get(Param::Of(b, Param::Enabled)) > 0.5 };
        const bool on { b < d.count && p.get(Param::Of(b, Param::Mute)) < 0.5 && (!anySolo || p.get(Param::Of(b, Param::Solo)) > 0.5) };
        const double mix { mod(Param::Of(b, Param::BandMix)) };
        const double fbAmount { mod(Param::Of(b, Param::Feedback)) };
        const double fbHz { FreqFromNorm(mod(Param::Of(b, Param::FeedbackFreq))) };
        const double tone[4] { mod(Param::Of(b, Param::Bass)), mod(Param::Of(b, Param::MidTone)), mod(Param::Of(b, Param::Treble)), mod(Param::Of(b, Param::Presence)) };

        band.designTone(tone, d.rate);
        band.amount = drive;
        band.dynamics = mod(Param::Of(b, Param::Dynamics));
        band.feedbackLength = std::clamp(d.rate / fbHz, 2.0, double(band.delaySize - 4));

        const V2 targets[7] {
            driveGain, levelGain, Splat(band.compensation(style, drive)), Splat(mix),
            Splat(on ? 1.0 : 0.0), Splat(enabled ? mix : 0.0), Splat(fbAmount * fbAmount * 0.98)
        };
        Ramp *ramps[7] { &band.drive, &band.level, &band.comp, &band.mix, &band.audible, &band.wet, &band.feedback };

        for (int i = 0; i < 7; i++)
        {
            if (first || (restyled && (i == 0 || i == 2)))
                ramps[i]->jump(targets[i]);
            else
                ramps[i]->to(targets[i], n);
        }
    }

    const double inDb { mod(Param::InputGain) }, outDb { mod(Param::OutputGain) }, pan { mod(Param::OutputPan) };
    const double out { DbToGain(outDb) };
    d.outGain[0] = out * (pan > 0.0 ? 1.0 - pan : 1.0);
    d.outGain[1] = out * (pan < 0.0 ? 1.0 + pan : 1.0);
    const V2 inTarget { Splat(DbToGain(inDb)) }, mixTarget { Splat(mod(Param::Mix)) }, bypassTarget { Splat(p.get(Param::Bypass) > 0.5 ? 1.0 : 0.0) };

    if (first)
    {
        d.inGain.jump(inTarget);
        d.mixRamp.jump(mixTarget);
        d.bypassRamp.jump(bypassTarget);
    }
    else
    {
        d.inGain.to(inTarget, n);
        d.mixRamp.to(mixTarget, n);
        d.bypassRamp.to(bypassTarget, n);
    }
}

void Engine::chunk(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept
{
    Impl &d { *m_impl };

    if (!m_active)
    {
        std::copy(inL, inL + frames, outL);
        std::copy(inR, inR + frames, outR);
        return;
    }

    // The input's peak (the followers), the analyzer, the input meter
    float peakIn[2] { inPeak[0].load(std::memory_order_relaxed), inPeak[1].load(std::memory_order_relaxed) };
    const uint32_t written { analyzerWritten.load(std::memory_order_relaxed) };
    V2 x[Chunk];

    for (int i = 0; i < frames; i++)
    {
        x[i] = V2 { double(inL[i]), double(inR[i]) };
        peakIn[0] = std::max(peakIn[0], std::abs(inL[i]));
        peakIn[1] = std::max(peakIn[1], std::abs(inR[i]));
        d.chunkPeak = std::max(d.chunkPeak, double(std::max(std::abs(inL[i]), std::abs(inR[i]))) * d.inGain.now[0]);
        preRing[(written + uint32_t(i)) & (AnalyzerSize - 1)] = 0.5f * (inL[i] + inR[i]);

        if (d.midSide)
            x[i] = ToMidSide(x[i]);
    }

    inPeak[0].store(peakIn[0], std::memory_order_relaxed);
    inPeak[1].store(peakIn[1], std::memory_order_relaxed);

    control(frames);

    const int os { 1 << d.stages };
    const int n { frames * os };
    const bool unrestricted { m_params.get(Param::Unrestricted) > 0.5 };

    // Up: the input and, for the mix and the bypass, the dry signal (the same filters: in phase)
    if (d.stages == 0)
    {
        std::copy(x, x + frames, d.dry.begin());
        std::copy(x, x + frames, d.in.begin());
    }
    else
    {
        const V2 *u { d.dryOversampler.up(x, frames) };
        std::copy(u, u + n, d.dry.begin());
        u = d.oversampler.up(x, frames);
        std::copy(u, u + n, d.in.begin());
    }

    // Split and process
    const int count { d.count };

    for (int i = 0; i < n; i++)
    {
        V2 rest { d.in[size_t(i)] * d.inGain.next() };

        for (int j = 0; j < count - 1; j++)
        {
            V2 low, high;
            d.split[j].run(rest, low, high);
            d.bands[j][size_t(i)] = low;

            for (int b = 0; b < j; b++)
                for (int k = 0; k < d.split[j].apCount; k++)
                    d.bands[b][size_t(i)] = d.band[b].ap[j][k].run(d.bands[b][size_t(i)]);

            rest = high;
        }

        d.bands[count - 1][size_t(i)] = rest;
    }

    std::fill(d.sum.begin(), d.sum.begin() + n, V2 { 0.0, 0.0 });

    for (int b = 0; b < count; b++)
    {
        Band &band { d.band[b] };
        V2 *src { d.bands[b].data() };

        for (int i = 0; i < n; i++)
            d.sum[size_t(i)] += band.run(src[i], unrestricted);
    }

    // The bands that aren't in use still finish their ramps
    for (int b = count; b < MaxBands; b++)
    {
        Band &band { d.band[b] };
        for (Ramp *r : { &band.drive, &band.level, &band.comp, &band.mix, &band.audible, &band.wet, &band.feedback })
            r->jump(r->now + r->step * Splat(double(n)));
    }

    // Mix, bypass, down
    for (int i = 0; i < n; i++)
    {
        const V2 mix { d.mixRamp.next() }, bypass { d.bypassRamp.next() };
        const V2 dry { d.dry[size_t(i)] };
        V2 w { dry + (d.sum[size_t(i)] - dry) * mix };
        d.sum[size_t(i)] = w + (dry - w) * bypass;
    }

    if (d.stages == 0)
        std::copy(d.sum.begin(), d.sum.begin() + n, x);
    else
    {
        std::copy(d.sum.begin(), d.sum.begin() + n, d.oversampler.buffer());
        d.oversampler.down(x, frames);
    }

    float peakOut[2] { outPeak[0].load(std::memory_order_relaxed), outPeak[1].load(std::memory_order_relaxed) };
    const double bypassed { d.bypassRamp.now[0] };

    for (int i = 0; i < frames; i++)
    {
        V2 o { x[i] };

        if (d.midSide)
            o = ToLeftRight(o);

        const double g0 { d.outGain[0] + (1.0 - d.outGain[0]) * bypassed }, g1 { d.outGain[1] + (1.0 - d.outGain[1]) * bypassed };
        outL[i] = float(o[0] * g0);
        outR[i] = float(o[1] * g1);
        peakOut[0] = std::max(peakOut[0], std::abs(outL[i]));
        peakOut[1] = std::max(peakOut[1], std::abs(outR[i]));
        postRing[(written + uint32_t(i)) & (AnalyzerSize - 1)] = 0.5f * (outL[i] + outR[i]);
    }

    outPeak[0].store(peakOut[0], std::memory_order_relaxed);
    outPeak[1].store(peakOut[1], std::memory_order_relaxed);
    analyzerWritten.store(written + uint32_t(frames), std::memory_order_release);
}

}
