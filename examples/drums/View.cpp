/*
 * AudioBox Drums: the user interface, made with Kay (one node drawn with Skia).
 *
 * [ AudioBox Drums  DRSKit · DrumGizmo                                          voices  output meter ]
 * [ the kit on a stage, seen from the front (the hi-hat on the left, as it's   | KIT PIECE ◀ Snare ▶ ]
 * [ panned): two crashes, the ride, the hi-hat, two rack toms on the kick (its  |  Tune Dampen Gain   ]
 * [ logo head), the floor tom and the snare. Pieces light up and shake when     | MICROPHONES (12)    ]
 * [ they sound; a click plays one (the center is louder) and picks it for the   | KIT: Dynamics …     ]
 * [ panel. Snare rim: side stick; ride bell; hi-hat: Shift open, Alt pedal.     |                     ]
 * [ credits                                                                          what the hover does ]
 *
 * Like Logic's Drum Kit Designer: the kit is the interface, a piece clicked is the piece edited
 * (Tune, Dampen, Gain), and the microphones (with Leak) are set apart.
 *
 * The first time the interface opens without the kit, it starts downloading it; a card on the stage
 * shows the progress (Cancel; then Download, or Try Again after a failure), then the preparing (once)
 * and the loading.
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
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/effects/SkGradientShader.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace CZ;

namespace Drums
{

using namespace AB;

namespace
{

constexpr float Pi { 3.14159265358979f };

/* Colors */
constexpr SkColor Top { 0xFF1E2024 }, Bottom { 0xFF0D0E10 };
constexpr SkColor TextBright { 0xFFECEEF1 }, TextDim { 0xFF9399A2 }, TextFaint { 0xFF5E646C };
constexpr SkColor BarColor { 0xFF0B0C0E }, ErrorColor { 0xFFFF6A5A };
constexpr SkColor Accent { 0xFFF5C04A };       // Logic's Drummer yellow
constexpr SkColor Glow { 0xFFFFD36B };
constexpr SkColor PanelColor { 0xFF17191C };
constexpr SkColor MeterColor { 0xFF7FD18B }, MeterHot { 0xFFFF6A5A };
constexpr SkColor Lacquer { 0xFF7A1F27 };      // The shells: a deep red lacquer

constexpr float HeaderHeight { 54.f }, BarHeight { 30.f }, PanelWidth { 310.f };

enum Id { IdDownload, IdCancel, IdPrevPiece, IdNextPiece };

struct Control
{
    enum Kind { Knob, Action, Button };
    Kind kind { Knob };
    int param { -1 };
    int id { -1 };
    SkRect rect {};
    SkPoint center {};
    float radius { 0.f };
    std::string name {};
    bool primary { false };

    bool hit(SkPoint p) const noexcept
    {
        if (kind == Knob)
            return SkPoint::Distance(p, center) <= radius + 8.f;

        return rect.contains(p.x(), p.y());
    }
};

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

SkColor Mix(SkColor a, SkColor b, float t) noexcept
{
    auto ch = [t](unsigned x, unsigned y) { return unsigned(float(x) + (float(y) - float(x)) * t + 0.5f); };
    return SkColorSetARGB(ch(SkColorGetA(a), SkColorGetA(b)), ch(SkColorGetR(a), SkColorGetR(b)), ch(SkColorGetG(a), SkColorGetG(b)),
                          ch(SkColorGetB(a), SkColorGetB(b)));
}

/// Across a cylinder (a shell): dark at its sides, a highlight left of its middle.
SkPaint Cylinder(float left, float right, SkColor color, float shine = 0.35f)
{
    SkPaint p;
    p.setAntiAlias(true);
    const SkPoint pts[2] { { left, 0.f }, { right, 0.f } };
    const SkColor dark { Mix(color, 0xFF000000, 0.65f) }, light { Mix(color, 0xFFFFFFFF, shine) };
    const SkColor colors[6] { dark, color, light, color, Mix(color, 0xFF000000, 0.3f), dark };
    const SkScalar pos[6] { 0.f, 0.18f, 0.34f, 0.55f, 0.85f, 1.f };
    p.setShader(SkGradientShader::MakeLinear(pts, colors, pos, 6, SkTileMode::kClamp));
    return p;
}

/// Chrome, across: bright and dark bands.
SkPaint Chrome(float left, float right)
{
    SkPaint p;
    p.setAntiAlias(true);
    const SkPoint pts[2] { { left, 0.f }, { right, 0.f } };
    const SkColor colors[6] { 0xFF5A5E64, 0xFFE9EDF2, 0xFF8D939B, 0xFFFAFCFF, 0xFF6C7178, 0xFF3A3D42 };
    const SkScalar pos[6] { 0.f, 0.2f, 0.42f, 0.6f, 0.82f, 1.f };
    p.setShader(SkGradientShader::MakeLinear(pts, colors, pos, 6, SkTileMode::kClamp));
    return p;
}

/// A chrome rod from @p a to @p b.
void Rod(SkCanvas &c, SkPoint a, SkPoint b, float width)
{
    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeCap(SkPaint::kRound_Cap);
    p.setStrokeWidth(width);
    p.setColor(0xFF4A4E54);
    c.drawLine(a, b, p);
    p.setStrokeWidth(std::max(width * 0.35f, 0.8f));
    p.setColor(0xCCF2F5F8);
    const SkPoint shift { -width * 0.18f, 0.f };
    c.drawLine(a + shift, b + shift, p);
}

/// A tripod stand's legs, spread on the floor at @p floor from @p from.
void Tripod(SkCanvas &c, SkPoint from, float floor, float spread, float s)
{
    const SkPoint hub { from.x(), floor - 34.f * s };
    Rod(c, from, hub, 4.f * s);

    for (float side : { -1.f, 1.f })
        Rod(c, hub, { from.x() + side * spread, floor }, 3.f * s);

    Rod(c, hub, { from.x() + spread * 0.12f, floor + 4.f * s }, 3.f * s);
}

/// A cymbal's bronze, around its middle (a lathed, polished look).
SkPaint Bronze(SkPoint center, float lit, bool dark = false)
{
    SkPaint p;
    p.setAntiAlias(true);
    const SkColor base[9] { 0xFF8A6526, 0xFFF3D58C, 0xFFA77A31, 0xFFE2B862, 0xFF7C5A22, 0xFFF6DC98, 0xFF9C722D, 0xFFE8C272, 0xFF8A6526 };
    SkColor colors[9];

    for (int i = 0; i < 9; i++)
        colors[i] = Mix(dark ? Mix(base[i], 0xFF3A2A12, 0.35f) : base[i], 0xFFFFF4D0, lit * 0.45f);

    p.setShader(SkGradientShader::MakeSweep(center.x(), center.y(), colors, nullptr, 9));
    return p;
}

