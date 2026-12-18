/*
 * AudioBox Synth: a voice's generators (internal). Each generator renders its engine's sound for a
 * control block from what the voice gives it (GenCtx): the oscillator engines in Oscillators.cpp,
 * the physical models in Physical.cpp.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Dsp.h"
#include "Synth.h"

namespace Synth
{

constexpr int Block { 32 };           ///< Control block (samples at the internal rate)
constexpr int MaxPlayers { 4 };       ///< Physical models' unison
constexpr int MaxPartials { 64 };
constexpr int MaxModes { 24 };
constexpr int GenLines { 8 };         ///< Delay lines a generator owns

struct Wavetables;

/// What a generator gets from its voice for a block.
struct GenCtx
{
    double rate { 48000.0 };       ///< Internal (oversampled) rate
    double note0 { 60.0 }, note1 { 60.0 }; ///< Its pitch (MIDI note, fractional) at the block's start and end
    float key { 60.f };            ///< The key played
    float velocity { 0.8f };       ///< 0 … 1, curved
    bool gate { true };            ///< Held (or sustained)
    double time { 0.0 };           ///< Seconds since the note started
    int model { 0 };
    float x[NX] {};                ///< Its X controls (modulated), 0 … 1
    int unison { 1 };
    float detune { 0.f }, spread { 0.f };
    float opLevel[Ops] {};         ///< FM operators' levels (modulated)
    const double *values { nullptr }; ///< Every parameter's value this block
    int gen { 0 };
    float analog { 0.f };
    float pressure { 0.f };        ///< Aftertouch (channel or per note)
    bool percussion { false };     ///< Organ: this note may trigger the percussion (single trigger)
    const Wavetables *tables { nullptr };
};

/// Operator envelopes and phases of the FM engine.
struct FmState
{
    double phase[MaxUnison][Ops] {};
    float fb[MaxUnison][2] {};
    Dsp::Adsr env[Ops];
};

struct AnalogState
{
    double phase[MaxUnison] {}, master[MaxUnison] {}, sub { 0.0 };
    float drift[MaxUnison] {}, driftTarget[MaxUnison] {};
    float pendL { 0.f }, pendR { 0.f }; ///< The previous sample (BLEP corrections still go there)
    Dsp::Biquad hpL, hpR;               ///< Supersaw: high pass at the fundamental
};

struct WavetableState
{
    double phase[MaxUnison] {}, sub { 0.0 };
    float drift[MaxUnison] {}, driftTarget[MaxUnison] {};
};

/// Additive partials (Harmonic, Pipe and Transistor organs): rotating phasors.
struct PartialState
{
    float c[MaxPlayers][MaxPartials] {}, s[MaxPlayers][MaxPartials] {};
    float amp[MaxPartials] {};      ///< The amplitudes reached
    float shimmer[MaxPartials] {}, shimmerTarget[MaxPartials] {};
    bool started { false };
};

struct OrganState
{
    double wheel[9] {}, leak[2] {}, perc[2] {};
    float gain[9] {};               ///< Each drawbar's contact (0 … 1)
    int contactAt[9] {};            ///< When its contact closes (samples from the start)
    int sample { 0 };
    float percEnv { 0.f }, percCoef { 0.f };
    float clickEnv { 0.f };
    Dsp::Svf click;
    float chiff { 0.f };
};

struct NoiseState
{
    float pink[2][7] {}, brown[2] {}, hold[2] {};
    double phase { 0.0 };
    Dsp::Svf tone[2], pitched[2];
};

/// A string's loop: delay, fractional delay, loss and dispersion.
struct StringLoop
{
    Dsp::Line line;
    Dsp::Thiran thiran;
    Dsp::LossFilter loss;
    Dsp::Allpass1 disp[8];
    int sections { 0 };
    float mute { 1.f };             ///< Extra per-sample decay (a damper on the string)
    float last { 0.f };

    float run(float in) noexcept
    {
        float v { line.tap(thiran.n) };
        v = thiran.ap.run(v);
        v = loss.run(v);

        for (int i = 0; i < sections; i++)
            v = disp[i].run(v);

        v = v * mute + in;
        line.push(v);
        last = v;
        return v;
    }

    /// Designs it for @p f0 (Hz) at @p rate, with T60s at f0 and at @p highHz, inharmonicity @p B.
    void design(double f0, double rate, double t60, double highHz, double t60High, double B, int maxSections) noexcept;
    void clear() noexcept;
};

struct PluckState
{
    StringLoop loop[MaxPlayers][2];
    float exc1[MaxPlayers] {}, exc2[MaxPlayers] {}, excImpulse[MaxPlayers] {};
    float noiseEnv[MaxPlayers] {};
    int startDelay[MaxPlayers] {};
    float detune[MaxPlayers] {};
    float excCoef { 0.f };
    double designedNote { -1000.0 };
    float muteTarget { 1.f }, muteNow { 1.f };
    float thunk { 0.f };            ///< Harpsichord and clavinet release noise
    Dsp::OnePole thunkLp;
    bool released { false };
};

struct BowedState
{
    Dsp::Line neck[MaxPlayers], bridge[MaxPlayers];
    Dsp::OnePole lossLp[MaxPlayers];
    float bridgeZ[MaxPlayers] {};
    double vibPhase[MaxPlayers] {};
    float vibRate[MaxPlayers] {}, detune[MaxPlayers] {}, onset[MaxPlayers] {}, beta[MaxPlayers] {};
    float bow { 0.f };              ///< The bow's speed envelope (0 … 1)
    Dsp::Biquad body[14];
    float bodyGain[14] {};
    int bodyModes { 0 };
    Dsp::Biquad hill, lowpass;
    Dsp::DcBlock dc;
    int bodyFor { -1 };             ///< The model its body was made for
};

struct WindState
{
    Dsp::Line bore[MaxPlayers], jet[MaxPlayers];
    float filt[MaxPlayers] {}, filtX[MaxPlayers] {};
    Dsp::DcBlock dc[MaxPlayers];
    Dsp::Biquad lip[MaxPlayers];
    double vibPhase[MaxPlayers] {};
    float vibRate[MaxPlayers] {}, detune[MaxPlayers] {}, onset[MaxPlayers] {};
    double lipPhase[MaxPlayers] {};
    float breath { 0.f };
    double growl { 0.0 };
    Dsp::OnePole tone[2];
    Dsp::Svf noiseBand;
};

struct MalletState
{
    Dsp::Mode mode[MaxPlayers][MaxModes];
    float gain[MaxModes] {};
    int modes { 0 };
    float pulse[MaxPlayers] {};     ///< Where in its contact each player's mallet is (samples), < 0: done
    float pulseLength { 1.f };
    float detune[MaxPlayers] {};
    int startDelay[MaxPlayers] {};
    double tremolo { 0.0 };
    float noiseEnv { 0.f };
    Dsp::Svf noiseBand;
    float glide { 0.f };
    float mute { 1.f };
};

struct PianoState
{
    StringLoop loop[3][2];          ///< Up to three strings, two polarizations
    int strings { 3 };
    float detune[3] {};
    double designedNote { -1000.0 };

    /* The hammer (SI units) */
    double xh { 0.0 }, vh { 0.0 }, ys { 0.0 }, mass { 0.003 }, K { 4e9 }, p { 2.5 }, Z { 2.0 };
    bool contact { false };
    int contactSamples { 0 };
    double forceScale { 1.0 };
    float strikeTap { 8.f };

    Dsp::OnePole exc;
    float noiseEnv { 0.f }, thumpEnv { 0.f };
    Dsp::Svf knock, thump;
    float muteTarget { 1.f }, muteNow { 1.f };
    bool released { false }, dampers { true };
    float releaseNoise { 0.f };
    Dsp::OnePole releaseLp;
    Dsp::Biquad tone;
    float gain { 1.f };
};

