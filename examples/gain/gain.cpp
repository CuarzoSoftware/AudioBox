/*
 * Gain: a CLAP audio effect with a user interface made with Kay (the AudioBox kay-ui extension).
 *
 * A stereo gain with a knob and a level meter. Hosts that don't know kay-ui still use it: they show
 * its one parameter themselves.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include <audiobox/kay-ui.h>
#include <clap/clap.h>

#include <CZ/AK/AKApp.h>
#include <CZ/AK/AKScene.h>
#include <CZ/AK/CZKayVersion.h>
#include <CZ/AK/Events/AKBakeEvent.h>
#include <CZ/AK/Nodes/AKBakeable.h>
#include <CZ/AK/Nodes/AKContainer.h>
#include <CZ/AK/Nodes/AKText.h>
#include <CZ/Core/CZCore.h>
#include <CZ/Core/CZKeymap.h>
#include <CZ/Core/CZMouseSettings.h>
#include <CZ/Core/CZTime.h>
#include <CZ/Core/CZTimer.h>
#include <CZ/Core/Events/CZPointerButtonEvent.h>
#include <CZ/Core/Events/CZPointerMoveEvent.h>
#include <CZ/Core/Events/CZPointerScrollEvent.h>
#include <CZ/Ream/RPass.h>
#include <CZ/Ream/RSurface.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkPath.h>
#include <CZ/skia/core/SkRRect.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>

using namespace CZ;

namespace
{

constexpr clap_id GainParam { 0 };
constexpr double MinDb { -60.0 }, MaxDb { 24.0 }, DefaultDb { 0.0 };

double DbToGain(double db) noexcept { return db <= MinDb ? 0.0 : std::pow(10.0, db / 20.0); }
double ToKnob(double db) noexcept { return (db - MinDb) / (MaxDb - MinDb); }
double FromKnob(double t) noexcept { return MinDb + std::clamp(t, 0.0, 1.0) * (MaxDb - MinDb); }

std::string DbText(double db)
{
    if (db <= MinDb)
        return "-inf dB";

    char text[32];
    std::snprintf(text, sizeof(text), "%+.1f dB", std::abs(db) < 0.05 ? 0.0 : db);
    return text;
}

/* ---------------------------------------- Plug-in state ---------------------------------------- */

class GainView;

/**
 * What the user interface did, on its way to the host: process() or flush() sends it as events
 * (single producer, the main thread; single consumer, whatever thread processes).
 */
struct UiEdit
{
    enum Type : uint8_t { Begin, Value, End } type;
    double db;
};

struct Gain
{
    clap_plugin_t plugin {};
    const clap_host_t *host { nullptr };
    const clap_host_params_t *hostParams { nullptr };

    /* Main thread */
    std::unique_ptr<GainView> view;

    /* Both */
    std::atomic<double> db { DefaultDb };        // The parameter: set by the view or the host's events
    std::atomic<bool> hostChanged { false };     // By the host's events: the view shows it on the main thread
    std::atomic<float> peak[2] {};               // Since the view last looked, after the gain

    static constexpr uint32_t EditsSize { 256 };
    UiEdit edits[EditsSize];
    std::atomic<uint32_t> editsHead { 0 }, editsTail { 0 };

    /* Processing thread */
    double sampleRate { 48000.0 };
    double gain { 1.0 }, smoothing { 0.999 };

    void edit(UiEdit::Type type, double value) noexcept;
    void sendEdits(const clap_output_events_t *out) noexcept;
    void handleEvent(const clap_event_header_t *event) noexcept;
    void setFromUi(double value) noexcept;
    void refreshView() noexcept;
};

Gain *Self(const clap_plugin_t *plugin) noexcept { return static_cast<Gain*>(plugin->plugin_data); }

void Gain::edit(UiEdit::Type type, double value) noexcept
{
    const uint32_t head { editsHead.load(std::memory_order_relaxed) };

    if (head - editsTail.load(std::memory_order_acquire) == EditsSize)
        return; // Nobody is processing: the value is still in db

    edits[head % EditsSize] = { type, value };
    editsHead.store(head + 1, std::memory_order_release);

    if (hostParams)
        hostParams->request_flush(host);
}

