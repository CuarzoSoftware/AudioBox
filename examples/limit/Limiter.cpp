/*
 * AudioBox Limit: the processing (see Limiter.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Limiter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace Limit
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };

double DbToGain(double db) noexcept { return std::pow(10.0, db / 20.0); }
double GainToDb(double g) noexcept { return 20.0 * std::log10(std::max(g, 1e-12)); }

}

/* --------------------------------------------- Names --------------------------------------------- */

const char *StyleName(Style style) noexcept
{
    static const char *const names[] { "Transparent", "Punchy", "Dynamic", "Allround", "Aggressive", "Modern", "Bus", "Safe" };
    return int(style) >= 0 && int(style) < int(Style::Count) ? names[int(style)] : "";
}

const char *StyleDescription(Style style) noexcept
{
    switch (style)
    {
    case Style::Transparent: return "True to the original: no pumping, no coloring";
    case Style::Punchy: return "Audible when pushed: some pumping, little distortion";
    case Style::Dynamic: return "Lifts the transients before limiting: punch and clarity";
    case Style::Allround: return "Loudness and transparency for almost anything";
    case Style::Aggressive: return "Close to clipping: loud and bold";
    case Style::Modern: return "Transparent and loud, even with very little lookahead";
    case Style::Bus: return "Glue, pump and squash for buses and tracks";
    case Style::Safe: return "No distortion: acoustic, classical, single instruments";
    default: return "";
    }
}

const int DitherBits[DitherCount] { 0, 24, 22, 20, 18, 16 };

const char *ShapingName(int shaping) noexcept
{
    static const char *const names[] { "Basic", "Optimized", "Weighted" };
    return names[std::clamp(shaping, 0, ShapingCount - 1)];
}

const char *ShapingLetter(int shaping) noexcept
{
    static const char *const letters[] { "B", "O", "W" };
    return letters[std::clamp(shaping, 0, ShapingCount - 1)];
}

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

        set(Param::Gain, "Gain", "Limiter", 0.0, 30.0, 0.0, false);
        set(Param::Output, "Output Level", "Output", -30.0, 0.0, 0.0, false);
        set(Param::StyleParam, "Style", "Limiter", 0.0, int(Style::Count) - 1, int(Style::Modern), true);
        set(Param::Lookahead, "Lookahead", "Limiter", 0.0, MaxLookaheadMs, 1.0, false);
        set(Param::Attack, "Attack", "Limiter", MinAttackMs, MaxAttackMs, 100.0, false);
        set(Param::Release, "Release", "Limiter", MinReleaseMs, MaxReleaseMs, 1000.0, false);
        set(Param::LinkTransients, "Channel Link Transients", "Limiter", 0.0, 1.0, 0.75, false);
        set(Param::LinkRelease, "Channel Link Release", "Limiter", 0.0, 1.0, 1.0, false);
        set(Param::TruePeak, "True Peak Limiting", "Limiter", 0.0, 1.0, 0.0, true);
        set(Param::Oversampling, "Oversampling", "Limiter", 0.0, OversamplingCount - 1, 0.0, true);
        set(Param::DcFilter, "Filter DC Offset", "Output", 0.0, 1.0, 0.0, true);
        set(Param::SideChain, "Side Chain Triggering", "Output", 0.0, 1.0, 0.0, true);
        set(Param::Dither, "Dither", "Output", 0.0, DitherCount - 1, 0.0, true);
        set(Param::Shaping, "Noise Shaping", "Output", 0.0, ShapingCount - 1, 0.0, true);
        set(Param::UnityGain, "Unity Gain", "Output", 0.0, 1.0, 0.0, true);
        set(Param::Audition, "Audition Limiting", "Output", 0.0, 1.0, 0.0, true);
        set(Param::Bypass, "Bypass", "Output", 0.0, 1.0, 0.0, true);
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

Settings Params::settings() const noexcept
{
    Settings s;
    s.gainDb = get(Param::Gain);
    s.outputDb = get(Param::Output);
    s.style = Style(int(get(Param::StyleParam)));
    s.lookaheadMs = get(Param::Lookahead);
    s.attackMs = get(Param::Attack);
    s.releaseMs = get(Param::Release);
    s.linkTransients = get(Param::LinkTransients);
    s.linkRelease = get(Param::LinkRelease);
    s.truePeak = get(Param::TruePeak) > 0.5;
    s.oversampling = int(get(Param::Oversampling));
    s.dcFilter = get(Param::DcFilter) > 0.5;
    s.sideChain = get(Param::SideChain) > 0.5;
    s.dither = int(get(Param::Dither));
    s.shaping = int(get(Param::Shaping));
    s.unityGain = get(Param::UnityGain) > 0.5;
    s.audition = get(Param::Audition) > 0.5;
    s.bypass = get(Param::Bypass) > 0.5;
    return s;
}

/* --------------------------------------------- Pieces -------------------------------------------- */

