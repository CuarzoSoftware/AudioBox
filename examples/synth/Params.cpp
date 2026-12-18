/*
 * AudioBox Synth: the parameters (their table, text, knob curves), the generator types' X controls
 * and the matrix's destinations.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Synth.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <strings.h>

namespace Synth
{

namespace
{

const char *const GenLetters[Gens] { "A", "B", "C" };

const std::vector<std::string> TypeNames {
    "Off", "Analog", "Wavetable", "FM", "Harmonic", "Organ", "String", "Bowed", "Wind", "Mallet", "Piano", "Electric Piano", "Noise"
};

const std::vector<std::string> FilterNames {
    "Off", "Ladder 24", "Ladder 12", "Diode 303", "Low Pass 12", "Band Pass", "High Pass 12", "Notch", "MS-20 Low Pass",
    "MS-20 High Pass", "Formant", "Comb +", "Comb −"
};

const std::vector<std::string> SourceNames {
    "Off", "Env 1", "Env 2", "Env 3", "LFO 1", "LFO 2", "LFO 3", "Velocity", "Key", "Mod Wheel", "Aftertouch", "Pitch Bend",
    "Breath", "Expression", "Timbre", "Random", "Alternate", "Macro 1", "Macro 2", "Macro 3", "Macro 4", "Gate"
};

const std::vector<std::string> SyncNames {
    "Off", "4 bars", "2 bars", "1 bar", "1/2", "1/2 D", "1/2 T", "1/4", "1/4 D", "1/4 T", "1/8", "1/8 D", "1/8 T", "1/16",
    "1/16 D", "1/16 T", "1/32"
};

/* What a generator type makes of its X controls */

const char *const SubShapes[] { "Sine", "Triangle", "Square", nullptr };
const char *const Warps[] { "None", "Bend +", "Bend −", "Sync", "Squeeze", "Mirror", "Quantize", "FM", nullptr };

using S = XSpec;

const std::vector<XSpec> XAnalog {
    { "Shape", 0.5, S::Wave }, { "Pulse Width", 0.5, S::Linear, 5.0, 95.0, nullptr, "%" }, { "Sync", 0.0, S::Semis, 0.0, 48.0 },
    { "Sub", 0.0, S::Percent }, { "Sub Shape", 0.0, S::Steps, 0, 1, SubShapes }, { "Drift", 0.25, S::Percent },
    { "Fold", 0.0, S::Percent }, { "Phase", 0.0, S::Phase }
};

const std::vector<XSpec> XWavetable {
    { "Position", 0.0, S::Percent }, { "Warp", 0.0, S::Steps, 0, 1, Warps }, { "Warp Amount", 0.5, S::Percent },
    { "Sub", 0.0, S::Percent }, { "Drift", 0.2, S::Percent }, { "Phase", 0.0, S::Phase }
};

const std::vector<XSpec> XFM {
    { "Feedback", 0.0, S::Percent }, { "Brightness", 0.5, S::Times, 0.25, 4.0 }, { "Key Scaling", 0.3, S::Percent },
    { "Drift", 0.1, S::Percent }
};

const std::vector<XSpec> XHarmonic {
    { "Brightness", 0.5, S::Bipolar }, { "Odd/Even", 0.5, S::Bipolar }, { "Stretch", 0.0, S::Percent },
    { "Formant", 0.5, S::Hz, 200.0, 5000.0 }, { "Formant Amount", 0.0, S::Percent }, { "Partials", 1.0, S::Count, 1.0, 64.0 },
    { "Partial Decay", 0.0, S::Percent }, { "Shimmer", 0.0, S::Percent }, { "Width", 0.3, S::Percent }
};

const std::vector<XSpec> XOrgan {
    { "16'", 1.0, S::Drawbar }, { "5⅓'", 1.0, S::Drawbar }, { "8'", 1.0, S::Drawbar }, { "4'", 0.0, S::Drawbar },
    { "2⅔'", 0.0, S::Drawbar }, { "2'", 0.0, S::Drawbar }, { "1⅗'", 0.0, S::Drawbar }, { "1⅓'", 0.0, S::Drawbar },
    { "1'", 0.0, S::Drawbar }, { "Perc 2nd", 0.0, S::Percent }, { "Perc 3rd", 0.0, S::Percent },
    { "Perc Decay", 0.3, S::Seconds, 0.1, 2.0 }, { "Click", 0.4, S::Percent }, { "Leakage", 0.25, S::Percent }
};

const std::vector<XSpec> XString {
    { "Hardness", 0.6, S::Percent }, { "Pick Position", 0.27, S::Linear, 2.0, 50.0, nullptr, "%" },
    { "Decay", 0.5, S::Times, 0.1, 10.0 }, { "Damping", 0.5, S::Percent }, { "Stiffness", 0.2, S::Percent },
    { "Pick Noise", 0.3, S::Percent }, { "Mute", 0.5, S::Seconds, 0.02, 2.0 }, { "Pickup", 0.3, S::Percent }
};

const std::vector<XSpec> XBowed {
    { "Pressure", 0.5, S::Percent }, { "Bow Position", 0.35, S::Linear, 9.0, 30.0, nullptr, "%" },
    { "Bow Attack", 0.4, S::Ms, 10.0, 1000.0 }, { "Vibrato", 0.45, S::Cents, 0.0, 50.0 },
    { "Vibrato Rate", 0.55, S::Hz, 3.0, 8.0 }, { "Vibrato Delay", 0.3, S::MsLinear, 0.0, 1000.0 },
    { "Bow Noise", 0.3, S::Percent }, { "Brightness", 0.5, S::Bipolar }, { "Body", 0.8, S::Percent }
};

