/*
 * AudioBox EQ: the CLAP plug-in (parameters, state, latency, ports, its Kay user interface).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Plugin.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace EQ
{

using AB::FreqText;

namespace
{

Plugin *Self(const clap_plugin_t *plugin) noexcept { return Plugin::Self(plugin); }

std::string ValueText(int index, double value)
{
    char text[64];
    const int global { index < Param::Globals ? index : -1 };
    const int k { index < Param::Globals ? -1 : (index - Param::Globals) % Param::BandParams };

    switch (global)
    {
    case Param::Output: std::snprintf(text, sizeof(text), "%+.1f dB", value); return text;
    case Param::Pan:
        if (std::abs(value) < 0.005)
            return "Center";
        std::snprintf(text, sizeof(text), "%s %.0f", value < 0.0 ? "L" : "R", std::abs(value) * 100.0);
        return text;
    case Param::GainScale: std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0); return text;
    case Param::Processing: return ModeName(Mode(int(value)));
    case Param::Resolution: return ResolutionName(int(value));
    case Param::Oversampling: return OversamplingName(int(value));
    case Param::AutoGain:
    case Param::Invert:
    case Param::Bypass: return value > 0.5 ? "On" : "Off";
    default: break;
    }

    switch (k)
    {
    case Param::Used:
    case Param::Enabled: return value > 0.5 ? "On" : "Off";
    case Param::Shape: return ShapeName(Shape(int(value)));
    case Param::Slope:
    {
        const int db { Slopes[std::clamp(int(value), 0, SlopeCount - 1)] };
        if (!db)
            return "Brickwall";
        std::snprintf(text, sizeof(text), "%d dB/oct", db);
        return text;
    }
    case Param::Freq: return FreqText(FreqFromNorm(value));
    case Param::Gain: std::snprintf(text, sizeof(text), "%+.2f dB", value); return text;
    case Param::Q: std::snprintf(text, sizeof(text), "%.3f", QFromNorm(value)); return text;
    case Param::Placement: return PlacementName(Placement(int(value)));
    default: break;
    }

    std::snprintf(text, sizeof(text), "%g", value);
    return text;
}

bool TextValue(int index, const char *text, double &value)
{
    char *end { nullptr };
    double number { std::strtod(text, &end) };
    const bool parsed { end != text };
    const int k { index < Param::Globals ? -1 : (index - Param::Globals) % Param::BandParams };

    if (k == Param::Freq && parsed)
    {
        while (*end == ' ')
            end++;

        if (*end == 'k' || *end == 'K')
            number *= 1000.0;

        value = NormFromFreq(number);
        return true;
    }

    if (k == Param::Q && parsed)
    {
        value = NormFromQ(number);
        return true;
    }

    if (index == Param::GainScale && parsed)
    {
        value = number / 100.0;
        return true;
    }

    // Names (shapes, modes, placements...): the value whose text it is
    const ParamInfo &info { Info(index) };

    if (info.stepped)
        for (int v = int(info.min); v <= int(info.max); v++)
            if (!strcasecmp(ValueText(index, v).c_str(), text))
            {
                value = v;
                return true;
            }

    if (!parsed)
        return false;

    value = number;
    return true;
}

/* -------------------------------------------- Extensions ----------------------------------------- */

const clap_plugin_audio_ports_t AudioPorts {
    .count = [](const clap_plugin_t *, bool) -> uint32_t { return 1; },
    .get = [](const clap_plugin_t *, uint32_t index, bool isInput, clap_audio_port_info_t *info) {
        if (index != 0)
            return false;

        info->id = isInput ? 0 : 1;
        std::snprintf(info->name, sizeof(info->name), "%s", isInput ? "Input" : "Output");
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = isInput ? 1 : 0;
        return true;
    }
};

const clap_plugin_params_t ParamsExt {
    .count = [](const clap_plugin_t *) -> uint32_t { return Param::Count; },
    .get_info = [](const clap_plugin_t *, uint32_t index, clap_param_info_t *out) {
        if (index >= uint32_t(Param::Count))
            return false;

        const ParamInfo &info { Info(int(index)) };
        *out = {};
        out->id = index;
        out->flags = CLAP_PARAM_IS_AUTOMATABLE;

        if (info.stepped)
            out->flags |= CLAP_PARAM_IS_STEPPED;

        const int k { int(index) < Param::Globals ? -1 : (int(index) - Param::Globals) % Param::BandParams };

        if (k == Param::Shape || k == Param::Slope || k == Param::Placement || index == Param::Processing
            || index == Param::Resolution || index == Param::Oversampling)
            out->flags |= CLAP_PARAM_IS_ENUM;

        // Changing them changes the latency: not something to automate
        if (index == Param::Processing || index == Param::Resolution || index == Param::Oversampling)
            out->flags &= ~CLAP_PARAM_IS_AUTOMATABLE;

        if (index == Param::Bypass)
            out->flags |= CLAP_PARAM_IS_BYPASS;

        std::snprintf(out->name, sizeof(out->name), "%s", info.name);
        std::snprintf(out->module, sizeof(out->module), "%s", info.module);
        out->min_value = info.min;
        out->max_value = info.max;
        out->default_value = info.def;
        return true;
    },
    .get_value = [](const clap_plugin_t *plugin, clap_id id, double *value) {
        if (id >= uint32_t(Param::Count))
            return false;

        *value = Self(plugin)->params.get(int(id));
        return true;
    },
    .value_to_text = [](const clap_plugin_t *, clap_id id, double value, char *text, uint32_t size) {
        if (id >= uint32_t(Param::Count))
            return false;

        std::snprintf(text, size, "%s", ValueText(int(id), value).c_str());
        return true;
    },
    .text_to_value = [](const clap_plugin_t *, clap_id id, const char *text, double *value) {
        return id < uint32_t(Param::Count) && TextValue(int(id), text, *value);
    },
    .flush = Plugin::Flush
};

