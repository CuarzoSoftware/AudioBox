/*
 * AudioBox Piano: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Piano.h"
#include "../common/Plugin.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <memory>

namespace Piano
{

class View;

/// How the interface looks and which preset it started from (saved with the plug-in, not parameters).
struct ViewSettings
{
    int preset { 0 };
    bool edited { false };   ///< A parameter changed since the preset
    int page { 0 };          ///< The panel shown
};

struct Plugin : AB::PluginBase<Plugin, View>
{
    Params params;
    Engine engine { params };
    ViewSettings view;

    /// Sets every parameter as preset @p index does (telling the host).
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