/// How a piece is drawn.
struct Shape
{
    enum Kind { Kick, Drum, Cymbal, HiHat } kind;
    SkPoint at;         ///< The head's (or cymbal's) middle; the kick: its front head's
    float rx, ry;       ///< The head (the kick: its radius in rx)
    float depth;        ///< A drum's shell, down from the head
};

/// Where everything is, at scale 1, from the stage's middle (x) and its floor (y).
Shape BaseShape(int piece) noexcept
{
    switch (piece)
    {
    case Piece::Kick: return { Shape::Kick, { 0.f, -150.f }, 125.f, 125.f, 0.f };
    case Piece::Snare: return { Shape::Drum, { -218.f, -232.f }, 74.f, 20.f, 42.f };
    case Piece::Tom1: return { Shape::Drum, { -82.f, -338.f }, 58.f, 16.f, 62.f };
    case Piece::Tom2: return { Shape::Drum, { 88.f, -344.f }, 64.f, 17.f, 68.f };
    case Piece::Tom3: return { Shape::Drum, { 228.f, -214.f }, 84.f, 22.f, 122.f };
    case Piece::HiHat: return { Shape::HiHat, { -352.f, -326.f }, 80.f, 13.f, 0.f };
    case Piece::Ride: return { Shape::Cymbal, { 345.f, -350.f }, 112.f, 20.f, 0.f };
    case Piece::Crash1: return { Shape::Cymbal, { -225.f, -470.f }, 100.f, 18.f, 0.f };
    case Piece::Crash2: return { Shape::Cymbal, { 205.f, -494.f }, 104.f, 19.f, 0.f };
    default: return { Shape::Drum, {}, 1.f, 1.f, 0.f };
    }
}

/// Back to front.
constexpr std::array<int, Piece::Count> DrawOrder { Piece::Crash1, Piece::Crash2, Piece::Ride, Piece::Tom1, Piece::Tom2, Piece::Kick,
                                                     Piece::HiHat, Piece::Tom3, Piece::Snare };

const char *PieceTitle(int piece) noexcept
{
    switch (piece)
    {
    case Piece::Kick: return "Kick";
    case Piece::Snare: return "Snare";
    case Piece::Tom1: return "Tom 1";
    case Piece::Tom2: return "Tom 2";
    case Piece::Tom3: return "Floor Tom";
    case Piece::HiHat: return "Hi-Hat";
    case Piece::Ride: return "Ride";
    case Piece::Crash1: return "Crash 1";
    case Piece::Crash2: return "Crash 2";
    default: return "";
    }
}

const char *PieceHint(int piece) noexcept
{
    switch (piece)
    {
    case Piece::Snare: return "Click: snare (the middle is louder) · the rim: side stick";
    case Piece::HiHat: return "Click: closed · Shift: open · Alt: pedal";
    case Piece::Ride: return "Click: ride · the bell: bell";
    case Piece::Kick: return "Click: kick (the middle is louder)";
    default: return "Click: play it (the middle is louder)";
    }
}

const char *KnobName(int param) noexcept
{
    switch (param)
    {
    case Param::KickIn: return "KICK IN";
    case Param::KickOut: return "KICK OUT";
    case Param::SnareTop: return "SNR TOP";
    case Param::SnareBottom: return "SNR BTM";
    case Param::Toms: return "TOMS";
    case Param::HiHatMic: return "HI-HAT";
    case Param::RideMic: return "RIDE";
    case Param::Leak: return "LEAK";
    case Param::Overheads: return "OVERHEADS";
    case Param::OverheadsWidth: return "OH WIDTH";
    case Param::Room: return "ROOM";
    case Param::RoomWidth: return "ROOM WIDTH";
    case Param::Dynamics: return "DYNAMICS";
    case Param::Humanize: return "HUMANIZE";
    case Param::Volume: return "VOLUME";
    default:
        if (param >= Param::Tune && param < Param::Dampen) return "TUNE";
        if (param >= Param::Dampen && param < Param::Count) return "DAMPEN";
        if (param >= Param::Gain && param < Param::Tune) return "GAIN";
        return Info(param).name;
    }
}

bool Bipolar(int param) noexcept { return param >= Param::Tune && param < Param::Dampen; }

