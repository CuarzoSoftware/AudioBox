/*
 * AudioBox Synth: the oscillator engines (Analog, Wavetable, FM, Harmonic, Organ, Noise), and what
 * every generator shares (unison, starting, releasing, rendering).
 *
 *  - Analog: four shapes morphing (sine › triangle › saw › square), each band-limited with 2-point
 *    polyBLEP/BLAMP residuals added around every discontinuity (the output runs one sample late, so
 *    a discontinuity can also correct the sample before it), hard sync with the jump corrected the
 *    same way, a sub one octave down, a wavefolder and up to 16 unison voices. Supersaw: Adam
 *    Szabo's detune and mix curves of the JP-8000 and a high pass at the fundamental.
 *  - Wavetable: two neighbouring frames of a mipmapped table read at the mip without aliasing.
 *  - FM: four sine operators, phase modulated in eight algorithms, op 4 fed back.
 *  - Harmonic: up to 64 partials as rotating phasors, renormalized every block.
 *  - Organ: nine tonewheels per key with tempered harmonics, foldback, busbar contacts closing at
 *    random times (the key click), single-trigger percussion and leakage. Pipe and transistor organs
 *    are additive, on a base an octave below the key (16').
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Voice.h"

namespace Synth
{

using namespace Dsp;

namespace
{

/// The supersaw's detune curve (Szabo, "How to emulate the super saw", 2010).
double SupersawDetune(double x) noexcept
{
    const double c[12] { 0.0030115596, 0.6717417634, -24.1878824391, 404.2703938388, -3425.0836591318, 17019.9518580080,
                         -53046.9642751875, 106649.6679158292, -138150.6761080548, 111363.4808729368, -50818.8652045924,
                         10028.7312891634 };
    double y { 0.0 }, p { 1.0 };

    for (double k : c)
    {
        y += k * p;
        p *= x;
    }

    return std::max(0.0, y);
}

/* Shapes of the Analog engine: sine, triangle, saw, square */

float NaiveShape(const float w[4], double t, float pw) noexcept
{
    float v { 0.f };

    if (w[0] != 0.f) v += w[0] * Sin1(t);
    if (w[1] != 0.f) v += w[1] * float(t < 0.5 ? 4.0 * t - 1.0 : 3.0 - 4.0 * t);
    if (w[2] != 0.f) v += w[2] * float(2.0 * t - 1.0);
    if (w[3] != 0.f) v += w[3] * (t < pw ? 1.f : -1.f);

    return v;
}

/// The FM algorithms: which operators modulate each one (bits), and the carriers.
constexpr uint8_t ModBy[8][4] {
    { 0b0010, 0b0100, 0b1000, 0 },      // 4›3›2›1
    { 0b0010, 0b1100, 0, 0 },           // 3+4›2›1
    { 0b0110, 0, 0b1000, 0 },           // 4›3›1 + 2›1
    { 0b0010, 0, 0b1000, 0 },           // Two stacks
    { 0b1000, 0b1000, 0b1000, 0 },      // 4›1, 2, 3
    { 0b0010, 0b0100, 0, 0 },           // 3›2›1 + 4
    { 0, 0, 0b1000, 0 },                // 4›3 + 2 + 1
    { 0, 0, 0, 0 }                      // Additive
};

constexpr uint8_t Carriers[8] { 0b0001, 0b0001, 0b0001, 0b0101, 0b0111, 0b1001, 0b0111, 0b1111 };

}

/* --------------------------------------------- Shared -------------------------------------------- */

void GenState::layoutUnison(const GenCtx &ctx, int count, bool supersaw) noexcept
{
    unison = std::clamp(count, 1, MaxUnison);

    if (unison == 1)
    {
        uniCents[0] = 0.f;
        uniPan[0] = 0.f;
        uniGain[0] = 1.f;
        return;
    }

    const double d { ctx.detune };
    double sum { 0.0 };

    for (int u = 0; u < unison; u++)
    {
        const double p { 2.0 * u / (unison - 1) - 1.0 }; // -1 … 1

        if (supersaw)
        {
            // Szabo's offsets are ±0.11 at the edges, shaped (more voices near the center)
            const double r { 0.11 * (p < 0 ? -1.0 : 1.0) * std::pow(std::abs(p), 1.25) * SupersawDetune(d) };
            uniCents[u] = float(1200.0 * std::log2(1.0 + r));
            const double m { 0.75 };
            uniGain[u] = float(std::abs(p) < 1e-6 || (unison % 2 == 0 && std::abs(p) < 2.0 / (unison - 1))
                                   ? -0.55366 * m + 0.99785 : -0.73764 * m * m + 1.2841 * m + 0.044372);
        }
        else
        {
            uniCents[u] = float(p * 60.0 * std::pow(d, 1.5));
            uniGain[u] = 1.f;
        }

        // Alternate sides, the outer voices widest
        uniPan[u] = float(std::clamp(p * ctx.spread * ((u % 2) ? -1.0 : 1.0) * (supersaw ? 1.0 : 1.0), -1.0, 1.0));
        sum += double(uniGain[u]) * uniGain[u];
    }

    const float norm { float(1.0 / std::sqrt(std::max(sum, 1e-9))) };

    for (int u = 0; u < unison; u++)
        uniGain[u] *= norm * (supersaw ? 1.4f : 1.f);
}

