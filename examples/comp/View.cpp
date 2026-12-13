/*
 * AudioBox Comp: the user interface, made with Kay (one node drawn with Skia), laid out like FabFilter
 * Pro-C 3:
 *
 * [ level display: input, output, gain reduction, threshold          | knee display | GR In Out ]
 * [ (the side chain panel slides over its bottom: input, level, audition, EQ, stereo link)       ]
 * [ STYLE ▾      THRESHOLD   RATIO   KNEE    ATTACK  RELEASE  LOOKAHEAD   WET GAIN   DRY GAIN    ]
 * [ CHARACTER ▾  (sc ring)           RANGE           AUTO     HOLD        (M/S ring)              ]
 * [ Side Chain  Oversampling ▾  Lookahead ▾         Knee  Scale ▾  In  Out  Bypass                ]
 *
 * Knobs and sliders: drag (Shift for fine steps), the wheel, double click for the default. Drag the
 * threshold line (or the knee display: across for the threshold, up and down for the ratio). The ring
 * around Wet Gain is its mid/side balance. Side chain EQ: double click to add a band, drag it, the
 * wheel for its Q, Alt-click to bypass it, right click for its shape, Delete to remove it.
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
#include <linux/input-event-codes.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

using namespace CZ;

namespace Comp
{

using namespace AB;

namespace
{

constexpr double Pi { 3.14159265358979323846 };

/* Colors */
constexpr SkColor Top { 0xFF22262D }, Bottom { 0xFF15171B };
constexpr SkColor DisplayTop { 0xFF1A1D23 }, DisplayBottom { 0xFF101215 };
constexpr SkColor Grid { 0x12FFFFFF }, GridLabel { 0xFF5F6570 };
constexpr SkColor InputFill { 0xFF353A43 }, OutputFill { 0xFF6C7380 }, OutputLine { 0xFFD5DAE2 };
constexpr SkColor Reduction { 0xFFFF4A4A }, Expansion { 0xFF4ADE80 };
constexpr SkColor Accent { 0xFFFFB547 }, Live { 0xFF7DE39A }, ScColor { 0xFF5FB7FF };
constexpr SkColor TextBright { 0xFFE4E6EA }, TextDim { 0xFF8A8F98 }, TextFaint { 0xFF5A5F68 };
constexpr SkColor Panel { 0xF41C1F25 }, PanelBorder { 0x1EFFFFFF }, Button { 0xFF2C3037 }, ButtonHover { 0xFF393E46 };
constexpr SkColor BarColor { 0xFF16181C };

constexpr float BarHeight { 30.f }, KnobPanel { 178.f }, MetersWidth { 84.f }, ScPanel { 150.f };
constexpr float HistoryStep { 1.5f }; // Pixels per point of the level display
constexpr double ScRange { 24.0 };    // The side chain EQ's ±dB

enum Id { IdStyle, IdCharacter, IdScInput, IdLinkMode, IdSideChain, IdOversampling, IdLookaheadMax, IdScale, IdKnee };

struct Control
{
    enum Kind { Knob, Ring, Slider, Toggle, Button, BarButton, BarValue };
    Kind kind;
    int param { -1 };  ///< What it edits (-1: a button that does id)
    int id { -1 };
    SkRect rect {};
    SkPoint center {};
    float radius { 0.f };
    std::string name;
    bool bipolar { false }, enabled { true }, on { false }, menu { false };

    bool hit(SkPoint p) const noexcept
    {
        const float d { SkPoint::Distance(p, center) };

        switch (kind)
        {
        case Knob: return d <= radius + 1.f;
        case Ring: return d > radius + 1.f && d <= radius + 10.f;
        default: return rect.contains(p.x(), p.y());
        }
    }

    bool value() const noexcept { return kind == Knob || kind == Ring || kind == Slider || kind == BarValue; }
};

double DbFloor(float db) noexcept { return std::isfinite(db) ? std::max(double(db), -200.0) : -200.0; }
double GainDb(float gain) noexcept { return gain > 1e-10f ? 20.0 * std::log10(double(gain)) : -200.0; }

}

/* --------------------------------------------- Canvas -------------------------------------------- */

class Canvas final : public AKBakeable, public View
{
public:
    enum Changes { CHRedraw = AKBakeable::CHLast, CHLast };

    Canvas(Plugin &plugin, AKNode *parent) noexcept;

    void refresh() noexcept override { redraw(); }

protected:
    void bakeEvent(const AKBakeEvent &e) override;
    void pointerMoveEvent(const CZPointerMoveEvent &e) override;
    void pointerButtonEvent(const CZPointerButtonEvent &e) override;
    void pointerScrollEvent(const CZPointerScrollEvent &e) override;
    void pointerLeaveEvent(const CZPointerLeaveEvent &e) override;
    void keyboardKeyEvent(const CZKeyboardKeyEvent &e) override;

private:
    enum class Drag { None, Control, Threshold, Knee, Node };

    void redraw() noexcept { addChange(CHRedraw); }
    SkPoint pointer() const noexcept;
    void tick() noexcept;
    double get(int param) const noexcept { return m_plugin.params.get(param); }

    /* Geometry */
    void arrange() noexcept;
    SkRect display() const noexcept { return SkRect::MakeLTRB(0.f, 0.f, m_w, m_h - BarHeight - KnobPanel); }
    SkRect levels() const noexcept;   ///< The level display's plot
    SkRect knee() const noexcept;     ///< The knee display (empty when hidden)
    SkRect meters() const noexcept;
    SkRect scPanel() const noexcept;  ///< The side chain panel (empty when hidden)
    SkRect scPlot() const noexcept;   ///< Its EQ
    double scale() const noexcept { return Scales[std::clamp(m_plugin.view.scale, 0, ScaleCount - 1)]; }
    float levelY(double db) const noexcept;
    double levelDbAt(float y) const noexcept;
    float scX(double freq) const noexcept;
    double scFreqAt(float x) const noexcept;
    float scY(double db) const noexcept;
    double scDbAt(float y) const noexcept;
    SkPoint scNode(int band) const noexcept;

    /* Values ↔ the 0 … 1 a control moves */
    double toNorm(int param, double value) const noexcept;
    double fromNorm(int param, double norm) const noexcept;

    /* Drawing */
    void draw(SkCanvas &c);
    void drawLevels(SkCanvas &c);
    void drawKnee(SkCanvas &c);
    void drawMeters(SkCanvas &c);
    void drawScPanel(SkCanvas &c);
    void drawPanel(SkCanvas &c);
    void drawControl(SkCanvas &c, const Control &control, bool hot);

    /* Editing */
    int controlAt(SkPoint p) const noexcept;
    int scNodeAt(SkPoint p) const noexcept;
    void press(const Control &control, SkPoint p);
    void action(int id, SkRect anchor);
    void openMenu(std::vector<Menu::Item> items, SkRect anchor, std::function<void(int)> pick);
    void scBandMenu(int band, SkPoint at);
    int scCreate(double freq, double gain) noexcept;
    void scRemove(int band) noexcept;
    EQ::Band scBand(int band) const noexcept { return m_plugin.params.band(band); }

    Plugin &m_plugin;
    CZTimer m_timer;
    float m_w { 0.f }, m_h { 0.f };
    std::vector<Control> m_controls;

    /* Meters (dB, falling back) */
    float m_in[2] { -200.f, -200.f }, m_out[2] { -200.f, -200.f }, m_gr { 0.f }, m_level { -200.f };
    UInt64 m_lastTick { 0 }, m_lastAudio { 0 };

