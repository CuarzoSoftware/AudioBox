/*
 * AudioBox Synth: the effects chain.
 *
 *  - Body: the voices through an instrument's body, a soundboard or a box: a synthetic stereo impulse
 *    response (the body's lowest resonances, then denser and denser modes decaying faster up high),
 *    convolved without latency (the first partition directly, the rest by FFT, uniformly
 *    partitioned). New responses are made by a worker thread and swapped in.
 *  - Drive: soft, tube, hard, fuzz or wavefolding, oversampled twice (HIIR), with a tone tilt.
 *  - Chorus: the Juno-60's two modes (and both pressed), a string ensemble's three-phase chorus, a
 *    plain chorus and a flanger.
 *  - Phaser: six allpass stages per side, the sides a quarter turn apart, with feedback.
 *  - Rotary: a rotary speaker's horn and drum (crossover, Doppler and amplitude, each speeding up and
 *    slowing down at its own pace), slow, fast or by the mod wheel.
 *  - Delay: in milliseconds or synced, stereo or ping-pong, its repeats filtered and softly clipped.
 *  - Reverb: Dattorro's plate (1997), its size and decay set.
 *  - EQ: low shelf, a bell, high shelf.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Effects.h"
#include "Dsp.h"

#include <hiir/Downsampler2xFpuTpl.h>
#include <hiir/PolyphaseIir2Designer.h>
#include <hiir/Upsampler2xFpuTpl.h>
#include <pffft/pffft.h>

#include <chrono>
#include <thread>

namespace Synth
{

using namespace Dsp;

namespace
{

constexpr double SyncBeats[17] { 0, 16, 8, 4, 2, 3, 4.0 / 3.0, 1, 1.5, 2.0 / 3.0, 0.5, 0.75, 1.0 / 3.0, 0.25, 0.375, 1.0 / 6.0, 0.125 };

/// An owned delay line.
struct OwnedLine : Line
{
    std::vector<float> memory;

    void allocate(int minSize)
    {
        int size { 16 };

        while (size < minSize)
            size *= 2;

        memory.assign(size_t(size), 0.f);
        attach(memory.data(), size);
    }
};

/// A smoothed value (per sample, ~5 ms).
struct Smooth
{
    float now { 0.f }, coef { 0.995f };

    void setup(double rate) noexcept { coef = float(std::exp(-1.0 / (0.005 * rate))); }
    float step(float target) noexcept { now = target + coef * (now - target); return now; }
};

float Tri(double phase) noexcept
{
    const float p { float(phase - std::floor(phase)) };
    return p < 0.5f ? p * 4.f - 1.f : 3.f - p * 4.f;
}

/* ------------------------------------------- Body ------------------------------------------------ */

constexpr int BodyBlock { 128 };
constexpr int BodyFft { BodyBlock * 2 };

struct BodyMode { float f, q, gain; };

struct BodyShape
{
    BodyMode low[6];
    float dense0, dense1;   ///< Where its dense modes go (Hz)
    float t60Low, t60High;  ///< Their decay low and high
    float tilt;             ///< dB per octave above 1 kHz
    float length;           ///< Seconds at the middle size
};

constexpr BodyShape Bodies[10] {
    { { { 52, 25, 1.0f }, { 85, 30, 0.9f }, { 115, 30, 0.8f }, { 160, 30, 0.7f }, { 220, 30, 0.6f }, { 300, 30, 0.5f } }, 80, 9000, 0.45f, 0.06f, -2.0f, 0.35f }, // Grand soundboard
    { { { 70, 25, 1.0f }, { 110, 30, 0.9f }, { 150, 30, 0.8f }, { 210, 30, 0.7f }, { 290, 30, 0.6f }, { 380, 30, 0.5f } }, 100, 8000, 0.30f, 0.05f, -2.5f, 0.25f }, // Upright soundboard
    { { { 98, 15, 1.0f }, { 200, 25, 0.9f }, { 235, 25, 0.7f }, { 390, 25, 0.6f }, { 550, 25, 0.5f }, { 750, 25, 0.4f } }, 150, 10000, 0.20f, 0.03f, -1.0f, 0.18f }, // Steel guitar
    { { { 95, 15, 1.0f }, { 195, 22, 0.9f }, { 225, 22, 0.7f }, { 380, 22, 0.6f }, { 520, 22, 0.4f }, { 700, 22, 0.3f } }, 150, 7000, 0.18f, 0.025f, -3.0f, 0.16f }, // Nylon guitar
    { { { 275, 18, 1.0f }, { 410, 25, 0.6f }, { 470, 30, 0.9f }, { 550, 30, 0.8f }, { 700, 25, 0.4f }, { 1000, 20, 0.35f } }, 400, 9000, 0.12f, 0.02f, -1.5f, 0.12f }, // Violin
    { { { 230, 18, 1.0f }, { 340, 25, 0.6f }, { 395, 30, 0.9f }, { 460, 30, 0.8f }, { 590, 25, 0.4f }, { 830, 20, 0.35f } }, 330, 8000, 0.14f, 0.02f, -2.0f, 0.13f }, // Viola
    { { { 105, 15, 1.0f }, { 185, 20, 0.8f }, { 220, 25, 0.9f }, { 300, 25, 0.5f }, { 420, 25, 0.4f }, { 600, 20, 0.35f } }, 200, 6000, 0.18f, 0.025f, -2.5f, 0.16f }, // Cello
    { { { 62, 12, 1.0f }, { 110, 18, 0.9f }, { 150, 20, 0.6f }, { 220, 20, 0.5f }, { 330, 20, 0.4f }, { 500, 20, 0.3f } }, 120, 4500, 0.22f, 0.03f, -3.0f, 0.2f }, // Double bass
    { { { 80, 20, 1.0f }, { 130, 25, 0.8f }, { 190, 25, 0.7f }, { 260, 25, 0.6f }, { 360, 25, 0.5f }, { 480, 25, 0.4f } }, 120, 8000, 0.30f, 0.04f, -2.0f, 0.25f }, // Harp
    { { { 180, 20, 1.0f }, { 320, 20, 0.8f }, { 510, 20, 0.6f }, { 760, 20, 0.5f }, { 1100, 20, 0.4f }, { 1500, 20, 0.3f } }, 300, 9000, 0.10f, 0.015f, -1.5f, 0.1f }, // Wooden box
};