void GenState::start(const GenCtx &ctx, bool legato) noexcept
{
    const GenType now { GenType(int(ctx.values[Param::Gen(ctx.gen, GP::Type)])) };

    if (now != type)
        legato = false;

    type = now;

    switch (type)
    {
    case GenType::Analog: startAnalog(ctx, legato); break;
    case GenType::Wavetable: startWavetable(ctx, legato); break;
    case GenType::FM: startFM(ctx, legato); break;
    case GenType::Harmonic: startHarmonic(ctx, legato); break;
    case GenType::Organ: startOrgan(ctx, legato); break;
    case GenType::Noise: startNoise(ctx, legato); break;
    case GenType::String: startPluck(ctx, legato); break;
    case GenType::Bowed: startBowed(ctx, legato); break;
    case GenType::Wind: startWind(ctx, legato); break;
    case GenType::Mallet: startMallet(ctx, legato); break;
    case GenType::Piano: startPiano(ctx, legato); break;
    case GenType::EPiano: startEPiano(ctx, legato); break;
    default: break;
    }
}

void GenState::release(const GenCtx &ctx) noexcept
{
    switch (type)
    {
    case GenType::FM:
        for (Adsr &e : fm.env)
            e.gate(false);
        break;
    case GenType::String:
        pluck.released = true;
        break;
    case GenType::Piano:
        piano.released = true;
        break;
    case GenType::EPiano:
        epiano.released = true;
        break;
    default:
        break;
    }

    (void)ctx;
}

void GenState::render(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    // The type changed while the note plays: it starts over
    const GenType now { GenType(int(ctx.values[Param::Gen(ctx.gen, GP::Type)])) };

    if (now != type)
        start(ctx, false);

    switch (type)
    {
    case GenType::Analog: renderAnalog(ctx, L, R, n); break;
    case GenType::Wavetable: renderWavetable(ctx, L, R, n); break;
    case GenType::FM: renderFM(ctx, L, R, n); break;
    case GenType::Harmonic: renderHarmonic(ctx, L, R, n); break;
    case GenType::Organ: renderOrgan(ctx, L, R, n); break;
    case GenType::Noise: renderNoise(ctx, L, R, n); break;
    case GenType::String: renderPluck(ctx, L, R, n); break;
    case GenType::Bowed: renderBowed(ctx, L, R, n); break;
    case GenType::Wind: renderWind(ctx, L, R, n); break;
    case GenType::Mallet: renderMallet(ctx, L, R, n); break;
    case GenType::Piano: renderPiano(ctx, L, R, n); break;
    case GenType::EPiano: renderEPiano(ctx, L, R, n); break;
    default: break;
    }
}

/* --------------------------------------------- Analog -------------------------------------------- */

void GenState::startAnalog(const GenCtx &ctx, bool legato) noexcept
{
    if (legato)
        return;

    AnalogState &a { analog };
    const bool supersaw { ctx.model == 2 };
    layoutUnison(ctx, ctx.unison, supersaw);
    const float phase { ctx.x[7] };

    for (int u = 0; u < MaxUnison; u++)
    {
        // Free running (a random phase) unless a phase is set; the supersaw is always free
        a.phase[u] = phase < 0.005f || supersaw ? rng.uni() : phase;
        a.master[u] = a.phase[u];
        a.drift[u] = rng.bi() * 0.5f;
        a.driftTarget[u] = rng.bi();
    }

    a.sub = phase < 0.005f ? rng.uni() : 0.0;
    a.pendL = a.pendR = 0.f;
    a.hpL.clear();
    a.hpR.clear();
}