void Gain::setFromUi(double value) noexcept
{
    const double clamped { std::clamp(value, MinDb, MaxDb) };
    db.store(clamped);
    edit(UiEdit::Value, clamped);
}

void Gain::sendEdits(const clap_output_events_t *out) noexcept
{
    uint32_t tail { editsTail.load(std::memory_order_relaxed) };
    const uint32_t head { editsHead.load(std::memory_order_acquire) };

    for (; tail != head; tail++)
    {
        const UiEdit &edit { edits[tail % EditsSize] };

        if (edit.type == UiEdit::Value)
        {
            clap_event_param_value_t e {};
            e.header = { sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
            e.param_id = GainParam;
            e.note_id = e.port_index = e.channel = e.key = -1;
            e.value = edit.db;
            out->try_push(out, &e.header);
        }
        else
        {
            clap_event_param_gesture_t e {};
            e.header = { sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID,
                         uint16_t(edit.type == UiEdit::Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END), 0 };
            e.param_id = GainParam;
            out->try_push(out, &e.header);
        }
    }

    editsTail.store(tail, std::memory_order_release);
}

void Gain::handleEvent(const clap_event_header_t *event) noexcept
{
    if (event->space_id != CLAP_CORE_EVENT_SPACE_ID || event->type != CLAP_EVENT_PARAM_VALUE)
        return;

    const auto *e { reinterpret_cast<const clap_event_param_value_t*>(event) };

    if (e->param_id != GainParam)
        return;

    db.store(std::clamp(e->value, MinDb, MaxDb));

    // The view shows it when the host calls on_main_thread()
    if (!hostChanged.exchange(true))
        host->request_callback(host);
}

/* ------------------------------------------ The view ------------------------------------------- */

/// A node drawn with Skia only when it changes (Kay keeps the result in a texture).
class Drawn : public AKBakeable
{
public:
    enum Changes { CHRedraw = AKBakeable::CHLast, CHLast };
    using AKBakeable::AKBakeable;
    void redraw() noexcept { addChange(CHRedraw); }

protected:
    virtual void draw(SkCanvas &c, SkScalar w, SkScalar h) = 0;

    void bakeEvent(const AKBakeEvent &e) override
    {
        if (e.damage.isEmpty() && !e.changes.test(CHRedraw))
            return;

        const SkIRect full { SkIRect::MakeSize(worldRect().size()) };

        if (full.isEmpty())
            return;

        auto pass { e.surface->beginPass() };
        SkCanvas *c { pass->getCanvas() };
        c->save();
        c->clipIRect(full);
        c->clear(SK_ColorTRANSPARENT);
        draw(*c, SkIntToScalar(full.width()), SkIntToScalar(full.height()));
        c->restore();
        e.damage.op(full, SkRegion::kUnion_Op);
    }

    SkPoint pointer() const noexcept
    {
        const SkPoint p { AKApp::Get()->pointer().pos() };
        return { p.x() - SkIntToScalar(worldRect().x()), p.y() - SkIntToScalar(worldRect().y()) };
    }
};

constexpr SkColor Accent { 0xFF3D9BFF };

/// Turned by dragging up and down (Shift: finer), the wheel, a double click resets it.
class Knob final : public Drawn
{
public:
    explicit Knob(Gain &gain, AKNode *parent) noexcept : Drawn(parent), m_gain(gain)
    {
        layout().setWidth(116.f);
        layout().setHeight(116.f);
        layout().setFlexShrink(0.f);
    }

    std::function<void()> onChanged;

protected:
    void draw(SkCanvas &c, SkScalar w, SkScalar h) override
    {
        const SkScalar size { std::min(w, h) };
        const SkPoint center { w / 2.f, h / 2.f };
        const SkScalar radius { size / 2.f - 8.f };
        const SkRect arc { SkRect::MakeLTRB(center.x() - radius, center.y() - radius, center.x() + radius, center.y() + radius) };
        const SkScalar t { SkScalar(ToKnob(m_gain.db.load())) };
        const SkScalar zero { SkScalar(ToKnob(0.0)) };

        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeCap(SkPaint::kRound_Cap);
        p.setStrokeWidth(5.f);

        // The track (270°, from bottom left to bottom right), then the value from 0 dB
        p.setColor(0xFF3A3D42);
        c.drawArc(arc, 135.f, 270.f, false, p);
        p.setColor(Accent);
        const SkScalar from { std::min(t, zero) }, to { std::max(t, zero) };
        if (to - from > 0.001f)
            c.drawArc(arc, 135.f + 270.f * from, 270.f * (to - from), false, p);

        // The cap, with a line pointing at the value
        const SkScalar cap { radius - 12.f };
        p.setStyle(SkPaint::kFill_Style);
        p.setColor(m_dragging ? 0xFF55595F : 0xFF4A4D53);
        c.drawCircle(center, cap, p);
        p.setColor(0x40000000);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.f);
        c.drawCircle(center, cap, p);

        const SkScalar angle { SkDegreesToRadians(135.f + 270.f * t) };
        const SkVector dir { std::cos(angle), std::sin(angle) };
        p.setColor(SK_ColorWHITE);
        p.setStrokeWidth(3.f);
        c.drawLine(center + dir * (cap * 0.35f), center + dir * (cap - 6.f), p);
    }

    void pointerButtonEvent(const CZPointerButtonEvent &e) override
    {
        Drawn::pointerButtonEvent(e);

        if (e.button != BTN_LEFT)
            return;

        if (!e.pressed)
        {
            if (m_dragging)
            {
                m_dragging = false;
                m_gain.edit(UiEdit::End, m_gain.db.load());
                if (scene() && scene()->pointerGrab() == this)
                    scene()->setPointerGrab(nullptr);
                redraw();
            }
            return;
        }

        const UInt64 now { CZTime::Ms() };

        if (now - m_lastPress < CZMouseSettings::DoubleClickMs())
        {
            m_lastPress = 0;
            change(DefaultDb, true);
            return;
        }

        m_lastPress = now;
        m_dragging = true;
        m_from = pointer().y();
        m_fromDb = m_gain.db.load();
        m_gain.edit(UiEdit::Begin, m_fromDb);

        if (scene())
            scene()->setPointerGrab(this);

        redraw();
    }

    void pointerMoveEvent(const CZPointerMoveEvent &e) override
    {
        Drawn::pointerMoveEvent(e);

        if (!m_dragging)
            return;

        // 200 points for the whole range, ten times finer with Shift
        const SkScalar y { pointer().y() };
        const auto keymap { CZCore::Get()->keymap() };
        const bool fine { keymap && (keymap->pressedKeys().contains(KEY_LEFTSHIFT) || keymap->pressedKeys().contains(KEY_RIGHTSHIFT)) };
        const double t { ToKnob(m_fromDb) + double(m_from - y) / (fine ? 2000.0 : 200.0) };
        change(FromKnob(t), false);
    }

    void pointerScrollEvent(const CZPointerScrollEvent &e) override
    {
        Drawn::pointerScrollEvent(e);

        if (!e.hasY || m_dragging)
            return;

        // 0.5 dB a wheel step
        const double steps { e.axesDiscrete.y() != 0 ? e.axesDiscrete.y() / 120.0 : e.axes.y() / 10.0 };
        change(m_gain.db.load() - steps * 0.5, true);
    }

private:
    void change(double db, bool gesture) noexcept
    {
        if (gesture)
            m_gain.edit(UiEdit::Begin, m_gain.db.load());

        m_gain.setFromUi(db);

        if (gesture)
            m_gain.edit(UiEdit::End, m_gain.db.load());

        redraw();

        if (onChanged)
            onChanged();
    }

    Gain &m_gain;
    bool m_dragging { false };
    SkScalar m_from { 0.f };
    double m_fromDb { 0.0 };
    UInt64 m_lastPress { 0 };
};

