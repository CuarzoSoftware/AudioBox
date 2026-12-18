/*
 * AudioBox Synth: the factory presets. Acoustic instruments from the physical models (tuned against
 * published measurements: bodies, decays, vibrato), and classic synthesizer sounds rebuilt from how
 * the instruments that made them famous were programmed. Each preset lists only what differs from
 * the defaults.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Synth.h"

#include <algorithm>
#include <cmath>

namespace Synth
{

namespace
{

using T = GenType;
using F = FilterType;
using S = Source;

/// Analog's Shape control: sine, triangle, saw, square.
constexpr double Saw { 2.0 / 3.0 };

enum Shape { Sine, Triangle, SawUp, SawDown, Square, SampleHold, SmoothRandom };
enum Body { Grand, Upright, SteelGuitar, NylonGuitar, Violin, Viola, Cello, DoubleBass, Harp, WoodenBox };
enum Sync { Off, Bars4, Bars2, Bar1, Half, HalfD, HalfT, Quarter, QuarterD, QuarterT, Eighth, EighthD, EighthT, Sixteenth };

int DestIndex(const char *name)
{
    const std::vector<Dest> &d { Dests() };

    for (size_t i = 0; i < d.size(); i++)
        if (d[i].name == name)
            return int(i);

    return 0;
}

int ModelIndex(T type, const char *name)
{
    const std::vector<std::string> &names { ModelNames(type) };

    for (size_t i = 0; i < names.size(); i++)
        if (names[i] == name)
            return int(i);

    return 0;
}

/// FM: an operator level for a modulation index (radians).
double Index(double radians) { return std::sqrt(std::max(0.0, radians) / 8.0); }

struct P
{
    Preset p;
    int slot { 0 };

    P(const char *category, const char *name)
    {
        p.category = category;
        p.name = name;
    }

    P &set(int index, double value)
    {
        p.values.emplace_back(index, value);
        return *this;
    }

    P &gen(int g, T type, const char *model = nullptr, double level = 0.7)
    {
        set(Param::Gen(g, GP::Type), int(type));
        set(Param::Gen(g, GP::Model), model ? ModelIndex(type, model) : 0);
        return set(Param::Gen(g, GP::Level), level);
    }

    P &fm(int g, int algorithm, double level = 0.7)
    {
        set(Param::Gen(g, GP::Type), int(T::FM));
        set(Param::Gen(g, GP::Model), algorithm);
        return set(Param::Gen(g, GP::Level), level);
    }

    P &pitch(int g, int octave, int semi = 0, double fine = 0.0)
    {
        set(Param::Gen(g, GP::Octave), octave);
        set(Param::Gen(g, GP::Semi), semi);
        return set(Param::Gen(g, GP::Fine), fine);
    }

    P &uni(int g, int voices, double detune, double spread = 0.7)
    {
        set(Param::Gen(g, GP::Unison), voices);
        set(Param::Gen(g, GP::Detune), detune);
        return set(Param::Gen(g, GP::Spread), spread);
    }

    P &pan(int g, double value) { return set(Param::Gen(g, GP::Pan), value); }
    P &route(int g, int r) { return set(Param::Gen(g, GP::Route), r); }
    P &genVel(int g, double v) { return set(Param::Gen(g, GP::Velocity), v); }
    P &keyTrack(int g, double v) { return set(Param::Gen(g, GP::KeyTrack), v); }
    P &x(int g, int i, double v) { return set(Param::GenX(g, i), v); }

    /// X controls from the first, in order (negative: left alone).
    P &xs(int g, std::initializer_list<double> values)
    {
        int i { 0 };

        for (double v : values)
        {
            if (v >= 0.0)
                set(Param::GenX(g, i), v);

            i++;
        }

        return *this;
    }

    /// Organ drawbars as written (0 … 8 each), e.g. "888000000".
    P &drawbars(int g, const char *reg)
    {
        for (int i = 0; i < 9 && reg[i]; i++)
            set(Param::GenX(g, i), (reg[i] - '0') / 8.0);

        return *this;
    }

    P &op(int g, int o, double ratio, double level, double a, double d, double s, double r, double vel = 0.5)
    {
        const int coarse { ratio < 1.0 ? 0 : int(std::floor(ratio)) };
        const double base { coarse == 0 ? 0.5 : double(coarse) };
        set(Param::GenOp(g, o, GP::Coarse), coarse);
        set(Param::GenOp(g, o, GP::OpFine), std::clamp(ratio / base - 1.0, 0.0, 1.0));
        set(Param::GenOp(g, o, GP::OpLevel), level);
        set(Param::GenOp(g, o, GP::OpAttack), a);
        set(Param::GenOp(g, o, GP::OpDecay), d);
        set(Param::GenOp(g, o, GP::OpSustain), s);
        set(Param::GenOp(g, o, GP::OpRelease), r);
        return set(Param::GenOp(g, o, GP::OpVelocity), vel);
    }

    P &filter(int f, F type, double cutoff = 12000.0, double res = 0.0, double env = 0.0, double kt = 0.0, double drive = 0.0, double vel = 0.0)
    {
        set(Param::Filter(f, FP::Type), int(type));
        set(Param::Filter(f, FP::Cutoff), cutoff);
        set(Param::Filter(f, FP::Resonance), res);
        set(Param::Filter(f, FP::EnvAmount), env);
        set(Param::Filter(f, FP::KeyTrack), kt);
        set(Param::Filter(f, FP::Drive), drive);
        return set(Param::Filter(f, FP::Velocity), vel);
    }

    P &morph(int f, double v) { return set(Param::Filter(f, FP::Morph), v); }
    P &noFilter() { return set(Param::Filter(0, FP::Type), int(F::Off)); }
    P &parallel() { return set(Param::FilterRouting, 1); }

    P &env(int e, double a, double d, double s, double r, double vel = -1.0)
    {
        set(Param::Env(e, EP::Attack), a);
        set(Param::Env(e, EP::Decay), d);
        set(Param::Env(e, EP::Sustain), s);
        set(Param::Env(e, EP::Release), r);

        if (vel >= 0.0)
            set(Param::Env(e, EP::Velocity), vel);

        return *this;
    }

    P &keyTime(int e, double v) { return set(Param::Env(e, EP::KeyTime), v); }
    P &curves(int e, double a, double d) { set(Param::Env(e, EP::AttackCurve), a); return set(Param::Env(e, EP::DecayCurve), d); }

    P &lfo(int l, int shape, double rate, double delay = 0.0, int mode = 0, int sync = 0)
    {
        set(Param::Lfo(l, LP::Shape), shape);
        set(Param::Lfo(l, LP::Rate), rate);
        set(Param::Lfo(l, LP::Delay), delay);
        set(Param::Lfo(l, LP::Mode), mode);
        return set(Param::Lfo(l, LP::Sync), sync);
    }

    P &mod(S source, const char *dest, double amount, S via = S::Off)
    {
        if (slot >= Slots)
            return *this;

        set(Param::Slot(slot, MP::Source), int(source));
        set(Param::Slot(slot, MP::Dest), DestIndex(dest));
        set(Param::Slot(slot, MP::Amount), amount);
        set(Param::Slot(slot, MP::Via), int(via));
        slot++;
        return *this;
    }

    /// Pitch modulation in semitones.
    P &modSemis(S source, const char *dest, double semis, S via = S::Off) { return mod(source, dest, semis / 24.0, via); }

    /// The mod wheel brings in LFO 1's vibrato (± @p cents).
    P &wheelVibrato(double cents = 25.0, double rate = 5.5)
    {
        set(Param::Lfo(0, LP::Rate), rate);
        set(Param::Lfo(0, LP::Delay), 0.0);
        return modSemis(S::Lfo1, "Pitch", cents / 100.0, S::ModWheel);
    }

    P &mono(int mode = 1, double glide = 0.0, int glideMode = 0)
    {
        set(Param::VoiceMode, mode);
        set(Param::Glide, glide);
        return set(Param::GlideMode, glideMode);
    }

    P &poly(int voices) { return set(Param::Polyphony, voices); }
    P &volume(double db) { return set(Param::Volume, db); }
    P &analog(double v) { return set(Param::Analog, v); }
    P &bend(int semis) { return set(Param::BendRange, semis); }
    P &velCurve(double v) { return set(Param::VelocityCurve, v); }
    P &macro(int m, double v) { return set(Param::Macro(m), v); }

    P &body(int type, double size = 0.5, double mix = 0.5)
    {
        set(Param::BodyOn, 1);
        set(Param::BodyType, type);
        set(Param::BodySize, size);
        return set(Param::BodyMix, mix);
    }

    P &drive(int type, double amount, double tone = 0.0, double mix = 1.0)
    {
        set(Param::DriveOn, 1);
        set(Param::DriveType, type);
        set(Param::DriveAmount, amount);
        set(Param::DriveTone, tone);
        return set(Param::DriveMix, mix);
    }

    P &chorus(int mode, double mix = 0.5, double rate = 0.863, double depth = 1.0)
    {
        set(Param::ChorusOn, 1);
        set(Param::ChorusMode, mode);
        set(Param::ChorusRate, rate);
        set(Param::ChorusDepth, depth);
        return set(Param::ChorusMix, mix);
    }

    P &phaser(double rate, double depth = 0.7, double feedback = 0.4, double mix = 0.5)
    {
        set(Param::PhaserOn, 1);
        set(Param::PhaserRate, rate);
        set(Param::PhaserDepth, depth);
        set(Param::PhaserFeedback, feedback);
        return set(Param::PhaserMix, mix);
    }

    P &rotary(int speed = 2, double drive = 0.2, double mix = 1.0)
    {
        set(Param::RotaryOn, 1);
        set(Param::RotarySpeed, speed);
        set(Param::RotaryDrive, drive);
        return set(Param::RotaryMix, mix);
    }

    P &delay(int sync, double feedback = 0.35, double mix = 0.25, bool pingPong = true, double tone = -0.2)
    {
        set(Param::DelayOn, 1);
        set(Param::DelaySync, sync);
        set(Param::DelayFeedback, feedback);
        set(Param::DelayPingPong, pingPong ? 1 : 0);
        set(Param::DelayTone, tone);
        return set(Param::DelayMix, mix);
    }

    P &reverb(double decay, double mix = 0.25, double size = 0.6, double damping = 0.4, double predelay = 20.0)
    {
        set(Param::ReverbOn, 1);
        set(Param::ReverbDecay, decay);
        set(Param::ReverbMix, mix);
        set(Param::ReverbSize, size);
        set(Param::ReverbDamping, damping);
        return set(Param::ReverbPredelay, predelay);
    }

    P &eq(double low, double mid, double midHz, double high)
    {
        set(Param::EqOn, 1);
        set(Param::EqLow, low);
        set(Param::EqMid, mid);
        set(Param::EqMidFreq, midHz);
        return set(Param::EqHigh, high);
    }

    /// The physical models: no filter, the amplifier only gates them (they decay by themselves).
    P &acoustic(double release = 0.3, double attack = 0.0)
    {
        noFilter();
        return env(0, attack, 0.0, 1.0, release, 0.0);
    }
};

std::vector<Preset> Make()
{
    std::vector<P> l;

    /* ------------------------------------------- Piano ----------------------------------------- */

    l.push_back(P("Piano", "Concert Grand").volume(-10.2).gen(0, T::Piano, "Concert Grand", 0.8).acoustic(1.0).poly(32)
                    .body(Grand, 0.6, 0.35).reverb(2.2, 0.18, 0.7, 0.45, 15));
    l.push_back(P("Piano", "Bright Studio Grand").volume(-10.1).gen(0, T::Piano, "Studio Grand", 0.8).xs(0, { 0.65, -1, -1, -1, -1, 0.65 }).acoustic(0.8)
                    .poly(32).body(Grand, 0.45, 0.3).eq(0, 1.5, 2500, 2.5).reverb(1.2, 0.12, 0.4));
    l.push_back(P("Piano", "Dark Ballad Grand").volume(-11.1).gen(0, T::Piano, "Concert Grand", 0.85).xs(0, { 0.35, 0.65, -1, -1, -1, 0.3, 0.3, 0.6 })
                    .acoustic(1.2).poly(32).body(Grand, 0.7, 0.4).reverb(3.5, 0.28, 0.8, 0.6, 25));
    l.push_back(P("Piano", "Upright").volume(-11.2).gen(0, T::Piano, "Upright", 0.8).acoustic(0.7).poly(32).body(Upright, 0.5, 0.4).reverb(1.0, 0.12, 0.35));
    l.push_back(P("Piano", "Honky-Tonk").volume(-10.8).gen(0, T::Piano, "Honky-Tonk", 0.8).xs(0, { 0.6, -1, 0.5 }).acoustic(0.6).poly(32)
                    .body(Upright, 0.4, 0.45).eq(-2, 2, 1800, 1).reverb(0.8, 0.1, 0.3));
    l.push_back(P("Piano", "Felt Piano").volume(-11.5).gen(0, T::Piano, "Felt", 0.9).xs(0, { 0.25, 0.6, -1, -1, -1, 0.2, 0.7, 0.7 }).acoustic(0.9).poly(32)
                    .body(Upright, 0.6, 0.4).reverb(2.8, 0.3, 0.7, 0.7, 30));
    l.push_back(P("Piano", "Pop Piano").volume(-9.2).gen(0, T::Piano, "Studio Grand", 0.8).xs(0, { 0.75, 0.8, -1, -1, -1, 0.75 }).acoustic(0.5).poly(32)
                    .body(Grand, 0.4, 0.25).eq(1, 0, 1000, 4).chorus(4, 0.15, 0.6, 0.4).reverb(1.5, 0.15));
    l.push_back(P("Piano", "House Piano").volume(-9.6).fm(0, 3).xs(0, { 0.2, 0.55, 0.4 })
                    .op(0, 0, 1, 1, 0, 2.2, 0.05, 0.3, 0.3).op(0, 1, 1, Index(2.0), 0, 0.4, 0.05, 0.3, 0.7)
                    .op(0, 2, 2, 0.6, 0, 1.5, 0.0, 0.3, 0.3).op(0, 3, 1, Index(1.2), 0, 0.25, 0.0, 0.3, 0.7)
                    .gen(1, T::Noise, "White", 0.08).noFilter().env(0, 0, 2.2, 0.0, 0.3, 0.5).keyTime(0, 0.4)
                    .chorus(4, 0.2, 0.5, 0.5).reverb(1.2, 0.15));

    /* --------------------------------------- Electric Piano -------------------------------------- */

    l.push_back(P("Electric Piano", "Tine Suitcase").volume(-13.6).gen(0, T::EPiano, "Tine", 0.8).xs(0, { 0.5, 0.35, 0.5, 0.6, 0.45, 0.4, 0.45 })
                    .acoustic(0.35).poly(24).reverb(1.2, 0.12));
    l.push_back(P("Electric Piano", "Tine Stage").volume(-11.7).gen(0, T::EPiano, "Tine", 0.8).xs(0, { 0.6, 0.55, 0.55, 0.55, 0.5 })
                    .acoustic(0.3).poly(24).phaser(0.35, 0.6, 0.3, 0.4).reverb(1.0, 0.1));
    l.push_back(P("Electric Piano", "Bright Tines").volume(-12.4).gen(0, T::EPiano, "Tine Bright", 0.8).xs(0, { 0.7, 0.5, 0.6, 0.5, 0.8 })
                    .acoustic(0.3).poly(24).chorus(4, 0.3, 0.7, 0.6).reverb(1.5, 0.15));
    l.push_back(P("Electric Piano", "Reed Piano").volume(-7.4).gen(0, T::EPiano, "Reed", 0.85).xs(0, { 0.55, 0.6, 0.5, 0.5, 0.4, 0.35, 0.6 })
                    .acoustic(0.2).poly(24).drive(1, 0.25, -0.1).reverb(0.9, 0.1));
    l.push_back(P("Electric Piano", "Mellow Reed").volume(-9.6).gen(0, T::EPiano, "Reed Mellow", 0.85).xs(0, { 0.4, 0.35 })
                    .acoustic(0.25).poly(24).chorus(3, 0.25, 0.5, 0.5).reverb(1.4, 0.15));
    l.push_back(P("Electric Piano", "FM Electric Piano").volume(-8.0).fm(0, 3).xs(0, { 0.3, 0.5, 0.45 })
                    .op(0, 0, 1, 1, 0, 3.5, 0.0, 0.4, 0.3).op(0, 1, 1, Index(1.6), 0, 1.2, 0.1, 0.4, 0.7)
                    .op(0, 2, 1, 0.55, 0, 2.0, 0.0, 0.4, 0.3).op(0, 3, 14, Index(1.5), 0, 0.06, 0.0, 0.1, 0.9)
                    .pitch(0, 0, 0, 0).noFilter().env(0, 0, 3.5, 0.0, 0.35, 0.6).keyTime(0, 0.4)
                    .chorus(4, 0.3, 0.8, 0.5).reverb(1.3, 0.15));
    l.push_back(P("Electric Piano", "Tine Pad").volume(-9.9).gen(0, T::EPiano, "Tine", 0.7).xs(0, { 0.4, 0.3, -1, 0.8, 0.5 })
                    .gen(1, T::Analog, "Classic", 0.25).xs(1, { Saw }).env(0, 0.0, 0.0, 1.0, 1.2, 0.3)
                    .filter(0, F::LP12, 3500, 0.1).route(0, 3).chorus(1, 0.5).reverb(3.0, 0.3));

    /* -------------------------------------------- Organ ------------------------------------------ */

    l.push_back(P("Organ", "Jazz Organ").volume(-8.7).gen(0, T::Organ, "Tonewheel", 0.8).drawbars(0, "888000000").xs(0, { -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0.7, 0.2, 0.4, 0.25 })
                    .acoustic(0.05).poly(32).rotary(0, 0.25).reverb(0.8, 0.08));
    l.push_back(P("Organ", "Rock Organ").volume(-9.4).gen(0, T::Organ, "Tonewheel Vintage", 0.8).drawbars(0, "888800000").x(0, 12, 0.6)
                    .acoustic(0.05).poly(32).drive(1, 0.45, 0.1).rotary(2, 0.45).reverb(0.8, 0.08));
    l.push_back(P("Organ", "Gospel Full").volume(-9.2).gen(0, T::Organ, "Tonewheel", 0.65).drawbars(0, "888888888").x(0, 12, 0.5)
                    .acoustic(0.05).poly(32).rotary(1, 0.3).reverb(1.6, 0.15));
    l.push_back(P("Organ", "Ballad Organ").volume(-10.0).gen(0, T::Organ, "Tonewheel", 0.8).drawbars(0, "868000000").x(0, 12, 0.25)
                    .acoustic(0.08).poly(32).rotary(0, 0.1).reverb(1.8, 0.2));
    l.push_back(P("Organ", "Organ Flute").volume(-7.8).gen(0, T::Organ, "Tonewheel", 0.9).drawbars(0, "008000000").x(0, 12, 0.3)
                    .acoustic(0.05).poly(32).rotary(0, 0.05).reverb(1.2, 0.15));
    l.push_back(P("Organ", "Squabble").volume(-9.2).gen(0, T::Organ, "Tonewheel Vintage", 0.7).drawbars(0, "800000888").x(0, 12, 0.7)
                    .acoustic(0.05).poly(32).drive(1, 0.3).rotary(2, 0.35));
    l.push_back(P("Organ", "Percussive Jazz").volume(-8.8).gen(0, T::Organ, "Tonewheel", 0.8).drawbars(0, "838000000").xs(0, { -1, -1, -1, -1, -1, -1, -1, -1, -1, 0.8, 0, 0.15 })
                    .acoustic(0.05).poly(32).rotary(0, 0.2).reverb(0.8, 0.08));
    l.push_back(P("Organ", "Cathedral Pipes").volume(-6.7).gen(0, T::Organ, "Pipe", 0.75).drawbars(0, "848484840")
                    .acoustic(0.6).poly(32).reverb(7.0, 0.45, 1.0, 0.35, 40));
    l.push_back(P("Organ", "Chapel Flutes").volume(-5.6).gen(0, T::Organ, "Pipe", 0.8).drawbars(0, "808400000")
                    .acoustic(0.4).poly(32).reverb(3.5, 0.35, 0.7, 0.5, 25));
    l.push_back(P("Organ", "Combo Organ").volume(-5.0).gen(0, T::Organ, "Transistor", 0.75).drawbars(0, "006808000")
                    .acoustic(0.03).poly(32).lfo(0, Sine, 6.5).modSemis(S::Lfo1, "Pitch", 0.12).chorus(4, 0.2, 0.7, 0.3).reverb(0.8, 0.12));
    l.push_back(P("Organ", "House Organ Stab").volume(-12.1).gen(0, T::Harmonic, "Soft", 0.8).xs(0, { 0.5, 0.6, 0.0, -1, 0.0, 0.07 })
                    .gen(1, T::Organ, "Tonewheel", 0.4).drawbars(1, "008808000").x(1, 12, 1.0)
                    .noFilter().env(0, 0, 0.35, 0.35, 0.08, 0.5).reverb(0.9, 0.12));

    /* ---------------------------------------------- Keys ----------------------------------------- */

    l.push_back(P("Keys", "Harpsichord").volume(-15.6).gen(0, T::String, "Harpsichord", 0.8).xs(0, { 0.8, 0.12, 0.6, 0.3, 0.2, 0.6 }).genVel(0, 0.1)
                    .acoustic(0.15).poly(32).body(WoodenBox, 0.7, 0.45).reverb(1.4, 0.18));
    l.push_back(P("Keys", "Clavinet").volume(-16.8).gen(0, T::String, "Clavinet", 0.8).xs(0, { 0.7, 0.1, 0.5, 0.4, 0.15, 0.5, 0.2, 0.5 })
                    .acoustic(0.05).poly(24).filter(0, F::LP12, 2500, 0.3, 1.5, 0.3, 0, 0.5).env(1, 0, 0.25, 0.3, 0.1)
                    .phaser(0.5, 0.5, 0.3, 0.3));
    l.push_back(P("Keys", "Celesta").volume(-11.2).gen(0, T::Mallet, "Celesta", 0.8).acoustic(1.2).poly(24).pitch(0, 1)
                    .body(WoodenBox, 0.4, 0.3).reverb(2.0, 0.25));
    l.push_back(P("Keys", "Music Box").volume(-9.5).gen(0, T::Mallet, "Music Box", 0.8).xs(0, { 0.8 }).acoustic(1.5).poly(24).pitch(0, 1)
                    .body(WoodenBox, 0.2, 0.4).reverb(2.2, 0.3));
    l.push_back(P("Keys", "Toy Piano").volume(-13.4).gen(0, T::Mallet, "Kalimba", 0.7).xs(0, { 0.85, 0.15, 0.35, -1, 0.7 }).acoustic(0.4).poly(24)
                    .pitch(0, 1).body(WoodenBox, 0.1, 0.35).reverb(0.8, 0.12));

    /* -------------------------------------------- Strings ---------------------------------------- */

    l.push_back(P("Strings", "Solo Violin").volume(-12.6).gen(0, T::Bowed, "Violin", 0.8).acoustic(0.35).mono(2, 0.04)
                    .body(Violin, 0.5, 0.35).reverb(2.2, 0.22, 0.7, 0.5, 20));
    l.push_back(P("Strings", "Solo Viola").volume(-17.6).gen(0, T::Bowed, "Viola", 0.8).acoustic(0.35).mono(2, 0.04)
                    .body(Viola, 0.5, 0.35).reverb(2.2, 0.22, 0.7, 0.5, 20));
    l.push_back(P("Strings", "Solo Cello").volume(-12.2).gen(0, T::Bowed, "Cello", 0.85).xs(0, { 0.55, -1, 0.45, 0.5, 0.45 }).acoustic(0.4).mono(2, 0.05)
                    .body(Cello, 0.5, 0.4).reverb(2.4, 0.22, 0.7, 0.5, 20));
    l.push_back(P("Strings", "Double Bass").volume(-9.1).gen(0, T::Bowed, "Double Bass", 0.85).xs(0, { 0.6, -1, 0.5, 0.4, 0.4 }).acoustic(0.4).mono(2, 0.03)
                    .body(DoubleBass, 0.5, 0.4).reverb(2.0, 0.18));
    l.push_back(P("Strings", "String Quartet").volume(-16.4).gen(0, T::Bowed, "Violin", 0.75).uni(0, 2, 0.1, 0.6).acoustic(0.4).poly(8)
                    .body(Viola, 0.5, 0.3).reverb(2.4, 0.25, 0.7, 0.5, 25));
    l.push_back(P("Strings", "Chamber Strings").volume(-15.7).gen(0, T::Bowed, "Violin", 0.75).uni(0, 4, 0.15, 0.8).xs(0, { 0.45, -1, 0.55, 0.45 })
                    .acoustic(0.6).poly(12).body(Viola, 0.55, 0.3).chorus(3, 0.15, 0.5, 0.3).reverb(2.8, 0.3, 0.8, 0.5, 30));
    l.push_back(P("Strings", "Cello Section").volume(-14.6).gen(0, T::Bowed, "Cello", 0.8).uni(0, 4, 0.15, 0.8).acoustic(0.7).poly(12)
                    .body(Cello, 0.6, 0.3).reverb(3.0, 0.3, 0.8, 0.5, 30));
    l.push_back(P("Strings", "Pizzicato").volume(-8.1).gen(0, T::String, "Nylon Guitar", 0.8).xs(0, { 0.3, 0.45, 0.25, 0.7, 0.1, 0.15, 0.3 })
                    .acoustic(0.15).poly(24).body(Violin, 0.6, 0.5).reverb(1.8, 0.22));
    l.push_back(P("Strings", "Analog Strings").volume(-6.2).gen(0, T::Analog, "Classic", 0.6).xs(0, { Saw }).uni(0, 6, 0.35, 0.7)
                    .gen(1, T::Analog, "Classic", 0.35).xs(1, { Saw }).pitch(1, -1).uni(1, 3, 0.3)
                    .filter(0, F::LP12, 3000, 0.05, 0, 0.5).filter(1, F::HP12, 120).env(0, 0.35, 0.5, 1.0, 0.9)
                    .chorus(3, 0.4, 0.6).reverb(2.8, 0.25));
    l.push_back(P("Strings", "String Machine").volume(-5.1).gen(0, T::Analog, "Classic", 0.6).xs(0, { Saw }).gen(1, T::Analog, "Classic", 0.3).xs(1, { Saw }).pitch(1, 1)
                    .filter(0, F::LP12, 4000, 0.0, 0, 0.3).filter(1, F::HP12, 250).env(0, 0.18, 0.5, 1.0, 0.7)
                    .chorus(3, 0.7, 0.6, 1.0).reverb(2.0, 0.2));
    l.push_back(P("Strings", "PWM Strings").volume(-13.2).gen(0, T::Analog, "Classic", 0.55).xs(0, { 1.0, 0.5 }).gen(1, T::Analog, "Classic", 0.5).xs(1, { 1.0, 0.5 }).pitch(1, 0, 0, 5)
                    .lfo(1, Triangle, 0.7, 0, 1).lfo(2, Triangle, 1.1, 0, 1).mod(S::Lfo2, "A Control 2", 0.35).mod(S::Lfo3, "B Control 2", 0.35)
                    .filter(0, F::LP12, 3000, 0.05, 0, 0.5).env(0, 0.4, 0.5, 1.0, 1.2).chorus(3, 0.6).reverb(2.5, 0.25));

    /* --------------------------------------------- Brass ----------------------------------------- */

    l.push_back(P("Brass", "Solo Trumpet").volume(-8.4).gen(0, T::Wind, "Trumpet", 0.8).xs(0, { 0.7, 0.55, 0.15, 0.3, 0.25, 0.5, 0.4, 0.55 })
                    .acoustic(0.12).mono(2, 0.03).reverb(1.8, 0.2));
    l.push_back(P("Brass", "Muted Trumpet").volume(-11.3).gen(0, T::Wind, "Trumpet", 0.8).xs(0, { 0.6, 0.6, 0.1, 0.25, 0.15, 0.5, 0.4, 0.3 })
                    .acoustic(0.1).mono(2, 0.03).filter(0, F::BP12, 1500, 0.35).reverb(1.2, 0.18));
    l.push_back(P("Brass", "Trombone").volume(-6.7).gen(0, T::Wind, "Trombone", 0.85).xs(0, { 0.65, 0.5, 0.15, 0.4, 0.2, 0.45, 0.45, 0.45 })
                    .acoustic(0.15).mono(2, 0.08).reverb(1.8, 0.2));
    l.push_back(P("Brass", "French Horn").volume(-2.7).gen(0, T::Wind, "French Horn", 0.85).xs(0, { 0.55, 0.45, 0.1, 0.5, 0.15, 0.45, 0.45, 0.35 })
                    .acoustic(0.25).mono(2, 0.05).reverb(2.8, 0.3, 0.8, 0.5, 30));
    l.push_back(P("Brass", "Brass Section").volume(-14.9).gen(0, T::Wind, "Trumpet", 0.7).uni(0, 3, 0.2, 0.8).gen(1, T::Wind, "Trombone", 0.55).pitch(1, -1).uni(1, 2, 0.2, 0.6)
                    .xs(0, { 0.75, 0.6, 0.12, 0.3 }).xs(1, { 0.7, 0.55, 0.1, 0.35 }).acoustic(0.15).poly(10).reverb(2.0, 0.25));
    l.push_back(P("Brass", "Horn Section").volume(-9.3).gen(0, T::Wind, "French Horn", 0.75).uni(0, 4, 0.2, 0.8).xs(0, { 0.55, 0.45, 0.1, 0.55 })
                    .acoustic(0.3).poly(10).reverb(3.2, 0.32, 0.9, 0.5, 30));
    l.push_back(P("Brass", "Synth Brass").volume(-8.5).gen(0, T::Analog, "Classic", 0.6).xs(0, { Saw }).uni(0, 2, 0.15).gen(1, T::Analog, "Classic", 0.55).xs(1, { Saw }).pitch(1, 0, 0, 7)
                    .filter(0, F::LP12, 1200, 0.15, 2.0, 0.5, 0, 0.4).env(1, 0.05, 0.45, 0.55, 0.2).env(0, 0.02, 0.4, 0.85, 0.15)
                    .chorus(4, 0.25, 0.5, 0.5).reverb(1.2, 0.15));
    l.push_back(P("Brass", "Eighties Brass").volume(-9.5).gen(0, T::Analog, "Classic", 0.6).xs(0, { Saw }).uni(0, 2, 0.2).gen(1, T::Analog, "Classic", 0.6).xs(1, { Saw }).pitch(1, 0, 0, -7)
                    .filter(0, F::LP12, 1100, 0.1, 2.0, 0.5, 0, 0.3).env(1, 0.005, 0.45, 0.55, 0.2).env(0, 0.005, 0.3, 0.9, 0.15)
                    .chorus(4, 0.25).reverb(1.2, 0.15));
    l.push_back(P("Brass", "Expressive Analog Brass").volume(-5.6).gen(0, T::Analog, "Vintage", 0.6).xs(0, { Saw }).gen(1, T::Analog, "Vintage", 0.55).xs(1, { Saw }).pitch(1, 0, 0, 7)
                    .filter(0, F::Ladder24, 600, 0.2, 2.0, 0.4).filter(1, F::HP12, 120).env(1, 0.6, 1.5, 0.6, 1.0).env(0, 0.25, 1.0, 1.0, 2.5)
                    .mod(S::Aftertouch, "Filter 1 Cutoff", 0.25).mod(S::Lfo1, "Pitch", 0.012, S::Aftertouch).lfo(0, Sine, 5.5)
                    .reverb(7.0, 0.4, 1.0, 0.4, 30));
    l.push_back(P("Brass", "Brass Stab").volume(-1.4).gen(0, T::Analog, "Classic", 0.65).xs(0, { Saw }).uni(0, 3, 0.25)
                    .filter(0, F::Ladder24, 700, 0.1, 3.0, 0.4, 0.1, 0.5).env(1, 0.01, 0.16, 0.2, 0.15).env(0, 0.005, 0.3, 0.0, 0.15)
                    .reverb(1.0, 0.15));

    /* ------------------------------------------- Woodwinds --------------------------------------- */

    l.push_back(P("Woodwinds", "Flute").volume(-7.0).gen(0, T::Wind, "Flute", 0.8).xs(0, { 0.6, 0.5, 0.25, 0.3, 0.3, 0.5, 0.35 })
                    .acoustic(0.15).mono(2, 0.03).reverb(2.2, 0.25));
    l.push_back(P("Woodwinds", "Breathy Flute").volume(-8.0).gen(0, T::Wind, "Flute", 0.8).xs(0, { 0.5, 0.45, 0.6, 0.4, 0.35, 0.5, 0.3, 0.4 })
                    .acoustic(0.2).mono(2, 0.03).reverb(2.8, 0.3));
    l.push_back(P("Woodwinds", "Pan Flute").volume(-14.9).gen(0, T::Wind, "Pan Flute", 0.8).xs(0, { 0.6, 0.5, 0.7, 0.3, 0.15, 0.5, 0.6 })
                    .acoustic(0.25).poly(8).reverb(3.0, 0.35, 0.8, 0.5, 30));
    l.push_back(P("Woodwinds", "Clarinet").volume(-2.2).gen(0, T::Wind, "Clarinet", 0.85).xs(0, { 0.6, 0.5, 0.2, 0.3, 0.1, 0.5, 0.5 })
                    .acoustic(0.15).mono(2, 0.02).reverb(2.0, 0.22));
    l.push_back(P("Woodwinds", "Oboe").volume(-1.5).gen(0, T::Wind, "Oboe", 0.85).xs(0, { 0.6, 0.5, 0.15, 0.3, 0.2, 0.55, 0.4 })
                    .acoustic(0.15).mono(2, 0.02).reverb(2.0, 0.22));
    l.push_back(P("Woodwinds", "Tenor Saxophone").volume(-2.4).gen(0, T::Wind, "Saxophone", 0.85).pitch(0, -1).xs(0, { 0.65, 0.5, 0.3, 0.25, 0.3, 0.5, 0.45, 0.5, 0.15 })
                    .acoustic(0.15).mono(2, 0.04).mod(S::ModWheel, "A Control 9", 0.5).reverb(1.6, 0.2));
    l.push_back(P("Woodwinds", "Alto Saxophone").volume(-2.2).gen(0, T::Wind, "Saxophone", 0.85).xs(0, { 0.65, 0.55, 0.3, 0.25, 0.3, 0.5, 0.45, 0.55 })
                    .acoustic(0.15).mono(2, 0.04).mod(S::ModWheel, "A Control 9", 0.5).reverb(1.6, 0.2));
    l.push_back(P("Woodwinds", "Woodwind Choir").volume(-13.7).gen(0, T::Wind, "Flute", 0.55).gen(1, T::Wind, "Clarinet", 0.5).pitch(1, -1).gen(2, T::Wind, "Oboe", 0.35)
                    .acoustic(0.25).poly(10).reverb(2.6, 0.3));

    /* ---------------------------------------- Mallets & Bells ------------------------------------ */

    l.push_back(P("Mallets & Bells", "Marimba").volume(-11.9).gen(0, T::Mallet, "Marimba", 0.85).acoustic(0.6).poly(24).reverb(1.6, 0.2));
    l.push_back(P("Mallets & Bells", "Soft Marimba").volume(-11.1).gen(0, T::Mallet, "Marimba", 0.85).xs(0, { 0.25, 0.4, 0.7 }).acoustic(0.8).poly(24).reverb(2.2, 0.25));
    l.push_back(P("Mallets & Bells", "Vibraphone").volume(-11.8).gen(0, T::Mallet, "Vibraphone", 0.8).xs(0, { 0.45, 0.3, 0.6, -1, -1, 0.35, 0.5 })
                    .acoustic(0.5).poly(24).reverb(2.0, 0.22));
    l.push_back(P("Mallets & Bells", "Xylophone").volume(-11.1).gen(0, T::Mallet, "Xylophone", 0.8).pitch(0, 1).acoustic(0.3).poly(24).reverb(1.4, 0.18));
    l.push_back(P("Mallets & Bells", "Glockenspiel").volume(-8.4).gen(0, T::Mallet, "Glockenspiel", 0.75).pitch(0, 2).acoustic(2.0).poly(24).reverb(2.2, 0.25));
    l.push_back(P("Mallets & Bells", "Tubular Bells").volume(-13.5).gen(0, T::Mallet, "Tubular Bells", 0.75).acoustic(4.0).poly(16).reverb(3.5, 0.3));
    l.push_back(P("Mallets & Bells", "Church Bell").volume(-13.6).gen(0, T::Mallet, "Church Bell", 0.75).pitch(0, -1).acoustic(6.0).poly(8).reverb(5.0, 0.35, 1.0));
    l.push_back(P("Mallets & Bells", "Steel Drum").volume(-11.1).gen(0, T::Mallet, "Steel Drum", 0.8).acoustic(0.5).poly(16).reverb(1.4, 0.2));
    l.push_back(P("Mallets & Bells", "Kalimba").volume(-18.2).gen(0, T::Mallet, "Kalimba", 0.8).acoustic(0.8).poly(16).body(WoodenBox, 0.5, 0.35).reverb(1.6, 0.2));
    l.push_back(P("Mallets & Bells", "Crystal Bowl").volume(-9.6).gen(0, T::Mallet, "Crystal", 0.75).xs(0, { 0.2, 0.3, 0.9, -1, -1, 0.1, 0.2 })
                    .acoustic(5.0).poly(12).reverb(6.0, 0.4, 1.0, 0.3, 40));
    l.push_back(P("Mallets & Bells", "Gong").volume(-14.8).gen(0, T::Mallet, "Gong", 0.8).pitch(0, -2).acoustic(8.0).poly(4).reverb(5.0, 0.3, 1.0));
    l.push_back(P("Mallets & Bells", "FM Bells").volume(-7.9).fm(0, 3).op(0, 0, 1, 1, 0, 6.0, 0, 3.0, 0.3).op(0, 1, 3.5, Index(2.5), 0, 4.0, 0, 2.0, 0.7)
                    .op(0, 2, 2, 0.5, 0, 4.0, 0, 2.5, 0.3).op(0, 3, 2.82, Index(1.5), 0, 2.5, 0, 2.0, 0.7)
                    .noFilter().env(0, 0, 6.0, 0, 3.0, 0.5).reverb(3.0, 0.3).delay(QuarterD, 0.3, 0.15));
    l.push_back(P("Mallets & Bells", "Timpani").volume(-13.1).gen(0, T::Mallet, "Timpani", 0.9).pitch(0, -1).acoustic(2.0).poly(8).reverb(2.8, 0.3));
    l.push_back(P("Mallets & Bells", "Wood Block").volume(-6.7).gen(0, T::Mallet, "Wood Block", 0.9).acoustic(0.2).poly(8).reverb(0.8, 0.1));

    /* -------------------------------------- Guitar & Plucked ------------------------------------- */

    l.push_back(P("Guitar & Plucked", "Nylon Guitar").volume(-4.8).gen(0, T::String, "Nylon Guitar", 0.8).acoustic(0.25).poly(12)
                    .body(NylonGuitar, 0.5, 0.45).reverb(1.6, 0.18));
    l.push_back(P("Guitar & Plucked", "Steel Guitar").volume(-7.3).gen(0, T::String, "Steel Guitar", 0.8).acoustic(0.25).poly(12)
                    .body(SteelGuitar, 0.5, 0.45).reverb(1.6, 0.18));
    l.push_back(P("Guitar & Plucked", "Twelve String").volume(-10.3).gen(0, T::String, "Steel Guitar", 0.7).uni(0, 2, 0.06, 0.5).gen(1, T::String, "Steel Guitar", 0.4).pitch(1, 1)
                    .acoustic(0.25).poly(12).body(SteelGuitar, 0.55, 0.4).chorus(4, 0.15, 0.4, 0.3).reverb(1.8, 0.2));
    l.push_back(P("Guitar & Plucked", "Clean Electric").volume(-10.3).gen(0, T::String, "Electric Guitar", 0.8).xs(0, { 0.55, 0.2, 0.7, 0.45, 0.2, 0.2, 0.4, 0.4 })
                    .acoustic(0.2).poly(12).chorus(4, 0.3, 0.8, 0.5).reverb(1.4, 0.15));
    l.push_back(P("Guitar & Plucked", "Overdrive Guitar").volume(-1.4).gen(0, T::String, "Electric Guitar", 0.8).xs(0, { 0.7, 0.15, 1.0, 0.4 })
                    .acoustic(0.15).poly(8).drive(1, 0.7, -0.2).filter(0, F::LP12, 4500).eq(1, 3, 800, -2).delay(Eighth, 0.25, 0.12).reverb(1.2, 0.12));
    l.push_back(P("Guitar & Plucked", "Distortion Lead Guitar").volume(-0.3).gen(0, T::String, "Electric Guitar", 0.8).xs(0, { 0.75, 0.12, 1.0, 0.4 })
                    .acoustic(0.2).mono(2, 0.02).bend(12).drive(3, 0.6, -0.3).filter(0, F::LP12, 5000).delay(QuarterD, 0.35, 0.2).reverb(1.8, 0.2));
    l.push_back(P("Guitar & Plucked", "Harp").volume(-4.5).gen(0, T::String, "Harp", 0.85).acoustic(1.5).poly(24).body(Harp, 0.6, 0.45).reverb(2.5, 0.25));
    l.push_back(P("Guitar & Plucked", "Sitar").volume(-9.5).gen(0, T::String, "Sitar", 0.75).acoustic(0.4).poly(8).body(WoodenBox, 0.7, 0.35).reverb(1.8, 0.2));
    l.push_back(P("Guitar & Plucked", "Banjo").volume(-10.5).gen(0, T::String, "Banjo", 0.8).acoustic(0.2).poly(10).body(WoodenBox, 0.4, 0.3).reverb(1.0, 0.12));
    l.push_back(P("Guitar & Plucked", "Koto").volume(-6.7).gen(0, T::String, "Koto", 0.8).acoustic(0.4).poly(12).body(WoodenBox, 0.8, 0.4).reverb(2.0, 0.22));

    /* --------------------------------------------- Bass ------------------------------------------ */

    l.push_back(P("Bass", "Upright Bass").volume(-4.3).gen(0, T::String, "Bass", 0.9).xs(0, { 0.35, 0.3, 0.45, 0.7, 0.3, 0.4, 0.15 }).pitch(0, -1)
                    .acoustic(0.12).mono(1).body(DoubleBass, 0.5, 0.45).reverb(1.0, 0.1));
    l.push_back(P("Bass", "Finger Bass").volume(-4.2).gen(0, T::String, "Bass", 0.9).xs(0, { 0.45, 0.25, 0.8, 0.55, 0.3, 0.2, 0.1, 0.4 }).pitch(0, -1)
                    .acoustic(0.08).poly(4).eq(2, -2, 400, 0));
    l.push_back(P("Bass", "Fretless Bass").volume(-4.2).gen(0, T::String, "Bass", 0.9).xs(0, { 0.3, 0.3, 0.9, 0.7, 0.2, 0.1, 0.2, 0.3 }).pitch(0, -1)
                    .acoustic(0.12).mono(2, 0.06).chorus(4, 0.2, 0.5, 0.4));
    l.push_back(P("Bass", "Classic Mono Bass").volume(-5.4).gen(0, T::Analog, "Vintage", 0.6).xs(0, { Saw }).gen(1, T::Analog, "Vintage", 0.5).xs(1, { 1.0 }).pitch(1, -1, 0, 3)
                    .gen(2, T::Analog, "Vintage", 0.45).xs(2, { Saw }).pitch(2, -1, 0, -4)
                    .filter(0, F::Ladder24, 350, 0.2, 3.5, 0.5).env(1, 0.0, 0.26, 0.25, 0.1).env(0, 0.0, 0.3, 1.0, 0.06)
                    .mono(2, 0.02).analog(0.4).drive(0, 0.15));
    l.push_back(P("Bass", "Funk Bass").volume(-3.2).gen(0, T::Analog, "Classic", 0.55).xs(0, { 1.0 }).pitch(0, -1).gen(1, T::Analog, "Classic", 0.55).xs(1, { Saw })
                    .filter(0, F::Ladder24, 250, 0.45, 4.0, 0.3, 0, 0.4).env(1, 0, 0.15, 0.0, 0.1).env(0, 0, 0.3, 0.9, 0.06)
                    .mono(2, 0.04).drive(1, 0.3));
    l.push_back(P("Bass", "Acid Bass").volume(-1.7).gen(0, T::Analog, "Classic", 0.75).xs(0, { Saw }).pitch(0, -1)
                    .filter(0, F::Diode, 400, 0.75, 3.0, 0.2, 0.2, 0.4).env(1, 0, 0.25, 0.0, 0.1).env(0, 0, 0.9, 0.0, 0.05, 0.5)
                    .mono(2, 0.06).drive(1, 0.5, 0.1).delay(EighthD, 0.3, 0.18));
    l.push_back(P("Bass", "Acid Square").volume(-1.0).gen(0, T::Analog, "Classic", 0.75).xs(0, { 1.0 }).pitch(0, -1)
                    .filter(0, F::Diode, 300, 0.8, 3.5, 0.2, 0.3, 0.4).env(1, 0, 0.2, 0.0, 0.1).env(0, 0, 0.8, 0.0, 0.05, 0.5)
                    .mono(2, 0.06).drive(2, 0.45).delay(EighthD, 0.3, 0.15));
    l.push_back(P("Bass", "Reese Bass").volume(-4.1).gen(0, T::Analog, "Classic", 0.55).xs(0, { Saw }).pitch(0, -1).gen(1, T::Analog, "Classic", 0.55).xs(1, { Saw }).pitch(1, -1, 0, 15)
                    .gen(2, T::Analog, "Classic", 0.4).xs(2, { 0.0 }).pitch(2, -2)
                    .filter(0, F::Ladder24, 500, 0.1, 0.5, 0.3).env(0, 0.005, 0.3, 1.0, 0.15).mono(1).phaser(0.2, 0.6, 0.3, 0.35).drive(0, 0.25));
    l.push_back(P("Bass", "Sub Bass").volume(-1.1).gen(0, T::Analog, "Classic", 0.75).xs(0, { Saw, -1, -1, 0.7, 1.0 }).pitch(0, -1)
                    .filter(0, F::Ladder24, 300, 0.25, 3.0, 0.3).env(1, 0, 0.18, 0.1, 0.1).env(0, 0.002, 0.3, 1.0, 0.03).mono(1));
    l.push_back(P("Bass", "Pure Sine Sub").volume(-3.5).gen(0, T::Harmonic, "Soft", 0.8).xs(0, { 0.0, -1, -1, -1, -1, 0.0 }).pitch(0, -1).noFilter()
                    .env(0, 0.003, 0.3, 1.0, 0.08, 0.3).mono(1));
    l.push_back(P("Bass", "FM Slap Bass").volume(-4.1).fm(0, 3).xs(0, { 0.5 }).pitch(0, -1)
                    .op(0, 0, 1, 1, 0, 1.5, 0.4, 0.08, 0.3).op(0, 1, 1, Index(2.5), 0, 0.3, 0.2, 0.08, 0.8)
                    .op(0, 2, 3, 0.6, 0, 0.06, 0.0, 0.05, 0.6).op(0, 3, 1, Index(1.5), 0, 0.05, 0.0, 0.05, 0.6)
                    .noFilter().env(0, 0, 1.5, 0.4, 0.08).mono(1));
    l.push_back(P("Bass", "Boom 808").volume(-2.1).gen(0, T::Harmonic, "Soft", 0.85).xs(0, { 0.0, -1, -1, -1, -1, 0.0 }).pitch(0, -1).noFilter()
                    .env(0, 0.0, 1.8, 0.0, 0.15, 0.3).env(2, 0, 0.025, 0, 0.02).modSemis(S::Env3, "Pitch", 12).mono(2, 0.07).drive(0, 0.35));
    l.push_back(P("Bass", "Wobble Bass").volume(-0.7).gen(0, T::Analog, "Classic", 0.5).xs(0, { Saw }).uni(0, 4, 0.2).pitch(0, -1).gen(1, T::Analog, "Classic", 0.45).xs(1, { 1.0 }).pitch(1, -2)
                    .filter(0, F::Ladder24, 120, 0.35, 0, 0.2, 0.3).lfo(1, Sine, 2.0, 0, 0, Eighth).mod(S::Lfo2, "Filter 1 Cutoff", 0.5)
                    .env(0, 0.005, 0.3, 1.0, 0.1).mono(1).drive(0, 0.6, 0.1));
    l.push_back(P("Bass", "Polysynth Bass").volume(-7.9).gen(0, T::Analog, "Classic", 0.6).xs(0, { Saw }).gen(1, T::Analog, "Classic", 0.5).xs(1, { 1.0, 0.4 }).pitch(1, -1, 0, 5)
                    .filter(0, F::Ladder24, 500, 0.15, 2.5, 0.4).env(1, 0, 0.35, 0.2, 0.15).env(0, 0, 0.8, 0.7, 0.15)
                    .env(2, 0, 0.12, 0, 0.1).modSemis(S::Env3, "B Pitch", 3).poly(8));
    l.push_back(P("Bass", "Sequencer Bass").volume(-4.2).gen(0, T::Analog, "Classic", 0.5).xs(0, { Saw }).uni(0, 2, 0.12).gen(1, T::Analog, "Classic", 0.45).xs(1, { 1.0, 0.25 }).pitch(1, -1)
                    .filter(0, F::Ladder24, 700, 0.3, 2.0, 0.4).env(1, 0, 0.22, 0.0, 0.1).env(0, 0, 0.3, 0.0, 0.12)
                    .poly(8).delay(EighthD, 0.3, 0.25));

    /* --------------------------------------------- Leads ----------------------------------------- */

    l.push_back(P("Lead", "Classic Mono Lead").volume(-2.2).gen(0, T::Analog, "Vintage", 0.55).xs(0, { Saw }).gen(1, T::Analog, "Vintage", 0.5).xs(1, { Saw }).pitch(1, 0, 0, 6)
                    .gen(2, T::Analog, "Vintage", 0.45).xs(2, { Saw }).pitch(2, -1)
                    .filter(0, F::Ladder24, 1800, 0.25, 1.5, 0.7).env(1, 0.01, 0.4, 0.6, 0.2).env(0, 0.005, 0.3, 1.0, 0.12)
                    .mono(2, 0.08).wheelVibrato(25).analog(0.4).delay(QuarterD, 0.25, 0.15).reverb(1.5, 0.15));
    l.push_back(P("Lead", "Sync Lead").volume(-2.3).gen(0, T::Analog, "Classic", 0.65).xs(0, { Saw, -1, 0.15 }).gen(1, T::Analog, "Classic", 0.3).xs(1, { Saw }).pitch(1, -1)
                    .env(2, 0, 0.45, 0.15, 0.3).mod(S::Env3, "A Control 3", 0.5).mod(S::ModWheel, "A Control 3", 0.3)
                    .filter(0, F::LP12, 3000, 0.1, 0.5, 0.5).env(0, 0.003, 0.3, 1.0, 0.15).mono(2, 0.04).delay(EighthD, 0.3, 0.18).reverb(1.4, 0.15));
    l.push_back(P("Lead", "Square Lead").volume(-5.1).gen(0, T::Analog, "Classic", 0.6).xs(0, { 1.0 }).gen(1, T::Analog, "Classic", 0.3).xs(1, { 1.0 }).pitch(1, -1)
                    .filter(0, F::LP12, 2500, 0.1, 0.5, 0.5).env(0, 0.005, 0.3, 1.0, 0.15).mono(2, 0.04)
                    .lfo(0, Sine, 5.5, 0.4).modSemis(S::Lfo1, "Pitch", 0.2).delay(QuarterD, 0.25, 0.15).reverb(1.4, 0.15));
    l.push_back(P("Lead", "Supersaw Lead").volume(-10.2).gen(0, T::Analog, "Supersaw", 0.6).uni(0, 7, 0.35, 0.8).gen(1, T::Analog, "Classic", 0.35).xs(1, { Saw }).pitch(1, -1)
                    .filter(0, F::LP12, 8000, 0.05, 0, 0.3).env(0, 0.003, 0.3, 1.0, 0.35).wheelVibrato(20)
                    .delay(EighthD, 0.35, 0.25).reverb(2.5, 0.25));
    l.push_back(P("Lead", "Portamento Lead").volume(-3.0).gen(0, T::Analog, "Classic", 0.55).xs(0, { Saw }).gen(1, T::Analog, "Classic", 0.45).xs(1, { 1.0 }).pitch(1, -1)
                    .gen(2, T::Analog, "Classic", 0.25).xs(2, { Saw }).pitch(2, 1)
                    .filter(0, F::Ladder24, 2500, 0.3, 0.8, 0.6).env(0, 0.005, 0.3, 1.0, 0.4).mono(1, 0.3).wheelVibrato(25).reverb(1.8, 0.2));
    l.push_back(P("Lead", "Hoover").volume(-11.0).gen(0, T::Analog, "Classic", 0.45).xs(0, { Saw }).uni(0, 4, 0.5).gen(1, T::Analog, "Classic", 0.4).xs(1, { 1.0, 0.5 }).pitch(1, -1).uni(1, 3, 0.4)
                    .gen(2, T::Analog, "Classic", 0.3).xs(2, { 1.0 }).pitch(2, -2)
                    .lfo(1, Sine, 6.0, 0, 1).mod(S::Lfo2, "B Control 2", 0.3).env(2, 0, 0.15, 0, 0.4).modSemis(S::Env3, "Pitch", -3)
                    .filter(0, F::LP12, 5000).env(0, 0.003, 0.3, 1.0, 0.4).mono(1, 0.1).chorus(5, 0.5, 0.4).drive(0, 0.2));
    l.push_back(P("Lead", "Screaming Lead").volume(-3.1).gen(0, T::Analog, "Vintage", 0.55).xs(0, { Saw }).gen(1, T::Analog, "Vintage", 0.5).xs(1, { 1.0 }).pitch(1, 0, 0, 5)
                    .filter(0, F::MS20LP, 600, 0.65, 2.0, 0.4, 0.3).env(1, 0.01, 0.5, 0.4, 0.2).mod(S::ModWheel, "Filter 1 Cutoff", 0.3)
                    .env(0, 0.005, 0.3, 1.0, 0.2).mono(2, 0.05).drive(1, 0.6).phaser(0.3, 0.6, 0.4, 0.35).reverb(1.2, 0.12));
    l.push_back(P("Lead", "Sweep Lead").volume(-1.7).gen(0, T::Analog, "Classic", 0.5).xs(0, { Saw }).pitch(0, -1).gen(1, T::Analog, "Classic", 0.5).xs(1, { Saw }).pitch(1, -1, 0, 10)
                    .gen(2, T::Analog, "Classic", 0.3).xs(2, { Saw }).pitch(2, -2)
                    .filter(0, F::Ladder24, 150, 0.6, 4.0, 0.4).env(1, 1.2, 1.5, 0.4, 1.0).lfo(1, Sine, 0.3).mod(S::Lfo2, "Filter 1 Cutoff", 0.05)
                    .env(0, 0.05, 0.3, 1.0, 0.8).mono(1, 0.15).reverb(2.5, 0.25));
    l.push_back(P("Lead", "Whistle").volume(-3.7).gen(0, T::Harmonic, "Soft", 0.7).xs(0, { 0.0, -1, -1, -1, -1, 0.0 }).gen(1, T::Noise, "White", 0.1).xs(1, { -1, 1.0, 0.8 })
                    .noFilter().env(0, 0.04, 0.3, 1.0, 0.2).lfo(0, Sine, 5.8, 0.25).modSemis(S::Lfo1, "Pitch", 0.18).mono(2, 0.05).reverb(2.0, 0.25));
    l.push_back(P("Lead", "Wavetable Lead").volume(-1.2).gen(0, T::Wavetable, "Sync Sweep", 0.6).xs(0, { 0.2 }).uni(0, 3, 0.2).mod(S::Env2, "A Control 1", 0.6).mod(S::ModWheel, "A Control 1", 0.4)
                    .env(1, 0.0, 0.6, 0.3, 0.3).filter(0, F::LP12, 6000, 0.1).env(0, 0.003, 0.3, 1.0, 0.25).mono(2, 0.04)
                    .delay(EighthD, 0.3, 0.2).reverb(1.8, 0.2));
    l.push_back(P("Lead", "Chiptune").volume(2.3).gen(0, T::Analog, "Classic", 0.55).xs(0, { 1.0, 0.25 }).noFilter().env(0, 0, 0.3, 1.0, 0.05)
                    .lfo(0, Square, 15.0).modSemis(S::Lfo1, "Pitch", 0.0, S::ModWheel).mono(1).set(Param::Analog, 0.0));
    l.push_back(P("Lead", "Theremin").volume(-4.2).gen(0, T::Harmonic, "Soft", 0.7).xs(0, { 0.1, -1, -1, -1, -1, 0.1 }).noFilter()
                    .env(0, 0.15, 0.3, 1.0, 0.4).lfo(0, Sine, 6.2, 0.2).modSemis(S::Lfo1, "Pitch", 0.3).mono(2, 0.25, 1).reverb(2.5, 0.3));

    /* ---------------------------------------------- Pads ----------------------------------------- */

    l.push_back(P("Pad", "Chorus Pad").volume(-4.9).gen(0, T::Analog, "Classic", 0.55).xs(0, { Saw, -1, -1, 0.3 }).gen(1, T::Analog, "Classic", 0.45).xs(1, { 1.0, 0.5 })
                    .lfo(1, Triangle, 0.6, 0, 1).mod(S::Lfo2, "B Control 2", 0.35)
                    .filter(0, F::Ladder24, 1600, 0.15, 0.6, 0.4).filter(1, F::HP12, 100).env(1, 0.6, 1.0, 0.8, 1.5)
                    .env(0, 0.45, 0.5, 1.0, 1.5).chorus(1, 0.6).reverb(3.0, 0.3));
    l.push_back(P("Pad", "Warm Analog Pad").volume(-7.5).gen(0, T::Analog, "Vintage", 0.5).xs(0, { Saw }).gen(1, T::Analog, "Vintage", 0.5).xs(1, { Saw }).pitch(1, 0, 0, 6)
                    .filter(0, F::LP12, 1200, 0.15, 1.0, 0.4).env(1, 0.9, 2.0, 0.7, 1.8).lfo(1, Sine, 0.2, 0, 2).mod(S::Lfo2, "Filter 1 Cutoff", 0.05)
                    .env(0, 0.7, 0.5, 1.0, 1.8).chorus(4, 0.3).reverb(3.0, 0.3));
    l.push_back(P("Pad", "Glass Pad").volume(-9.3).fm(0, 3).op(0, 0, 1, 1, 0.8, 1.5, 0.6, 2.5, 0.2).op(0, 1, 3, Index(1.2), 0.5, 1.5, 0.4, 2.5, 0.5)
                    .op(0, 2, 2, 0.5, 0.9, 2, 0.7, 2.5, 0.2).op(0, 3, 4, Index(0.6), 0.5, 2, 0.4, 2.5, 0.5)
                    .gen(1, T::Analog, "Classic", 0.2).xs(1, { Saw }).pitch(1, 1).gen(2, T::Harmonic, "Soft", 0.25).xs(2, { 0.6 })
                    .filter(0, F::LP12, 6000).env(0, 0.9, 0.5, 1.0, 2.5).chorus(4, 0.3).delay(QuarterD, 0.4, 0.2).reverb(4.0, 0.4));
    l.push_back(P("Pad", "Cinematic Pad").volume(-4.0).gen(0, T::Analog, "Supersaw", 0.6).uni(0, 5, 0.25)
                    .filter(0, F::Ladder24, 900, 0.1, 1.5, 0.4).env(1, 2.5, 3.0, 0.7, 3.0).env(0, 1.2, 0.5, 1.0, 3.0)
                    .reverb(6.0, 0.45, 1.0, 0.4, 30));
    l.push_back(P("Pad", "Ambient Evolver").volume(-4.1).gen(0, T::Wavetable, "Spectral Comb", 0.5).gen(1, T::Wavetable, "Glass", 0.4).pitch(1, 0, 7)
                    .lfo(1, Sine, 0.05, 0, 1).lfo(2, SmoothRandom, 0.15, 0, 1).mod(S::Lfo2, "A Control 1", 0.45).mod(S::Lfo3, "B Control 1", 0.4)
                    .gen(2, T::Noise, "Pink", 0.05).filter(0, F::LP12, 5000).env(0, 2.5, 0.5, 1.0, 5.0)
                    .delay(Half, 0.5, 0.25).reverb(10.0, 0.5, 1.0, 0.4, 50));
    l.push_back(P("Pad", "Choir Pad").volume(-17.8).gen(0, T::Analog, "Classic", 0.5).xs(0, { Saw }).uni(0, 5, 0.2).gen(1, T::Analog, "Classic", 0.3).xs(1, { 1.0, 0.3 }).pitch(1, -1)
                    .filter(0, F::Formant, 1000, 0.5).morph(0, 0.0).lfo(1, Triangle, 0.12, 0, 1).mod(S::Lfo2, "Filter 1 Morph", 0.3)
                    .lfo(0, Sine, 5.0).modSemis(S::Lfo1, "Pitch", 0.1).env(0, 0.5, 0.5, 1.0, 1.5).chorus(3, 0.4).reverb(3.5, 0.35));
    l.push_back(P("Pad", "Bell Pad").volume(-4.6).fm(0, 3).op(0, 0, 1, 1, 0, 2.5, 0, 2.0, 0.3).op(0, 1, 3.5, Index(2.0), 0, 0.6, 0.0, 2.0, 0.7)
                    .op(0, 2, 1, 0.6, 0.4, 2.0, 0.8, 2.0, 0.2).op(0, 3, 1, Index(0.3), 0, 2.0, 0.5, 2.0, 0.3)
                    .gen(1, T::Analog, "Classic", 0.25).xs(1, { Saw }).uni(1, 3, 0.2).gen(2, T::Harmonic, "Soft", 0.2).xs(2, { 0.0, -1, -1, -1, -1, 0.0 }).pitch(2, 1)
                    .filter(0, F::LP12, 5000).env(0, 0.3, 0.5, 1.0, 2.0).chorus(4, 0.3).delay(QuarterD, 0.35, 0.2).reverb(4.0, 0.35));
    l.push_back(P("Pad", "Dark Drone").volume(4.6).gen(0, T::Analog, "Vintage", 0.5).xs(0, { Saw }).pitch(0, -1).uni(0, 4, 0.2).gen(1, T::Noise, "Brown", 0.15)
                    .filter(0, F::Ladder24, 400, 0.4).lfo(1, SmoothRandom, 0.1, 0, 2).mod(S::Lfo2, "Filter 1 Cutoff", 0.1)
                    .env(0, 3.0, 0.5, 1.0, 5.0).reverb(12.0, 0.5, 1.0, 0.6, 60));
    l.push_back(P("Pad", "Shimmer Strings").volume(-8.1).gen(0, T::Harmonic, "Saw", 0.5).xs(0, { 0.4, -1, -1, -1, -1, 1.0, -1, 0.6, 0.8 }).uni(0, 1, 0)
                    .gen(1, T::Analog, "Supersaw", 0.3).uni(1, 7, 0.25).pitch(1, 1).filter(0, F::LP12, 7000).env(0, 0.8, 0.5, 1.0, 2.5)
                    .chorus(3, 0.5).reverb(5.0, 0.4, 1.0, 0.3, 30));
    l.push_back(P("Pad", "Pipe Dream").volume(-5.7).gen(0, T::Organ, "Pipe", 0.5).drawbars(0, "008808000").gen(1, T::Wavetable, "Vocal Choir", 0.35).xs(1, { 0.4 })
                    .noFilter().env(0, 0.6, 0.5, 1.0, 2.0).reverb(6.0, 0.45, 1.0, 0.4, 40));

    /* ------------------------------------------ Plucks & Stabs ----------------------------------- */

    l.push_back(P("Pluck & Stab", "Synth Pluck").volume(-1.1).gen(0, T::Analog, "Classic", 0.55).xs(0, { Saw }).uni(0, 3, 0.2).gen(1, T::Analog, "Classic", 0.3).xs(1, { 1.0 }).pitch(1, 1)
                    .filter(0, F::Ladder24, 400, 0.2, 4.0, 0.5, 0, 0.5).env(1, 0, 0.18, 0, 0.18).env(0, 0, 0.4, 0, 0.3)
                    .delay(EighthD, 0.35, 0.3).reverb(1.8, 0.2));
    l.push_back(P("Pluck & Stab", "Rave Stab").volume(-5.9).gen(0, T::Analog, "Classic", 0.5).xs(0, { Saw }).uni(0, 2, 0.3).gen(1, T::Analog, "Classic", 0.5).xs(1, { 1.0 }).pitch(1, -1)
                    .filter(0, F::Ladder24, 900, 0.3, 2.5, 0.3).env(1, 0, 0.22, 0.1, 0.15).env(0, 0, 0.5, 0, 0.2).reverb(1.6, 0.2));
    l.push_back(P("Pluck & Stab", "Pluck Arp").volume(1.2).gen(0, T::Analog, "Classic", 0.6).xs(0, { 0.6, 0.3 }).filter(0, F::Ladder24, 600, 0.35, 3.5, 0.5)
                    .env(1, 0, 0.15, 0, 0.12).env(0, 0, 0.3, 0, 0.2).delay(Sixteenth, 0.45, 0.3).reverb(1.4, 0.18));
    l.push_back(P("Pluck & Stab", "Marimba Pluck").volume(-5.5).fm(0, 3).op(0, 0, 1, 1, 0, 0.6, 0, 0.3, 0.3).op(0, 1, 4, Index(1.2), 0, 0.08, 0, 0.1, 0.7)
                    .op(0, 2, 1, 0.5, 0, 0.4, 0, 0.3, 0.3).op(0, 3, 10, Index(0.5), 0, 0.03, 0, 0.05, 0.7)
                    .noFilter().env(0, 0, 0.6, 0, 0.3).delay(EighthD, 0.3, 0.2).reverb(1.2, 0.15));
    l.push_back(P("Pluck & Stab", "Kalimba Keys").volume(-10.5).gen(0, T::Mallet, "Kalimba", 0.8).xs(0, { 0.6, 0.2 }).acoustic(0.6).delay(QuarterD, 0.3, 0.2).reverb(1.6, 0.2));
    l.push_back(P("Pluck & Stab", "Harp Glide").volume(-4.3).gen(0, T::String, "Harp", 0.8).acoustic(1.5).delay(Eighth, 0.4, 0.25).reverb(3.0, 0.35));
    l.push_back(P("Pluck & Stab", "Wavetable Pluck").volume(-3.7).gen(0, T::Wavetable, "Harmonic Sweep", 0.6).mod(S::Env2, "A Control 1", 0.8).env(1, 0, 0.25, 0, 0.2)
                    .filter(0, F::LP12, 9000).env(0, 0, 0.5, 0, 0.3).delay(EighthD, 0.35, 0.25).reverb(1.6, 0.2));

    /* ----------------------------------------- Choir & Voice ------------------------------------- */

    l.push_back(P("Choir & Voice", "Choir Aah").volume(-13.5).gen(0, T::Analog, "Classic", 0.5).xs(0, { Saw }).uni(0, 8, 0.2).gen(1, T::Noise, "Pink", 0.04)
                    .filter(0, F::Formant, 1000, 0.7).morph(0, 0.0).lfo(0, Sine, 5.0).modSemis(S::Lfo1, "Pitch", 0.1)
                    .env(0, 0.35, 0.5, 1.0, 1.0).chorus(3, 0.3).reverb(3.5, 0.35));
    l.push_back(P("Choir & Voice", "Choir Ooh").volume(-17.4).gen(0, T::Analog, "Classic", 0.5).xs(0, { 0.6 }).uni(0, 8, 0.2)
                    .filter(0, F::Formant, 900, 0.7).morph(0, 1.0).lfo(0, Sine, 5.0).modSemis(S::Lfo1, "Pitch", 0.1)
                    .env(0, 0.4, 0.5, 1.0, 1.2).chorus(3, 0.3).reverb(3.5, 0.35));
    l.push_back(P("Choir & Voice", "Vocal Wavetable").volume(-7.3).gen(0, T::Wavetable, "Vocal Choir", 0.6).uni(0, 4, 0.15).lfo(1, Triangle, 0.15, 0, 1)
                    .mod(S::Lfo2, "A Control 1", 0.4).mod(S::ModWheel, "A Control 1", 0.4).noFilter().env(0, 0.3, 0.5, 1.0, 1.2).reverb(3.0, 0.3));
    l.push_back(P("Choir & Voice", "Talking Synth").volume(-18.0).gen(0, T::Analog, "Classic", 0.6).xs(0, { Saw }).filter(0, F::Formant, 1000, 0.8)
                    .mod(S::ModWheel, "Filter 1 Morph", 1.0).env(0, 0.01, 0.3, 1.0, 0.2).mono(2, 0.06).reverb(1.4, 0.15));

    /* ------------------------------------------- FX & Drums -------------------------------------- */

    l.push_back(P("FX & Drums", "Riser").volume(-8.9).gen(0, T::Noise, "White", 0.4).gen(1, T::Analog, "Supersaw", 0.4).uni(1, 7, 0.6)
                    .filter(0, F::BP12, 200, 0.4, 6.0).env(1, 8.0, 1.0, 1.0, 1.0).env(2, 8.0, 1.0, 1.0, 1.0).modSemis(S::Env3, "Pitch", 12)
                    .env(0, 0.5, 0.5, 1.0, 1.0).reverb(5.0, 0.4));
    l.push_back(P("FX & Drums", "Laser Zap").volume(-4.2).gen(0, T::Analog, "Classic", 0.6).xs(0, { 1.0 }).env(2, 0, 0.12, 0, 0.1).modSemis(S::Env3, "Pitch", 48)
                    .noFilter().env(0, 0, 0.25, 0, 0.1).delay(Sixteenth, 0.4, 0.25));
    l.push_back(P("FX & Drums", "Analog Kick").volume(-3.4).gen(0, T::Harmonic, "Soft", 0.9).xs(0, { 0.0, -1, -1, -1, -1, 0.0 }).keyTrack(0, 0).pitch(0, -2, 7)
                    .env(2, 0, 0.04, 0, 0.04).modSemis(S::Env3, "Pitch", 24).noFilter().env(0, 0, 0.5, 0, 0.1, 0.5).drive(0, 0.3));
    l.push_back(P("FX & Drums", "Analog Snare").volume(-3.7).gen(0, T::Harmonic, "Soft", 0.5).xs(0, { 0.0, -1, -1, -1, -1, 0.05 }).keyTrack(0, 0).pitch(0, -1, 7)
                    .gen(1, T::Noise, "White", 0.7).env(2, 0, 0.03, 0, 0.03).modSemis(S::Env3, "A Pitch", 12)
                    .filter(0, F::HP12, 900, 0.1).route(0, 3).env(0, 0, 0.18, 0, 0.12, 0.5).reverb(1.2, 0.15));
    l.push_back(P("FX & Drums", "Electronic Tom").volume(-9.1).gen(0, T::Harmonic, "Soft", 0.8).xs(0, { 0.0, -1, -1, -1, -1, 0.0 }).gen(1, T::Noise, "Pink", 0.25)
                    .env(2, 0, 0.25, 0, 0.2).modSemis(S::Env3, "Pitch", 9).noFilter().env(0, 0, 0.6, 0, 0.2, 0.5).reverb(1.4, 0.2));
    l.push_back(P("FX & Drums", "Cowbell").volume(-4.1).gen(0, T::Analog, "Classic", 0.5).xs(0, { 1.0 }).keyTrack(0, 0).pitch(0, 0, 1)
                    .gen(1, T::Analog, "Classic", 0.5).xs(1, { 1.0 }).keyTrack(1, 0).pitch(1, 0, 8)
                    .filter(0, F::BP12, 2600, 0.4).env(0, 0, 0.35, 0, 0.1).curves(0, 0, 0.8));
    l.push_back(P("FX & Drums", "Hi-Hat").volume(-0.8).gen(0, T::Noise, "White", 0.8).filter(0, F::HP12, 7000, 0.2).env(0, 0, 0.08, 0, 0.05, 0.6).poly(4));
    l.push_back(P("FX & Drums", "Wind").volume(-3.9).gen(0, T::Noise, "Pink", 0.8).filter(0, F::BP12, 800, 0.6).lfo(1, SmoothRandom, 0.3, 0, 2)
                    .mod(S::Lfo2, "Filter 1 Cutoff", 0.15).mod(S::ModWheel, "Filter 1 Cutoff", 0.2).env(0, 1.5, 0.5, 1.0, 2.5).reverb(4.0, 0.3));
    l.push_back(P("FX & Drums", "Ocean").volume(-1.6).gen(0, T::Noise, "Pink", 0.8).filter(0, F::LP12, 1200, 0.1).lfo(1, Sine, 0.08, 0, 2)
                    .mod(S::Lfo2, "Filter 1 Cutoff", 0.2).mod(S::Lfo2, "Volume", 0.4).env(0, 2.0, 0.5, 1.0, 3.0).reverb(6.0, 0.4));
    l.push_back(P("FX & Drums", "Vinyl Crackle").volume(6.0).gen(0, T::Noise, "Crackle", 0.8).filter(0, F::BP12, 2500, 0.1).env(0, 0.1, 0.5, 1.0, 0.5).poly(1));

    std::vector<Preset> out;
    out.reserve(l.size());

    for (P &p : l)
        out.push_back(std::move(p.p));

    return out;
}

}

const std::vector<Preset> &Presets()
{
    static const std::vector<Preset> presets { Make() };
    return presets;
}

void ApplyPreset(Params &params, const Preset &preset)
{
    params.reset();

    // The types first: their controls' defaults, then the preset's values over them
    for (const auto &[index, value] : preset.values)
        for (int g = 0; g < Gens; g++)
            if (index == Param::Gen(g, GP::Type))
            {
                params.set(index, value);
                ApplyTypeDefaults(params, g);
            }

    for (const auto &[index, value] : preset.values)
        params.set(index, value);
}

}
