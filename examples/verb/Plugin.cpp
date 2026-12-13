/*
 * AudioBox Verb: the CLAP plug-in (parameters, state, ports, the host's tempo for the synced
 * predelay, its Kay user interface).
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Plugin.h"

#include <CZ/AK/AKApp.h>
#include <CZ/AK/CZKayVersion.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <strings.h>

#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace Verb
{

namespace
{

Plugin *Self(const clap_plugin_t *plugin) noexcept { return static_cast<Plugin*>(plugin->plugin_data); }

std::string FreqText(double hz)
{
    char text[32];

    if (hz >= 1000.0)
        std::snprintf(text, sizeof(text), hz >= 10000.0 ? "%.1f kHz" : "%.2f kHz", hz / 1000.0);
    else
        std::snprintf(text, sizeof(text), hz >= 100.0 ? "%.0f Hz" : "%.1f Hz", hz);

    return text;
}

int DecayParam(int index) noexcept { return index >= Param::DecayStart && index < Param::PostStart ? (index - Param::DecayStart) % Param::DecayParams : -1; }
int PostParam(int index) noexcept { return index >= Param::PostStart ? (index - Param::PostStart) % EQ::Param::BandParams : -1; }

bool IsFreq(int index) noexcept { return DecayParam(index) == Param::DFreq || PostParam(index) == EQ::Param::Freq; }
bool IsQ(int index) noexcept { return DecayParam(index) == Param::DQ || PostParam(index) == EQ::Param::Q; }
bool IsRate(int index) noexcept { return index == Param::DecayRate || DecayParam(index) == Param::DRate || index == Param::PredelayOffset; }
bool IsMs(int index) noexcept { return index == Param::Predelay || index == Param::GateHold; }
bool IsDb(int index) noexcept { return index == Param::InputGain || index == Param::OutputGain || PostParam(index) == EQ::Param::Gain; }

bool IsPercent(int index) noexcept
{
    switch (index)
    {
    case Param::Character:
    case Param::Brightness:
    case Param::Distance:
    case Param::Thickness:
    case Param::Width:
    case Param::Ducking:
    case Param::Mix: return true;
    default: return false;
    }
}

bool IsEnum(int index) noexcept
{
    const int p { PostParam(index) };
    return index == Param::StyleParam || index == Param::PredelaySync || DecayParam(index) == Param::DShape
        || p == EQ::Param::Shape || p == EQ::Param::Slope || p == EQ::Param::Placement;
}

bool TextValue(int index, const char *text, double &value)
{
    // Names (styles, shapes, divisions, "On"…): the value whose text it is
    const EQ::ParamInfo &info { Info(index) };

    if (info.stepped)
        for (int v = int(info.min); v <= int(info.max) && v - int(info.min) < 64; v++)
            if (!strcasecmp(ValueText(index, v).c_str(), text))
            {
                value = v;
                return true;
            }

    if (index == Param::OutputPan && (*text == 'L' || *text == 'l' || *text == 'R' || *text == 'r' || !strcasecmp(text, "Center")))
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

    if (IsFreq(index))
        value = EQ::NormFromFreq(*end == 'k' || *end == 'K' ? number * 1000.0 : number);
    else if (IsQ(index))
        value = EQ::NormFromQ(number);
    else if (index == Param::Space)
        value = SpaceFromSeconds(*end == 'm' ? number / 1000.0 : number);
    else if (IsRate(index) || IsPercent(index))
        value = number / 100.0;
    else if (IsMs(index))
        value = *end == 's' || *end == 'S' ? number * 1000.0 : number;
    else if (index == Param::OutputPan)
        value = number / 100.0;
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

        const EQ::ParamInfo &info { Info(int(index)) };
        *out = {};
        out->id = index;
        out->flags = CLAP_PARAM_IS_AUTOMATABLE;

        if (info.stepped)
            out->flags |= CLAP_PARAM_IS_STEPPED;

        if (IsEnum(int(index)))
            out->flags |= CLAP_PARAM_IS_ENUM;

        // Whether a band exists is the session's structure: not something to automate
        if (DecayParam(int(index)) == Param::DUsed || PostParam(int(index)) == EQ::Param::Used)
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
    .flush = [](const clap_plugin_t *plugin, const clap_input_events_t *in, const clap_output_events_t *out) {
        Plugin *self { Self(plugin) };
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
};

const clap_plugin_state_t State {
    .save = [](const clap_plugin_t *plugin, const clap_ostream_t *stream) {
        Plugin *self { Self(plugin) };
        std::ostringstream text;
        text.precision(17);
        text << "audiobox-verb 1\n";

        for (int i = 0; i < Param::Count; i++)
            text << "p " << i << ' ' << self->params.get(i) << '\n';

        const ViewSettings &v { self->view };
        text << "v " << v.analyzer << ' ' << v.eqRange << '\n';
        return AB::WriteAll(stream, text.str());
    },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) {
        Plugin *self { Self(plugin) };
        std::string data;

        if (!AB::ReadAll(stream, data))
            return false;

        std::istringstream text { data };
        std::string line;

        if (!std::getline(text, line) || line != "audiobox-verb 1")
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
            {
                ViewSettings &v { self->view };
                fields >> v.analyzer >> v.eqRange;
                v.analyzer = std::clamp(v.analyzer, 0, AnalyzerModes - 1);
                v.eqRange = std::clamp(v.eqRange, 0, EqRanges - 1);
            }
        }

        if (self->ui)
            self->ui->refresh();

        return true;
    }
};

const clap_plugin_kay_ui_t KayUi {
    .kay_version = CZ_KAY_VERSION,
    .create = [](const clap_plugin_t *plugin, void *parent) {
        Plugin *self { Self(plugin) };

        if (!parent || !CZ::AKApp::Get())
            return false;

        self->ui = View::Make(*self, parent);
        return self->ui != nullptr;
    },
    .destroy = [](const clap_plugin_t *plugin) { Self(plugin)->ui.reset(); },
    .get_size = [](const clap_plugin_t *, uint32_t *width, uint32_t *height) {
        *width = 980;
        *height = 600;
        return true;
    },
    .can_resize = [](const clap_plugin_t *) { return true; }
};

/* -------------------------------------------- Plug-in -------------------------------------------- */