/// The output level of both channels, in dB (-60 to +6), falling slowly.
class Meter final : public Drawn
{
public:
    explicit Meter(AKNode *parent) noexcept : Drawn(parent)
    {
        layout().setWidth(22.f);
        layout().setHeight(116.f);
        layout().setFlexShrink(0.f);
    }

    void setPeaks(float left, float right) noexcept
    {
        bool changed { false };

        for (int ch = 0; ch < 2; ch++)
        {
            const float peak { ch == 0 ? left : right };
            const float shown { std::max(peak, m_level[ch] * 0.85f) };

            if (std::abs(shown - m_level[ch]) > 0.0005f)
            {
                m_level[ch] = shown < 0.001f ? 0.f : shown;
                changed = true;
            }
        }

        if (changed)
            redraw();
    }

protected:
    void draw(SkCanvas &c, SkScalar w, SkScalar h) override
    {
        SkPaint p;
        p.setAntiAlias(true);
        const SkScalar barW { (w - 2.f) / 2.f };

        for (int ch = 0; ch < 2; ch++)
        {
            const SkRect bar { SkRect::MakeXYWH(SkScalar(ch) * (barW + 2.f), 0.f, barW, h) };
            p.setColor(0xFF2A2C30);
            c.drawRRect(SkRRect::MakeRectXY(bar, 2.f, 2.f), p);

            if (m_level[ch] <= 0.f)
                continue;

            const float db { 20.f * std::log10(m_level[ch]) };
            const SkScalar t { std::clamp((db + 60.f) / 66.f, 0.f, 1.f) };
            SkRect fill { bar };
            fill.fTop = bar.bottom() - bar.height() * t;
            p.setColor(db > 0.f ? 0xFFFF4D4D : db > -6.f ? 0xFFFFC23D : 0xFF4CD964);
            c.drawRRect(SkRRect::MakeRectXY(fill, 2.f, 2.f), p);
        }
    }

private:
    float m_level[2] {};
};

