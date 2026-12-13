/*
 * AudioBox Limit: the user interface, made with Kay (one node drawn with Skia), laid out like FabFilter
 * Pro-L 2:
 *
 * [ GAIN | the level display: input, output, gain reduction (red, its peaks labeled), loudness | meters ]
 * [ STYLES        LOOKAHEAD  ATTACK  RELEASE  CHANNEL LINK         OUTPUT  DC  Side Chain  Unity  Audition ]
 * [ Advanced  Oversampling ▾  True Peak Limiting  Dither ▾        Display ▾  Meter ▾  TP  Out  Bypass       ]
 *
 * The gain slider: drag (Shift: finer, Alt: the output level follows down so the loudness stays), the
 * wheel, double click for 0 dB. The meters' readouts reset on a click. With the Loudness scale the
 * meters become a loudness panel (momentary, short-term, integrated, range, the target).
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
#include <linux/input-event-codes.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

using namespace CZ;

namespace Limit
{

using namespace AB;

namespace
{

/* Colors */
constexpr SkColor Top { 0xFF22252B }, Bottom { 0xFF141619 };
constexpr SkColor DisplayTop { 0xFF1A1E26 }, DisplayBottom { 0xFF0F1116 };
constexpr SkColor Grid { 0x10FFFFFF }, GridLabel { 0xFF5C626C };
constexpr SkColor TextBright { 0xFFE4E6EA }, TextDim { 0xFF8A8F98 }, TextFaint { 0xFF5A5F68 };
constexpr SkColor Button { 0xFF2C3037 }, ButtonHover { 0xFF393E46 };
constexpr SkColor BarColor { 0xFF15171A }, Off { 0xFFFF5A5A };
constexpr SkColor Accent { 0xFF4C9BFF }, InputColor { 0xFF8E9AB0 }, OutputColor { 0xFF2F6FD8 };
constexpr SkColor ReductionColor { 0xFFE8434A }, PeakLabel { 0xFFFFD34D }, LoudnessColor { 0xFFE9EEF5 };
constexpr SkColor TpGreen { 0xFF5BD68A }, TpOrange { 0xFFFFA43D };

constexpr float BarHeight { 30.f }, PanelHeight { 112.f }, SliderWidth { 62.f }, Step { 2.f };

enum Id { IdAdvanced, IdOversampling, IdDither, IdDisplay, IdMeter, IdTpMeter, IdTarget, IdTimeScale, IdRange, IdReset, IdPause, IdStyle0 };

struct Control
{
    enum Kind { Knob, Toggle, Chip, BarButton, BarValue, Small };
    Kind kind;
    int param { -1 };
    int id { -1 };
    SkRect rect {};
    SkPoint center {};
    float radius { 0.f };
    std::string name;
    bool on { false }, menu { false }, enabled { true };
    SkColor color { Accent };

    bool hit(SkPoint p) const noexcept
    {
        if (kind == Knob)
            return SkPoint::Distance(p, center) <= radius + 2.f;

        return rect.contains(p.x(), p.y());
    }

    bool value() const noexcept { return kind == Knob || kind == BarValue; }
};

double GainDb(float gain) noexcept { return gain > 1e-10f ? 20.0 * std::log10(double(gain)) : -200.0; }

/// One column of the level display.
struct Column
{
    float in { -200.f }, out { -200.f }, reduction { 0.f }, loudness { -200.f };

    void add(const Engine::Frame &f) noexcept
    {
        in = std::max(in, f.in);
        out = std::max(out, f.out);
        reduction = std::max(reduction, f.reduction);
        loudness = f.loudness;
    }

