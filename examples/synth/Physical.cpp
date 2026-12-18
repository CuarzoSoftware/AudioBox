/*
 * AudioBox Synth: the physical models.
 *
 *  - String: extended Karplus-Strong (Jaffe & Smith). Each string is a loop with a Thiran fractional
 *    delay, Välimäki's one-pole loss filter fitted to two decay times, and Rauhala & Välimäki's
 *    dispersion allpasses for stiffness, its length corrected for their phase delays at the
 *    fundamental. Two polarizations, slightly detuned, decay at different rates. The pluck is a
 *    smoothed impulse plus noise; the pick position and the pickups are comb filters read from the
 *    loop itself. Tension modulation bends hard plucks down to pitch.
 *  - Bowed: McIntyre, Schumacher & Woodhouse's bowed string as in STK's Bowed (a friction table at
 *    the bow, the string's two sides as delay lines), with delayed, jittered vibrato and the
 *    instrument's body as resonant modes (air, wood, the bridge hill).
 *  - Wind: STK's clarinet (reed table), flute (jet), saxophone (a conical bore of two lines) and brass
 *    (a lip resonance), blown by a breath envelope with noise, vibrato and growl.
 *  - Mallet: modal synthesis, up to 24 decaying resonators per player excited by a half-sine contact
 *    force whose length follows the mallet's hardness and the velocity (Hertz contact).
 *  - Piano: a nonlinear felt hammer (Chaigne & Askenfelt, Stulov: F = K·u^p, its mass, the string's
 *    impedance) strikes one to three unison strings, each with two polarizations (a prompt and an
 *    aftersound decay, Weinreich), all string parameters interpolated across the keyboard. Dampers,
 *    the key's knock and the damper's thud.
 *  - Electric Piano: a tine (or a reed) as modes with its fast-decaying overtones, read through the
 *    pickup's nonlinearity (magnetic for tines, electrostatic for reeds), then a preamp.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Voice.h"

namespace Synth
{

using namespace Dsp;

/* ---------------------------------------------- Loops -------------------------------------------- */

void StringLoop::design(double f0, double rate, double t60, double highHz, double t60High, double B, int maxSections) noexcept
{
    const double w0 { TwoPi * f0 / rate };
    loss.design(f0, t60, TwoPi * std::min(highHz, rate * 0.45) / rate, t60High);
    sections = B > 1.5e-5 ? maxSections : 0;
    double a { 0.0 }, total { 0.0 };

    for (;;)
    {
        a = sections ? DispersionCoefficient(B, f0, sections, rate) : 0.0;
        total = rate / f0 - loss.delay(w0) - sections * AllpassDelay(a, w0);

        if (total >= 3.0 || sections == 0)
            break;

        sections /= 2;
    }

    for (int i = 0; i < sections; i++)
        disp[i].a = float(a);

    thiran.design(std::max(total, 1.6), w0);
    thiran.n = std::min(thiran.n, line.mask - 2);
}

void StringLoop::clear() noexcept
{
    line.clear();
    thiran.ap.clear();
    loss.clear();

    for (Allpass1 &d : disp)
        d.clear();

    mute = 1.f;
    last = 0.f;
}

namespace
{

/// A key's value interpolated over a table of keys.
double KeyTable(const double *keys, const double *values, int count, double key) noexcept
{
    if (key <= keys[0])
        return values[0];

    for (int i = 1; i < count; i++)
        if (key <= keys[i])
        {
            const double t { (key - keys[i - 1]) / (keys[i] - keys[i - 1]) };
            return values[i - 1] + (values[i] - values[i - 1]) * t;
        }

    return values[count - 1];
}

float PanL(float pan) noexcept { return std::cos((pan + 1.f) * 0.25f * float(Pi)) * 1.41421f; }
float PanR(float pan) noexcept { return std::sin((pan + 1.f) * 0.25f * float(Pi)) * 1.41421f; }

/* ------------------------------------------ Plucked strings -------------------------------------- */

struct PluckModel
{
    double B, t60, hiRatio, cut, noise, tension, pickup, buzz, thunk;
};

constexpr PluckModel PluckModels[10] {
    { 1e-5, 3.5, 0.10, 2200, 0.15, 3, 0, 0, 0 },     // Nylon
    { 3e-5, 6.0, 0.25, 5500, 0.35, 7, 0, 0, 0 },     // Steel
    { 3e-5, 8.0, 0.30, 4000, 0.20, 5, 0.12, 0, 0 },  // Electric
    { 1.2e-4, 9.0, 0.15, 1800, 0.20, 9, 0.18, 0, 0 },// Bass
    { 1e-5, 6.0, 0.15, 1600, 0.03, 2, 0, 0, 0 },     // Harp
    { 1e-5, 4.5, 0.45, 9000, 0.40, 0, 0, 0, 1 },     // Harpsichord
    { 2e-5, 2.5, 0.35, 7000, 0.30, 0, 0.10, 0, 1 },  // Clavinet
    { 1e-5, 6.0, 0.50, 6500, 0.25, 4, 0, 0.6, 0 },   // Sitar
    { 2e-5, 2.2, 0.35, 7000, 0.40, 6, 0, 0, 0 },     // Banjo
    { 2e-5, 4.0, 0.30, 4500, 0.25, 12, 0, 0, 0 },    // Koto
};

const PluckModel &Pluck(int model) noexcept { return PluckModels[std::clamp(model, 0, 9)]; }

}

void GenState::startPluck(const GenCtx &ctx, bool legato) noexcept
{
    PluckState &s { pluck };
    const PluckModel &m { Pluck(ctx.model) };
    const int players { std::clamp(ctx.unison, 1, MaxPlayers) };
    layoutUnison(ctx, players, false);

    if (!legato)
        for (int p = 0; p < MaxPlayers; p++)
            for (int pol = 0; pol < 2; pol++)
            {
                s.loop[p][pol].line.attach(line(p * 2 + pol), lineSize);
                s.loop[p][pol].clear();
            }

    const float hardness { ctx.x[0] };
    const double cut { m.cut * std::exp2((hardness - 0.5) * 3.0) * (0.5 + 0.5 * ctx.velocity) };
    s.excCoef = float(std::exp(-TwoPi * std::min(cut, ctx.rate * 0.45) / ctx.rate));

    for (int p = 0; p < MaxPlayers; p++)
    {
        s.excImpulse[p] = 1.f;
        s.exc1[p] = s.exc2[p] = 0.f;
        s.noiseEnv[p] = float(m.noise) * ctx.x[5] * 2.f;
        // A strum: the other players a little later
        s.startDelay[p] = p == 0 ? 0 : int(ctx.rate * (0.004 + 0.012 * rng.uni()) * p);
    }

    s.designedNote = -1000.0;
    s.muteNow = s.muteTarget = 1.f;
    s.released = false;
    s.thunk = 0.f;
    s.thunkLp.lowpass(700.0, ctx.rate);
}