struct EPianoState
{
    Dsp::Mode tine[MaxPlayers][4];
    float modeGain[4] {};
    float pulse { -1.f }, pulseLength { 1.f };
    float last[MaxPlayers] {};
    float detune[MaxPlayers] {};
    double tremolo { 0.0 };
    float mute { 1.f }, muteTarget { 1.f };
    float releaseNoise { 0.f };
    Dsp::Svf releaseBand;
    Dsp::DcBlock dc;
    Dsp::OnePole speaker;
    bool released { false };
};

/// A generator of a voice: its engine's state.
struct GenState
{
    GenType type { GenType::Off };
    Dsp::Rng rng;
    float *lines { nullptr };       ///< GenLines lines of lineSize floats
    int lineSize { 0 };
    int unison { 1 };
    float uniCents[MaxUnison] {}, uniPan[MaxUnison] {}, uniGain[MaxUnison] {};

    AnalogState analog;
    WavetableState wt;
    FmState fm;
    PartialState partials;
    OrganState organ;
    NoiseState noise;
    PluckState pluck;
    BowedState bowed;
    WindState wind;
    MalletState mallet;
    PianoState piano;
    EPianoState epiano;

    /// A new note (@p legato: the voice glides on, nothing restarts but what must).
    void start(const GenCtx &ctx, bool legato) noexcept;
    void release(const GenCtx &ctx) noexcept;
    /// Adds its sound to @p L and @p R.
    void render(const GenCtx &ctx, float *L, float *R, int n) noexcept;

