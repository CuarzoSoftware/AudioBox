/*
 * AudioBox Delay: the CLAP plug-in (parameters, state, ports: audio, side chain and MIDI, the host's
 * transport for the synced times, its Kay user interface). Events apply at the sample they come at.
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

namespace Delay
{

const char *PanelName(int panel) noexcept
{
    static const char *const names[SourcePanels] { "XLFO 1", "XLFO 2", "EG", "EF", "MIDI", "XY" };
    return panel >= 0 && panel < SourcePanels ? names[panel] : "";
}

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

std::string MsText(double ms)
{
    char text[32];

    if (ms >= 1000.0)
        std::snprintf(text, sizeof(text), "%.2f s", ms / 1000.0);
    else
        std::snprintf(text, sizeof(text), ms >= 100.0 ? "%.0f ms" : ms >= 10.0 ? "%.1f ms" : "%.2f ms", ms);

    return text;
}

std::string DbText(double db)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%+.1f dB", db);
    return text;
}

std::string LevelText(double linear)
{
    if (linear < 1e-4)
        return "-∞";

    char text[32];
    std::snprintf(text, sizeof(text), "%.1f dB", 20.0 * std::log10(linear));
    return text;
}

bool IsPan(int index) noexcept
{
    using namespace Param;
    return index == TimePan || index == FeedbackPan || index == WetPan || index == InputPan || index == OutputPan || index == MainTapPan
        || TapKind(index) == TPan || FilterKind(index) == FPan;
}

bool IsPercent(int index) noexcept
{
    using namespace Param;
    return index == Feedback || index == CrossFeedback || index == Width || index == Mix || index == Drive || index == Lofi || index == Diffuse
        || index == EgStart + ESustain || index == PadStart + PX || index == PadStart + PY || LfoKind(index) == LGlide;
}

bool IsMs(int index) noexcept
{
    using namespace Param;
    return index == Time || (index >= EgStart + EDelay && index <= EgStart + EDecay) || index == EgStart + ERelease
        || index == EfStart + FfAttack || index == EfStart + FfRelease;
}

bool IsDb(int index) noexcept
{
    using namespace Param;
    return index == InputGain || index == OutputGain || FilterKind(index) == FGain || index == EgStart + EThreshold || index == EfStart + FfGain;
}

bool IsEnum(int index) noexcept
{
    using namespace Param;
    const int f { FilterKind(index) }, l { LfoKind(index) };
    return index == Division || index == Read || index == PingPongMode || index == FilterRouting || index == ChannelMode
        || f == FShape || f == FStyle || f == FSlope || l == LDivision || l == LCurve
        || index == EgStart + ETrigger || index == EfStart + FfTrigger || index == MidiStart + MInput || index == MidiStart + MCurve;
}

bool TextValue(int index, const char *text, double &value)
{
    using namespace Param;
    const ParamInfo &info { Info(index) };

    // Names (shapes, styles, notes, modes, "Off"…): the value whose text it is
    if (info.stepped)
        for (int v = int(info.min); v <= int(info.max) && v - int(info.min) < 200; v++)
            if (!strcasecmp(ValueText(index, v).c_str(), text))
            {
                value = v;
                return true;
            }

    if (index == Wet && (!strcasecmp(text, "Off") || !strcmp(text, "-∞")))
    {
        value = WetOff;
        return true;
    }

    // The offset: "d" (dotted) or "t" (triplet)
    if (index == Offset && (!strcasecmp(text, "d") || !strcasecmp(text, "dotted") || !strcasecmp(text, "t") || !strcasecmp(text, "triplet")))
    {
        value = *text == 'd' || *text == 'D' ? 1.5 : 2.0 / 3.0;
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
    const double number { std::strtod(text, &end) };

    if (end == text)
        return false;

    while (*end == ' ')
        end++;

    const bool kilo { *end == 'k' || *end == 'K' }, seconds { (*end == 's' || *end == 'S') && end[1] != 't' };

    if (FilterKind(index) == FFreq)
        value = NormFromFreq(kilo ? number * 1000.0 : number);
    else if (LfoKind(index) == LRate)
        value = NormFromRate(number);
    else if (IsMs(index))
        value = seconds ? number * 1000.0 : number;
    else if (index == Offset || IsPercent(index) || IsPan(index) || index == Dynamics || TapKind(index) == TTime || LfoKind(index) == LPhase
             || (index >= SlotsStart && (index - SlotsStart) % SlotParams == SlotAmount))
        value = LfoKind(index) == LPhase ? number / 360.0 : number / 100.0;
    else if (index == MainTapLevel || TapKind(index) == TLevel)
        value = std::pow(10.0, number / 20.0);
    else
        value = number;

    return true;
}

/* -------------------------------------------- Extensions ----------------------------------------- */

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