const std::vector<XSpec> XWind {
    { "Breath", 0.6, S::Percent }, { "Reed", 0.5, S::Percent }, { "Noise", 0.3, S::Percent },
    { "Attack", 0.35, S::Ms, 5.0, 500.0 }, { "Vibrato", 0.3, S::Cents, 0.0, 50.0 }, { "Vibrato Rate", 0.5, S::Hz, 3.0, 8.0 },
    { "Vibrato Delay", 0.35, S::MsLinear, 0.0, 1000.0 }, { "Brightness", 0.5, S::Bipolar }, { "Growl", 0.0, S::Percent }
};

const std::vector<XSpec> XMallet {
    { "Hardness", 0.5, S::Percent }, { "Position", 0.3, S::Percent }, { "Decay", 0.5, S::Times, 0.1, 10.0 },
    { "Damping", 0.5, S::Percent }, { "Inharmonicity", 0.5, S::Bipolar }, { "Tremolo", 0.0, S::Percent },
    { "Tremolo Rate", 0.5, S::Hz, 1.0, 10.0 }, { "Resonator", 0.6, S::Percent }, { "Noise", 0.3, S::Percent }
};

const std::vector<XSpec> XPiano {
    { "Hardness", 0.5, S::Percent }, { "Sustain", 0.5, S::Times, 0.25, 4.0 }, { "Unison Detune", 0.3, S::Cents, 0.0, 4.0 },
    { "Inharmonicity", 0.5, S::Linear, 0.0, 200.0, nullptr, "%" }, { "Damper", 0.45, S::Seconds, 0.05, 1.0 },
    { "Brightness", 0.5, S::Bipolar }, { "Hammer Noise", 0.4, S::Percent }, { "Resonance", 0.4, S::Percent }
};

const std::vector<XSpec> XEPiano {
    { "Hardness", 0.5, S::Percent }, { "Bark", 0.4, S::Percent }, { "Symmetry", 0.5, S::Bipolar },
    { "Decay", 0.5, S::Times, 0.25, 4.0 }, { "Bell", 0.5, S::Percent }, { "Tremolo", 0.0, S::Percent },
    { "Tremolo Rate", 0.5, S::Hz, 2.0, 9.0 }, { "Release Noise", 0.3, S::Percent }
};

const std::vector<XSpec> XNoise {
    { "Color", 0.5, S::Bipolar }, { "Pitched", 0.0, S::Percent }, { "Resonance", 0.5, S::Percent }, { "Width", 0.5, S::Percent }
};

const std::vector<XSpec> XNone {};

const std::vector<XSpec> &XSpecs(GenType type) noexcept
{
    switch (type)
    {
    case GenType::Analog: return XAnalog;
    case GenType::Wavetable: return XWavetable;
    case GenType::FM: return XFM;
    case GenType::Harmonic: return XHarmonic;
    case GenType::Organ: return XOrgan;
    case GenType::String: return XString;
    case GenType::Bowed: return XBowed;
    case GenType::Wind: return XWind;
    case GenType::Mallet: return XMallet;
    case GenType::Piano: return XPiano;
    case GenType::EPiano: return XEPiano;
    case GenType::Noise: return XNoise;
    default: return XNone;
    }
}

const std::vector<std::vector<std::string>> Models {
    {},
    { "Classic", "Vintage", "Supersaw" },
    { "Basic Shapes", "Pulse Width", "Harmonic Sweep", "Formant Vowels", "Sync Sweep", "FM Sweep", "Resonant", "Organ",
      "Digital", "Metallic", "Glass", "Bit Steps", "Spectral Comb", "Saw Phase", "Vocal Choir", "Fold" },
    { "4›3›2›1 Stack", "3+4›2›1", "4›3›1 + 2›1", "Two Stacks", "4›1, 2, 3", "3›2›1 + 4", "4›3 + 2 + 1", "Additive" },
    { "Saw", "Square", "Triangle", "Soft", "Bright", "Hollow" },
    { "Tonewheel", "Tonewheel Vintage", "Pipe", "Transistor" },
    { "Nylon Guitar", "Steel Guitar", "Electric Guitar", "Bass", "Harp", "Harpsichord", "Clavinet", "Sitar", "Banjo", "Koto" },
    { "Violin", "Viola", "Cello", "Double Bass" },
    { "Flute", "Clarinet", "Saxophone", "Oboe", "Trumpet", "Trombone", "French Horn", "Pan Flute" },
    { "Marimba", "Vibraphone", "Xylophone", "Glockenspiel", "Celesta", "Tubular Bells", "Church Bell", "Steel Drum", "Kalimba",
      "Music Box", "Timpani", "Crystal", "Gong", "Wood Block" },
    { "Concert Grand", "Studio Grand", "Upright", "Honky-Tonk", "Felt" },
    { "Tine", "Tine Bright", "Reed", "Reed Mellow" },
    { "White", "Pink", "Brown", "Crackle", "Digital" },
};

/* ------------------------------------------- The table ------------------------------------------- */

struct Table
{
    std::vector<ParamInfo> infos;
    std::map<std::string, int> byKey;

