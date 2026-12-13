/*
 * AudioBox Delay: the user interface, made with Kay (one node drawn with Skia), laid out like FabFilter
 * Timeless 3:
 *
 * [ the delay display: the tape and its taps (TAPS: edit them)  |  the filter display: up to 6 filters ]
 * [ DRIVE LO-FI DIFFUSE DYNAMICS PITCH | Freeze  ( DELAY )  Sync  | FEEDBACK  Cross Width Mix  WET  ]
 * [ XLFO 1 ⇄ / XLFO 2 ⇄ / EG ⇄ / EF ⇄ / MIDI ⇄ / XY ⇄⇄ |  the selected source's editor                ]
 * [ Left/Right ▾  Auto Mute Self-Osc  Analyzer                         In  Pan  Out  Pan  Bypass         ]
 *
 * The delay display: what was written to each channel (left above, right below) scrolls from the write
 * head (left) to the taps; the main tap and its repeats are the bright lines (drag one: the delay
 * time). With TAPS on: the extra taps as bars (double click: a new one; drag: its time and level,
 * Ctrl: its pan; Alt click: remove it).
 *
 * The filter display: double click to add a filter (at the left edge a high pass, at the right a low
 * pass, at the bottom a notch, elsewhere a bell); drag its dot (Shift: fine, Ctrl: its pan), the wheel
 * for its Q (Ctrl: gain; low and high pass: slope), Alt click switches it off, right click for its menu,
 * Delete removes it.
 *
 * Modulation: drag a source's handle (⇄) onto a knob, a slider, a filter's dot or value, a tap. Its
 * amount is the colored arc: Alt-drag the target (or Alt-wheel) to change it, right click to invert
 * or remove it.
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
#include <cmath>
#include <complex>
#include <functional>
#include <random>
#include <string>
#include <vector>

using namespace CZ;

namespace Delay
{

using namespace AB;

namespace
{

constexpr double Pi { 3.14159265358979323846 };

/* Colors */
constexpr SkColor Top { 0xFF22252B }, Bottom { 0xFF141619 };
constexpr SkColor DisplayTop { 0xFF1A1D23 }, DisplayBottom { 0xFF0E1013 };
constexpr SkColor Grid { 0x10FFFFFF }, GridLabel { 0xFF5C626C };
constexpr SkColor TextBright { 0xFFE4E6EA }, TextDim { 0xFF8A8F98 }, TextFaint { 0xFF5A5F68 };
constexpr SkColor Panel { 0xFF1C1F24 }, PanelBorder { 0x1CFFFFFF }, Button { 0xFF2C3037 }, ButtonHover { 0xFF393E46 };
constexpr SkColor BarColor { 0xFF15171A }, Off { 0xFFFF5A5A };
constexpr SkColor Accent { 0xFFFFB648 };                       // The delay's own color
constexpr SkColor LeftColor { 0xFF5EC8FF }, RightColor { 0xFFFF9F5A };
constexpr SkColor FreezeColor { 0xFF8FD8FF };
constexpr SkColor CurveColor { 0xFFFFD43B };
constexpr SkColor FilterColors[MaxFilters] { 0xFFFFC53D, 0xFF7BD88F, 0xFF4CC3FF, 0xFFA88BFF, 0xFFFF6FAE, 0xFFFF8A3D };
constexpr SkColor SourceColors[Sources] { 0xFF5EE0B5, 0xFF5B9DFF, 0xFFFFA94D, 0xFFFF6B9A, 0xFFB98CFF, 0xFFFFE066, 0xFF66E0FF };

constexpr float BarHeight { 30.f }, ControlHeight { 176.f }, ModHeight { 200.f }, StripHeight { 30.f };
constexpr double AnalyzerDb { 90.0 };
constexpr int History { 160 };

enum Id
{
    IdTaps, IdTapMenu, IdSync, IdRead, IdPingPong, IdTapTempo, IdRouting, IdShape, IdStyle, IdSlope, IdRemoveFilter,
    IdStepsMinus, IdStepsPlus, IdLfoPreset, IdLfoCurve, IdEgTrigger, IdEfTrigger, IdMidiInput, IdMidiCurve, IdChannel, IdAnalyzer,
    IdSource0 = 100
};

struct Control
{
    enum Kind { Knob, Ring, Toggle, Button, BarButton, BarValue, Handle, Slider, Field, Power };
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
        case Slider: return rect.makeOutset(2.f, 6.f).contains(p.x(), p.y());
        default: return rect.contains(p.x(), p.y());
        }
    }

    bool value() const noexcept { return kind == Knob || kind == Ring || kind == BarValue || kind == Slider || kind == Field; }
};

double GainDb(float gain) noexcept { return gain > 1e-10f ? 20.0 * std::log10(double(gain)) : -200.0; }

std::string MsTextShort(double ms)
{
    if (ms >= 1000.0)
        return Format("%.2f s", ms / 1000.0);

    return Format(ms >= 100.0 ? "%.0f ms" : "%.1f ms", ms);
}

/// Which source outputs a panel has (XY: two).
std::vector<int> OutputsOf(int panel)
{
    if (panel == 5)
        return { PadX, PadY };

    return { panel };
}

bool Bipolar(const Params &p, int source) noexcept
{
    switch (source)
    {
    case Lfo1:
    case Lfo2: return true;
    case Eg: return p.get(Param::EgStart + Param::EBipolar) > 0.5;
    case Midi: return MidiInput(int(p.get(Param::MidiStart + Param::MInput))) == MidiInput::PitchBend;
    case PadX:
    case PadY: return p.get(Param::PadStart + Param::PBipolar) > 0.5;
    default: return false;
    }
}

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
    enum class Drag { None, Control, Amount, Connect, Filter, Tap, MainTime, Steps, Pad };

    void redraw() noexcept { addChange(CHRedraw); }
    SkPoint pointer() const noexcept;
    void tick() noexcept;
    void analyze(double dt) noexcept;
    double get(int param) const noexcept { return m_plugin.params.get(param); }
    bool on(int param) const noexcept { return get(param) > 0.5; }
    float sx(float x) const noexcept { return x * m_w / 1000.f; }
    bool synced() const noexcept { return on(Param::Sync); }
    double syncedBase() const noexcept;

    /* Geometry */
    void arrange() noexcept;
    SkRect display() const noexcept { return SkRect::MakeLTRB(0.f, 0.f, m_w, m_h - BarHeight - ControlHeight - ModHeight); }
    float split() const noexcept { return std::round(m_w * 0.44f); }
    SkRect delayRect() const noexcept { return SkRect::MakeLTRB(8.f, 8.f, split() - 4.f, display().bottom() - 4.f); }
    SkRect tapeArea() const noexcept;
    SkRect tapsArea() const noexcept;
    SkRect filterRect() const noexcept { return SkRect::MakeLTRB(split() + 4.f, 8.f, m_w - 8.f, display().bottom() - 4.f); }
    SkRect plot() const noexcept;
    float modTop() const noexcept { return display().bottom() + ControlHeight; }
    SkRect editor() const noexcept { return SkRect::MakeLTRB(184.f, modTop() + 8.f, m_w - 10.f, modTop() + ModHeight - 8.f); }
    SkRect stepsArea() const noexcept;
    SkRect padArea() const noexcept;
    float fx(double hz) const noexcept;
    double freqAt(float x) const noexcept;
    float fy(double db) const noexcept;
    double dbAt(float y) const noexcept;
    double spanSeconds() const noexcept;
    SkPoint dot(int f) const noexcept;
    double dotDb(int f) const noexcept;
    int dotAt(SkPoint p) const noexcept;
    int tapAt(SkPoint p) const noexcept; ///< In tap editing: an extra tap's index, -2 the main one, -1 none
    int mainLineAt(SkPoint p) const noexcept;
    int filterCount() const noexcept;
    int tapCount() const noexcept { return std::clamp(int(get(Param::TapCount)), 0, ExtraTaps); }
    std::complex<double> filterH(int f, int channel, double hz) const noexcept;
    std::complex<double> channelH(int channel, double hz) const noexcept;

    /* Drawing */
    void draw(SkCanvas &c);
    void drawDelay(SkCanvas &c);
    void drawTape(SkCanvas &c);
    void drawTaps(SkCanvas &c);
    void drawFilters(SkCanvas &c);
    void drawControlsBand(SkCanvas &c);
    void drawModulation(SkCanvas &c);
    void drawControl(SkCanvas &c, const Control &control, bool hot);
    void drawModRings(SkCanvas &c, int param, SkPoint center, float radius);
    void drawModBars(SkCanvas &c, int param, SkRect track);

    /* Editing */
    int controlAt(SkPoint p) const noexcept;
    void press(const Control &control, SkPoint p);
    void action(int id, SkRect anchor);
    void openMenu(std::vector<Menu::Item> items, SkRect anchor, std::function<void(int)> pick);
    void retarget(const std::function<int(int)> &map) noexcept;
    std::vector<int> slotsOf(int target) const noexcept;
    int slotFor(int source, int target) const noexcept;
    void connect(int source, int target) noexcept;
    int dropTarget(SkPoint p) const noexcept;
    void modulationMenu(int target, SkPoint at);
    void addFilter(SkPoint p);
    void removeFilter(int f);
    void filterMenu(int f, SkPoint at);
    void addTap(double time, double level);
    void removeTap(int k);
    void tapMenu(SkRect anchor);
    void tapTempo();
    void setDelayFromAge(double seconds, int channel);
    void paintStep(SkPoint p);
    void setPad(SkPoint p);

    Plugin &m_plugin;
    CZTimer m_timer;
    float m_w { 0.f }, m_h { 0.f };
    std::vector<Control> m_controls;

    /* Meters, the analyzer, the sources' history */
    float m_in[2] { -200.f, -200.f }, m_out[2] { -200.f, -200.f };
    UInt64 m_lastTick { 0 };
    PFFFT_Setup *m_fft { nullptr };
    int m_fftSize { 0 };
    float *m_fftIn { nullptr }, *m_fftOut { nullptr }, *m_fftWork { nullptr };
    std::vector<float> m_window, m_wet;
    uint32_t m_lastWritten { 0 };
    float m_history[Sources][History] {};
    int m_historyAt { 0 };
    static constexpr float Step { 2.f };

    /* Interaction */
    int m_hover { -1 }, m_hoverDot { -1 }, m_hoverTap { -1 };
    Drag m_drag { Drag::None };
    int m_dragParam { -1 }, m_dragSlot { -1 }, m_dragSource { -1 }, m_dragIndex { -1 };
    SkPoint m_dragFrom {};
    double m_dragNorm { 0.0 }, m_dragNorm2 { 0.0 }, m_dragSpan { 1.0 };
    bool m_dragPan { false };
    UInt64 m_lastPress { 0 };
    std::vector<UInt64> m_taps;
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
    layout().setMinHeight(560.f);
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

double Canvas::syncedBase() const noexcept
{
    const double tempo { std::max(m_plugin.tempo.load(std::memory_order_relaxed), 1.0) };
    return DivisionBeats[std::clamp(int(get(Param::Division)), 0, DivisionCount - 1)] * 60.0 / tempo;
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

    for (int s = 0; s < Sources; s++)
        m_history[s][m_historyAt] = engine.sourceNow[s].load(std::memory_order_relaxed);

    m_historyAt = (m_historyAt + 1) % History;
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

    if (int(m_wet.size()) != columns)
        m_wet.assign(size_t(columns), -200.f);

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

    if (fresh)
    {
        for (int i = 0; i < size; i++)
            m_fftIn[i] = engine.wetRing[(written - uint32_t(size) + uint32_t(i) + 1) & (Engine::AnalyzerSize - 1)] * m_window[size_t(i)];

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

            levels[size_t(i)] = 10.f * std::log10(std::max(power, 1e-20f)) + float(4.5 * std::log2(freqAt(px) / 1000.0));
        }
    }

    for (int i = 0; i < columns; i++)
    {
        const float target { fresh ? levels[size_t(i)] : -200.f };
        float &value { m_wet[size_t(i)] };
        value = target > value ? target : std::max(target, value - float(fall));
    }
}

/* -------------------------------------------- Geometry ------------------------------------------- */

SkRect Canvas::tapeArea() const noexcept
{
    const SkRect r { delayRect() };
    return SkRect::MakeLTRB(r.left() + 26.f, r.top() + 34.f, r.right() - 12.f, r.bottom() - 22.f);
}

SkRect Canvas::tapsArea() const noexcept
{
    const SkRect r { delayRect() };
    return SkRect::MakeLTRB(r.left() + 24.f, r.top() + 40.f, r.right() - 24.f, r.bottom() - 34.f);
}

SkRect Canvas::plot() const noexcept
{
    const SkRect r { filterRect() };
    return SkRect::MakeLTRB(r.left() + 10.f, r.top() + 30.f, r.right() - 44.f, r.bottom() - StripHeight - 18.f);
}

SkRect Canvas::stepsArea() const noexcept
{
    const SkRect e { editor() };
    return SkRect::MakeXYWH(e.left() + 12.f, e.top() + 30.f, std::min(440.f, e.width() * 0.52f), e.height() - 42.f);
}

SkRect Canvas::padArea() const noexcept
{
    const SkRect e { editor() };
    const float size { e.height() - 40.f };

    if (on(Param::PadStart + Param::PSlider))
        return SkRect::MakeXYWH(e.left() + 12.f + size * 0.5f - 18.f, e.top() + 30.f, 36.f, size);

    return SkRect::MakeXYWH(e.left() + 12.f, e.top() + 30.f, size, size);
}

float Canvas::fx(double hz) const noexcept
{
    const SkRect r { plot() };
    return r.left() + float(std::log(hz / MinFreq) / std::log(MaxFreq / MinFreq)) * r.width();
}

double Canvas::freqAt(float px) const noexcept
{
    const SkRect r { plot() };
    return MinFreq * std::pow(MaxFreq / MinFreq, double((px - r.left()) / r.width()));
}

float Canvas::fy(double db) const noexcept
{
    const SkRect r { plot() };
    return r.top() + float(std::clamp((FilterDb - db) / (2.0 * FilterDb), 0.0, 1.0)) * r.height();
}

