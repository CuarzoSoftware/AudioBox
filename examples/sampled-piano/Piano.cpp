/*
 * AudioBox Sampled Piano: the processing (see Piano.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Piano.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <semaphore.h>
#include <vector>

namespace Piano
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr int Chunk { 256 };              // Frames processed at once
constexpr int FirstUndamped { 89 };       // F#6: no dampers from here up
constexpr double OffTime { 0.5 };         // A repeated note's previous sound fades over this
constexpr double PedalOffTime { 0.1 };
constexpr double StealTime { 0.03 };
constexpr double UndampedRelease { 3.5 }; // The top keys, released without the pedal (the SFZ's)
constexpr float Silent { 1e-5f };         // -100 dB: a voice that's done

constexpr ParamInfo Infos[Param::Count] {
    { "Volume", "Output", -40.0, 12.0, 0.0, false },
    { "Dynamics", "Touch", 0.0, 1.0, 0.73, false },
    { "Touch", "Touch", -1.0, 1.0, 0.0, false },
    { "Tune", "Tuning", 415.0, 466.0, 440.0, false },
    { "Transpose", "Tuning", -12.0, 12.0, 0.0, true },
    { "Tuning", "Tuning", 0.0, 1.0, 0.0, true },
    { "Release", "Dampers", 0.05, 3.0, 0.5, false },
    { "Hammer Noise", "Noises", 0.0, 2.0, 1.0, false },
    { "String Resonance", "Noises", 0.0, 2.0, 1.0, false },
    { "Pedal Noise", "Noises", 0.0, 2.0, 1.0, false },
    { "Sympathetic", "Resonance", 0.0, 1.0, 0.35, false },
    { "Brightness", "Tone", -12.0, 12.0, 0.0, false },
    { "Width", "Stereo", 0.0, 1.5, 1.0, false },
    { "Perspective", "Stereo", 0.0, 1.0, 0.0, true },
    { "Fast Attack", "Touch", 0.0, 1.0, 1.0, true },
    { "Polyphony", "Voices", 16.0, 128.0, 96.0, true },
};

double DbToGain(double db) noexcept { return std::pow(10.0, db / 20.0); }

/// SFZ amp_veltrack: the velocity's square, @p track of the way.
double VelTrack(double track, int velocity) noexcept
{
    const double v { double(velocity) / 127.0 };
    return (1.0 - track) + track * v * v;
}

/// How long a sound decays (to -60 dB) as a per-sample factor.
float DecayFactor(double seconds, double sampleRate) noexcept
{
    return seconds <= 0.0 ? 0.f : float(std::exp(-6.907755278982137 / (seconds * sampleRate)));
}

struct Biquad
{
    double b0 { 1.0 }, b1 { 0.0 }, b2 { 0.0 }, a1 { 0.0 }, a2 { 0.0 };
    double z1[2] {}, z2[2] {};

    void highShelf(double sampleRate, double freq, double db) noexcept
    {
        const double a { std::pow(10.0, db / 40.0) }, w { 2.0 * Pi * freq / sampleRate };
        const double cw { std::cos(w) }, alpha { std::sin(w) / 2.0 * std::sqrt(2.0) };
        const double sa { 2.0 * std::sqrt(a) * alpha };
        const double a0 { (a + 1.0) - (a - 1.0) * cw + sa };
        b0 = a * ((a + 1.0) + (a - 1.0) * cw + sa) / a0;
        b1 = -2.0 * a * ((a - 1.0) + (a + 1.0) * cw) / a0;
        b2 = a * ((a + 1.0) + (a - 1.0) * cw - sa) / a0;
        a1 = 2.0 * ((a - 1.0) - (a + 1.0) * cw) / a0;
        a2 = ((a + 1.0) - (a - 1.0) * cw - sa) / a0;
    }

    float run(int ch, float x) noexcept
    {
        const double y { b0 * x + z1[ch] };
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return float(y);
    }

    void clear() noexcept { z1[0] = z1[1] = z2[0] = z2[1] = 0.0; }
};

}

/* ------------------------------------------- Parameters ------------------------------------------ */

const ParamInfo &Info(int index) noexcept { return Infos[std::clamp(index, 0, Param::Count - 1)]; }

Params::Params() noexcept
{
    for (int i = 0; i < Param::Count; i++)
        m_values[i].store(Infos[i].def, std::memory_order_relaxed);
}

void Params::set(int index, double value) noexcept
{
    if (index < 0 || index >= Param::Count || !std::isfinite(value))
        return;

    const ParamInfo &info { Infos[index] };
    value = std::clamp(value, info.min, info.max);

    if (info.stepped)
        value = std::round(value);

    m_values[index].store(value, std::memory_order_relaxed);
}

/* --------------------------------------------- State --------------------------------------------- */

