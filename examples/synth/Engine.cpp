/*
 * AudioBox Synth: the engine. Voices (polyphonic, mono or legato, glide, stealing with a short fade),
 * their envelopes, LFOs and modulation matrix (at the control rate, Block samples), their three
 * generators, their two filters and their amplifier, then the effects. With Quality at High the
 * voices run at twice the rate and are brought down by a half-band filter (HIIR).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Effects.h"
#include "Voice.h"

#include <hiir/Downsampler2xFpuTpl.h>
#include <hiir/PolyphaseIir2Designer.h>

#include <clap/events.h>

#if defined(__SSE__) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

namespace Synth
{

using namespace Dsp;

namespace
{

constexpr int VoiceSlots { MaxVoices + 8 }; ///< The extra ones fade out stolen voices
constexpr int MaxStack { 32 };
constexpr int Coefs { 10 };

/// Beats of each LFO and delay sync value (0: off).
constexpr double SyncBeats[17] { 0, 16, 8, 4, 2, 3, 4.0 / 3.0, 1, 1.5, 2.0 / 3.0, 0.5, 0.75, 1.0 / 3.0, 0.25, 0.375, 1.0 / 6.0, 0.125 };

/// The pole spreads of the ladders (Moog: four equal poles; diode: the coupling spreads them).
constexpr float MoogPoles[4] { 1.f, 1.f, 1.f, 1.f };
constexpr float DiodePoles[4] { 0.45f, 1.f, 1.9f, 3.2f };

/// The feedback at which a ladder of these poles oscillates.
double CriticalK(const float *c) noexcept
{
    double lo { 0.0 }, hi { 1000.0 };

    for (int it = 0; it < 80; it++)
    {
        const double w { 0.5 * (lo + hi) };
        double phase { 0.0 };

        for (int i = 0; i < 4; i++)
            phase += std::atan(w / c[i]);

        (phase < Pi ? lo : hi) = w;
    }

    double k { 1.0 };

    for (int i = 0; i < 4; i++)
        k *= std::sqrt(1.0 + (lo / c[i]) * (lo / c[i]));

    return k;
}

/// Each engine's level trim: the engines come out about as loud as each other.
constexpr float TypeTrim[int(GenType::Count)] { 0.f, 1.4f, 1.8f, 3.f, 1.6f, 0.8f, 0.5f, 1.3f, 1.7f, 1.f, 0.45f, 2.f, 1.6f };

/// Male vowels' formants (A, E, I, O, U).
constexpr float Vowels[5][3] { { 800, 1150, 2900 }, { 400, 1600, 2700 }, { 270, 2140, 2950 }, { 450, 800, 2830 }, { 325, 700, 2530 } };
constexpr float VowelGains[3] { 1.f, 0.5f, 0.25f };

float PanGainL(float pan) noexcept { return std::cos((std::clamp(pan, -1.f, 1.f) + 1.f) * 0.25f * float(Pi)) * 1.41421356f; }
float PanGainR(float pan) noexcept { return std::sin((std::clamp(pan, -1.f, 1.f) + 1.f) * 0.25f * float(Pi)) * 1.41421356f; }

/* ---------------------------------------------- Filters ------------------------------------------ */

struct VoiceFilter
{
    float s[2][4] {};               ///< Ladder stages
    float fbLp[2] {};               ///< Diode: what its feedback's high pass removes
    Svf svf[2];
    Svf formant[2][3];
    Line comb[2];
    float combLp[2] {};
    FilterType type { FilterType::Off };

    /* This block's coefficients */
    float g { 0.f }, k { 0.f }, drive { 1.f }, makeup { 1.f }, morph { 0.f };
    float combDelay { 10.f }, combFb { 0.f }, combDamp { 0.f };
    float fbCoef { 0.f };

    void clear() noexcept
    {
        std::memset(s, 0, sizeof(s));
        fbLp[0] = fbLp[1] = combLp[0] = combLp[1] = 0.f;

        for (int c = 0; c < 2; c++)
        {
            svf[c].clear();

            for (Svf &f : formant[c])
                f.clear();

            comb[c].clear();
        }
    }

    /// This block's settings: @p hz cutoff, @p res 0 … 1, @p drv 0 … 1.
    void setup(FilterType t, double hz, float res, float drv, float mph, double rate) noexcept
    {
        if (t != type)
        {
            clear();
            type = t;
        }

        hz = std::clamp(hz, 8.0, rate * 0.45);
        morph = mph;
        drive = 1.f + drv * drv * 12.f;
        makeup = 1.f / std::sqrt(drive);
        static const double moogK { CriticalK(MoogPoles) }, diodeK { CriticalK(DiodePoles) };

        switch (t)
        {
        case FilterType::Ladder24:
        case FilterType::Ladder12:
            g = float(std::tan(Pi * hz / rate));
            k = float(res * res * moogK * 1.03);
            makeup *= 1.f + k * 0.3f;
            break;
        case FilterType::Diode:
            g = float(std::tan(Pi * std::min(hz * 1.4, rate * 0.45) / rate));
            k = float(res * diodeK * 1.02);
            makeup *= 1.f + k * 0.12f;
            fbCoef = float(std::exp(-TwoPi * 120.0 / rate));
            break;
        case FilterType::LP12:
        case FilterType::BP12:
        case FilterType::HP12:
        case FilterType::Notch:
            for (Svf &f : svf)
                f.setup(hz, 0.5 + res * res * 30.0, rate);
            break;
        case FilterType::MS20LP:
        case FilterType::MS20HP:
            for (Svf &f : svf)
                f.setup(hz, 0.5 / std::max(0.02, 1.0 - res * 0.99), rate);
            break;
        case FilterType::Formant:
        {
            const float at { std::clamp(mph, 0.f, 1.f) * 4.f };
            const int a { std::min(3, int(at)) };
            const float f { at - float(a) };
            const double shift { std::clamp(hz / 1000.0, 0.4, 2.5) }, q { 4.0 + res * 16.0 };

            for (int i = 0; i < 3; i++)
            {
                const double fhz { double(Vowels[a][i] + (Vowels[a + 1][i] - Vowels[a][i]) * f) * shift };

                for (int c = 0; c < 2; c++)
                    formant[c][i].setup(fhz, q, rate);
            }
            break;
        }
        case FilterType::CombPlus:
        case FilterType::CombMinus:
            combDelay = float(std::clamp(rate / hz, 2.0, double(comb[0].mask - 4)));
            combFb = (t == FilterType::CombPlus ? 1.f : -1.f) * res * 0.98f;
            combDamp = mph * 0.9f;
            break;
        default:
            break;
        }
    }

