/*
 * AudioBox Verb: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Reverb.h"
#include "../common/Plugin.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <atomic>
#include <memory>
#include <string>

namespace Verb
{

class View;

/// How the interface looks (saved with the plug-in, not parameters).
struct ViewSettings
{
    int analyzer { 1 }; ///< Off, the reverb and the output, the input and the output
    int eqRange { 1 };  ///< The post EQ's scale: ±30, ±18 or ±9 dB
};

constexpr int AnalyzerModes { 3 }, EqRanges { 3 };
extern const char *const AnalyzerNames[AnalyzerModes];
extern const double EqRangeDb[EqRanges];

/// A parameter's value as the interface and the host show it ("1.41 s", "Plate", "120 ms"…).
std::string ValueText(int index, double value);

/// A parameter on its knob's 0 … 1 scale (times and rates logarithmic), and back.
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