/// The port a microphone knob's meter shows (multi-output), or -1.
int PortOfKnob(int param) noexcept
{
    switch (param)
    {
    case Param::Overheads: return 0;
    case Param::KickIn: return 1;
    case Param::KickOut: return 2;
    case Param::SnareTop: return 3;
    case Param::SnareBottom: return 4;
    case Param::HiHatMic: return 8;
    case Param::RideMic: return 9;
    case Param::Room: return 10;
    default: return -1;
    }
}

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
    void redraw() noexcept { addChange(CHRedraw); }
    SkPoint pointer() const noexcept;
    void tick() noexcept;
    double get(int param) const noexcept { return m_plugin.params.get(param); }
    Kit &kit() noexcept { return m_plugin.engine.kit(); }
    bool ready() noexcept { return kit().ready(); }

    /* Geometry */
    void arrange() noexcept;
    SkRect stage() const noexcept { return SkRect::MakeLTRB(14.f, HeaderHeight, m_w - PanelWidth - 24.f, m_h - BarHeight - 6.f); }
    SkRect panel() const noexcept { return SkRect::MakeLTRB(m_w - PanelWidth - 14.f, HeaderHeight, m_w - 14.f, m_h - BarHeight - 8.f); }
    Shape shape(int piece) const noexcept;  ///< On the screen, shaking when it sounds
    float floorY() const noexcept { return m_origin.y(); }
    SkRect card() const noexcept;
    /// The piece under @p p, and where on it (0 the middle … 1 its edge).
    int pieceAt(SkPoint p, float *where) const noexcept;

    /* Drawing */
    void draw(SkCanvas &c);
    void drawHeader(SkCanvas &c);
    void drawStage(SkCanvas &c);
    void drawPiece(SkCanvas &c, int piece);
    void drawStand(SkCanvas &c, int piece);
    void drawDrum(SkCanvas &c, int piece, const Shape &s, float lit);
    void drawKick(SkCanvas &c, const Shape &s, float lit);
    void drawCymbal(SkCanvas &c, SkPoint at, float rx, float ry, float lit, float wobble, bool hat);
    void drawPanel(SkCanvas &c);
    void drawCard(SkCanvas &c);
    void drawControl(SkCanvas &c, const Control &control, bool hot);

    /* Editing */
    int controlAt(SkPoint p) const noexcept;
    void press(const Control &control, SkPoint p);
    void action(int id);
    void hit(int piece, float where) noexcept;

    Plugin &m_plugin;
    CZTimer m_timer;
    float m_w { 0.f }, m_h { 0.f }, m_scale { 1.f };
    SkPoint m_origin {}; ///< The stage's middle, on its floor
    std::vector<Control> m_controls;
    std::array<SkRect, 3> m_sections {};

    /* What sounds */
    float m_level[Piece::Count] {};
    float m_phase[Piece::Count] {};
    float m_peak[2] { -200.f, -200.f };
    float m_portPeak[Ports] {};
    UInt64 m_lastTick { 0 };
    double m_time { 0.0 };

    /* The download's speed */
    int64_t m_lastBytes { -1 };
    double m_speed { 0.0 };
    UInt64 m_speedAt { 0 };

    /* Interaction */
    int m_hover { -1 }, m_hoverPiece { -1 };
    bool m_dragging { false };
    int m_dragParam { -1 };
    SkPoint m_dragFrom {};
    double m_dragNorm { 0.0 };
    UInt64 m_lastPress { 0 };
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

    // Opened for the first time without its kit: it starts downloading
    plugin.engine.kit().downloadOnce();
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

    // The pieces' glow: up at once, down (the cymbals ring longer)
    for (int piece = 0; piece < Piece::Count; piece++)
    {
        const bool cymbal { piece >= Piece::HiHat };
        const float fall { float(std::exp(-dt / (cymbal ? 0.6 : 0.22))) };
        const float hit { engine.pieceLevel[piece].exchange(0.f, std::memory_order_relaxed) };

        if (hit > 0.f)
            m_phase[piece] = 0.f;

        m_level[piece] = std::max(hit, m_level[piece] * fall);
        m_phase[piece] += float(dt);
    }

    for (int c = 0; c < 2; c++)
    {
        const float peak { engine.outPeak[c].exchange(0.f, std::memory_order_relaxed) };
        const float db { peak > 1e-10f ? 20.f * std::log10(peak) : -200.f };
        m_peak[c] = std::max(db, m_peak[c] - float(30.0 * dt));
    }

    for (int p = 0; p < Ports; p++)
    {
        const float peak { engine.portPeak[p].exchange(0.f, std::memory_order_relaxed) };
        const float db { peak > 1e-10f ? 20.f * std::log10(peak) : -200.f };
        m_portPeak[p] = std::max(db, m_portPeak[p] - float(30.0 * dt));
    }

    // The download's speed (averaged over a few seconds)
    Kit &k { kit() };

    if (k.state() == Kit::State::Downloading)
    {
        const int64_t bytes { k.bytesDone() };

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

Shape Canvas::shape(int piece) const noexcept
{
    Shape s { BaseShape(piece) };
    s.at = { m_origin.x() + s.at.x() * m_scale, m_origin.y() + s.at.y() * m_scale };
    s.rx *= m_scale;
    s.ry *= m_scale;
    s.depth *= m_scale;

    // Shaking: the drums tremble, quickly settling
    if (s.kind == Shape::Drum || s.kind == Shape::Kick)
    {
        const float level { m_level[piece] }, t { m_phase[piece] };
        s.at.offset(std::sin(t * 97.f) * level * 1.6f * m_scale, std::sin(t * 71.f + 1.f) * level * 1.2f * m_scale);
    }

    return s;
}

SkRect Canvas::card() const noexcept
{
    const SkRect st { stage() };
    const float w { std::min(560.f, st.width() - 40.f) }, h { 150.f };
    return SkRect::MakeXYWH(st.centerX() - w * 0.5f, st.top() + std::max(30.f, st.height() * 0.32f - h * 0.5f), w, h);
}

int Canvas::pieceAt(SkPoint p, float *where) const noexcept
{
    for (auto it = DrawOrder.rbegin(); it != DrawOrder.rend(); ++it)
    {
        const int piece { *it };
        const Shape s { shape(piece) };
        float d { 2.f };

        switch (s.kind)
        {
        case Shape::Kick:
            d = SkPoint::Distance(p, s.at) / s.rx;
            break;
        case Shape::Drum:
        {
            const float dx { (p.x() - s.at.x()) / s.rx };
            const float dy { (p.y() - s.at.y()) / (s.ry * 1.6f) };
            const float onHead { std::sqrt(dx * dx + dy * dy) };

            if (onHead <= 1.f)
                d = onHead;
            else if (std::abs(dx) <= 1.f && p.y() >= s.at.y() && p.y() <= s.at.y() + s.depth + s.ry)
                d = std::max(0.5f, std::abs(dx)); // The shell
            break;
        }
        default:
        {
            const float dx { (p.x() - s.at.x()) / s.rx };
            const float dy { (p.y() - s.at.y()) / (s.ry * 2.2f) };
            d = std::sqrt(dx * dx + dy * dy);
            break;
        }
        }

        if (d <= 1.f)
        {
            if (where)
                *where = d;

            return piece;
        }
    }

    return -1;
}

void Canvas::arrange() noexcept
{
    const SkRect st { stage() };
    m_scale = std::clamp(std::min(st.width() / 960.f, (st.height() - 16.f) / 570.f), 0.4f, 1.6f);
    // On the floor, raised toward the middle when the stage is taller than the kit
    m_origin = { st.centerX(), st.bottom() - 26.f * m_scale - std::max(0.f, st.height() - 600.f * m_scale) * 0.35f };

    m_controls.clear();

    if (!ready())
    {
        const SkRect r { card() };
        const Kit::State state { kit().state() };
        auto button = [&](int id, const char *name, bool primary) {
            const float w { TextWidth(name, Font(12.f, true)) + 30.f };
            Control control {};
            control.kind = Control::Button;
            control.id = id;
            control.name = name;
            control.primary = primary;
            control.rect = SkRect::MakeXYWH(r.right() - 22.f - w, r.bottom() - 44.f, w, 28.f);
            m_controls.push_back(control);
        };

        if (state == Kit::State::Missing)
            button(IdDownload, "Download", true);
        else if (state == Kit::State::Failed)
            button(IdDownload, "Try Again", true);
        else if (state == Kit::State::Downloading)
            button(IdCancel, "Cancel", false);
    }

    // The panel: the piece, the microphones, the kit
    const SkRect pn { panel() };
    const float colW { (pn.width() - 20.f) / 4.f };
    const float r { 17.f };
    float y { pn.top() + 12.f };

    auto knob = [&](int param, int column, float top) {
        Control control { Control::Knob };
        control.param = param;
        control.radius = r;
        control.center = { pn.left() + 10.f + colW * (float(column) + 0.5f), top + r + 4.f };
        control.name = KnobName(param);
        m_controls.push_back(control);
    };

    // The piece
    m_sections[0] = SkRect::MakeLTRB(pn.left(), y, pn.right(), y + 120.f);
    {
        Control prev { Control::Action };
        prev.id = IdPrevPiece;
        prev.rect = SkRect::MakeXYWH(pn.right() - 62.f, y + 4.f, 24.f, 22.f);
        m_controls.push_back(prev);
        Control next { Control::Action };
        next.id = IdNextPiece;
        next.rect = SkRect::MakeXYWH(pn.right() - 34.f, y + 4.f, 24.f, 22.f);
        m_controls.push_back(next);

        const int piece { m_plugin.selected };
        knob(Param::Tune + piece, 0, y + 38.f);
        knob(Param::Dampen + piece, 1, y + 38.f);
        knob(Param::Gain + piece, 2, y + 38.f);
    }

    y += 128.f;

    // The microphones
    m_sections[1] = SkRect::MakeLTRB(pn.left(), y, pn.right(), y + 34.f + 3.f * 86.f);
    {
        const int mics[12] { Param::KickIn, Param::KickOut, Param::SnareTop, Param::SnareBottom,
                             Param::Toms, Param::HiHatMic, Param::RideMic, Param::Leak,
                             Param::Overheads, Param::OverheadsWidth, Param::Room, Param::RoomWidth };

        for (int i = 0; i < 12; i++)
            knob(mics[i], i % 4, y + 34.f + float(i / 4) * 86.f);
    }

    y = m_sections[1].bottom() + 8.f;

    // The kit
    m_sections[2] = SkRect::MakeLTRB(pn.left(), y, pn.right(), std::max(pn.bottom(), y + 110.f));
    knob(Param::Dynamics, 0, y + 34.f);
    knob(Param::Humanize, 1, y + 34.f);
    knob(Param::Volume, 3, y + 34.f);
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

    drawHeader(c);
    drawStage(c);

    if (!ready())
        drawCard(c);

    drawPanel(c);

    SkPaint p;
    p.setColor(BarColor);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h - BarHeight + 1.f), p);

    // Credits (the kit's license asks for them)
    Text(c, "DRSKit by DrumGizmo.org (CC-BY 4.0)", 14.f, m_h - 11.f, Font(10.f), TextFaint);

    if (m_hoverPiece >= 0 && ready())
        Text(c, std::string(PieceTitle(m_hoverPiece)) + "  ·  " + PieceHint(m_hoverPiece), m_w - 14.f, m_h - 11.f, Font(10.f), TextDim, 1);
    else if (m_plugin.multi)
        Text(c, "Multi-output: 11 stereo outputs", m_w - 14.f, m_h - 11.f, Font(10.f), TextDim, 1);

    for (size_t i = 0; i < m_controls.size(); i++)
    {
        const Control &control { m_controls[i] };
        drawControl(c, control, int(i) == m_hover || (m_dragging && control.param == m_dragParam));
    }
}

