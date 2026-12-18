/*
 * AudioBox Piano: the user interface, made with Kay (one node drawn with Skia).
 *
 * [ AudioBox Piano  Concert Grand · modeled      ◀ preset ▾ ▶       keys · modes · CPU   output meter ]
 * [ PLAY | TUNING | HAMMERS | STRINGS | DAMPERS | ROOM: the page's groups of knobs and menus          ]
 * [ the grand piano, from the bench: its case, the plate, the strings (copper bass crossing over the  ]
 * [ steel), the dampers. Strings glow and shake as their notes sound; dampers lift with the keys,     ]
 * [ the sustain pedal and the sostenuto.                                                              ]
 * [ the 88 keys (click, lower is louder, or drag), the lyre and its three pedals (click: hold one)   ]
 * [ what it's made of                                                                                 ]
 *
 * Knobs: drag (Shift: fine), the wheel, double click for the default. A change after a preset marks
 * it edited (an asterisk); the arrows step through the presets.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Plugin.h"
#include "../common/Ui.h"

#include <CZ/AK/AKApp.h>
#include <CZ/AK/AKScene.h>
#include <CZ/AK/AKFineDrag.h>
#include <CZ/AK/Nodes/AKCanvas.h>
#include <CZ/Core/CZCore.h>
#include <CZ/Core/CZTime.h>
#include <CZ/Core/CZTimer.h>
#include <CZ/Core/Events/CZKeyboardKeyEvent.h>
#include <CZ/Core/Events/CZPointerButtonEvent.h>
#include <CZ/Core/Events/CZPointerLeaveEvent.h>
#include <CZ/Core/Events/CZPointerMoveEvent.h>
#include <CZ/Core/Events/CZPointerScrollEvent.h>
#include <CZ/skia/core/SkBlurTypes.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkMaskFilter.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkPathBuilder.h>
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/effects/SkGradientShader.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

using namespace CZ;

namespace Piano
{

using namespace AB;

namespace
{

constexpr float Pi { 3.14159265358979f };

/* Colors */
constexpr SkColor Top { 0xFF25211E }, Bottom { 0xFF121010 };
constexpr SkColor TextBright { 0xFFEDE8E2 }, TextDim { 0xFF9A9187 }, TextFaint { 0xFF655D55 };
constexpr SkColor BarColor { 0xFF100E0D };
constexpr SkColor Accent { 0xFFE8B866 };       // Brass
constexpr SkColor Glow { 0xFFFFC46B };
constexpr SkColor MeterColor { 0xFF7FD18B }, MeterHot { 0xFFFF6A5A };

constexpr float HeaderHeight { 54.f }, TabsHeight { 30.f }, ControlsHeight { 150.f }, PedalsHeight { 70.f }, BarHeight { 30.f };

enum Id { IdPresets, IdPrevious, IdNext, IdPedal0, IdPage0 = 100 };

struct Control
{
    enum Kind { Knob, Select, Tab, Action, BarButton, Pedal };
    Kind kind;
    int param { -1 };
    int id { -1 };
    SkRect rect {};
    SkPoint center {};
    float radius { 0.f };
    std::string name {};
    bool on { false }, menu { false }, bipolar { false }, primary { false };

    bool hit(SkPoint p) const noexcept
    {
        if (kind == Knob)
            return SkPoint::Distance(p, center) <= radius + 6.f;

        return rect.contains(p.x(), p.y());
    }
};

/// A plate of knobs, with the menus under them.
struct Group
{
    const char *name;
    std::vector<int> knobs;
    std::vector<int> menus;
};

struct Page
{
    const char *name;
    std::vector<Group> groups;
};

const std::array<Page, 6> Pages { {
    { "PLAY", {
        { "INSTRUMENT", { Param::Volume, Param::Dynamics, Param::Touch }, { Param::Model } },
        { "TONE", { Param::Hardness, Param::Brightness, Param::Sympathetic }, {} },
        { "ROOM", { Param::Reverb, Param::Room, Param::Lid }, { Param::Perspective } },
    } },
    { "TUNING", {
        { "TUNING", { Param::Tune, Param::Stretch }, { Param::Temperament } },
        { "UNISONS", { Param::UnisonWidth, Param::Condition }, {} },
        { "STRINGS", { Param::Inharmonicity }, {} },
    } },
    { "HAMMERS", {
        { "FELT", { Param::Hardness, Param::HardnessVelocity, Param::Felt }, {} },
        { "STRIKE", { Param::StrikePoint, Param::Brightness, Param::HammerNoise }, {} },
        { "UNA CORDA", { Param::SoftLevel }, {} },
    } },
    { "STRINGS", {
        { "DECAY", { Param::Sustain, Param::DirectSound, Param::Aftersound }, {} },
        { "RESONANCE", { Param::Sympathetic, Param::Duplex, Param::Longitudinal }, {} },
        { "SOUNDBOARD", { Param::BoardSize }, { Param::Model } },
    } },
    { "DAMPERS", {
        { "DAMPERS", { Param::DamperPosition, Param::DampingTime, Param::LastDamper }, {} },
        { "NOISES", { Param::ReleaseNoise, Param::PedalNoise, Param::ActionNoise }, {} },
    } },
    { "ROOM", {
        { "MICROPHONES", { Param::Width, Param::Lid }, { Param::Perspective } },
        { "ROOM", { Param::Reverb, Param::Room }, {} },
        { "OUTPUT", { Param::Volume }, { Param::Quality } },
    } },
} };

const char *KnobName(int param) noexcept
{
    switch (param)
    {
    case Param::Tune: return "A4";
    case Param::Stretch: return "STRETCH";
    case Param::UnisonWidth: return "UNISON WIDTH";
    case Param::HardnessVelocity: return "AT FORTE";
    case Param::StrikePoint: return "STRIKE POINT";
    case Param::HammerNoise: return "KNOCK";
    case Param::SoftLevel: return "SHIFT";
    case Param::DirectSound: return "DIRECT SOUND";
    case Param::Longitudinal: return "PHANTOMS";
    case Param::BoardSize: return "SIZE";
    case Param::DamperPosition: return "POSITION";
    case Param::DampingTime: return "DAMPING";
    case Param::LastDamper: return "LAST DAMPER";
    case Param::ReleaseNoise: return "RELEASE";
    case Param::PedalNoise: return "PEDALS";
    case Param::ActionNoise: return "KEYS";
    case Param::Sympathetic: return "SYMPATHETIC";
    default: break;
    }

    // The parameter's name, in capitals
    static thread_local std::string upper;
    upper = Info(param).name;

    for (char &ch : upper)
        ch = char(std::toupper(static_cast<unsigned char>(ch)));

    return upper.c_str();
}

bool Bipolar(int param) noexcept
{
    const ParamInfo &info { Info(param) };
    return param != Param::Volume && param != Param::Reverb && info.min < 0.0 && info.max > 0.0;
}

bool IsBlack(int key) noexcept
{
    const int n { key % 12 };
    return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}


SkPaint Linear(SkPoint a, SkPoint b, SkColor from, SkColor to)
{
    SkPaint p;
    p.setAntiAlias(true);
    const SkPoint pts[2] { a, b };
    const SkColor colors[2] { from, to };
    p.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
    return p;
}

SkPaint Blurred(SkColor color, float sigma)
{
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(color);
    p.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, sigma));
    return p;
}

/// Text with its letters spaced out (engraved labels), centered on @p cx.
float SpacedWidth(const std::string &text, const SkFont &font, float spacing)
{
    float width { 0.f };

    for (char ch : text)
        width += TextWidth(std::string(1, ch), font) + spacing;

    return width - spacing;
}

