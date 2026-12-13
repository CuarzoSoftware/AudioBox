/*
 * AudioBox Verb: the processing (see Reverb.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Reverb.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace Verb
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr double Log2Db { 6.020599913279624 }; // dB of a doubling

double DbToGain(double db) noexcept { return std::pow(10.0, db / 20.0); }

}

/* --------------------------------------------- Names --------------------------------------------- */

const char *StyleName(Style style) noexcept
{
    switch (style)
    {
    case Style::Modern: return "Modern";
    case Style::Vintage: return "Vintage";
    case Style::Plate: return "Plate";
    default: return "";
    }
}

const char *DecayShapeName(DecayShape shape) noexcept
{
    switch (shape)
    {
    case DecayShape::Bell: return "Bell";
    case DecayShape::LowShelf: return "Low Shelf";
    case DecayShape::HighShelf: return "High Shelf";
    case DecayShape::Notch: return "Notch";
    default: return "";
    }
}

const char *const SyncNames[SyncCount] { "Off", "1/4", "1/8", "1/16", "1/32" };
const double SyncBeats[SyncCount] { 0.0, 1.0, 0.5, 0.25, 0.125 };

/* ------------------------------------------- Parameters ------------------------------------------ */

const EQ::ParamInfo &Info(int index) noexcept
{
    static const std::vector<EQ::ParamInfo> table = [] {
        std::vector<EQ::ParamInfo> t(Param::Count);
        auto set = [&](int i, const char *name, const char *module, double min, double max, double def, bool stepped) {
            EQ::ParamInfo &p { t[size_t(i)] };
            std::snprintf(p.name, sizeof(p.name), "%s", name);
            std::snprintf(p.module, sizeof(p.module), "%s", module);
            p.min = min;
            p.max = max;
            p.def = def;
            p.stepped = stepped;
        };

        set(Param::Space, "Space", "Reverb", 0.0, 1.0, 0.5, false);
        set(Param::DecayRate, "Decay Rate", "Reverb", MinRate, MaxRate, 1.0, false);
        set(Param::StyleParam, "Style", "Reverb", 0.0, int(Style::Count) - 1, 0.0, true);
        set(Param::Predelay, "Predelay", "Reverb", 0.0, MaxPredelayMs, 0.0, false);
        set(Param::PredelaySync, "Predelay Sync", "Reverb", 0.0, SyncCount - 1, 0.0, true);
        set(Param::PredelayOffset, "Predelay Offset", "Reverb", 0.5, 2.0, 1.0, false);
        set(Param::Character, "Character", "Reverb", 0.0, 1.0, 0.3, false);
        set(Param::Brightness, "Brightness", "Reverb", 0.0, 1.0, 0.5, false);
        set(Param::Distance, "Distance", "Reverb", 0.0, 1.0, 0.3, false);
        set(Param::Thickness, "Thickness", "Reverb", 0.0, 1.0, 0.25, false);
        set(Param::Width, "Stereo Width", "Reverb", 0.0, 1.5, 1.0, false);
        set(Param::Ducking, "Ducking", "Reverb", 0.0, 1.0, 0.0, false);
        set(Param::AutoGate, "Auto Gate", "Reverb", 0.0, 1.0, 0.0, true);
        set(Param::GateHold, "Gate Hold", "Reverb", 10.0, 2000.0, 250.0, false);
        set(Param::Freeze, "Freeze", "Reverb", 0.0, 1.0, 0.0, true);
        set(Param::Mix, "Mix", "Output", 0.0, 1.0, 0.3, false);
        set(Param::InputGain, "Input Gain", "Output", -36.0, 36.0, 0.0, false);
        set(Param::OutputGain, "Output Gain", "Output", -36.0, 36.0, 0.0, false);
        set(Param::OutputPan, "Output Pan", "Output", -1.0, 1.0, 0.0, false);
        set(Param::PostAutoGain, "Post EQ Auto Gain", "Post EQ", 0.0, 1.0, 0.0, true);
        set(Param::Bypass, "Bypass", "Output", 0.0, 1.0, 0.0, true);

        for (int b = 0; b < DecayBands; b++)
        {
            char name[48], module[24];
            std::snprintf(module, sizeof(module), "Decay EQ %d", b + 1);
            auto band = [&](int k, const char *what, double min, double max, double def, bool stepped) {
                std::snprintf(name, sizeof(name), "Decay EQ %d %s", b + 1, what);
                set(Param::OfDecay(b, k), name, module, min, max, def, stepped);
            };

            band(Param::DUsed, "Used", 0.0, 1.0, 0.0, true);
            band(Param::DEnabled, "Enabled", 0.0, 1.0, 1.0, true);
            band(Param::DShape, "Shape", 0.0, int(DecayShape::Count) - 1, 0.0, true);
            band(Param::DFreq, "Frequency", 0.0, 1.0, EQ::NormFromFreq(1000.0), false);
            band(Param::DRate, "Rate", MinRate, MaxRate, 1.0, false);
            band(Param::DQ, "Q", 0.0, 1.0, EQ::NormFromQ(1.0), false);
        }

        // The post EQ: AudioBox EQ's bands
        for (int b = 0; b < PostBands; b++)
            for (int k = 0; k < EQ::Param::BandParams; k++)
            {
                EQ::ParamInfo &p { t[size_t(Param::OfPost(b, k))] };
                p = EQ::Info(EQ::Param::Of(b, k));
                std::snprintf(p.name, sizeof(p.name), "Post EQ %d %s", b + 1, EQ::Info(EQ::Param::Of(b, k)).name + std::strlen("Band 1 "));
                std::snprintf(p.module, sizeof(p.module), "Post EQ %d", b + 1);
            }

        return t;
    }();

    return table[size_t(std::clamp(index, 0, Param::Count - 1))];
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

    const EQ::ParamInfo &info { Info(index) };
    value = std::clamp(value, info.min, info.max);

    if (info.stepped)
        value = std::round(value);

    if (m_values[index].exchange(value, std::memory_order_relaxed) != value)
        m_generation.fetch_add(1, std::memory_order_release);
}