void GenState::renderPluck(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    PluckState &s { pluck };
    const PluckModel &m { Pluck(ctx.model) };
    const float *x { ctx.x };
    const double rate { ctx.rate };
    const int players { std::min(unison, MaxPlayers) };

    // The string's tension settles: hard plucks start sharp
    const double tensionCents { m.tension * ctx.velocity * ctx.velocity * std::exp(-ctx.time / 0.08) };
    const double note { ctx.note1 + tensionCents / 100.0 };

    if (std::abs(note - s.designedNote) > 0.005)
    {
        s.designedNote = note;
        const double decay { XValue(XInfo(GenType::String, 2), x[2]) };
        const double B { m.B * std::pow(10.0, (x[4] - 0.2) * 2.5) };

        for (int p = 0; p < players; p++)
        {
            const double f0 { NoteHz(note + uniCents[p] / 100.0) };
            const double t60 { m.t60 * std::pow(220.0 / f0, 0.45) * decay };
            const double high { std::clamp(f0 * 5.0, 2500.0, rate * 0.4) };
            const double t60High { t60 * m.hiRatio * (1.6 - x[3] * 1.2) };
            const int sections { f0 < 300.0 ? 4 : 2 };
            s.loop[p][0].design(f0, rate, t60, high, t60High, B, sections);
            s.loop[p][1].design(f0 * std::exp2(0.25 / 1200.0), rate, t60 * 0.6, high, t60High * 0.6, B, sections);
        }
    }

    if (s.released)
    {
        const double muteSeconds { XValue(XInfo(GenType::String, 6), x[6]) * (ctx.model == 6 ? 0.15 : 1.0) };
        s.muteTarget = float(std::pow(10.0, -3.0 / (muteSeconds * rate)));

        if (m.thunk > 0.0 && s.thunk == 0.f)
            s.thunk = ctx.velocity * 0.6f + 0.2f;
    }

    const float beta { float(XValue(XInfo(GenType::String, 1), x[1]) / 100.0) };
    const float pickup { float(m.pickup) * (0.5f + x[7]) };
    const float buzz { float(m.buzz) * (0.4f + x[7] * 1.2f) };
    const float c { s.excCoef }, gain { 0.7f + 0.3f * ctx.velocity };
    const float noiseDecay { float(std::exp(-1.0 / (0.003 * rate))) }, thunkDecay { float(std::exp(-1.0 / (0.03 * rate))) };
    float pl[MaxPlayers], pr[MaxPlayers];

    for (int p = 0; p < players; p++)
    {
        pl[p] = PanL(uniPan[p]) * uniGain[p];
        pr[p] = PanR(uniPan[p]) * uniGain[p];
    }

    for (int i = 0; i < n; i++)
    {
        s.muteNow += (s.muteTarget - s.muteNow) * 0.002f;
        float outL { 0.f }, outR { 0.f };

        for (int p = 0; p < players; p++)
        {
            StringLoop &h { s.loop[p][0] }, &v { s.loop[p][1] };
            float ex { 0.f };

            if (s.startDelay[p] > 0)
                s.startDelay[p]--;
            else
            {
                // A smoothed impulse (the pick's hardness) and noise (the pick on the string)
                s.exc1[p] = s.excImpulse[p] * (1.f - c) + c * s.exc1[p];
                s.exc2[p] = s.exc1[p] * (1.f - c) + c * s.exc2[p];
                s.excImpulse[p] = 0.f;
                ex = (s.exc2[p] * 30.f + rng.bi() * s.noiseEnv[p] * 1.2f) * gain * ctx.velocity;
                s.noiseEnv[p] *= noiseDecay;
            }

            h.mute = v.mute = s.muteNow;
            float hin { ex };

            if (buzz > 0.f)
            {
                // The sitar's bridge: the string touching it as it swings up
                const float over { h.last - 0.02f };
                hin -= over > 0.f ? over * buzz * 0.5f : 0.f;
            }

            const float yh { h.run(hin) }, yv { v.run(ex * 0.35f) };
            const int N { h.thiran.n };
            const int pick { std::max(1, int(float(N) * beta)) };
            float y { (yh - h.line.tap(pick + 1)) + (yv - v.line.tap(pick + 1)) * 0.8f };

            if (pickup > 0.f)
            {
                const int pu { std::max(1, int(float(N) * pickup)) };
                y = y - 0.7f * ((h.line.tap(pu) - h.line.tap(pu + pick)));
            }

            outL += y * pl[p];
            outR += y * pr[p];
        }

        if (s.thunk > 1e-4f)
        {
            const float t { s.thunkLp.lp(rng.bi()) * s.thunk * 0.6f };
            outL += t;
            outR += t;
            s.thunk *= thunkDecay;
        }

        L[i] += outL * 0.5f;
        R[i] += outR * 0.5f;
    }
}

/* ------------------------------------------ Bowed strings ---------------------------------------- */

namespace
{

struct BodyMode { double f, q, gain; };

struct BowModel
{
    BodyMode modes[8];
    double hillHz, hillDb, lowpassHz, vibratoScale;
};

constexpr BowModel BowModels[4] {
    { { { 275, 18, 1.0 }, { 410, 25, 0.6 }, { 470, 30, 0.9 }, { 550, 30, 0.8 }, { 700, 25, 0.4 }, { 1000, 20, 0.35 }, { 1350, 25, 0.3 }, { 1800, 25, 0.3 } },
      2500, 8, 5500, 1.0 }, // Violin
    { { { 230, 18, 1.0 }, { 340, 25, 0.6 }, { 395, 30, 0.9 }, { 460, 30, 0.8 }, { 590, 25, 0.4 }, { 830, 20, 0.35 }, { 1120, 25, 0.3 }, { 1500, 25, 0.3 } },
      2000, 7, 5000, 0.95 }, // Viola
    { { { 105, 15, 1.0 }, { 185, 20, 0.8 }, { 220, 25, 0.9 }, { 300, 25, 0.5 }, { 420, 25, 0.4 }, { 600, 20, 0.35 }, { 900, 20, 0.3 }, { 1300, 20, 0.25 } },
      1200, 6, 4000, 0.85 }, // Cello
    { { { 62, 12, 1.0 }, { 110, 18, 0.9 }, { 150, 20, 0.6 }, { 220, 20, 0.5 }, { 330, 20, 0.4 }, { 500, 20, 0.3 }, { 750, 20, 0.25 }, { 1100, 20, 0.2 } },
      800, 4, 3000, 0.8 }, // Double bass
};

float BowTable(float x, float slope) noexcept
{
    float s { std::abs(x * slope) + 0.75f };
    s = 1.f / (s * s * s * s);
    return std::min(s, 1.f);
}

}

