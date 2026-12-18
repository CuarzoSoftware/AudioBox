/*
 * AudioBox Synth: the processing of ABSynth, a polyphonic synthesizer whose three generators can each
 * be any of twelve engines:
 *
 *  - Analog: band-limited (PolyBLEP/BLAMP) waves morphing from sine to square, hard sync, a sub,
 *    wavefolding and up to 16 unison voices (the JP-8000's supersaw detune and mix curves).
 *  - Wavetable: 16 built-in tables, mipmapped per octave, with phase warps.
 *  - FM: four operators (eight algorithms, feedback), each with its own envelope.
 *  - Harmonic: additive, up to 64 partials shaped by tilt, odd/even, stretch, a formant and decay.
 *  - Organ: tonewheel drawbars (with percussion, click and leakage), pipe ranks or a transistor combo.
 *  - String: plucked and struck strings (extended Karplus-Strong waveguides with dispersion).
 *  - Bowed: violin family (a bowed waveguide with a friction table and the body's resonances).
 *  - Wind: flute, clarinet, saxophone, oboe and brass (reed, jet and lip waveguides).
 *  - Mallet: modal synthesis of bars, bells, membranes, tines and plates.
 *  - Piano: a physical piano (nonlinear felt hammers, two or three unison strings with two
 *    polarizations, dispersion, dampers).
 *  - Electric Piano: tines and reeds with their pickups' nonlinearity.
 *  - Noise: white, pink, brown, crackle and digital, optionally pitched.
 *
 * Then two filters (ladders, a 303-style diode ladder, an MS-20-style filter, state variable, formant,
 * comb), three envelopes, three LFOs, a 16-slot modulation matrix with four macros, and an effects
 * chain: body resonance (a synthetic soundboard or instrument body, convolved), drive, chorus
 * (Juno, ensemble, flanger), phaser, rotary speaker, delay, reverb and EQ.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Synth
{

constexpr int Gens { 3 }, Ops { 4 }, NX { 14 }, Filters { 2 }, Envs { 3 }, Lfos { 3 }, Slots { 16 }, Macros { 4 };
constexpr int MaxVoices { 32 };     ///< Polyphony's limit (more slots exist for fading out stolen voices)
constexpr int MaxUnison { 16 };

enum class GenType : int { Off, Analog, Wavetable, FM, Harmonic, Organ, String, Bowed, Wind, Mallet, Piano, EPiano, Noise, Count };
enum class FilterType : int { Off, Ladder24, Ladder12, Diode, LP12, BP12, HP12, Notch, MS20LP, MS20HP, Formant, CombPlus, CombMinus, Count };
enum class Source : int
{
    Off, Env1, Env2, Env3, Lfo1, Lfo2, Lfo3, Velocity, Key, ModWheel, Aftertouch, PitchBend, Breath, Expression,
    Timbre, Random, Alternate, Macro1, Macro2, Macro3, Macro4, Gate, Count
};

/* ------------------------------------------- Parameters ------------------------------------------ */

namespace GP
{
    /// A generator's parameters (Param::Gen(g, ...)). X0 … X13: what its type makes of them (XInfo()).
    enum : int
    {
        Type, Model, Octave, Semi, Fine, Level, Pan, Unison, Detune, Spread, Route, Velocity, KeyTrack, X0,
        Op0 = X0 + NX, ///< Four operators of OpCount parameters each (FM)
        Count = Op0 + Ops * 8
    };

    enum Op : int { Coarse, OpFine, OpLevel, OpAttack, OpDecay, OpSustain, OpRelease, OpVelocity, OpCount };
}

namespace FP
{
    enum : int { Type, Cutoff, Resonance, Drive, KeyTrack, EnvAmount, Velocity, Morph, Count };
}

namespace EP
{
    enum : int { Attack, Decay, Sustain, Release, AttackCurve, DecayCurve, Velocity, KeyTime, Count };
}

namespace LP
{
    enum : int { Shape, Rate, Sync, Delay, Mode, Phase, Smooth, Count };
}

namespace MP
{
    enum : int { Source, Dest, Amount, Via, Count };
}

namespace Param
{
    constexpr int GenBase { 0 };
    constexpr int FilterBase { GenBase + Gens * GP::Count };
    constexpr int EnvBase { FilterBase + Filters * FP::Count };
    constexpr int LfoBase { EnvBase + Envs * EP::Count };
    constexpr int SlotBase { LfoBase + Lfos * LP::Count };
    constexpr int MacroBase { SlotBase + Slots * MP::Count };
    constexpr int GlobalBase { MacroBase + Macros };