    float ladder(int c, float x, const float *poles) noexcept
    {
        float *st { s[c] };
        float G[4], S[4];

        for (int i = 0; i < 4; i++)
        {
            const float gi { g * poles[i] };
            G[i] = gi / (1.f + gi);
            S[i] = st[i] / (1.f + gi);
        }

        const float gamma { G[0] * G[1] * G[2] * G[3] };
        float sigma { G[3] * G[2] * G[1] * S[0] + G[3] * G[2] * S[1] + G[3] * S[2] + S[3] };

        if (poles == DiodePoles)
            sigma -= fbLp[c];

        float u { (x * drive - k * sigma) / (1.f + k * gamma) };
        u = Tanh(u);
        float y[4], in { u };

        for (int i = 0; i < 4; i++)
        {
            const float v { (in - st[i]) * G[i] };
            y[i] = v + st[i];
            st[i] = y[i] + v;
            in = y[i];
        }

        if (poles == DiodePoles)
            fbLp[c] = y[3] + fbCoef * (fbLp[c] - y[3]);

        float out;

        if (type == FilterType::Ladder12)
        {
            // Morph: low pass, band pass, high pass (mode mixing)
            const float lp { y[1] }, bp { 2.f * (y[0] - y[1]) }, hp { u - 2.f * y[0] + y[1] };
            out = morph < 0.5f ? Lerp(lp, bp, morph * 2.f) : Lerp(bp, hp, morph * 2.f - 1.f);
        }
        else if (morph > 0.f && type == FilterType::Ladder24)
        {
            const float lp { y[3] }, bp { 4.f * (y[1] - 2.f * y[2] + y[3]) }, hp { u - 4.f * y[0] + 6.f * y[1] - 4.f * y[2] + y[3] };
            out = morph < 0.5f ? Lerp(lp, bp, morph * 2.f) : Lerp(bp, hp, morph * 2.f - 1.f);
        }
        else
            out = y[3];

        return out * makeup;
    }

    void run(float *L, float *R, int n) noexcept
    {
        float *ch[2] { L, R };

        for (int c = 0; c < 2; c++)
        {
            float *x { ch[c] };

            switch (type)
            {
            case FilterType::Ladder24:
            case FilterType::Ladder12:
                for (int i = 0; i < n; i++)
                    x[i] = ladder(c, x[i], MoogPoles);
                break;
            case FilterType::Diode:
                for (int i = 0; i < n; i++)
                    x[i] = ladder(c, x[i], DiodePoles);
                break;
            case FilterType::LP12:
            case FilterType::BP12:
            case FilterType::HP12:
            case FilterType::Notch:
            {
                Svf &f { svf[c] };
                const int mode { int(type) - int(FilterType::LP12) };

                for (int i = 0; i < n; i++)
                {
                    const float in { drive > 1.01f ? Tanh(x[i] * drive) * makeup : x[i] };
                    float lp, bp;
                    const float hp { f.run(in, lp, bp) };
                    const float outs[5] { lp, bp, hp, lp + hp, lp };
                    // Morph: on to the next response
                    x[i] = morph > 0.f ? Lerp(outs[mode], outs[mode + 1], morph) : outs[mode];
                }
                break;
            }
            case FilterType::MS20LP:
            case FilterType::MS20HP:
            {
                Svf &f { svf[c] };
                const bool hpMode { type == FilterType::MS20HP };

                for (int i = 0; i < n; i++)
                {
                    float lp, bp;
                    const float hp { f.run(x[i] * drive, lp, bp) };
                    // The resonance screams and saturates (its feedback clips)
                    f.ic1 = 1.4f * Tanh(f.ic1 * (1.f / 1.4f));
                    x[i] = Tanh((hpMode ? hp : lp) * 0.8f) * 1.25f * makeup;
                }
                break;
            }
            case FilterType::Formant:
                for (int i = 0; i < n; i++)
                {
                    const float in { x[i] * drive };
                    float sum { 0.f };

                    for (int j = 0; j < 3; j++)
                    {
                        float lp, bp;
                        formant[c][j].run(in, lp, bp);
                        sum += bp * VowelGains[j];
                    }

                    x[i] = sum * makeup * 1.5f;
                }
                break;
            case FilterType::CombPlus:
            case FilterType::CombMinus:
            {
                Line &l { comb[c] };

                for (int i = 0; i < n; i++)
                {
                    const float d { l.hermite(combDelay) };
                    combLp[c] = d + combDamp * (combLp[c] - d);
                    const float y { x[i] * drive * makeup + combFb * combLp[c] };
                    l.push(Tanh(y));
                    x[i] = y * 0.7f;
                }
                break;
            }
            default:
                break;
            }
        }
    }
};

/* ---------------------------------------------- Voices ------------------------------------------- */

struct Voice
{
    bool active { false };
    bool gate { false };            ///< Its key held or sustained
    bool held { false };            ///< Its key held
    bool killing { false };
    float kill { 1.f }, killStep { 0.f };
    int key { 60 }, noteId { -1 }, channel { 0 };
    float velocity { 0.8f };
    uint64_t order { 0 };
    double time { 0.0 };

    double note { 60.0 }, glideFrom { 60.0 }, glideTo { 60.0 }, glideTime { 0.0 }, glideAt { 1.0 };
    double genNote[Gens] {};
    bool genOn[Gens] {};

    GenState gen[Gens];
    Adsr env[Envs];
    double lfoPhase[Lfos] {};
    float lfoValue[Lfos] {}, lfoHold[Lfos] {}, lfoFrom[Lfos] {}, lfoTo[Lfos] {};
    float random { 0.f }, alternate { 1.f };

    /* Note expressions */
    float exprVolume { 1.f }, exprPan { 0.f }, exprTuning { 0.f }, exprVibrato { 0.f }, exprExpression { 1.f };
    float exprBrightness { -1.f }, exprPressure { 0.f }, polyPressure { 0.f };

    /* Analog: this slot's own trims */
    float trimCents { 0.f }, trimCutoff { 0.f }, trimTime { 1.f };

    VoiceFilter filter[Filters];
    float genGain[Gens][2] {};      ///< Gains reached (ramped across a block)
    float amp { 0.f }, pan[2] { 1.f, 1.f };

    float peak { 0.f };
    int peakSamples { 0 };
};

/// What the user interface plays: a note (velocity 0: off), a controller, the bend, all sound off.
struct UiNote
{
    enum Kind : uint8_t { Note, Controller, Bend, SoundOff };
    Kind kind;
    uint8_t key;
    float velocity;
};

}

struct Engine::Impl
{
    double baseRate { 48000.0 }, rate { 48000.0 };
    int os { 1 };
    int maxFrames { 0 };
    int lineSize { 0 }, combSize { 0 };
    std::vector<float> lineMemory, combMemory;
    std::unique_ptr<Voice[]> voices;
    uint64_t order { 0 };
    const Wavetables *tables { nullptr };

    /* Parameters, this block */
    double v[Param::Count] {};
    double mv[Param::Count] {};     ///< A voice's modulated copy

    /* Controllers */
    float modWheel { 0.f }, breath { 0.f }, expression { 1.f }, timbre { 0.f }, bend { 0.f }, pressure { 0.f };
    bool sustain { false };
    float polyKeyPressure[128] {};
    float alternate { 1.f };

    /* Mono */
    int stack[MaxStack] {};
    int stackSize { 0 };
    double lastNote { -1.0 };

    /* Global LFOs */
    double globalPhase[Lfos] {};
    float globalValue[Lfos] {}, globalHold[Lfos] {}, globalFrom[Lfos] {}, globalTo[Lfos] {};
    Rng rng { 0xC0FFEEu };
    double songBeats { 0.0 };
    bool playing { false };

    /* Buffers */
    std::vector<float> mixL, mixR;
    float route[6][Block] {};
    float genL[Block] {}, genR[Block] {};
    hiir::Downsampler2xFpuTpl<Coefs, float> down[2];
    float volumeNow { 0.f };