void GenState::startBowed(const GenCtx &ctx, bool legato) noexcept
{
    BowedState &s { bowed };
    const int players { std::clamp(ctx.unison, 1, MaxPlayers) };
    layoutUnison(ctx, players, false);
    const int model { std::clamp(ctx.model, 0, 3) };

    if (s.bodyFor != model || !legato)
    {
        // The body: its modes, the bridge hill, a low pass
        const BowModel &m { BowModels[model] };
        Rng r { 77u + uint32_t(model) };
        s.bodyModes = 0;

        for (const BodyMode &b : m.modes)
        {
            s.body[s.bodyModes].bandpass(b.f, b.q, ctx.rate);
            s.bodyGain[s.bodyModes++] = float(b.gain);
        }

        // Weaker modes higher up (their irregularity makes vibrato shimmer)
        for (int k = 0; k < 6; k++)
        {
            const double f { m.hillHz * (0.5 + 0.25 * k + 0.1 * r.uni()) };
            s.body[s.bodyModes].bandpass(f, 30.0, ctx.rate);
            s.bodyGain[s.bodyModes++] = 0.18f;
        }

        s.hill.peak(m.hillHz, 1.4, m.hillDb, ctx.rate);
        s.lowpass.lowpass(m.lowpassHz, 0.707, ctx.rate);

        for (int k = 0; k < s.bodyModes; k++)
            s.body[k].clear();

        s.hill.clear();
        s.lowpass.clear();
        s.dc.setup(20.0, ctx.rate);
        s.dc.clear();
        s.bodyFor = model;
    }

    if (legato)
        return;

    for (int p = 0; p < MaxPlayers; p++)
    {
        s.neck[p].attach(line(p * 2), lineSize);
        s.bridge[p].attach(line(p * 2 + 1), lineSize);
        s.neck[p].clear();
        s.bridge[p].clear();
        s.lossLp[p].a = float(0.75 - 0.2 * 22050.0 / ctx.rate);
        s.lossLp[p].clear();
        s.vibPhase[p] = rng.uni();
        s.vibRate[p] = 1.f + rng.bi() * 0.06f;
        s.onset[p] = p == 0 ? 0.f : rng.uni() * 0.04f;
        s.beta[p] = 1.f + rng.bi() * 0.1f;

        // Primed with the fundamental's travelling waves (a sawtooth): the bow takes it up rather
        // than locking onto a harmonic
        const double period { ctx.rate / NoteHz(ctx.note1) };
        const float amp { 0.2f };

        for (int k = 1; k < std::min(lineSize, int(period * 2.0)); k++)
        {
            const double ph { double(k) / period };
            const float saw { float(ph - std::floor(ph)) - 0.5f };
            s.neck[p].buf[(s.neck[p].w - k) & s.neck[p].mask] = saw * amp;
            s.bridge[p].buf[(s.bridge[p].w - k) & s.bridge[p].mask] = saw * amp;
        }
    }

    s.bow = 0.f;
}

void GenState::renderBowed(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    BowedState &s { bowed };
    const float *x { ctx.x };
    const double rate { ctx.rate };
    const int players { std::min(unison, MaxPlayers) };
    const int model { std::clamp(ctx.model, 0, 3) };
    // The control spans the bow forces that hold the fundamental (Schelleng's lower limit up)
    const float pressure { 0.75f + 0.25f * std::clamp(x[0], 0.f, 1.f) };
    const float slope { 5.f - 4.f * pressure };
    const float beta0 { float(XValue(XInfo(GenType::Bowed, 1), x[1]) / 100.0) };
    const double attack { XValue(XInfo(GenType::Bowed, 2), x[2]) / 1000.0 };
    const double vibCents { XValue(XInfo(GenType::Bowed, 3), x[3]) * BowModels[model].vibratoScale };
    const double vibHz { XValue(XInfo(GenType::Bowed, 4), x[4]) };
    const double vibDelay { XValue(XInfo(GenType::Bowed, 5), x[5]) / 1000.0 };
    const float bowNoise { x[6] }, bright { x[7] * 2.f - 1.f }, body { x[8] };
    const float maxVelocity { (0.03f + 0.2f * (0.35f + 0.65f * ctx.velocity)) * (1.f + ctx.pressure * 0.4f) };
    const float bowCoef { float(1.0 - std::exp(-1.0 / ((ctx.gate ? attack * 0.4 : 0.07) * rate))) };
    const float lossPole { std::clamp(float(0.75 - 0.2 * 22050.0 / rate) - bright * 0.15f, 0.2f, 0.92f) };
    // The vibrato fades in after its delay
    const double vibFade { std::clamp((ctx.time - vibDelay) / 0.4, 0.0, 1.0) };
    float pl[MaxPlayers], pr[MaxPlayers];

    for (int p = 0; p < players; p++)
    {
        pl[p] = PanL(uniPan[p]) * uniGain[p];
        pr[p] = PanR(uniPan[p]) * uniGain[p];
        s.lossLp[p].a = lossPole;
    }

    for (int i = 0; i < n; i++)
    {
        s.bow += ((ctx.gate ? 1.f : 0.f) - s.bow) * bowCoef;
        const double note { ctx.note0 + (ctx.note1 - ctx.note0) * (double(i) / n) };
        float sum { 0.f }, outL { 0.f }, outR { 0.f };

        for (int p = 0; p < players; p++)
        {
            if (ctx.time + double(i) / rate < s.onset[p])
                continue;

            s.vibPhase[p] += vibHz * s.vibRate[p] / rate;
            s.vibPhase[p] -= std::floor(s.vibPhase[p]);
            const double cents { uniCents[p] + vibCents * vibFade * double(Sin1(s.vibPhase[p])) };
            const double f { NoteHz(note + cents / 100.0) };
            const double w { TwoPi * f / rate };
            const double lpDelay { std::atan2(double(lossPole) * std::sin(w), 1.0 - double(lossPole) * std::cos(w)) / w };
            const float D { float(rate / f - lpDelay + 0.23) };
            const float beta { std::clamp(beta0 * s.beta[p], 0.03f, 0.45f) };
            const float dB { std::max(2.f, D * beta) }, dN { std::max(2.f, D - dB) };

            const float bridgeOut { s.bridge[p].hermite(dB) }, nutOut { s.neck[p].hermite(dN) };
            const float bridgeRefl { -0.95f * s.lossLp[p].lp(bridgeOut) }, nutRefl { -nutOut };
            const float stringVel { bridgeRefl + nutRefl };
            const float bowVel { maxVelocity * s.bow * (1.f + rng.bi() * bowNoise * 0.12f) };
            const float dv { bowVel - stringVel };
            const float nv { dv * BowTable(dv, slope) };
            s.neck[p].push(bridgeRefl + nv);
            s.bridge[p].push(nutRefl + nv);
            const float y { bridgeOut * 4.f };
            sum += y;
            outL += y * pl[p];
            outR += y * pr[p];
        }

        // The body, shared by the section
        if (body > 0.f)
        {
            float b { sum * 0.25f };

            for (int k = 0; k < s.bodyModes; k++)
                b += s.body[k].run(sum) * s.bodyGain[k];

            b = s.lowpass.run(s.hill.run(b)) * 0.6f;
            const float mono { (outL + outR) * 0.5f };
            outL += (b - mono) * body;
            outR += (b - mono) * body;
        }

        L[i] += s.dc.run(outL) * 0.5f;
        R[i] += outR * 0.5f;
    }
}

/* ---------------------------------------------- Winds -------------------------------------------- */

