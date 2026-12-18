/*
 * AudioBox Sampled Piano: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Piano.h"
#include "../common/Plugin.h"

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

struct Plugin : AB::PluginBase<Plugin, View>
{
    Params params;
    Engine engine { params };
    ViewSettings view;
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
