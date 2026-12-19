/*
 * AudioBox Synth: the CLAP plug-in (parameters, state, ports: a note input and a stereo output, note
 * expressions, the host's tempo, its Kay user interface). Events apply at the sample they come at.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Plugin.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>

#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace Synth
{

void Plugin::loadPreset(int index)
{
    const std::vector<Preset> &presets { Presets() };

    if (index >= int(presets.size()))
        return;

    // Built aside (-1: the defaults), then only what differs goes to the host
    auto target { std::make_unique<Params>() };

    if (index >= 0)
        ApplyPreset(*target, presets[size_t(index)]);

    engine.uiAllSoundOff();

    for (int i = 0; i < Param::Count; i++)
        if (target->get(i) != params.get(i))
        {
            begin(i);
            set(i, target->get(i));
            end(i);
        }

    view.preset = std::max(index, -1);
    view.presetName = index >= 0 ? presets[size_t(index)].name : "Init";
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

        if (info.unit == Unit::Enum)
            out->flags |= CLAP_PARAM_IS_ENUM;

        std::snprintf(out->name, sizeof(out->name), "%s", info.name.c_str());
        std::snprintf(out->module, sizeof(out->module), "%s", info.module.c_str());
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
    .value_to_text = [](const clap_plugin_t *plugin, clap_id id, double value, char *text, uint32_t size) {
        if (id >= uint32_t(Param::Count))
            return false;

        std::snprintf(text, size, "%s", ValueText(Self(plugin)->params, int(id), value).c_str());
        return true;
    },
    .text_to_value = [](const clap_plugin_t *plugin, clap_id id, const char *text, double *value) {
        return id < uint32_t(Param::Count) && TextValue(Self(plugin)->params, int(id), text, *value);
    },
    .flush = Plugin::Flush
};

/*
 * The state: lines of text, by parameter key (so that parameters added later keep the others'
 * places): "k key value", then what the interface remembers. A host may also send "p name": that
 * factory preset, over the defaults (e.g. a track of a project template).
 */
constexpr const char *StateHeader { "audiobox-synth 1" };

const clap_plugin_state_t State {
    .save = [](const clap_plugin_t *plugin, const clap_ostream_t *stream) {
        const Plugin *self { Self(plugin) };
        std::ostringstream text;
        text.precision(17);
        text << StateHeader << '\n';

        for (int i = 0; i < Param::Count; i++)
            text << "k " << Info(i).key << ' ' << self->params.get(i) << '\n';

        text << "v " << self->view.page << ' ' << self->view.preset << ' ' << self->view.edited << '\n';
        text << "n " << self->view.presetName << '\n';
        return AB::WriteAll(stream, text.str());
    },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) {
        Plugin *self { Self(plugin) };
        std::string data;

        if (!AB::ReadAll(stream, data))
            return false;

        std::istringstream text { data };
        std::string line;

        if (!std::getline(text, line) || line != StateHeader)
            return false;

        // What isn't saved stays at its default
        self->params.reset();

        while (std::getline(text, line))
        {
            if (line.size() < 2)
                continue;

            std::istringstream fields { line.substr(2) };

            if (line[0] == 'k')
            {
                std::string key;
                double value;

                if (fields >> key >> value)
                    if (const int index { ParamByKey(key) }; index >= 0)
                        self->params.set(index, value);
            }
            else if (line[0] == 'v')
            {
                ViewSettings &v { self->view };
                fields >> v.page >> v.preset >> v.edited;
                v.page = std::clamp(v.page, 0, 2);

                if (v.preset >= int(Presets().size()))
                    v.preset = -1;
            }
            else if (line[0] == 'n')
                self->view.presetName = line.substr(2);
            else if (line[0] == 'p')
            {
                const std::string name { line.substr(2) };
                const std::vector<Preset> &presets { Presets() };

                for (size_t i = 0; i < presets.size(); i++)
                    if (presets[i].name == name)
                    {
                        ApplyPreset(self->params, presets[i]);
                        self->view.preset = int(i);
                        self->view.presetName = name;
                        self->view.edited = false;
                        break;
                    }
            }
        }

        if (self->ui)
            self->ui->refresh();

        return true;
    }
};

const clap_plugin_render_t Render {
    .has_hard_realtime_requirement = [](const clap_plugin_t *) { return false; },
    .set = [](const clap_plugin_t *, clap_plugin_render_mode) { return true; }
};

const clap_plugin_kay_ui_t KayUi { Plugin::KayUi<1180, 760>() };

/* -------------------------------------------- Plug-in -------------------------------------------- */