DecayBand Params::decayBand(int index) const noexcept
{
    DecayBand b;
    b.used = get(Param::OfDecay(index, Param::DUsed)) > 0.5;
    b.enabled = get(Param::OfDecay(index, Param::DEnabled)) > 0.5;
    b.shape = DecayShape(int(get(Param::OfDecay(index, Param::DShape))));
    b.freq = EQ::FreqFromNorm(get(Param::OfDecay(index, Param::DFreq)));
    b.rate = get(Param::OfDecay(index, Param::DRate));
    b.q = EQ::QFromNorm(get(Param::OfDecay(index, Param::DQ)));
    return b;
}

EQ::Band Params::postBand(int index) const noexcept
{
    using namespace EQ;
    Band b;
    b.used = get(Verb::Param::OfPost(index, EQ::Param::Used)) > 0.5;
    b.enabled = get(Verb::Param::OfPost(index, EQ::Param::Enabled)) > 0.5;
    b.shape = Shape(int(get(Verb::Param::OfPost(index, EQ::Param::Shape))));
    b.slope = int(get(Verb::Param::OfPost(index, EQ::Param::Slope)));
    b.freq = FreqFromNorm(get(Verb::Param::OfPost(index, EQ::Param::Freq)));
    b.gain = get(Verb::Param::OfPost(index, EQ::Param::Gain));
    b.q = QFromNorm(get(Verb::Param::OfPost(index, EQ::Param::Q)));
    b.placement = Placement(int(get(Verb::Param::OfPost(index, EQ::Param::Placement))));

    // No brickwalls: the post EQ runs the minimum phase filters
    if (!SlopeAllowed(b.shape, b.slope) || b.slope == BrickwallSlope)
        b.slope = DefaultSlope(b.shape);

    return b;
}

Settings Params::settings() const noexcept
{
    Settings s;
    s.space = get(Param::Space);
    s.decayRate = get(Param::DecayRate);
    s.style = Style(int(get(Param::StyleParam)));
    s.predelayMs = get(Param::Predelay);
    s.sync = int(get(Param::PredelaySync));
    s.offset = get(Param::PredelayOffset);
    s.character = get(Param::Character);
    s.brightness = get(Param::Brightness);
    s.distance = get(Param::Distance);
    s.thickness = get(Param::Thickness);
    s.width = get(Param::Width);
    s.ducking = get(Param::Ducking);
    s.autoGate = get(Param::AutoGate) > 0.5;
    s.gateHoldMs = get(Param::GateHold);
    s.freeze = get(Param::Freeze) > 0.5;
    s.mix = get(Param::Mix);
    s.inputDb = get(Param::InputGain);
    s.outputDb = get(Param::OutputGain);
    s.pan = get(Param::OutputPan);
    s.postAutoGain = get(Param::PostAutoGain) > 0.5;
    s.bypass = get(Param::Bypass) > 0.5;

    for (int b = 0; b < DecayBands; b++)
        s.decay[b] = decayBand(b);

    for (int b = 0; b < PostBands; b++)
        s.post[b] = postBand(b);

    return s;
}

/* ---------------------------------------- What it sounds like ------------------------------------ */

double SpaceSeconds(double space) noexcept { return 0.2 * std::pow(50.0, std::clamp(space, 0.0, 1.0)); }
double SpaceFromSeconds(double seconds) noexcept { return std::clamp(std::log(seconds / 0.2) / std::log(50.0), 0.0, 1.0); }

const char *RoomName(double space) noexcept
{
    const double t { SpaceSeconds(space) };

    if (t < 0.35) return "Small Room";
    if (t < 0.6) return "Room";
    if (t < 0.9) return "Studio";
    if (t < 1.3) return "Chamber";
    if (t < 2.1) return "Hall";
    if (t < 3.4) return "Large Hall";
    if (t < 6.0) return "Church";
    return "Cathedral";
}

double DecaySeconds(const Settings &s) noexcept { return SpaceSeconds(s.space) * std::clamp(s.decayRate, MinRate, MaxRate); }

namespace
{

/// A decay EQ band as one of AudioBox EQ's (its gain in dB: 6 dB doubles the time).
EQ::Band AsEqBand(const DecayBand &d) noexcept
{
    EQ::Band b;
    b.used = true;
    b.enabled = true;
    b.freq = d.freq;
    b.q = d.q;

    switch (d.shape)
    {
    case DecayShape::LowShelf: b.shape = EQ::Shape::LowShelf; break;
    case DecayShape::HighShelf: b.shape = EQ::Shape::HighShelf; break;
    default: b.shape = EQ::Shape::Bell; break;
    }

    // A notch: the shortest decay, narrow
    b.gain = d.shape == DecayShape::Notch ? 20.0 * std::log10(MinRate) : 20.0 * std::log10(std::clamp(d.rate, MinRate, MaxRate));
    b.slope = EQ::DefaultSlope(b.shape);
    return b;
}

}

double DecayEqLog2(const Settings &s, double freq) noexcept
{
    double db { 0.0 };

    for (const DecayBand &d : s.decay)
        if (d.active())
            db += 20.0 * std::log10(std::max(std::abs(EQ::AnalogResponse(AsEqBand(d), 1.0, freq, false)), 1e-9));

    return std::clamp(db / Log2Db, -3.0, 3.0);
}

double BrightnessLog2(const Settings &s, double freq) noexcept
{
    // Rooms keep their lows longer than their highs (air, absorbers): Brightness tilts the balance
    const double b { std::clamp(s.brightness, 0.0, 1.0) };
    double hi { -2.0 + 2.3 * b }, lo { 0.8 - 1.1 * b };

    if (s.style == Style::Vintage)
        hi -= 0.5;
    else if (s.style == Style::Plate)
    {
        hi += 0.4;
        lo -= 0.2;
    }

    const double shelfHi { 0.5 * (1.0 + std::tanh(0.9 * std::log2(freq / 3000.0))) };
    const double shelfLo { 0.5 * (1.0 - std::tanh(0.9 * std::log2(freq / 250.0))) };
    return hi * shelfHi + lo * shelfLo;
}

