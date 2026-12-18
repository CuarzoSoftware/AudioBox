/*
 * AudioBox Piano: each key's physics (see Model.h).
 *
 * The string scale (lengths, tensions, wound bass strings) is a 2 m grand's, the hammers'
 * masses, stiffnesses and exponents interpolate Chaigne and Askenfelt's measured hammers (1994),
 * the strike point goes from 1/8 of the string in the bass and middle to 1/15 at the top. The
 * measurements (Calibration.h) give the tuning, B and the decay times; the models (concert grand,
 * upright, fortepiano) scale them as their strings, soundboards and hammers differ.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Model.h"
#include "Calibration.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace Piano
{

namespace
{

using cd = std::complex<double>;

constexpr double Pi { 3.14159265358979323846 };
constexpr double TwoPi { 2.0 * Pi };
constexpr double Ln1000 { 6.907755278982137 }; ///< T60 to nepers: σ = Ln1000 / T60

/* -------------------------------------------- Tables --------------------------------------------- */

/// A small deterministic random generator (each key always the same).
struct Rng
{
    uint32_t s;
    explicit Rng(uint32_t seed) noexcept : s(seed ? seed : 1u) {}
    double uni() noexcept { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return double(s >> 8) / 16777216.0; }
    double bi() noexcept { return uni() * 2.0 - 1.0; }
};

constexpr int HKeys { 8 };
constexpr double HKey[HKeys] { 21, 36, 48, 60, 72, 84, 96, 108 };
constexpr double HMass[HKeys] { 6.0, 4.9, 3.6, 3.0, 2.6, 2.3, 2.15, 2.0 };     ///< Grams (the head)
constexpr double HLogK[HKeys] { 8.4, 8.6, 9.25, 9.65, 10.1, 10.6, 11.0, 11.4 }; ///< log10(N/m^p)
constexpr double HExp[HKeys] { 2.25, 2.3, 2.4, 2.5, 2.65, 2.8, 3.0, 3.1 };
constexpr double HStrike[HKeys] { 0.122, 0.122, 0.122, 0.12, 0.105, 0.085, 0.072, 0.064 }; ///< Of the string

double Table(const double *x, const double *y, int n, double at) noexcept
{
    if (at <= x[0])
        return y[0];

    for (int i = 1; i < n; i++)
        if (at <= x[i])
            return y[i - 1] + (y[i] - y[i - 1]) * (at - x[i - 1]) / (x[i] - x[i - 1]);

    return y[n - 1];
}

/// A measured table at (key, frequency): linear in log frequency between the knots.
double Knot(const float (&table)[Keys][Calibration::Knots], int key, double hz) noexcept
{
    const int k { std::clamp(key - FirstKey, 0, Keys - 1) };
    const double at { std::clamp(2.0 * std::log2(std::max(hz, 1.0) / double(Calibration::FirstKnot)), 0.0, double(Calibration::Knots - 1)) };
    const int i { std::min(int(at), Calibration::Knots - 2) };
    const double t { at - i };
    return double(table[k][i]) * (1.0 - t) + double(table[k][i + 1]) * t;
}

/// What makes the models differ from the measured grand.
struct ModelDesign
{
    double lengthBass, lengthTreble;   ///< String length ×
    double tension;                    ///< ×
    double bBass, bTreble;             ///< Inharmonicity ×
    double sustain, prompt;            ///< Decay times ×
    double afterDb;
    double hammerMass, hammerLogK, hammerExp;
    double strike;                     ///< Strike point ×
    int single, double_;               ///< Keys up to these: one, then two strings
    double unison;                     ///< Unison width ×
    double damping;                    ///< Damping time ×
    double levelDb;
};

constexpr ModelDesign Models[int(Model::Count)] {
    // Grand: the measured instrument
    { 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 0.0, 1.0, 0.0, 0.0, 1.0, 28, 40, 1.0, 1.0, 0.0 },
    // Concert grand: longer bass strings (less inharmonic, longer), a bigger soundboard
    { 1.22, 1.03, 1.08, 0.62, 0.9, 1.25, 1.15, 1.0, 1.05, 0.02, 0.0, 1.0, 27, 39, 0.9, 1.15, 1.5 },
    // Upright: short bass strings, a small soundboard, shorter and brighter
    { 0.62, 0.92, 0.95, 2.4, 1.35, 0.68, 0.72, -3.0, 0.95, 0.15, 0.05, 1.05, 28, 40, 1.2, 0.8, -1.0 },
    // Fortepiano (around 1800): thin strings at low tension, light leather hammers, two strings in the bass
    { 0.72, 0.9, 0.45, 1.6, 1.4, 0.38, 0.5, -4.0, 0.42, 0.55, -0.25, 1.1, 20, 52, 1.5, 0.45, -3.0 },
};