/// A voice slot's stream: the processing asks (sample, generation), the streaming thread fills the ring.
struct Stream
{
    std::atomic<int> sample { -1 };
    std::atomic<uint32_t> gen { 0 };
    std::atomic<int64_t> consumed { 0 };     ///< The oldest frame the voice still needs
    std::atomic<uint32_t> streamGen { 0 };   ///< The request the ring holds
    std::atomic<int64_t> written { 0 };      ///< Frames up to here are in the ring
    std::unique_ptr<int16_t[]> ring;

    /* The streaming thread's */
    std::unique_ptr<Reader> reader;
    uint32_t servingGen { 0 };
    int servingSample { -1 };
    int64_t decodedTo { 0 };
    bool reading { false };
};

enum class VoiceKind : uint8_t { Note, Hammer, Harm, Pedal };

struct Voice
{
    bool on { false };
    VoiceKind kind { VoiceKind::Note };
    int string { 0 };          ///< The key whose strings sound (after Transpose)
    int key { -1 };            ///< The key played (its damper), -1: none
    int sample { -1 };
    const Sample *s { nullptr };
    double pos { 0.0 }, rate { 1.0 };
    float gain { 1.f };
    float level { 1.f };       ///< Decays when damped, fading
    float attack { 1.f }, attackStep { 1.f };
    float fade { 1.f };        ///< Per sample, when fading (a repeated note, stolen)
    bool fading { false };
    bool damper { true };      ///< Its strings have a damper
    uint32_t gen { 0 };
    uint64_t age { 0 };
};

struct SympatheticString
{
    std::vector<float> line;
    int mask { 0 }, at { 0 };
    float delay { 100.f };
    float feedback { 0.f };
    float lp { 0.f }, lpCoef { 0.7f };
    float pan[2] { 0.7f, 0.7f };
    float energy { 0.f };
    bool idle { true };
};

struct UiEvent
{
    uint8_t type;   // 0 note, 1 pedal
    uint8_t index;
    float value;
};

struct Engine::Impl
{
    double sampleRate { 48000.0 };
    std::vector<Voice> voices;
    std::vector<Stream> streams;
    sem_t wake;
    std::atomic<bool> wakeOk { false };

    /* Keys and pedals */
    bool held[128] {};
    bool sostenuto[128] {};
    int velocity[128] {};
    int stringOf[128] {};
    uint64_t onAt[128] {};
    double sustain { 0.0 }, midiSustain { 0.0 }, uiSustain { 0.0 };
    bool sustainDown { false };
    bool sostenutoOn { false }, midiSostenuto { false }, uiSostenuto { false };
    bool soft { false }, midiSoft { false }, uiSoft { false };
    uint64_t now { 0 };
    uint64_t ages { 0 };
    uint32_t random { 0x9E3779B9u };

    /* The UI's notes and pedals */
    static constexpr uint32_t UiSize { 512 };
    UiEvent ui[UiSize];
    std::atomic<uint32_t> uiHead { 0 }, uiTail { 0 };

    /* Sympathetic resonance */
    SympatheticString strings[Strings];
    double stringTune { 1.0 };

    /* Output */
    Biquad shelf;
    double shelfDb { 1e9 };
    float volume { 1.f };
    std::vector<float> mixL, mixR, excite;
    float keyPeak[128] {};

    uint32_t nextRandom() noexcept
    {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        return random;
    }
};

/* -------------------------------------------- Engine --------------------------------------------- */

Engine::Engine(Params &params, std::shared_ptr<Library> library) :
    m_params(params),
    m_library(std::move(library)),
    m_impl(new Impl)
{
    Impl &m { *m_impl };
    m.voices.resize(MaxVoices);
    m.streams = std::vector<Stream>(MaxVoices);

    for (Stream &s : m.streams)
    {
        s.ring = std::make_unique<int16_t[]>(size_t(RingFrames) * 2);
        std::memset(s.ring.get(), 0, size_t(RingFrames) * 2 * sizeof(int16_t));
    }

    m.wakeOk = sem_init(&m.wake, 0, 0) == 0;
}

Engine::~Engine()
{
    deactivate();

    if (m_impl->wakeOk)
        sem_destroy(&m_impl->wake);

    delete m_impl;
}

void Engine::activate(double sampleRate, int maxFrames)
{
    deactivate();
    Impl &m { *m_impl };
    m_sampleRate = m.sampleRate = sampleRate;
    (void)maxFrames;
    m.mixL.assign(Chunk, 0.f);
    m.mixR.assign(Chunk, 0.f);
    m.excite.assign(Chunk, 0.f);

    // The sympathetic strings' lines: long enough for A0 at this rate (and a lower Tune)
    int size { 1 };

    while (size < int(sampleRate / 25.0) + 8)
        size <<= 1;

    for (int i = 0; i < Strings; i++)
    {
        SympatheticString &st { m.strings[i] };
        st.line.assign(size_t(size), 0.f);
        st.mask = size - 1;
        st.at = 0;
        const double x { double(i) / double(Strings - 1) };
        const double pan { (x * 2.0 - 1.0) * 0.6 };
        st.pan[0] = float(std::cos((pan + 1.0) * Pi / 4.0));
        st.pan[1] = float(std::sin((pan + 1.0) * Pi / 4.0));
        st.lpCoef = float(0.55 + 0.4 * x);
    }

    m.stringTune = 0.0;
    reset();
    m_stop.store(false);
    m_thread = std::thread([this] { streamer(); });
    m_active = true;
}