double T60(const Settings &s, double freq) noexcept
{
    return std::clamp(DecaySeconds(s) * std::exp2(BrightnessLog2(s, freq) + DecayEqLog2(s, freq)), 0.05, 100.0);
}

double PostAutoGainDb(const Settings &s) noexcept
{
    if (!s.postAutoGain)
        return 0.0;

    EQ::Settings eq;

    for (int b = 0; b < PostBands; b++)
        eq.bands[b] = s.post[b];

    return EQ::AutoGainDb(eq);
}

double PostEqDb(const Settings &s, double freq) noexcept
{
    double db { PostAutoGainDb(s) };

    for (const EQ::Band &b : s.post)
        if (b.active())
            db += 20.0 * std::log10(std::max(std::abs(EQ::AnalogResponse(b, 1.0, freq, false)), 1e-9));

    return db;
}

double PredelayMs(const Settings &s, double tempo) noexcept
{
    if (s.sync <= 0 || s.sync >= SyncCount)
        return std::clamp(s.predelayMs, 0.0, MaxPredelayMs);

    return std::clamp(60000.0 / std::max(tempo, 20.0) * SyncBeats[s.sync] * s.offset, 0.0, 2000.0);
}

/* --------------------------------------------- Engine -------------------------------------------- */

namespace
{

constexpr int Lines { 16 };
constexpr int GeqBands { 10 };
constexpr int FitPoints { 2 * GeqBands - 1 };
constexpr int ErTaps { 12 };
constexpr int Diffusers { 4 };
constexpr int Chunk { 32 };
constexpr double GeqQ { 0.667 };   // 2 octaves wide (Välimäki and Liski's octave design)
constexpr double GeqProto { 12.0 }; // dB, the interaction matrix's

/// A peaking biquad (RBJ), its gain in dB.
struct Bq { double b0, b1, b2, a1, a2; };

Bq Bell(double fc, double gainDb, double q, double fs) noexcept
{
    const double A { std::pow(10.0, gainDb / 40.0) };
    const double w { 2.0 * Pi * fc / fs }, cw { std::cos(w) }, alpha { std::sin(w) / (2.0 * q) };
    const double a0 { 1.0 + alpha / A };
    return { (1.0 + alpha * A) / a0, -2.0 * cw / a0, (1.0 - alpha * A) / a0, -2.0 * cw / a0, (1.0 - alpha / A) / a0 };
}

double MagDb(const Bq &b, double w) noexcept
{
    const double c1 { std::cos(w) }, c2 { std::cos(2.0 * w) };
    const double num { b.b0 * b.b0 + b.b1 * b.b1 + b.b2 * b.b2 + 2.0 * (b.b0 * b.b1 + b.b1 * b.b2) * c1 + 2.0 * b.b0 * b.b2 * c2 };
    const double den { 1.0 + b.a1 * b.a1 + b.a2 * b.a2 + 2.0 * (b.a1 + b.a1 * b.a2) * c1 + 2.0 * b.a2 * c2 };
    return 10.0 * std::log10(std::max(num, 1e-30) / std::max(den, 1e-30));
}

/// Solves the least squares problem min |A g - t| (A: rows × cols) through its normal equations.
void LeastSquares(const double A[FitPoints][GeqBands], const double t[FitPoints], int rows, int cols, double g[GeqBands]) noexcept
{
    double m[GeqBands][GeqBands + 1] {};

    for (int i = 0; i < cols; i++)
    {
        for (int j = 0; j < cols; j++)
        {
            double sum { 0.0 };

            for (int r = 0; r < rows; r++)
                sum += A[r][i] * A[r][j];

            m[i][j] = sum + (i == j ? 1e-6 : 0.0);
        }

        double sum { 0.0 };

        for (int r = 0; r < rows; r++)
            sum += A[r][i] * t[r];

        m[i][cols] = sum;
    }

    for (int c = 0; c < cols; c++)
    {
        int pivot { c };

        for (int r = c + 1; r < cols; r++)
            if (std::abs(m[r][c]) > std::abs(m[pivot][c]))
                pivot = r;

        if (pivot != c)
            for (int k = 0; k <= cols; k++)
                std::swap(m[c][k], m[pivot][k]);

        const double d { m[c][c] };

        if (std::abs(d) < 1e-12)
            continue;

        for (int r = 0; r < cols; r++)
        {
            if (r == c)
                continue;

            const double f { m[r][c] / d };

            for (int k = c; k <= cols; k++)
                m[r][k] -= f * m[c][k];
        }
    }

    for (int i = 0; i < cols; i++)
        g[i] = std::abs(m[i][i]) > 1e-12 ? m[i][cols] / m[i][i] : 0.0;
}

/// Padé's tanh, exact enough below 3.
inline double Tanh(double x) noexcept
{
    x = std::clamp(x, -3.0, 3.0);
    const double x2 { x * x };
    return x * (27.0 + x2) / (27.0 + 9.0 * x2);
}

uint32_t Pow2(size_t n) noexcept
{
    uint32_t p { 1 };

    while (p < n)
        p <<= 1;

    return p;
}

/// Rows of the 16 × 16 Hadamard matrix (Sylvester): the signs of the inputs and outputs.
double HadamardSign(int row, int column) noexcept { return __builtin_popcount(unsigned(row & column)) & 1 ? -1.0 : 1.0; }

/// A smoothed value: approaches its target every sample.
struct Smooth
{
    double now { 0.0 }, target { 0.0 };
    void jump(double v) noexcept { now = target = v; }
};

}

struct Engine::Impl
{
    double fs { 48000.0 };
    Settings s;
    bool fresh { true };

    /* Input */
    Smooth inGain, freezeIn;