void GenState::startWind(const GenCtx &ctx, bool legato) noexcept
{
    WindState &s { wind };
    const int players { std::clamp(ctx.unison, 1, MaxPlayers) };
    layoutUnison(ctx, players, false);

    if (legato)
        return;

    for (int p = 0; p < MaxPlayers; p++)
    {
        s.bore[p].attach(line(p * 2), lineSize);
        s.jet[p].attach(line(p * 2 + 1), lineSize);
        s.bore[p].clear();
        s.jet[p].clear();
        s.filt[p] = s.filtX[p] = 0.f;
        s.dc[p].setup(15.0, ctx.rate);
        s.dc[p].clear();
        s.lip[p].clear();
        s.vibPhase[p] = rng.uni();
        s.vibRate[p] = 1.f + rng.bi() * 0.05f;
        s.onset[p] = p == 0 ? 0.f : rng.uni() * 0.03f;
    }

    s.breath = 0.f;
    s.tone[0].clear();
    s.tone[1].clear();
    s.noiseBand.setup(2000.0, 0.8, ctx.rate);
    s.noiseBand.clear();
}

void GenState::renderWind(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    WindState &s { wind };
    const float *x { ctx.x };
    const double rate { ctx.rate };
    const int players { std::min(unison, MaxPlayers) };
    const int model { std::clamp(ctx.model, 0, 7) };
    const float breathX { std::clamp(x[0], 0.f, 1.f) }, reed { x[1] }, breathNoise { x[2] };
    const double attack { XValue(XInfo(GenType::Wind, 3), x[3]) / 1000.0 };
    const double vibCents { XValue(XInfo(GenType::Wind, 4), x[4]) };
    const double vibHz { XValue(XInfo(GenType::Wind, 5), x[5]) };
    const double vibDelay { XValue(XInfo(GenType::Wind, 6), x[6]) / 1000.0 };
    const float bright { x[7] * 2.f - 1.f }, growl { x[8] };
    const float breathCoef { float(1.0 - std::exp(-1.0 / ((ctx.gate ? attack * 0.35 : 0.05) * rate))) };
    const double vibFade { std::clamp((ctx.time - vibDelay) / 0.35, 0.0, 1.0) };
    const float expression { 0.6f + 0.4f * ctx.velocity + ctx.pressure * 0.3f };
    const bool flute { model == 0 || model == 7 }, clarinet { model == 1 }, reedBore { model == 2 || model == 3 };
    const float tone { std::clamp(0.35f - bright * 0.3f, 0.f, 0.85f) };
    float pl[MaxPlayers], pr[MaxPlayers];

    for (int p = 0; p < players; p++)
    {
        pl[p] = PanL(uniPan[p]) * uniGain[p];
        pr[p] = PanR(uniPan[p]) * uniGain[p];
    }

    // Brass: the bell's low pass (the horn's hand in the bell darkest)
    if (!flute && !clarinet && !reedBore)
        for (int p = 0; p < players; p++)
            s.lip[p].lowpass((model == 4 ? 7000.0 : model == 5 ? 4000.0 : 2200.0) * std::exp2(bright * 1.5), 0.6, rate);

    for (int i = 0; i < n; i++)
    {
        s.breath += ((ctx.gate ? 1.f : 0.f) - s.breath) * breathCoef;
        s.growl += 32.0 / rate;
        s.growl -= std::floor(s.growl);
        const float growlAm { 1.f + growl * 0.35f * (Sin1(s.growl) + rng.bi() * 0.5f) };
        const double note { ctx.note0 + (ctx.note1 - ctx.note0) * (double(i) / n) };
        float lp, bp;
        s.noiseBand.run(rng.bi(), lp, bp);
        float outL { 0.f }, outR { 0.f };

        for (int p = 0; p < players; p++)
        {
            if (ctx.time + double(i) / rate < s.onset[p])
                continue;

            s.vibPhase[p] += vibHz * s.vibRate[p] / rate;
            s.vibPhase[p] -= std::floor(s.vibPhase[p]);
            const float vib { Sin1(s.vibPhase[p]) * float(vibFade) };
            const double f { NoteHz(note + (uniCents[p] + vibCents * 0.5 * vib) / 100.0) };
            const float wn { rng.bi() };
            float y;

            if (flute)
            {
                // STK's flute: a jet over a bore tuned to 2/3 of the note (overblown)
                const float maxP { (1.0f + 0.25f * breathX) * expression };
                float breath { maxP * s.breath * growlAm };
                breath += breath * (wn * breathNoise * (model == 7 ? 0.35f : 0.18f) + vib * float(vibCents) * 0.002f);
                // The jet's length pulls the pitch (measured): set against it
                const double trim { -((0.5 - reed) * 175.0 + std::max(0.0, note - 60.0) * 0.7) };
                const double ft { f * std::exp2(trim / 1200.0) };
                const double wf { TwoPi * ft / rate };
                const double lpDelay { std::atan2(0.7 * std::sin(wf), 1.0 - 0.7 * std::cos(wf)) / wf };
                const float D { float(rate / (ft * 0.66666) - lpDelay + 0.333) };
                const float boreOut { s.bore[p].hermite(std::max(2.f, D)) };
                s.filt[p] = boreOut * (1.f - 0.7f) + 0.7f * s.filt[p];
                const float temp { s.dc[p].run(-s.filt[p]) };
                const float jetRatio { 0.25f + 0.18f * reed };
                float pd { breath - 0.5f * temp };
                s.jet[p].push(pd);
                pd = s.jet[p].hermite(std::max(2.f, D * jetRatio));
                pd = std::clamp(pd * (pd * pd - 1.f), -1.f, 1.f) + 0.5f * temp;
                s.bore[p].push(pd);
                y = boreOut * 0.5f + bp * breathNoise * s.breath * 0.04f;
            }
            else if (clarinet)
            {
                const float maxP { (0.5f + 0.4f * breathX) * expression };
                float breath { maxP * s.breath * growlAm };
                breath += breath * (wn * breathNoise * 0.2f + vib * float(vibCents) * 0.002f);
                const float D { float(rate / f * 0.5) - 0.6f };
                const float boreOut { s.bore[p].hermite(std::max(2.f, D)) };
                const float filtered { 0.5f * (boreOut + s.filtX[p]) };
                s.filtX[p] = boreOut;
                const float pd { -0.95f * filtered - breath };
                const float slopeR { -0.1f - 0.4f * reed };
                const float table { std::clamp(0.7f + slopeR * pd, -1.f, 1.f) };
                s.bore[p].push(breath + pd * table);
                y = boreOut * 0.7f;
            }
            else if (reedBore)
            {
                // STK's saxophone (oboe: the reed further in, a stiffer reed)
                const float position { model == 3 ? 0.28f : 0.2f };
                const float maxP { (0.45f + 0.4f * breathX) * expression };
                float breath { maxP * s.breath * growlAm };
                breath += breath * (wn * breathNoise * 0.3f + vib * float(vibCents) * 0.002f);
                const float D { float(rate / f) - 0.7f };
                const float d0 { std::max(2.f, (1.f - position) * D) }, d1 { std::max(2.f, position * D) };
                const float o0 { s.bore[p].hermite(d0) }, o1 { s.jet[p].hermite(d1) };
                const float filtered { 0.5f * (o0 + s.filtX[p]) };
                s.filtX[p] = o0;
                const float temp { -0.95f * filtered };
                const float out { temp - o1 };
                const float pd { breath - out };
                const float slopeR { 0.1f + 0.4f * reed + (model == 3 ? 0.05f : 0.f) };
                const float table { std::clamp(0.7f + slopeR * pd, -1.f, 1.f) };
                s.jet[p].push(temp);
                s.bore[p].push(breath - pd * table - temp);
                y = out * 0.45f;
            }
            else
            {
                // Brass: the lips open once a period, briefer (brighter) the harder they're blown; the
                // bore rings at the note's harmonics and the bell radiates the highs
                const float maxP { (0.45f + 0.55f * breathX) * expression };
                float breath { maxP * s.breath * growlAm };
                breath += breath * wn * breathNoise * 0.08f;
                const double scoop { -0.5 * (1.0 - reed) * std::exp(-ctx.time / 0.05) };
                s.lipPhase[p] += f * std::exp2(scoop / 12.0) / rate;
                s.lipPhase[p] -= std::floor(s.lipPhase[p]);
                const float open { std::clamp((0.8f - 0.6f * breath * (0.5f + reed)) * (model == 6 ? 1.25f : 1.f), 0.1f, 0.95f) };
                const float ph { float(s.lipPhase[p]) };
                float pulse { ph < open ? 0.5f - 0.5f * Sin1(double(ph / open) + 0.25) : 0.f };
                pulse *= pulse;
                const float D { std::min(float(rate / f) - 1.f, float(s.bore[p].mask - 3)) };
                const float v { pulse * breath + 0.55f * s.bore[p].hermite(D) };
                s.bore[p].push(s.dc[p].run(v));
                const float radiated { v - s.filtX[p] };
                s.filtX[p] = v;
                y = s.lip[p].run(radiated) * float(rate / (TwoPi * f)) * 0.35f;
            }

            outL += y * pl[p];
            outR += y * pr[p];
        }

        // Brightness: the bell's and the room's low pass
        const float hornDark { model == 6 ? 0.6f : 0.f };
        const float a { std::min(0.95f, tone + hornDark * 0.5f) };
        outL = s.tone[0].z = outL + a * (s.tone[0].z - outL);
        outR = s.tone[1].z = outR + a * (s.tone[1].z - outR);
        L[i] += outL * 0.7f;
        R[i] += outR * 0.7f;
    }
}