/// A set of the response's partitions' spectra (the first one as taps).
struct BodyIr
{
    std::vector<float> head[2];     ///< Its first BodyBlock taps
    float *spectra[2] { nullptr, nullptr }; ///< Partitions 1 … parts - 1
    int parts { 0 };

    ~BodyIr()
    {
        for (float *s : spectra)
            if (s)
                pffft_aligned_free(s);
    }
};

struct Body
{
    double rate { 48000.0 };
    PFFFT_Setup *setup { nullptr };
    int maxParts { 1 };
    BodyIr ir[2];
    std::atomic<int> active { 0 };
    std::atomic<int> state { 0 };   ///< 0 idle, 1 requested, 2 ready (in the other bank)
    std::atomic<int> wantType { 0 };
    std::atomic<float> wantSize { 0.5f };
    int haveType { -1 };
    float haveSize { -1.f };

    /* The input's history */
    float *fdl { nullptr };         ///< maxParts spectra of BodyFft floats
    int fdlAt { 0 };
    float *work { nullptr }, *buf { nullptr }, *acc[2] { nullptr, nullptr };
    float *block { nullptr };       ///< The previous block and this one (BodyFft)
    float headLine[BodyBlock * 2] {};
    int headAt { 0 };
    int pos { 0 };
    float tail[2][BodyBlock] {};

    std::thread worker;
    std::atomic<bool> running { false };

    static float *Alloc(size_t floats)
    {
        float *p { static_cast<float *>(pffft_aligned_malloc(floats * sizeof(float))) };
        std::memset(p, 0, floats * sizeof(float));
        return p;
    }

    void activate(double r)
    {
        deactivate();
        rate = r;
        setup = pffft_new_setup(BodyFft, PFFFT_REAL);
        maxParts = int(std::ceil(0.7 * rate / BodyBlock)) + 1;

        for (BodyIr &b : ir)
        {
            for (int c = 0; c < 2; c++)
            {
                b.head[c].assign(BodyBlock, 0.f);
                b.spectra[c] = Alloc(size_t(maxParts) * BodyFft);
            }

            b.parts = 1;
        }

        fdl = Alloc(size_t(maxParts) * BodyFft);
        block = Alloc(BodyFft);
        work = Alloc(BodyFft);
        buf = Alloc(BodyFft);
        acc[0] = Alloc(BodyFft);
        acc[1] = Alloc(BodyFft);
        build(ir[0], 0, 0.5f);
        haveType = 0;
        haveSize = 0.5f;
        active.store(0);
        state.store(0);
        clear();

        running.store(true);
        worker = std::thread([this] {
            while (running.load(std::memory_order_acquire))
            {
                if (state.load(std::memory_order_acquire) == 1)
                {
                    build(ir[active.load(std::memory_order_acquire) ^ 1], wantType.load(), wantSize.load());
                    state.store(2, std::memory_order_release);
                }

                std::this_thread::sleep_for(std::chrono::milliseconds(8));
            }
        });
    }

    void deactivate()
    {
        if (running.exchange(false) && worker.joinable())
            worker.join();

        for (BodyIr &b : ir)
            for (float *&s : b.spectra)
                if (s)
                {
                    pffft_aligned_free(s);
                    s = nullptr;
                }

        for (float **p : { &fdl, &block, &work, &buf, &acc[0], &acc[1] })
            if (*p)
            {
                pffft_aligned_free(*p);
                *p = nullptr;
            }

        if (setup)
        {
            pffft_destroy_setup(setup);
            setup = nullptr;
        }
    }

    ~Body() { deactivate(); }

    void clear() noexcept
    {
        if (fdl)
            std::memset(fdl, 0, sizeof(float) * size_t(maxParts) * BodyFft);

        if (block)
            std::memset(block, 0, sizeof(float) * BodyFft);
        std::memset(headLine, 0, sizeof(headLine));
        std::memset(tail, 0, sizeof(tail));
        pos = headAt = fdlAt = 0;
    }