/// What create() builds: the knob and its value on the left, the meter on the right.
class GainView
{
public:
    GainView(Gain &gain, AKNode *parent) noexcept : m_gain(gain)
    {
        m_root.layout().setFlex(1.f);
        m_root.layout().setAlignItems(YGAlignCenter);
        m_root.layout().setJustifyContent(YGJustifyCenter);
        m_root.layout().setGap(YGGutterColumn, 22.f);
        m_root.layout().setPadding(YGEdgeAll, 16.f);

        m_column.layout().setAlignItems(YGAlignCenter);
        m_column.layout().setGap(YGGutterRow, 4.f);
        m_label.setFontSize(11.f);
        m_label.setTextColor(0xFF9A9DA3);
        m_value.setFontSize(14.f);
        m_value.setTextColor(0xFFE6E6E6);

        m_knob.onChanged = [this]{ m_value.setText(DbText(m_gain.db.load())); };
        refresh();

        // The meter, 30 times a second
        m_timer.start(33);

        // Last: the tree is complete when the host's scene gets it
        m_root.setParent(parent);
    }

    /// The gain changed elsewhere (the host: automation, its own controls, a saved state).
    void refresh() noexcept
    {
        m_knob.redraw();
        m_value.setText(DbText(m_gain.db.load()));
    }

private:
    Gain &m_gain;
    AKContainer m_root { YGFlexDirectionRow, false, nullptr };
    AKContainer m_column { YGFlexDirectionColumn, false, &m_root };
    AKText m_label { "GAIN", &m_column };
    Knob m_knob { m_gain, &m_column };
    AKText m_value { "", &m_column };
    Meter m_meter { &m_root };
    CZTimer m_timer { [this](CZTimer *timer){
        m_meter.setPeaks(m_gain.peak[0].exchange(0.f), m_gain.peak[1].exchange(0.f));
        timer->start(33);
    }};
};

void Gain::refreshView() noexcept
{
    if (view)
        view->refresh();
}

/* ----------------------------------------- Extensions ------------------------------------------ */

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