    Table()
    {
        infos.resize(Param::Count);

        auto put = [&](int index, std::string key, std::string name, std::string module, double min, double max, double def,
                       Curve curve, Unit unit, bool modulatable = false, std::vector<std::string> names = {}) {
            ParamInfo &p { infos[size_t(index)] };
            p.key = std::move(key);
            p.name = std::move(name);
            p.module = std::move(module);
            p.min = min;
            p.max = max;
            p.def = def;
            p.curve = curve;
            p.unit = unit;
            p.modulatable = modulatable;
            p.names = std::move(names);
            p.stepped = unit == Unit::Enum || unit == Unit::Int;
        };

        auto enumParam = [&](int index, std::string key, std::string name, std::string module, const std::vector<std::string> &names, int def) {
            put(index, std::move(key), std::move(name), std::move(module), 0, double(names.size() - 1), def, Curve::Linear, Unit::Enum, false, names);
        };

        auto toggle = [&](int index, std::string key, std::string name, std::string module, bool def) {
            enumParam(index, std::move(key), std::move(name), std::move(module), { "Off", "On" }, def ? 1 : 0);
        };

        for (int g = 0; g < Gens; g++)
        {
            const std::string k { std::string(1, char('a' + g)) + "." }, n { std::string(GenLetters[g]) + " " },
                m { std::string("Generator ") + GenLetters[g] };

            enumParam(Param::Gen(g, GP::Type), k + "type", n + "Type", m, TypeNames, g == 0 ? int(GenType::Analog) : 0);
            put(Param::Gen(g, GP::Model), k + "model", n + "Model", m, 0, 15, 0, Curve::Linear, Unit::Int);
            put(Param::Gen(g, GP::Octave), k + "octave", n + "Octave", m, -3, 3, 0, Curve::Linear, Unit::Int);
            put(Param::Gen(g, GP::Semi), k + "semi", n + "Semitones", m, -12, 12, 0, Curve::Linear, Unit::Int);
            put(Param::Gen(g, GP::Fine), k + "fine", n + "Fine", m, -100, 100, 0, Curve::Linear, Unit::Cents, true);
            put(Param::Gen(g, GP::Level), k + "level", n + "Level", m, 0, 1, 0.7, Curve::Pow2, Unit::Gain, true);
            put(Param::Gen(g, GP::Pan), k + "pan", n + "Pan", m, -1, 1, 0, Curve::Linear, Unit::Pan, true);
            put(Param::Gen(g, GP::Unison), k + "unison", n + "Unison", m, 1, MaxUnison, 1, Curve::Linear, Unit::Int);
            put(Param::Gen(g, GP::Detune), k + "detune", n + "Detune", m, 0, 1, 0.25, Curve::Linear, Unit::Percent, true);
            put(Param::Gen(g, GP::Spread), k + "spread", n + "Spread", m, 0, 1, 0.7, Curve::Linear, Unit::Percent, true);
            enumParam(Param::Gen(g, GP::Route), k + "route", n + "Route", m, { "Filter 1", "Filter 2", "Both", "No Filter" }, 0);
            put(Param::Gen(g, GP::Velocity), k + "velocity", n + "Velocity", m, 0, 1, 0.5, Curve::Linear, Unit::Percent);
            put(Param::Gen(g, GP::KeyTrack), k + "keytrack", n + "Key Track", m, 0, 1, 1, Curve::Linear, Unit::Percent);

            for (int x = 0; x < NX; x++)
                put(Param::GenX(g, x), k + "x" + std::to_string(x + 1), n + "Control " + std::to_string(x + 1), m, 0, 1, 0.5,
                    Curve::Linear, Unit::X, true);

            for (int op = 0; op < Ops; op++)
            {
                const std::string ok { k + "op" + std::to_string(op + 1) + "." }, on { n + "Op " + std::to_string(op + 1) + " " };
                put(Param::GenOp(g, op, GP::Coarse), ok + "coarse", on + "Ratio", m, 0, 32, 1, Curve::Linear, Unit::Ratio);
                put(Param::GenOp(g, op, GP::OpFine), ok + "fine", on + "Fine", m, 0, 1, 0, Curve::Linear, Unit::Percent);
                put(Param::GenOp(g, op, GP::OpLevel), ok + "level", on + "Level", m, 0, 1, op == 0 ? 1.0 : 0.0, Curve::Linear, Unit::Percent, true);
                put(Param::GenOp(g, op, GP::OpAttack), ok + "attack", on + "Attack", m, 0, 20, 0, Curve::Pow4, Unit::Seconds);
                put(Param::GenOp(g, op, GP::OpDecay), ok + "decay", on + "Decay", m, 0, 30, 1.5, Curve::Pow4, Unit::Seconds);
                put(Param::GenOp(g, op, GP::OpSustain), ok + "sustain", on + "Sustain", m, 0, 1, 1, Curve::Linear, Unit::Percent);
                put(Param::GenOp(g, op, GP::OpRelease), ok + "release", on + "Release", m, 0, 30, 0.3, Curve::Pow4, Unit::Seconds);
                put(Param::GenOp(g, op, GP::OpVelocity), ok + "velocity", on + "Velocity", m, 0, 1, 0.5, Curve::Linear, Unit::Percent);
            }
        }

        for (int f = 0; f < Filters; f++)
        {
            const std::string k { "f" + std::to_string(f + 1) + "." }, n { "Filter " + std::to_string(f + 1) + " " }, m { "Filter " + std::to_string(f + 1) };
            enumParam(Param::Filter(f, FP::Type), k + "type", n + "Type", m, FilterNames, f == 0 ? int(FilterType::Ladder24) : 0);
            put(Param::Filter(f, FP::Cutoff), k + "cutoff", n + "Cutoff", m, 20, 20000, f == 0 ? 12000 : 1000, Curve::Log, Unit::Hz, true);
            put(Param::Filter(f, FP::Resonance), k + "resonance", n + "Resonance", m, 0, 1, 0, Curve::Linear, Unit::Percent, true);
            put(Param::Filter(f, FP::Drive), k + "drive", n + "Drive", m, 0, 1, 0, Curve::Linear, Unit::Percent, true);
            put(Param::Filter(f, FP::KeyTrack), k + "keytrack", n + "Key Track", m, -1, 2, 0, Curve::Linear, Unit::Percent, true);
            put(Param::Filter(f, FP::EnvAmount), k + "env", n + "Env Amount", m, -8, 8, 0, Curve::Cubic, Unit::Octaves, true);
            put(Param::Filter(f, FP::Velocity), k + "velocity", n + "Velocity", m, 0, 1, 0, Curve::Linear, Unit::Percent, true);
            put(Param::Filter(f, FP::Morph), k + "morph", n + "Morph", m, 0, 1, 0, Curve::Linear, Unit::Percent, true);
        }

        for (int e = 0; e < Envs; e++)
        {
            const std::string k { "e" + std::to_string(e + 1) + "." }, n { "Env " + std::to_string(e + 1) + " " }, m { "Envelope " + std::to_string(e + 1) };
            put(Param::Env(e, EP::Attack), k + "attack", n + "Attack", m, 0, 20, 0.002, Curve::Pow4, Unit::Seconds, true);
            put(Param::Env(e, EP::Decay), k + "decay", n + "Decay", m, 0, 30, e == 0 ? 0.5 : 0.6, Curve::Pow4, Unit::Seconds, true);
            put(Param::Env(e, EP::Sustain), k + "sustain", n + "Sustain", m, 0, 1, e == 0 ? 1.0 : 0.3, Curve::Linear, Unit::Percent, true);
            put(Param::Env(e, EP::Release), k + "release", n + "Release", m, 0, 30, e == 0 ? 0.3 : 0.4, Curve::Pow4, Unit::Seconds, true);
            put(Param::Env(e, EP::AttackCurve), k + "acurve", n + "Attack Curve", m, -1, 1, 0, Curve::Linear, Unit::Percent);
            put(Param::Env(e, EP::DecayCurve), k + "dcurve", n + "Decay Curve", m, -1, 1, 0, Curve::Linear, Unit::Percent);
            put(Param::Env(e, EP::Velocity), k + "velocity", n + "Velocity", m, 0, 1, e == 0 ? 0.6 : 0.0, Curve::Linear, Unit::Percent);
            put(Param::Env(e, EP::KeyTime), k + "keytime", n + "Key → Time", m, -1, 1, 0, Curve::Linear, Unit::Percent);
        }

        for (int l = 0; l < Lfos; l++)
        {
            const std::string k { "l" + std::to_string(l + 1) + "." }, n { "LFO " + std::to_string(l + 1) + " " }, m { "LFO " + std::to_string(l + 1) };
            enumParam(Param::Lfo(l, LP::Shape), k + "shape", n + "Shape", m,
                      { "Sine", "Triangle", "Saw Up", "Saw Down", "Square", "Sample & Hold", "Smooth Random" }, 0);
            put(Param::Lfo(l, LP::Rate), k + "rate", n + "Rate", m, 0.01, 50, l == 0 ? 5.5 : 1.0, Curve::Log, Unit::Hz, true);
            enumParam(Param::Lfo(l, LP::Sync), k + "sync", n + "Sync", m, SyncNames, 0);
            put(Param::Lfo(l, LP::Delay), k + "delay", n + "Delay", m, 0, 5, l == 0 ? 0.3 : 0.0, Curve::Pow2, Unit::Seconds);
            enumParam(Param::Lfo(l, LP::Mode), k + "mode", n + "Mode", m, { "Retrigger", "Free", "Global" }, 0);
            put(Param::Lfo(l, LP::Phase), k + "phase", n + "Phase", m, 0, 1, 0, Curve::Linear, Unit::Percent);
            put(Param::Lfo(l, LP::Smooth), k + "smooth", n + "Smooth", m, 0, 1, 0, Curve::Linear, Unit::Percent);
        }

        // The destinations' names are known once every other parameter is
        for (int mc = 0; mc < Macros; mc++)
            put(Param::Macro(mc), "macro" + std::to_string(mc + 1), "Macro " + std::to_string(mc + 1), "Macros", 0, 1, 0, Curve::Linear, Unit::Percent);

        const std::string g { "Global" }, fx { "Effects" };
        put(Param::Volume, "volume", "Volume", g, -60, 12, -6, Curve::Linear, Unit::Db);
        put(Param::Polyphony, "polyphony", "Polyphony", g, 1, MaxVoices, 16, Curve::Linear, Unit::Int);
        enumParam(Param::VoiceMode, "mode", "Voice Mode", g, { "Poly", "Mono", "Legato" }, 0);
        put(Param::Glide, "glide", "Glide", g, 0, 5, 0, Curve::Pow3, Unit::Seconds);
        enumParam(Param::GlideMode, "glidemode", "Glide Mode", g, { "Constant Time", "Constant Rate" }, 0);
        put(Param::BendRange, "bend", "Bend Range", g, 0, 24, 2, Curve::Linear, Unit::Int);
        put(Param::Analog, "analog", "Analog", g, 0, 1, 0.3, Curve::Linear, Unit::Percent);
        enumParam(Param::Quality, "quality", "Quality", g, { "Standard", "High (2×)" }, 0);
        put(Param::Transpose, "transpose", "Transpose", g, -24, 24, 0, Curve::Linear, Unit::Int);
        enumParam(Param::FilterRouting, "routing", "Filter Routing", g, { "Serial", "Parallel" }, 0);
        put(Param::VelocityCurve, "velcurve", "Velocity Curve", g, -1, 1, 0, Curve::Linear, Unit::Percent);

        toggle(Param::BodyOn, "body.on", "Body", fx, false);
        enumParam(Param::BodyType, "body.type", "Body Type", fx,
                  { "Grand Soundboard", "Upright Soundboard", "Steel Guitar", "Nylon Guitar", "Violin", "Viola", "Cello", "Double Bass",
                    "Harp", "Wooden Box" }, 0);
        put(Param::BodySize, "body.size", "Body Size", fx, 0, 1, 0.5, Curve::Linear, Unit::Percent);
        put(Param::BodyMix, "body.mix", "Body Mix", fx, 0, 1, 0.7, Curve::Linear, Unit::Percent);

        toggle(Param::DriveOn, "drive.on", "Drive", fx, false);
        enumParam(Param::DriveType, "drive.type", "Drive Type", fx, { "Soft", "Tube", "Hard", "Fuzz", "Fold" }, 0);
        put(Param::DriveAmount, "drive.amount", "Drive Amount", fx, 0, 1, 0.3, Curve::Linear, Unit::Percent);
        put(Param::DriveTone, "drive.tone", "Drive Tone", fx, -1, 1, 0, Curve::Linear, Unit::Percent);
        put(Param::DriveMix, "drive.mix", "Drive Mix", fx, 0, 1, 1, Curve::Linear, Unit::Percent);

        toggle(Param::ChorusOn, "chorus.on", "Chorus", fx, false);
        enumParam(Param::ChorusMode, "chorus.mode", "Chorus Mode", fx, { "Juno I", "Juno II", "Juno I+II", "Ensemble", "Chorus", "Flanger" }, 1);
        put(Param::ChorusRate, "chorus.rate", "Chorus Rate", fx, 0.05, 12, 0.863, Curve::Log, Unit::Hz);
        put(Param::ChorusDepth, "chorus.depth", "Chorus Depth", fx, 0, 1, 1, Curve::Linear, Unit::Percent);
        put(Param::ChorusMix, "chorus.mix", "Chorus Mix", fx, 0, 1, 0.5, Curve::Linear, Unit::Percent);

        toggle(Param::PhaserOn, "phaser.on", "Phaser", fx, false);
        put(Param::PhaserRate, "phaser.rate", "Phaser Rate", fx, 0.02, 10, 0.4, Curve::Log, Unit::Hz);
        put(Param::PhaserDepth, "phaser.depth", "Phaser Depth", fx, 0, 1, 0.7, Curve::Linear, Unit::Percent);
        put(Param::PhaserFeedback, "phaser.feedback", "Phaser Feedback", fx, -0.95, 0.95, 0.4, Curve::Linear, Unit::Percent);
        put(Param::PhaserMix, "phaser.mix", "Phaser Mix", fx, 0, 1, 0.5, Curve::Linear, Unit::Percent);

        toggle(Param::RotaryOn, "rotary.on", "Rotary", fx, false);
        enumParam(Param::RotarySpeed, "rotary.speed", "Rotary Speed", fx, { "Slow", "Fast", "Mod Wheel" }, 2);
        put(Param::RotaryDrive, "rotary.drive", "Rotary Drive", fx, 0, 1, 0.2, Curve::Linear, Unit::Percent);
        put(Param::RotaryBalance, "rotary.balance", "Rotary Balance", fx, -1, 1, 0, Curve::Linear, Unit::Percent);
        put(Param::RotaryMix, "rotary.mix", "Rotary Mix", fx, 0, 1, 1, Curve::Linear, Unit::Percent);

        toggle(Param::DelayOn, "delay.on", "Delay", fx, false);
        put(Param::DelayTime, "delay.time", "Delay Time", fx, 1, 2000, 375, Curve::Log, Unit::Ms);
        enumParam(Param::DelaySync, "delay.sync", "Delay Sync", fx, SyncNames, 11);
        put(Param::DelayFeedback, "delay.feedback", "Delay Feedback", fx, 0, 1, 0.35, Curve::Linear, Unit::Percent);
        toggle(Param::DelayPingPong, "delay.pingpong", "Delay Ping-Pong", fx, true);
        put(Param::DelayTone, "delay.tone", "Delay Tone", fx, -1, 1, -0.2, Curve::Linear, Unit::Percent);
        put(Param::DelayMix, "delay.mix", "Delay Mix", fx, 0, 1, 0.25, Curve::Linear, Unit::Percent);

        toggle(Param::ReverbOn, "reverb.on", "Reverb", fx, false);
        put(Param::ReverbSize, "reverb.size", "Reverb Size", fx, 0, 1, 0.6, Curve::Linear, Unit::Percent);
        put(Param::ReverbDecay, "reverb.decay", "Reverb Decay", fx, 0.2, 20, 2.5, Curve::Log, Unit::Seconds);
        put(Param::ReverbDamping, "reverb.damping", "Reverb Damping", fx, 0, 1, 0.4, Curve::Linear, Unit::Percent);
        put(Param::ReverbPredelay, "reverb.predelay", "Reverb Predelay", fx, 0, 250, 20, Curve::Pow2, Unit::Ms);
        put(Param::ReverbMix, "reverb.mix", "Reverb Mix", fx, 0, 1, 0.25, Curve::Linear, Unit::Percent);

        toggle(Param::EqOn, "eq.on", "EQ", fx, false);
        put(Param::EqLow, "eq.low", "EQ Low", fx, -15, 15, 0, Curve::Linear, Unit::Db);
        put(Param::EqMid, "eq.mid", "EQ Mid", fx, -15, 15, 0, Curve::Linear, Unit::Db);
        put(Param::EqMidFreq, "eq.midfreq", "EQ Mid Frequency", fx, 200, 8000, 1200, Curve::Log, Unit::Hz);
        put(Param::EqHigh, "eq.high", "EQ High", fx, -15, 15, 0, Curve::Linear, Unit::Db);

        // The matrix, its destinations named by now
        std::vector<std::string> dests;

        for (const Dest &d : Dests())
            dests.push_back(d.name);

        for (int s = 0; s < Slots; s++)
        {
            const std::string k { "m" + std::to_string(s + 1) + "." }, n { "Mod " + std::to_string(s + 1) + " " }, m { "Matrix" };
            enumParam(Param::Slot(s, MP::Source), k + "source", n + "Source", m, SourceNames, 0);
            enumParam(Param::Slot(s, MP::Dest), k + "dest", n + "Destination", m, dests, 0);
            put(Param::Slot(s, MP::Amount), k + "amount", n + "Amount", m, -1, 1, 0, Curve::Cubic, Unit::Percent);
            enumParam(Param::Slot(s, MP::Via), k + "via", n + "Via", m, SourceNames, 0);
        }

        for (int i = 0; i < Param::Count; i++)
            byKey[infos[size_t(i)].key] = i;
    }
};