namespace
{

constexpr int Block { 64 };   // Base rate frames at a time
constexpr int InterpHalf { 32 }; // Taps on each side of the interpolators

/// How each style limits.
struct Model
{
    double fastReleaseMs; ///< The transient stage's own recovery
    double share;         ///< How much of the reduction the release stage takes
    double attackScale, releaseScale;
    double clip;          ///< Soft clipping before the limiter (0 … 1)
    double transients;    ///< Transient emphasis (0 … 1)
    bool adaptive;        ///< The transient stage's release follows the material
};

const Model &ModelOf(Style style) noexcept
{
    static const Model models[int(Style::Count)] {
        { 60.0, 0.35, 1.0, 1.0, 0.0, 0.0, false },  // Transparent
        { 22.0, 0.70, 0.5, 0.6, 0.0, 0.0, false },  // Punchy
        { 40.0, 0.40, 1.0, 1.0, 0.0, 1.0, false },  // Dynamic
        { 45.0, 0.50, 1.0, 1.0, 0.3, 0.0, false },  // Allround
        { 8.0, 0.30, 1.0, 0.5, 1.0, 0.0, false },   // Aggressive
        { 30.0, 0.45, 1.0, 1.0, 0.0, 0.0, true },   // Modern
        { 80.0, 0.85, 2.0, 1.5, 0.2, 0.0, false },  // Bus
        { 150.0, 0.30, 1.0, 2.0, 0.0, 0.0, false }, // Safe
    };

    return models[std::clamp(int(style), 0, int(Style::Count) - 1)];
}

double Coef(double ms, double rate) noexcept { return ms <= 0.0 ? 0.0 : std::exp(-1.0 / (ms * 0.001 * rate)); }

/// A delay line of V2, read at a whole delay.
struct Delay
{
    std::vector<V2> buf;
    uint32_t mask { 0 }, w { 0 };

    void prepare(size_t length)
    {
        size_t n { 1 };

        while (n < length + 1)
            n <<= 1;

        buf.assign(n, V2 { 0.0, 0.0 });
        mask = uint32_t(n - 1);
        w = 0;
    }

    void clear() noexcept { std::fill(buf.begin(), buf.end(), V2 { 0.0, 0.0 }); }
    void push(V2 x) noexcept { buf[w] = x; w = (w + 1) & mask; }
    V2 read(int delay) const noexcept { return buf[(w - 1u - uint32_t(delay)) & mask]; } ///< 0: the last pushed
};

/// The Kaiser window at @p x (-1 … 1).
double Kaiser(double x, double beta) noexcept
{
    auto i0 = [](double v) {
        double sum { 1.0 }, term { 1.0 };

        for (int k = 1; k < 40; k++)
        {
            term *= (v / (2.0 * k)) * (v / (2.0 * k));
            sum += term;
        }

        return sum;
    };

    return i0(beta * std::sqrt(std::max(0.0, 1.0 - x * x))) / i0(beta);
}

/**
 * Peaks between samples: a polyphase windowed-sinc interpolator (factor 2 or 4). push() returns
 * the peak around the sample InterpHalf samples ago: its own level and the intervals on each side.
 */
struct Interp
{
    int phases { 1 };
    bool bs1770 { false }; ///< Also what ITU-R BS.1770-4's own 4x filter (Annex 2) sees
    double c[15][2 * InterpHalf] {};
    std::vector<V2> hist;
    int pos { 0 };
    V2 previous { 0.0, 0.0 };

    void design(int factor)
    {
        phases = factor;

        for (int p = 1; p < factor; p++)
        {
            const double t { double(p) / factor };
            double sum { 0.0 };

            for (int k = -InterpHalf + 1; k <= InterpHalf; k++)
            {
                const double x { k - t };
                const double sinc { std::abs(x) < 1e-12 ? 1.0 : std::sin(Pi * x) / (Pi * x) };
                const double w { Kaiser(x / (InterpHalf + 0.5), 7.0) };
                c[p - 1][k + InterpHalf - 1] = sinc * w;
                sum += sinc * w;
            }

            for (double &v : c[p - 1])
                v /= sum;
        }

        hist.assign(4 * InterpHalf, V2 { 0.0, 0.0 });
        pos = 0;
        previous = V2 { 0.0, 0.0 };
    }

    void clear() noexcept
    {
        std::fill(hist.begin(), hist.end(), V2 { 0.0, 0.0 });
        previous = V2 { 0.0, 0.0 };
    }

