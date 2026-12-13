/*
 * AudioBox Piano: the user interface, made with Kay (one node drawn with Skia).
 *
 * [ AudioBox Piano  Salamander Grand Piano V3 · Yamaha C5                       voices  output meter ]
 * [ TOUCH | DAMPERS | NOISES | TONE | TUNING | OUTPUT: knurled knobs with brass caps, LED switches    ]
 * [ the grand piano, from the bench: its case, the brass plate, the strings (copper bass crossing     ]
 * [ over the steel), the dampers. Strings glow and shake as their notes sound; dampers lift with the  ]
 * [ keys and the sustain pedal.                                                                      ]
 * [ the 88 keys (click, lower is louder, or drag), the lyre and its three pedals (click: hold one)   ]
 * [ credits                                              Note Names  Polyphony ▾                     ]
 *
 * The first time the interface opens without the samples, it starts downloading them; a card on the
 * piano shows the progress (Cancel; then Download, or Try Again after a failure), then the loading.
 *
 * Knobs: drag (Shift: fine), the wheel, double click for the default.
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
constexpr SkColor BarColor { 0xFF100E0D }, ErrorColor { 0xFFFF6A5A };
constexpr SkColor Accent { 0xFFE8B866 };       // Brass
constexpr SkColor Glow { 0xFFFFC46B };
constexpr SkColor MeterColor { 0xFF7FD18B }, MeterHot { 0xFFFF6A5A };

constexpr float HeaderHeight { 54.f }, ControlsHeight { 150.f }, PedalsHeight { 70.f }, BarHeight { 30.f };

enum Id { IdDownload, IdCancel, IdPolyphony, IdNoteNames, IdPedal0 };

struct Control
{
    enum Kind { Knob, Toggle, Chip, Action, BarButton, Pedal };
    Kind kind;
    int param { -1 };
    int id { -1 };
    SkRect rect {};
    SkPoint center {};
    float radius { 0.f };
    std::string name;
    bool on { false }, menu { false }, bipolar { false }, primary { false };

    bool hit(SkPoint p) const noexcept
    {
        if (kind == Knob)
            return SkPoint::Distance(p, center) <= radius + 6.f;

        return rect.contains(p.x(), p.y());
    }
};

struct Group
{
    const char *name;
    std::vector<int> knobs;
    std::vector<int> switches;
};

const std::array<Group, 6> Groups { {
    { "TOUCH", { Param::Dynamics, Param::Touch }, { Param::FastAttack } },
    { "DAMPERS", { Param::Release, Param::Sympathetic }, {} },
    { "NOISES", { Param::Hammer, Param::StringRes, Param::PedalNoise }, {} },
    { "TONE", { Param::Brightness, Param::Width }, { Param::Perspective } },
    { "TUNING", { Param::Tune, Param::Transpose }, { Param::Tuning } },
    { "OUTPUT", { Param::Volume }, {} },
} };

const char *KnobName(int param) noexcept
{
    switch (param)
    {
    case Param::Dynamics: return "DYNAMICS";
    case Param::Touch: return "TOUCH";
    case Param::Release: return "RELEASE";
    case Param::Sympathetic: return "RESONANCE";
    case Param::Hammer: return "HAMMERS";
    case Param::StringRes: return "STRINGS";
    case Param::PedalNoise: return "PEDALS";
    case Param::Brightness: return "BRIGHTNESS";
    case Param::Width: return "WIDTH";
    case Param::Tune: return "A4";
    case Param::Transpose: return "TRANSPOSE";
    case Param::Volume: return "VOLUME";
    default: return Info(param).name;
    }
}

bool Bipolar(int param) noexcept
{
    return param == Param::Touch || param == Param::Brightness || param == Param::Transpose || param == Param::Tune;
}

bool IsBlack(int key) noexcept
{
    const int n { key % 12 };
    return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

std::string Megabytes(int64_t bytes) { return Format("%.0f MB", double(bytes) / 1e6); }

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
    enum class Drag { None, Knob, Keys };

    void redraw() noexcept { addChange(CHRedraw); }
    SkPoint pointer() const noexcept;
    void tick() noexcept;
    double get(int param) const noexcept { return m_plugin.params.get(param); }
    Library &library() noexcept { return m_plugin.engine.library(); }
    bool ready() noexcept { return library().ready(); }

    /* Geometry */
    void arrange() noexcept;
    SkRect controls() const noexcept { return SkRect::MakeLTRB(14.f, HeaderHeight, m_w - 14.f, HeaderHeight + ControlsHeight); }
    SkRect pianoArea() const noexcept { return SkRect::MakeLTRB(14.f, HeaderHeight + ControlsHeight + 6.f, m_w - 14.f, m_h - BarHeight - 2.f); }
    SkRect keyboard() const noexcept;
    SkRect caseBase() const noexcept; ///< The case: its width at the keyboard, how high it's drawn
    SkPoint project(Plan p) const noexcept;
    SkRect card() const noexcept;
    SkRect keyRect(int key) const noexcept;
    int keyAt(SkPoint p, double *velocity) const noexcept;

    /* Drawing */
    void draw(SkCanvas &c);
    void drawHeader(SkCanvas &c);
    void drawGroups(SkCanvas &c);
    void drawPiano(SkCanvas &c);
    void drawKeyboard(SkCanvas &c);
    void drawLyre(SkCanvas &c);
    void drawCard(SkCanvas &c);
    void drawControl(SkCanvas &c, const Control &control, bool hot);

    /* Editing */
    int controlAt(SkPoint p) const noexcept;
    void press(const Control &control, SkPoint p);
    void action(int id, SkRect anchor);
    void play(int key, double velocity) noexcept;

    Plugin &m_plugin;
    CZTimer m_timer;
    float m_w { 0.f }, m_h { 0.f };
    std::vector<Control> m_controls;
    std::vector<SkRect> m_groupRects;

    /* What sounds */
    float m_level[128] {};
    float m_peak[2] { -200.f, -200.f };
    UInt64 m_lastTick { 0 };
    double m_time { 0.0 };

    /* The download's speed */
    int64_t m_lastBytes { -1 };
    double m_speed { 0.0 };
    UInt64 m_speedAt { 0 };

    /* Interaction */
    int m_hover { -1 }, m_hoverKey { -1 };
    Drag m_drag { Drag::None };
    int m_dragParam { -1 };
    SkPoint m_dragFrom {};
    double m_dragNorm { 0.0 };
    int m_playing { -1 };
    bool m_pedalHeld[3] {};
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
    layout().setMinHeight(560.f);
    setKeyboardFocusable(true);
    m_timer.start(33);
    setParent(parent);

    // Opened for the first time without its sounds: they start downloading
    plugin.engine.library().downloadOnce();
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

    // The download's speed (averaged over a few seconds)
    Library &lib { library() };

    if (lib.state() == Library::State::Downloading)
    {
        const int64_t bytes { lib.bytesDone() };

        if (m_lastBytes < 0)
        {
            m_lastBytes = bytes;
            m_speedAt = now;
            m_speed = 0.0;
        }
        else if (now - m_speedAt >= 500)
        {
            const double instant { double(bytes - m_lastBytes) / (double(now - m_speedAt) / 1000.0) };
            m_speed = m_speed <= 0.0 ? instant : m_speed * 0.7 + instant * 0.3;
            m_lastBytes = bytes;
            m_speedAt = now;
        }
    }
    else
        m_lastBytes = -1;

    redraw();
}