void Engine::deactivate()
{
    if (!m_active)
        return;

    m_stop.store(true);

    if (m_impl->wakeOk)
        sem_post(&m_impl->wake);

    if (m_thread.joinable())
        m_thread.join();

    for (Stream &s : m_impl->streams)
    {
        if (s.reader)
            s.reader->close();

        s.reading = false;
        s.servingGen = s.gen.load();
        s.servingSample = -1;
    }

    m_active = false;
}

void Engine::reset() noexcept
{
    Impl &m { *m_impl };
    allSoundOff();

    for (SympatheticString &st : m.strings)
    {
        std::fill(st.line.begin(), st.line.end(), 0.f);
        st.lp = st.energy = 0.f;
        st.idle = true;
    }

    m.shelf.clear();
    m.volume = float(DbToGain(m_params.get(Param::Volume) + Trim));
}

void Engine::uiNote(int key, double velocity) noexcept
{
    Impl &m { *m_impl };
    const uint32_t head { m.uiHead.load(std::memory_order_relaxed) };

    if (key < 0 || key > 127 || head - m.uiTail.load(std::memory_order_acquire) >= Impl::UiSize)
        return;

    m.ui[head % Impl::UiSize] = { 0, uint8_t(key), float(velocity) };
    m.uiHead.store(head + 1, std::memory_order_release);
}

void Engine::uiPedal(int pedal, double value) noexcept
{
    Impl &m { *m_impl };
    const uint32_t head { m.uiHead.load(std::memory_order_relaxed) };

    if (pedal < 0 || pedal > 2 || head - m.uiTail.load(std::memory_order_acquire) >= Impl::UiSize)
        return;

    m.ui[head % Impl::UiSize] = { 1, uint8_t(pedal), float(value) };
    m.uiHead.store(head + 1, std::memory_order_release);
}

/* -------------------------------------------- Voices --------------------------------------------- */

namespace
{

/// The slot's stream follows the voice's sample from now on (or stops).
void Request(Stream &stream, Voice &voice, int sample, int64_t from) noexcept
{
    stream.consumed.store(from, std::memory_order_relaxed);
    stream.sample.store(sample, std::memory_order_relaxed);
    voice.gen = stream.gen.load(std::memory_order_relaxed) + 1;
    stream.gen.store(voice.gen, std::memory_order_release);
}

void Stop(Stream &stream, Voice &voice) noexcept
{
    voice.on = false;
    stream.sample.store(-1, std::memory_order_relaxed);
    voice.gen = stream.gen.load(std::memory_order_relaxed) + 1;
    stream.gen.store(voice.gen, std::memory_order_release);
}

float Loudness(const Voice &v) noexcept { return v.gain * v.level * (v.fading ? 0.5f : 1.f); }

}

void Engine::allSoundOff() noexcept
{
    Impl &m { *m_impl };

    for (int i = 0; i < MaxVoices; i++)
        if (m.voices[size_t(i)].on)
            Stop(m.streams[size_t(i)], m.voices[size_t(i)]);

    for (int k = 0; k < 128; k++)
    {
        m.held[k] = m.sostenuto[k] = false;
        m.keyPeak[k] = 0.f;
        keyHeld[k].store(false, std::memory_order_relaxed);
        keyLevel[k].store(0.f, std::memory_order_relaxed);
    }

    m.midiSustain = m.sustain = 0.0;
    m.sustainDown = false;
    m.midiSostenuto = m.sostenutoOn = false;
    m.midiSoft = m.soft = false;
}

void Engine::allNotesOff() noexcept
{
    Impl &m { *m_impl };

    for (int k = 0; k < 128; k++)
        if (m.held[k])
            noteOff(k);
}

namespace
{

struct Starter
{
    Engine::Impl &m;
    Library &lib;
    Params &params;
    double sampleRate;

    double tuneRatio() const noexcept { return params.get(Param::Tune) / 440.0; }

    double rateFor(int string, int region, bool retune) const noexcept
    {
        double semis { double(string - RegionKey(region)) };

        if (retune)
            semis += RetuneCents[region] / 100.0;

        return std::exp2(semis / 12.0) * tuneRatio() * SourceRate / sampleRate;
    }

    /// A free slot (or the quietest one, taken).
    int slot() noexcept
    {
        int best { -1 };
        float quietest { 1e30f };

        for (int i = 0; i < MaxVoices; i++)
        {
            const Voice &v { m.voices[size_t(i)] };

            if (!v.on)
                return i;

            if (Loudness(v) < quietest)
            {
                quietest = Loudness(v);
                best = i;
            }
        }

        Stop(m.streams[size_t(best)], m.voices[size_t(best)]);
        return best;
    }

