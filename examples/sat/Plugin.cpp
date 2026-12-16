/*
 * AudioBox Sat: the CLAP plug-in (parameters, state, latency, ports, the host's transport for the
 * LFOs, its Kay user interface).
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

namespace Sat
{

using AB::FreqText;

namespace
{

Plugin *Self(const clap_plugin_t *plugin) noexcept { return Plugin::Self(plugin); }

int SourceOf(int index) noexcept { return index >= Param::SourcesStart && index < Param::SlotsStart ? (index - Param::SourcesStart) / Param::SourceParams : -1; }
int SourceParamOf(int index) noexcept { return (index - Param::SourcesStart) % Param::SourceParams; }

bool IsFreq(int index) noexcept
{
    return (index >= Param::Split0 && index <= Param::SplitLast) || Param::KindOf(index) == Param::FeedbackFreq;
}

bool IsPercent(int index) noexcept
{
    const int k { Param::KindOf(index) };
    return index == Param::Mix || k == Param::Drive || k == Param::Feedback || k == Param::BandMix || k == Param::Dynamics
        || (index >= Param::SlotsStart && (index - Param::SlotsStart) % Param::SlotParams == Param::SlotAmount);
}

bool IsPan(int index) noexcept
{
    const int k { Param::KindOf(index) };
    return index == Param::OutputPan || k == Param::DrivePan || k == Param::LevelPan;
}

bool IsEnum(int index) noexcept
{
    const int k { Param::KindOf(index) };
    const int s { SourceOf(index) };
    return k == Param::Style || index == Param::ChannelMode || index == Param::Oversampling || (index >= Param::Slope0 && index <= Param::SlopeLast)
        || (s >= 0 && SourceIsLfo(s) && (SourceParamOf(index) == Param::A || SourceParamOf(index) == Param::D))
        || (s >= 0 && !SourceIsLfo(s) && SourceParamOf(index) == Param::D);
}

bool TextValue(int index, const char *text, double &value)
{
    // Names (styles, shapes, divisions, "Off"…): the value whose text it is
    const ParamInfo &info { Info(index) };

    if (info.stepped)
        for (int v = int(info.min); v <= int(info.max) && v - int(info.min) < 64; v++)
            if (!strcasecmp(ValueText(index, v).c_str(), text))
            {
                value = v;
                return true;
            }

    if (Param::KindOf(index) == Param::Level && !strcasecmp(text, "Off"))
    {
        value = LevelOff;
        return true;
    }

    if (IsPan(index) && (*text == 'L' || *text == 'l' || *text == 'R' || *text == 'r' || !strcasecmp(text, "Center")))
    {
        if (!strcasecmp(text, "Center"))
        {
            value = 0.0;
            return true;
        }

        char *end { nullptr };
        const double number { std::strtod(text + 1, &end) };

        if (end == text + 1)
            return false;

        value = (*text == 'R' || *text == 'r' ? number : -number) / 100.0;
        return true;
    }

    char *end { nullptr };
    double number { std::strtod(text, &end) };

    if (end == text)
        return false;

    while (*end == ' ')
        end++;

    const int s { SourceOf(index) };

    if (IsFreq(index))
        value = NormFromFreq(*end == 'k' || *end == 'K' ? number * 1000.0 : number);
    else if (s >= 0 && SourceIsLfo(s) && SourceParamOf(index) == Param::B)
        value = std::log(std::max(number, 0.02) / 0.02) / std::log(2500.0);
    else if (IsPercent(index) || IsPan(index) || (s >= 0 && SourceIsLfo(s) && SourceParamOf(index) == Param::E))
        value = number / 100.0;
    else if (s >= 0 && !SourceIsLfo(s) && (SourceParamOf(index) == Param::A || SourceParamOf(index) == Param::B))
        value = *end == 's' || *end == 'S' ? number * 1000.0 : number;
    else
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
        const bool slotLink { index >= uint32_t(Param::SlotsStart) && (index - Param::SlotsStart) % Param::SlotParams != Param::SlotAmount };
        *out = {};
        out->id = index;
        out->flags = CLAP_PARAM_IS_AUTOMATABLE;

        if (info.stepped)
            out->flags |= CLAP_PARAM_IS_STEPPED;

        if (IsEnum(int(index)))
            out->flags |= CLAP_PARAM_IS_ENUM;

        // The oversampling changes the latency; the number of bands and the modulation's links are
        // the session's structure: not something to automate
        if (index == Param::Oversampling || index == Param::BandCount || slotLink || info.hidden)
            out->flags &= ~CLAP_PARAM_IS_AUTOMATABLE;

        if (info.hidden)
            out->flags |= CLAP_PARAM_IS_HIDDEN;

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
        return Plugin::Save(plugin, stream, "audiobox-sat 1", Param::Count, [](const Plugin &self, std::ostream &text) {
            const ViewSettings &v { self.view };
            text << ' ' << v.selected << ' ' << v.analyzer;
        });
    },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) {
        return Plugin::Load(plugin, stream, "audiobox-sat 1", [](Plugin &self, std::istream &fields) {
            ViewSettings &v { self.view };
            fields >> v.selected >> v.analyzer;
            v.selected = std::clamp(v.selected, 0, MaxBands - 1);
        });
    }
};

const clap_plugin_latency_t LatencyExt { .get = Plugin::Latency };

const clap_plugin_kay_ui_t KayUi { Plugin::KayUi<980, 640>() };

/* -------------------------------------------- Plug-in -------------------------------------------- */

