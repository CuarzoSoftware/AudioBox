/*
 * AudioBox EQ: filter design (see Design.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Design.h"

#include <algorithm>
#include <cmath>

namespace EQ
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr double Sqrt1_2 { 0.70710678118654752440 };

double Order(const Band &band) noexcept
{
    const int slope { band.slope >= 0 && band.slope < SlopeCount ? Slopes[band.slope] : 12 };
    return slope == 0 ? 16 : slope / 6;
}

/// Damping of the second order sections of an @p order Butterworth filter, least damped first.
double ButterworthDamping(int order, int pair) noexcept
{
    return std::sin((2 * pair + 1) * Pi / (2.0 * order));
}

Section Second(Section::Kind kind, double n2, double n1, double n0, double d1, double d0) noexcept
{
    return { kind, n0, n1, n2, d0, d1 };
}

Section First(Section::Kind kind, double n1, double n0, double d0) noexcept
{
    return { kind, n0, n1, 0.0, d0, 0.0 };
}

/// Butterworth sections of @p order: highpass or lowpass at @p w. Q resonates the least damped one.
int Butterworth(bool highpass, int order, double w, double q, Section out[], int count) noexcept
{
    for (int pair = 0; pair < order / 2 && count < MaxSections; pair++)
    {
        double zeta { ButterworthDamping(order, pair) };

        if (pair == 0)
            zeta *= Sqrt1_2 / q;

        out[count++] = highpass ? Second(Section::Highpass2, 1.0, 0.0, 0.0, 2.0 * zeta * w, w * w)
                                : Second(Section::Lowpass2, 0.0, 0.0, w * w, 2.0 * zeta * w, w * w);
    }

    if (order % 2 && count < MaxSections)
        out[count++] = highpass ? First(Section::Highpass1, 1.0, 0.0, w) : First(Section::Lowpass1, 0.0, w, w);

    return count;
}

/**
 * A Butterworth low shelf of @p order at @p w with @p gain (linear) at DC: zeros and poles on
 * circles of radius w·g^(±1/2N), so the gain is half way (in dB) at w.
 */
int LowShelf(int order, double w, double gain, double q, Section out[], int count) noexcept
{
    const double root { std::pow(gain, 1.0 / (2.0 * order)) };
    const double wz { w * root }, wp { w / root };

    for (int pair = 0; pair < order / 2 && count < MaxSections; pair++)
    {
        double zeta { ButterworthDamping(order, pair) };

        if (pair == 0)
            zeta *= Sqrt1_2 / q;

        out[count++] = Second(Section::Generic2, 1.0, 2.0 * zeta * wz, wz * wz, 2.0 * zeta * wp, wp * wp);
    }

    if (order % 2 && count < MaxSections)
        out[count++] = First(Section::Generic1, 1.0, wz, wp);

    return count;
}

void Scale(Section &section, double factor) noexcept
{
    section.n0 *= factor;
    section.n1 *= factor;
    section.n2 *= factor;
}

double Sqr(double x) noexcept { return x * x; }

/// The numerator from the squared magnitudes at DC (B0), Nyquist (B1) and B2 (Vicanek's eq. 29).
Biquad Solve(double a1, double a2, double B0, double B1, double B2) noexcept
{
    const double sB0 { std::sqrt(std::max(B0, 0.0)) }, sB1 { std::sqrt(std::max(B1, 0.0)) };
    const double W { 0.5 * (sB0 + sB1) };
    const double disc { std::max(W * W + B2, 0.0) };
    Biquad bq;
    bq.a1 = a1;
    bq.a2 = a2;
    bq.b0 = 0.5 * (W + std::sqrt(disc));
    bq.b1 = 0.5 * (sB0 - sB1);
    bq.b2 = bq.b0 > 0.0 ? -B2 / (4.0 * bq.b0) : 0.0;
    return bq;
}

}

const char *ShapeName(Shape shape) noexcept
{
    switch (shape)
    {
    case Shape::Bell: return "Bell";
    case Shape::LowShelf: return "Low Shelf";
    case Shape::LowCut: return "Low Cut";
    case Shape::HighShelf: return "High Shelf";
    case Shape::HighCut: return "High Cut";
    case Shape::Notch: return "Notch";
    case Shape::BandPass: return "Band Pass";
    case Shape::TiltShelf: return "Tilt Shelf";
    case Shape::FlatTilt: return "Flat Tilt";
    case Shape::AllPass: return "All Pass";
    default: return "";
    }
}

const char *PlacementName(Placement placement) noexcept
{
    switch (placement)
    {
    case Placement::Stereo: return "Stereo";
    case Placement::Left: return "Left";
    case Placement::Right: return "Right";
    case Placement::Mid: return "Mid";
    case Placement::Side: return "Side";
    default: return "";
    }
}

