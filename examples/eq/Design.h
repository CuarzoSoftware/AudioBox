/*
 * AudioBox EQ: filter design.
 *
 * Every band is described as a cascade of analog sections (first or second order, the prototype),
 * which is what the user sees and what the linear phase filter is made from. Each section is turned
 * into a digital biquad that matches the analog magnitude response without cramping near Nyquist:
 * poles from impulse invariance and numerators fitted to the analog response, after Martin Vicanek,
 * "Matched Second Order Digital Filters" (2016), https://www.vicanek.de/articles/BiquadFits.pdf
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <complex>
#include <cstdint>

namespace EQ
{

using Complex = std::complex<double>;

enum class Shape : int { Bell, LowShelf, LowCut, HighShelf, HighCut, Notch, BandPass, TiltShelf, FlatTilt, AllPass, Count };
enum class Placement : int { Stereo, Left, Right, Mid, Side, Count };

constexpr int MaxBands { 24 };
constexpr double MinFreq { 10.0 }, MaxFreq { 30000.0 };
constexpr double MinQ { 0.025 }, MaxQ { 40.0 };
constexpr double MaxGain { 30.0 };

/// Slopes in dB/octave, the index is what's saved. 0 is a brickwall (cuts only, in Linear Phase).
constexpr int SlopeCount { 10 };
constexpr int Slopes[SlopeCount] { 6, 12, 18, 24, 30, 36, 48, 72, 96, 0 };
constexpr int BrickwallSlope { 9 };

const char *ShapeName(Shape shape) noexcept;
const char *PlacementName(Placement placement) noexcept;
bool HasGain(Shape shape) noexcept; ///< Bell, shelves and tilts
bool HasSlope(Shape shape) noexcept;
bool SlopeAllowed(Shape shape, int slope) noexcept;
int DefaultSlope(Shape shape) noexcept;

/// A band as the user set it.
struct Band
{
    bool used { false }, enabled { true };
    Shape shape { Shape::Bell };
    int slope { 1 };        ///< Index into Slopes
    double freq { 1000.0 }; ///< Hz
    double gain { 0.0 };    ///< dB (before the gain scale)
    double q { 1.0 };
    Placement placement { Placement::Stereo };

    bool active() const noexcept { return used && enabled; }
    bool midSide() const noexcept { return placement == Placement::Mid || placement == Placement::Side; }

    /// Whether lane 0 (L or M) and lane 1 (R or S) are filtered.
    bool lane(int index) const noexcept;
};

/**
 * An analog section: (n2 s² + n1 s + n0) / (s² + d1 s + d0) for the second order ones,
 * (n1 s + n0) / (s + d0) for the first order ones. Frequencies in radians per second, or per sample
 * once normalized.
 */
struct Section
{
    enum Kind : uint8_t { Lowpass2, Highpass2, Bandpass2, Peak, Notch, Allpass2, Generic2, Lowpass1, Highpass1, Allpass1, Generic1 };
    Kind kind;
    double n0, n1, n2, d0, d1;

    bool firstOrder() const noexcept { return kind >= Lowpass1; }
    Complex response(double w) const noexcept; ///< At s = jw
    Section normalized(double sampleRate) const noexcept;
};

constexpr int MaxSections { 16 };

/**
 * The analog sections of @p band (none when it's off). @p gainScale multiplies the gains (1 = 100%).
 * A brickwall cut gets 96 dB/octave sections: Linear Phase uses Brickwall() instead.
 */
int Sections(const Band &band, double gainScale, Section out[MaxSections]) noexcept;

/// Whether the band is a brickwall cut (only Linear Phase makes it one).
bool Brickwall(const Band &band) noexcept;

/// A digital biquad: (b0 + b1 z⁻¹ + b2 z⁻²) / (1 + a1 z⁻¹ + a2 z⁻²).
struct Biquad
{
    double b0 { 1.0 }, b1 { 0.0 }, b2 { 0.0 }, a1 { 0.0 }, a2 { 0.0 };
    Complex response(double w) const noexcept; ///< At z = e^jw
};

/// The digital counterpart of a section normalized to radians per sample (see Section::normalized()).
Biquad Match(const Section &section) noexcept;

constexpr int MaxBiquads { 12 };

/// The biquads of a band at @p sampleRate (first order sections are paired). Returns how many.
int Biquads(const Band &band, double gainScale, double sampleRate, Biquad out[MaxBiquads]) noexcept;

/// The band's analog response at @p freq Hz (an ideal step for a brickwall cut when @p brickwall).
Complex AnalogResponse(const Band &band, double gainScale, double freq, bool brickwall) noexcept;

}
