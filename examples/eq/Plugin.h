/*
 * AudioBox EQ: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Engine.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <atomic>
#include <memory>

namespace EQ
{

class View;

/// What the analyzer shows and how (saved with the plug-in, not parameters).
struct ViewSettings
{
    int analyzer { 3 };     ///< 0 off, 1 pre, 2 post, 3 both
    int range { 1 };        ///< 60, 90 or 120 dB
    int resolution { 2 };   ///< 1024 to 8192 points
    int speed { 1 };        ///< slow, medium, fast
    int tilt { 2 };         ///< 0, 3, 4.5 or 6 dB/octave
    int display { 2 };      ///< ±3, ±6, ±12 or ±30 dB
};

/**
 * A parameter change made in the user interface, on its way to the host (sent from process() or
 * params.flush()). Single producer (main thread), single consumer (whatever thread processes).
 */
struct Edit
{
    enum Type : uint8_t { Begin, Value, End } type;
    uint32_t param;
    double value;
};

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

    static constexpr uint32_t EditsSize { 4096 };
    Edit edits[EditsSize];
    std::atomic<uint32_t> editsHead { 0 }, editsTail { 0 };

    /* Main thread: the user interface edits the parameters through these */
    void begin(int param) noexcept;
    void set(int param, double value) noexcept; ///< Changes it and tells the host
    void end(int param) noexcept;
    void change(int param, double value) noexcept { begin(param); set(param, value); end(param); }

    void push(Edit::Type type, int param, double value) noexcept;
    void sendEdits(const clap_output_events_t *out) noexcept;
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
