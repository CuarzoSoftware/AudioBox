/*
 * AudioBox Drums: the CLAP plug-ins (two: the stereo kit, and the multi-output kit with a stereo port
 * per microphone), with their parameters, state, ports (a note input), note names, offline rendering
 * and Kay user interface. Events apply at the sample they come at.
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

namespace Drums
{

namespace
{

Plugin *Self(const clap_plugin_t *plugin) noexcept { return static_cast<Plugin*>(plugin->plugin_data); }

bool IsDb(int index) noexcept
{
    return index == Param::Volume || (index >= Param::KickIn && index <= Param::Room) || (index >= Param::Gain && index < Param::Tune);
}

bool IsTune(int index) noexcept { return index >= Param::Tune && index < Param::Dampen; }

bool TextValue(int index, const char *text, double &value)
{
    if (IsDb(index) && !strcasecmp(text, "Off"))
    {
        value = Info(index).min;
        return true;
    }

    char *end { nullptr };
    const double number { std::strtod(text, &end) };

    if (end == text)
        return false;

    value = IsDb(index) || IsTune(index) ? number : number / 100.0;
    return true;
}

/* -------------------------------------------- Extensions ----------------------------------------- */

const clap_plugin_audio_ports_t AudioPorts {
    .count = [](const clap_plugin_t *plugin, bool isInput) -> uint32_t { return isInput ? 0 : Self(plugin)->multi ? Ports : 1; },
    .get = [](const clap_plugin_t *plugin, uint32_t index, bool isInput, clap_audio_port_info_t *info) {
        const Plugin *self { Self(plugin) };

        if (isInput || index >= (self->multi ? uint32_t(Ports) : 1u))
            return false;

        info->id = index;
        std::snprintf(info->name, sizeof(info->name), "%s", self->multi ? PortNames[index] : "Output");
        info->flags = index == 0 ? CLAP_AUDIO_PORT_IS_MAIN : 0;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }
};

const clap_plugin_note_ports_t NotePorts {
    .count = [](const clap_plugin_t *, bool isInput) -> uint32_t { return isInput ? 1 : 0; },
    .get = [](const clap_plugin_t *, uint32_t index, bool isInput, clap_note_port_info_t *info) {
        if (!isInput || index != 0)
            return false;

        info->id = 0;
        info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
        info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
        std::snprintf(info->name, sizeof(info->name), "Notes");
        return true;
    }
};

const clap_plugin_note_name_t NoteNames {
    .count = [](const clap_plugin_t *) -> uint32_t { return uint32_t(PlayedKeys().size()); },
    .get = [](const clap_plugin_t *, uint32_t index, clap_note_name_t *name) {
        if (index >= PlayedKeys().size())
            return false;

        const int key { PlayedKeys()[index] };
        std::snprintf(name->name, sizeof(name->name), "%s", KeyName(key));
        name->port = -1;
        name->key = int16_t(key);
        name->channel = -1;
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
        text << "audiobox-drums 1\n";

        for (int i = 0; i < Param::Count; i++)
            text << "p " << i << ' ' << self->params.get(i) << '\n';

        text << "v " << self->selected << '\n';
        return AB::WriteAll(stream, text.str());
    },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) {
        Plugin *self { Self(plugin) };
        std::string data;

        if (!AB::ReadAll(stream, data))
            return false;

        std::istringstream text { data };
        std::string line;

        if (!std::getline(text, line) || line != "audiobox-drums 1")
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
                int piece;

                if (fields >> piece && piece >= 0 && piece < Piece::Count)
                    self->selected = piece;
            }
        }

        if (self->ui)
            self->ui->refresh();

        return true;
    }
};

const clap_plugin_render_t Render {
    .has_hard_realtime_requirement = [](const clap_plugin_t *) { return false; },
    .set = [](const clap_plugin_t *plugin, clap_plugin_render_mode mode) {
        Self(plugin)->engine.setOffline(mode == CLAP_RENDER_OFFLINE);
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
        *width = 1100;
        *height = 700;
        return true;
    },
    .can_resize = [](const clap_plugin_t *) { return true; }
};

/* -------------------------------------------- Plug-ins ------------------------------------------- */