const char *const Features[] { CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor_t Descriptor {
    .clap_version = CLAP_VERSION_INIT,
    .id = "org.cuarzo.audiobox.synth",
    .name = "ABSynth",
    .vendor = "Cuarzo Software",
    .url = "https://github.com/CuarzoSoftware/AudioBox",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "Synthesizer: three generators (analog, wavetable, FM, additive, organ, physical models of strings, bows, "
                   "winds, mallets and pianos, electric pianos, noise), two filters, a modulation matrix and effects",
    .features = Features
};

void Transport(Engine &engine, const clap_event_transport_t &t) noexcept
{
    if (t.flags & CLAP_TRANSPORT_HAS_TEMPO)
        engine.setTempo(t.tempo);

    if (t.flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE)
        engine.setSongBeats(double(t.song_pos_beats) / double(CLAP_BEATTIME_FACTOR), t.flags & CLAP_TRANSPORT_IS_PLAYING);
}

void Midi(Engine &engine, const uint8_t *data) noexcept
{
    const int channel { data[0] & 0x0F };

    switch (data[0] & 0xF0)
    {
    case 0x90:
        if (data[2])
            engine.noteOn(data[1] & 0x7F, data[2] / 127.0, -1, channel);
        else
            engine.noteOff(data[1] & 0x7F, -1, channel);
        break;
    case 0x80: engine.noteOff(data[1] & 0x7F, -1, channel); break;
    case 0xA0: engine.polyPressure(data[1] & 0x7F, data[2] / 127.0); break;
    case 0xB0: engine.controller(data[1], data[2] / 127.0); break;
    case 0xD0: engine.channelPressure(data[1] / 127.0); break;
    case 0xE0: engine.pitchBend(std::clamp((((data[2] & 0x7F) << 7 | (data[1] & 0x7F)) - 8192) / 8191.0, -1.0, 1.0)); break;
    default: break;
    }
}

/// One event at its sample: parameters, notes, expressions, MIDI, the transport.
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

        if (n->key >= 0 && n->key < 128)
            engine.noteOn(n->key, n->velocity, n->note_id, std::max<int>(0, n->channel));

        return false;
    }
    case CLAP_EVENT_NOTE_OFF:
    {
        const auto *n { reinterpret_cast<const clap_event_note_t*>(e) };

        if (n->key >= 0 || n->note_id >= 0)
            engine.noteOff(n->key, n->note_id, n->channel);
        else
            engine.allNotesOff();

        return false;
    }
    case CLAP_EVENT_NOTE_CHOKE:
    {
        const auto *n { reinterpret_cast<const clap_event_note_t*>(e) };

        if (n->key >= 0 || n->note_id >= 0)
            engine.choke(n->key, n->note_id);
        else
            engine.allSoundOff();

        return false;
    }
    case CLAP_EVENT_NOTE_EXPRESSION:
    {
        const auto *x { reinterpret_cast<const clap_event_note_expression_t*>(e) };
        engine.noteExpression(x->expression_id, x->key, x->note_id, x->value);
        return false;
    }
    case CLAP_EVENT_TRANSPORT:
        Transport(engine, *reinterpret_cast<const clap_event_transport_t*>(e));
        return false;
    case CLAP_EVENT_MIDI:
        Midi(engine, reinterpret_cast<const clap_event_midi_t*>(e)->data);
        return false;
    default:
        return false;
    }
}

/// The notes that ended in the last engine.process(), for the host (CLAP_EVENT_NOTE_END).
struct Ends
{
    static constexpr int Max { 512 };
    clap_event_note_t events[Max];
    int count { 0 };

    void take(Engine &engine, uint32_t time) noexcept
    {
        for (int i = 0; i < engine.endedCount && count < Max; i++)
        {
            const Engine::Ended &n { engine.ended[i] };
            clap_event_note_t &e { events[count++] };
            e = {};
            e.header = { sizeof(e), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_END, 0 };
            e.note_id = n.noteId;
            e.port_index = 0;
            e.channel = int16_t(n.channel);
            e.key = int16_t(n.key);
        }

        engine.endedCount = 0;
    }
};

clap_process_status Process(const clap_plugin_t *plugin, const clap_process_t *process)
{
    Plugin *self { Self(plugin) };

#if defined(__SSE2__)
    const unsigned int csr { _mm_getcsr() };
    _mm_setcsr(csr | 0x8040);
#endif

    if (process->transport)
        Transport(self->engine, *process->transport);

    const clap_input_events_t *events { process->in_events };
    const uint32_t count { events->size(events) };
    bool changed { false };
    clap_process_status status { CLAP_PROCESS_CONTINUE };
    static thread_local Ends ends;
    ends.count = 0;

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
                    ends.take(self->engine, done + uint32_t(n) - 1);

                    for (int i = 0; i < n; i++)
                        outL[done + uint32_t(i)] = (outL[done + uint32_t(i)] + right[i]) * 0.5f;
                }
            }
            else
            {
                self->engine.process(outL + at, outR + at, int(until - at));
                ends.take(self->engine, until - 1);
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

    // Output events go in time order: the interface's edits are all at 0
    self->edits.send(process->out_events);

    for (int i = 0; i < ends.count; i++)
        process->out_events->try_push(process->out_events, &ends.events[i].header);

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
        if (!std::strcmp(id, CLAP_EXT_RENDER)) return &Render;
        if (!std::strcmp(id, CLAP_EXT_KAY_UI)) return &KayUi;
        return nullptr;
    });
}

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

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    .clap_version = CLAP_VERSION_INIT,
    .init = [](const char *) { return true; },
    .deinit = [] {},
    .get_factory = [](const char *id) -> const void* {
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &Synth::Factory;
    }
};