void GenState::renderAnalog(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    AnalogState &a { analog };
    const float *x { ctx.x };
    const bool supersaw { ctx.model == 2 }, vintage { ctx.model == 1 };

    if (ctx.unison != unison)
        layoutUnison(ctx, ctx.unison, supersaw);
    else if (ctx.time > 0.0)
        layoutUnison(ctx, unison, supersaw); // Detune and spread may move

    // The shape's weights
    float w[4] { 0.f, 0.f, 0.f, 0.f };
    {
        const float s { std::clamp(supersaw ? 2.f / 3.f : x[0], 0.f, 1.f) * 3.f };
        const int k { std::min(2, int(s)) };
        const float f { s - float(k) };
        w[k] += 1.f - f;
        w[k + 1] += f;
    }

    const float pw { 0.05f + 0.9f * x[1] };
    const double syncRatio { std::exp2(double(x[2]) * 48.0 / 12.0) };
    const bool sync { x[2] > 0.001f };
    const float sub { x[3] }, fold { x[6] };
    const int subShape { int(std::lround(x[4] * 2.f)) };
    const float driftAmount { x[5] * (vintage ? 14.f : 7.f) + ctx.analog * 3.f };

    // Each voice's drift: a slow random walk
    for (int u = 0; u < unison; u++)
    {
        if (rng.uni() < 0.02f)
            a.driftTarget[u] = rng.bi();

        a.drift[u] += (a.driftTarget[u] - a.drift[u]) * 0.01f;
    }

    const double rate { ctx.rate };
    double inc0[MaxUnison], inc1[MaxUnison];

    for (int u = 0; u < unison; u++)
    {
        const double cents { uniCents[u] + a.drift[u] * driftAmount };
        inc0[u] = NoteHz(ctx.note0 + cents / 100.0) / rate;
        inc1[u] = NoteHz(ctx.note1 + cents / 100.0) / rate;
    }

    float panL[MaxUnison], panR[MaxUnison];

    for (int u = 0; u < unison; u++)
    {
        const float p { (uniPan[u] + 1.f) * 0.25f * float(Pi) };
        panL[u] = std::cos(p) * uniGain[u] * 1.41421f;
        panR[u] = std::sin(p) * uniGain[u] * 1.41421f;
    }

    if (supersaw)
    {
        const double f0 { NoteHz(ctx.note1) };
        a.hpL.highpass(f0 * 0.9, 0.6, rate);
        a.hpR.b0 = a.hpL.b0; a.hpR.b1 = a.hpL.b1; a.hpR.b2 = a.hpL.b2; a.hpR.a1 = a.hpL.a1; a.hpR.a2 = a.hpL.a2;
    }

    const double subInc0 { NoteHz(ctx.note0) / rate * 0.5 }, subInc1 { NoteHz(ctx.note1) / rate * 0.5 };
    const float foldGain { 1.f + fold * 5.f };

    for (int i = 0; i < n; i++)
    {
        const double f { double(i) / n };
        float curL { 0.f }, curR { 0.f };

        for (int u = 0; u < unison; u++)
        {
            const double dtm { inc0[u] + (inc1[u] - inc0[u]) * f };
            const double dt { sync ? dtm * syncRatio : dtm };
            double &t { a.phase[u] };
            const double tPrev { t };
            float prev { 0.f }, now { 0.f };

            if (sync)
            {
                double &m { a.master[u] };
                m += dtm;

                if (m >= 1.0)
                {
                    m -= 1.0;
                    const float xm { float(std::clamp(m / dtm, 0.0, 1.0)) };
                    double tb { tPrev + dt * (1.0 - xm) };
                    tb -= std::floor(tb);
                    const float h { NaiveShape(w, 0.0, pw) - NaiveShape(w, tb, pw) };
                    prev += h * BlepPrev(xm);
                    now += h * BlepNow(xm);
                    t = double(xm) * dt;
                    goto value;
                }
            }

            t += dt;

            if (t >= 1.0)
            {
                t -= 1.0;
                const float xw { float(std::clamp(t / dt, 0.0, 1.0)) };
                const float h { -2.f * w[2] + 2.f * w[3] };
                prev += h * BlepPrev(xw);
                now += h * BlepNow(xw);

                if (w[1] != 0.f)
                {
                    const float ds { float(8.0 * dt) * w[1] };
                    prev += ds * BlampPrev(xw);
                    now += ds * BlampNow(xw);
                }

                if (w[3] != 0.f && t >= pw)
                {
                    const float xp { float(std::clamp((t - pw) / dt, 0.0, 1.0)) };
                    prev += -2.f * w[3] * BlepPrev(xp);
                    now += -2.f * w[3] * BlepNow(xp);
                }
            }
            else
            {
                if (w[3] != 0.f && tPrev < pw && t >= pw)
                {
                    const float xp { float(std::clamp((t - pw) / dt, 0.0, 1.0)) };
                    prev += -2.f * w[3] * BlepPrev(xp);
                    now += -2.f * w[3] * BlepNow(xp);
                }

                if (w[1] != 0.f && tPrev < 0.5 && t >= 0.5)
                {
                    const float xh { float(std::clamp((t - 0.5) / dt, 0.0, 1.0)) };
                    const float ds { float(-8.0 * dt) * w[1] };
                    prev += ds * BlampPrev(xh);
                    now += ds * BlampNow(xh);
                }
            }

        value:
            now += NaiveShape(w, t, pw);

            if (fold > 0.001f)
            {
                // A folder past ±1 (on the corrected wave: smooth enough at the settings used)
                now = Sin1(double(now * foldGain) * 0.25);
                prev *= 0.f;
            }

            a.pendL += prev * panL[u];
            a.pendR += prev * panR[u];
            curL += now * panL[u];
            curR += now * panR[u];
        }

        // The sub (centered)
        if (sub > 0.001f)
        {
            const double dts { subInc0 + (subInc1 - subInc0) * f };
            const double sPrev { a.sub };
            a.sub += dts;
            float v;

            if (subShape == 0)
            {
                if (a.sub >= 1.0)
                    a.sub -= 1.0;
                v = Sin1(a.sub);
            }
            else if (subShape == 1)
            {
                if (a.sub >= 1.0)
                    a.sub -= 1.0;
                v = float(a.sub < 0.5 ? 4.0 * a.sub - 1.0 : 3.0 - 4.0 * a.sub);
            }
            else
            {
                float p { 0.f }, q { 0.f };

                if (a.sub >= 1.0)
                {
                    a.sub -= 1.0;
                    const float xw { float(std::clamp(a.sub / dts, 0.0, 1.0)) };
                    p += 2.f * BlepPrev(xw);
                    q += 2.f * BlepNow(xw);
                }
                else if (sPrev < 0.5 && a.sub >= 0.5)
                {
                    const float xh { float(std::clamp((a.sub - 0.5) / dts, 0.0, 1.0)) };
                    p += -2.f * BlepPrev(xh);
                    q += -2.f * BlepNow(xh);
                }

                v = (a.sub < 0.5 ? 1.f : -1.f) + q;
                a.pendL += p * sub * 0.7f;
                a.pendR += p * sub * 0.7f;
            }

            curL += v * sub * 0.7f;
            curR += v * sub * 0.7f;
        }

        float outL { a.pendL }, outR { a.pendR };
        a.pendL = curL;
        a.pendR = curR;

        if (supersaw)
        {
            outL = a.hpL.run(outL);
            outR = a.hpR.run(outR);
        }

        L[i] += outL * 0.5f;
        R[i] += outR * 0.5f;
    }
}

/* ------------------------------------------- Wavetable ------------------------------------------- */

