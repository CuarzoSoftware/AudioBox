/*
 * AudioBox Limit: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Limiter.h"
#include "../common/Clap.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <atomic>
#include <memory>

namespace Limit
{

class View;

/// How the interface looks (saved with the plug-in, not parameters).
struct ViewSettings
{
    int display { 0 };      ///< Slow Down, Fast, Slow, Infinite, Off
    int meter { 1 };        ///< 16, 32 or 48 dB, K-12, K-14, K-20, Loudness
    bool truePeak { true }; ///< The output meter's peaks are true peaks
    int target { 1 };       ///< Loudness target: -9, -14, -23, -24 LUFS
    int timeScale { 1 };    ///< Momentary, Short Term, Integrated
    int loudnessRange { 0 };///< +9 or +18 LU over the target
    bool advanced { true }; ///< The advanced settings shown
};

constexpr int DisplayModes { 5 }, MeterScales { 7 }, Targets { 4 }, TimeScales { 3 };
extern const char *const DisplayNames[DisplayModes];
extern const char *const MeterNames[MeterScales];
extern const double TargetLufs[Targets];
extern const char *const TargetNames[Targets];
extern const char *const TimeScaleNames[TimeScales];

/// A parameter's value as the interface and the host show it ("-0.1 dB", "Modern", "1.00 ms"…).
std::string ValueText(int index, double value);

/// A parameter on its knob's 0 … 1 scale (times logarithmic), and back.
double Norm(int index, double value) noexcept;
double Value(int index, double norm) noexcept;

struct Plugin
{
    clap_plugin_t clap {};
    const clap_host_t *host { nullptr };
    const clap_host_params_t *hostParams { nullptr };

    Params params;
    Engine engine { params };
    ViewSettings view;
    std::unique_ptr<View> ui;
    bool active { false };
    int reportedLatency { 0 };

    std::atomic<bool> hostChanged { false }; ///< The host moved parameters: the view redraws
    std::atomic<bool> latencyChanged { false };
    AB::EditQueue edits; ///< The user interface's changes, on their way to the host

    /* Main thread: the user interface edits the parameters through these */
    void begin(int param) noexcept;
    void set(int param, double value) noexcept; ///< Changes it and tells the host
    void end(int param) noexcept;
    void change(int param, double value) noexcept { begin(param); set(param, value); end(param); }
};

/// The user interface (View.cpp): built inside the host's node.
class View
{
public:
    static std::unique_ptr<View> Make(Plugin &plugin, void *parent);
    virtual ~View() = default;

    /// The parameters changed elsewhere (the host, a saved state).
    virtual void refresh() noexcept = 0;
};

}
