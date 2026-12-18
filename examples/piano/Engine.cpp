/*
 * AudioBox Piano: the processing (see Piano.h).
 *
 * Blocks of 64 samples. In each: the pedals and the dampers move (each key's partials lose what its
 * damper takes, gradually), then every sounding key's strings run (its hammer with them while it
 * touches them: four steps a sample), their forces at the bridge summed per bridge (bass, tenor,
 * treble) with the hammers' knock; then the undamped strings that the bridges excite; then the
 * soundboard, the noises, the lid, the perspective, the room and the volume.
 *
 * The strings run as vectors of 8 partials (GCC's vector extensions: SSE, AVX where built for it),
 * only as many as still sound: the high partials die first, and a key whose partials all died
 * sleeps until it's struck again.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Piano.h"
#include "Calibration.h"
#include "Model.h"
#include "Soundboard.h"
#include "../synth/Dsp.h"
#include "Reverb.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>

namespace Piano
{

namespace
{

using Synth::Dsp::Biquad;
using Synth::Dsp::Rng;
using Synth::Dsp::Svf;

constexpr int Block { 64 };

/// The bridges' forces (N) to the output's scale (a fortissimo C4 peaks near -14 dBFS, as recorded)
constexpr float OutputTrim { 6.3e-4f };
/// The noises that don't go through the soundboard (the key's click, the pedals, the dampers' release),
/// to the output's scale: they were set against the strings when the trim was 0.05
constexpr float NoiseTrim { OutputTrim / 0.05f };
/// How long the partials' corrections take to fade in once the hammer leaves the strings (samples)
constexpr int CorrectionFade { 192 };
/// A partial vector this quiet (its force at the bridge squared, N²) stops
constexpr float Quiet { 1e-13f };

typedef float v8 __attribute__((vector_size(32)));

// The helpers below are inlined, never called across a library: their ABI doesn't matter
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wpsabi"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wpsabi"
#endif

inline v8 Load(const float *p) noexcept { v8 v; std::memcpy(&v, p, sizeof(v)); return v; }
inline void Store(float *p, v8 v) noexcept { std::memcpy(p, &v, sizeof(v)); }
inline float Sum(v8 v) noexcept { return ((v[0] + v[1]) + (v[2] + v[3])) + ((v[4] + v[5]) + (v[6] + v[7])); }

/// Each key's share of the three bridges (the bass bridge; the long bridge's tenor and treble).
void BridgeShares(int key, float *w) noexcept
{
    w[0] = w[1] = w[2] = 0.f;

    if (key <= 40)
        w[0] = 1.f;
    else if (key <= 58)
        w[1] = 1.f;
    else if (key >= 76)
        w[2] = 1.f;
    else
    {
        const float t { float(key - 58) / 18.f };
        w[1] = std::sqrt(1.f - t);
        w[2] = std::sqrt(t);
    }
}

double Smoothstep(double x) noexcept
{
    x = std::clamp(x, 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

/// A short noise burst through a band pass (the action's sounds).
struct Burst
{
    Svf filter;
    float level { 0.f }, decay { 0.f };

    void start(float amount, double hz, double q, double seconds, double rate) noexcept
    {
        filter.setup(hz, q, rate);
        level = std::max(level, amount);
        decay = float(std::exp(-1.0 / (seconds * rate)));
    }

    float run(Rng &rng) noexcept
    {
        if (level < 1e-7f)
            return 0.f;

        float lp, bp;
        filter.run(rng.bi(), lp, bp);
        level *= decay;
        return bp * level;
    }
};

/// The strike's broadband sound: the soundboard and the case answering the hammer, between the
/// partials, measured per key, octave band and dynamic in the recordings (Calibration.h). Each band
/// is its own white noise through an eighth-order Linkwitz–Riley band (crossovers at its edges).
struct Strike
{
    static constexpr int Bands { Calibration::ResidualBands };
    static constexpr int Sections { 4 };
    Svf hp[Bands][Sections], lp[Bands][Sections];
    float level[Bands] {}, decay[Bands] {};
    Rng rng[Bands];

    void activate(double rate) noexcept
    {
        constexpr double Qs[Sections] { 0.5412, 1.3066, 0.5412, 1.3066 };

        for (int b = 0; b < Bands; b++)
        {
            rng[b] = Rng(0x9E3779B9u * uint32_t(b + 1));

            for (int i = 0; i < Sections; i++)
            {
                hp[b][i].setup(62.5 * std::exp2(b), Qs[i], rate);
                lp[b][i].setup(62.5 * std::exp2(b + 1), Qs[i], rate);
            }
        }

        clear();
    }

    void clear() noexcept
    {
        for (int b = 0; b < Bands; b++)
        {
            level[b] = 0.f;

            for (int i = 0; i < Sections; i++)
                hp[b][i].clear(), lp[b][i].clear();
        }
    }

    /// A hammer hits key @p index (0 = A0) at @p velocity; @p amount scales what was recorded.
    void start(int index, double velocity, double amount, double rate) noexcept
    {
        const float *v { Calibration::DynamicVelocity };
        const int d { velocity <= double(v[1]) ? 0 : 1 };
        const double t { std::clamp((velocity - double(v[d])) / double(v[d + 1] - v[d]), 0.0, 1.0) };

        for (int b = 0; b < Bands; b++)
        {
            const double db { double(Calibration::ResidualDb[d][index][b]) * (1.0 - t) + double(Calibration::ResidualDb[d + 1][index][b]) * t };
            const float a { float(amount * std::pow(10.0, db / 20.0)) };
            level[b] = std::sqrt(level[b] * level[b] + a * a);
            decay[b] = float(std::exp(-6.907755 / (double(Calibration::ResidualT60[index][b]) * rate)));
        }
    }

    float run() noexcept
    {
        float out { 0.f };

        for (int b = 0; b < Bands; b++)
        {
            if (level[b] < 1e-9f)
                continue;

            float x { rng[b].bi() }, lo, bp;

            for (int i = 0; i < Sections; i++)
                x = hp[b][i].run(x, lo, bp);

            for (int i = 0; i < Sections; i++)
            {
                lp[b][i].run(x, lo, bp);
                x = lo;
            }

            out += x * level[b];
            level[b] *= decay[b];
        }

        return out;
    }
};

struct Key
{
    Strings strings;
    Hammer hammer;
    Longitudinal longitudinal;
    Sympathy sympathy;

    uint32_t generation { 0 };   ///< The settings it was designed for
    float designedSoft { -1.f };
    bool sounding { false };     ///< Its strings run
    bool symAwake { false };
    bool held { false }, sostenuto { false };
    float damper { 1.f };        ///< 0 lifted … 1 on the strings
    float damperApplied { -1.f };
    float symApplied { -1.f };
    float shares[Bridges] {};
    float level { 0.f };
    float bridge[Block] {};      ///< This block's force at the bridge
    int fadeIn { 0 };            ///< Samples left until the partials' corrections are whole (after the hammer leaves)
    float partialForce[LongPartials + 8] {};
    Burst release;
};

/// The user interface's notes and pedals, to the processing: a lock-free ring.
struct UiEvent
{
    enum Kind : uint8_t { Note, Pedal } kind;
    uint8_t index;
    float value;
};

constexpr uint32_t UiRingSize { 256 };

}

struct Engine::Impl
{
    double rate { 48000.0 };
    std::unique_ptr<Key[]> keys;
    Settings settings {};
    uint32_t settingsGeneration { 0 };
    uint32_t designGeneration { 1 };
    int redesignAt { 0 };

    /* Pedals */
    float sustain { 0.f }, sostenuto { 0.f }, soft { 0.f };     ///< As played
    float sustainNow { 0.f }, softNow { 0.f };
    bool sostenutoDown { false }, sustainDown { false };

    /* The bridges and the soundboard */
    float mainForce[Bridges][Block] {}, symForce[Bridges][Block] {}, boardIn[Bridges][Block] {};
    Soundboard board;

    /* Noises */
    Rng rng { 0xC0FFEEu };
    Burst thump, click, pedal;
    Strike strike;
    float thumpPan { 0.f };

    /* After the soundboard */
    Biquad lidL, lidR;
    float lidHave { -1.f };
    Verb::Params verbParams;
    std::unique_ptr<Verb::Engine> verb;
    double verbRoomHave { -1.0 };
    float wetL[Block] {}, wetR[Block] {};
    float volume { 1.f }, reverb { 0.f };

    /* The user interface */
    UiEvent ring[UiRingSize] {};
    std::atomic<uint32_t> ringWrite { 0 }, ringRead { 0 };
    float peak[2] {};
    double loadAverage { 0.0 };
};