    constexpr int Gen(int g, int p) noexcept { return GenBase + g * GP::Count + p; }
    constexpr int GenX(int g, int x) noexcept { return Gen(g, GP::X0 + x); }
    constexpr int GenOp(int g, int op, int p) noexcept { return Gen(g, GP::Op0 + op * GP::OpCount + p); }
    constexpr int Filter(int f, int p) noexcept { return FilterBase + f * FP::Count + p; }
    constexpr int Env(int e, int p) noexcept { return EnvBase + e * EP::Count + p; }
    constexpr int Lfo(int l, int p) noexcept { return LfoBase + l * LP::Count + p; }
    constexpr int Slot(int s, int p) noexcept { return SlotBase + s * MP::Count + p; }
    constexpr int Macro(int m) noexcept { return MacroBase + m; }

    enum : int
    {
        Volume = GlobalBase, Polyphony, VoiceMode, Glide, GlideMode, BendRange, Analog, Quality, Transpose, FilterRouting, VelocityCurve,

        /* Effects, in the order they run */
        BodyOn, BodyType, BodySize, BodyMix,
        DriveOn, DriveType, DriveAmount, DriveTone, DriveMix,
        ChorusOn, ChorusMode, ChorusRate, ChorusDepth, ChorusMix,
        PhaserOn, PhaserRate, PhaserDepth, PhaserFeedback, PhaserMix,
        RotaryOn, RotarySpeed, RotaryDrive, RotaryBalance, RotaryMix,
        DelayOn, DelayTime, DelaySync, DelayFeedback, DelayPingPong, DelayTone, DelayMix,
        ReverbOn, ReverbSize, ReverbDecay, ReverbDamping, ReverbPredelay, ReverbMix,
        EqOn, EqLow, EqMid, EqMidFreq, EqHigh,
        Count
    };
}

/// How a parameter's value maps to its knob (0 … 1) and to text.
enum class Curve : uint8_t { Linear, Log, Pow2, Pow3, Pow4, Cubic /* bipolar, fine near 0 */ };
enum class Unit : uint8_t { None, Percent, Db, Hz, Seconds, Semis, Cents, Octaves, Enum, Int, Gain, Ratio, Pan, Ms, X };

struct ParamInfo
{
    std::string key;    ///< For saved states and presets: "a.type", "f1.cutoff", "m3.amount"…
    std::string name;   ///< "A Type", "Filter 1 Cutoff"…
    std::string module; ///< "Generator A", "Filter 1"…
    double min { 0.0 }, max { 1.0 }, def { 0.0 };
    Curve curve { Curve::Linear };
    Unit unit { Unit::None };
    bool stepped { false };
    bool modulatable { false };       ///< Can be a matrix destination
    std::vector<std::string> names;   ///< Unit::Enum's
};

const ParamInfo &Info(int index) noexcept;
int ParamByKey(const std::string &key) noexcept; ///< -1 if none

/// What a generator type makes of its X parameters (an empty name: unused).
struct XSpec
{
    const char *name;
    double def;
    /// How 0 … 1 is shown, and what the engine makes of it (XValue()): Linear/Percent/Cents/Semis: lo … hi
    /// linearly; Log/Hz/Ms/Seconds/Times: lo … hi exponentially; Count: rounded; Steps: an index.
    enum Show : uint8_t { Percent, Bipolar, Linear, Semis, Cents, Hz, Ms, MsLinear, Seconds, Times, Count, Steps, Drawbar, Wave, Phase } show;
    double lo { 0.0 }, hi { 1.0 };
    const char *const *steps { nullptr }; ///< Show::Steps' names (nullptr-terminated)
    const char *unit { "" };              ///< Show::Linear's
};

/// What the engine makes of an X value (see XSpec::Show).
double XValue(const XSpec &spec, double v) noexcept;
int XSteps(const XSpec &spec) noexcept;

const XSpec &XInfo(GenType type, int x) noexcept;
const std::vector<std::string> &ModelNames(GenType type);
const char *TypeName(GenType type) noexcept;

/// Matrix destinations: special ones, then every modulatable parameter.
struct Dest
{
    enum Kind : uint8_t { None, Pitch, GenPitch, Amp, Pan, Param };
    Kind kind { None };
    int index { -1 };   ///< GenPitch: the generator; Param: the parameter
    std::string name;
    double range { 1.0 }; ///< Pitch: semitones for an amount of 1
};