void Spaced(SkCanvas &c, const std::string &text, float cx, float y, const SkFont &font, SkColor color, float spacing)
{
    float x { cx - SpacedWidth(text, font, spacing) * 0.5f };

    for (char ch : text)
    {
        const std::string s(1, ch);
        Text(c, s, x, y, font, color);
        x += TextWidth(s, font) + spacing;
    }
}

/**
 * A knob like a piano plug-in's: a scale of ticks, the value's arc glowing, a black knurled body
 * with its shadow, and a brushed brass cap with an ivory pointer.
 */
void DrawPianoKnob(SkCanvas &c, SkPoint at, float r, double norm, bool bipolar, bool hot)
{
    constexpr float start { 135.f }, sweep { 270.f };
    const float value { float(std::clamp(norm, 0.0, 1.0)) };
    SkPaint p;
    p.setAntiAlias(true);

    // The scale
    p.setStyle(SkPaint::kStroke_Style);

    for (int t = 0; t <= 10; t++)
    {
        const float f { float(t) / 10.f };
        const float a { (start + sweep * f) * Pi / 180.f };
        const bool lit { bipolar ? (f - 0.5f) * (value - 0.5f) >= 0.f && std::abs(f - 0.5f) <= std::abs(value - 0.5f) + 1e-3f : f <= value + 1e-3f };
        p.setColor(lit ? Alpha(Accent, 0.9f) : 0x30FFFFFF);
        p.setStrokeWidth(t % 5 == 0 ? 1.6f : 1.1f);
        const float r0 { r + 7.f }, r1 { r + (t % 5 == 0 ? 11.f : 9.5f) };
        c.drawLine(at.x() + std::cos(a) * r0, at.y() + std::sin(a) * r0, at.x() + std::cos(a) * r1, at.y() + std::sin(a) * r1, p);
    }

    // The value's arc, glowing
    {
        const SkRect arc { SkRect::MakeLTRB(at.x() - r - 3.5f, at.y() - r - 3.5f, at.x() + r + 3.5f, at.y() + r + 3.5f) };
        const float from { bipolar ? start + sweep * 0.5f : start };
        const float to { start + sweep * value };
        p.setStrokeCap(SkPaint::kRound_Cap);
        p.setStrokeWidth(2.5f);
        p.setColor(0xFF0B0A09);
        c.drawArc(arc, start, sweep, false, p);

        if (std::abs(to - from) > 0.5f)
        {
            SkPaint glow { Blurred(Alpha(Glow, hot ? 0.55f : 0.35f), 2.5f) };
            glow.setStyle(SkPaint::kStroke_Style);
            glow.setStrokeWidth(5.f);
            c.drawArc(arc, std::min(from, to), std::abs(to - from), false, glow);
            p.setColor(Accent);
            c.drawArc(arc, std::min(from, to), std::abs(to - from), false, p);
        }
    }

    p.setStyle(SkPaint::kFill_Style);
    c.drawCircle(at.x(), at.y() + 3.f, r, Blurred(0xAA000000, 3.f));

    // The body: black, lit from above, knurled
    {
        SkPaint body;
        body.setAntiAlias(true);
        const SkColor colors[2] { hot ? 0xFF3E3935 : 0xFF34302C, 0xFF0C0B0A };
        body.setShader(SkGradientShader::MakeRadial({ at.x(), at.y() - r * 0.6f }, r * 1.7f, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawCircle(at.x(), at.y(), r, body);

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.f);

        for (int t = 0; t < 40; t++)
        {
            const float a { float(t) / 40.f * 2.f * Pi };
            const float light { 0.5f - 0.5f * std::sin(a) }; // Lighter on top
            p.setColor(Alpha(0xFFFFFFFF, 0.04f + 0.12f * light));
            c.drawLine(at.x() + std::cos(a) * (r - 3.5f), at.y() + std::sin(a) * (r - 3.5f), at.x() + std::cos(a) * (r - 0.8f),
                       at.y() + std::sin(a) * (r - 0.8f), p);
        }

        p.setColor(0x40FFFFFF);
        c.drawArc(SkRect::MakeLTRB(at.x() - r + 0.5f, at.y() - r + 0.5f, at.x() + r - 0.5f, at.y() + r - 0.5f), 200.f, 140.f, false, p);
        p.setStyle(SkPaint::kFill_Style);
    }

    // The cap: brushed brass
    {
        const float cr { r * 0.62f };
        SkPaint cap;
        cap.setAntiAlias(true);
        const SkColor colors[9] { 0xFF8C6A3A, 0xFFF2D9A6, 0xFF9C7843, 0xFFE6C88E, 0xFF7E5F33, 0xFFF0D7A2, 0xFF9A7741, 0xFFE9CC93, 0xFF8C6A3A };
        cap.setShader(SkGradientShader::MakeSweep(at.x(), at.y(), colors, nullptr, 9));
        c.drawCircle(at.x(), at.y(), cr, cap);
        c.drawCircle(at.x(), at.y(), cr, Linear({ 0.f, at.y() - cr }, { 0.f, at.y() + cr }, 0x30FFFFFF, 0x50000000));
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.f);
        p.setColor(0x80000000);
        c.drawCircle(at.x(), at.y(), cr, p);
    }

    // The pointer: an ivory line from the cap to the rim
    {
        const float a { (start + sweep * value) * Pi / 180.f };
        p.setStrokeCap(SkPaint::kRound_Cap);
        p.setStrokeWidth(2.2f);
        p.setColor(0xFFF6EFE2);
        c.drawLine(at.x() + std::cos(a) * r * 0.66f, at.y() + std::sin(a) * r * 0.66f, at.x() + std::cos(a) * (r - 3.f), at.y() + std::sin(a) * (r - 3.f), p);
    }
}

/* --------------------------------------- The piano's drawing ------------------------------------- */

/// A point of the piano's plan: u across (0 bass side, 1 treble side), v from the keyboard (0) to the tail (1).
struct Plan
{
    float u, v;
};

/// The case's outline in the plan: the straight bass side, the tail, the bentside.
const std::vector<Plan> &Outline()
{
    static const std::vector<Plan> outline { [] {
        std::vector<Plan> o;
        auto cubic = [&](Plan a, Plan b, Plan c2, Plan d) {
            for (int i = 1; i <= 28; i++)
            {
                const float t { float(i) / 28.f }, s { 1.f - t };
                o.push_back({ s * s * s * a.u + 3.f * s * s * t * b.u + 3.f * s * t * t * c2.u + t * t * t * d.u,
                              s * s * s * a.v + 3.f * s * s * t * b.v + 3.f * s * t * t * c2.v + t * t * t * d.v });
            }
        };

        o.push_back({ 0.f, 0.f });
        o.push_back({ 0.f, 0.88f });
        cubic({ 0.f, 0.88f }, { 0.f, 0.97f }, { 0.05f, 1.f }, { 0.13f, 1.f });
        cubic({ 0.13f, 1.f }, { 0.25f, 1.f }, { 0.34f, 0.95f }, { 0.42f, 0.84f });
        cubic({ 0.42f, 0.84f }, { 0.55f, 0.66f }, { 0.70f, 0.52f }, { 0.86f, 0.41f });
        cubic({ 0.86f, 0.41f }, { 0.97f, 0.33f }, { 1.f, 0.22f }, { 1.f, 0.10f });
        o.push_back({ 1.f, 0.f });
        return o;
    }() };

    return outline;
}

/// How deep the case goes at @p u.
float Depth(float u) noexcept
{
    const std::vector<Plan> &o { Outline() };
    float best { 0.f };

    for (size_t i = 0; i + 1 < o.size(); i++)
    {
        const Plan a { o[i] }, b { o[i + 1] };

        if (u >= std::min(a.u, b.u) && u <= std::max(a.u, b.u) && std::abs(b.u - a.u) > 1e-6f)
            best = std::max(best, a.v + (b.v - a.v) * (u - a.u) / (b.u - a.u));
    }

    return best;
}