    V2 push(V2 x) noexcept
    {
        // Twice in a row: the last 2·InterpHalf are always contiguous
        constexpr int N { 2 * InterpHalf };
        hist[size_t(pos)] = x;
        hist[size_t(pos + N)] = x;
        pos = (pos + 1) % N;
        const V2 *h { &hist[size_t(pos)] }; // Oldest first: h[N - 1] is x
        V2 interval { 0.0, 0.0 };

        for (int p = 0; p < phases - 1; p++)
        {
            V2 sum { 0.0, 0.0 };

            for (int k = 0; k < N; k++)
                sum += h[k] * c[p][k];

            interval = V2 { std::max(interval[0], std::abs(sum[0])), std::max(interval[1], std::abs(sum[1])) };
        }

        if (bs1770)
        {
            // Its phase p at time n is about x(n - 6 + p / 4): here, n - 6 is the sample InterpHalf ago
            static const double phase0[12] { 0.0017089843750, 0.0109863281250, -0.0196533203125, 0.0332031250000, -0.0594482421875, 0.1373291015625,
                                             0.9721679687500, -0.1022949218750, 0.0476074218750, -0.0266113281250, 0.0148925781250, -0.0083007812500 };
            static const double phase1[12] { -0.0291748046875, 0.0292968750000, -0.0517578125000, 0.0891113281250, -0.1665039062500, 0.4650878906250,
                                             0.7797851562500, -0.2003173828125, 0.1015625000000, -0.0582275390625, 0.0330810546875, -0.0189208984375 };
            const V2 *at { h + InterpHalf - 1 + 6 };

            for (int p = 0; p < 4; p++)
            {
                V2 sum { 0.0, 0.0 };

                for (int k = 0; k < 12; k++)
                    sum += at[-k] * (p == 0 ? phase0[k] : p == 1 ? phase1[k] : p == 2 ? phase1[11 - k] : phase0[11 - k]);

                interval = V2 { std::max(interval[0], std::abs(sum[0])), std::max(interval[1], std::abs(sum[1])) };
            }
        }

        const V2 at { h[InterpHalf - 1] };
        const V2 peak { std::max({ std::abs(at[0]), interval[0], previous[0] }), std::max({ std::abs(at[1]), interval[1], previous[1] }) };
        previous = interval;
        return peak;
    }
};

/**
 * Lookahead smoothing of a reduction (dB): a running maximum over the window, then two box filters
 * as long as the window together. The result reaches each value by the time it's window - 1 old.
 */
struct Smoother
{
    struct Entry { double value; long long index; };
    int window { 1 }, len1 { 1 }, len2 { 1 }, capacity { 1 };
    std::vector<Entry> deque; // A ring: values decreasing from head to tail
    std::vector<double> box1, box2;
    int head { 0 }, tail { 0 }, p1 { 0 }, p2 { 0 };
    long long n { 0 };
    double sum1 { 0.0 }, sum2 { 0.0 };

    void prepare(int maxWindow)
    {
        capacity = std::max(1, maxWindow);
        deque.assign(size_t(capacity) + 1, Entry { 0.0, 0 });
        box1.assign(size_t(capacity), 0.0);
        box2.assign(size_t(capacity), 0.0);
        setWindow(1, 0.0);
    }

    void setWindow(int w, double value) noexcept
    {
        window = std::clamp(w, 1, capacity);
        len1 = (window + 1) / 2;
        len2 = window - len1 + 1;
        head = tail = 0;
        std::fill(box1.begin(), box1.end(), value);
        std::fill(box2.begin(), box2.end(), value);
        sum1 = value * len1;
        sum2 = value * len2;
        p1 = p2 = 0;
    }

    double run(double x) noexcept
    {
        // The running maximum of the last window values
        const int size { int(deque.size()) };

        while (tail != head && deque[size_t((tail - 1 + size) % size)].value <= x)
            tail = (tail - 1 + size) % size;

        deque[size_t(tail)] = { x, n };
        tail = (tail + 1) % size;

        while (deque[size_t(head)].index <= n - window)
            head = (head + 1) % size;

        const double m { deque[size_t(head)].value };
        n++;

        // Two boxes
        sum1 += m - box1[size_t(p1)];
        box1[size_t(p1)] = m;
        p1 = (p1 + 1) % len1;
        const double a { std::max(sum1, 0.0) / len1 };
        sum2 += a - box2[size_t(p2)];
        box2[size_t(p2)] = a;
        p2 = (p2 + 1) % len2;
        return std::max(sum2, 0.0) / len2;
    }
};

/// A K-weighting biquad (ITU-R BS.1770), both channels.
struct Biquad
{
    double b0, b1, b2, a1, a2;
    V2 s1 { 0.0, 0.0 }, s2 { 0.0, 0.0 };

    V2 run(V2 x) noexcept
    {
        const V2 y { x * b0 + s1 };
        s1 = x * b1 - y * a1 + s2;
        s2 = x * b2 - y * a2;
        return y;
    }
};

constexpr int LoudnessBins { 1000 }; // 0.1 LU from -70 to +30 LUFS

double Lufs(double energy) noexcept { return energy > 1e-20 ? -0.691 + 10.0 * std::log10(energy) : -200.0; }

}

struct Engine::Impl
{
    double fs { 48000.0 };
    int maxFrames { 0 };
    Settings s;
    Model model {};
    bool fresh { true };

    /* Gain staging (glides) */
    double gain { 1.0 }, gainTarget { 1.0 }, ceiling { 1.0 }, ceilingTarget { 1.0 }, glide { 0.0 };

    /* Input */
    V2 dcX { 0.0, 0.0 }, dcY { 0.0, 0.0 };
    double dcCoef { 0.0 };
    std::vector<V2> in, sc, out;
    EQ::Oversampler os, scOs;
    int stages { 0 };

    /* The limiter, at the oversampled rate */
    double rate { 48000.0 };
    int lookahead { 1 }, maxLookahead { 1 }, delay { 0 }, detectDelay { 0 };
    bool tpDetect { false };
    Delay xLine, detLine, slowLine;
    Interp detInterp;
    double slow[2] {}, fast[2] {}, attack { 0.0 }, release { 0.0 }, fastRelease { 0.0 };
    Smoother smoother[2];
    double densityAvg[2] {}, densityPeak[2] {}, densityCoef { 0.0 };
    V2 envFast { 0.0, 0.0 }, envSlow { 0.0, 0.0 };
    double efA { 0.0 }, efR { 0.0 }, esA { 0.0 }, esR { 0.0 };

