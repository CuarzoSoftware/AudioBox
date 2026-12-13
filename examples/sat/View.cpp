/*
 * AudioBox Sat: the user interface, made with Kay (one node drawn with Skia), laid out like FabFilter
 * Saturn 2:
 *
 * [ the display: spectrum, the bands side by side (level buttons), crossovers (slope buttons), +    ]
 * [ Band 2 ⏻  STYLE ▾   DRIVE   FEEDBACK  FREQ   DYNAMICS   BASS MID TREBLE PRES   LEVEL   MIX      ]
 * [ LFO 1 ⇄          LFO 2 ⇄          Follower 1 ⇄          Follower 2 ⇄                           ]
 * [ High Quality ▾  Stereo ▾  Unrestricted Feedback  Analyzer        Mix  In  Out  Bypass           ]
 *
 * The display: click a band to show its controls, drag its level button (Alt: its drive), the wheel
 * over a band for its level, drag a crossover, click its slope, hover the top edge and click + to
 * split a band, S and M solo and mute it. Knobs: drag (Shift for fine steps), the wheel, double click
 * for the default; the rings around Drive and Level are their left/right (or mid/side) balance.
 *
 * Modulation: drag a source's handle (⇄) onto a knob, a level button or a crossover. Its amount is
 * the colored arc around the target: Alt-drag the knob (or drag the arc) to change it, right click
 * the target to invert or remove it.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Plugin.h"
#include "../common/Ui.h"

#include <CZ/AK/AKApp.h>
#include <CZ/AK/AKScene.h>
#include <CZ/AK/Events/AKBakeEvent.h>
#include <CZ/AK/Nodes/AKBakeable.h>
#include <CZ/Core/CZCore.h>
#include <CZ/Core/CZMouseSettings.h>
#include <CZ/Core/CZTime.h>
#include <CZ/Core/CZTimer.h>
#include <CZ/Core/Events/CZKeyboardKeyEvent.h>
#include <CZ/Core/Events/CZPointerButtonEvent.h>
#include <CZ/Core/Events/CZPointerLeaveEvent.h>
#include <CZ/Core/Events/CZPointerMoveEvent.h>
#include <CZ/Core/Events/CZPointerScrollEvent.h>
#include <CZ/Ream/RPass.h>
#include <CZ/Ream/RSurface.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkPathBuilder.h>
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/effects/SkGradientShader.h>
#include <pffft/pffft.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <array>
#include <tuple>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

using namespace CZ;

namespace Sat
{

using namespace AB;

namespace
{

constexpr double Pi { 3.14159265358979323846 };

/* Colors */
constexpr SkColor Top { 0xFF22252B }, Bottom { 0xFF141619 };
constexpr SkColor DisplayTop { 0xFF1B1E24 }, DisplayBottom { 0xFF0F1114 };
constexpr SkColor Grid { 0x10FFFFFF }, GridLabel { 0xFF5C626C };
constexpr SkColor TextBright { 0xFFE4E6EA }, TextDim { 0xFF8A8F98 }, TextFaint { 0xFF5A5F68 };
constexpr SkColor Panel { 0xFF1C1F24 }, PanelBorder { 0x1CFFFFFF }, Button { 0xFF2C3037 }, ButtonHover { 0xFF393E46 };
constexpr SkColor BarColor { 0xFF15171A }, Off { 0xFFFF5A5A };
constexpr SkColor BandColors[MaxBands] { 0xFFFF8A3D, 0xFFFFC53D, 0xFF7BD88F, 0xFF4CC3FF, 0xFFA88BFF, 0xFFFF6FAE };
constexpr SkColor SourceColors[Sources] { 0xFF5EE0B5, 0xFF5B9DFF, 0xFFFFA94D, 0xFFFF6B9A };

constexpr float BarHeight { 30.f }, PanelHeight { 152.f }, ModHeight { 126.f }, FreqStrip { 18.f }, TopStrip { 22.f };
constexpr double DisplayDb { 24.0 }, AnalyzerDb { 90.0 };

enum Id { IdStyle, IdRemove, IdShape0, IdShape1, IdOversampling, IdChannel, IdAnalyzer };

struct Control
{
    enum Kind { Knob, Ring, Toggle, Button, BarButton, BarValue, Handle };
    Kind kind;
    int param { -1 };
    int id { -1 };
    SkRect rect {};
    SkPoint center {};
    float radius { 0.f };
    std::string name;
    bool bipolar { false }, enabled { true }, on { false }, menu { false };
    SkColor color { 0xFFFFFFFF };

    bool hit(SkPoint p) const noexcept
    {
        const float d { SkPoint::Distance(p, center) };

        switch (kind)
        {
        case Knob: return d <= radius + 1.f;
        case Ring: return d > radius + 1.f && d <= radius + 9.f;
        case Handle: return d <= radius + 3.f;
        default: return rect.contains(p.x(), p.y());
        }
    }

    bool value() const noexcept { return kind == Knob || kind == Ring || kind == BarValue; }
};

double GainDb(float gain) noexcept { return gain > 1e-10f ? 20.0 * std::log10(double(gain)) : -200.0; }

}

/* --------------------------------------------- Canvas -------------------------------------------- */

class Canvas final : public AKBakeable, public View
{
public:
    enum Changes { CHRedraw = AKBakeable::CHLast, CHLast };

    Canvas(Plugin &plugin, AKNode *parent) noexcept;
    ~Canvas() override;

    void refresh() noexcept override { redraw(); }

protected:
    void bakeEvent(const AKBakeEvent &e) override;
    void pointerMoveEvent(const CZPointerMoveEvent &e) override;
    void pointerButtonEvent(const CZPointerButtonEvent &e) override;
    void pointerScrollEvent(const CZPointerScrollEvent &e) override;
    void pointerLeaveEvent(const CZPointerLeaveEvent &e) override;
    void keyboardKeyEvent(const CZKeyboardKeyEvent &e) override;

private:
    enum class Drag { None, Control, Amount, Level, Split, Connect };

    void redraw() noexcept { addChange(CHRedraw); }
    SkPoint pointer() const noexcept;
    void tick() noexcept;
    void analyze(double dt) noexcept;
    double get(int param) const noexcept { return m_plugin.params.get(param); }
    int count() const noexcept { return m_plugin.params.bandCount(); }
    int selected() const noexcept { return std::clamp(m_plugin.view.selected, 0, count() - 1); }

    /* Geometry */
    void arrange() noexcept;
    SkRect display() const noexcept { return SkRect::MakeLTRB(0.f, 0.f, m_w, m_h - BarHeight - ModHeight - PanelHeight); }
    SkRect plot() const noexcept;
    float x(double freq) const noexcept;
    double freqAt(float x) const noexcept;
    float levelY(double db) const noexcept;
    double levelDbAt(float y) const noexcept;
    double splitHz(int j) const noexcept { return FreqFromNorm(get(Param::Split0 + j)); }
    float bandLeft(int b) const noexcept { return b == 0 ? plot().left() : x(splitHz(b - 1)); }
    float bandRight(int b) const noexcept { return b == count() - 1 ? plot().right() : x(splitHz(b)); }
    SkPoint levelButton(int b) const noexcept;
    SkRect slopeButton(int j) const noexcept;
    SkRect soloButton(int b) const noexcept;
    SkRect muteButton(int b) const noexcept;
    int bandAt(float px) const noexcept;
    int splitAt(SkPoint p) const noexcept;
    int levelButtonAt(SkPoint p) const noexcept;
    bool plusAt(SkPoint p) const noexcept;

    /* Drawing */
    void draw(SkCanvas &c);
    void drawDisplay(SkCanvas &c);
    void drawPanel(SkCanvas &c);
    void drawModulation(SkCanvas &c);
    void drawControl(SkCanvas &c, const Control &control, bool hot);
    void drawModRings(SkCanvas &c, int param, SkPoint center, float radius);

    /* Editing */
    int controlAt(SkPoint p) const noexcept;
    void press(const Control &control, SkPoint p);
    void action(int id, SkRect anchor);
    void openMenu(std::vector<Menu::Item> items, SkRect anchor, std::function<void(int)> pick);
    void copyBand(int from, int to) noexcept;
    void resetBand(int band) noexcept;
    void splitBand(double hz) noexcept;
    void removeBand(int band) noexcept;
    void retarget(const std::function<int(int)> &map) noexcept; ///< Moves the slots' targets (-1: removes the slot)
    int slotFor(int source, int target) const noexcept;
    std::vector<int> slotsOf(int target) const noexcept;
    void connect(int source, int target) noexcept;
    int dropTarget(SkPoint p) const noexcept;
    void modulationMenu(int target, SkPoint at);

    Plugin &m_plugin;
    CZTimer m_timer;
    float m_w { 0.f }, m_h { 0.f };
    std::vector<Control> m_controls;

    /* Meters and the analyzer */
    float m_in[2] { -200.f, -200.f }, m_out[2] { -200.f, -200.f };
    UInt64 m_lastTick { 0 };
    PFFFT_Setup *m_fft { nullptr };
    int m_fftSize { 0 };
    float *m_fftIn { nullptr }, *m_fftOut { nullptr }, *m_fftWork { nullptr };
    std::vector<float> m_window, m_pre, m_post;
    uint32_t m_lastWritten { 0 };
    static constexpr float Step { 2.f };