/// Where each key's string starts and ends (the bass ones cross over the rest).
struct StringLine
{
    Plan from, to;
};

StringLine StringOf(int key) noexcept
{
    const int i { key - FirstKey };

    if (key < 50)
    {
        const float t { float(i) / 28.f };
        const float u0 { 0.05f + t * 0.30f }, u1 { 0.13f + t * 0.40f };
        return { { u0, 0.13f }, { u1, Depth(u1) * 0.97f - 0.05f } };
    }

    const float u { 0.07f + float(i) / 87.f * 0.80f };
    return { { u, 0.10f }, { u, std::max(0.16f, Depth(u) * 0.97f - 0.04f) } };
}

}

/* --------------------------------------------- Canvas -------------------------------------------- */

class Canvas final : public AKCanvas, public View
{
public:
    Canvas(Plugin &plugin, AKNode *parent) noexcept;
    ~Canvas() override;

    void refresh() noexcept override { redraw(); }

protected:
    void draw(SkCanvas &c, const SkSize &size) override;
    void pointerMoveEvent(const CZPointerMoveEvent &e) override;
    void pointerButtonEvent(const CZPointerButtonEvent &e) override;
    void pointerScrollEvent(const CZPointerScrollEvent &e) override;
    void pointerLeaveEvent(const CZPointerLeaveEvent &e) override;
    void keyboardKeyEvent(const CZKeyboardKeyEvent &e) override;

private:
    enum class Drag { None, Knob, Keys };

    void tick() noexcept;
    double get(int param) const noexcept { return m_plugin.params.get(param); }
    int page() const noexcept { return std::clamp(m_plugin.view.page, 0, int(Pages.size()) - 1); }

    /* Geometry */
    void arrange() noexcept;
    SkRect tabs() const noexcept { return SkRect::MakeLTRB(14.f, HeaderHeight + 4.f, m_w - 14.f, HeaderHeight + TabsHeight); }
    SkRect controls() const noexcept { return SkRect::MakeLTRB(14.f, HeaderHeight + TabsHeight, m_w - 14.f, HeaderHeight + TabsHeight + ControlsHeight); }
    SkRect pianoArea() const noexcept { return SkRect::MakeLTRB(14.f, controls().bottom() + 6.f, m_w - 14.f, m_h - BarHeight - 2.f); }
    SkRect presetRect() const noexcept;
    SkRect keyboard() const noexcept;
    SkRect caseBase() const noexcept; ///< The case: its width at the keyboard, how high it's drawn
    SkPoint project(Plan p) const noexcept;
    SkRect keyRect(int key) const noexcept;
    int keyAt(SkPoint p, double *velocity) const noexcept;

    /* Drawing */
    void drawHeader(SkCanvas &c);
    void drawGroups(SkCanvas &c);
    void drawPiano(SkCanvas &c);
    void drawKeyboard(SkCanvas &c);
    void drawLyre(SkCanvas &c);
    void drawControl(SkCanvas &c, const Control &control, bool hot);

    /* Editing */
    int controlAt(SkPoint p) const noexcept;
    void press(const Control &control, SkPoint p);
    void action(int id, SkRect anchor);
    void play(int key, double velocity) noexcept;
    void edited() noexcept { m_plugin.view.edited = true; }
    void loadPreset(int index);

    Plugin &m_plugin;
    CZTimer m_timer;
    float m_w { 0.f }, m_h { 0.f };
    std::vector<Control> m_controls;
    std::vector<SkRect> m_groupRects;

    /* What sounds */
    float m_level[128] {};
    float m_peak[2] { -200.f, -200.f };
    float m_load { 0.f };
    UInt64 m_lastTick { 0 };
    double m_time { 0.0 };

    /* Interaction */
    int m_hover { -1 }, m_hoverKey { -1 };
    Drag m_drag { Drag::None };
    int m_dragParam { -1 };
    AKFineDrag m_dragged;
    double m_dragNorm { 0.0 };
    int m_playing { -1 };
    bool m_pedalHeld[3] {};
    Menu m_menu;
};

std::unique_ptr<View> View::Make(Plugin &plugin, void *parent)
{
    return std::make_unique<Canvas>(plugin, static_cast<AKNode*>(parent));
}

Canvas::Canvas(Plugin &plugin, AKNode *parent) noexcept :
    AKCanvas(nullptr),
    m_plugin(plugin),
    m_timer([this](CZTimer *timer) { tick(); timer->start(33); })
{
    layout().setFlex(1.f);
    layout().setMinHeight(600.f);
    setKeyboardFocusable(true);
    m_timer.start(33);
    setParent(parent);
}

Canvas::~Canvas()
{
    // Nothing keeps sounding because the interface went away
    if (m_playing >= 0)
        m_plugin.engine.uiNote(m_playing, 0.0);

    for (int p = 0; p < 3; p++)
        if (m_pedalHeld[p])
            m_plugin.engine.uiPedal(p, 0.0);
}

void Canvas::tick() noexcept
{
    Engine &engine { m_plugin.engine };
    const UInt64 now { CZTime::Ms() };
    const double dt { m_lastTick ? std::min(double(now - m_lastTick) / 1000.0, 0.2) : 0.033 };
    m_lastTick = now;
    m_time += dt;

    // The keys' and strings' glow: up at once, down slowly
    const float fall { float(std::exp(-dt / 0.35)) };

    for (int k = FirstKey; k <= LastKey; k++)
        m_level[k] = std::max(engine.keyLevel[k].exchange(0.f, std::memory_order_relaxed), m_level[k] * fall);

    for (int c = 0; c < 2; c++)
    {
        const float peak { engine.outPeak[c].exchange(0.f, std::memory_order_relaxed) };
        const float db { peak > 1e-10f ? 20.f * std::log10(peak) : -200.f };
        m_peak[c] = std::max(db, m_peak[c] - float(30.0 * dt));
    }

    m_load = m_load * 0.8f + engine.load.load(std::memory_order_relaxed) * 0.2f;
    redraw();
}

/* -------------------------------------------- Geometry ------------------------------------------- */

SkRect Canvas::presetRect() const noexcept
{
    const float w { std::clamp(m_w * 0.24f, 200.f, 280.f) };
    return SkRect::MakeXYWH(m_w * 0.5f - w * 0.5f + 40.f, 14.f, w, 28.f);
}

SkRect Canvas::keyboard() const noexcept
{
    const SkRect a { pianoArea() };
    const float height { std::clamp(a.height() * 0.27f, 76.f, 128.f) };
    const float width { std::min(a.width() - 70.f, 1400.f) };
    const float bottom { a.bottom() - PedalsHeight };
    return SkRect::MakeLTRB(a.centerX() - width * 0.5f, bottom - height, a.centerX() + width * 0.5f, bottom);
}

SkRect Canvas::caseBase() const noexcept
{
    const SkRect k { keyboard() };
    return SkRect::MakeLTRB(k.left() - 16.f, pianoArea().top() + 4.f, k.right() + 16.f, k.top() - 18.f); // The fallboard below it
}

SkPoint Canvas::project(Plan p) const noexcept
{
    // Seen from the bench: farther is higher up and narrower
    const SkRect b { caseBase() };
    const float shrink { 1.f - 0.2f * p.v };
    return { b.centerX() + (p.u - 0.5f) * b.width() * shrink, b.bottom() - b.height() * p.v };
}

