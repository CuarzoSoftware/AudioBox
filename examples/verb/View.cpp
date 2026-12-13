/*
 * AudioBox Verb: the user interface, made with Kay (one node drawn with Skia), laid out like FabFilter
 * Pro-R 2:
 *
 * [ STYLE ▾   CHARACTER  BRIGHTNESS   ( SPACE )   DECAY RATE  DISTANCE  THICKNESS  WIDTH  DUCKING  GATE  FREEZE ]
 * [ PREDELAY                          Hall 1.41 s                                                        MIX    ]
 * [ the display: the spectrum, the decay rate EQ (blue, ×¼ … ×4) and the post EQ (yellow, dB)               ]
 * [ Analyzer ▾  Post EQ ±18 dB ▾  Auto Gain                                    In  Out  Pan  Bypass          ]
 *
 * The display: click the blue line to add a decay rate band there, double click elsewhere to add a
 * post EQ band. Drag a band's dot (Shift: finer), the wheel over it for its Q (a cut's slope), Alt
 * click to switch it off, right click for its shape, Delete to remove the selected one. The reverb's
 * spectrum falls as fast as the reverb decays at each frequency.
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
#include <cmath>
#include <functional>
#include <string>
#include <vector>

using namespace CZ;

namespace Verb
{

using namespace AB;

namespace
{

constexpr double Pi { 3.14159265358979323846 };

/* Colors */
constexpr SkColor Top { 0xFF22252B }, Bottom { 0xFF141619 };
constexpr SkColor DisplayTop { 0xFF1A1D24 }, DisplayBottom { 0xFF0E1013 };
constexpr SkColor Grid { 0x10FFFFFF }, GridLabel { 0xFF5C626C };
constexpr SkColor TextBright { 0xFFE4E6EA }, TextDim { 0xFF8A8F98 }, TextFaint { 0xFF5A5F68 };
constexpr SkColor Button { 0xFF2C3037 }, ButtonHover { 0xFF393E46 };
constexpr SkColor BarColor { 0xFF15171A }, Off { 0xFFFF5A5A };
constexpr SkColor DecayColor { 0xFF4CA6FF }, PostColor { 0xFFFFC94A }, SpaceColor { 0xFFFFC94A };
constexpr SkColor KnobColor { 0xFF8DB9FF }, FreezeColor { 0xFF7FE3FF };

constexpr float BarHeight { 30.f }, KnobArea { 186.f }, FreqStrip { 18.f };
constexpr double DecayRange { 2.2 }; // log2 at the display's edges (×¼ … ×4 inside)

enum Id { IdStyle, IdSync, IdAnalyzer, IdRange, IdSpace, IdPredelay };

struct Control
{
    enum Kind { Knob, Toggle, Button, BarButton, BarValue };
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
        if (kind == Knob)
            return SkPoint::Distance(p, center) <= radius + 2.f;

        return rect.contains(p.x(), p.y());
    }

    bool value() const noexcept { return kind == Knob || kind == BarValue; }
};

double GainDb(float gain) noexcept { return gain > 1e-10f ? 20.0 * std::log10(double(gain)) : -200.0; }

/// A band of either EQ: which (decay rate or post) and its index.
struct Node
{
    enum Kind { None, Decay, Post };
    Kind kind { None };
    int index { -1 };
    bool operator==(const Node &o) const noexcept { return kind == o.kind && (kind == None || index == o.index); }
    bool operator!=(const Node &o) const noexcept { return !(*this == o); }
};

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
    enum class Drag { None, Control, Node };

    void redraw() noexcept { addChange(CHRedraw); }
    SkPoint pointer() const noexcept;
    void tick() noexcept;
    void analyze(double dt) noexcept;
    double get(int param) const noexcept { return m_plugin.params.get(param); }
    Settings settings() const noexcept { return m_plugin.params.settings(); }
    double range() const noexcept { return EqRangeDb[std::clamp(m_plugin.view.eqRange, 0, EqRanges - 1)]; }

    /* Geometry */
    void arrange() noexcept;
    SkRect display() const noexcept { return SkRect::MakeLTRB(0.f, KnobArea, m_w, m_h - BarHeight); }
    SkRect plot() const noexcept;
    float x(double freq) const noexcept;
    double freqAt(float x) const noexcept;
    float decayY(double log2) const noexcept;
    double decayAt(float y) const noexcept;
    float postY(double db) const noexcept;
    double postAt(float y) const noexcept;
    float analyzerY(double db) const noexcept;
    SkPoint nodePoint(Node node) const noexcept;
    Node nodeAt(SkPoint p) const noexcept;
    bool onDecayCurve(SkPoint p) const noexcept;

    /* Drawing */
    void draw(SkCanvas &c);
    void drawDisplay(SkCanvas &c);
    void drawControl(SkCanvas &c, const Control &control, bool hot);

    /* Editing */
    int controlAt(SkPoint p) const noexcept;
    void press(const Control &control, SkPoint p);
    void action(int id, SkRect anchor);
    void openMenu(std::vector<Menu::Item> items, SkRect anchor, std::function<void(int)> pick);
    Node createDecay(double freq, double log2) noexcept;
    Node createPost(double freq, double db) noexcept;
    void remove(Node node) noexcept;
    void nodeMenu(Node node, SkPoint at);
    void beginNodeDrag(Node node, SkPoint p) noexcept;

    Plugin &m_plugin;
    CZTimer m_timer;
    float m_w { 0.f }, m_h { 0.f };
    std::vector<Control> m_controls;

    /* Meters and the analyzer */
    float m_out[2] { -200.f, -200.f };
    UInt64 m_lastTick { 0 };
    PFFFT_Setup *m_fft { nullptr };
    int m_fftSize { 0 };
    float *m_fftIn { nullptr }, *m_fftOut { nullptr }, *m_fftWork { nullptr };
    std::vector<float> m_window, m_back, m_front;
    uint32_t m_lastWritten { 0 };
    static constexpr float Step { 2.f };

    /* Interaction */
    int m_hover { -1 };
    Node m_hoverNode, m_selected;
    float m_hoverX { -1.f };
    Drag m_drag { Drag::None };
    int m_dragParam { -1 };
    Node m_dragNode;
    SkPoint m_dragFrom {};
    double m_dragNorm { 0.0 }, m_dragFreq { 0.0 }, m_dragY { 0.0 };
    UInt64 m_lastPress { 0 }, m_lastPlotPress { 0 };
    SkPoint m_lastPressAt {};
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
    layout().setMinHeight(480.f);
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
        engine.inPeak[c].exchange(0.f, std::memory_order_relaxed);
        const float out { float(GainDb(engine.outPeak[c].exchange(0.f, std::memory_order_relaxed))) };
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
    const int mode { m_plugin.view.analyzer };

    if (columns < 2)
        return;

    if (int(m_back.size()) != columns)
    {
        m_back.assign(size_t(columns), -200.f);
        m_front.assign(size_t(columns), -200.f);
    }

    if (mode == 0)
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
    const double binHz { rate / size };
    const Settings s { settings() };
    std::vector<float> levels(size_t(columns), -200.f);

    // @p decaying: it falls as fast as the reverb decays there (60 dB per T60), else 36 dB/s
    auto spectrum = [&](const float *ring, std::vector<float> &shown, bool decaying) {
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
            const double fall { decaying ? std::min(60.0 / T60(s, freqAt(r.left() + float(i) * Step)), 120.0) * dt : 36.0 * dt };
            value = target > value ? target : std::max(target, value - float(fall));
        }
    };

    spectrum(mode == 1 ? engine.wetRing : engine.preRing, m_back, mode == 1);
    spectrum(engine.postRing, m_front, false);
}