/* ----------------------------------------- Strings ----------------------------------------------- */

namespace
{

/// Applies the damper's engagement to the strings' poles: partial n loses damp[n]·engagement^γ
/// nepers per second (γ: a light touch damps the high partials first, as a half-raised damper does).
void ApplyDamper(Key &key, double rate) noexcept
{
    Strings &st { key.strings };
    const float e { key.damper };

    for (int n = 0; n < st.partials; n++)
    {
        const double gamma { 1.0 + 2.0 * std::exp(-double(st.freq[n]) / 700.0) };
        const double loss { double(st.damp[n]) * std::pow(double(e), gamma) / rate };
        const float g { float(std::exp(-loss)) };

        for (int j = 0; j < st.modes; j++)
        {
            st.pr[j][n] = st.fr[j][n] * g;
            st.pi[j][n] = st.fi[j][n] * g;
        }
    }

    key.damperApplied = e;
}

void ApplySymDamper(Key &key, double rate) noexcept
{
    Sympathy &sy { key.sympathy };
    const float e { key.damper };

    for (int j = 0; j < sy.count; j++)
    {
        const float g { float(std::exp(-double(sy.damp[j]) * e / rate)) };
        sy.pr[j] = sy.fr[j] * g;
        sy.pi[j] = sy.fi[j] * g;
    }

    key.symApplied = e;
}

/// The string's displacement at the hammer (m).
float ReadHammer(const Strings &st) noexcept
{
    v8 acc {};

    for (int c = 0; c < st.vectors; c++)
        for (int j = 0; j < st.modes; j++)
        {
            const int o { c * 8 };
            acc += Load(&st.ohr[j][o]) * Load(&st.ei[j][o]) + Load(&st.ohi[j][o]) * Load(&st.er[j][o]);
        }

    return Sum(acc);
}

/// One hammer step: the modes advance by a quarter sample with the force in; returns the string's
/// displacement at the hammer after it, and the bridge's force in @p bridge when @p last. The force
/// at the bridge is the physical one: the partials' corrections (as recorded) are for what they ring
/// with, not for how the hammer pushes them while it touches them.
float HammerStep(Strings &st, float force, bool last, float &bridge) noexcept
{
    v8 atHammer {}, atBridge {};
    const v8 f { force, force, force, force, force, force, force, force };

    for (int c = 0; c < st.vectors; c++)
        for (int j = 0; j < st.modes; j++)
        {
            const int o { c * 8 };
            const v8 er { Load(&st.er[j][o]) }, ei { Load(&st.ei[j][o]) };
            const v8 sr { Load(&st.sr[j][o]) }, si { Load(&st.si[j][o]) };
            const v8 nr { er * sr - ei * si + Load(&st.gr[j][o]) * f };
            const v8 ni { er * si + ei * sr + Load(&st.gi[j][o]) * f };
            Store(&st.er[j][o], nr);
            Store(&st.ei[j][o], ni);
            atHammer += Load(&st.ohr[j][o]) * ni + Load(&st.ohi[j][o]) * nr;

            if (last)
                atBridge += Load(&st.bbr[j][o]) * ni + Load(&st.bbi[j][o]) * nr;
        }

    if (last)
        bridge = Sum(atBridge);

    return Sum(atHammer);
}

/// The strings with no hammer: @p n samples of the bridge's force into @p out. With @p partials,
/// each partial's force too (for the longitudinal modes), sample after sample through @p each. With
/// @p physical, the force without the partials' corrections too (to fade them in).
template<bool Partials>
void RunStrings(Strings &st, float *out, int n, Longitudinal *lg, float *each, float *longOut, float *physical) noexcept
{
    const int vectors { st.vectors }, modes { st.modes };

    for (int i = 0; i < n; i++)
    {
        v8 acc {}, raw {};

        for (int c = 0; c < vectors; c++)
        {
            const int o { c * 8 };
            v8 partial {};

            for (int j = 0; j < modes; j++)
            {
                const v8 er { Load(&st.er[j][o]) }, ei { Load(&st.ei[j][o]) };
                const v8 pr { Load(&st.pr[j][o]) }, pi { Load(&st.pi[j][o]) };
                const v8 nr { er * pr - ei * pi }, ni { er * pi + ei * pr };
                Store(&st.er[j][o], nr);
                Store(&st.ei[j][o], ni);
                partial += Load(&st.obr[j][o]) * ni + Load(&st.obi[j][o]) * nr;

                if (physical)
                    raw += Load(&st.bbr[j][o]) * ni + Load(&st.bbi[j][o]) * nr;
            }

            acc += partial;

            if constexpr (Partials)
                if (o < LongPartials)
                    Store(each + o, partial * Load(&st.physical[o]));
        }

        out[i] = Sum(acc);

        if (physical)
            physical[i] = Sum(raw);

        if constexpr (Partials)
        {
            // The tension's variation: the squared partials, and the pairs three and four apart
            const int np { lg->partials };
            float tension { 0.f }, odd { 0.f }, even { 0.f };

            for (int k = 0; k < np; k++)
            {
                const float b { each[k] };
                tension += b * b;
                odd += b * (k + 3 < np ? each[k + 3] : 0.f);
                even += b * (k + 4 < np ? each[k + 4] : 0.f);
            }

            float force { lg->tension * tension };
            const float drive[2] { odd * lg->drive[0], even * lg->drive[1] };

            for (int m = 0; m < lg->count; m++)
            {
                const float in { drive[m & 1] };
                const float er { lg->er[m] }, ei { lg->ei[m] };
                const float nr { er * lg->pr[m] - ei * lg->pi[m] + in }, ni { er * lg->pi[m] + ei * lg->pr[m] };
                lg->er[m] = nr;
                lg->ei[m] = ni;
                force += lg->gr[m] * ni + lg->gi[m] * nr - lg->stat[m] * in;
            }

            longOut[i] = force * lg->gain;
        }
    }
}

/// The strings' energy at the bridge, the top vector's: when it's quiet, it stops.
float TopEnergy(const Strings &st) noexcept
{
    if (st.vectors <= 0)
        return 0.f;

    const int o { (st.vectors - 1) * 8 };
    v8 acc {};

    for (int j = 0; j < st.modes; j++)
    {
        const v8 er { Load(&st.er[j][o]) }, ei { Load(&st.ei[j][o]) };
        const v8 br { Load(&st.obr[j][o]) }, bi { Load(&st.obi[j][o]) };
        acc += (er * er + ei * ei) * (br * br + bi * bi);
    }

    return Sum(acc);
}

void ClearVector(Strings &st, int c) noexcept
{
    for (int j = 0; j < MaxModes; j++)
        for (int k = 0; k < 8; k++)
            st.er[j][c * 8 + k] = st.ei[j][c * 8 + k] = 0.f;
}

/// The sympathetic strings, driven by @p in, into @p out (added); vectors @p first … 3.
float RunSympathy(Sympathy &sy, const float *in, float *out, int n, int first) noexcept
{
    float energy { 0.f };

    for (int c = first; c < SymModes / 8; c++)
    {
        const int o { c * 8 };
        v8 er { Load(&sy.er[o]) }, ei { Load(&sy.ei[o]) };
        const v8 pr { Load(&sy.pr[o]) }, pi { Load(&sy.pi[o]) }, g { Load(&sy.in[o]) };

        for (int i = 0; i < n; i++)
        {
            const float x { in[i] };
            const v8 nr { er * pr - ei * pi + g * x }, ni { er * pi + ei * pr };
            er = nr;
            ei = ni;
            out[i] += Sum(ni);
        }

        Store(&sy.er[o], er);
        Store(&sy.ei[o], ei);
        energy += Sum(er * er + ei * ei);
    }

    return energy;
}

}