const clap_plugin_note_ports_t NotePorts {
    .count = [](const clap_plugin_t *, bool isInput) -> uint32_t { return isInput ? 1 : 0; },
    .get = [](const clap_plugin_t *, uint32_t index, bool isInput, clap_note_port_info_t *info) {
        if (!isInput || index != 0)
            return false;

        info->id = 0;
        info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
        info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
        std::snprintf(info->name, sizeof(info->name), "MIDI");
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
        const bool filterUsed { Param::FilterKind(int(index)) == Param::FUsed };
        *out = {};
        out->id = index;
        out->flags = CLAP_PARAM_IS_AUTOMATABLE;

        if (info.stepped)
            out->flags |= CLAP_PARAM_IS_STEPPED;

        if (IsEnum(int(index)))
            out->flags |= CLAP_PARAM_IS_ENUM;

        // The structure (which filters exist, how many taps, the modulation's links): not something to automate
        if (index == Param::TapCount || filterUsed || slotLink || info.hidden)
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
        text << "audiobox-delay 1\n";

        for (int i = 0; i < Param::Count; i++)
            text << "p " << i << ' ' << self->params.get(i) << '\n';

        const ViewSettings &v { self->view };
        text << "v " << v.filter << ' ' << v.source << ' ' << v.taps << ' ' << v.analyzer << '\n';
        return AB::WriteAll(stream, text.str());
    },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) {
        Plugin *self { Self(plugin) };
        std::string data;

        if (!AB::ReadAll(stream, data))
            return false;

        std::istringstream text { data };
        std::string line;

        if (!std::getline(text, line) || line != "audiobox-delay 1")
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
                fields >> v.filter >> v.source >> v.taps >> v.analyzer;
                v.filter = std::clamp(v.filter, -1, MaxFilters - 1);
                v.source = std::clamp(v.source, 0, SourcePanels - 1);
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
        *width = 1000;
        *height = 660;
        return true;
    },
    .can_resize = [](const clap_plugin_t *) { return true; }
};

/* -------------------------------------------- Plug-in -------------------------------------------- */

const char *const Features[] { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_DELAY, CLAP_PLUGIN_FEATURE_FILTER,
                               CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor_t Descriptor {
    .clap_version = CLAP_VERSION_INIT,
    .id = "org.cuarzo.audiobox.delay",
    .name = "AudioBox Delay",
    .vendor = "Cuarzo Software",
    .url = "https://github.com/CuarzoSoftware/AudioBox",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "Tape delay: tape or stretch heads, feedback up to 200 %, freeze, ping-pong, pitch, diffusion, lo-fi, six filters, 16 taps, modulation",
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

        if (n->velocity > 0.0)
            engine.noteOn(n->key, n->velocity);
        else
            engine.noteOff(n->key);

        return false;
    }
    case CLAP_EVENT_NOTE_OFF:
        engine.noteOff(reinterpret_cast<const clap_event_note_t*>(e)->key);
        return false;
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
        case 0x80: engine.noteOff(data[1]); break;
        case 0xB0: engine.controller(data[1], data[2] / 127.0); break;
        case 0xD0: engine.pressure(data[1] / 127.0); break;
        case 0xE0: engine.pitchBend((double((data[2] << 7) | data[1]) - 8192.0) / 8192.0); break;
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
    // No denormals in the lines', filters' and feedback's memories while they decay
    const unsigned int csr { _mm_getcsr() };
    _mm_setcsr(csr | 0x8040);
#endif

    // The host's tempo and position: the synced delay and XLFOs follow them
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
        self->tempo.store(transport.tempo, std::memory_order_relaxed);
    }

    clap_process_status status { CLAP_PROCESS_CONTINUE };
    const clap_input_events_t *events { process->in_events };
    const uint32_t count { events->size(events) };
    bool changed { false };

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

            // Up to each event, then the event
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

                self->engine.process(inL + at, inR + at, scL ? scL + at : nullptr, scR ? scR + at : nullptr, outL + at, outR + at, int(until - at),
                                     at == 0 ? t : nullptr);
                at = until;
            }

            while (next < count)
                changed |= Apply(self, events->get(events, next++));
        }
        else
            status = CLAP_PROCESS_ERROR;
    }
    else
        for (uint32_t i = 0; i < count; i++)
            changed |= Apply(self, events->get(events, i));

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
        if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS)) return &NotePorts;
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