    /// Makes the response of body @p type at @p size into @p b (the worker thread, or activate()).
    void build(BodyIr &b, int type, float size)
    {
        const BodyShape &s { Bodies[std::clamp(type, 0, 9)] };
        const double scale { std::exp2((0.5 - size) * 1.2) }; // Bigger: lower
        const double decay { 0.6 + size * 0.8 };
        const int length { std::min((maxParts - 1) * BodyBlock + BodyBlock, int(s.length * decay * 1.6 * rate)) };
        std::vector<float> h[2] { std::vector<float>(size_t(length), 0.f), std::vector<float>(size_t(length), 0.f) };
        Rng rng { 0xB0D1u + uint32_t(type) * 977u };

        auto add = [&](double f, double t60, double gain, double phaseL, double phaseR) {
            if (f > rate * 0.45)
                return;

            const double r { std::exp(-6.907755 / (t60 * rate)) }, w { TwoPi * f / rate };
            const std::complex<double> step { std::polar(r, w) };
            std::complex<double> zl { std::polar(gain, phaseL) }, zr { std::polar(gain, phaseR) };
            const int n { std::min(length, int(t60 * rate * 1.2) + 1) };

            for (int i = 0; i < n; i++)
            {
                h[0][size_t(i)] += float(zl.imag());
                h[1][size_t(i)] += float(zr.imag());
                zl *= step;
                zr *= step;
            }
        };

        // The lowest modes (the air, the plate), then the dense ones
        for (const BodyMode &m : s.low)
        {
            const double f { m.f * scale }, t60 { 6.907755 * m.q / (Pi * f) * decay };
            add(f, std::max(t60, 0.02), m.gain, rng.uni() * TwoPi, rng.uni() * TwoPi);
        }

        const int dense { 260 };

        for (int i = 0; i < dense; i++)
        {
            const double t { (i + rng.uni()) / dense };
            const double f { s.dense0 * scale * std::pow(double(s.dense1) / s.dense0, t) };
            const double t60 { (s.t60Low * std::pow(double(s.t60High) / s.t60Low, t)) * decay };
            const double octaves { std::log2(std::max(1.0, f / 1000.0)) };
            const double gain { 0.35 * std::pow(10.0, s.tilt * octaves / 20.0) * (0.5 + rng.uni()) / std::sqrt(1.0 + f / 400.0) };
            add(f, t60, gain, rng.uni() * TwoPi, rng.uni() * TwoPi);
        }

        // Unit energy, a short fade in (no click) and out
        double energy { 0.0 };

        for (int c = 0; c < 2; c++)
            for (float x : h[c])
                energy += double(x) * x;

        const float norm { float(1.0 / std::sqrt(std::max(energy * 0.5, 1e-12))) };
        const int fade { length / 4 };

        for (int c = 0; c < 2; c++)
            for (int i = 0; i < length; i++)
            {
                float g { norm };

                if (i < 8)
                    g *= float(i) / 8.f;

                if (i > length - fade)
                    g *= float(length - i) / float(fade);

                h[c][size_t(i)] *= g;
            }

        // Partition 0 as taps, the others as spectra
        const int parts { std::min(maxParts, (length + BodyBlock - 1) / BodyBlock) };
        float *in { Alloc(BodyFft) }, *wk { Alloc(BodyFft) };

        for (int c = 0; c < 2; c++)
        {
            for (int i = 0; i < BodyBlock; i++)
                b.head[c][size_t(i)] = i < length ? h[c][size_t(i)] : 0.f;

            for (int p = 1; p < parts; p++)
            {
                std::memset(in, 0, sizeof(float) * BodyFft);

                for (int i = 0; i < BodyBlock; i++)
                {
                    const int at { p * BodyBlock + i };
                    in[i] = at < length ? h[c][size_t(at)] : 0.f;
                }

                pffft_transform(setup, in, b.spectra[c] + size_t(p) * BodyFft, wk, PFFFT_FORWARD);
            }
        }

        pffft_aligned_free(in);
        pffft_aligned_free(wk);
        b.parts = parts;
    }

    void request(int type, float size) noexcept
    {
        if (state.load(std::memory_order_acquire) == 2)
        {
            active.store(active.load() ^ 1, std::memory_order_release);
            state.store(0, std::memory_order_release);
        }

        if ((type != haveType || std::abs(size - haveSize) > 0.01f) && state.load(std::memory_order_acquire) == 0)
        {
            wantType.store(type);
            wantSize.store(size);
            haveType = type;
            haveSize = size;
            state.store(1, std::memory_order_release);
        }
    }

    /// Mono in, stereo out.
    void run(const float *in, float *outL, float *outR, int n) noexcept
    {
        const BodyIr &b { ir[active.load(std::memory_order_acquire)] };
        const float scale { 1.f / float(BodyFft) };

        for (int i = 0; i < n; i++)
        {
            // The first partition, directly
            headLine[headAt] = headLine[headAt + BodyBlock] = in[i];
            const float *x { headLine + headAt + 1 };
            float yl { tail[0][pos] }, yr { tail[1][pos] };

            for (int k = 0; k < BodyBlock; k++)
            {
                const float s { x[BodyBlock - 1 - k] };
                yl += s * b.head[0][size_t(k)];
                yr += s * b.head[1][size_t(k)];
            }

            headAt = (headAt + 1) % BodyBlock;
            block[BodyBlock + pos] = in[i];
            outL[i] = yl;
            outR[i] = yr;

            if (++pos < BodyBlock)
                continue;

            // A block is in: its spectrum joins the history, and the next block's tail is computed
            pos = 0;
            fdlAt = (fdlAt + 1) % maxParts;
            pffft_transform(setup, block, fdl + size_t(fdlAt) * BodyFft, work, PFFFT_FORWARD);
            std::memcpy(block, block + BodyBlock, sizeof(float) * BodyBlock);

            for (int c = 0; c < 2; c++)
            {
                std::memset(acc[c], 0, sizeof(float) * BodyFft);

                for (int p = 1; p < b.parts; p++)
                {
                    const int at { (fdlAt - p + 1 + maxParts) % maxParts };
                    pffft_zconvolve_accumulate(setup, fdl + size_t(at) * BodyFft, b.spectra[c] + size_t(p) * BodyFft, acc[c], 1.f);
                }

                pffft_transform(setup, acc[c], buf, work, PFFFT_BACKWARD);

                for (int k = 0; k < BodyBlock; k++)
                    tail[c][k] = buf[BodyBlock + k] * scale;
            }
        }
    }
};