    /* Interaction */
    int m_hover { -1 }, m_hoverNode { -1 }, m_scSelected { -1 };
    bool m_balanceHot { false };
    Drag m_drag { Drag::None };
    int m_dragParam { -1 };
    SkPoint m_dragFrom {};
    double m_dragNorm { 0.0 }, m_dragValue { 0.0 }, m_dragValue2 { 0.0 };
    UInt64 m_lastPress { 0 };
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
    layout().setMinHeight(420.f);
    setKeyboardFocusable(true);
    m_timer.start(33);
    setParent(parent);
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
    const float dt { m_lastTick ? std::min(float(now - m_lastTick) / 1000.f, 0.2f) : 0.033f };
    m_lastTick = now;

    // Peaks hold and fall back at 24 dB/s; the gain reduction follows quickly
    for (int c = 0; c < 2; c++)
    {
        const float in { float(GainDb(engine.inPeak[c].exchange(0.f, std::memory_order_relaxed))) };
        const float out { float(GainDb(engine.outPeak[c].exchange(0.f, std::memory_order_relaxed))) };
        m_in[c] = std::max(in, m_in[c] - 24.f * dt);
        m_out[c] = std::max(out, m_out[c] - 24.f * dt);
    }

    const float gr { engine.gainNow.load(std::memory_order_relaxed) };
    m_gr += (gr - m_gr) * std::min(1.f, dt * 18.f);
    m_level = float(DbFloor(engine.levelNow.load(std::memory_order_relaxed)));

    if (m_level > -90.f)
        m_lastAudio = now;

    redraw();
}

/* -------------------------------------------- Geometry ------------------------------------------- */

SkRect Canvas::levels() const noexcept
{
    const SkRect d { display() };
    return SkRect::MakeLTRB(10.f, 24.f, d.right() - MetersWidth, d.bottom() - 8.f);
}

SkRect Canvas::knee() const noexcept
{
    if (!m_plugin.view.knee)
        return SkRect::MakeEmpty();

    const SkRect l { levels() };
    const float bottom { m_plugin.view.sideChain ? scPanel().top() - 10.f : l.bottom() - 10.f };
    const float size { std::min({ bottom - l.top() - 10.f, 230.f, l.width() * 0.4f }) };

    if (size < 80.f)
        return SkRect::MakeEmpty();

    return SkRect::MakeXYWH(l.right() - size - 10.f, l.top() + 10.f, size, size);
}

SkRect Canvas::meters() const noexcept
{
    const SkRect d { display() };
    return SkRect::MakeLTRB(d.right() - MetersWidth + 8.f, 24.f, d.right() - 10.f, d.bottom() - 8.f);
}

SkRect Canvas::scPanel() const noexcept
{
    if (!m_plugin.view.sideChain)
        return SkRect::MakeEmpty();

    const SkRect l { levels() };
    return SkRect::MakeLTRB(l.left() + 8.f, l.bottom() - ScPanel - 8.f, l.right() - 8.f, l.bottom() - 8.f);
}

SkRect Canvas::scPlot() const noexcept
{
    const SkRect s { scPanel() };
    return SkRect::MakeLTRB(s.left() + 164.f, s.top() + 10.f, s.right() - 164.f, s.bottom() - 10.f);
}

float Canvas::levelY(double db) const noexcept
{
    const SkRect r { levels() };
    return r.top() + float(std::clamp(-db / scale(), 0.0, 1.0)) * r.height();
}

double Canvas::levelDbAt(float y) const noexcept
{
    const SkRect r { levels() };
    return -double((y - r.top()) / r.height()) * scale();
}

float Canvas::scX(double freq) const noexcept
{
    const SkRect r { scPlot() };
    return r.left() + float(std::log(freq / 20.0) / std::log(1000.0)) * r.width();
}

double Canvas::scFreqAt(float x) const noexcept
{
    const SkRect r { scPlot() };
    return 20.0 * std::pow(1000.0, double((x - r.left()) / r.width()));
}

float Canvas::scY(double db) const noexcept
{
    const SkRect r { scPlot() };
    return r.centerY() - float(db / ScRange) * r.height() * 0.5f;
}

double Canvas::scDbAt(float y) const noexcept
{
    const SkRect r { scPlot() };
    return double((r.centerY() - y) / (r.height() * 0.5f)) * ScRange;
}

SkPoint Canvas::scNode(int index) const noexcept
{
    const EQ::Band b { scBand(index) };
    const SkRect r { scPlot() };
    const double gain { EQ::HasGain(b.shape) ? b.gain : 0.0 };
    return { std::clamp(scX(b.freq), r.left(), r.right()), std::clamp(scY(gain), r.top() + 5.f, r.bottom() - 5.f) };
}

double Canvas::toNorm(int param, double value) const noexcept
{
    switch (param)
    {
    case Param::Ratio: return NormFromRatio(value);
    case Param::Attack: return NormFromTime(value, 0.005, 250.0);
    case Param::Release: return NormFromTime(value, 10.0, 2500.0);
    case Param::Hold: return std::sqrt(std::clamp(value / 500.0, 0.0, 1.0));
    case Param::Lookahead:
    {
        const double max { LookaheadMaxMs[std::clamp(int(get(Param::LookaheadMax)), 0, LookaheadMaxCount - 1)] };
        return max > 0.0 ? std::clamp(value / max, 0.0, 1.0) : 0.0;
    }
    default:
    {
        const EQ::ParamInfo &info { Info(param) };
        return (value - info.min) / (info.max - info.min);
    }
    }
}

double Canvas::fromNorm(int param, double norm) const noexcept
{
    norm = std::clamp(norm, 0.0, 1.0);

    switch (param)
    {
    case Param::Ratio: return RatioFromNorm(norm);
    case Param::Attack: return TimeFromNorm(norm, 0.005, 250.0);
    case Param::Release: return TimeFromNorm(norm, 10.0, 2500.0);
    case Param::Hold: return norm * norm * 500.0;
    case Param::Lookahead: return norm * LookaheadMaxMs[std::clamp(int(get(Param::LookaheadMax)), 0, LookaheadMaxCount - 1)];
    default:
    {
        const EQ::ParamInfo &info { Info(param) };
        return info.min + norm * (info.max - info.min);
    }
    }
}