const clap_plugin_params_t Params {
    .count = [](const clap_plugin_t *) -> uint32_t { return 1; },
    .get_info = [](const clap_plugin_t *, uint32_t index, clap_param_info_t *info) {
        if (index != 0)
            return false;

        *info = {};
        info->id = GainParam;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        std::snprintf(info->name, sizeof(info->name), "Gain");
        info->min_value = MinDb;
        info->max_value = MaxDb;
        info->default_value = DefaultDb;
        return true;
    },
    .get_value = [](const clap_plugin_t *plugin, clap_id id, double *value) {
        if (id != GainParam)
            return false;

        *value = Self(plugin)->db.load();
        return true;
    },
    .value_to_text = [](const clap_plugin_t *, clap_id id, double value, char *text, uint32_t size) {
        if (id != GainParam)
            return false;

        std::snprintf(text, size, "%s", DbText(value).c_str());
        return true;
    },
    .text_to_value = [](const clap_plugin_t *, clap_id id, const char *text, double *value) {
        if (id != GainParam)
            return false;

        char *end { nullptr };
        const double db { std::strtod(text, &end) };

        if (end == text)
            return false;

        *value = std::clamp(db, MinDb, MaxDb);
        return true;
    },
    .flush = [](const clap_plugin_t *plugin, const clap_input_events_t *in, const clap_output_events_t *out) {
        Gain *self { Self(plugin) };

        for (uint32_t i = 0; i < in->size(in); i++)
            self->handleEvent(in->get(in, i));

        self->sendEdits(out);
    }
};

const clap_plugin_state_t State {
    .save = [](const clap_plugin_t *plugin, const clap_ostream_t *stream) {
        char text[64];
        const int size { std::snprintf(text, sizeof(text), "audiobox-gain 1\n%.6f\n", Self(plugin)->db.load()) };
        return stream->write(stream, text, uint64_t(size)) == size;
    },
    .load = [](const clap_plugin_t *plugin, const clap_istream_t *stream) {
        char text[64] {};
        uint64_t size { 0 };

        while (size < sizeof(text) - 1)
        {
            const int64_t read { stream->read(stream, text + size, sizeof(text) - 1 - size) };

            if (read < 0)
                return false;

            if (read == 0)
                break;

            size += uint64_t(read);
        }

        double db;

        if (std::sscanf(text, "audiobox-gain 1\n%lf", &db) != 1)
            return false;

        Gain *self { Self(plugin) };
        self->db.store(std::clamp(db, MinDb, MaxDb));
        self->refreshView();
        return true;
    }
};

const clap_plugin_kay_ui_t KayUi {
    .kay_version = CZ_KAY_VERSION,
    .create = [](const clap_plugin_t *plugin, void *parent) {
        Gain *self { Self(plugin) };

        if (!parent || !AKApp::Get())
            return false;

        self->view = std::make_unique<GainView>(*self, static_cast<AKNode*>(parent));
        return true;
    },
    .destroy = [](const clap_plugin_t *plugin) { Self(plugin)->view.reset(); },
    .get_size = [](const clap_plugin_t *, uint32_t *width, uint32_t *height) {
        *width = 300;
        *height = 190;
        return true;
    },
    .can_resize = [](const clap_plugin_t *) { return true; }
};

/* ------------------------------------------- Plug-in ------------------------------------------- */

const char *const Features[] { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY, CLAP_PLUGIN_FEATURE_STEREO, nullptr };

const clap_plugin_descriptor_t Descriptor {
    .clap_version = CLAP_VERSION_INIT,
    .id = "org.cuarzo.audiobox.gain",
    .name = "Gain",
    .vendor = "Cuarzo Software",
    .url = "https://github.com/CuarzoSoftware/AudioBox",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "A stereo gain, with a user interface made with Kay",
    .features = Features
};