const Table &TheTable()
{
    static const Table table;
    return table;
}

/// The destinations: needs the parameters' names, but not their matrix's (built first).
std::vector<Dest> MakeDests()
{
    std::vector<Dest> d;
    d.push_back({ Dest::None, -1, "Off", 1.0 });
    d.push_back({ Dest::Pitch, -1, "Pitch", 24.0 });

    for (int g = 0; g < Gens; g++)
        d.push_back({ Dest::GenPitch, g, std::string(GenLetters[g]) + " Pitch", 24.0 });

    d.push_back({ Dest::Amp, -1, "Volume", 1.0 });
    d.push_back({ Dest::Pan, -1, "Pan", 1.0 });

    // Every modulatable parameter but the matrix's (those of the table are built without it)
    auto name = [](int index) -> std::string {
        // The table can't be used here while it's being built: names made the same way
        if (index < Param::FilterBase)
        {
            const int g { (index - Param::GenBase) / GP::Count }, p { (index - Param::GenBase) % GP::Count };
            const std::string n { std::string(GenLetters[g]) + " " };

            if (p >= GP::X0 && p < GP::Op0)
                return n + "Control " + std::to_string(p - GP::X0 + 1);

            if (p >= GP::Op0)
                return n + "Op " + std::to_string((p - GP::Op0) / GP::OpCount + 1) + " Level";

            switch (p)
            {
            case GP::Fine: return n + "Fine";
            case GP::Level: return n + "Level";
            case GP::Pan: return n + "Pan";
            case GP::Detune: return n + "Detune";
            case GP::Spread: return n + "Spread";
            default: return {};
            }
        }

        if (index < Param::EnvBase)
        {
            const int f { (index - Param::FilterBase) / FP::Count }, p { (index - Param::FilterBase) % FP::Count };
            const char *const names[FP::Count] { "", "Cutoff", "Resonance", "Drive", "Key Track", "Env Amount", "Velocity", "Morph" };
            return "Filter " + std::to_string(f + 1) + " " + names[p];
        }

        if (index < Param::LfoBase)
        {
            const int e { (index - Param::EnvBase) / EP::Count }, p { (index - Param::EnvBase) % EP::Count };
            const char *const names[EP::Count] { "Attack", "Decay", "Sustain", "Release", "", "", "", "" };
            return "Env " + std::to_string(e + 1) + " " + names[p];
        }

        if (index < Param::SlotBase)
            return "LFO " + std::to_string((index - Param::LfoBase) / LP::Count + 1) + " Rate";

        return {};
    };

    auto modulatable = [](int index) {
        if (index < Param::FilterBase)
        {
            const int p { (index - Param::GenBase) % GP::Count };
            return p == GP::Fine || p == GP::Level || p == GP::Pan || p == GP::Detune || p == GP::Spread
                || (p >= GP::X0 && p < GP::Op0) || (p >= GP::Op0 && (p - GP::Op0) % GP::OpCount == GP::OpLevel);
        }

        if (index < Param::EnvBase)
            return (index - Param::FilterBase) % FP::Count != FP::Type;

        if (index < Param::LfoBase)
            return (index - Param::EnvBase) % EP::Count < 4;

        if (index < Param::SlotBase)
            return (index - Param::LfoBase) % LP::Count == LP::Rate;

        return false;
    };

    for (int i = 0; i < Param::SlotBase; i++)
        if (modulatable(i))
            d.push_back({ Dest::Param, i, name(i), 1.0 });

    return d;
}

