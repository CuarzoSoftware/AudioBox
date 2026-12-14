/*
 * AudioBox Drums: the processing (see Drums.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Drums.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <semaphore.h>
#include <vector>

namespace Drums
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr int Chunk { 64 };               // Frames processed at once
constexpr float Silent { 1e-5f };         // -100 dB: a voice that's done
constexpr double ChokeTime { 0.04 };      // A hand on a cymbal, the hi-hat closing
constexpr double DrumRepeat { 0.15 };     // A drum hit again lets its sound go over this
constexpr double CymbalRepeat { 0.6 };
constexpr double HatRepeat { 0.12 };
constexpr double StealTime { 0.01 };
constexpr double DampenHold { 0.03 };     // Dampen shortens a sound after its attack
constexpr int Candidates { 3 };           // Hits near the loudness asked for, picked from at random
constexpr double Correction { 3.0 };      // dB: at most, toward the loudness asked for
constexpr int PrefetchFrames { 88200 };   // 2 s ahead of every playing hit
constexpr int PrefetchMargin { 44100 };   // Prefetch again when less than this is ahead

#define PIECE_PARAMS(kind, module) \
    { kind " Kick", "Kick", MIN, MAX, DEF, false }, { kind " Snare", "Snare", MIN, MAX, DEF, false }, \
    { kind " Tom 1", "Tom 1", MIN, MAX, DEF, false }, { kind " Tom 2", "Tom 2", MIN, MAX, DEF, false }, \
    { kind " Tom 3", "Tom 3", MIN, MAX, DEF, false }, { kind " Hi-Hat", "Hi-Hat", MIN, MAX, DEF, false }, \
    { kind " Ride", "Ride", MIN, MAX, DEF, false }, { kind " Crash 1", "Crash 1", MIN, MAX, DEF, false }, \
    { kind " Crash 2", "Crash 2", MIN, MAX, DEF, false }

constexpr ParamInfo Infos[Param::Count] {
    { "Volume", "Output", -40.0, 12.0, 0.0, false },
    { "Leak", "Mix", 0.0, 1.0, 0.35, false },
    { "Dynamics", "Touch", 0.0, 1.0, 1.0, false },
    { "Humanize", "Touch", 0.0, 1.0, 0.0, false },
    { "Overheads Width", "Mix", 0.0, 1.5, 1.0, false },
    { "Room Width", "Mix", 0.0, 1.5, 1.0, false },
    { "Kick In", "Mix", -60.0, 12.0, 0.0, false },
    { "Kick Out", "Mix", -60.0, 12.0, -3.0, false },
    { "Snare Top", "Mix", -60.0, 12.0, 0.0, false },
    { "Snare Bottom", "Mix", -60.0, 12.0, -6.0, false },
    { "Toms", "Mix", -60.0, 12.0, 0.0, false },
    { "Hi-Hat Mic", "Mix", -60.0, 12.0, -6.0, false },
    { "Ride Mic", "Mix", -60.0, 12.0, -9.0, false },
    { "Overheads", "Mix", -60.0, 12.0, -3.0, false },
    { "Room", "Mix", -60.0, 12.0, -6.0, false },
#define MIN -24.0
#define MAX 12.0
#define DEF 0.0
    PIECE_PARAMS("Gain", "Gain"),
#undef MIN
#undef MAX
#define MIN -12.0
#define MAX 12.0
    PIECE_PARAMS("Tune", "Tune"),
#undef MIN
#undef MAX
#define MIN 0.0
#define MAX 1.0
    PIECE_PARAMS("Dampen", "Dampen"),
#undef MIN
#undef MAX
#undef DEF
};

double DbToGain(double db) noexcept { return std::pow(10.0, db / 20.0); }

/// A microphone level: its fader's bottom is off.
float MicGain(double db) noexcept { return db <= -59.9 ? 0.f : float(DbToGain(db)); }

/// The gain per sample that falls 60 dB over @p seconds.
float FallFactor(double seconds, double sampleRate) noexcept
{
    return seconds <= 0.0 ? 0.f : float(std::exp(-6.907755278982137 / (seconds * sampleRate)));
}

inline float Hermite(const int16_t *d, int64_t i, float f) noexcept
{
    const float xm1 { float(d[i > 0 ? i - 1 : 0]) }, x0 { float(d[i]) }, x1 { float(d[i + 1]) }, x2 { float(d[i + 2]) };
    const float c { 0.5f * (x1 - xm1) };
    const float v { x0 - x1 };
    const float w { c + v };
    const float a { w + v + 0.5f * (x2 - x0) };
    const float b { w + a };
    return ((a * f - b) * f + c) * f + x0;
}

}

const char *const PortNames[Ports] { "Overheads", "Kick In", "Kick Out", "Snare Top", "Snare Bottom", "Tom 1", "Tom 2", "Tom 3",
                                     "Hi-Hat", "Ride", "Room" };

int PortOfMic(int mic) noexcept
{
    static constexpr int Port[Mic::Count] { 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10 };
    return mic >= 0 && mic < Mic::Count ? Port[mic] : 0;
}

float PanOfMic(int mic) noexcept
{
    switch (mic)
    {
    case Mic::Tom1: return -0.2f;
    case Mic::Tom2: return 0.25f;
    case Mic::Tom3: return 0.6f;
    case Mic::HiHat: return -0.4f;
    case Mic::Ride: return 0.4f;
    case Mic::OHL: case Mic::RoomL: return -1.f;
    case Mic::OHR: case Mic::RoomR: return 1.f;
    default: return 0.f;
    }
}

int LevelOfMic(int mic) noexcept
{
    switch (mic)
    {
    case Mic::OHL: case Mic::OHR: return Param::Overheads;
    case Mic::KickIn: return Param::KickIn;
    case Mic::KickOut: return Param::KickOut;
    case Mic::SnareTop: return Param::SnareTop;
    case Mic::SnareBottom: return Param::SnareBottom;
    case Mic::Tom1: case Mic::Tom2: case Mic::Tom3: return Param::Toms;
    case Mic::HiHat: return Param::HiHatMic;
    case Mic::Ride: return Param::RideMic;
    default: return Param::Room;
    }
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

struct Voice
{
    bool on { false };
    int hit { -1 };
    int piece { 0 };
    int articulation { 0 };
    int64_t length { 0 };      ///< Its longest microphone
    double pos { 0.0 }, rate { 1.0 };
    float gain { 1.f };
    float level { 1.f };
    float fade { 1.f };        ///< Per sample, when fading
    bool fading { false };
    float damp { 1.f };        ///< Per sample after DampenHold (Dampen)
    int hold { 0 };            ///< Frames before Dampen
    uint64_t age { 0 };
};

/// What the streaming thread prefetches: each voice slot's hit and where it is.
struct Slot
{
    std::atomic<int> hit { -1 };
    std::atomic<uint32_t> gen { 0 };
    std::atomic<int64_t> pos { 0 };

    /* The streaming thread's */
    uint32_t servedGen { 0 };
    int64_t fetchedTo { 0 };
};