    Voice &start(VoiceKind kind, int sample, int string, int key, double rate, float gain, double from, double attackSeconds)
    {
        const int i { slot() };
        Voice &v { m.voices[size_t(i)] };
        const Sample &s { lib.samples()[size_t(sample)] };
        v = Voice {};
        v.on = true;
        v.kind = kind;
        v.sample = sample;
        v.s = &s;
        v.string = string;
        v.key = key;
        v.rate = rate;
        v.gain = gain;
        v.pos = from;
        v.damper = string < FirstUndamped;
        v.age = ++m.ages;

        if (attackSeconds > 0.0)
        {
            v.attack = 0.f;
            v.attackStep = float(1.0 / std::max(1.0, attackSeconds * sampleRate));
        }

        Request(m.streams[size_t(i)], v, s.streamed() ? sample : -1, int64_t(from));
        return v;
    }
};

}

void Engine::noteOn(int key, double velocity) noexcept
{
    if (key < 0 || key > 127)
        return;

    if (velocity <= 0.0)
    {
        noteOff(key);
        return;
    }

    Impl &m { *m_impl };

    if (!m_library->ready())
        return;

    const int string { std::clamp(key + int(m_params.get(Param::Transpose)), FirstKey, LastKey) };

    // The touch: a curve on the velocity, then the soft pedal
    const double touch { m_params.get(Param::Touch) };
    double v { std::pow(std::clamp(velocity, 0.0, 1.0), std::exp2(touch * 1.2)) };

    if (m.soft)
        v *= 0.78;

    const int vel { std::clamp(int(std::lrint(v * 127.0)), 1, 127) };
    int layer { 0 };

    while (layer < Layers - 1 && vel > LayerTop[layer])
        layer++;

    const int region { NoteRegion(string) };
    const bool fast { m_params.get(Param::FastAttack) > 0.5 };
    const bool retune { m_params.get(Param::Tuning) > 0.5 };

    // The string's previous sound fades (the SFZ's note polyphony, its off time)
    const float offFade { DecayFactor(OffTime, m_sampleRate) };

    for (Voice &other : m.voices)
        if (other.on && other.kind == VoiceKind::Note && other.string == string && !other.fading)
        {
            other.fading = true;
            other.fade = offFade;
        }

    // Polyphony: the quietest notes give way
    const int limit { int(m_params.get(Param::Polyphony)) };
    int sounding { 0 };

    for (const Voice &other : m.voices)
        sounding += other.on && other.kind == VoiceKind::Note && !other.fading;

    if (sounding >= limit)
    {
        const float stealFade { DecayFactor(StealTime, m_sampleRate) };

        for (int extra = sounding - limit + 1; extra > 0; extra--)
        {
            Voice *quietest { nullptr };

            for (Voice &other : m.voices)
                if (other.on && other.kind == VoiceKind::Note && !other.fading && (!quietest || Loudness(other) < Loudness(*quietest)))
                    quietest = &other;

            if (!quietest)
                break;

            quietest->fading = true;
            quietest->fade = stealFade;
        }
    }

    Starter starter { m, *m_library, m_params, m_sampleRate };
    const float gain { float(VelTrack(m_params.get(Param::Dynamics), vel) * (m.soft ? DbToGain(-2.0) : 1.0)) };
    const double from { fast ? double(AttackOffset[layer][region]) : 0.0 };
    starter.start(VoiceKind::Note, m_library->note(region, layer), string, key, starter.rateFor(string, region, retune), gain, from,
                  fast ? 0.001 : 0.0);

    m.held[key] = true;
    m.velocity[key] = vel;
    m.stringOf[key] = string;
    m.onAt[key] = m.now;
    keyHeld[key].store(true, std::memory_order_relaxed);
}

namespace
{

/// The strings' resonance as a damper falls on them (the SFZ's release layers), the key's velocity.
void StringResonance(Engine::Impl &m, Library &lib, Params &params, double sampleRate, int key)
{
    const double amount { params.get(Param::StringRes) };
    const int string { m.stringOf[key] };

    if (amount <= 0.0 || string >= FirstUndamped || !lib.ready())
        return;

    // Only if the strings still sound
    bool sounding { false };

    for (const Voice &v : m.voices)
        if (v.on && v.kind == VoiceKind::Note && v.string == string && !v.fading && v.level > 0.05f)
            sounding = true;

    if (!sounding)
        return;

    const int vel { m.velocity[key] };
    const int region { NoteRegion(string) };
    const double held { double(m.now - m.onAt[key]) / sampleRate };
    Starter starter { m, lib, params, sampleRate };
    const double rate { starter.rateFor(string, region, params.get(Param::Tuning) > 0.5) };

    auto play = [&](Kind kind, double db, double track, double rtDecay) {
        const double gain { amount * DbToGain(db - rtDecay * held) * VelTrack(track, vel) };

        if (gain > 1e-5)
            starter.start(VoiceKind::Harm, lib.harm(kind, region), string, -1, rate, float(gain), 0.0, 0.0).damper = false;
    };

    if (vel >= 45)
        play(Kind::HarmL, -4.0, region < 6 ? 0.94 : 0.90, region < 3 ? 6.0 : region < 6 ? 7.0 : region < 10 ? 8.0 : 9.0);
    else
        play(Kind::HarmS, 0.0, region < 8 ? 0.95 : 0.90, 7.0);

    play(Kind::HarmV3, 0.0, 0.96, 2.0);
}

}