void Canvas::arrange() noexcept
{
    m_controls.clear();

    if (m_w <= 0.f)
        return;

    const Settings s { m_plugin.params.settings() };
    const StyleModel &model { Model(s.style) };

    auto knob = [&](int param, const char *name, float cx, float cy, float radius, bool bipolar = false, bool enabled = true) {
        Control c { Control::Knob, param };
        c.center = { cx, cy };
        c.radius = radius;
        c.rect = SkRect::MakeLTRB(cx - radius, cy - radius, cx + radius, cy + radius);
        c.name = name;
        c.bipolar = bipolar;
        c.enabled = enabled;
        m_controls.push_back(c);
    };

    auto slider = [&](int param, const char *name, SkRect rect, bool enabled = true) {
        Control c { Control::Slider, param };
        c.rect = rect;
        c.name = name;
        c.enabled = enabled;
        m_controls.push_back(c);
    };

    auto toggle = [&](int param, const std::string &name, SkRect rect, bool on) {
        Control c { Control::Toggle, param };
        c.rect = rect;
        c.name = name;
        c.on = on;
        m_controls.push_back(c);
    };

    auto button = [&](int id, const std::string &name, SkRect rect, bool enabled = true) {
        Control c { Control::Button, -1, id };
        c.rect = rect;
        c.name = name;
        c.menu = true;
        c.enabled = enabled;
        m_controls.push_back(c);
    };

    /* The knob panel: columns spread across the width */
    {
        const float top { m_h - BarHeight - KnobPanel };
        enum Col { CStyle, CThreshold, CRatio, CKneeRange, CAttack, CRelease, CLookHold, CWet, CDry, CCount };
        const float widths[CCount] { 156.f, 96.f, 84.f, 132.f, 84.f, 84.f, 132.f, 96.f, 84.f };
        float total { 0.f };

        for (float w : widths)
            total += w;

        const float f { std::min(1.f, (m_w - 20.f) / total) };
        const float gap { std::max(0.f, (m_w - 20.f - total) / float(CCount + 1)) };
        float x[CCount], cw[CCount];
        float at { 10.f + gap };

        for (int i = 0; i < CCount; i++)
        {
            cw[i] = widths[i] * f;
            x[i] = at;
            at += cw[i] + gap;
        }

        auto mid = [&](int col) { return x[col] + cw[col] * 0.5f; };
        const float cy { top + 82.f };

        // Style and Character
        button(IdStyle, StyleName(s.style), SkRect::MakeXYWH(x[CStyle], top + 34.f, cw[CStyle], 28.f));
        button(IdCharacter, CharacterName(s.character), SkRect::MakeXYWH(x[CStyle], top + 92.f, cw[CStyle] - 50.f, 24.f));
        toggle(Param::CharacterPost, s.characterPost ? "Post" : "Pre", SkRect::MakeXYWH(x[CStyle] + cw[CStyle] - 44.f, top + 92.f, 44.f, 24.f), false);
        slider(Param::Drive, "DRIVE", SkRect::MakeXYWH(x[CStyle], top + 126.f, cw[CStyle], 30.f), s.character != Character::Off);

        // Threshold (its ring: the side chain's level) and Auto Threshold
        knob(Param::Threshold, "THRESHOLD", mid(CThreshold), cy, 34.f);
        toggle(Param::AutoThreshold, "AUTO", SkRect::MakeXYWH(mid(CThreshold) - 22.f, top + 144.f, 44.f, 18.f), s.autoThreshold);

        knob(Param::Ratio, "RATIO", mid(CRatio), cy, 29.f, false, !model.autoRatio);

        slider(Param::Knee, "KNEE", SkRect::MakeXYWH(x[CKneeRange], top + 46.f, cw[CKneeRange], 30.f), !model.autoRatio);
        slider(Param::Range, "RANGE", SkRect::MakeXYWH(x[CKneeRange], top + 96.f, cw[CKneeRange], 30.f));

        knob(Param::Attack, "ATTACK", mid(CAttack), cy, 29.f);
        knob(Param::Release, "RELEASE", mid(CRelease), cy, 29.f);
        toggle(Param::AutoRelease, "AUTO", SkRect::MakeXYWH(mid(CRelease) - 22.f, top + 144.f, 44.f, 18.f), s.autoRelease);

        slider(Param::Lookahead, "LOOKAHEAD", SkRect::MakeXYWH(x[CLookHold], top + 46.f, cw[CLookHold], 30.f), s.lookaheadMax > 0);
        slider(Param::Hold, "HOLD", SkRect::MakeXYWH(x[CLookHold], top + 96.f, cw[CLookHold], 30.f));

        // Wet Gain, its mid/side balance ring and Auto Gain; Dry Gain
        Control ring { Control::Ring, Param::WetBalance };
        ring.center = { mid(CWet), cy };
        ring.radius = 31.f;
        ring.name = "BALANCE";
        ring.bipolar = true;
        m_controls.push_back(ring);
        knob(Param::WetGain, "WET GAIN", mid(CWet), cy, 31.f, true);
        toggle(Param::AutoGain, "AUTO", SkRect::MakeXYWH(mid(CWet) - 22.f, top + 144.f, 44.f, 18.f), s.autoGain);
        knob(Param::DryGain, "DRY GAIN", mid(CDry), cy, 26.f);
    }

    /* The side chain panel */
    if (m_plugin.view.sideChain)
    {
        const SkRect p { scPanel() };
        button(IdScInput, ScInputName(s.scInput), SkRect::MakeXYWH(p.left() + 12.f, p.top() + 30.f, 140.f, 24.f));
        knob(Param::ScLevel, "LEVEL", p.left() + 46.f, p.top() + 100.f, 22.f, true);
        toggle(Param::ScAudition, "Audition", SkRect::MakeXYWH(p.left() + 84.f, p.top() + 88.f, 68.f, 24.f), s.audition);
        button(IdLinkMode, std::string("Mode: ") + LinkModeName(s.linkMode), SkRect::MakeXYWH(p.right() - 152.f, p.top() + 30.f, 140.f, 24.f), s.stereoLink > 1.0);
        knob(Param::StereoLink, "LINK", p.right() - 82.f, p.top() + 100.f, 22.f);
    }

    /* The bar */
    {
        const SkFont font { Font(11.5f) };
        const float top { m_h - BarHeight + 4.f }, height { BarHeight - 8.f };
        auto width = [&](const std::string &text, bool menu) { return TextWidth(text, font) + (menu ? 32.f : 20.f); };

        auto add = [&](Control c, float &edge, bool fromRight) {
            const float w { width(c.kind == Control::BarValue ? c.name + " " + ValueText(c.param, get(c.param)) : c.name, c.menu) + (c.param == Param::Bypass ? 14.f : 0.f) };
            c.rect = SkRect::MakeXYWH(fromRight ? edge - w : edge, top, w, height);
            edge = fromRight ? edge - w - 4.f : edge + w + 4.f;
            m_controls.push_back(c);
        };

        auto barButton = [](int id, int param, const std::string &name, bool on, bool menu) {
            Control c { Control::BarButton, param, id };
            c.name = name;
            c.on = on;
            c.menu = menu;
            return c;
        };

        float left { 8.f };
        add(barButton(IdSideChain, -1, "Side Chain", m_plugin.view.sideChain, false), left, false);
        add(barButton(IdOversampling, -1, std::string("Oversampling: ") + EQ::OversamplingName(s.oversampling), false, true), left, false);
        add(barButton(IdLookaheadMax, -1, std::string("Lookahead: ") + ValueText(Param::LookaheadMax, s.lookaheadMax), false, true), left, false);

        float right { m_w - 8.f };
        add(barButton(-1, Param::Bypass, "Bypass", s.bypass, false), right, true);

        for (const auto &[param, name] : { std::pair { Param::OutputGain, "Out" }, std::pair { Param::InputGain, "In" } })
        {
            Control c { Control::BarValue, param };
            c.name = name;
            add(c, right, true);
        }

        add(barButton(IdScale, -1, Format("%.0f dB", scale()), false, true), right, true);
        add(barButton(IdKnee, -1, "Knee", m_plugin.view.knee, false), right, true);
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
    {
        const SkPoint pts[2] { { 0.f, 0.f }, { 0.f, m_h } };
        const SkColor colors[2] { Top, Bottom };
        bg.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawRect(SkRect::MakeWH(m_w, m_h), bg);
    }

    {
        const SkRect d { display() };
        const SkPoint pts[2] { { 0.f, d.top() }, { 0.f, d.bottom() } };
        const SkColor colors[2] { DisplayTop, DisplayBottom };
        bg.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawRect(d, bg);
        bg.setShader(nullptr);
        bg.setColor(0x16FFFFFF);
        c.drawRect(SkRect::MakeLTRB(0.f, d.bottom() - 1.f, m_w, d.bottom()), bg);
    }

    drawLevels(c);
    drawKnee(c);
    drawMeters(c);

    if (m_plugin.view.sideChain)
        drawScPanel(c);

    drawPanel(c);
    m_menu.draw(c, Accent);
}

void Canvas::drawLevels(SkCanvas &c)
{
    const SkRect r { levels() };
    const Engine &engine { m_plugin.engine };
    const double range { scale() };
    const double step { range <= 9.0 ? 3.0 : range <= 30.0 ? 6.0 : range <= 60.0 ? 12.0 : 18.0 };
    const SkFont small { Font(10.f) };
    SkPaint p;
    p.setAntiAlias(true);

    // The dB grid (the meters' scale is its labels)
    p.setColor(Grid);

    for (double db = 0.0; db >= -range + 0.01; db -= step)
    {
        const float y { levelY(db) };
        c.drawRect(SkRect::MakeLTRB(r.left(), y, r.right(), y + 1.f), p);
    }

    (void)small;

    // The history: from the right edge, newest first
    const uint32_t written { engine.historyWritten.load(std::memory_order_acquire) };
    const int count { std::min({ int(r.width() / HistoryStep) + 2, int(written), int(Engine::HistorySize) - 1 }) };

    if (count > 1)
    {
        SkPathBuilder in, out, outLine, down, up;
        bool anyDown { false }, anyUp { false };
        in.moveTo(r.right(), r.bottom());
        out.moveTo(r.right(), r.bottom());

        for (int k = 0; k < count; k++)
        {
            const Engine::Point &pt { engine.history[(written - 1 - uint32_t(k)) & (Engine::HistorySize - 1)] };
            const float x { r.right() - float(k) * HistoryStep };
            const float yIn { levelY(DbFloor(pt.in)) }, yOut { levelY(DbFloor(pt.out)) };
            in.lineTo(x, yIn);
            out.lineTo(x, yOut);

            if (k == 0)
                outLine.moveTo(x, yOut);
            else
                outLine.lineTo(x, yOut);

            // Gain changes hang from the top: reduction in red, upward compression in green
            const float yDown { r.top() + float(std::clamp(-double(pt.gain) / range, 0.0, 1.0)) * r.height() };
            const float yUp { r.top() + float(std::clamp(double(pt.gain) / range, 0.0, 1.0)) * r.height() };

            if (k == 0)
            {
                down.moveTo(x, yDown);
                up.moveTo(x, yUp);
            }
            else
            {
                down.lineTo(x, yDown);
                up.lineTo(x, yUp);
            }

            anyDown |= pt.gain < -0.05f;
            anyUp |= pt.gain > 0.05f;
        }

        const float leftX { r.right() - float(count - 1) * HistoryStep };
        in.lineTo(leftX, r.bottom());
        out.lineTo(leftX, r.bottom());

        c.save();
        c.clipRect(r);
        p.setColor(InputFill);
        c.drawPath(in.detach(), p);

        const SkPoint pts[2] { { 0.f, r.top() }, { 0.f, r.bottom() } };
        const SkColor colors[2] { Alpha(OutputFill, 0.9f), Alpha(OutputFill, 0.55f) };
        p.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawPath(out.detach(), p);
        p.setShader(nullptr);

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.2f);
        p.setColor(OutputLine);
        c.drawPath(outLine.detach(), p);

        p.setStrokeWidth(2.f);

        if (anyUp)
        {
            p.setColor(Expansion);
            c.drawPath(up.detach(), p);
        }

        if (anyDown)
        {
            p.setColor(Reduction);
            c.drawPath(down.detach(), p);
        }

        p.setStyle(SkPaint::kFill_Style);
        c.restore();
    }

    // The threshold (where Auto Threshold has it now)
    {
        const double threshold { get(Param::AutoThreshold) > 0.5 ? double(engine.thresholdNow.load(std::memory_order_relaxed)) : get(Param::Threshold) };
        const float y { levelY(threshold) };
        const bool hot { m_drag == Drag::Threshold || (m_drag == Drag::None && m_hover < 0 && std::abs(pointer().y() - y) < 5.f
                         && r.contains(pointer().x(), pointer().y()) && !knee().contains(pointer().x(), pointer().y())) };
        p.setColor(Alpha(Accent, hot ? 0.95f : 0.6f));
        c.drawRect(SkRect::MakeLTRB(r.left(), y - (hot ? 1.f : 0.5f), r.right(), y + (hot ? 1.f : 0.5f)), p);
        Text(c, ValueText(Param::Threshold, threshold), r.left() + 6.f, y - 5.f, Font(10.5f, true), Alpha(Accent, hot ? 1.f : 0.8f));
    }

    // The style's description while the style button is under the pointer
    if (m_hover >= 0 && m_controls[size_t(m_hover)].id == IdStyle && m_controls[size_t(m_hover)].kind == Control::Button)
        Text(c, StyleDescription(Style(int(get(Param::Style)))), r.left() + 6.f, r.top() + 16.f, Font(11.f), TextDim);
}