/* --------------------------------------------- Mallets ------------------------------------------- */

namespace
{

struct MalletModel
{
    int modes;
    double ratio[10], amp[10];
    double t60, k;          ///< The first mode's decay (at C4), how fast the others fall
    double contact;         ///< Seconds, medium hardness
    double resonator;       ///< Boost of the first mode by a resonator
    double noise;
    bool doublets;          ///< Bells: every mode split in two
    double glide;           ///< Starts sharp (timpani, steel drum): semitones
};

constexpr MalletModel MalletModels[14] {
    { 4, { 1, 3.93, 9.24, 15.4 }, { 1, 0.35, 0.12, 0.04 }, 1.6, 1.2, 0.0015, 1.5, 0.4, false, 0 },                 // Marimba
    { 3, { 1, 4.0, 10.0 }, { 1, 0.25, 0.06 }, 6.0, 0.7, 0.001, 1.3, 0.2, false, 0 },                                // Vibraphone
    { 4, { 1, 3.0, 6.2, 9.9 }, { 1, 0.5, 0.2, 0.08 }, 0.6, 1.0, 0.0004, 1.2, 0.6, false, 0 },                      // Xylophone
    { 5, { 1, 2.756, 5.404, 8.933, 13.34 }, { 1, 0.5, 0.3, 0.2, 0.1 }, 4.0, 0.8, 0.0003, 0, 0.3, false, 0 },        // Glockenspiel
    { 3, { 1, 2.756, 5.404 }, { 1, 0.1, 0.04 }, 2.0, 1.0, 0.0015, 1.3, 0.15, false, 0 },                            // Celesta
    { 7, { 0.222, 0.617, 1.21, 2.0, 2.99, 4.17, 5.56 }, { 0.3, 0.6, 1, 0.9, 0.7, 0.4, 0.25 }, 6.0, 0.6, 0.0005, 0, 0.3, false, 0 }, // Tubular bells
    { 9, { 0.5, 1, 1.2, 1.5, 2, 2.5, 2.67, 3, 4 }, { 0.6, 0.7, 0.5, 0.35, 0.8, 0.3, 0.25, 0.25, 0.2 }, 10.0, 0.55, 0.0006, 0, 0.2, true, 0 }, // Church bell
    { 4, { 1, 2, 3, 4.03 }, { 1, 0.7, 0.4, 0.15 }, 1.5, 0.8, 0.001, 0, 0.3, false, 0.15 },                          // Steel drum
    { 3, { 1, 6.27, 17.55 }, { 1, 0.3, 0.1 }, 2.0, 2.0, 0.0008, 1.2, 0.3, false, 0 },                               // Kalimba
    { 3, { 1, 6.27, 17.55 }, { 1, 0.25, 0.1 }, 2.5, 1.6, 0.0002, 0, 0.2, false, 0 },                                // Music box
    { 7, { 1, 1.5, 1.99, 2.44, 2.89, 3.3, 0.62 }, { 1, 0.6, 0.45, 0.3, 0.2, 0.1, 0.8 }, 2.5, 0.8, 0.003, 0, 0.5, false, 0.25 }, // Timpani
    { 5, { 1, 2.32, 4.25, 6.63, 9.38 }, { 1, 0.4, 0.2, 0.1, 0.05 }, 5.0, 0.6, 0.0003, 0, 0.1, false, 0 },          // Crystal
    { 10, { 1, 1.47, 2.09, 2.56, 3.39, 4.21, 5.03, 6.11, 7.7, 9.3 }, { 1, 0.8, 0.7, 0.6, 0.5, 0.45, 0.4, 0.35, 0.3, 0.25 }, 8.0, 0.35, 0.004, 0, 0.3, true, 0 }, // Gong
    { 3, { 1, 2.8, 5.2 }, { 1, 0.4, 0.2 }, 0.12, 0.6, 0.0003, 0, 0.8, false, 0 },                                   // Wood block
};

}