void Engine::noteOff(int key) noexcept
{
    if (key < 0 || key > 127)
        return;

    Impl &m { *m_impl };

    if (!m.held[key])
        return;

    m.held[key] = false;
    keyHeld[key].store(false, std::memory_order_relaxed);

    if (!m_library->ready())
        return;

    // The key's mechanism as it comes up
    const int string { m.stringOf[key] };
    const double hammer { m_params.get(Param::Hammer) };

    if (hammer > 0.0)
    {
        const double held { double(m.now - m.onAt[key]) / m_sampleRate };
        const double gain { hammer * DbToGain(-37.0 - 2.0 * held) * VelTrack(0.82, m.velocity[key]) };
        Starter starter { m, *m_library, m_params, m_sampleRate };

        if (gain > 1e-5)
            starter.start(VoiceKind::Hammer, m_library->hammer(string), string, -1, starter.tuneRatio() * SourceRate / m_sampleRate, float(gain), 0.0, 0.0)
                .damper = false;
    }

    // Its damper falls unless a pedal holds it
    if (!m.sustainDown && !m.sostenuto[key])
        StringResonance(m, *m_library, m_params, m_sampleRate, key);
}

void Engine::controller(int cc, double value) noexcept
{
    Impl &m { *m_impl };

    switch (cc)
    {
    case 64: m.midiSustain = std::clamp(value, 0.0, 1.0); break;
    case 66: m.midiSostenuto = value >= 0.5; break;
    case 67: m.midiSoft = value >= 0.5; break;
    case 120: allSoundOff(); return;
    case 123: allNotesOff(); return;
    default: return;
    }

    // The pedals: the MIDI's or the interface's, whichever is down more
    const double sustain { std::max(m.midiSustain, m.uiSustain) };
    const bool sostenuto { m.midiSostenuto || m.uiSostenuto };
    m.soft = m.midiSoft || m.uiSoft;
    m.sustain = sustain;

    const double pedalNoise { m_params.get(Param::PedalNoise) };
    const bool ready { m_library->ready() };

    auto pedalSound = [&](bool down) {
        if (pedalNoise <= 0.0 || !ready)
            return;

        // One pedal sound at a time
        const float fade { DecayFactor(PedalOffTime, m_sampleRate) };

        for (Voice &v : m.voices)
            if (v.on && v.kind == VoiceKind::Pedal && !v.fading)
            {
                v.fading = true;
                v.fade = fade;
            }

        Starter starter { m, *m_library, m_params, m_sampleRate };
        const int which { int(m.nextRandom() >> 31) };
        starter.start(VoiceKind::Pedal, m_library->pedal(down, which), 0, -1, SourceRate / m_sampleRate,
                      float(pedalNoise * DbToGain(down ? -20.0 : -19.0)), 0.0, 0.0).damper = false;
    };

    // Sustain: a little hysteresis around the middle
    if (!m.sustainDown && sustain >= 0.55)
    {
        m.sustainDown = true;
        pedalSound(true);
    }
    else if (m.sustainDown && sustain < 0.45)
    {
        m.sustainDown = false;
        pedalSound(false);

        for (int k = 0; k < 128; k++)
            if (!m.held[k] && !m.sostenuto[k] && ready)
                StringResonance(m, *m_library, m_params, m_sampleRate, k);
    }

    // Sostenuto: holds the keys held as it goes down
    if (sostenuto != m.sostenutoOn)
    {
        m.sostenutoOn = sostenuto;

        for (int k = 0; k < 128; k++)
        {
            const bool was { m.sostenuto[k] };
            m.sostenuto[k] = sostenuto && m.held[k];

            if (was && !sostenuto && !m.held[k] && !m.sustainDown && ready)
                StringResonance(m, *m_library, m_params, m_sampleRate, k);
        }
    }

    pedalNow[0].store(float(sustain), std::memory_order_relaxed);
    pedalNow[1].store(sostenuto ? 1.f : 0.f, std::memory_order_relaxed);
    pedalNow[2].store(m.soft ? 1.f : 0.f, std::memory_order_relaxed);
}

/* ------------------------------------------- Processing ------------------------------------------ */