double Clamp(const ParamInfo &info, double value) noexcept
{
    if (!std::isfinite(value))
        value = info.def;

    value = std::clamp(value, info.min, info.max);
    return info.stepped ? std::round(value) : value;
}

std::string Printf(const char *format, double value)
{
    char text[64];
    std::snprintf(text, sizeof(text), format, value);
    return text;
}

std::string SecondsText(double s)
{
    if (s < 0.0005)
        return "0 ms";

    if (s < 0.01)
        return Printf("%.1f ms", s * 1000.0);

    if (s < 1.0)
        return Printf("%.0f ms", s * 1000.0);

    return Printf(s < 10.0 ? "%.2f s" : "%.1f s", s);
}

std::string HzText(double hz)
{
    if (hz >= 1000.0)
        return Printf(hz >= 10000.0 ? "%.1f kHz" : "%.2f kHz", hz / 1000.0);

    if (hz < 1.0)
        return Printf("%.2f Hz", hz);

    return Printf(hz < 10.0 ? "%.2f Hz" : hz < 100.0 ? "%.1f Hz" : "%.0f Hz", hz);
}

const char *const WaveNames[] { "Sine", "Triangle", "Saw", "Square" };

}

/* ------------------------------------------- Public ---------------------------------------------- */

const ParamInfo &Info(int index) noexcept
{
    return TheTable().infos[size_t(std::clamp(index, 0, Param::Count - 1))];
}

