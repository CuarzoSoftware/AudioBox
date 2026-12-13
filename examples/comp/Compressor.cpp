/*
 * AudioBox Comp: the processing (see Compressor.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Compressor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace Comp
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr int Block { 256 };           // Frames processed at a time
constexpr int Mask { 16384 - 1 };      // Of the delay lines

inline double DbToGain(double db) noexcept { return std::exp(db * 0.11512925464970229); }
inline double GainToDb(double g) noexcept { return 8.685889638065035 * std::log(std::max(g, 1e-12)); }
inline double Coef(double ms, double rate) noexcept { return 1.0 - std::exp(-1000.0 / (std::max(ms, 1e-3) * rate)); }

inline V2 ToMidSide(V2 x) noexcept { return V2 { 0.5 * (x[0] + x[1]), 0.5 * (x[0] - x[1]) }; }
inline V2 ToLeftRight(V2 x) noexcept { return V2 { x[0] + x[1], x[0] - x[1] }; }

/*
 * The curve: 0 below the knee, (1/R - 1)(d + W/2)²/2W inside it and (1/R - 1)d above it, d being how
 * far over the threshold. Upward styles mirror it under the threshold. Limited by Range.
 */
double Down(double d, double invR, double knee, double range) noexcept
{
    double g;

    if (2.0 * d < -knee)
        g = 0.0;
    else if (knee > 0.0 && 2.0 * std::abs(d) <= knee)
        g = (invR - 1.0) * (d + knee * 0.5) * (d + knee * 0.5) / (2.0 * knee);
    else
        g = (invR - 1.0) * d;

    return std::max(g, -range);
}

double Curve(const Settings &s, const StyleModel &m, double level, double threshold, bool feedbackForm) noexcept
{
    double knee { std::min(s.knee + m.kneeAdd, 96.0) };
    double ratio { std::clamp(s.ratio, 1.0, MaxRatio) };

    if (m.autoRatio)
    {
        // Vocal: the ratio grows with the overshoot, the knee stays soft
        ratio = std::clamp(1.5 + std::max(0.0, level - threshold) / 4.0, 1.5, 8.0);
        knee = std::max(knee, 18.0);
    }

    if (m.variMu)
    {
        // The tubes' gain falls faster the harder they're driven: a ratio that grows with the level
        const double over { std::max(0.0, level - threshold + knee * 0.5) };
        ratio = 1.0 + (ratio - 1.0) * (1.0 - std::exp(-over / 9.0));
    }

    const double invR { ratio >= MaxRatio ? 0.0 : 1.0 / ratio };
    const double d { level - threshold };

    if (m.multiband)
        return Down(d, invR, knee, s.range) - Down(-d, invR, knee, s.range);

    if (m.upward)
        return -Down(-d, invR, knee, s.range);

    // A feedback compressor sees its output: R - 1 dB of reduction per dB over gives R:1 once settled
    if (feedbackForm)
        return Down(d, 2.0 - std::min(1.0 / std::max(invR, 1.0 / 21.0), 21.0), knee, s.range);

    return Down(d, invR, knee, s.range);
}

/// A 2nd order section from the RBJ cookbook (crossovers, all pass).
EQ::Biquad Rbj(int kind, double freq, double rate) noexcept
{
    const double w { 2.0 * Pi * freq / rate }, c { std::cos(w) }, alpha { std::sin(w) / (2.0 * 0.70710678118654752) };
    const double a0 { 1.0 + alpha };
    EQ::Biquad b;

    switch (kind)
    {
    case 0: // Low pass
        b.b0 = b.b2 = (1.0 - c) * 0.5 / a0;
        b.b1 = (1.0 - c) / a0;
        break;
    case 1: // High pass
        b.b0 = b.b2 = (1.0 + c) * 0.5 / a0;
        b.b1 = -(1.0 + c) / a0;
        break;
    default: // All pass
        b.b0 = (1.0 - alpha) / a0;
        b.b1 = -2.0 * c / a0;
        b.b2 = 1.0;
        break;
    }

    b.a1 = -2.0 * c / a0;
    b.a2 = (1.0 - alpha) / a0;
    return b;
}

}

/* --------------------------------------------- Styles -------------------------------------------- */

const char *StyleName(Style style) noexcept
{
    static const char *const names[] { "Clean", "Versatile", "Smooth", "Punch", "Upward", "TTM", "Op-El", "Vari-Mu",
                                       "Classic", "Opto", "Vocal", "Mastering", "Bus", "Pumping" };
    return names[std::clamp(int(style), 0, int(Style::Count) - 1)];
}

const char *StyleCategory(Style style) noexcept
{
    return style <= Style::TTM ? "Modern" : style <= Style::Opto ? "Classic" : "Utility";
}

const char *StyleDescription(Style style) noexcept
{
    switch (style)
    {
    case Style::Clean: return "Allround, low distortion, feedforward and program dependent";
    case Style::Versatile: return "Punchy with longer attacks, tight and smooth with short ones";
    case Style::Smooth: return "Smooth at all times: glue with low ratios and longer times";
    case Style::Punch: return "Traditional, analog-like compression";
    case Style::Upward: return "Raises what's under the threshold";
    case Style::TTM: return "To the max: three bands compressed up and down";
    case Style::OpEl: return "Effortless opto-like tube compression, smooth and warm";
    case Style::VariMu: return "Feedback tubes: the ratio grows with the level";
    case Style::Classic: return "Vintage, feedback, very program dependent";
    case Style::Opto: return "Relatively slow, very soft knee, more linear";
    case Style::Vocal: return "Automatic knee and ratio: just set the threshold";
    case Style::Mastering: return "As transparent as possible, still catches transients";
    case Style::Bus: return "Glue for buses, drums and mixes";
    case Style::Pumping: return "Deep, over-the-top pumping";
    default: return "";
    }
}