void Canvas::drawHeader(SkCanvas &c)
{
    Text(c, "AudioBox", 18.f, 33.f, Font(20.f, true), TextBright);
    const float x { 18.f + TextWidth("AudioBox ", Font(20.f, true)) };
    Text(c, "Drums", x, 33.f, Font(20.f), Accent);
    Text(c, m_plugin.multi ? "DRSKit  ·  13 microphones  ·  multi-output" : "DRSKit  ·  13 microphones", x + TextWidth("Drums", Font(20.f)) + 14.f, 32.f,
         Font(11.f), TextDim);

    // The output meter
    const float right { m_w - 18.f }, w { 150.f };
    SkPaint p;
    p.setAntiAlias(true);

    for (int ch = 0; ch < 2; ch++)
    {
        const SkRect track { SkRect::MakeXYWH(right - w, 20.f + float(ch) * 8.f, w, 5.f) };
        p.setColor(0xFF08090A);
        c.drawRRect(SkRRect::MakeRectXY(track, 2.f, 2.f), p);
        const float f { std::clamp((m_peak[ch] + 60.f) / 66.f, 0.f, 1.f) };

        if (f > 0.f)
        {
            p.setColor(m_peak[ch] > -0.5f ? MeterHot : MeterColor);
            c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(track.left(), track.top(), track.width() * f, track.height()), 2.f, 2.f), p);
        }
    }

    const float peak { std::max(m_peak[0], m_peak[1]) };
    Text(c, peak > -100.f ? Format("%.1f dB", double(peak)) : "-inf", right - w - 10.f, 31.f, Font(11.f), TextDim, 1);
    const int voices { m_plugin.engine.voicesNow.load(std::memory_order_relaxed) };
    Text(c, Format("%.0f voices", voices), right - w - 80.f, 31.f, Font(11.f), TextFaint, 1);
}