    Effects fx;

    /* The user interface's notes */
    static constexpr uint32_t UiSize { 256 };
    UiNote ui[UiSize] {};
    std::atomic<uint32_t> uiHead { 0 }, uiTail { 0 };
};

namespace
{
void Snapshot(Engine::Impl &m, const Params &params) noexcept;
}

Engine::Engine(Params &params) : m_params(params), m_impl(new Impl)
{
    m_impl->tables = &Wavetables::Get();
    Dests(); // Built here, not while processing
    Snapshot(*m_impl, m_params);
}

Engine::~Engine()
{
    deactivate();
    delete m_impl;
}

void Engine::activate(double sampleRate, int maxFrames)
{
    Impl &m { *m_impl };
    m_sampleRate = sampleRate;
    m.baseRate = sampleRate;
    m.maxFrames = std::max(1, maxFrames);

    // Lines long enough for 25 Hz at twice the rate (the brass's bore: 50 Hz)
    m.lineSize = 64;

    while (m.lineSize < int(sampleRate * 2.0 / 25.0))
        m.lineSize *= 2;

    m.combSize = 64;

    while (m.combSize < int(sampleRate * 2.0 / 8.0))
        m.combSize *= 2;

    m.lineMemory.assign(size_t(VoiceSlots) * Gens * GenLines * size_t(m.lineSize), 0.f);
    m.combMemory.assign(size_t(VoiceSlots) * Filters * 2 * size_t(m.combSize), 0.f);
    m.voices = std::make_unique<Voice[]>(VoiceSlots);
    m.mixL.assign(size_t(m.maxFrames) * 2, 0.f);
    m.mixR.assign(size_t(m.maxFrames) * 2, 0.f);

    for (int i = 0; i < VoiceSlots; i++)
    {
        Voice &vc { m.voices[size_t(i)] };
        Rng r { 0x51u + uint32_t(i) * 2654435761u };

        for (int g = 0; g < Gens; g++)
        {
            GenState &gs { vc.gen[g] };
            gs.lines = m.lineMemory.data() + (size_t(i) * Gens + size_t(g)) * GenLines * size_t(m.lineSize);
            gs.lineSize = m.lineSize;
            gs.rng = Rng(r.next());
        }

        for (int f = 0; f < Filters; f++)
            for (int c = 0; c < 2; c++)
                vc.filter[f].comb[c].attach(m.combMemory.data() + ((size_t(i) * Filters + size_t(f)) * 2 + size_t(c)) * size_t(m.combSize), m.combSize);

        vc.trimCents = r.bi();
        vc.trimCutoff = r.bi();
        vc.trimTime = r.bi();

        for (int l = 0; l < Lfos; l++)
            vc.lfoPhase[l] = r.uni();
    }

    double coefs[Coefs];
    hiir::PolyphaseIir2Designer::compute_coefs_spec_order_tbw(coefs, Coefs, 0.04);

    for (auto &d : m.down)
        d.set_coefs(coefs);

    m.os = 1;
    m.rate = sampleRate;
    m.fx.activate(sampleRate, m.maxFrames);
    reset();
}

void Engine::deactivate()
{
    m_impl->fx.deactivate();
}

void Engine::reset() noexcept
{
    Impl &m { *m_impl };

    if (!m.voices)
        return;

    for (int i = 0; i < VoiceSlots; i++)
    {
        m.voices[size_t(i)].active = false;

        for (VoiceFilter &f : m.voices[size_t(i)].filter)
            f.clear();
    }

    for (auto &d : m.down)
        d.clear_buffers();

    m.stackSize = 0;
    m.sustain = false;
    m.lastNote = -1.0;
    m.fx.reset();
    Snapshot(m, m_params);
    endedCount = 0;

    for (int k = 0; k < 128; k++)
    {
        keyLevel[k].store(0.f, std::memory_order_relaxed);
        keyHeld[k].store(false, std::memory_order_relaxed);
    }
}

namespace
{

void PushUi(Engine::Impl &m, UiNote::Kind kind, int key, double value) noexcept;

}

void Engine::uiNote(int key, double velocity) noexcept { PushUi(*m_impl, UiNote::Note, key, velocity); }
void Engine::uiController(int cc, double value) noexcept { PushUi(*m_impl, UiNote::Controller, cc, value); }
void Engine::uiPitchBend(double value) noexcept { PushUi(*m_impl, UiNote::Bend, 0, value); }
void Engine::uiAllSoundOff() noexcept { PushUi(*m_impl, UiNote::SoundOff, 0, 0.0); }

namespace
{

void PushUi(Engine::Impl &m, UiNote::Kind kind, int key, double value) noexcept
{
    const uint32_t head { m.uiHead.load(std::memory_order_relaxed) };

    if (key < 0 || key > 127 || head - m.uiTail.load(std::memory_order_acquire) >= Engine::Impl::UiSize)
        return;

    m.ui[head % Engine::Impl::UiSize] = { kind, uint8_t(key), float(value) };
    m.uiHead.store(head + 1, std::memory_order_release);
}

}

/* -------------------------------------------- Helpers -------------------------------------------- */

namespace
{

using Impl = Engine::Impl;

float CurveVelocity(const double *v, double velocity) noexcept
{
    const double c { v[Param::VelocityCurve] };
    return float(std::pow(std::clamp(velocity, 0.0, 1.0), std::exp2(-c * 1.5)));
}

bool Mono(const double *v) noexcept { return int(v[Param::VoiceMode]) != 0; }

double LfoHz(const double *v, int l, double rateMod, double tempo) noexcept
{
    const int sync { int(v[Param::Lfo(l, LP::Sync)]) };

    if (sync > 0 && sync < 17)
        return tempo / 60.0 / SyncBeats[sync];

    return rateMod;
}

/// One LFO step: its new value from its phase (advanced by @p inc), S&H and smooth random.
float LfoShape(int shape, double &phase, double inc, float &hold, float &from, float &to, Rng &rng) noexcept
{
    phase += inc;

    if (phase >= 1.0)
    {
        phase -= std::floor(phase);
        from = to;
        to = rng.bi();
        hold = rng.bi();
    }

    const float p { float(phase) };

    switch (shape)
    {
    case 0: return Sin1(phase);
    case 1: return p < 0.25f ? p * 4.f : p < 0.75f ? 2.f - p * 4.f : p * 4.f - 4.f;
    case 2: return p * 2.f - 1.f;
    case 3: return 1.f - p * 2.f;
    case 4: return p < 0.5f ? 1.f : -1.f;
    case 5: return hold;
    default:
    {
        const float t { p * p * (3.f - 2.f * p) };
        return from + (to - from) * t;
    }
    }
}

}

/* --------------------------------------------- Notes --------------------------------------------- */