void Canvas::drawKnee(SkCanvas &c)
{
    const SkRect r { knee() };

    if (r.isEmpty())
        return;

    const Settings s { m_plugin.params.settings() };
    const double range { scale() };
    const double threshold { s.autoThreshold ? double(m_plugin.engine.thresholdNow.load(std::memory_order_relaxed)) : s.threshold };
    const bool live { CZTime::Ms() - m_lastAudio < 400 };
    SkPaint p;
    p.setAntiAlias(true);

    p.setColor(0xE0121418);
    c.drawRRect(SkRRect::MakeRectXY(r.makeOutset(1.f, 1.f), 6.f, 6.f), p);

    auto px = [&](double db) { return r.left() + float(std::clamp(1.0 + db / range, 0.0, 1.0)) * r.width(); };
    auto py = [&](double db) { return r.bottom() - float(std::clamp(1.0 + db / range, 0.0, 1.0)) * r.height(); };

    // Grid, the 1:1 line and the threshold
    const double step { range <= 9.0 ? 3.0 : range <= 30.0 ? 6.0 : range <= 60.0 ? 12.0 : 18.0 };
    p.setColor(Grid);

    for (double db = -step; db > -range + 0.01; db -= step)
    {
        c.drawRect(SkRect::MakeLTRB(px(db), r.top(), px(db) + 1.f, r.bottom()), p);
        c.drawRect(SkRect::MakeLTRB(r.left(), py(db), r.right(), py(db) + 1.f), p);
    }

    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1.f);
    p.setColor(0x26FFFFFF);
    c.drawLine(r.left(), r.bottom(), r.right(), r.top(), p);
    p.setColor(Alpha(Accent, 0.35f));
    c.drawLine(px(threshold), r.top(), px(threshold), r.bottom(), p);

    // The transfer curve
    SkPathBuilder curve;
    const int columns { int(r.width()) };

    for (int i = 0; i <= columns; i++)
    {
        const double in { -range + range * double(i) / double(columns) };
        const double out { in + StaticGain(s, in, threshold) };

        if (i == 0)
            curve.moveTo(px(in), py(out));
        else
            curve.lineTo(px(in), py(out));
    }

    c.save();
    c.clipRect(r);
    p.setStrokeWidth(2.f);
    p.setColor(live ? Live : 0xFFE8EAEE);
    c.drawPath(curve.detach(), p);
    p.setStyle(SkPaint::kFill_Style);

    // Where the detector is now
    if (live && m_level > -range)
    {
        const double out { double(m_level) + double(m_gr) };
        p.setColor(Alpha(Live, 0.25f));
        c.drawCircle(px(m_level), py(out), 7.f, p);
        p.setColor(SK_ColorWHITE);
        c.drawCircle(px(m_level), py(out), 3.5f, p);
    }

    c.restore();

    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(PanelBorder);
    c.drawRRect(SkRRect::MakeRectXY(r.makeOutset(1.f, 1.f), 6.f, 6.f), p);
    Text(c, s.style == Style::Vocal ? "AUTO KNEE" : Format("%.0f dB knee", s.knee + Model(s.style).kneeAdd), r.right() - 6.f, r.bottom() - 6.f, Font(9.5f, true), TextFaint, 1);
}