    /* Interaction */
    int m_hover { -1 }, m_hoverBand { -1 }, m_hoverSource { -1 };
    Drag m_drag { Drag::None };
    int m_dragParam { -1 }, m_dragSlot { -1 }, m_dragSource { -1 }, m_dragIndex { -1 };
    SkPoint m_dragFrom {};
    double m_dragNorm { 0.0 };
    bool m_dragDrive { false };
    UInt64 m_lastPress { 0 };
    Menu m_menu;
};

std::unique_ptr<View> View::Make(Plugin &plugin, void *parent)
{
    return std::make_unique<Canvas>(plugin, static_cast<AKNode*>(parent));
}

Canvas::Canvas(Plugin &plugin, AKNode *parent) noexcept :
    AKBakeable(nullptr),
    m_plugin(plugin),
    m_timer([this](CZTimer *timer) { tick(); timer->start(33); })
{
    layout().setFlex(1.f);
    layout().setMinHeight(520.f);
    setKeyboardFocusable(true);
    m_timer.start(33);
    setParent(parent);
}

Canvas::~Canvas()
{
    if (m_fft)
        pffft_destroy_setup(m_fft);

    for (float *p : { m_fftIn, m_fftOut, m_fftWork })
        if (p)
            pffft_aligned_free(p);
}

SkPoint Canvas::pointer() const noexcept
{
    const SkPoint p { AKApp::Get()->pointer().pos() };
    return { p.x() - SkIntToScalar(worldRect().x()), p.y() - SkIntToScalar(worldRect().y()) };
}

void Canvas::tick() noexcept
{
    Engine &engine { m_plugin.engine };
    const UInt64 now { CZTime::Ms() };
    const double dt { m_lastTick ? std::min(double(now - m_lastTick) / 1000.0, 0.2) : 0.033 };
    m_lastTick = now;

    for (int c = 0; c < 2; c++)
    {
        const float in { float(GainDb(engine.inPeak[c].exchange(0.f, std::memory_order_relaxed))) };
        const float out { float(GainDb(engine.outPeak[c].exchange(0.f, std::memory_order_relaxed))) };
        m_in[c] = std::max(in, m_in[c] - float(24.0 * dt));
        m_out[c] = std::max(out, m_out[c] - float(24.0 * dt));
    }

    analyze(dt);
    redraw();
}

void Canvas::analyze(double dt) noexcept
{
    const Engine &engine { m_plugin.engine };
    const SkRect r { plot() };
    const int columns { int(r.width() / Step) + 2 };

    if (columns < 2)
        return;

    if (int(m_pre.size()) != columns)
    {
        m_pre.assign(size_t(columns), -200.f);
        m_post.assign(size_t(columns), -200.f);
    }

    if (!m_plugin.view.analyzer)
        return;

    const double rate { engine.sampleRate() };
    const int size { rate > 60000.0 ? 8192 : 4096 };

    if (size != m_fftSize)
    {
        if (m_fft)
            pffft_destroy_setup(m_fft);

        for (float *p : { m_fftIn, m_fftOut, m_fftWork })
            if (p)
                pffft_aligned_free(p);

        m_fftSize = size;
        m_fft = pffft_new_setup(size, PFFFT_REAL);
        m_fftIn = static_cast<float*>(pffft_aligned_malloc(size_t(size) * sizeof(float)));
        m_fftOut = static_cast<float*>(pffft_aligned_malloc(size_t(size) * sizeof(float)));
        m_fftWork = static_cast<float*>(pffft_aligned_malloc(size_t(size) * sizeof(float)));
        m_window.resize(size_t(size));

        for (int i = 0; i < size; i++)
            m_window[size_t(i)] = float(0.5 - 0.5 * std::cos(2.0 * Pi * i / size));
    }

    const uint32_t written { engine.analyzerWritten.load(std::memory_order_acquire) };
    const bool fresh { written != m_lastWritten };
    m_lastWritten = written;
    const double binHz { rate / size }, fall { 36.0 * dt };
    std::vector<float> levels(size_t(columns), -200.f);

    auto spectrum = [&](const float *ring, std::vector<float> &shown) {
        if (fresh)
        {
            for (int i = 0; i < size; i++)
                m_fftIn[i] = ring[(written - uint32_t(size) + uint32_t(i)) & (Engine::AnalyzerSize - 1)] * m_window[size_t(i)];

            pffft_transform_ordered(m_fft, m_fftIn, m_fftOut, m_fftWork, PFFFT_FORWARD);
            const float scale { 4.f / float(size) };
            auto level = [&](int k) {
                const float re { m_fftOut[2 * k] }, im { m_fftOut[2 * k + 1] };
                return (re * re + im * im) * scale * scale;
            };

            for (int i = 0; i < columns; i++)
            {
                const float px { r.left() + float(i) * Step };
                const double lo { freqAt(px - Step * 0.5f) / binHz }, hi { freqAt(px + Step * 0.5f) / binHz };
                const int k0 { std::max(1, int(std::ceil(lo))) }, k1 { std::min(size / 2 - 1, int(std::floor(hi))) };
                float power { 0.f };

                if (k1 >= k0)
                    for (int k = k0; k <= k1; k++)
                        power = std::max(power, level(k));
                else
                {
                    const double at { std::clamp(freqAt(px) / binHz, 1.0, double(size / 2 - 2)) };
                    const int k { int(at) };
                    const float t { float(at - k) };
                    power = level(k) * (1.f - t) + level(k + 1) * t;
                }

                // 4.5 dB/oct tilt: a mix reads flat
                levels[size_t(i)] = 10.f * std::log10(std::max(power, 1e-20f)) + float(4.5 * std::log2(freqAt(px) / 1000.0));
            }
        }

        for (int i = 0; i < columns; i++)
        {
            const float target { fresh ? levels[size_t(i)] : -200.f };
            float &value { shown[size_t(i)] };
            value = target > value ? target : std::max(target, value - float(fall));
        }
    };

    spectrum(engine.preRing, m_pre);
    spectrum(engine.postRing, m_post);
}

/* -------------------------------------------- Geometry ------------------------------------------- */

SkRect Canvas::plot() const noexcept
{
    const SkRect d { display() };
    return SkRect::MakeLTRB(10.f, 6.f, d.right() - 40.f, d.bottom() - FreqStrip);
}

float Canvas::x(double freq) const noexcept
{
    const SkRect r { plot() };
    return r.left() + float(std::log(freq / MinFreq) / std::log(MaxFreq / MinFreq)) * r.width();
}

double Canvas::freqAt(float px) const noexcept
{
    const SkRect r { plot() };
    return MinFreq * std::pow(MaxFreq / MinFreq, double((px - r.left()) / r.width()));
}

float Canvas::levelY(double db) const noexcept
{
    const SkRect r { plot() };
    const float top { r.top() + TopStrip + 8.f }, bottom { r.bottom() - 14.f };
    return top + float(std::clamp((DisplayDb - db) / (2.0 * DisplayDb), 0.0, 1.0)) * (bottom - top);
}

double Canvas::levelDbAt(float py) const noexcept
{
    const SkRect r { plot() };
    const float top { r.top() + TopStrip + 8.f }, bottom { r.bottom() - 14.f };
    return DisplayDb - 2.0 * DisplayDb * double((py - top) / (bottom - top));
}

SkPoint Canvas::levelButton(int b) const noexcept
{
    const double level { get(Param::Of(b, Param::Level)) };
    return { (bandLeft(b) + bandRight(b)) * 0.5f, levelY(level) };
}

SkRect Canvas::slopeButton(int j) const noexcept
{
    const SkRect r { plot() };
    const float cx { x(splitHz(j)) };
    return SkRect::MakeXYWH(cx - 15.f, r.bottom() - 30.f, 30.f, 16.f);
}

SkRect Canvas::soloButton(int b) const noexcept
{
    return SkRect::MakeXYWH(bandLeft(b) + 5.f, plot().top() + TopStrip + 2.f, 16.f, 16.f);
}

SkRect Canvas::muteButton(int b) const noexcept
{
    return SkRect::MakeXYWH(bandLeft(b) + 24.f, plot().top() + TopStrip + 2.f, 16.f, 16.f);
}

int Canvas::bandAt(float px) const noexcept
{
    for (int b = 0; b < count(); b++)
        if (px >= bandLeft(b) && px < bandRight(b))
            return b;

    return px < plot().left() ? 0 : count() - 1;
}

int Canvas::splitAt(SkPoint p) const noexcept
{
    const SkRect r { plot() };

    if (p.y() < r.top() + TopStrip || p.y() > r.bottom())
        return -1;

    for (int j = 0; j < count() - 1; j++)
        if (std::abs(p.x() - x(splitHz(j))) <= 4.f)
            return j;

    return -1;
}

int Canvas::levelButtonAt(SkPoint p) const noexcept
{
    for (int b = 0; b < count(); b++)
        if (SkPoint::Distance(p, levelButton(b)) <= 10.f)
            return b;

    return -1;
}

bool Canvas::plusAt(SkPoint p) const noexcept
{
    const SkRect r { plot() };
    return count() < MaxBands && p.y() >= r.top() && p.y() < r.top() + TopStrip && p.x() > r.left() + 12.f && p.x() < r.right() - 12.f;
}