const clap_plugin_state_t State {
    .save = [](const clap_plugin_t *plugin, const clap_ostream_t *stream) {
        return Plugin::Save(plugin, stream, "audiobox-eq 1", Param::Count, [](const Plugin &self, std::ostream &text) {
            const ViewSettings &v { self.view };
            text << ' ' << v.analyzer << ' ' << v.range << ' ' << v.resolution << ' ' << v.speed << ' ' << v.tilt << ' ' << v.display;
        });
    },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) {
        return Plugin::Load(plugin, stream, "audiobox-eq 1", [](Plugin &self, std::istream &fields) {
            ViewSettings &v { self.view };
            fields >> v.analyzer >> v.range >> v.resolution >> v.speed >> v.tilt >> v.display;
        });
    }
};

const clap_plugin_latency_t LatencyExt { .get = Plugin::Latency };

const clap_plugin_kay_ui_t KayUi { Plugin::KayUi<940, 520>() };

/* -------------------------------------------- Plug-in -------------------------------------------- */

const char *const Features[] { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_EQUALIZER, CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor_t Descriptor {
    .clap_version = CLAP_VERSION_INIT,
    .id = "org.cuarzo.audiobox.eq",
    .name = "AudioBox EQ",
    .vendor = "Cuarzo Software",
    .url = "https://github.com/CuarzoSoftware/AudioBox",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "A 24 band equalizer: analog matched, natural phase and linear phase processing, oversampling, M/S",
    .features = Features
};

clap_process_status Process(const clap_plugin_t *plugin, const clap_process_t *process)
{
    Plugin *self { Self(plugin) };

#if defined(__SSE2__)
    // No denormals in the filters' memories while they decay
    const unsigned int csr { _mm_getcsr() };
    _mm_setcsr(csr | 0x8040);
#endif

    const clap_input_events_t *events { process->in_events };
    bool changed { false };

    for (uint32_t i = 0; i < events->size(events); i++)
    {
        const clap_event_header_t *e { events->get(events, i) };

        if (e->space_id == CLAP_CORE_EVENT_SPACE_ID && e->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto *v { reinterpret_cast<const clap_event_param_value_t*>(e) };
            self->params.set(int(v->param_id), v->value);
            changed = true;
        }
    }

    if (changed && !self->hostChanged.exchange(true))
        self->host->request_callback(self->host);

    clap_process_status status { CLAP_PROCESS_CONTINUE };

    if (process->audio_inputs_count >= 1 && process->audio_outputs_count >= 1)
    {
        const clap_audio_buffer_t &in { process->audio_inputs[0] };
        const clap_audio_buffer_t &out { process->audio_outputs[0] };

        if (in.data32 && out.data32 && in.channel_count >= 1 && out.channel_count >= 1)
        {
            const float *inL { in.data32[0] }, *inR { in.data32[std::min(1u, in.channel_count - 1)] };
            float *outL { out.data32[0] }, *outR { out.data32[std::min(1u, out.channel_count - 1)] };
            self->engine.process(inL, inR, outL, outR, int(process->frames_count));
        }
        else
            status = CLAP_PROCESS_ERROR;
    }

    self->edits.send(process->out_events);

    if (self->engine.latency() != self->reportedLatency && !self->latencyChanged.exchange(true))
        self->host->request_callback(self->host);

#if defined(__SSE2__)
    _mm_setcsr(csr);
#endif

    return status;
}

const clap_plugin_t *Create(const clap_host_t *host)
{
    auto *self { new Plugin };
    return self->setup(host, &Descriptor, Process, [](const clap_plugin_t *, const char *id) -> const void* {
        if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &AudioPorts;
        if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &ParamsExt;
        if (!std::strcmp(id, CLAP_EXT_STATE)) return &State;
        if (!std::strcmp(id, CLAP_EXT_LATENCY)) return &LatencyExt;
        if (!std::strcmp(id, CLAP_EXT_KAY_UI)) return &KayUi;
        return nullptr;
    });
}

const clap_plugin_factory_t Factory {
    .get_plugin_count = [](const clap_plugin_factory_t *) -> uint32_t { return 1; },
    .get_plugin_descriptor = [](const clap_plugin_factory_t *, uint32_t index) {
        return index == 0 ? &Descriptor : nullptr;
    },
    .create_plugin = [](const clap_plugin_factory_t *, const clap_host_t *host, const char *id) {
        if (!clap_version_is_compatible(host->clap_version) || std::strcmp(id, Descriptor.id))
            return static_cast<const clap_plugin_t*>(nullptr);

        return Create(host);
    }
};

}

}

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    .clap_version = CLAP_VERSION_INIT,
    .init = [](const char *) { return true; },
    .deinit = [] {},
    .get_factory = [](const char *id) -> const void* {
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &EQ::Factory;
    }
};