    /* Predelay (and the early reflections' and late feed's taps) */
    std::vector<float> pd[2];
    uint32_t pdMask { 0 }, pdW { 0 };
    double pdCur { 0.0 }, pdTarget { 0.0 };
    double erTime[2][ErTaps] {}, erTimeTarget[2][ErTaps] {}, erGainTap[2][ErTaps] {};
    int erSrc[2][ErTaps] {};
    double erLp[2] {}, erCoef { 1.0 };
    Smooth erGain, lateFeed;
    double lateDelay { 0.0 }, lateDelayTarget { 0.0 };

    /* Input diffusion */
    struct Allpass
    {
        std::vector<float> buf;
        uint32_t mask { 0 }, w { 0 };
        int len { 1 };

        double run(double x, double g) noexcept
        {
            const double d { buf[(w - uint32_t(len)) & mask] };
            const double v { x + g * d };
            buf[w] = float(v);
            w = (w + 1) & mask;
            return d - g * v;
        }
    };

    Allpass diff[2][Diffusers];
    Smooth diffG;

    /* The network */
    std::vector<float> lines;
    uint32_t lineCap { 0 }, lineMask { 0 }, lw { 0 };
    double dCur[Lines] {}, dTarget[Lines] {};
    std::vector<float> loopAp;
    uint32_t apCap { 0 }, apMask { 0 };
    int apLen[Lines] {};
    Smooth apG, satK, depth;
    double modC[Lines] {}, modS[Lines] {}, rotC[Lines] {}, rotS[Lines] {};
    double slew { 0.0 };
    double inSign[Lines] {}, outL[Lines] {}, outR[Lines] {};

    /* Absorption: a gain and the octave bells per line */
    int nb { 0 };
    double fc[GeqBands] {}, fitW[FitPoints] {};
    double proto[FitPoints][GeqBands] {};
    double gain[Lines] {};
    double b0[GeqBands][Lines] {}, b1[GeqBands][Lines] {}, b2[GeqBands][Lines] {}, a1[GeqBands][Lines] {}, a2[GeqBands][Lines] {};
    double z1[GeqBands][Lines] {}, z2[GeqBands][Lines] {};
    bool absorptionDirty { true }, frozen { false };
    int sinceDesign { 1 << 20 };

    /* The wet signal */
    Smooth lateGain, width;
    double vLp[2][2] {}, vHp[2] {}, vLpB[3] {}, vLpA[2] {}, vHpCoef { 0.0 };
    EQ::Iir post;
    V2 wet[Chunk] {};

    /* Ducking and gate */
    double duckEnv { 0.0 }, duckAtt { 0.0 }, duckRel { 0.0 };
    double gateEnv { 0.0 }, gateGain { 1.0 };
    int gateHold { 0 };

    /* Output */
    Smooth wetMix, dryMix, outGain, panL, panR, bypass;
};

Engine::Engine(Params &params) : m_params(params) {}

Engine::~Engine() { deactivate(); }

void Engine::activate(double sampleRate, int)
{
    deactivate();
    m_sampleRate = sampleRate;
    m_impl = new Impl;
    Impl &m { *m_impl };
    m.fs = sampleRate;
    const double fs { sampleRate };

    m.pdMask = Pow2(size_t(2.2 * fs) + 64) - 1;
    m.pd[0].assign(m.pdMask + 1, 0.f);
    m.pd[1].assign(m.pdMask + 1, 0.f);

    // Diffusers: lengths in ms, mutually prime-ish
    static constexpr double DiffMs[2][Diffusers] { { 1.13, 1.71, 2.89, 4.31 }, { 1.29, 1.93, 3.07, 4.73 } };

    for (int c = 0; c < 2; c++)
        for (int k = 0; k < Diffusers; k++)
        {
            Impl::Allpass &a { m.diff[c][k] };
            a.len = std::max(1, int(std::lround(DiffMs[c][k] * fs / 1000.0)));
            a.mask = Pow2(size_t(a.len) + 1) - 1;
            a.buf.assign(a.mask + 1, 0.f);
        }

    // The lines: up to 100 ms, and the modulation
    m.lineCap = Pow2(size_t(0.1 * fs) + 256);
    m.lineMask = m.lineCap - 1;
    m.lines.assign(size_t(m.lineCap) * Lines, 0.f);
    m.apCap = Pow2(size_t(0.012 * fs) + 4);
    m.apMask = m.apCap - 1;
    m.loopAp.assign(size_t(m.apCap) * Lines, 0.f);

    for (int i = 0; i < Lines; i++)
    {
        // Line i is fed by the left (even) or the right (odd) and heard on both
        m.inSign[i] = HadamardSign(3, i) * 0.5;
        m.outL[i] = HadamardSign(5, i) * 0.25;
        m.outR[i] = HadamardSign(10, i) * 0.25;
        m.modC[i] = std::cos(2.0 * Pi * i / Lines);
        m.modS[i] = std::sin(2.0 * Pi * i / Lines);
    }

    // The absorption's octave bells (up to 16 kHz, under Nyquist) and the interaction matrix
    m.nb = 0;

    for (int k = 0; k < GeqBands; k++)
        if (31.25 * std::exp2(k) < 0.42 * fs)
            m.fc[m.nb++] = 31.25 * std::exp2(k);

    for (int p = 0; p < 2 * m.nb - 1; p++)
    {
        const double f { 31.25 * std::exp2(0.5 * p) };
        m.fitW[p] = 2.0 * Pi * f / fs;

        for (int k = 0; k < m.nb; k++)
            m.proto[p][k] = MagDb(Bell(m.fc[k], GeqProto, GeqQ, fs), m.fitW[p]) / GeqProto;
    }

    m.slew = 1.0 - std::exp(-1.0 / (0.12 * fs));
    m.duckAtt = 1.0 - std::exp(-1.0 / (0.010 * fs));
    m.duckRel = 1.0 - std::exp(-1.0 / (0.300 * fs));

    // Vintage's band limit: 2nd order low pass at 7.5 kHz, 1st order high pass at 60 Hz
    {
        const double w { 2.0 * Pi * std::min(7500.0, 0.45 * fs) / fs }, alpha { std::sin(w) / (2.0 * 0.7071) }, cw { std::cos(w) };
        const double a0 { 1.0 + alpha };
        m.vLpB[0] = (1.0 - cw) / 2.0 / a0;
        m.vLpB[1] = (1.0 - cw) / a0;
        m.vLpB[2] = (1.0 - cw) / 2.0 / a0;
        m.vLpA[0] = -2.0 * cw / a0;
        m.vLpA[1] = (1.0 - alpha) / a0;
        m.vHpCoef = std::exp(-2.0 * Pi * 60.0 / fs);
    }

    m.post.prepare(fs);
    m_active = true;
    m.fresh = true;
    update();
}