    void add(const Column &c) noexcept
    {
        in = std::max(in, c.in);
        out = std::max(out, c.out);
        reduction = std::max(reduction, c.reduction);
        loudness = c.loudness;
    }
};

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
    enum class Drag { None, Control, Gain };

    void redraw() noexcept { addChange(CHRedraw); }
    SkPoint pointer() const noexcept;
    void tick() noexcept;
    void collect() noexcept;
    double get(int param) const noexcept { return m_plugin.params.get(param); }
    ViewSettings &view() noexcept { return m_plugin.view; }
    const ViewSettings &view() const noexcept { return m_plugin.view; }
    bool loudness() const noexcept { return view().meter == 6; }

    /* Geometry */
    void arrange() noexcept;
    float mainBottom() const noexcept { return m_h - BarHeight - (view().advanced ? PanelHeight : 0.f); }
    float metersWidth() const noexcept { return loudness() ? 236.f : 124.f; }
    SkRect slider() const noexcept { return SkRect::MakeLTRB(20.f, 40.f, SliderWidth - 18.f, mainBottom() - 36.f); }
    SkRect display() const noexcept { return SkRect::MakeLTRB(SliderWidth, 8.f, m_w - metersWidth() - 6.f, mainBottom() - 8.f); }
    SkRect meters() const noexcept { return SkRect::MakeLTRB(m_w - metersWidth(), 8.f, m_w - 8.f, mainBottom() - 8.f); }
    double displayRange() const noexcept;
    float levelY(double db) const noexcept;

    /* Drawing */
    void draw(SkCanvas &c);
    void drawSlider(SkCanvas &c);
    void drawDisplay(SkCanvas &c);
    void drawMeters(SkCanvas &c);
    void drawLoudness(SkCanvas &c);
    void drawPanel(SkCanvas &c);
    void drawControl(SkCanvas &c, const Control &control, bool hot);

    /* Editing */
    int controlAt(SkPoint p) const noexcept;
    void press(const Control &control, SkPoint p);
    void action(int id, SkRect anchor);
    void openMenu(std::vector<Menu::Item> items, SkRect anchor, std::function<void(int)> pick);
    void setGain(double db, bool keepLoudness) noexcept;

    Plugin &m_plugin;
    CZTimer m_timer;
    float m_w { 0.f }, m_h { 0.f };
    std::vector<Control> m_controls;

    /* The level display's history */
    std::vector<Column> m_columns;
    Column m_pending;
    int m_pendingFrames { 0 }, m_perColumn { 2 }, m_mode { -1 };
    uint32_t m_read { 0 };

    /* Meters */
    float m_peak[2] { -200.f, -200.f }, m_rms[2] { -200.f, -200.f }, m_reduction { 0.f };
    float m_peakHold[2] { -200.f, -200.f };
    UInt64 m_lastTick { 0 }, m_holdUntil[2] {};

    /* Interaction */
    int m_hover { -1 };
    bool m_hoverSlider { false };
    Drag m_drag { Drag::None };
    int m_dragParam { -1 };
    SkPoint m_dragFrom {};
    double m_dragNorm { 0.0 }, m_dragGain { 0.0 }, m_dragOutput { 0.0 };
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
    layout().setMinHeight(420.f);
    setKeyboardFocusable(true);
    m_timer.start(33);
    m_read = plugin.engine.framesWritten.load(std::memory_order_acquire);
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
    const double dt { m_lastTick ? std::min(double(now - m_lastTick) / 1000.0, 0.2) : 0.033 };
    m_lastTick = now;

    for (int c = 0; c < 2; c++)
    {
        const float peak { float(GainDb(engine.outPeak[c].exchange(0.f, std::memory_order_relaxed))) };
        const float rms { float(GainDb(engine.outRms[c].exchange(0.f, std::memory_order_relaxed))) };
        m_peak[c] = std::max(peak, m_peak[c] - float(26.0 * dt));
        m_rms[c] = std::max(rms, m_rms[c] - float(12.0 * dt));

        if (peak >= m_peakHold[c] || now > m_holdUntil[c])
        {
            m_peakHold[c] = std::max(peak, now > m_holdUntil[c] ? m_peakHold[c] - float(20.0 * dt) : m_peakHold[c]);

            if (peak >= m_peakHold[c])
                m_holdUntil[c] = now + 1500;
        }
    }

    const float reduction { engine.reductionNow.exchange(0.f, std::memory_order_relaxed) };
    m_reduction = std::max(reduction, m_reduction - float(20.0 * dt));
    collect();
    redraw();
}

void Canvas::collect() noexcept
{
    // The display's speed: frames (5 ms each) per column of 2 pixels
    Engine &engine { m_plugin.engine };
    const int mode { view().display };
    const int width { std::max(2, int(display().width() / Step)) };

    if (mode != m_mode)
    {
        m_mode = mode;
        m_columns.clear();
        m_pending = Column {};
        m_pendingFrames = 0;
        m_perColumn = mode == 1 ? 2 : mode == 3 ? 1 : 8;
    }

    const uint32_t written { engine.framesWritten.load(std::memory_order_acquire) };

    if (written - m_read > Engine::Frames)
        m_read = written - Engine::Frames;

    for (; m_read != written; m_read++)
    {
        m_pending.add(engine.frames[m_read % Engine::Frames]);

        if (++m_pendingFrames < m_perColumn)
            continue;

        m_columns.push_back(m_pending);
        m_pending = Column {};
        m_pendingFrames = 0;

        if (int(m_columns.size()) <= width)
            continue;

        switch (mode)
        {
        case 0:
            // Slow Down: it fills the width, then jumps back a third
            m_columns.erase(m_columns.begin(), m_columns.begin() + width / 3);
            break;
        case 3:
        {
            // Infinite: everything since it started, ever denser
            std::vector<Column> merged;

            for (size_t i = 0; i + 1 < m_columns.size(); i += 2)
            {
                Column c { m_columns[i] };
                c.add(m_columns[i + 1]);
                merged.push_back(c);
            }

            m_columns = std::move(merged);
            m_perColumn *= 2;
            break;
        }
        default:
            m_columns.erase(m_columns.begin(), m_columns.begin() + (int(m_columns.size()) - width));
            break;
        }
    }
}

/* -------------------------------------------- Geometry ------------------------------------------- */

double Canvas::displayRange() const noexcept
{
    switch (view().meter)
    {
    case 0: return 16.0;
    case 2: return 48.0;
    default: return 32.0;
    }
}

float Canvas::levelY(double db) const noexcept
{
    const SkRect r { display() };
    return r.top() + float(std::clamp(-db / displayRange(), 0.0, 1.0)) * r.height();
}