void Canvas::drawMeters(SkCanvas &c)
{
    const SkRect r { meters() };
    const double range { scale() };
    const SkFont small { Font(9.f, true) };
    const float top { r.top() }, bottom { r.bottom() }, height { bottom - top };
    SkPaint p;
    p.setAntiAlias(true);

    auto y = [&](double db) { return top + float(std::clamp(-db / range, 0.0, 1.0)) * height; };

    // Gain reduction (from the top), input and output (from the bottom)
    const float grX { r.left() + 22.f }, inX { grX + 16.f }, outX { inX + 20.f };

    p.setColor(0xFF0C0D10);
    c.drawRect(SkRect::MakeLTRB(grX, top, grX + 10.f, bottom), p);
    c.drawRect(SkRect::MakeLTRB(inX, top, inX + 14.f, bottom), p);
    c.drawRect(SkRect::MakeLTRB(outX, top, outX + 14.f, bottom), p);

    p.setColor(m_gr > 0.f ? Expansion : Reduction);
    c.drawRect(SkRect::MakeLTRB(grX, top, grX + 10.f, y(-std::abs(double(m_gr)))), p);

    auto level = [&](float x, const float db[2], SkColor color) {
        for (int ch = 0; ch < 2; ch++)
        {
            const float l { x + float(ch) * 7.5f };
            p.setColor(db[ch] > -0.1f ? 0xFFFF5555 : color);
            c.drawRect(SkRect::MakeLTRB(l, y(db[ch]), l + 6.5f, bottom), p);
        }
    };

    level(inX, m_in, 0xFF6F7784);
    level(outX, m_out, 0xFFC9CED6);

    // The scale
    const double step { range <= 9.0 ? 3.0 : range <= 30.0 ? 6.0 : range <= 60.0 ? 12.0 : 18.0 };

    for (double db = 0.0; db >= -range + 0.01; db -= step)
        Text(c, Format("%.0f", std::abs(db)), grX - 4.f, y(db) + 3.5f, small, GridLabel, 1);

    Text(c, "GR", grX + 5.f, r.top() - 8.f, small, std::abs(m_gr) > 0.05f ? Reduction : TextDim, 0);
    Text(c, "IN", inX + 7.f, r.top() - 8.f, small, TextDim, 0);
    Text(c, "OUT", outX + 7.f, r.top() - 8.f, small, TextDim, 0);
}

void Canvas::drawScPanel(SkCanvas &c)
{
    const SkRect r { scPanel() };
    const SkRect plot { scPlot() };
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(0x70000000);
    c.drawRRect(SkRRect::MakeRectXY(r.makeOffset(0.f, 3.f), 10.f, 10.f), p);
    p.setColor(Panel);
    c.drawRRect(SkRRect::MakeRectXY(r, 10.f, 10.f), p);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(PanelBorder);
    c.drawRRect(SkRRect::MakeRectXY(r, 10.f, 10.f), p);
    p.setStyle(SkPaint::kFill_Style);

    const SkFont title { Font(9.5f, true) };
    Text(c, "SIDE CHAIN", r.left() + 12.f, r.top() + 20.f, title, TextDim);
    Text(c, "STEREO", r.right() - 152.f, r.top() + 20.f, title, TextDim);

    // Whether the host connected the side chain input
    if (get(Param::ScInput) > 0.5 && !m_plugin.engine.externalConnected.load(std::memory_order_relaxed))
        Text(c, "not connected", r.left() + 152.f, r.top() + 20.f, Font(9.5f), 0xFFFF7A7A, 1);

    // The EQ: grid, the response of its bands, their nodes
    p.setColor(0xFF111317);
    c.drawRRect(SkRRect::MakeRectXY(plot, 6.f, 6.f), p);
    const SkFont small { Font(9.5f) };

    for (const double f : { 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0 })
    {
        p.setColor(Grid);
        c.drawRect(SkRect::MakeLTRB(scX(f), plot.top(), scX(f) + 1.f, plot.bottom()), p);
        Text(c, f >= 1000.0 ? Format("%.0fk", f / 1000.0) : Format("%.0f", f), scX(f) + 3.f, plot.bottom() - 4.f, small, GridLabel);
    }

    for (const double db : { -12.0, 0.0, 12.0 })
    {
        p.setColor(db == 0.0 ? 0x24FFFFFF : Grid);
        c.drawRect(SkRect::MakeLTRB(plot.left(), scY(db), plot.right(), scY(db) + 1.f), p);
    }

    SkPathBuilder curve;
    bool any { false };
    EQ::Band bands[ScBands];

    for (int b = 0; b < ScBands; b++)
    {
        bands[b] = scBand(b);
        any |= bands[b].active();
    }

    for (float x = plot.left(); x <= plot.right(); x += 2.f)
    {
        const double f { scFreqAt(x) };
        double db { 0.0 };

        for (const EQ::Band &b : bands)
            if (b.active())
                db += 20.0 * std::log10(std::max(std::abs(EQ::AnalogResponse(b, 1.0, f, false)), 1e-9));

        const float y { std::clamp(scY(db), plot.top() + 1.f, plot.bottom() - 1.f) };

        if (x == plot.left())
            curve.moveTo(x, y);
        else
            curve.lineTo(x, y);
    }

    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(2.f);
    p.setColor(any ? ScColor : Alpha(ScColor, 0.4f));
    c.drawPath(curve.detach(), p);
    p.setStyle(SkPaint::kFill_Style);

    for (int b = 0; b < ScBands; b++)
    {
        if (!bands[b].used)
            continue;

        const SkPoint at { scNode(b) };
        const bool hot { b == m_hoverNode || b == m_scSelected };
        p.setColor(bands[b].enabled ? ScColor : 0xFF6A6F78);
        c.drawCircle(at, hot ? 7.f : 6.f, p);
        p.setColor(0xFF111317);
        c.drawCircle(at, hot ? 4.5f : 3.5f, p);

        if (hot)
        {
            const std::string text { std::string(EQ::ShapeName(bands[b].shape)) + "  " + FreqLabel(bands[b].freq)
                                     + (EQ::HasGain(bands[b].shape) ? Format("  %+.1f dB", bands[b].gain) : std::string()) };
            Text(c, text, std::clamp(at.x(), plot.left() + 80.f, plot.right() - 80.f), plot.top() + 14.f, Font(10.5f), TextBright, 0);
        }
    }

    if (!any && m_hoverNode < 0)
        Text(c, "Double click to add a filter", plot.centerX(), plot.centerY() - 10.f, Font(10.5f), TextFaint, 0);
}

void Canvas::drawPanel(SkCanvas &c)
{
    const float top { m_h - BarHeight - KnobPanel };
    const SkFont title { Font(9.5f, true) };

    // Labels over the style column
    for (const Control &control : m_controls)
    {
        if (control.kind == Control::Button && control.id == IdStyle)
        {
            Text(c, "STYLE", control.rect.left() + 2.f, top + 26.f, title, TextDim);
            Text(c, StyleCategory(Style(int(get(Param::Style)))), control.rect.right() - 2.f, top + 26.f, title, TextFaint, 1);
        }
        else if (control.kind == Control::Button && control.id == IdCharacter)
            Text(c, "CHARACTER", control.rect.left() + 2.f, top + 84.f, title, TextDim);
    }

    // The bar
    SkPaint p;
    p.setColor(BarColor);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h - BarHeight + 1.f), p);

    auto hot = [&](size_t i) { return int(i) == m_hover || (m_drag == Drag::Control && m_controls[i].param == m_dragParam && m_dragParam >= 0); };
    m_balanceHot = false;

    for (size_t i = 0; i < m_controls.size(); i++)
        m_balanceHot |= m_controls[i].kind == Control::Ring && hot(i);

    for (size_t i = 0; i < m_controls.size(); i++)
        drawControl(c, m_controls[i], hot(i));

    // The latency, after the bar's left buttons
    const int latency { m_plugin.engine.latency() };
    float leftEnd { 0.f };

    for (const Control &control : m_controls)
        if (control.kind == Control::BarButton && control.id == IdLookaheadMax)
            leftEnd = control.rect.right();

    if (latency > 0)
        Text(c, Format("Latency %.1f ms", 1000.0 * latency / m_plugin.engine.sampleRate()), leftEnd + 10.f, m_h - BarHeight * 0.5f + 4.f, Font(10.5f), TextFaint);
}