void Engine::process(float *outL, float *outR, int frames) noexcept
{
    Impl &m { *m_impl };

    // The interface's notes and pedals
    {
        uint32_t tail { m.uiTail.load(std::memory_order_relaxed) };
        const uint32_t head { m.uiHead.load(std::memory_order_acquire) };

        for (; tail != head; tail++)
        {
            const UiEvent &e { m.ui[tail % Impl::UiSize] };

            if (e.type == 0)
            {
                if (e.value > 0.f)
                    noteOn(e.index, e.value);
                else
                    noteOff(e.index);
            }
            else
            {
                if (e.index == 0)
                    m.uiSustain = e.value;
                else if (e.index == 1)
                    m.uiSostenuto = e.value >= 0.5f;
                else
                    m.uiSoft = e.value >= 0.5f;

                controller(e.index == 0 ? 64 : e.index == 1 ? 66 : 67,
                           e.index == 0 ? m.midiSustain : e.index == 1 ? (m.midiSostenuto ? 1.0 : 0.0) : (m.midiSoft ? 1.0 : 0.0));
            }
        }

        m.uiTail.store(tail, std::memory_order_release);
    }

    for (int at = 0; at < frames; at += Chunk)
        block(outL + at, outR + at, std::min(Chunk, frames - at));
}