void Canvas::drawStage(SkCanvas &c)
{
    const SkRect st { stage() };
    c.save();
    c.clipRRect(SkRRect::MakeRectXY(st, 12.f, 12.f), true);

    // The backdrop and a spot on the kit
    c.drawRect(st, Linear({ 0.f, st.top() }, { 0.f, st.bottom() }, 0xFF22252A, 0xFF121316));
    {
        SkPaint light;
        const SkColor colors[2] { 0x30FFE6B0, 0x00FFE6B0 };
        light.setShader(SkGradientShader::MakeRadial({ m_origin.x(), m_origin.y() - 300.f * m_scale }, 470.f * m_scale, colors, nullptr, 2,
                                                     SkTileMode::kClamp));
        c.drawRect(st, light);
    }

    // The floor: a rug
    {
        const float fy { floorY() };
        const SkRect rug { SkRect::MakeLTRB(m_origin.x() - 430.f * m_scale, fy - 36.f * m_scale, m_origin.x() + 430.f * m_scale, fy + 40.f * m_scale) };
        c.drawOval(rug, Blurred(0x70000000, 10.f));
        SkPaint p;
        p.setAntiAlias(true);
        const SkColor colors[2] { 0xFF3A2A26, 0xFF1C1513 };
        p.setShader(SkGradientShader::MakeRadial({ rug.centerX(), rug.centerY() }, rug.width() * 0.5f, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawOval(rug.makeInset(8.f * m_scale, 6.f * m_scale), p);
    }

    for (int piece : DrawOrder)
        drawStand(c, piece);

    for (int piece : DrawOrder)
        drawPiece(c, piece);

    c.restore();

    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(0x16FFFFFF);
    c.drawRRect(SkRRect::MakeRectXY(st, 12.f, 12.f), p);
}

void Canvas::drawStand(SkCanvas &c, int piece)
{
    const Shape s { shape(piece) };
    const float fy { floorY() }, k { m_scale };

    switch (piece)
    {
    case Piece::Crash1:
    case Piece::Crash2:
    case Piece::Ride:
    {
        // A boom stand: up from a tripod, then the boom to the cymbal
        const float side { s.at.x() < m_origin.x() ? -1.f : 1.f };
        const SkPoint base { s.at.x() + side * 40.f * k, fy - 4.f * k };
        const SkPoint top { base.x(), s.at.y() + 70.f * k };
        Tripod(c, top, fy, 48.f * k, k);
        Rod(c, top, { s.at.x(), s.at.y() + 4.f * k }, 3.5f * k);
        break;
    }
    case Piece::HiHat:
    {
        const SkPoint top { s.at.x(), s.at.y() };
        Tripod(c, { top.x(), top.y() + 40.f * k }, fy, 44.f * k, k);
        Rod(c, top, { top.x(), top.y() + 44.f * k }, 2.5f * k);

        // The pedal
        SkPaint p;
        p.setAntiAlias(true);
        p.setColor(0xFF2B2E33);
        c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(top.x() - 12.f * k, fy - 6.f * k, 24.f * k, 10.f * k), 3.f * k, 3.f * k), p);
        break;
    }
    case Piece::Snare:
        Tripod(c, { s.at.x(), s.at.y() + s.depth + s.ry }, fy, 40.f * k, k);
        break;
    case Piece::Tom3:
        for (float side : { -0.86f, 0.86f, 0.3f })
            Rod(c, { s.at.x() + side * s.rx, s.at.y() + s.depth * 0.4f }, { s.at.x() + side * (s.rx + 10.f * k), fy + (side == 0.3f ? 4.f * k : 0.f) },
                3.f * k);
        break;
    case Piece::Tom1:
    case Piece::Tom2:
    {
        // The tom arms, from the kick's shell
        const Shape kick { shape(Piece::Kick) };
        Rod(c, { kick.at.x(), kick.at.y() - kick.rx + 6.f * k }, { s.at.x() * 0.5f + kick.at.x() * 0.5f, s.at.y() + s.depth * 0.6f }, 5.f * k);
        Rod(c, { s.at.x() * 0.5f + kick.at.x() * 0.5f, s.at.y() + s.depth * 0.6f }, { s.at.x(), s.at.y() + s.depth * 0.6f }, 4.f * k);
        break;
    }
    default:
        break;
    }
}

void Canvas::drawPiece(SkCanvas &c, int piece)
{
    const Shape s { shape(piece) };
    const float lit { std::clamp(m_level[piece], 0.f, 1.f) };
    const bool selected { piece == m_plugin.selected }, hovered { piece == m_hoverPiece && ready() };

    // A glow behind it when it sounds
    if (lit > 0.02f)
    {
        const float grow { (s.kind == Shape::Kick ? 30.f : 24.f) * m_scale };
        const SkRect area { s.kind == Shape::Kick ? SkRect::MakeLTRB(s.at.x() - s.rx - grow, s.at.y() - s.rx - grow, s.at.x() + s.rx + grow, s.at.y() + s.rx + grow)
                                                  : SkRect::MakeLTRB(s.at.x() - s.rx - grow, s.at.y() - s.ry - grow, s.at.x() + s.rx + grow,
                                                                     s.at.y() + s.ry + s.depth + grow) };
        c.drawOval(area, Blurred(Alpha(Glow, 0.35f * lit), 22.f * m_scale));
    }

    switch (s.kind)
    {
    case Shape::Kick: drawKick(c, s, lit); break;
    case Shape::Drum: drawDrum(c, piece, s, lit); break;
    case Shape::Cymbal:
    case Shape::HiHat:
    {
        // Cymbals wobble: they swing about their middle, slowly settling
        const float t { m_phase[piece] };
        const float wobble { m_level[piece] * std::sin(t * 14.f) * std::exp(-t * 1.5f) };

        if (s.kind == Shape::HiHat)
        {
            const float gap { 9.f * m_scale };
            drawCymbal(c, { s.at.x(), s.at.y() + gap }, s.rx * 0.98f, s.ry, lit * 0.7f, wobble * 0.3f, true);
            drawCymbal(c, s.at, s.rx, s.ry, lit, wobble * 0.6f, true);
        }
        else
            drawCymbal(c, s.at, s.rx, s.ry, lit, wobble, false);

        break;
    }
    }

    // Picked for the panel (or under the pointer)
    if (selected || hovered)
    {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(selected ? 2.f : 1.2f);
        p.setColor(Alpha(selected ? Accent : 0xFFFFFFFF, selected ? 0.85f : 0.35f));
        const float pad { 5.f * m_scale };

        if (s.kind == Shape::Kick)
            c.drawCircle(s.at, s.rx + pad, p);
        else
            c.drawOval(SkRect::MakeLTRB(s.at.x() - s.rx - pad, s.at.y() - s.ry - pad, s.at.x() + s.rx + pad, s.at.y() + s.ry + pad), p);
    }
}