    float *line(int i) noexcept { return lines + size_t(i) * size_t(lineSize); }

private:
    void layoutUnison(const GenCtx &ctx, int count, bool supersaw) noexcept;

    void startAnalog(const GenCtx &ctx, bool legato) noexcept;
    void renderAnalog(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void startWavetable(const GenCtx &ctx, bool legato) noexcept;
    void renderWavetable(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void startFM(const GenCtx &ctx, bool legato) noexcept;
    void renderFM(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void startHarmonic(const GenCtx &ctx, bool legato) noexcept;
    void renderHarmonic(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void renderPartials(const GenCtx &ctx, double base0, double base1, const float *amp, int count, float width,
                        const float *stretch, float *L, float *R, int n) noexcept;
    void startOrgan(const GenCtx &ctx, bool legato) noexcept;
    void renderOrgan(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void startNoise(const GenCtx &ctx, bool legato) noexcept;
    void renderNoise(const GenCtx &ctx, float *L, float *R, int n) noexcept;

    void startPluck(const GenCtx &ctx, bool legato) noexcept;
    void renderPluck(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void startBowed(const GenCtx &ctx, bool legato) noexcept;
    void renderBowed(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void startWind(const GenCtx &ctx, bool legato) noexcept;
    void renderWind(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void startMallet(const GenCtx &ctx, bool legato) noexcept;
    void renderMallet(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void startPiano(const GenCtx &ctx, bool legato) noexcept;
    void renderPiano(const GenCtx &ctx, float *L, float *R, int n) noexcept;
    void startEPiano(const GenCtx &ctx, bool legato) noexcept;
    void renderEPiano(const GenCtx &ctx, float *L, float *R, int n) noexcept;
};

/* ------------------------------------------- Wavetables ------------------------------------------ */

/// The built-in wavetables: Frames frames each, mipmapped per octave (Wavetables.cpp).
struct Wavetables
{
    static constexpr int Tables { 16 }, Frames { 16 }, Mips { 11 }, TopSize { 4096 };

    /// Mip m holds harmonics up to 1024 >> m, in max(64, 4096 >> m) samples (+1 for interpolation).
    static int MipSize(int m) noexcept { return std::max(64, TopSize >> m); }
    static int MipHarmonics(int m) noexcept { return std::max(1, 1024 >> m); }

    std::vector<float> data;
    size_t offset[Tables][Frames][Mips] {};

    const float *mip(int table, int frame, int m) const noexcept { return data.data() + offset[table][frame][m]; }

    /// Built once (the first call takes some tens of milliseconds).
    static const Wavetables &Get();

    /// The mip whose harmonics stay under @p maxHarmonics.
    static int MipFor(double maxHarmonics) noexcept
    {
        int m { 0 };

        while (m < Mips - 1 && MipHarmonics(m) > maxHarmonics)
            m++;

        return m;
    }
};

}