const char *const Features[] { CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_DRUM, CLAP_PLUGIN_FEATURE_SAMPLER,
                               CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor_t Descriptors[2] {
    {
        .clap_version = CLAP_VERSION_INIT,
        .id = "org.cuarzo.audiobox.drums",
        .name = "AudioBox Drums",
        .vendor = "Cuarzo Software",
        .url = "https://github.com/CuarzoSoftware/AudioBox",
        .manual_url = "",
        .support_url = "",
        .version = "1.0.0",
        .description = "Acoustic drum kit: DRSKit by DrumGizmo.org (downloaded on first use), 13 microphones, tune, dampen and gain per piece",
        .features = Features
    },
    {
        .clap_version = CLAP_VERSION_INIT,
        .id = "org.cuarzo.audiobox.drums.multi",
        .name = "AudioBox Drums (Multi-Output)",
        .vendor = "Cuarzo Software",
        .url = "https://github.com/CuarzoSoftware/AudioBox",
        .manual_url = "",
        .support_url = "",
        .version = "1.0.0",
        .description = "Acoustic drum kit with a stereo output per microphone: overheads, kick in and out, snare top and bottom, "
                       "the toms, hi-hat, ride and room",
        .features = Features
    },
};

/// One event at its sample: parameters, notes, MIDI.
bool Apply(Plugin *self, const clap_event_header_t *e) noexcept
{
    if (e->space_id != CLAP_CORE_EVENT_SPACE_ID)
        return false;

    Engine &engine { self->engine };

    switch (e->type)
    {
    case CLAP_EVENT_PARAM_VALUE:
    {
        const auto *v { reinterpret_cast<const clap_event_param_value_t*>(e) };
        self->params.set(int(v->param_id), v->value);
        return true;
    }
    case CLAP_EVENT_NOTE_ON:
    {
        const auto *n { reinterpret_cast<const clap_event_note_t*>(e) };

        if (n->key >= 0)
            engine.noteOn(n->key, n->velocity);

        return false;
    }
    case CLAP_EVENT_NOTE_CHOKE:
    {
        const auto *n { reinterpret_cast<const clap_event_note_t*>(e) };

        if (n->key >= 0)
            engine.choke(n->key);
        else
            engine.allSoundOff();

        return false;
    }
    case CLAP_EVENT_MIDI:
    {
        const uint8_t *data { reinterpret_cast<const clap_event_midi_t*>(e)->data };

        switch (data[0] & 0xF0)
        {
        case 0x90:
            if (data[2])
                engine.noteOn(data[1], data[2] / 127.0);
            break;
        case 0xA0: // Polyphonic aftertouch: grabbing the cymbal
            if (data[2] >= 64)
                engine.choke(data[1]);
            break;
        case 0xB0: engine.controller(data[1], data[2] / 127.0); break;
        default: break;
        }

        return false;
    }
    default:
        return false; // Note offs: the hits play out
    }
}

clap_process_status Process(const clap_plugin_t *plugin, const clap_process_t *process)
{
    Plugin *self { Self(plugin) };

#if defined(__SSE2__)
    const unsigned int csr { _mm_getcsr() };
    _mm_setcsr(csr | 0x8040);
#endif

    const clap_input_events_t *events { process->in_events };
    const uint32_t count { events->size(events) };
    const uint32_t frames { process->frames_count };
    bool changed { false };
    clap_process_status status { CLAP_PROCESS_CONTINUE };

    // The outputs the host gave (each port's left and right; a mono port: both the same)
    const int ports { int(std::min<uint32_t>(process->audio_outputs_count, self->multi ? uint32_t(Ports) : 1u)) };
    static thread_local float scratch[Ports * 2][1024];
    float *outs[Ports * 2] {};
    bool ok { ports >= 1 };

    for (int p = 0; p < ports && ok; p++)
    {
        const clap_audio_buffer_t &out { process->audio_outputs[p] };
        ok = out.data32 && out.channel_count >= 1;

        if (ok)
        {
            outs[p * 2] = out.data32[0];
            outs[p * 2 + 1] = out.data32[std::min(1u, out.channel_count - 1)];
        }
    }

    if (ok)
    {
        // A port missing (the host has fewer) or mono: rendered into scratch, folded in after
        const int engines { self->multi ? Ports : 1 };
        float *render[Ports * 2];
        uint32_t at { 0 }, next { 0 };

        while (at < frames)
        {
            uint32_t until { std::min(frames, at + 1024) };

            while (next < count)
            {
                const clap_event_header_t *e { events->get(events, next) };

                if (e->time > at)
                {
                    until = std::min(until, std::min(e->time, frames));
                    break;
                }

                changed |= Apply(self, e);
                next++;
            }

            const int n { int(until - at) };

            for (int p = 0; p < engines; p++)
            {
                const bool direct { p < ports && outs[p * 2] != outs[p * 2 + 1] };
                render[p * 2] = direct ? outs[p * 2] + at : scratch[p * 2];
                render[p * 2 + 1] = direct ? outs[p * 2 + 1] + at : scratch[p * 2 + 1];
            }

            self->engine.process(render, engines, n);

            for (int p = 0; p < engines; p++)
            {
                if (render[p * 2] != scratch[p * 2])
                    continue;

                if (p < ports) // Mono: the sum
                    for (int i = 0; i < n; i++)
                        outs[p * 2][at + uint32_t(i)] = (scratch[p * 2][i] + scratch[p * 2 + 1][i]) * 0.5f;
                else if (ports >= 1 && outs[0] != outs[1]) // No such port: into the main one
                    for (int i = 0; i < n; i++)
                    {
                        outs[0][at + uint32_t(i)] += scratch[p * 2][i];
                        outs[1][at + uint32_t(i)] += scratch[p * 2 + 1][i];
                    }
            }

            at = until;
        }

        while (next < count)
            changed |= Apply(self, events->get(events, next++));
    }
    else
    {
        for (uint32_t i = 0; i < count; i++)
            changed |= Apply(self, events->get(events, i));

        if (process->audio_outputs_count >= 1)
            status = CLAP_PROCESS_ERROR;
    }

    if (changed && !self->hostChanged.exchange(true))
        self->host->request_callback(self->host);

    self->edits.send(process->out_events);

#if defined(__SSE2__)
    _mm_setcsr(csr);
#endif

    return status;
}

const clap_plugin_t *Create(const clap_host_t *host, bool multi)
{
    auto *self { new Plugin };
    self->host = host;
    self->multi = multi;
    self->clap.desc = &Descriptors[multi ? 1 : 0];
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
        if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS)) return &NotePorts;
        if (!std::strcmp(id, CLAP_EXT_NOTE_NAME)) return &NoteNames;
        if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &ParamsExt;
        if (!std::strcmp(id, CLAP_EXT_STATE)) return &State;
        if (!std::strcmp(id, CLAP_EXT_RENDER)) return &Render;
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
    .get_plugin_count = [](const clap_plugin_factory_t *) -> uint32_t { return 2; },
    .get_plugin_descriptor = [](const clap_plugin_factory_t *, uint32_t index) {
        return index < 2 ? &Descriptors[index] : nullptr;
    },
    .create_plugin = [](const clap_plugin_factory_t *, const clap_host_t *host, const char *id) {
        if (!clap_version_is_compatible(host->clap_version))
            return static_cast<const clap_plugin_t*>(nullptr);

        for (int i = 0; i < 2; i++)
            if (!std::strcmp(id, Descriptors[i].id))
                return Create(host, i == 1);

        return static_cast<const clap_plugin_t*>(nullptr);
    }
};

}

/* -------------------------------------------- Value text ----------------------------------------- */

std::string ValueText(int index, double value)
{
    char text[64];

    if (IsDb(index))
    {
        if (index >= Param::KickIn && index <= Param::Room && value <= -59.9)
            return "Off";

        std::snprintf(text, sizeof(text), "%+.1f dB", value);
        return text;
    }

    if (IsTune(index))
    {
        std::snprintf(text, sizeof(text), std::abs(value) < 0.05 ? "0 st" : "%+.1f st", value);
        return text;
    }

    std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0);
    return text;
}

double Norm(int index, double value) noexcept
{
    const ParamInfo &info { Info(index) };
    return (std::clamp(value, info.min, info.max) - info.min) / (info.max - info.min);
}

double Value(int index, double norm) noexcept
{
    const ParamInfo &info { Info(index) };
    norm = std::clamp(norm, 0.0, 1.0);
    const double value { info.min + norm * (info.max - info.min) };
    return info.stepped ? std::round(value) : value;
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
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &Drums::Factory;
    }
};