/* -------------------------------------------- Geometry ------------------------------------------- */

SkRect Canvas::plot() const noexcept
{
    const SkRect d { display() };
    return SkRect::MakeLTRB(42.f, d.top() + 12.f, d.right() - 62.f, d.bottom() - FreqStrip - 4.f);
}

float Canvas::x(double freq) const noexcept
{
    const SkRect r { plot() };
    return r.left() + float(std::log(std::max(freq, 1.0) / 20.0) / std::log(1000.0)) * r.width();
}

double Canvas::freqAt(float px) const noexcept
{
    const SkRect r { plot() };
    return 20.0 * std::pow(1000.0, double((px - r.left()) / r.width()));
}

float Canvas::decayY(double log2) const noexcept
{
    const SkRect r { plot() };
    return r.centerY() - float(log2 / DecayRange) * r.height() * 0.5f;
}

double Canvas::decayAt(float y) const noexcept
{
    const SkRect r { plot() };
    return double((r.centerY() - y) / (r.height() * 0.5f)) * DecayRange;
}

float Canvas::postY(double db) const noexcept
{
    const SkRect r { plot() };
    return r.centerY() - float(db / (range() * 1.1)) * r.height() * 0.5f;
}

double Canvas::postAt(float y) const noexcept
{
    const SkRect r { plot() };
    return double((r.centerY() - y) / (r.height() * 0.5f)) * range() * 1.1;
}

float Canvas::analyzerY(double db) const noexcept
{
    const SkRect r { plot() };
    return r.top() + float((6.0 - db) / 96.0) * r.height();
}

SkPoint Canvas::nodePoint(Node node) const noexcept
{
    const SkRect r { plot() };

    if (node.kind == Node::Decay)
    {
        const DecayBand b { m_plugin.params.decayBand(node.index) };
        const double l2 { b.shape == DecayShape::Notch ? std::log2(MinRate) : std::log2(b.rate) };
        return { std::clamp(x(b.freq), r.left(), r.right()), std::clamp(decayY(l2), r.top() + 5.f, r.bottom() - 5.f) };
    }

    const EQ::Band b { m_plugin.params.postBand(node.index) };
    const double gain { EQ::HasGain(b.shape) ? b.gain : 0.0 };
    return { std::clamp(x(b.freq), r.left(), r.right()), std::clamp(postY(gain), r.top() + 5.f, r.bottom() - 5.f) };
}

Node Canvas::nodeAt(SkPoint p) const noexcept
{
    if (!plot().makeOutset(8.f, 8.f).contains(p.x(), p.y()))
        return {};

    Node best;
    float bestDistance { 10.f };

    auto consider = [&](Node node) {
        float d { SkPoint::Distance(p, nodePoint(node)) };

        if (node == m_selected)
            d -= 2.f; // The selected one wins ties

        if (d < bestDistance)
        {
            best = node;
            bestDistance = d;
        }
    };

    for (int b = 0; b < PostBands; b++)
        if (m_plugin.params.postBand(b).used)
            consider({ Node::Post, b });

    for (int b = 0; b < DecayBands; b++)
        if (m_plugin.params.decayBand(b).used)
            consider({ Node::Decay, b });

    return best;
}

bool Canvas::onDecayCurve(SkPoint p) const noexcept
{
    if (!plot().contains(p.x(), p.y()))
        return false;

    return std::abs(decayY(DecayEqLog2(settings(), freqAt(p.x()))) - p.y()) < 7.f;
}