void Canvas::arrange() noexcept
{
    m_controls.clear();

    if (m_w <= 0.f)
        return;

    const int b { selected() };
    const SkColor color { BandColors[b] };
    const Style style { Style(int(get(Param::Of(b, Param::Style)))) };

    auto knob = [&](int param, const char *name, float cx, float cy, float radius, bool bipolar, SkColor c, bool enabled = true) {
        Control k { Control::Knob, param };
        k.center = { cx, cy };
        k.radius = radius;
        k.rect = SkRect::MakeLTRB(cx - radius, cy - radius, cx + radius, cy + radius);
        k.name = name;
        k.bipolar = bipolar;
        k.color = c;
        k.enabled = enabled;
        m_controls.push_back(k);
    };

    auto ring = [&](int param, float cx, float cy, float radius) {
        Control k { Control::Ring, param };
        k.center = { cx, cy };
        k.radius = radius;
        k.bipolar = true;
        m_controls.push_back(k);
    };

    auto toggle = [&](int param, const std::string &name, SkRect rect, bool on, SkColor c) {
        Control t { Control::Toggle, param };
        t.rect = rect;
        t.name = name;
        t.on = on;
        t.color = c;
        m_controls.push_back(t);
    };

    auto button = [&](int id, const std::string &name, SkRect rect, bool menu = true) {
        Control t { Control::Button, -1, id };
        t.rect = rect;
        t.name = name;
        t.menu = menu;
        m_controls.push_back(t);
    };

    /* The band's controls */
    {
        const float top { display().bottom() };
        enum Col { CStyle, CDrive, CFeedback, CDynamics, CTone, CLevel, CMix, CCount };
        const float widths[CCount] { 200.f, 104.f, 128.f, 84.f, 188.f, 104.f, 80.f };
        float total { 0.f };

        for (float w : widths)
            total += w;

        const float f { std::min(1.f, (m_w - 20.f) / total) };
        const float gap { std::max(0.f, (m_w - 20.f - total) / float(CCount + 1)) };
        float x0[CCount], cw[CCount], at { 10.f + gap };

        for (int i = 0; i < CCount; i++)
        {
            cw[i] = widths[i] * f;
            x0[i] = at;
            at += cw[i] + gap;
        }

        auto mid = [&](int col) { return x0[col] + cw[col] * 0.5f; };
        const float cy { top + 76.f };

        toggle(Param::Of(b, Param::Enabled), "", SkRect::MakeXYWH(x0[CStyle], top + 10.f, 22.f, 22.f), get(Param::Of(b, Param::Enabled)) > 0.5, color);

        if (count() > 1)
            button(IdRemove, "Remove", SkRect::MakeXYWH(x0[CStyle] + cw[CStyle] - 62.f, top + 10.f, 62.f, 22.f), false);

        button(IdStyle, StyleName(style), SkRect::MakeXYWH(x0[CStyle], top + 40.f, cw[CStyle], 28.f));

        ring(Param::Of(b, Param::DrivePan), mid(CDrive), cy, 31.f);
        knob(Param::Of(b, Param::Drive), "DRIVE", mid(CDrive), cy, 31.f, false, color);

        knob(Param::Of(b, Param::Feedback), "FEEDBACK", x0[CFeedback] + cw[CFeedback] * 0.3f, cy, 22.f, false, color);
        knob(Param::Of(b, Param::FeedbackFreq), "FREQ", x0[CFeedback] + cw[CFeedback] * 0.78f, cy, 18.f, false, color, get(Param::Of(b, Param::Feedback)) > 0.001);

        knob(Param::Of(b, Param::Dynamics), "DYNAMICS", mid(CDynamics), cy, 24.f, true, color);

        static const char *const tones[4] { "BASS", "MID", "TREBLE", "PRES" };
        static const int toneParams[4] { Param::Bass, Param::MidTone, Param::Treble, Param::Presence };

        for (int t = 0; t < 4; t++)
            knob(Param::Of(b, toneParams[t]), tones[t], x0[CTone] + cw[CTone] * (0.125f + 0.25f * float(t)), cy + 4.f, 16.f, true, color);

        ring(Param::Of(b, Param::LevelPan), mid(CLevel), cy, 31.f);
        knob(Param::Of(b, Param::Level), "LEVEL", mid(CLevel), cy, 31.f, false, color);
        knob(Param::Of(b, Param::BandMix), "MIX", mid(CMix), cy, 24.f, false, color);
    }

    /* The modulation sources */
    {
        const float top { display().bottom() + PanelHeight }, pw { (m_w - 20.f - 3.f * 8.f) / 4.f };

        for (int s = 0; s < Sources; s++)
        {
            const float L { 10.f + float(s) * (pw + 8.f) }, T { top + 6.f };
            const SkColor c { SourceColors[s] };
            Control handle { Control::Handle, -1, s };
            handle.center = { L + pw - 18.f, T + 15.f };
            handle.radius = 9.f;
            handle.color = c;
            m_controls.push_back(handle);

            if (SourceIsLfo(s))
            {
                const bool sync { get(Param::OfSource(s, Param::C)) > 0.5 };
                const float k1 { std::min(L + 140.f, L + pw - 90.f) };

                if (sync)
                    knob(Param::OfSource(s, Param::D), "DIV", k1, T + 52.f, 16.f, false, c);
                else
                    knob(Param::OfSource(s, Param::B), "RATE", k1, T + 52.f, 16.f, false, c);

                knob(Param::OfSource(s, Param::E), "PHASE", k1 + 52.f, T + 52.f, 16.f, false, c);
                button(s == 0 ? IdShape0 : IdShape1, ShapeName(Shape(int(get(Param::OfSource(s, Param::A))))), SkRect::MakeXYWH(L + 8.f, T + 88.f, 104.f, 22.f));
                toggle(Param::OfSource(s, Param::C), "Sync", SkRect::MakeXYWH(k1 - 18.f, T + 88.f, 70.f, 22.f), sync, c);
            }
            else
            {
                const float k1 { L + 54.f };
                knob(Param::OfSource(s, Param::A), "ATTACK", k1, T + 52.f, 16.f, false, c);
                knob(Param::OfSource(s, Param::B), "RELEASE", k1 + 50.f, T + 52.f, 16.f, false, c);
                knob(Param::OfSource(s, Param::C), "GAIN", k1 + 100.f, T + 52.f, 16.f, true, c);
                toggle(Param::OfSource(s, Param::D), get(Param::OfSource(s, Param::D)) > 0.5 ? "Transient" : "Envelope",
                       SkRect::MakeXYWH(L + 32.f, T + 88.f, 92.f, 22.f), false, c);
            }
        }
    }

    /* The bar */
    {
        const SkFont font { Font(11.5f) };
        const float top { m_h - BarHeight + 4.f }, height { BarHeight - 8.f };
        auto width = [&](const Control &c) {
            const std::string text { c.kind == Control::BarValue ? c.name + " " + ValueText(c.param, get(c.param)) : c.name };
            return TextWidth(text, font) + (c.menu ? 32.f : 20.f) + (c.param == Param::Bypass ? 14.f : 0.f);
        };
        auto add = [&](Control c, float &edge, bool fromRight) {
            const float w { width(c) };
            c.rect = SkRect::MakeXYWH(fromRight ? edge - w : edge, top, w, height);
            edge = fromRight ? edge - w - 4.f : edge + w + 4.f;
            m_controls.push_back(c);
        };
        auto bar = [](int id, int param, const std::string &name, bool on, bool menu) {
            Control c { Control::BarButton, param, id };
            c.name = name;
            c.on = on;
            c.menu = menu;
            return c;
        };

        float left { 8.f };
        add(bar(IdOversampling, -1, std::string("High Quality: ") + EQ::OversamplingName(int(get(Param::Oversampling))), false, true), left, false);
        add(bar(IdChannel, -1, get(Param::ChannelMode) > 0.5 ? "Mid/Side" : "Stereo", false, true), left, false);
        add(bar(-1, Param::Unrestricted, "Unrestricted Feedback", get(Param::Unrestricted) > 0.5, false), left, false);
        add(bar(IdAnalyzer, -1, "Analyzer", m_plugin.view.analyzer, false), left, false);

        float right { m_w - 8.f };
        add(bar(-1, Param::Bypass, "Bypass", get(Param::Bypass) > 0.5, false), right, true);

        for (const auto &[param, name] : { std::pair { Param::OutputGain, "Out" }, std::pair { Param::InputGain, "In" }, std::pair { Param::Mix, "Mix" } })
        {
            Control c { Control::BarValue, param };
            c.name = name;
            add(c, right, true);
        }
    }
}

/* --------------------------------------------- Drawing ------------------------------------------- */

void Canvas::bakeEvent(const AKBakeEvent &e)
{
    if (e.damage.isEmpty() && !e.changes.test(CHRedraw))
        return;

    const SkIRect full { SkIRect::MakeSize(worldRect().size()) };

    if (full.isEmpty())
        return;

    m_w = float(full.width());
    m_h = float(full.height());

    auto pass { e.surface->beginPass() };
    SkCanvas *c { pass->getCanvas() };
    c->save();
    c->clipIRect(full);
    draw(*c);
    c->restore();
    e.damage.op(full, SkRegion::kUnion_Op);
}

