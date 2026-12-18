/*
 * AudioBox Piano: each key's physics, designed from the parameters and the measurements.
 *
 * DesignKey() fills a key's strings (Strings: its modes, as complex phasors grouped by partial), its
 * hammer, its longitudinal modes and its sympathetic strings. The processing (Engine.cpp) runs them.
 *
 * A partial's modes, for S strings coupled through the bridge (Weinreich, "Coupled piano strings",
 * 1977): each string alone would ring at d_s = i·ω_s − σ (its own frequency and losses); the bridge
 * adds κ = σ_b + i·ξ (its conductance and reactance) to every pair, M = diag(d) − κ·J. M is complex
 * symmetric and a rank one update of a diagonal: its eigenvalues are the roots of
 * 1 = κ·Σ 1/(d_s − λ), its eigenvectors v_s = 1/(d_s − λ), and VᵀV is diagonal. The hammer's force
 * projects onto them (gains g), they're read back at the bridge (ob) and at the hammer (oh).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Piano.h"

#include <cstdint>

namespace Piano
{

constexpr int MaxPartials { 96 };     ///< A multiple of 8 (the processing's vectors)
constexpr int MaxModes { 4 };         ///< Per partial: up to three strings and the second polarization
constexpr int SymModes { 32 };        ///< A key's sympathetic strings: partials, then the duplex scale's
constexpr int SymDuplex { 28 };       ///< Where the duplex segments start (the last vector)
constexpr int LongModes { 8 };        ///< Longitudinal modes
constexpr int LongPartials { 64 };    ///< Transverse partials that drive them
constexpr int HammerSteps { 4 };      ///< Hammer steps per sample

/// Everything the parameters say, read once a block.
struct Settings
{
    double volumeDb, dynamicsDb, touch;
    double tune, stretch;
    int temperament;
    double unisonWidth, condition;
    double hardness, hardnessVelocity, strikePoint, hammerNoise, brightness, softLevel, felt;
    int model;
    double sustain, directSound, aftersoundDb, inharmonicity, sympathetic, duplex, longitudinal, boardSize;
    double damperPosition, dampingTime;
    int lastDamper;
    double releaseNoise, pedalNoise, actionNoise;
    int perspective;
    double width, lid, reverbDb, room;
    int quality;
};

Settings ReadSettings(const Params &params) noexcept;

/// Whether two settings design the keys alike (Volume, the room… don't).
bool SameDesign(const Settings &a, const Settings &b) noexcept;

/// A key's strings: modes in j-major arrays ([mode within the partial][partial]).
struct alignas(32) Strings
{
    float er[MaxModes][MaxPartials], ei[MaxModes][MaxPartials];   ///< State: the modal coordinates
    float gr[MaxModes][MaxPartials], gi[MaxModes][MaxPartials];   ///< The hammer's force into them (dt in)
    float pr[MaxModes][MaxPartials], pi[MaxModes][MaxPartials];   ///< Pole now (the dampers' losses in)
    float fr[MaxModes][MaxPartials], fi[MaxModes][MaxPartials];   ///< Pole free (no damper)
    float sr[MaxModes][MaxPartials], si[MaxModes][MaxPartials];   ///< Pole at the hammer's step (free)
    float obr[MaxModes][MaxPartials], obi[MaxModes][MaxPartials]; ///< Read at the bridge (N)
    float ohr[MaxModes][MaxPartials], ohi[MaxModes][MaxPartials]; ///< Read at the hammer (m)
    float damp[MaxPartials];          ///< Each partial's damping by the damper, nepers per second
    float physical[MaxPartials];      ///< Bridge output to physical force (undoes the corrections)
    float bbr[MaxModes][MaxPartials], bbi[MaxModes][MaxPartials]; ///< Read at the bridge, before the velocity's correction
    float base[MaxPartials];          ///< The corrections but the velocity's (linear)
    float dynamicDb[3][MaxPartials];  ///< Each partial's correction as recorded at pp, mf and ff (dB)
    float freq[MaxPartials];          ///< Hz
    int partials { 0 };               ///< Designed
    int vectors { 0 };                ///< Running (multiples of 8, partials above decayed)
    int modes { 1 };                  ///< Per partial
};

/// A key's hammer.
struct Hammer
{
    double mass { 0.003 }, K { 4e9 }, p { 2.5 }; ///< kg, N/m^p
    double y { 0.0 }, v { 0.0 };                 ///< Its position (m, toward the strings) and velocity
    double knock { 0.0 };                        ///< The force's share sent to the soundboard
    int steps { 0 };                             ///< Samples since the strike
    bool moving { false };
};

/// A key's longitudinal modes (the tension's variation and what it drives).
struct Longitudinal
{
    int count { 0 };                ///< Modes
    int partials { 0 };             ///< Transverse partials that drive them
    float tension { 0.f };          ///< ES/(4·T0²): the uniform tension from the squared partials
    float drive[2] {};              ///< Odd and even modes' drive (ES·π·k/(4·T0²))
    float pr[LongModes] {}, pi[LongModes] {}; ///< Poles
    float er[LongModes] {}, ei[LongModes] {};
    float gr[LongModes] {}, gi[LongModes] {}; ///< Displacement read (complex) to bridge force
    float stat[LongModes] {};       ///< The static response (subtracted: the dynamic part only)
    float gain { 0.f };             ///< Into the soundboard
};

/// A key's undamped strings as the bridge excites them, and its duplex segments.
struct Sympathy
{
    float er[SymModes] {}, ei[SymModes] {};
    float pr[SymModes] {}, pi[SymModes] {};
    float fr[SymModes] {}, fi[SymModes] {};
    float in[SymModes] {};          ///< Input gain
    float damp[SymModes] {};        ///< The damper (nepers per second), 0 for the duplex segments
    int count { 0 };                ///< Partials (from 0)
    int duplex { 0 };               ///< Duplex segments (from SymDuplex)
};

/// The physical description of a key (what DesignKey() computed, for the tests and the interface).
struct KeyInfo
{
    int strings { 3 };
    double f0 { 0.0 }, B { 0.0 }, length { 0.0 }, tension { 0.0 }, mu { 0.0 }, strike { 0.0 };
    double longitudinalHz { 0.0 };
    double hammerMass { 0.0 }, hammerK { 0.0 }, hammerP { 0.0 };
    double t60Prompt { 0.0 }, t60After { 0.0 };   ///< At the fundamental
};

/// The key's pitch (Hz) with the tuning settings.
double KeyHz(const Settings &s, int key) noexcept;

/// The hammer's speed (m/s) for a velocity (0 … 1).
double HammerSpeed(const Settings &s, double velocity) noexcept;

/// Designs @p key's strings (state cleared only when @p clear), hammer, longitudinal modes and
/// sympathetic strings for the settings, at @p rate. @p soft: the una corda pedal now (0 … 1).
void DesignKey(const Settings &s, int key, double rate, double soft, bool clear,
               Strings &strings, Hammer &hammer, Longitudinal &longitudinal, Sympathy &sympathy, KeyInfo *info = nullptr) noexcept;

/**
 * @brief The partials' levels for a strike at @p velocity (0 … 1): the corrections measured at pp,
 *        mf and ff, interpolated (DesignKey() keeps them; the strike sets them).
 */
void StrikeKey(Strings &strings, double velocity) noexcept;

/// The damper's time at @p key (seconds to -60 dB, at its fundamental).
double DampingSeconds(const Settings &s, int key) noexcept;

}