void Canvas::drawControl(SkCanvas &c, const Control &control, bool hot)
{
    SkPaint p;
    p.setAntiAlias(true);
    const SkFont font { Font(11.5f) }, small { Font(9.5f, true) };
    const double value { control.param >= 0 ? get(control.param) : 0.0 };

    switch (control.kind)
    {
    case Control::Knob:
    {
        const SkPoint at { control.center };
        const float r { control.radius };
        DrawKnob(c, at, r, toNorm(control.param, value), control.bipolar, Accent, control.enabled, hot);
        Text(c, control.name, at.x(), at.y() - r - 9.f, small, control.enabled ? TextDim : TextFaint, 0);

        // (Wet Gain's value gives way to the balance while its ring is used)
        if (!(control.param == Param::WetGain && m_balanceHot))
            Text(c, ValueText(control.param, value), at.x(), at.y() + r + 16.f, font, control.enabled ? (hot ? TextBright : 0xFFC4C8CF) : TextFaint, 0);

        // Threshold: the side chain's level around it, and where Auto Threshold has it
        if (control.param == Param::Threshold)
        {
            const SkRect arc { SkRect::MakeLTRB(at.x() - r - 5.f, at.y() - r - 5.f, at.x() + r + 5.f, at.y() + r + 5.f) };
            p.setStyle(SkPaint::kStroke_Style);
            p.setStrokeWidth(2.f);
            p.setStrokeCap(SkPaint::kRound_Cap);
            p.setColor(0xFF24272D);
            c.drawArc(arc, 135.f, 270.f, false, p);
            const float level { float(std::clamp((double(m_level) + 60.0) / 60.0, 0.0, 1.0)) };

            if (level > 0.002f)
            {
                p.setColor(level >= float(toNorm(Param::Threshold, m_plugin.engine.thresholdNow.load(std::memory_order_relaxed))) ? Live : 0xFF8F96A3);
                c.drawArc(arc, 135.f, 270.f * level, false, p);
            }

            if (get(Param::AutoThreshold) > 0.5)
            {
                const float t { float(toNorm(Param::Threshold, m_plugin.engine.thresholdNow.load(std::memory_order_relaxed))) };
                const float angle { SkDegreesToRadians(135.f + 270.f * t) };
                const SkVector dir { std::cos(angle), std::sin(angle) };
                p.setColor(Accent);
                c.drawLine(at + dir * (r + 1.f), at + dir * (r + 9.f), p);
            }
        }

        break;
    }
    case Control::Ring:
    {
        // Wet Gain's mid/side balance: from the top, to the left for mid, to the right for side
        const SkPoint at { control.center };
        const float r { control.radius + 6.f };
        const SkRect arc { SkRect::MakeLTRB(at.x() - r, at.y() - r, at.x() + r, at.y() + r) };
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(hot ? 4.f : 3.f);
        p.setStrokeCap(SkPaint::kRound_Cap);
        p.setColor(0xFF24272D);
        c.drawArc(arc, 270.f - 120.f, 240.f, false, p);

        if (std::abs(value) > 0.005)
        {
            p.setColor(ScColor);
            c.drawArc(arc, 270.f, float(value) * 120.f, false, p);
        }

        if (hot)
            Text(c, ValueText(Param::WetBalance, value), at.x(), at.y() + control.radius + 16.f, font, ScColor, 0);

        break;
    }
    case Control::Slider:
    {
        const SkRect r { control.rect };
        Text(c, control.name, r.left(), r.top() + 10.f, small, control.enabled ? TextDim : TextFaint);
        Text(c, ValueText(control.param, value), r.right(), r.top() + 10.f, Font(10.5f), control.enabled ? (hot ? TextBright : 0xFFC4C8CF) : TextFaint, 1);
        const SkRect track { SkRect::MakeLTRB(r.left(), r.top() + 18.f, r.right(), r.top() + 22.f) };
        p.setColor(0xFF2A2D33);
        c.drawRRect(SkRRect::MakeRectXY(track, 2.f, 2.f), p);
        const float t { float(std::clamp(toNorm(control.param, value), 0.0, 1.0)) };

        if (control.enabled)
        {
            p.setColor(Accent);
            c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(track.left(), track.top(), track.left() + track.width() * t, track.bottom()), 2.f, 2.f), p);
            p.setColor(hot ? SK_ColorWHITE : 0xFFD8DBE0);
            c.drawCircle(track.left() + track.width() * t, track.centerY(), hot ? 5.5f : 4.5f, p);
        }

        break;
    }
    case Control::Toggle:
    {
        const SkRect r { control.rect };
        p.setColor(control.on ? Alpha(Accent, 0.22f) : hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        Text(c, control.name, r.centerX(), r.centerY() + (r.height() < 20.f ? 3.5f : 4.f), r.height() < 20.f ? small : Font(11.f), control.on ? Accent : TextBright, 0);
        break;
    }
    case Control::Button:
    {
        const SkRect r { control.rect };
        p.setColor(hot && control.enabled ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 6.f, 6.f), p);
        Text(c, control.name, r.left() + 10.f, r.centerY() + 4.5f, control.id == IdStyle ? Font(13.5f, true) : font, control.enabled ? TextBright : TextFaint);
        DrawIcon(c, Icon::Down, r.right() - 12.f, r.centerY(), 3.f, control.enabled ? TextDim : TextFaint);
        break;
    }
    case Control::BarButton:
    case Control::BarValue:
    {
        const SkRect r { control.rect };
        const bool bypass { control.param == Param::Bypass };
        const bool on { control.on };
        p.setColor(on ? Alpha(bypass ? Reduction : Accent, 0.22f) : hot ? ButtonHover : 0x00000000);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        const std::string text { control.kind == Control::BarValue ? control.name + " " + ValueText(control.param, value) : control.name };
        const SkColor color { on ? (bypass ? 0xFFFF7A7A : Accent) : TextBright };

        if (bypass)
        {
            DrawIcon(c, Icon::Power, r.left() + 14.f, r.centerY(), 4.f, color);
            Text(c, text, r.centerX() + 7.f, r.centerY() + 4.f, font, color, 0);
        }
        else
            Text(c, text, r.centerX() - (control.menu ? 6.f : 0.f), r.centerY() + 4.f, font, color, 0);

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

int Canvas::scNodeAt(SkPoint p) const noexcept
{
    if (!m_plugin.view.sideChain || !scPlot().makeOutset(6.f, 6.f).contains(p.x(), p.y()))
        return -1;

    int best { -1 };
    float bestDistance { 10.f };

    for (int b = 0; b < ScBands; b++)
        if (scBand(b).used)
            if (const float d { SkPoint::Distance(p, scNode(b)) }; d < bestDistance)
            {
                best = b;
                bestDistance = d;
            }

    return best;
}

void Canvas::openMenu(std::vector<Menu::Item> items, SkRect anchor, std::function<void(int)> pick)
{
    // Below the knob panel's buttons would leave the view: the menus open above whatever opened them
    const bool above { anchor.bottom() > m_h * 0.5f };
    m_menu.open(std::move(items), above ? SkPoint { anchor.left(), anchor.top() } : SkPoint { anchor.left(), anchor.bottom() }, above, m_w, m_h, std::move(pick));
    redraw();
}

void Canvas::action(int id, SkRect anchor)
{
    const Settings s { m_plugin.params.settings() };

    switch (id)
    {
    case IdStyle:
    {
        std::vector<Menu::Item> items;
        const char *category { nullptr };

        for (int i = 0; i < int(Style::Count); i++)
        {
            const Style style { Style(i) };

            if (!category || std::string(category) != StyleCategory(style))
            {
                if (category)
                    items.push_back(Menu::Separator());

                category = StyleCategory(style);
                items.push_back(Menu::Header(category));
            }

            items.push_back(Menu::Entry(StyleName(style), i, style == s.style));
        }

        openMenu(std::move(items), anchor, [this](int i) { m_plugin.change(Param::Style, i); });
        break;
    }
    case IdCharacter:
    {
        std::vector<Menu::Item> items;

        for (int i = 0; i < int(Character::Count); i++)
            items.push_back(Menu::Entry(CharacterName(Character(i)), i, Character(i) == s.character));

        openMenu(std::move(items), anchor, [this](int i) { m_plugin.change(Param::Character, i); });
        break;
    }
    case IdScInput:
    {
        std::vector<Menu::Item> items;

        for (int i = 0; i < int(ScInput::Count); i++)
            items.push_back(Menu::Entry(ScInputName(ScInput(i)), i, ScInput(i) == s.scInput));

        openMenu(std::move(items), anchor, [this](int i) { m_plugin.change(Param::ScInput, i); });
        break;
    }
    case IdLinkMode:
    {
        static const char *const help[] { "Mid: link up to 100%, then compress the mid", "Side: compress the side",
                                          "M>S: the mid triggers the side", "S>M: the side triggers the mid" };
        std::vector<Menu::Item> items;

        for (int i = 0; i < int(LinkMode::Count); i++)
            items.push_back(Menu::Entry(help[i], i, LinkMode(i) == s.linkMode));

        openMenu(std::move(items), anchor, [this](int i) { m_plugin.change(Param::LinkMode, i); });
        break;
    }
    case IdOversampling:
    {
        std::vector<Menu::Item> items;

        for (int o = 0; o < OversamplingCount; o++)
        {
            const int latency { m_plugin.engine.latency(s.lookaheadMax, o) };
            items.push_back(Menu::Entry(std::string(EQ::OversamplingName(o)) + Format("  (%.1f ms)", 1000.0 * latency / m_plugin.engine.sampleRate()), o, o == s.oversampling));
        }

        openMenu(std::move(items), anchor, [this](int o) { m_plugin.change(Param::Oversampling, o); });
        break;
    }
    case IdLookaheadMax:
    {
        std::vector<Menu::Item> items { Menu::Header("Maximum lookahead") };

        for (int l = 0; l < LookaheadMaxCount; l++)
            items.push_back(Menu::Entry(ValueText(Param::LookaheadMax, l), l, l == s.lookaheadMax));

        openMenu(std::move(items), anchor, [this](int l) { m_plugin.change(Param::LookaheadMax, l); });
        break;
    }
    case IdScale:
    {
        std::vector<Menu::Item> items { Menu::Header("Display range") };

        for (int i = 0; i < ScaleCount; i++)
            items.push_back(Menu::Entry(Format("%.0f dB", Scales[i]), i, i == m_plugin.view.scale));

        openMenu(std::move(items), anchor, [this](int i) { m_plugin.view.scale = i; });
        break;
    }
    case IdKnee:
        m_plugin.view.knee = !m_plugin.view.knee;
        break;
    case IdSideChain:
        m_plugin.view.sideChain = !m_plugin.view.sideChain;
        m_scSelected = m_hoverNode = -1;
        break;
    }

    redraw();
}

void Canvas::press(const Control &control, SkPoint p)
{
    if (!control.enabled)
        return;

    if (control.value())
    {
        // A double click: the default
        const UInt64 now { CZTime::Ms() };

        if (DoubleClick(m_lastPress, now))
        {
            m_plugin.change(control.param, Info(control.param).def);
            redraw();
            return;
        }

        m_drag = Drag::Control;
        m_dragParam = control.param;
        m_dragFrom = p;
        m_dragNorm = toNorm(control.param, get(control.param));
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

void Canvas::scBandMenu(int band, SkPoint at)
{
    using namespace EQ;
    const Band b { scBand(band) };
    static const Shape shapes[] { Shape::LowCut, Shape::LowShelf, Shape::Bell, Shape::Notch, Shape::BandPass, Shape::HighShelf, Shape::HighCut, Shape::TiltShelf };
    std::vector<Menu::Item> items { Menu::Header("Shape") };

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
    items.push_back(Menu::Entry(b.enabled ? "Bypass" : "Enable", 200));
    items.push_back(Menu::Entry("Remove", 201));

    m_menu.open(std::move(items), at, false, m_w, m_h, [this, band](int id) {
        if (id == 200)
            m_plugin.change(Comp::Param::Of(band, EQ::Param::Enabled), scBand(band).enabled ? 0 : 1);
        else if (id == 201)
            scRemove(band);
        else if (id >= 100)
            m_plugin.change(Comp::Param::Of(band, EQ::Param::Slope), id - 100);
        else
        {
            m_plugin.change(Comp::Param::Of(band, EQ::Param::Shape), id);
            m_plugin.change(Comp::Param::Of(band, EQ::Param::Slope), DefaultSlope(Shape(id)));
        }
    });

    redraw();
}

int Canvas::scCreate(double freq, double gain) noexcept
{
    using namespace EQ;
    int index { -1 };

    for (int b = 0; b < ScBands && index < 0; b++)
        if (!scBand(b).used)
            index = b;

    if (index < 0)
        return -1;

    // Low and high ends: cuts (what a side chain mostly wants); elsewhere a bell
    const Shape shape { freq < 60.0 ? Shape::LowCut : freq > 12000.0 ? Shape::HighCut : Shape::Bell };
    const bool cut { shape != Shape::Bell };
    m_plugin.change(Comp::Param::Of(index, EQ::Param::Shape), int(shape));
    m_plugin.change(Comp::Param::Of(index, EQ::Param::Slope), DefaultSlope(shape));
    m_plugin.change(Comp::Param::Of(index, EQ::Param::Freq), NormFromFreq(cut ? (shape == Shape::LowCut ? 100.0 : 10000.0) : freq));
    m_plugin.change(Comp::Param::Of(index, EQ::Param::Gain), cut ? 0.0 : std::clamp(std::round(gain * 10.0) / 10.0, -ScRange, ScRange));
    m_plugin.change(Comp::Param::Of(index, EQ::Param::Q), NormFromQ(cut ? 0.71 : 1.0));
    m_plugin.change(Comp::Param::Of(index, EQ::Param::Placement), 0);
    m_plugin.change(Comp::Param::Of(index, EQ::Param::Enabled), 1);
    m_plugin.change(Comp::Param::Of(index, EQ::Param::Used), 1);
    return index;
}

void Canvas::scRemove(int band) noexcept
{
    for (int k = 0; k < EQ::Param::BandParams; k++)
    {
        const int param { Comp::Param::Of(band, k) };
        m_plugin.change(param, Info(param).def);
    }

    if (m_scSelected == band)
        m_scSelected = -1;

    m_hoverNode = -1;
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
        // Up and to the right raise it: 200 px is the whole range (2000 with Shift)
        const float d { (p.x() - m_dragFrom.x()) - (p.y() - m_dragFrom.y()) };
        m_plugin.set(m_dragParam, fromNorm(m_dragParam, m_dragNorm + double(d) / (fine ? 2000.0 : 200.0)));
        redraw();
        return;
    }
    case Drag::Threshold:
    {
        const double db { m_dragValue + (levelDbAt(p.y()) - levelDbAt(m_dragFrom.y())) * (fine ? 0.1 : 1.0) };
        m_plugin.set(Param::Threshold, std::round(db * 10.0) / 10.0);
        redraw();
        return;
    }
    case Drag::Knee:
    {
        const SkRect r { knee() };
        const double db { m_dragValue + double((p.x() - m_dragFrom.x()) / r.width()) * scale() * (fine ? 0.1 : 1.0) };
        m_plugin.set(Param::Threshold, std::round(db * 10.0) / 10.0);
        m_plugin.set(Param::Ratio, RatioFromNorm(m_dragValue2 - double(p.y() - m_dragFrom.y()) / (fine ? 2000.0 : 200.0)));
        redraw();
        return;
    }
    case Drag::Node:
    {
        using namespace EQ;
        const int b { m_scSelected };
        const Band bd { scBand(b) };
        const float k { fine ? 0.1f : 1.f };
        const float x { scX(m_dragValue) + (p.x() - m_dragFrom.x()) * k };
        m_plugin.set(Comp::Param::Of(b, EQ::Param::Freq), NormFromFreq(std::clamp(scFreqAt(x), 20.0, 20000.0)));

        if (HasGain(bd.shape))
            m_plugin.set(Comp::Param::Of(b, EQ::Param::Gain), std::clamp(scDbAt(scY(m_dragValue2) + (p.y() - m_dragFrom.y()) * k), -ScRange, ScRange));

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

    const int hover { controlAt(p) }, node { hover < 0 ? scNodeAt(p) : -1 };

    if (hover != m_hover || node != m_hoverNode)
    {
        m_hover = hover;
        m_hoverNode = node;
        redraw();
    }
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
        case Drag::Control:
            m_plugin.end(m_dragParam);
            break;
        case Drag::Threshold:
            m_plugin.end(Param::Threshold);
            break;
        case Drag::Knee:
            m_plugin.end(Param::Threshold);
            m_plugin.end(Param::Ratio);
            break;
        case Drag::Node:
            m_plugin.end(Comp::Param::Of(m_scSelected, EQ::Param::Freq));
            m_plugin.end(Comp::Param::Of(m_scSelected, EQ::Param::Gain));
            break;
        default:
            break;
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

    const int node { scNodeAt(p) };

    if (e.button == BTN_RIGHT)
    {
        if (node >= 0)
        {
            m_scSelected = node;
            scBandMenu(node, p);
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

    /* The side chain panel: its EQ's bands */
    const SkRect sc { scPanel() };

    if (!sc.isEmpty() && sc.contains(p.x(), p.y()))
    {
        const UInt64 now { CZTime::Ms() };
        const bool twice { now - m_lastPress < CZMouseSettings::DoubleClickMs() && SkPoint::Distance(p, m_lastPressAt) < 6.f };
        m_lastPress = twice ? 0 : now;
        m_lastPressAt = p;

        if (node >= 0)
        {
            m_scSelected = node;
            const EQ::Band b { scBand(node) };

            if (Alt())
            {
                m_plugin.change(Comp::Param::Of(node, EQ::Param::Enabled), b.enabled ? 0 : 1);
                return;
            }

            m_drag = Drag::Node;
            m_dragFrom = p;
            m_dragValue = b.freq;
            m_dragValue2 = b.gain;
            m_plugin.begin(Comp::Param::Of(node, EQ::Param::Freq));
            m_plugin.begin(Comp::Param::Of(node, EQ::Param::Gain));

            if (scene())
                scene()->setPointerGrab(this);
        }
        else if (twice && scPlot().contains(p.x(), p.y()))
            m_scSelected = scCreate(scFreqAt(p.x()), scDbAt(p.y()));
        else
            m_scSelected = -1;

        redraw();
        return;
    }

    /* The knee display: across for the threshold, up and down for the ratio */
    if (const SkRect k { knee() }; !k.isEmpty() && k.contains(p.x(), p.y()))
    {
        m_drag = Drag::Knee;
        m_dragFrom = p;
        m_dragValue = get(Param::Threshold);
        m_dragValue2 = NormFromRatio(get(Param::Ratio));
        m_plugin.begin(Param::Threshold);
        m_plugin.begin(Param::Ratio);

        if (scene())
            scene()->setPointerGrab(this);

        return;
    }

    /* The level display: the threshold line (anywhere, when it's double clicked: there) */
    if (const SkRect r { levels() }; r.contains(p.x(), p.y()))
    {
        const UInt64 now { CZTime::Ms() };
        const bool twice { now - m_lastPress < CZMouseSettings::DoubleClickMs() };
        m_lastPress = twice ? 0 : now;
        const double threshold { get(Param::Threshold) };

        if (twice)
        {
            m_plugin.change(Param::Threshold, std::round(levelDbAt(p.y()) * 10.0) / 10.0);
            return;
        }

        if (std::abs(p.y() - levelY(threshold)) < 6.f)
        {
            m_drag = Drag::Threshold;
            m_dragFrom = p;
            m_dragValue = threshold;
            m_plugin.begin(Param::Threshold);

            if (scene())
                scene()->setPointerGrab(this);
        }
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
            m_plugin.change(control.param, fromNorm(control.param, toNorm(control.param, get(control.param)) + steps * (fine ? 0.002 : 0.02)));

        redraw();
        return;
    }

    // A side chain band: its Q (or its slope, for cuts)
    if (const int b { scNodeAt(p) }; b >= 0)
    {
        using namespace EQ;
        const Band bd { scBand(b) };

        if ((bd.shape == Shape::LowCut || bd.shape == Shape::HighCut) && !fine)
        {
            int slope { bd.slope };

            do
                slope += steps > 0 ? 1 : -1;
            while (slope >= 0 && slope < BrickwallSlope && !SlopeAllowed(bd.shape, slope));

            if (slope >= 0 && slope < BrickwallSlope)
                m_plugin.change(Comp::Param::Of(b, EQ::Param::Slope), slope);
        }
        else
            m_plugin.change(Comp::Param::Of(b, EQ::Param::Q), NormFromQ(bd.q) + steps * (fine ? 0.004 : 0.025));

        redraw();
        return;
    }

    // The displays: the threshold
    if (display().contains(p.x(), p.y()) && !scPanel().contains(p.x(), p.y()))
    {
        m_plugin.change(Param::Threshold, get(Param::Threshold) + steps * (fine ? 0.1 : 1.0));
        redraw();
    }
}

void Canvas::pointerLeaveEvent(const CZPointerLeaveEvent &e)
{
    AKBakeable::pointerLeaveEvent(e);

    if (m_hover >= 0 || m_hoverNode >= 0)
    {
        m_hover = m_hoverNode = -1;
        redraw();
    }
}

void Canvas::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    AKBakeable::keyboardKeyEvent(e);

    if (!e.isPressed)
        return;

    if ((e.code == KEY_DELETE || e.code == KEY_BACKSPACE) && m_scSelected >= 0 && m_plugin.view.sideChain)
        scRemove(m_scSelected);
    else if (e.code == KEY_ESC)
    {
        m_menu.close();
        m_scSelected = -1;
        redraw();
    }
}

}
