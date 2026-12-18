/*
 * AudioBox Sampled Piano: the processing, a sampled grand piano (the Salamander Grand Piano V3, Library.h).
 *
 * Each key plays the sample of its region (sampled in minor thirds, pitched up to a semitone away)
 * and velocity layer (16), with the SFZ's touch: the samples' own dynamics plus Dynamics (amp
 * velocity tracking, 73 % like Salamander's). Around the notes, what a real piano does:
 *
 *  - Dampers: a key's strings ring while it's held, the sustain pedal (CC 64, half pedaling: the
 *    dampers touch the strings gradually) lifts them all, the sostenuto (CC 66) the ones held when it
 *    went down; the top keys (F#6 up) have none. When a damper falls the strings stop over Release.
 *  - The soft pedal (CC 67, una corda): softer, a lower layer.
 *  - Release noises: the key's mechanism (hammer noise, chromatic) when it comes up, the strings'
 *    resonance as their damper falls (three layers), the sustain pedal going down and up.
 *  - Sympathetic resonance: 88 string models, undamped like the real ones, that the piano's sound
 *    excites (held keys, the sustain pedal).
 *  - Repeated notes: the string's previous sound fades as the new one starts (half a second).
 *
 * Then Brightness (a high shelf), Width, the player's or the audience's perspective and Volume.
 *
 * Every note streams from disk past its first HeadFrames: a thread decodes each playing voice's
 * file into its ring ahead of it. When the disk falls behind, the voice waits (an underrun, counted);
 * offline (render()) the processing waits for the disk instead.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Library.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>

namespace Piano
{

constexpr int MaxVoices { 160 };   ///< Voice slots (notes, noises)
constexpr int RingFrames { 32768 }; ///< Each slot's streaming ring
constexpr int Strings { LastKey - FirstKey + 1 };
constexpr double Trim { -10.0 };    ///< dB on everything: the samples are loud (a fortissimo chord peaks near -1 dBFS)

/* ------------------------------------------- Parameters ------------------------------------------ */

namespace Param
{
    enum : int
    {
        Volume, Dynamics, Touch, Tune, Transpose, Tuning, Release, Hammer, StringRes, PedalNoise, Sympathetic,
        Brightness, Width, Perspective, FastAttack, Polyphony, Count
    };
}

struct ParamInfo
{
    char name[48];
    char module[24];
    double min, max, def;
    bool stepped;
};

const ParamInfo &Info(int index) noexcept;

/// The parameters, shared by every thread: written by the main thread or the host's events.
class Params
{
public:
    Params() noexcept;
    double get(int index) const noexcept { return m_values[index].load(std::memory_order_relaxed); }
    void set(int index, double value) noexcept; ///< Clamped
private:
    std::atomic<double> m_values[Param::Count];
};

/* -------------------------------------------- Engine --------------------------------------------- */

class Engine
{
public:
    explicit Engine(Params &params, std::shared_ptr<Library> library = Library::Get());
    ~Engine();

    Library &library() noexcept { return *m_library; }

    /// Main thread, not processing: starts and stops the streaming thread.
    void activate(double sampleRate, int maxFrames);
    void deactivate();
    void reset() noexcept;

    /// Offline rendering: the processing waits for the disk.
    void setOffline(bool offline) noexcept { m_offline.store(offline, std::memory_order_relaxed); }

    /* Processing thread */
    void process(float *outL, float *outR, int frames) noexcept;
    void noteOn(int key, double velocity) noexcept;  ///< Velocity 0 … 1
    void noteOff(int key) noexcept;
    void controller(int cc, double value) noexcept;  ///< Value 0 … 1 (64, 66, 67; 120, 123: all off)
    void allNotesOff() noexcept;
    void allSoundOff() noexcept;

    /// From the user interface (main thread): played when the processing next runs. Velocity 0: off.
    void uiNote(int key, double velocity) noexcept;
    /// A pedal from the user interface (0: sustain, 1: sostenuto, 2: soft).
    void uiPedal(int pedal, double value) noexcept;

    /* What the user interface shows (written by the processing) */
    std::atomic<float> keyLevel[128] {};  ///< Each key's sound, about its peak
    std::atomic<bool> keyHeld[128] {};
    std::atomic<float> pedalNow[3] {};    ///< Sustain, sostenuto, soft
    std::atomic<int> voicesNow { 0 }, streamsNow { 0 };
    std::atomic<uint32_t> underruns { 0 };
    std::atomic<float> outPeak[2] {};     ///< Linear, since the user interface took them

    struct Impl; ///< The state (Piano.cpp)

private:
    void block(float *outL, float *outR, int frames) noexcept;
    void streamer() noexcept;

    Params &m_params;
    std::shared_ptr<Library> m_library;
    double m_sampleRate { 48000.0 };
    bool m_active { false };
    std::atomic<bool> m_offline { false }, m_stop { false };
    std::thread m_thread;
    Impl *m_impl { nullptr };
};

}