void Canvas::arrange() noexcept
{
    m_controls.clear();

    if (m_w <= 0.f)
        return;

    const Settings s { m_plugin.params.settings() };

    /* The advanced settings */
    if (view().advanced)
    {
        const float top { m_h - BarHeight - PanelHeight };

        for (int st = 0; st < int(Style::Count); st++)
        {
            Control chip { Control::Chip, Param::StyleParam, IdStyle0 + st };
            chip.rect = SkRect::MakeXYWH(14.f + float(st % 4) * 78.f, top + 22.f + float(st / 4) * 30.f, 74.f, 24.f);
            chip.name = StyleName(Style(st));
            chip.on = int(s.style) == st;
            m_controls.push_back(chip);
        }

        auto knob = [&](int param, const char *name, float cx, float r, SkColor color = Accent) {
            Control k { Control::Knob, param };
            k.center = { cx, top + 60.f };
            k.radius = r;
            k.name = name;
            k.color = color;
            m_controls.push_back(k);
        };

        const float x0 { 360.f }, span { std::max(60.f, (m_w - 360.f - 330.f) / 5.f) };
        knob(Param::Lookahead, "LOOKAHEAD", x0 + span * 0.5f, 20.f);
        knob(Param::Attack, "ATTACK", x0 + span * 1.5f, 20.f);
        knob(Param::Release, "RELEASE", x0 + span * 2.5f, 20.f);
        knob(Param::LinkTransients, "TRANSIENTS", x0 + span * 3.5f, 20.f, 0xFFB8C4D6);
        knob(Param::LinkRelease, "RELEASE", x0 + span * 4.5f, 20.f, 0xFFB8C4D6);
        knob(Param::Output, "OUTPUT", m_w - 270.f, 26.f, 0xFFE9EEF5);

        const char *names[] { "Filter DC", "Side Chain", "Unity Gain", "Audition" };
        const int params[] { Param::DcFilter, Param::SideChain, Param::UnityGain, Param::Audition };

        for (int i = 0; i < 4; i++)
        {
            Control t { Control::Toggle, params[i] };
            t.rect = SkRect::MakeXYWH(m_w - 220.f + float(i % 2) * 104.f, top + 26.f + float(i / 2) * 34.f, 98.f, 26.f);
            t.name = names[i];
            t.on = get(params[i]) > 0.5;
            t.color = i == 2 ? PeakLabel : Accent;
            m_controls.push_back(t);
        }
    }

    /* The loudness panel's buttons */
    if (loudness())
    {
        const SkRect m { meters() };
        auto small = [&](int id, const std::string &name, SkRect rect, bool menu, bool on = false) {
            Control b { Control::Small, -1, id };
            b.rect = rect;
            b.name = name;
            b.menu = menu;
            b.on = on;
            m_controls.push_back(b);
        };

        const ViewSettings &v { view() };
        small(IdTarget, Format("Target %.0f", TargetLufs[v.target]), SkRect::MakeXYWH(m.left() + 4.f, m.top() + 4.f, 104.f, 20.f), true);
        small(IdRange, v.loudnessRange ? "+18 LU" : "+9 LU", SkRect::MakeXYWH(m.left() + 112.f, m.top() + 4.f, 68.f, 20.f), true);
        small(IdPause, m_plugin.engine.pauseLoudness.load() ? "Paused" : "Pause", SkRect::MakeXYWH(m.right() - 50.f, m.top() + 4.f, 48.f, 20.f), false,
              m_plugin.engine.pauseLoudness.load());
        small(IdTimeScale, TimeScaleNames[v.timeScale], SkRect::MakeXYWH(m.left() + 4.f, m.bottom() - 24.f, 112.f, 20.f), true);
        small(IdReset, "Reset", SkRect::MakeXYWH(m.left() + 120.f, m.bottom() - 24.f, 56.f, 20.f), false);
    }

    /* The bar */
    {
        const float y { m_h - BarHeight + 4.f }, h { BarHeight - 8.f };
        float left { 8.f }, right { m_w - 8.f };

        auto bar = [&](Control::Kind kind, int param, int id, const std::string &name, float width, bool fromRight, bool menu, bool on) {
            Control b { kind, param, id };
            b.rect = fromRight ? SkRect::MakeLTRB(right - width, y, right, y + h) : SkRect::MakeXYWH(left, y, width, h);
            b.name = name;
            b.menu = menu;
            b.on = on;
            m_controls.push_back(b);

            if (fromRight)
                right -= width + 4.f;
            else
                left += width + 4.f;
        };

        const int bits { DitherBits[std::clamp(s.dither, 0, DitherCount - 1)] };
        const std::string dither { bits ? Format("%.0f Bits (", bits) + ShapingLetter(s.shaping) + ")" : std::string("Dither Off") };

        bar(Control::BarButton, -1, IdAdvanced, "Advanced", 84.f, false, false, view().advanced);
        bar(Control::BarButton, -1, IdOversampling, std::string("Oversampling ") + EQ::OversamplingName(s.oversampling), 150.f, false, true, false);
        bar(Control::BarButton, Param::TruePeak, -1, "True Peak Limiting", 136.f, false, false, s.truePeak);
        bar(Control::BarButton, -1, IdDither, dither, 112.f, false, true, bits > 0);

        bar(Control::BarButton, Param::Bypass, -1, "Bypass", 80.f, true, false, s.bypass);
        bar(Control::BarValue, Param::Output, -1, s.truePeak ? "Out" : "Out", 118.f, true, false, false);
        bar(Control::BarButton, -1, IdTpMeter, "TP", 36.f, true, false, view().truePeak);
        bar(Control::BarButton, -1, IdMeter, MeterNames[view().meter], 96.f, true, true, false);
        bar(Control::BarButton, -1, IdDisplay, DisplayNames[view().display], 104.f, true, true, false);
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
    drawSlider(c);

    if (loudness())
        drawLoudness(c);
    else
        drawMeters(c);

    if (view().advanced)
        drawPanel(c);

    SkPaint p;
    p.setColor(BarColor);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h - BarHeight + 1.f), p);

    for (size_t i = 0; i < m_controls.size(); i++)
    {
        const Control &control { m_controls[i] };
        drawControl(c, control, int(i) == m_hover || (m_drag == Drag::Control && control.param == m_dragParam && control.value()));
    }

    m_menu.draw(c, Accent);
}