void Canvas::draw(SkCanvas &c)
{
    arrange();

    SkPaint bg;
    const SkPoint pts[2] { { 0.f, 0.f }, { 0.f, m_h } };
    const SkColor colors[2] { Top, Bottom };
    bg.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
    c.drawRect(SkRect::MakeWH(m_w, m_h), bg);

    drawDisplay(c);
    drawPanel(c);
    drawModulation(c);

    // The bar
    SkPaint p;
    p.setColor(BarColor);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h - BarHeight + 1.f), p);

    for (size_t i = 0; i < m_controls.size(); i++)
    {
        const Control &control { m_controls[i] };
        const bool hot { int(i) == m_hover || (m_drag == Drag::Control && control.param == m_dragParam && m_dragParam >= 0) };
        drawControl(c, control, hot);
    }

    // The latency, after the bar's left buttons
    float leftEnd { 0.f };

    for (const Control &control : m_controls)
        if (control.kind == Control::BarButton && control.id == IdAnalyzer)
            leftEnd = control.rect.right();

    if (const int latency { m_plugin.engine.latency() }; latency > 0)
        Text(c, Format("Latency %.2f ms", 1000.0 * latency / m_plugin.engine.sampleRate()), leftEnd + 10.f, m_h - BarHeight * 0.5f + 4.f, Font(10.5f), TextFaint);

    // A connection being made: a line from the source to the pointer, the targets lit
    if (m_drag == Drag::Connect)
    {
        const SkColor color { SourceColors[m_dragSource] };
        SkPaint line;
        line.setAntiAlias(true);
        line.setStyle(SkPaint::kStroke_Style);
        line.setStrokeWidth(2.f);
        line.setColor(color);

        for (const Control &control : m_controls)
            if (control.kind == Control::Knob && control.param >= 0 && Modulatable(control.param))
                c.drawCircle(control.center, control.radius + 4.f, line);

        const SkPoint from { m_dragFrom }, to { pointer() };
        c.drawLine(from, to, line);
        line.setStyle(SkPaint::kFill_Style);
        c.drawCircle(to, 4.f, line);

        if (const int target { dropTarget(to) }; target >= 0)
            Text(c, std::string(SourceName(m_dragSource)) + " to " + Info(target).name, to.x() + 10.f, to.y() - 8.f, Font(11.f, true), color);
    }

    m_menu.draw(c, BandColors[selected()]);
}

void Canvas::drawDisplay(SkCanvas &c)
{
    const SkRect d { display() }, r { plot() };
    const int n { count() }, sel { selected() };
    SkPaint p;
    p.setAntiAlias(true);

    {
        const SkPoint pts[2] { { 0.f, d.top() }, { 0.f, d.bottom() } };
        const SkColor colors[2] { DisplayTop, DisplayBottom };
        p.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawRect(d, p);
        p.setShader(nullptr);
    }

    // Frequencies and the level scale
    const SkFont small { Font(10.f) };

    for (const double f : { 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0 })
    {
        p.setColor(Grid);
        c.drawRect(SkRect::MakeLTRB(x(f), r.top() + TopStrip, x(f) + 1.f, r.bottom()), p);
        Text(c, f >= 1000.0 ? Format("%.0fk", f / 1000.0) : Format("%.0f", f), x(f), d.bottom() - 5.f, small, GridLabel, 0);
    }

    for (const double db : { -18.0, -12.0, -6.0, 0.0, 6.0, 12.0, 18.0 })
    {
        p.setColor(db == 0.0 ? 0x1EFFFFFF : Grid);
        c.drawRect(SkRect::MakeLTRB(r.left(), levelY(db), r.right(), levelY(db) + 1.f), p);
        Text(c, Format("%+.0f", db), r.right() + 4.f, levelY(db) + 3.5f, small, GridLabel);
    }

    // The analyzer: the input faint, the output filled
    if (m_plugin.view.analyzer && !m_post.empty())
    {
        auto path = [&](const std::vector<float> &levels) {
            SkPathBuilder b;
            b.moveTo(r.left(), r.bottom());

            for (size_t i = 0; i < levels.size(); i++)
            {
                const float px { std::min(r.left() + float(i) * Step, r.right()) };
                const float py { std::clamp(r.top() + TopStrip + float(-levels[i] / AnalyzerDb) * (r.height() - TopStrip), r.top() + TopStrip, r.bottom()) };
                b.lineTo(px, py);
            }

            b.lineTo(r.right(), r.bottom());
            b.close();
            return b.detach();
        };

        p.setColor(0x22808A9C);
        c.drawPath(path(m_pre), p);
        const SkPoint pts[2] { { 0.f, r.top() }, { 0.f, r.bottom() } };
        const SkColor colors[2] { 0x40C8D2E0, 0x08C8D2E0 };
        p.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        const SkPath post { path(m_post) };
        c.drawPath(post, p);
        p.setShader(nullptr);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.f);
        p.setColor(0x60C8D2E0);
        c.drawPath(post, p);
        p.setStyle(SkPaint::kFill_Style);
    }

    // The bands: their areas, names, level buttons
    bool anySolo { false };

    for (int b = 0; b < n; b++)
        anySolo |= get(Param::Of(b, Param::Solo)) > 0.5;

    for (int b = 0; b < n; b++)
    {
        const float L { bandLeft(b) }, R { bandRight(b) };
        const SkColor color { BandColors[b] };
        const bool enabled { get(Param::Of(b, Param::Enabled)) > 0.5 };
        const bool heard { get(Param::Of(b, Param::Mute)) < 0.5 && (!anySolo || get(Param::Of(b, Param::Solo)) > 0.5) };
        const bool isSel { b == sel }, hovered { b == m_hoverBand };

        // Its area: tinted, more when it's selected; its drive as a glow from the bottom
        const SkPoint pts[2] { { 0.f, r.top() + TopStrip }, { 0.f, r.bottom() } };
        const float drive { float(get(Param::Of(b, Param::Drive))) };
        const SkColor colors[2] { Alpha(color, isSel ? 0.10f : hovered ? 0.06f : 0.03f), Alpha(color, (isSel ? 0.16f : 0.08f) + 0.18f * drive) };
        p.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawRect(SkRect::MakeLTRB(L, r.top() + TopStrip, R, r.bottom()), p);
        p.setShader(nullptr);

        if (isSel)
        {
            p.setColor(Alpha(color, 0.8f));
            c.drawRect(SkRect::MakeLTRB(L + 1.f, r.top() + TopStrip, R - 1.f, r.top() + TopStrip + 2.f), p);
        }

        // Its style (when it fits)
        const std::string name { StyleName(Style(int(get(Param::Of(b, Param::Style))))) };
        const SkFont label { Font(10.5f, true) };

        if (TextWidth(name, label) < R - L - 12.f)
            Text(c, name, (L + R) * 0.5f, r.bottom() - 36.f, label, !enabled || !heard ? TextFaint : Alpha(color, isSel ? 1.f : 0.75f), 0);

        // Solo and mute: shown on hover or when on (several bands only)
        if (n > 1)
        {
            const bool solo { get(Param::Of(b, Param::Solo)) > 0.5 }, mute { get(Param::Of(b, Param::Mute)) > 0.5 };

            if (hovered || solo || mute)
            {
                for (const auto &[rect, text, on, onColor] : { std::tuple { soloButton(b), "S", solo, 0xFFFFD43B }, std::tuple { muteButton(b), "M", mute, 0xFFFF6B6B } })
                {
                    p.setColor(on ? SkColor(onColor) : 0xC0262A31);
                    c.drawRRect(SkRRect::MakeRectXY(rect, 3.f, 3.f), p);
                    Text(c, text, rect.centerX(), rect.centerY() + 3.5f, Font(9.5f, true), on ? 0xFF111111 : TextDim, 0);
                }
            }
        }

        // The level: a line across the band and its button (where modulation has it, a ghost)
        const SkPoint at { levelButton(b) };
        p.setColor(Alpha(color, enabled && heard ? 0.55f : 0.2f));
        c.drawRect(SkRect::MakeLTRB(L + 2.f, at.y() - 0.5f, R - 2.f, at.y() + 0.5f), p);

        const float modulated { m_plugin.engine.modNorm[Param::Of(b, Param::Level)].load(std::memory_order_relaxed) };

        if (modulated >= 0.f)
        {
            const float my { levelY(Value(Param::Of(b, Param::Level), modulated)) };
            p.setColor(Alpha(color, 0.35f));
            c.drawCircle(at.x(), my, 6.f, p);
        }

        p.setColor(0xFF15171B);
        c.drawCircle(at, isSel ? 9.f : 8.f, p);
        p.setColor(enabled && heard ? color : Alpha(color, 0.4f));
        c.drawCircle(at, isSel ? 7.f : 6.f, p);

        if (isSel)
        {
            p.setColor(0xFF15171B);
            c.drawCircle(at, 2.5f, p);
        }

        if (hovered || isSel)
            Text(c, ValueText(Param::Of(b, Param::Level), get(Param::Of(b, Param::Level))), at.x(), at.y() - 13.f, Font(10.f), TextBright, 0);
    }

    // The crossovers: lines, their slope buttons, where modulation has them
    for (int j = 0; j < n - 1; j++)
    {
        const float cx { x(splitHz(j)) };
        p.setColor(m_drag == Drag::Split && m_dragIndex == j ? 0xC0FFFFFF : 0x50FFFFFF);
        c.drawRect(SkRect::MakeLTRB(cx - 0.5f, r.top() + TopStrip, cx + 0.5f, r.bottom()), p);

        const float modulated { m_plugin.engine.modNorm[Param::Split0 + j].load(std::memory_order_relaxed) };

        if (modulated >= 0.f)
        {
            const float mx { x(FreqFromNorm(modulated)) };
            p.setColor(0x30FFFFFF);
            c.drawRect(SkRect::MakeLTRB(mx - 1.f, r.top() + TopStrip, mx + 1.f, r.bottom()), p);
        }

        const SkRect s { slopeButton(j) };
        p.setColor(0xF0262A31);
        c.drawRRect(SkRRect::MakeRectXY(s, 8.f, 8.f), p);
        Text(c, Format("%.0f", SplitSlopes[std::clamp(int(get(Param::Slope0 + j)), 0, SlopeCount - 1)]), s.centerX(), s.centerY() + 3.5f, Font(9.5f, true), TextBright, 0);

        if (m_drag == Drag::Split && m_dragIndex == j)
            Text(c, FreqLabel(splitHz(j)), cx, r.top() + TopStrip + 14.f, Font(10.5f, true), TextBright, 0);
    }

    // + at the top edge: splits the band under it there
    const SkPoint ptr { pointer() };

    if (m_drag == Drag::None && !m_menu.isOpen() && plusAt(ptr) && d.contains(ptr.x(), ptr.y()))
    {
        const SkColor color { BandColors[std::min(bandAt(ptr.x()) + 1, MaxBands - 1)] };
        p.setColor(Alpha(color, 0.25f));
        c.drawRect(SkRect::MakeLTRB(ptr.x() - 0.5f, r.top() + TopStrip, ptr.x() + 0.5f, r.bottom()), p);
        p.setColor(0xFF2C3037);
        c.drawCircle(ptr.x(), r.top() + 11.f, 9.f, p);
        p.setColor(TextBright);
        c.drawRect(SkRect::MakeXYWH(ptr.x() - 4.f, r.top() + 10.f, 8.f, 2.f), p);
        c.drawRect(SkRect::MakeXYWH(ptr.x() - 1.f, r.top() + 7.f, 2.f, 8.f), p);
        Text(c, FreqLabel(freqAt(ptr.x())), ptr.x() + 14.f, r.top() + 15.f, Font(10.f), TextDim);
    }
    else if (n < MaxBands)
        Text(c, "Click + at the top to add a band", r.left() + 4.f, r.top() + 15.f, Font(10.f), Alpha(TextFaint, 0.7f));

    // Meters at the right edge: in and out
    const float mx { d.right() - 26.f };
    auto meterY = [&](double db) { return r.top() + TopStrip + float(std::clamp(-db / 60.0, 0.0, 1.0)) * (r.height() - TopStrip); };
    (void)mx;

    for (int ch = 0; ch < 2; ch++)
    {
        const float lx { d.right() - 8.f - float(2 - ch) * 4.f };
        p.setColor(0xFF0B0C0F);
        c.drawRect(SkRect::MakeLTRB(lx, r.top() + TopStrip, lx + 3.f, r.bottom()), p);
        p.setColor(m_out[ch] > -0.1f ? Off : 0xFFC9CED6);
        c.drawRect(SkRect::MakeLTRB(lx, meterY(m_out[ch]), lx + 3.f, r.bottom()), p);
    }
}