    /* True peak stage, at the base rate */
    Interp tpInterp;
    Smoother tpSmoother;
    Delay tpLine;
    double tpHold { 0.0 }, tpRelease { 0.0 };
    int tpWindow { 1 };

    /* Bypass: the input delayed as much as the output */
    Delay dry;
    double bypass { 0.0 }, bypassStep { 0.0 };

    /* Dither */
    std::minstd_rand rng { 12345u };
    double ditherError[2][5] {};

    /* Meters */
    Biquad kPre, kRlb;
    double subEnergy { 0.0 }, subChannel[2] {};
    int subCount { 0 }, subLength { 4800 };
    double subs[30] {}, subsChannel[30][2] {};
    int subsWritten { 0 };
    double binCount[LoudnessBins] {}, binEnergy[LoudnessBins] {};
    double stCount[LoudnessBins] {}, stEnergy[LoudnessBins] {};
    Interp meterInterp;
    int frameLength { 240 }, frameCount { 0 };
    Frame frame;
    float lastMomentary { -200.f };
};

Engine::Engine(Params &params) : m_params(params) {}

Engine::~Engine() { deactivate(); }

int Engine::latency(int oversampling, bool truePeak) const noexcept
{
    const int lookahead { int(std::lround(MaxLookaheadMs * m_sampleRate / 1000.0)) };
    const int stage { std::clamp(oversampling, 0, OversamplingCount - 1) };
    const int k { 1 << stage };
    const int detect { truePeak && k < 4 ? InterpHalf / k : 0 };
    const int tp { truePeak ? InterpHalf + std::max(1, int(std::lround(0.75 * m_sampleRate / 1000.0))) - 1 : 0 };
    return lookahead + detect + m_oversamplingLatency[stage] + tp;
}

int Engine::latency() const noexcept
{
    const Settings s { m_params.settings() };
    return latency(s.oversampling, s.truePeak);
}

void Engine::activate(double sampleRate, int maxFrames)
{
    deactivate();
    m_sampleRate = sampleRate;

    for (int i = 0; i < OversamplingCount; i++)
        m_oversamplingLatency[i] = i == 0 ? 0 : int(std::lround(EQ::Oversampler::Latency(sampleRate, i)));

    m_impl = new Impl;
    Impl &m { *m_impl };
    m.fs = sampleRate;
    m.maxFrames = std::max(maxFrames, Block);
    m.in.assign(Block, V2 { 0.0, 0.0 });
    m.sc.assign(Block, V2 { 0.0, 0.0 });
    m.out.assign(Block * 8, V2 { 0.0, 0.0 });
    m.os.prepare(sampleRate, Block);
    m.scOs.prepare(sampleRate, Block);
    m.dcCoef = std::exp(-2.0 * Pi * 5.0 / sampleRate);
    m.glide = 1.0 - std::exp(-1.0 / (0.010 * sampleRate));
    m.bypassStep = 1.0 / (0.010 * sampleRate);

    // Everything sized for 8x
    const int maxLookahead { int(std::lround(MaxLookaheadMs * sampleRate / 1000.0)) * 8 };
    m.xLine.prepare(size_t(maxLookahead + InterpHalf + 8));
    m.detLine.prepare(size_t(maxLookahead + 8));
    m.slowLine.prepare(size_t(maxLookahead + 8));

    for (Smoother &sm : m.smoother)
        sm.prepare(maxLookahead + 1);

    m.tpWindow = std::max(1, int(std::lround(0.75 * sampleRate / 1000.0)));
    m.tpSmoother.prepare(m.tpWindow);
    m.tpSmoother.setWindow(m.tpWindow, 0.0);
    m.tpLine.prepare(size_t(InterpHalf + m.tpWindow + 4));
    m.tpInterp.design(8);
    m.tpInterp.bs1770 = true;
    m.tpRelease = Coef(20.0, sampleRate);
    m.meterInterp.design(1); // The meter: exactly what BS.1770 defines
    m.meterInterp.bs1770 = true;
    m.dry.prepare(size_t(maxLookahead + 1024));

    // K-weighting (BS.1770-4's filters, designed for this rate as libebur128 does)
    {
        const double f0 { 1681.974450955533 }, G { 3.999843853973347 }, Q { 0.7071752369554196 };
        const double K { std::tan(Pi * f0 / sampleRate) }, Vh { std::pow(10.0, G / 20.0) }, Vb { std::pow(Vh, 0.4996667741545416) };
        const double a0 { 1.0 + K / Q + K * K };
        m.kPre = { (Vh + Vb * K / Q + K * K) / a0, 2.0 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0, 2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0 };
    }
    {
        const double f0 { 38.13547087602444 }, Q { 0.5003270373238773 };
        const double K { std::tan(Pi * f0 / sampleRate) }, a0 { 1.0 + K / Q + K * K };
        m.kRlb = { 1.0, -2.0, 1.0, 2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0 };
    }

    m.subLength = std::max(1, int(std::lround(0.1 * sampleRate)));
    m.frameLength = std::max(1, int(std::lround(FrameMs * 0.001 * sampleRate)));

    m_active = true;
    m.fresh = true;
    m.stages = -1;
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
    m.os.reset();
    m.scOs.reset();
    m.xLine.clear();
    m.detLine.clear();
    m.slowLine.clear();
    m.detInterp.clear();
    m.tpInterp.clear();
    m.tpLine.clear();
    m.meterInterp.clear();
    m.dry.clear();
    m.dcX = m.dcY = V2 { 0.0, 0.0 };
    m.envFast = m.envSlow = V2 { 0.0, 0.0 };

    for (int c = 0; c < 2; c++)
    {
        m.slow[c] = m.fast[c] = 0.0;
        m.densityAvg[c] = m.densityPeak[c] = 0.0;
        m.smoother[c].setWindow(m.lookahead, 0.0);
    }

    m.tpHold = 0.0;
    m.tpSmoother.setWindow(m.tpWindow, 0.0);
    std::memset(m.ditherError, 0, sizeof(m.ditherError));
    m.kPre.s1 = m.kPre.s2 = m.kRlb.s1 = m.kRlb.s2 = V2 { 0.0, 0.0 };
    m.fresh = true;
    m_lastGeneration = 0;
}