namespace
{

/// Starts @p vc's sound (its generators, envelopes and LFOs) for a new note or a retrigger.
void StartVoice(Impl &m, Voice &vc, bool legatoGens, int heldBefore);

int ActiveVoices(Impl &m) noexcept
{
    int count { 0 };

    for (int i = 0; i < VoiceSlots; i++)
        if (m.voices[size_t(i)].active && !m.voices[size_t(i)].killing)
            count++;

    return count;
}

void Kill(Impl &m, Voice &vc) noexcept
{
    vc.killing = true;
    vc.kill = 1.f;
    vc.killStep = float(1.0 / (0.004 * m.rate));
}

Voice *FreeSlot(Impl &m) noexcept
{
    for (int i = 0; i < VoiceSlots; i++)
        if (!m.voices[size_t(i)].active)
            return &m.voices[size_t(i)];

    // All busy (fading ones too): the oldest fading one
    Voice *best { nullptr };

    for (int i = 0; i < VoiceSlots; i++)
    {
        Voice &vc { m.voices[size_t(i)] };

        if (vc.killing && (!best || vc.order < best->order))
            best = &vc;
    }

    return best ? best : &m.voices[0];
}

/// Frees room for one more voice under the polyphony: steals the oldest released voice, or the oldest.
void Steal(Impl &m, int polyphony) noexcept
{
    while (ActiveVoices(m) >= polyphony)
    {
        Voice *best { nullptr };

        for (int i = 0; i < VoiceSlots; i++)
        {
            Voice &vc { m.voices[size_t(i)] };

            if (!vc.active || vc.killing)
                continue;

            if (!best || (best->gate && !vc.gate) || (best->gate == vc.gate && vc.order < best->order))
                best = &vc;
        }

        if (!best)
            return;

        Kill(m, *best);
    }
}

}

void Engine::noteOn(int key, double velocity, int noteId, int channel) noexcept
{
    Impl &m { *m_impl };

    if (!m.voices || key < 0 || key > 127)
        return;

    if (velocity <= 0.0)
    {
        noteOff(key, noteId, channel);
        return;
    }

    const double *v { m.v };
    const float vel { CurveVelocity(v, velocity) };
    const double note { double(key) + v[Param::Transpose] };
    keyHeld[key].store(true, std::memory_order_relaxed);

    int heldBefore { 0 };

    for (int i = 0; i < VoiceSlots; i++)
        if (m.voices[size_t(i)].active && m.voices[size_t(i)].held && !m.voices[size_t(i)].killing)
            heldBefore++;

    const double glide { v[Param::Glide] };
    m.alternate = -m.alternate;

    if (Mono(v))
    {
        // The note stack: the newest note plays
        for (int i = 0; i < m.stackSize; i++)
            if (m.stack[i] == key)
            {
                std::copy(m.stack + i + 1, m.stack + m.stackSize, m.stack + i);
                m.stackSize--;
                break;
            }

        if (m.stackSize < MaxStack)
            m.stack[m.stackSize++] = key;

        Voice *mono { nullptr };

        for (int i = 0; i < VoiceSlots; i++)
            if (m.voices[size_t(i)].active && !m.voices[size_t(i)].killing)
                mono = &m.voices[size_t(i)];

        if (mono)
        {
            const bool legato { int(v[Param::VoiceMode]) == 2 && mono->held };
            Voice &vc { *mono };
            vc.glideFrom = vc.note;
            vc.glideTo = note;
            vc.glideAt = glide > 0.0 ? 0.0 : 1.0;
            vc.glideTime = int(v[Param::GlideMode]) == 0 ? glide : glide * std::abs(note - vc.note) / 12.0;
            vc.key = key;
            vc.noteId = noteId;
            vc.channel = channel;
            vc.gate = vc.held = true;

            if (!legato)
            {
                vc.velocity = vel;
                StartVoice(m, vc, true, heldBefore);
            }

            m.lastNote = note;
            return;
        }

        // Only one voice: the others fade
        for (int i = 0; i < VoiceSlots; i++)
            if (m.voices[size_t(i)].active && !m.voices[size_t(i)].killing)
                Kill(m, m.voices[size_t(i)]);
    }
    else
    {
        // The same key again: the old note lets go
        for (int i = 0; i < VoiceSlots; i++)
        {
            Voice &vc { m.voices[size_t(i)] };

            if (vc.active && !vc.killing && vc.key == key && vc.channel == channel && vc.gate)
            {
                vc.gate = vc.held = false;

                for (int g = 0; g < Gens; g++)
                    vc.gen[g].release(GenCtx {});

                for (Adsr &e : vc.env)
                    e.gate(false);
            }
        }

        Steal(m, std::clamp(int(v[Param::Polyphony]), 1, MaxVoices));
    }

    Voice &vc { *FreeSlot(m) };
    vc.active = true;
    vc.gate = vc.held = true;
    vc.killing = false;
    vc.key = key;
    vc.noteId = noteId;
    vc.channel = channel;
    vc.velocity = vel;
    vc.order = ++m.order;
    vc.time = 0.0;
    vc.note = vc.glideTo = note;
    vc.glideFrom = m.lastNote >= 0.0 && glide > 0.0 ? m.lastNote : note;
    vc.glideAt = vc.glideFrom == note ? 1.0 : 0.0;
    vc.glideTime = int(v[Param::GlideMode]) == 0 ? glide : glide * std::abs(note - vc.glideFrom) / 12.0;
    vc.note = vc.glideFrom;
    vc.random = m.rng.bi();
    vc.alternate = m.alternate;
    vc.exprVolume = vc.exprExpression = 1.f;
    vc.exprPan = vc.exprTuning = vc.exprVibrato = vc.exprPressure = vc.polyPressure = 0.f;
    vc.exprBrightness = -1.f;
    vc.peak = 0.f;
    vc.peakSamples = 0;
    vc.amp = 0.f;

    for (int g = 0; g < Gens; g++)
    {
        vc.genOn[g] = false;
        vc.genGain[g][0] = vc.genGain[g][1] = 0.f;
    }

    for (VoiceFilter &f : vc.filter)
        f.clear();

    for (Adsr &e : vc.env)
    {
        e.out = 0.f;
        e.stage = Adsr::Idle;
    }

    StartVoice(m, vc, false, heldBefore);
    m.lastNote = note;
}

namespace
{

void ReleaseVoice(Voice &vc) noexcept
{
    vc.gate = false;

    for (int g = 0; g < Gens; g++)
        vc.gen[g].release(GenCtx {});

    for (Adsr &e : vc.env)
        e.gate(false);
}

}

void Engine::noteOff(int key, int noteId, int channel) noexcept
{
    Impl &m { *m_impl };

    if (!m.voices || key < 0 || key > 127)
        return;

    keyHeld[key].store(false, std::memory_order_relaxed);
    const double *v { m.v };

    if (Mono(v))
    {
        for (int i = 0; i < m.stackSize; i++)
            if (m.stack[i] == key)
            {
                std::copy(m.stack + i + 1, m.stack + m.stackSize, m.stack + i);
                m.stackSize--;
                break;
            }

        for (int i = 0; i < VoiceSlots; i++)
        {
            Voice &vc { m.voices[size_t(i)] };

            if (!vc.active || vc.killing || vc.key != key)
                continue;

            if (m.stackSize > 0)
            {
                // Back to the note still held, gliding (legato)
                const int back { m.stack[m.stackSize - 1] };
                const double note { double(back) + v[Param::Transpose] };
                const double glide { v[Param::Glide] };
                vc.glideFrom = vc.note;
                vc.glideTo = note;
                vc.glideAt = glide > 0.0 ? 0.0 : 1.0;
                vc.glideTime = int(v[Param::GlideMode]) == 0 ? glide : glide * std::abs(note - vc.note) / 12.0;
                vc.key = back;
                m.lastNote = note;
            }
            else
            {
                vc.held = false;

                if (!m.sustain)
                    ReleaseVoice(vc);
            }
        }

        return;
    }

    for (int i = 0; i < VoiceSlots; i++)
    {
        Voice &vc { m.voices[size_t(i)] };

        if (!vc.active || vc.killing || !vc.held || vc.key != key)
            continue;

        if (noteId >= 0 && vc.noteId >= 0 && vc.noteId != noteId)
            continue;

        if (channel >= 0 && vc.channel != channel && noteId < 0)
            continue;

        vc.held = false;

        if (!m.sustain)
            ReleaseVoice(vc);
    }
}