/* -------------------------------------------- Geometry ------------------------------------------- */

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

SkRect Canvas::card() const noexcept
{
    const SkRect b { caseBase() };
    const float w { std::min(580.f, b.width() - 60.f) }, h { 150.f };
    const SkPoint c { project({ 0.48f, 0.5f }) };
    return SkRect::MakeXYWH(c.x() - w * 0.5f, std::clamp(c.y() - h * 0.5f, b.top() + 4.f, std::max(b.top() + 4.f, b.bottom() - h - 4.f)), w, h);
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

    /* The groups: as wide as their knobs */
    {
        const SkRect area { controls() };
        int slots { 0 };

        for (const Group &g : Groups)
            slots += int(g.knobs.size());

        const float gap { 10.f };
        const float slot { (area.width() - gap * float(Groups.size() - 1)) / float(slots) };
        float x { area.left() };

        for (const Group &g : Groups)
        {
            const float w { slot * float(g.knobs.size()) };
            m_groupRects.push_back(SkRect::MakeLTRB(x, area.top() + 6.f, x + w, area.bottom() - 4.f));
            const bool switches { !g.switches.empty() };

            for (size_t i = 0; i < g.knobs.size(); i++)
            {
                Control k { Control::Knob, g.knobs[i] };
                k.center = { x + slot * (float(i) + 0.5f), area.top() + (switches ? 66.f : 76.f) };
                k.radius = 19.f;
                k.name = KnobName(g.knobs[i]);
                k.bipolar = Bipolar(g.knobs[i]);
                m_controls.push_back(k);
            }

            for (int param : g.switches)
            {
                Control t { param == Param::FastAttack ? Control::Toggle : Control::Chip, param };
                const float tw { std::min(w - 24.f, 132.f) };
                t.rect = SkRect::MakeXYWH(x + (w - tw) * 0.5f, area.bottom() - 30.f, tw, 20.f);
                t.name = param == Param::FastAttack ? "FAST ATTACK" : ValueText(param, get(param));
                t.on = get(param) > 0.5;
                m_controls.push_back(t);
            }

            x += w + gap;
        }
    }

    /* The card's buttons */
    if (!ready())
    {
        const SkRect r { card() };
        Control b { Control::Action, -1 };
        b.rect = SkRect::MakeXYWH(r.right() - 168.f, r.bottom() - 44.f, 150.f, 28.f);

        switch (library().state())
        {
        case Library::State::Missing:
            b.id = IdDownload;
            b.name = "Download " + Megabytes(library().bytesTotal());
            b.primary = true;
            m_controls.push_back(b);
            break;
        case Library::State::Failed:
            b.id = IdDownload;
            b.name = "Try Again";
            b.primary = true;
            m_controls.push_back(b);
            break;
        case Library::State::Downloading:
            b.id = IdCancel;
            b.name = "Cancel";
            b.rect = SkRect::MakeXYWH(r.right() - 104.f, r.bottom() - 44.f, 86.f, 28.f);
            m_controls.push_back(b);
            break;
        default:
            break;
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

    /* The bar */
    {
        const float y { m_h - BarHeight + 4.f }, h { BarHeight - 8.f };
        float right { m_w - 8.f };

        auto bar = [&](int param, int id, const std::string &name, float width, bool menu, bool on) {
            Control b { Control::BarButton, param, id };
            b.rect = SkRect::MakeLTRB(right - width, y, right, y + h);
            b.name = name;
            b.menu = menu;
            b.on = on;
            m_controls.push_back(b);
            right -= width + 4.f;
        };

        bar(Param::Polyphony, IdPolyphony, "Polyphony " + ValueText(Param::Polyphony, get(Param::Polyphony)), 124.f, true, false);
        bar(-1, IdNoteNames, "Note Names", 96.f, false, m_plugin.view.noteNames);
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

    c.drawRect(SkRect::MakeWH(m_w, m_h), Linear({ 0.f, 0.f }, { 0.f, m_h }, Top, Bottom));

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

    if (!ready())
        drawCard(c);

    SkPaint p;
    p.setColor(BarColor);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h - BarHeight + 1.f), p);

    // Credits (the samples' license asks for them)
    Text(c, "Samples: Salamander Grand Piano V3 by Alexander Holm (CC-BY 3.0)", 14.f, m_h - 11.f, Font(10.f), TextFaint);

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
    Text(c, "Salamander Grand Piano V3  ·  Yamaha C5", after, 43.f, Font(11.f), TextDim);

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

    if (ready())
    {
        const int voices { m_plugin.engine.voicesNow.load(std::memory_order_relaxed) };
        Text(c, Format(voices == 1 ? "%.0f voice" : "%.0f voices", voices), x - 44.f, 34.f, Font(10.5f), TextDim, 1);
    }
}

void Canvas::drawGroups(SkCanvas &c)
{
    SkPaint p;
    p.setAntiAlias(true);

    for (size_t i = 0; i < Groups.size() && i < m_groupRects.size(); i++)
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
        Spaced(c, Groups[i].name, r.centerX(), r.top() + 17.f, font, Alpha(Accent, 0.9f), 2.f);
        p.setColor(Alpha(Accent, 0.22f));
        const float half { SpacedWidth(Groups[i].name, font, 2.f) * 0.5f + 8.f };

        if (r.width() * 0.5f - half > 22.f)
        {
            c.drawRect(SkRect::MakeLTRB(r.left() + 12.f, r.top() + 13.5f, r.centerX() - half, r.top() + 14.5f), p);
            c.drawRect(SkRect::MakeLTRB(r.centerX() + half, r.top() + 13.5f, r.right() - 12.f, r.top() + 14.5f), p);
        }
    }
}