const char *const Features[] { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_DISTORTION, CLAP_PLUGIN_FEATURE_MULTI_EFFECTS,
                               CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor_t Descriptor {
    .clap_version = CLAP_VERSION_INIT,
    .id = "org.cuarzo.audiobox.sat",
    .name = "AudioBox Sat",
    .vendor = "Cuarzo Software",
    .url = "https://github.com/CuarzoSoftware/AudioBox",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "Multiband saturation: 25 tube, tape, saturation, transformer, amp and FX styles, feedback, dynamics, tone, modulation",
    .features = Features
};

clap_process_status Process(const clap_plugin_t *plugin, const clap_process_t *process)
{
    Plugin *self { Self(plugin) };

#if defined(__SSE2__)
    // No denormals in the filters' and feedback's memories while they decay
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

    // The host's tempo and position: synced LFOs follow them
    Transport transport;
    const Transport *t { nullptr };

    if (const clap_event_transport_t *ht { process->transport })
    {
        if (ht->flags & CLAP_TRANSPORT_HAS_TEMPO)
            transport.tempo = std::max(ht->tempo, 1.0);

        if (ht->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE)
            transport.beats = double(ht->song_pos_beats) / double(CLAP_BEATTIME_FACTOR);

        transport.playing = (ht->flags & CLAP_TRANSPORT_IS_PLAYING) && (ht->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE);
        t = &transport;
    }

    clap_process_status status { CLAP_PROCESS_CONTINUE };

    if (process->audio_inputs_count >= 1 && process->audio_outputs_count >= 1)
    {
        const clap_audio_buffer_t &in { process->audio_inputs[0] };
        const clap_audio_buffer_t &out { process->audio_outputs[0] };

        if (in.data32 && out.data32 && in.channel_count >= 1 && out.channel_count >= 1)
        {
            const float *inL { in.data32[0] }, *inR { in.data32[std::min(1u, in.channel_count - 1)] };
            float *outL { out.data32[0] }, *outR { out.data32[std::min(1u, out.channel_count - 1)] };
            self->engine.process(inL, inR, outL, outR, int(process->frames_count), t);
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
    case Param::InputGain:
    case Param::OutputGain: std::snprintf(text, sizeof(text), "%+.1f dB", value); return text;
    case Param::ChannelMode: return value > 0.5 ? "Mid/Side" : "Stereo";
    case Param::Oversampling: return EQ::OversamplingName(int(value));
    case Param::Unrestricted:
    case Param::Bypass: return value > 0.5 ? "On" : "Off";
    case Param::BandCount: std::snprintf(text, sizeof(text), "%d", int(value)); return text;
    default: break;
    }

    if (index >= Param::Slope0 && index <= Param::SlopeLast)
    {
        std::snprintf(text, sizeof(text), "%d dB/oct", SplitSlopes[std::clamp(int(value), 0, SlopeCount - 1)]);
        return text;
    }

    if (IsFreq(index))
        return FreqText(FreqFromNorm(value));

    if (IsPan(index))
    {
        if (std::abs(value) < 0.005)
            return "Center";

        std::snprintf(text, sizeof(text), "%s %.0f", value < 0.0 ? "L" : "R", std::abs(value) * 100.0);
        return text;
    }

    switch (Param::KindOf(index))
    {
    case Param::Enabled:
    case Param::Solo:
    case Param::Mute: return value > 0.5 ? "On" : "Off";
    case Param::Style: return StyleName(Style(int(value)));
    case Param::Dynamics: std::snprintf(text, sizeof(text), "%+.0f%%", value * 100.0); return text;
    case Param::Bass:
    case Param::MidTone:
    case Param::Treble:
    case Param::Presence: std::snprintf(text, sizeof(text), "%+.1f dB", value); return text;
    case Param::Level:
        if (value <= LevelOff + 1e-6)
            return "-∞";
        std::snprintf(text, sizeof(text), "%+.1f dB", value);
        return text;
    default: break;
    }

    if (IsPercent(index))
    {
        std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0);
        return text;
    }

    if (const int s { SourceOf(index) }; s >= 0)
    {
        const int k { SourceParamOf(index) };

        if (SourceIsLfo(s))
            switch (k)
            {
            case Param::A: return ShapeName(Shape(int(value)));
            case Param::B:
            {
                const double hz { RateFromNorm(value) };
                std::snprintf(text, sizeof(text), hz < 1.0 ? "%.2f Hz" : hz < 10.0 ? "%.1f Hz" : "%.0f Hz", hz);
                return text;
            }
            case Param::C: return value > 0.5 ? "On" : "Off";
            case Param::D: return DivisionNames[std::clamp(int(value), 0, DivisionCount - 1)];
            default: std::snprintf(text, sizeof(text), "%.0f°", value * 360.0); return text;
            }

        switch (k)
        {
        case Param::A:
        case Param::B:
            std::snprintf(text, sizeof(text), value >= 1000.0 ? "%.2f s" : value >= 10.0 ? "%.0f ms" : "%.1f ms", value >= 1000.0 ? value / 1000.0 : value);
            return text;
        case Param::C: std::snprintf(text, sizeof(text), "%+.1f dB", value); return text;
        case Param::D: return value > 0.5 ? "Transient" : "Envelope";
        default: break;
        }
    }

    if (index >= Param::SlotsStart)
    {
        const int k { (index - Param::SlotsStart) % Param::SlotParams };

        if (k == Param::SlotSource)
            return value < 0.5 ? "None" : SourceName(int(value) - 1);

        if (k == Param::SlotTarget)
            return value < 0.5 ? "None" : Info(int(value) - 1).name;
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
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &Sat::Factory;
    }
};