void Canvas::drawPanel(SkCanvas &c)
{
    const float top { display().bottom() };
    const int b { selected() };
    const SkColor color { BandColors[b] };

    // Band N, its style's family, a picture of its curve
    for (const Control &control : m_controls)
    {
        if (control.kind == Control::Toggle && control.param == Param::Of(b, Param::Enabled))
        {
            Text(c, Format("BAND %.0f", b + 1), control.rect.right() + 8.f, top + 25.f, Font(11.f, true), color);
            Text(c, FamilyName(StyleFamily(Style(int(get(Param::Of(b, Param::Style)))))), control.rect.right() + 68.f, top + 25.f, Font(10.f), TextFaint);
        }

        if (control.kind == Control::Button && control.id == IdStyle)
        {
            const SkRect box { SkRect::MakeLTRB(control.rect.left(), control.rect.bottom() + 8.f, control.rect.right(), top + PanelHeight - 10.f) };
            SkPaint p;
            p.setAntiAlias(true);
            p.setColor(0xFF121418);
            c.drawRRect(SkRRect::MakeRectXY(box, 5.f, 5.f), p);
            p.setColor(Grid);
            c.drawRect(SkRect::MakeLTRB(box.left(), box.centerY(), box.right(), box.centerY() + 1.f), p);
            c.drawRect(SkRect::MakeLTRB(box.centerX(), box.top(), box.centerX() + 1.f, box.bottom()), p);

            // Its transfer curve at this drive, for an input from -6 dBFS to +6 dBFS, scaled to fit
            const Style style { Style(int(get(Param::Of(b, Param::Style)))) };
            const double drive { get(Param::Of(b, Param::Drive)) };
            SkPathBuilder curve;
            const int steps { int(box.width() / 2.f) };
            double peak { 1e-9 };

            for (int i = 0; i <= steps; i++)
                peak = std::max(peak, std::abs(Engine::Curve(style, drive, -0.5 + double(i) / steps)));

            p.setColor(0x14FFFFFF);
            c.drawLine(box.left() + 4.f, box.bottom() - 4.f, box.right() - 4.f, box.top() + 4.f, p);

            for (int i = 0; i <= steps; i++)
            {
                const double in { -1.0 + 2.0 * i / steps };
                const double out { std::clamp(Engine::Curve(style, drive, in * 0.5) / peak, -1.0, 1.0) };
                const float px { box.left() + 4.f + float(i) / float(steps) * (box.width() - 8.f) };
                const float py { box.centerY() - float(out) * (box.height() * 0.5f - 4.f) };

                if (i == 0)
                    curve.moveTo(px, py);
                else
                    curve.lineTo(px, py);
            }

            p.setStyle(SkPaint::kStroke_Style);
            p.setStrokeWidth(1.6f);
            p.setColor(color);
            c.save();
            c.clipRect(box);
            c.drawPath(curve.detach(), p);
            c.restore();
        }
    }

    SkPaint line;
    line.setColor(0x12FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, top + PanelHeight - 1.f, m_w, top + PanelHeight), line);
}

void Canvas::drawModulation(SkCanvas &c)
{
    const float top { display().bottom() + PanelHeight }, pw { (m_w - 20.f - 3.f * 8.f) / 4.f };
    SkPaint p;
    p.setAntiAlias(true);

    for (int s = 0; s < Sources; s++)
    {
        const float L { 10.f + float(s) * (pw + 8.f) }, T { top + 6.f };
        const SkRect box { SkRect::MakeXYWH(L, T, pw, ModHeight - 12.f) };
        const SkColor color { SourceColors[s] };
        const float value { m_plugin.engine.sourceNow[s].load(std::memory_order_relaxed) };

        p.setColor(Panel);
        c.drawRRect(SkRRect::MakeRectXY(box, 8.f, 8.f), p);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.f);
        p.setColor(s == m_hoverSource ? Alpha(color, 0.5f) : PanelBorder);
        c.drawRRect(SkRRect::MakeRectXY(box, 8.f, 8.f), p);
        p.setStyle(SkPaint::kFill_Style);

        p.setColor(color);
        c.drawCircle(L + 13.f, T + 15.f, 4.f, p);
        Text(c, SourceName(s), L + 23.f, T + 19.f, Font(11.f, true), TextBright);

        int links { 0 };

        for (int slot = 0; slot < Slots; slot++)
            links += int(get(Param::OfSlot(slot, Param::SlotSource))) == s + 1 && get(Param::OfSlot(slot, Param::SlotTarget)) > 0.5;

        if (links)
            Text(c, Format(links == 1 ? "%.0f target" : "%.0f targets", links), L + pw - 34.f, T + 19.f, Font(9.5f), TextDim, 1);

        if (SourceIsLfo(s))
        {
            // Its shape over one cycle, a dot where it is
            const SkRect wave { SkRect::MakeXYWH(L + 8.f, T + 28.f, 104.f, 54.f) };
            p.setColor(0xFF121418);
            c.drawRRect(SkRRect::MakeRectXY(wave, 4.f, 4.f), p);
            const Shape shape { Shape(int(get(Param::OfSource(s, Param::A)))) };
            SkPathBuilder path;

            for (int i = 0; i <= 52; i++)
            {
                const double t { i / 52.0 };
                double v;

                switch (shape)
                {
                case Shape::Triangle: v = t < 0.5 ? 4.0 * t - 1.0 : 3.0 - 4.0 * t; break;
                case Shape::SawUp: v = 2.0 * t - 1.0; break;
                case Shape::SawDown: v = 1.0 - 2.0 * t; break;
                case Shape::Square: v = t < 0.5 ? 1.0 : -1.0; break;
                case Shape::Random: v = std::array<double, 4> { 0.6, -0.4, 0.9, -0.8 }[size_t(std::min(3, int(t * 4.0)))]; break;
                case Shape::SmoothRandom: v = 0.7 * std::sin(2.0 * Pi * t) * std::cos(5.0 * t); break;
                default: v = std::sin(2.0 * Pi * t); break;
                }

                const float px { wave.left() + 4.f + float(t) * (wave.width() - 8.f) }, py { wave.centerY() - float(v) * (wave.height() * 0.5f - 6.f) };

                if (i == 0)
                    path.moveTo(px, py);
                else
                    path.lineTo(px, py);
            }

            p.setStyle(SkPaint::kStroke_Style);
            p.setStrokeWidth(1.5f);
            p.setColor(Alpha(color, 0.8f));
            c.drawPath(path.detach(), p);
            p.setStyle(SkPaint::kFill_Style);
            p.setColor(SK_ColorWHITE);
            c.drawCircle(wave.right() - 10.f, wave.centerY() - value * (wave.height() * 0.5f - 6.f), 3.f, p);
        }
        else
        {
            // Its output, a bar
            const SkRect meter { SkRect::MakeXYWH(L + 10.f, T + 30.f, 10.f, 80.f) };
            p.setColor(0xFF0B0C0F);
            c.drawRRect(SkRRect::MakeRectXY(meter, 3.f, 3.f), p);
            p.setColor(color);
            c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(meter.left(), meter.bottom() - meter.height() * std::clamp(value, 0.f, 1.f), meter.right(), meter.bottom()), 3.f, 3.f), p);
        }
    }
}