int ParamByKey(const std::string &key) noexcept
{
    const auto &map { TheTable().byKey };
    const auto it { map.find(key) };
    return it == map.end() ? -1 : it->second;
}

const XSpec &XInfo(GenType type, int x) noexcept
{
    static const XSpec unused { "", 0.0, XSpec::Percent };
    const auto &specs { XSpecs(type) };
    return x >= 0 && x < int(specs.size()) ? specs[size_t(x)] : unused;
}

int XSteps(const XSpec &spec) noexcept
{
    int n { 0 };

    if (spec.steps)
        while (spec.steps[n])
            n++;

    return n;
}

double XValue(const XSpec &spec, double v) noexcept
{
    v = std::clamp(v, 0.0, 1.0);

    switch (spec.show)
    {
    case XSpec::Linear:
    case XSpec::Semis:
    case XSpec::Cents:
    case XSpec::MsLinear:
        return spec.lo + v * (spec.hi - spec.lo);
    case XSpec::Hz:
    case XSpec::Ms:
    case XSpec::Seconds:
    case XSpec::Times:
        return spec.lo * std::pow(spec.hi / spec.lo, v);
    case XSpec::Count:
        return std::round(spec.lo + v * (spec.hi - spec.lo));
    case XSpec::Steps:
        return std::round(v * double(std::max(1, XSteps(spec) - 1)));
    case XSpec::Drawbar:
        return std::round(v * 8.0);
    case XSpec::Bipolar:
        return v * 2.0 - 1.0;
    default:
        return v;
    }
}