void Engine::deactivate()
{
    delete m_impl;
    m_impl = nullptr;
    m_active = false;
}

void Engine::reset() noexcept
{
    if (!m_impl)
        return;

    Impl &m { *m_impl };
    std::fill(m.pd[0].begin(), m.pd[0].end(), 0.f);
    std::fill(m.pd[1].begin(), m.pd[1].end(), 0.f);
    std::fill(m.lines.begin(), m.lines.end(), 0.f);
    std::fill(m.loopAp.begin(), m.loopAp.end(), 0.f);

    for (auto &channel : m.diff)
        for (Impl::Allpass &a : channel)
            std::fill(a.buf.begin(), a.buf.end(), 0.f);

    std::memset(m.z1, 0, sizeof(m.z1));
    std::memset(m.z2, 0, sizeof(m.z2));
    std::memset(m.vLp, 0, sizeof(m.vLp));
    std::memset(m.vHp, 0, sizeof(m.vHp));
    m.erLp[0] = m.erLp[1] = 0.0;
    m.duckEnv = m.gateEnv = 0.0;
    m.gateGain = 1.0;
    m.post.reset();

    // Glides start from where they're going
    m.fresh = true;
    m_lastGeneration = 0;
}

/* The settings become targets (the processing glides to them) */
void Engine::update() noexcept
{
    Impl &m { *m_impl };
    const Settings s { m_params.settings() };
    const double fs { m.fs };
    m.s = s;

    const double size { std::clamp(s.space, 0.0, 1.0) };
    const bool plate { s.style == Style::Plate }, vintage { s.style == Style::Vintage };

    // Input
    m.inGain.target = DbToGain(s.inputDb);
    m.freezeIn.target = s.freeze ? 0.0 : 1.0;

    // Predelay
    m.pdTarget = PredelayMs(s, m_transport.tempo) * fs / 1000.0;

    // Early reflections: they spread with the size; the distance pushes them back, darker and quieter
    const double erSpan { (7.0 + 70.0 * size) * (1.0 + 0.6 * s.distance) * (plate ? 0.4 : 1.0) };

    for (int c = 0; c < 2; c++)
        for (int j = 0; j < ErTaps; j++)
        {
            const double x { (j + 1.0) / ErTaps };
            const double jitter { 1.0 + 0.12 * std::sin(17.3 * j + 5.1 * c) };
            m.erTimeTarget[c][j] = std::max(1.0, erSpan * std::pow(x, 1.35) * jitter * fs / 1000.0);
            m.erGainTap[c][j] = (j % 3 == 1 ? -1.0 : 1.0) * std::pow(0.82, j) * 0.42;
            m.erSrc[c][j] = (j % 4 == 3) ? 1 - c : c; // Some cross over
        }

    m.erCoef = 1.0 - std::exp(-2.0 * Pi * std::min(16000.0 * (1.0 - 0.75 * s.distance), 0.45 * fs) / fs);
    const double erChar { 0.3 + 0.7 * std::min(1.0, 2.0 * s.character) };
    m.erGain.target = plate ? 0.0 : std::pow(1.0 - s.distance, 1.5) * erChar;

    // The late reverb starts later the farther it is; denser with Thickness and Distance
    m.lateDelayTarget = s.distance * (4.0 + 26.0 * size) * fs / 1000.0;
    m.diffG.target = plate ? 0.72 : 0.45 + 0.28 * std::max(s.thickness, s.distance);
    m.apG.target = plate ? 0.5 + 0.2 * s.thickness : vintage ? 0.25 + 0.3 * s.thickness : 0.5 * s.thickness;
    m.satK.target = s.freeze ? 0.0 : (vintage ? 0.4 : 0.0) + 1.2 * s.thickness;

    // Modulation: none at 0 % character, a chorus at 100 %
    const double c { s.character };
    m.depth.target = (2.0 * c + 10.0 * c * c) * (vintage ? 2.0 : 1.0) * fs / 48000.0;
    const double rate { (0.35 + 1.2 * c) * (vintage ? 1.4 : 1.0) };

    for (int i = 0; i < Lines; i++)
    {
        const double hz { rate * (0.7 + 0.6 * std::fmod(i * 0.381966, 1.0)) };
        m.rotC[i] = std::cos(2.0 * Pi * hz / fs);
        m.rotS[i] = std::sin(2.0 * Pi * hz / fs);
    }

    // The lines' lengths: short ones for small rooms, longer for halls (the order shuffled so left
    // and right get both)
    const double dMin { (4.0 + 26.0 * size) * (plate ? 0.55 : 1.0) }, dMax { (11.0 + 72.0 * size) * (plate ? 0.55 : 1.0) };

    for (int i = 0; i < Lines; i++)
    {
        const int order { (i * 7) % Lines };
        const double ms { dMin * std::pow(dMax / dMin, order / double(Lines - 1)) * (1.0 + 0.04 * std::sin(i * 7.1)) };
        m.dTarget[i] = std::round(std::max(4.0, ms * fs / 1000.0));
        const double apMs { plate ? 2.0 + 5.0 * std::fmod(i * 0.618034, 1.0) : 0.6 + 1.5 * std::fmod(i * 0.618034, 1.0) };
        m.apLen[i] = std::clamp(int(std::lround(apMs * fs / 1000.0)), 1, int(m.apCap) - 2);
    }

    // Loudness: longer tails are louder, only somewhat
    const double t1k { T60(s, 1000.0) };
    m.lateGain.target = 0.9 * std::pow(1.4 / std::max(t1k, 0.1), 0.35);
    m.width.target = s.width;

    // The post EQ
    EQ::Settings eq;

    for (int b = 0; b < PostBands; b++)
        eq.bands[b] = s.post[b];

    m.post.setTargets(eq);

    // Ducking and gate
    m.gateHold = int(s.gateHoldMs * fs / 1000.0);

    // Output
    const double mix { std::clamp(s.mix, 0.0, 1.0) };
    m.wetMix.target = std::min(1.0, 2.0 * mix) * DbToGain(PostAutoGainDb(s));
    m.dryMix.target = std::min(1.0, 2.0 * (1.0 - mix));
    m.outGain.target = DbToGain(s.outputDb);
    m.panL.target = std::min(1.0, 1.0 - s.pan);
    m.panR.target = std::min(1.0, 1.0 + s.pan);
    m.bypass.target = s.bypass ? 1.0 : 0.0;

    m.absorptionDirty = true;

    if (m.fresh)
    {
        // Nothing to glide from
        m.fresh = false;

        for (Smooth *v : { &m.inGain, &m.freezeIn, &m.erGain, &m.lateFeed, &m.diffG, &m.apG, &m.satK, &m.depth,
                           &m.lateGain, &m.width, &m.wetMix, &m.dryMix, &m.outGain, &m.panL, &m.panR, &m.bypass })
            v->jump(v->target);

        m.pdCur = m.pdTarget;
        m.lateDelay = m.lateDelayTarget;
        std::copy(&m.erTimeTarget[0][0], &m.erTimeTarget[0][0] + 2 * ErTaps, &m.erTime[0][0]);
        std::copy(m.dTarget, m.dTarget + Lines, m.dCur);
    }

    m.lateFeed.target = 1.0;
}