bool HasGain(Shape shape) noexcept
{
    return shape == Shape::Bell || shape == Shape::LowShelf || shape == Shape::HighShelf
        || shape == Shape::TiltShelf || shape == Shape::FlatTilt;
}

bool HasSlope(Shape shape) noexcept
{
    return shape == Shape::LowCut || shape == Shape::HighCut || shape == Shape::LowShelf || shape == Shape::HighShelf
        || shape == Shape::TiltShelf || shape == Shape::BandPass || shape == Shape::AllPass;
}

bool SlopeAllowed(Shape shape, int slope) noexcept
{
    if (slope < 0 || slope >= SlopeCount)
        return false;

    const int db { Slopes[slope] };

    switch (shape)
    {
    case Shape::LowCut:
    case Shape::HighCut: return true;
    case Shape::LowShelf:
    case Shape::HighShelf: return db != 0 && db <= 48;
    case Shape::TiltShelf:
    case Shape::AllPass: return db == 6 || db == 12;
    case Shape::BandPass: return db != 0 && db % 12 == 0;
    default: return db == 12;
    }
}

int DefaultSlope(Shape shape) noexcept
{
    switch (shape)
    {
    case Shape::LowCut:
    case Shape::HighCut: return 3; // 24 dB/oct
    default: return 1;             // 12 dB/oct
    }
}

bool Band::lane(int index) const noexcept
{
    switch (placement)
    {
    case Placement::Left:
    case Placement::Mid: return index == 0;
    case Placement::Right:
    case Placement::Side: return index == 1;
    default: return true;
    }
}

Complex Section::response(double w) const noexcept
{
    const Complex s { 0.0, w };

    if (firstOrder())
        return (n1 * s + n0) / (s + d0);

    return (n2 * s * s + n1 * s + n0) / (s * s + d1 * s + d0);
}

Section Section::normalized(double sampleRate) const noexcept
{
    Section out { *this };

    if (firstOrder())
    {
        out.n0 = n0 / sampleRate;
        out.d0 = d0 / sampleRate;
        return out;
    }

    out.n1 = n1 / sampleRate;
    out.n0 = n0 / (sampleRate * sampleRate);
    out.d1 = d1 / sampleRate;
    out.d0 = d0 / (sampleRate * sampleRate);
    return out;
}

bool Brickwall(const Band &band) noexcept
{
    return (band.shape == Shape::LowCut || band.shape == Shape::HighCut) && band.slope == BrickwallSlope;
}

// A band at 0 dB still has its (flat) sections: the processing doesn't change shape while the gain crosses it
int Sections(const Band &band, double gainScale, Section out[MaxSections]) noexcept
{
    if (!band.active())
        return 0;

    const double w { 2.0 * Pi * std::clamp(band.freq, MinFreq, MaxFreq) };
    const double q { std::clamp(band.q, MinQ, MaxQ) };
    const double db { std::clamp(band.gain, -MaxGain, MaxGain) * gainScale };
    const double g { std::pow(10.0, db / 20.0) };
    int order { int(Order(band)) };
    int count { 0 };

    switch (band.shape)
    {
    case Shape::Bell:
    {
        const double root { std::sqrt(g) };
        out[count++] = Second(Section::Peak, 1.0, w * root / q, w * w, w / (root * q), w * w);
        return count;
    }
    case Shape::LowCut:
        return Butterworth(true, order, w, q, out, 0);
    case Shape::HighCut:
        return Butterworth(false, order, w, q, out, 0);
    case Shape::LowShelf:
        return LowShelf(std::min(order, 8), w, g, q, out, 0);
    case Shape::HighShelf:
    {
        count = LowShelf(std::min(order, 8), w, 1.0 / g, q, out, 0);
        Scale(out[0], g);
        return count;
    }
    case Shape::TiltShelf:
    {
        // A high shelf of the whole gain, half of it taken back: -gain/2 below, +gain/2 above
        count = LowShelf(std::min(order, 2), w, 1.0 / g, q, out, 0);
        Scale(out[0], std::sqrt(g));
        return count;
    }
    case Shape::FlatTilt:
    {
        // A constant slope: one first order high shelf per octave (7.8 Hz to 32 kHz), each rising
        // by the slope, then 0 dB at the band's frequency. The gain is the tilt from 20 Hz to 20 kHz.
        const double step { std::pow(10.0, db / std::log2(20000.0 / 20.0) / 20.0) };
        const double root { std::sqrt(step) };

        for (int octave = -7; octave <= 5 && count < MaxSections; octave++)
        {
            const double c { 2.0 * Pi * 1000.0 * std::exp2(octave) };
            out[count++] = First(Section::Generic1, step, c * root, c * root);
        }

        Complex at { 1.0 };

        for (int i = 0; i < count; i++)
            at *= out[i].response(w);

        Scale(out[0], 1.0 / std::abs(at));
        return count;
    }
    case Shape::Notch:
        out[count++] = Second(Section::Notch, 1.0, 0.0, w * w, w / q, w * w);
        return count;
    case Shape::BandPass:
    {
        const int stages { std::clamp(order / 2, 1, 8) };

        for (int i = 0; i < stages; i++)
            out[count++] = Second(Section::Bandpass2, 0.0, w / q, 0.0, w / q, w * w);

        return count;
    }
    case Shape::AllPass:
        if (order == 1)
            out[count++] = First(Section::Allpass1, -1.0, w, w);
        else
            out[count++] = Second(Section::Allpass2, 1.0, -w / q, w * w, w / q, w * w);
        return count;
    default:
        return 0;
    }
}