double Canvas::dbAt(float py) const noexcept
{
    const SkRect r { plot() };
    return FilterDb - 2.0 * FilterDb * double((py - r.top()) / r.height());
}

double Canvas::spanSeconds() const noexcept
{
    if (m_drag == Drag::MainTime)
        return m_dragSpan;

    const double longest { std::max(m_plugin.engine.delaySeconds(0), m_plugin.engine.delaySeconds(1)) };
    const double repeats { get(Param::Feedback) > 0.02 ? 3.3 : 1.5 };
    return std::clamp(std::max(longest, 0.005) * repeats, 0.05, 19.0);
}

int Canvas::filterCount() const noexcept
{
    int n { 0 };

    for (int f = 0; f < MaxFilters; f++)
        n += on(Param::OfFilter(f, Param::FUsed));

    return n;
}

double Canvas::dotDb(int f) const noexcept
{
    const Shape shape { Shape(int(get(Param::OfFilter(f, Param::FShape)))) };

    if (Resonant(shape))
        return 20.0 * std::log10(get(Param::OfFilter(f, Param::FQ)));

    if (shape == Shape::Notch)
        return 0.0;

    return get(Param::OfFilter(f, Param::FGain));
}

SkPoint Canvas::dot(int f) const noexcept
{
    return { fx(FreqFromNorm(get(Param::OfFilter(f, Param::FFreq)))), fy(dotDb(f)) };
}

int Canvas::dotAt(SkPoint p) const noexcept
{
    // The selected one first (they can overlap)
    const int sel { m_plugin.view.filter };

    if (sel >= 0 && on(Param::OfFilter(sel, Param::FUsed)) && SkPoint::Distance(p, dot(sel)) <= 9.f)
        return sel;

    for (int f = MaxFilters - 1; f >= 0; f--)
        if (on(Param::OfFilter(f, Param::FUsed)) && SkPoint::Distance(p, dot(f)) <= 9.f)
            return f;

    return -1;
}

int Canvas::tapAt(SkPoint p) const noexcept
{
    const SkRect a { tapsArea() };

    if (!a.makeOutset(8.f, 8.f).contains(p.x(), p.y()))
        return -1;

    auto near = [&](double time, double level) {
        const float x { a.left() + float(time) * a.width() }, top { a.bottom() - float(level) * a.height() };
        return std::abs(p.x() - x) <= 7.f && p.y() >= top - 9.f && p.y() <= a.bottom() + 4.f;
    };

    if (near(1.0, get(Param::MainTapLevel)))
        return -2;

    for (int k = tapCount() - 1; k >= 0; k--)
        if (near(get(Param::OfTap(k, Param::TTime)), get(Param::OfTap(k, Param::TLevel))))
            return k;

    return -1;
}

int Canvas::mainLineAt(SkPoint p) const noexcept
{
    const SkRect a { tapeArea() };

    if (m_plugin.view.taps || !a.contains(p.x(), p.y()))
        return -1;

    const double span { spanSeconds() };

    for (int c = 0; c < 2; c++)
    {
        const bool upper { c == 0 };

        if (upper != (p.y() < a.centerY()))
            continue;

        const float x { a.left() + float(m_plugin.engine.delaySeconds(c) / span) * a.width() };

        if (std::abs(p.x() - x) <= 6.f)
            return c;
    }

    return -1;
}

std::complex<double> Canvas::filterH(int f, int channel, double hz) const noexcept
{
    const Shape shape { Shape(int(get(Param::OfFilter(f, Param::FShape)))) };
    const double pan { get(Param::OfFilter(f, Param::FPan)) };
    const double freq { FreqFromNorm(get(Param::OfFilter(f, Param::FFreq))) * (channel < 0 ? 1.0 : std::pow(2.0, channel == 0 ? -pan : pan)) };
    return Engine::ResponseAt(shape, int(get(Param::OfFilter(f, Param::FStyle))), int(get(Param::OfFilter(f, Param::FSlope))), freq,
                              get(Param::OfFilter(f, Param::FQ)), get(Param::OfFilter(f, Param::FGain)), hz, m_plugin.engine.sampleRate());
}

std::complex<double> Canvas::channelH(int channel, double hz) const noexcept
{
    const Routing routing { Routing(int(get(Param::FilterRouting))) };
    std::complex<double> h { routing == Routing::Parallel ? 0.0 : 1.0, 0.0 };
    int active { 0 };

    for (int f = 0; f < MaxFilters; f++)
    {
        if (!on(Param::OfFilter(f, Param::FUsed)) || !on(Param::OfFilter(f, Param::FActive)))
            continue;

        if (routing == Routing::PerChannel && f % 2 != channel)
            continue;

        active++;

        if (routing == Routing::Parallel)
            h += filterH(f, channel, hz);
        else
            h *= filterH(f, channel, hz);
    }

    if (routing == Routing::Parallel && !active)
        return 1.0;

    return h;
}

