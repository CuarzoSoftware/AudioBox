/*
 * AudioBox Piano: the CLAP plug-in (parameters, state, ports: a note input and a stereo output,
 * its Kay user interface). Events apply at the sample they come at.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Plugin.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace Piano
{

void Plugin::loadPreset(int index)
{
    double values[Param::Count];
    PresetValues(index, values);

    for (int i = 0; i < Param::Count; i++)
        if (params.get(i) != values[i])
        {
            begin(i);
            set(i, values[i]);
            end(i);
        }

    view.preset = std::clamp(index, 0, PresetCount() - 1);
    view.edited = false;
}

namespace
{

Plugin *Self(const clap_plugin_t *plugin) noexcept { return Plugin::Self(plugin); }

/* -------------------------------------------- Extensions ----------------------------------------- */

const clap_plugin_audio_ports_t AudioPorts {
    .count = [](const clap_plugin_t *, bool isInput) -> uint32_t { return isInput ? 0 : 1; },
    .get = [](const clap_plugin_t *, uint32_t index, bool isInput, clap_audio_port_info_t *info) {
        if (isInput || index != 0)
            return false;

        info->id = 0;
        std::snprintf(info->name, sizeof(info->name), "Output");
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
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

        if (index == Param::Model || index == Param::Temperament || index == Param::Perspective || index == Param::Quality)
            out->flags |= CLAP_PARAM_IS_ENUM;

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
        return Plugin::Save(plugin, stream, "audiobox-modeled-piano 1", Param::Count, [](const Plugin &self, std::ostream &text) {
            text << ' ' << self.view.preset << ' ' << self.view.edited << ' ' << self.view.page;
        });
    },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) {
        return Plugin::Load(plugin, stream, "audiobox-modeled-piano 1", [](Plugin &p, std::istream &fields) {
            int preset { 0 }, page { 0 };
            bool edited { false };

            if (fields >> preset >> edited >> page)
            {
                p.view.preset = std::clamp(preset, 0, PresetCount() - 1);
                p.view.edited = edited;
                p.view.page = std::clamp(page, 0, 5);
            }
        });
    }
};

const clap_plugin_kay_ui_t KayUi { Plugin::KayUi<1120, 740>() };

/* -------------------------------------------- Plug-in -------------------------------------------- */

const char *const Features[] { CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, "piano",
                               CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor_t Descriptor {
    .clap_version = CLAP_VERSION_INIT,
    .id = "org.cuarzo.audiobox.modeled-piano",
    .name = "ABPiano",
    .vendor = "Cuarzo Software",
    .url = "https://github.com/CuarzoSoftware/AudioBox",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "Physically modeled piano: coupled strings, felt hammers, phantom partials, dampers and half pedaling, "
                   "sympathetic resonance, soundboard and room, measured from a real grand",
    .features = Features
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
    case CLAP_EVENT_NOTE_OFF:
    case CLAP_EVENT_NOTE_CHOKE:
    {
        const auto *n { reinterpret_cast<const clap_event_note_t*>(e) };

        if (n->key >= 0)
            engine.noteOff(n->key, n->velocity);
        else if (e->type == CLAP_EVENT_NOTE_CHOKE)
            engine.allSoundOff();
        else
            engine.allNotesOff();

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
            else
                engine.noteOff(data[1]);
            break;
        case 0x80: engine.noteOff(data[1], data[2] / 127.0); break;
        case 0xB0: engine.controller(data[1], data[2] / 127.0); break;
        default: break;
        }

        return false;
    }
    default:
        return false;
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
    bool changed { false };
    clap_process_status status { CLAP_PROCESS_CONTINUE };

    if (process->audio_outputs_count >= 1 && process->audio_outputs[0].data32 && process->audio_outputs[0].channel_count >= 1)
    {
        const clap_audio_buffer_t &out { process->audio_outputs[0] };
        float *outL { out.data32[0] }, *outR { out.data32[std::min(1u, out.channel_count - 1)] };
        const uint32_t frames { process->frames_count };
        uint32_t at { 0 }, next { 0 };

        while (at < frames)
        {
            uint32_t until { frames };

            while (next < count)
            {
                const clap_event_header_t *e { events->get(events, next) };

                if (e->time > at)
                {
                    until = std::min(e->time, frames);
                    break;
                }

                changed |= Apply(self, e);
                next++;
            }

            if (outL == outR)
            {
                // Mono out: the sum
                static thread_local float right[4096];

                for (uint32_t done = at; done < until; done += 4096)
                {
                    const int n { int(std::min<uint32_t>(4096, until - done)) };
                    self->engine.process(outL + done, right, n);

                    for (int i = 0; i < n; i++)
                        outL[done + uint32_t(i)] = (outL[done + uint32_t(i)] + right[i]) * 0.5f;
                }
            }
            else
                self->engine.process(outL + at, outR + at, int(until - at));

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

const clap_plugin_t *Create(const clap_host_t *host)
{
    auto *self { new Plugin };
    return self->setup(host, &Descriptor, Process, [](const clap_plugin_t *, const char *id) -> const void* {
        if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &AudioPorts;
        if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS)) return &NotePorts;
        if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &ParamsExt;
        if (!std::strcmp(id, CLAP_EXT_STATE)) return &State;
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
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &Piano::Factory;
    }
};