const char *CharacterName(Character character) noexcept
{
    static const char *const names[] { "Off", "Tube", "Diode", "Bright" };
    return names[std::clamp(int(character), 0, int(Character::Count) - 1)];
}

const char *LinkModeName(LinkMode mode) noexcept
{
    static const char *const names[] { "Mid", "Side", "M>S", "S>M" };
    return names[std::clamp(int(mode), 0, int(LinkMode::Count) - 1)];
}

const char *ScInputName(ScInput input) noexcept
{
    return input == ScInput::External ? "External" : "Internal";
}

const StyleModel &Model(Style style) noexcept
{
    static const StyleModel models[] {
        // feedback rms knee+ pAttack pRelease smooth attackX releaseX color opto pump up multi autoR variMu
        { false, 0.0,  0.0, 0.3, 0.5, 0.0,  1.0, 1.0, 0.0,  false, false, false, false, false, false }, // Clean
        { false, 0.0,  0.0, 0.5, 0.4, -1.0, 1.0, 1.0, 0.0,  false, false, false, false, false, false }, // Versatile
        { false, 8.0,  6.0, 0.0, 0.7, 15.0, 1.5, 1.3, 0.0,  false, false, false, false, false, false }, // Smooth
        { false, 3.0,  0.0, 0.2, 0.3, 0.0,  1.0, 1.0, 0.0,  false, false, false, false, false, false }, // Punch
        { false, 4.0,  0.0, 0.2, 0.3, 0.0,  1.0, 1.0, 0.0,  false, false, true,  false, false, false }, // Upward
        { false, 2.0,  0.0, 0.2, 0.2, 0.0,  1.0, 1.0, 0.0,  false, false, false, true,  false, false }, // TTM
        { true,  10.0, 10.0, 0.0, 0.3, 0.0, 1.5, 1.0, 0.35, true,  false, false, false, false, false }, // Op-El
        { true,  6.0,  12.0, 0.2, 0.5, 0.0, 1.0, 1.0, 0.25, false, false, false, false, false, true  }, // Vari-Mu
        { true,  0.0,  0.0, 0.5, 0.9, 0.0,  1.0, 1.0, 0.0,  false, false, false, false, false, false }, // Classic
        { false, 15.0, 24.0, 0.0, 0.3, 0.0, 2.0, 1.0, 0.0,  true,  false, false, false, false, false }, // Opto
        { false, 5.0,  0.0, 0.3, 0.5, 0.0,  1.0, 1.0, 0.0,  false, false, false, false, true,  false }, // Vocal
        { false, 2.0,  0.0, 0.2, 0.5, 4.0,  1.0, 1.0, 0.0,  false, false, false, false, false, false }, // Mastering
        { false, 0.0,  0.0, 0.3, 0.8, 0.0,  1.0, 1.0, 0.0,  false, false, false, false, false, false }, // Bus
        { false, 0.0,  0.0, 0.0, 0.0, 0.0,  1.0, 1.0, 0.0,  false, true,  false, false, false, false }, // Pumping
    };

    return models[std::clamp(int(style), 0, int(Style::Count) - 1)];
}

/* ------------------------------------------- Parameters ------------------------------------------ */

double NormFromTime(double ms, double min, double max) noexcept
{
    return std::clamp(std::log(std::max(ms, min) / min) / std::log(max / min), 0.0, 1.0);
}

double TimeFromNorm(double norm, double min, double max) noexcept
{
    return min * std::pow(max / min, std::clamp(norm, 0.0, 1.0));
}

double NormFromRatio(double ratio) noexcept { return NormFromTime(ratio, 1.0, MaxRatio); }
double RatioFromNorm(double norm) noexcept { return TimeFromNorm(norm, 1.0, MaxRatio); }