void Canvas::drawDrum(SkCanvas &c, int piece, const Shape &s, float lit)
{
    const float left { s.at.x() - s.rx }, right { s.at.x() + s.rx };
    const float top { s.at.y() }, bottom { s.at.y() + s.depth };
    const bool snare { piece == Piece::Snare };
    const float k { m_scale };
    SkPaint p;
    p.setAntiAlias(true);

    // The shadow on the floor (the snare's and floor tom's)
    c.drawOval(SkRect::MakeLTRB(left, bottom - s.ry, right, bottom + s.ry).makeOffset(0.f, 4.f * k), Blurred(0x50000000, 6.f * k));

    // The shell: the bottom's curve, the side
    const SkPaint shell { snare ? Chrome(left, right) : Cylinder(left, right, Lacquer) };
    c.drawOval(SkRect::MakeLTRB(left, bottom - s.ry, right, bottom + s.ry), shell);
    c.drawRect(SkRect::MakeLTRB(left, top, right, bottom), shell);

    if (!snare)
    {
        // Lacquer's sheen: a soft band
        c.drawRect(SkRect::MakeLTRB(left, top + s.depth * 0.15f, right, top + s.depth * 0.45f), Linear({ 0.f, top }, { 0.f, bottom }, 0x00FFFFFF, 0x10FFFFFF));
    }

    // The lugs and their rods
    const int lugs { snare ? 7 : 5 };

    for (int i = 0; i < lugs; i++)
    {
        const float a { Pi * (0.5f + float(i)) / float(lugs) };
        const float x { s.at.x() - std::cos(a) * s.rx * 0.97f };
        const float lw { 5.f * k * std::sin(a) + 1.5f * k };

        if (snare)
            Rod(c, { x, top + 3.f * k }, { x, bottom - 2.f * k }, 1.8f * k * std::sin(a) + 0.6f);
        else
        {
            const float ly { top + s.depth * 0.5f };
            c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(x - lw * 0.5f, ly - 9.f * k, x + lw * 0.5f, ly + 9.f * k), 2.f * k, 2.f * k), Chrome(x - lw * 0.5f, x + lw * 0.5f));
        }
    }

    // The hoops: chrome rings at the top and bottom
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(3.2f * k);
    p.setShader(Chrome(left, right).refShader());
    c.drawArc(SkRect::MakeLTRB(left, bottom - s.ry, right, bottom + s.ry), 0.f, 180.f, false, p);
    p.setStrokeWidth(4.f * k);
    c.drawOval(SkRect::MakeLTRB(left, top - s.ry, right, top + s.ry), p);
    p.setShader(nullptr);

    // The head: coated white, brightening when hit
    p.setStyle(SkPaint::kFill_Style);
    const SkRect head { SkRect::MakeLTRB(left + 2.5f * k, top - s.ry + 2.f * k, right - 2.5f * k, top + s.ry - 2.f * k) };
    {
        const SkColor colors[2] { Mix(0xFFF2EFE8, 0xFFFFFFFF, lit), Mix(0xFFBDB7AC, 0xFFFFF3D0, lit * 0.6f) };
        p.setShader(SkGradientShader::MakeRadial({ s.at.x() - s.rx * 0.2f, top - s.ry * 0.4f }, s.rx * 1.2f, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawOval(head, p);
        p.setShader(nullptr);
    }

    // The head's ripple when it sounds
    if (lit > 0.05f)
    {
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.f);
        const float t { m_phase[piece] };

        for (int ring = 0; ring < 2; ring++)
        {
            const float f { std::fmod(t * 2.5f + float(ring) * 0.5f, 1.f) };
            p.setColor(Alpha(Accent, lit * (1.f - f) * 0.6f));
            c.drawOval(SkRect::MakeLTRB(s.at.x() - s.rx * f * 0.9f, top - s.ry * f * 0.9f, s.at.x() + s.rx * f * 0.9f, top + s.ry * f * 0.9f), p);
        }
    }
}

void Canvas::drawKick(SkCanvas &c, const Shape &s, float lit)
{
    const float r { s.rx }, k { m_scale };
    const SkPoint at { s.at };
    SkPaint p;
    p.setAntiAlias(true);

    // Its shadow, its shell behind (seen above the front hoop)
    c.drawOval(SkRect::MakeLTRB(at.x() - r * 1.05f, at.y() + r - 14.f * k, at.x() + r * 1.05f, at.y() + r + 16.f * k), Blurred(0x80000000, 8.f * k));

    // The spurs
    for (float side : { -1.f, 1.f })
        Rod(c, { at.x() + side * r * 0.8f, at.y() + r * 0.35f }, { at.x() + side * (r + 26.f * k), at.y() + r + 10.f * k }, 3.f * k);

    // The wooden hoop
    c.drawCircle(at, r, Cylinder(at.x() - r, at.x() + r, Lacquer, 0.25f));
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1.f);
    p.setColor(0x60000000);
    c.drawCircle(at, r - 11.f * k, p);
    p.setStyle(SkPaint::kFill_Style);

    // The claws and rods around it
    for (int i = 0; i < 10; i++)
    {
        const float a { 2.f * Pi * (float(i) + 0.5f) / 10.f };
        const SkPoint q { at.x() + std::cos(a) * (r - 5.f * k), at.y() + std::sin(a) * (r - 5.f * k) };
        c.drawCircle(q, 4.2f * k, Chrome(q.x() - 4.2f * k, q.x() + 4.2f * k));
    }

    // The front head: black, with the logo
    const float hr { r - 12.f * k };
    {
        const SkColor colors[2] { Mix(0xFF26282C, 0xFF4A4436, lit * 0.6f), 0xFF0A0B0C };
        p.setShader(SkGradientShader::MakeRadial({ at.x() - hr * 0.3f, at.y() - hr * 0.4f }, hr * 1.6f, colors, nullptr, 2, SkTileMode::kClamp));
        c.drawCircle(at, hr, p);
        p.setShader(nullptr);
    }

    // The logo: a gold ring, the name
    const float lr { hr * 0.62f };
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(3.f * k);
    p.setColor(Mix(Accent, 0xFFFFFFFF, lit * 0.5f));
    c.drawCircle(at, lr, p);
    p.setStrokeWidth(1.f * k);
    p.setColor(Alpha(Accent, 0.6f));
    c.drawCircle(at, lr - 6.f * k, p);
    p.setStyle(SkPaint::kFill_Style);

    if (lit > 0.02f)
        c.drawCircle(at, lr, Blurred(Alpha(Glow, 0.25f * lit), 18.f * k));

    Text(c, "AudioBox", at.x(), at.y() + 4.f * k, Font(26.f * k, true), Mix(0xFFF4F1EA, 0xFFFFFFFF, lit), 0);
    Text(c, "D R U M S", at.x(), at.y() + 24.f * k, Font(10.f * k, true), Accent, 0);

    // The light from above on the head
    c.drawCircle(at, hr, Linear({ 0.f, at.y() - hr }, { 0.f, at.y() + hr }, 0x18FFFFFF, 0x00FFFFFF));
}

