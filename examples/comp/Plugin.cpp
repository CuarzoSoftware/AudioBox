/*
 * AudioBox Comp: the CLAP plug-in (parameters, state, latency, ports with a side chain input, its Kay
 * user interface).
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
#include <strings.h>

#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace Comp
{

using AB::FreqText;
using AB::TimeText;

namespace
{

Plugin *Self(const clap_plugin_t *plugin) noexcept { return Plugin::Self(plugin); }

int BandParam(int index) noexcept { return index < Param::Globals ? -1 : (index - Param::Globals) % EQ::Param::BandParams; }

bool IsEnum(int index) noexcept
{
    const int k { BandParam(index) };
    return k == EQ::Param::Shape || k == EQ::Param::Slope || k == EQ::Param::Placement || index == Param::Style
        || index == Param::Character || index == Param::ScInput || index == Param::LinkMode || index == Param::LookaheadMax
        || index == Param::Oversampling || index == Param::CharacterPost;
}

bool TextValue(int index, const char *text, double &value)
{
    // Names (styles, modes, shapes, "Off", "∞:1"...): the value whose text it is
    const EQ::ParamInfo &info { Info(index) };

    if (info.stepped)
        for (int v = int(info.min); v <= int(info.max); v++)
            if (!strcasecmp(ValueText(index, v).c_str(), text))
            {
                value = v;
                return true;
            }

    if (index == Param::Ratio && (!std::strncmp(text, "∞", std::strlen("∞")) || !strncasecmp(text, "inf", 3)))
    {
        value = MaxRatio;
        return true;
    }

    if (index == Param::DryGain && !strcasecmp(text, "Off"))
    {
        value = DryOff;
        return true;
    }

    if (index == Param::WetBalance && !strcasecmp(text, "Center"))
    {
        value = 0.0;
        return true;
    }

    // The balance: "M 50" (mid louder) or "S 50"
    if (index == Param::WetBalance && (*text == 'M' || *text == 'm' || *text == 'S' || *text == 's'))
    {
        char *end { nullptr };
        const double number { std::strtod(text + 1, &end) };

        if (end == text + 1)
            return false;

        value = (*text == 'S' || *text == 's' ? number : -number) / 100.0;
        return true;
    }

    char *end { nullptr };
    double number { std::strtod(text, &end) };

    if (end == text)
        return false;

    while (*end == ' ')
        end++;

    const int k { BandParam(index) };

    if (k == EQ::Param::Freq)
        value = EQ::NormFromFreq(*end == 'k' || *end == 'K' ? number * 1000.0 : number);
    else if (k == EQ::Param::Q)
        value = EQ::NormFromQ(number);
    else if (index == Param::Attack || index == Param::Release || index == Param::Hold || index == Param::Lookahead)
        value = *end == 's' || *end == 'S' ? number * 1000.0 : number;
    else if (index == Param::Drive)
        value = number / 100.0;
    else if (index == Param::StereoLink)
        value = number / 100.0;
    else if (index == Param::WetBalance)
        value = number / 100.0;
    else
        value = number;

    return true;
}

/* -------------------------------------------- Extensions ----------------------------------------- */

// The main stereo input and output, and a stereo side chain input
const clap_plugin_audio_ports_t AudioPorts {
    .count = [](const clap_plugin_t *, bool isInput) -> uint32_t { return isInput ? 2 : 1; },
    .get = [](const clap_plugin_t *, uint32_t index, bool isInput, clap_audio_port_info_t *info) {
        if (index > (isInput ? 1u : 0u))
            return false;

        const bool sideChain { isInput && index == 1 };
        info->id = sideChain ? 2 : isInput ? 0 : 1;
        std::snprintf(info->name, sizeof(info->name), "%s", sideChain ? "Side Chain" : isInput ? "Input" : "Output");
        info->flags = sideChain ? 0 : CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = sideChain ? CLAP_INVALID_ID : isInput ? 1 : 0;
        return true;
    }
};

const clap_plugin_params_t ParamsExt {
    .count = [](const clap_plugin_t *) -> uint32_t { return Param::Count; },
    .get_info = [](const clap_plugin_t *, uint32_t index, clap_param_info_t *out) {
        if (index >= uint32_t(Param::Count))
            return false;

        const EQ::ParamInfo &info { Info(int(index)) };
        *out = {};
        out->id = index;
        out->flags = CLAP_PARAM_IS_AUTOMATABLE;

        if (info.stepped)
            out->flags |= CLAP_PARAM_IS_STEPPED;

        if (IsEnum(int(index)))
            out->flags |= CLAP_PARAM_IS_ENUM;

        // Changing them changes the latency: not something to automate
        if (index == Param::LookaheadMax || index == Param::Oversampling)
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
        return Plugin::Save(plugin, stream, "audiobox-comp 1", Param::Count, [](const Plugin &self, std::ostream &text) {
            const ViewSettings &v { self.view };
            text << ' ' << v.scale << ' ' << v.knee << ' ' << v.sideChain;
        });
    },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) {
        return Plugin::Load(plugin, stream, "audiobox-comp 1", [](Plugin &self, std::istream &fields) {
            ViewSettings &v { self.view };
            fields >> v.scale >> v.knee >> v.sideChain;
            v.scale = std::clamp(v.scale, 0, ScaleCount - 1);
        });
    }
};