const std::vector<std::string> &ModelNames(GenType type)
{
    return Models[size_t(std::clamp(int(type), 0, int(GenType::Count) - 1))];
}

const char *TypeName(GenType type) noexcept
{
    return TypeNames[size_t(std::clamp(int(type), 0, int(GenType::Count) - 1))].c_str();
}

const std::vector<Dest> &Dests()
{
    static const std::vector<Dest> dests { MakeDests() };
    return dests;
}

const char *SourceName(Source source) noexcept
{
    return SourceNames[size_t(std::clamp(int(source), 0, int(Source::Count) - 1))].c_str();
}

Params::Params() noexcept
{
    reset();
}

void Params::reset() noexcept
{
    for (int i = 0; i < Param::Count; i++)
        m_values[i].store(Info(i).def, std::memory_order_relaxed);

    for (int g = 0; g < Gens; g++)
        ApplyTypeDefaults(*this, g);

    serial.fetch_add(1, std::memory_order_release);
}

void Params::set(int index, double value) noexcept
{
    if (index < 0 || index >= Param::Count)
        return;

    m_values[index].store(Clamp(Info(index), value), std::memory_order_relaxed);
    serial.fetch_add(1, std::memory_order_release);
}

void ApplyTypeDefaults(Params &params, int gen)
{
    const GenType type { params.genType(gen) };

    for (int x = 0; x < NX; x++)
        params.set(Param::GenX(gen, x), XInfo(type, x).name[0] ? XInfo(type, x).def : 0.5);

    // FM: a sine (operator 1 alone), its modulators ready at ratio 1
    if (type == GenType::FM)
        for (int op = 0; op < Ops; op++)
            for (int p = 0; p < GP::OpCount; p++)
                params.set(Param::GenOp(gen, op, p), Info(Param::GenOp(gen, op, p)).def);

    if (int(params.get(Param::Gen(gen, GP::Model))) >= int(ModelNames(type).size()))
        params.set(Param::Gen(gen, GP::Model), 0);
}

double Norm(int index, double value) noexcept
{
    const ParamInfo &info { Info(index) };
    value = std::clamp(value, info.min, info.max);
    const double lin { info.max > info.min ? (value - info.min) / (info.max - info.min) : 0.0 };

    switch (info.curve)
    {
    case Curve::Log: return std::log(value / info.min) / std::log(info.max / info.min);
    case Curve::Pow2: return std::sqrt(lin);
    case Curve::Pow3: return std::cbrt(lin);
    case Curve::Pow4: return std::sqrt(std::sqrt(lin));
    case Curve::Cubic:
    {
        const double b { lin * 2.0 - 1.0 };
        return (std::cbrt(b) + 1.0) * 0.5;
    }
    default: return lin;
    }
}

double Value(int index, double norm) noexcept
{
    const ParamInfo &info { Info(index) };
    norm = std::clamp(norm, 0.0, 1.0);
    double lin;

    switch (info.curve)
    {
    case Curve::Log: return Clamp(info, info.min * std::pow(info.max / info.min, norm));
    case Curve::Pow2: lin = norm * norm; break;
    case Curve::Pow3: lin = norm * norm * norm; break;
    case Curve::Pow4: lin = norm * norm * norm * norm; break;
    case Curve::Cubic:
    {
        const double b { norm * 2.0 - 1.0 };
        lin = (b * b * b + 1.0) * 0.5;
        break;
    }
    default: lin = norm; break;
    }

    return Clamp(info, info.min + lin * (info.max - info.min));
}