void Canvas::arrange() noexcept
{
    m_controls.clear();

    if (m_w <= 0.f)
        return;

    const ViewSettings &view { m_plugin.view };

    auto knob = [&](int param, const std::string &name, float cx, float cy, float radius, bool bipolar, SkColor c, bool enabled = true) {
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

    auto toggle = [&](int param, const std::string &name, SkRect rect, bool isOn, SkColor c) {
        Control t { Control::Toggle, param };
        t.rect = rect;
        t.name = name;
        t.on = isOn;
        t.color = c;
        m_controls.push_back(t);
    };

    auto power = [&](int param, SkRect rect, SkColor c) {
        Control t { Control::Power, param };
        t.rect = rect;
        t.on = on(param);
        t.color = c;
        m_controls.push_back(t);
    };

    auto button = [&](int id, const std::string &name, SkRect rect, bool menu = true, bool isOn = false, SkColor c = Accent) {
        Control t { Control::Button, -1, id };
        t.rect = rect;
        t.name = name;
        t.menu = menu;
        t.on = isOn;
        t.color = c;
        m_controls.push_back(t);
    };

    auto slider = [&](int param, const std::string &name, SkRect rect, SkColor c) {
        Control s { Control::Slider, param };
        s.rect = rect;
        s.name = name;
        s.color = c;
        m_controls.push_back(s);
    };

    auto field = [&](int param, const std::string &name, SkRect rect, SkColor c) {
        Control s { Control::Field, param };
        s.rect = rect;
        s.name = name;
        s.color = c;
        m_controls.push_back(s);
    };

    /* The delay display's buttons */
    {
        const SkRect r { delayRect() };
        button(IdTaps, "TAPS", SkRect::MakeXYWH(r.left() + 8.f, r.top() + 7.f, 48.f, 20.f), false, view.taps);

        if (view.taps)
            button(IdTapMenu, "Taps", SkRect::MakeXYWH(r.right() - 76.f, r.top() + 7.f, 68.f, 20.f));
    }

    /* The filter display: routing, the selected filter's strip */
    {
        const SkRect r { filterRect() };
        button(IdRouting, RoutingName(Routing(int(get(Param::FilterRouting)))), SkRect::MakeXYWH(r.left() + 8.f, r.top() + 6.f, 104.f, 20.f));
        const int f { view.filter };

        if (f >= 0 && on(Param::OfFilter(f, Param::FUsed)))
        {
            const SkColor c { FilterColors[f] };
            const Shape shape { Shape(int(get(Param::OfFilter(f, Param::FShape)))) };
            const float y { r.bottom() - StripHeight + 2.f }, h { 22.f };
            float x { r.left() + 8.f };
            power(Param::OfFilter(f, Param::FActive), SkRect::MakeXYWH(x, y, 22.f, h), c);
            x += 26.f;
            button(IdShape, ShapeName(shape), SkRect::MakeXYWH(x, y, 88.f, h));
            x += 92.f;

            if (Resonant(shape))
            {
                button(IdStyle, StyleName(int(get(Param::OfFilter(f, Param::FStyle)))), SkRect::MakeXYWH(x, y, 76.f, h));
                x += 80.f;

                if (shape != Shape::BandPass)
                {
                    button(IdSlope, Format("%.0f dB", Slopes[std::clamp(int(get(Param::OfFilter(f, Param::FSlope))), 0, SlopeCount - 1)]),
                           SkRect::MakeXYWH(x, y, 62.f, h));
                    x += 66.f;
                }
            }

            field(Param::OfFilter(f, Param::FFreq), "FREQ", SkRect::MakeXYWH(x, y, 94.f, h), c);
            x += 98.f;

            if (!Resonant(shape) && shape != Shape::Notch)
            {
                field(Param::OfFilter(f, Param::FGain), "GAIN", SkRect::MakeXYWH(x, y, 84.f, h), c);
                x += 88.f;
            }

            field(Param::OfFilter(f, Param::FQ), "Q", SkRect::MakeXYWH(x, y, 56.f, h), c);
            x += 60.f;
            field(Param::OfFilter(f, Param::FPan), "PAN", SkRect::MakeXYWH(x, y, 72.f, h), c);
            x += 76.f;

            if (x + 22.f <= r.right() - 6.f)
                button(IdRemoveFilter, "", SkRect::MakeXYWH(x, y, 22.f, h), false);
        }
    }

    /* The controls' band */
    {
        const float top { display().bottom() };

        // Effects: a power button, the knob; Pitch's two options under it
        static const char *const names[5] { "DRIVE", "LO-FI", "DIFFUSE", "DYNAMICS", "PITCH" };
        static const int ons[5] { Param::DriveOn, Param::LofiOn, Param::DiffuseOn, Param::DynamicsOn, Param::PitchOn };
        static const int amounts[5] { Param::Drive, Param::Lofi, Param::Diffuse, Param::Dynamics, Param::Pitch };

        for (int e = 0; e < 5; e++)
        {
            const float cx { sx(48.f + 74.f * float(e)) }, cy { top + 82.f };
            const bool isOn { on(ons[e]) };
            const float w { TextWidth(names[e], Font(9.f, true)) };
            power(ons[e], SkRect::MakeXYWH(cx - w * 0.5f - 21.f, cy - 21.f - 22.f, 16.f, 16.f), Accent);
            knob(amounts[e], names[e], cx, cy, 21.f, e >= 3, Accent, isOn);
        }

        {
            const float cx { sx(48.f + 74.f * 4.f) };
            toggle(Param::PitchMirror, "Mirror", SkRect::MakeXYWH(cx - 35.f, top + 136.f, 34.f, 18.f), on(Param::PitchMirror), Accent);
            toggle(Param::PitchInLoop, on(Param::PitchInLoop) ? "In FB" : "Post", SkRect::MakeXYWH(cx + 1.f, top + 136.f, 34.f, 18.f), false, Accent);
        }

        // The delay: Freeze and Ping Pong, the time (or its offset), Sync and the read mode
        {
            const float cx { sx(548.f) }, cy { top + 82.f };
            toggle(Param::Freeze, "Freeze", SkRect::MakeXYWH(sx(398.f), top + 38.f, 86.f, 24.f), on(Param::Freeze), FreezeColor);
            const int ping { int(get(Param::PingPongMode)) };
            button(IdPingPong, ping == 0 ? "Ping Pong" : ping == 1 ? "Ping Pong L" : "Ping Pong R", SkRect::MakeXYWH(sx(398.f), top + 70.f, 86.f, 24.f), true, ping != 0);
            ring(Param::TimePan, cx, cy, 42.f);
            knob(synced() ? Param::Offset : Param::Time, "DELAY", cx, cy, 42.f, false, Accent);
            button(IdTapTempo, "TAP", SkRect::MakeXYWH(cx + 34.f, cy + 46.f, 34.f, 18.f), false, false);
            button(IdSync, synced() ? std::string("Sync ") + DivisionNames[std::clamp(int(get(Param::Division)), 0, DivisionCount - 1)] : "Sync Off",
                   SkRect::MakeXYWH(sx(612.f), top + 38.f, 92.f, 24.f), true, synced());
            button(IdRead, on(Param::Read) ? "Stretch" : "Tape", SkRect::MakeXYWH(sx(612.f), top + 70.f, 92.f, 24.f));
        }

        // Feedback, its pan and polarity; cross feedback, width, mix; the wet level
        {
            const float cx { sx(772.f) }, cy { top + 80.f };
            ring(Param::FeedbackPan, cx, cy, 30.f);
            knob(Param::Feedback, "FEEDBACK", cx, cy, 30.f, false, Accent);
            toggle(Param::InvertL, "Ø L", SkRect::MakeXYWH(cx - 36.f, top + 136.f, 34.f, 18.f), on(Param::InvertL), Accent);
            toggle(Param::InvertR, "Ø R", SkRect::MakeXYWH(cx + 2.f, top + 136.f, 34.f, 18.f), on(Param::InvertR), Accent);

            const float l { sx(826.f) }, w { std::max(70.f, sx(908.f) - sx(826.f)) };
            slider(Param::CrossFeedback, "CROSS", SkRect::MakeXYWH(l, top + 50.f, w, 6.f), Accent);
            slider(Param::Width, "WIDTH", SkRect::MakeXYWH(l, top + 96.f, w, 6.f), Accent);
            slider(Param::Mix, "MIX", SkRect::MakeXYWH(l, top + 142.f, w, 6.f), Accent);

            const float wx { sx(958.f) };
            ring(Param::WetPan, wx, cy + 4.f, 24.f);
            knob(Param::Wet, "WET", wx, cy + 4.f, 24.f, false, Accent);
        }
    }

    /* Modulation: the sources' rows (and their handles), the editor */
    {
        const float top { modTop() + 8.f };

        for (int s = 0; s < SourcePanels; s++)
        {
            const SkRect row { SkRect::MakeXYWH(10.f, top + float(s) * 31.f, 166.f, 28.f) };
            button(IdSource0 + s, "", row, false, view.source == s, SourceColors[OutputsOf(s).front()]);
            const std::vector<int> outputs { OutputsOf(s) };

            for (size_t o = 0; o < outputs.size(); o++)
            {
                Control handle { Control::Handle, -1, outputs[o] };
                handle.center = { row.right() - 14.f - 24.f * float(outputs.size() - 1 - o), row.centerY() };
                handle.radius = 8.f;
                handle.color = SourceColors[outputs[o]];
                m_controls.insert(m_controls.end() - 1, handle);
            }
        }

        const SkRect e { editor() };
        const int s { view.source };
        const SkColor c { SourceColors[OutputsOf(s).front()] };
        const float right { e.right() - 12.f };

        if (s <= 1)
        {
            const SkRect steps { stepsArea() };
            button(IdStepsMinus, "-", SkRect::MakeXYWH(steps.left() + 64.f, e.top() + 6.f, 20.f, 18.f), false);
            button(IdStepsPlus, "+", SkRect::MakeXYWH(steps.left() + 88.f, e.top() + 6.f, 20.f, 18.f), false);
            button(IdLfoPreset, "Shape", SkRect::MakeXYWH(steps.right() - 72.f, e.top() + 6.f, 72.f, 18.f));

            const float k0 { steps.right() + 52.f }, cy { e.top() + 62.f };
            const bool sync { on(Param::OfLfo(s, Param::LSync)) };
            knob(sync ? Param::OfLfo(s, Param::LDivision) : Param::OfLfo(s, Param::LRate), sync ? "NOTE" : "RATE", k0, cy, 20.f, false, c);
            knob(Param::OfLfo(s, Param::LPhase), "PHASE", k0 + 70.f, cy, 20.f, false, c);
            knob(Param::OfLfo(s, Param::LGlide), "GLIDE", k0 + 140.f, cy, 20.f, false, c);
            toggle(Param::OfLfo(s, Param::LSync), "Sync", SkRect::MakeXYWH(k0 - 30.f, e.top() + 126.f, 60.f, 22.f), sync, c);
            toggle(Param::OfLfo(s, Param::LRetrigger), "Retrigger", SkRect::MakeXYWH(k0 + 38.f, e.top() + 126.f, 76.f, 22.f), on(Param::OfLfo(s, Param::LRetrigger)), c);
            button(IdLfoCurve, CurveName(::Delay::Curve(int(get(Param::OfLfo(s, Param::LCurve))))), SkRect::MakeXYWH(k0 + 122.f, e.top() + 126.f, 74.f, 22.f));
            (void)right;
        }
        else if (s == 2)
        {
            const SkRect graph { stepsArea() };
            const float k0 { graph.right() + 44.f }, step { std::min(66.f, (right - k0) / 3.6f) }, cy { e.top() + 48.f };
            using namespace Param;
            knob(EgStart + EDelay, "DELAY", k0, cy, 17.f, false, c);
            knob(EgStart + EAttack, "ATTACK", k0 + step, cy, 17.f, false, c);
            knob(EgStart + EHold, "HOLD", k0 + 2.f * step, cy, 17.f, false, c);
            knob(EgStart + EDecay, "DECAY", k0, cy + 80.f, 17.f, false, c);
            knob(EgStart + ESustain, "SUSTAIN", k0 + step, cy + 80.f, 17.f, false, c);
            knob(EgStart + ERelease, "RELEASE", k0 + 2.f * step, cy + 80.f, 17.f, false, c);
            const bool midi { EgTrigger(int(get(EgStart + ETrigger))) == EgTrigger::Midi };
            knob(EgStart + EThreshold, "THRESH", k0 + 3.f * step, cy, 17.f, false, c, !midi);
            knob(EgStart + ECurve, "CURVE", k0 + 3.f * step, cy + 80.f, 17.f, true, c);
            button(IdEgTrigger, std::string("Trigger: ") + EgTriggerName(EgTrigger(int(get(EgStart + ETrigger)))),
                   SkRect::MakeXYWH(graph.left() + 70.f, e.top() + 6.f, 150.f, 18.f));
            toggle(EgStart + EBipolar, on(EgStart + EBipolar) ? "Bipolar" : "Unipolar", SkRect::MakeXYWH(graph.right() - 78.f, e.top() + 6.f, 78.f, 18.f), false, c);
        }
        else if (s == 3)
        {
            const SkRect graph { stepsArea() };
            const float k0 { graph.right() + 52.f }, cy { e.top() + 62.f };
            using namespace Param;
            knob(EfStart + FfAttack, "ATTACK", k0, cy, 20.f, false, c);
            knob(EfStart + FfRelease, "RELEASE", k0 + 70.f, cy, 20.f, false, c);
            knob(EfStart + FfGain, "GAIN", k0 + 140.f, cy, 20.f, true, c);
            button(IdEfTrigger, on(EfStart + FfTrigger) ? "Trigger: Side Chain" : "Trigger: Input", SkRect::MakeXYWH(k0 - 30.f, e.top() + 126.f, 140.f, 22.f));
            toggle(EfStart + FfTransient, on(EfStart + FfTransient) ? "Transient" : "Envelope", SkRect::MakeXYWH(k0 + 118.f, e.top() + 126.f, 84.f, 22.f), false, c);
        }
        else if (s == 4)
        {
            const SkRect graph { stepsArea() };
            const float k0 { graph.right() + 30.f };
            using namespace Param;
            const MidiInput input { MidiInput(int(get(MidiStart + MInput))) };
            button(IdMidiInput, std::string("Input: ") + MidiInputName(input), SkRect::MakeXYWH(k0, e.top() + 30.f, 170.f, 24.f));
            button(IdMidiCurve, std::string("Curve: ") + MidiCurveName(MidiCurve(int(get(MidiStart + MCurve)))), SkRect::MakeXYWH(k0, e.top() + 62.f, 170.f, 24.f));

            if (input == MidiInput::Controller)
                knob(MidiStart + MController, "CONTROLLER", k0 + 230.f, e.top() + 72.f, 20.f, false, c);
        }
        else
        {
            const SkRect pad { padArea() };
            const float k0 { e.left() + e.height() + 50.f }, cy { e.top() + 62.f };
            using namespace Param;
            const bool slider { on(PadStart + PSlider) };

            if (!slider)
                knob(PadStart + PX, "X", k0, cy, 20.f, false, SourceColors[PadX]);

            knob(PadStart + PY, "Y", slider ? k0 : k0 + 70.f, cy, 20.f, false, SourceColors[PadY]);
            toggle(PadStart + PSlider, slider ? "Slider" : "XY", SkRect::MakeXYWH(k0 - 30.f, e.top() + 126.f, 60.f, 22.f), false, c);
            toggle(PadStart + PBipolar, on(PadStart + PBipolar) ? "Bipolar" : "Unipolar", SkRect::MakeXYWH(k0 + 38.f, e.top() + 126.f, 80.f, 22.f), false, c);
            (void)pad;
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
        auto bar = [](int id, int param, const std::string &name, bool isOn, bool menu) {
            Control c { Control::BarButton, param, id };
            c.name = name;
            c.on = isOn;
            c.menu = menu;
            return c;
        };

        float left { 8.f };
        add(bar(IdChannel, -1, on(Param::ChannelMode) ? "Mid/Side" : "Left/Right", false, true), left, false);
        add(bar(-1, Param::AutoMute, "Auto Mute Self-Osc", on(Param::AutoMute), false), left, false);
        add(bar(IdAnalyzer, -1, "Analyzer", view.analyzer, false), left, false);

        float right { m_w - 8.f };
        add(bar(-1, Param::Bypass, "Bypass", on(Param::Bypass), false), right, true);

        for (const auto &[param, name] : { std::pair { Param::OutputPan, "Out Pan" }, std::pair { Param::OutputGain, "Out" },
                                           std::pair { Param::InputPan, "In Pan" }, std::pair { Param::InputGain, "In" } })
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

    drawDelay(c);
    drawFilters(c);
    drawControlsBand(c);
    drawModulation(c);

    SkPaint p;
    p.setColor(BarColor);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h - BarHeight + 1.f), p);

    // The sources' rows first: their handles go over them (and are hit before them)
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < m_controls.size(); i++)
        {
            const Control &control { m_controls[i] };
            const bool row { control.kind == Control::Button && control.id >= IdSource0 };

            if (row != (pass == 0))
                continue;

            const bool hot { int(i) == m_hover || (m_drag == Drag::Control && control.param == m_dragParam && m_dragParam >= 0) };
            drawControl(c, control, hot);
        }

    // A connection being made: a line from the source to the pointer, the targets lit
    if (m_drag == Drag::Connect)
    {
        const SkColor color { SourceColors[m_dragSource] };
        SkPaint line;
        line.setAntiAlias(true);
        line.setStyle(SkPaint::kStroke_Style);
        line.setStrokeWidth(2.f);
        line.setColor(Alpha(color, 0.6f));

        for (const Control &control : m_controls)
        {
            if (control.param < 0 || !Modulatable(control.param))
                continue;

            if (control.kind == Control::Knob)
                c.drawCircle(control.center, control.radius + 4.f, line);
            else if (control.kind == Control::Slider || control.kind == Control::Field || control.kind == Control::BarValue)
                c.drawRoundRect(control.rect.makeOutset(3.f, 3.f), 4.f, 4.f, line);
        }

        for (int f = 0; f < MaxFilters; f++)
            if (on(Param::OfFilter(f, Param::FUsed)))
                c.drawCircle(dot(f), 11.f, line);

        line.setColor(color);
        const SkPoint from { m_dragFrom }, to { pointer() };
        c.drawLine(from, to, line);
        line.setStyle(SkPaint::kFill_Style);
        c.drawCircle(to, 4.f, line);

        if (const int target { dropTarget(to) }; target >= 0)
            Text(c, std::string(SourceName(m_dragSource)) + " to " + Info(target).name, to.x() + 10.f, to.y() - 8.f, Font(11.f, true), color);
    }

    m_menu.draw(c, Accent);
}

void Canvas::drawDelay(SkCanvas &c)
{
    const SkRect r { delayRect() };
    SkPaint p;
    p.setAntiAlias(true);
    const SkPoint pts[2] { { 0.f, r.top() }, { 0.f, r.bottom() } };
    const SkColor colors[2] { DisplayTop, DisplayBottom };
    p.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
    c.drawRRect(SkRRect::MakeRectXY(r, 8.f, 8.f), p);
    p.setShader(nullptr);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(PanelBorder);
    c.drawRRect(SkRRect::MakeRectXY(r, 8.f, 8.f), p);

    c.save();
    c.clipRRect(SkRRect::MakeRectXY(r, 8.f, 8.f), true);

    if (m_plugin.view.taps)
        drawTaps(c);
    else
        drawTape(c);

    c.restore();
}

void Canvas::drawTape(SkCanvas &c)
{
    const SkRect r { delayRect() }, a { tapeArea() };
    const Engine &engine { m_plugin.engine };
    const double span { spanSeconds() }, rate { engine.sampleRate() };
    const bool ms { on(Param::ChannelMode) };
    SkPaint p;
    p.setAntiAlias(true);
    auto x = [&](double seconds) { return a.left() + float(seconds / span) * a.width(); };

    // The time ruler
    {
        static const double steps[] { 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 5.0 };
        double step { 5.0 };

        for (double s : steps)
            if (span / s <= 7.0)
            {
                step = s;
                break;
            }

        for (double t = step; t < span; t += step)
        {
            p.setColor(Grid);
            c.drawRect(SkRect::MakeLTRB(x(t), a.top(), x(t) + 1.f, a.bottom()), p);
            Text(c, t >= 1.0 - 1e-9 ? Format("%g s", std::round(t * 100.0) / 100.0) : Format("%.0f ms", t * 1000.0), x(t), r.bottom() - 7.f, Font(9.5f), GridLabel, 0);
        }

        p.setColor(0x18FFFFFF);
        c.drawRect(SkRect::MakeLTRB(a.left(), a.centerY() - 0.5f, a.right(), a.centerY() + 0.5f), p);
        Text(c, ms ? "M" : "L", r.left() + 12.f, a.top() + a.height() * 0.25f + 4.f, Font(10.f, true), Alpha(LeftColor, 0.8f), 0);
        Text(c, ms ? "S" : "R", r.left() + 12.f, a.top() + a.height() * 0.75f + 4.f, Font(10.f, true), Alpha(RightColor, 0.8f), 0);
    }

    // The tape: what was written to each line, by how long ago
    {
        const uint32_t written { engine.tapeWritten.load(std::memory_order_acquire) };
        const double block { double(engine.tapeBlock) / rate };
        const float half { a.height() * 0.5f - 2.f };

        for (int ch = 0; ch < 2; ch++)
        {
            SkPathBuilder b;
            const float base { a.centerY() };
            b.moveTo(a.left(), base);

            for (float px = 0.f; px <= a.width(); px += 2.f)
            {
                const double age0 { double(px / a.width()) * span }, age1 { double((px + 2.f) / a.width()) * span };
                const int b0 { int(age0 / block) }, b1 { std::max(b0 + 1, int(age1 / block)) };
                float peak { 0.f };

                for (int k = b0; k < b1 && k < int(Engine::TapeSize) - 1; k++)
                    if (uint32_t(k) < written)
                        peak = std::max(peak, engine.tape[ch][(written - 1 - uint32_t(k)) & (Engine::TapeSize - 1)]);

                const float level { float(std::clamp((GainDb(peak) + 60.0) / 60.0, 0.0, 1.0)) * half };
                b.lineTo(a.left() + px, ch == 0 ? base - level : base + level);
            }

            b.lineTo(a.right(), base);
            b.close();
            const SkColor color { ch == 0 ? LeftColor : RightColor };
            const SkPoint pts[2] { { 0.f, base }, { 0.f, ch == 0 ? a.top() : a.bottom() } };
            const SkColor cols[2] { Alpha(color, 0.30f), Alpha(color, 0.80f) };
            p.setShader(SkGradientShader::MakeLinear(pts, cols, nullptr, 2, SkTileMode::kClamp));
            c.drawPath(b.detach(), p);
            p.setShader(nullptr);
        }
    }

    // The taps: the main one and its repeats (fading with the feedback), the extra ones
    const double feedback { get(Param::Feedback) };
    const int taps { tapCount() };

    for (int ch = 0; ch < 2; ch++)
    {
        const double d { engine.delaySeconds(ch) };
        const float y0 { ch == 0 ? a.top() + 2.f : a.centerY() + 1.f }, y1 { ch == 0 ? a.centerY() - 1.f : a.bottom() - 2.f };
        const SkColor color { ch == 0 ? LeftColor : RightColor };

        for (int k = 0; k < taps; k++)
        {
            const float tx { x(get(Param::OfTap(k, Param::TTime)) * d) };
            const float level { float(get(Param::OfTap(k, Param::TLevel))) };
            p.setColor(Alpha(color, 0.25f + 0.5f * level));
            const float h { (y1 - y0) * level };
            c.drawRect(ch == 0 ? SkRect::MakeLTRB(tx - 0.75f, y1 - h, tx + 0.75f, y1) : SkRect::MakeLTRB(tx - 0.75f, y0, tx + 0.75f, y0 + h), p);
        }

        for (int k = 1; k * d <= span + 1e-9 && k < 64; k++)
        {
            const float lx { x(k * d) };
            const float strength { k == 1 ? 1.f : float(std::clamp(std::pow(std::min(feedback, 1.0), double(k - 1)), 0.0, 1.0)) };

            if (k > 1 && strength < 0.04f)
                break;

            p.setColor(k == 1 ? (on(Param::Freeze) ? FreezeColor : 0xF0FFFFFF) : Alpha(Accent, 0.15f + 0.6f * strength));
            c.drawRect(SkRect::MakeLTRB(lx - (k == 1 ? 1.f : 0.75f), y0, lx + (k == 1 ? 1.f : 0.75f), y1), p);
        }

        // The main tap's handle, its time
        const float mx { x(d) };
        p.setColor(m_drag == Drag::MainTime && m_dragIndex == ch ? Accent : 0xFFFFFFFF);
        c.drawCircle(mx, ch == 0 ? y0 + 5.f : y1 - 5.f, 4.f, p);
        const std::string label { MsTextShort(d * 1000.0) };
        const float tw { TextWidth(label, Font(10.f, true)) };
        const float lx { std::clamp(mx + 8.f, a.left(), a.right() - tw) };
        Text(c, label, lx, ch == 0 ? y0 + 12.f : y1 - 4.f, Font(10.f, true), TextBright);
    }

    // The write head
    p.setColor(Accent);
    c.drawRect(SkRect::MakeLTRB(a.left() - 1.f, a.top(), a.left() + 1.f, a.bottom()), p);

    // What the delay does now
    std::string info { synced() ? std::string(DivisionNames[std::clamp(int(get(Param::Division)), 0, DivisionCount - 1)]) + " · " + ValueText(Param::Offset, get(Param::Offset))
                                : ValueText(Param::Time, get(Param::Time)) };
    info += on(Param::Read) ? "  ·  Stretch" : "  ·  Tape";

    if (on(Param::Freeze))
        info = "FROZEN  ·  " + info;

    Text(c, info, r.right() - 12.f, r.top() + 21.f, Font(10.5f, true), on(Param::Freeze) ? FreezeColor : TextDim, 1);
}