void Canvas::drawPiano(SkCanvas &c)
{
    const bool on { ready() };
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

    // The dampers (up to F6): felt blocks on the strings, lifted by their key or the sustain pedal
    const bool sustain { on && engine.pedalNow[0].load(std::memory_order_relaxed) > 0.5f };

    for (int k = FirstKey; k < 89; k++)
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
    const bool on { ready() };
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

                if (m_plugin.view.noteNames && k % 12 == 0)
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

    // Not ready: the keys rest
    if (!on)
    {
        p.setColor(0x70000000);
        c.drawRect(SkRect::MakeLTRB(r.left(), r.top() - 3.f, r.right(), r.bottom()), p);
    }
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

void Canvas::drawCard(SkCanvas &c)
{
    Library &lib { library() };
    const SkRect r { card() };
    SkPaint p;
    p.setAntiAlias(true);

    // The piano dims under it
    p.setColor(0x80000000);
    c.drawRect(SkRect::MakeLTRB(0.f, caseBase().top() - 4.f, m_w, caseBase().bottom()), p);

    c.drawRRect(SkRRect::MakeRectXY(r.makeOffset(0.f, 6.f), 12.f, 12.f), Blurred(0xC0000000, 12.f));
    c.drawRRect(SkRRect::MakeRectXY(r, 12.f, 12.f), Linear({ 0.f, r.top() }, { 0.f, r.bottom() }, 0xF22A2623, 0xF2181614));
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(Alpha(Accent, 0.4f));
    c.drawRRect(SkRRect::MakeRectXY(r, 12.f, 12.f), p);
    p.setStyle(SkPaint::kFill_Style);

    const float x { r.left() + 22.f };
    float y { r.top() + 32.f };

    auto progress = [&](double fraction) {
        const float right { lib.state() == Library::State::Downloading ? r.right() - 122.f : r.right() - 22.f };
        const SkRect track { SkRect::MakeLTRB(x, r.bottom() - 34.f, right, r.bottom() - 26.f) };
        p.setColor(0xFF0B0A09);
        c.drawRRect(SkRRect::MakeRectXY(track, 4.f, 4.f), p);
        const float w { track.width() * float(std::clamp(fraction, 0.0, 1.0)) };

        if (w < 1.f)
        {
            // Starting: a pulse
            p.setColor(Alpha(Accent, 0.15f + 0.15f * std::sin(float(m_time) * 4.f)));
            c.drawRRect(SkRRect::MakeRectXY(track, 4.f, 4.f), p);
            return;
        }

        const SkRect fill { SkRect::MakeXYWH(track.left(), track.top(), w, track.height()) };
        c.drawRRect(SkRRect::MakeRectXY(fill, 4.f, 4.f), Blurred(Alpha(Glow, 0.45f), 4.f));
        c.drawRRect(SkRRect::MakeRectXY(fill, 4.f, 4.f), Linear({ fill.left(), 0.f }, { fill.right(), 0.f }, 0xFFB98A45, Accent));

        // A shine running along it
        const float run { float(std::fmod(m_time * 0.6, 1.0)) };
        const float sx { fill.left() + (fill.width() + 60.f) * run - 30.f };
        c.save();
        c.clipRRect(SkRRect::MakeRectXY(fill, 4.f, 4.f), true);
        SkPaint shine;
        const SkPoint pts[2] { { sx - 30.f, 0.f }, { sx + 30.f, 0.f } };
        const SkColor colors[3] { 0x00FFFFFF, 0x60FFFFFF, 0x00FFFFFF };
        shine.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 3, SkTileMode::kClamp));
        c.drawRect(fill, shine);
        c.restore();
    };

    switch (lib.state())
    {
    case Library::State::Missing:
        Text(c, "The piano's sounds aren't installed", x, y, Font(15.f, true), TextBright);
        y += 24.f;
        Text(c, "AudioBox Piano plays the Salamander Grand Piano V3, a Yamaha C5 recorded by Alexander", x, y, Font(11.f), TextDim);
        y += 17.f;
        Text(c, "Holm: 641 samples, " + Megabytes(lib.bytesTotal()) + ", downloaded once for every AudioBox Piano.", x, y, Font(11.f), TextDim);
        y += 17.f;
        Text(c, "Into " + lib.directory(), x, y, Font(10.f), TextFaint);
        break;
    case Library::State::Downloading:
    {
        const int64_t done { lib.bytesDone() }, total { lib.bytesTotal() };
        const double fraction { double(done) / double(std::max<int64_t>(total, 1)) };
        Text(c, "Downloading the piano's sounds", x, y, Font(15.f, true), TextBright);
        Text(c, Format("%.0f %%", fraction * 100.0), r.right() - 22.f, y, Font(15.f, true), Accent, 1);
        y += 24.f;
        std::string line { Format("%.1f", double(done) / 1e6) + " of " + Megabytes(total) };

        if (m_speed > 1000.0)
        {
            line += Format("  ·  %.1f MB/s", m_speed / 1e6);
            const double left { double(total - done) / m_speed };
            line += left >= 60.0 ? Format("  ·  about %.0f min left", std::ceil(left / 60.0)) : Format("  ·  about %.0f s left", std::ceil(left));
        }

        Text(c, line, x, y, Font(11.f), TextDim);
        y += 17.f;
        Text(c, "The Salamander Grand Piano V3, once for every AudioBox Piano", x, y, Font(10.f), TextFaint);
        progress(fraction);
        break;
    }
    case Library::State::Loading:
        Text(c, "Loading the piano…", x, y, Font(15.f, true), TextBright);
        y += 24.f;
        Text(c, Format("%.0f", lib.filesLoaded()) + " of " + Format("%.0f", lib.filesTotal()) + " samples", x, y, Font(11.f), TextDim);
        progress(double(lib.filesLoaded()) / double(std::max(lib.filesTotal(), 1)));
        break;
    case Library::State::Failed:
    {
        Text(c, "The download didn't finish", x, y, Font(15.f, true), ErrorColor);
        y += 24.f;
        std::string message { lib.message() };
        const SkFont font { Font(11.f) };

        // On as many lines as it takes (up to three)
        for (int line = 0; line < 3 && !message.empty(); line++)
        {
            size_t fit { message.size() };

            while (fit > 0 && TextWidth(message.substr(0, fit), font) > r.width() - 44.f)
            {
                const size_t space { message.rfind(' ', fit - 1) };
                fit = space == std::string::npos || space == 0 ? fit - 1 : space;
            }

            Text(c, message.substr(0, fit), x, y, font, TextDim);
            message.erase(0, std::min(message.size(), fit + 1));
            y += 17.f;
        }

        Text(c, "What came is kept: it goes on from there.", x, r.bottom() - 24.f, Font(10.f), TextFaint);
        break;
    }
    default:
        break;
    }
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
    case Control::Toggle:
    {
        // A switch with its LED
        const SkRect r { control.rect };
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), Linear({ 0.f, r.top() }, { 0.f, r.bottom() }, hot ? 0xFF3A3532 : 0xFF2E2A27, 0xFF161412));
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(0x1CFFFFFF);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        p.setStyle(SkPaint::kFill_Style);
        const SkPoint led { r.left() + 12.f, r.centerY() };

        if (control.on)
            c.drawCircle(led.x(), led.y(), 4.f, Blurred(Alpha(Glow, 0.8f), 3.f));

        p.setColor(control.on ? 0xFFFFD58A : 0xFF3E3833);
        c.drawCircle(led.x(), led.y(), 3.f, p);
        Text(c, control.name, r.centerX() + 7.f, r.centerY() + 3.5f, Font(9.f, true), control.on ? TextBright : TextDim, 0);
        break;
    }
    case Control::Chip:
    {
        // Two positions, the chosen one lit
        const SkRect r { control.rect };
        p.setColor(0xFF121110);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        const std::string a { ValueText(control.param, 0.0) }, b { ValueText(control.param, 1.0) };
        const float half { r.width() * 0.5f };
        const SkRect lit { SkRect::MakeXYWH(r.left() + (control.on ? half : 0.f) + 1.f, r.top() + 1.f, half - 2.f, r.height() - 2.f) };
        c.drawRRect(SkRRect::MakeRectXY(lit, 4.f, 4.f), Linear({ 0.f, lit.top() }, { 0.f, lit.bottom() }, 0xFF4A4038, 0xFF2A2420));
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(Alpha(Accent, hot ? 0.6f : 0.4f));
        c.drawRRect(SkRRect::MakeRectXY(lit, 4.f, 4.f), p);
        p.setStyle(SkPaint::kFill_Style);
        Text(c, a, r.left() + half * 0.5f, r.centerY() + 3.5f, Font(9.5f, !control.on), control.on ? TextFaint : Accent, 0);
        Text(c, b, r.left() + half * 1.5f, r.centerY() + 3.5f, Font(9.5f, control.on), control.on ? Accent : TextFaint, 0);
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
        const float amount { ready() ? m_plugin.engine.pedalNow[index].load(std::memory_order_relaxed) : 0.f };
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
    // The card's buttons first (they're over the piano)
    for (size_t i = 0; i < m_controls.size(); i++)
        if (m_controls[i].kind == Control::Action && m_controls[i].hit(p))
            return int(i);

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

void Canvas::action(int id, SkRect anchor)
{
    switch (id)
    {
    case IdDownload: library().download(); break;
    case IdCancel: library().cancel(); break;
    case IdNoteNames: m_plugin.view.noteNames = !m_plugin.view.noteNames; break;
    case IdPolyphony:
    {
        std::vector<Menu::Item> items { Menu::Header("Polyphony (notes)") };
        const int current { int(get(Param::Polyphony)) };

        for (int n : { 16, 32, 48, 64, 96, 128 })
            items.push_back(Menu::Entry(Format("%.0f", n), n, current == n));

        const bool above { anchor.bottom() > m_h * 0.6f };
        m_menu.open(std::move(items), above ? SkPoint { anchor.left(), anchor.top() } : SkPoint { anchor.left(), anchor.bottom() }, above, m_w, m_h,
                    [this](int n) { m_plugin.change(Param::Polyphony, n); });
        break;
    }
    default:
        if (id >= IdPedal0 && id < IdPedal0 + 3)
        {
            const int pedal { id - IdPedal0 };
            m_pedalHeld[pedal] = !m_pedalHeld[pedal];
            m_plugin.engine.uiPedal(pedal, m_pedalHeld[pedal] ? 1.0 : 0.0);
        }
        break;
    }

    redraw();
}

void Canvas::press(const Control &control, SkPoint p)
{
    if (control.kind == Control::Knob)
    {
        if (DoubleClick(m_lastPress, CZTime::Ms()))
        {
            m_plugin.change(control.param, Info(control.param).def);
            redraw();
            return;
        }

        m_drag = Drag::Knob;
        m_dragParam = control.param;
        m_dragFrom = p;
        m_dragNorm = Norm(control.param, get(control.param));
        m_plugin.begin(control.param);

        if (scene())
            scene()->setPointerGrab(this);

        return;
    }

    if (control.kind == Control::Chip)
    {
        // The half clicked
        m_plugin.change(control.param, p.x() >= control.rect.centerX() ? 1.0 : 0.0);
        redraw();
        return;
    }

    if (control.param >= 0 && control.kind == Control::Toggle)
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

    switch (m_drag)
    {
    case Drag::Knob:
    {
        const float d { (p.x() - m_dragFrom.x()) - (p.y() - m_dragFrom.y()) };
        m_plugin.set(m_dragParam, Value(m_dragParam, m_dragNorm + double(d) / (Shift() ? 2000.0 : 200.0)));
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
    AKBakeable::pointerButtonEvent(e);
    arrange();
    const SkPoint p { pointer() };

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

    double velocity { 0.7 };

    if (const int key { keyAt(p, &velocity) }; key >= 0 && ready())
    {
        m_drag = Drag::Keys;
        play(key, velocity);

        if (scene())
            scene()->setPointerGrab(this);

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

    if (const int index { controlAt(p) }; index >= 0 && m_controls[size_t(index)].kind == Control::Knob)
    {
        const int param { m_controls[size_t(index)].param };
        const double step { Info(param).stepped ? 1.0 / (Info(param).max - Info(param).min) : Shift() ? 0.002 : 0.02 };
        m_plugin.change(param, Value(param, Norm(param, get(param)) + (steps > 0.0 ? 1.0 : -1.0) * std::max(std::abs(steps) * step, Info(param).stepped ? step : 0.0)));
        redraw();
    }
}

void Canvas::pointerLeaveEvent(const CZPointerLeaveEvent &e)
{
    AKBakeable::pointerLeaveEvent(e);
    m_hover = -1;
    m_hoverKey = -1;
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