Complex Biquad::response(double w) const noexcept
{
    const Complex z1 { std::polar(1.0, -w) };
    const Complex z2 { z1 * z1 };
    return (b0 + b1 * z1 + b2 * z2) / (1.0 + a1 * z1 + a2 * z2);
}

Biquad Match(const Section &s) noexcept
{
    if (s.firstOrder())
    {
        // The analog magnitude matched at DC, Nyquist and the corner: |H|² = (B0 φ0 + B1 φ1) / (A0 φ0 + A1 φ1)
        // with A0 = (1 + a1)², A1 = (1 - a1)², which fixes the pole too. Real poles don't alias,
        // so this holds even for corners above Nyquist. Without a corner to match (an allpass, a
        // flat section) the pole comes from impulse invariance.
        const double dc { s.n0 / s.d0 };
        const double nyquist { std::abs(s.response(Pi)) };
        double a1 { -std::exp(-s.d0) };

        const double wm { std::min(s.d0, 0.5 * Pi) };
        const double p1 { Sqr(std::sin(0.5 * wm)) }, p0 { 1.0 - p1 };
        const double H0 { dc * dc }, Hm { std::norm(s.response(wm)) }, Hn { nyquist * nyquist };
        const double ratio { (p0 * (H0 - Hm)) / (p1 * (Hm - Hn)) };

        if (s.kind != Section::Allpass1 && std::isfinite(ratio) && ratio > 0.0)
        {
            const double root { std::sqrt(ratio) };
            a1 = (1.0 - root) / (1.0 + root);
        }

        Biquad bq;
        bq.a1 = a1;

        if (s.kind == Section::Allpass1)
        {
            bq.b0 = a1;
            bq.b1 = 1.0;
            return bq;
        }

        const double sum { (1.0 + a1) * dc }, diff { (1.0 - a1) * nyquist };
        bq.b0 = 0.5 * (sum + diff);
        bq.b1 = 0.5 * (sum - diff);
        return bq;
    }

    const double w { std::sqrt(s.d0) };
    const double zeta { s.d1 / (2.0 * w) };

    // Complex poles past Nyquist would alias: kept just below it (oversampling avoids it)
    const double limit { 0.95 * Pi };
    const bool clamped { zeta < 1.0 && w > limit };
    const double wp { clamped ? limit : w };

    const double a2 { std::exp(-2.0 * zeta * wp) };
    const double a1 { zeta <= 1.0 ? -2.0 * std::exp(-zeta * wp) * std::cos(std::sqrt(1.0 - zeta * zeta) * wp)
                                  : -2.0 * std::exp(-zeta * wp) * std::cosh(std::sqrt(zeta * zeta - 1.0) * wp) };

    if (s.kind == Section::Allpass2)
        return { a2, a1, 1.0, a1, a2 };

    const double A0 { Sqr(1.0 + a1 + a2) }, A1 { Sqr(1.0 - a1 + a2) }, A2 { -4.0 * a2 };

    auto phis = [](double omega, double &p0, double &p1, double &p2) {
        p1 = Sqr(std::sin(0.5 * omega));
        p0 = 1.0 - p1;
        p2 = 4.0 * p0 * p1;
    };

    double p0, p1, p2;

    switch (clamped ? Section::Generic2 : s.kind)
    {
    case Section::Lowpass2:
    {
        // Unity at DC, the analog magnitude at the cutoff, a single zero (Vicanek 4.1)
        phis(wp, p0, p1, p2);
        const double R1 { (A0 * p0 + A1 * p1 + A2 * p2) * std::norm(s.response(wp)) };
        const double B0 { A0 * Sqr(s.n0 / s.d0) };
        const double B1 { std::max((R1 - B0 * p0) / p1, 0.0) };
        Biquad bq;
        bq.a1 = a1;
        bq.a2 = a2;
        bq.b0 = 0.5 * (std::sqrt(B0) + std::sqrt(B1));
        bq.b1 = std::sqrt(B0) - bq.b0;
        bq.b2 = 0.0;
        return bq;
    }
    case Section::Highpass2:
    {
        // A double zero at DC, the analog magnitude at the cutoff (Vicanek 4.2)
        phis(wp, p0, p1, p2);
        const double b0 { std::sqrt((A0 * p0 + A1 * p1 + A2 * p2) * std::norm(s.response(wp))) / (4.0 * p1) };
        return { b0, -2.0 * b0, b0, a1, a2 };
    }
    case Section::Bandpass2:
    {
        // A zero at DC, unity and a maximum at the center (Vicanek 4.3)
        phis(wp, p0, p1, p2);
        const double R1 { A0 * p0 + A1 * p1 + A2 * p2 };
        const double R2 { -A0 + A1 + 4.0 * (p0 - p1) * A2 };
        const double B2 { (R1 - R2 * p1) / (4.0 * p1 * p1) };
        const double B1 { std::max(R2 + 4.0 * (p1 - p0) * B2, 0.0) };
        Biquad bq;
        bq.a1 = a1;
        bq.a2 = a2;
        bq.b1 = -0.5 * std::sqrt(B1);
        bq.b0 = 0.5 * (std::sqrt(std::max(B2 + bq.b1 * bq.b1, 0.0)) - bq.b1);
        bq.b2 = -bq.b0 - bq.b1;
        return bq;
    }
    case Section::Peak:
    {
        // Unity at DC, the gain and an extremum at the center (Vicanek 4.4)
        phis(wp, p0, p1, p2);
        const double G2 { std::norm(s.response(wp)) };
        const double B0 { A0 };
        const double R1 { (A0 * p0 + A1 * p1 + A2 * p2) * G2 };
        const double R2 { (-A0 + A1 + 4.0 * (p0 - p1) * A2) * G2 };
        const double B2 { (R1 - R2 * p1 - B0) / (4.0 * p1 * p1) };
        const double B1 { R2 + B0 + 4.0 * (p1 - p0) * B2 };
        return Solve(a1, a2, B0, B1, B2);
    }
    case Section::Notch:
    {
        if (w < 0.999 * Pi)
        {
            // The zeros exactly on the unit circle at the notch, unity at DC
            const double c { std::cos(w) };
            const double k { (1.0 + a1 + a2) / (2.0 - 2.0 * c) };
            return { k, -2.0 * c * k, k, a1, a2 };
        }
        [[fallthrough]];
    }
    default:
    {
        // Shelves and anything else: the analog magnitude at DC, Nyquist and a point in between
        const double wm { std::min(w, 0.5 * Pi) };
        phis(wm, p0, p1, p2);
        const double B0 { A0 * std::norm(s.response(0.0)) };
        const double B1 { A1 * std::norm(s.response(Pi)) };
        const double B2 { ((A0 * p0 + A1 * p1 + A2 * p2) * std::norm(s.response(wm)) - B0 * p0 - B1 * p1) / p2 };
        return Solve(a1, a2, B0, B1, B2);
    }
    }
}