void Canvas::drawSlider(SkCanvas &c)
{
    const SkRect r { slider() };
    const double gain { get(Param::Gain) };
    const float y { r.bottom() - float(gain / 30.0) * r.height() };
    SkPaint p;
    p.setAntiAlias(true);

    Text(c, "GAIN", r.centerX(), r.top() - 16.f, Font(9.f, true), TextDim, 0);
    p.setColor(0xFF0E1014);
    c.drawRRect(SkRRect::MakeRectXY(r, 4.f, 4.f), p);
    p.setColor(Alpha(Accent, m_hoverSlider || m_drag == Drag::Gain ? 0.75f : 0.55f));
    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(r.left() + 3.f, y, r.right() - 3.f, r.bottom() - 3.f), 3.f, 3.f), p);

    for (int db = 0; db <= 30; db += 6)
    {
        const float ty { r.bottom() - float(db / 30.0) * r.height() };
        p.setColor(0x30FFFFFF);
        c.drawRect(SkRect::MakeLTRB(r.right() + 2.f, ty, r.right() + 6.f, ty + 1.f), p);
    }

    // The handle
    p.setColor(m_hoverSlider || m_drag == Drag::Gain ? 0xFFF2F4F7 : 0xFFD3D8E0);
    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(r.left() - 5.f, y - 4.f, r.right() + 5.f, y + 4.f), 3.f, 3.f), p);
    Text(c, Format("%+.1f", gain), r.centerX(), r.bottom() + 18.f, Font(11.f, true), TextBright, 0);
    Text(c, "dB", r.centerX(), r.bottom() + 30.f, Font(9.f), TextDim, 0);
}

void Canvas::drawDisplay(SkCanvas &c)
{
    const SkRect r { display() };
    const Settings s { m_plugin.params.settings() };
    SkPaint p;
    p.setAntiAlias(true);

    {
        SkPaint bg;
        bg.setAntiAlias(true);
        const SkPoint pts[2] { { 0.f, r.top() }, { 0.f, r.bottom() } };
        const SkColor colors[2] { DisplayTop, DisplayBottom };
        bg.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawRRect(SkRRect::MakeRectXY(r, 6.f, 6.f), bg);
    }

    c.save();
    c.clipRRect(SkRRect::MakeRectXY(r, 6.f, 6.f), true);

    // The grid: dB from the top
    const double range { displayRange() };
    const double step { range <= 16.0 ? 2.0 : range <= 32.0 ? 4.0 : 6.0 };

    for (double db = 0.0; db <= range; db += step)
    {
        const float y { levelY(-db) };
        p.setColor(Grid);
        c.drawRect(SkRect::MakeLTRB(r.left(), y, r.right(), y + 1.f), p);
        Text(c, db == 0.0 ? std::string("0") : Format("%.0f", -db), r.right() - 6.f, y + 11.f, Font(9.5f), GridLabel, 1);
    }

    if (view().display == 4)
    {
        Text(c, "Display off", r.centerX(), r.centerY(), Font(11.f), TextFaint, 0);
        c.restore();
        return;
    }

    // The history: oldest on the left, the newest at the right edge (Slow Down and Infinite fill
    // from the left)
    const int count { int(m_columns.size()) };
    const bool fromLeft { view().display == 0 || view().display == 3 };
    auto columnX = [&](int i) { return fromLeft ? r.left() + float(i) * Step : r.right() - float(count - i) * Step; };

    if (count > 1)
    {
        auto area = [&](const std::function<float(const Column&)> &level, SkColor color, bool fromTop) {
            SkPathBuilder path;
            path.moveTo(columnX(0), fromTop ? r.top() : r.bottom());

            for (int i = 0; i < count; i++)
            {
                const float y { std::clamp(level(m_columns[size_t(i)]), r.top(), r.bottom()) };
                path.lineTo(columnX(i), y);
                path.lineTo(columnX(i) + Step, y);
            }

            path.lineTo(columnX(count - 1) + Step, fromTop ? r.top() : r.bottom());
            path.close();
            p.setColor(color);
            c.drawPath(path.detach(), p);
        };

        // The input (after the gain), the output in front, the gain reduction from the top
        area([&](const Column &col) { return levelY(col.in); }, Alpha(InputColor, 0.55f), false);
        area([&](const Column &col) { return levelY(col.out); }, Alpha(OutputColor, 0.9f), false);
        area([&](const Column &col) { return r.top() + float(std::min(double(col.reduction) / range, 1.0)) * r.height(); }, Alpha(ReductionColor, 0.85f), true);

        // The loudness, a thin line
        SkPathBuilder line;
        bool started { false };

        for (int i = 0; i < count; i++)
        {
            const float l { m_columns[size_t(i)].loudness };

            if (l < -150.f)
            {
                started = false;
                continue;
            }

            const float y { std::clamp(levelY(l), r.top(), r.bottom()) };

            if (!started)
                line.moveTo(columnX(i), y);
            else
                line.lineTo(columnX(i) + Step * 0.5f, y);

            started = true;
        }

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.25f);
        p.setColor(Alpha(LoudnessColor, 0.8f));
        c.drawPath(line.detach(), p);
        p.setStyle(SkPaint::kFill_Style);

        // The biggest reductions, labeled
        const int span { 40 };
        float lastLabel { -1000.f };

        for (int i = 0; i < count; i++)
        {
            const float gr { m_columns[size_t(i)].reduction };

            if (gr < 1.f)
                continue;

            bool peak { true };

            for (int j = std::max(0, i - span); j < std::min(count, i + span) && peak; j++)
                peak = m_columns[size_t(j)].reduction < gr || (m_columns[size_t(j)].reduction == gr && j >= i);

            if (!peak || columnX(i) - lastLabel < 36.f)
                continue;

            const float y { r.top() + float(std::min(double(gr) / range, 1.0)) * r.height() };
            Text(c, Format("-%.1f", gr), std::max(columnX(i), r.left() + 16.f), std::min(y + 13.f, r.bottom() - 4.f), Font(10.f, true), PeakLabel, 0);
            lastLabel = columnX(i);
        }
    }

    // The ceiling
    {
        const float y { levelY(s.outputDb) };

        if (s.outputDb > -range)
        {
            p.setColor(0x40FFFFFF);
            c.drawRect(SkRect::MakeLTRB(r.left(), y, r.right(), y + 1.f), p);
        }
    }

    // The style and the latency, at the corners
    Text(c, StyleName(s.style), r.left() + 10.f, r.bottom() - 10.f, Font(11.f, true), Alpha(TextBright, 0.6f));

    if (const int latency { m_plugin.engine.latency() }; latency > 0)
        Text(c, Format("Latency %.1f ms", 1000.0 * latency / m_plugin.engine.sampleRate()), r.right() - 30.f, r.bottom() - 10.f, Font(10.f), TextFaint, 1);

    if (s.bypass)
    {
        p.setColor(0x88000000);
        c.drawRect(r, p);
        Text(c, "Bypassed", r.centerX(), r.centerY(), Font(13.f, true), 0xFFFF7A7A, 0);
    }

    c.restore();
}