/* -------------------------------------------- Engine --------------------------------------------- */

Engine::Engine(Params &params) : m_params(params)
{
    m_impl = new Impl;
    m_impl->keys.reset(new Key[Keys]);

    for (int k = 0; k < Keys; k++)
        BridgeShares(FirstKey + k, m_impl->keys[size_t(k)].shares);

    m_impl->verb = std::make_unique<Verb::Engine>(m_impl->verbParams);
    Verb::Params &vp { m_impl->verbParams };
    vp.set(Verb::Param::Mix, 1.0);
    vp.set(Verb::Param::Distance, 0.35);
    vp.set(Verb::Param::Brightness, 0.45);
    vp.set(Verb::Param::Predelay, 14.0);
    vp.set(Verb::Param::Character, 0.25);
    vp.set(Verb::Param::Thickness, 0.15);
}

Engine::~Engine()
{
    deactivate();
    delete m_impl;
}

void Engine::activate(double sampleRate, int maxFrames)
{
    (void)maxFrames;
    deactivate();
    m_sampleRate = sampleRate;
    Impl &m { *m_impl };
    m.rate = sampleRate;
    m.board.activate(sampleRate);
    m.strike.activate(sampleRate);
    m.verb->activate(sampleRate, Block);
    m.settings = ReadSettings(m_params);
    m.settingsGeneration = m_params.generation();
    m.board.request(m.settings.model, float(m.settings.boardSize));
    m.board.wait();

    for (int k = 0; k < Keys; k++)
    {
        Key &key { m.keys[size_t(k)] };
        DesignKey(m.settings, FirstKey + k, m.rate, 0.0, true, key.strings, key.hammer, key.longitudinal, key.sympathy);
        key.generation = m.designGeneration;
        key.designedSoft = 0.f;
    }

    m_active = true;
    reset();
}

