/*
 * AudioBox Piano: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Piano.h"
#include "../common/Clap.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <atomic>
#include <memory>
#include <string>

namespace Piano
{

class View;

/// How the interface looks (saved with the plug-in, not parameters).
struct ViewSettings
{
    bool noteNames { true }; ///< The C keys' names on the keyboard
};

/// A parameter's value as the interface and the host show it ("440.0 Hz", "Retuned", "73 %"…).
std::string ValueText(int index, double value);

/// A parameter on its knob's 0 … 1 scale (Release logarithmic), and back.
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

    std::atomic<bool> hostChanged { false }; ///< The host moved parameters: the view redraws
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