struct UiEvent
{
    uint8_t key;
    float velocity;
};

struct Engine::Impl
{
    double sampleRate { 48000.0 };
    Voice voices[MaxVoices];
    Slot slots[MaxVoices];
    sem_t wake;
    bool wakeOk { false };
    uint64_t ages { 0 };
    uint32_t random { 0x9E3779B9u };
    int lastHit[Articulations];
    std::atomic<int> lastPlayed[Articulations];

    static constexpr uint32_t UiSize { 512 };
    UiEvent ui[UiSize];
    std::atomic<uint32_t> uiHead { 0 }, uiTail { 0 };

    /* Per block: each piece's gain on each microphone's two sides, as its port has it */
    float micL[Piece::Count][Mic::Count] {}, micR[Piece::Count][Mic::Count] {};
    float env[Chunk] {};
    float volume { 1.f };
    float peaks[Ports] {};

    uint32_t nextRandom() noexcept
    {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        return random;
    }

    double uniform() noexcept { return double(nextRandom()) / 4294967296.0; }
};

/* -------------------------------------------- Engine --------------------------------------------- */

Engine::Engine(Params &params, std::shared_ptr<Kit> kit) :
    m_params(params),
    m_kit(std::move(kit)),
    m_impl(new Impl)
{
    m_impl->wakeOk = sem_init(&m_impl->wake, 0, 0) == 0;

    for (int a = 0; a < Articulations; a++)
    {
        m_impl->lastHit[a] = -1;
        m_impl->lastPlayed[a].store(-1);
    }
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
    (void)maxFrames;
    m_sampleRate = m_impl->sampleRate = sampleRate;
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

    m_active = false;
}

void Engine::reset() noexcept
{
    allSoundOff();
    m_impl->volume = float(DbToGain(m_params.get(Param::Volume) + Trim));
}

int Engine::lastHit(int articulation) const noexcept
{
    return articulation >= 0 && articulation < Articulations ? m_impl->lastPlayed[articulation].load() : -1;
}