SkRect Canvas::keyRect(int key) const noexcept
{
    const SkRect r { keyboard() };
    const float white { r.width() / 52.f };
    int whites { 0 };

    for (int k = FirstKey; k < key; k++)
        whites += !IsBlack(k);

    if (!IsBlack(key))
        return SkRect::MakeXYWH(r.left() + float(whites) * white, r.top(), white, r.height());

    const float w { white * 0.6f };
    const int n { key % 12 };
    const float shift { n == 1 || n == 6 ? -0.12f : n == 3 || n == 10 ? 0.12f : 0.f };
    const float x { r.left() + float(whites) * white + shift * w };
    return SkRect::MakeLTRB(x - w * 0.5f, r.top(), x + w * 0.5f, r.top() + r.height() * 0.63f);
}

int Canvas::keyAt(SkPoint p, double *velocity) const noexcept
{
    const SkRect r { keyboard() };

    if (!r.contains(p.x(), p.y()))
        return -1;

    auto hit = [&](int key) {
        const SkRect k { keyRect(key) };

        if (!k.contains(p.x(), p.y()))
            return false;

        if (velocity)
            *velocity = 0.3 + 0.7 * std::clamp(double((p.y() - k.top()) / k.height()), 0.0, 1.0);

        return true;
    };

    for (int k = FirstKey; k <= LastKey; k++)
        if (IsBlack(k) && hit(k))
            return k;

    for (int k = FirstKey; k <= LastKey; k++)
        if (!IsBlack(k) && hit(k))
            return k;

    return -1;
}

void Canvas::arrange() noexcept
{
    m_controls.clear();
    m_groupRects.clear();

    if (m_w <= 0.f)
        return;

    /* The preset browser */
    {
        const SkRect r { presetRect() };
        Control previous { Control::BarButton, -1, IdPrevious };
        previous.rect = SkRect::MakeXYWH(r.left() - 30.f, r.top(), 26.f, r.height());
        previous.name = "";
        m_controls.push_back(previous);

        Control presets { Control::Select, -1, IdPresets };
        presets.rect = r;
        presets.name = std::string(PresetAt(m_plugin.view.preset).name) + (m_plugin.view.edited ? " *" : "");
        presets.menu = true;
        m_controls.push_back(presets);

        Control next { Control::BarButton, -1, IdNext };
        next.rect = SkRect::MakeXYWH(r.right() + 4.f, r.top(), 26.f, r.height());
        next.name = "";
        m_controls.push_back(next);
    }

    /* The pages' tabs */
    {
        const SkRect area { tabs() };
        float x { area.left() + 4.f };

        for (size_t i = 0; i < Pages.size(); i++)
        {
            Control tab { Control::Tab, -1, IdPage0 + int(i) };
            tab.name = Pages[i].name;
            const float w { SpacedWidth(tab.name, Font(9.f, true), 2.f) + 28.f };
            tab.rect = SkRect::MakeLTRB(x, area.top(), x + w, area.bottom());
            tab.on = int(i) == page();
            m_controls.push_back(tab);
            x += w + 2.f;
        }
    }

    /* The page's groups: as wide as their knobs */
    {
        const Page &pg { Pages[size_t(page())] };
        const SkRect area { controls() };
        int slots { 0 };

        for (const Group &g : pg.groups)
            slots += std::max(2, int(g.knobs.size()));

        const float gap { 10.f };
        const float slot { std::min(150.f, (area.width() - gap * float(pg.groups.size() - 1)) / float(slots)) };
        float total { gap * float(pg.groups.size() - 1) };

        for (const Group &g : pg.groups)
            total += slot * float(std::max(2, int(g.knobs.size())));

        float x { area.centerX() - total * 0.5f };

        for (const Group &g : pg.groups)
        {
            const float w { slot * float(std::max(2, int(g.knobs.size()))) };
            m_groupRects.push_back(SkRect::MakeLTRB(x, area.top() + 6.f, x + w, area.bottom() - 4.f));
            const bool menus { !g.menus.empty() };
            const float knobSlot { w / float(g.knobs.size()) };

            for (size_t i = 0; i < g.knobs.size(); i++)
            {
                Control k { Control::Knob, g.knobs[i] };
                k.center = { x + knobSlot * (float(i) + 0.5f), area.top() + (menus ? 72.f : 80.f) };
                k.radius = 19.f;
                k.name = KnobName(g.knobs[i]);
                k.bipolar = Bipolar(g.knobs[i]);
                m_controls.push_back(k);
            }

            const float mw { std::min((w - 24.f) / float(std::max<size_t>(1, g.menus.size())) - 6.f, 210.f) };
            float mx { x + w * 0.5f - (mw + 6.f) * float(g.menus.size()) * 0.5f + 3.f };

            for (int param : g.menus)
            {
                Control s { Control::Select, param };
                s.rect = SkRect::MakeXYWH(mx, area.bottom() - 30.f, mw, 21.f);
                s.name = ValueText(param, get(param));
                s.menu = true;
                m_controls.push_back(s);
                mx += mw + 6.f;
            }

            x += w + gap;
        }
    }

    /* The pedals, left to right like a piano's: una corda, sostenuto, sustain (the engine's 2, 1, 0) */
    {
        const SkRect k { keyboard() };
        const float y { k.bottom() + 30.f };
        const char *const names[3] { "SUSTAIN", "SOSTENUTO", "UNA CORDA" };

        for (int p = 0; p < 3; p++)
        {
            Control pedal { Control::Pedal, -1, IdPedal0 + p };
            pedal.rect = SkRect::MakeXYWH(k.centerX() + (1.f - float(p)) * 60.f - 18.f, y, 36.f, 24.f);
            pedal.name = names[p];
            pedal.on = m_pedalHeld[p];
            m_controls.push_back(pedal);
        }
    }
}

/* -------------------------------------------- Drawing -------------------------------------------- */

void Canvas::draw(SkCanvas &c, const SkSize &size)
{
    m_w = size.width();
    m_h = size.height();
    arrange();

    c.drawRect(SkRect::MakeWH(m_w, m_h), Linear({ 0.f, 0.f }, { 0.f, m_h }, Top, Bottom));
    setOpaque();

    // A warm light from above, on the piano
    {
        SkPaint light;
        const SkColor colors[2] { 0x24FFD9A0, 0x00FFD9A0 };
        light.setShader(SkGradientShader::MakeRadial({ m_w * 0.5f, pianoArea().top() }, std::max(m_w, m_h) * 0.6f, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawRect(SkRect::MakeWH(m_w, m_h), light);
    }

    drawHeader(c);
    drawGroups(c);
    drawPiano(c);
    drawLyre(c);
    drawKeyboard(c);

    SkPaint p;
    p.setColor(BarColor);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h - BarHeight + 1.f), p);

    // What it is made of, and what the engine does now
    Text(c, "Physically modeled: strings, hammers, dampers and soundboard. Measured from the University of Iowa's piano recordings.",
         14.f, m_h - 11.f, Font(10.f), TextFaint);
    const int keys { m_plugin.engine.keysNow.load(std::memory_order_relaxed) };
    const int modes { m_plugin.engine.modesNow.load(std::memory_order_relaxed) };
    const std::string status { Format(keys == 1 ? "%.0f key" : "%.0f keys", keys) + "  ·  " + Format("%.0f modes", modes) + "  ·  " +
                               Format("CPU %.0f %%", double(m_load) * 100.0) };
    Text(c, status, m_w - 14.f, m_h - 11.f, Font(10.5f), TextDim, 1);

    for (size_t i = 0; i < m_controls.size(); i++)
    {
        const Control &control { m_controls[i] };
        drawControl(c, control, int(i) == m_hover || (m_drag == Drag::Knob && control.param == m_dragParam && control.kind == Control::Knob));
    }

    m_menu.draw(c, Accent);
}