/* ---------------------------------------------- Drive -------------------------------------------- */

constexpr int DriveCoefs { 8 };

float Shape(int type, float x) noexcept
{
    switch (type)
    {
    case 0: return Tanh(x);
    case 1: return x >= 0.f ? Tanh(x * 1.2f) : Tanh(x * 0.8f) * 1.1f;     // Tube: asymmetric
    case 2: return std::clamp(x, -1.f, 1.f) * (1.f - 0.1f * std::min(1.f, std::abs(x))); // Hard
    case 3: { const float y { Tanh(x * 3.f + 0.3f) - Tanh(0.3f) }; return y; } // Fuzz
    default: return Sin1(double(x) * 0.25);                                // Fold
    }
}

struct Drive
{
    hiir::Upsampler2xFpuTpl<DriveCoefs, float> up[2];
    hiir::Downsampler2xFpuTpl<DriveCoefs, float> down[2];
    OnePole tone[2];
    DcBlock dc[2];
    float over[2][4096] {};

    void activate(double rate)
    {
        double c[DriveCoefs];
        hiir::PolyphaseIir2Designer::compute_coefs_spec_order_tbw(c, DriveCoefs, 0.06);

        for (int ch = 0; ch < 2; ch++)
        {
            up[ch].set_coefs(c);
            down[ch].set_coefs(c);
            dc[ch].setup(10.0, rate);
        }

        clear();
    }

    void clear() noexcept
    {
        for (int ch = 0; ch < 2; ch++)
        {
            up[ch].clear_buffers();
            down[ch].clear_buffers();
            tone[ch].clear();
            dc[ch].clear();
        }
    }

    /// In place, @p n ≤ 2048.
    void run(float *L, float *R, int n, int type, float amount, float toneTilt, double rate) noexcept
    {
        const float gain { 1.f + amount * amount * 40.f };
        const float makeup { 1.f / std::sqrt(gain) * (type == 3 ? 0.6f : 1.f) };
        const double hz { 1500.0 * std::exp2(toneTilt * 3.0) };

        for (int ch = 0; ch < 2; ch++)
        {
            float *x { ch ? R : L };
            tone[ch].lowpass(hz, rate);
            up[ch].process_block(over[ch], x, n);

            for (int i = 0; i < n * 2; i++)
                over[ch][i] = Shape(type, over[ch][i] * gain);

            down[ch].process_block(x, over[ch], n);

            for (int i = 0; i < n; i++)
            {
                // Tone: below 0 darker, above brighter (a tilt around the low pass)
                const float lp { tone[ch].lp(x[i]) }, hp { x[i] - lp };
                const float y { toneTilt < 0.f ? lp + hp * (1.f + toneTilt) : lp * (1.f - toneTilt * 0.7f) + hp * (1.f + toneTilt) };
                x[i] = dc[ch].run(y) * makeup * 1.4f;
            }
        }
    }
};

/* --------------------------------------------- Chorus -------------------------------------------- */

struct Chorus
{
    OwnedLine line[2];
    double phase { 0.0 }, fast { 0.0 };
    OnePole bbd[2];
    float fb[2] {};

    void activate(double rate)
    {
        for (OwnedLine &l : line)
            l.allocate(int(rate * 0.05));

        for (OnePole &b : bbd)
            b.lowpass(9000.0, rate);
    }

    void clear() noexcept
    {
        for (OwnedLine &l : line)
            l.clear();

        bbd[0].clear();
        bbd[1].clear();
        fb[0] = fb[1] = 0.f;
    }

    void run(float *L, float *R, int n, int mode, double rateHz, float depth, float mix, Smooth &mixNow, double rate) noexcept
    {
        const double ms { rate / 1000.0 };

        for (int i = 0; i < n; i++)
        {
            const float wet { mixNow.step(mix) };
            float wl { 0.f }, wr { 0.f };
            const float inL { L[i] }, inR { R[i] };

            switch (mode)
            {
            case 0:
            case 1:
            case 2:
            {
                // Juno-60: a triangle sweeping one BBD, the sides in opposition
                const double hz { mode == 0 ? 0.513 : mode == 1 ? 0.863 : 9.75 };
                const double sweep { mode == 2 ? 0.25 : 1.85 };
                phase += hz / rate;
                const float t { Tri(phase) * depth };
                line[0].push(0.5f * (inL + inR));
                wl = bbd[0].lp(line[0].hermite(float((3.5 + sweep * t) * ms)));
                wr = bbd[1].lp(line[0].hermite(float((3.5 - sweep * t) * ms)));
                break;
            }
            case 3:
            {
                // Ensemble: three taps a third of a turn apart, a slow and a fast sweep
                phase += rateHz / rate;
                fast += rateHz * 10.0 / rate;
                const float mono { 0.5f * (inL + inR) };
                line[0].push(mono);
                float taps[3];

                for (int k = 0; k < 3; k++)
                {
                    const double off { k / 3.0 };
                    const double d { 7.0 + depth * (2.2 * Sin1(phase + off) + 0.35 * Sin1(fast + off * 1.7)) };
                    taps[k] = line[0].hermite(float(d * ms));
                }

                wl = (taps[0] + taps[1] * 0.7f - taps[2] * 0.3f) * 0.7f;
                wr = (taps[2] + taps[1] * 0.7f - taps[0] * 0.3f) * 0.7f;
                break;
            }
            case 4:
            {
                phase += rateHz / rate;
                line[0].push(inL);
                line[1].push(inR);
                wl = line[0].hermite(float((12.0 + 5.0 * depth * Sin1(phase)) * ms));
                wr = line[1].hermite(float((12.0 + 5.0 * depth * Sin1(phase + 0.25)) * ms));
                break;
            }
            default:
            {
                // Flanger
                phase += rateHz / rate;
                const float t { 0.5f * (1.f + Tri(phase)) }, u { 0.5f * (1.f + Tri(phase + 0.25)) };
                line[0].push(inL + fb[0] * 0.7f);
                line[1].push(inR + fb[1] * 0.7f);
                wl = fb[0] = line[0].hermite(float((0.3 + 4.0 * depth * t) * ms + 2.0));
                wr = fb[1] = line[1].hermite(float((0.3 + 4.0 * depth * u) * ms + 2.0));
                break;
            }
            }

            phase -= std::floor(phase);
            fast -= std::floor(fast);
            L[i] = inL * (1.f - wet * 0.5f) + wl * wet;
            R[i] = inR * (1.f - wet * 0.5f) + wr * wet;
        }
    }
};