void Engine::uiHit(int key, double velocity) noexcept
{
    Impl &m { *m_impl };
    const uint32_t head { m.uiHead.load(std::memory_order_relaxed) };

    if (key < 0 || key > 127 || head - m.uiTail.load(std::memory_order_acquire) >= Impl::UiSize)
        return;

    m.ui[head % Impl::UiSize] = { uint8_t(key), float(velocity) };
    m.uiHead.store(head + 1, std::memory_order_release);
}

/* -------------------------------------------- Voices --------------------------------------------- */

void Engine::allSoundOff() noexcept
{
    for (int i = 0; i < MaxVoices; i++)
    {
        m_impl->voices[i].on = false;
        m_impl->slots[i].hit.store(-1, std::memory_order_relaxed);
    }
}

void Engine::controller(int cc, double) noexcept
{
    if (cc == 120 || cc == 123)
        allSoundOff();
}

void Engine::choke(int key) noexcept
{
    const int a { ArticulationOfKey(key) };

    if (a < 0)
        return;

    const int piece { ArticulationInfo[a].piece };
    const float fade { FallFactor(ChokeTime, m_impl->sampleRate) };

    for (Voice &v : m_impl->voices)
        if (v.on && v.piece == piece)
        {
            v.fading = true;
            v.fade = std::min(v.fade, fade);
        }
}

void Engine::noteOn(int key, double velocity) noexcept
{
    Impl &m { *m_impl };
    const int a { ArticulationOfKey(key) };

    if (a < 0 || !m_kit->ready() || velocity <= 0.0)
        return;

    const std::vector<int> &list { m_kit->byPower(a) };

    if (list.empty())
        return;

    const std::vector<Hit> &hits { m_kit->hits() };
    const Articulation &art { ArticulationInfo[a] };

    // Humanize: a little of the velocity at random
    const double humanize { m_params.get(Param::Humanize) };
    velocity = std::clamp(velocity * (1.0 + humanize * 0.2 * (m.uniform() * 2.0 - 1.0)), 0.01, 1.0);

    // The loudness asked for: Dynamics of the way from the loudest hit to the softest
    const float lo { hits[size_t(list.front())].power }, hi { hits[size_t(list.back())].power };
    const double target { hi - double(hi - lo) * (1.0 - velocity) * m_params.get(Param::Dynamics) };

    // The hits nearest it (never the last one played, when there's a choice)
    size_t nearest { 0 };

    for (size_t i = 1; i < list.size(); i++)
        if (std::abs(hits[size_t(list[i])].power - target) < std::abs(hits[size_t(list[nearest])].power - target))
            nearest = i;

    int choices[Candidates];
    int count { 1 };
    choices[0] = list[nearest];
    size_t from { nearest }, to { nearest + 1 };

    while (count < Candidates && (from > 0 || to < list.size()))
    {
        // Widen toward the nearer side
        const bool left { from > 0 && (to >= list.size()
                          || std::abs(hits[size_t(list[from - 1])].power - target) <= std::abs(hits[size_t(list[to])].power - target)) };
        choices[count++] = left ? list[--from] : list[to++];
    }

    int pick { choices[m.nextRandom() % uint32_t(count)] };

    if (pick == m.lastHit[a] && count > 1)
    {
        int other { 0 };

        for (int i = 0; i < count; i++)
            if (choices[i] != m.lastHit[a])
                choices[other++] = choices[i];

        pick = choices[m.nextRandom() % uint32_t(other)];
    }

    m.lastHit[a] = pick;
    m.lastPlayed[a].store(pick, std::memory_order_relaxed);
    const Hit &hit { hits[size_t(pick)] };
    const double correction { std::clamp(target - double(hit.power), -Correction, Correction) };

    // What it does to the piece's other sounds
    for (Voice &v : m.voices)
    {
        if (!v.on || v.piece != art.piece)
            continue;

        double time;

        if (art.piece == Piece::HiHat)
            time = art.hatClosing && ArticulationInfo[v.articulation].hatOpen ? ChokeTime : HatRepeat;
        else if (art.piece >= Piece::HiHat)
            time = CymbalRepeat;
        else
            time = DrumRepeat;

        v.fading = true;
        v.fade = std::min(v.fade, FallFactor(time, m.sampleRate));
    }

    // A slot: a free one, else the quietest fading, else the oldest
    int slot { -1 };

    for (int i = 0; i < MaxVoices && slot < 0; i++)
        if (!m.voices[i].on)
            slot = i;

    if (slot < 0)
    {
        // The quietest of those fading out, else the oldest
        double best { 1e300 };

        for (int i = 0; i < MaxVoices; i++)
        {
            const Voice &v { m.voices[i] };
            const double rank { v.fading ? double(v.level) : 1e6 - double(m.ages - v.age) };

            if (rank < best)
            {
                best = rank;
                slot = i;
            }
        }
    }

    Voice &v { m.voices[slot] };
    v.on = true;
    v.hit = pick;
    v.piece = art.piece;
    v.articulation = a;
    v.length = 0;

    for (const Track &t : hit.mics)
        v.length = std::max<int64_t>(v.length, t.frames);

    const double tune { m_params.get(Param::Tune + art.piece) };
    v.rate = SourceRate / m.sampleRate * std::pow(2.0, tune / 12.0);
    v.pos = 0.0;
    v.gain = float(DbToGain(m_params.get(Param::Gain + art.piece) + correction));
    v.level = 1.f;
    v.fade = 1.f;
    v.fading = false;
    const double dampen { m_params.get(Param::Dampen + art.piece) };
    v.damp = dampen > 0.001 ? FallFactor(0.08 + 3.0 * (1.0 - dampen) * (1.0 - dampen), m.sampleRate) : 1.f;
    v.hold = int(DampenHold * m.sampleRate);
    v.age = ++m.ages;

    Slot &s { m.slots[slot] };
    s.pos.store(0, std::memory_order_relaxed);
    s.hit.store(pick, std::memory_order_relaxed);
    s.gen.fetch_add(1, std::memory_order_release);

    if (m.wakeOk)
        sem_post(&m.wake);

    // The interface
    float shown { pieceLevel[art.piece].load(std::memory_order_relaxed) };
    pieceLevel[art.piece].store(std::max(shown, float(velocity)), std::memory_order_relaxed);
}