void GenState::startWavetable(const GenCtx &ctx, bool legato) noexcept
{
    if (legato)
        return;

    layoutUnison(ctx, ctx.unison, false);
    const float phase { ctx.x[5] };

    for (int u = 0; u < MaxUnison; u++)
    {
        wt.phase[u] = phase < 0.005f ? rng.uni() : phase;
        wt.drift[u] = rng.bi() * 0.5f;
        wt.driftTarget[u] = rng.bi();
    }

    wt.sub = 0.0;
}

void GenState::renderWavetable(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    if (!ctx.tables)
        return;

    layoutUnison(ctx, ctx.unison, false);
    const Wavetables &tables { *ctx.tables };
    const float *x { ctx.x };
    const int table { std::clamp(ctx.model, 0, Wavetables::Tables - 1) };
    const float pos { std::clamp(x[0], 0.f, 1.f) * float(Wavetables::Frames - 1) };
    const int fa { std::min(Wavetables::Frames - 2, int(pos)) };
    const float frameMix { pos - float(fa) };
    const int warp { int(std::lround(x[1] * 7.f)) };
    const float amount { x[2] }, sub { x[3] }, driftAmount { x[4] * 7.f + ctx.analog * 3.f };

    // How much faster than the phase the warp reads (for the mip)
    double speed { 1.0 };

    switch (warp)
    {
    case 1: speed = 1.0 + 3.0 * amount; break;
    case 2: speed = 1.0 + 3.0 * amount; break;
    case 3: speed = 1.0 + 7.0 * amount; break;
    case 4: speed = 1.0 / std::max(0.02, 1.0 - 0.96 * amount); break;
    case 5: speed = 1.0 + amount; break;
    case 7: speed = 1.0 + 2.0 * amount; break;
    default: break;
    }

    const double rate { ctx.rate };
    const double hz { NoteHz(std::max(ctx.note0, ctx.note1)) };
    const int mip { Wavetables::MipFor(0.45 * rate / (hz * speed)) };
    const int size { Wavetables::MipSize(mip) };
    const float *ta { tables.mip(table, fa, mip) }, *tb { tables.mip(table, fa + 1, mip) };
    const float levels { std::exp2(1.f + (1.f - amount) * 7.f) };

    auto warped = [&](double p) -> double {
        switch (warp)
        {
        case 1: return std::pow(p, 1.0 + 3.0 * amount);
        case 2: return 1.0 - std::pow(1.0 - p, 1.0 + 3.0 * amount);
        case 3: { const double q { p * (1.0 + 7.0 * amount) }; return q - std::floor(q); }
        case 4:
        {
            const double m { 0.5 - 0.48 * amount };
            return p < m ? p * 0.5 / m : 0.5 + (p - m) * 0.5 / (1.0 - m);
        }
        case 5: { const double mirror { p < 0.5 ? 2.0 * p : 2.0 - 2.0 * p }; return p + (mirror * 0.5 - p) * amount; }
        case 7: { const double q { p + amount * 0.3 * double(Sin1(p)) }; return q - std::floor(q); }
        default: return p;
        }
    };

    for (int u = 0; u < unison; u++)
    {
        if (rng.uni() < 0.02f)
            wt.driftTarget[u] = rng.bi();

        wt.drift[u] += (wt.driftTarget[u] - wt.drift[u]) * 0.01f;
    }

    for (int u = 0; u < unison; u++)
    {
        const double cents { uniCents[u] + wt.drift[u] * driftAmount };
        const double i0 { NoteHz(ctx.note0 + cents / 100.0) / rate }, i1 { NoteHz(ctx.note1 + cents / 100.0) / rate };
        const float p { (uniPan[u] + 1.f) * 0.25f * float(Pi) };
        const float gl { std::cos(p) * uniGain[u] * 1.41421f }, gr { std::sin(p) * uniGain[u] * 1.41421f };
        double &ph { wt.phase[u] };

        for (int i = 0; i < n; i++)
        {
            ph += i0 + (i1 - i0) * (double(i) / n);
            ph -= std::floor(ph);
            const double q { warped(ph) * size };
            const int k { std::min(size - 1, int(q)) };
            const float fr { float(q - k) };
            const float va { ta[k] + (ta[k + 1] - ta[k]) * fr }, vb { tb[k] + (tb[k + 1] - tb[k]) * fr };
            float v { va + (vb - va) * frameMix };

            if (warp == 6)
                v = std::round(v * levels) / levels;

            L[i] += v * gl * 0.5f;
            R[i] += v * gr * 0.5f;
        }
    }

    if (sub > 0.001f)
    {
        const double i0 { NoteHz(ctx.note0) / rate * 0.5 }, i1 { NoteHz(ctx.note1) / rate * 0.5 };

        for (int i = 0; i < n; i++)
        {
            wt.sub += i0 + (i1 - i0) * (double(i) / n);
            wt.sub -= std::floor(wt.sub);
            const float v { Sin1(wt.sub) * sub * 0.5f };
            L[i] += v;
            R[i] += v;
        }
    }
}

/* ----------------------------------------------- FM ---------------------------------------------- */