/* --------------------------------------------- Phaser -------------------------------------------- */

struct Phaser
{
    Allpass1 stage[2][6];
    float fb[2] {};
    double phase { 0.0 };

    void clear() noexcept
    {
        for (auto &side : stage)
            for (Allpass1 &a : side)
                a.clear();

        fb[0] = fb[1] = 0.f;
    }

    void run(float *L, float *R, int n, double hz, float depth, float feedback, float mix, Smooth &mixNow, double rate) noexcept
    {
        float *ch[2] { L, R };

        for (int i = 0; i < n; i++)
        {
            phase += hz / rate;
            phase -= std::floor(phase);
            const float wet { mixNow.step(mix) };

            for (int c = 0; c < 2; c++)
            {
                const float sweep { 0.5f * (1.f + Sin1(phase + c * 0.25)) * depth };
                const double f { 200.0 * std::exp2(sweep * 4.3) };
                const float t { float(std::tan(Pi * std::min(f, rate * 0.45) / rate)) };
                const float a { (t - 1.f) / (t + 1.f) };
                float y { ch[c][i] + fb[c] * feedback };

                for (Allpass1 &s : stage[c])
                {
                    s.a = a;
                    y = s.run(y);
                }

                fb[c] = Tanh(y);
                ch[c][i] = ch[c][i] * (1.f - wet * 0.5f) + y * wet * 0.7f;
            }
        }
    }
};

/* --------------------------------------------- Rotary -------------------------------------------- */

struct Rotary
{
    OwnedLine horn[2], drum[2];
    OnePole split, hornLp;
    double hornPhase { 0.0 }, drumPhase { 0.25 };
    double hornHz { 0.8 }, drumHz { 0.7 };

    void activate(double rate)
    {
        for (int c = 0; c < 2; c++)
        {
            horn[c].allocate(int(rate * 0.01));
            drum[c].allocate(int(rate * 0.01));
        }

        split.lowpass(800.0, rate);
        hornLp.lowpass(7000.0, rate);
    }

    void clear() noexcept
    {
        for (int c = 0; c < 2; c++)
        {
            horn[c].clear();
            drum[c].clear();
        }

        split.clear();
        hornLp.clear();
    }

    void run(float *L, float *R, int n, bool fast, float drive, float balance, float mix, Smooth &mixNow, double rate) noexcept
    {
        // Each rotor speeds up and slows down at its pace (the horn quick, the drum slow)
        const double hornTarget { fast ? 6.7 : 0.83 }, drumTarget { fast ? 5.9 : 0.68 };
        const double hornCoef { 1.0 - std::exp(-1.0 / ((fast ? 0.7 : 1.4) * rate)) };
        const double drumCoef { 1.0 - std::exp(-1.0 / ((fast ? 4.0 : 5.5) * rate)) };
        const float g { 1.f + drive * 6.f }, mk { 1.f / std::sqrt(g) };
        const float hornGain { std::min(1.f, 1.f + balance) }, drumGain { std::min(1.f, 1.f - balance) };
        const double ms { rate / 1000.0 };

        for (int i = 0; i < n; i++)
        {
            hornHz += (hornTarget - hornHz) * hornCoef;
            drumHz += (drumTarget - drumHz) * drumCoef;
            hornPhase += hornHz / rate;
            drumPhase += drumHz / rate;
            hornPhase -= std::floor(hornPhase);
            drumPhase -= std::floor(drumPhase);
            const float wet { mixNow.step(mix) };

            const float in { Tanh(0.5f * (L[i] + R[i]) * g) * mk };
            const float low { split.lp(in) }, high { hornLp.lp(in - low) };
            float out[2];

            for (int c = 0; c < 2; c++)
            {
                // Two microphones a quarter turn apart
                const double hp { hornPhase + c * 0.25 }, dp { drumPhase + c * 0.25 };
                horn[c].push(high);
                drum[c].push(low);
                const float h { horn[c].hermite(float((1.2 + 0.35 * Sin1(hp)) * ms)) * (1.f + 0.45f * Sin1(hp + 0.25)) };
                const float d { drum[c].hermite(float((1.0 + 0.1 * Sin1(dp)) * ms)) * (1.f + 0.22f * Sin1(dp + 0.25)) };
                out[c] = h * hornGain + d * drumGain;
            }

            L[i] = L[i] * (1.f - wet) + out[0] * wet;
            R[i] = R[i] * (1.f - wet) + out[1] * wet;
        }
    }
};