void Engine::choke(int key, int noteId) noexcept
{
    Impl &m { *m_impl };

    if (!m.voices)
        return;

    for (int i = 0; i < VoiceSlots; i++)
    {
        Voice &vc { m.voices[size_t(i)] };

        if (vc.active && !vc.killing && (key < 0 || vc.key == key) && (noteId < 0 || vc.noteId == noteId))
            Kill(m, vc);
    }
}

void Engine::controller(int cc, double value) noexcept
{
    Impl &m { *m_impl };
    const float v { float(std::clamp(value, 0.0, 1.0)) };

    switch (cc)
    {
    case 1: m.modWheel = v; modWheelNow.store(v, std::memory_order_relaxed); break;
    case 2: m.breath = v; break;
    case 11: m.expression = v; break;
    case 74: m.timbre = v; break;
    case 64:
    {
        const bool on { v >= 0.5f };

        if (on == m.sustain)
            break;

        m.sustain = on;

        if (!on && m.voices)
            for (int i = 0; i < VoiceSlots; i++)
            {
                Voice &vc { m.voices[size_t(i)] };

                if (vc.active && !vc.killing && vc.gate && !vc.held)
                    ReleaseVoice(vc);
            }
        break;
    }
    case 120: allSoundOff(); break;
    case 123: allNotesOff(); break;
    default: break;
    }
}

void Engine::pitchBend(double value) noexcept
{
    m_impl->bend = float(std::clamp(value, -1.0, 1.0));
    bendNow.store(m_impl->bend, std::memory_order_relaxed);
}

void Engine::channelPressure(double value) noexcept { m_impl->pressure = float(std::clamp(value, 0.0, 1.0)); }

void Engine::polyPressure(int key, double value) noexcept
{
    Impl &m { *m_impl };

    if (key < 0 || key > 127 || !m.voices)
        return;

    for (int i = 0; i < VoiceSlots; i++)
        if (m.voices[size_t(i)].active && m.voices[size_t(i)].key == key)
            m.voices[size_t(i)].polyPressure = float(std::clamp(value, 0.0, 1.0));
}

void Engine::noteExpression(int expression, int key, int noteId, double value) noexcept
{
    Impl &m { *m_impl };

    if (!m.voices)
        return;

    for (int i = 0; i < VoiceSlots; i++)
    {
        Voice &vc { m.voices[size_t(i)] };

        if (!vc.active || vc.killing || (noteId >= 0 ? vc.noteId != noteId : vc.key != key))
            continue;

        switch (expression)
        {
        case CLAP_NOTE_EXPRESSION_VOLUME: vc.exprVolume = float(std::clamp(value, 0.0, 4.0)); break;
        case CLAP_NOTE_EXPRESSION_PAN: vc.exprPan = float(std::clamp(value * 2.0 - 1.0, -1.0, 1.0)); break;
        case CLAP_NOTE_EXPRESSION_TUNING: vc.exprTuning = float(std::clamp(value, -120.0, 120.0)); break;
        case CLAP_NOTE_EXPRESSION_VIBRATO: vc.exprVibrato = float(std::clamp(value, 0.0, 1.0)); break;
        case CLAP_NOTE_EXPRESSION_EXPRESSION: vc.exprExpression = float(std::clamp(value, 0.0, 1.0)); break;
        case CLAP_NOTE_EXPRESSION_BRIGHTNESS: vc.exprBrightness = float(std::clamp(value, 0.0, 1.0)); break;
        case CLAP_NOTE_EXPRESSION_PRESSURE: vc.exprPressure = float(std::clamp(value, 0.0, 1.0)); break;
        default: break;
        }
    }
}

void Engine::allNotesOff() noexcept
{
    Impl &m { *m_impl };

    if (!m.voices)
        return;

    m.stackSize = 0;
    m.sustain = false;

    for (int i = 0; i < VoiceSlots; i++)
    {
        Voice &vc { m.voices[size_t(i)] };
        vc.held = false;

        if (vc.active && vc.gate)
            ReleaseVoice(vc);
    }

    for (int k = 0; k < 128; k++)
        keyHeld[k].store(false, std::memory_order_relaxed);
}

void Engine::allSoundOff() noexcept
{
    Impl &m { *m_impl };

    if (!m.voices)
        return;

    allNotesOff();

    for (int i = 0; i < VoiceSlots; i++)
        if (m.voices[size_t(i)].active)
            Kill(m, m.voices[size_t(i)]);
}

void Engine::setSongBeats(double beats, bool playing) noexcept
{
    m_impl->songBeats = beats;
    m_impl->playing = playing;
}


/* ----------------------------------------- Control rate ------------------------------------------ */