void Canvas::drawHeader(SkCanvas &c)
{
    const SkFont small { Font(9.f, true) };
    Spaced(c, "AUDIOBOX", 18.f + SpacedWidth("AUDIOBOX", small, 2.5f) * 0.5f, 22.f, small, Accent, 2.5f);
    Text(c, "Piano", 18.f, 44.f, Font(21.f), TextBright);
    const float after { 18.f + TextWidth("Piano", Font(21.f)) + 14.f };
    Text(c, std::string(ModelName(int(std::lrint(get(Param::Model))))) + "  ·  modeled", after, 43.f, Font(11.f), TextDim);

    // A brass rule under the header
    {
        SkPaint rule;
        const SkPoint pts[2] { { 14.f, 0.f }, { m_w - 14.f, 0.f } };
        const SkColor colors[3] { 0x00E8B866, 0x66E8B866, 0x00E8B866 };
        rule.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 3, SkTileMode::kClamp));
        c.drawRect(SkRect::MakeLTRB(14.f, HeaderHeight - 3.f, m_w - 14.f, HeaderHeight - 2.f), rule);
    }

    // The output's meter
    SkPaint p;
    p.setAntiAlias(true);
    const float w { 150.f }, x { m_w - 18.f - w };

    for (int ch = 0; ch < 2; ch++)
    {
        const SkRect track { SkRect::MakeXYWH(x, 24.f + float(ch) * 8.f, w, 5.f) };
        p.setColor(0xFF0B0A09);
        c.drawRRect(SkRRect::MakeRectXY(track, 2.f, 2.f), p);
        const float fill { float(std::clamp((double(m_peak[ch]) + 60.0) / 60.0, 0.0, 1.0)) };

        if (fill > 0.f)
        {
            p.setColor(m_peak[ch] > -0.5f ? MeterHot : MeterColor);
            c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(track.left(), track.top(), w * fill, 5.f), 2.f, 2.f), p);
        }
    }

    Text(c, "OUT", x - 8.f, 34.f, Font(9.f, true), TextFaint, 1);
}

void Canvas::drawGroups(SkCanvas &c)
{
    SkPaint p;
    p.setAntiAlias(true);

    // The tabs' baseline
    p.setColor(Alpha(Accent, 0.18f));
    c.drawRect(SkRect::MakeLTRB(tabs().left(), tabs().bottom() - 1.f, tabs().right(), tabs().bottom()), p);

    const Page &pg { Pages[size_t(page())] };

    for (size_t i = 0; i < pg.groups.size() && i < m_groupRects.size(); i++)
    {
        const SkRect r { m_groupRects[i] };
        const SkRRect rr { SkRRect::MakeRectXY(r, 9.f, 9.f) };

        // A dark plate, a little lighter at the top, bevelled
        c.drawRRect(rr, Linear({ 0.f, r.top() }, { 0.f, r.bottom() }, 0xFF2A2623, 0xFF181614));
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.f);
        p.setColor(0x1AFFFFFF);
        c.drawRRect(rr, p);
        p.setColor(0x22FFFFFF);
        c.drawLine(r.left() + 9.f, r.top() + 1.f, r.right() - 9.f, r.top() + 1.f, p);
        p.setStyle(SkPaint::kFill_Style);

        // Its engraved name, a brass line each side
        const SkFont font { Font(8.5f, true) };
        Spaced(c, pg.groups[i].name, r.centerX(), r.top() + 17.f, font, Alpha(Accent, 0.9f), 2.f);
        p.setColor(Alpha(Accent, 0.22f));
        const float half { SpacedWidth(pg.groups[i].name, font, 2.f) * 0.5f + 8.f };

        if (r.width() * 0.5f - half > 22.f)
        {
            c.drawRect(SkRect::MakeLTRB(r.left() + 12.f, r.top() + 13.5f, r.centerX() - half, r.top() + 14.5f), p);
            c.drawRect(SkRect::MakeLTRB(r.centerX() + half, r.top() + 13.5f, r.right() - 12.f, r.top() + 14.5f), p);
        }
    }
}