const ModelDesign &ModelOf(const Settings &s) noexcept { return Models[std::clamp(s.model, 0, int(Model::Count) - 1)]; }

/// Temperaments: cents from equal temperament for C … B (A at 0).
constexpr double TemperamentCents[int(Temperament::Count)][12] {
    { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 11.7, 1.9, 3.9, 5.8, 1.9, 9.7, 0.0, 7.8, 3.9, 0.0, 7.8, 3.9 },          // Werckmeister III
    { 10.3, 0.5, 3.5, 4.4, -3.4, 8.3, 0.5, 6.9, 2.5, 0.0, 6.4, -1.4 },        // Kirnberger III
    { 10.3, -13.7, 3.4, 20.5, -3.4, 13.7, -10.3, 6.8, -17.1, 0.0, 17.1, -6.8 }, // Quarter-comma meantone
    { 5.9, -0.2, 2.0, 2.0, -2.0, 7.8, -2.1, 3.9, 0.0, 0.0, 5.9, -2.0 },        // Young
};

/// The roots of 1 = κ·Σ 1/(d_s − λ) (S ≤ 3): the coupled partial's eigenvalues (Durand–Kerner).
int CoupledModes(const cd *d, int S, cd kappa, cd *lambda) noexcept
{
    if (S == 1)
    {
        lambda[0] = d[0] - kappa;
        return 1;
    }

    // Π(d_s − λ) − κ·Σ_s Π_{t≠s}(d_t − λ) = 0, as a monic polynomial in λ (with a sign: (−1)^S)
    auto poly = [&](cd x) {
        cd prod { 1.0 }, sum { 0.0 };

        for (int s = 0; s < S; s++)
        {
            cd other { 1.0 };

            for (int t = 0; t < S; t++)
                if (t != s)
                    other *= d[t] - x;

            sum += other;
            prod *= d[s] - x;
        }

        const cd value { prod - kappa * sum };
        return S % 2 ? -value : value;
    };

    for (int s = 0; s < S; s++)
        lambda[s] = d[s] - kappa * (0.6 + 0.3 * s) + cd(0.0, 1e-3 * (s + 1));

    for (int it = 0; it < 80; it++)
    {
        double change { 0.0 };

        for (int s = 0; s < S; s++)
        {
            cd den { 1.0 };

            for (int t = 0; t < S; t++)
                if (t != s)
                    den *= lambda[s] - lambda[t];

            if (std::abs(den) < 1e-300)
                den = cd(1e-12, 0.0);

            const cd step { poly(lambda[s]) / den };
            lambda[s] -= step;
            change = std::max(change, std::abs(step));
        }

        if (change < 1e-10)
            break;
    }

    return S;
}

}

/* ------------------------------------------- Settings -------------------------------------------- */