const std::vector<Dest> &Dests();
const char *SourceName(Source source) noexcept;

/// The parameters, shared by every thread: written by the main thread or the host's events.
class Params
{
public:
    Params() noexcept;
    double get(int index) const noexcept { return m_values[index].load(std::memory_order_relaxed); }
    void set(int index, double value) noexcept; ///< Clamped (and rounded when stepped)
    void reset() noexcept;                      ///< Every parameter to its default
    GenType genType(int g) const noexcept { return GenType(int(get(Param::Gen(g, GP::Type)))); }

    /// Bumped by every set(): the engine re-reads what's derived from the parameters.
    std::atomic<uint32_t> serial { 0 };

private:
    std::atomic<double> m_values[Param::Count];
};

/// A value as the interface and the host show it ("1.20 kHz", "Saw", "+7 st"…). X values need the type.
std::string ValueText(const Params &params, int index, double value);
bool TextValue(const Params &params, int index, const char *text, double &value);

/// A value on its knob's 0 … 1 scale, and back.
double Norm(int index, double value) noexcept;
double Value(int index, double norm) noexcept;

/// The X parameters' defaults of a generator type (what the interface sets when the type changes).
void ApplyTypeDefaults(Params &params, int gen);

/* --------------------------------------------- Presets ------------------------------------------- */

struct Preset
{
    std::string category, name;
    std::vector<std::pair<int, double>> values; ///< Over the defaults
};

const std::vector<Preset> &Presets();
void ApplyPreset(Params &params, const Preset &preset);

/* -------------------------------------------- Engine --------------------------------------------- */

class Engine
{
public:
    explicit Engine(Params &params);
    ~Engine();

    /* Main thread, not processing */
    void activate(double sampleRate, int maxFrames);
    void deactivate();
    void reset() noexcept;
    double sampleRate() const noexcept { return m_sampleRate; }

    /* Processing thread */
    void process(float *outL, float *outR, int frames) noexcept;
    void noteOn(int key, double velocity, int noteId = -1, int channel = 0) noexcept;
    void noteOff(int key, int noteId = -1, int channel = 0) noexcept;
    void choke(int key, int noteId = -1) noexcept;
    void controller(int cc, double value) noexcept;     ///< 0 … 1
    void pitchBend(double value) noexcept;              ///< -1 … 1
    void channelPressure(double value) noexcept;        ///< 0 … 1
    void polyPressure(int key, double value) noexcept;  ///< 0 … 1
    void noteExpression(int expression, int key, int noteId, double value) noexcept; ///< CLAP_NOTE_EXPRESSION_*
    void allNotesOff() noexcept;
    void allSoundOff() noexcept;
    void setTempo(double bpm) noexcept { m_tempo.store(bpm, std::memory_order_relaxed); }
    void setSongBeats(double beats, bool playing) noexcept;

    /// Notes that ended (CLAP_EVENT_NOTE_END), read by the plug-in after process().
    struct Ended { int key, noteId, channel; };
    static constexpr int MaxEnded { 256 };
    Ended ended[MaxEnded] {};
    int endedCount { 0 };

    /// From the user interface (main thread): played when the processing next runs. Velocity 0: off.
    void uiNote(int key, double velocity) noexcept;
    void uiController(int cc, double value) noexcept;   ///< 0 … 1
    void uiPitchBend(double value) noexcept;            ///< -1 … 1
    void uiAllSoundOff() noexcept;                      ///< A preset changed: what sounds stops

    /* What the user interface shows (written by the processing) */
    std::atomic<float> keyLevel[128] {};
    std::atomic<bool> keyHeld[128] {};
    std::atomic<int> voicesNow { 0 };
    std::atomic<float> outPeak[2] {};
    std::atomic<float> modWheelNow { 0.f }, bendNow { 0.f };
    std::atomic<float> lfoNow[Lfos] {};
    std::atomic<float> envNow[Envs] {};   ///< Of the newest voice
    double tempoNow() const noexcept { return m_tempo.load(std::memory_order_relaxed); }

    /// A ring of the output (mono), for the interface's scope.
    static constexpr int ScopeSize { 4096 };
    float scope[ScopeSize] {};
    std::atomic<uint32_t> scopeWritten { 0 };

    struct Impl;

private:
    Params &m_params;
    double m_sampleRate { 48000.0 };
    std::atomic<double> m_tempo { 120.0 };
    Impl *m_impl { nullptr };
};

}