namespace
{

/// The absorption of one trip around line @p i: a gain and the bells.
void DesignLine(Engine::Impl &m, int i) noexcept;

}

void Engine::chunk(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept
{
    Impl &m { *m_impl };
    const double fs { m.fs };

    // Absorption: when something moved, at most every 256 samples
    m.sinceDesign += frames;

    if (m.absorptionDirty && m.sinceDesign >= 256)
    {
        m.absorptionDirty = false;
        m.sinceDesign = 0;
        m.frozen = m.s.freeze;

        for (int i = 0; i < Lines; i++)
            DesignLine(m, i);
    }

    // Per chunk glides (about 20 ms)
    const double a { 1.0 - std::exp(-frames / (0.020 * fs)) };

    for (Smooth *v : { &m.erGain, &m.lateFeed, &m.diffG, &m.apG, &m.satK, &m.depth, &m.lateGain, &m.width })
        v->now += (v->target - v->now) * a;

    m.lateDelay += (m.lateDelayTarget - m.lateDelay) * a;

    for (int c = 0; c < 2; c++)
        for (int j = 0; j < ErTaps; j++)
            m.erTime[c][j] += (m.erTimeTarget[c][j] - m.erTime[c][j]) * a;

    // Keep the modulation's phasors on the circle
    for (int i = 0; i < Lines; i++)
    {
        const double r { 1.0 / std::sqrt(m.modC[i] * m.modC[i] + m.modS[i] * m.modS[i]) };
        m.modC[i] *= r;
        m.modS[i] *= r;
    }

    // Per sample glides
    const double sa { 1.0 - std::exp(-1.0 / (0.020 * fs)) };
    const double pdSlew { 1.0 - std::exp(-1.0 / (0.080 * fs)) };
    const bool vintage { m.s.style == Style::Vintage };
    const double diffG { m.diffG.now }, apG { m.apG.now }, satK { m.satK.now }, depth { m.depth.now };
    const double erGain { m.erGain.now }, lateGain { m.lateGain.now }, width { m.width.now };
    int taps[2][ErTaps];

    for (int c = 0; c < 2; c++)
        for (int j = 0; j < ErTaps; j++)
            taps[c][j] = int(std::lround(m.pdCur + m.erTime[c][j]));

    float *const lines { m.lines.data() };
    float *const loopAp { m.loopAp.data() };
    const uint32_t lineMask { m.lineMask }, apMask { m.apMask };

    // Ducking and gate thresholds
    const double gateThreshold { 0.00316 }; // -50 dBFS
    const double gateAtt { 1.0 - std::exp(-1.0 / (0.002 * fs)) }, gateRel { 1.0 - std::exp(-1.0 / (0.080 * fs)) };
    const double envRel { 1.0 - std::exp(-1.0 / (0.050 * fs)) };
    float duck { 0.f };

    for (int n = 0; n < frames; n++)
    {
        m.inGain.now += (m.inGain.target - m.inGain.now) * sa;
        m.freezeIn.now += (m.freezeIn.target - m.freezeIn.now) * sa;
        const double xl { inL[n] * m.inGain.now }, xr { inR[n] * m.inGain.now };
        const double level { std::max(std::abs(xl), std::abs(xr)) };

        // Predelay: written (muted while frozen), read for the early reflections and the late feed
        const double feed { m.freezeIn.now };
        m.pd[0][m.pdW] = float(xl * feed);
        m.pd[1][m.pdW] = float(xr * feed);
        m.pdCur += (m.pdTarget - m.pdCur) * pdSlew;

        double late[2];
        {
            const double d { m.pdCur + m.lateDelay };
            const int di { int(d) };
            const double f { d - di };

            for (int c = 0; c < 2; c++)
            {
                const float *buf { m.pd[c].data() };
                late[c] = buf[(m.pdW - uint32_t(di)) & m.pdMask] * (1.0 - f) + buf[(m.pdW - uint32_t(di) - 1) & m.pdMask] * f;
            }
        }

        double er[2] { 0.0, 0.0 };

        if (erGain > 1e-4)
            for (int c = 0; c < 2; c++)
            {
                double sum { 0.0 };

                for (int j = 0; j < ErTaps; j++)
                    sum += m.erGainTap[c][j] * m.pd[m.erSrc[c][j]][(m.pdW - uint32_t(taps[c][j])) & m.pdMask];

                m.erLp[c] += (sum - m.erLp[c]) * m.erCoef;
                er[c] = m.erLp[c] * erGain;
            }

        m.pdW = (m.pdW + 1) & m.pdMask;

        // Input diffusion
        for (int c = 0; c < 2; c++)
            for (int k = 0; k < Diffusers; k++)
                late[c] = m.diff[c][k].run(late[c], diffG);

        // The network: read (modulated), absorb, diffuse, saturate, listen, mix, feed, write
        double o[Lines];

        for (int i = 0; i < Lines; i++)
        {
            const double d { m.dCur[i] + depth * (1.0 + m.modS[i]) };
            const int di { int(d) };
            const double t { 1.0 - (d - di) };
            const float *line { lines + size_t(i) * m.lineCap };
            const uint32_t base { m.lw - uint32_t(di) - 1 };
            const double xm { line[(base - 1) & lineMask] }, x0 { line[base & lineMask] };
            const double x1 { line[(base + 1) & lineMask] }, x2 { line[(base + 2) & lineMask] };
            const double c1 { 0.5 * (x1 - xm) }, c2 { xm - 2.5 * x0 + 2.0 * x1 - 0.5 * x2 }, c3 { 0.5 * (x2 - xm) + 1.5 * (x0 - x1) };
            o[i] = (((c3 * t + c2) * t + c1) * t + x0) * m.gain[i];
        }

        if (!m.frozen)
            for (int k = 0; k < m.nb; k++)
                for (int i = 0; i < Lines; i++)
                {
                    const double x { o[i] };
                    const double y { m.b0[k][i] * x + m.z1[k][i] };
                    m.z1[k][i] = m.b1[k][i] * x - m.a1[k][i] * y + m.z2[k][i];
                    m.z2[k][i] = m.b2[k][i] * x - m.a2[k][i] * y;
                    o[i] = y;
                }

        {
            const uint32_t aw { m.lw & apMask };

            for (int i = 0; i < Lines; i++)
            {
                float *ap { loopAp + size_t(i) * m.apCap };
                const double d { ap[(aw - uint32_t(m.apLen[i])) & apMask] };
                const double v { o[i] + apG * d };
                ap[aw] = float(v);
                o[i] = d - apG * v;
            }
        }

        if (satK > 0.01)
            for (int i = 0; i < Lines; i++)
                o[i] = Tanh(satK * o[i]) / satK;

        double wl { 0.0 }, wr { 0.0 };

        for (int i = 0; i < Lines; i++)
        {
            wl += m.outL[i] * o[i];
            wr += m.outR[i] * o[i];
        }

        for (int h = 1; h < Lines; h <<= 1)
            for (int i = 0; i < Lines; i += h << 1)
                for (int j = i; j < i + h; j++)
                {
                    const double p { o[j] }, q { o[j + h] };
                    o[j] = p + q;
                    o[j + h] = p - q;
                }

        for (int i = 0; i < Lines; i++)
        {
            const double x { 0.25 * o[i] + m.inSign[i] * late[i & 1] };
            lines[size_t(i) * m.lineCap + (m.lw & lineMask)] = float(x);
        }

        m.lw = (m.lw + 1) & lineMask;

        for (int i = 0; i < Lines; i++)
        {
            const double c { m.modC[i] * m.rotC[i] - m.modS[i] * m.rotS[i] };
            m.modS[i] = m.modS[i] * m.rotC[i] + m.modC[i] * m.rotS[i];
            m.modC[i] = c;
            m.dCur[i] += (m.dTarget[i] - m.dCur[i]) * m.slew;
        }

        // The wet signal: late reverb and reflections, its color and width
        double l { wl * lateGain + er[0] }, r { wr * lateGain + er[1] };

        if (vintage)
        {
            for (int c = 0; c < 2; c++)
            {
                double &x { c ? r : l };
                const double y { m.vLpB[0] * x + m.vLp[c][0] };
                m.vLp[c][0] = m.vLpB[1] * x - m.vLpA[0] * y + m.vLp[c][1];
                m.vLp[c][1] = m.vLpB[2] * x - m.vLpA[1] * y;
                m.vHp[c] = m.vHpCoef * m.vHp[c] + (1.0 - m.vHpCoef) * y;
                x = y - m.vHp[c];
            }
        }

        const double mid { 0.5 * (l + r) }, side { 0.5 * (l - r) * width };
        l = mid + side;
        r = mid - side;

        // Ducking: the wet signal steps back while the input plays
        const double e { level > m.duckEnv ? m.duckAtt : m.duckRel };
        m.duckEnv += (level - m.duckEnv) * e;
        double g { 1.0 };

        if (m.s.ducking > 0.0)
        {
            const double envDb { 20.0 * std::log10(std::max(m.duckEnv, 1e-6)) };
            const double db { -m.s.ducking * std::clamp(envDb + 50.0, 0.0, 50.0) * 0.6 };
            duck = float(std::min(double(duck), db));
            g = DbToGain(db);
        }

        // Auto gate: the tail is cut once the input has been quiet for the hold time
        m.gateEnv = level > m.gateEnv ? level : m.gateEnv + (level - m.gateEnv) * envRel;
        double gate { 1.0 };

        if (m.s.autoGate && !m.s.freeze)
        {
            if (m.gateEnv > gateThreshold)
                m.gateHold = int(m.s.gateHoldMs * fs / 1000.0);
            else if (m.gateHold > 0)
                m.gateHold--;

            const double target { m.gateHold > 0 ? 1.0 : 0.0 };
            m.gateGain += (target - m.gateGain) * (target > m.gateGain ? gateAtt : gateRel);
            gate = m.gateGain;
        }
        else
            m.gateGain = 1.0;

        m.wet[n] = V2 { l * g * gate, r * g * gate };
    }

    duckDb.store(duck, std::memory_order_relaxed);
    gateOpen.store(m.gateGain > 0.5, std::memory_order_relaxed);

    // The post EQ, then the mix
    m.post.process(m.wet, frames);

    for (Smooth *v : { &m.wetMix, &m.dryMix, &m.outGain, &m.panL, &m.panR, &m.bypass })
        v->now += (v->target - v->now) * a;

    const uint32_t written { analyzerWritten.load(std::memory_order_relaxed) };
    float peakIn[2] { inPeak[0].load(std::memory_order_relaxed), inPeak[1].load(std::memory_order_relaxed) };
    float peakOut[2] { outPeak[0].load(std::memory_order_relaxed), outPeak[1].load(std::memory_order_relaxed) };

    for (int n = 0; n < frames; n++)
    {
        const double xl { inL[n] * m.inGain.now }, xr { inR[n] * m.inGain.now };
        const V2 w { m.wet[n] };
        double l { (w[0] * m.wetMix.now + xl * m.dryMix.now) * m.outGain.now * m.panL.now };
        double r { (w[1] * m.wetMix.now + xr * m.dryMix.now) * m.outGain.now * m.panR.now };

        if (m.bypass.now > 1e-6)
        {
            l += (inL[n] - l) * m.bypass.now;
            r += (inR[n] - r) * m.bypass.now;
        }

        const uint32_t at { (written + uint32_t(n)) & (AnalyzerSize - 1) };
        preRing[at] = 0.5f * (inL[n] + inR[n]);
        wetRing[at] = float(0.5 * (w[0] + w[1]));
        postRing[at] = float(0.5 * (l + r));
        peakIn[0] = std::max(peakIn[0], std::abs(inL[n]));
        peakIn[1] = std::max(peakIn[1], std::abs(inR[n]));
        outL[n] = float(l);
        outR[n] = float(r);
        peakOut[0] = std::max(peakOut[0], std::abs(outL[n]));
        peakOut[1] = std::max(peakOut[1], std::abs(outR[n]));
    }

    inPeak[0].store(peakIn[0], std::memory_order_relaxed);
    inPeak[1].store(peakIn[1], std::memory_order_relaxed);
    outPeak[0].store(peakOut[0], std::memory_order_relaxed);
    outPeak[1].store(peakOut[1], std::memory_order_relaxed);
    analyzerWritten.store(written + uint32_t(frames), std::memory_order_release);
}

namespace
{

void DesignLine(Engine::Impl &m, int i) noexcept
{
    if (m.s.freeze)
    {
        // Nothing absorbed: the network is lossless
        m.gain[i] = 1.0;
        return;
    }

    // One trip: the line, its allpass and the modulation's average
    const double trip { m.dTarget[i] + m.apLen[i] + m.depth.target };
    const int nb { m.nb }, points { 2 * nb - 1 };
    double t[FitPoints], mean { 0.0 };

    for (int p = 0; p < points; p++)
    {
        const double f { m.fitW[p] * m.fs / (2.0 * Pi) };
        t[p] = -60.0 * trip / (m.fs * T60(m.s, f));
        mean += t[p];
    }

    mean /= points;

    for (int p = 0; p < points; p++)
        t[p] -= mean;

    // First fit with the prototype's interactions, then again with the bells' own
    double g[GeqBands] {}, A[FitPoints][GeqBands];
    LeastSquares(m.proto, t, points, nb, g);

    for (int k = 0; k < nb; k++)
    {
        g[k] = std::clamp(g[k], -40.0, 40.0);

        if (std::abs(g[k]) < 0.05)
        {
            for (int p = 0; p < points; p++)
                A[p][k] = m.proto[p][k];
            continue;
        }

        const Bq b { Bell(m.fc[k], g[k], GeqQ, m.fs) };

        for (int p = 0; p < points; p++)
            A[p][k] = MagDb(b, m.fitW[p]) / g[k];
    }

    LeastSquares(A, t, points, nb, g);
    m.gain[i] = DbToGain(mean);


    for (int k = 0; k < nb; k++)
    {
        const Bq b { Bell(m.fc[k], std::clamp(g[k], -40.0, 40.0), GeqQ, m.fs) };
        m.b0[k][i] = b.b0;
        m.b1[k][i] = b.b1;
        m.b2[k][i] = b.b2;
        m.a1[k][i] = b.a1;
        m.a2[k][i] = b.a2;
    }
}

}

void Engine::process(const float *inL, const float *inR, float *outL, float *outR, int frames, const Transport *transport) noexcept
{
    if (!m_active || !m_impl)
    {
        if (outL != inL)
            std::copy(inL, inL + frames, outL);

        if (outR != inR)
            std::copy(inR, inR + frames, outR);

        return;
    }

#if defined(__SSE2__)
    // No denormals in the tail
    const unsigned int csr { _mm_getcsr() };
    _mm_setcsr(csr | 0x8040);
#endif

    if (transport && transport->tempo != m_transport.tempo)
    {
        m_transport = *transport;
        tempo.store(m_transport.tempo, std::memory_order_relaxed);
        m_lastGeneration = 0;
    }

    for (int offset = 0; offset < frames; offset += Chunk)
    {
        const uint32_t generation { m_params.generation() };

        if (generation != m_lastGeneration)
        {
            m_lastGeneration = generation;
            update();
        }

        const int n { std::min(Chunk, frames - offset) };
        chunk(inL + offset, inR + offset, outL + offset, outR + offset, n);
    }

#if defined(__SSE2__)
    _mm_setcsr(csr);
#endif
}

}