const char *const Features[] { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_REVERB,
                               CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor_t Descriptor {
    .clap_version = CLAP_VERSION_INIT,
    .id = "org.cuarzo.audiobox.verb",
    .name = "AudioBox Verb",
    .vendor = "Cuarzo Software",
    .url = "https://github.com/CuarzoSoftware/AudioBox",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "Algorithmic reverb: Modern, Vintage and Plate, decay rate EQ, post EQ, ducking, auto gate, freeze",
    .features = Features
};

clap_process_status Process(const clap_plugin_t *plugin, const clap_process_t *process)
{
    Plugin *self { Self(plugin) };

#if defined(__SSE2__)
    // No denormals in the tail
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

    // The host's tempo: the synced predelay follows it
    Transport transport;
    const Transport *t { nullptr };

    if (const clap_event_transport_t *ht { process->transport }; ht && (ht->flags & CLAP_TRANSPORT_HAS_TEMPO))
    {
        transport.tempo = std::max(ht->tempo, 1.0);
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

#if defined(__SSE2__)
    _mm_setcsr(csr);
#endif

    return status;
}

const clap_plugin_t *Create(const clap_host_t *host)
{
    auto *self { new Plugin };
    self->host = host;
    self->clap.desc = &Descriptor;
    self->clap.plugin_data = self;

    self->clap.init = [](const clap_plugin_t *plugin) {
        Plugin *self { Self(plugin) };
        self->hostParams = static_cast<const clap_host_params_t*>(self->host->get_extension(self->host, CLAP_EXT_PARAMS));
        self->edits.setHost(self->host, self->hostParams);
        return true;
    };

    self->clap.destroy = [](const clap_plugin_t *plugin) {
        Plugin *self { Self(plugin) };
        self->ui.reset();
        self->engine.deactivate();
        delete self;
    };

    self->clap.activate = [](const clap_plugin_t *plugin, double sampleRate, uint32_t, uint32_t maxFrames) {
        Plugin *self { Self(plugin) };
        self->engine.activate(sampleRate, int(maxFrames));
        self->active = true;
        return true;
    };

    self->clap.deactivate = [](const clap_plugin_t *plugin) {
        Plugin *self { Self(plugin) };
        self->engine.deactivate();
        self->active = false;
    };

    self->clap.start_processing = [](const clap_plugin_t *) { return true; };
    self->clap.stop_processing = [](const clap_plugin_t *) {};
    self->clap.reset = [](const clap_plugin_t *plugin) { Self(plugin)->engine.reset(); };
    self->clap.process = Process;

    self->clap.get_extension = [](const clap_plugin_t *, const char *id) -> const void* {
        if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &AudioPorts;
        if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &ParamsExt;
        if (!std::strcmp(id, CLAP_EXT_STATE)) return &State;
        if (!std::strcmp(id, CLAP_EXT_KAY_UI)) return &KayUi;
        return nullptr;
    };

    self->clap.on_main_thread = [](const clap_plugin_t *plugin) {
        Plugin *self { Self(plugin) };

        if (self->hostChanged.exchange(false) && self->ui)
            self->ui->refresh();
    };

    return &self->clap;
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

const char *const AnalyzerNames[AnalyzerModes] { "Off", "Reverb + Out", "In + Out" };
const double EqRangeDb[EqRanges] { 30.0, 18.0, 9.0 };

std::string ValueText(int index, double value)
{
    char text[64];

    switch (index)
    {
    case Param::Space:
    {
        const double s { SpaceSeconds(value) };
        std::snprintf(text, sizeof(text), s < 1.0 ? "%.0f ms" : "%.2f s", s < 1.0 ? s * 1000.0 : s);
        return text;
    }
    case Param::StyleParam: return StyleName(Style(std::clamp(int(value), 0, int(Style::Count) - 1)));
    case Param::PredelaySync: return SyncNames[std::clamp(int(value), 0, SyncCount - 1)];
    case Param::Width:
    case Param::DecayRate:
    case Param::PredelayOffset: std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0); return text;
    case Param::AutoGate:
    case Param::Freeze:
    case Param::PostAutoGain:
    case Param::Bypass: return value > 0.5 ? "On" : "Off";
    case Param::Predelay:
    case Param::GateHold: std::snprintf(text, sizeof(text), value >= 1000.0 ? "%.2f s" : value >= 100.0 ? "%.0f ms" : "%.1f ms", value >= 1000.0 ? value / 1000.0 : value); return text;
    case Param::OutputPan:
        if (std::abs(value) < 0.005)
            return "Center";

        std::snprintf(text, sizeof(text), "%s %.0f", value < 0.0 ? "L" : "R", std::abs(value) * 100.0);
        return text;
    default: break;
    }

    if (IsPercent(index))
    {
        std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0);
        return text;
    }

    if (IsDb(index) && PostParam(index) < 0)
    {
        std::snprintf(text, sizeof(text), "%+.1f dB", value);
        return text;
    }

    switch (DecayParam(index))
    {
    case Param::DUsed:
    case Param::DEnabled: return value > 0.5 ? "On" : "Off";
    case Param::DShape: return DecayShapeName(DecayShape(std::clamp(int(value), 0, int(DecayShape::Count) - 1)));
    case Param::DFreq: return FreqText(EQ::FreqFromNorm(value));
    case Param::DRate: std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0); return text;
    case Param::DQ: std::snprintf(text, sizeof(text), "%.3f", EQ::QFromNorm(value)); return text;
    default: break;
    }

    switch (PostParam(index))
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

/* ------------------------------------------ Knob scales ------------------------------------------ */

namespace
{

double LogNorm(double value, double min, double max) noexcept { return std::log(std::clamp(value, min, max) / min) / std::log(max / min); }
double LogValue(double norm, double min, double max) noexcept { return min * std::pow(max / min, std::clamp(norm, 0.0, 1.0)); }

}

double Norm(int index, double value) noexcept
{
    if (IsRate(index))
        return index == Param::PredelayOffset ? LogNorm(value, 0.5, 2.0) : LogNorm(value, MinRate, MaxRate);

    if (index == Param::Predelay)
        return std::sqrt(std::clamp(value / MaxPredelayMs, 0.0, 1.0));

    if (index == Param::GateHold)
        return LogNorm(value, 10.0, 2000.0);

    const EQ::ParamInfo &info { Info(index) };
    return info.max > info.min ? std::clamp((value - info.min) / (info.max - info.min), 0.0, 1.0) : 0.0;
}

double Value(int index, double norm) noexcept
{
    norm = std::clamp(norm, 0.0, 1.0);

    if (IsRate(index))
        return index == Param::PredelayOffset ? LogValue(norm, 0.5, 2.0) : LogValue(norm, MinRate, MaxRate);

    if (index == Param::Predelay)
        return norm * norm * MaxPredelayMs;

    if (index == Param::GateHold)
        return LogValue(norm, 10.0, 2000.0);

    const EQ::ParamInfo &info { Info(index) };
    return info.min + norm * (info.max - info.min);
}

/* ------------------------------------- User interface edits -------------------------------------- */

void Plugin::begin(int param) noexcept { edits.push(AB::EditQueue::Begin, uint32_t(param), params.get(param)); }
void Plugin::end(int param) noexcept { edits.push(AB::EditQueue::End, uint32_t(param), params.get(param)); }

void Plugin::set(int param, double value) noexcept
{
    params.set(param, value);
    edits.push(AB::EditQueue::Value, uint32_t(param), params.get(param));
}

}

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    .clap_version = CLAP_VERSION_INIT,
    .init = [](const char *) { return true; },
    .deinit = [] {},
    .get_factory = [](const char *id) -> const void* {
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &Verb::Factory;
    }
};