Settings ReadSettings(const Params &p) noexcept
{
    Settings s {};
    s.volumeDb = p.get(Param::Volume);
    s.dynamicsDb = p.get(Param::Dynamics);
    s.touch = p.get(Param::Touch);
    s.tune = p.get(Param::Tune);
    s.stretch = p.get(Param::Stretch);
    s.temperament = int(std::lrint(p.get(Param::Temperament)));
    s.unisonWidth = p.get(Param::UnisonWidth);
    s.condition = p.get(Param::Condition);
    s.hardness = p.get(Param::Hardness);
    s.hardnessVelocity = p.get(Param::HardnessVelocity);
    s.strikePoint = p.get(Param::StrikePoint);
    s.hammerNoise = p.get(Param::HammerNoise);
    s.brightness = p.get(Param::Brightness);
    s.softLevel = p.get(Param::SoftLevel);
    s.felt = p.get(Param::Felt);
    s.model = int(std::lrint(p.get(Param::Model)));
    s.sustain = p.get(Param::Sustain);
    s.directSound = p.get(Param::DirectSound);
    s.aftersoundDb = p.get(Param::Aftersound);
    s.inharmonicity = p.get(Param::Inharmonicity);
    s.sympathetic = p.get(Param::Sympathetic);
    s.duplex = p.get(Param::Duplex);
    s.longitudinal = p.get(Param::Longitudinal);
    s.boardSize = p.get(Param::BoardSize);
    s.damperPosition = p.get(Param::DamperPosition);
    s.dampingTime = p.get(Param::DampingTime);
    s.lastDamper = int(std::lrint(p.get(Param::LastDamper)));
    s.releaseNoise = p.get(Param::ReleaseNoise);
    s.pedalNoise = p.get(Param::PedalNoise);
    s.actionNoise = p.get(Param::ActionNoise);
    s.perspective = int(std::lrint(p.get(Param::Perspective)));
    s.width = p.get(Param::Width);
    s.lid = p.get(Param::Lid);
    s.reverbDb = p.get(Param::Reverb);
    s.room = p.get(Param::Room);
    s.quality = int(std::lrint(p.get(Param::Quality)));
    return s;
}

bool SameDesign(const Settings &a, const Settings &b) noexcept
{
    return a.tune == b.tune && a.stretch == b.stretch && a.temperament == b.temperament && a.unisonWidth == b.unisonWidth
        && a.condition == b.condition && a.hardness == b.hardness && a.hardnessVelocity == b.hardnessVelocity
        && a.strikePoint == b.strikePoint && a.hammerNoise == b.hammerNoise && a.brightness == b.brightness
        && a.softLevel == b.softLevel && a.felt == b.felt && a.model == b.model && a.sustain == b.sustain
        && a.directSound == b.directSound && a.aftersoundDb == b.aftersoundDb && a.inharmonicity == b.inharmonicity
        && a.sympathetic == b.sympathetic && a.duplex == b.duplex && a.longitudinal == b.longitudinal
        && a.damperPosition == b.damperPosition && a.dampingTime == b.dampingTime && a.quality == b.quality;
}

/* -------------------------------------------- Tuning --------------------------------------------- */

double KeyHz(const Settings &s, int key) noexcept
{
    const int k { std::clamp(key, FirstKey, LastKey) };
    Rng rng { 0x51A7u + uint32_t(k) * 2654435761u };
    double cents { double(Calibration::Cents[k - FirstKey]) * s.stretch };
    cents += TemperamentCents[std::clamp(s.temperament, 0, int(Temperament::Count) - 1)][k % 12];
    cents += s.condition * s.condition * 14.0 * rng.bi(); // A piano out of tune
    return s.tune * std::exp2((k - 69) / 12.0 + cents / 1200.0);
}

double HammerSpeed(const Settings &s, double velocity) noexcept
{
    // Touch bends the curve (light: louder sooner), Dynamics spreads it (the hammer's speed, so
    // about the sound's level: 1 m/s more or less doubles the force… the measured grand spans 26 dB
    // between its pp and ff)
    const double v { std::clamp(velocity, 0.0, 1.0) };
    const double curve { std::pow(v, std::exp2(s.touch * 1.2)) };
    return 6.0 * std::pow(10.0, -s.dynamicsDb / 20.0 * (1.0 - curve));
}

void StrikeKey(Strings &st, double velocity) noexcept
{
    // Where the velocity falls between the recorded dynamics (flat beyond them), in dB
    const float *v { Calibration::DynamicVelocity };
    int d { velocity <= double(v[1]) ? 0 : 1 };
    const double t { std::clamp((velocity - double(v[d])) / double(v[d + 1] - v[d]), 0.0, 1.0) };

    for (int i = 0; i < MaxPartials; i++)
    {
        const double db { double(st.dynamicDb[d][i]) * (1.0 - t) + double(st.dynamicDb[d + 1][i]) * t };
        const float c { float(std::pow(10.0, db / 20.0)) };

        for (int j = 0; j < MaxModes; j++)
        {
            st.obr[j][i] = st.bbr[j][i] * c;
            st.obi[j][i] = st.bbi[j][i] * c;
        }

        st.physical[i] = st.base[i] > 0.f ? 1.f / (st.base[i] * c) : 0.f;
    }
}