void Canvas::drawMeters(SkCanvas &c)
{
    const SkRect m { meters() };
    const Settings s { m_plugin.params.settings() };
    const Engine &engine { m_plugin.engine };
    const int scale { view().meter };
    SkPaint p;
    p.setAntiAlias(true);

    // The scale: the normal ones end at 0 dBFS, the K ones show 0 at -K
    const double k { scale == 3 ? 12.0 : scale == 4 ? 14.0 : scale == 5 ? 20.0 : 0.0 };
    const double range { scale == 0 ? 16.0 : scale == 2 ? 48.0 : k > 0.0 ? k + 30.0 : 32.0 };
    const SkRect area { SkRect::MakeLTRB(m.left() + 4.f, m.top() + 40.f, m.right(), m.bottom() - 4.f) };
    auto y = [&](double db) { return area.top() + float(std::clamp(-db / range, 0.0, 1.0)) * area.height(); };

    // The readouts: the highest peak (true peak when TP is on) and the most reduction; a click resets
    const bool tp { view().truePeak };
    const double most { tp ? engine.maxTruePeak.load() : engine.maxPeak.load() };
    const SkColor peakColor { most > 0.0 ? Off : tp && most > s.outputDb + 0.005 ? TpOrange : tp ? TpGreen : TextBright };
    Text(c, most < -150.0 ? std::string("-inf") : Format("%.1f", most), m.left() + 30.f, m.top() + 14.f, Font(11.f, true), peakColor, 0);
    Text(c, tp ? "dBTP" : "dB", m.left() + 30.f, m.top() + 27.f, Font(8.5f), TextFaint, 0);
    Text(c, Format("-%.1f", std::max(0.f, engine.maxReduction.load())), m.right() - 18.f, m.top() + 14.f, Font(11.f, true), ReductionColor, 0);
    Text(c, "GR", m.right() - 18.f, m.top() + 27.f, Font(8.5f), TextFaint, 0);

    // Two output bars (peak and, inside, RMS), then the gain reduction
    const float barW { 14.f };

    for (int ch = 0; ch < 2; ch++)
    {
        const float left { area.left() + 12.f + float(ch) * (barW + 3.f) };
        const SkRect bar { SkRect::MakeLTRB(left, area.top(), left + barW, area.bottom()) };
        p.setColor(0xFF0B0C0F);
        c.drawRect(bar, p);
        const SkColor color { m_peak[ch] > 0.f ? Off : s.unityGain ? PeakLabel : OutputColor };
        p.setColor(Alpha(color, 0.9f));
        c.drawRect(SkRect::MakeLTRB(bar.left(), y(m_peak[ch]), bar.right(), bar.bottom()), p);
        p.setColor(Alpha(0xFF9FC3FF, 0.85f));
        c.drawRect(SkRect::MakeLTRB(bar.left() + 3.f, y(m_rms[ch]), bar.right() - 3.f, bar.bottom()), p);
        p.setColor(0xFFE9EEF5);
        c.drawRect(SkRect::MakeLTRB(bar.left(), y(m_peakHold[ch]), bar.right(), y(m_peakHold[ch]) + 1.5f), p);
    }

    {
        const float left { area.left() + 12.f + 2.f * (barW + 3.f) + 14.f };
        const SkRect bar { SkRect::MakeLTRB(left, area.top(), left + barW, area.bottom()) };
        p.setColor(0xFF0B0C0F);
        c.drawRect(bar, p);
        p.setColor(Alpha(ReductionColor, 0.9f));
        c.drawRect(SkRect::MakeLTRB(bar.left(), bar.top(), bar.right(), bar.top() + float(std::min(double(m_reduction) / range, 1.0)) * bar.height()), p);
    }

    // Labels
    const double labelStep { range <= 16.0 ? 2.0 : range <= 32.0 ? 4.0 : 6.0 };

    for (double db = 0.0; db <= range + 0.01; db += labelStep)
    {
        const float ly { y(-db) };
        const double shown { k > 0.0 ? k - db : -db };
        Text(c, k > 0.0 && shown > 0.0 ? Format("+%.0f", shown) : Format("%.0f", shown), area.left() + 8.f, ly + 3.5f, Font(9.f), k > 0.0 && shown > 0.0 ? 0xFFE26A6A : GridLabel, 1);
    }

    if (k > 0.0)
        Text(c, Format("K-%.0f", k), area.centerX(), area.bottom() + 1.f, Font(8.5f, true), TextFaint, 0);
}