void Canvas::arrange() noexcept
{
    m_controls.clear();

    if (m_w <= 0.f)
        return;

    const Settings s { settings() };

    auto knob = [&](int param, const char *name, float cx, float cy, float radius, SkColor color, bool enabled = true, int id = -1) {
        Control k { Control::Knob, param, id };
        k.center = { cx, cy };
        k.radius = radius;
        k.rect = SkRect::MakeLTRB(cx - radius, cy - radius, cx + radius, cy + radius);
        k.name = name;
        k.color = color;
        k.enabled = enabled;
        m_controls.push_back(k);
    };

    auto toggle = [&](int param, const std::string &name, SkRect rect, SkColor color) {
        Control t { Control::Toggle, param };
        t.rect = rect;
        t.name = name;
        t.on = get(param) > 0.5;
        t.color = color;
        m_controls.push_back(t);
    };

    auto button = [&](int id, const std::string &name, SkRect rect) {
        Control t { Control::Button, -1, id };
        t.rect = rect;
        t.name = name;
        t.menu = true;
        m_controls.push_back(t);
    };

    /* The knobs */
    {
        enum Col { CStyle, CCharacter, CBrightness, CSpace, CDecay, CDistance, CThickness, CWidth, CDucking, CGate, CMix, CCount };
        const float widths[CCount] { 130.f, 78.f, 78.f, 140.f, 78.f, 78.f, 78.f, 78.f, 78.f, 84.f, 96.f };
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
        constexpr float cy { 106.f }, r { 22.f };

        button(IdStyle, StyleName(s.style), SkRect::MakeXYWH(x0[CStyle] + 4.f, 20.f, cw[CStyle] - 8.f, 28.f));

        if (s.sync > 0)
            knob(Param::PredelayOffset, "PREDELAY", mid(CStyle), cy + 4.f, 20.f, KnobColor, true, IdPredelay);
        else
            knob(Param::Predelay, "PREDELAY", mid(CStyle), cy + 4.f, 20.f, KnobColor, true, IdPredelay);

        Control sync { Control::Button, -1, IdSync };
        sync.rect = SkRect::MakeXYWH(mid(CStyle) - 40.f, 156.f, 80.f, 20.f);
        sync.name = std::string("Sync ") + SyncNames[std::clamp(s.sync, 0, SyncCount - 1)];
        sync.menu = true;
        m_controls.push_back(sync);

        knob(Param::Character, "CHARACTER", mid(CCharacter), cy, r, KnobColor);
        knob(Param::Brightness, "BRIGHTNESS", mid(CBrightness), cy, r, KnobColor);
        knob(Param::Space, "SPACE", mid(CSpace), 92.f, 46.f, SpaceColor, true, IdSpace);
        knob(Param::DecayRate, "DECAY RATE", mid(CDecay), cy, r, KnobColor);
        knob(Param::Distance, "DISTANCE", mid(CDistance), cy, r, KnobColor);
        knob(Param::Thickness, "THICKNESS", mid(CThickness), cy, r, KnobColor);
        knob(Param::Width, "WIDTH", mid(CWidth), cy, r, KnobColor);
        knob(Param::Ducking, "DUCKING", mid(CDucking), cy, r, KnobColor);
        toggle(Param::AutoGate, "Auto Gate", SkRect::MakeXYWH(x0[CGate] + 4.f, 20.f, cw[CGate] - 8.f, 24.f), DecayColor);
        knob(Param::GateHold, "HOLD", mid(CGate), cy + 4.f, 18.f, KnobColor, s.autoGate);
        toggle(Param::Freeze, "Freeze", SkRect::MakeXYWH(x0[CMix] + 4.f, 20.f, cw[CMix] - 8.f, 24.f), FreezeColor);
        knob(Param::Mix, "MIX", mid(CMix), cy + 4.f, 24.f, 0xFFDDE2EA);
    }

    /* The bar */
    {
        const float y { m_h - BarHeight + 4.f }, h { BarHeight - 8.f };
        float left { 8.f }, right { m_w - 8.f };

        auto bar = [&](Control::Kind kind, int param, int id, const std::string &name, float width, bool fromRight, bool menu = false) {
            Control b { kind, param, id };
            b.rect = fromRight ? SkRect::MakeLTRB(right - width, y, right, y + h) : SkRect::MakeXYWH(left, y, width, h);
            b.name = name;
            b.menu = menu;
            b.on = kind == Control::BarButton && param >= 0 && get(param) > 0.5;
            m_controls.push_back(b);

            if (fromRight)
                right -= width + 4.f;
            else
                left += width + 4.f;
        };

        bar(Control::BarButton, -1, IdAnalyzer, std::string("Analyzer: ") + AnalyzerNames[std::clamp(m_plugin.view.analyzer, 0, AnalyzerModes - 1)], 168.f, false, true);
        bar(Control::BarButton, -1, IdRange, Format("Post EQ ±%.0f dB", range()), 136.f, false, true);
        bar(Control::BarButton, Param::PostAutoGain, -1, "Auto Gain", 84.f, false);

        bar(Control::BarButton, Param::Bypass, -1, "Bypass", 84.f, true);
        bar(Control::BarValue, Param::OutputPan, -1, "Pan", 100.f, true);
        bar(Control::BarValue, Param::OutputGain, -1, "Out", 104.f, true);
        bar(Control::BarValue, Param::InputGain, -1, "In", 100.f, true);
    }
}

/* -------------------------------------------- Drawing -------------------------------------------- */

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

    m_menu.draw(c, DecayColor);
}