/* ---------------------------------------------- Delay -------------------------------------------- */

struct Delay
{
    OwnedLine line[2];
    OnePole lp[2], hpLp[2];
    float samples { 1000.f };

    void activate(double rate)
    {
        for (OwnedLine &l : line)
            l.allocate(int(rate * 4.2));
    }

    void clear() noexcept
    {
        for (int c = 0; c < 2; c++)
        {
            line[c].clear();
            lp[c].clear();
            hpLp[c].clear();
        }
    }

    void run(float *L, float *R, int n, double seconds, float feedback, bool pingPong, float tone, float mix, Smooth &mixNow,
             double rate) noexcept
    {
        const float target { float(std::clamp(seconds * rate, 4.0, double(line[0].mask - 4))) };
        const double lpHz { tone < 0.f ? 20000.0 * std::exp2(tone * 4.3) : 20000.0 };
        const double hpHz { tone > 0.f ? 20.0 * std::exp2(tone * 5.6) : 20.0 };

        for (int c = 0; c < 2; c++)
        {
            lp[c].lowpass(lpHz, rate);
            hpLp[c].lowpass(hpHz, rate);
        }

        for (int i = 0; i < n; i++)
        {
            samples += (target - samples) * 0.0005f;
            const float wet { mixNow.step(mix) };
            float d[2];

            for (int c = 0; c < 2; c++)
            {
                const float x { line[c].hermite(samples) };
                d[c] = hpLp[c].hp(lp[c].lp(x));
            }

            if (pingPong)
            {
                line[0].push(Tanh(0.5f * (L[i] + R[i]) + d[1] * feedback));
                line[1].push(Tanh(d[0] * feedback));
            }
            else
            {
                line[0].push(Tanh(L[i] + d[0] * feedback));
                line[1].push(Tanh(R[i] + d[1] * feedback));
            }

            L[i] += d[0] * wet;
            R[i] += d[1] * wet;
        }
    }
};

/* --------------------------------------------- Reverb -------------------------------------------- */

struct Reverb
{
    double rate { 48000.0 };
    OwnedLine pre, diff[4], apMod[2], del1[2], ap2[2], del2[2];
    float bw { 0.f }, damp[2] {};
    float feed[2] {};
    double lfo { 0.0 };
    float size { -1.f };

    /* Lengths at this size */
    float lDiff[4] {}, lMod[2] {}, lDel1[2] {}, lAp2[2] {}, lDel2[2] {};
    int tapsL[7] {}, tapsR[7] {};
    float loop { 1.f };

    static constexpr double Ref { 29761.0 };

    void activate(double r)
    {
        rate = r;
        const double k { r / Ref * 1.6 };
        pre.allocate(int(r * 0.26));
        const int diffLen[4] { 142, 107, 379, 277 };

        for (int i = 0; i < 4; i++)
            diff[i].allocate(int(diffLen[i] * k) + 4);

        const int mod[2] { 672 + 40, 908 + 40 }, d1[2] { 4453, 4217 }, a2[2] { 1800, 2656 }, d2[2] { 3720, 3163 };

        for (int c = 0; c < 2; c++)
        {
            apMod[c].allocate(int(mod[c] * k) + 4);
            del1[c].allocate(int(d1[c] * k) + 4);
            ap2[c].allocate(int(a2[c] * k) + 4);
            del2[c].allocate(int(d2[c] * k) + 4);
        }

        size = -1.f;
    }

    void clear() noexcept
    {
        pre.clear();

        for (OwnedLine &l : diff)
            l.clear();

        for (int c = 0; c < 2; c++)
        {
            apMod[c].clear();
            del1[c].clear();
            ap2[c].clear();
            del2[c].clear();
            damp[c] = feed[c] = 0.f;
        }

        bw = 0.f;
    }

    void resize(float s) noexcept
    {
        size = s;
        const double k { rate / Ref * (0.45 + s * 1.1) };
        const int diffLen[4] { 142, 107, 379, 277 };

        for (int i = 0; i < 4; i++)
            lDiff[i] = float(diffLen[i] * k);

        const int mod[2] { 672, 908 }, d1[2] { 4453, 4217 }, a2[2] { 1800, 2656 }, d2[2] { 3720, 3163 };

        for (int c = 0; c < 2; c++)
        {
            lMod[c] = float(mod[c] * k);
            lDel1[c] = float(d1[c] * k);
            lAp2[c] = float(a2[c] * k);
            lDel2[c] = float(d2[c] * k);
        }

        const int tl[7] { 266, 2974, 1913, 1996, 1990, 187, 1066 }, tr[7] { 353, 3627, 1228, 2673, 2111, 335, 121 };

        for (int i = 0; i < 7; i++)
        {
            tapsL[i] = std::max(1, int(tl[i] * k));
            tapsR[i] = std::max(1, int(tr[i] * k));
        }

        loop = float((lMod[0] + lDel1[0] + lAp2[0] + lDel2[0] + lMod[1] + lDel1[1] + lAp2[1] + lDel2[1]) * 0.5f);
    }

    static float Allpass(Line &l, float delay, float g, float x) noexcept
    {
        const float d { l.linear(delay) };
        const float v { x + g * d };
        l.push(v);
        return d - g * v;
    }