void Engine::update() noexcept
{
    Impl &m { *m_impl };
    const Settings s { m_params.settings() };
    m.s = s;
    m.model = ModelOf(s.style);

    // The rate the limiter runs at
    const int stages { std::clamp(s.oversampling, 0, OversamplingCount - 1) };
    const int k { 1 << stages };
    const bool tpDetect { s.truePeak && k < 4 };

    if (stages != m.stages || tpDetect != m.tpDetect)
    {
        m.stages = stages;
        m.tpDetect = tpDetect;
        m.os.setStages(std::max(stages, 1));
        m.os.reset();
        m.scOs.setStages(std::max(stages, 1));
        m.scOs.reset();
        m.rate = m.fs * k;
        m.maxLookahead = int(std::lround(MaxLookaheadMs * m.fs / 1000.0)) * k;
        m.detectDelay = tpDetect ? InterpHalf : 0;
        m.delay = m.maxLookahead + m.detectDelay;
        m.detInterp.design(4 / k);
        m.xLine.clear();
        m.detLine.clear();
        m.slowLine.clear();
        m.lookahead = -1;
    }

    const int lookahead { std::clamp(int(std::lround(s.lookaheadMs * m.rate / 1000.0)), 1, m.maxLookahead) };

    if (lookahead != m.lookahead)
    {
        m.lookahead = lookahead;

        for (int c = 0; c < 2; c++)
            m.smoother[c].setWindow(lookahead, m.fast[c]);
    }

    m.attack = Coef(s.attackMs * m.model.attackScale, m.rate);
    m.release = Coef(s.releaseMs * m.model.releaseScale, m.rate);
    m.fastRelease = Coef(m.model.fastReleaseMs, m.rate);
    m.densityCoef = Coef(300.0, m.rate);
    m.efA = Coef(0.5, m.rate);
    m.efR = Coef(20.0, m.rate);
    m.esA = Coef(20.0, m.rate);
    m.esR = Coef(250.0, m.rate);

    m.gainTarget = DbToGain(s.gainDb);
    m.ceilingTarget = DbToGain(s.outputDb);

    if (m.fresh)
    {
        m.fresh = false;
        m.gain = m.gainTarget;
        m.ceiling = m.ceilingTarget;
        m.bypass = s.bypass ? 1.0 : 0.0;
    }
}

void Engine::process(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames) noexcept
{
    externalConnected.store(scL != nullptr, std::memory_order_relaxed);

    if (!m_active || !m_impl)
    {
        if (outL != inL)
            std::copy(inL, inL + frames, outL);

        if (outR != inR)
            std::copy(inR, inR + frames, outR);

        return;
    }

#if defined(__SSE2__)
    const unsigned int csr { _mm_getcsr() };
    _mm_setcsr(csr | 0x8040);
#endif

    for (int offset = 0; offset < frames; offset += Block)
    {
        const uint32_t generation { m_params.generation() };

        if (generation != m_lastGeneration)
        {
            m_lastGeneration = generation;
            update();
        }

        const int n { std::min(Block, frames - offset) };
        block(inL + offset, inR + offset, scL ? scL + offset : nullptr, scR ? scR + offset : nullptr, outL + offset, outR + offset, n);
    }

#if defined(__SSE2__)
    _mm_setcsr(csr);
#endif
}

