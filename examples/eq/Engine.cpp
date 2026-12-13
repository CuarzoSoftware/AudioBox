/*
 * AudioBox EQ: the processing (see Engine.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Engine.h"

#include <pffft/pffft.h>
#include <pffft/pffft_double.h>

#if defined(__SSE2__)
#include "hiir/Downsampler2x2F64Sse2.h"
#include "hiir/Upsampler2x2F64Sse2.h"
#else
#include "hiir/Downsampler2xFpuTpl.h"
#include "hiir/Upsampler2xFpuTpl.h"
#endif
#include "hiir/PolyphaseIir2Designer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace EQ
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr int Chunk { 512 }; ///< The most frames processed at once

/// FIR sizes of the linear phase resolutions at 44.1/48 kHz (latency: half of it plus a partition)
constexpr int LinearSizes[ResolutionCount] { 4096, 8192, 16384, 32768, 131072 };
constexpr int LinearPartition { 1024 };

/// The natural phase correction: taps, delay (its latency) and partition at 44.1/48 kHz
constexpr int NaturalTaps { 512 }, NaturalDelay { 128 }, NaturalPartition { 128 }, NaturalGrid { 4096 };

/// 1, 2, 4 or 8: sizes in samples grow with the sample rate, so they stay the same in time.
int RateScale(double sampleRate) noexcept
{
    const int scale { 1 << std::clamp(int(std::lround(std::log2(sampleRate / 48000.0))), 0, 3) };
    return scale;
}

template <typename T>
T *Aligned(size_t count) noexcept
{
    auto *p { static_cast<T*>(pffft_aligned_malloc(count * sizeof(T))) };
    std::memset(static_cast<void*>(p), 0, count * sizeof(T));
    return p;
}

void Free(void *p) noexcept
{
    if (p)
        pffft_aligned_free(p);
}

double BesselI0(double x) noexcept
{
    double sum { 1.0 }, term { 1.0 };

    for (int k = 1; k < 64; k++)
    {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;

        if (term < sum * 1e-17)
            break;
    }

    return sum;
}

/// |H(jw)|² of an analog section, with real arithmetic (fast for the FIR designs).
double Norm(const Section &s, double w) noexcept
{
    const double w2 { w * w };

    if (s.firstOrder())
        return (s.n0 * s.n0 + s.n1 * s.n1 * w2) / (s.d0 * s.d0 + w2);

    const double nr { s.n0 - s.n2 * w2 }, dr { s.d0 - w2 };
    return (nr * nr + s.n1 * s.n1 * w2) / (dr * dr + s.d1 * s.d1 * w2);
}

Complex Reciprocal(Complex x) noexcept
{
    return std::conj(x) / (std::norm(x) + 1e-12);
}

/// a / b, going to 1 where both vanish.
Complex Ratio(Complex a, Complex b) noexcept
{
    constexpr double epsilon { 1e-10 };
    return (a * std::conj(b) + epsilon) / (std::norm(b) + epsilon);
}

bool SameFilter(const Settings &a, const Settings &b) noexcept
{
    if (a.mode != b.mode || a.gainScale != b.gainScale || (a.mode == Mode::LinearPhase && a.resolution != b.resolution))
        return false;

    for (int i = 0; i < MaxBands; i++)
    {
        const Band &x { a.bands[i] }, &y { b.bands[i] };

        if (x.active() != y.active())
            return false;

        if (x.active() && (x.shape != y.shape || x.slope != y.slope || x.freq != y.freq || x.gain != y.gain
                           || x.q != y.q || x.placement != y.placement))
            return false;
    }

    return true;
}

}

const char *ModeName(Mode mode) noexcept
{
    switch (mode)
    {
    case Mode::ZeroLatency: return "Zero Latency";
    case Mode::NaturalPhase: return "Natural Phase";
    case Mode::LinearPhase: return "Linear Phase";
    default: return "";
    }
}

const char *ResolutionName(int resolution) noexcept
{
    static const char *const names[ResolutionCount] { "Low", "Medium", "High", "Very High", "Maximum" };
    return resolution >= 0 && resolution < ResolutionCount ? names[resolution] : "";
}

const char *OversamplingName(int oversampling) noexcept
{
    static const char *const names[OversamplingCount] { "Off", "2x", "4x", "8x" };
    return oversampling >= 0 && oversampling < OversamplingCount ? names[oversampling] : "";
}

/* ------------------------------------------- Parameters ------------------------------------------ */

double FreqFromNorm(double norm) noexcept { return MinFreq * std::pow(MaxFreq / MinFreq, std::clamp(norm, 0.0, 1.0)); }
double NormFromFreq(double freq) noexcept { return std::log(std::clamp(freq, MinFreq, MaxFreq) / MinFreq) / std::log(MaxFreq / MinFreq); }
double QFromNorm(double norm) noexcept { return MinQ * std::pow(MaxQ / MinQ, std::clamp(norm, 0.0, 1.0)); }
double NormFromQ(double q) noexcept { return std::log(std::clamp(q, MinQ, MaxQ) / MinQ) / std::log(MaxQ / MinQ); }