    void run(float *L, float *R, int n, float sizeNow, double t60, float damping, double predelayMs, float mix, Smooth &mixNow) noexcept
    {
        if (std::abs(sizeNow - size) > 0.005f)
            resize(sizeNow);

        const float decay { float(std::pow(10.0, -3.0 * loop / (std::max(t60, 0.1) * rate))) };
        const float dampC { 0.05f + damping * 0.85f }, bwC { 0.3f * damping };
        const float preD { float(std::clamp(predelayMs * rate / 1000.0, 1.0, double(pre.mask - 2))) };
        const float excursion { float(rate / Ref * 12.0) };

        for (int i = 0; i < n; i++)
        {
            const float wet { mixNow.step(mix) };
            pre.push(0.5f * (L[i] + R[i]));
            float x { pre.linear(preD) };
            bw = x + bwC * (bw - x);
            x = bw;
            x = Allpass(diff[0], lDiff[0], 0.75f, x);
            x = Allpass(diff[1], lDiff[1], 0.75f, x);
            x = Allpass(diff[2], lDiff[2], 0.625f, x);
            x = Allpass(diff[3], lDiff[3], 0.625f, x);

            lfo += 1.0 / rate;
            lfo -= std::floor(lfo);
            const float m0 { Sin1(lfo) * excursion }, m1 { Sin1(lfo + 0.25) * excursion };

            // The tank: two halves feeding each other
            for (int c = 0; c < 2; c++)
            {
                float y { x + feed[c ^ 1] * decay };
                // The modulated allpass (its sign flipped, as Dattorro has it)
                {
                    Line &l { apMod[c] };
                    const float d { l.hermite(std::max(2.f, lMod[c] + (c ? m1 : m0))) };
                    const float v { y - 0.7f * d };
                    l.push(v);
                    y = d + 0.7f * v;
                }
                del1[c].push(y);
                y = del1[c].linear(lDel1[c]);
                damp[c] = y + dampC * (damp[c] - y);
                y = damp[c] * decay;
                y = Allpass(ap2[c], lAp2[c], 0.5f, y);
                del2[c].push(y);
                feed[c] = del2[c].linear(lDel2[c]);
            }

            const float yl { 0.6f * (del1[1].tap(tapsL[0]) + del1[1].tap(tapsL[1]) - ap2[1].tap(tapsL[2]) + del2[1].tap(tapsL[3])
                                     - del1[0].tap(tapsL[4]) - ap2[0].tap(tapsL[5]) - del2[0].tap(tapsL[6])) };
            const float yr { 0.6f * (del1[0].tap(tapsR[0]) + del1[0].tap(tapsR[1]) - ap2[0].tap(tapsR[2]) + del2[0].tap(tapsR[3])
                                     - del1[1].tap(tapsR[4]) - ap2[1].tap(tapsR[5]) - del2[1].tap(tapsR[6])) };
            L[i] = L[i] * (1.f - wet * 0.35f) + yl * wet;
            R[i] = R[i] * (1.f - wet * 0.35f) + yr * wet;
        }
    }
};

/* ----------------------------------------------- EQ ---------------------------------------------- */

struct Eq
{
    Biquad band[2][3];
    double low { 1e9 }, mid { 1e9 }, midHz { 0.0 }, high { 1e9 };

    void clear() noexcept
    {
        for (auto &c : band)
            for (Biquad &b : c)
                b.clear();
    }

    void run(float *L, float *R, int n, double l, double m, double mHz, double h, double rate) noexcept
    {
        if (l != low || m != mid || mHz != midHz || h != high)
        {
            low = l;
            mid = m;
            midHz = mHz;
            high = h;

            for (auto &c : band)
            {
                c[0].lowShelf(120.0, l, rate);
                c[1].peak(mHz, 0.9, m, rate);
                c[2].highShelf(7000.0, h, rate);
            }
        }

        for (int i = 0; i < n; i++)
        {
            L[i] = band[0][2].run(band[0][1].run(band[0][0].run(L[i])));
            R[i] = band[1][2].run(band[1][1].run(band[1][0].run(R[i])));
        }
    }
};

}

/* --------------------------------------------- Chain --------------------------------------------- */

struct Effects::Impl
{
    double rate { 48000.0 };
    Body body;
    Drive drive;
    Chorus chorus;
    Phaser phaser;
    Rotary rotary;
    Delay delay;
    Reverb reverb;
    Eq eq;

    /// Each effect's presence (faded in and out when turned on and off) and mix
    enum { FxBody, FxDrive, FxChorus, FxPhaser, FxRotary, FxDelay, FxReverb, FxEq, FxCount };
    Smooth on[FxCount], mix[FxCount];
    bool was[FxCount] {};

    std::vector<float> dryL, dryR, mono, wetL, wetR;
};

Effects::Effects() : m(std::make_unique<Impl>()) {}
Effects::~Effects() { deactivate(); }

void Effects::activate(double rate, int maxFrames)
{
    Impl &x { *m };
    x.rate = rate;
    x.body.activate(rate);
    x.drive.activate(rate);
    x.chorus.activate(rate);
    x.rotary.activate(rate);
    x.delay.activate(rate);
    x.reverb.activate(rate);

    for (int i = 0; i < Impl::FxCount; i++)
    {
        x.on[i].setup(rate);
        x.mix[i].setup(rate);
    }

    for (auto *b : { &x.dryL, &x.dryR, &x.mono, &x.wetL, &x.wetR })
        b->assign(size_t(std::max(maxFrames, 1)), 0.f);

    reset();
}

void Effects::deactivate()
{
    m->body.deactivate();
}

void Effects::reset() noexcept
{
    Impl &x { *m };
    x.body.clear();
    x.drive.clear();
    x.chorus.clear();
    x.phaser.clear();
    x.rotary.clear();
    x.delay.clear();
    x.reverb.clear();
    x.eq.clear();

    for (int i = 0; i < Impl::FxCount; i++)
        x.was[i] = false;
}

