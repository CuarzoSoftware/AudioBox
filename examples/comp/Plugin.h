/*
 * AudioBox Comp: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Compressor.h"
#include "../common/Plugin.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <atomic>
#include <memory>

namespace Comp
{

class View;

/// How the interface looks (saved with the plug-in, not parameters).
struct ViewSettings
{
    int scale { 2 };          ///< The level display's range: 9, 18, 30, 48, 60 or 90 dB
    bool knee { true };       ///< The knee display shown
    bool sideChain { false }; ///< The side chain panel shown
};

constexpr int ScaleCount { 6 };
constexpr double Scales[ScaleCount] { 9.0, 18.0, 30.0, 48.0, 60.0, 90.0 };

/// A parameter's value as the interface and the host show it ("-18.0 dB", "4.0:1", "10.0 ms"…).
std::string ValueText(int index, double value);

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