double DampingSeconds(const Settings &s, int key) noexcept
{
    return s.dampingTime * ModelOf(s).damping * std::exp2((60 - key) / 22.0);
}

/* -------------------------------------------- Design --------------------------------------------- */

void DesignKey(const Settings &s, int key, double rate, double soft, bool clear,
               Strings &st, Hammer &hammer, Longitudinal &lg, Sympathy &sy, KeyInfo *info) noexcept
{
    const int k { std::clamp(key, FirstKey, LastKey) };
    const int idx { k - FirstKey };
    const ModelDesign &m { ModelOf(s) };
    Rng rng { 0x9E37u + uint32_t(k) * 7919u };

    // The strings: how many, how long, how tense, how heavy
    const int S { k <= m.single ? 1 : k <= m.double_ ? 2 : 3 };
    const double bassness { std::clamp((60.0 - k) / 39.0, 0.0, 1.0) };
    const double lengthScale { m.lengthBass * bassness + m.lengthTreble * (1.0 - bassness) };
    double L;

    if (k >= 60)
        L = 0.62 * std::exp2(-(k - 60) / 12.0 * 0.9);
    else if (k >= 40)
        L = 0.62 * std::exp2((60 - k) / 12.0 * 0.75);
    else
        L = 1.47 + (40 - k) * 0.0068;

    L *= lengthScale;
    const bool wound { k < 47 };
    const double T0 { (wound ? 780.0 + (47 - k) * 35.0 : 780.0) * m.tension };
    const double f1 { KeyHz(s, k) };
    const double mu { T0 / std::pow(2.0 * L * f1, 2.0) };
    const double core { wound ? (1.05 + (47 - k) * 0.016) * 1e-3 : std::sqrt(4.0 * mu / (Pi * 7850.0)) };
    const double ES { 2.0e11 * Pi * core * core / 4.0 };

    // Inharmonicity: measured, then the model's strings and the user's
    const double bModel { m.bBass * bassness + m.bTreble * (1.0 - bassness) };
    double B { std::pow(10.0, double(Calibration::LogB[idx])) * bModel * s.inharmonicity };
    B *= 1.0 + s.condition * 0.3 * rng.bi();
    B = std::max(B, 1e-7);
    const double f0 { f1 / std::sqrt(1.0 + B) };

    // The strike point and the hammer
    const double strike { std::clamp(Table(HKey, HStrike, HKeys, k) * s.strikePoint * m.strike, 0.02, 0.45) };
    const double feltK { -1.4 * s.felt };
    hammer.mass = Table(HKey, HMass, HKeys, k) * 1e-3 * m.hammerMass * (1.0 + 0.4 * s.felt);
    hammer.K = std::pow(10.0, Table(HKey, HLogK, HKeys, k) + m.hammerLogK + double(Calibration::Hardness[idx]) + s.hardness * 0.6 + feltK
                                  - 0.8 * soft * s.softLevel);
    hammer.p = std::max(1.5, Table(HKey, HExp, HKeys, k) + m.hammerExp + s.hardnessVelocity * 0.35 - 0.4 * s.felt);

    // Which strings it hits: una corda shifts it off the last one
    double hit[3] { 1.0, 1.0, 1.0 };

    if (S == 3)
        hit[2] = 1.0 - soft * s.softLevel * 0.97;
    else if (S == 2)
        hit[1] = 1.0 - soft * s.softLevel * 0.35;

    double hitSum { 0.0 };

    for (int i = 0; i < S; i++)
        hitSum += hit[i];

    // The unisons: each key out of tune its own way (cents)
    double detune[3] { 0.0, 0.0, 0.0 };
    const double width { (0.55 + 0.5 * rng.uni()) * s.unisonWidth * m.unison + s.condition * s.condition * 9.0 };

    if (S >= 2)
        detune[1] = width * (0.6 + 0.4 * rng.uni());
    if (S == 3)
        detune[2] = -width * (0.5 + 0.5 * rng.uni());

    // Which partials
    const double fLimit { std::min(rate * 0.45, s.quality == 0 ? 6000.0 : s.quality == 1 ? 12000.0 : 18000.0) };
    const int partialLimit { s.quality == 0 ? 40 : s.quality == 1 ? 72 : MaxPartials };
    int N { 0 };

    while (N < partialLimit)
    {
        const int n { N + 1 };
        const double fn { n * f0 * std::sqrt(1.0 + B * n * n) };

        if (fn >= fLimit)
            break;

        N++;
    }

    N = std::max(N, 1);
    st.partials = N;
    st.vectors = (N + 7) / 8;
    st.modes = S + 1;

    const double dt { 1.0 / rate };
    const double damperPos { std::clamp(s.damperPosition, 0.01, 0.5) };
    const double dampRate { Ln1000 / std::max(0.01, DampingSeconds(s, k)) };
    const double sustain { s.sustain * m.sustain }, prompt { s.directSound * m.prompt };

    for (int j = 0; j < MaxModes; j++)
        for (int n = 0; n < MaxPartials; n++)
        {
            if (clear)
                st.er[j][n] = st.ei[j][n] = 0.f;

            st.pr[j][n] = st.pi[j][n] = st.fr[j][n] = st.fi[j][n] = st.sr[j][n] = st.si[j][n] = 0.f;
            st.obr[j][n] = st.obi[j][n] = st.bbr[j][n] = st.bbi[j][n] = st.ohr[j][n] = st.ohi[j][n] = st.gr[j][n] = st.gi[j][n] = 0.f;
        }

    for (int i = 0; i < N; i++)
    {
        const int n { i + 1 };
        const double fn { n * f0 * std::sqrt(1.0 + B * n * n) };
        const double wn { TwoPi * fn };
        st.freq[i] = float(fn);

        // Losses: the aftersound's are the string's own, the prompt sound's add the bridge's
        // Measured for this partial of this key when it could be, else the key's neighbourhood's
        const bool measured { i < Calibration::Partials && Calibration::PartialPromptT60[idx][i] > 0.f };
        // The neighbourhood's decays (the partials not measured one by one) ring longer below 1.5 kHz:
        // the bandgrams showed them fading faster than recorded there (as fitted on all keys)
        const double lowShare { std::clamp((1500.0 - fn) / 1000.0, 0.0, 1.0) };
        const double knotScale { measured ? 1.0 : 1.0 + 0.5 * lowShare };
        const double knotScaleB { measured ? 1.0 : 1.0 + 1.0 * lowShare };
        const double t60a { (measured ? double(Calibration::PartialPromptT60[idx][i]) : Knot(Calibration::PromptT60, k, fn) * knotScale) * prompt * sustain };
        const double t60b { std::max((measured ? double(Calibration::PartialAfterT60[idx][i]) : Knot(Calibration::AfterT60, k, fn) * knotScaleB) * sustain,
                                     t60a * 1.02) };
        const double sigmaI { Ln1000 / t60b };
        const double sigmaB { std::max(0.0, Ln1000 / t60a - sigmaI) / S };
        const double xi { 0.2 * sigmaB };
        const double afterDb { std::min(-1.0, (measured ? double(Calibration::PartialAfterDb[idx][i]) : Knot(Calibration::AfterDb, k, fn))
                                              + m.afterDb + s.aftersoundDb) };

        // The partial's level: the measured correction, Brightness (dB per octave from 1 kHz), the key's
        const double tilt { s.brightness * std::log2(fn / 1000.0) };
        const double gainDb { std::clamp(Knot(Calibration::GainDb, k, fn), -15.0, 15.0) + tilt + double(Calibration::LevelDb[idx]) + m.levelDb };
        const double gain { std::pow(10.0, gainDb / 20.0) };

        const double A { 2.0 / (L * mu * wn) };            // Displacement per impulse
        const double sn { std::sin(n * Pi * strike) };     // At the strike point
        const double beta { T0 * n * Pi / L };             // Displacement to force at the bridge

        // The coupled strings
        cd d[3], lambda[3];

        for (int sIdx = 0; sIdx < S; sIdx++)
            d[sIdx] = cd(-sigmaI, wn * std::exp2(detune[sIdx] / 1200.0));

        const int count { CoupledModes(d, S, cd(sigmaB, xi), lambda) };
        double powerAll { 0.0 }, powerSlow { 0.0 };
        const double slowRate { sigmaI + 0.5 * sigmaB * S };
        cd ob[3], oh[3], gin[3];

        for (int j = 0; j < count; j++)
        {
            cd v[3], norm { 0.0 }, proj { 0.0 }, sum { 0.0 }, atHammer { 0.0 };

            for (int sIdx = 0; sIdx < S; sIdx++)
            {
                cd diff { d[sIdx] - lambda[j] };

                if (std::abs(diff) < 1e-9)
                    diff = cd(1e-9, 0.0);

                v[sIdx] = 1.0 / diff;
                norm += v[sIdx] * v[sIdx];
                proj += v[sIdx] * (A * sn * hit[sIdx] / hitSum);
                sum += v[sIdx];
                atHammer += v[sIdx] * (hit[sIdx] / hitSum);
            }

            if (S == 1)
            {
                v[0] = 1.0;
                norm = 1.0;
                proj = A * sn;
                sum = 1.0;
                atHammer = 1.0;
            }

            const cd g { proj / norm };
            gin[j] = g;
            ob[j] = beta * sum;
            oh[j] = sn * atHammer;
            const double power { std::norm(ob[j] * g) };
            powerAll += power;

            if (-lambda[j].real() < slowRate)
                powerSlow += power;
        }

        // The second polarization: the aftersound the unisons don't make
        const double r { std::pow(10.0, afterDb / 10.0) };
        const double extra { std::max(0.0, (r * powerAll - powerSlow) / (1.0 - r)) };
        const cd lambdaH { -sigmaI * 0.92, wn * std::exp2((0.12 + 0.1 * rng.uni()) / 1200.0) };

        for (int j = 0; j < S + 1; j++)
        {
            const cd lam { j < S ? lambda[j] : lambdaH };
            const cd p { std::exp(lam * dt) }, ps { std::exp(lam * dt / double(HammerSteps)) };
            st.fr[j][i] = st.pr[j][i] = float(p.real());
            st.fi[j][i] = st.pi[j][i] = float(p.imag());
            st.sr[j][i] = float(ps.real());
            st.si[j][i] = float(ps.imag());

            if (j < S)
            {
                // The hammer's force projected on the mode (dt: impulse invariance), read at the
                // bridge (with the level's corrections) and at the hammer
                st.gr[j][i] = float(gin[j].real() * dt);
                st.gi[j][i] = float(gin[j].imag() * dt);
                st.bbr[j][i] = float(ob[j].real() * gain);
                st.bbi[j][i] = float(ob[j].imag() * gain);
                st.ohr[j][i] = float(oh[j].real());
                st.ohi[j][i] = float(oh[j].imag());
            }
            else
            {
                // Excited a little by the hammer (its irregularities), radiating as much (phase random)
                const cd o { std::polar(std::sqrt(extra), TwoPi * rng.uni()) };
                st.gr[j][i] = float(dt);
                st.gi[j][i] = 0.f;
                st.bbr[j][i] = float(o.real() * gain);
                st.bbi[j][i] = float(o.imag() * gain);
            }
        }

        // The levels as recorded at each dynamic (the strike picks between them)
        for (int d = 0; d < 3; d++)
            st.dynamicDb[d][i] = i < Calibration::Partials ? Calibration::PartialDb[d][idx][i] : 0.f;

        // The damper: weaker on partials with a node near it
        const double node { std::sin(n * Pi * damperPos) };
        st.damp[i] = float(dampRate * (0.08 + 0.92 * node * node) * std::sqrt(std::max(1.0, fn / f1) * 0.5 + 0.5));
        st.base[i] = float(gain);
    }

    for (int i = N; i < MaxPartials; i++)
    {
        st.freq[i] = 0.f;
        st.damp[i] = 0.f;
        st.base[i] = 0.f;

        for (int d = 0; d < 3; d++)
            st.dynamicDb[d][i] = 0.f;
    }

    // Until a strike says otherwise: as at mezzoforte
    StrikeKey(st, double(Calibration::DynamicVelocity[1]));

    // The hammer's knock through the action and the case
    hammer.knock = 0.22 * s.hammerNoise * (1.0 + 0.5 * (1.0 - bassness));

    // Longitudinal modes: f = k/(2L)·√(ES/μ), driven by the tension's variation
    lg.count = 0;
    lg.partials = 0;

    if (k <= 84 && s.longitudinal > 0.0)
    {
        const double fl { std::sqrt(ES / mu) / (2.0 * L) };
        int partials { 0 };

        while (partials < std::min(N, LongPartials) && 2.0 * st.freq[partials] < rate * 0.45)
            partials++;

        lg.partials = partials;
        lg.tension = float(ES / (4.0 * T0 * T0));
        lg.drive[0] = float(-ES * Pi * 3.0 / (4.0 * T0 * T0));
        lg.drive[1] = float(-ES * Pi * 4.0 / (4.0 * T0 * T0));

        for (int j = 0; j < LongModes; j++)
        {
            const int kk { j + 1 };
            const double f { kk * fl };

            if (f >= rate * 0.42)
                break;

            const double t60 { 0.35 * std::sqrt(1000.0 / f) };
            const cd lam { -Ln1000 / t60, TwoPi * f };
            const cd p { std::exp(lam * dt) };
            const double A { 2.0 / (L * mu * TwoPi * f) };
            lg.pr[j] = float(p.real());
            lg.pi[j] = float(p.imag());
            // Bridge force of the mode: ES·(kπ/L)·ξ, ξ = Im(A·e)
            const cd read { A * ES * kk * Pi / L * dt };
            lg.gr[j] = float(read.real());
            lg.gi[j] = float(read.imag());
            // Its static response to a constant force: Im(read / (1 − p))
            lg.stat[j] = float((read / (1.0 - p)).imag());

            if (clear)
                lg.er[j] = lg.ei[j] = 0.f;

            lg.count = j + 1;
        }

        lg.gain = float(0.05 * s.longitudinal); // Measured: louder than this, the bass rings metallic
    }

    // Sympathetic strings: the partials below 5 kHz (slots 0 … 27), then the duplex segments, not
    // damped (the last vector, 28 … 31: a damped key runs only those)
    for (int j = 0; j < SymModes; j++)
    {
        sy.pr[j] = sy.pi[j] = sy.fr[j] = sy.fi[j] = sy.in[j] = sy.damp[j] = 0.f;

        if (clear)
            sy.er[j] = sy.ei[j] = 0.f;
    }

    sy.count = 0;
    const double symGain { 0.12 * s.sympathetic };

    for (int i = 0; i < N && sy.count < SymDuplex; i++)
    {
        const double fn { st.freq[i] };

        if (fn > 5000.0)
            break;

        const double t60 { std::max(Knot(Calibration::AfterT60, k, fn) * sustain, 0.2) };
        const double sigma { Ln1000 / t60 };
        const cd p { std::exp(cd(-sigma, TwoPi * fn) * dt) };
        const int j { sy.count++ };
        sy.fr[j] = sy.pr[j] = float(p.real());
        sy.fi[j] = sy.pi[j] = float(p.imag());
        // At resonance the string's force answers the bridge's with symGain (a real input: half
        // of it is at the positive frequency, so twice σ·dt in)
        sy.in[j] = float(symGain * sigma * dt * 2.0 / (1.0 + i * 0.15));
        sy.damp[j] = st.damp[i];
    }

    sy.duplex = 0;

    if (k >= 41 && s.duplex > 0.0)
    {
        constexpr double Ratios[3] { 3.0, 4.0, 5.04 };

        for (double ratio : Ratios)
        {
            const double f { f1 * ratio * std::exp2(rng.bi() * 25.0 / 1200.0) };

            if (f > std::min(9000.0, rate * 0.42))
                continue;

            const double t60 { 1.2 };
            const double sigma { Ln1000 / t60 };
            const cd p { std::exp(cd(-sigma, TwoPi * f) * dt) };
            const int j { SymDuplex + sy.duplex++ };
            sy.fr[j] = sy.pr[j] = float(p.real());
            sy.fi[j] = sy.pi[j] = float(p.imag());
            sy.in[j] = float(0.25 * s.duplex * sigma * dt);
            sy.damp[j] = 0.f;
        }
    }

    if (info)
    {
        info->strings = S;
        info->f0 = f1;
        info->B = B;
        info->length = L;
        info->tension = T0;
        info->mu = mu;
        info->strike = strike;
        info->longitudinalHz = std::sqrt(ES / mu) / (2.0 * L);
        info->hammerMass = hammer.mass;
        info->hammerK = hammer.K;
        info->hammerP = hammer.p;
        info->t60Prompt = Knot(Calibration::PromptT60, k, f1) * prompt * sustain;
        info->t60After = Knot(Calibration::AfterT60, k, f1) * sustain;
    }
}

}