void GenState::startFM(const GenCtx &ctx, bool legato) noexcept
{
    const double *v { ctx.values };
    const float keyScale { ctx.x[2] };
    const double timeScale { std::exp2(-keyScale * (double(ctx.key) - 60.0) / 24.0) };

    for (int op = 0; op < Ops; op++)
    {
        Adsr &e { fm.env[op] };
        e.rate = ctx.rate;
        e.set(v[Param::GenOp(ctx.gen, op, GP::OpAttack)], v[Param::GenOp(ctx.gen, op, GP::OpDecay)] * timeScale,
              v[Param::GenOp(ctx.gen, op, GP::OpSustain)], v[Param::GenOp(ctx.gen, op, GP::OpRelease)] * timeScale, 0.0, 0.6);

        if (!legato)
        {
            e.out = 0.f;
            e.gate(true);
        }
        else if (e.stage == Adsr::Release || e.stage == Adsr::Idle)
            e.gate(true);
    }

    if (legato)
        return;

    layoutUnison(ctx, ctx.unison, false);

    for (int u = 0; u < MaxUnison; u++)
        for (int op = 0; op < Ops; op++)
        {
            fm.phase[u][op] = u == 0 ? 0.0 : rng.uni();
            fm.fb[u][0] = fm.fb[u][1] = 0.f;
        }
}

void GenState::renderFM(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    const double *v { ctx.values };
    const int alg { std::clamp(ctx.model, 0, 7) };
    const float feedback { ctx.x[0] }, bright { float(XValue(XInfo(GenType::FM, 1), ctx.x[1])) }, keyScale { ctx.x[2] };
    const float driftCents { ctx.x[3] * 4.f + ctx.analog * 2.f };
    layoutUnison(ctx, ctx.unison, false);

    double ratio[Ops];
    float level[Ops];
    int carriers { 0 };

    for (int op = 0; op < Ops; op++)
    {
        const int coarse { int(v[Param::GenOp(ctx.gen, op, GP::Coarse)]) };
        ratio[op] = (coarse == 0 ? 0.5 : double(coarse)) * (1.0 + v[Param::GenOp(ctx.gen, op, GP::OpFine)]);
        const float sens { float(v[Param::GenOp(ctx.gen, op, GP::OpVelocity)]) };
        const float lv { std::clamp(ctx.opLevel[op], 0.f, 1.f) };
        level[op] = lv * lv * (1.f - sens * (1.f - ctx.velocity));

        if (Carriers[alg] & (1 << op))
            carriers++;
        else
        {
            // Modulators: their index, brighter or darker, less up the keyboard
            level[op] *= bright * float(std::exp2(-keyScale * std::max(0.0, double(ctx.key) - 60.0) / 24.0));
        }
    }

    const float carrierNorm { 1.f / std::sqrt(float(std::max(1, carriers))) };
    constexpr float IndexCycles { 8.f / float(TwoPi) };
    const float fbAmount { feedback * feedback * 0.3f };
    const double rate { ctx.rate };
    double base0[MaxUnison], base1[MaxUnison];

    for (int u = 0; u < unison; u++)
    {
        // Each unison voice drifts a little on its own
        const double drift { u ? double(rng.bi()) * driftCents * 0.05 : 0.0 };
        base0[u] = NoteHz(ctx.note0 + (uniCents[u] + drift) / 100.0) / rate;
        base1[u] = NoteHz(ctx.note1 + (uniCents[u] + drift) / 100.0) / rate;
    }

    for (int i = 0; i < n; i++)
    {
        float env[Ops];

        for (int op = 0; op < Ops; op++)
            env[op] = fm.env[op].run() * level[op];

        const double f { double(i) / n };
        float outL { 0.f }, outR { 0.f };

        for (int u = 0; u < unison; u++)
        {
            const double base { base0[u] + (base1[u] - base0[u]) * f };
            float r[Ops] {};

            for (int op = Ops - 1; op >= 0; op--)
            {
                double pm { 0.0 };
                const uint8_t mods { ModBy[alg][op] };

                for (int j = op + 1; j < Ops; j++)
                    if (mods & (1 << j))
                        pm += r[j] * IndexCycles;

                if (op == Ops - 1 && fbAmount > 0.f)
                    pm += fbAmount * 0.5f * (fm.fb[u][0] + fm.fb[u][1]);

                double &ph { fm.phase[u][op] };
                ph += base * ratio[op];
                ph -= std::floor(ph);
                const float s { Sin1(ph + pm) };
                r[op] = s * env[op];

                if (op == Ops - 1)
                {
                    fm.fb[u][1] = fm.fb[u][0];
                    fm.fb[u][0] = s * std::min(1.f, env[op] * 4.f);
                }
            }

            float c { 0.f };

            for (int op = 0; op < Ops; op++)
                if (Carriers[alg] & (1 << op))
                    c += r[op];

            const float p { (uniPan[u] + 1.f) * 0.25f * float(Pi) };
            outL += c * std::cos(p) * uniGain[u];
            outR += c * std::sin(p) * uniGain[u];
        }

        L[i] += outL * carrierNorm * 0.6f;
        R[i] += outR * carrierNorm * 0.6f;
    }
}

/* -------------------------------------------- Harmonic ------------------------------------------- */

void GenState::startHarmonic(const GenCtx &ctx, bool legato) noexcept
{
    if (legato && partials.started)
        return;

    partials.started = true;

    for (int p = 0; p < MaxPlayers; p++)
        for (int k = 0; k < MaxPartials; k++)
        {
            const float ph { float(TwoPi) * rng.uni() };
            partials.c[p][k] = std::cos(ph);
            partials.s[p][k] = std::sin(ph);
        }

    for (int k = 0; k < MaxPartials; k++)
    {
        partials.amp[k] = 0.f;
        partials.shimmer[k] = 0.f;
        partials.shimmerTarget[k] = rng.bi();
    }

    layoutUnison(ctx, std::min(ctx.unison, MaxPlayers), false);
}