namespace
{

/// What a voice's controls make of this block.
struct Controls
{
    GenCtx ctx[Gens];
    float genTarget[Gens][2] {};
    float amp { 1.f }, pan { 0.f };
    float envVel[Envs] {};
    const double *values { nullptr };
};

void Snapshot(Impl &m, const Params &params) noexcept
{
    for (int i = 0; i < Param::Count; i++)
        m.v[i] = params.get(i);
}

void ComputeControls(Impl &m, Voice &vc, int n, Controls &c, double tempo) noexcept
{
    const double *v { m.v };
    const double rate { m.rate };
    const double dt { double(n) / rate };
    const float vel { vc.velocity };
    const float analog { float(v[Param::Analog]) };

    // Glide (linear in semitones)
    if (vc.glideAt < 1.0)
    {
        vc.glideAt = vc.glideTime > 1e-4 ? std::min(1.0, vc.glideAt + dt / vc.glideTime) : 1.0;
        vc.note = vc.glideFrom + (vc.glideTo - vc.glideFrom) * vc.glideAt;
    }
    else
        vc.note = vc.glideTo;

    // LFOs (per voice, or the engine's)
    for (int l = 0; l < Lfos; l++)
    {
        const int mode { int(v[Param::Lfo(l, LP::Mode)]) };

        if (mode == 2)
        {
            vc.lfoValue[l] = m.globalValue[l];
            continue;
        }

        const double hz { LfoHz(v, l, v[Param::Lfo(l, LP::Rate)], tempo) };
        const int shape { int(v[Param::Lfo(l, LP::Shape)]) };
        float value { LfoShape(shape, vc.lfoPhase[l], hz * dt, vc.lfoHold[l], vc.lfoFrom[l], vc.lfoTo[l], vc.gen[0].rng) };
        const double delay { v[Param::Lfo(l, LP::Delay)] };

        if (delay > 0.0)
            value *= float(std::clamp((vc.time - delay * 0.5) / (delay * 0.5), 0.0, 1.0));

        const double smooth { v[Param::Lfo(l, LP::Smooth)] };
        const float coef { smooth > 0.0 ? float(1.0 - std::exp(-dt / (smooth * smooth * 0.2 + 1e-5))) : 1.f };
        vc.lfoValue[l] += (value - vc.lfoValue[l]) * (n > 0 ? coef : 1.f);
    }

    // The sources
    float src[int(Source::Count)] {};

    for (int e = 0; e < Envs; e++)
    {
        const float ev { float(v[Param::Env(e, EP::Velocity)]) };
        c.envVel[e] = 1.f - ev + ev * vel;
        src[int(Source::Env1) + e] = vc.env[e].out * c.envVel[e];
    }

    for (int l = 0; l < Lfos; l++)
        src[int(Source::Lfo1) + l] = vc.lfoValue[l];

    src[int(Source::Velocity)] = vel;
    src[int(Source::Key)] = float((vc.note - 60.0) / 60.0);
    src[int(Source::ModWheel)] = m.modWheel;
    src[int(Source::Aftertouch)] = std::max({ m.pressure, vc.polyPressure, vc.exprPressure });
    src[int(Source::PitchBend)] = m.bend;
    src[int(Source::Breath)] = m.breath;
    src[int(Source::Expression)] = m.expression * vc.exprExpression;
    src[int(Source::Timbre)] = vc.exprBrightness >= 0.f ? vc.exprBrightness : m.timbre;
    src[int(Source::Random)] = vc.random;
    src[int(Source::Alternate)] = vc.alternate;

    for (int i = 0; i < Macros; i++)
        src[int(Source::Macro1) + i] = float(v[Param::Macro(i)]);

    src[int(Source::Gate)] = vc.gate ? 1.f : 0.f;

    // The matrix
    const std::vector<Dest> &dests { Dests() };
    double pitch { 0.0 }, genPitch[Gens] {}, amp { 0.0 }, pan { 0.0 };
    int modIndex[Slots];
    double modDelta[Slots];
    int mods { 0 };

    for (int s = 0; s < Slots; s++)
    {
        const int source { int(v[Param::Slot(s, MP::Source)]) }, dest { int(v[Param::Slot(s, MP::Dest)]) };

        if (source <= 0 || source >= int(Source::Count) || dest <= 0 || dest >= int(dests.size()))
            continue;

        double amount { v[Param::Slot(s, MP::Amount)] * src[source] };
        const int via { int(v[Param::Slot(s, MP::Via)]) };

        if (via > 0 && via < int(Source::Count))
            amount *= src[via];

        const Dest &d { dests[size_t(dest)] };

        switch (d.kind)
        {
        case Dest::Pitch: pitch += amount * d.range; break;
        case Dest::GenPitch: genPitch[d.index] += amount * d.range; break;
        case Dest::Amp: amp += amount; break;
        case Dest::Pan: pan += amount; break;
        case Dest::Param:
        {
            int at { 0 };

            while (at < mods && modIndex[at] != d.index)
                at++;

            if (at == mods)
            {
                modIndex[mods] = d.index;
                modDelta[mods++] = 0.0;
            }

            modDelta[at] += amount;
            break;
        }
        default: break;
        }
    }

    const double *vals { v };

    if (mods > 0)
    {
        std::memcpy(m.mv, m.v, sizeof(m.v));

        for (int i = 0; i < mods; i++)
            m.mv[modIndex[i]] = Value(modIndex[i], std::clamp(Norm(modIndex[i], m.v[modIndex[i]]) + modDelta[i], 0.0, 1.0));

        vals = m.mv;
    }

    c.values = vals;

    // Envelopes: times by key and this slot's trim
    for (int e = 0; e < Envs; e++)
    {
        const double keyTime { vals[Param::Env(e, EP::KeyTime)] };
        const double f { std::exp2(-keyTime * (vc.note - 60.0) / 24.0) * (1.0 + vc.trimTime * analog * 0.1) };
        vc.env[e].rate = rate;
        vc.env[e].set(vals[Param::Env(e, EP::Attack)] * f, vals[Param::Env(e, EP::Decay)] * f, vals[Param::Env(e, EP::Sustain)],
                      vals[Param::Env(e, EP::Release)] * f, vals[Param::Env(e, EP::AttackCurve)], vals[Param::Env(e, EP::DecayCurve)]);
    }

    // The generators
    const double bendSemis { double(m.bend) * v[Param::BendRange] };
    const double vibrato { double(vc.exprVibrato) * 0.5 * vc.lfoValue[0] };
    const double base { vc.note + pitch + bendSemis + vc.exprTuning + vibrato + vc.trimCents * analog * 0.04 };
    const float pressure { src[int(Source::Aftertouch)] };

    for (int g = 0; g < Gens; g++)
    {
        GenCtx &x { c.ctx[g] };
        const double keyTrack { v[Param::Gen(g, GP::KeyTrack)] };
        const double note { 60.0 + (base - 60.0) * keyTrack + v[Param::Gen(g, GP::Octave)] * 12.0 + v[Param::Gen(g, GP::Semi)]
                            + vals[Param::Gen(g, GP::Fine)] / 100.0 + genPitch[g] };
        x.rate = rate;
        x.note1 = std::clamp(note, -24.0, 150.0);
        x.note0 = n > 0 && vc.genOn[g] ? vc.genNote[g] : x.note1;
        vc.genNote[g] = x.note1;
        x.key = float(vc.key);
        x.velocity = vel;
        x.gate = vc.gate;
        x.time = vc.time;
        x.model = int(v[Param::Gen(g, GP::Model)]);

        for (int i = 0; i < NX; i++)
            x.x[i] = float(vals[Param::GenX(g, i)]);

        x.unison = std::clamp(int(v[Param::Gen(g, GP::Unison)]), 1, MaxUnison);
        x.detune = float(vals[Param::Gen(g, GP::Detune)]);
        x.spread = float(vals[Param::Gen(g, GP::Spread)]);

        for (int op = 0; op < Ops; op++)
            x.opLevel[op] = float(vals[Param::GenOp(g, op, GP::OpLevel)]);

        x.values = vals;
        x.gen = g;
        x.analog = analog;
        x.pressure = pressure;
        x.percussion = false;
        x.tables = m.tables;

        const float level { float(vals[Param::Gen(g, GP::Level)]) };
        const float gv { float(v[Param::Gen(g, GP::Velocity)]) };
        const int type { std::clamp(int(v[Param::Gen(g, GP::Type)]), 0, int(GenType::Count) - 1) };
        const float gain { level * (1.f - gv * (1.f - vel)) * TypeTrim[type] };
        const float p { float(vals[Param::Gen(g, GP::Pan)]) };
        c.genTarget[g][0] = gain * PanGainL(p);
        c.genTarget[g][1] = gain * PanGainR(p);
    }

    // The filters
    const float env2 { src[int(Source::Env2)] };

    for (int f = 0; f < Filters; f++)
    {
        const FilterType type { FilterType(int(v[Param::Filter(f, FP::Type)])) };
        const double octaves { vals[Param::Filter(f, FP::EnvAmount)] * env2 + vals[Param::Filter(f, FP::KeyTrack)] * (vc.note - 60.0) / 12.0
                               + vals[Param::Filter(f, FP::Velocity)] * (vel - 1.0) * 4.0 + vc.trimCutoff * analog * 0.12 };
        const double hz { vals[Param::Filter(f, FP::Cutoff)] * std::exp2(std::clamp(octaves, -12.0, 12.0)) };
        vc.filter[f].setup(type, hz, float(vals[Param::Filter(f, FP::Resonance)]), float(vals[Param::Filter(f, FP::Drive)]),
                           float(vals[Param::Filter(f, FP::Morph)]), rate);
    }

    c.amp = float(std::max(0.0, 1.0 + amp)) * vc.exprVolume;
    c.pan = float(std::clamp(pan + vc.exprPan, -1.0, 1.0));
}

void StartVoice(Impl &m, Voice &vc, bool legatoGens, int heldBefore)
{
    const double *v { m.v };

    // Envelopes from where they are; LFOs restart (Retrigger) or run on (Free)
    for (Adsr &e : vc.env)
    {
        e.rate = m.rate;
        e.gate(true);
    }

    for (int l = 0; l < Lfos; l++)
        if (int(v[Param::Lfo(l, LP::Mode)]) == 0)
        {
            vc.lfoPhase[l] = v[Param::Lfo(l, LP::Phase)];
            vc.lfoFrom[l] = vc.gen[0].rng.bi();
            vc.lfoTo[l] = vc.gen[0].rng.bi();
            vc.lfoHold[l] = vc.gen[0].rng.bi();
            vc.lfoValue[l] = 0.f;
        }

    // The generators start with this block's controls
    Controls c;
    ComputeControls(m, vc, 0, c, 120.0);

    for (int g = 0; g < Gens; g++)
    {
        const GenType type { GenType(int(v[Param::Gen(g, GP::Type)])) };

        if (type == GenType::Off)
        {
            vc.genOn[g] = false;
            continue;
        }

        c.ctx[g].percussion = heldBefore == 0;
        vc.gen[g].start(c.ctx[g], legatoGens && vc.genOn[g]);
        vc.genOn[g] = true;
        vc.genNote[g] = c.ctx[g].note1;
    }
}

/// Renders a voice's block (@p n samples) into @p L and @p R. False: it ended.
bool RenderVoice(Impl &m, Voice &vc, int n, float *L, float *R, double tempo) noexcept
{
    Controls c;
    ComputeControls(m, vc, n, c, tempo);
    const double *v { m.v };

    for (float *r : m.route)
        std::memset(r, 0, sizeof(float) * size_t(n));

    const bool parallel { int(v[Param::FilterRouting]) == 1 };
    const float step { 1.f / float(n) };

    for (int g = 0; g < Gens; g++)
    {
        const GenType type { GenType(int(v[Param::Gen(g, GP::Type)])) };

        if (type == GenType::Off)
        {
            vc.genOn[g] = false;
            continue;
        }

        if (!vc.genOn[g])
        {
            // Turned on while the note plays
            c.ctx[g].note0 = c.ctx[g].note1;
            vc.gen[g].start(c.ctx[g], false);
            vc.genOn[g] = true;

            if (!vc.gate)
                vc.gen[g].release(c.ctx[g]);
        }

        std::memset(m.genL, 0, sizeof(float) * size_t(n));
        std::memset(m.genR, 0, sizeof(float) * size_t(n));
        vc.gen[g].render(c.ctx[g], m.genL, m.genR, n);

        const int route { int(v[Param::Gen(g, GP::Route)]) };
        float *dl[2] { nullptr, nullptr }, *dr[2] { nullptr, nullptr };
        float share { 1.f };

        switch (route)
        {
        case 0: dl[0] = m.route[0]; dr[0] = m.route[1]; break;
        case 1: dl[0] = m.route[2]; dr[0] = m.route[3]; break;
        case 2:
            dl[0] = m.route[0]; dr[0] = m.route[1];

            if (parallel)
            {
                dl[1] = m.route[2]; dr[1] = m.route[3];
                share = 0.7071f;
            }
            break;
        default: dl[0] = m.route[4]; dr[0] = m.route[5]; break;
        }

        float gl { vc.genGain[g][0] }, gr { vc.genGain[g][1] };
        const float dgl { (c.genTarget[g][0] - gl) * step }, dgr { (c.genTarget[g][1] - gr) * step };

        for (int i = 0; i < n; i++)
        {
            gl += dgl;
            gr += dgr;
            const float a { m.genL[i] * gl * share }, b { m.genR[i] * gr * share };
            dl[0][i] += a;
            dr[0][i] += b;

            if (dl[1])
            {
                dl[1][i] += a;
                dr[1][i] += b;
            }
        }

        vc.genGain[g][0] = c.genTarget[g][0];
        vc.genGain[g][1] = c.genTarget[g][1];
    }

    // The filters, in series or side by side
    vc.filter[0].run(m.route[0], m.route[1], n);

    if (!parallel)
        for (int i = 0; i < n; i++)
        {
            m.route[2][i] += m.route[0][i];
            m.route[3][i] += m.route[1][i];
        }

    vc.filter[1].run(m.route[2], m.route[3], n);

    // The amplifier
    const float pl { PanGainL(c.pan) }, pr { PanGainR(c.pan) };
    const float a0 { vc.amp }, da { (c.amp - a0) * step };
    const float p0L { vc.pan[0] }, p0R { vc.pan[1] }, dpL { (pl - p0L) * step }, dpR { (pr - p0R) * step };
    float peak { 0.f };

    for (int i = 0; i < n; i++)
    {
        const float e1 { vc.env[0].run() };
        vc.env[1].run();
        vc.env[2].run();
        float gain { e1 * c.envVel[0] * (a0 + da * float(i + 1)) };

        if (vc.killing)
        {
            vc.kill -= vc.killStep;
            gain *= std::max(0.f, vc.kill);
        }

        const float sl { m.route[2][i] + m.route[4][i] + (parallel ? m.route[0][i] : 0.f) };
        const float sr { m.route[3][i] + m.route[5][i] + (parallel ? m.route[1][i] : 0.f) };
        const float ol { sl * gain * (p0L + dpL * float(i + 1)) }, orr { sr * gain * (p0R + dpR * float(i + 1)) };
        L[i] += ol;
        R[i] += orr;
        peak = std::max(peak, std::max(std::abs(ol), std::abs(orr)));
    }

    vc.amp = c.amp;
    vc.pan[0] = pl;
    vc.pan[1] = pr;
    vc.time += double(n) / m.rate;

    // Ended: faded out, its envelope done, or silent
    if (!std::isfinite(peak))
    {
        for (VoiceFilter &f : vc.filter)
            f.clear();

        return false;
    }

    if ((vc.killing && vc.kill <= 0.f) || vc.env[0].stage == Adsr::Idle)
        return false;

    vc.peak = std::max(vc.peak, peak);
    vc.peakSamples += n;

    if (vc.peakSamples >= int(m.rate * 0.1))
    {
        const bool silent { vc.peak < 1e-5f };
        const bool released { !vc.gate && vc.time > 0.05 };
        const bool decayed { vc.gate && vc.time > 2.0 && vc.peak < 2e-6f && !Mono(v) };
        vc.peak = 0.f;
        vc.peakSamples = 0;

        if ((silent && released) || decayed)
            return false;
    }

    return true;
}

}