void Engine::block(float *outL, float *outR, int n) noexcept
{
    Impl &m { *m_impl };
    float *mixL { m.mixL.data() }, *mixR { m.mixR.data() }, *excite { m.excite.data() };
    std::fill_n(mixL, n, 0.f);
    std::fill_n(mixR, n, 0.f);
    std::fill_n(excite, n, 0.f);

    const bool ready { m_library->ready() };
    const double sr { m_sampleRate };
    int voices { 0 }, streams { 0 };
    bool wantStream { false };

    for (float &peak : m.keyPeak)
        peak = 0.f;

    /* The dampers: how fast a string stops, from the sustain pedal (half pedaling between) */
    const double release { m_params.get(Param::Release) };
    const double lift { std::clamp((m.sustain - 0.15) / 0.7, 0.0, 1.0) };
    const double damping { (1.0 - lift) * (1.0 - lift) };
    const float dampedFactor { damping < 1e-4 ? 1.f : DecayFactor(release / damping, sr) };
    const float undampedFactor { damping < 1e-4 ? 1.f : DecayFactor(UndampedRelease / damping, sr) };

    if (ready)
    {
        for (int i = 0; i < MaxVoices; i++)
        {
            Voice &v { m.voices[size_t(i)] };

            if (!v.on)
                continue;

            Stream &stream { m.streams[size_t(i)] };
            const Sample &s { *v.s };

            // Lifted: its key or a pedal holds the damper up
            float decay { 1.f };

            if (v.kind == VoiceKind::Note && !(v.key >= 0 && (m.held[v.key] || m.sostenuto[v.key])))
                decay = v.damper ? dampedFactor : undampedFactor;

            if (v.fading)
                decay *= v.fade;

            // What it reads this block, from memory or the ring
            const double end { v.pos + v.rate * double(n - 1) };
            const int64_t last { std::min<int64_t>(int64_t(end) + 2, s.frames - 1) };
            int64_t available { s.headFrames };

            if (s.streamed())
            {
                wantStream = true;
                streams++;

                if (last >= s.headFrames)
                {
                    auto ringReady = [&] {
                        return stream.streamGen.load(std::memory_order_acquire) == v.gen ? stream.written.load(std::memory_order_acquire) : int64_t(0);
                    };

                    available = std::max<int64_t>(ringReady(), s.headFrames);

                    if (available <= last && m_offline.load(std::memory_order_relaxed))
                    {
                        // Rendering offline: wait for the disk
                        const auto until { std::chrono::steady_clock::now() + std::chrono::seconds(5) };

                        while ((available = std::max<int64_t>(ringReady(), s.headFrames)) <= last && std::chrono::steady_clock::now() < until)
                        {
                            sem_post(&m.wake);
                            std::this_thread::sleep_for(std::chrono::microseconds(100));
                        }
                    }

                    if (available <= last)
                    {
                        // The disk is behind: this voice waits
                        underruns.fetch_add(1, std::memory_order_relaxed);
                        voices++;
                        continue;
                    }
                }
            }

            const int16_t *head { s.head.data() };
            const int16_t *ring { stream.ring.get() };
            const float scale { s.scale * v.gain };
            const int64_t headFrames { s.headFrames }, total { s.frames };
            double pos { v.pos };
            const double rate { v.rate };
            float level { v.level }, attack { v.attack };
            const float attackStep { v.attackStep };
            float peak { 0.f };
            const bool note { v.kind == VoiceKind::Note };

            auto frame = [&](int64_t f, int c) -> float {
                if (f < 0 || f >= total)
                    return 0.f;

                return float(f < headFrames ? head[f * 2 + c] : ring[(f % RingFrames) * 2 + c]);
            };

            int k { 0 };

            for (; k < n; k++)
            {
                const int64_t f { int64_t(pos) };

                if (f >= total)
                    break;

                const float t { float(pos - double(f)) };
                float out[2];

                for (int c = 0; c < 2; c++)
                {
                    // 4-point Hermite
                    const float y0 { frame(f - 1, c) }, y1 { frame(f, c) }, y2 { frame(f + 1, c) }, y3 { frame(f + 2, c) };
                    const float c1 { 0.5f * (y2 - y0) };
                    const float c2 { y0 - 2.5f * y1 + 2.f * y2 - 0.5f * y3 };
                    const float c3 { 0.5f * (y3 - y0) + 1.5f * (y1 - y2) };
                    out[c] = ((c3 * t + c2) * t + c1) * t + y1;
                }

                const float g { scale * level * attack };
                mixL[k] += out[0] * g;
                mixR[k] += out[1] * g;

                if (note)
                    excite[k] += (out[0] + out[1]) * g;

                peak = std::max(peak, level * attack);
                pos += rate;
                level *= decay;
                attack = std::min(1.f, attack + attackStep);
            }

            v.pos = pos;
            v.level = level;
            v.attack = attack;
            stream.consumed.store(std::max<int64_t>(int64_t(pos) - 2, 0), std::memory_order_release);

            if (note)
                m.keyPeak[v.string] = std::max(m.keyPeak[v.string], peak * v.gain);

            if (k < n || int64_t(pos) >= total || (level * v.gain < Silent && (decay < 1.f)))
                Stop(stream, v);
            else
                voices++;
        }
    }

    if (wantStream && m.wakeOk)
        sem_post(&m.wake);

    /* Sympathetic resonance: the strings whose dampers are up ring with what the piano plays */
    const double sympathetic { m_params.get(Param::Sympathetic) };
    const double tune { m_params.get(Param::Tune) / 440.0 };

    if (tune != m.stringTune)
    {
        m.stringTune = tune;

        for (int i = 0; i < Strings; i++)
        {
            SympatheticString &st { m.strings[i] };
            const double f { 440.0 * tune * std::exp2(double(FirstKey + i - 69) / 12.0) };
            const double lpDelay { double(1.f - st.lpCoef) / double(st.lpCoef) };
            st.delay = float(std::clamp(sr / f - lpDelay, 2.0, double(st.mask - 4)));
        }
    }

    if (sympathetic > 0.0 && ready)
    {
        const float in { 0.0015f }, outGain { float(sympathetic * 0.5) };
        const int transpose { int(m_params.get(Param::Transpose)) };

        for (int i = 0; i < Strings; i++)
        {
            SympatheticString &st { m.strings[i] };
            const int string { FirstKey + i };

            // Its damper: up when a key that plays it is held (or the sostenuto holds it), or the pedal's
            double up { lift };
            const int key { string - transpose };

            if (key >= 0 && key < 128 && (m.held[key] || m.sostenuto[key]))
                up = 1.0;

            if (string >= FirstUndamped)
                up = 1.0;

            if (up <= 0.0 && st.idle)
                continue;

            const double x { double(i) / double(Strings - 1) };
            const double free { 12.0 * std::pow(0.12, x) }, damped { 0.05 };
            const double t60 { std::exp(std::log(damped) + (std::log(free) - std::log(damped)) * up) };
            st.feedback = float(std::pow(10.0, -3.0 * double(st.delay) / (sr * t60)));
            // Not by its own sound (that's the sample's): by the others'
            const float drive { m.keyPeak[string] > 0.f ? 0.f : in * float(up) };
            float energy { 0.f };
            const float d { st.delay };
            const int di { int(d) };
            const float frac { d - float(di) };

            for (int k = 0; k < n; k++)
            {
                const int a { (st.at - di) & st.mask }, b { (st.at - di - 1) & st.mask };
                const float delayed { st.line[size_t(a)] * (1.f - frac) + st.line[size_t(b)] * frac };
                st.lp += st.lpCoef * (delayed - st.lp);
                const float y { st.lp * st.feedback + excite[k] * drive };
                st.line[size_t(st.at)] = y;
                st.at = (st.at + 1) & st.mask;
                const float o { st.lp * outGain };
                mixL[k] += o * st.pan[0];
                mixR[k] += o * st.pan[1];
                energy = std::max(energy, std::abs(y));
            }

            st.energy = energy;
            st.idle = up <= 0.0 && energy < 1e-7f;

            if (st.idle)
            {
                std::fill(st.line.begin(), st.line.end(), 0.f);
                st.lp = 0.f;
            }
        }
    }
    else if (!m.strings[0].line.empty())
        for (SympatheticString &st : m.strings)
            if (!st.idle)
            {
                std::fill(st.line.begin(), st.line.end(), 0.f);
                st.lp = 0.f;
                st.idle = true;
            }

    /* Tone, stereo, volume */
    const double brightness { m_params.get(Param::Brightness) };

    if (brightness != m.shelfDb)
    {
        m.shelfDb = brightness;
        m.shelf.highShelf(sr, 2500.0, brightness);
    }

    const bool shelf { std::abs(brightness) > 0.01 };
    const float width { float(m_params.get(Param::Width)) };
    const bool audience { m_params.get(Param::Perspective) > 0.5 };
    const float target { float(DbToGain(m_params.get(Param::Volume) + Trim)) };
    const float volumeStep { (target - m.volume) / float(n) };
    float peakL { 0.f }, peakR { 0.f };

    for (int k = 0; k < n; k++)
    {
        float l { mixL[k] }, r { mixR[k] };

        if (shelf)
        {
            l = m.shelf.run(0, l);
            r = m.shelf.run(1, r);
        }

        const float mid { (l + r) * 0.5f }, side { (l - r) * 0.5f * width };
        l = mid + side;
        r = mid - side;

        if (audience)
            std::swap(l, r);

        m.volume += volumeStep;
        l *= m.volume;
        r *= m.volume;
        outL[k] = l;
        outR[k] = r;
        peakL = std::max(peakL, std::abs(l));
        peakR = std::max(peakR, std::abs(r));
    }

    m.volume = target;
    m.now += uint64_t(n);

    /* What the interface shows */
    if (outPeak[0].load(std::memory_order_relaxed) < peakL)
        outPeak[0].store(peakL, std::memory_order_relaxed);

    if (outPeak[1].load(std::memory_order_relaxed) < peakR)
        outPeak[1].store(peakR, std::memory_order_relaxed);

    for (int k = FirstKey; k <= LastKey; k++)
        if (keyLevel[k].load(std::memory_order_relaxed) < m.keyPeak[k])
            keyLevel[k].store(m.keyPeak[k], std::memory_order_relaxed);

    voicesNow.store(voices, std::memory_order_relaxed);
    streamsNow.store(streams, std::memory_order_relaxed);
}