void Canvas::drawCymbal(SkCanvas &c, SkPoint at, float rx, float ry, float lit, float wobble, bool hat)
{
    c.save();
    c.rotate(wobble * 5.f, at.x(), at.y());

    const float tilt { ry * (1.f + wobble * 0.25f) };
    const SkRect body { SkRect::MakeLTRB(at.x() - rx, at.y() - tilt, at.x() + rx, at.y() + tilt) };

    if (!hat)
        c.drawOval(body.makeOffset(0.f, 6.f * m_scale), Blurred(0x60000000, 6.f * m_scale));

    // The bronze, lit from above; its lathe lines; its edge
    c.drawOval(body, Bronze(at, lit, hat));
    c.drawOval(body, Linear({ 0.f, body.top() }, { 0.f, body.bottom() }, 0x30FFFFFF, 0x50000000));

    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(0.7f);

    for (int ring = 1; ring < 7; ring++)
    {
        const float f { float(ring) / 7.f };
        p.setColor(ring % 2 ? 0x22000000 : 0x18FFFFFF);
        c.drawOval(SkRect::MakeLTRB(at.x() - rx * f, at.y() - tilt * f, at.x() + rx * f, at.y() + tilt * f), p);
    }

    p.setStrokeWidth(1.2f);
    p.setColor(0x90302008);
    c.drawOval(body, p);

    // The bell
    p.setStyle(SkPaint::kFill_Style);
    const float br { rx * 0.2f };
    const SkRect bell { SkRect::MakeLTRB(at.x() - br, at.y() - tilt * 0.9f - br * 0.45f, at.x() + br, at.y() + tilt * 0.2f) };
    c.drawOval(bell, Bronze({ bell.centerX(), bell.centerY() }, std::min(1.f, lit + 0.2f)));
    p.setColor(0x40000000);
    c.drawOval(SkRect::MakeLTRB(bell.left(), bell.bottom() - tilt * 0.35f, bell.right(), bell.bottom() + tilt * 0.15f), p);

    // The felt and the nut
    p.setColor(0xFF2A2C30);
    c.drawRect(SkRect::MakeLTRB(at.x() - 2.5f * m_scale, bell.top() - 6.f * m_scale, at.x() + 2.5f * m_scale, bell.top() + 2.f * m_scale), p);

    // A shine sweeping when it rings
    if (lit > 0.02f)
        c.drawOval(body, Blurred(Alpha(0xFFFFF1C0, 0.3f * lit), 6.f));

    c.restore();
}

void Canvas::drawPanel(SkCanvas &c)
{
    const SkRect pn { panel() };
    SkPaint p;
    p.setAntiAlias(true);

    for (size_t i = 0; i < m_sections.size(); i++)
    {
        const SkRect r { m_sections[i] };
        p.setColor(PanelColor);
        c.drawRRect(SkRRect::MakeRectXY(r, 10.f, 10.f), p);
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(0x12FFFFFF);
        c.drawRRect(SkRRect::MakeRectXY(r, 10.f, 10.f), p);
        p.setStyle(SkPaint::kFill_Style);
    }

    const SkFont title { Font(10.f, true) };
    Text(c, "KIT PIECE", pn.left() + 14.f, m_sections[0].top() + 20.f, title, TextDim);
    Text(c, PieceTitle(m_plugin.selected), pn.left() + 14.f + TextWidth("KIT PIECE  ", title), m_sections[0].top() + 20.f, Font(13.f, true), Accent);
    Text(c, "MICROPHONES", pn.left() + 14.f, m_sections[1].top() + 20.f, title, TextDim);
    Text(c, "KIT", pn.left() + 14.f, m_sections[2].top() + 20.f, title, TextDim);
}