void GenState::startMallet(const GenCtx &ctx, bool legato) noexcept
{
    MalletState &s { mallet };
    const MalletModel &m { MalletModels[std::clamp(ctx.model, 0, 13)] };
    const int players { std::clamp(ctx.unison, 1, MaxPlayers) };
    layoutUnison(ctx, players, false);
    (void)legato;

    const float hardness { ctx.x[0] };
    // Hertz contact: harder mallets and faster strikes touch for less time
    const double contact { m.contact * std::exp2((0.5 - hardness) * 3.0) * std::pow(std::max(0.05, double(ctx.velocity)), -0.25) };
    s.pulseLength = float(std::max(2.0, contact * ctx.rate));

    for (int p = 0; p < MaxPlayers; p++)
    {
        s.pulse[p] = 0.f;
        s.startDelay[p] = p == 0 ? 0 : int(rng.uni() * 0.02 * ctx.rate);

        for (int k = 0; k < MaxModes; k++)
            s.mode[p][k].clear();
    }

    s.noiseEnv = float(m.noise) * ctx.x[8] * ctx.velocity * 2.f;
    s.noiseBand.setup(std::min(9000.0, NoteHz(ctx.note1) * 6.0), 0.7, ctx.rate);
    s.noiseBand.clear();
    s.glide = float(m.glide) * ctx.velocity;
    s.tremolo = 0.0;
    s.mute = 1.f;
    s.modes = 0;
}

void GenState::renderMallet(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    MalletState &s { mallet };
    const MalletModel &m { MalletModels[std::clamp(ctx.model, 0, 13)] };
    const float *x { ctx.x };
    const double rate { ctx.rate };
    const int players { std::min(unison, MaxPlayers) };
    const float position { x[1] };
    const double decay { XValue(XInfo(GenType::Mallet, 2), x[2]) }, damping { x[3] }, inharm { x[4] * 2.f - 1.f };
    const float tremolo { x[5] };
    const double tremHz { XValue(XInfo(GenType::Mallet, 6), x[6]) };
    const float resonator { x[7] };
    const double glide { s.glide * std::exp(-ctx.time / 0.12) };
    const double f0 { NoteHz(ctx.note1 + glide) };
    const double t60First { m.t60 * std::pow(262.0 / f0, 0.35) * decay * (1.0 + m.resonator * resonator * 0.5) };
    const double k { m.k + (damping - 0.5) * 1.2 };

    // The modes, every block (the pitch may move)
    int count { 0 };
    float gains[MaxModes];

    for (int i = 0; i < m.modes && count < MaxModes; i++)
    {
        const double r { std::pow(m.ratio[i], 1.0 + inharm * 0.08) };
        const double f { f0 * r };

        if (f > rate * 0.45)
            continue;

        double t60 { t60First * std::pow(1.0 / std::max(r, 0.1), std::max(0.1, k)) };
        double g { m.amp[i] * (0.35 + 0.65 * std::abs(std::sin(Pi * (i + 1) * (0.08 + position * 0.42)))) };

        if (i == 0 && m.resonator > 0.0)
            g *= 1.0 + m.resonator * resonator;

        const int copies { m.doublets ? 2 : 1 };

        for (int c = 0; c < copies && count < MaxModes; c++)
        {
            for (int p = 0; p < players; p++)
            {
                const double fp { (f + (c ? 0.4 + 0.3 * i * 0.1 : 0.0)) * std::exp2(uniCents[p] / 1200.0) };
                s.mode[p][count].setup(fp, t60 * (c ? 0.8 : 1.0), rate);
            }

            gains[count++] = float(g / copies);
        }
    }

    s.modes = count;

    const float pulseStep { 1.f / s.pulseLength };
    const float noiseDecay { float(std::exp(-1.0 / (0.004 * rate))) };
    float pl[MaxPlayers], pr[MaxPlayers];

    for (int p = 0; p < players; p++)
    {
        pl[p] = PanL(uniPan[p]) * uniGain[p];
        pr[p] = PanR(uniPan[p]) * uniGain[p];
    }

    for (int i = 0; i < n; i++)
    {
        s.tremolo += tremHz / rate;
        s.tremolo -= std::floor(s.tremolo);
        const float trem { 1.f - tremolo * 0.5f * (1.f + Sin1(s.tremolo)) };
        float outL { 0.f }, outR { 0.f };

        for (int p = 0; p < players; p++)
        {
            float force { 0.f };

            if (s.startDelay[p] > 0)
                s.startDelay[p]--;
            else if (s.pulse[p] >= 0.f)
            {
                force = std::sin(float(Pi) * s.pulse[p]) * ctx.velocity * pulseStep * 3.f;
                s.pulse[p] += pulseStep;

                if (s.pulse[p] >= 1.f)
                    s.pulse[p] = -1.f;
            }

            float y { 0.f };

            for (int q = 0; q < count; q++)
            {
                const float v { s.mode[p][q].run(force * gains[q]) };
                y += q == 0 ? v * trem : v;
            }

            outL += y * pl[p];
            outR += y * pr[p];
        }

        float lp, bp;
        const float hp { s.noiseBand.run(rng.bi(), lp, bp) };
        const float click { (hp * 0.5f + bp) * s.noiseEnv * 0.3f };
        s.noiseEnv *= noiseDecay;

        L[i] += outL * 0.6f + click;
        R[i] += outR * 0.6f + click;
    }
}

/* ---------------------------------------------- Piano -------------------------------------------- */

namespace
{

constexpr int PianoKeys { 8 };
constexpr double PKey[PianoKeys] { 21, 36, 48, 60, 72, 84, 96, 108 };
constexpr double PMass[PianoKeys] { 5.5, 4.9, 3.8, 3.0, 2.7, 2.4, 2.2, 2.0 };       // g
constexpr double PExp[PianoKeys] { 2.2, 2.3, 2.4, 2.5, 2.7, 2.85, 3.0, 3.1 };
constexpr double PLogK[PianoKeys] { 8.3, 8.6, 9.2, 9.65, 10.1, 10.6, 11.0, 11.3 };
constexpr double PBeta[PianoKeys] { 0.12, 0.12, 0.12, 0.12, 0.1, 0.08, 0.065, 0.06 };
constexpr double PLogB[PianoKeys] { -3.52, -3.82, -3.92, -3.46, -3.0, -2.46, -1.92, -1.6 };
constexpr double PT60[PianoKeys] { 14, 11, 8, 5, 3.5, 2.4, 1.4, 0.6 };
constexpr double PAfter[PianoKeys] { 3.0, 3.0, 3.2, 3.5, 3.0, 2.5, 2.0, 1.5 };
constexpr double PZ[PianoKeys] { 9.0, 6.0, 3.5, 2.4, 1.8, 1.4, 1.1, 0.9 };          // kg/s

struct PianoModel
{
    double k, t60, b, z, detune, hiRatio, noise;
};

constexpr PianoModel PianoModels[5] {
    { 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0 },   // Concert grand
    { 1.6, 0.85, 1.1, 1.0, 1.0, 1.3, 1.0 },  // Studio grand
    { 1.3, 0.65, 2.5, 0.8, 1.4, 0.9, 1.3 },  // Upright
    { 1.3, 0.65, 2.5, 0.8, 12.0, 1.0, 1.3 }, // Honky-tonk
    { 0.08, 0.7, 1.0, 1.0, 1.0, 0.45, 2.0 }, // Felt
};

}