/* ------------------------------------------- Streaming ------------------------------------------- */

void Engine::streamer() noexcept
{
    Impl &m { *m_impl };
    constexpr int Step { 4096 };
    std::vector<int16_t> buffer(size_t(Step) * 2);

    while (!m_stop.load())
    {
        if (m.wakeOk)
        {
            timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += 5'000'000;

            if (until.tv_nsec >= 1'000'000'000)
            {
                until.tv_sec++;
                until.tv_nsec -= 1'000'000'000;
            }

            sem_timedwait(&m.wake, &until);
        }
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(2));

        if (!m_library->ready())
            continue;

        const std::vector<Sample> &samples { m_library->samples() };

        // Rounds until every ring is full (or every voice done)
        for (int round = 0; round < 256 && !m_stop.load(); round++)
        {
            bool more { false };

            for (Stream &s : m.streams)
            {
                const uint32_t gen { s.gen.load(std::memory_order_acquire) };
                const int index { s.sample.load(std::memory_order_acquire) };

                if (gen != s.gen.load(std::memory_order_acquire))
                {
                    more = true;
                    continue;
                }

                if (gen != s.servingGen)
                {
                    s.servingGen = gen;
                    s.servingSample = index;
                    s.reading = false;

                    if (s.reader)
                        s.reader->close();

                    if (index >= 0 && index < int(samples.size()) && samples[size_t(index)].streamed())
                    {
                        const Sample &sample { samples[size_t(index)] };

                        if (!s.reader)
                            s.reader = m_library->reader();

                        s.decodedTo = sample.headFrames;
                        s.reading = s.reader->open(sample, sample.headFrames);

                        if (!s.reading)
                        {
                            // Unreadable: silence to its end
                            std::memset(s.ring.get(), 0, size_t(RingFrames) * 2 * sizeof(int16_t));
                            s.decodedTo = sample.frames;
                        }

                        s.written.store(s.decodedTo, std::memory_order_relaxed);
                        s.streamGen.store(gen, std::memory_order_release);
                    }
                }

                if (!s.reading)
                    continue;

                const Sample &sample { samples[size_t(s.servingSample)] };
                const int64_t limit { std::min(sample.frames, s.consumed.load(std::memory_order_acquire) + RingFrames - 16) };

                if (s.decodedTo >= limit)
                    continue;

                const int want { int(std::min<int64_t>(limit - s.decodedTo, Step)) };
                const int got { s.reader->read(buffer.data(), want) };

                if (got <= 0)
                {
                    // The file ended early: silence after it
                    s.reading = false;
                    s.reader->close();

                    for (int64_t f = s.decodedTo; f < std::min(sample.frames, s.decodedTo + RingFrames); f++)
                        s.ring[size_t(f % RingFrames) * 2] = s.ring[size_t(f % RingFrames) * 2 + 1] = 0;

                    s.written.store(sample.frames, std::memory_order_release);
                    continue;
                }

                for (int f = 0; f < got; f++)
                {
                    const size_t at { size_t((s.decodedTo + f) % RingFrames) * 2 };
                    s.ring[at] = buffer[size_t(f) * 2];
                    s.ring[at + 1] = buffer[size_t(f) * 2 + 1];
                }

                s.decodedTo += got;
                s.written.store(s.decodedTo, std::memory_order_release);
                more |= s.decodedTo < limit;
            }

            if (!more)
                break;
        }
    }
}

}