void Canvas::drawCard(SkCanvas &c)
{
    Kit &k { kit() };
    const SkRect r { card() };
    SkPaint p;
    p.setAntiAlias(true);

    // The kit dims under it
    p.setColor(0x90000000);
    c.drawRRect(SkRRect::MakeRectXY(stage(), 12.f, 12.f), p);

    c.drawRRect(SkRRect::MakeRectXY(r.makeOffset(0.f, 6.f), 12.f, 12.f), Blurred(0xC0000000, 12.f));
    c.drawRRect(SkRRect::MakeRectXY(r, 12.f, 12.f), Linear({ 0.f, r.top() }, { 0.f, r.bottom() }, 0xF2262A2F, 0xF2151719));
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(Alpha(Accent, 0.4f));
    c.drawRRect(SkRRect::MakeRectXY(r, 12.f, 12.f), p);
    p.setStyle(SkPaint::kFill_Style);

    const float x { r.left() + 22.f };
    float y { r.top() + 32.f };

    auto progress = [&](double fraction) {
        const float right { k.state() == Kit::State::Downloading ? r.right() - 122.f : r.right() - 22.f };
        const SkRect track { SkRect::MakeLTRB(x, r.bottom() - 34.f, right, r.bottom() - 26.f) };
        p.setColor(0xFF0B0C0D);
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
        c.drawRRect(SkRRect::MakeRectXY(fill, 4.f, 4.f), Linear({ fill.left(), 0.f }, { fill.right(), 0.f }, 0xFFC28E2C, Accent));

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

    switch (k.state())
    {
    case Kit::State::Missing:
        Text(c, "The drum kit isn't installed", x, y, Font(15.f, true), TextBright);
        y += 24.f;
        Text(c, "AudioBox Drums plays DRSKit by DrumGizmo.org: 463 hits on 13 microphones,", x, y, Font(11.f), TextDim);
        y += 17.f;
        Text(c, Megabytes(k.bytesTotal()) + " to download once for every AudioBox Drums.", x, y, Font(11.f), TextDim);
        y += 17.f;
        Text(c, "Into " + k.directory(), x, y, Font(10.f), TextFaint);
        break;
    case Kit::State::Downloading:
    {
        const int64_t done { k.bytesDone() }, total { k.bytesTotal() };
        const double fraction { double(done) / double(std::max<int64_t>(total, 1)) };
        Text(c, "Downloading the drum kit", x, y, Font(15.f, true), TextBright);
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
        Text(c, "DRSKit by DrumGizmo.org, once for every AudioBox Drums", x, y, Font(10.f), TextFaint);
        progress(fraction);
        break;
    }
    case Kit::State::Preparing:
        Text(c, "Preparing the kit…", x, y, Font(15.f, true), TextBright);
        Text(c, Format("%.0f %%", k.progress() * 100.0), r.right() - 22.f, y, Font(15.f, true), Accent, 1);
        y += 24.f;
        Text(c, "Measuring every hit and packing the kit into one file (only this once)", x, y, Font(11.f), TextDim);
        progress(k.progress());
        break;
    case Kit::State::Loading:
        Text(c, "Loading the kit…", x, y, Font(15.f, true), TextBright);
        y += 24.f;
        Text(c, Megabytes(k.cacheBytes()), x, y, Font(11.f), TextDim);
        progress(k.progress());
        break;
    case Kit::State::Failed:
    {
        Text(c, "The kit couldn't be installed", x, y, Font(15.f, true), ErrorColor);
        y += 24.f;
        std::string message { k.message() };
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

    switch (control.kind)
    {
    case Control::Knob:
    {
        const int param { control.param };
        const double value { get(param) };
        const bool off { (param >= Param::KickIn && param <= Param::Room) && value <= Info(param).min + 0.05 };
        DrawKnob(c, control.center, control.radius, Norm(param, value), Bipolar(param), off ? TextFaint : Accent, !off, hot);
        const float below { control.center.y() + control.radius + 15.f };
        Text(c, control.name, control.center.x(), below, Font(9.f, true), hot ? TextBright : TextDim, 0);
        Text(c, ValueText(param, value), control.center.x(), below + 13.f, Font(10.f), hot ? Accent : TextFaint, 0);

        // The port's meter (multi-output)
        if (const int port { PortOfKnob(param) }; m_plugin.multi && port >= 0)
        {
            const SkRect track { SkRect::MakeXYWH(control.center.x() + control.radius + 6.f, control.center.y() - control.radius, 3.f, control.radius * 2.f) };
            p.setColor(0xFF08090A);
            c.drawRect(track, p);
            const float f { std::clamp((m_portPeak[port] + 60.f) / 66.f, 0.f, 1.f) };
            p.setColor(MeterColor);
            c.drawRect(SkRect::MakeLTRB(track.left(), track.bottom() - track.height() * f, track.right(), track.bottom()), p);
        }
        break;
    }
    case Control::Action:
    {
        const SkRect r { control.rect };
        p.setColor(hot ? 0x30FFFFFF : 0x14FFFFFF);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        DrawIcon(c, control.id == IdPrevPiece ? Icon::Left : Icon::Right, r.centerX(), r.centerY(), 9.f, hot ? TextBright : TextDim);
        break;
    }
    case Control::Button:
    {
        const SkRect r { control.rect };

        if (control.primary)
            c.drawRRect(SkRRect::MakeRectXY(r, 7.f, 7.f), Linear({ 0.f, r.top() }, { 0.f, r.bottom() }, hot ? 0xFFFFD877 : Accent, 0xFFC9912C));
        else
        {
            p.setColor(hot ? 0x34FFFFFF : 0x1CFFFFFF);
            c.drawRRect(SkRRect::MakeRectXY(r, 7.f, 7.f), p);
        }

        Text(c, control.name, r.centerX(), r.centerY() + 4.5f, Font(12.f, true), control.primary ? 0xFF1A1405 : TextBright, 0);
        break;
    }
    }
}

/* -------------------------------------------- Editing -------------------------------------------- */

int Canvas::controlAt(SkPoint p) const noexcept
{
    for (size_t i = 0; i < m_controls.size(); i++)
        if (m_controls[i].hit(p))
            return int(i);

    return -1;
}

void Canvas::hit(int piece, float where) noexcept
{
    int key { -1 };

    switch (piece)
    {
    case Piece::Kick: key = 36; break;
    case Piece::Snare: key = where > 0.86f ? 37 : 38; break;
    case Piece::Tom1: key = 48; break;
    case Piece::Tom2: key = 45; break;
    case Piece::Tom3: key = 43; break;
    case Piece::HiHat: key = Alt() ? 44 : Shift() ? 46 : 42; break;
    case Piece::Ride: key = where < 0.22f ? 53 : 51; break;
    case Piece::Crash1: key = 49; break;
    case Piece::Crash2: key = 57; break;
    default: return;
    }

    // The middle is the loudest (the rim and bell aren't softer)
    const bool edge { key == 37 || key == 53 };
    const double velocity { edge ? 0.85 : std::clamp(1.0 - 0.65 * double(where), 0.3, 1.0) };
    m_plugin.engine.uiHit(key, velocity);
}

void Canvas::action(int id)
{
    switch (id)
    {
    case IdDownload: kit().download(); break;
    case IdCancel: kit().cancel(); break;
    case IdPrevPiece: m_plugin.selected = (m_plugin.selected + Piece::Count - 1) % Piece::Count; break;
    case IdNextPiece: m_plugin.selected = (m_plugin.selected + 1) % Piece::Count; break;
    default: break;
    }

    redraw();
}

void Canvas::press(const Control &control, SkPoint p)
{
    if (control.kind != Control::Knob)
    {
        action(control.id);
        return;
    }

    if (DoubleClick(m_lastPress, CZTime::Ms()))
    {
        m_plugin.change(control.param, Info(control.param).def);
        redraw();
        return;
    }

    m_dragging = true;
    m_dragParam = control.param;
    m_dragFrom = p;
    m_dragNorm = Norm(control.param, get(control.param));
    m_plugin.begin(control.param);

    if (scene())
        scene()->setPointerGrab(this);
}

/* ---------------------------------------------- Input -------------------------------------------- */

void Canvas::pointerMoveEvent(const CZPointerMoveEvent &e)
{
    AKBakeable::pointerMoveEvent(e);
    arrange();
    const SkPoint p { pointer() };

    if (m_dragging)
    {
        const float d { (p.x() - m_dragFrom.x()) - (p.y() - m_dragFrom.y()) };
        m_plugin.set(m_dragParam, Value(m_dragParam, m_dragNorm + double(d) / (Shift() ? 2000.0 : 200.0)));
        redraw();
        return;
    }

    m_hover = controlAt(p);
    m_hoverPiece = m_hover < 0 && stage().contains(p.x(), p.y()) ? pieceAt(p, nullptr) : -1;

    if (!ready() && card().contains(p.x(), p.y()))
        m_hoverPiece = -1;

    redraw();
}

void Canvas::pointerButtonEvent(const CZPointerButtonEvent &e)
{
    AKBakeable::pointerButtonEvent(e);
    arrange();
    const SkPoint p { pointer() };

    if (!e.pressed)
    {
        if (e.button != BTN_LEFT || !m_dragging)
            return;

        m_plugin.end(m_dragParam);
        m_dragging = false;
        m_dragParam = -1;

        if (scene() && scene()->pointerGrab() == this)
            scene()->setPointerGrab(nullptr);

        redraw();
        return;
    }

    setKeyboardFocus(true);

    if (e.button != BTN_LEFT)
        return;

    if (const int index { controlAt(p) }; index >= 0)
    {
        press(m_controls[size_t(index)], p);
        return;
    }

    if (!ready() && card().contains(p.x(), p.y()))
        return;

    float where { 0.f };

    if (const int piece { pieceAt(p, &where) }; piece >= 0)
    {
        m_plugin.selected = piece;

        if (ready())
            hit(piece, where);

        redraw();
    }
}

void Canvas::pointerScrollEvent(const CZPointerScrollEvent &e)
{
    AKBakeable::pointerScrollEvent(e);

    if (!e.hasY || m_dragging)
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
    m_hoverPiece = -1;
    redraw();
}

void Canvas::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    AKBakeable::keyboardKeyEvent(e);

    if (!e.isPressed)
        return;

    if (e.code == KEY_LEFT)
        action(IdPrevPiece);
    else if (e.code == KEY_RIGHT)
        action(IdNextPiece);
}

}