clap_process_status Process(const clap_plugin_t *plugin, const clap_process_t *process)
{
    Gain *self { Self(plugin) };
    const uint32_t frames { process->frames_count };

    if (process->audio_inputs_count < 1 || process->audio_outputs_count < 1)
        return CLAP_PROCESS_ERROR;

    const clap_audio_buffer_t &in { process->audio_inputs[0] };
    const clap_audio_buffer_t &out { process->audio_outputs[0] };

    if (!in.data32 || !out.data32 || in.channel_count < 1 || out.channel_count < 1)
        return CLAP_PROCESS_ERROR;

    // Events are applied where they happen in the block: the audio before one uses the gain before it
    const clap_input_events_t *events { process->in_events };
    const uint32_t eventCount { events->size(events) };
    uint32_t nextEvent { 0 };
    float peak[2] {};

    for (uint32_t frame = 0; frame < frames;)
    {
        while (nextEvent < eventCount)
        {
            const clap_event_header_t *e { events->get(events, nextEvent) };

            if (e->time > frame)
                break;

            self->handleEvent(e);
            nextEvent++;
        }

        uint32_t until { frames };

        if (nextEvent < eventCount)
            until = std::min(frames, events->get(events, nextEvent)->time);

        // Glides to the new gain in a few milliseconds: jumps would click
        const double target { DbToGain(self->db.load(std::memory_order_relaxed)) };

        for (; frame < until; frame++)
        {
            self->gain = target + (self->gain - target) * self->smoothing;

            for (uint32_t ch = 0; ch < out.channel_count && ch < 2; ch++)
            {
                const float x { in.data32[std::min(ch, in.channel_count - 1)][frame] };
                const float y { float(x * self->gain) };
                out.data32[ch][frame] = y;
                peak[ch] = std::max(peak[ch], std::abs(y));
            }
        }
    }

    // Fast enough for every block: the view takes the peaks it hasn't seen
    for (int ch = 0; ch < 2; ch++)
    {
        float old { self->peak[ch].load(std::memory_order_relaxed) };
        while (peak[ch] > old && !self->peak[ch].compare_exchange_weak(old, peak[ch], std::memory_order_relaxed)) {}
    }

    self->sendEdits(process->out_events);
    return CLAP_PROCESS_CONTINUE;
}

const clap_plugin_t *Create(const clap_host_t *host)
{
    auto *self { new Gain };
    self->host = host;
    self->plugin.desc = &Descriptor;
    self->plugin.plugin_data = self;

    self->plugin.init = [](const clap_plugin_t *plugin) {
        Gain *self { Self(plugin) };
        self->hostParams = static_cast<const clap_host_params_t*>(self->host->get_extension(self->host, CLAP_EXT_PARAMS));
        return true;
    };

    self->plugin.destroy = [](const clap_plugin_t *plugin) {
        Gain *self { Self(plugin) };
        self->view.reset();
        delete self;
    };

    self->plugin.activate = [](const clap_plugin_t *plugin, double sampleRate, uint32_t, uint32_t) {
        Gain *self { Self(plugin) };
        self->sampleRate = sampleRate;
        self->smoothing = std::exp(-1.0 / (0.005 * sampleRate)); // 5 ms
        self->gain = DbToGain(self->db.load());
        return true;
    };

    self->plugin.deactivate = [](const clap_plugin_t *) {};
    self->plugin.start_processing = [](const clap_plugin_t *) { return true; };
    self->plugin.stop_processing = [](const clap_plugin_t *) {};
    self->plugin.reset = [](const clap_plugin_t *plugin) { Self(plugin)->gain = DbToGain(Self(plugin)->db.load()); };
    self->plugin.process = Process;

    self->plugin.get_extension = [](const clap_plugin_t *, const char *id) -> const void* {
        if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &AudioPorts;
        if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &Params;
        if (!std::strcmp(id, CLAP_EXT_STATE)) return &State;
        if (!std::strcmp(id, CLAP_EXT_KAY_UI)) return &KayUi;
        return nullptr;
    };

    self->plugin.on_main_thread = [](const clap_plugin_t *plugin) {
        Gain *self { Self(plugin) };

        if (self->hostChanged.exchange(false))
            self->refreshView();
    };

    return &self->plugin;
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
        return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &Factory;
    }
};