void Engine::block(const float *inL, const float *inR, const float *scL, const float *scR, float *outL, float *outR, int frames) noexcept
{
    Impl &m { *m_impl };
    const Settings &s { m.s };
    const Model &model { m.model };
    const int k { 1 << m.stages };
    const bool sideChain { s.sideChain && scL };

    /* Input: the DC filter, the bypass's copy */
    for (int i = 0; i < frames; i++)
    {
        V2 x { inL[i], inR[i] };
        m.dry.push(x);

        if (s.dcFilter)
        {
            const V2 y { x - m.dcX + m.dcY * m.dcCoef };
            m.dcX = x;
            m.dcY = y;
            x = y;
        }

        m.in[size_t(i)] = x;

        if (sideChain)
            m.sc[size_t(i)] = V2 { scL[i], scR ? scR[i] : scL[i] };
    }

    V2 *work { m.stages ? m.os.up(m.in.data(), frames) : m.in.data() };
    const V2 *det { sideChain ? (m.stages ? m.scOs.up(m.sc.data(), frames) : m.sc.data()) : nullptr };
    const int n { frames * k };

    /* The limiter */
    const double gainGlide { 1.0 - std::pow(1.0 - m.glide, 1.0 / k) };
    double reduction { 0.0 };
    double inPeak { 0.0 };
    const int L { m.lookahead };

    for (int i = 0; i < n; i++)
    {
        m.gain += (m.gainTarget - m.gain) * gainGlide;
        m.ceiling += (m.ceilingTarget - m.ceiling) * gainGlide;
        const double ceiling { m.ceiling };
        V2 x { work[i] * m.gain };
        V2 d { sideChain ? det[i] * m.gain : x };

        // Dynamic: the transients lifted (up to about 2 dB) before limiting
        if (model.transients > 0.0)
        {
            const double level { std::max(std::abs(x[0]), std::abs(x[1])) };
            const double f { level > m.envFast[0] ? m.efA : m.efR }, sl { level > m.envSlow[0] ? m.esA : m.esR };
            m.envFast[0] = level + (m.envFast[0] - level) * f;
            m.envSlow[0] = level + (m.envSlow[0] - level) * sl;
            const double boost { std::pow(std::clamp(m.envFast[0] / std::max(m.envSlow[0], 1e-9), 1.0, 2.0), 0.35 * model.transients) };
            x *= boost;

            if (!sideChain)
                d = x;
        }

        // Aggressive and others: soft clipping of what's well over the ceiling
        if (model.clip > 0.0)
        {
            const double t { ceiling * DbToGain(6.0 - 5.0 * model.clip) }, knee { 0.6 * t };

            for (int c = 0; c < 2; c++)
            {
                const double a { std::abs(x[c]) };

                if (a > knee)
                    x[c] = std::copysign(knee + (t - knee) * std::tanh((a - knee) / (t - knee)), x[c]);
            }

            if (!sideChain)
                d = x;
        }

        m.xLine.push(x);
        const V2 a { m.tpDetect ? m.detInterp.push(d) : V2 { std::abs(d[0]), std::abs(d[1]) } };
        m.detLine.push(a);

        // What each channel needs (detection L - 1 samples ahead of what comes out)
        const V2 ahead { m.detLine.read(m.maxLookahead - (L - 1)) };
        double need[2];

        for (int c = 0; c < 2; c++)
            need[c] = ahead[c] > ceiling ? GainToDb(ahead[c] / ceiling) : 0.0;

        const double most { std::max(need[0], need[1]) };
        double gr[2];
        V2 slowNow;

        for (int c = 0; c < 2; c++)
        {
            // The release stage: part of the reduction, with attack and release
            const double r { (need[c] + (most - need[c]) * s.linkRelease) * model.share };
            m.slow[c] = r + (m.slow[c] - r) * (r > m.slow[c] ? m.attack : m.release);
            slowNow[c] = m.slow[c];
        }

        m.slowLine.push(slowNow);
        const V2 slowThen { m.slowLine.read(L - 1) };

        for (int c = 0; c < 2; c++)
        {
            // The transient stage: what's left, released on its own and smoothed ahead
            const double t { need[c] + (most - need[c]) * s.linkTransients };
            const double rest { std::max(0.0, t - slowNow[c]) };
            double coef { m.fastRelease };

            if (model.adaptive)
            {
                // Modern: dense reduction releases slower (less distortion), sparse faster (louder)
                m.densityAvg[c] = rest + (m.densityAvg[c] - rest) * m.densityCoef;
                m.densityPeak[c] = std::max(rest, m.densityPeak[c] * m.densityCoef);
                const double density { m.densityAvg[c] / std::max(m.densityPeak[c], 1e-6) };
                coef = std::pow(m.fastRelease, 1.0 / (0.4 + 2.6 * density));
            }

            m.fast[c] = std::max(rest, m.fast[c] * coef);
            gr[c] = m.smoother[c].run(m.fast[c]) + slowThen[c];
        }

        const V2 delayed { m.xLine.read(m.delay) };
        V2 y { delayed[0] * DbToGain(-gr[0]), delayed[1] * DbToGain(-gr[1]) };

        // Whatever rounding left: never over the ceiling
        y = V2 { std::clamp(y[0], -ceiling, ceiling), std::clamp(y[1], -ceiling, ceiling) };

        if (s.audition)
            y = delayed - y;

        work[i] = y;
        reduction = std::max({ reduction, gr[0], gr[1] });
        inPeak = std::max({ inPeak, std::abs(delayed[0]), std::abs(delayed[1]) });
    }

    V2 *out { m.out.data() };

    if (m.stages)
        m.os.down(out, frames);
    else
        std::copy(work, work + frames, out);

    /* The true peak stage, the meters, the output options */
    const double ceiling { m.ceiling };
    const double unity { s.unityGain ? DbToGain(-s.gainDb) : 1.0 };
    const int bits { DitherBits[std::clamp(s.dither, 0, DitherCount - 1)] };
    const int total { latency(s.oversampling, s.truePeak) };
    float tpReduction[Block] {};

    for (int i = 0; i < frames; i++)
    {
        V2 y { out[i] };
        tpReduction[i] = 0.f;

        if (s.truePeak && !s.audition)
        {
            const V2 peak { m.tpInterp.push(y) };
            const double need { std::max(peak[0], peak[1]) > ceiling * 0.9977 ? GainToDb(std::max(peak[0], peak[1]) / (ceiling * 0.9977)) : 0.0 };
            m.tpHold = std::max(need, m.tpHold * m.tpRelease);
            const double g { m.tpSmoother.run(m.tpHold) };
            m.tpLine.push(y);
            y = m.tpLine.read(InterpHalf + m.tpWindow - 1) * DbToGain(-g);
            tpReduction[i] = float(g);
        }

        if (!s.audition)
            y = V2 { std::clamp(y[0], -ceiling, ceiling), std::clamp(y[1], -ceiling, ceiling) };

        out[i] = y;
    }

    for (int i = 0; i < frames; i++)
        tpReduction[i] = std::max(tpReduction[i], float(reduction));

    float meterL[Block] {}, meterR[Block] {};

    for (int i = 0; i < frames; i++)
    {
        meterL[i] = float(out[i][0]);
        meterR[i] = float(out[i][1]);
    }

    m.frame.in = std::max(m.frame.in, float(GainToDb(inPeak)));
    meter(meterL, meterR, tpReduction, frames);

    for (int i = 0; i < frames; i++)
    {
        V2 y { out[i] * unity };

        // TPDF dither (2 LSB peak to peak) with error feedback noise shaping
        if (bits > 0)
        {
            static const double shapes[ShapingCount][5] { { 1.0, 0.0, 0.0, 0.0, 0.0 }, { 1.623, -0.982, 0.109, 0.0, 0.0 }, { 2.033, -2.165, 1.959, -1.590, 0.6149 } };
            const double *h { shapes[std::clamp(s.shaping, 0, ShapingCount - 1)] };
            const double q { std::ldexp(1.0, 1 - bits) };
            std::uniform_real_distribution<double> u { 0.0, 1.0 };

            for (int c = 0; c < 2; c++)
            {
                double *e { m.ditherError[c] };
                const double target { y[c] - (h[0] * e[0] + h[1] * e[1] + h[2] * e[2] + h[3] * e[3] + h[4] * e[4]) };
                const double v { std::round((target + (u(m.rng) - u(m.rng)) * q) / q) * q };
                std::memmove(e + 1, e, 4 * sizeof(double));
                e[0] = std::clamp(v - target, -4.0 * q, 4.0 * q);
                y[c] = v;
            }
        }

        // Bypass: the input, delayed as much as the output
        const double target { s.bypass ? 1.0 : 0.0 };
        m.bypass = target > m.bypass ? std::min(target, m.bypass + m.bypassStep) : std::max(target, m.bypass - m.bypassStep);

        if (m.bypass > 0.0)
        {
            const V2 x { m.dry.read(total + (frames - 1 - i)) };
            y += (x - y) * m.bypass;
        }

        outL[i] = float(y[0]);
        outR[i] = float(y[1]);
    }
}