void Canvas::drawPiano(SkCanvas &c)
{
    const bool on { true };
    const SkRect base { caseBase() };
    Engine &engine { m_plugin.engine };
    SkPaint p;
    p.setAntiAlias(true);

    auto polygon = [&](float inset, float depth) {
        SkPathBuilder b;
        bool first { true };

        for (const Plan &pt : Outline())
        {
            const SkPoint s { project({ 0.5f + (pt.u - 0.5f) * (1.f - inset * 2.f), inset * 0.6f + pt.v * depth }) };

            if (first)
                b.moveTo(s);
            else
                b.lineTo(s);

            first = false;
        }

        b.close();
        return b.detach();
    };

    const SkPath outer { polygon(0.f, 1.f) }, inner { polygon(0.018f, 0.965f) }, plate { polygon(0.045f, 0.93f) };

    // The case: its shadow, glossy black, a highlight along the rim
    {
        c.save();
        c.translate(0.f, 10.f);
        c.drawPath(outer, Blurred(0xB0000000, 14.f));
        c.restore();
        c.drawPath(outer, Linear({ base.left(), base.top() }, { base.right(), base.bottom() }, 0xFF2B2826, 0xFF060505));
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.5f);
        p.setColor(0x30FFFFFF);
        c.drawPath(outer, p);
        p.setStyle(SkPaint::kFill_Style);
    }

    // The soundboard: spruce, with its grain
    {
        c.drawPath(inner, Linear({ base.left(), base.top() }, { base.right(), base.bottom() }, 0xFFB98A52, 0xFF8A5E2F));
        c.save();
        c.clipPath(inner, true);
        p.setStrokeWidth(1.f);
        p.setStyle(SkPaint::kStroke_Style);

        for (int g = 0; g < 48; g++)
        {
            const float u { float(g) / 48.f * 1.6f - 0.3f };
            const SkPoint a { project({ u - 0.3f, 0.f }) }, b { project({ u + 0.2f, 1.f }) };
            p.setColor(g % 3 ? 0x12000000 : 0x10FFFFFF);
            c.drawLine(a.x(), a.y(), b.x(), b.y(), p);
        }

        p.setStyle(SkPaint::kFill_Style);
        c.restore();
    }

    // The plate: gilded cast iron, its holes onto the soundboard
    {
        SkPathBuilder holes;
        const Plan centers[5] { { 0.20f, 0.66f }, { 0.36f, 0.56f }, { 0.52f, 0.43f }, { 0.67f, 0.33f }, { 0.81f, 0.23f } };
        const float sizes[5] { 0.13f, 0.12f, 0.10f, 0.08f, 0.055f };

        for (int h = 0; h < 5; h++)
        {
            const SkPoint a { project({ centers[h].u - sizes[h] * 0.55f, centers[h].v - sizes[h] * 0.9f }) };
            const SkPoint b { project({ centers[h].u + sizes[h] * 0.55f, centers[h].v + sizes[h] * 0.9f }) };
            holes.addOval(SkRect::MakeLTRB(std::min(a.x(), b.x()), std::min(a.y(), b.y()), std::max(a.x(), b.x()), std::max(a.y(), b.y())));
        }

        const SkPath holePath { holes.detach() };
        c.save();
        c.clipPath(holePath, SkClipOp::kDifference, true);
        c.drawPath(plate, Linear({ base.left(), base.top() }, { base.right(), base.bottom() }, 0xFFD9B26A, 0xFF8E6A2E));
        c.restore();

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.2f);
        p.setColor(0x60301E08);
        c.drawPath(plate, p);
        c.drawPath(holePath, p);
        p.setColor(0x40FFF0C8);
        p.setStrokeWidth(0.8f);
        c.save();
        c.translate(0.f, 1.f);
        c.drawPath(holePath, p);
        c.restore();
        p.setStyle(SkPaint::kFill_Style);

        // The pin block: a row of tuning pins along the front
        for (int k = FirstKey; k <= LastKey; k++)
        {
            const SkPoint pin { project({ StringOf(k).from.u, 0.055f }) };
            p.setColor(0xFF2A2016);
            c.drawCircle(pin.x(), pin.y() + 0.5f, 1.6f, p);
            p.setColor(0xFFE6E0D4);
            c.drawCircle(pin.x(), pin.y(), 1.2f, p);
        }
    }

    // The strings: steel, then the copper-wound bass over them. Sounding ones glow and shake.
    auto drawString = [&](int k, bool bass) {
        const StringLine s { StringOf(k) };
        const SkPoint a { project(s.from) }, b { project(s.to) };
        const float level { on ? std::clamp(std::sqrt(m_level[k]) * 1.3f, 0.f, 1.f) : 0.f };
        SkPathBuilder path;
        path.moveTo(a);

        if (level > 0.02f)
        {
            // Its shake, across the string, faster up the keyboard
            const SkPoint mid { (a.x() + b.x()) * 0.5f, (a.y() + b.y()) * 0.5f };
            const float dx { b.x() - a.x() }, dy { b.y() - a.y() }, len { std::max(1.f, std::sqrt(dx * dx + dy * dy)) };
            const float shake { level * 3.f * std::sin(float(m_time) * (18.f + float(k - FirstKey) * 0.5f) + float(k)) };
            path.quadTo({ mid.x() - dy / len * shake, mid.y() + dx / len * shake }, b);
        }
        else
            path.lineTo(b);

        const SkPath line { path.detach() };

        if (level > 0.02f)
        {
            SkPaint glow { Blurred(Alpha(Glow, level * 0.7f), 3.f) };
            glow.setStyle(SkPaint::kStroke_Style);
            glow.setStrokeWidth(5.f);
            c.drawPath(line, glow);
        }

        SkPaint string;
        string.setAntiAlias(true);
        string.setStyle(SkPaint::kStroke_Style);
        string.setStrokeWidth(bass ? 1.7f - float(k - FirstKey) * 0.02f : 0.9f);
        string.setColor(level > 0.02f ? (bass ? 0xFFFFD39A : 0xFFFFF4DC) : bass ? 0xFFB06F35 : 0xFFC9CCD0);
        c.drawPath(line, string);

        // The hitch pin at its end
        p.setColor(0xFF3A2C1A);
        c.drawCircle(b.x(), b.y(), 1.3f, p);
    };

    for (int k = 50; k <= LastKey; k++)
        drawString(k, false);

    for (int k = FirstKey; k < 50; k++)
        drawString(k, true);

    // The dampers (up to the last one): felt blocks on the strings, lifted by their key or the sustain pedal
    const bool sustain { on && engine.pedalNow[0].load(std::memory_order_relaxed) > 0.5f };
    const int lastDamper { int(std::lrint(get(Param::LastDamper))) };

    for (int k = FirstKey; k <= lastDamper; k++)
    {
        const StringLine s { StringOf(k) };
        const float t { k < 50 ? 0.08f : 0.12f };
        const SkPoint at { project({ s.from.u + (s.to.u - s.from.u) * t, s.from.v + (s.to.v - s.from.v) * t }) };
        const bool lifted { sustain || (on && engine.keyHeld[k].load(std::memory_order_relaxed)) || k == m_playing };
        const float w { std::max(3.f, base.width() / 88.f * 0.72f) }, h { 7.f };
        const float lift { lifted ? 3.f : 0.f };
        const SkRect block { SkRect::MakeXYWH(at.x() - w * 0.5f, at.y() - h * 0.5f - lift, w, h) };

        if (lifted)
        {
            p.setColor(0x50000000);
            c.drawRect(block.makeOffset(0.f, lift + 1.f), p);
        }

        p.setColor(lifted ? 0xFF3A332D : 0xFF201C19);
        c.drawRect(block, p);
        p.setColor(lifted ? 0xFFF2ECE2 : 0xFFCFC7BA);
        c.drawRect(SkRect::MakeLTRB(block.left(), block.bottom() - 2.f, block.right(), block.bottom()), p);
    }

    // The fallboard and the cheeks around the keys, gloss black, the maker's name in gold
    {
        const SkRect k { keyboard() };
        const SkRect fall { SkRect::MakeLTRB(base.left(), base.bottom(), base.right(), k.top()) };
        c.drawRect(fall, Linear({ 0.f, fall.top() }, { 0.f, fall.bottom() }, 0xFF2E2A27, 0xFF070606));
        p.setColor(0x30FFFFFF);
        c.drawRect(SkRect::MakeLTRB(fall.left(), fall.top(), fall.right(), fall.top() + 1.f), p);
        Spaced(c, "AUDIOBOX", fall.centerX(), fall.centerY() + 4.f, Font(9.5f, true), Accent, 3.f);

        for (float x : { base.left(), k.right() })
        {
            const SkRect cheek { SkRect::MakeLTRB(x, k.top() - 2.f, x + (k.left() - base.left()), k.bottom() + 6.f) };
            c.drawRRect(SkRRect::MakeRectXY(cheek, 3.f, 3.f), Linear({ cheek.left(), 0.f }, { cheek.right(), 0.f }, 0xFF201D1B, 0xFF0A0909));
        }

        // The key slip under the keys
        c.drawRect(SkRect::MakeLTRB(base.left(), k.bottom(), base.right(), k.bottom() + 8.f),
                   Linear({ 0.f, k.bottom() }, { 0.f, k.bottom() + 8.f }, 0xFF1E1B19, 0xFF060505));
    }
}