void Canvas::drawModRings(SkCanvas &c, int param, SkPoint center, float radius)
{
    const std::vector<int> slots { slotsOf(param) };

    if (slots.empty())
        return;

    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeCap(SkPaint::kRound_Cap);
    p.setStrokeWidth(2.5f);
    const float base { float(Norm(param, get(param))) };
    float r { radius + 12.f };

    for (int slot : slots)
    {
        const int source { int(get(Param::OfSlot(slot, Param::SlotSource))) - 1 };
        const double amount { get(Param::OfSlot(slot, Param::SlotAmount)) };
        const SkColor color { SourceColors[std::clamp(source, 0, Sources - 1)] };
        const SkRect arc { SkRect::MakeLTRB(center.x() - r, center.y() - r, center.x() + r, center.y() + r) };

        // LFOs swing both ways around the value, followers only towards the amount
        const float a { SourceIsLfo(source) ? std::clamp(base - float(std::abs(amount)), 0.f, 1.f) : base };
        const float b { std::clamp(base + float(amount), 0.f, 1.f) };
        p.setColor(Alpha(color, 0.85f));
        c.drawArc(arc, 135.f + 270.f * std::min(a, b), std::max(270.f * std::abs(b - a), 0.5f), false, p);
        r += 4.f;
    }

    // Where the modulation has it now
    const float now { m_plugin.engine.modNorm[param].load(std::memory_order_relaxed) };

    if (now >= 0.f)
    {
        const float angle { SkDegreesToRadians(135.f + 270.f * now) };
        const SkVector dir { std::cos(angle), std::sin(angle) };
        p.setStyle(SkPaint::kFill_Style);
        p.setColor(SK_ColorWHITE);
        c.drawCircle(center + dir * (radius + 12.f), 2.5f, p);
    }
}

void Canvas::drawControl(SkCanvas &c, const Control &control, bool hot)
{
    SkPaint p;
    p.setAntiAlias(true);
    const SkFont font { Font(11.f) }, small { Font(9.f, true) };
    const double value { control.param >= 0 ? get(control.param) : 0.0 };

    switch (control.kind)
    {
    case Control::Knob:
    {
        const SkPoint at { control.center };
        const float r { control.radius };
        DrawKnob(c, at, r, Norm(control.param, value), control.bipolar, control.color, control.enabled, hot);
        drawModRings(c, control.param, at, r);
        Text(c, control.name, at.x(), at.y() - r - (slotsOf(control.param).empty() ? 8.f : 16.f), small, control.enabled ? TextDim : TextFaint, 0);
        Text(c, ValueText(control.param, value), at.x(), at.y() + r + (r < 20.f ? 13.f : 16.f), r < 20.f ? Font(10.f) : font,
             control.enabled ? (hot ? TextBright : 0xFFC4C8CF) : TextFaint, 0);
        break;
    }
    case Control::Ring:
    {
        // A balance: from the top, left (or mid) to the left, right (or side) to the right
        const SkPoint at { control.center };
        const float r { control.radius + 5.f };
        const SkRect arc { SkRect::MakeLTRB(at.x() - r, at.y() - r, at.x() + r, at.y() + r) };
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(hot ? 3.5f : 2.5f);
        p.setStrokeCap(SkPaint::kRound_Cap);
        p.setColor(0xFF24272D);
        c.drawArc(arc, 150.f, 240.f, false, p);

        if (std::abs(value) > 0.005)
        {
            p.setColor(0xFFDDE2EA);
            c.drawArc(arc, 270.f, float(value) * 120.f, false, p);
        }

        if (hot)
            Text(c, ValueText(control.param, value), at.x(), at.y() + control.radius + 30.f, Font(10.f), TextBright, 0);

        break;
    }
    case Control::Toggle:
    {
        const SkRect r { control.rect };

        if (control.name.empty())
        {
            // A power button
            p.setColor(hot ? ButtonHover : Button);
            c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
            DrawIcon(c, Icon::Power, r.centerX(), r.centerY(), 5.f, control.on ? control.color : Off);
            break;
        }

        p.setColor(control.on ? Alpha(control.color, 0.22f) : hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        Text(c, control.name, r.centerX(), r.centerY() + 4.f, font, control.on ? control.color : TextBright, 0);
        break;
    }
    case Control::Button:
    {
        const SkRect r { control.rect };
        p.setColor(hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 6.f, 6.f), p);

        if (control.menu)
        {
            Text(c, control.name, r.left() + 10.f, r.centerY() + 4.5f, control.id == IdStyle ? Font(13.5f, true) : font, TextBright);
            DrawIcon(c, Icon::Down, r.right() - 12.f, r.centerY(), 3.f, TextDim);
        }
        else
            Text(c, control.name, r.centerX(), r.centerY() + 4.f, font, hot ? TextBright : TextDim, 0);

        break;
    }
    case Control::Handle:
    {
        // A source's drag handle: two arrows in a circle
        const SkPoint at { control.center };
        p.setColor(hot || (m_drag == Drag::Connect && m_dragSource == control.id) ? Alpha(control.color, 0.35f) : 0xFF2A2E35);
        c.drawCircle(at, control.radius + 2.f, p);
        DrawIcon(c, Icon::Left, at.x() - 3.f, at.y(), 3.f, control.color);
        DrawIcon(c, Icon::Right, at.x() + 3.f, at.y(), 3.f, control.color);
        break;
    }
    case Control::BarButton:
    case Control::BarValue:
    {
        const SkRect r { control.rect };
        const bool bypass { control.param == Param::Bypass };
        const SkColor accent { BandColors[selected()] };
        p.setColor(control.on ? Alpha(bypass ? Off : accent, 0.22f) : hot ? ButtonHover : 0x00000000);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        const std::string text { control.kind == Control::BarValue ? control.name + " " + ValueText(control.param, value) : control.name };
        const SkColor color { control.on ? (bypass ? 0xFFFF7A7A : accent) : TextBright };

        if (bypass)
        {
            DrawIcon(c, Icon::Power, r.left() + 14.f, r.centerY(), 4.f, color);
            Text(c, text, r.centerX() + 7.f, r.centerY() + 4.f, Font(11.5f), color, 0);
        }
        else
            Text(c, text, r.centerX() - (control.menu ? 6.f : 0.f), r.centerY() + 4.f, Font(11.5f), color, 0);

        if (control.menu)
            DrawIcon(c, Icon::Down, r.right() - 12.f, r.centerY(), 3.f, TextDim);

        break;
    }
    }
}

/* --------------------------------------------- Editing ------------------------------------------- */

int Canvas::controlAt(SkPoint p) const noexcept
{
    for (size_t i = 0; i < m_controls.size(); i++)
        if (m_controls[i].hit(p))
            return int(i);

    return -1;
}

void Canvas::openMenu(std::vector<Menu::Item> items, SkRect anchor, std::function<void(int)> pick)
{
    const bool above { anchor.bottom() > m_h * 0.6f };
    m_menu.open(std::move(items), above ? SkPoint { anchor.left(), anchor.top() } : SkPoint { anchor.left(), anchor.bottom() }, above, m_w, m_h, std::move(pick));
    redraw();
}

std::vector<int> Canvas::slotsOf(int target) const noexcept
{
    std::vector<int> slots;

    for (int s = 0; s < Slots; s++)
        if (int(get(Param::OfSlot(s, Param::SlotTarget))) == target + 1 && get(Param::OfSlot(s, Param::SlotSource)) > 0.5)
            slots.push_back(s);

    return slots;
}

int Canvas::slotFor(int source, int target) const noexcept
{
    for (int s : slotsOf(target))
        if (int(get(Param::OfSlot(s, Param::SlotSource))) == source + 1)
            return s;

    return -1;
}

void Canvas::connect(int source, int target) noexcept
{
    if (target < 0 || !Modulatable(target) || slotFor(source, target) >= 0)
        return;

    for (int s = 0; s < Slots; s++)
        if (get(Param::OfSlot(s, Param::SlotSource)) < 0.5)
        {
            m_plugin.change(Param::OfSlot(s, Param::SlotAmount), SourceIsLfo(source) ? 0.2 : 0.3);
            m_plugin.change(Param::OfSlot(s, Param::SlotTarget), target + 1);
            m_plugin.change(Param::OfSlot(s, Param::SlotSource), source + 1);
            return;
        }
}