void GenState::renderPartials(const GenCtx &ctx, double base0, double base1, const float *amp, int count, float width,
                              const float *stretch, float *L, float *R, int n) noexcept
{
    const double rate { ctx.rate };
    const int players { std::min(unison, MaxPlayers) };
    count = std::min(count, MaxPartials);
    const double baseMid { (base0 + base1) * 0.5 };
    float target[MaxPartials];

    for (int k = 0; k < count; k++)
    {
        const double f { baseMid * (k + 1) * (stretch ? stretch[k] : 1.f) };
        // Fade out partials nearing Nyquist
        const double room { std::clamp((0.45 * rate - f) / (0.05 * rate), 0.0, 1.0) };
        target[k] = amp[k] * float(room);
    }

    for (int p = 0; p < players; p++)
    {
        const float pan { (uniPan[p] + 1.f) * 0.25f * float(Pi) };
        const float pl { std::cos(pan) * uniGain[p] * 1.41421f }, pr { std::sin(pan) * uniGain[p] * 1.41421f };
        const double detune { std::exp2(uniCents[p] / 1200.0) };

        for (int k = 0; k < count; k++)
        {
            if (target[k] < 1e-6f && partials.amp[k] < 1e-6f)
                continue;

            const double f { baseMid * (k + 1) * (stretch ? stretch[k] : 1.f) * detune };

            if (f >= 0.49 * rate)
                continue;

            const double w { TwoPi * f / rate };
            const float cw { float(std::cos(w)) }, sw { float(std::sin(w)) };
            float c { partials.c[p][k] }, s { partials.s[p][k] };
            const float g { 1.5f - 0.5f * (c * c + s * s) };
            c *= g;
            s *= g;
            const float a0 { partials.amp[k] }, da { (target[k] - a0) / float(n) };
            const float side { (k % 2) ? -width : width };
            const float gl { pl * (1.f - side) }, gr { pr * (1.f + side) };
            float a { a0 };

            for (int i = 0; i < n; i++)
            {
                const float nc { c * cw - s * sw };
                s = c * sw + s * cw;
                c = nc;
                a += da;
                L[i] += s * a * gl;
                R[i] += s * a * gr;
            }

            partials.c[p][k] = c;
            partials.s[p][k] = s;
        }
    }

    for (int k = 0; k < count; k++)
        partials.amp[k] = target[k];
}

void GenState::renderHarmonic(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    const float *x { ctx.x };
    const float tilt { x[0] * 2.f - 1.f }, oddEven { x[1] * 2.f - 1.f }, stretchAmount { x[2] };
    const double formantHz { XValue(XInfo(GenType::Harmonic, 3), x[3]) };
    const float formantAmount { x[4] };
    const int count { int(XValue(XInfo(GenType::Harmonic, 5), x[5])) };
    const float decay { x[6] }, shimmer { x[7] }, width { x[8] };
    const double f0 { NoteHz(ctx.note1) };
    const double B { double(stretchAmount) * stretchAmount * 0.003 };
    float amp[MaxPartials], stretch[MaxPartials];
    float sum { 0.f };

    if (ctx.unison != unison)
        layoutUnison(ctx, std::min(ctx.unison, MaxPlayers), false);

    for (int k = 0; k < MaxPartials; k++)
    {
        const int h { k + 1 };
        const bool odd { h % 2 == 1 };
        float a;

        switch (ctx.model)
        {
        case 1: a = odd ? 1.f / h : 0.f; break;                       // Square
        case 2: a = odd ? 1.f / float(h * h) : 0.f; break;            // Triangle
        case 3: a = 1.f / float(h * h); break;                       // Soft
        case 4: a = 1.f / std::sqrt(float(h)); break;                 // Bright
        case 5: a = odd ? 1.f / h : 0.25f / h; break;                  // Hollow
        default: a = 1.f / h; break;                                  // Saw
        }

        a *= std::pow(float(h), tilt);

        if (h > 1)
            a *= odd ? std::max(0.f, 1.f - oddEven) : std::max(0.f, 1.f + oddEven);

        if (h > count)
            a = 0.f;

        stretch[k] = float(std::sqrt(1.0 + B * h * h));

        if (formantAmount > 0.f)
        {
            const double d { std::log2(f0 * h * stretch[k] / formantHz) / 0.35 };
            a *= 1.f + formantAmount * 6.f * float(std::exp(-d * d));
        }

        if (decay > 0.f)
            a *= float(std::exp(-ctx.time * decay * 4.0 * std::pow(double(h - 1), 0.8)));

        if (shimmer > 0.f)
        {
            if (rng.uni() < 0.03f)
                partials.shimmerTarget[k] = rng.bi();

            partials.shimmer[k] += (partials.shimmerTarget[k] - partials.shimmer[k]) * 0.02f;
            stretch[k] *= float(std::exp2(partials.shimmer[k] * shimmer * 15.f / 1200.f));
        }

        amp[k] = a;
        sum += a * a;
    }

    const float norm { sum > 0.f ? 0.45f / std::sqrt(sum) : 0.f };

    for (float &a : amp)
        a *= norm;

    renderPartials(ctx, NoteHz(ctx.note0), NoteHz(ctx.note1), amp, MaxPartials, width, stretch, L, R, n);
}

/* --------------------------------------------- Organ --------------------------------------------- */