void Engine::meter(const float *outL, const float *outR, const float *reduction, int count) noexcept
{
    Impl &m { *m_impl };

    if (resetMeters.exchange(false, std::memory_order_acquire))
    {
        std::fill(std::begin(m.binCount), std::end(m.binCount), 0.0);
        std::fill(std::begin(m.binEnergy), std::end(m.binEnergy), 0.0);
        std::fill(std::begin(m.stCount), std::end(m.stCount), 0.0);
        std::fill(std::begin(m.stEnergy), std::end(m.stEnergy), 0.0);
        maxMomentary.store(-200.f, std::memory_order_relaxed);
        maxShortTerm.store(-200.f, std::memory_order_relaxed);
        maxPeak.store(-200.f, std::memory_order_relaxed);
        maxTruePeak.store(-200.f, std::memory_order_relaxed);
        maxReduction.store(0.f, std::memory_order_relaxed);
        integrated.store(-200.f, std::memory_order_relaxed);
        range.store(0.f, std::memory_order_relaxed);
    }

    float peak[2] { outPeak[0].load(std::memory_order_relaxed), outPeak[1].load(std::memory_order_relaxed) };
    float most { reductionNow.load(std::memory_order_relaxed) };
    float samplePeak { -200.f }, truePeak { -200.f }, maxGr { 0.f };

    for (int i = 0; i < count; i++)
    {
        const V2 y { outL[i], outR[i] };
        peak[0] = std::max(peak[0], std::abs(outL[i]));
        peak[1] = std::max(peak[1], std::abs(outR[i]));
        most = std::max(most, reduction[i]);
        maxGr = std::max(maxGr, reduction[i]);
        const V2 tp { m.meterInterp.push(y) };
        truePeak = std::max(truePeak, float(GainToDb(std::max(tp[0], tp[1]))));
        const float sp { float(GainToDb(std::max(std::abs(y[0]), std::abs(y[1])))) };
        samplePeak = std::max(samplePeak, sp);

        // Loudness: K-weighted energy in 100 ms pieces
        const V2 kw { m.kRlb.run(m.kPre.run(y)) };
        m.subEnergy += kw[0] * kw[0] + kw[1] * kw[1];
        m.subChannel[0] += kw[0] * kw[0];
        m.subChannel[1] += kw[1] * kw[1];

        // The display's frames
        m.frame.out = std::max(m.frame.out, sp);
        m.frame.reduction = std::max(m.frame.reduction, reduction[i]);

        if (++m.frameCount >= m.frameLength)
        {
            m.frameCount = 0;
            m.frame.loudness = m.lastMomentary;
            const uint32_t w { framesWritten.load(std::memory_order_relaxed) };
            frames[w % Frames] = m.frame;
            framesWritten.store(w + 1, std::memory_order_release);
            m.frame = Frame {};
        }

        if (++m.subCount < m.subLength)
            continue;

        const int slot { m.subsWritten % 30 };
        m.subs[slot] = m.subEnergy / m.subLength;
        m.subsChannel[slot][0] = m.subChannel[0] / m.subLength;
        m.subsChannel[slot][1] = m.subChannel[1] / m.subLength;
        m.subsWritten++;
        m.subEnergy = m.subChannel[0] = m.subChannel[1] = 0.0;
        m.subCount = 0;

        auto mean = [&](int count, int channel) {
            double sum { 0.0 };
            const int have { std::min(count, m.subsWritten) };

            for (int j = 0; j < have; j++)
            {
                const int at { ((m.subsWritten - 1 - j) % 30 + 30) % 30 };
                sum += channel < 0 ? m.subs[at] : m.subsChannel[at][channel];
            }

            return have ? sum / have : 0.0;
        };

        const double eM { mean(4, -1) }, eS { mean(30, -1) };
        const float lm { float(Lufs(eM)) }, ls { float(Lufs(eS)) };
        m.lastMomentary = lm;
        momentary.store(lm, std::memory_order_relaxed);
        shortTerm.store(ls, std::memory_order_relaxed);

        for (int c = 0; c < 2; c++)
            outRms[c].store(std::max(outRms[c].load(std::memory_order_relaxed), float(std::sqrt(mean(4, c)))), std::memory_order_relaxed);

        if (pauseLoudness.load(std::memory_order_relaxed))
            continue;

        if (m.subsWritten >= 4)
            maxMomentary.store(std::max(maxMomentary.load(std::memory_order_relaxed), lm), std::memory_order_relaxed);

        if (m.subsWritten >= 30)
            maxShortTerm.store(std::max(maxShortTerm.load(std::memory_order_relaxed), ls), std::memory_order_relaxed);

        // Integrated: 400 ms blocks every 100 ms, gated at -70 LUFS and 10 LU under their average
        if (m.subsWritten >= 4 && lm > -70.f)
        {
            const int bin { std::clamp(int((lm + 70.0) * 10.0), 0, LoudnessBins - 1) };
            m.binCount[bin] += 1.0;
            m.binEnergy[bin] += eM;
        }

        auto gated = [&](const double *count, const double *energy, double relative, double &above) {
            double sum { 0.0 }, n { 0.0 };

            for (int b = 0; b < LoudnessBins; b++)
            {
                sum += energy[b];
                n += count[b];
            }

            if (n <= 0.0)
                return -200.0;

            const double gate { Lufs(sum / n) + relative };
            const int from { std::clamp(int(std::ceil((gate + 70.0) * 10.0)), 0, LoudnessBins) };
            sum = n = 0.0;

            for (int b = from; b < LoudnessBins; b++)
            {
                sum += energy[b];
                n += count[b];
            }

            above = from;
            return n > 0.0 ? Lufs(sum / n) : -200.0;
        };

        double from { 0.0 };
        integrated.store(float(gated(m.binCount, m.binEnergy, -10.0, from)), std::memory_order_relaxed);

        // Loudness range (EBU Tech 3342): the short-term values, gated at -70 and 20 LU under their
        // average, from the 10th to the 95th percentile
        if (m.subsWritten >= 30 && ls > -70.f)
        {
            const int bin { std::clamp(int((ls + 70.0) * 10.0), 0, LoudnessBins - 1) };
            m.stCount[bin] += 1.0;
            m.stEnergy[bin] += eS;
        }

        if (gated(m.stCount, m.stEnergy, -20.0, from) > -199.0)
        {
            double n { 0.0 };

            for (int b = int(from); b < LoudnessBins; b++)
                n += m.stCount[b];

            double seen { 0.0 }, low { -1.0 }, high { -1.0 };

            for (int b = int(from); b < LoudnessBins; b++)
            {
                seen += m.stCount[b];

                if (low < 0.0 && seen >= 0.10 * n)
                    low = b;

                if (high < 0.0 && seen >= 0.95 * n)
                    high = b;
            }

            range.store(float(std::max(0.0, (high - low) / 10.0)), std::memory_order_relaxed);
        }
    }

    outPeak[0].store(peak[0], std::memory_order_relaxed);
    outPeak[1].store(peak[1], std::memory_order_relaxed);
    reductionNow.store(most, std::memory_order_relaxed);
    maxPeak.store(std::max(maxPeak.load(std::memory_order_relaxed), samplePeak), std::memory_order_relaxed);
    maxTruePeak.store(std::max(maxTruePeak.load(std::memory_order_relaxed), truePeak), std::memory_order_relaxed);
    maxReduction.store(std::max(maxReduction.load(std::memory_order_relaxed), maxGr), std::memory_order_relaxed);
}

}