void Canvas::drawLoudness(SkCanvas &c)
{
    const SkRect m { meters() };
    const Engine &engine { m_plugin.engine };
    const ViewSettings &v { view() };
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(0xFF15181E);
    c.drawRRect(SkRRect::MakeRectXY(m, 6.f, 6.f), p);

    const double target { TargetLufs[v.target] }, over { v.loudnessRange ? 18.0 : 9.0 }, under { v.loudnessRange ? 36.0 : 18.0 };
    const SkRect area { SkRect::MakeLTRB(m.left() + 40.f, m.top() + 34.f, m.left() + 120.f, m.bottom() - 34.f) };
    auto y = [&](double lufs) { return area.bottom() - float(std::clamp((lufs - (target - under)) / (over + under), 0.0, 1.0)) * area.height(); };

    const float values[TimeScales] { engine.momentary.load(), engine.shortTerm.load(), engine.integrated.load() };
    const float shown { values[v.timeScale] };

    // The big meter for the time scale chosen, small ones for the others
    auto bar = [&](SkRect rect, float lufs, bool big) {
        p.setColor(0xFF0B0C0F);
        c.drawRect(rect, p);

        if (lufs < -150.f)
            return;

        const SkColor color { lufs > target + 1.0 ? TpOrange : lufs > target - 1.0 ? TpGreen : Accent };
        p.setColor(Alpha(color, big ? 0.9f : 0.7f));
        c.drawRect(SkRect::MakeLTRB(rect.left(), y(lufs), rect.right(), rect.bottom()), p);
    };

    bar(SkRect::MakeLTRB(area.left(), area.top(), area.left() + 34.f, area.bottom()), shown, true);
    int small { 0 };

    for (int t = 0; t < TimeScales; t++)
        if (t != v.timeScale)
        {
            const float left { area.left() + 40.f + float(small++) * 12.f };
            bar(SkRect::MakeLTRB(left, area.top(), left + 8.f, area.bottom()), values[t], false);
            Text(c, t == 0 ? "M" : t == 1 ? "S" : "I", left + 4.f, area.bottom() + 11.f, Font(8.5f, true), TextFaint, 0);
        }

    // The target, and the scale relative to it
    p.setColor(0xCCFFFFFF);
    c.drawRect(SkRect::MakeLTRB(area.left() - 4.f, y(target), area.left() + 38.f, y(target) + 1.5f), p);

    for (double lu = -under; lu <= over + 0.01; lu += v.loudnessRange ? 6.0 : 3.0)
        Text(c, Format(lu > 0 ? "+%.0f" : "%.0f", lu), area.left() - 8.f, y(target + lu) + 3.5f, Font(9.f), lu == 0.0 ? TextBright : GridLabel, 1);

    // The numbers
    const float tx { m.left() + 132.f };
    auto reading = [&](const char *name, float value, const char *unit, float at, bool lu = false) {
        Text(c, name, tx, at, Font(9.f, true), TextDim);
        Text(c, value < -150.f ? std::string("-inf") : Format(lu ? "%.1f" : "%.1f", value) + " " + unit, tx, at + 15.f, Font(12.f, true), TextBright);
    };

    reading("MOMENTARY", values[0], "LUFS", m.top() + 44.f);
    reading("SHORT TERM", values[1], "LUFS", m.top() + 82.f);
    reading("INTEGRATED", values[2], "LUFS", m.top() + 120.f);
    reading("RANGE", engine.range.load(), "LU", m.top() + 158.f, true);
    reading(v.timeScale == 0 ? "MAX MOMENTARY" : "MAX SHORT TERM", v.timeScale == 0 ? engine.maxMomentary.load() : engine.maxShortTerm.load(), "LUFS", m.top() + 196.f);

    const float tp { engine.maxTruePeak.load() };
    const double ceiling { get(Param::Output) };
    Text(c, "TRUE PEAK", tx, m.top() + 234.f, Font(9.f, true), TextDim);
    Text(c, tp < -150.f ? std::string("-inf") : Format("%.1f dBTP", tp), tx, m.top() + 249.f, Font(12.f, true), tp > 0.f ? Off : tp > ceiling + 0.005 ? TpOrange : TpGreen);
}