void Canvas::drawTaps(SkCanvas &c)
{
    const SkRect r { delayRect() }, a { tapsArea() };
    SkPaint p;
    p.setAntiAlias(true);
    auto x = [&](double u) { return a.left() + float(u) * a.width(); };
    auto y = [&](double level) { return a.bottom() - float(level) * a.height(); };

    for (int i = 0; i <= 4; i++)
    {
        const double u { i / 4.0 };
        p.setColor(i == 4 ? 0x20FFFFFF : Grid);
        c.drawRect(SkRect::MakeLTRB(x(u), a.top(), x(u) + 1.f, a.bottom()), p);
        Text(c, Format("%.0f%%", u * 100.0), x(u), r.bottom() - 10.f, Font(9.5f), GridLabel, 0);
    }

    for (const double level : { 0.25, 0.5, 0.75, 1.0 })
    {
        p.setColor(Grid);
        c.drawRect(SkRect::MakeLTRB(a.left(), y(level), a.right(), y(level) + 1.f), p);
    }

    p.setColor(0x30FFFFFF);
    c.drawRect(SkRect::MakeLTRB(a.left(), a.bottom(), a.right(), a.bottom() + 1.f), p);

    auto bar = [&](double u, double level, double pan, SkColor color, bool hot, int number) {
        const float bx { x(u) }, top { y(level) };
        // Its pan: left blue, right orange
        const SkColor tint { pan < -0.01 ? LeftColor : pan > 0.01 ? RightColor : color };
        p.setColor(Alpha(tint, hot ? 0.9f : 0.6f));
        c.drawRoundRect(SkRect::MakeLTRB(bx - 3.f, top, bx + 3.f, a.bottom()), 2.f, 2.f, p);
        p.setColor(hot ? SK_ColorWHITE : tint);
        c.drawCircle(bx, top, hot ? 6.f : 5.f, p);
        Text(c, number < 0 ? "1" : Format("%.0f", number + 2), bx, a.bottom() + 13.f, Font(9.f, true), hot ? TextBright : TextDim, 0);
    };

    const int count { tapCount() };

    for (int k = 0; k < count; k++)
        bar(get(Param::OfTap(k, Param::TTime)), get(Param::OfTap(k, Param::TLevel)), get(Param::OfTap(k, Param::TPan)), Accent,
            m_hoverTap == k || (m_drag == Drag::Tap && m_dragIndex == k), k);

    bar(1.0, on(Param::MainTapOn) ? get(Param::MainTapLevel) : 0.0, get(Param::MainTapPan), 0xFFFFFFFF,
        m_hoverTap == -2 || (m_drag == Drag::Tap && m_dragIndex == -2), -1);

    // The tap under the pointer (or being dragged): its values
    const int shown { m_drag == Drag::Tap ? m_dragIndex : m_hoverTap };
    std::string info;

    if (shown >= 0)
        info = Format("Tap %.0f", shown + 2) + "  ·  " + ValueText(Param::OfTap(shown, Param::TTime), get(Param::OfTap(shown, Param::TTime)))
             + "  ·  " + ValueText(Param::OfTap(shown, Param::TLevel), get(Param::OfTap(shown, Param::TLevel)))
             + "  ·  " + ValueText(Param::OfTap(shown, Param::TPan), get(Param::OfTap(shown, Param::TPan)));
    else if (shown == -2)
        info = std::string("Main tap  ·  ") + ValueText(Param::MainTapLevel, get(Param::MainTapLevel)) + "  ·  " + ValueText(Param::MainTapPan, get(Param::MainTapPan));
    else
        info = count < ExtraTaps ? "Double click to add a tap" : "16 taps";

    Text(c, info, r.left() + 66.f, r.top() + 21.f, Font(10.5f, shown != -1), shown != -1 ? TextBright : TextFaint);
}

void Canvas::drawFilters(SkCanvas &c)
{
    const SkRect fr { filterRect() }, r { plot() };
    SkPaint p;
    p.setAntiAlias(true);
    {
        const SkPoint pts[2] { { 0.f, fr.top() }, { 0.f, fr.bottom() } };
        const SkColor colors[2] { DisplayTop, DisplayBottom };
        p.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawRRect(SkRRect::MakeRectXY(fr, 8.f, 8.f), p);
        p.setShader(nullptr);
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(PanelBorder);
        c.drawRRect(SkRRect::MakeRectXY(fr, 8.f, 8.f), p);
        p.setStyle(SkPaint::kFill_Style);
    }

    const SkFont small { Font(9.5f) };

    for (const double f : { 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0 })
    {
        p.setColor(Grid);
        c.drawRect(SkRect::MakeLTRB(fx(f), r.top(), fx(f) + 1.f, r.bottom()), p);
        Text(c, f >= 1000.0 ? Format("%.0fk", f / 1000.0) : Format("%.0f", f), fx(f), r.bottom() + 13.f, small, GridLabel, 0);
    }

    for (const double db : { -24.0, -12.0, 0.0, 12.0, 24.0 })
    {
        p.setColor(db == 0.0 ? 0x1EFFFFFF : Grid);
        c.drawRect(SkRect::MakeLTRB(r.left(), fy(db), r.right(), fy(db) + 1.f), p);
        Text(c, Format("%+.0f", db), r.right() + 4.f, fy(db) + 3.5f, small, GridLabel);
    }

    c.save();
    c.clipRect(r.makeOutset(0.f, 10.f));

    // The wet signal's spectrum
    if (m_plugin.view.analyzer && !m_wet.empty())
    {
        SkPathBuilder b;
        b.moveTo(r.left(), r.bottom());

        for (size_t i = 0; i < m_wet.size(); i++)
        {
            const float px { std::min(r.left() + float(i) * Step, r.right()) };
            b.lineTo(px, std::clamp(r.top() + float(-m_wet[i] / AnalyzerDb) * r.height(), r.top(), r.bottom()));
        }

        b.lineTo(r.right(), r.bottom());
        b.close();
        const SkPoint pts[2] { { 0.f, r.top() }, { 0.f, r.bottom() } };
        const SkColor colors[2] { 0x38C8D2E0, 0x06C8D2E0 };
        p.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawPath(b.detach(), p);
        p.setShader(nullptr);
    }

    // The selected filter alone, filled
    const int sel { m_plugin.view.filter };
    const double rate { m_plugin.engine.sampleRate() };
    auto curve = [&](const std::function<double(double)> &db) {
        SkPathBuilder b;

        for (float px = r.left(); px <= r.right() + 0.5f; px += 2.f)
        {
            const double hz { std::min(freqAt(px), 0.499 * rate) };
            const float py { fy(std::clamp(db(hz), -FilterDb * 1.2, FilterDb * 1.2)) };

            if (px == r.left())
                b.moveTo(px, py);
            else
                b.lineTo(px, py);
        }

        return b.detach();
    };

    if (sel >= 0 && on(Param::OfFilter(sel, Param::FUsed)))
    {
        SkPath path { curve([&](double hz) { return GainDb(float(std::abs(filterH(sel, -1, hz)))); }) };
        SkPathBuilder fill { path };
        fill.lineTo(r.right(), fy(0.0));
        fill.lineTo(r.left(), fy(0.0));
        fill.close();
        p.setColor(Alpha(FilterColors[sel], on(Param::OfFilter(sel, Param::FActive)) ? 0.14f : 0.05f));
        c.drawPath(fill.detach(), p);
    }

    // The whole response: one curve, or one per channel when they differ
    {
        bool split { Routing(int(get(Param::FilterRouting))) == Routing::PerChannel };

        for (int f = 0; f < MaxFilters; f++)
            split |= on(Param::OfFilter(f, Param::FUsed)) && std::abs(get(Param::OfFilter(f, Param::FPan))) > 0.005;

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(2.f);

        if (split)
        {
            const bool ms { on(Param::ChannelMode) };

            for (int ch = 0; ch < 2; ch++)
            {
                p.setColor(ch == 0 ? (ms ? 0xFF7BD88F : 0xFFB8BEC8) : (ms ? 0xFF4CC3FF : 0xFFFF6B6B));
                c.drawPath(curve([&](double hz) { return GainDb(float(std::abs(channelH(ch, hz)))); }), p);
            }
        }
        else
        {
            p.setColor(CurveColor);
            c.drawPath(curve([&](double hz) { return GainDb(float(std::abs(channelH(0, hz)))); }), p);
        }

        p.setStyle(SkPaint::kFill_Style);
    }

    c.restore();

    // The dots
    for (int f = 0; f < MaxFilters; f++)
    {
        if (!on(Param::OfFilter(f, Param::FUsed)))
            continue;

        const SkPoint at { dot(f) };
        const SkColor color { FilterColors[f] };
        const bool active { on(Param::OfFilter(f, Param::FActive)) }, selected { f == sel }, hot { f == m_hoverDot };
        const float modulated { m_plugin.engine.modNorm[Param::OfFilter(f, Param::FFreq)].load(std::memory_order_relaxed) };

        if (modulated >= 0.f)
        {
            p.setColor(Alpha(color, 0.35f));
            c.drawCircle(fx(FreqFromNorm(modulated)), at.y(), 5.f, p);
        }

        p.setColor(0xFF15171B);
        c.drawCircle(at, selected ? 9.f : 8.f, p);

        if (active)
        {
            p.setColor(color);
            c.drawCircle(at, selected || hot ? 7.f : 6.f, p);
        }
        else
        {
            p.setStyle(SkPaint::kStroke_Style);
            p.setStrokeWidth(1.5f);
            p.setColor(Alpha(color, 0.6f));
            c.drawCircle(at, 6.f, p);
            p.setStyle(SkPaint::kFill_Style);
        }

        Text(c, Format("%.0f", f + 1), at.x(), at.y() + 3.5f, Font(8.5f, true), active ? 0xFF111111 : Alpha(color, 0.8f), 0);

        if (selected)
        {
            p.setStyle(SkPaint::kStroke_Style);
            p.setStrokeWidth(1.5f);
            p.setColor(SK_ColorWHITE);
            c.drawCircle(at, 10.5f, p);
            p.setStyle(SkPaint::kFill_Style);
        }

        if (hot || (m_drag == Drag::Filter && m_dragIndex == f))
        {
            const Shape shape { Shape(int(get(Param::OfFilter(f, Param::FShape)))) };
            std::string text { std::string(ShapeName(shape)) + "  " + ValueText(Param::OfFilter(f, Param::FFreq), get(Param::OfFilter(f, Param::FFreq))) };

            if (Resonant(shape) || shape == Shape::Notch)
                text += "  Q " + ValueText(Param::OfFilter(f, Param::FQ), get(Param::OfFilter(f, Param::FQ)));
            else
                text += "  " + ValueText(Param::OfFilter(f, Param::FGain), get(Param::OfFilter(f, Param::FGain)));

            const float tw { TextWidth(text, Font(10.f, true)) };
            Text(c, text, std::clamp(at.x() - tw * 0.5f, r.left(), r.right() - tw), at.y() - 15.f, Font(10.f, true), TextBright);
        }
    }

    // The strip's hint, when no filter is selected
    if (sel < 0 || !on(Param::OfFilter(sel, Param::FUsed)))
        Text(c, filterCount() < MaxFilters ? "Double click to add a filter" : "Six filters", fr.left() + 12.f, fr.bottom() - 12.f, Font(10.f), TextFaint);

    // The output meter at the right edge
    for (int ch = 0; ch < 2; ch++)
    {
        const float lx { fr.right() - 13.f + float(ch) * 4.f };
        auto meterY = [&](double db) { return r.top() + float(std::clamp(-db / 60.0, 0.0, 1.0)) * r.height(); };
        p.setColor(0xFF0B0C0F);
        c.drawRect(SkRect::MakeLTRB(lx, r.top(), lx + 3.f, r.bottom()), p);
        p.setColor(m_out[ch] > -0.1f ? Off : 0xFFC9CED6);
        c.drawRect(SkRect::MakeLTRB(lx, meterY(m_out[ch]), lx + 3.f, r.bottom()), p);
    }
}

