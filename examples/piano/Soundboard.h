/*
 * AudioBox Piano: the soundboard, from the bridges' force to the sound (stereo).
 *
 * Its response is made, not recorded: a plate's modes, the lowest around 50 Hz for a grand, about
 * one every 15 Hz above (a constant modal density, Ege and Boutillon), their losses rising with
 * frequency (loss factor 3 % to 8 %), their levels as each bridge drives them (the bass bridge, the
 * tenor and the treble parts of the long bridge) and as each microphone hears them: random, as a
 * plate's mode shapes are at any two points, with the sound's average flat (each mode's level
 * follows its loss) and the bass to the left of the player. Smaller instruments: higher, sparser.
 *
 * Three inputs, two outputs, convolved without latency: the first 128 taps directly, the rest by
 * FFT (PFFFT) in uniform partitions. A thread builds a new response when the model or the size
 * changes, and the processing switches to it at its next block.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <atomic>
#include <thread>
#include <vector>

struct PFFFT_Setup;

namespace Piano
{

constexpr int Bridges { 3 };

class Soundboard
{
public:
    Soundboard() = default;
    ~Soundboard() { deactivate(); }

    void activate(double rate);
    void deactivate();
    void clear() noexcept;

    /// The response for @p model (Model) at @p size (0.5 … 1.5): built by the thread (processing).
    void request(int model, float size) noexcept;
    /// Waits until what was requested is in use (offline).
    void wait() noexcept;

    /// @p in: Bridges inputs (forces, n frames each); adds into @p outL and @p outR.
    void run(const float *const *in, float *outL, float *outR, int n) noexcept;

private:
    static constexpr int Block { 128 };
    static constexpr int Fft { Block * 2 };

    struct Response
    {
        std::vector<float> head[Bridges][2];        ///< The first Block taps
        float *spectra[Bridges][2] {};              ///< Partitions 1 … parts - 1
        int parts { 0 };
    };

    void build(Response &r, int model, float size);
    static float *Alloc(size_t floats);

    double m_rate { 48000.0 };
    PFFFT_Setup *m_setup { nullptr };
    int m_maxParts { 1 };
    Response m_response[2];
    std::atomic<int> m_active { 0 };
    std::atomic<int> m_state { 0 };   ///< 0 idle, 1 requested, 2 ready (in the other)
    std::atomic<int> m_wantModel { 0 };
    std::atomic<float> m_wantSize { 1.f };
    int m_haveModel { -1 };
    float m_haveSize { -1.f };

    float *m_fdl[Bridges] {};          ///< Each input's history: maxParts spectra
    float *m_block[Bridges] {};        ///< The previous block and this one
    float *m_work { nullptr }, *m_buf { nullptr }, *m_acc[2] {};
    float m_headLine[Bridges][Block * 2] {};
    int m_headAt { 0 }, m_fdlAt { 0 }, m_pos { 0 };
    float m_tail[2][Block] {};

    std::thread m_worker;
    std::atomic<bool> m_running { false };
};

}