namespace
{

/// The drawbars' tempered offsets (semitones) from the key: 16' 5⅓' 8' 4' 2⅔' 2' 1⅗' 1⅓' 1'.
constexpr int DrawbarSemis[9] { -12, 7, 0, 12, 19, 24, 28, 31, 36 };
/// Pipe and transistor ranks: which harmonic of the 16' base each footage is.
constexpr int RankBase[9] { 1, 3, 2, 4, 6, 8, 10, 12, 16 };

float DrawbarGain(float x) noexcept
{
    const int level { int(std::lround(x * 8.f)) };
    return level ? float(DbGain(-3.0 * (8 - level))) : 0.f;
}

}

void GenState::startOrgan(const GenCtx &ctx, bool legato) noexcept
{
    OrganState &o { organ };

    if (!legato)
    {
        for (int j = 0; j < 9; j++)
        {
            o.wheel[j] = rng.uni();
            o.gain[j] = 0.f;
            // Busbar contacts close one after the other, within 3 ms
            o.contactAt[j] = int(rng.uni() * 0.003f * float(ctx.rate));
        }

        o.leak[0] = rng.uni();
        o.leak[1] = rng.uni();
        o.sample = 0;
        o.clickEnv = 1.f;
        o.click.setup(2500.0, 0.8, ctx.rate);
        o.click.clear();
        o.chiff = 1.f;
        startHarmonic(ctx, false);
    }

    if (ctx.percussion)
    {
        o.percEnv = 1.f;
        o.perc[0] = rng.uni();
        o.perc[1] = rng.uni();
    }
}

void GenState::renderOrgan(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    OrganState &o { organ };
    const float *x { ctx.x };
    const double rate { ctx.rate };
    const int model { ctx.model };
    float levels[9];
    float total { 0.f };

    for (int j = 0; j < 9; j++)
    {
        levels[j] = DrawbarGain(x[j]);
        total += levels[j];
    }

    const float perc2 { x[9] }, perc3 { x[10] }, click { x[12] }, leakage { x[13] };
    const bool percOn { perc2 > 0.005f || perc3 > 0.005f };
    const double percSeconds { XValue(XInfo(GenType::Organ, 11), x[11]) };
    o.percCoef = float(std::exp(-6.9 / (percSeconds * rate)));

    if (model >= 2)
    {
        // Pipe and transistor: additive on the 16' base
        float amp[MaxPartials] {};

        for (int j = 0; j < 9; j++)
        {
            if (levels[j] <= 0.f)
                continue;

            for (int m = 1; m <= 9; m++)
            {
                const int h { RankBase[j] * m };

                if (h > MaxPartials)
                    break;

                float a;

                if (model == 3)
                    a = (m % 2) ? 1.f / m : 0.12f / m; // Transistor: square-ish
                else if (j == 0 || j == 1 || j == 4 || j == 6 || j == 7)
                    a = (m % 2) ? 1.f / float(m * m) : (m == 2 ? 0.08f : 0.f); // Stopped flutes
                else
                    a = std::pow(float(m), -1.3f) * (m == 2 ? 1.25f : 1.f); // Principals

                amp[h - 1] += a * levels[j];

                if (j == 8 && m <= 3 && 24 * m <= MaxPartials) // The mixture's second rank
                    amp[24 * m - 1] += a * levels[j] * 0.7f;
            }
        }

        // Pipes speak slowly (more so in the bass); transistors at once
        const float speak { model == 2 ? float(1.0 - std::exp(-ctx.time / (0.02 + 0.04 * std::clamp((72.0 - ctx.key) / 36.0, 0.0, 1.0)))) : 1.f };
        float sum { 0.f };

        for (float a : amp)
            sum += a * a;

        const float norm { sum > 0.f ? 0.4f / std::sqrt(sum) * std::min(1.f, std::sqrt(sum) * 0.9f) : 0.f };

        for (float &a : amp)
            a *= norm * speak;

        // The chiff: the 8' overblowing an octave for a moment
        if (model == 2)
            amp[3] += 0.15f * click * o.chiff;

        o.chiff *= float(std::exp(-double(n) / (0.05 * rate)));
        renderPartials(ctx, NoteHz(ctx.note0) * 0.5, NoteHz(ctx.note1) * 0.5, amp, MaxPartials, 0.15f, nullptr, L, R, n);

        // Wind (pipe) noise and the chiff's breath
        if (model == 2)
            for (int i = 0; i < n; i++)
            {
                float lp, bp;
                o.click.run(rng.bi(), lp, bp);
                const float v { bp * (leakage * 0.01f + click * 0.06f * o.chiff) };
                L[i] += v;
                R[i] += v;
            }

        return;
    }

    // Tonewheels
    const bool vintage { model == 1 };
    double inc[9];
    const double note { (ctx.note0 + ctx.note1) * 0.5 };

    for (int j = 0; j < 9; j++)
    {
        double f { NoteHz(note + DrawbarSemis[j]) };

        while (f < 32.7)
            f *= 2.0; // The 16' repeats in its lowest octave

        while (f > 5900.0)
            f *= 0.5; // The top wheels fold back

        inc[j] = f / rate;
    }

    if (percOn)
        levels[8] = 0.f; // Percussion takes the 1' busbar

    const float norm { 0.9f / std::max(1.f, total * 0.5f) };
    const float contactCoef { click > 0.98f ? 1.f : float(1.0 - std::exp(-1.0 / ((0.004 * (1.0 - click) + 0.00005) * rate))) };
    const float h3 { vintage ? 0.04f : 0.015f };
    const double leakInc[2] { NoteHz(note - 1.0) / rate, NoteHz(note + 1.0) / rate };
    const double percInc[2] { NoteHz(note + 12.0) / rate, NoteHz(note + 19.0) / rate };
    const float leakGain { leakage * (vintage ? 0.02f : 0.008f) * (levels[2] + levels[0]) };
    const float clickDecay { float(std::exp(-1.0 / (0.003 * rate))) };

    for (int i = 0; i < n; i++)
    {
        float sum { 0.f };

        for (int j = 0; j < 9; j++)
        {
            const float target { ctx.gate && o.sample >= o.contactAt[j] ? levels[j] : 0.f };
            o.gain[j] += (target - o.gain[j]) * contactCoef;

            if (o.gain[j] < 1e-5f && target == 0.f)
                continue;

            o.wheel[j] += inc[j];
            o.wheel[j] -= std::floor(o.wheel[j]);
            const float s { Sin1(o.wheel[j]) };
            sum += (s + h3 * Sin1(o.wheel[j] * 3.0) * (inc[j] * rate < 300.0 ? 1.f : 0.3f)) * o.gain[j];
        }

        if (leakGain > 0.f)
            for (int k = 0; k < 2; k++)
            {
                o.leak[k] += leakInc[k];
                o.leak[k] -= std::floor(o.leak[k]);
                sum += Sin1(o.leak[k]) * leakGain;
            }

        if (o.percEnv > 1e-4f && percOn)
        {
            for (int k = 0; k < 2; k++)
            {
                o.perc[k] += percInc[k];
                o.perc[k] -= std::floor(o.perc[k]);
            }

            sum += (Sin1(o.perc[0]) * perc2 + Sin1(o.perc[1]) * perc3) * o.percEnv * 1.2f;
            o.percEnv *= o.percCoef;
        }

        // Key click: the contacts' noise
        float lp, bp;
        o.click.run(rng.bi(), lp, bp);
        const float c { bp * o.clickEnv * click * 0.35f };
        o.clickEnv *= clickDecay;

        const float v { sum * norm + c };
        L[i] += v;
        R[i] += v;
        o.sample++;
    }
}