void Canvas::drawKeyboard(SkCanvas &c)
{
    const SkRect r { keyboard() };
    const bool on { true };
    Engine &engine { m_plugin.engine };
    SkPaint p;
    p.setAntiAlias(true);

    // The felt behind the keys
    p.setColor(0xFF6A1E22);
    c.drawRect(SkRect::MakeLTRB(r.left(), r.top() - 3.f, r.right(), r.top()), p);

    auto state = [&](int key, float &glow, bool &down) {
        glow = on ? std::clamp(std::sqrt(m_level[key]) * 1.4f, 0.f, 1.f) : 0.f;
        down = (on && engine.keyHeld[key].load(std::memory_order_relaxed)) || key == m_playing;
    };

    for (int pass = 0; pass < 2; pass++)
        for (int k = FirstKey; k <= LastKey; k++)
        {
            if (IsBlack(k) != (pass == 1))
                continue;

            float glow;
            bool down;
            state(k, glow, down);
            const SkRect key { keyRect(k) };

            if (pass == 0)
            {
                // White: ivory, darker and shorter pressed, warm as it sounds
                const SkRect body { SkRect::MakeLTRB(key.left() + 0.5f, key.top(), key.right() - 0.5f, key.bottom() - (down ? 2.f : 0.f)) };
                c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(body.left(), body.top() - 3.f, body.right(), body.bottom()), 3.f, 3.f),
                            Linear({ 0.f, body.top() }, { 0.f, body.bottom() }, down ? 0xFFD6CFC3 : 0xFFF7F3EA, down ? 0xFFC4BCAF : 0xFFE6DFD2));

                // Its front edge
                p.setColor(down ? 0xFFA9A194 : 0xFFCFC7B9);
                c.drawRect(SkRect::MakeLTRB(body.left(), body.bottom() - 3.f, body.right(), body.bottom()), p);

                if (glow > 0.01f)
                {
                    p.setColor(Alpha(Glow, glow * 0.7f));
                    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(body.left() + 1.f, body.bottom() - 6.f - body.height() * 0.3f * glow,
                                                                     body.right() - 1.f, body.bottom() - 3.f), 2.f, 2.f), p);
                }

                if (k == m_hoverKey && on)
                {
                    p.setColor(0x12000000);
                    c.drawRect(body, p);
                }

                if (k % 12 == 0)
                    Text(c, Format("C%.0f", k / 12 - 1), key.centerX(), body.bottom() - 9.f, Font(8.5f, true), 0xFF8C857B, 0);
            }
            else
            {
                // Black: gloss, its lit top face shorter when pressed
                c.drawRRect(SkRRect::MakeRectXY(key.makeOffset(1.5f, 2.f), 2.5f, 2.5f), Blurred(0x60000000, 2.f));
                c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(key.left(), key.top() - 3.f, key.right(), key.bottom()), 2.5f, 2.5f),
                            Linear({ 0.f, key.top() }, { 0.f, key.bottom() }, down ? 0xFF24211F : 0xFF3A3633, down ? 0xFF0E0D0C : 0xFF121110));
                const float face { down ? 4.f : 8.f };
                p.setColor(down ? 0x18FFFFFF : 0x2CFFFFFF);
                c.drawRect(SkRect::MakeLTRB(key.left() + 2.f, key.bottom() - face, key.right() - 2.f, key.bottom() - face + 1.5f), p);
                p.setColor(0x18FFFFFF);
                c.drawRect(SkRect::MakeLTRB(key.left() + 2.f, key.top(), key.left() + 3.f, key.bottom() - face), p);

                if (glow > 0.01f)
                {
                    p.setColor(Alpha(Glow, glow * 0.85f));
                    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(key.left() + 2.f, key.bottom() - face - key.height() * 0.35f * glow,
                                                                     key.right() - 2.f, key.bottom() - face), 1.5f, 1.5f), p);
                }

                if (k == m_hoverKey && on)
                {
                    p.setColor(0x16FFFFFF);
                    c.drawRect(key, p);
                }
            }
        }

    // A shadow from the fallboard onto the keys
    c.drawRect(SkRect::MakeLTRB(r.left(), r.top(), r.right(), r.top() + 10.f), Linear({ 0.f, r.top() }, { 0.f, r.top() + 10.f }, 0x50000000, 0x00000000));
}

