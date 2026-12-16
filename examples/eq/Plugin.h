/*
 * AudioBox EQ: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Engine.h"
#include "../common/Plugin.h"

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