void Canvas::drawControlsBand(SkCanvas &c)
{
    const float top { display().bottom() };
    SkPaint p;
    p.setColor(0x0CFFFFFF);
    c.drawRect(SkRect::MakeLTRB(sx(380.f), top + 16.f, sx(380.f) + 1.f, top + ControlHeight - 16.f), p);
    c.drawRect(SkRect::MakeLTRB(sx(714.f), top + 16.f, sx(714.f) + 1.f, top + ControlHeight - 16.f), p);
    Text(c, "EFFECTS", sx(14.f), top + 16.f, Font(9.f, true), TextFaint);
    Text(c, "DELAY", sx(398.f), top + 16.f, Font(9.f, true), TextFaint);
    Text(c, "FEEDBACK & OUTPUT", sx(732.f), top + 16.f, Font(9.f, true), TextFaint);

    // The sliders' labels and values
    for (const Control &control : m_controls)
        if (control.kind == Control::Slider)
        {
            Text(c, control.name, control.rect.left(), control.rect.top() - 9.f, Font(9.f, true), TextDim);
            Text(c, ValueText(control.param, get(control.param)), control.rect.right(), control.rect.top() - 9.f, Font(10.f), 0xFFC4C8CF, 1);
        }

    p.setColor(0x12FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, top + ControlHeight - 1.f, m_w, top + ControlHeight), p);
}

void Canvas::drawModulation(SkCanvas &c)
{
    const ViewSettings &view { m_plugin.view };
    const Params &params { m_plugin.params };
    SkPaint p;
    p.setAntiAlias(true);

    // The sources' rows: drawn by their buttons (names, live values) and handles; their links
    const SkRect e { editor() };
    p.setColor(Panel);
    c.drawRRect(SkRRect::MakeRectXY(e, 8.f, 8.f), p);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(PanelBorder);
    c.drawRRect(SkRRect::MakeRectXY(e, 8.f, 8.f), p);
    p.setStyle(SkPaint::kFill_Style);

    const int s { view.source };
    const SkColor color { SourceColors[OutputsOf(s).front()] };
    Text(c, PanelName(s), e.left() + 12.f, e.top() + 19.f, Font(11.5f, true), color);

    if (s <= 1)
    {
        // The steps: bars from the middle; the curve they make; where it is now
        const SkRect a { stepsArea() };
        const int steps { std::clamp(int(get(Param::OfLfo(s, Param::LSteps))), 2, Steps) };
        Text(c, Format("%.0f steps", steps), a.left() + 112.f, e.top() + 19.f, Font(10.f), TextDim);
        p.setColor(0xFF121418);
        c.drawRRect(SkRRect::MakeRectXY(a, 5.f, 5.f), p);
        const float w { a.width() / float(steps) };
        auto vy = [&](double v) { return a.centerY() - float(v) * (a.height() * 0.5f - 6.f); };

        for (int i = 0; i < steps; i++)
        {
            const double v { get(Param::OfLfo(s, Param::LStep0 + i)) };
            const float l { a.left() + float(i) * w + 2.f }, rr { a.left() + float(i + 1) * w - 2.f };
            p.setColor(Alpha(color, 0.22f));
            c.drawRect(SkRect::MakeLTRB(l, std::min(vy(v), a.centerY()), rr, std::max(vy(v), a.centerY())), p);
            p.setColor(Alpha(color, 0.7f));
            c.drawRect(SkRect::MakeLTRB(l, vy(v) - 1.f, rr, vy(v) + 1.f), p);
        }

        p.setColor(0x20FFFFFF);
        c.drawRect(SkRect::MakeLTRB(a.left(), a.centerY() - 0.5f, a.right(), a.centerY() + 0.5f), p);

        SkPathBuilder b;
        const double glide { get(Param::OfLfo(s, Param::LGlide)) };

        for (int i = 0; i <= 200; i++)
        {
            const double pos { i / 200.0 };
            const float px { a.left() + float(pos) * a.width() }, py { vy(LfoValue(params, s, std::min(pos, 0.99999), glide)) };

            if (i == 0)
                b.moveTo(px, py);
            else
                b.lineTo(px, py);
        }

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.6f);
        p.setColor(color);
        c.drawPath(b.detach(), p);
        p.setStyle(SkPaint::kFill_Style);

        const float pos { m_plugin.engine.lfoPosition[s].load(std::memory_order_relaxed) };
        const float px { a.left() + pos * a.width() };
        p.setColor(0x30FFFFFF);
        c.drawRect(SkRect::MakeLTRB(px - 0.5f, a.top(), px + 0.5f, a.bottom()), p);
        p.setColor(SK_ColorWHITE);
        c.drawCircle(px, vy(m_plugin.engine.sourceNow[s].load(std::memory_order_relaxed)), 3.5f, p);
    }
    else if (s == 2)
    {
        // The envelope's shape (each stage as wide as the square root of its time), the stage it's in
        using namespace Param;
        const SkRect a { stepsArea() };
        p.setColor(0xFF121418);
        c.drawRRect(SkRRect::MakeRectXY(a, 5.f, 5.f), p);
        const double times[5] { get(EgStart + EDelay), get(EgStart + EAttack), get(EgStart + EHold), get(EgStart + EDecay), get(EgStart + ERelease) };
        double widths[6] {};
        double total { 0.0 };

        for (int i = 0; i < 5; i++)
            total += widths[i < 4 ? i : 5] = std::sqrt(std::max(times[i], 0.0)) + 2.0;

        widths[4] = total * 0.18; // The sustain, held
        total += widths[4];
        const double sustain { get(EgStart + ESustain) }, curve { get(EgStart + ECurve) };
        auto ey = [&](double v) { return a.bottom() - 6.f - float(v) * (a.height() - 12.f); };
        SkPathBuilder b;
        float x0 { a.left() + 4.f };
        const float scale { float((a.width() - 8.f) / total) };
        const int stage { int(m_plugin.engine.egStage.load(std::memory_order_relaxed)) };
        b.moveTo(x0, ey(0.0));

        for (int seg = 0; seg < 6; seg++)
        {
            const float x1 { x0 + float(widths[seg]) * scale };

            if (stage == seg + 1 || (seg == 4 && stage == 4) || (seg == 5 && stage == 5))
            {
                p.setColor(Alpha(color, 0.12f));
                c.drawRect(SkRect::MakeLTRB(x0, a.top(), x1, a.bottom()), p);
            }

            for (int i = 1; i <= 24; i++)
            {
                const double t { i / 24.0 };
                double v;

                switch (seg)
                {
                case 0: v = 0.0; break;
                case 1: v = 1.0 * (curve >= 0.0 ? 1.0 - std::pow(1.0 - t, 1.0 + 3.0 * curve) : std::pow(t, 1.0 - 3.0 * curve)); break;
                case 2: v = 1.0; break;
                case 3: v = 1.0 + (sustain - 1.0) * (curve >= 0.0 ? 1.0 - std::pow(1.0 - t, 1.0 + 3.0 * curve) : std::pow(t, 1.0 - 3.0 * curve)); break;
                case 4: v = sustain; break;
                default: v = sustain * (1.0 - (curve >= 0.0 ? 1.0 - std::pow(1.0 - t, 1.0 + 3.0 * curve) : std::pow(t, 1.0 - 3.0 * curve))); break;
                }

                b.lineTo(x0 + float(t) * (x1 - x0), ey(v));
            }

            x0 = x1;
        }

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.6f);
        p.setColor(color);
        c.drawPath(b.detach(), p);
        p.setStyle(SkPaint::kFill_Style);

        // The trigger: its level against the threshold
        if (EgTrigger(int(get(EgStart + ETrigger))) != EgTrigger::Midi)
        {
            const float level { m_plugin.engine.triggerLevel.load(std::memory_order_relaxed) };
            const SkRect meter { SkRect::MakeXYWH(a.right() - 8.f, a.top() + 6.f, 4.f, a.height() - 12.f) };
            auto my = [&](double db) { return meter.bottom() - float(std::clamp((db + 60.0) / 60.0, 0.0, 1.0)) * meter.height(); };
            p.setColor(0xFF0B0C0F);
            c.drawRect(meter, p);
            p.setColor(level > get(EgStart + EThreshold) ? color : 0xFF8A8F98);
            c.drawRect(SkRect::MakeLTRB(meter.left(), my(level), meter.right(), meter.bottom()), p);
            p.setColor(SK_ColorWHITE);
            c.drawRect(SkRect::MakeLTRB(meter.left() - 3.f, my(get(EgStart + EThreshold)) - 0.75f, meter.right() + 3.f, my(get(EgStart + EThreshold)) + 0.75f), p);
        }
    }
    else if (s == 3 || s == 4)
    {
        // A graph of the output over the last seconds (MIDI: its response curve too)
        const SkRect a { stepsArea() };
        p.setColor(0xFF121418);
        c.drawRRect(SkRRect::MakeRectXY(a, 5.f, 5.f), p);
        const bool bipolar { Bipolar(params, s) };
        auto vy = [&](double v) { return bipolar ? a.centerY() - float(v) * (a.height() * 0.5f - 6.f) : a.bottom() - 6.f - float(v) * (a.height() - 12.f); };

        if (s == 4)
        {
            SkPathBuilder b;
            const MidiCurve shape { MidiCurve(int(get(Param::MidiStart + Param::MCurve))) };

            for (int i = 0; i <= 60; i++)
            {
                const double t { i / 60.0 };
                double v;

                switch (shape)
                {
                case MidiCurve::Exponential: v = (std::exp(3.0 * t) - 1.0) / (std::exp(3.0) - 1.0); break;
                case MidiCurve::Logarithmic: v = std::log1p((std::exp(3.0) - 1.0) * t) / 3.0; break;
                case MidiCurve::Square: v = t * t; break;
                case MidiCurve::SquareRoot: v = std::sqrt(t); break;
                case MidiCurve::Sine: v = 0.5 - 0.5 * std::cos(Pi * t); break;
                default: v = t; break;
                }

                const float px { a.left() + 6.f + float(t) * (a.width() - 12.f) }, py { a.bottom() - 6.f - float(v) * (a.height() - 12.f) };

                if (i == 0)
                    b.moveTo(px, py);
                else
                    b.lineTo(px, py);
            }

            p.setStyle(SkPaint::kStroke_Style);
            p.setStrokeWidth(1.f);
            p.setColor(0x30FFFFFF);
            c.drawPath(b.detach(), p);
            p.setStyle(SkPaint::kFill_Style);
        }

        SkPathBuilder b;
        const int src { s == 3 ? Ef : Midi };

        for (int i = 0; i < History; i++)
        {
            const float v { m_history[src][(m_historyAt + i) % History] };
            const float px { a.left() + 4.f + float(i) / float(History - 1) * (a.width() - 8.f) }, py { vy(v) };

            if (i == 0)
                b.moveTo(px, py);
            else
                b.lineTo(px, py);
        }

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.6f);
        p.setColor(color);
        c.drawPath(b.detach(), p);
        p.setStyle(SkPaint::kFill_Style);
    }
    else
    {
        // The pad (or the slider): a dot to drag
        const SkRect a { padArea() };
        const bool slider { on(Param::PadStart + Param::PSlider) };
        p.setColor(0xFF121418);
        c.drawRRect(SkRRect::MakeRectXY(a, 5.f, 5.f), p);
        p.setColor(Grid);
        c.drawRect(SkRect::MakeLTRB(a.left(), a.centerY() - 0.5f, a.right(), a.centerY() + 0.5f), p);

        if (!slider)
            c.drawRect(SkRect::MakeLTRB(a.centerX() - 0.5f, a.top(), a.centerX() + 0.5f, a.bottom()), p);

        const float px { slider ? a.centerX() : a.left() + float(get(Param::PadStart + Param::PX)) * a.width() };
        const float py { a.bottom() - float(get(Param::PadStart + Param::PY)) * a.height() };
        p.setColor(Alpha(SourceColors[PadX], 0.3f));

        if (!slider)
        {
            c.drawRect(SkRect::MakeLTRB(px - 0.5f, a.top(), px + 0.5f, a.bottom()), p);
            c.drawRect(SkRect::MakeLTRB(a.left(), py - 0.5f, a.right(), py + 0.5f), p);
        }
        else
            c.drawRect(SkRect::MakeLTRB(a.left() + 4.f, py, a.right() - 4.f, a.bottom()), p);

        p.setColor(SK_ColorWHITE);
        c.drawCircle(px, py, 6.f, p);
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
        const int source { std::clamp(int(get(Param::OfSlot(slot, Param::SlotSource))) - 1, 0, Sources - 1) };
        const double amount { get(Param::OfSlot(slot, Param::SlotAmount)) };
        const SkRect arc { SkRect::MakeLTRB(center.x() - r, center.y() - r, center.x() + r, center.y() + r) };
        const float a { Bipolar(m_plugin.params, source) ? std::clamp(base - float(std::abs(amount)), 0.f, 1.f) : base };
        const float b { std::clamp(base + float(amount), 0.f, 1.f) };
        p.setColor(Alpha(SourceColors[source], 0.85f));
        c.drawArc(arc, 135.f + 270.f * std::min(a, b), std::max(270.f * std::abs(b - a), 0.5f), false, p);
        r += 4.f;
    }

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