void Canvas::drawDisplay(SkCanvas &c)
{
    const SkRect d { display() }, r { plot() };
    const Settings s { settings() };
    SkPaint p;
    p.setAntiAlias(true);

    {
        SkPaint bg;
        const SkPoint pts[2] { { 0.f, d.top() }, { 0.f, d.bottom() } };
        const SkColor colors[2] { DisplayTop, DisplayBottom };
        bg.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawRect(d, bg);
        p.setColor(0x14FFFFFF);
        c.drawRect(SkRect::MakeLTRB(d.left(), d.top(), d.right(), d.top() + 1.f), p);
    }

    /* The grid: frequencies, the decay rate's scale (left) and the post EQ's (right) */
    const SkFont small { Font(9.5f) };

    for (const double f : { 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0 })
    {
        p.setColor(Grid);
        c.drawRect(SkRect::MakeLTRB(x(f), r.top(), x(f) + 1.f, r.bottom()), p);
        Text(c, f >= 1000.0 ? Format("%.0fk", f / 1000.0) : Format("%.0f", f), x(f), r.bottom() + 15.f, small, GridLabel, 0);
    }

    for (const double l2 : { -2.0, -1.0, 0.0, 1.0, 2.0 })
    {
        const float y { decayY(l2) };
        p.setColor(l2 == 0.0 ? 0x22FFFFFF : Grid);
        c.drawRect(SkRect::MakeLTRB(r.left(), y, r.right(), y + 1.f), p);
        const char *label { l2 == -2.0 ? "25%" : l2 == -1.0 ? "50%" : l2 == 0.0 ? "100%" : l2 == 1.0 ? "200%" : "400%" };
        Text(c, label, r.left() - 6.f, y + 3.5f, small, Alpha(DecayColor, 0.7f), 1);
    }

    for (const double db : { -range(), -range() / 2.0, 0.0, range() / 2.0, range() })
        Text(c, db == 0.0 ? std::string("0 dB") : Format("%+.0f", db), r.right() + 6.f, postY(db) + 3.5f, small, Alpha(PostColor, 0.7f));

    /* The analyzer: the reverb (or the input) filled, the output as a line */
    if (m_plugin.view.analyzer > 0 && m_back.size() >= 2)
    {
        SkPathBuilder fill, line;
        fill.moveTo(r.left(), r.bottom());

        for (size_t i = 0; i < m_back.size(); i++)
        {
            const float px { std::min(r.left() + float(i) * Step, r.right()) };
            fill.lineTo(px, std::clamp(analyzerY(m_back[i]), r.top(), r.bottom()));
            const float y { std::clamp(analyzerY(m_front[i]), r.top(), r.bottom()) };

            if (i == 0)
                line.moveTo(px, y);
            else
                line.lineTo(px, y);
        }

        fill.lineTo(r.right(), r.bottom());
        fill.close();
        const SkColor back { m_plugin.view.analyzer == 1 ? Alpha(PostColor, 0.16f) : 0x22A8B0BC };
        p.setColor(back);
        c.drawPath(fill.detach(), p);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.f);
        p.setColor(0x66FFFFFF);
        c.drawPath(line.detach(), p);
        p.setStyle(SkPaint::kFill_Style);
    }

    /* The decay: what the reverb does (Brightness included, faint) and the EQ (its bands) */
    auto curve = [&](const std::function<float(double)> &y) {
        SkPathBuilder path;

        for (float px = r.left(); px <= r.right() + 0.5f; px += 2.f)
        {
            const float py { std::clamp(y(freqAt(px)), r.top() + 1.f, r.bottom() - 1.f) };

            if (px == r.left())
                path.moveTo(px, py);
            else
                path.lineTo(px, py);
        }

        return path.detach();
    };

    bool anyDecay { false }, anyPost { false };

    for (const DecayBand &b : s.decay)
        anyDecay |= b.active();

    for (const EQ::Band &b : s.post)
        anyPost |= b.active();

    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1.25f);
    p.setColor(Alpha(DecayColor, 0.35f));
    c.drawPath(curve([&](double f) { return decayY(std::log2(T60(s, f) / DecaySeconds(s))); }), p);

    p.setStrokeWidth(2.f);
    p.setColor(anyDecay ? DecayColor : Alpha(DecayColor, 0.55f));
    c.drawPath(curve([&](double f) { return decayY(DecayEqLog2(s, f)); }), p);

    p.setColor(anyPost ? PostColor : Alpha(PostColor, 0.35f));
    c.drawPath(curve([&](double f) { return postY(PostEqDb(s, f)); }), p);
    p.setStyle(SkPaint::kFill_Style);

    /* The bands' dots */
    std::string info;
    SkPoint infoAt {};
    SkColor infoColor { TextBright };

    auto dot = [&](Node node, bool used, bool enabled, SkColor color, const std::string &text) {
        if (!used)
            return;

        const SkPoint at { nodePoint(node) };
        const bool hot { node == m_hoverNode || node == m_selected || (m_drag == Drag::Node && node == m_dragNode) };
        p.setColor(enabled ? color : 0xFF6A6F78);
        c.drawCircle(at, hot ? 7.f : 6.f, p);
        p.setColor(0xFF101216);
        c.drawCircle(at, hot ? 4.5f : 3.5f, p);

        if (hot && (info.empty() || node == m_hoverNode))
        {
            info = text;
            infoAt = at;
            infoColor = color;
        }
    };

    for (int b = 0; b < PostBands; b++)
    {
        const EQ::Band band { s.post[b] };
        const std::string text { std::string("Post EQ  ") + EQ::ShapeName(band.shape) + "  " + FreqLabel(band.freq)
                                 + (EQ::HasGain(band.shape) ? Format("  %+.1f dB", band.gain) : std::string())
                                 + (EQ::HasSlope(band.shape) ? Format("  %.0f dB/oct", EQ::Slopes[band.slope]) : Format("  Q %.2f", band.q)) };
        dot({ Node::Post, b }, band.used, band.enabled, PostColor, text);
    }

    for (int b = 0; b < DecayBands; b++)
    {
        const DecayBand band { s.decay[b] };
        const std::string text { std::string("Decay rate  ") + DecayShapeName(band.shape) + "  " + FreqLabel(band.freq)
                                 + (band.shape == DecayShape::Notch ? std::string() : Format("  %.0f%%", band.rate * 100.0))
                                 + Format("  Q %.2f", band.q) };
        dot({ Node::Decay, b }, band.used, band.enabled, DecayColor, text);
    }

    if (!info.empty())
    {
        const SkFont font { Font(10.5f) };
        const float w { TextWidth(info, font) + 16.f };
        const float left { std::clamp(infoAt.x() - w * 0.5f, r.left() + 2.f, r.right() - w - 2.f) };
        const float top { infoAt.y() - 34.f < r.top() ? infoAt.y() + 14.f : infoAt.y() - 34.f };
        p.setColor(0xE6202329);
        c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(left, top, w, 20.f), 5.f, 5.f), p);
        Text(c, info, left + 8.f, top + 14.f, font, infoColor);
    }

    /* Readouts: the decay where the pointer is, the state of freeze, ducking and the gate */
    const SkFont label { Font(10.5f) };

    if (m_hoverX >= r.left() && m_hoverX <= r.right() && info.empty())
    {
        const double f { freqAt(m_hoverX) }, t { T60(s, f) };
        Text(c, FreqLabel(f) + Format(t < 1.0 ? "   decay %.0f ms" : "   decay %.2f s", t < 1.0 ? t * 1000.0 : t), r.left() + 8.f, r.top() + 14.f, label, TextDim);
        p.setColor(0x18FFFFFF);
        c.drawRect(SkRect::MakeLTRB(m_hoverX, r.top(), m_hoverX + 1.f, r.bottom()), p);
    }

    float status { r.right() - 8.f };

    auto badge = [&](const std::string &text, SkColor color) {
        const SkFont font { Font(10.f, true) };
        const float w { TextWidth(text, font) + 14.f };
        p.setColor(Alpha(color, 0.18f));
        c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(status - w, r.top() + 2.f, status, r.top() + 20.f), 5.f, 5.f), p);
        Text(c, text, status - w * 0.5f, r.top() + 15.f, font, color, 0);
        status -= w + 6.f;
    };

    if (s.freeze)
        badge("FROZEN", FreezeColor);

    if (s.autoGate)
        badge(m_plugin.engine.gateOpen.load(std::memory_order_relaxed) ? "GATE OPEN" : "GATE CLOSED", DecayColor);

    if (s.ducking > 0.0)
    {
        const float duck { m_plugin.engine.duckDb.load(std::memory_order_relaxed) };
        badge(Format("DUCK %.1f dB", std::min(0.0, double(duck))), TextDim);
    }

    if (!anyDecay && !anyPost && m_hoverNode.kind == Node::None && m_drag == Drag::None)
        Text(c, "Click the blue line to shape the decay  ·  double click to add a post EQ band", r.centerX(), r.bottom() - 12.f, label, TextFaint, 0);

    /* The output meter */
    {
        const SkRect m { SkRect::MakeLTRB(d.right() - 18.f, r.top(), d.right() - 6.f, r.bottom()) };
        auto meterY = [&](double db) { return m.bottom() - float(std::clamp((db + 60.0) / 66.0, 0.0, 1.0)) * m.height(); };
        p.setColor(0xFF0B0C0E);
        c.drawRect(m, p);

        for (int ch = 0; ch < 2; ch++)
        {
            const float left { m.left() + 1.f + float(ch) * 5.5f };
            const float y { meterY(m_out[ch]) };
            p.setColor(m_out[ch] > 0.f ? Off : 0xFF8FD6A0);
            c.drawRect(SkRect::MakeLTRB(left, y, left + 4.5f, m.bottom() - 1.f), p);
        }

        for (const double db : { 0.0, -12.0, -24.0, -48.0 })
        {
            p.setColor(0x30FFFFFF);
            c.drawRect(SkRect::MakeLTRB(m.left() - 3.f, meterY(db), m.left(), meterY(db) + 1.f), p);
        }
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
        Text(c, control.name, at.x(), at.y() - r - 8.f, small, control.enabled ? TextDim : TextFaint, 0);
        const SkColor valueColor { control.enabled ? (hot ? TextBright : 0xFFC4C8CF) : TextFaint };

        if (control.id == IdSpace)
        {
            // The room, and the decay time it gives (in yellow, Decay Rate included)
            const Settings s { settings() };
            const double t { DecaySeconds(s) };
            Text(c, RoomName(s.space), at.x(), at.y() + r + 17.f, Font(12.f, true), valueColor, 0);
            Text(c, Format(t < 1.0 ? "%.0f ms" : "%.2f s", t < 1.0 ? t * 1000.0 : t), at.x(), at.y() + r + 32.f, Font(11.5f, true), SpaceColor, 0);
            break;
        }

        std::string text { ValueText(control.param, value) };

        if (control.id == IdPredelay && control.param == Param::PredelayOffset)
        {
            const Settings s { settings() };
            text = Format("%.0f ms", PredelayMs(s, m_plugin.engine.tempo.load(std::memory_order_relaxed)));
        }

        Text(c, text, at.x(), at.y() + r + 14.f, Font(10.5f), valueColor, 0);
        break;
    }
    case Control::Toggle:
    {
        const SkRect r { control.rect };
        p.setColor(control.on ? Alpha(control.color, 0.24f) : hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 6.f, 6.f), p);
        Text(c, control.name, r.centerX(), r.centerY() + 4.f, font, control.on ? control.color : TextBright, 0);
        break;
    }
    case Control::Button:
    {
        const SkRect r { control.rect };
        p.setColor(hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 6.f, 6.f), p);
        Text(c, control.name, r.left() + 10.f, r.centerY() + (control.id == IdStyle ? 5.f : 4.f),
             control.id == IdStyle ? Font(13.5f, true) : Font(10.5f), control.id == IdStyle ? TextBright : TextDim);
        DrawIcon(c, Icon::Down, r.right() - 12.f, r.centerY(), 3.f, TextDim);
        break;
    }
    case Control::BarButton:
    case Control::BarValue:
    {
        const SkRect r { control.rect };
        const bool bypass { control.param == Param::Bypass };
        p.setColor(control.on ? Alpha(bypass ? Off : DecayColor, 0.22f) : hot ? ButtonHover : 0x00000000);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        const std::string text { control.kind == Control::BarValue ? control.name + " " + ValueText(control.param, value) : control.name };
        const SkColor color { control.on ? (bypass ? 0xFFFF7A7A : DecayColor) : TextBright };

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

void Canvas::action(int id, SkRect anchor)
{
    switch (id)
    {
    case IdStyle:
    {
        std::vector<Menu::Item> items { Menu::Header("Style") };

        for (int st = 0; st < int(Style::Count); st++)
            items.push_back(Menu::Entry(StyleName(Style(st)), st, int(get(Param::StyleParam)) == st));

        openMenu(std::move(items), anchor, [this](int st) { m_plugin.change(Param::StyleParam, st); });
        break;
    }
    case IdSync:
    {
        std::vector<Menu::Item> items { Menu::Header("Predelay Sync") };

        for (int k = 0; k < SyncCount; k++)
            items.push_back(Menu::Entry(SyncNames[k], k, int(get(Param::PredelaySync)) == k));

        openMenu(std::move(items), anchor, [this](int k) { m_plugin.change(Param::PredelaySync, k); });
        break;
    }
    case IdAnalyzer:
    {
        std::vector<Menu::Item> items { Menu::Header("Analyzer") };

        for (int k = 0; k < AnalyzerModes; k++)
            items.push_back(Menu::Entry(AnalyzerNames[k], k, m_plugin.view.analyzer == k));

        openMenu(std::move(items), anchor, [this](int k) {
            m_plugin.view.analyzer = k;
            std::fill(m_back.begin(), m_back.end(), -200.f);
            std::fill(m_front.begin(), m_front.end(), -200.f);
        });
        break;
    }
    case IdRange:
    {
        std::vector<Menu::Item> items { Menu::Header("Post EQ Range") };

        for (int k = 0; k < EqRanges; k++)
            items.push_back(Menu::Entry(Format("±%.0f dB", EqRangeDb[k]), k, m_plugin.view.eqRange == k));

        openMenu(std::move(items), anchor, [this](int k) { m_plugin.view.eqRange = k; });
        break;
    }
    default: break;
    }
}

Node Canvas::createDecay(double freq, double log2) noexcept
{
    for (int b = 0; b < DecayBands; b++)
    {
        if (m_plugin.params.decayBand(b).used)
            continue;

        // The ends: shelves; elsewhere a bell
        const DecayShape shape { freq < 120.0 ? DecayShape::LowShelf : freq > 8000.0 ? DecayShape::HighShelf : DecayShape::Bell };
        m_plugin.change(Param::OfDecay(b, Param::DShape), int(shape));
        m_plugin.change(Param::OfDecay(b, Param::DFreq), EQ::NormFromFreq(std::clamp(freq, 20.0, 20000.0)));
        m_plugin.change(Param::OfDecay(b, Param::DRate), std::clamp(std::exp2(log2), MinRate, MaxRate));
        m_plugin.change(Param::OfDecay(b, Param::DQ), EQ::NormFromQ(shape == DecayShape::Bell ? 1.0 : 0.71));
        m_plugin.change(Param::OfDecay(b, Param::DEnabled), 1);
        m_plugin.change(Param::OfDecay(b, Param::DUsed), 1);
        return { Node::Decay, b };
    }

    return {};
}

Node Canvas::createPost(double freq, double db) noexcept
{
    using namespace EQ;

    for (int b = 0; b < PostBands; b++)
    {
        if (m_plugin.params.postBand(b).used)
            continue;

        // The ends: cuts (what a reverb mostly wants); elsewhere a bell
        const Shape shape { freq < 60.0 ? Shape::LowCut : freq > 12000.0 ? Shape::HighCut : Shape::Bell };
        const bool cut { shape != Shape::Bell };
        m_plugin.change(Param::OfPost(b, EQ::Param::Shape), int(shape));
        m_plugin.change(Param::OfPost(b, EQ::Param::Slope), DefaultSlope(shape));
        m_plugin.change(Param::OfPost(b, EQ::Param::Freq), NormFromFreq(cut ? (shape == Shape::LowCut ? 120.0 : 8000.0) : freq));
        m_plugin.change(Param::OfPost(b, EQ::Param::Gain), cut ? 0.0 : std::clamp(std::round(db * 10.0) / 10.0, -range(), range()));
        m_plugin.change(Param::OfPost(b, EQ::Param::Q), NormFromQ(cut ? 0.71 : 1.0));
        m_plugin.change(Param::OfPost(b, EQ::Param::Placement), 0);
        m_plugin.change(Param::OfPost(b, EQ::Param::Enabled), 1);
        m_plugin.change(Param::OfPost(b, EQ::Param::Used), 1);
        return { Node::Post, b };
    }

    return {};
}

void Canvas::remove(Node node) noexcept
{
    if (node.kind == Node::Decay)
        for (int k = 0; k < Param::DecayParams; k++)
            m_plugin.change(Param::OfDecay(node.index, k), Info(Param::OfDecay(node.index, k)).def);
    else if (node.kind == Node::Post)
        for (int k = 0; k < EQ::Param::BandParams; k++)
            m_plugin.change(Param::OfPost(node.index, k), Info(Param::OfPost(node.index, k)).def);

    if (m_selected == node)
        m_selected = {};

    m_hoverNode = {};
    redraw();
}

void Canvas::nodeMenu(Node node, SkPoint at)
{
    std::vector<Menu::Item> items;

    if (node.kind == Node::Decay)
    {
        const DecayBand b { m_plugin.params.decayBand(node.index) };
        items.push_back(Menu::Header("Decay Rate Shape"));

        for (int shape = 0; shape < int(DecayShape::Count); shape++)
            items.push_back(Menu::Entry(DecayShapeName(DecayShape(shape)), shape, int(b.shape) == shape));

        items.push_back(Menu::Separator());
        items.push_back(Menu::Entry(b.enabled ? "Bypass" : "Enable", 200));
        items.push_back(Menu::Entry("Remove", 201));

        m_menu.open(std::move(items), at, false, m_w, m_h, [this, node](int id) {
            if (id == 200)
                m_plugin.change(Param::OfDecay(node.index, Param::DEnabled), m_plugin.params.decayBand(node.index).enabled ? 0 : 1);
            else if (id == 201)
                remove(node);
            else
                m_plugin.change(Param::OfDecay(node.index, Param::DShape), id);
        });
    }
    else
    {
        using namespace EQ;
        const Band b { m_plugin.params.postBand(node.index) };
        static const Shape shapes[] { Shape::LowCut, Shape::LowShelf, Shape::Bell, Shape::Notch, Shape::BandPass, Shape::HighShelf, Shape::HighCut, Shape::TiltShelf };
        items.push_back(Menu::Header("Post EQ Shape"));

        for (const Shape shape : shapes)
            items.push_back(Menu::Entry(ShapeName(shape), int(shape), shape == b.shape));

        if (HasSlope(b.shape))
        {
            items.push_back(Menu::Separator());
            items.push_back(Menu::Header("Slope"));

            for (int slope = 0; slope < SlopeCount; slope++)
                if (slope != BrickwallSlope && SlopeAllowed(b.shape, slope))
                    items.push_back(Menu::Entry(Format("%.0f dB/oct", Slopes[slope]), 100 + slope, slope == b.slope));
        }

        items.push_back(Menu::Separator());
        items.push_back(Menu::Header("Stereo Placement"));

        for (int pl = 0; pl < int(Placement::Count); pl++)
            items.push_back(Menu::Entry(PlacementName(Placement(pl)), 300 + pl, int(b.placement) == pl));

        items.push_back(Menu::Separator());
        items.push_back(Menu::Entry(b.enabled ? "Bypass" : "Enable", 200));
        items.push_back(Menu::Entry("Remove", 201));

        m_menu.open(std::move(items), at, false, m_w, m_h, [this, node](int id) {
            if (id == 200)
                m_plugin.change(Param::OfPost(node.index, EQ::Param::Enabled), m_plugin.params.postBand(node.index).enabled ? 0 : 1);
            else if (id == 201)
                remove(node);
            else if (id >= 300)
                m_plugin.change(Param::OfPost(node.index, EQ::Param::Placement), id - 300);
            else if (id >= 100)
                m_plugin.change(Param::OfPost(node.index, EQ::Param::Slope), id - 100);
            else
            {
                m_plugin.change(Param::OfPost(node.index, EQ::Param::Shape), id);
                m_plugin.change(Param::OfPost(node.index, EQ::Param::Slope), DefaultSlope(Shape(id)));
            }
        });
    }

    redraw();
}

void Canvas::beginNodeDrag(Node node, SkPoint p) noexcept
{
    m_drag = Drag::Node;
    m_dragNode = node;
    m_selected = node;
    m_dragFrom = p;

    if (node.kind == Node::Decay)
    {
        const DecayBand b { m_plugin.params.decayBand(node.index) };
        m_dragFreq = b.freq;
        m_dragY = decayY(std::log2(b.rate));
        m_plugin.begin(Param::OfDecay(node.index, Param::DFreq));
        m_plugin.begin(Param::OfDecay(node.index, Param::DRate));
    }
    else
    {
        const EQ::Band b { m_plugin.params.postBand(node.index) };
        m_dragFreq = b.freq;
        m_dragY = postY(b.gain);
        m_plugin.begin(Param::OfPost(node.index, EQ::Param::Freq));
        m_plugin.begin(Param::OfPost(node.index, EQ::Param::Gain));
    }

    if (scene())
        scene()->setPointerGrab(this);
}

void Canvas::press(const Control &control, SkPoint p)
{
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

    switch (m_drag)
    {
    case Drag::Control:
    {
        const float d { (p.x() - m_dragFrom.x()) - (p.y() - m_dragFrom.y()) };
        m_plugin.set(m_dragParam, Value(m_dragParam, m_dragNorm + double(d) / (fine ? 2000.0 : 200.0)));
        redraw();
        return;
    }
    case Drag::Node:
    {
        const float k { fine ? 0.1f : 1.f };
        const double freq { std::clamp(freqAt(x(m_dragFreq) + (p.x() - m_dragFrom.x()) * k), 20.0, 20000.0) };
        const float y { float(m_dragY) + (p.y() - m_dragFrom.y()) * k };

        if (m_dragNode.kind == Node::Decay)
        {
            m_plugin.set(Param::OfDecay(m_dragNode.index, Param::DFreq), EQ::NormFromFreq(freq));

            if (m_plugin.params.decayBand(m_dragNode.index).shape != DecayShape::Notch)
                m_plugin.set(Param::OfDecay(m_dragNode.index, Param::DRate), std::clamp(std::exp2(decayAt(y)), MinRate, MaxRate));
        }
        else
        {
            m_plugin.set(Param::OfPost(m_dragNode.index, EQ::Param::Freq), EQ::NormFromFreq(freq));

            if (EQ::HasGain(m_plugin.params.postBand(m_dragNode.index).shape))
                m_plugin.set(Param::OfPost(m_dragNode.index, EQ::Param::Gain), std::clamp(postAt(y), -range(), range()));
        }

        redraw();
        return;
    }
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
    m_hoverNode = m_hover < 0 ? nodeAt(p) : Node {};
    m_hoverX = plot().contains(p.x(), p.y()) ? p.x() : -1.f;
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

        if (m_drag == Drag::Control)
            m_plugin.end(m_dragParam);
        else if (m_dragNode.kind == Node::Decay)
        {
            m_plugin.end(Param::OfDecay(m_dragNode.index, Param::DFreq));
            m_plugin.end(Param::OfDecay(m_dragNode.index, Param::DRate));
        }
        else if (m_dragNode.kind == Node::Post)
        {
            m_plugin.end(Param::OfPost(m_dragNode.index, EQ::Param::Freq));
            m_plugin.end(Param::OfPost(m_dragNode.index, EQ::Param::Gain));
        }

        m_drag = Drag::None;
        m_dragParam = -1;
        m_dragNode = {};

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

    const Node node { controlAt(p) < 0 ? nodeAt(p) : Node {} };

    if (e.button == BTN_RIGHT)
    {
        if (node.kind != Node::None)
        {
            m_selected = node;
            nodeMenu(node, p);
        }

        return;
    }

    if (e.button != BTN_LEFT)
        return;

    if (const int index { controlAt(p) }; index >= 0)
    {
        press(m_controls[size_t(index)], p);
        return;
    }

    if (!display().contains(p.x(), p.y()))
        return;

    const UInt64 now { CZTime::Ms() };
    const bool twice { now - m_lastPlotPress < CZMouseSettings::DoubleClickMs() && SkPoint::Distance(p, m_lastPressAt) < 6.f };
    m_lastPlotPress = twice ? 0 : now;
    m_lastPressAt = p;

    if (node.kind != Node::None)
    {
        // Alt: on and off; else drag it
        if (Alt())
        {
            if (node.kind == Node::Decay)
                m_plugin.change(Param::OfDecay(node.index, Param::DEnabled), m_plugin.params.decayBand(node.index).enabled ? 0 : 1);
            else
                m_plugin.change(Param::OfPost(node.index, EQ::Param::Enabled), m_plugin.params.postBand(node.index).enabled ? 0 : 1);

            redraw();
            return;
        }

        beginNodeDrag(node, p);
        redraw();
        return;
    }

    if (!plot().contains(p.x(), p.y()))
        return;

    // On the blue line: a decay rate band, dragged right away
    if (onDecayCurve(p) && !twice)
    {
        const Node made { createDecay(freqAt(p.x()), DecayEqLog2(settings(), freqAt(p.x()))) };

        if (made.kind != Node::None)
            beginNodeDrag(made, nodePoint(made));

        redraw();
        return;
    }

    if (twice)
    {
        const Node made { createPost(freqAt(p.x()), postAt(p.y())) };
        m_selected = made;
    }
    else
        m_selected = {};

    redraw();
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
            m_plugin.change(control.param, Value(control.param, Norm(control.param, get(control.param)) + steps * (fine ? 0.002 : 0.02)));

        redraw();
        return;
    }

    // A band: its Q (a cut's slope)
    const Node node { nodeAt(p) };

    if (node.kind == Node::Decay)
    {
        const int q { Param::OfDecay(node.index, Param::DQ) };
        m_plugin.change(q, get(q) + steps * (fine ? 0.004 : 0.025));
        redraw();
    }
    else if (node.kind == Node::Post)
    {
        using namespace EQ;
        const Band bd { m_plugin.params.postBand(node.index) };

        if ((bd.shape == Shape::LowCut || bd.shape == Shape::HighCut) && !fine)
        {
            int slope { bd.slope };

            do
                slope += steps > 0 ? 1 : -1;
            while (slope >= 0 && slope < BrickwallSlope && !SlopeAllowed(bd.shape, slope));

            if (slope >= 0 && slope < BrickwallSlope)
                m_plugin.change(Param::OfPost(node.index, EQ::Param::Slope), slope);
        }
        else
            m_plugin.change(Param::OfPost(node.index, EQ::Param::Q), NormFromQ(bd.q) + steps * (fine ? 0.004 : 0.025));

        redraw();
    }
}

void Canvas::pointerLeaveEvent(const CZPointerLeaveEvent &e)
{
    AKBakeable::pointerLeaveEvent(e);
    m_hover = -1;
    m_hoverNode = {};
    m_hoverX = -1.f;
    redraw();
}

void Canvas::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    AKBakeable::keyboardKeyEvent(e);

    if (!e.isPressed)
        return;

    if ((e.code == KEY_DELETE || e.code == KEY_BACKSPACE) && m_selected.kind != Node::None)
        remove(m_selected);
    else if (e.code == KEY_ESC)
    {
        m_menu.close();
        m_selected = {};
        redraw();
    }
}

}