void Effects::process(const double *v, float *L, float *R, int n, double tempo, float modWheel) noexcept
{
    Impl &x { *m };
    const double rate { x.rate };

    // Each effect runs while on or fading out; the dry signal is kept to fade between them
    auto stage = [&](int fx, int onParam, auto &&run, auto &&clear) {
        const bool want { v[onParam] >= 0.5 };

        if (want && !x.was[fx] && x.on[fx].now < 1e-4f)
            clear();

        x.was[fx] = want;

        if (!want && x.on[fx].now < 1e-4f)
        {
            x.on[fx].now = 0.f;
            return;
        }

        std::memcpy(x.dryL.data(), L, sizeof(float) * size_t(n));
        std::memcpy(x.dryR.data(), R, sizeof(float) * size_t(n));
        run();

        for (int i = 0; i < n; i++)
        {
            const float o { x.on[fx].step(want ? 1.f : 0.f) };
            L[i] = x.dryL[size_t(i)] + (L[i] - x.dryL[size_t(i)]) * o;
            R[i] = x.dryR[size_t(i)] + (R[i] - x.dryR[size_t(i)]) * o;
        }
    };

    stage(Impl::FxBody, Param::BodyOn, [&] {
        x.body.request(int(v[Param::BodyType]), float(v[Param::BodySize]));

        for (int i = 0; i < n; i++)
            x.mono[size_t(i)] = 0.5f * (L[i] + R[i]);

        x.body.run(x.mono.data(), x.wetL.data(), x.wetR.data(), n);
        const float target { float(v[Param::BodyMix]) };

        for (int i = 0; i < n; i++)
        {
            const float w { x.mix[Impl::FxBody].step(target) };
            L[i] = L[i] * (1.f - w) + x.wetL[size_t(i)] * w * 1.2f;
            R[i] = R[i] * (1.f - w) + x.wetR[size_t(i)] * w * 1.2f;
        }
    }, [&] { x.body.clear(); });

    stage(Impl::FxDrive, Param::DriveOn, [&] {
        for (int at = 0; at < n; at += 2048)
        {
            const int k { std::min(2048, n - at) };
            std::memcpy(x.wetL.data(), L + at, sizeof(float) * size_t(k));
            std::memcpy(x.wetR.data(), R + at, sizeof(float) * size_t(k));
            x.drive.run(x.wetL.data(), x.wetR.data(), k, int(v[Param::DriveType]), float(v[Param::DriveAmount]), float(v[Param::DriveTone]), rate);
            const float target { float(v[Param::DriveMix]) };

            for (int i = 0; i < k; i++)
            {
                const float w { x.mix[Impl::FxDrive].step(target) };
                L[at + i] = L[at + i] * (1.f - w) + x.wetL[size_t(i)] * w;
                R[at + i] = R[at + i] * (1.f - w) + x.wetR[size_t(i)] * w;
            }
        }
    }, [&] { x.drive.clear(); });

    stage(Impl::FxChorus, Param::ChorusOn, [&] {
        x.chorus.run(L, R, n, int(v[Param::ChorusMode]), v[Param::ChorusRate], float(v[Param::ChorusDepth]), float(v[Param::ChorusMix]),
                     x.mix[Impl::FxChorus], rate);
    }, [&] { x.chorus.clear(); });

    stage(Impl::FxPhaser, Param::PhaserOn, [&] {
        x.phaser.run(L, R, n, v[Param::PhaserRate], float(v[Param::PhaserDepth]), float(v[Param::PhaserFeedback]), float(v[Param::PhaserMix]),
                     x.mix[Impl::FxPhaser], rate);
    }, [&] { x.phaser.clear(); });

    stage(Impl::FxRotary, Param::RotaryOn, [&] {
        const int speed { int(v[Param::RotarySpeed]) };
        const bool fast { speed == 1 || (speed == 2 && modWheel >= 0.5f) };
        x.rotary.run(L, R, n, fast, float(v[Param::RotaryDrive]), float(v[Param::RotaryBalance]), float(v[Param::RotaryMix]),
                     x.mix[Impl::FxRotary], rate);
    }, [&] { x.rotary.clear(); });

    stage(Impl::FxDelay, Param::DelayOn, [&] {
        const int sync { int(v[Param::DelaySync]) };
        const double seconds { sync > 0 && sync < 17 ? SyncBeats[sync] * 60.0 / tempo : v[Param::DelayTime] / 1000.0 };
        x.delay.run(L, R, n, std::min(seconds, 4.0), float(v[Param::DelayFeedback]), v[Param::DelayPingPong] >= 0.5,
                    float(v[Param::DelayTone]), float(v[Param::DelayMix]), x.mix[Impl::FxDelay], rate);
    }, [&] { x.delay.clear(); });

    stage(Impl::FxReverb, Param::ReverbOn, [&] {
        x.reverb.run(L, R, n, float(v[Param::ReverbSize]), v[Param::ReverbDecay], float(v[Param::ReverbDamping]), v[Param::ReverbPredelay],
                     float(v[Param::ReverbMix]), x.mix[Impl::FxReverb]);
    }, [&] { x.reverb.clear(); });

    stage(Impl::FxEq, Param::EqOn, [&] {
        x.eq.run(L, R, n, v[Param::EqLow], v[Param::EqMid], v[Param::EqMidFreq], v[Param::EqHigh], rate);
    }, [&] { x.eq.clear(); });
}

}
