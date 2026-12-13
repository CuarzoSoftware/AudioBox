/*
 * AudioBox EQ: the processing.
 *
 * Three modes:
 *  - Zero Latency: the bands' matched biquads (Design.h), in double precision, both channels (L/R or
 *    M/S) at once with SIMD. Optionally oversampled (2x, 4x or 8x) with HIIR's polyphase halfband
 *    filters, which moves the bands far from Nyquist.
 *  - Natural Phase: the same biquads followed by a short FIR that turns their response into the
 *    analog prototype's, phase included (what's left of the biquads' deviation, near Nyquist).
 *  - Linear Phase: a FIR with the analog magnitude and no phase shift, as long as the resolution
 *    asks (4096 to 131072 taps at 48 kHz).
 *
 * The FIRs are made by a thread of their own and run by a uniformly partitioned convolution
 * (PFFFT), its work spread over the block so no callback takes the whole cost. Bands on L/R and
 * on M/S together make one 2x2 filter, so mixing them doesn't add latency.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Design.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

struct PFFFT_Setup;

namespace EQ
{

typedef double V2 __attribute__((vector_size(16))); ///< Both channels of a sample

enum class Mode : int { ZeroLatency, NaturalPhase, LinearPhase, Count };
constexpr int ResolutionCount { 5 };
constexpr int OversamplingCount { 4 }; ///< Off, 2x, 4x, 8x

const char *ModeName(Mode mode) noexcept;
const char *ResolutionName(int resolution) noexcept;
const char *OversamplingName(int oversampling) noexcept;

/* ------------------------------------------- Parameters ------------------------------------------ */

namespace Param
{
    enum Global : int { Output, Pan, GainScale, AutoGain, Processing, Resolution, Oversampling, Invert, Bypass, Globals };
    enum PerBand : int { Used, Enabled, Shape, Slope, Freq, Gain, Q, Placement, BandParams };
    constexpr int Count { Globals + MaxBands * BandParams };
    constexpr int Of(int band, int param) noexcept { return Globals + band * BandParams + param; }
}

struct ParamInfo
{
    char name[48];
    char module[24];
    double min, max, def;
    bool stepped;
};

/// The description of parameter @p index (CLAP's params extension).
const ParamInfo &Info(int index) noexcept;

/// Frequencies and Q are saved normalized (0 to 1, logarithmic), so hosts' sliders feel right.
double FreqFromNorm(double norm) noexcept;
double NormFromFreq(double freq) noexcept;
double QFromNorm(double norm) noexcept;
double NormFromQ(double q) noexcept;

/// Everything the processing needs, at a moment.
struct Settings
{
    Band bands[MaxBands];
    double gainScale { 1.0 };
    Mode mode { Mode::ZeroLatency };
    int resolution { 1 }, oversampling { 0 };
    double outputDb { 0.0 }, pan { 0.0 };
    bool autoGain { false }, invert { false }, bypass { false };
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
    Band band(int index) const noexcept;

private:
    std::atomic<double> m_values[Param::Count];
    std::atomic<uint32_t> m_generation { 1 };
};

/// The automatic make-up gain (dB) for @p settings: minus the average of the curve, 20 Hz to 20 kHz.
double AutoGainDb(const Settings &settings) noexcept;

/* -------------------------------------------- Pieces --------------------------------------------- */

/// The bands' biquads, smoothed while their parameters move.
class Iir
{
public:
    void prepare(double sampleRate) noexcept;
    void reset() noexcept;
    void setTargets(const Settings &settings) noexcept;
    void process(V2 *x, int frames) noexcept;

private:
    struct Stage { V2 b0, b1, b2, a1, a2, s1, s2; };
    struct Slot
    {
        Band target, current;
        uint32_t topology { ~0u };
        int count { 0 };
        bool moving { false };
        Stage stages[MaxBiquads];
    };

    void design(Slot &slot) noexcept;
    void step(Slot &slot, double alpha) noexcept;

    Slot m_slots[MaxBands];
    double m_sampleRate { 48000.0 }, m_scale { 1.0 }, m_scaleTarget { 1.0 };
};