std::string ValueText(int index, double value)
{
    using namespace Param;
    char text[64];
    auto onOff = [&] { return std::string(value > 0.5 ? "On" : "Off"); };

    switch (index)
    {
    case Time: return MsText(value);
    case Sync: return onOff();
    case Division: return DivisionNames[std::clamp(int(value), 0, DivisionCount - 1)];
    case Offset:
        if (std::abs(value - 1.5) < 1e-3)
            return "Dotted";
        if (std::abs(value - 2.0 / 3.0) < 1e-3)
            return "Triplet";
        std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0);
        return text;
    case Read: return value > 0.5 ? "Stretch" : "Tape";
    case PingPongMode: return value > 1.5 ? "Right" : value > 0.5 ? "Left" : "Off";
    case Wet: return value <= WetOff + 1e-6 ? "-∞" : DbText(value);
    case Dynamics: std::snprintf(text, sizeof(text), "%+.0f%%", value * 100.0); return text;
    case Pitch: std::snprintf(text, sizeof(text), "%+.2f st", value); return text;
    case PitchInLoop: return value > 0.5 ? "In Feedback" : "After Feedback";
    case FilterRouting: return RoutingName(Routing(int(value)));
    case ChannelMode: return value > 0.5 ? "Mid/Side" : "Left/Right";
    case MainTapLevel: return LevelText(value);
    case TapCount: std::snprintf(text, sizeof(text), "%d", int(value) + 1); return text;
    default: break;
    }

    if (index == Freeze || index == InvertL || index == InvertR || index == DriveOn || index == LofiOn || index == DiffuseOn || index == DynamicsOn
        || index == PitchOn || index == PitchMirror || index == AutoMute || index == Bypass || index == MainTapOn)
        return onOff();

    if (IsPan(index))
    {
        if (std::abs(value) < 0.005)
            return "Center";

        std::snprintf(text, sizeof(text), "%s %.0f", value < 0.0 ? "L" : "R", std::abs(value) * 100.0);
        return text;
    }

    if (IsMs(index))
        return MsText(value);

    if (IsDb(index))
        return DbText(value);

    if (IsPercent(index))
    {
        std::snprintf(text, sizeof(text), "%.0f%%", value * 100.0);
        return text;
    }

    switch (FilterKind(index))
    {
    case FUsed:
    case FActive: return onOff();
    case FShape: return ShapeName(Shape(int(value)));
    case FStyle: return StyleName(int(value));
    case FFreq: return FreqText(FreqFromNorm(value));
    case FQ: std::snprintf(text, sizeof(text), "%.2f", value); return text;
    case FSlope: std::snprintf(text, sizeof(text), "%d dB/oct", Slopes[std::clamp(int(value), 0, SlopeCount - 1)]); return text;
    default: break;
    }

    switch (TapKind(index))
    {
    case TTime: std::snprintf(text, sizeof(text), "%.1f%%", value * 100.0); return text;
    case TLevel: return LevelText(value);
    default: break;
    }

    switch (LfoKind(index))
    {
    case -1: break;
    case LSteps: std::snprintf(text, sizeof(text), "%d", int(value)); return text;
    case LRate:
    {
        const double hz { RateFromNorm(value) };
        std::snprintf(text, sizeof(text), hz < 1.0 ? "%.2f Hz" : hz < 10.0 ? "%.1f Hz" : "%.0f Hz", hz);
        return text;
    }
    case LSync:
    case LRetrigger: return onOff();
    case LDivision: return LfoDivisionNames[std::clamp(int(value), 0, LfoDivisionCount - 1)];
    case LPhase: std::snprintf(text, sizeof(text), "%.0f°", value * 360.0); return text;
    case LCurve: return CurveName(Curve(int(value)));
    default: std::snprintf(text, sizeof(text), "%+.2f", value); return text;
    }

    switch (index - EgStart)
    {
    case ETrigger: return EgTriggerName(EgTrigger(int(value)));
    case ECurve: std::snprintf(text, sizeof(text), "%+.0f%%", value * 100.0); return text;
    case EBipolar: return value > 0.5 ? "Bipolar" : "Unipolar";
    default: break;
    }

    if (index == EfStart + FfTrigger)
        return value > 0.5 ? "Side Chain" : "Input";

    if (index == EfStart + FfTransient)
        return value > 0.5 ? "Transient" : "Envelope";

    if (index == MidiStart + MInput)
        return MidiInputName(MidiInput(int(value)));

    if (index == MidiStart + MController)
    {
        std::snprintf(text, sizeof(text), "CC %d", int(value));
        return text;
    }

    if (index == MidiStart + MCurve)
        return MidiCurveName(MidiCurve(int(value)));

    if (index == PadStart + PSlider)
        return value > 0.5 ? "Slider" : "XY";

    if (index == PadStart + PBipolar)
        return value > 0.5 ? "Bipolar" : "Unipolar";

    if (index >= SlotsStart)
    {
        switch ((index - SlotsStart) % SlotParams)
        {
        case SlotSource: return value < 0.5 ? "None" : SourceName(int(value) - 1);
        case SlotTarget: return value < 0.5 ? "None" : Info(int(value) - 1).name;
        default: std::snprintf(text, sizeof(text), "%+.0f%%", value * 100.0); return text;
        }
    }

    std::snprintf(text, sizeof(text), "%g", value);
    return text;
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
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &Delay::Factory;
    }
};
