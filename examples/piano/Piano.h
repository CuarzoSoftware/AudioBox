/*
 * AudioBox Piano: the processing, a piano made of physics, no samples.
 *
 * The whole instrument plays at once: 88 keys, each with its strings, hammer and damper, on one
 * soundboard. After Bank, Zambon and Fontana ("A Modal-Based Real-Time Piano Synthesizer", 2010) and
 * the coupled-mode description of Modartt's patent (US 7,915,515):
 *
 *  - Strings as modes: every partial of a key (n·f0·√(1 + B·n²), inharmonic) is a decaying complex
 *    phasor. The one, two or three strings of a key are coupled through the bridge (Weinreich): each
 *    partial's coupled system is solved for its eigenmodes, so the beating and the two-stage decay
 *    (the prompt sound, then the aftersound) come out of the physics, and so does una corda. A
 *    second polarization, weakly coupled, adds to the aftersound.
 *  - The hammer: a felt mass (F = K·u^p) against the strings' real motion at the strike point,
 *    four steps per sample while it touches them: how loud, how bright and how long it touches
 *    follow from the velocity, and a key struck again hits a moving string.
 *  - Longitudinal vibrations: the tension's variation (the squared sum of the transverse partials)
 *    and the longitudinal modes it drives, the "phantom" partials and the bass's metallic attack.
 *  - Dampers per partial: a damper can't stop a partial with a node where it touches (damper
 *    position), the sustain pedal lifts them gradually (half pedaling), the sostenuto holds the
 *    ones down when it went down, the top keys have none.
 *  - Sympathetic resonance: every undamped string is excited by the bridge, the duplex scale's
 *    short segments too.
 *  - The soundboard: the bridge's force through a modal soundboard (two bridges, stereo), the
 *    hammer's knock through the action into it too, then the room (AudioBox Verb).
 *
 * The strings' tuning (stretch), inharmonicity, decay times (prompt and aftersound, per frequency)
 * and timbre were measured from the University of Iowa's recordings of a grand piano, every key at
 * pp, mf and ff (Calibration.h, made by the scripts in calibration/).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace Piano
{

constexpr int FirstKey { 21 }, LastKey { 108 }, Keys { LastKey - FirstKey + 1 };

/* ------------------------------------------- Parameters ------------------------------------------ */

namespace Param
{
    enum : int
    {
        // Performance
        Volume, Dynamics, Touch,
        // Tuning
        Tune, Stretch, Temperament, UnisonWidth, Condition,
        // Hammers
        Hardness, HardnessVelocity, StrikePoint, HammerNoise, Brightness, SoftLevel, Felt,
        // Design
        Model, Sustain, DirectSound, Aftersound, Inharmonicity, Sympathetic, Duplex, Longitudinal, BoardSize,
        // Dampers and action
        DamperPosition, DampingTime, LastDamper, ReleaseNoise, PedalNoise, ActionNoise,
        // Microphones and room
        Perspective, Width, Lid, Reverb, Room,
        // Processing
        Quality,
        Count
    };
}

/// The instruments: their scale, soundboard, hammers and case.
enum class Model : int { Grand, Concert, Upright, Fortepiano, Count };
const char *ModelName(int model) noexcept;

enum class Temperament : int { Equal, Werckmeister, Kirnberger, Meantone, Young, Count };
const char *TemperamentName(int temperament) noexcept;

struct ParamInfo
{
    const char *name;
    const char *module;
    double min, max, def;
    bool stepped;
};

const ParamInfo &Info(int index) noexcept;

/// A parameter's value as the interface and the host show it ("440.0 Hz", "Player", "−∞ dB"…).
std::string ValueText(int index, double value);
/// Text to value (what ValueText() writes, or a number).
bool TextValue(int index, const char *text, double &value);

/// A parameter on its knob's 0 … 1 scale, and back.
double Norm(int index, double value) noexcept;
double Value(int index, double norm) noexcept;

/// The parameters, shared by every thread: written by the main thread or the host's events.
class Params
{
public:
    Params() noexcept;
    double get(int index) const noexcept { return m_values[index].load(std::memory_order_relaxed); }
    void set(int index, double value) noexcept; ///< Clamped
    uint32_t generation() const noexcept { return m_generation.load(std::memory_order_acquire); }
private:
    std::atomic<double> m_values[Param::Count];
    std::atomic<uint32_t> m_generation { 1 };
};

/* --------------------------------------------- Presets ------------------------------------------- */

struct Preset
{
    const char *name;
    const char *description;
    /// The parameters it sets (Param, value), the others at their defaults; ends with { -1, 0 }.
    struct Value { int param; double value; } values[24];
};

int PresetCount() noexcept;
const Preset &PresetAt(int index) noexcept;
/// Every parameter of preset @p index (defaults, then the preset's own).
void PresetValues(int index, double *values) noexcept;

/* -------------------------------------------- Engine --------------------------------------------- */

class Engine
{
public:
    explicit Engine(Params &params);
    ~Engine();

    /// Main thread, not processing: allocates, starts the soundboard's builder thread.
    void activate(double sampleRate, int maxFrames);
    void deactivate();
    void reset() noexcept;

    /* Processing thread */
    void process(float *outL, float *outR, int frames) noexcept;
    void noteOn(int key, double velocity) noexcept;          ///< Velocity 0 … 1
    void noteOff(int key, double velocity = 0.5) noexcept;   ///< The key's release velocity
    void controller(int cc, double value) noexcept;          ///< Value 0 … 1 (64, 66, 67; 120, 123: all off)
    void allNotesOff() noexcept;
    void allSoundOff() noexcept;

    /// From the user interface (main thread): played when the processing next runs. Velocity 0: off.
    void uiNote(int key, double velocity) noexcept;
    /// A pedal from the user interface (0: sustain, 1: sostenuto, 2: soft), 0 … 1.
    void uiPedal(int pedal, double value) noexcept;

    /// Offline (tests, calibration): waits until the soundboard the parameters ask for is built.
    void waitForSoundboard() noexcept;

    /* What the user interface shows (written by the processing) */
    std::atomic<float> keyLevel[128] {};  ///< Each key's strings, about their peak (0 … 1)
    std::atomic<bool> keyHeld[128] {};
    std::atomic<float> pedalNow[3] {};    ///< Sustain, sostenuto, soft
    std::atomic<int> keysNow { 0 }, modesNow { 0 };
    std::atomic<float> load { 0.f };      ///< The processing's share of real time (smoothed)
    std::atomic<float> outPeak[2] {};     ///< Linear, since the user interface took them

    struct Impl; ///< The state (Engine.cpp)

private:
    Params &m_params;
    double m_sampleRate { 48000.0 };
    bool m_active { false };
    Impl *m_impl { nullptr };
};

}