/* -------------------------------------------- Processing ----------------------------------------- */

void Engine::process(float *const *outs, int ports, int frames) noexcept
{
    Impl &m { *m_impl };

    // The interface's hits
    {
        uint32_t tail { m.uiTail.load(std::memory_order_relaxed) };
        const uint32_t head { m.uiHead.load(std::memory_order_acquire) };

        for (; tail != head; tail++)
        {
            const UiEvent &e { m.ui[tail % Impl::UiSize] };

            if (e.velocity > 0.f)
                noteOn(e.key, e.velocity);
            else
                choke(e.key);
        }

        m.uiTail.store(tail, std::memory_order_release);
    }

    // The microphones' gains, as their ports have them
    {
        const double leak { m_params.get(Param::Leak) };
        const float ohWidth { float(m_params.get(Param::OverheadsWidth)) }, roomWidth { float(m_params.get(Param::RoomWidth)) };

        for (int p = 0; p < Piece::Count; p++)
            for (int mic = 0; mic < Mic::Count; mic++)
            {
                float g { MicGain(m_params.get(LevelOfMic(mic))) };

                if (CloseMic(mic) && !OwnMic(p, mic))
                    g *= float(leak);

                float l, r;

                if (!CloseMic(mic))
                {
                    // A stereo pair: each side mostly its own, Width apart
                    const float width { mic == Mic::OHL || mic == Mic::OHR ? ohWidth : roomWidth };
                    const bool left { mic == Mic::OHL || mic == Mic::RoomL };
                    const float own { 0.5f + 0.5f * width }, other { 0.5f - 0.5f * width };
                    l = left ? own : other;
                    r = left ? other : own;
                }
                else
                {
                    const double angle { (double(PanOfMic(mic)) + 1.0) * Pi / 4.0 };
                    l = float(std::cos(angle));
                    r = float(std::sin(angle));
                }

                m.micL[p][mic] = g * l;
                m.micR[p][mic] = g * r;
            }
    }

    const float volume { float(DbToGain(m_params.get(Param::Volume) + Trim)) };
    const float startVolume { m.volume };

    for (int i = 0; i < 2 * ports; i++)
        std::memset(outs[i], 0, sizeof(float) * size_t(frames));

    for (int at = 0; at < frames; at += Chunk)
    {
        float *chunk[Ports * 2];

        for (int i = 0; i < 2 * ports; i++)
            chunk[i] = outs[i] + at;

        block(chunk, ports, std::min(Chunk, frames - at));
    }

    // Volume, glided over the buffer
    int voices { 0 };

    for (const Voice &v : m.voices)
        voices += v.on;

    voicesNow.store(voices, std::memory_order_relaxed);
    float out[2] {};

    for (int p = 0; p < ports; p++)
    {
        float peak { 0.f };

        for (int c = 0; c < 2; c++)
        {
            float *o { outs[p * 2 + c] };

            for (int i = 0; i < frames; i++)
            {
                const float g { startVolume + (volume - startVolume) * float(i + 1) / float(frames) };
                o[i] *= g;
                peak = std::max(peak, std::abs(o[i]));
            }
        }

        if (ports > 1)
        {
            const float shown { portPeak[p].load(std::memory_order_relaxed) };
            portPeak[p].store(std::max(shown, peak), std::memory_order_relaxed);
        }
    }

    // The mix's peak (the ports summed)
    for (int i = 0; i < frames; i++)
        for (int c = 0; c < 2; c++)
        {
            float sum { 0.f };

            for (int p = 0; p < ports; p++)
                sum += outs[p * 2 + c][i];

            out[c] = std::max(out[c], std::abs(sum));
        }

    for (int c = 0; c < 2; c++)
    {
        const float shown { outPeak[c].load(std::memory_order_relaxed) };
        outPeak[c].store(std::max(shown, out[c]), std::memory_order_relaxed);
    }

    m.volume = volume;
}