/// 2x, 4x or 8x up and down, stereo (HIIR).
class Oversampler
{
public:
    Oversampler();
    ~Oversampler();
    void prepare(double sampleRate, int maxFrames);
    void reset() noexcept;
    int factor() const noexcept { return 1 << m_stages; }
    void setStages(int stages) noexcept; ///< 0 to 3
    V2 *up(const V2 *in, int frames) noexcept;   ///< frames * factor() frames, until down()
    void down(V2 *out, int frames) noexcept;
    V2 *buffer() noexcept; ///< Where down() takes the oversampled frames from (what up() returned)
    static double Latency(double sampleRate, int stages) noexcept; ///< In samples at @p sampleRate

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    int m_stages { 0 };
};

/// A FIR in pieces ready for the convolution: out[o] = Σ h[o][i] * in[i].
struct FirSet
{
    FirSet(int partition, int partitions) noexcept;
    ~FirSet();
    float *add(int out, int in) noexcept; ///< The entry's spectra (partitions × 2·partition floats)
    int partition, partitions;
    float *h[2][2] {};
};

/// Uniformly partitioned overlap-save convolution, stereo, the work spread over the block.
class Convolver
{
public:
    ~Convolver();
    void prepare(int partition, int maxPartitions);
    void reset() noexcept;
    bool ready() const noexcept { return m_active != nullptr; }
    int partition() const noexcept { return m_partition; }

    /// @p inR / @p outR may be the same as the left ones.
    void process(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept;

    /// Hands a new filter over (designer thread): taken at the next block, crossfaded.
    void offer(FirSet *set) noexcept;

    /// Frees the filters the processing no longer uses (designer thread).
    void collect() noexcept;

    /// Frees everything (no processing running).
    void clear() noexcept;

private:
    void block() noexcept;
    void accumulate(const FirSet &set, float *const acc[2], int partition, int head) noexcept;

    PFFFT_Setup *m_setup { nullptr };
    int m_partition { 0 }, m_maxPartitions { 0 };
    float *m_fdl[2] {}, *m_frame[2] {}, *m_acc[2] {}, *m_accNew[2] {}, *m_out[2] {}, *m_time {}, *m_timeNew {}, *m_work {};
    int m_head { 0 }, m_pos { 0 }, m_spread { 0 };
    FirSet *m_active { nullptr };
    std::atomic<FirSet*> m_pending { nullptr };
    static constexpr int RetiredSlots { 16 };
    std::atomic<FirSet*> m_retired[RetiredSlots] {};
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

    /// Processing thread. @p inR may be @p inL and @p outR @p outL (mono).
    void process(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept;

    /// The latency of a mode, in samples (oversampling only counts in Zero Latency).
    int latency(Mode mode, int resolution, int oversampling) const noexcept;
    int latency() const noexcept; ///< With the parameters as they are
    double sampleRate() const noexcept { return m_sampleRate; }

    /* The analyzer and the meter (the user interface reads them) */
    static constexpr uint32_t AnalyzerSize { 65536 };
    float preRing[AnalyzerSize] {}, postRing[AnalyzerSize] {};
    std::atomic<uint32_t> analyzerWritten { 0 };
    std::atomic<float> peak[2] {};
    std::atomic<float> autoGainDb { 0.0f };

private:
    void chunk(const float *inL, const float *inR, float *outL, float *outR, int frames) noexcept;
    void update() noexcept;
    void designLoop();
    FirSet *designLinear(const Settings &settings) const;
    FirSet *designNatural(const Settings &settings) const;

    Params &m_params;
    double m_sampleRate { 48000.0 };
    int m_maxFrames { 0 }, m_scale { 1 };
    int m_oversamplingLatency[OversamplingCount] {};
    bool m_active { false };

    /* Processing thread */
    uint32_t m_generation { 0 };
    Settings m_settings;
    Mode m_mode { Mode::ZeroLatency };
    Iir m_iir;
    Oversampler m_oversampler;
    Convolver m_natural, m_linear;
    int m_linearResolution { -1 };
    V2 *m_x { nullptr };
    float *m_a[2] {}, *m_b[2] {};
    float *m_delay[2] {};
    int m_delaySize { 0 }, m_delayPos { 0 };
    double m_gain[2] { 1.0, 1.0 }, m_dry { 0.0 };

    /* The designer thread */
    std::thread m_designer;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::atomic<bool> m_running { false };
};

}