/* --------------------------------------------- Noise --------------------------------------------- */

void GenState::startNoise(const GenCtx &ctx, bool legato) noexcept
{
    if (legato)
        return;

    for (int c = 0; c < 2; c++)
    {
        noise.tone[c].clear();
        noise.pitched[c].clear();
    }

    (void)ctx;
}

void GenState::renderNoise(const GenCtx &ctx, float *L, float *R, int n) noexcept
{
    NoiseState &s { noise };
    const float *x { ctx.x };
    const float color { x[0] * 2.f - 1.f }, pitched { x[1] }, res { x[2] }, width { x[3] };
    const double rate { ctx.rate };
    const double hz { NoteHz(ctx.note1) };
    const bool lowpass { color < 0.f };
    const double cut { lowpass ? 20000.0 * std::exp2(color * 9.0) : 20.0 * std::exp2(color * 9.0) };
    const double q { 1.0 + res * 80.0 };

    for (int c = 0; c < 2; c++)
    {
        s.tone[c].setup(cut, 0.7071, rate);
        s.pitched[c].setup(hz, q, rate);
    }

    const float pitchedGain { float(std::sqrt(q)) * 0.7f };

    for (int i = 0; i < n; i++)
    {
        float v[2];

        for (int c = 0; c < 2; c++)
        {
            const float w { rng.bi() };
            float o;

            switch (ctx.model)
            {
            case 1: // Pink (Kellet)
            {
                float *b { s.pink[c] };
                b[0] = 0.99886f * b[0] + w * 0.0555179f;
                b[1] = 0.99332f * b[1] + w * 0.0750759f;
                b[2] = 0.96900f * b[2] + w * 0.1538520f;
                b[3] = 0.86650f * b[3] + w * 0.3104856f;
                b[4] = 0.55000f * b[4] + w * 0.5329522f;
                b[5] = -0.7616f * b[5] - w * 0.0168980f;
                o = (b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + b[6] + w * 0.5362f) * 0.11f * 2.5f;
                b[6] = w * 0.115926f;
                break;
            }
            case 2: // Brown
                s.brown[c] = std::clamp(0.997f * s.brown[c] + 0.03f * w, -1.f, 1.f);
                o = s.brown[c] * 2.5f;
                break;
            case 3: // Crackle
                o = rng.uni() < 0.002f ? rng.bi() * 2.f : 0.f;
                break;
            case 4: // Digital: sample and hold at the note's rate
                if (c == 0)
                {
                    s.phase += hz * 4.0 / rate;

                    if (s.phase >= 1.0)
                    {
                        s.phase -= std::floor(s.phase);
                        s.hold[0] = rng.bi();
                        s.hold[1] = rng.bi();
                    }
                }
                o = s.hold[c];
                break;
            default:
                o = w;
                break;
            }

            float lp, bp;
            const float hp { s.tone[c].run(o, lp, bp) };
            o = std::abs(color) < 0.01f ? o : lowpass ? lp : hp;

            if (pitched > 0.f)
            {
                float plp, pbp;
                s.pitched[c].run(o, plp, pbp);
                o = o * (1.f - pitched) + pbp * s.pitched[c].k * pitchedGain * pitched;
            }

            v[c] = o;
        }

        const float mid { (v[0] + v[1]) * 0.5f }, side { (v[0] - v[1]) * 0.5f * width };
        L[i] += (mid + side) * 0.35f;
        R[i] += (mid - side) * 0.35f;
    }
}

}