const clap_plugin_latency_t LatencyExt { .get = Plugin::Latency };

const clap_plugin_kay_ui_t KayUi { Plugin::KayUi<960, 580>() };

/* -------------------------------------------- Plug-in -------------------------------------------- */

const char *const Features[] { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_COMPRESSOR, CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor_t Descriptor {
    .clap_version = CLAP_VERSION_INIT,
    .id = "org.cuarzo.audiobox.comp",
    .name = "AudioBox Comp",
    .vendor = "Cuarzo Software",
    .url = "https://github.com/CuarzoSoftware/AudioBox",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "A compressor with fourteen styles, lookahead, side chain EQ, mid/side linking, character and oversampling",
    .features = Features
};

clap_process_status Process(const clap_plugin_t *plugin, const clap_process_t *process)
{
    Plugin *self { Self(plugin) };

#if defined(__SSE2__)
    // No denormals in the filters' and envelopes' memories while they decay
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
            const float *scL { nullptr }, *scR { nullptr };

            // The side chain port, when the host connects it
            if (process->audio_inputs_count >= 2)
            {
                const clap_audio_buffer_t &sc { process->audio_inputs[1] };

                if (sc.data32 && sc.channel_count >= 1)
                {
                    scL = sc.data32[0];
                    scR = sc.data32[std::min(1u, sc.channel_count - 1)];
                }
            }

            self->engine.process(inL, inR, scL, scR, outL, outR, int(process->frames_count));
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

/* -------------------------------------------- Value text ----------------------------------------- */

std::string ValueText(int index, double value)
{
    char text[64];

    switch (index)
    {
    case Param::Style: return StyleName(Style(int(value)));
    case Param::Threshold: std::snprintf(text, sizeof(text), "%.1f dB", value); return text;
    case Param::Ratio:
        if (value >= MaxRatio - 1e-6)
            return "∞:1";
        std::snprintf(text, sizeof(text), value >= 10.0 ? "%.1f:1" : "%.2f:1", value);
        return text;
    case Param::Knee:
    case Param::Range: std::snprintf(text, sizeof(text), "%.1f dB", value); return text;
    case Param::Attack:
    case Param::Release:
    case Param::Hold:
    case Param::Lookahead: return TimeText(value);
    case Param::Character: return CharacterName(Character(int(value)));
    case Param::Drive: std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0); return text;
    case Param::CharacterPost: return value > 0.5 ? "Post" : "Pre";
    case Param::DryGain:
        if (value <= DryOff + 1e-6)
            return "Off";
        [[fallthrough]];
    case Param::WetGain:
    case Param::ScLevel:
    case Param::InputGain:
    case Param::OutputGain: std::snprintf(text, sizeof(text), "%+.1f dB", value); return text;
    case Param::WetBalance:
        if (std::abs(value) < 0.005)
            return "Center";
        std::snprintf(text, sizeof(text), "%s %.0f", value < 0.0 ? "M" : "S", std::abs(value) * 100.0);
        return text;
    case Param::ScInput: return ScInputName(ScInput(int(value)));
    case Param::StereoLink: std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0); return text;
    case Param::LinkMode: return LinkModeName(LinkMode(int(value)));
    case Param::LookaheadMax:
    {
        const double ms { LookaheadMaxMs[std::clamp(int(value), 0, LookaheadMaxCount - 1)] };
        if (ms <= 0.0)
            return "Off";
        std::snprintf(text, sizeof(text), "%.0f ms", ms);
        return text;
    }
    case Param::Oversampling: return EQ::OversamplingName(int(value));
    case Param::AutoRelease:
    case Param::AutoGain:
    case Param::AutoThreshold:
    case Param::ScAudition:
    case Param::Bypass: return value > 0.5 ? "On" : "Off";
    default: break;
    }

    switch (BandParam(index))
    {
    case EQ::Param::Used:
    case EQ::Param::Enabled: return value > 0.5 ? "On" : "Off";
    case EQ::Param::Shape: return EQ::ShapeName(EQ::Shape(int(value)));
    case EQ::Param::Slope: std::snprintf(text, sizeof(text), "%d dB/oct", EQ::Slopes[std::clamp(int(value), 0, EQ::SlopeCount - 1)]); return text;
    case EQ::Param::Freq: return FreqText(EQ::FreqFromNorm(value));
    case EQ::Param::Gain: std::snprintf(text, sizeof(text), "%+.2f dB", value); return text;
    case EQ::Param::Q: std::snprintf(text, sizeof(text), "%.3f", EQ::QFromNorm(value)); return text;
    case EQ::Param::Placement: return EQ::PlacementName(EQ::Placement(int(value)));
    default: break;
    }

    std::snprintf(text, sizeof(text), "%g", value);
    return text;
}

}

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    .clap_version = CLAP_VERSION_INIT,
    .init = [](const char *) { return true; },
    .deinit = [] {},
    .get_factory = [](const char *id) -> const void* {
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &Comp::Factory;
    }
};