const EQ::ParamInfo &Info(int index) noexcept
{
    static const std::vector<EQ::ParamInfo> table = [] {
        std::vector<EQ::ParamInfo> t(Param::Count);
        auto global = [&](int i, const char *name, const char *module, double min, double max, double def, bool stepped) {
            EQ::ParamInfo &p { t[size_t(i)] };
            std::snprintf(p.name, sizeof(p.name), "%s", name);
            std::snprintf(p.module, sizeof(p.module), "%s", module);
            p.min = min;
            p.max = max;
            p.def = def;
            p.stepped = stepped;
        };

        global(Param::Style, "Style", "Compressor", 0.0, int(Style::Count) - 1, 0.0, true);
        global(Param::Threshold, "Threshold", "Compressor", -60.0, 0.0, -18.0, false);
        global(Param::Ratio, "Ratio", "Compressor", 1.0, MaxRatio, 4.0, false);
        global(Param::Knee, "Knee", "Compressor", 0.0, 72.0, 12.0, false);
        global(Param::Range, "Range", "Compressor", 0.0, 60.0, 60.0, false);
        global(Param::Attack, "Attack", "Compressor", 0.005, 250.0, 10.0, false);
        global(Param::Release, "Release", "Compressor", 10.0, 2500.0, 80.0, false);
        global(Param::AutoRelease, "Auto Release", "Compressor", 0.0, 1.0, 0.0, true);
        global(Param::Lookahead, "Lookahead", "Compressor", 0.0, 20.0, 0.0, false);
        global(Param::Hold, "Hold", "Compressor", 0.0, 500.0, 0.0, false);
        global(Param::Character, "Character", "Character", 0.0, int(Character::Count) - 1, 0.0, true);
        global(Param::Drive, "Drive", "Character", 0.0, 1.0, 0.5, false);
        global(Param::CharacterPost, "Character Post", "Character", 0.0, 1.0, 1.0, true);
        global(Param::WetGain, "Wet Gain", "Output", -36.0, 36.0, 0.0, false);
        global(Param::AutoGain, "Auto Gain", "Output", 0.0, 1.0, 0.0, true);
        global(Param::WetBalance, "Wet Mid/Side Balance", "Output", -1.0, 1.0, 0.0, false);
        global(Param::DryGain, "Dry Gain", "Output", DryOff, 36.0, DryOff, false);
        global(Param::AutoThreshold, "Auto Threshold", "Compressor", 0.0, 1.0, 0.0, true);
        global(Param::ScInput, "Side Chain Input", "Side Chain", 0.0, int(ScInput::Count) - 1, 0.0, true);
        global(Param::ScLevel, "Side Chain Level", "Side Chain", -36.0, 36.0, 0.0, false);
        global(Param::ScAudition, "Side Chain Audition", "Side Chain", 0.0, 1.0, 0.0, true);
        global(Param::StereoLink, "Stereo Link", "Side Chain", 0.0, 2.0, 1.0, false);
        global(Param::LinkMode, "Stereo Link Mode", "Side Chain", 0.0, int(LinkMode::Count) - 1, 0.0, true);
        global(Param::InputGain, "Input Gain", "Output", -36.0, 36.0, 0.0, false);
        global(Param::OutputGain, "Output Gain", "Output", -36.0, 36.0, 0.0, false);
        global(Param::LookaheadMax, "Maximum Lookahead", "Compressor", 0.0, LookaheadMaxCount - 1, LookaheadMaxCount - 1, true);
        global(Param::Oversampling, "Oversampling", "Output", 0.0, OversamplingCount - 1, 0.0, true);
        global(Param::Bypass, "Bypass", "Output", 0.0, 1.0, 0.0, true);

        // The side chain EQ: AudioBox EQ's bands
        for (int b = 0; b < ScBands; b++)
            for (int k = 0; k < EQ::Param::BandParams; k++)
            {
                EQ::ParamInfo &p { t[size_t(Param::Of(b, k))] };
                p = EQ::Info(EQ::Param::Of(b, k));
                std::snprintf(p.name, sizeof(p.name), "SC EQ %d %s", b + 1, EQ::Info(EQ::Param::Of(b, k)).name + std::strlen(b < 9 ? "Band 1 " : "Band 10 "));
                std::snprintf(p.module, sizeof(p.module), "Side Chain EQ %d", b + 1);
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
    if (index < 0 || index >= Param::Count)
        return;

    const EQ::ParamInfo &info { Info(index) };
    value = std::clamp(value, info.min, info.max);

    if (info.stepped)
        value = std::round(value);

    if (m_values[index].exchange(value, std::memory_order_relaxed) != value)
        m_generation.fetch_add(1, std::memory_order_release);
}

EQ::Band Params::band(int index) const noexcept
{
    using namespace EQ;
    Band b;
    b.used = get(Comp::Param::Of(index, EQ::Param::Used)) > 0.5;
    b.enabled = get(Comp::Param::Of(index, EQ::Param::Enabled)) > 0.5;
    b.shape = Shape(int(get(Comp::Param::Of(index, EQ::Param::Shape))));
    b.slope = int(get(Comp::Param::Of(index, EQ::Param::Slope)));
    b.freq = FreqFromNorm(get(Comp::Param::Of(index, EQ::Param::Freq)));
    b.gain = get(Comp::Param::Of(index, EQ::Param::Gain));
    b.q = QFromNorm(get(Comp::Param::Of(index, EQ::Param::Q)));
    b.placement = Placement(int(get(Comp::Param::Of(index, EQ::Param::Placement))));

    // No brickwalls: the side chain runs the minimum phase filters
    if (!SlopeAllowed(b.shape, b.slope) || b.slope == BrickwallSlope)
        b.slope = DefaultSlope(b.shape);

    return b;
}

Settings Params::settings() const noexcept
{
    Settings s;
    s.style = Style(int(get(Param::Style)));
    s.threshold = get(Param::Threshold);
    s.ratio = get(Param::Ratio);
    s.knee = get(Param::Knee);
    s.range = get(Param::Range);
    s.attack = get(Param::Attack);
    s.release = get(Param::Release);
    s.autoRelease = get(Param::AutoRelease) > 0.5;
    s.lookaheadMax = int(get(Param::LookaheadMax));
    s.lookahead = std::min(get(Param::Lookahead), LookaheadMaxMs[std::clamp(s.lookaheadMax, 0, LookaheadMaxCount - 1)]);
    s.hold = get(Param::Hold);
    s.character = Character(int(get(Param::Character)));
    s.drive = get(Param::Drive);
    s.characterPost = get(Param::CharacterPost) > 0.5;
    s.wetGain = get(Param::WetGain);
    s.autoGain = get(Param::AutoGain) > 0.5;
    s.wetBalance = get(Param::WetBalance);
    s.dryGain = get(Param::DryGain);
    s.autoThreshold = get(Param::AutoThreshold) > 0.5;
    s.scInput = ScInput(int(get(Param::ScInput)));
    s.scLevel = get(Param::ScLevel);
    s.audition = get(Param::ScAudition) > 0.5;
    s.stereoLink = get(Param::StereoLink);
    s.linkMode = LinkMode(int(get(Param::LinkMode)));
    s.inputGain = get(Param::InputGain);
    s.outputGain = get(Param::OutputGain);
    s.oversampling = int(get(Param::Oversampling));
    s.bypass = get(Param::Bypass) > 0.5;

    for (int b = 0; b < ScBands; b++)
        s.scBands[b] = band(b);

    return s;
}

double StaticGain(const Settings &settings, double levelDb, double thresholdDb) noexcept
{
    return Curve(settings, Model(settings.style), levelDb, thresholdDb, false);
}

double AutoGainDb(const Settings &s) noexcept
{
    const StyleModel &m { Model(s.style) };

    if (m.multiband)
        return 0.0;

    // Half of what the curve takes from a full scale peak (or gives a quiet passage, upward), a bit
    // less with longer attacks that let the transients through
    double makeup { m.upward ? -0.5 * StaticGain(s, s.threshold - 30.0, s.threshold) : -0.5 * StaticGain(s, 0.0, s.threshold) };
    makeup *= 1.0 - 0.25 * std::clamp(std::log10(std::max(s.attack, 0.1) / 0.1) / 3.4, 0.0, 1.0);
    return std::clamp(makeup, -24.0, 24.0);
}

/* ------------------------------------------- Helpers --------------------------------------------- */

double Engine::MovingMin::push(double v, int window) noexcept
{
    // A monotonic queue: values that can never be the minimum again leave
    while (head != tail && value[(tail - 1) & (Capacity - 1)] >= v)
        tail = (tail - 1) & (Capacity - 1);

    value[tail] = v;
    index[tail] = count;
    tail = (tail + 1) & (Capacity - 1);

    while (index[head] <= count - window)
        head = (head + 1) & (Capacity - 1);

    count++;
    return value[head];
}

void Engine::Biquad2::set(const EQ::Biquad &bq) noexcept
{
    b0 = V2 { bq.b0, bq.b0 };
    b1 = V2 { bq.b1, bq.b1 };
    b2 = V2 { bq.b2, bq.b2 };
    a1 = V2 { bq.a1, bq.a1 };
    a2 = V2 { bq.a2, bq.a2 };
}

void Engine::Crossover::design(double rate) noexcept
{
    for (int i = 0; i < 2; i++)
    {
        lp1[i].set(Rbj(0, 90.0, rate));
        hp1[i].set(Rbj(1, 90.0, rate));
        lp2[i].set(Rbj(0, 2500.0, rate));
        hp2[i].set(Rbj(1, 2500.0, rate));
    }

    // An LR4 crossover's sum (LP² + HP² of Butterworth sections) is a 2nd order all pass with the
    // same poles: the low band goes through the upper crossover's, to stay in phase with the others
    ap[0].set(Rbj(2, 2500.0, rate));
    ap[1].set(Rbj(2, 2500.0, rate));
    reset();
}

void Engine::Crossover::split(V2 x, V2 bands[3]) noexcept
{
    const V2 low { lp1[1].run(lp1[0].run(x)) };
    const V2 rest { hp1[1].run(hp1[0].run(x)) };
    bands[1] = lp2[1].run(lp2[0].run(rest));
    bands[2] = hp2[1].run(hp2[0].run(rest));

    bands[0] = ap[0].run(low);
}

void Engine::Crossover::reset() noexcept
{
    for (int i = 0; i < 2; i++)
    {
        lp1[i].reset();
        hp1[i].reset();
        lp2[i].reset();
        hp2[i].reset();
        ap[i].reset();
    }
}

void Engine::Saturator::prepare(double sampleRate) noexcept
{
    rate = sampleRate;
    dcCoef = std::exp(-2.0 * Pi * 5.0 / sampleRate);
    shelf = 1.0 - std::exp(-2.0 * Pi * 2500.0 / sampleRate);
    reset();
}

void Engine::Saturator::process(V2 *x, int frames, Character character, double drive, double color) noexcept
{
    if (character == Character::Off)
    {
        if (color <= 0.0)
            return;

        // The tube styles' own coloring: a light Tube
        character = Character::Tube;
        drive = color;
    }

    // Drive 0 … 1: 0 to 24 dB into the curve, the level brought back after it (small signals pass
    // unchanged, loud ones saturate more as it grows)
    const double k { DbToGain(drive * 24.0) }, inv { 1.0 / k };
    constexpr double Bias { 0.25 };
    const double tb { std::tanh(Bias) }, norm { 1.0 / (1.0 - tb * tb) };

    for (int i = 0; i < frames; i++)
    {
        V2 v { x[i] };

        if (character == Character::Bright)
        {
            // Highs lifted (≈ +6 dB) into the curve, lowered after it: the harmonics come out brighter
            pre += (v - pre) * shelf;
            v = v + (v - pre);
        }

        for (int c = 0; c < 2; c++)
        {
            const double u { v[c] * k };
            double y;

            switch (character)
            {
            case Character::Tube: y = (std::tanh(u + Bias) - tb) * norm; break;          // Asymmetric: even harmonics
            case Character::Diode: y = u > 0.0 ? u / std::sqrt(1.0 + u * u) : std::tanh(u); break; // Harder on top
            default: y = std::tanh(u); break;
            }

            v[c] = y * inv;
        }

        if (character == Character::Bright)
        {
            de += (v - de) * shelf;
            v = de + (v - de) * 0.5;
        }

        // No DC from the asymmetric curves
        const V2 out { v - dcIn + dc * dcCoef };
        dcIn = v;
        dc = out;
        x[i] = out;
    }
}

/* -------------------------------------------- Engine --------------------------------------------- */

Engine::Engine(Params &params) : m_params(params)
{
    m_audioDelay = new V2[DelaySize] {};
    m_dryDelay = new V2[DelaySize] {};
    m_gainDelay = new V2[DelaySize] {};
}

Engine::~Engine()
{
    deactivate();
    delete[] m_audioDelay;
    delete[] m_dryDelay;
    delete[] m_gainDelay;
}

void Engine::activate(double sampleRate, int maxFrames)
{
    deactivate();
    m_sampleRate = sampleRate;
    m_maxFrames = maxFrames;
    m_scEq.prepare(sampleRate);
    m_oversampler.prepare(sampleRate, Block);
    m_dryOversampler.prepare(sampleRate, Block);
    m_xoAudio.design(sampleRate);
    m_xoSc.design(sampleRate);

    for (V2 **buffer : { &m_x, &m_sc, &m_dry, &m_gain, &m_wet })
        *buffer = new V2[Block] {};

    m_stages = -1; // The oversampler and the saturator are prepared by update()

    for (int i = 0; i < OversamplingCount; i++)
        m_oversamplingLatency[i] = int(std::lround(EQ::Oversampler::Latency(sampleRate, i)));

    m_generation = 0;
    m_active = true;
    reset();
}

void Engine::deactivate()
{
    if (!m_active)
        return;

    for (V2 **buffer : { &m_x, &m_sc, &m_dry, &m_gain, &m_wet })
    {
        delete[] *buffer;
        *buffer = nullptr;
    }

    m_active = false;
}

void Engine::reset() noexcept
{
    m_scEq.reset();
    m_oversampler.reset();
    m_dryOversampler.reset();
    m_xoAudio.reset();
    m_xoSc.reset();
    m_saturator.reset();

    for (int c = 0; c < 2; c++)
    {
        m_env[c].reset();
        m_window[c].reset();
        m_feedback[c] = 0.0;

        for (int b = 0; b < 3; b++)
        {
            m_bandEnv[b][c].reset();
            m_bandWindow[b][c].reset();
        }
    }

    std::fill(m_audioDelay, m_audioDelay + DelaySize, V2 { 0.0, 0.0 });
    std::fill(m_dryDelay, m_dryDelay + DelaySize, V2 { 0.0, 0.0 });
    std::fill(m_gainDelay, m_gainDelay + DelaySize, V2 { 1.0, 1.0 });
    m_loudness = DbToGain(-36.0);
}

int Engine::latency(int lookaheadMax, int oversampling) const noexcept
{
    const int lookahead { int(std::lround(LookaheadMaxMs[std::clamp(lookaheadMax, 0, LookaheadMaxCount - 1)] * m_sampleRate / 1000.0)) };
    return lookahead + m_oversamplingLatency[std::clamp(oversampling, 0, OversamplingCount - 1)];
}

int Engine::latency() const noexcept
{
    return latency(int(m_params.get(Param::LookaheadMax)), int(m_params.get(Param::Oversampling)));
}

void Engine::update() noexcept
{
    const uint32_t generation { m_params.generation() };

    if (generation == m_generation)
        return;

    m_generation = generation;
    const Style before { m_s.style };
    m_s = m_params.settings();
    m_model = Model(m_s.style);
    const double fs { m_sampleRate };

    if (m_s.style != before)
        for (int c = 0; c < 2; c++)
        {
            m_env[c].reset();

            for (int b = 0; b < 3; b++)
                m_bandEnv[b][c].reset();
        }

    m_attackMs = std::max(m_s.attack * m_model.attackScale, 0.005);
    m_releaseMs = m_s.release * m_model.releaseScale;
    m_kneeDb = m_s.knee + m_model.kneeAdd;
    m_rmsCoef = m_model.rmsMs > 0.0 ? Coef(m_model.rmsMs, fs) : 0.0;
    m_sustainCoef = Coef(300.0, fs);
    m_optoCoef = Coef(1500.0, fs);
    m_loudnessCoef = Coef(3000.0, fs);
    m_holdSamples = int(m_s.hold * fs / 1000.0);

    // Versatile: a second pole that smooths short attacks (and gets out of the way of long ones)
    const double smooth { m_model.smoothMs < 0.0 ? (m_attackMs < 3.0 ? 3.0 - m_attackMs : 0.0) : m_model.smoothMs };
    m_smoothCoef = smooth > 0.0 ? Coef(smooth, fs) : 1.0;

    m_lookaheadMax = int(std::lround(LookaheadMaxMs[std::clamp(m_s.lookaheadMax, 0, LookaheadMaxCount - 1)] * fs / 1000.0));
    m_lookahead = std::min(int(std::lround(m_s.lookahead * fs / 1000.0)), m_lookaheadMax);

    // The side chain EQ: AudioBox EQ's minimum phase filters
    EQ::Settings eq;

    for (int b = 0; b < ScBands; b++)
        eq.bands[b] = m_s.scBands[b];

    m_scEq.setTargets(eq);

    if (std::clamp(m_s.oversampling, 0, OversamplingCount - 1) != m_stages)
    {
        m_stages = std::clamp(m_s.oversampling, 0, OversamplingCount - 1);
        m_oversampler.setStages(std::max(m_stages, 1));
        m_oversampler.reset();
        m_dryOversampler.setStages(std::max(m_stages, 1));
        m_dryOversampler.reset();
        m_saturator.prepare(fs * double(1 << m_stages));
    }
}

double Engine::detect(Envelope &env, double x, double coef) const noexcept
{
    if (coef <= 0.0)
        return std::abs(x);

    env.rms += coef * (x * x - env.rms);
    return std::sqrt(std::max(env.rms, 0.0));
}

double Engine::targetGain(double levelDb, double thresholdDb) const noexcept
{
    return Curve(m_s, m_model, levelDb, thresholdDb, m_model.feedback);
}

double Engine::step(Envelope &env, double target, double feedbackLimit) noexcept
{
    const double fs { m_sampleRate };
    const double reduction { std::max(0.0, -env.gain) };
    env.sustain += m_sustainCoef * (reduction - env.sustain);
    env.optoPeak = std::max(reduction, env.optoPeak + m_optoCoef * (reduction - env.optoPeak));

    if (target < env.gain)
    {
        // Attack: faster the further it has to go, in program dependent styles
        double ms { m_attackMs / (1.0 + m_model.programAttack * std::clamp((env.gain - target) / 6.0, 0.0, 4.0)) };

        if (m_model.opto)
            ms = std::max(ms, 2.0); // A light cell isn't instant

        double k { Coef(ms, fs) };

        if (m_model.feedback)
            k = std::min(k, feedbackLimit);

        env.gain += k * (target - env.gain);
        env.hold = m_holdSamples;
        env.releasePhase = 0.0;
    }
    else if (env.hold > 0)
        env.hold--;
    else
    {
        double ms { m_releaseMs };

        // Sustained reduction releases slower, a transient's faster
        if (m_model.programRelease > 0.0)
        {
            ms *= 1.0 + m_model.programRelease * std::clamp(env.sustain / 6.0, 0.0, 3.0);
            ms *= 1.0 - 0.5 * m_model.programRelease * std::clamp((reduction - env.sustain) / 10.0, 0.0, 1.0);
        }

        // Auto Release: short for what was brief, long for what lasted (the knob scales both)
        if (m_s.autoRelease)
            ms *= std::clamp(0.25 + env.sustain / 4.0, 0.25, 4.0);

        // An opto cell: the first half quickly, the rest slowly
        if (m_model.opto)
            ms *= reduction > 0.5 * env.optoPeak ? 0.4 : 4.0;

        // Pumping: starts slow and speeds up, so the level swells back
        if (m_model.pumping)
        {
            env.releasePhase += 1000.0 / (std::max(m_releaseMs, 1.0) * fs);
            ms *= 2.5 / (1.0 + 6.0 * env.releasePhase * env.releasePhase);
        }

        double k { Coef(ms, fs) };

        if (m_model.feedback)
            k = std::min(k, feedbackLimit);

        env.gain += k * (target - env.gain);
    }

    env.smooth += m_smoothCoef * (env.gain - env.smooth);
    return env.smooth;
}

void Engine::process(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames) noexcept
{
    if (!m_active)
        return;

    update();
    externalConnected.store(scL != nullptr, std::memory_order_relaxed);

    for (int offset = 0; offset < frames; offset += Block)
    {
        const int n { std::min(Block, frames - offset) };
        chunk(inL + offset, inR + offset, scL ? scL + offset : nullptr, scR ? scR + offset : nullptr, outL + offset, outR + offset, n);
    }
}

void Engine::chunk(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int n) noexcept
{
    const double fs { m_sampleRate };
    const Settings &s { m_s };
    const double smoothing { Coef(15.0, fs) };
    // The dry signal: as late as the audio's lookahead, and through the same oversampling filters
    // as the wet one (their phase, not only their delay: parallel compression doesn't comb)
    const int dryDelay { m_lookaheadMax };
    const bool midSide { s.stereoLink > 1.0 };
    const double link { std::min(s.stereoLink, 1.0) }, beyond { std::clamp(s.stereoLink - 1.0, 0.0, 1.0) };
    const bool onMid { s.linkMode == LinkMode::Mid || s.linkMode == LinkMode::MidToSide };
    const bool compressMid { s.linkMode == LinkMode::Mid || s.linkMode == LinkMode::SideToMid };
    const double inTarget { DbToGain(s.inputGain) }, scTarget { DbToGain(s.scLevel) };

    /* The input, the dry signal (everything's latency behind) and the side chain */
    double inGain { m_inGain }, scGain { m_scGain };
    const bool external { s.scInput == ScInput::External && scL };
    V2 *aud { m_wet }; // The audition: the side chain as it is before going mid/side (m_wet is free until later)

    for (int i = 0; i < n; i++)
    {
        inGain += (inTarget - inGain) * smoothing;
        scGain += (scTarget - scGain) * smoothing;
        const V2 raw { double(inL[i]), double(inR[i]) };
        m_dryDelay[m_dryPos & Mask] = raw;
        m_dry[i] = m_dryDelay[(m_dryPos - dryDelay) & Mask];
        m_dryPos++;
        m_x[i] = raw * inGain;
        m_sc[i] = (external ? V2 { double(scL[i]), double(scR ? scR[i] : scL[i]) } : m_x[i]) * scGain;
    }

    m_inGain = inGain;
    m_scGain = scGain;

    if (m_stages > 0)
    {
        m_dryOversampler.up(m_dry, n);
        m_dryOversampler.down(m_dry, n);
    }
    m_scEq.process(m_sc, n);

    for (int i = 0; i < n; i++)
    {
        aud[i] = m_sc[i];
        scRing[m_scPos++ & (ScRingSize - 1)] = float(0.5 * (m_sc[i][0] + m_sc[i][1]));
    }

    scWritten.store(m_scPos, std::memory_order_release);

    // Auto Threshold: relative to the program's loudness (-18 dB RMS is where it stays put)
    double threshold { s.threshold };

    if (s.autoThreshold)
    {
        for (int i = 0; i < n; i++)
        {
            const V2 v { m_sc[i] };
            m_loudness += m_loudnessCoef * (0.5 * (v[0] * v[0] + v[1] * v[1]) - m_loudness);
        }

        threshold += std::clamp(10.0 * std::log10(std::max(m_loudness, 1e-10)) + 18.0, -30.0, 30.0);
    }

    thresholdNow.store(float(threshold), std::memory_order_relaxed);

    if (midSide)
        for (int i = 0; i < n; i++)
        {
            m_x[i] = ToMidSide(m_x[i]);
            m_sc[i] = ToMidSide(m_sc[i]);
        }

    /* The audio, the maximum lookahead behind */
    for (int i = 0; i < n; i++)
    {
        m_audioDelay[m_audioPos & Mask] = m_x[i];
        m_x[i] = m_audioDelay[(m_audioPos - m_lookaheadMax) & Mask];
        m_audioPos++;
    }

    /* The gain */
    const double slope { std::min(s.ratio, 21.0) - 1.0 };
    const double feedbackLimit { 1.5 / (1.0 + slope) };
    const int window { m_lookahead + 1 };

    // The gain waits for the audio: the lookahead it doesn't use, and the upsampler's share of the
    // oversampling's delay (the audio goes through it, the gain doesn't)
    const int gainDelay { m_lookaheadMax - m_lookahead + (m_oversamplingLatency[std::max(m_stages, 0)] + 1) / 2 };
    double levelMax { -200.0 }, changeMax { 0.0 };

    // The linked level of the two detector values
    const auto linked { [&](double a, double b, double &out0, double &out1) {
        if (!midSide)
        {
            const double m { std::max(a, b) };
            out0 = a + link * (m - a);
            out1 = b + link * (m - b);
        }
        else
        {
            const double m { std::max(a, b) }, own { onMid ? a : b };
            out0 = out1 = m + beyond * (own - m);
        }
    } };

    // Mid/side beyond 100 %: the gain goes to one of them, less and less to the other
    const auto spread { [&](double g0, double &gMid, double &gSide) {
        if (!midSide)
            return;

        gMid = compressMid ? g0 : g0 * (1.0 - beyond);
        gSide = compressMid ? g0 * (1.0 - beyond) : g0;
    } };

    if (!m_model.multiband)
    {
        for (int i = 0; i < n; i++)
        {
            const V2 v { m_sc[i] };
            double lv[2];

            for (int c = 0; c < 2; c++)
                lv[c] = detect(m_env[c], m_model.feedback ? m_feedback[c] : v[c], m_rmsCoef);

            double d0, d1;
            linked(lv[0], lv[1], d0, d1);
            const double db[2] { GainToDb(d0), GainToDb(d1) };
            double g[2];

            for (int c = 0; c < 2; c++)
            {
                double target { targetGain(db[c], threshold) };

                if (m_lookahead > 0)
                    target = m_window[c].push(target, window);

                g[c] = step(m_env[c], target, feedbackLimit);
            }

            if (midSide)
                spread(g[0], g[0], g[1]);

            const V2 lin { DbToGain(g[0]), DbToGain(g[1]) };

            if (m_model.feedback)
                for (int c = 0; c < 2; c++)
                    m_feedback[c] = std::abs(v[c]) * lin[c];

            m_gainDelay[m_gainPos & Mask] = lin;
            m_gain[i] = m_gainDelay[(m_gainPos - gainDelay) & Mask];
            m_gainPos++;

            levelMax = std::max({ levelMax, db[0], db[1] });

            for (const double change : g)
                if (std::abs(change) > std::abs(changeMax))
                    changeMax = change;
        }
    }
    else
    {
        // TTM: three bands, each up and down; their gains applied here (the audio's lookahead is the maximum)
        for (int i = 0; i < n; i++)
        {
            V2 sb[3], ab[3];
            m_xoSc.split(m_sc[i], sb);
            m_xoAudio.split(m_x[i], ab);
            V2 sum { 0.0, 0.0 };

            for (int b = 0; b < 3; b++)
            {
                double lv[2];

                for (int c = 0; c < 2; c++)
                    lv[c] = detect(m_bandEnv[b][c], sb[b][c], m_rmsCoef);

                double d0, d1;
                linked(lv[0], lv[1], d0, d1);
                const double db[2] { GainToDb(d0), GainToDb(d1) };
                double g[2];

                for (int c = 0; c < 2; c++)
                {
                    double target { targetGain(db[c], threshold) };

                    if (m_lookaheadMax > 0)
                        target = m_bandWindow[b][c].push(target, m_lookaheadMax + 1);

                    g[c] = step(m_bandEnv[b][c], target, feedbackLimit);
                }

                if (midSide)
                    spread(g[0], g[0], g[1]);

                sum += ab[b] * V2 { DbToGain(g[0]), DbToGain(g[1]) };
                levelMax = std::max({ levelMax, db[0], db[1] });

                for (const double change : g)
                    if (std::abs(change) > std::abs(changeMax))
                        changeMax = change;
            }

            m_x[i] = sum;
            m_gain[i] = V2 { 1.0, 1.0 };
        }
    }

    gainNow.store(float(changeMax), std::memory_order_relaxed);
    levelNow.store(float(levelMax), std::memory_order_relaxed);

    /* The wet signal: the gain and the character, oversampled if asked */
    const bool pre { s.character != Character::Off && !s.characterPost };
    const Character post { pre ? Character::Off : s.character };
    const double color { s.character == Character::Off ? m_model.color : 0.0 };

    const auto wet { [&](V2 *x, const V2 *gain, int frames, int factor) {
        if (pre)
        {
            if (midSide)
                for (int i = 0; i < frames; i++)
                    x[i] = ToLeftRight(x[i]);

            m_saturator.process(x, frames, s.character, s.drive, 0.0);

            if (midSide)
                for (int i = 0; i < frames; i++)
                    x[i] = ToMidSide(x[i]);
        }

        for (int i = 0; i < frames; i++)
        {
            // The gain moves in straight lines between the base rate's samples
            const int base { i / factor };
            const double t { double(i % factor + 1) / double(factor) };
            const V2 from { base > 0 ? gain[base - 1] : m_lastGain }, to { gain[base] };
            V2 v { x[i] * (from + (to - from) * t) };
            x[i] = midSide ? ToLeftRight(v) : v;
        }

        m_saturator.process(x, frames, post, s.drive, color);
    } };

    if (m_stages > 0)
    {
        V2 *up { m_oversampler.up(m_x, n) };
        wet(up, m_gain, n << m_stages, 1 << m_stages);
        m_oversampler.down(m_x, n);
    }
    else
        wet(m_x, m_gain, n, 1);

    m_lastGain = m_gain[n - 1]; // Where the next chunk's interpolation starts

    /* The output: wet (its gain and mid/side balance) and dry, the output gain, the bypass */
    const double wetTarget { DbToGain(s.wetGain + (s.autoGain ? AutoGainDb(s) : 0.0)) };
    const double dryTarget { s.dryGain <= DryOff ? 0.0 : DbToGain(s.dryGain) };
    const double outTarget { DbToGain(s.outputGain) }, bypassTarget { s.bypass ? 1.0 : 0.0 };
    const double midTarget { s.wetBalance > 0.0 ? 1.0 - s.wetBalance : 1.0 }, sideTarget { s.wetBalance < 0.0 ? 1.0 + s.wetBalance : 1.0 };
    float peakIn[2] { inPeak[0].load(std::memory_order_relaxed), inPeak[1].load(std::memory_order_relaxed) };
    float peakOut[2] { outPeak[0].load(std::memory_order_relaxed), outPeak[1].load(std::memory_order_relaxed) };
    const int pointFrames { std::max(1, int(fs / PointsPerSecond)) };

    for (int i = 0; i < n; i++)
    {
        m_wetGain += (wetTarget - m_wetGain) * smoothing;
        m_dryGain += (dryTarget - m_dryGain) * smoothing;
        m_outGain += (outTarget - m_outGain) * smoothing;
        m_bypass += (bypassTarget - m_bypass) * smoothing;
        m_balanceM += (midTarget - m_balanceM) * smoothing;
        m_balanceS += (sideTarget - m_balanceS) * smoothing;

        V2 w { m_x[i] };
        const V2 ms { ToMidSide(w) };
        w = ToLeftRight(V2 { ms[0] * m_balanceM, ms[1] * m_balanceS }) * m_wetGain;
        V2 o { (s.audition ? aud[i] : w + m_dry[i] * m_inGain * m_dryGain) * m_outGain };
        o = o + (m_dry[i] - o) * m_bypass;
        outL[i] = float(o[0]);
        outR[i] = float(o[1]);

        const V2 in { m_dry[i] * m_inGain };

        for (int c = 0; c < 2; c++)
        {
            peakIn[c] = std::max(peakIn[c], float(std::abs(in[c])));
            peakOut[c] = std::max(peakOut[c], float(std::abs(o[c])));
        }

        // The level display's history
        m_point.in = std::max(m_point.in, float(std::max(std::abs(in[0]), std::abs(in[1]))));
        m_point.out = std::max(m_point.out, float(std::max(std::abs(o[0]), std::abs(o[1]))));

        if (++m_pointFrames >= pointFrames)
        {
            const uint32_t at { historyWritten.load(std::memory_order_relaxed) };
            history[at & (HistorySize - 1)] = { float(GainToDb(m_point.in)), float(GainToDb(m_point.out)), m_point.gain, m_point.sc };
            historyWritten.store(at + 1, std::memory_order_release);
            m_point = { 0.f, 0.f, 0.f, -200.f };
            m_pointFrames = 0;
        }
    }

    if (std::abs(changeMax) > std::abs(m_point.gain))
        m_point.gain = float(changeMax);

    m_point.sc = std::max(m_point.sc, float(levelMax));

    for (int c = 0; c < 2; c++)
    {
        inPeak[c].store(peakIn[c], std::memory_order_relaxed);
        outPeak[c].store(peakOut[c], std::memory_order_relaxed);
    }
}

}