void Engine::deactivate()
{
    if (!m_active)
        return;

    m_impl->board.deactivate();
    m_impl->verb->deactivate();
    m_active = false;
}

void Engine::reset() noexcept
{
    Impl &m { *m_impl };

    for (int k = 0; k < Keys; k++)
    {
        Key &key { m.keys[size_t(k)] };

        for (int j = 0; j < MaxModes; j++)
            for (int n = 0; n < MaxPartials; n++)
                key.strings.er[j][n] = key.strings.ei[j][n] = 0.f;

        for (int j = 0; j < SymModes; j++)
            key.sympathy.er[j] = key.sympathy.ei[j] = 0.f;

        for (int j = 0; j < LongModes; j++)
            key.longitudinal.er[j] = key.longitudinal.ei[j] = 0.f;

        key.sounding = key.symAwake = key.held = key.sostenuto = false;
        key.hammer.moving = false;
        key.damper = 1.f;
        key.damperApplied = key.symApplied = -1.f;
        key.level = 0.f;
        key.release.level = 0.f;
    }

    m.board.clear();
    m.verb->reset();
    m.thump.level = m.click.level = m.pedal.level = 0.f;
    m.strike.clear();
    m.lidL.clear();
    m.lidR.clear();
}

void Engine::waitForSoundboard() noexcept
{
    Impl &m { *m_impl };
    m.settings = ReadSettings(m_params);
    m.board.request(m.settings.model, float(m.settings.boardSize));
    m.board.wait();
}