void Canvas::drawLyre(SkCanvas &c)
{
    const SkRect k { keyboard() };
    const SkRect base { caseBase() };
    SkPaint p;
    p.setAntiAlias(true);

    // The legs under the cheeks
    for (float x : { base.left() + 2.f, base.right() - 26.f })
    {
        const SkRect leg { SkRect::MakeLTRB(x, k.bottom() + 8.f, x + 24.f, m_h - BarHeight - 6.f) };
        c.drawRRect(SkRRect::MakeRectXY(leg, 3.f, 3.f), Linear({ leg.left(), 0.f }, { leg.right(), 0.f }, 0xFF24201E, 0xFF070606));
    }

    // The lyre: two posts and the pedal box
    const float cx { k.centerX() }, top { k.bottom() + 8.f }, boxTop { k.bottom() + 22.f };

    for (float dx : { -34.f, 26.f })
        c.drawRect(SkRect::MakeLTRB(cx + dx, top, cx + dx + 8.f, boxTop), Linear({ cx + dx, 0.f }, { cx + dx + 8.f, 0.f }, 0xFF2A2522, 0xFF0B0A09));

    const SkRect box { SkRect::MakeLTRB(cx - 96.f, boxTop, cx + 96.f, boxTop + 12.f) };
    c.drawRRect(SkRRect::MakeRectXY(box, 4.f, 4.f), Linear({ 0.f, box.top() }, { 0.f, box.bottom() }, 0xFF2E2926, 0xFF0A0908));
    p.setColor(0x26FFFFFF);
    c.drawRect(SkRect::MakeLTRB(box.left() + 4.f, box.top(), box.right() - 4.f, box.top() + 1.f), p);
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
        DrawPianoKnob(c, at, r, Norm(control.param, value), control.bipolar, hot);
        Text(c, control.name, at.x(), at.y() - r - 15.f, Font(8.5f, true), TextDim, 0);
        Text(c, ValueText(control.param, value), at.x(), at.y() + r + 20.f, Font(10.5f), hot ? TextBright : 0xFFCFC8BF, 0);
        break;
    }
    case Control::Select:
    {
        // A menu: its value, a chevron
        const SkRect r { control.rect };
        const bool preset { control.id == IdPresets };
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), Linear({ 0.f, r.top() }, { 0.f, r.bottom() }, hot ? 0xFF3A3532 : 0xFF2B2724, 0xFF151311));
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(preset ? Alpha(Accent, hot ? 0.55f : 0.35f) : 0x1CFFFFFF);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        p.setStyle(SkPaint::kFill_Style);
        if (preset)
            Text(c, control.name, r.centerX() - 6.f, r.centerY() + 4.5f, Font(13.f, true), TextBright, 0);
        else
        {
            // What it chooses, small on the left; the choice on the right
            const std::string label { control.param == Param::Model ? "MODEL" : KnobName(control.param) };
            Text(c, label, r.left() + 9.f, r.centerY() + 3.f, Font(8.f, true), TextFaint);
            Text(c, control.name, r.right() - 22.f, r.centerY() + 3.5f, Font(10.5f), hot ? TextBright : 0xFFCFC8BF, 1);
        }

        DrawIcon(c, Icon::Down, r.right() - 12.f, r.centerY(), 3.f, TextDim);
        break;
    }
    case Control::Tab:
    {
        const SkRect r { control.rect };

        if (control.on || hot)
        {
            p.setColor(control.on ? Alpha(Accent, 0.12f) : 0x0CFFFFFF);
            c.drawRRect(SkRRect::MakeRectXY(r.makeInset(0.f, 3.f), 5.f, 5.f), p);
        }

        if (control.on)
        {
            p.setColor(Accent);
            c.drawRect(SkRect::MakeLTRB(r.left() + 8.f, r.bottom() - 2.f, r.right() - 8.f, r.bottom()), p);
        }

        Spaced(c, control.name, r.centerX(), r.centerY() + 3.5f, Font(9.f, true), control.on ? Accent : hot ? TextBright : TextDim, 2.f);
        break;
    }
    case Control::Action:
    {
        const SkRect r { control.rect };

        if (control.primary)
            c.drawRRect(SkRRect::MakeRectXY(r, 6.f, 6.f),
                        Linear({ 0.f, r.top() }, { 0.f, r.bottom() }, hot ? 0xFFF8D79A : 0xFFF0CB82, hot ? 0xFFD2A55A : 0xFFC4964C));
        else
        {
            c.drawRRect(SkRRect::MakeRectXY(r, 6.f, 6.f), Linear({ 0.f, r.top() }, { 0.f, r.bottom() }, hot ? 0xFF423C37 : 0xFF35302C, 0xFF1C1917));
            p.setStyle(SkPaint::kStroke_Style);
            p.setColor(0x24FFFFFF);
            c.drawRRect(SkRRect::MakeRectXY(r, 6.f, 6.f), p);
            p.setStyle(SkPaint::kFill_Style);
        }

        Text(c, control.name, r.centerX(), r.centerY() + 4.5f, Font(12.f, true), control.primary ? 0xFF1A1714 : TextBright, 0);
        break;
    }
    case Control::Pedal:
    {
        // A brass pedal coming out of the lyre's box, pressed as far as it's down
        const SkRect r { control.rect };
        const int index { control.id - IdPedal0 };
        const float amount { m_plugin.engine.pedalNow[index].load(std::memory_order_relaxed) };
        const float press { amount * 3.f };
        const float cx { r.centerX() }, top { r.top() + press };
        SkPathBuilder b;
        b.moveTo({ cx - 6.f, top });
        b.lineTo({ cx + 6.f, top });
        b.quadTo({ cx + 14.f, top + 8.f }, { cx + 12.f, top + 15.f });
        b.quadTo({ cx, top + 19.f }, { cx - 12.f, top + 15.f });
        b.quadTo({ cx - 14.f, top + 8.f }, { cx - 6.f, top });
        b.close();
        const SkPath shape { b.detach() };

        c.save();
        c.translate(0.f, 3.f - press);
        c.drawPath(shape, Blurred(0x90000000, 3.f));
        c.restore();

        const bool down { amount > 0.05f };
        c.drawPath(shape, Linear({ 0.f, top }, { 0.f, top + 18.f }, down ? 0xFFFFE2A8 : (hot ? 0xFFF0D29A : 0xFFE0BF80), down ? 0xFFB98A3E : 0xFF7E5F33));

        if (down)
            c.drawPath(shape, Blurred(Alpha(Glow, 0.35f * amount), 6.f));

        Text(c, control.name, cx, r.bottom() + 9.f, Font(7.5f, true), control.on ? Accent : down ? TextBright : TextFaint, 0);
        break;
    }
    case Control::BarButton:
    {
        const SkRect r { control.rect };
        p.setColor(control.on ? Alpha(Accent, 0.22f) : hot ? 0xFF3C3733 : 0x00000000);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        if (control.id == IdPrevious || control.id == IdNext)
        {
            DrawIcon(c, control.id == IdPrevious ? Icon::Left : Icon::Right, r.centerX(), r.centerY(), 4.f, hot ? TextBright : TextDim);
            break;
        }

        Text(c, control.name, r.centerX() - (control.menu ? 6.f : 0.f), r.centerY() + 4.f, Font(11.f), control.on ? Accent : TextBright, 0);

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

void Canvas::play(int key, double velocity) noexcept
{
    if (key == m_playing)
        return;

    if (m_playing >= 0)
        m_plugin.engine.uiNote(m_playing, 0.0);

    m_playing = key;

    if (key >= 0)
        m_plugin.engine.uiNote(key, velocity);
}

void Canvas::loadPreset(int index)
{
    const int count { PresetCount() };
    m_plugin.loadPreset(((index % count) + count) % count);
    redraw();
}

void Canvas::action(int id, SkRect anchor)
{
    switch (id)
    {
    case IdPrevious: loadPreset(m_plugin.view.preset - 1); break;
    case IdNext: loadPreset(m_plugin.view.preset + 1); break;
    case IdPresets:
    {
        std::vector<Menu::Item> items { Menu::Header("Presets") };

        for (int i = 0; i < PresetCount(); i++)
            items.push_back(Menu::Entry(PresetAt(i).name, i, i == m_plugin.view.preset));

        m_menu.open(std::move(items), { anchor.left(), anchor.bottom() }, false, m_w, m_h, [this](int i) { loadPreset(i); });
        break;
    }
    default:
        if (id >= IdPedal0 && id < IdPedal0 + 3)
        {
            const int pedal { id - IdPedal0 };
            m_pedalHeld[pedal] = !m_pedalHeld[pedal];
            m_plugin.engine.uiPedal(pedal, m_pedalHeld[pedal] ? 1.0 : 0.0);
        }
        else if (id >= IdPage0 && id < IdPage0 + int(Pages.size()))
            m_plugin.view.page = id - IdPage0;

        break;
    }

    redraw();
}

void Canvas::press(const Control &control, SkPoint p)
{
    if (control.kind == Control::Knob)
    {
        if (doubleClick())
        {
            m_plugin.change(control.param, Info(control.param).def);
            edited();
            redraw();
            return;
        }

        m_drag = Drag::Knob;
        m_dragParam = control.param;
        m_dragged.start(p);
        m_dragNorm = Norm(control.param, get(control.param));
        m_plugin.begin(control.param);
        grabPointer(true);
        return;
    }

    if (control.kind == Control::Select && control.param >= 0)
    {
        // A parameter's menu: its values
        const int param { control.param };
        const ParamInfo &info { Info(param) };
        std::vector<Menu::Item> items { Menu::Header(info.name) };
        const int current { int(std::lrint(get(param))) };

        for (int v = int(info.min); v <= int(info.max); v++)
            items.push_back(Menu::Entry(ValueText(param, v), v, v == current));

        const SkRect r { control.rect };
        const bool above { r.bottom() > m_h * 0.6f };
        m_menu.open(std::move(items), above ? SkPoint { r.left(), r.top() } : SkPoint { r.left(), r.bottom() }, above, m_w, m_h, [this, param](int v) {
            m_plugin.change(param, v);
            edited();
            redraw();
        });
        redraw();
        return;
    }

    action(control.id, control.rect);
}

/* ---------------------------------------------- Input -------------------------------------------- */

void Canvas::pointerMoveEvent(const CZPointerMoveEvent &e)
{
    AKCanvas::pointerMoveEvent(e);
    arrange();
    const SkPoint p { pointerPos() };
    m_dragged.move(p, Shift()); // Finer with Shift

    switch (m_drag)
    {
    case Drag::Knob:
    {
        m_plugin.set(m_dragParam, Value(m_dragParam, m_dragNorm + double(m_dragged.travel()) / 200.0));
        edited();
        redraw();
        return;
    }
    case Drag::Keys:
    {
        // A glissando
        double velocity { 0.7 };
        const int key { keyAt(p, &velocity) };

        if (key >= 0)
            play(key, velocity);

        m_hoverKey = key;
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
    m_hoverKey = m_hover < 0 ? keyAt(p, nullptr) : -1;
    redraw();
}

void Canvas::pointerButtonEvent(const CZPointerButtonEvent &e)
{
    AKCanvas::pointerButtonEvent(e);
    arrange();
    const SkPoint p { pointerPos() };

    if (!e.pressed)
    {
        if (e.button != BTN_LEFT || m_drag == Drag::None)
            return;

        if (m_drag == Drag::Knob)
            m_plugin.end(m_dragParam);
        else
            play(-1, 0.0);

        m_drag = Drag::None;
        m_dragParam = -1;

        grabPointer(false);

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

    double velocity { 0.7 };

    if (const int key { keyAt(p, &velocity) }; key >= 0)
    {
        m_drag = Drag::Keys;
        play(key, velocity);
        grabPointer(true);

        redraw();
    }
}

void Canvas::pointerScrollEvent(const CZPointerScrollEvent &e)
{
    AKCanvas::pointerScrollEvent(e);

    if (!e.hasY || m_drag != Drag::None || m_menu.isOpen())
        return;

    arrange();
    const SkPoint p { pointerPos() };
    const double steps { e.axesDiscrete.y() != 0 ? -e.axesDiscrete.y() / 120.0 : -e.axes.y() / 10.0 };

    if (const int index { controlAt(p) }; index >= 0 && m_controls[size_t(index)].kind == Control::Knob)
    {
        const int param { m_controls[size_t(index)].param };
        const double step { Info(param).stepped ? 1.0 / (Info(param).max - Info(param).min) : Shift() ? 0.002 : 0.02 };
        m_plugin.change(param, Value(param, Norm(param, get(param)) + (steps > 0.0 ? 1.0 : -1.0) * std::max(std::abs(steps) * step, Info(param).stepped ? step : 0.0)));
        edited();
        redraw();
    }
}

void Canvas::pointerLeaveEvent(const CZPointerLeaveEvent &e)
{
    AKCanvas::pointerLeaveEvent(e);
    m_hover = -1;
    m_hoverKey = -1;
    redraw();
}

void Canvas::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    AKCanvas::keyboardKeyEvent(e);

    if (e.isPressed && e.code == KEY_ESC)
    {
        m_menu.close();
        redraw();
    }
}

}
