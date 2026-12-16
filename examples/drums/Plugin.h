/*
 * AudioBox Drums: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Drums.h"
#include "../common/Plugin.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <atomic>
#include <memory>
#include <string>

namespace Drums
{

class View;

/// A parameter's value as the interface and the host show it ("-3.0 dB", "+2.0 st", "35 %"…).
std::string ValueText(int index, double value);

/// A parameter on its knob's 0 … 1 scale, and back.
double Norm(int index, double value) noexcept;
double Value(int index, double norm) noexcept;

struct Plugin : AB::PluginBase<Plugin, View>
{
    bool multi { false }; ///< The multi-output plug-in (a stereo port per microphone)
    Params params;
    Engine engine { params };
    int selected { Piece::Snare }; ///< The piece the interface edits (saved with the plug-in)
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