const ParamInfo &Info(int index) noexcept
{
    static const std::vector<ParamInfo> table = [] {
        std::vector<ParamInfo> t(Param::Count);
        auto global = [&](int i, const char *name, double min, double max, double def, bool stepped) {
            ParamInfo &p { t[size_t(i)] };
            std::snprintf(p.name, sizeof(p.name), "%s", name);
            std::snprintf(p.module, sizeof(p.module), "Output");
            p.min = min;
            p.max = max;
            p.def = def;
            p.stepped = stepped;
        };

        global(Param::Output, "Output Gain", -36.0, 36.0, 0.0, false);
        global(Param::Pan, "Output Pan", -1.0, 1.0, 0.0, false);
        global(Param::GainScale, "Gain Scale", 0.0, 2.0, 1.0, false);
        global(Param::AutoGain, "Auto Gain", 0.0, 1.0, 0.0, true);
        global(Param::Processing, "Processing Mode", 0.0, 2.0, 0.0, true);
        global(Param::Resolution, "Linear Phase Resolution", 0.0, ResolutionCount - 1, 1.0, true);
        global(Param::Oversampling, "Oversampling", 0.0, OversamplingCount - 1, 0.0, true);
        global(Param::Invert, "Phase Invert", 0.0, 1.0, 0.0, true);
        global(Param::Bypass, "Bypass", 0.0, 1.0, 0.0, true);

        static const char *const names[Param::BandParams] { "Used", "Enabled", "Shape", "Slope", "Frequency", "Gain", "Q", "Placement" };

        for (int b = 0; b < MaxBands; b++)
            for (int k = 0; k < Param::BandParams; k++)
            {
                ParamInfo &p { t[size_t(Param::Of(b, k))] };
                std::snprintf(p.name, sizeof(p.name), "Band %d %s", b + 1, names[k]);
                std::snprintf(p.module, sizeof(p.module), "Band %d", b + 1);
                p.stepped = true;
                p.min = 0.0;

                switch (k)
                {
                case Param::Used: p.max = 1.0; p.def = 0.0; break;
                case Param::Enabled: p.max = 1.0; p.def = 1.0; break;
                case Param::Shape: p.max = int(Shape::Count) - 1; p.def = 0.0; break;
                case Param::Slope: p.max = SlopeCount - 1; p.def = 1.0; break;
                case Param::Freq: p.max = 1.0; p.def = NormFromFreq(1000.0); p.stepped = false; break;
                case Param::Gain: p.min = -MaxGain; p.max = MaxGain; p.def = 0.0; p.stepped = false; break;
                case Param::Q: p.max = 1.0; p.def = NormFromQ(1.0); p.stepped = false; break;
                case Param::Placement: p.max = int(Placement::Count) - 1; p.def = 0.0; break;
                }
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

    const ParamInfo &info { Info(index) };
    value = std::clamp(value, info.min, info.max);

    if (info.stepped)
        value = std::round(value);

    if (m_values[index].exchange(value, std::memory_order_relaxed) != value)
        m_generation.fetch_add(1, std::memory_order_release);
}

Band Params::band(int index) const noexcept
{
    Band b;
    b.used = get(Param::Of(index, Param::Used)) > 0.5;
    b.enabled = get(Param::Of(index, Param::Enabled)) > 0.5;
    b.shape = Shape(int(get(Param::Of(index, Param::Shape))));
    b.slope = int(get(Param::Of(index, Param::Slope)));
    b.freq = FreqFromNorm(get(Param::Of(index, Param::Freq)));
    b.gain = get(Param::Of(index, Param::Gain));
    b.q = QFromNorm(get(Param::Of(index, Param::Q)));
    b.placement = Placement(int(get(Param::Of(index, Param::Placement))));

    if (!SlopeAllowed(b.shape, b.slope))
        b.slope = DefaultSlope(b.shape);

    return b;
}

Settings Params::settings() const noexcept
{
    Settings s;

    for (int i = 0; i < MaxBands; i++)
        s.bands[i] = band(i);

    s.gainScale = get(Param::GainScale);
    s.mode = Mode(int(get(Param::Processing)));
    s.resolution = int(get(Param::Resolution));
    s.oversampling = int(get(Param::Oversampling));
    s.outputDb = get(Param::Output);
    s.pan = get(Param::Pan);
    s.autoGain = get(Param::AutoGain) > 0.5;
    s.invert = get(Param::Invert) > 0.5;
    s.bypass = get(Param::Bypass) > 0.5;
    return s;
}

double AutoGainDb(const Settings &settings) noexcept
{
    // The curve's average over the audible range, on a logarithmic scale (pink noise sees it so)
    constexpr int Points { 32 };
    double sum { 0.0 };

    for (int p = 0; p < Points; p++)
    {
        const double f { 20.0 * std::pow(1000.0, (p + 0.5) / Points) };
        double lanes[2] { 1.0, 1.0 };

        for (const Band &b : settings.bands)
        {
            if (!b.active())
                continue;

            const double mag { std::norm(AnalogResponse(b, settings.gainScale, f, false)) };

            for (int lane = 0; lane < 2; lane++)
                if (b.lane(lane))
                    lanes[lane] *= mag;
        }

        sum += 5.0 * (std::log10(std::max(lanes[0], 1e-12)) + std::log10(std::max(lanes[1], 1e-12)));
    }

    return std::clamp(-sum / Points, -30.0, 30.0);
}

/* ---------------------------------------------- Iir ---------------------------------------------- */

void Iir::prepare(double sampleRate) noexcept
{
    m_sampleRate = sampleRate;

    for (Slot &slot : m_slots)
    {
        slot.topology = ~0u;
        slot.count = 0;
    }

    reset();
}

void Iir::reset() noexcept
{
    for (Slot &slot : m_slots)
        for (Stage &stage : slot.stages)
            stage.s1 = stage.s2 = V2 { 0.0, 0.0 };
}

void Iir::setTargets(const Settings &settings) noexcept
{
    m_scaleTarget = settings.gainScale;

    for (int i = 0; i < MaxBands; i++)
    {
        Slot &slot { m_slots[i] };
        const Band &target { settings.bands[i] };
        const uint32_t topology { target.active() ? 1u | uint32_t(target.shape) << 1 | uint32_t(target.slope) << 5
                                                         | uint32_t(target.placement) << 9 : 0u };
        slot.target = target;

        if (topology != slot.topology)
        {
            // Another kind of filter: no gliding to it. Its memories are kept if they still fit.
            const uint32_t before { slot.topology };
            const int count { slot.count };
            slot.topology = topology;
            slot.current = target;
            slot.moving = false;
            design(slot);

            if (count != slot.count || ((before >> 9) & 0xF) != ((topology >> 9) & 0xF))
                for (Stage &stage : slot.stages)
                    stage.s1 = stage.s2 = V2 { 0.0, 0.0 };

            continue;
        }

        if (target.freq != slot.current.freq || target.gain != slot.current.gain || target.q != slot.current.q)
            slot.moving = target.active();
    }
}

void Iir::design(Slot &slot) noexcept
{
    Biquad bq[MaxBiquads];
    const int count { slot.current.active() ? Biquads(slot.current, m_scale, m_sampleRate, bq) : 0 };
    const Biquad identity;
    const bool left { slot.current.lane(0) }, right { slot.current.lane(1) };

    for (int i = 0; i < count; i++)
    {
        const Biquad &l { left ? bq[i] : identity }, &r { right ? bq[i] : identity };
        Stage &s { slot.stages[i] };
        s.b0 = V2 { l.b0, r.b0 };
        s.b1 = V2 { l.b1, r.b1 };
        s.b2 = V2 { l.b2, r.b2 };
        s.a1 = V2 { l.a1, r.a1 };
        s.a2 = V2 { l.a2, r.a2 };

        if (i >= slot.count)
            s.s1 = s.s2 = V2 { 0.0, 0.0 };
    }

    slot.count = count;
}

void Iir::step(Slot &slot, double alpha) noexcept
{
    Band &c { slot.current };
    const Band &t { slot.target };
    const double lf { std::log(t.freq / c.freq) }, lq { std::log(t.q / c.q) }, g { t.gain - c.gain };

    if (std::abs(lf) < 1e-4 && std::abs(lq) < 1e-4 && std::abs(g) < 1e-3)
    {
        c.freq = t.freq;
        c.q = t.q;
        c.gain = t.gain;
        slot.moving = false;
    }
    else
    {
        c.freq *= std::exp(lf * alpha);
        c.q *= std::exp(lq * alpha);
        c.gain += g * alpha;
    }

    design(slot);
}

static inline void Run(V2 *x, int frames, V2 &s1, V2 &s2, V2 b0, V2 b1, V2 b2, V2 a1, V2 a2) noexcept
{
    // Transposed direct form II, in double precision
    V2 z1 { s1 }, z2 { s2 };

    for (int i = 0; i < frames; i++)
    {
        const V2 in { x[i] };
        const V2 y { b0 * in + z1 };
        z1 = b1 * in - a1 * y + z2;
        z2 = b2 * in - a2 * y;
        x[i] = y;
    }

    s1 = z1;
    s2 = z2;
}

void Iir::process(V2 *x, int frames) noexcept
{
    constexpr int Step { 32 }; // Coefficients glide every 32 samples

    for (int offset = 0; offset < frames; offset += Step)
    {
        const int n { std::min(Step, frames - offset) };
        V2 *block { x + offset };
        const double alpha { 1.0 - std::exp(-n / (0.010 * m_sampleRate)) };

        if (m_scale != m_scaleTarget)
        {
            m_scale += (m_scaleTarget - m_scale) * alpha;

            if (std::abs(m_scaleTarget - m_scale) < 1e-5)
                m_scale = m_scaleTarget;

            for (Slot &slot : m_slots)
                if (slot.current.active() && HasGain(slot.current.shape))
                    slot.moving = true;
        }

        bool midSide { false };

        for (Slot &slot : m_slots)
        {
            if (slot.moving)
                step(slot, alpha);

            if (!slot.count)
                continue;

            if (slot.current.midSide())
            {
                midSide = true;
                continue;
            }

            for (int s = 0; s < slot.count; s++)
            {
                Stage &st { slot.stages[s] };
                Run(block, n, st.s1, st.s2, st.b0, st.b1, st.b2, st.a1, st.a2);
            }
        }

        if (!midSide)
            continue;

        // M = (L + R) / 2, S = (L - R) / 2 and back: L = M + S, R = M - S
        for (int i = 0; i < n; i++)
        {
            const V2 v { block[i] };
            block[i] = V2 { 0.5 * (v[0] + v[1]), 0.5 * (v[0] - v[1]) };
        }

        for (Slot &slot : m_slots)
        {
            if (!slot.count || !slot.current.midSide())
                continue;

            for (int s = 0; s < slot.count; s++)
            {
                Stage &st { slot.stages[s] };
                Run(block, n, st.s1, st.s2, st.b0, st.b1, st.b2, st.a1, st.a2);
            }
        }

        for (int i = 0; i < n; i++)
        {
            const V2 v { block[i] };
            block[i] = V2 { v[0] + v[1], v[0] - v[1] };
        }
    }
}

/* ------------------------------------------ Oversampler ------------------------------------------ */

namespace
{

// Coefficients per stage: 10 for the first (the narrow transition above 20 kHz, ~105 dB), then 6 and 4
constexpr int Coefs1 { 10 }, Coefs2 { 6 }, Coefs3 { 4 };

#if defined(__SSE2__)
template <int NC> using Up = hiir::Upsampler2x2F64Sse2<NC>;
template <int NC> using Down = hiir::Downsampler2x2F64Sse2<NC>;
#else
// Two mono filters when there's no SSE2
template <int NC>
struct Up
{
    hiir::Upsampler2xFpuTpl<NC, double> ch[2];
    void set_coefs(const double *c) { ch[0].set_coefs(c); ch[1].set_coefs(c); }
    void clear_buffers() { ch[0].clear_buffers(); ch[1].clear_buffers(); }
    void process_block(double *out, const double *in, long n)
    {
        for (long i = 0; i < n; i++)
            for (int c = 0; c < 2; c++)
                ch[c].process_sample(out[4 * i + c], out[4 * i + 2 + c], in[2 * i + c]);
    }
};

template <int NC>
struct Down
{
    hiir::Downsampler2xFpuTpl<NC, double> ch[2];
    void set_coefs(const double *c) { ch[0].set_coefs(c); ch[1].set_coefs(c); }
    void clear_buffers() { ch[0].clear_buffers(); ch[1].clear_buffers(); }
    void process_block(double *out, const double *in, long n)
    {
        for (long i = 0; i < n; i++)
            for (int c = 0; c < 2; c++)
            {
                const double pair[2] { in[4 * i + c], in[4 * i + 2 + c] };
                out[2 * i + c] = ch[c].process_sample(pair);
            }
    }
};
#endif

/// The transition band of stage @p stage (1 to 3): from 20 kHz to half the stage's input rate, relative to its output rate.
double Transition(double sampleRate, int stage) noexcept
{
    const double rate { sampleRate * double(1 << stage) };
    return std::clamp(0.25 - 20000.0 / rate, 0.01, 0.24);
}

}

struct Oversampler::Impl
{
    Up<Coefs1> up1;
    Up<Coefs2> up2;
    Up<Coefs3> up3;
    Down<Coefs1> down1;
    Down<Coefs2> down2;
    Down<Coefs3> down3;
    std::vector<V2> a, b;
};

Oversampler::Oversampler() : m_impl(std::make_unique<Impl>()) {}
Oversampler::~Oversampler() = default;

void Oversampler::prepare(double sampleRate, int maxFrames)
{
    double c1[Coefs1], c2[Coefs2], c3[Coefs3];
    hiir::PolyphaseIir2Designer::compute_coefs_spec_order_tbw(c1, Coefs1, Transition(sampleRate, 1));
    hiir::PolyphaseIir2Designer::compute_coefs_spec_order_tbw(c2, Coefs2, Transition(sampleRate, 2));
    hiir::PolyphaseIir2Designer::compute_coefs_spec_order_tbw(c3, Coefs3, Transition(sampleRate, 3));
    m_impl->up1.set_coefs(c1);
    m_impl->down1.set_coefs(c1);
    m_impl->up2.set_coefs(c2);
    m_impl->down2.set_coefs(c2);
    m_impl->up3.set_coefs(c3);
    m_impl->down3.set_coefs(c3);
    m_impl->a.assign(size_t(maxFrames) * 8, V2 { 0.0, 0.0 });
    m_impl->b.assign(size_t(maxFrames) * 8, V2 { 0.0, 0.0 });
    reset();
}

void Oversampler::reset() noexcept
{
    m_impl->up1.clear_buffers();
    m_impl->up2.clear_buffers();
    m_impl->up3.clear_buffers();
    m_impl->down1.clear_buffers();
    m_impl->down2.clear_buffers();
    m_impl->down3.clear_buffers();
}

void Oversampler::setStages(int stages) noexcept
{
    stages = std::clamp(stages, 0, 3);

    if (stages != m_stages)
    {
        m_stages = stages;
        reset();
    }
}

V2 *Oversampler::up(const V2 *in, int frames) noexcept
{
    auto *a { reinterpret_cast<double*>(m_impl->a.data()) }, *b { reinterpret_cast<double*>(m_impl->b.data()) };
    m_impl->up1.process_block(a, reinterpret_cast<const double*>(in), frames);

    if (m_stages == 1)
        return m_impl->a.data();

    m_impl->up2.process_block(b, a, 2 * frames);

    if (m_stages == 2)
        return m_impl->b.data();

    m_impl->up3.process_block(a, b, 4 * frames);
    return m_impl->a.data();
}

void Oversampler::down(V2 *out, int frames) noexcept
{
    auto *a { reinterpret_cast<double*>(m_impl->a.data()) }, *b { reinterpret_cast<double*>(m_impl->b.data()) };
    double *o { reinterpret_cast<double*>(out) };

    switch (m_stages)
    {
    case 3:
        m_impl->down3.process_block(b, a, 4 * frames);
        m_impl->down2.process_block(a, b, 2 * frames);
        m_impl->down1.process_block(o, a, frames);
        break;
    case 2:
        m_impl->down2.process_block(a, b, 2 * frames);
        m_impl->down1.process_block(o, a, frames);
        break;
    default:
        m_impl->down1.process_block(o, a, frames);
        break;
    }
}

V2 *Oversampler::buffer() noexcept
{
    return m_stages == 2 ? m_impl->b.data() : m_impl->a.data();
}

double Oversampler::Latency(double sampleRate, int stages) noexcept
{
    // Each stage delays by its group delay at low frequencies, at its own rate (HIIR's figure covers
    // the way up and the way down: measured, a 2x stage at 48 kHz delays 3.9 samples)
    double c[Coefs1], total { 0.0 };
    const int counts[3] { Coefs1, Coefs2, Coefs3 };

    for (int stage = 1; stage <= std::clamp(stages, 0, 3); stage++)
    {
        const int n { counts[stage - 1] };
        hiir::PolyphaseIir2Designer::compute_coefs_spec_order_tbw(c, n, Transition(sampleRate, stage));
        const double delay { hiir::PolyphaseIir2Designer::compute_group_delay(c, n, 1000.0 / (sampleRate * (1 << stage)), false) };
        total += delay / double(1 << stage);
    }

    return total;
}

/* ------------------------------------------- Convolver ------------------------------------------- */

FirSet::FirSet(int partition, int partitions) noexcept : partition(partition), partitions(partitions) {}

FirSet::~FirSet()
{
    for (auto &row : h)
        for (float *entry : row)
            Free(entry);
}

float *FirSet::add(int out, int in) noexcept
{
    if (!h[out][in])
        h[out][in] = Aligned<float>(size_t(partitions) * size_t(2 * partition));

    return h[out][in];
}

Convolver::~Convolver()
{
    clear();
}

void Convolver::prepare(int partition, int maxPartitions)
{
    if (partition == m_partition && maxPartitions == m_maxPartitions && m_setup)
    {
        reset();
        return;
    }

    clear();
    m_partition = partition;
    m_maxPartitions = maxPartitions;
    m_setup = pffft_new_setup(2 * partition, PFFFT_REAL);
    const size_t frame { size_t(2 * partition) };

    for (int ch = 0; ch < 2; ch++)
    {
        m_fdl[ch] = Aligned<float>(frame * size_t(maxPartitions));
        m_frame[ch] = Aligned<float>(frame);
        m_acc[ch] = Aligned<float>(frame);
        m_accNew[ch] = Aligned<float>(frame);
        m_out[ch] = Aligned<float>(size_t(partition));
    }

    m_time = Aligned<float>(frame);
    m_timeNew = Aligned<float>(frame);
    m_work = Aligned<float>(frame);
    reset();
}

void Convolver::reset() noexcept
{
    if (!m_setup)
        return;

    const size_t frame { size_t(2 * m_partition) };

    for (int ch = 0; ch < 2; ch++)
    {
        std::memset(m_fdl[ch], 0, frame * size_t(m_maxPartitions) * sizeof(float));
        std::memset(m_frame[ch], 0, frame * sizeof(float));
        std::memset(m_acc[ch], 0, frame * sizeof(float));
        std::memset(m_out[ch], 0, size_t(m_partition) * sizeof(float));
    }

    m_head = m_pos = m_spread = 0;
}

void Convolver::clear() noexcept
{
    delete m_active;
    m_active = nullptr;
    delete m_pending.exchange(nullptr);
    collect();

    for (int ch = 0; ch < 2; ch++)
    {
        Free(m_fdl[ch]);
        Free(m_frame[ch]);
        Free(m_acc[ch]);
        Free(m_accNew[ch]);
        Free(m_out[ch]);
        m_fdl[ch] = m_frame[ch] = m_acc[ch] = m_accNew[ch] = m_out[ch] = nullptr;
    }

    Free(m_time);
    Free(m_timeNew);
    Free(m_work);
    m_time = m_timeNew = m_work = nullptr;

    if (m_setup)
        pffft_destroy_setup(m_setup);

    m_setup = nullptr;
    m_partition = m_maxPartitions = 0;
}

void Convolver::offer(FirSet *set) noexcept
{
    delete m_pending.exchange(set);
}

void Convolver::collect() noexcept
{
    for (auto &slot : m_retired)
        delete slot.exchange(nullptr);
}

void Convolver::accumulate(const FirSet &set, float *const acc[2], int partition, int head) noexcept
{
    const int frame { 2 * m_partition };
    const int slot { ((head - partition) % m_maxPartitions + m_maxPartitions) % m_maxPartitions };

    for (int out = 0; out < 2; out++)
        for (int in = 0; in < 2; in++)
            if (const float *h { set.h[out][in] })
                pffft_zconvolve_accumulate(m_setup, m_fdl[in] + slot * frame, h + partition * frame, acc[out], 1.0f);
}

void Convolver::process(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept
{
    const float *in[2] { inL, inR };
    float *out[2] { outL, outR };
    int done { 0 };

    while (done < frames)
    {
        const int n { std::min(frames - done, m_partition - m_pos) };

        // In first: the output may be the input's buffer
        for (int ch = 0; ch < 2; ch++)
            std::memcpy(m_frame[ch] + m_partition + m_pos, in[ch] + done, size_t(n) * sizeof(float));

        for (int ch = 0; ch < 2; ch++)
            std::memcpy(out[ch] + done, m_out[ch] + m_pos, size_t(n) * sizeof(float));

        m_pos += n;
        done += n;

        // The older partitions don't need this block: they're done a bit at a time while it fills
        if (m_active)
        {
            const int target { (m_active->partitions - 1) * m_pos / m_partition };

            for (; m_spread < target; m_spread++)
                accumulate(*m_active, m_acc, m_spread + 1, m_head + 1);
        }

        if (m_pos == m_partition)
        {
            block();
            m_pos = 0;
        }
    }
}

void Convolver::block() noexcept
{
    const int P { m_partition }, frame { 2 * P };

    // What's left of the older partitions (they use the slots before the new one)
    if (m_active)
        for (; m_spread < m_active->partitions - 1; m_spread++)
            accumulate(*m_active, m_acc, m_spread + 1, m_head + 1);

    // The spectrum of the last two blocks of input
    m_head = (m_head + 1) % m_maxPartitions;

    for (int ch = 0; ch < 2; ch++)
    {
        pffft_transform(m_setup, m_frame[ch], m_fdl[ch] + m_head * frame, m_work, PFFFT_FORWARD);
        std::memmove(m_frame[ch], m_frame[ch] + P, size_t(P) * sizeof(float));
    }

    // A new filter, if there's somewhere to put the old one until the designer frees it
    FirSet *next { nullptr };
    int retired { -1 };

    if (m_pending.load(std::memory_order_relaxed))
    {
        for (int i = 0; i < RetiredSlots && retired < 0; i++)
            if (!m_retired[i].load(std::memory_order_acquire))
                retired = i;

        if (retired >= 0 || !m_active)
            next = m_pending.exchange(nullptr, std::memory_order_acq_rel);
    }

    if (m_active)
    {
        accumulate(*m_active, m_acc, 0, m_head);

        for (int ch = 0; ch < 2; ch++)
        {
            pffft_transform(m_setup, m_acc[ch], m_time, m_work, PFFFT_BACKWARD);
            std::memcpy(m_out[ch], m_time + P, size_t(P) * sizeof(float));
        }
    }

    if (next)
    {
        for (int ch = 0; ch < 2; ch++)
            std::memset(m_accNew[ch], 0, size_t(frame) * sizeof(float));

        for (int k = 0; k < next->partitions; k++)
            accumulate(*next, m_accNew, k, m_head);

        for (int ch = 0; ch < 2; ch++)
        {
            pffft_transform(m_setup, m_accNew[ch], m_timeNew, m_work, PFFFT_BACKWARD);

            if (!m_active)
            {
                std::memcpy(m_out[ch], m_timeNew + P, size_t(P) * sizeof(float));
                continue;
            }

            // From the old filter to the new one over the block (a raised cosine)
            for (int i = 0; i < P; i++)
            {
                const float f { 0.5f - 0.5f * std::cos(float(Pi) * (float(i) + 0.5f) / float(P)) };
                m_out[ch][i] += (m_timeNew[P + i] - m_out[ch][i]) * f;
            }
        }

        if (m_active)
            m_retired[retired].store(m_active, std::memory_order_release);

        m_active = next;
    }

    for (int ch = 0; ch < 2; ch++)
        std::memset(m_acc[ch], 0, size_t(frame) * sizeof(float));

    m_spread = 0;
}

/* -------------------------------------------- Engine --------------------------------------------- */

Engine::Engine(Params &params) : m_params(params) {}

Engine::~Engine()
{
    deactivate();
    Free(m_x);

    for (int ch = 0; ch < 2; ch++)
    {
        Free(m_a[ch]);
        Free(m_b[ch]);
        Free(m_delay[ch]);
    }
}

int Engine::latency(Mode mode, int resolution, int oversampling) const noexcept
{
    switch (mode)
    {
    case Mode::NaturalPhase:
        return (NaturalDelay + NaturalPartition) * m_scale;
    case Mode::LinearPhase:
        return (LinearSizes[std::clamp(resolution, 0, ResolutionCount - 1)] / 2 + LinearPartition) * m_scale;
    default:
        return m_oversamplingLatency[std::clamp(oversampling, 0, OversamplingCount - 1)];
    }
}

int Engine::latency() const noexcept
{
    return latency(Mode(int(m_params.get(Param::Processing))), int(m_params.get(Param::Resolution)),
                   int(m_params.get(Param::Oversampling)));
}

void Engine::activate(double sampleRate, int maxFrames)
{
    deactivate();
    m_sampleRate = sampleRate;
    m_maxFrames = maxFrames;
    m_scale = RateScale(sampleRate);

    for (int i = 0; i < OversamplingCount; i++)
        m_oversamplingLatency[i] = int(std::lround(Oversampler::Latency(sampleRate, i)));

    if (!m_x)
    {
        m_x = Aligned<V2>(Chunk);

        for (int ch = 0; ch < 2; ch++)
        {
            m_a[ch] = Aligned<float>(Chunk);
            m_b[ch] = Aligned<float>(Chunk);
        }
    }

    // The dry signal, delayed as much as the wet one (bypass, and while a filter is on its way)
    const int delay { latency(Mode::LinearPhase, ResolutionCount - 1, 0) + Chunk + 64 };

    if (delay != m_delaySize)
    {
        for (int ch = 0; ch < 2; ch++)
        {
            Free(m_delay[ch]);
            m_delay[ch] = Aligned<float>(size_t(delay));
        }

        m_delaySize = delay;
    }

    m_oversampler.prepare(sampleRate, Chunk);
    m_natural.prepare(NaturalPartition * m_scale, NaturalTaps / NaturalPartition);
    m_linear.prepare(LinearPartition * m_scale, LinearSizes[ResolutionCount - 1] / LinearPartition);
    m_generation = 0;
    m_mode = Mode::Count;
    reset();

    m_running.store(true);
    m_designer = std::thread([this] { designLoop(); });
    m_active = true;
}

void Engine::deactivate()
{
    if (!m_running.exchange(false))
        return;

    {
        std::lock_guard lock { m_mutex };
        m_wake.notify_all();
    }

    m_designer.join();
    m_active = false;
}

void Engine::reset() noexcept
{
    m_iir.reset();
    m_oversampler.reset();
    m_natural.reset();
    m_linear.reset();

    for (int ch = 0; ch < 2; ch++)
        if (m_delay[ch])
            std::memset(m_delay[ch], 0, size_t(m_delaySize) * sizeof(float));

    m_delayPos = 0;
}

void Engine::update() noexcept
{
    const uint32_t generation { m_params.generation() };

    if (generation == m_generation)
        return;

    m_generation = generation;
    m_settings = m_params.settings();
    const int stages { m_settings.mode == Mode::ZeroLatency ? m_settings.oversampling : 0 };

    if (m_settings.mode != m_mode || stages != (m_oversampler.factor() > 1 ? int(std::log2(m_oversampler.factor())) : 0))
    {
        // Another way to process: from scratch
        if (m_settings.mode != m_mode)
        {
            m_natural.reset();
            m_linear.reset();
        }

        m_mode = m_settings.mode;
        m_oversampler.setStages(stages);
        m_iir.prepare(m_sampleRate * m_oversampler.factor());
    }

    m_iir.setTargets(m_settings);
    autoGainDb.store(m_settings.autoGain ? float(AutoGainDb(m_settings)) : 0.0f, std::memory_order_relaxed);
}

void Engine::process(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept
{
    for (int done = 0; done < frames; done += Chunk)
    {
        const int n { std::min(Chunk, frames - done) };
        chunk(inL + done, inR + done, outL + done, outR + done, n);
    }
}

void Engine::chunk(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept
{
    update();

    const uint32_t written { analyzerWritten.load(std::memory_order_relaxed) };
    constexpr uint32_t Mask { AnalyzerSize - 1 };

    for (int i = 0; i < frames; i++)
        preRing[(written + uint32_t(i)) & Mask] = 0.5f * (inL[i] + inR[i]);

    // The dry signal, delayed by the latency of the mode
    const int stages { m_mode == Mode::ZeroLatency ? m_settings.oversampling : 0 };
    const int latency { this->latency(m_mode, m_settings.resolution, stages) };
    float *dry[2] { m_b[0], m_b[1] };

    for (int i = 0; i < frames; i++)
    {
        const int write { (m_delayPos + i) % m_delaySize };
        const int read { ((m_delayPos + i - latency) % m_delaySize + m_delaySize) % m_delaySize };
        m_delay[0][write] = inL[i];
        m_delay[1][write] = inR[i];
        dry[0][i] = m_delay[0][read];
        dry[1][i] = m_delay[1][read];
    }

    m_delayPos = (m_delayPos + frames) % m_delaySize;

    // The equalized signal, in m_a
    float *wet[2] { m_a[0], m_a[1] };

    if (m_mode == Mode::LinearPhase)
    {
        m_linear.process(inL, inR, wet[0], wet[1], frames);

        if (!m_linear.ready())
            for (int ch = 0; ch < 2; ch++)
                std::memcpy(wet[ch], dry[ch], size_t(frames) * sizeof(float));
    }
    else
    {
        for (int i = 0; i < frames; i++)
            m_x[i] = V2 { inL[i], inR[i] };

        if (m_oversampler.factor() > 1)
        {
            V2 *up { m_oversampler.up(m_x, frames) };
            m_iir.process(up, frames * m_oversampler.factor());
            m_oversampler.down(m_x, frames);
        }
        else
            m_iir.process(m_x, frames);

        for (int i = 0; i < frames; i++)
        {
            wet[0][i] = float(m_x[i][0]);
            wet[1][i] = float(m_x[i][1]);
        }

        if (m_mode == Mode::NaturalPhase)
        {
            if (m_natural.ready())
                m_natural.process(wet[0], wet[1], wet[0], wet[1], frames);
            else
            {
                // Keeps its history going until the first filter is there
                m_natural.process(wet[0], wet[1], wet[0], wet[1], frames);

                for (int ch = 0; ch < 2; ch++)
                    std::memcpy(wet[ch], dry[ch], size_t(frames) * sizeof(float));
            }
        }
    }

    // Output: gain (and make-up), balance, polarity, then the bypass crossfade
    const double db { m_settings.outputDb + double(autoGainDb.load(std::memory_order_relaxed)) };
    const double gain { std::pow(10.0, db / 20.0) * (m_settings.invert ? -1.0 : 1.0) };
    const double pan { m_settings.pan };
    const double target[2] { gain * (pan > 0.0 ? 1.0 - pan : 1.0), gain * (pan < 0.0 ? 1.0 + pan : 1.0) };
    const double glide { 1.0 - std::exp(-1.0 / (0.005 * m_sampleRate)) };
    const double dryTarget { m_settings.bypass ? 1.0 : 0.0 };
    float *out[2] { outL, outR };
    float peaks[2] {};

    for (int i = 0; i < frames; i++)
    {
        m_dry += (dryTarget - m_dry) * glide;

        for (int ch = 0; ch < 2; ch++)
        {
            m_gain[ch] += (target[ch] - m_gain[ch]) * glide;
            const double y { double(wet[ch][i]) * m_gain[ch] * (1.0 - m_dry) + double(dry[ch][i]) * m_dry };
            out[ch][i] = float(y);
            peaks[ch] = std::max(peaks[ch], float(std::abs(y)));
        }

        postRing[(written + uint32_t(i)) & Mask] = 0.5f * (outL[i] + outR[i]);
    }

    analyzerWritten.store(written + uint32_t(frames), std::memory_order_release);

    for (int ch = 0; ch < 2; ch++)
    {
        float old { peak[ch].load(std::memory_order_relaxed) };
        while (peaks[ch] > old && !peak[ch].compare_exchange_weak(old, peaks[ch], std::memory_order_relaxed)) {}
    }
}

/* ------------------------------------------- Designer -------------------------------------------- */

void Engine::designLoop()
{
    Settings last;
    bool designed { false };
    uint32_t lastGeneration { 0 };

    while (m_running.load())
    {
        {
            std::unique_lock lock { m_mutex };
            m_wake.wait_for(lock, std::chrono::milliseconds(10), [this] { return !m_running.load(); });
        }

        if (!m_running.load())
            break;

        m_natural.collect();
        m_linear.collect();

        const uint32_t generation { m_params.generation() };

        if (generation == lastGeneration)
            continue;

        lastGeneration = generation;
        const Settings settings { m_params.settings() };

        if (settings.mode == Mode::ZeroLatency || (designed && SameFilter(settings, last)))
            continue;

        if (settings.mode == Mode::LinearPhase)
            m_linear.offer(designLinear(settings));
        else
            m_natural.offer(designNatural(settings));

        last = settings;
        designed = true;
    }
}

namespace
{

/// The bands' analog sections, once (the designs evaluate them at thousands of frequencies).
struct Prototype
{
    Section sections[MaxSections];
    int count { 0 };
    bool brickwall { false };
    const Band *band { nullptr };
};

/// The 2x2 matrix of L/R bands then M/S bands: T = M⁻¹ diag(m, s) M diag(l, r).
template <typename T>
void Matrix(T l, T r, T m, T s, T out[2][2]) noexcept
{
    const T sum { (m + s) * 0.5 }, diff { (m - s) * 0.5 };
    out[0][0] = sum * l;
    out[0][1] = diff * r;
    out[1][0] = diff * l;
    out[1][1] = sum * r;
}

/// The entries of @p spectra (bins 0 to N/2, complex) as partitioned filters of @p set.
void Partition(FirSet &set, int out, int in, const float *taps, int count)
{
    const int P { set.partition };
    PFFFT_Setup *setup { pffft_new_setup(2 * P, PFFFT_REAL) };
    float *frame { Aligned<float>(size_t(2 * P)) }, *work { Aligned<float>(size_t(2 * P)) };
    float *dst { set.add(out, in) };
    const float scale { 1.0f / float(2 * P) }; // PFFFT doesn't normalize: done once here

    for (int k = 0; k < set.partitions; k++)
    {
        std::memset(frame, 0, size_t(2 * P) * sizeof(float));

        for (int i = 0; i < P && k * P + i < count; i++)
            frame[i] = taps[k * P + i] * scale;

        pffft_transform(setup, frame, dst + size_t(k) * size_t(2 * P), work, PFFFT_FORWARD);
    }

    Free(frame);
    Free(work);
    pffft_destroy_setup(setup);
}

}

FirSet *Engine::designLinear(const Settings &settings) const
{
    const int N { LinearSizes[std::clamp(settings.resolution, 0, ResolutionCount - 1)] * m_scale };
    const int P { LinearPartition * m_scale };
    const int bins { N / 2 + 1 };

    Prototype protos[MaxBands];
    bool midSide { false };

    for (int b = 0; b < MaxBands; b++)
    {
        const Band &band { settings.bands[b] };
        protos[b].band = &band;
        protos[b].brickwall = Brickwall(band);
        protos[b].count = band.active() && !protos[b].brickwall ? Sections(band, settings.gainScale, protos[b].sections) : 0;
        midSide |= band.active() && band.midSide();
    }

    // The magnitude of each lane, then the matrix entries, at every bin
    std::vector<double> T[2][2];

    for (auto &row : T)
        for (auto &entry : row)
            entry.assign(size_t(N), 0.0);

    for (int k = 0; k < bins; k++)
    {
        const double f { double(k) * m_sampleRate / N }, w { 2.0 * Pi * f };
        double lanes[4] { 1.0, 1.0, 1.0, 1.0 }; // l, r, m, s

        for (const Prototype &p : protos)
        {
            const Band &band { *p.band };

            if (!band.active())
                continue;

            double mag { 1.0 };

            if (p.brickwall)
                mag = (band.shape == Shape::LowCut ? f >= band.freq : f <= band.freq) ? 1.0 : 0.0;
            else
            {
                double norm { 1.0 };

                for (int s = 0; s < p.count; s++)
                    norm *= Norm(p.sections[s], w);

                mag = std::sqrt(norm);
            }

            const int base { band.midSide() ? 2 : 0 };

            for (int lane = 0; lane < 2; lane++)
                if (band.lane(lane))
                    lanes[base + lane] *= mag;
        }

        double t[2][2];
        Matrix(lanes[0], lanes[1], lanes[2], lanes[3], t);

        // The packed spectrum PFFFT's ordered transforms use: DC, Nyquist, then (re, im) pairs
        for (int o = 0; o < 2; o++)
            for (int i = 0; i < 2; i++)
            {
                std::vector<double> &spectrum { T[o][i] };

                if (k == 0)
                    spectrum[0] = t[o][i];
                else if (k == N / 2)
                    spectrum[1] = t[o][i];
                else
                    spectrum[size_t(2 * k)] = t[o][i];
            }
    }

    auto *set { new FirSet(P, N / P) };
    PFFFTD_Setup *setup { pffftd_new_setup(N, PFFFT_REAL) };
    double *buffer { Aligned<double>(size_t(N)) }, *time { Aligned<double>(size_t(N)) }, *work { Aligned<double>(size_t(N)) };
    std::vector<float> taps(static_cast<size_t>(N));
    const double beta { 9.0 }, i0 { BesselI0(beta) };

    for (int o = 0; o < 2; o++)
        for (int i = 0; i < 2; i++)
        {
            // Without M/S bands the off-diagonal entries are nothing
            if (o != i && !midSide)
                continue;

            std::memcpy(buffer, T[o][i].data(), size_t(N) * sizeof(double));
            pffftd_transform_ordered(setup, buffer, time, work, PFFFT_BACKWARD);

            // Zero phase, centered at 0: moved to the middle (the latency) and windowed (Kaiser)
            double peak { 0.0 };

            for (int n = 0; n < N; n++)
            {
                const double x { (double(n) - N / 2) / (N / 2) };
                const double window { BesselI0(beta * std::sqrt(std::max(0.0, 1.0 - x * x))) / i0 };
                taps[size_t(n)] = float(time[size_t((n + N / 2) % N)] / N * window);
                peak = std::max(peak, std::abs(double(taps[size_t(n)])));
            }

            if (o != i && peak < 1e-9)
                continue;

            Partition(*set, o, i, taps.data(), N);
        }

    Free(buffer);
    Free(time);
    Free(work);
    pffftd_destroy_setup(setup);
    return set;
}

FirSet *Engine::designNatural(const Settings &settings) const
{
    const int N { NaturalGrid * m_scale }, taps { NaturalTaps * m_scale }, delay { NaturalDelay * m_scale };
    const int P { NaturalPartition * m_scale };
    const int bins { N / 2 + 1 };

    // The analog prototypes and the biquads the processing runs (at the targets, not oversampled)
    struct Pair { Prototype analog; Biquad biquads[MaxBiquads]; int biquadCount { 0 }; };
    std::vector<Pair> pairs(MaxBands);
    bool midSide { false };

    for (int b = 0; b < MaxBands; b++)
    {
        const Band &band { settings.bands[b] };
        Pair &p { pairs[size_t(b)] };
        p.analog.band = &band;

        if (!band.active())
            continue;

        p.analog.count = Sections(band, settings.gainScale, p.analog.sections);
        p.biquadCount = Biquads(band, settings.gainScale, m_sampleRate, p.biquads);
        midSide |= band.midSide();
    }

    std::vector<Complex> C[2][2];

    for (auto &row : C)
        for (auto &entry : row)
            entry.assign(size_t(bins), 0.0);

    for (int k = 0; k < bins; k++)
    {
        const double omega { 2.0 * Pi * k / N }, w { omega * m_sampleRate };
        Complex analog[4] { 1.0, 1.0, 1.0, 1.0 }, digital[4] { 1.0, 1.0, 1.0, 1.0 };

        for (const Pair &p : pairs)
        {
            const Band &band { *p.analog.band };

            if (!band.active())
                continue;

            Complex a { 1.0 }, d { 1.0 };

            for (int s = 0; s < p.analog.count; s++)
                a *= p.analog.sections[s].response(w);

            for (int s = 0; s < p.biquadCount; s++)
                d *= p.biquads[s].response(omega);

            const int base { band.midSide() ? 2 : 0 };

            for (int lane = 0; lane < 2; lane++)
                if (band.lane(lane))
                {
                    analog[base + lane] *= a;
                    digital[base + lane] *= d;
                }
        }

        // C = T_analog · T_digital⁻¹ = M⁻¹ Y M, with T = M⁻¹ diag(m, s) M diag(l, r):
        // X = M diag(la/li, ra/ri) M⁻¹ and Y = diag(ma, sa) X diag(1/mi, 1/si). The ratios of a lane
        // go to 1 where both responses vanish (a cut at DC), instead of 0/0.
        const Complex p { Ratio(analog[0], digital[0]) }, q { Ratio(analog[1], digital[1]) };
        const Complex x00 { (p + q) * 0.5 }, x01 { (p - q) * 0.5 };
        const Complex y00 { Ratio(analog[2], digital[2]) * x00 }, y11 { Ratio(analog[3], digital[3]) * x00 };
        const Complex y01 { analog[2] * x01 * Reciprocal(digital[3]) }, y10 { analog[3] * x01 * Reciprocal(digital[2]) };
        Complex c[2][2];
        c[0][0] = 0.5 * ((y00 + y10) + (y01 + y11));
        c[0][1] = 0.5 * ((y00 + y10) - (y01 + y11));
        c[1][0] = 0.5 * ((y00 - y10) + (y01 - y11));
        c[1][1] = 0.5 * ((y00 - y10) - (y01 - y11));

        // Delayed by the correction's latency, so the part before the impulse fits
        const Complex shift { std::polar(1.0, -omega * delay) };

        for (int o = 0; o < 2; o++)
            for (int i = 0; i < 2; i++)
                C[o][i][size_t(k)] = c[o][i] * shift;
    }

    auto *set { new FirSet(P, taps / P) };
    PFFFTD_Setup *setup { pffftd_new_setup(N, PFFFT_REAL) };
    double *buffer { Aligned<double>(size_t(N)) }, *time { Aligned<double>(size_t(N)) }, *work { Aligned<double>(size_t(N)) };
    std::vector<float> fir(static_cast<size_t>(taps));

    for (int o = 0; o < 2; o++)
        for (int i = 0; i < 2; i++)
        {
            if (o != i && !midSide)
                continue;

            const std::vector<Complex> &spectrum { C[o][i] };
            buffer[0] = spectrum[0].real();
            buffer[1] = spectrum[size_t(N / 2)].real();

            for (int k = 1; k < N / 2; k++)
            {
                buffer[2 * k] = spectrum[size_t(k)].real();
                buffer[2 * k + 1] = spectrum[size_t(k)].imag();
            }

            pffftd_transform_ordered(setup, buffer, time, work, PFFFT_BACKWARD);

            // Half a Hann window rising to the delay, another falling to the end
            double peak { 0.0 };

            for (int n = 0; n < taps; n++)
            {
                const double window { n < delay ? 0.5 - 0.5 * std::cos(Pi * n / delay)
                                                : 0.5 + 0.5 * std::cos(Pi * (n - delay) / (taps - delay)) };
                fir[size_t(n)] = float(time[size_t(n)] / N * window);
                peak = std::max(peak, std::abs(double(fir[size_t(n)])));
            }

            if (o != i && peak < 1e-9)
                continue;

            Partition(*set, o, i, fir.data(), taps);
        }

    Free(buffer);
    Free(time);
    Free(work);
    pffftd_destroy_setup(setup);
    return set;
}

}