std::string ValueText(const Params &params, int index, double value)
{
    if (index < 0 || index >= Param::Count)
        return {};

    const ParamInfo &info { Info(index) };

    // A generator's model and controls: named by its type
    if (index < Param::FilterBase)
    {
        const int g { index / GP::Count }, p { index % GP::Count };
        const GenType type { params.genType(g) };

        if (p == GP::Model)
        {
            const auto &names { ModelNames(type) };
            const int m { int(std::lrint(value)) };
            return m >= 0 && m < int(names.size()) ? names[size_t(m)] : "—";
        }

        if (p >= GP::X0 && p < GP::Op0)
        {
            const XSpec &x { XInfo(type, p - GP::X0) };

            if (!x.name[0])
                return "—";

            const double v { XValue(x, value) };

            switch (x.show)
            {
            case XSpec::Percent: return Printf("%.0f%%", value * 100.0);
            case XSpec::Bipolar: return std::abs(v) < 0.005 ? "0%" : Printf("%+.0f%%", v * 100.0);
            case XSpec::Linear: return Printf("%.0f", v) + x.unit;
            case XSpec::Semis: return std::abs(v) < 0.05 ? "Off" : Printf("+%.1f st", v);
            case XSpec::Cents: return Printf(x.hi > 10.0 ? "%.0f ct" : "%.1f ct", v);
            case XSpec::Hz: return HzText(v);
            case XSpec::Ms: return SecondsText(v / 1000.0);
            case XSpec::MsLinear: return SecondsText(v / 1000.0);
            case XSpec::Seconds: return SecondsText(v);
            case XSpec::Times: return Printf(v < 1.0 ? "×%.2f" : "×%.1f", v);
            case XSpec::Count: return Printf("%.0f", v);
            case XSpec::Steps: return x.steps[size_t(v)];
            case XSpec::Drawbar: return Printf("%.0f", v);
            case XSpec::Wave:
            {
                const double w { value * 3.0 };
                const int a { std::min(2, int(w)) };
                const double t { w - a };

                if (t < 0.02)
                    return WaveNames[a];

                if (t > 0.98)
                    return WaveNames[a + 1];

                return std::string(WaveNames[a]) + " › " + WaveNames[a + 1] + Printf(" %.0f%%", t * 100.0);
            }
            case XSpec::Phase: return value < 0.005 ? "Free" : Printf("%.0f°", value * 360.0);
            }
        }

        if (p >= GP::Op0 && (p - GP::Op0) % GP::OpCount == GP::Coarse)
        {
            const int c { int(std::lrint(value)) };
            return c == 0 ? "0.5" : Printf("%.0f", c);
        }

        if (p >= GP::Op0 && (p - GP::Op0) % GP::OpCount == GP::OpFine)
            return Printf("+%.0f%%", value * 100.0);
    }

    // The filters' cutoff becomes a shift for formants, a pitch for combs
    switch (info.unit)
    {
    case Unit::Enum:
    {
        const int i { int(std::lrint(value)) };
        return i >= 0 && i < int(info.names.size()) ? info.names[size_t(i)] : "—";
    }
    case Unit::Int:
    {
        const long v { std::lrint(value) };

        if (index == Param::Transpose || (index < Param::FilterBase && (index % GP::Count == GP::Octave || index % GP::Count == GP::Semi)))
            return v == 0 ? "0" : Printf("%+.0f", double(v));

        if (index == Param::BendRange)
            return Printf("±%.0f st", double(v));

        return Printf("%.0f", double(v));
    }
    case Unit::Percent:
        if (info.min < 0.0)
            return std::abs(value) < 0.0005 ? "0%" : Printf(std::abs(value) < 0.1 ? "%+.1f%%" : "%+.0f%%", value * 100.0);
        return Printf("%.0f%%", value * 100.0);
    case Unit::Db: return Printf("%+.1f dB", value);
    case Unit::Hz: return HzText(value);
    case Unit::Seconds: return SecondsText(value);
    case Unit::Ms: return SecondsText(value / 1000.0);
    case Unit::Cents: return std::abs(value) < 0.05 ? "0 ct" : Printf("%+.1f ct", value);
    case Unit::Semis: return Printf("%+.2f st", value);
    case Unit::Octaves: return std::abs(value) < 0.005 ? "0 oct" : Printf("%+.2f oct", value);
    case Unit::Gain: return value < 1e-4 ? "−∞ dB" : Printf("%.1f dB", 20.0 * std::log10(value));
    case Unit::Pan:
        if (std::abs(value) < 0.005)
            return "Center";
        return Printf(value < 0.0 ? "%.0f L" : "%.0f R", std::abs(value) * 100.0);
    case Unit::Ratio:
    {
        const int c { int(std::lrint(value)) };
        return c == 0 ? "0.5" : Printf("%.0f", c);
    }
    default:
        return Printf("%g", value);
    }
}

bool TextValue(const Params &params, int index, const char *text, double &value)
{
    if (index < 0 || index >= Param::Count || !text)
        return false;

    const ParamInfo &info { Info(index) };

    if (info.stepped || info.unit == Unit::X)
    {
        // A name ("Saw", "Filter 2"…)
        const int steps { info.unit == Unit::X ? 101 : int(info.max - info.min) + 1 };

        // The middle of the values with that name (an X's step spans many)
        int first { -1 }, last { -1 };

        for (int i = 0; i < steps; i++)
        {
            const double v { info.unit == Unit::X ? i / 100.0 : info.min + i };

            if (!strcasecmp(ValueText(params, index, v).c_str(), text))
            {
                if (first < 0)
                    first = i;

                last = i;
            }
            else if (first >= 0)
                break;
        }

        if (first >= 0)
        {
            const double i { info.unit == Unit::X && (first > 0 || last < steps - 1) ? 0.5 * (first + last) : double(first) };
            value = info.unit == Unit::X ? i / 100.0 : info.min + i;
            return true;
        }
    }

    if (info.unit == Unit::Pan)
    {
        if (!strcasecmp(text, "Center") || !strcasecmp(text, "C"))
        {
            value = 0.0;
            return true;
        }

        char *end { nullptr };
        const double n { std::strtod(text, &end) };

        if (end != text)
        {
            while (*end == ' ')
                end++;

            value = std::clamp((*end == 'L' || *end == 'l' ? -n : n) / 100.0, -1.0, 1.0);
            return true;
        }
    }

    // Silence: "−∞ dB" (as shown), "-inf"
    if (info.unit == Unit::Gain && (!std::strncmp(text, "−∞", std::strlen("−∞")) || !std::strncmp(text, "-∞", std::strlen("-∞"))
                                    || !strncasecmp(text, "-inf", 4)))
    {
        value = 0.0;
        return true;
    }

    char *end { nullptr };
    double number { std::strtod(text, &end) };

    if (end == text)
        return false;

    while (*end == ' ')
        end++;

    switch (info.unit)
    {
    case Unit::Percent:
    case Unit::X:
        number /= 100.0;
        break;
    case Unit::Hz:
        if (*end == 'k' || *end == 'K')
            number *= 1000.0;
        break;
    case Unit::Seconds:
        if (*end == 'm')
            number /= 1000.0;
        break;
    case Unit::Ms:
        if (*end == 's')
            number *= 1000.0;
        break;
    case Unit::Gain:
        number = std::pow(10.0, number / 20.0);
        break;
    default:
        break;
    }

    value = Clamp(info, number);
    return true;
}

}