int Biquads(const Band &band, double gainScale, double sampleRate, Biquad out[MaxBiquads]) noexcept
{
    Section sections[MaxSections];
    const int count { Sections(band, gainScale, sections) };
    Biquad first[MaxSections];
    int biquads { 0 }, firsts { 0 };

    // The order of the sections doesn't change the result: second order ones first, then the first
    // order ones two by two, (b0 + b1 z⁻¹)(c0 + c1 z⁻¹) / (1 + a z⁻¹)(1 + c z⁻¹) in each biquad
    for (int i = 0; i < count; i++)
    {
        const Biquad bq { Match(sections[i].normalized(sampleRate)) };

        if (sections[i].firstOrder())
            first[firsts++] = bq;
        else if (biquads < MaxBiquads)
            out[biquads++] = bq;
    }

    for (int i = 0; i < firsts && biquads < MaxBiquads; i += 2)
    {
        if (i + 1 == firsts)
        {
            out[biquads++] = first[i];
            break;
        }

        const Biquad &x { first[i] }, &y { first[i + 1] };
        out[biquads++] = { x.b0 * y.b0, x.b0 * y.b1 + x.b1 * y.b0, x.b1 * y.b1, x.a1 + y.a1, x.a1 * y.a1 };
    }

    return biquads;
}

Complex AnalogResponse(const Band &band, double gainScale, double freq, bool brickwall) noexcept
{
    if (!band.active())
        return 1.0;

    if (brickwall && Brickwall(band))
    {
        const bool pass { band.shape == Shape::LowCut ? freq >= band.freq : freq <= band.freq };
        return pass ? 1.0 : 0.0;
    }

    Section sections[MaxSections];
    const int count { Sections(band, gainScale, sections) };
    const double w { 2.0 * Pi * freq };
    Complex h { 1.0 };

    for (int i = 0; i < count; i++)
        h *= sections[i].response(w);

    return h;
}

}
