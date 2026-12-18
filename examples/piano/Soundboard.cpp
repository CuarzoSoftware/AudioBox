/*
 * AudioBox Piano: the soundboard (see Soundboard.h).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Soundboard.h"
#include "Piano.h"

#include <pffft/pffft.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>

namespace Piano
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };
constexpr double TwoPi { 2.0 * Pi };

struct Rng
{
    uint32_t s;
    explicit Rng(uint32_t seed) noexcept : s(seed ? seed : 1u) {}
    double uni() noexcept { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return double(s >> 8) / 16777216.0; }
    /// Normal (Box–Muller)
    double normal() noexcept
    {
        const double a { std::max(uni(), 1e-12) }, b { uni() };
        return std::sqrt(-2.0 * std::log(a)) * std::cos(TwoPi * b);
    }
};

/// The boards: their lowest mode, the modes' spacing, their loss factor and the response's length.
struct Board
{
    double lowest, spacing, loss, length;
};

constexpr Board Boards[int(Model::Count)] {
    { 48.0, 15.0, 0.030, 0.55 },  // Grand
    { 42.0, 12.0, 0.028, 0.65 },  // Concert grand
    { 68.0, 22.0, 0.035, 0.45 },  // Upright
    { 80.0, 26.0, 0.040, 0.40 },  // Fortepiano
};

/// Each bridge's share of each microphone (the player's left: the bass)
constexpr double Pan[Bridges][2] { { 1.0, 0.5 }, { 0.85, 0.75 }, { 0.55, 1.0 } };

}

float *Soundboard::Alloc(size_t floats)
{
    float *p { static_cast<float *>(pffft_aligned_malloc(floats * sizeof(float))) };
    std::memset(p, 0, floats * sizeof(float));
    return p;
}

void Soundboard::activate(double rate)
{
    deactivate();
    m_rate = rate;
    m_setup = pffft_new_setup(Fft, PFFFT_REAL);
    m_maxParts = int(std::ceil(0.7 * rate / Block)) + 1;

    for (Response &r : m_response)
    {
        for (int b = 0; b < Bridges; b++)
            for (int c = 0; c < 2; c++)
            {
                r.head[b][c].assign(Block, 0.f);
                r.spectra[b][c] = Alloc(size_t(m_maxParts) * Fft);
            }

        r.parts = 1;
    }

    for (int b = 0; b < Bridges; b++)
    {
        m_fdl[b] = Alloc(size_t(m_maxParts) * Fft);
        m_block[b] = Alloc(Fft);
    }

    m_work = Alloc(Fft);
    m_buf = Alloc(Fft);
    m_acc[0] = Alloc(Fft);
    m_acc[1] = Alloc(Fft);
    build(m_response[0], 0, 1.f);
    m_haveModel = 0;
    m_haveSize = 1.f;
    m_active.store(0);
    m_state.store(0);
    clear();

    m_running.store(true);
    m_worker = std::thread([this] {
        while (m_running.load(std::memory_order_acquire))
        {
            if (m_state.load(std::memory_order_acquire) == 1)
            {
                build(m_response[m_active.load(std::memory_order_acquire) ^ 1], m_wantModel.load(), m_wantSize.load());
                m_state.store(2, std::memory_order_release);
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
}

void Soundboard::deactivate()
{
    if (m_running.exchange(false) && m_worker.joinable())
        m_worker.join();

    for (Response &r : m_response)
        for (auto &bridge : r.spectra)
            for (float *&s : bridge)
                if (s)
                {
                    pffft_aligned_free(s);
                    s = nullptr;
                }

    for (int b = 0; b < Bridges; b++)
        for (float **p : { &m_fdl[b], &m_block[b] })
            if (*p)
            {
                pffft_aligned_free(*p);
                *p = nullptr;
            }

    for (float **p : { &m_work, &m_buf, &m_acc[0], &m_acc[1] })
        if (*p)
        {
            pffft_aligned_free(*p);
            *p = nullptr;
        }

    if (m_setup)
    {
        pffft_destroy_setup(m_setup);
        m_setup = nullptr;
    }
}

void Soundboard::clear() noexcept
{
    for (int b = 0; b < Bridges; b++)
    {
        if (m_fdl[b])
            std::memset(m_fdl[b], 0, sizeof(float) * size_t(m_maxParts) * Fft);

        if (m_block[b])
            std::memset(m_block[b], 0, sizeof(float) * Fft);
    }

    std::memset(m_headLine, 0, sizeof(m_headLine));
    std::memset(m_tail, 0, sizeof(m_tail));
    m_pos = m_headAt = m_fdlAt = 0;
}

void Soundboard::build(Response &r, int model, float size)
{
    const Board &board { Boards[std::clamp(model, 0, int(Model::Count) - 1)] };
    const double scale { 1.0 / std::sqrt(std::clamp(double(size), 0.4, 2.0)) }; // Bigger: lower and denser
    const int length { std::min((m_maxParts - 1) * Block + Block, int(board.length * std::sqrt(1.0 / scale) * m_rate)) };
    std::vector<float> h[Bridges][2];

    for (auto &bridge : h)
        for (auto &channel : bridge)
            channel.assign(size_t(length), 0.f);

    Rng rng { 0xB0A2Du + uint32_t(model) * 977u };
    const double top { std::min(16000.0, m_rate * 0.45) };
    double f { board.lowest * scale };

    while (f < top)
    {
        // The loss factor grows with frequency: the low modes ring for a second, the high ones a few ms
        const double eta { board.loss * (1.0 + 1.6 * std::pow(f / 2000.0, 0.6)) };
        const double sigma { Pi * f * eta };
        const double t60 { 6.907755 / sigma };
        // Each mode's level: flat on average (∝ √σ), less below 90 Hz (a small radiator), less above 6 kHz
        const double lowCut { 90.0 };
        const double shape { std::sqrt(sigma / 100.0) * (f * f / (f * f + lowCut * lowCut)) / (1.0 + std::pow(f / 6000.0, 2.0)) };
        const std::complex<double> step { std::polar(std::exp(-sigma / m_rate), TwoPi * f / m_rate) };
        const int n { std::min(length, int(t60 * 1.1 * m_rate) + 1) };
        double drive[Bridges], hear[2];

        for (double &d : drive)
            d = rng.normal();

        for (double &e : hear)
            e = rng.normal();

        // The lowest modes are the whole board's: the bridges drive them alike
        const double common { std::clamp((300.0 - f) / 250.0, 0.0, 1.0) };

        for (int b = 0; b < Bridges; b++)
            drive[b] = drive[b] * (1.0 - common) + drive[0] * common;

        const double phase { rng.uni() * 0.4 - 0.2 };

        for (int b = 0; b < Bridges; b++)
            for (int c = 0; c < 2; c++)
            {
                const double gain { shape * drive[b] * hear[c] * Pan[b][c] };
                std::complex<double> z { gain * std::polar(1.0, phase) };
                float *out { h[b][c].data() };

                for (int i = 0; i < n; i++)
                {
                    out[i] += float(z.imag());
                    z *= step;
                }
            }

        f += board.spacing * scale * (0.5 + rng.uni());
    }

    // The tenor bridge's energy is 1; a fade at the end
    double energy { 0.0 };

    for (int c = 0; c < 2; c++)
        for (float x : h[1][c])
            energy += double(x) * x;

    const float norm { float(1.0 / std::sqrt(std::max(energy * 0.5, 1e-12))) };
    const int fade { length / 5 };

    for (auto &bridge : h)
        for (auto &channel : bridge)
            for (int i = 0; i < length; i++)
            {
                float g { norm };

                if (i > length - fade)
                    g *= float(length - i) / float(fade);

                channel[size_t(i)] *= g;
            }

    // Partition 0 as taps, the others as spectra
    const int parts { std::min(m_maxParts, (length + Block - 1) / Block) };
    float *in { Alloc(Fft) }, *wk { Alloc(Fft) };

    for (int b = 0; b < Bridges; b++)
        for (int c = 0; c < 2; c++)
        {
            for (int i = 0; i < Block; i++)
                r.head[b][c][size_t(i)] = i < length ? h[b][c][size_t(i)] : 0.f;

            for (int p = 1; p < parts; p++)
            {
                std::memset(in, 0, sizeof(float) * Fft);

                for (int i = 0; i < Block; i++)
                {
                    const int at { p * Block + i };
                    in[i] = at < length ? h[b][c][size_t(at)] : 0.f;
                }

                pffft_transform(m_setup, in, r.spectra[b][c] + size_t(p) * Fft, wk, PFFFT_FORWARD);
            }
        }

    pffft_aligned_free(in);
    pffft_aligned_free(wk);
    r.parts = parts;
}

void Soundboard::request(int model, float size) noexcept
{
    if (m_state.load(std::memory_order_acquire) == 2)
    {
        m_active.store(m_active.load() ^ 1, std::memory_order_release);
        m_state.store(0, std::memory_order_release);
    }

    if ((model != m_haveModel || std::abs(size - m_haveSize) > 0.005f) && m_state.load(std::memory_order_acquire) == 0)
    {
        m_wantModel.store(model);
        m_wantSize.store(size);
        m_haveModel = model;
        m_haveSize = size;
        m_state.store(1, std::memory_order_release);
    }
}

void Soundboard::wait() noexcept
{
    while (m_running.load() && m_state.load(std::memory_order_acquire) == 1)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));

    if (m_state.load(std::memory_order_acquire) == 2)
    {
        m_active.store(m_active.load() ^ 1, std::memory_order_release);
        m_state.store(0, std::memory_order_release);
    }
}

void Soundboard::run(const float *const *in, float *outL, float *outR, int n) noexcept
{
    const Response &r { m_response[m_active.load(std::memory_order_acquire)] };
    const float scale { 1.f / float(Fft) };

    for (int i = 0; i < n; i++)
    {
        // The first partition, directly
        float yl { m_tail[0][m_pos] }, yr { m_tail[1][m_pos] };

        for (int b = 0; b < Bridges; b++)
        {
            m_headLine[b][m_headAt] = m_headLine[b][m_headAt + Block] = in[b][i];
            const float *x { m_headLine[b] + m_headAt + 1 };
            const float *hl { r.head[b][0].data() }, *hr { r.head[b][1].data() };
            float al { 0.f }, ar { 0.f };

            for (int k = 0; k < Block; k++)
            {
                const float s { x[Block - 1 - k] };
                al += s * hl[k];
                ar += s * hr[k];
            }

            yl += al;
            yr += ar;
            m_block[b][Block + m_pos] = in[b][i];
        }

        m_headAt = (m_headAt + 1) % Block;
        outL[i] += yl;
        outR[i] += yr;

        if (++m_pos < Block)
            continue;

        // A block is in: its spectra join the history, and the next block's tail is computed
        m_pos = 0;
        m_fdlAt = (m_fdlAt + 1) % m_maxParts;

        for (int b = 0; b < Bridges; b++)
        {
            pffft_transform(m_setup, m_block[b], m_fdl[b] + size_t(m_fdlAt) * Fft, m_work, PFFFT_FORWARD);
            std::memcpy(m_block[b], m_block[b] + Block, sizeof(float) * Block);
        }

        for (int c = 0; c < 2; c++)
        {
            std::memset(m_acc[c], 0, sizeof(float) * Fft);

            for (int b = 0; b < Bridges; b++)
                for (int p = 1; p < r.parts; p++)
                {
                    const int at { (m_fdlAt - p + 1 + m_maxParts) % m_maxParts };
                    pffft_zconvolve_accumulate(m_setup, m_fdl[b] + size_t(at) * Fft, r.spectra[b][c] + size_t(p) * Fft, m_acc[c], 1.f);
                }

            pffft_transform(m_setup, m_acc[c], m_buf, m_work, PFFFT_BACKWARD);

            for (int k = 0; k < Block; k++)
                m_tail[c][k] = m_buf[Block + k] * scale;
        }
    }
}

}