/* --------------------------------------------- Notes --------------------------------------------- */

void Engine::noteOn(int key, double velocity) noexcept
{
    if (!m_active || key < FirstKey || key > LastKey)
        return;

    if (velocity <= 0.0)
    {
        noteOff(key);
        return;
    }

    Impl &m { *m_impl };
    Key &k { m.keys[size_t(key - FirstKey)] };
    const float soft { m.softNow };

    // Designed for what the settings and the soft pedal are now; a sounding string keeps its motion
    if (k.generation != m.designGeneration || std::abs(k.designedSoft - soft) > 0.02f)
    {
        DesignKey(m.settings, key, m.rate, soft, !k.sounding, k.strings, k.hammer, k.longitudinal, k.sympathy);
        k.generation = m.designGeneration;
        k.designedSoft = soft;
        k.damperApplied = k.symApplied = -1.f;
    }

    k.held = true;
    k.damper = 0.f; // The key lifts its damper before the hammer arrives
    ApplyDamper(k, m.rate);
    ApplySymDamper(k, m.rate);
    k.strings.vectors = (k.strings.partials + 7) / 8;
    k.sounding = true;

    // The partials' levels as recorded near this dynamic
    StrikeKey(k.strings, velocity);

    // The hammer arrives at the strings where they are, at the speed the velocity gives
    Hammer &h { k.hammer };
    h.y = double(ReadHammer(k.strings));
    h.v = HammerSpeed(m.settings, velocity);
    h.steps = 0;
    h.moving = true;

    // The key's thump on the keybed, its click
    const float v { float(velocity) };
    const float noise { float(m.settings.actionNoise) };
    m.thump.start(noise * v * v * 0.5f, 140.0 + key * 0.8, 0.9, 0.035, m.rate);
    m.click.start(noise * v * v * 0.08f, 2400.0, 1.4, 0.006, m.rate);
    m.thumpPan = float(key - FirstKey) / float(Keys - 1);
    m.strike.start(key - FirstKey, velocity, m.settings.hammerNoise, m.rate);
    keyHeld[key].store(true, std::memory_order_relaxed);
}

void Engine::noteOff(int key, double velocity) noexcept
{
    (void)velocity;

    if (!m_active || key < FirstKey || key > LastKey)
        return;

    Key &k { m_impl->keys[size_t(key - FirstKey)] };
    k.held = false;
    keyHeld[key].store(false, std::memory_order_relaxed);
}

void Engine::controller(int cc, double value) noexcept
{
    if (!m_active)
        return;

    Impl &m { *m_impl };
    value = std::clamp(value, 0.0, 1.0);

    switch (cc)
    {
    case 64: m.sustain = float(value); break;
    case 66: m.sostenuto = float(value); break;
    case 67: m.soft = float(value); break;
    case 120: allSoundOff(); break;
    case 123: allNotesOff(); break;
    default: break;
    }
}

void Engine::allNotesOff() noexcept
{
    if (!m_active)
        return;

    for (int k = FirstKey; k <= LastKey; k++)
        noteOff(k);

    m_impl->sustain = m_impl->sostenuto = 0.f;
}

void Engine::allSoundOff() noexcept
{
    if (!m_active)
        return;

    allNotesOff();
    Impl &m { *m_impl };
    m.sustainNow = 0.f;
    reset();
}

void Engine::uiNote(int key, double velocity) noexcept
{
    Impl &m { *m_impl };
    const uint32_t w { m.ringWrite.load(std::memory_order_relaxed) };

    if (w - m.ringRead.load(std::memory_order_acquire) >= UiRingSize)
        return;

    m.ring[w % UiRingSize] = { UiEvent::Note, uint8_t(std::clamp(key, 0, 127)), float(velocity) };
    m.ringWrite.store(w + 1, std::memory_order_release);
}

void Engine::uiPedal(int pedal, double value) noexcept
{
    Impl &m { *m_impl };
    const uint32_t w { m.ringWrite.load(std::memory_order_relaxed) };

    if (w - m.ringRead.load(std::memory_order_acquire) >= UiRingSize)
        return;

    m.ring[w % UiRingSize] = { UiEvent::Pedal, uint8_t(std::clamp(pedal, 0, 2)), float(value) };
    m.ringWrite.store(w + 1, std::memory_order_release);
}

/* ------------------------------------------- Processing ------------------------------------------ */

