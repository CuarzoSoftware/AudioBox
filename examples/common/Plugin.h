/*
 * AudioBox examples: what their plug-ins share, besides the sound and the interface.
 *
 *  - PluginBase: the plug-in's object, with the interface's edits (begin(), set(), end()) and what
 *    the host calls that is the same in all of them (its life, params.flush(), the state, the latency
 *    and its Kay interface).
 *  - FreqText() / TimeText(): values as text.
 *
 * A plug-in inherits it, and has at least its `params` (get(), set()) and its `engine` (activate(),
 * deactivate(), reset(), and latency() if it has any):
 *
 *     struct Plugin : AB::PluginBase<Plugin, View>
 *     {
 *         Params params;
 *         Engine engine { params };
 *     };
 *
 * For a plug-in with all of it in a single file, see gain/gain.cpp.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include "Clap.h"

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <CZ/AK/AKApp.h>
#include <CZ/AK/CZKayVersion.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <sstream>
#include <string>

namespace AB
{

/// "90.0 Hz", "440 Hz", "2.50 kHz", "12.0 kHz".
inline std::string FreqText(double hz)
{
    char text[32];

    if (hz >= 1000.0)
        std::snprintf(text, sizeof(text), hz >= 10000.0 ? "%.1f kHz" : "%.2f kHz", hz / 1000.0);
    else
        std::snprintf(text, sizeof(text), hz >= 100.0 ? "%.0f Hz" : "%.1f Hz", hz);

    return text;
}

/// "0.005 ms", "1.50 ms", "25.0 ms", "250 ms", "1.20 s".
inline std::string TimeText(double ms)
{
    char text[32];

    if (ms >= 1000.0)
        std::snprintf(text, sizeof(text), "%.2f s", ms / 1000.0);
    else if (ms >= 100.0)
        std::snprintf(text, sizeof(text), "%.0f ms", ms);
    else if (ms >= 10.0)
        std::snprintf(text, sizeof(text), "%.1f ms", ms);
    else if (ms >= 1.0)
        std::snprintf(text, sizeof(text), "%.2f ms", ms);
    else
        std::snprintf(text, sizeof(text), "%.3f ms", ms);

    return text;
}

template<class P, class View>
struct PluginBase
{
    clap_plugin_t clap {};
    const clap_host_t *host { nullptr };
    const clap_host_params_t *hostParams { nullptr };
    std::unique_ptr<View> ui;
    bool active { false };
    int reportedLatency { 0 };

    std::atomic<bool> hostChanged { false };    ///< The host moved parameters: the view redraws
    std::atomic<bool> latencyChanged { false }; ///< Told by process(): the host is asked to restart it
    EditQueue edits; ///< The user interface's changes, on their way to the host

    /* Main thread: the user interface edits the parameters through these */
    void begin(int param) noexcept { edits.push(EditQueue::Begin, uint32_t(param), self().params.get(param)); }
    void end(int param) noexcept { edits.push(EditQueue::End, uint32_t(param), self().params.get(param)); }
    void change(int param, double value) noexcept { begin(param); set(param, value); end(param); }

    /// Changes it and tells the host.
    void set(int param, double value) noexcept
    {
        self().params.set(param, value);
        edits.push(EditQueue::Value, uint32_t(param), self().params.get(param));
    }

    static P *Self(const clap_plugin_t *plugin) noexcept { return static_cast<P*>(plugin->plugin_data); }

    /// Fills clap: what clap_plugin_factory.create_plugin() returns.
    const clap_plugin_t *setup(const clap_host_t *pluginHost, const clap_plugin_descriptor_t *descriptor,
                               decltype(clap_plugin_t::process) process, decltype(clap_plugin_t::get_extension) extension) noexcept
    {
        host = pluginHost;
        clap.desc = descriptor;
        clap.plugin_data = &self();
        clap.process = process;
        clap.get_extension = extension;

        clap.init = [](const clap_plugin_t *plugin) {
            P *self { Self(plugin) };
            self->hostParams = static_cast<const clap_host_params_t*>(self->host->get_extension(self->host, CLAP_EXT_PARAMS));
            self->edits.setHost(self->host, self->hostParams);
            self->reportedLatency = self->latency();
            return true;
        };

        clap.destroy = [](const clap_plugin_t *plugin) {
            P *self { Self(plugin) };
            self->ui.reset();
            self->engine.deactivate();
            delete self;
        };

        clap.activate = [](const clap_plugin_t *plugin, double sampleRate, uint32_t, uint32_t maxFrames) {
            P *self { Self(plugin) };
            self->engine.activate(sampleRate, int(maxFrames));
            self->reportedLatency = self->latency();
            self->active = true;
            return true;
        };

        clap.deactivate = [](const clap_plugin_t *plugin) {
            P *self { Self(plugin) };
            self->engine.deactivate();
            self->active = false;
        };

        clap.start_processing = [](const clap_plugin_t *) { return true; };
        clap.stop_processing = [](const clap_plugin_t *) {};
        clap.reset = [](const clap_plugin_t *plugin) { Self(plugin)->engine.reset(); };

        clap.on_main_thread = [](const clap_plugin_t *plugin) {
            P *self { Self(plugin) };

            if (self->hostChanged.exchange(false) && self->ui)
                self->ui->refresh();

            // The latency can only change while deactivated: the host restarts the plug-in for it
            if (self->latencyChanged.exchange(false) && self->latency() != self->reportedLatency)
            {
                if (self->active)
                    self->host->request_restart(self->host);
                else if (auto *ext { static_cast<const clap_host_latency_t*>(self->host->get_extension(self->host, CLAP_EXT_LATENCY)) })
                    ext->changed(self->host);
            }
        };

        return &clap;
    }

    /// clap_plugin_params.flush()
    static void Flush(const clap_plugin_t *plugin, const clap_input_events_t *in, const clap_output_events_t *out) noexcept
    {
        P *self { Self(plugin) };
        bool changed { false };

        for (uint32_t i = 0; i < in->size(in); i++)
        {
            const clap_event_header_t *e { in->get(in, i) };

            if (e->space_id == CLAP_CORE_EVENT_SPACE_ID && e->type == CLAP_EVENT_PARAM_VALUE)
            {
                const auto *v { reinterpret_cast<const clap_event_param_value_t*>(e) };
                self->params.set(int(v->param_id), v->value);
                changed = true;
            }
        }

        if (changed && !self->hostChanged.exchange(true))
            self->host->request_callback(self->host);

        self->edits.send(out);
    }

    /**
     * clap_plugin_state.save(): lines of text, @p header, the first @p count parameters ("p index
     * value") and how the interface looks ("v" and what @p view writes, starting with a space).
     */
    template<class F>
    static bool Save(const clap_plugin_t *plugin, const clap_ostream_t *stream, const char *header, int count, F view)
    {
        P *self { Self(plugin) };
        std::ostringstream text;
        text.precision(17);
        text << header << '\n';

        for (int i = 0; i < count; i++)
            text << "p " << i << ' ' << self->params.get(i) << '\n';

        text << 'v';
        view(*self, text);
        text << '\n';
        return WriteAll(stream, text.str());
    }

    /// clap_plugin_state.load() of what Save() wrote, @p view reading its part.
    template<class F>
    static bool Load(const clap_plugin_t *plugin, const clap_istream_t *stream, const char *header, F view)
    {
        P *self { Self(plugin) };
        std::string data;

        if (!ReadAll(stream, data))
            return false;

        std::istringstream text { data };
        std::string line;

        if (!std::getline(text, line) || line != header)
            return false;

        while (std::getline(text, line))
        {
            std::istringstream fields { line };
            std::string kind;
            fields >> kind;

            if (kind == "p")
            {
                int index;
                double value;

                if (fields >> index >> value)
                    self->params.set(index, value);
            }
            else if (kind == "v")
                view(*self, fields);
        }

        if (self->ui)
            self->ui->refresh();

        return true;
    }

    /// clap_plugin_latency.get()
    static uint32_t Latency(const clap_plugin_t *plugin) noexcept
    {
        P *self { Self(plugin) };
        self->reportedLatency = self->latency();
        return uint32_t(self->reportedLatency);
    }

    /// Its interface, a View::Make(plugin, parent), @p W × @p H points at first.
    template<uint32_t W, uint32_t H>
    static constexpr clap_plugin_kay_ui_t KayUi() noexcept
    {
        return {
            .kay_version = CZ_KAY_VERSION,
            .create = [](const clap_plugin_t *plugin, void *parent) {
                P *self { Self(plugin) };

                if (!parent || !CZ::AKApp::Get())
                    return false;

                self->ui = View::Make(*self, parent);
                return self->ui != nullptr;
            },
            .destroy = [](const clap_plugin_t *plugin) { Self(plugin)->ui.reset(); },
            .get_size = [](const clap_plugin_t *, uint32_t *width, uint32_t *height) {
                *width = W;
                *height = H;
                return true;
            },
            .can_resize = [](const clap_plugin_t *) { return true; }
        };
    }

private:
    P &self() noexcept { return static_cast<P&>(*this); }

    int latency() noexcept
    {
        if constexpr (requires (P &p) { p.engine.latency(); })
            return self().engine.latency();
        else
            return 0;
    }

    friend P;
};

}
