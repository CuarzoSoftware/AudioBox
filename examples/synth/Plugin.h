/*
 * AudioBox Synth: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Synth.h"
#include "../common/Plugin.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <memory>
#include <string>

namespace Synth
{

class View;

/// How the interface looks and what it remembers (saved with the plug-in, not parameters).
struct ViewSettings
{
    int page { 0 };          ///< Synth, Modulation, Effects
    int preset { -1 };       ///< In Presets(), or -1: none loaded
    std::string presetName { "Init" };
    bool edited { false };   ///< Changed since it was loaded
};

struct Plugin : AB::PluginBase<Plugin, View>
{
    Params params;
    Engine engine { params };
    ViewSettings view;

    /// Main thread: loads a preset (-1: the defaults) and tells the host about every parameter it changed.
    void loadPreset(int index);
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