void Engine::block(float *const *outs, int ports, int n) noexcept
{
    Impl &m { *m_impl };
    const std::vector<Hit> &hits { m_kit->hits() };
    const bool multi { ports > 1 };

    for (int slot = 0; slot < MaxVoices; slot++)
    {
        Voice &v { m.voices[slot] };

        if (!v.on)
            continue;

        if (v.hit < 0 || v.hit >= int(hits.size()))
        {
            v.on = false;
            continue;
        }

        // Its envelope over the chunk
        int frames { 0 };

        for (int i = 0; i < n; i++)
        {
            if (v.pos + v.rate * i >= double(v.length))
                break;

            m.env[i] = v.level * v.gain;

            if (v.fading)
                v.level *= v.fade;

            if (v.hold > 0)
                v.hold--;
            else
                v.level *= v.damp;

            frames = i + 1;
        }

        const Hit &hit { hits[size_t(v.hit)] };

        for (int mic = 0; mic < Mic::Count; mic++)
        {
            const Track &t { hit.mics[mic] };
            const float gl { m.micL[v.piece][mic] }, gr { m.micR[v.piece][mic] };

            if (t.frames <= 0 || (gl == 0.f && gr == 0.f))
                continue;

            // Whether the chunk stays in the head (in memory), else the mapping
            const double end { v.pos + v.rate * frames };
            const int64_t headLength { std::min<int64_t>(t.frames, HeadFrames) };
            const int16_t *data { int64_t(end) + 3 < headLength ? t.head : t.data };
            const int port { multi ? PortOfMic(mic) : 0 };
            float *l { outs[port * 2] }, *r { outs[port * 2 + 1] };
            const float scale { t.scale };
            double pos { v.pos };

            for (int i = 0; i < frames; i++, pos += v.rate)
            {
                const int64_t index { int64_t(pos) };

                if (index >= t.frames)
                    break;

                const float s { Hermite(data, index, float(pos - double(index))) * scale * m.env[i] };
                l[i] += s * gl;
                r[i] += s * gr;
            }
        }

        v.pos += v.rate * frames;
        m.slots[slot].pos.store(int64_t(v.pos), std::memory_order_relaxed);

        if (frames < n || v.pos >= double(v.length) || v.level < Silent)
        {
            v.on = false;
            m.slots[slot].hit.store(-1, std::memory_order_relaxed);
        }
    }
}

/* --------------------------------------------- Streaming ----------------------------------------- */

void Engine::streamer() noexcept
{
    Impl &m { *m_impl };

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

        if (!m_kit->ready())
            continue;

        const std::vector<Hit> &hits { m_kit->hits() };

        // Each playing hit's microphones, ahead of where it is
        for (Slot &s : m.slots)
        {
            const uint32_t gen { s.gen.load(std::memory_order_acquire) };
            const int hit { s.hit.load(std::memory_order_relaxed) };

            if (hit < 0 || hit >= int(hits.size()))
                continue;

            if (gen != s.servedGen)
            {
                s.servedGen = gen;
                s.fetchedTo = HeadFrames - 64; // The head is in memory
            }

            const int64_t pos { s.pos.load(std::memory_order_relaxed) };

            if (s.fetchedTo - pos >= PrefetchMargin)
                continue;

            const int64_t from { std::max(s.fetchedTo, pos) }, to { pos + PrefetchFrames };

            for (const Track &t : hits[size_t(hit)].mics)
                m_kit->prefetch(t, from, to - from);

            s.fetchedTo = to;
        }
    }
}

}