void Engine::process(float *outL, float *outR, int frames) noexcept
{
    Impl &m { *m_impl };
    endedCount = 0;

    if (!m.voices || frames <= 0)
        return;

#if defined(__SSE__) || defined(__x86_64__)
    const unsigned csr { _mm_getcsr() };
    _mm_setcsr(csr | 0x8040); // Flush denormals to zero
#endif

    Snapshot(m, m_params);
    const double *v { m.v };

    // The user interface's notes
    for (uint32_t tail { m.uiTail.load(std::memory_order_relaxed) }; tail != m.uiHead.load(std::memory_order_acquire); tail++)
    {
        const UiNote &n { m.ui[tail % Impl::UiSize] };

        switch (n.kind)
        {
        case UiNote::Note:
            if (n.velocity > 0.f)
                noteOn(n.key, n.velocity, -1, 0);
            else
                noteOff(n.key, -1, -1);
            break;
        case UiNote::Controller: controller(n.key, n.velocity); break;
        case UiNote::Bend: pitchBend(n.velocity); break;
        case UiNote::SoundOff: allSoundOff(); break;
        }

        m.uiTail.store(tail + 1, std::memory_order_release);
    }

    // Quality: twice the rate (the voices start over)
    const int os { v[Param::Quality] >= 0.5 ? 2 : 1 };

    if (os != m.os)
    {
        for (int i = 0; i < VoiceSlots; i++)
            if (m.voices[size_t(i)].active)
            {
                Voice &vc { m.voices[size_t(i)] };
                vc.active = false;

                if (endedCount < MaxEnded)
                    ended[endedCount++] = { vc.key, vc.noteId, vc.channel };
            }

        m.os = os;
        m.rate = m.baseRate * os;

        for (auto &d : m.down)
            d.clear_buffers();
    }

    const double tempo { std::clamp(m_tempo.load(std::memory_order_relaxed), 20.0, 999.0) };
    float levels[128] {};
    int done { 0 };

    while (done < frames)
    {
        const int nOut { std::min(frames - done, m.maxFrames) };
        const int total { nOut * m.os };
        std::memset(m.mixL.data(), 0, sizeof(float) * size_t(total));
        std::memset(m.mixR.data(), 0, sizeof(float) * size_t(total));

        for (int pos = 0; pos < total; pos += Block)
        {
            const int n { std::min(Block, total - pos) };
            const double dt { double(n) / m.rate };

            // The global LFOs (locked to the song when synced and playing)
            for (int l = 0; l < Lfos; l++)
            {
                if (int(v[Param::Lfo(l, LP::Mode)]) != 2)
                    continue;

                const int sync { int(v[Param::Lfo(l, LP::Sync)]) };
                const double hz { LfoHz(v, l, v[Param::Lfo(l, LP::Rate)], tempo) };

                if (sync > 0 && m.playing)
                {
                    const double beats { m.songBeats + (double(done) + double(pos) / m.os) / m.baseRate * tempo / 60.0 };
                    const double target { beats / SyncBeats[sync] + v[Param::Lfo(l, LP::Phase)] };
                    const double wrapped { target - std::floor(target) };

                    if (wrapped < m.globalPhase[l] - 0.5)
                    {
                        m.globalFrom[l] = m.globalTo[l];
                        m.globalTo[l] = m.rng.bi();
                        m.globalHold[l] = m.rng.bi();
                    }

                    m.globalPhase[l] = wrapped;
                    m.globalValue[l] = LfoShape(int(v[Param::Lfo(l, LP::Shape)]), m.globalPhase[l], 0.0, m.globalHold[l],
                                                m.globalFrom[l], m.globalTo[l], m.rng);
                }
                else
                    m.globalValue[l] = LfoShape(int(v[Param::Lfo(l, LP::Shape)]), m.globalPhase[l], hz * dt, m.globalHold[l],
                                                m.globalFrom[l], m.globalTo[l], m.rng);
            }

            for (int i = 0; i < VoiceSlots; i++)
            {
                Voice &vc { m.voices[size_t(i)] };

                if (!vc.active)
                    continue;

                if (!RenderVoice(m, vc, n, m.mixL.data() + pos, m.mixR.data() + pos, tempo))
                {
                    vc.active = false;

                    if (endedCount < MaxEnded)
                        ended[endedCount++] = { vc.key, vc.noteId, vc.channel };
                }
            }
        }

        float *L { outL + done }, *R { outR + done };

        if (m.os == 2)
        {
            m.down[0].process_block(L, m.mixL.data(), nOut);
            m.down[1].process_block(R, m.mixR.data(), nOut);
        }
        else
        {
            std::memcpy(L, m.mixL.data(), sizeof(float) * size_t(nOut));
            std::memcpy(R, m.mixR.data(), sizeof(float) * size_t(nOut));
        }

        m.fx.process(v, L, R, nOut, tempo, m.modWheel);

        // The volume, ramped
        const float target { float(DbGain(v[Param::Volume])) };
        const float dv { (target - m.volumeNow) / float(nOut) };
        float peakL { 0.f }, peakR { 0.f };
        uint32_t written { scopeWritten.load(std::memory_order_relaxed) };

        for (int i = 0; i < nOut; i++)
        {
            m.volumeNow += dv;
            float l { L[i] * m.volumeNow }, r { R[i] * m.volumeNow };

            if (!std::isfinite(l) || !std::isfinite(r))
                l = r = 0.f;

            L[i] = l;
            R[i] = r;
            peakL = std::max(peakL, std::abs(l));
            peakR = std::max(peakR, std::abs(r));
            scope[written++ % ScopeSize] = 0.5f * (l + r);
        }

        m.volumeNow = target;
        scopeWritten.store(written, std::memory_order_release);
        outPeak[0].store(std::max(peakL, outPeak[0].load(std::memory_order_relaxed)), std::memory_order_relaxed);
        outPeak[1].store(std::max(peakR, outPeak[1].load(std::memory_order_relaxed)), std::memory_order_relaxed);
        done += nOut;
    }

    // What the interface shows
    int count { 0 };
    const Voice *newest { nullptr };

    for (int i = 0; i < VoiceSlots; i++)
    {
        const Voice &vc { m.voices[size_t(i)] };

        if (!vc.active)
            continue;

        count++;
        levels[vc.key] = std::max(levels[vc.key], vc.env[0].out);

        if (!newest || vc.order > newest->order)
            newest = &vc;
    }

    for (int k = 0; k < 128; k++)
        keyLevel[k].store(levels[k], std::memory_order_relaxed);

    voicesNow.store(count, std::memory_order_relaxed);

    for (int l = 0; l < Lfos; l++)
        lfoNow[l].store(newest ? newest->lfoValue[l] : m.globalValue[l], std::memory_order_relaxed);

    for (int e = 0; e < Envs; e++)
        envNow[e].store(newest ? newest->env[e].out : 0.f, std::memory_order_relaxed);

#if defined(__SSE__) || defined(__x86_64__)
    _mm_setcsr(csr);
#endif
}

}