int Canvas::dropTarget(SkPoint p) const noexcept
{
    for (const Control &control : m_controls)
        if ((control.kind == Control::Knob || control.kind == Control::Ring || control.kind == Control::BarValue) && control.hit(p)
            && control.param >= 0 && Modulatable(control.param))
            return control.param;

    if (const int b { levelButtonAt(p) }; b >= 0)
        return Param::Of(b, Param::Level);

    if (const int j { splitAt(p) }; j >= 0)
        return Param::Split0 + j;

    return -1;
}

void Canvas::modulationMenu(int target, SkPoint at)
{
    const std::vector<int> slots { slotsOf(target) };

    if (slots.empty())
        return;

    std::vector<Menu::Item> items { Menu::Header(std::string("Modulation of ") + Info(target).name) };

    for (int s : slots)
    {
        const int source { int(get(Param::OfSlot(s, Param::SlotSource))) - 1 };
        const std::string name { std::string(SourceName(source)) + Format("  %+.0f%%", get(Param::OfSlot(s, Param::SlotAmount)) * 100.0) };
        items.push_back(Menu::Separator());
        items.push_back(Menu::Header(name));
        items.push_back(Menu::Entry("Invert", s * 4));
        items.push_back(Menu::Entry("Remove", s * 4 + 1));
    }

    m_menu.open(std::move(items), at, false, m_w, m_h, [this](int id) {
        const int s { id / 4 };

        if (id % 4 == 0)
            m_plugin.change(Param::OfSlot(s, Param::SlotAmount), -get(Param::OfSlot(s, Param::SlotAmount)));
        else
        {
            m_plugin.change(Param::OfSlot(s, Param::SlotSource), 0);
            m_plugin.change(Param::OfSlot(s, Param::SlotTarget), 0);
            m_plugin.change(Param::OfSlot(s, Param::SlotAmount), 0);
        }
    });

    redraw();
}

void Canvas::copyBand(int from, int to) noexcept
{
    for (int k = 0; k < Param::BandParams; k++)
        m_plugin.change(Param::Of(to, k), get(Param::Of(from, k)));
}

void Canvas::resetBand(int band) noexcept
{
    for (int k = 0; k < Param::BandParams; k++)
        m_plugin.change(Param::Of(band, k), Info(Param::Of(band, k)).def);
}

void Canvas::retarget(const std::function<int(int)> &map) noexcept
{
    for (int s = 0; s < Slots; s++)
    {
        const int target { int(get(Param::OfSlot(s, Param::SlotTarget))) - 1 };

        if (target < 0 || get(Param::OfSlot(s, Param::SlotSource)) < 0.5)
            continue;

        const int moved { map(target) };

        if (moved == target)
            continue;

        if (moved < 0)
        {
            m_plugin.change(Param::OfSlot(s, Param::SlotSource), 0);
            m_plugin.change(Param::OfSlot(s, Param::SlotTarget), 0);
            m_plugin.change(Param::OfSlot(s, Param::SlotAmount), 0);
        }
        else
            m_plugin.change(Param::OfSlot(s, Param::SlotTarget), moved + 1);
    }
}

void Canvas::splitBand(double hz) noexcept
{
    const int n { count() };

    if (n >= MaxBands)
        return;

    const int b { bandAt(x(hz)) };

    // The bands above move up one, the new one starts as a copy of the one split
    for (int k = n - 1; k > b; k--)
        copyBand(k, k + 1);

    copyBand(b, b + 1);

    for (int j = n - 2; j >= b; j--)
    {
        m_plugin.change(Param::Split0 + j + 1, get(Param::Split0 + j));
        m_plugin.change(Param::Slope0 + j + 1, get(Param::Slope0 + j));
    }

    m_plugin.change(Param::Split0 + b, NormFromFreq(hz));
    m_plugin.change(Param::BandCount, n + 1);

    retarget([b](int t) {
        const int band { Param::BandOf(t) };

        if (band > b)
            return t + Param::BandParams;

        if (t >= Param::Split0 && t <= Param::SplitLast && t - Param::Split0 >= b)
            return t + 1;

        return t;
    });

    m_plugin.view.selected = b + 1;
    redraw();
}

void Canvas::removeBand(int b) noexcept
{
    const int n { count() };

    if (n <= 1)
        return;

    // The crossover that goes: the one above it (or, for the top band, the one under it)
    const int gone { b < n - 1 ? b : b - 1 };

    for (int k = b; k < n - 1; k++)
        copyBand(k + 1, k);

    for (int j = gone; j < n - 2; j++)
    {
        m_plugin.change(Param::Split0 + j, get(Param::Split0 + j + 1));
        m_plugin.change(Param::Slope0 + j, get(Param::Slope0 + j + 1));
    }

    retarget([b, gone](int t) {
        const int band { Param::BandOf(t) };

        if (band == b)
            return -1;

        if (band > b)
            return t - Param::BandParams;

        if (t >= Param::Split0 && t <= Param::SplitLast)
        {
            const int j { t - Param::Split0 };
            return j == gone ? -1 : j > gone ? t - 1 : t;
        }

        return t;
    });

    resetBand(n - 1);
    m_plugin.change(Param::BandCount, n - 1);
    m_plugin.view.selected = std::min(b, n - 2);
    redraw();
}

void Canvas::action(int id, SkRect anchor)
{
    const int b { selected() };

    switch (id)
    {
    case IdStyle:
    {
        const Style now { Style(int(get(Param::Of(b, Param::Style)))) };
        std::vector<Menu::Item> items;
        Family family { Family::Count };

        for (int i = 0; i < int(Style::Count); i++)
        {
            const Style s { Style(i) };

            if (StyleFamily(s) != family)
            {
                if (family != Family::Count)
                    items.push_back(Menu::Separator());

                family = StyleFamily(s);
                items.push_back(Menu::Header(FamilyName(family)));
            }

            items.push_back(Menu::Entry(StyleName(s), i, s == now));
        }

        openMenu(std::move(items), anchor, [this, b](int i) { m_plugin.change(Param::Of(b, Param::Style), i); });
        break;
    }
    case IdRemove:
        removeBand(b);
        break;
    case IdShape0:
    case IdShape1:
    {
        const int s { id == IdShape0 ? 0 : 1 };
        std::vector<Menu::Item> items;

        for (int i = 0; i < int(Shape::Count); i++)
            items.push_back(Menu::Entry(ShapeName(Shape(i)), i, int(get(Param::OfSource(s, Param::A))) == i));

        openMenu(std::move(items), anchor, [this, s](int i) { m_plugin.change(Param::OfSource(s, Param::A), i); });
        break;
    }
    case IdOversampling:
    {
        std::vector<Menu::Item> items { Menu::Header("Oversampling") };

        for (int o = 0; o < OversamplingCount; o++)
            items.push_back(Menu::Entry(std::string(EQ::OversamplingName(o)) + Format("  (%.2f ms)", 1000.0 * m_plugin.engine.latency(o) / m_plugin.engine.sampleRate()),
                                        o, int(get(Param::Oversampling)) == o));

        openMenu(std::move(items), anchor, [this](int o) { m_plugin.change(Param::Oversampling, o); });
        break;
    }
    case IdChannel:
        openMenu({ Menu::Entry("Stereo", 0, get(Param::ChannelMode) < 0.5), Menu::Entry("Mid/Side", 1, get(Param::ChannelMode) > 0.5) }, anchor,
                 [this](int i) { m_plugin.change(Param::ChannelMode, i); });
        break;
    case IdAnalyzer:
        m_plugin.view.analyzer = !m_plugin.view.analyzer;
        break;
    }

    redraw();
}

void Canvas::press(const Control &control, SkPoint p)
{
    if (control.kind == Control::Handle)
    {
        m_drag = Drag::Connect;
        m_dragSource = control.id;
        m_dragFrom = control.center;

        if (scene())
            scene()->setPointerGrab(this);

        return;
    }

    if (!control.enabled)
        return;

    if (control.value())
    {
        if (DoubleClick(m_lastPress, CZTime::Ms()))
        {
            m_plugin.change(control.param, Info(control.param).def);
            redraw();
            return;
        }

        // Alt-drag: the amount of the last modulation of it
        if (Alt())
        {
            const std::vector<int> slots { slotsOf(control.param) };

            if (!slots.empty())
            {
                m_drag = Drag::Amount;
                m_dragSlot = slots.back();
                m_dragFrom = p;
                m_dragNorm = get(Param::OfSlot(m_dragSlot, Param::SlotAmount));
                m_plugin.begin(Param::OfSlot(m_dragSlot, Param::SlotAmount));

                if (scene())
                    scene()->setPointerGrab(this);

                return;
            }
        }

        m_drag = Drag::Control;
        m_dragParam = control.param;
        m_dragFrom = p;
        m_dragNorm = Norm(control.param, get(control.param));
        m_plugin.begin(control.param);

        if (scene())
            scene()->setPointerGrab(this);

        return;
    }

    if (control.param >= 0)
        m_plugin.change(control.param, get(control.param) > 0.5 ? 0.0 : 1.0);
    else
        action(control.id, control.rect);

    redraw();
}

/* ---------------------------------------------- Input -------------------------------------------- */

