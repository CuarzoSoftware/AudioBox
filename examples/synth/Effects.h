/*
 * AudioBox Synth: the effects chain (internal), in the order it runs: body resonance (convolution
 * with a synthetic instrument body), drive, chorus, phaser, rotary speaker, delay, reverb and EQ.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Synth.h"

#include <memory>

namespace Synth
{

class Effects
{
public:
    Effects();
    ~Effects();

    /* Main thread, not processing */
    void activate(double rate, int maxFrames);
    void deactivate();

    /* Processing thread */
    void reset() noexcept;

    /// Processes @p L and @p R in place; @p v: every parameter's value.
    void process(const double *v, float *L, float *R, int n, double tempo, float modWheel) noexcept;

    struct Impl;

private:
    std::unique_ptr<Impl> m;
};

}