void GenState::startPiano(const GenCtx &ctx, bool legato) noexcept
{
    PianoState &s { piano };
    const PianoModel &m { PianoModels[std::clamp(ctx.model, 0, 4)] };
    const double key { std::clamp(double(ctx.key), 21.0, 108.0) };
    const float *x { ctx.x };
    (void)legato;

    s.strings = key < 29 ? 1 : key < 41 ? 2 : 3;

    for (int st = 0; st < 3; st++)
        for (int pol = 0; pol < 2; pol++)
        {
            s.loop[st][pol].line.attach(line(st * 2 + pol), lineSize);
            s.loop[st][pol].clear();
        }

    // Each key's unisons are out of tune its own way
    Rng keyRng { 0x9E37u + uint32_t(key) * 7919u };
    const double spread { XValue(XInfo(GenType::Piano, 2), x[2]) * m.detune };
    s.detune[0] = 0.f;
    s.detune[1] = float(spread * (0.5 + 0.5 * keyRng.uni()));
    s.detune[2] = float(-spread * (0.4 + 0.6 * keyRng.uni()));

    if (ctx.model == 3)
    {
        s.detune[1] = float(spread * 0.9);
        s.detune[2] = float(-spread * 0.6);
    }

    // The hammer
    const float hardness { x[0] };
    s.mass = KeyTable(PKey, PMass, PianoKeys, key) * 0.001;
    s.p = KeyTable(PKey, PExp, PianoKeys, key) + (hardness - 0.5) * 0.3 - (ctx.model == 4 ? 0.4 : 0.0);
    s.K = std::pow(10.0, KeyTable(PKey, PLogK, PianoKeys, key)) * m.k * std::pow(10.0, (hardness - 0.5) * 1.2);
    s.Z = KeyTable(PKey, PZ, PianoKeys, key) * m.z;
    s.xh = 0.0;
    s.vh = 0.4 + 5.5 * std::pow(double(ctx.velocity), 1.5);
    s.ys = 0.0;
    s.contact = true;
    s.contactSamples = 0;
    s.forceScale = 1.0 / (2.0 * s.Z);
    s.strikeTap = float(KeyTable(PKey, PBeta, PianoKeys, key));
    s.exc.lowpass(8000.0, ctx.rate);
    s.exc.clear();

    // The key's knock and the keybed's thump
    const float actionNoise { x[6] * float(m.noise) };
    s.noiseEnv = ctx.velocity * actionNoise;
    s.thumpEnv = ctx.velocity * ctx.velocity * actionNoise;
    s.knock.setup(ctx.model == 4 ? 700.0 : 1400.0, 0.9, ctx.rate);
    s.thump.setup(95.0 + key * 0.3, 2.5, ctx.rate);
    s.knock.clear();
    s.thump.clear();

    s.muteNow = s.muteTarget = 1.f;
    s.released = false;
    s.dampers = key < 90.0;
    s.releaseNoise = 0.f;
    s.releaseLp.lowpass(700.0, ctx.rate);
    s.designedNote = -1000.0;
    s.gain = float(std::pow(262.0 / NoteHz(key), 0.12));
}

void GenState::renderPiano(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    PianoState &s { piano };
    const PianoModel &m { PianoModels[std::clamp(ctx.model, 0, 4)] };
    const float *x { ctx.x };
    const double rate { ctx.rate };
    const double key { std::clamp(double(ctx.key), 21.0, 108.0) };

    if (std::abs(ctx.note1 - s.designedNote) > 0.005)
    {
        s.designedNote = ctx.note1;
        const double sustain { XValue(XInfo(GenType::Piano, 1), x[1]) * m.t60 };
        const double inharm { XValue(XInfo(GenType::Piano, 3), x[3]) / 100.0 };
        const double bright { x[5] * 2.f - 1.f };
        const double B { std::pow(10.0, KeyTable(PKey, PLogB, PianoKeys, key)) * m.b * inharm };
        const double t60 { KeyTable(PKey, PT60, PianoKeys, key) * sustain };
        const double after { KeyTable(PKey, PAfter, PianoKeys, key) };
        const double resonance { 0.6 + x[7] * 0.8 };
        const int sections { key < 48 ? 6 : key < 72 ? 4 : 2 };

        for (int st = 0; st < s.strings; st++)
        {
            const double f0 { NoteHz(ctx.note1 + s.detune[st] / 100.0) };
            const double high { std::clamp(f0 * 6.0, 2000.0, rate * 0.4) };
            const double hiT60 { t60 * std::pow(f0 / high, 0.9) * 1.2 * m.hiRatio * std::exp2(bright * 1.5) };
            s.loop[st][0].design(f0, rate, t60, high, hiT60, B, sections);
            s.loop[st][1].design(f0 * std::exp2(0.1 / 1200.0), rate, t60 * after * resonance, high, hiT60 * after, B, sections);
        }

        s.tone.highShelf(3000.0, bright * 6.0, rate);
    }

    if (s.released && s.dampers)
    {
        const double damper { XValue(XInfo(GenType::Piano, 4), x[4]) * (key < 48 ? 2.0 : 1.0) };
        s.muteTarget = float(std::pow(10.0, -3.0 / (damper * rate)));

        if (s.releaseNoise == 0.f)
            s.releaseNoise = 0.02f + ctx.velocity * x[6] * 0.08f;
    }

    const double dt { 1.0 / (rate * 4.0) };
    const float hammerGain { 0.35f };
    const float noiseDecay { float(std::exp(-1.0 / (0.012 * rate))) }, thumpDecay { float(std::exp(-1.0 / (0.05 * rate))) };
    const float releaseDecay { float(std::exp(-1.0 / (0.05 * rate))) };
    const float hAfter { 0.12f + x[7] * 0.25f };

    for (int i = 0; i < n; i++)
    {
        // The hammer against the strings (four steps per sample)
        float force { 0.f };

        if (s.contact)
        {
            double f { 0.0 };

            for (int k = 0; k < 4; k++)
            {
                const double u { s.xh - s.ys };
                f = u > 0.0 ? s.K * std::pow(u, s.p) : 0.0;
                s.vh -= f / s.mass * dt;
                s.xh += s.vh * dt;
                s.ys += f * s.forceScale * dt;
            }

            force = float(f * s.forceScale); // The string's velocity at the strike
            s.contactSamples++;

            if ((s.xh - s.ys <= 0.0 && s.contactSamples > 2) || s.contactSamples > int(0.02 * rate))
                s.contact = false;
        }

        const float ex { s.exc.lp(force) * hammerGain };
        s.muteNow += (s.muteTarget - s.muteNow) * 0.0015f;
        float y { 0.f };

        for (int st = 0; st < s.strings; st++)
        {
            StringLoop &a { s.loop[st][0] }, &b { s.loop[st][1] };
            a.mute = b.mute = s.muteNow;
            const float ya { a.run(ex) }, yb { b.run(ex * hAfter) };
            const int strike { std::max(1, int(float(a.thiran.n) * s.strikeTap)) };
            y += (ya - a.line.tap(strike + 1)) + (yb - b.line.tap(strike + 1));
        }

        y *= 1.f / std::sqrt(float(s.strings));

        // The knock of the action and the thump of the keybed
        float lp, bp;
        s.knock.run(rng.bi(), lp, bp);
        float tlp, tbp;
        s.thump.run(rng.bi(), tlp, tbp);
        float noises { bp * s.noiseEnv * 0.05f + tbp * s.thumpEnv * 0.12f };
        s.noiseEnv *= noiseDecay;
        s.thumpEnv *= thumpDecay;

        if (s.releaseNoise > 1e-4f)
        {
            noises += s.releaseLp.lp(rng.bi()) * s.releaseNoise;
            s.releaseNoise *= releaseDecay;
        }

        const float v { s.tone.run(y * s.gain) + noises };
        L[i] += v;
        R[i] += v;
    }
}