void Canvas::pointerMoveEvent(const CZPointerMoveEvent &e)
{
    AKBakeable::pointerMoveEvent(e);
    arrange();
    const SkPoint p { pointer() };
    const bool fine { Shift() };
    const double scale { fine ? 2000.0 : 200.0 };
    const float d { (p.x() - m_dragFrom.x()) - (p.y() - m_dragFrom.y()) };

    switch (m_drag)
    {
    case Drag::Control:
        m_plugin.set(m_dragParam, Value(m_dragParam, m_dragNorm + double(d) / scale));
        redraw();
        return;
    case Drag::Amount:
        m_plugin.set(Param::OfSlot(m_dragSlot, Param::SlotAmount), std::clamp(m_dragNorm + double(d) / scale, -1.0, 1.0));
        redraw();
        return;
    case Drag::Level:
    {
        const int b { m_dragIndex };

        if (m_dragDrive)
            m_plugin.set(Param::Of(b, Param::Drive), std::clamp(m_dragNorm - double(p.y() - m_dragFrom.y()) / scale, 0.0, 1.0));
        else
        {
            const double db { m_dragNorm + (levelDbAt(p.y()) - levelDbAt(m_dragFrom.y())) * (fine ? 0.1 : 1.0) };
            m_plugin.set(Param::Of(b, Param::Level), std::round(db * 10.0) / 10.0);
        }

        redraw();
        return;
    }
    case Drag::Split:
    {
        // Between its neighbours
        const int j { m_dragIndex };
        const double lo { j > 0 ? get(Param::Split0 + j - 1) + 0.03 : 0.0 }, hi { j < count() - 2 ? get(Param::Split0 + j + 1) - 0.03 : 1.0 };
        const double norm { m_dragNorm + double(p.x() - m_dragFrom.x()) / double(plot().width()) * (fine ? 0.1 : 1.0) };
        m_plugin.set(Param::Split0 + j, std::clamp(norm, lo, hi));
        redraw();
        return;
    }
    case Drag::Connect:
        redraw();
        return;
    default:
        break;
    }

    if (m_menu.isOpen())
    {
        if (m_menu.hover(p))
            redraw();

        return;
    }

    const int hover { controlAt(p) };
    const SkRect r { plot() };
    const int band { r.contains(p.x(), p.y()) ? bandAt(p.x()) : -1 };
    int source { -1 };
    const float top { display().bottom() + PanelHeight }, pw { (m_w - 20.f - 3.f * 8.f) / 4.f };

    if (p.y() > top && p.y() < top + ModHeight)
        source = std::clamp(int((p.x() - 10.f) / (pw + 8.f)), 0, Sources - 1);

    if (hover != m_hover || band != m_hoverBand || source != m_hoverSource)
    {
        m_hover = hover;
        m_hoverBand = band;
        m_hoverSource = source;
    }

    redraw();
}

void Canvas::pointerButtonEvent(const CZPointerButtonEvent &e)
{
    AKBakeable::pointerButtonEvent(e);
    arrange();
    const SkPoint p { pointer() };

    if (!e.pressed)
    {
        if (e.button != BTN_LEFT || m_drag == Drag::None)
            return;

        switch (m_drag)
        {
        case Drag::Control: m_plugin.end(m_dragParam); break;
        case Drag::Amount: m_plugin.end(Param::OfSlot(m_dragSlot, Param::SlotAmount)); break;
        case Drag::Level: m_plugin.end(Param::Of(m_dragIndex, m_dragDrive ? Param::Drive : Param::Level)); break;
        case Drag::Split: m_plugin.end(Param::Split0 + m_dragIndex); break;
        case Drag::Connect: connect(m_dragSource, dropTarget(p)); break;
        default: break;
        }

        m_drag = Drag::None;
        m_dragParam = -1;

        if (scene() && scene()->pointerGrab() == this)
            scene()->setPointerGrab(nullptr);

        redraw();
        return;
    }

    setKeyboardFocus(true);

    if (m_menu.isOpen())
    {
        m_menu.press(p);
        redraw();
        return;
    }

    if (e.button == BTN_RIGHT)
    {
        if (const int target { dropTarget(p) }; target >= 0)
            modulationMenu(target, p);

        return;
    }

    if (e.button != BTN_LEFT)
        return;

    if (const int index { controlAt(p) }; index >= 0)
    {
        press(m_controls[size_t(index)], p);
        return;
    }

    const SkRect d { display() };

    if (!d.contains(p.x(), p.y()))
        return;

    // + : a new band there
    if (plusAt(p))
    {
        splitBand(std::clamp(freqAt(p.x()), MinFreq * 1.5, MaxFreq / 1.5));
        return;
    }

    // Solo and mute
    for (int b = 0; b < count() && count() > 1; b++)
        for (const auto &[rect, kind] : { std::pair { soloButton(b), Param::Solo }, std::pair { muteButton(b), Param::Mute } })
            if (rect.contains(p.x(), p.y()) && (b == m_hoverBand || get(Param::Of(b, kind)) > 0.5))
            {
                const bool on { get(Param::Of(b, kind)) > 0.5 };

                // Ctrl: only this one
                if (Ctrl())
                    for (int o = 0; o < count(); o++)
                        if (o != b && get(Param::Of(o, kind)) > 0.5)
                            m_plugin.change(Param::Of(o, kind), 0);

                m_plugin.change(Param::Of(b, kind), on && !Ctrl() ? 0 : 1);
                redraw();
                return;
            }

    // A crossover's slope
    for (int j = 0; j < count() - 1; j++)
        if (slopeButton(j).contains(p.x(), p.y()))
        {
            std::vector<Menu::Item> items { Menu::Header("Slope") };

            for (int s = 0; s < SlopeCount; s++)
                items.push_back(Menu::Entry(Format("%.0f dB/oct", SplitSlopes[s]), s, int(get(Param::Slope0 + j)) == s));

            openMenu(std::move(items), slopeButton(j), [this, j](int s) { m_plugin.change(Param::Slope0 + j, s); });
            return;
        }

    // A level button: its level (Alt: its drive)
    if (const int b { levelButtonAt(p) }; b >= 0)
    {
        m_plugin.view.selected = b;

        if (DoubleClick(m_lastPress, CZTime::Ms()))
        {
            m_plugin.change(Param::Of(b, Param::Level), 0.0);
            return;
        }

        m_drag = Drag::Level;
        m_dragIndex = b;
        m_dragDrive = Alt();
        m_dragFrom = p;
        m_dragNorm = get(Param::Of(b, m_dragDrive ? Param::Drive : Param::Level));
        m_plugin.begin(Param::Of(b, m_dragDrive ? Param::Drive : Param::Level));

        if (scene())
            scene()->setPointerGrab(this);

        return;
    }

    // A crossover
    if (const int j { splitAt(p) }; j >= 0)
    {
        m_drag = Drag::Split;
        m_dragIndex = j;
        m_dragFrom = p;
        m_dragNorm = get(Param::Split0 + j);
        m_plugin.begin(Param::Split0 + j);

        if (scene())
            scene()->setPointerGrab(this);

        return;
    }

    // A band: its controls
    if (plot().contains(p.x(), p.y()))
    {
        m_plugin.view.selected = bandAt(p.x());
        redraw();
    }
}

void Canvas::pointerScrollEvent(const CZPointerScrollEvent &e)
{
    AKBakeable::pointerScrollEvent(e);

    if (!e.hasY || m_drag != Drag::None || m_menu.isOpen())
        return;

    arrange();
    const SkPoint p { pointer() };
    const double steps { e.axesDiscrete.y() != 0 ? -e.axesDiscrete.y() / 120.0 : -e.axes.y() / 10.0 };
    const bool fine { Shift() };

    if (const int index { controlAt(p) }; index >= 0)
    {
        const Control &control { m_controls[size_t(index)] };

        if (control.value() && control.enabled)
        {
            const std::vector<int> slots { slotsOf(control.param) };

            if (Alt() && !slots.empty())
            {
                const int amount { Param::OfSlot(slots.back(), Param::SlotAmount) };
                m_plugin.change(amount, get(amount) + steps * (fine ? 0.005 : 0.05));
            }
            else
                m_plugin.change(control.param, Value(control.param, Norm(control.param, get(control.param)) + steps * (fine ? 0.002 : 0.02)));
        }

        redraw();
        return;
    }

    // Over a band: its level (Alt: its drive)
    if (plot().contains(p.x(), p.y()))
    {
        const int b { bandAt(p.x()) };

        if (Alt())
            m_plugin.change(Param::Of(b, Param::Drive), get(Param::Of(b, Param::Drive)) + steps * (fine ? 0.002 : 0.02));
        else
            m_plugin.change(Param::Of(b, Param::Level), get(Param::Of(b, Param::Level)) + steps * (fine ? 0.1 : 0.5));

        redraw();
    }
}

void Canvas::pointerLeaveEvent(const CZPointerLeaveEvent &e)
{
    AKBakeable::pointerLeaveEvent(e);
    m_hover = m_hoverBand = m_hoverSource = -1;
    redraw();
}

void Canvas::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    AKBakeable::keyboardKeyEvent(e);

    if (!e.isPressed)
        return;

    if (e.code == KEY_DELETE && count() > 1)
        removeBand(selected());
    else if (e.code == KEY_ESC)
    {
        m_menu.close();
        redraw();
    }
}

}