void Canvas::drawModBars(SkCanvas &c, int param, SkRect track)
{
    const std::vector<int> slots { slotsOf(param) };

    if (slots.empty())
        return;

    SkPaint p;
    p.setAntiAlias(true);
    const float base { float(Norm(param, get(param))) };
    float y { track.bottom() + 3.f };

    for (int slot : slots)
    {
        const int source { std::clamp(int(get(Param::OfSlot(slot, Param::SlotSource))) - 1, 0, Sources - 1) };
        const double amount { get(Param::OfSlot(slot, Param::SlotAmount)) };
        const float a { Bipolar(m_plugin.params, source) ? std::clamp(base - float(std::abs(amount)), 0.f, 1.f) : base };
        const float b { std::clamp(base + float(amount), 0.f, 1.f) };
        p.setColor(Alpha(SourceColors[source], 0.85f));
        c.drawRoundRect(SkRect::MakeLTRB(track.left() + std::min(a, b) * track.width(), y, track.left() + std::max(a, b) * track.width() + 1.f, y + 2.5f), 1.f, 1.f, p);
        y += 4.f;
    }

    const float now { m_plugin.engine.modNorm[param].load(std::memory_order_relaxed) };

    if (now >= 0.f)
    {
        p.setColor(SK_ColorWHITE);
        c.drawCircle(track.left() + now * track.width(), track.bottom() + 4.5f, 2.f, p);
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
        std::string text { ValueText(control.param, value) };

        if (control.param == Param::Offset)
            text = std::string(DivisionNames[std::clamp(int(get(Param::Division)), 0, DivisionCount - 1)]) + " · " + text;

        Text(c, text, at.x(), at.y() + r + (r < 20.f ? 13.f : 16.f), r < 20.f ? Font(10.f) : r > 36.f ? Font(13.f, true) : font,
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
        {
            const std::string what { control.param == Param::TimePan ? "Time Pan " : control.param == Param::FeedbackPan ? "Feedback Pan " : "Pan " };
            Text(c, what + ValueText(control.param, value), at.x(), at.y() - control.radius - 22.f, Font(10.f), TextBright, 0);
        }

        break;
    }
    case Control::Toggle:
    {
        const SkRect r { control.rect };
        p.setColor(control.on ? Alpha(control.color, 0.24f) : hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        Text(c, control.name, r.centerX(), r.centerY() + (r.height() < 20.f ? 3.5f : 4.f), r.height() < 20.f ? Font(9.5f, true) : font,
             control.on ? control.color : TextBright, 0);
        break;
    }
    case Control::Power:
    {
        const SkRect r { control.rect };
        p.setColor(hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 4.f, 4.f), p);
        DrawIcon(c, Icon::Power, r.centerX(), r.centerY(), r.width() < 20.f ? 4.f : 5.f, control.on ? control.color : 0xFF5A5F68);
        break;
    }
    case Control::Button:
    {
        const SkRect r { control.rect };

        if (control.id >= IdSource0)
        {
            // A source's row: its color, name, a bar of its value now
            const int panel { control.id - IdSource0 };
            p.setColor(control.on ? Alpha(control.color, 0.18f) : hot ? 0xFF262A30 : Panel);
            c.drawRRect(SkRRect::MakeRectXY(r, 6.f, 6.f), p);
            p.setColor(control.color);
            c.drawCircle(r.left() + 11.f, r.centerY(), 3.5f, p);
            Text(c, PanelName(panel), r.left() + 21.f, r.centerY() + 4.f, Font(10.5f, true), control.on ? TextBright : 0xFFB4B8BF);
            const std::vector<int> outputs { OutputsOf(panel) };
            int links { 0 };

            for (int o : outputs)
                for (int slot = 0; slot < Slots; slot++)
                    links += int(get(Param::OfSlot(slot, Param::SlotSource))) == o + 1 && get(Param::OfSlot(slot, Param::SlotTarget)) > 0.5;

            if (links)
                Text(c, Format("%.0f", links), r.left() + 21.f + TextWidth(PanelName(panel), Font(10.5f, true)) + 6.f, r.centerY() + 3.5f, Font(9.f), TextDim);

            const float v { m_plugin.engine.sourceNow[outputs.front()].load(std::memory_order_relaxed) };
            const SkRect meter { SkRect::MakeXYWH(r.left() + 78.f, r.centerY() - 1.5f, 34.f, 3.f) };
            p.setColor(0xFF0B0C0F);
            c.drawRect(meter, p);
            p.setColor(Alpha(control.color, 0.8f));
            const bool bipolar { Bipolar(m_plugin.params, outputs.front()) };
            const float from { bipolar ? meter.centerX() : meter.left() }, to { bipolar ? meter.centerX() + v * meter.width() * 0.5f : meter.left() + v * meter.width() };
            c.drawRect(SkRect::MakeLTRB(std::min(from, to), meter.top(), std::max(from, to), meter.bottom()), p);
            break;
        }

        p.setColor(control.on ? Alpha(control.color, 0.24f) : hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        const SkColor text { control.on ? control.color : TextBright };
        const SkFont f { r.height() < 21.f ? Font(10.f, control.id == IdTaps) : font };

        if (control.id == IdRemoveFilter)
            DrawIcon(c, Icon::Cross, r.centerX(), r.centerY(), 4.f, hot ? TextBright : TextDim);
        else if (control.menu)
        {
            Text(c, control.name, r.left() + 9.f, r.centerY() + 4.f, f, text);
            DrawIcon(c, Icon::Down, r.right() - 10.f, r.centerY(), 3.f, TextDim);
        }
        else
            Text(c, control.name, r.centerX(), r.centerY() + 4.f, f, control.on ? control.color : hot ? TextBright : 0xFFB4B8BF, 0);

        break;
    }
    case Control::Slider:
    {
        const SkRect r { control.rect };
        const float norm { float(Norm(control.param, value)) };
        p.setColor(0xFF0B0C0F);
        c.drawRoundRect(r, 3.f, 3.f, p);
        p.setColor(Alpha(control.color, hot ? 0.95f : 0.75f));
        c.drawRoundRect(SkRect::MakeLTRB(r.left(), r.top(), r.left() + norm * r.width(), r.bottom()), 3.f, 3.f, p);
        p.setColor(hot ? SK_ColorWHITE : 0xFFDDE2EA);
        c.drawCircle(r.left() + norm * r.width(), r.centerY(), hot ? 6.f : 5.f, p);
        drawModBars(c, control.param, r.makeOffset(0.f, 4.f));
        break;
    }
    case Control::Field:
    {
        const SkRect r { control.rect };
        p.setColor(hot ? ButtonHover : 0xFF23262C);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        Text(c, control.name, r.left() + 7.f, r.centerY() + 3.5f, Font(8.5f, true), Alpha(control.color, 0.85f));
        Text(c, ValueText(control.param, value), r.right() - 7.f, r.centerY() + 4.f, Font(10.5f), hot ? TextBright : 0xFFC4C8CF, 1);
        drawModBars(c, control.param, SkRect::MakeLTRB(r.left() + 4.f, r.bottom() - 4.f, r.right() - 4.f, r.bottom() - 3.f));
        break;
    }
    case Control::Handle:
    {
        // A source's drag handle: two arrows in a circle (XY: its letter)
        const SkPoint at { control.center };
        p.setColor(hot || (m_drag == Drag::Connect && m_dragSource == control.id) ? Alpha(control.color, 0.4f) : 0xFF2A2E35);
        c.drawCircle(at, control.radius + 2.f, p);

        if (control.id == PadX || control.id == PadY)
            Text(c, control.id == PadX ? "X" : "Y", at.x(), at.y() + 3.5f, Font(9.5f, true), control.color, 0);
        else
        {
            DrawIcon(c, Icon::Left, at.x() - 3.f, at.y(), 3.f, control.color);
            DrawIcon(c, Icon::Right, at.x() + 3.f, at.y(), 3.f, control.color);
        }

        break;
    }
    case Control::BarButton:
    case Control::BarValue:
    {
        const SkRect r { control.rect };
        const bool bypass { control.param == Param::Bypass };
        p.setColor(control.on ? Alpha(bypass ? Off : Accent, 0.22f) : hot ? ButtonHover : 0x00000000);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        const std::string text { control.kind == Control::BarValue ? control.name + " " + ValueText(control.param, value) : control.name };
        const SkColor color { control.on ? (bypass ? 0xFFFF7A7A : Accent) : TextBright };

        if (bypass)
        {
            DrawIcon(c, Icon::Power, r.left() + 14.f, r.centerY(), 4.f, color);
            Text(c, text, r.centerX() + 7.f, r.centerY() + 4.f, Font(11.5f), color, 0);
        }
        else
            Text(c, text, r.centerX() - (control.menu ? 6.f : 0.f), r.centerY() + 4.f, Font(11.5f), color, 0);

        if (control.menu)
            DrawIcon(c, Icon::Down, r.right() - 12.f, r.centerY(), 3.f, TextDim);

        if (control.kind == Control::BarValue)
            drawModBars(c, control.param, SkRect::MakeLTRB(r.left() + 6.f, r.bottom() - 2.f, r.right() - 6.f, r.bottom() - 1.f));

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
            m_plugin.change(Param::OfSlot(s, Param::SlotAmount), Bipolar(m_plugin.params, source) ? 0.2 : 0.3);
            m_plugin.change(Param::OfSlot(s, Param::SlotTarget), target + 1);
            m_plugin.change(Param::OfSlot(s, Param::SlotSource), source + 1);
            return;
        }
}

int Canvas::dropTarget(SkPoint p) const noexcept
{
    for (const Control &control : m_controls)
        if (control.value() && control.hit(p) && control.param >= 0 && Modulatable(control.param))
            return control.param;

    if (const int f { dotAt(p) }; f >= 0)
        return Param::OfFilter(f, Param::FFreq);

    if (m_plugin.view.taps)
    {
        if (const int k { tapAt(p) }; k >= 0)
            return Param::OfTap(k, Param::TTime);
        else if (k == -2)
            return Param::MainTapLevel;
    }
    else if (mainLineAt(p) >= 0)
        return synced() ? Param::Offset : Param::Time;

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
        items.push_back(Menu::Separator());
        items.push_back(Menu::Header(std::string(SourceName(source)) + Format("  %+.0f%%", get(Param::OfSlot(s, Param::SlotAmount)) * 100.0)));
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

void Canvas::addFilter(SkPoint p)
{
    int f { -1 };

    for (int i = 0; i < MaxFilters && f < 0; i++)
        if (!on(Param::OfFilter(i, Param::FUsed)))
            f = i;

    if (f < 0)
        return;

    // Where it's added says what it is: the edges cut, the bottom notches, elsewhere a bell
    const SkRect r { plot() };
    const float u { (p.x() - r.left()) / r.width() };
    Shape shape { Shape::Bell };
    double gain { std::clamp(std::round(dbAt(p.y()) * 2.0) / 2.0, -FilterDb, FilterDb) };

    if (u < 0.08f)
        shape = Shape::HighPass;
    else if (u > 0.92f)
        shape = Shape::LowPass;
    else if (p.y() > r.bottom() - r.height() * 0.16f)
        shape = Shape::Notch;

    using namespace Param;
    m_plugin.change(OfFilter(f, FShape), double(int(shape)));
    m_plugin.change(OfFilter(f, FStyle), 1.0);
    m_plugin.change(OfFilter(f, FFreq), NormFromFreq(std::clamp(freqAt(p.x()), 25.0, 18000.0)));
    m_plugin.change(OfFilter(f, FGain), Resonant(shape) || shape == Shape::Notch ? 0.0 : gain);
    m_plugin.change(OfFilter(f, FQ), Resonant(shape) ? 0.7071 : shape == Shape::Notch ? 2.0 : 1.0);
    m_plugin.change(OfFilter(f, FSlope), 0.0);
    m_plugin.change(OfFilter(f, FPan), 0.0);
    m_plugin.change(OfFilter(f, FActive), 1.0);
    m_plugin.change(OfFilter(f, FUsed), 1.0);
    m_plugin.view.filter = f;
    redraw();
}

void Canvas::removeFilter(int f)
{
    if (f < 0)
        return;

    m_plugin.change(Param::OfFilter(f, Param::FUsed), 0.0);
    retarget([f](int t) { return Param::FilterOf(t) == f ? -1 : t; });

    if (m_plugin.view.filter == f)
    {
        m_plugin.view.filter = -1;

        for (int i = 0; i < MaxFilters; i++)
            if (on(Param::OfFilter(i, Param::FUsed)))
                m_plugin.view.filter = i;
    }

    redraw();
}

void Canvas::filterMenu(int f, SkPoint at)
{
    using namespace Param;
    const Shape shape { Shape(int(get(OfFilter(f, FShape)))) };
    std::vector<Menu::Item> items { Menu::Header(Format("Filter %.0f", f + 1)) };
    items.push_back(Menu::Entry(on(OfFilter(f, FActive)) ? "Switch Off" : "Switch On", 1000));
    items.push_back(Menu::Entry("Remove", 1001));

    if (!slotsOf(OfFilter(f, FFreq)).empty() || !slotsOf(OfFilter(f, FQ)).empty() || !slotsOf(OfFilter(f, FGain)).empty() || !slotsOf(OfFilter(f, FPan)).empty())
        items.push_back(Menu::Entry("Remove Its Modulation", 1002));

    items.push_back(Menu::Separator());
    items.push_back(Menu::Header("Shape"));

    for (int s = 0; s < int(Shape::Count); s++)
        items.push_back(Menu::Entry(ShapeName(Shape(s)), s, int(shape) == s));

    if (Resonant(shape))
    {
        items.push_back(Menu::Separator());
        items.push_back(Menu::Header("Style"));

        for (int s = 0; s < StyleCount; s++)
            items.push_back(Menu::Entry(StyleName(s), 100 + s, int(get(OfFilter(f, FStyle))) == s));

        if (shape != Shape::BandPass)
        {
            items.push_back(Menu::Separator());
            items.push_back(Menu::Header("Slope"));

            for (int s = 0; s < SlopeCount; s++)
                items.push_back(Menu::Entry(Format("%.0f dB/oct", Slopes[s]), 200 + s, int(get(OfFilter(f, FSlope))) == s));
        }
    }

    m_menu.open(std::move(items), at, false, m_w, m_h, [this, f](int id) {
        using namespace Param;

        if (id == 1000)
            m_plugin.change(OfFilter(f, FActive), on(OfFilter(f, FActive)) ? 0.0 : 1.0);
        else if (id == 1001)
            removeFilter(f);
        else if (id == 1002)
            retarget([f](int t) { return FilterOf(t) == f ? -1 : t; });
        else if (id >= 200)
            m_plugin.change(OfFilter(f, FSlope), id - 200);
        else if (id >= 100)
            m_plugin.change(OfFilter(f, FStyle), id - 100);
        else
        {
            // From a resonant shape to a clean one (or back): a sensible Q
            const bool was { Resonant(Shape(int(get(OfFilter(f, FShape))))) }, now { Resonant(Shape(id)) };
            m_plugin.change(OfFilter(f, FShape), id);

            if (was != now)
                m_plugin.change(OfFilter(f, FQ), now ? 0.7071 : 1.0);
        }
    });

    redraw();
}

void Canvas::addTap(double time, double level)
{
    const int n { tapCount() };

    if (n >= ExtraTaps)
        return;

    m_plugin.change(Param::OfTap(n, Param::TTime), std::clamp(time, 0.0, 1.0));
    m_plugin.change(Param::OfTap(n, Param::TLevel), std::clamp(level, 0.0, 1.0));
    m_plugin.change(Param::OfTap(n, Param::TPan), 0.0);
    m_plugin.change(Param::TapCount, n + 1);
    redraw();
}

void Canvas::removeTap(int k)
{
    const int n { tapCount() };

    if (k < 0 || k >= n)
        return;

    // The ones after it move down one
    for (int i = k; i < n - 1; i++)
        for (int p = 0; p < Param::TapParams; p++)
            m_plugin.change(Param::OfTap(i, p), get(Param::OfTap(i + 1, p)));

    retarget([k](int t) {
        const int tap { Param::TapOf(t) };
        return tap == k ? -1 : tap > k ? t - Param::TapParams : t;
    });

    m_plugin.change(Param::TapCount, n - 1);
    redraw();
}

void Canvas::tapMenu(SkRect anchor)
{
    std::vector<Menu::Item> items {
        Menu::Header("Patterns"),
        Menu::Entry("Triplets", 1), Menu::Entry("Dotted Eighths", 2), Menu::Entry("Quarters", 3), Menu::Entry("Rhythmic Eight", 4),
        Menu::Separator(), Menu::Header("All Taps"),
        Menu::Entry("Even Spacing", 10), Menu::Entry("Ramp Up", 11), Menu::Entry("Ramp Down", 12), Menu::Entry("Randomize", 13),
        Menu::Entry("Spread Pan", 14), Menu::Entry("Center Pan", 15), Menu::Entry("Clear", 16),
    };

    openMenu(std::move(items), anchor, [this](int id) {
        using namespace Param;
        auto pattern = [&](std::initializer_list<std::pair<double, double>> taps) {
            int k { 0 };

            for (const auto &[time, level] : taps)
            {
                m_plugin.change(OfTap(k, TTime), time);
                m_plugin.change(OfTap(k, TLevel), level);
                m_plugin.change(OfTap(k, TPan), 0.0);
                k++;
            }

            retarget([k](int t) { return TapOf(t) >= k ? -1 : t; });
            m_plugin.change(TapCount, k);
        };

        const int n { tapCount() };
        std::mt19937 rng { uint32_t(CZTime::Ms()) };

        switch (id)
        {
        case 1: pattern({ { 1.0 / 3.0, 0.7 }, { 2.0 / 3.0, 0.5 } }); break;
        case 2: pattern({ { 0.75, 0.6 } }); break;
        case 3: pattern({ { 0.25, 0.5 }, { 0.5, 0.6 }, { 0.75, 0.5 } }); break;
        case 4: pattern({ { 0.125, 0.35 }, { 0.375, 0.55 }, { 0.5, 0.3 }, { 0.625, 0.45 }, { 0.875, 0.6 } }); break;
        case 10:
            for (int k = 0; k < n; k++)
                m_plugin.change(OfTap(k, TTime), double(k + 1) / double(n + 1));
            break;
        case 11:
        case 12:
        {
            // By time: early taps quiet (up) or loud (down)
            for (int k = 0; k < n; k++)
            {
                const double u { get(OfTap(k, TTime)) };
                m_plugin.change(OfTap(k, TLevel), id == 11 ? 0.15 + 0.75 * u : 0.9 - 0.75 * u);
            }
            break;
        }
        case 13:
            for (int k = 0; k < n; k++)
            {
                m_plugin.change(OfTap(k, TTime), std::uniform_real_distribution<double>(0.05, 0.95)(rng));
                m_plugin.change(OfTap(k, TLevel), std::uniform_real_distribution<double>(0.2, 0.9)(rng));
                m_plugin.change(OfTap(k, TPan), std::uniform_real_distribution<double>(-0.8, 0.8)(rng));
            }
            break;
        case 14:
            for (int k = 0; k < n; k++)
                m_plugin.change(OfTap(k, TPan), k % 2 ? 0.7 : -0.7);
            break;
        case 15:
            for (int k = 0; k < n; k++)
                m_plugin.change(OfTap(k, TPan), 0.0);
            break;
        case 16:
            retarget([](int t) { return TapOf(t) >= 0 ? -1 : t; });
            m_plugin.change(TapCount, 0);
            break;
        default: break;
        }
    });
}

void Canvas::tapTempo()
{
    const UInt64 now { CZTime::Ms() };

    if (!m_taps.empty() && now - m_taps.back() > 2000)
        m_taps.clear();

    m_taps.push_back(now);

    if (m_taps.size() > 6)
        m_taps.erase(m_taps.begin());

    if (m_taps.size() < 2)
        return;

    const double seconds { double(m_taps.back() - m_taps.front()) / 1000.0 / double(m_taps.size() - 1) };

    if (synced())
        m_plugin.change(Param::Offset, std::clamp(seconds / syncedBase(), 0.5, 2.0));
    else
        m_plugin.change(Param::Time, std::clamp(seconds * 1000.0, MinTimeMs, MaxTimeMs));
}

void Canvas::setDelayFromAge(double seconds, int channel)
{
    // The channel's share of the time pan, taken back
    const double pan { get(Param::TimePan) };
    const double factor { 1.0 + 3.0 * std::max(0.0, channel == 0 ? -pan : pan) };
    const double base { seconds / factor };

    if (synced())
    {
        double offset { std::clamp(base / syncedBase(), 0.5, 2.0) };

        // Straight, dotted and triplet catch the pointer
        for (const double snap : { 1.0, 1.5, 2.0 / 3.0 })
            if (std::abs(offset / snap - 1.0) < 0.03)
                offset = snap;

        m_plugin.set(Param::Offset, offset);
    }
    else
        m_plugin.set(Param::Time, std::clamp(base * 1000.0, MinTimeMs, MaxTimeMs));
}

void Canvas::paintStep(SkPoint p)
{
    const SkRect a { stepsArea() };
    const int s { m_plugin.view.source };
    const int steps { std::clamp(int(get(Param::OfLfo(s, Param::LSteps))), 2, Steps) };
    const int i { std::clamp(int((p.x() - a.left()) / a.width() * float(steps)), 0, steps - 1) };
    double v { std::clamp(double((a.centerY() - p.y()) / (a.height() * 0.5f - 6.f)), -1.0, 1.0) };

    if (Shift())
        v = std::round(v * 8.0) / 8.0;

    const int param { Param::OfLfo(s, Param::LStep0 + i) };

    if (param != m_dragParam)
    {
        if (m_dragParam >= 0)
            m_plugin.end(m_dragParam);

        m_dragParam = param;
        m_plugin.begin(param);
    }

    m_plugin.set(param, v);
    redraw();
}

void Canvas::setPad(SkPoint p)
{
    const SkRect a { padArea() };
    using namespace Param;

    if (!on(PadStart + PSlider))
        m_plugin.set(PadStart + PX, std::clamp(double((p.x() - a.left()) / a.width()), 0.0, 1.0));

    m_plugin.set(PadStart + PY, std::clamp(double((a.bottom() - p.y()) / a.height()), 0.0, 1.0));
    redraw();
}

void Canvas::action(int id, SkRect anchor)
{
    ViewSettings &view { m_plugin.view };

    if (id >= IdSource0)
    {
        view.source = id - IdSource0;
        redraw();
        return;
    }

    switch (id)
    {
    case IdTaps:
        view.taps = !view.taps;
        break;
    case IdTapMenu:
        tapMenu(anchor);
        break;
    case IdTapTempo:
        tapTempo();
        break;
    case IdSync:
    {
        std::vector<Menu::Item> items { Menu::Entry("Off (milliseconds)", -1, !synced()), Menu::Separator(), Menu::Header("Note") };

        for (int d = 0; d < DivisionCount; d++)
            items.push_back(Menu::Entry(DivisionNames[d], d, synced() && int(get(Param::Division)) == d));

        openMenu(std::move(items), anchor, [this](int d) {
            if (d < 0)
                m_plugin.change(Param::Sync, 0.0);
            else
            {
                m_plugin.change(Param::Division, d);
                m_plugin.change(Param::Sync, 1.0);
            }
        });
        break;
    }
    case IdRead:
        openMenu({ Menu::Header("Read Mode"), Menu::Entry("Tape (the pitch bends)", 0, !on(Param::Read)), Menu::Entry("Stretch (the pitch holds)", 1, on(Param::Read)) },
                 anchor, [this](int i) { m_plugin.change(Param::Read, i); });
        break;
    case IdPingPong:
    {
        const int now { int(get(Param::PingPongMode)) };
        openMenu({ Menu::Entry("Off", 0, now == 0), Menu::Entry("From the Left", 1, now == 1), Menu::Entry("From the Right", 2, now == 2) }, anchor,
                 [this](int i) { m_plugin.change(Param::PingPongMode, i); });
        break;
    }
    case IdRouting:
    {
        std::vector<Menu::Item> items { Menu::Header("Filter Routing") };

        for (int r = 0; r < int(Routing::Count); r++)
            items.push_back(Menu::Entry(RoutingName(Routing(r)), r, int(get(Param::FilterRouting)) == r));

        openMenu(std::move(items), anchor, [this](int r) { m_plugin.change(Param::FilterRouting, r); });
        break;
    }
    case IdShape:
    case IdStyle:
    case IdSlope:
        if (view.filter >= 0)
            filterMenu(view.filter, { anchor.left(), anchor.bottom() });
        break;
    case IdRemoveFilter:
        removeFilter(view.filter);
        break;
    case IdStepsMinus:
    case IdStepsPlus:
    {
        const int param { Param::OfLfo(view.source, Param::LSteps) };
        m_plugin.change(param, get(param) + (id == IdStepsPlus ? 1.0 : -1.0));
        break;
    }
    case IdLfoPreset:
    {
        const int s { view.source };
        openMenu({ Menu::Header("Shape"), Menu::Entry("Sine", 0), Menu::Entry("Triangle", 1), Menu::Entry("Saw Up", 2), Menu::Entry("Saw Down", 3),
                   Menu::Entry("Square", 4), Menu::Entry("Random Steps", 5), Menu::Entry("Smooth Random", 6), Menu::Entry("Arpeggio", 7) },
                 anchor, [this, s](int shape) {
            using namespace Param;
            std::mt19937 rng { uint32_t(CZTime::Ms()) };
            std::uniform_real_distribution<double> random { -1.0, 1.0 };
            auto set = [&](int steps, double glide, ::Delay::Curve curve, const std::function<double(int)> &value) {
                m_plugin.change(OfLfo(s, LSteps), steps);
                m_plugin.change(OfLfo(s, LGlide), glide);
                m_plugin.change(OfLfo(s, LCurve), double(int(curve)));

                for (int i = 0; i < Steps; i++)
                    m_plugin.change(OfLfo(s, LStep0 + i), i < steps ? value(i) : 0.0);
            };

            switch (shape)
            {
            case 0: set(2, 1.0, ::Delay::Curve::Sine, [](int i) { return i == 0 ? 1.0 : -1.0; }); break;
            case 1: set(2, 1.0, ::Delay::Curve::Linear, [](int i) { return i == 0 ? 1.0 : -1.0; }); break;
            case 2: set(16, 1.0, ::Delay::Curve::Linear, [](int i) { return -1.0 + 2.0 * i / 15.0; }); break;
            case 3: set(16, 1.0, ::Delay::Curve::Linear, [](int i) { return 1.0 - 2.0 * i / 15.0; }); break;
            case 4: set(2, 0.0, ::Delay::Curve::Linear, [](int i) { return i == 0 ? 1.0 : -1.0; }); break;
            case 5: set(8, 0.0, ::Delay::Curve::Linear, [&](int) { return random(rng); }); break;
            case 6: set(8, 1.0, ::Delay::Curve::Sine, [&](int) { return random(rng); }); break;
            default: set(8, 0.1, ::Delay::Curve::Sqrt, [](int i) { static const double notes[8] { -1.0, -0.5, 0.0, 0.5, 1.0, 0.5, 0.0, -0.5 }; return notes[i]; }); break;
            }
        });
        break;
    }
    case IdLfoCurve:
    {
        const int s { view.source };
        std::vector<Menu::Item> items { Menu::Header("Glide Curve") };

        for (int i = 0; i < int(::Delay::Curve::Count); i++)
            items.push_back(Menu::Entry(CurveName(::Delay::Curve(i)), i, int(get(Param::OfLfo(s, Param::LCurve))) == i));

        openMenu(std::move(items), anchor, [this, s](int i) { m_plugin.change(Param::OfLfo(s, Param::LCurve), i); });
        break;
    }
    case IdEgTrigger:
    {
        std::vector<Menu::Item> items { Menu::Header("Trigger") };

        for (int i = 0; i < int(EgTrigger::Count); i++)
            items.push_back(Menu::Entry(EgTriggerName(EgTrigger(i)), i, int(get(Param::EgStart + Param::ETrigger)) == i));

        openMenu(std::move(items), anchor, [this](int i) { m_plugin.change(Param::EgStart + Param::ETrigger, i); });
        break;
    }
    case IdEfTrigger:
        openMenu({ Menu::Header("Trigger"), Menu::Entry("Input", 0, !on(Param::EfStart + Param::FfTrigger)), Menu::Entry("Side Chain", 1, on(Param::EfStart + Param::FfTrigger)) },
                 anchor, [this](int i) { m_plugin.change(Param::EfStart + Param::FfTrigger, i); });
        break;
    case IdMidiInput:
    {
        std::vector<Menu::Item> items { Menu::Header("MIDI Input") };

        for (int i = 0; i < int(MidiInput::Count); i++)
            items.push_back(Menu::Entry(MidiInputName(MidiInput(i)), i, int(get(Param::MidiStart + Param::MInput)) == i));

        openMenu(std::move(items), anchor, [this](int i) { m_plugin.change(Param::MidiStart + Param::MInput, i); });
        break;
    }
    case IdMidiCurve:
    {
        std::vector<Menu::Item> items { Menu::Header("Response") };

        for (int i = 0; i < int(MidiCurve::Count); i++)
            items.push_back(Menu::Entry(MidiCurveName(MidiCurve(i)), i, int(get(Param::MidiStart + Param::MCurve)) == i));

        openMenu(std::move(items), anchor, [this](int i) { m_plugin.change(Param::MidiStart + Param::MCurve, i); });
        break;
    }
    case IdChannel:
        openMenu({ Menu::Entry("Left/Right", 0, !on(Param::ChannelMode)), Menu::Entry("Mid/Side", 1, on(Param::ChannelMode)) }, anchor,
                 [this](int i) { m_plugin.change(Param::ChannelMode, i); });
        break;
    case IdAnalyzer:
        view.analyzer = !view.analyzer;
        break;
    default:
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

    if (!control.enabled && control.kind != Control::Knob)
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

        // A slider jumps to where it's pressed
        if (control.kind == Control::Slider)
        {
            m_dragNorm = std::clamp(double((p.x() - control.rect.left()) / control.rect.width()), 0.0, 1.0);
            m_plugin.set(control.param, Value(control.param, m_dragNorm));
        }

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
    {
        // Sliders follow the pointer horizontally
        bool slider { false };

        for (const Control &control : m_controls)
            if (control.kind == Control::Slider && control.param == m_dragParam)
            {
                slider = true;
                m_plugin.set(m_dragParam, Value(m_dragParam, m_dragNorm + double((p.x() - m_dragFrom.x()) / control.rect.width()) * (fine ? 0.1 : 1.0)));
            }

        if (!slider)
            m_plugin.set(m_dragParam, Value(m_dragParam, m_dragNorm + double(d) / scale));

        redraw();
        return;
    }
    case Drag::Amount:
        m_plugin.set(Param::OfSlot(m_dragSlot, Param::SlotAmount), std::clamp(m_dragNorm + double(d) / scale, -1.0, 1.0));
        redraw();
        return;
    case Drag::Filter:
    {
        using namespace Param;
        const int f { m_dragIndex };
        const SkRect r { plot() };
        const double k { fine ? 0.1 : 1.0 };

        if (m_dragPan)
            m_plugin.set(OfFilter(f, FPan), std::clamp(m_dragNorm2 + double(p.x() - m_dragFrom.x()) / 150.0 * k, -1.0, 1.0));
        else
        {
            const bool lock { Alt() };
            const double dx { double(p.x() - m_dragFrom.x()) / r.width() }, dy { double(p.y() - m_dragFrom.y()) };

            if (!lock || std::abs(dx * r.width()) >= std::abs(dy))
                m_plugin.set(OfFilter(f, FFreq), std::clamp(m_dragNorm + dx * k, 0.0, 1.0));

            if (!lock || std::abs(dx * r.width()) < std::abs(dy))
            {
                const double db { dbAt(fy(m_dragNorm2) + float(dy * k)) };
                const Shape shape { Shape(int(get(OfFilter(f, FShape)))) };

                if (Resonant(shape))
                    m_plugin.set(OfFilter(f, FQ), std::pow(10.0, db / 20.0));
                else if (shape != Shape::Notch)
                    m_plugin.set(OfFilter(f, FGain), std::round(db * 10.0) / 10.0);
            }
        }

        redraw();
        return;
    }
    case Drag::Tap:
    {
        using namespace Param;
        const SkRect a { tapsArea() };
        const int k { m_dragIndex };
        const double level { std::clamp(double((a.bottom() - p.y()) / a.height()), 0.0, 1.0) };

        if (k == -2)
            m_plugin.set(MainTapLevel, level);
        else if (m_dragPan)
            m_plugin.set(OfTap(k, TPan), std::clamp(m_dragNorm2 + double(p.x() - m_dragFrom.x()) / 120.0, -1.0, 1.0));
        else
        {
            double time { std::clamp(double((p.x() - a.left()) / a.width()), 0.0, 1.0) };

            if (fine)
                time = std::round(time * 16.0) / 16.0;

            m_plugin.set(OfTap(k, TTime), time);
            m_plugin.set(OfTap(k, TLevel), level);
        }

        redraw();
        return;
    }
    case Drag::MainTime:
    {
        const SkRect a { tapeArea() };
        setDelayFromAge(std::max(0.001, double((p.x() - a.left()) / a.width()) * m_dragSpan), m_dragIndex);
        redraw();
        return;
    }
    case Drag::Steps:
        paintStep(p);
        return;
    case Drag::Pad:
        setPad(p);
        return;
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

    m_hover = controlAt(p);
    m_hoverDot = plot().makeOutset(10.f, 10.f).contains(p.x(), p.y()) ? dotAt(p) : -1;
    m_hoverTap = m_plugin.view.taps ? tapAt(p) : -1;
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

        using namespace Param;

        switch (m_drag)
        {
        case Drag::Control: m_plugin.end(m_dragParam); break;
        case Drag::Amount: m_plugin.end(OfSlot(m_dragSlot, SlotAmount)); break;
        case Drag::Filter:
            for (int k : { FFreq, FGain, FQ, FPan })
                m_plugin.end(OfFilter(m_dragIndex, k));
            break;
        case Drag::Tap:
            if (m_dragIndex == -2)
                m_plugin.end(MainTapLevel);
            else
                for (int k : { TTime, TLevel, TPan })
                    m_plugin.end(OfTap(m_dragIndex, k));
            break;
        case Drag::MainTime: m_plugin.end(synced() ? Offset : Time); break;
        case Drag::Steps:
            if (m_dragParam >= 0)
                m_plugin.end(m_dragParam);
            break;
        case Drag::Pad:
            m_plugin.end(PadStart + PX);
            m_plugin.end(PadStart + PY);
            break;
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

    auto grab = [this] {
        if (scene())
            scene()->setPointerGrab(this);
    };

    if (e.button == BTN_RIGHT)
    {
        if (const int f { dotAt(p) }; f >= 0 && plot().makeOutset(10.f, 10.f).contains(p.x(), p.y()))
        {
            m_plugin.view.filter = f;

            if (!slotsOf(Param::OfFilter(f, Param::FFreq)).empty() && Alt())
                modulationMenu(Param::OfFilter(f, Param::FFreq), p);
            else
                filterMenu(f, p);

            return;
        }

        if (const int target { dropTarget(p) }; target >= 0)
            modulationMenu(target, p);
        else if (const int k { m_plugin.view.taps ? tapAt(p) : -1 }; k >= 0)
                openMenu({ Menu::Header(Format("Tap %.0f", k + 2)), Menu::Entry("Center Pan", 1), Menu::Entry("Remove", 2) }, SkRect::MakeXYWH(p.x(), p.y(), 1.f, 1.f),
                         [this, k](int id) {
                    if (id == 1)
                        m_plugin.change(Param::OfTap(k, Param::TPan), 0.0);
                    else
                        removeTap(k);
                });

        return;
    }

    if (e.button != BTN_LEFT)
        return;

    if (const int index { controlAt(p) }; index >= 0)
    {
        press(m_controls[size_t(index)], p);
        return;
    }

    // The filter display
    if (plot().makeOutset(10.f, 10.f).contains(p.x(), p.y()))
    {
        using namespace Param;

        if (const int f { dotAt(p) }; f >= 0)
        {
            m_plugin.view.filter = f;

            if (Alt() && !Ctrl())
            {
                m_plugin.change(OfFilter(f, FActive), on(OfFilter(f, FActive)) ? 0.0 : 1.0);
                redraw();
                return;
            }

            if (DoubleClick(m_lastPress, CZTime::Ms()))
            {
                m_plugin.change(OfFilter(f, FActive), on(OfFilter(f, FActive)) ? 0.0 : 1.0);
                redraw();
                return;
            }

            m_drag = Drag::Filter;
            m_dragIndex = f;
            m_dragPan = Ctrl();
            m_dragFrom = p;
            m_dragNorm = get(OfFilter(f, FFreq));
            m_dragNorm2 = m_dragPan ? get(OfFilter(f, FPan)) : dotDb(f);

            for (int k : { FFreq, FGain, FQ, FPan })
                m_plugin.begin(OfFilter(f, k));

            grab();
            redraw();
            return;
        }

        if (DoubleClick(m_lastPress, CZTime::Ms()) || Ctrl())
            addFilter(p);
        else
        {
            m_plugin.view.filter = -1;
            redraw();
        }

        return;
    }

    // The delay display
    if (delayRect().contains(p.x(), p.y()))
    {
        if (m_plugin.view.taps)
        {
            using namespace Param;
            const int k { tapAt(p) };

            if (k == -2)
            {
                if (Alt())
                    m_plugin.change(MainTapOn, on(MainTapOn) ? 0.0 : 1.0);
                else
                {
                    m_drag = Drag::Tap;
                    m_dragIndex = -2;
                    m_plugin.begin(MainTapLevel);
                    grab();
                }

                redraw();
                return;
            }

            if (k >= 0)
            {
                if (Alt())
                {
                    removeTap(k);
                    return;
                }

                m_drag = Drag::Tap;
                m_dragIndex = k;
                m_dragPan = Ctrl();
                m_dragFrom = p;
                m_dragNorm2 = get(OfTap(k, TPan));

                for (int t : { TTime, TLevel, TPan })
                    m_plugin.begin(OfTap(k, t));

                grab();
                redraw();
                return;
            }

            if (DoubleClick(m_lastPress, CZTime::Ms()) && tapsArea().contains(p.x(), p.y()))
            {
                const SkRect a { tapsArea() };
                addTap((p.x() - a.left()) / a.width(), (a.bottom() - p.y()) / a.height());
            }

            return;
        }

        if (const int ch { mainLineAt(p) }; ch >= 0)
        {
            m_drag = Drag::MainTime;
            m_dragIndex = ch;
            m_dragSpan = spanSeconds();
            m_plugin.begin(synced() ? Param::Offset : Param::Time);
            grab();
            redraw();
        }

        return;
    }

    // The XLFO's steps, the pad
    const int s { m_plugin.view.source };

    if (s <= 1 && stepsArea().contains(p.x(), p.y()))
    {
        m_drag = Drag::Steps;
        m_dragParam = -1;
        paintStep(p);
        grab();
        return;
    }

    if (s == 5 && padArea().contains(p.x(), p.y()))
    {
        m_drag = Drag::Pad;
        m_plugin.begin(Param::PadStart + Param::PX);
        m_plugin.begin(Param::PadStart + Param::PY);
        setPad(p);
        grab();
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
    auto nudge = [&](int param, double amount) {
        m_plugin.change(param, Value(param, Norm(param, get(param)) + steps * amount * (fine ? 0.1 : 1.0)));
    };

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
                nudge(control.param, Info(control.param).stepped ? 1.0 / std::max(1.0, Info(control.param).max - Info(control.param).min) / (fine ? 0.1 : 1.0) : 0.02);
        }

        redraw();
        return;
    }

    // A filter's dot: Q (low and high pass: the slope), Ctrl: gain
    if (const int f { dotAt(p) }; f >= 0 && plot().makeOutset(10.f, 10.f).contains(p.x(), p.y()))
    {
        using namespace Param;
        const Shape shape { Shape(int(get(OfFilter(f, FShape)))) };

        if (Ctrl() && !Resonant(shape))
            m_plugin.change(OfFilter(f, FGain), get(OfFilter(f, FGain)) + steps * (fine ? 0.1 : 0.5));
        else if ((shape == Shape::LowPass || shape == Shape::HighPass) && !Ctrl())
            m_plugin.change(OfFilter(f, FSlope), get(OfFilter(f, FSlope)) + (steps > 0.0 ? 1.0 : -1.0));
        else
            nudge(OfFilter(f, FQ), 0.03);

        m_plugin.view.filter = f;
        redraw();
        return;
    }

    // A tap: its pan
    if (m_plugin.view.taps)
    {
        if (const int k { tapAt(p) }; k >= 0)
        {
            m_plugin.change(Param::OfTap(k, Param::TPan), get(Param::OfTap(k, Param::TPan)) + steps * (fine ? 0.01 : 0.1));
            redraw();
        }

        return;
    }

    // The tape: the delay time
    if (tapeArea().contains(p.x(), p.y()))
    {
        nudge(synced() ? Param::Offset : Param::Time, 0.01);
        redraw();
    }
}

void Canvas::pointerLeaveEvent(const CZPointerLeaveEvent &e)
{
    AKBakeable::pointerLeaveEvent(e);
    m_hover = m_hoverDot = m_hoverTap = -1;
    redraw();
}

void Canvas::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    AKBakeable::keyboardKeyEvent(e);

    if (!e.isPressed)
        return;

    if ((e.code == KEY_DELETE || e.code == KEY_BACKSPACE) && m_plugin.view.filter >= 0)
        removeFilter(m_plugin.view.filter);
    else if (e.code == KEY_ESC)
    {
        m_menu.close();
        redraw();
    }
}

}
