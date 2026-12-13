/*
 * AudioBox Delay: the plug-in, shared by its CLAP side (Plugin.cpp) and its user interface (View.cpp).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Delay.h"
#include "../common/Clap.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <atomic>
#include <memory>
#include <string>

namespace Delay
{

class View;

/// How the interface looks (saved with the plug-in, not parameters).
struct ViewSettings
{
    int filter { 1 };       ///< The selected filter (-1: none)
    int source { 0 };       ///< The modulation source shown: XLFO 1, XLFO 2, EG, EF, MIDI, XY
    bool taps { false };    ///< The delay display edits the taps
    bool analyzer { true }; ///< The filter display's spectrum
};

constexpr int SourcePanels { 6 }; ///< XLFO 1, XLFO 2, EG, EF, MIDI, XY (two outputs)
const char *PanelName(int panel) noexcept;

/// A parameter's value as the interface and the host show it ("300 ms", "1/4", "Low Pass"…).
std::string ValueText(int index, double value);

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
    std::atomic<double> tempo { 120.0 };      ///< The host's, for the interface's synced times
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
