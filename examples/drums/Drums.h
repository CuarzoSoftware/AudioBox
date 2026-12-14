/*
 * AudioBox Drums: the processing, an acoustic drum kit (DRSKit, Kit.h) recorded by 13 microphones.
 *
 * A key plays an articulation of a piece (the kick, the snare's center or its rim, the hi-hat closed
 * or open…). Its velocity picks one of the articulation's hits by loudness (they're sorted by it),
 * among the few nearest the loudness asked for, never the one played last (no machine gun), with a
 * small gain to land on it exactly. Every microphone of the hit plays at once:
 *
 *  - The close microphones: the kick's (in, out), the snare's (top, bottom), each tom's, the hi-hat's
 *    and the ride's. They also hear the other pieces (Leak: how much of that is kept).
 *  - The overheads and the room (stereo pairs, with their width).
 *
 * Like Drum Kit Designer, each piece has its Tune (resampled), Dampen (its sound shortened) and Gain.
 * A piece hit again lets its previous sound go (quickly for the drums, slowly for the cymbals); a
 * closing hi-hat (closed, pedal) chokes an open one. Note chokes and polyphonic aftertouch choke a
 * piece (grabbing a cymbal).
 *
 * Outputs: the stereo mix, or (the multi-output plug-in) each microphone on its own stereo port, each
 * close microphone panned where its piece is: Ports, PortNames. The ports' sum is the stereo mix.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Kit.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>

namespace Drums
{

constexpr int MaxVoices { 64 };
constexpr int Ports { 11 };      ///< The multi-output plug-in's stereo ports
constexpr double Trim { -6.0 };  ///< dB on everything: a hard groove peaks near -3 dBFS

/// The ports' names, in order: Overheads, Kick In, Kick Out, Snare Top, Snare Bottom, Tom 1 … 3, Hi-Hat, Ride, Room.
extern const char *const PortNames[Ports];
/// The port each microphone goes to.
int PortOfMic(int mic) noexcept;
/// Where each close microphone is panned (-1 left … 1 right, the drummer's side).
float PanOfMic(int mic) noexcept;

/* ------------------------------------------- Parameters ------------------------------------------ */

namespace Param
{
    enum : int
    {
        Volume, Leak, Dynamics, Humanize, OverheadsWidth, RoomWidth,
        KickIn, KickOut, SnareTop, SnareBottom, Toms, HiHatMic, RideMic, Overheads, Room, // Microphone levels
        Gain,                                     // A piece's: Gain + Piece::…
        Tune = Gain + Piece::Count,
        Dampen = Tune + Piece::Count,
        Count = Dampen + Piece::Count
    };
}

/// The level parameter of a microphone.
int LevelOfMic(int mic) noexcept;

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
    explicit Engine(Params &params, std::shared_ptr<Kit> kit = Kit::Get());
    ~Engine();

    Kit &kit() noexcept { return *m_kit; }

    /// Main thread, not processing: starts and stops the streaming thread.
    void activate(double sampleRate, int maxFrames);
    void deactivate();
    void reset() noexcept;

    /// Offline rendering (nothing changes: reading the kit may wait for the disk then).
    void setOffline(bool offline) noexcept { m_offline.store(offline, std::memory_order_relaxed); }

    /**
     * Processing thread: @p frames into @p ports stereo outputs (@p outs: left and right of each, 2 ×
     * @p ports pointers). One port: the mix; Ports: each microphone on its own.
     */
    void process(float *const *outs, int ports, int frames) noexcept;
    void noteOn(int key, double velocity) noexcept;   ///< Velocity 0 … 1
    void choke(int key) noexcept;                      ///< The key's piece stops (a hand on the cymbal)
    void controller(int cc, double value) noexcept;    ///< 120, 123: all off
    void allSoundOff() noexcept;

    /// From the user interface (main thread): played when the processing next runs.
    void uiHit(int key, double velocity) noexcept;

    /* What the user interface shows (written by the processing) */
    std::atomic<float> pieceLevel[Piece::Count] {}; ///< Each piece's last hit (velocity), since the interface took it
    std::atomic<int> voicesNow { 0 };
    std::atomic<float> outPeak[2] {};                 ///< Linear, since the user interface took them
    std::atomic<float> portPeak[Ports] {};

    /// The hit the last note of an articulation played (the tests).
    int lastHit(int articulation) const noexcept;

    struct Impl; ///< The state (Drums.cpp)

private:
    void block(float *const *outs, int ports, int frames) noexcept;
    void streamer() noexcept;

    Params &m_params;
    std::shared_ptr<Kit> m_kit;
    double m_sampleRate { 48000.0 };
    bool m_active { false };
    std::atomic<bool> m_offline { false }, m_stop { false };
    std::thread m_thread;
    Impl *m_impl { nullptr };
};

}