void Engine::process(float *outL, float *outR, int frames) noexcept
{
    if (!m_active)
    {
        std::memset(outL, 0, sizeof(float) * size_t(frames));
        std::memset(outR, 0, sizeof(float) * size_t(frames));
        return;
    }

    Impl &m { *m_impl };
    const auto started { std::chrono::steady_clock::now() };

    // The user interface's notes and pedals
    for (uint32_t r = m.ringRead.load(std::memory_order_relaxed); r != m.ringWrite.load(std::memory_order_acquire); r++)
    {
        const UiEvent &e { m.ring[r % UiRingSize] };

        if (e.kind == UiEvent::Note)
        {
            if (e.value > 0.f)
                noteOn(e.index, e.value);
            else
                noteOff(e.index);
        }
        else
            controller(e.index == 0 ? 64 : e.index == 1 ? 66 : 67, e.value);

        m.ringRead.store(r + 1, std::memory_order_release);
    }

    for (int done = 0; done < frames; done += Block)
    {
        const int n { std::min(Block, frames - done) };
        float *L { outL + done }, *R { outR + done };
        std::memset(L, 0, sizeof(float) * size_t(n));
        std::memset(R, 0, sizeof(float) * size_t(n));

        // The settings: what changed since the last block
        const uint32_t generation { m_params.generation() };

        if (generation != m.settingsGeneration)
        {
            m.settingsGeneration = generation;
            const Settings now { ReadSettings(m_params) };

            if (!SameDesign(now, m.settings))
                m.designGeneration++;

            m.settings = now;
        }

        const Settings &s { m.settings };
        m.board.request(s.model, float(s.boardSize));

        // Idle keys follow the settings a few at a time (their sympathetic strings sound)
        for (int tries = 0; tries < Keys; tries++)
        {
            Key &key { m.keys[size_t(m.redesignAt)] };
            m.redesignAt = (m.redesignAt + 1) % Keys;

            if (key.generation != m.designGeneration && !key.sounding && !key.symAwake)
            {
                DesignKey(s, FirstKey + (&key - m.keys.get()), m.rate, 0.0, true, key.strings, key.hammer, key.longitudinal, key.sympathy);
                key.generation = m.designGeneration;
                key.designedSoft = 0.f;
                key.damperApplied = key.symApplied = -1.f;
                break;
            }
        }

        // The pedals: the sustain lifts the dampers between 15 % and 85 % (half pedaling)
        const float pedalStep { float(n) / float(0.012 * m.rate) };
        m.sustainNow += std::clamp(m.sustain - m.sustainNow, -pedalStep, pedalStep);
        m.softNow += std::clamp(m.soft - m.softNow, -pedalStep, pedalStep);
        const double engagement { 1.0 - Smoothstep((m.sustainNow - 0.15) / 0.7) };
        const bool sustainDown { m.sustainNow > 0.5f };

        if (sustainDown != m.sustainDown)
        {
            m.sustainDown = sustainDown;
            m.pedal.start(float(s.pedalNoise) * (sustainDown ? 0.05f : 0.035f), sustainDown ? 900.0 : 600.0, 0.7, sustainDown ? 0.12 : 0.08, m.rate);
        }

        const bool sostenutoDown { m.sostenuto > 0.5f };

        if (sostenutoDown != m.sostenutoDown)
        {
            m.sostenutoDown = sostenutoDown;

            for (int k = 0; k < Keys; k++)
            {
                Key &key { m.keys[size_t(k)] };
                key.sostenuto = sostenutoDown && (key.held || key.damper < 0.5f);
            }
        }

        pedalNow[0].store(m.sustainNow, std::memory_order_relaxed);
        pedalNow[1].store(m.sostenuto, std::memory_order_relaxed);
        pedalNow[2].store(m.softNow, std::memory_order_relaxed);

        std::memset(m.mainForce, 0, sizeof(m.mainForce));
        std::memset(m.symForce, 0, sizeof(m.symForce));
        bool anySounding { false };
        int keysSounding { 0 }, modes { 0 };
        float longOut[Block];
        const float fall { float(n) / float(0.014 * m.rate) }, lift { float(n) / float(0.004 * m.rate) };

        // The strings struck and still sounding
        for (int k = 0; k < Keys; k++)
        {
            Key &key { m.keys[size_t(k)] };
            const int midi { FirstKey + k };

            // Its damper
            const float target { key.held || key.sostenuto || midi > s.lastDamper ? 0.f : float(engagement) };
            const float before { key.damper };
            key.damper += std::clamp(target - key.damper, -lift, fall);

            if (before < 0.5f && key.damper >= 0.5f && key.sounding && key.level > 0.01f)
                key.release.start(float(s.releaseNoise) * std::min(1.f, key.level) * 0.02f, 300.0 + midi * 2.0, 0.8, 0.03, m.rate);

            if (!key.sounding)
                continue;

            if (std::abs(key.damper - key.damperApplied) > 1e-4f)
                ApplyDamper(key, m.rate);

            Strings &st { key.strings };
            Hammer &h { key.hammer };
            float *bridge { key.bridge };
            int i { 0 };
            float knock[Block];
            std::memset(knock, 0, sizeof(knock));

            // The hammer against the strings, four steps a sample
            if (h.moving)
            {
                const double dt { 1.0 / (m.rate * HammerSteps) };
                double atHammer { ReadHammer(st) };

                for (; i < n && h.moving; i++)
                {
                    float out { 0.f };
                    double forceSum { 0.0 };

                    for (int step = 0; step < HammerSteps; step++)
                    {
                        const double u { h.y - atHammer };
                        const double force { u > 0.0 ? h.K * std::pow(u, h.p) : 0.0 };
                        h.v -= force / h.mass * dt;
                        h.y += h.v * dt;
                        forceSum += force;
                        atHammer = HammerStep(st, float(force), step == HammerSteps - 1, out);
                    }

                    bridge[i] = out;
                    knock[i] = float(forceSum / HammerSteps * h.knock);
                    h.steps++;

                    // It leaves: moving back, clear of the strings (or after 60 ms whatever happens)
                    if ((h.v < 0.0 && h.y < atHammer - 1e-6 && h.steps > 8) || h.steps > int(0.06 * m.rate))
                    {
                        h.moving = false;
                        key.fadeIn = CorrectionFade;
                    }
                }
            }

            // Then free (the partials' corrections fading in as the hammer leaves)
            if (i < n)
            {
                float raw[Block];
                float *physical { key.fadeIn > 0 ? raw + i : nullptr };

                if (key.longitudinal.count > 0 && key.longitudinal.gain > 0.f && st.vectors > 0)
                    RunStrings<true>(st, bridge + i, n - i, &key.longitudinal, key.partialForce, longOut, physical);
                else
                    RunStrings<false>(st, bridge + i, n - i, nullptr, nullptr, nullptr, physical);

                for (int t = i; physical && t < n; t++)
                {
                    const float w { key.fadeIn > 0 ? 1.f - float(key.fadeIn) / float(CorrectionFade) : 1.f };
                    bridge[t] = raw[t] + (bridge[t] - raw[t]) * w;
                    key.fadeIn = std::max(0, key.fadeIn - 1);
                }

                if (key.longitudinal.count > 0 && key.longitudinal.gain > 0.f && st.vectors > 0)
                    for (int t = i; t < n; t++)
                        bridge[t] += longOut[t - i];
            }

            // Into the bridges
            float peak { 0.f };

            for (int b = 0; b < Bridges; b++)
            {
                const float w { key.shares[b] };

                if (w == 0.f)
                    continue;

                for (int t = 0; t < n; t++)
                    m.mainForce[b][t] += (bridge[t] + knock[t]) * w;
            }

            for (int t = 0; t < n; t++)
                peak = std::max(peak, std::abs(bridge[t]));

            key.level = std::max(peak * 0.25f, key.level * 0.98f);
            keyLevel[midi].store(std::min(1.f, key.level), std::memory_order_relaxed);

            // The partials that died stop; a key with none sleeps
            while (st.vectors > 0 && !h.moving && TopEnergy(st) < Quiet)
                ClearVector(st, --st.vectors);

            if (st.vectors == 0 && !h.moving)
            {
                key.sounding = false;
                key.level = 0.f;
                keyLevel[midi].store(0.f, std::memory_order_relaxed);
                std::memset(key.bridge, 0, sizeof(key.bridge));
                continue;
            }

            anySounding = true;
            keysSounding++;
            modes += st.vectors * 8 * st.modes;
        }

        // The undamped strings, excited by the bridges (a key's own strings excluded)
        if (s.sympathetic > 0.0 || s.duplex > 0.0)
        {
            float drive[Block];

            for (int k = 0; k < Keys; k++)
            {
                Key &key { m.keys[size_t(k)] };
                Sympathy &sy { key.sympathy };
                const bool damped { key.damper > 0.999f };
                const int first { damped ? SymDuplex / 8 : 0 };

                if (!anySounding && !key.symAwake)
                    continue;

                if (damped && sy.duplex == 0 && !key.symAwake)
                    continue;

                if (std::abs(key.damper - key.symApplied) > 1e-4f)
                    ApplySymDamper(key, m.rate);

                const float own { key.sounding ? key.shares[0] * key.shares[0] + key.shares[1] * key.shares[1] + key.shares[2] * key.shares[2] : 0.f };

                for (int t = 0; t < n; t++)
                {
                    float x { 0.f };

                    for (int b = 0; b < Bridges; b++)
                        x += key.shares[b] * m.mainForce[b][t];

                    drive[t] = x - (key.sounding ? own * key.bridge[t] : 0.f);
                }

                float out[Block];
                std::memset(out, 0, sizeof(out));
                const float energy { RunSympathy(sy, drive, out, n, first) };

                if (damped && first > 0)
                    for (int j = 0; j < SymDuplex; j++)
                        sy.er[j] = sy.ei[j] = 0.f;

                key.symAwake = energy > 1e-12f;

                for (int b = 0; b < Bridges; b++)
                    if (key.shares[b] != 0.f)
                        for (int t = 0; t < n; t++)
                            m.symForce[b][t] += out[t] * key.shares[b];

                modes += (SymModes / 8 - first) * 8;
            }
        }

        keysNow.store(keysSounding, std::memory_order_relaxed);
        modesNow.store(modes, std::memory_order_relaxed);

        // The soundboard, with the key's thump on the keybed
        const float thumpShare[Bridges] { std::max(0.f, 1.f - m.thumpPan * 2.f), 1.f - std::abs(m.thumpPan * 2.f - 1.f), std::max(0.f, m.thumpPan * 2.f - 1.f) };

        for (int t = 0; t < n; t++)
        {
            const float thump { m.thump.run(m.rng) };

            for (int b = 0; b < Bridges; b++)
                m.boardIn[b][t] = (m.mainForce[b][t] + m.symForce[b][t] + thump * thumpShare[b]) * OutputTrim;
        }

        const float *in[Bridges] { m.boardIn[0], m.boardIn[1], m.boardIn[2] };
        m.board.run(in, L, R, n);

        // The noises that don't go through it
        for (int t = 0; t < n; t++)
        {
            float x { m.click.run(m.rng) + m.pedal.run(m.rng) };

            for (int k = 0; k < Keys; k++)
                if (m.keys[size_t(k)].release.level > 1e-7f)
                    x += m.keys[size_t(k)].release.run(m.rng);

            x *= NoiseTrim;
            const float strike { m.strike.run() }; // Already in the output's scale
            L[t] += x * (1.f - 0.4f * m.thumpPan) + strike;
            R[t] += x * (0.6f + 0.4f * m.thumpPan) + strike;
        }

        // The lid: closed is darker and softer
        if (std::abs(float(s.lid) - m.lidHave) > 1e-3f)
        {
            m.lidHave = float(s.lid);
            const double shut { 1.0 - s.lid };
            m.lidL.highShelf(1500.0, -8.0 * shut, m.rate);
            m.lidR.highShelf(1500.0, -8.0 * shut, m.rate);
        }

        const float lidGain { float(std::pow(10.0, -3.0 * (1.0 - s.lid) / 20.0)) };

        // The perspective (the audience hears the bass on the right) and the width
        const bool audience { s.perspective == 1 };
        const float width { float(s.width) };

        for (int t = 0; t < n; t++)
        {
            float l { m.lidL.run(L[t]) * lidGain }, r { m.lidR.run(R[t]) * lidGain };

            if (audience)
                std::swap(l, r);

            const float mid { (l + r) * 0.5f }, side { (l - r) * 0.5f * width };
            L[t] = mid + side;
            R[t] = mid - side;
        }

        // The room
        const float reverbTarget { s.reverbDb <= -59.9 ? 0.f : float(std::pow(10.0, s.reverbDb / 20.0)) };

        if (reverbTarget > 0.f || m.reverb > 1e-4f)
        {
            if (std::abs(s.room - m.verbRoomHave) > 1e-4)
            {
                m.verbRoomHave = s.room;
                m.verbParams.set(Verb::Param::Space, s.room);
            }

            m.verb->process(L, R, m.wetL, m.wetR, n);

            for (int t = 0; t < n; t++)
            {
                m.reverb += (reverbTarget - m.reverb) * 0.002f;
                L[t] += m.wetL[t] * m.reverb * 2.f;
                R[t] += m.wetR[t] * m.reverb * 2.f;
            }
        }
        else
            m.reverb = 0.f;

        // The volume
        const float volumeTarget { float(std::pow(10.0, s.volumeDb / 20.0)) };

        for (int t = 0; t < n; t++)
        {
            m.volume += (volumeTarget - m.volume) * 0.002f;
            L[t] *= m.volume;
            R[t] *= m.volume;
            m.peak[0] = std::max(m.peak[0], std::abs(L[t]));
            m.peak[1] = std::max(m.peak[1], std::abs(R[t]));
        }
    }

    for (int c = 0; c < 2; c++)
    {
        float have { outPeak[c].load(std::memory_order_relaxed) };

        while (have < m.peak[c] && !outPeak[c].compare_exchange_weak(have, m.peak[c], std::memory_order_relaxed))
        {
        }

        m.peak[c] = 0.f;
    }

    // The share of real time it took
    const double seconds { std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() };
    const double share { seconds / (double(frames) / m.rate) };
    m.loadAverage += (share - m.loadAverage) * std::min(1.0, double(frames) / (0.5 * m.rate));
    load.store(float(m.loadAverage), std::memory_order_relaxed);
}

}