void Canvas::drawPanel(SkCanvas &c)
{
    const float top { m_h - BarHeight - PanelHeight };
    SkPaint p;
    p.setColor(0xFF1A1D22);
    c.drawRect(SkRect::MakeLTRB(0.f, top, m_w, top + PanelHeight), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, top, m_w, top + 1.f), p);

    const Style style { Style(int(get(Param::StyleParam))) };
    Text(c, "STYLE", 14.f, top + 15.f, Font(9.f, true), TextDim);
    Text(c, StyleDescription(style), 14.f, top + 98.f, Font(10.f), TextFaint);

    // Channel linking: one label over its two knobs
    float a { 0.f }, b { 0.f };

    for (const Control &control : m_controls)
    {
        if (control.param == Param::LinkTransients)
            a = control.center.x();
        else if (control.param == Param::LinkRelease)
            b = control.center.x();
    }

    if (a > 0.f && b > 0.f)
        Text(c, "CHANNEL LINK", (a + b) * 0.5f, top + 15.f, Font(9.f, true), TextFaint, 0);
}

void Canvas::drawControl(SkCanvas &c, const Control &control, bool hot)
{
    SkPaint p;
    p.setAntiAlias(true);
    const double value { control.param >= 0 ? get(control.param) : 0.0 };

    switch (control.kind)
    {
    case Control::Knob:
    {
        const SkPoint at { control.center };
        const float r { control.radius };
        DrawKnob(c, at, r, Norm(control.param, value), false, control.color, control.enabled, hot);
        Text(c, control.name, at.x(), at.y() - r - 8.f, Font(9.f, true), TextDim, 0);
        std::string text { ValueText(control.param, value) };

        if (control.param == Param::Output && get(Param::TruePeak) > 0.5)
            text = Format("%.1f dBTP", value);

        Text(c, text, at.x(), at.y() + r + 14.f, Font(10.5f), hot ? TextBright : 0xFFC4C8CF, 0);
        break;
    }
    case Control::Toggle:
    case Control::Chip:
    {
        const SkRect r { control.rect };
        p.setColor(control.on ? Alpha(control.color, 0.24f) : hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        Text(c, control.name, r.centerX(), r.centerY() + 4.f, Font(10.5f, control.kind == Control::Chip && control.on),
             control.on ? control.color : TextBright, 0);
        break;
    }
    case Control::Small:
    {
        const SkRect r { control.rect };
        p.setColor(control.on ? Alpha(Accent, 0.24f) : hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 4.f, 4.f), p);
        Text(c, control.name, r.left() + 7.f, r.centerY() + 3.5f, Font(9.5f), control.on ? Accent : TextBright);

        if (control.menu)
            DrawIcon(c, Icon::Down, r.right() - 9.f, r.centerY(), 2.5f, TextDim);

        break;
    }
    case Control::BarButton:
    case Control::BarValue:
    {
        const SkRect r { control.rect };
        const bool bypass { control.param == Param::Bypass };
        p.setColor(control.on ? Alpha(bypass ? Off : Accent, 0.22f) : hot ? ButtonHover : 0x00000000);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        std::string text { control.name };

        if (control.kind == Control::BarValue)
            text += " " + (control.param == Param::Output && get(Param::TruePeak) > 0.5 ? Format("%.1f dBTP", value) : ValueText(control.param, value));

        const SkColor color { control.id == IdTpMeter && control.on ? TpGreen : control.on ? (bypass ? 0xFFFF7A7A : Accent) : TextBright };

        if (bypass)
        {
            DrawIcon(c, Icon::Power, r.left() + 14.f, r.centerY(), 4.f, color);
            Text(c, text, r.centerX() + 7.f, r.centerY() + 4.f, Font(11.f), color, 0);
        }
        else
            Text(c, text, r.centerX() - (control.menu ? 6.f : 0.f), r.centerY() + 4.f, Font(11.f), color, 0);

        if (control.menu)
            DrawIcon(c, Icon::Down, r.right() - 11.f, r.centerY(), 3.f, TextDim);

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

void Canvas::setGain(double db, bool keepLoudness) noexcept
{
    db = std::clamp(db, 0.0, 30.0);

    // Alt: the output level goes down as much as the gain goes up, so the loudness stays
    if (keepLoudness)
        m_plugin.set(Param::Output, std::clamp(m_dragOutput - (db - m_dragGain), -30.0, 0.0));

    m_plugin.set(Param::Gain, std::round(db * 10.0) / 10.0);
}

void Canvas::action(int id, SkRect anchor)
{
    ViewSettings &v { view() };

    switch (id)
    {
    case IdAdvanced: v.advanced = !v.advanced; break;
    case IdTpMeter: v.truePeak = !v.truePeak; break;
    case IdOversampling:
    {
        std::vector<Menu::Item> items { Menu::Header("Oversampling") };

        for (int k = 0; k < OversamplingCount; k++)
            items.push_back(Menu::Entry(EQ::OversamplingName(k), k, int(get(Param::Oversampling)) == k));

        openMenu(std::move(items), anchor, [this](int k) { m_plugin.change(Param::Oversampling, k); });
        break;
    }
    case IdDither:
    {
        std::vector<Menu::Item> items { Menu::Header("Dither") };

        for (int k = 0; k < DitherCount; k++)
            items.push_back(Menu::Entry(k ? Format("%.0f Bits", DitherBits[k]) : std::string("Off"), k, int(get(Param::Dither)) == k));

        items.push_back(Menu::Separator());
        items.push_back(Menu::Header("Noise Shaping"));

        for (int k = 0; k < ShapingCount; k++)
            items.push_back(Menu::Entry(ShapingName(k), 100 + k, int(get(Param::Shaping)) == k));

        openMenu(std::move(items), anchor, [this](int k) {
            if (k >= 100)
                m_plugin.change(Param::Shaping, k - 100);
            else
                m_plugin.change(Param::Dither, k);
        });
        break;
    }
    case IdDisplay:
    {
        std::vector<Menu::Item> items { Menu::Header("Display") };

        for (int k = 0; k < DisplayModes; k++)
            items.push_back(Menu::Entry(DisplayNames[k], k, view().display == k));

        openMenu(std::move(items), anchor, [this](int k) { view().display = k; });
        break;
    }
    case IdMeter:
    {
        std::vector<Menu::Item> items { Menu::Header("Meter Scale") };

        for (int k = 0; k < MeterScales; k++)
        {
            if (k == 3 || k == 6)
                items.push_back(Menu::Separator());

            items.push_back(Menu::Entry(MeterNames[k], k, view().meter == k));
        }

        openMenu(std::move(items), anchor, [this](int k) { view().meter = k; m_mode = -1; });
        break;
    }
    case IdTarget:
    {
        std::vector<Menu::Item> items { Menu::Header("Loudness Target") };

        for (int k = 0; k < Targets; k++)
            items.push_back(Menu::Entry(TargetNames[k], k, view().target == k));

        openMenu(std::move(items), anchor, [this](int k) { view().target = k; });
        break;
    }
    case IdTimeScale:
    {
        std::vector<Menu::Item> items { Menu::Header("Time Scale") };

        for (int k = 0; k < TimeScales; k++)
            items.push_back(Menu::Entry(TimeScaleNames[k], k, view().timeScale == k));

        openMenu(std::move(items), anchor, [this](int k) { view().timeScale = k; });
        break;
    }
    case IdRange:
    {
        std::vector<Menu::Item> items { Menu::Header("Loudness Scale"), Menu::Entry("+9 LU", 0, view().loudnessRange == 0), Menu::Entry("+18 LU", 1, view().loudnessRange == 1) };
        openMenu(std::move(items), anchor, [this](int k) { view().loudnessRange = k; });
        break;
    }
    case IdReset: m_plugin.engine.resetMeters.store(true, std::memory_order_release); break;
    case IdPause: m_plugin.engine.pauseLoudness.store(!m_plugin.engine.pauseLoudness.load()); break;
    default: break;
    }

    redraw();
}

void Canvas::press(const Control &control, SkPoint p)
{
    if (!control.enabled)
        return;

    if (control.kind == Control::Chip)
    {
        m_plugin.change(Param::StyleParam, control.id - IdStyle0);
        redraw();
        return;
    }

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
    case Drag::Gain:
    {
        const double perPixel { 30.0 / double(slider().height()) * (fine ? 0.1 : 1.0) };
        setGain(m_dragGain - double(p.y() - m_dragFrom.y()) * perPixel, Alt());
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
    m_hoverSlider = slider().makeOutset(8.f, 8.f).contains(p.x(), p.y());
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
        else
        {
            m_plugin.end(Param::Gain);
            m_plugin.end(Param::Output);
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

    if (e.button != BTN_LEFT)
        return;

    if (const int index { controlAt(p) }; index >= 0)
    {
        press(m_controls[size_t(index)], p);
        return;
    }

    // The gain slider
    if (slider().makeOutset(8.f, 8.f).contains(p.x(), p.y()))
    {
        if (DoubleClick(m_lastPress, CZTime::Ms()))
        {
            m_plugin.change(Param::Gain, 0.0);
            redraw();
            return;
        }

        m_drag = Drag::Gain;
        m_dragFrom = p;
        m_dragGain = get(Param::Gain);
        m_dragOutput = get(Param::Output);
        m_plugin.begin(Param::Gain);
        m_plugin.begin(Param::Output);

        if (scene())
            scene()->setPointerGrab(this);

        return;
    }

    // The meters' readouts: a click resets them
    if (const SkRect m { meters() }; !loudness() && SkRect::MakeLTRB(m.left(), m.top(), m.right(), m.top() + 32.f).contains(p.x(), p.y()))
    {
        m_plugin.engine.resetMeters.store(true, std::memory_order_release);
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

        if (control.value())
            m_plugin.change(control.param, Value(control.param, Norm(control.param, get(control.param)) + steps * (fine ? 0.002 : 0.02)));

        redraw();
        return;
    }

    if (slider().makeOutset(8.f, 8.f).contains(p.x(), p.y()))
    {
        m_dragGain = get(Param::Gain);
        m_dragOutput = get(Param::Output);
        m_plugin.begin(Param::Gain);
        m_plugin.begin(Param::Output);
        setGain(m_dragGain + steps * (fine ? 0.1 : 0.5), Alt());
        m_plugin.end(Param::Gain);
        m_plugin.end(Param::Output);
        redraw();
    }
}

void Canvas::pointerLeaveEvent(const CZPointerLeaveEvent &e)
{
    AKBakeable::pointerLeaveEvent(e);
    m_hover = -1;
    m_hoverSlider = false;
    redraw();
}

void Canvas::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    AKBakeable::keyboardKeyEvent(e);

    if (e.isPressed && e.code == KEY_ESC)
    {
        m_menu.close();
        redraw();
    }
}

}