/* ------------------------------------------ Electric piano --------------------------------------- */

void GenState::startEPiano(const GenCtx &ctx, bool legato) noexcept
{
    EPianoState &s { epiano };
    const int players { std::clamp(ctx.unison, 1, MaxPlayers) };
    layoutUnison(ctx, players, false);
    (void)legato;

    const float hard { std::clamp(ctx.x[0] * 0.6f + ctx.velocity * 0.4f, 0.f, 1.f) };
    const double contact { (0.0035 - 0.0029 * hard) * (ctx.model >= 2 ? 0.7 : 1.0) };
    s.pulseLength = float(std::max(2.0, contact * ctx.rate));
    s.pulse = 0.f;

    for (int p = 0; p < MaxPlayers; p++)
    {
        for (Mode &m : s.tine[p])
            m.clear();

        s.last[p] = 0.f;
    }

    s.mute = s.muteTarget = 1.f;
    s.released = false;
    s.releaseNoise = 0.f;
    s.releaseBand.setup(500.0, 0.9, ctx.rate);
    s.releaseBand.clear();
    s.dc.setup(20.0, ctx.rate);
    s.dc.clear();
    s.speaker.lowpass(ctx.model == 3 ? 3500.0 : ctx.model == 2 ? 5500.0 : 8000.0, ctx.rate);
    s.speaker.clear();
}

void GenState::renderEPiano(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    EPianoState &s { epiano };
    const float *x { ctx.x };
    const double rate { ctx.rate };
    const int players { std::min(unison, MaxPlayers) };
    const bool reed { ctx.model >= 2 };
    const double f0 { NoteHz(ctx.note1) };
    const double decay { XValue(XInfo(GenType::EPiano, 3), x[3]) };
    const double t60 { std::min(15.0, (reed ? 3.5 : 9.0) * std::pow(262.0 / f0, 0.5)) * decay };
    const float bell { x[4] * (ctx.model == 1 ? 1.6f : 1.f) };
    const float bark { x[1] }, symmetry { x[2] * 2.f - 1.f };
    const float tremolo { x[5] };
    const double tremHz { XValue(XInfo(GenType::EPiano, 6), x[6]) };

    // The tine (or reed): its fundamental, the tone bar beating against it, two fast overtones
    const double ratios[4] { 1.0, 1.0007, reed ? 5.8 : 6.27, reed ? 14.0 : 17.55 };
    const double t60s[4] { t60, t60 * 1.3, reed ? 0.05 : 0.08, 0.02 };
    const float gains[4] { 1.f, reed ? 0.f : 0.3f, bell * (reed ? 0.25f : 0.5f), bell * 0.2f };

    for (int p = 0; p < players; p++)
        for (int k = 0; k < 4; k++)
        {
            const double f { f0 * ratios[k] * std::exp2(uniCents[p] / 1200.0) };
            s.tine[p][k].setup(std::min(f, rate * 0.45), f < rate * 0.45 ? t60s[k] : 0.0, rate);
        }

    if (s.released)
    {
        s.muteTarget = float(std::pow(10.0, -3.0 / (0.12 * rate)));

        if (s.releaseNoise == 0.f)
            s.releaseNoise = 0.01f + x[7] * ctx.velocity * 0.05f;
    }

    // How hard the tine swings past the pickup: what makes it bark
    const float drive { (0.25f + bark * 1.4f) * (0.3f + 0.7f * ctx.velocity) };
    const float offset { symmetry * 0.45f + (ctx.model == 0 ? 0.25f : ctx.model == 1 ? 0.15f : 0.f) };
    const float norm { float(rate / (TwoPi * f0)) };
    const float pulseStep { 1.f / s.pulseLength };
    const float releaseDecay { float(std::exp(-1.0 / (0.04 * rate))) };
    float pl[MaxPlayers], pr[MaxPlayers];

    for (int p = 0; p < players; p++)
    {
        pl[p] = PanL(uniPan[p]) * uniGain[p];
        pr[p] = PanR(uniPan[p]) * uniGain[p];
    }

    for (int i = 0; i < n; i++)
    {
        float force { 0.f };

        if (s.pulse >= 0.f)
        {
            force = std::sin(float(Pi) * s.pulse) * ctx.velocity * pulseStep * 2.f;
            s.pulse += pulseStep;

            if (s.pulse >= 1.f)
                s.pulse = -1.f;
        }

        s.mute += (s.muteTarget - s.mute) * 0.002f;
        s.tremolo += tremHz / rate;
        s.tremolo -= std::floor(s.tremolo);
        const float pan { tremolo * Sin1(s.tremolo) };
        float outL { 0.f }, outR { 0.f };

        for (int p = 0; p < players; p++)
        {
            float disp { 0.f };

            for (int k = 0; k < 4; k++)
            {
                Mode &m { s.tine[p][k] };

                if (s.released)
                {
                    m.re *= s.mute;
                    m.im *= s.mute;
                }

                disp += m.run(force * gains[k]);
            }

            const float d { disp * drive };
            float pick;

            if (reed)
            {
                // Electrostatic: the reed nearing the plate
                const float c { std::clamp(d * 0.8f + offset * 0.3f, -0.85f, 0.85f) };
                pick = 1.f / (1.f - c) - 1.f;
            }
            else
            {
                // Magnetic: the flux through the coil, 1 / ((x - offset)² + h²)
                const float u { d - offset };
                pick = 0.35f * 0.35f / (u * u + 0.35f * 0.35f);
            }

            // The coil's voltage follows the flux's change
            const float v { (pick - s.last[p]) * norm };
            s.last[p] = pick;
            outL += v * pl[p];
            outR += v * pr[p];
        }

        float lp, bp;
        s.releaseBand.run(rng.bi(), lp, bp);
        const float rn { bp * s.releaseNoise };
        s.releaseNoise *= releaseDecay;

        const float mono { s.speaker.lp(s.dc.run((outL + outR) * 0.5f)) };
        const float side { (outL - outR) * 0.5f };
        const float pre { Tanh((mono) * (reed ? 1.6f : 1.1f)) * 0.55f };
        L[i] += (pre + side * 0.5f) * (1.f - pan * 0.9f) + rn;
        R[i] += (pre - side * 0.5f) * (1.f + pan * 0.9f) + rn;
    }
}

}
