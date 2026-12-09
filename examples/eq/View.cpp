/*
 * AudioBox EQ: the user interface, made with Kay (one node drawn with Skia).
 *
 * [                    curves, bands, the analyzer                  | dB scales | meter ]
 * [ 20     50    100    200    500    1k    2k    5k    10k    20k |                   ]
 * [ Zero Latency ▾  Oversampling: Off ▾       Analyzer ▾  ±12 dB ▾  Ø  Auto  100%  0.0 dB ]
 *
 * Bands: double click the display to add one (a cut at the ends, a bell elsewhere), drag a band to
 * change its frequency and gain (Q for the ones without gain), the wheel for Q (slope for cuts),
 * Shift for fine steps, Alt-click to bypass, right click for its menu, Delete to remove it. The
 * selected band's controls float under it.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Plugin.h"

#include <CZ/AK/AKApp.h>
#include <CZ/AK/AKScene.h>
#include <CZ/AK/Events/AKBakeEvent.h>
#include <CZ/AK/Nodes/AKBakeable.h>
#include <CZ/Core/CZCore.h>
#include <CZ/Core/CZKeymap.h>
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
#include <CZ/skia/core/SkFont.h>
#include <CZ/skia/core/SkFontMgr.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkPathBuilder.h>
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/core/SkTypeface.h>
#include <CZ/skia/effects/SkGradientShader.h>
#include <pffft/pffft.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

using namespace CZ;

namespace EQ
{

namespace
{

constexpr double Pi { 3.14159265358979323846 };

/* Colors */
constexpr SkColor Top { 0xFF1C1F25 }, Bottom { 0xFF101115 };
constexpr SkColor GridMinor { 0x0FFFFFFF }, GridMajor { 0x22FFFFFF }, ZeroLine { 0x40FFFFFF };
constexpr SkColor Total { 0xFF5CE1E6 };
constexpr SkColor TextBright { 0xFFE4E6EA }, TextDim { 0xFF8A8F98 }, TextFaint { 0xFF5A5F68 };
constexpr SkColor Panel { 0xF023262C }, PanelBorder { 0x1EFFFFFF }, Button { 0xFF2F333A }, ButtonHover { 0xFF3A3F47 };
constexpr SkColor BarColor { 0xFF17191D };
constexpr SkColor BandColors[] { 0xFFFF6B6B, 0xFFFFA94D, 0xFFFFD43B, 0xFF94D82D, 0xFF38D9A9, 0xFF4DABF7,
                                 0xFF748FFC, 0xFF9775FA, 0xFFDA77F2, 0xFFF783AC, 0xFF66D9E8, 0xFFC0EB75 };

constexpr float BarHeight { 30.f }, FreqStrip { 20.f }, RightMargin { 62.f };
constexpr double DisplayRanges[] { 3.0, 6.0, 12.0, 30.0 };
constexpr double AnalyzerRanges[] { 60.0, 90.0, 120.0 };
constexpr int AnalyzerSizes[] { 1024, 2048, 4096, 8192 };
constexpr double AnalyzerSpeeds[] { 12.0, 30.0, 80.0 }; // dB/s
constexpr double Tilts[] { 0.0, 3.0, 4.5, 6.0 };

SkColor BandColor(int band) noexcept { return BandColors[band % int(std::size(BandColors))]; }
SkColor Alpha(SkColor c, float a) noexcept { return SkColorSetA(c, U8CPU(std::clamp(a, 0.f, 1.f) * 255.f)); }

SkFont Font(float size, bool bold = false)
{
    static sk_sp<SkTypeface> regular, semibold;
    sk_sp<SkTypeface> &face { bold ? semibold : regular };

    if (!face)
    {
        const SkFontStyle style { bold ? 600 : 400, SkFontStyle::kNormal_Width, SkFontStyle::kUpright_Slant };
        auto mgr { AKApp::Get()->fontManager() };
        face = mgr->matchFamilyStyle("Inter", style);

        if (!face)
            face = mgr->matchFamilyStyle(nullptr, style);
    }

    SkFont font { face, size };
    font.setSubpixel(true);
    font.setEdging(SkFont::Edging::kAntiAlias);
    return font;
}

float TextWidth(const std::string &text, const SkFont &font)
{
    return font.measureText(text.data(), text.size(), SkTextEncoding::kUTF8);
}

void Text(SkCanvas &c, const std::string &text, float x, float y, const SkFont &font, SkColor color, int align = -1)
{
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(color);

    if (align >= 0)
        x -= TextWidth(text, font) * (align == 0 ? 0.5f : 1.f);

    c.drawSimpleText(text.data(), text.size(), SkTextEncoding::kUTF8, x, y, font, p);
}

/// Small stroked icons (the fonts may lack the glyphs): a chevron pointing down, left or right, a check, a cross.
enum class Icon { Down, Left, Right, Check, Cross };

void DrawIcon(SkCanvas &c, Icon icon, float cx, float cy, float s, SkColor color)
{
    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1.5f);
    p.setStrokeCap(SkPaint::kRound_Cap);
    p.setStrokeJoin(SkPaint::kRound_Join);
    p.setColor(color);
    SkPathBuilder b;

    switch (icon)
    {
    case Icon::Down: b.moveTo(cx - s, cy - s * 0.5f); b.lineTo(cx, cy + s * 0.5f); b.lineTo(cx + s, cy - s * 0.5f); break;
    case Icon::Left: b.moveTo(cx + s * 0.5f, cy - s); b.lineTo(cx - s * 0.5f, cy); b.lineTo(cx + s * 0.5f, cy + s); break;
    case Icon::Right: b.moveTo(cx - s * 0.5f, cy - s); b.lineTo(cx + s * 0.5f, cy); b.lineTo(cx - s * 0.5f, cy + s); break;
    case Icon::Check: b.moveTo(cx - s, cy); b.lineTo(cx - s * 0.3f, cy + s * 0.7f); b.lineTo(cx + s, cy - s * 0.7f); break;
    case Icon::Cross: b.moveTo(cx - s, cy - s); b.lineTo(cx + s, cy + s); b.moveTo(cx + s, cy - s); b.lineTo(cx - s, cy + s); break;
    }

    c.drawPath(b.detach(), p);
}

std::string FreqLabel(double hz)
{
    char t[32];

    if (hz >= 1000.0)
        std::snprintf(t, sizeof(t), hz >= 10000.0 ? "%.1f kHz" : "%.2f kHz", hz / 1000.0);
    else
        std::snprintf(t, sizeof(t), "%.0f Hz", hz);

    return t;
}

std::string Format(const char *format, double value)
{
    char t[48];
    std::snprintf(t, sizeof(t), format, value);
    return t;
}

bool Held(UInt32 a, UInt32 b) noexcept
{
    auto keymap { CZCore::Get()->keymap() };
    return keymap && (keymap->pressedKeys().contains(a) || keymap->pressedKeys().contains(b));
}

bool Shift() noexcept { return Held(KEY_LEFTSHIFT, KEY_RIGHTSHIFT); }
bool Alt() noexcept { return Held(KEY_LEFTALT, KEY_RIGHTALT); }
bool Ctrl() noexcept { return Held(KEY_LEFTCTRL, KEY_RIGHTCTRL); }

/// A pop-up list drawn over everything (shapes, slopes, modes...).
struct Menu
{
    struct Item
    {
        std::string label;
        bool checked { false }, header { false }, separator { false }, enabled { true };
        int id { -1 };
    };

    std::vector<Item> items;
    std::vector<SkRect> rects; // Where each item is (a separator that starts a column is empty)
    std::function<void(int)> pick;
    SkRect rect {};
    int hover { -1 };
    bool open { false };

    static constexpr float Row { 22.f }, Gap { 9.f }, Pad { 5.f };

    int at(SkPoint p) const noexcept
    {
        if (!rect.contains(p.x(), p.y()))
            return -1;

        for (size_t i = 0; i < items.size(); i++)
            if (rects[i].contains(p.x(), p.y()))
                return items[i].separator || items[i].header || !items[i].enabled ? -1 : int(i);

        return -1;
    }
};

}

/* --------------------------------------------- Canvas -------------------------------------------- */

class Canvas final : public AKBakeable, public View
{
public:
    enum Changes { CHRedraw = AKBakeable::CHLast, CHLast };

    Canvas(Plugin &plugin, AKNode *parent) noexcept;
    ~Canvas() override;

    void refresh() noexcept override
    {
        m_generation = 0;
        redraw();
    }

protected:
    void bakeEvent(const AKBakeEvent &e) override;
    void pointerMoveEvent(const CZPointerMoveEvent &e) override;
    void pointerButtonEvent(const CZPointerButtonEvent &e) override;
    void pointerScrollEvent(const CZPointerScrollEvent &e) override;
    void pointerLeaveEvent(const CZPointerLeaveEvent &e) override;
    void keyboardKeyEvent(const CZKeyboardKeyEvent &e) override;

private:
    enum class Drag { None, Node, Knob, Output, Scale };
    enum Knob { KnobFreq, KnobGain, KnobQ };

    void redraw() noexcept { addChange(CHRedraw); }
    SkPoint pointer() const noexcept;
    void tick() noexcept;
    void analyze() noexcept;
    void updateCurves() noexcept;

    /* Geometry */
    SkRect plot() const noexcept;
    float x(double freq) const noexcept;
    double freqAt(float x) const noexcept;
    float y(double db) const noexcept;
    double dbAt(float y) const noexcept;
    double range() const noexcept { return DisplayRanges[std::clamp(m_plugin.view.display, 0, 3)]; }
    SkPoint node(int band) const noexcept;
    SkRect panel() const noexcept;
    void layoutBar() noexcept;

    /* Drawing */
    void draw(SkCanvas &c, float w, float h);
    void drawGrid(SkCanvas &c);
    void drawAnalyzer(SkCanvas &c);
    void drawCurves(SkCanvas &c);
    void drawNodes(SkCanvas &c);
    void drawPanel(SkCanvas &c);
    void drawBar(SkCanvas &c);
    void drawMenu(SkCanvas &c);
    void drawKnob(SkCanvas &c, SkPoint center, float radius, double value, bool bipolar, SkColor color, bool enabled, bool hot);

    /* Editing */
    Band band(int index) const noexcept { return m_plugin.params.band(index); }
    double param(int band, int k) const noexcept { return m_plugin.params.get(Param::Of(band, k)); }
    int nodeAt(SkPoint p) const noexcept;
    int create(double freq, double gain) noexcept;
    void remove(int band) noexcept;
    void select(int band) noexcept;
    void openMenu(std::vector<Menu::Item> items, SkPoint anchor, bool above, std::function<void(int)> pick);
    void shapeMenu(int band, SkPoint anchor, bool above);
    void slopeMenu(int band, SkPoint anchor, bool above);
    void placementMenu(int band, SkPoint anchor, bool above);
    void bandMenu(int band, SkPoint anchor);
    void analyzerMenu(SkPoint anchor);
    void setShape(int band, Shape shape) noexcept;
    bool panelPress(SkPoint p);
    bool barPress(SkPoint p);
    void knobDrag(int knob, float dy, bool fine) noexcept;
    int knobAt(SkPoint p) const noexcept;

    Plugin &m_plugin;
    CZTimer m_timer;
    uint32_t m_generation { 0 };
    float m_w { 0.f }, m_h { 0.f };

    /* Curves, per column */
    static constexpr float Step { 2.f };
    std::vector<float> m_bandDb[MaxBands], m_totalDb[2];
    bool m_lanesDiffer { false };

    /* Analyzer */
    PFFFT_Setup *m_fft { nullptr };
    int m_fftSize { 0 };
    float *m_fftIn { nullptr }, *m_fftOut { nullptr }, *m_fftWork { nullptr };
    std::vector<float> m_window, m_pre, m_post;
    uint32_t m_lastWritten { 0 };
    UInt64 m_lastTick { 0 };
    float m_meter[2] { -100.f, -100.f };

    /* Interaction */
    int m_selected { -1 }, m_hover { -1 }, m_hoverKnob { -1 }, m_hoverBar { -1 };
    Drag m_drag { Drag::None };
    int m_dragKnob { -1 };
    SkPoint m_dragFrom {};
    double m_dragFreq { 0.0 }, m_dragGain { 0.0 }, m_dragQ { 0.0 }, m_dragValue { 0.0 };
    UInt64 m_lastPress { 0 };
    SkPoint m_lastPressAt {};
    Menu m_menu;

    struct BarItem { SkRect rect; int id; };
    enum BarId { BarMode, BarResolution, BarOversampling, BarAnalyzer, BarRange, BarInvert, BarAuto, BarScale, BarOutput };
    std::vector<BarItem> m_bar;
    float m_barLeftEnd { 0.f }, m_barRightStart { 0.f };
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
    layout().setMinHeight(200.f);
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

/* -------------------------------------------- Geometry ------------------------------------------- */

SkRect Canvas::plot() const noexcept
{
    return SkRect::MakeLTRB(0.f, 0.f, std::max(m_w - RightMargin, 100.f), std::max(m_h - BarHeight - FreqStrip, 60.f));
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

float Canvas::y(double db) const noexcept
{
    const SkRect r { plot() };
    return r.centerY() - float(db / (range() * 1.15)) * r.height() * 0.5f;
}

double Canvas::dbAt(float py) const noexcept
{
    const SkRect r { plot() };
    return double((r.centerY() - py) / (r.height() * 0.5f)) * range() * 1.15;
}

SkPoint Canvas::node(int index) const noexcept
{
    const Band b { band(index) };
    const double gain { HasGain(b.shape) ? b.gain * m_plugin.params.get(Param::GainScale) : 0.0 };
    const SkRect r { plot() };
    return { x(b.freq), std::clamp(y(gain), r.top() + 6.f, r.bottom() - 6.f) };
}

SkRect Canvas::panel() const noexcept
{
    const SkRect r { plot() };
    constexpr float W { 470.f }, H { 96.f };
    const float left { std::clamp(node(m_selected).x() - W * 0.5f, 8.f, std::max(8.f, r.right() - W - 8.f)) };
    return SkRect::MakeXYWH(left, r.bottom() - H - 10.f, W, H);
}

/* --------------------------------------------- Ticks --------------------------------------------- */

void Canvas::tick() noexcept
{
    const uint32_t generation { m_plugin.params.generation() };

    if (generation != m_generation)
    {
        m_generation = generation;
        updateCurves();
        redraw();
    }

    analyze();
    redraw();
}

void Canvas::updateCurves() noexcept
{
    const SkRect r { plot() };
    const int columns { int(r.width() / Step) + 2 };
    const Settings s { m_plugin.params.settings() };
    const double rate { m_plugin.engine.sampleRate() };
    const bool digital { s.mode == Mode::ZeroLatency };
    const double designRate { rate * (1 << (digital ? s.oversampling : 0)) };
    m_lanesDiffer = false;

    for (auto &lane : m_totalDb)
        lane.assign(size_t(columns), 0.f);

    for (int b = 0; b < MaxBands; b++)
    {
        std::vector<float> &curve { m_bandDb[b] };
        const Band &band { s.bands[b] };

        if (!band.active())
        {
            curve.clear();
            continue;
        }

        curve.assign(size_t(columns), 0.f);
        Biquad bq[MaxBiquads];
        const int count { digital ? Biquads(band, s.gainScale, designRate, bq) : 0 };
        const bool brickwall { s.mode == Mode::LinearPhase };

        for (int i = 0; i < columns; i++)
        {
            const double f { freqAt(r.left() + float(i) * Step) };
            double mag;

            if (digital && f < designRate * 0.5)
            {
                Complex h { 1.0 };
                for (int k = 0; k < count; k++)
                    h *= bq[k].response(2.0 * Pi * f / designRate);
                mag = std::abs(h);
            }
            else
                mag = std::abs(AnalogResponse(band, s.gainScale, f, brickwall));

            curve[size_t(i)] = float(20.0 * std::log10(std::max(mag, 1e-9)));
        }

        for (int lane = 0; lane < 2; lane++)
            if (band.lane(lane))
                for (int i = 0; i < columns; i++)
                    m_totalDb[lane][size_t(i)] += curve[size_t(i)];

        m_lanesDiffer |= band.placement != Placement::Stereo;
    }
}

void Canvas::analyze() noexcept
{
    const ViewSettings &v { m_plugin.view };
    const Engine &engine { m_plugin.engine };
    const UInt64 now { CZTime::Ms() };
    const double dt { m_lastTick ? std::min(double(now - m_lastTick) / 1000.0, 0.2) : 0.033 };
    m_lastTick = now;

    // The meter
    for (int ch = 0; ch < 2; ch++)
    {
        const float peak { m_plugin.engine.peak[ch].exchange(0.f) };
        const float db { peak > 0.f ? 20.f * std::log10(peak) : -100.f };
        m_meter[ch] = std::max(db, m_meter[ch] - float(dt * 30.0));
    }

    const SkRect r { plot() };
    const int columns { int(r.width() / Step) + 2 };

    if (int(m_pre.size()) != columns)
    {
        m_pre.assign(size_t(columns), -200.f);
        m_post.assign(size_t(columns), -200.f);
    }

    const double fall { AnalyzerSpeeds[std::clamp(v.speed, 0, 2)] * dt };

    if (v.analyzer == 0)
        return;

    const double rate { engine.sampleRate() };
    const int size { AnalyzerSizes[std::clamp(v.resolution, 0, 3)] * (rate > 60000.0 ? 2 : 1) };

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
    const double tilt { Tilts[std::clamp(v.tilt, 0, 3)] };
    const double binHz { rate / size };
    std::vector<float> levels(static_cast<size_t>(columns));

    auto spectrum = [&](const float *ring, std::vector<float> &shown) {
        if (fresh)
        {
            for (int i = 0; i < size; i++)
                m_fftIn[i] = ring[(written - uint32_t(size) + uint32_t(i)) & (Engine::AnalyzerSize - 1)] * m_window[size_t(i)];

            pffft_transform_ordered(m_fft, m_fftIn, m_fftOut, m_fftWork, PFFFT_FORWARD);

            // dB of a full scale sine: |X| = A·N/4 with a Hann window
            const float scale { 4.f / float(size) };
            auto level = [&](int k) {
                const float re { k == 0 ? m_fftOut[0] : m_fftOut[2 * k] }, im { k == 0 ? 0.f : m_fftOut[2 * k + 1] };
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
                    // Fewer bins than columns (low frequencies): between the two nearest
                    const double at { std::clamp(freqAt(px) / binHz, 1.0, double(size / 2 - 2)) };
                    const int k { int(at) };
                    const float t { float(at - k) };
                    power = level(k) * (1.f - t) + level(k + 1) * t;
                }

                levels[size_t(i)] = 10.f * std::log10(std::max(power, 1e-20f)) + float(tilt * std::log2(freqAt(px) / 1000.0));
            }
        }

        for (int i = 0; i < columns; i++)
        {
            const float target { fresh ? levels[size_t(i)] : -200.f };
            float &value { shown[size_t(i)] };
            value = target > value ? target : std::max(target, value - float(fall));
        }
    };

    if (v.analyzer & 1)
        spectrum(engine.preRing, m_pre);

    if (v.analyzer & 2)
        spectrum(engine.postRing, m_post);
}

/* --------------------------------------------- Drawing ------------------------------------------- */

void Canvas::bakeEvent(const AKBakeEvent &e)
{
    if (e.damage.isEmpty() && !e.changes.test(CHRedraw))
        return;

    const SkIRect full { SkIRect::MakeSize(worldRect().size()) };

    if (full.isEmpty())
        return;

    if (float(full.width()) != m_w || float(full.height()) != m_h)
    {
        m_w = float(full.width());
        m_h = float(full.height());
        updateCurves();
    }

    auto pass { e.surface->beginPass() };
    SkCanvas *c { pass->getCanvas() };
    c->save();
    c->clipIRect(full);
    draw(*c, m_w, m_h);
    c->restore();
    e.damage.op(full, SkRegion::kUnion_Op);
}

void Canvas::draw(SkCanvas &c, float w, float h)
{
    SkPaint bg;
    const SkPoint pts[2] { { 0.f, 0.f }, { 0.f, h } };
    const SkColor colors[2] { Top, Bottom };
    bg.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
    c.drawRect(SkRect::MakeWH(w, h), bg);

    layoutBar();
    drawGrid(c);
    drawAnalyzer(c);
    drawCurves(c);
    drawNodes(c);

    if (m_selected >= 0 && band(m_selected).used)
        drawPanel(c);

    drawBar(c);
    drawMenu(c);
}

void Canvas::drawGrid(SkCanvas &c)
{
    const SkRect r { plot() };
    SkPaint line;
    line.setStrokeWidth(1.f);
    const SkFont small { Font(10.5f) };

    // Frequencies: 1, 2... 9 of every decade, the 10s brighter, labels at 20, 50, 100...
    for (double decade = 10.0; decade <= 10000.0; decade *= 10.0)
        for (int i = 1; i < 10; i++)
        {
            const double f { decade * i };

            if (f < MinFreq || f > MaxFreq)
                continue;

            const float px { std::round(x(f)) + 0.5f };
            line.setColor(i == 1 ? GridMajor : GridMinor);
            c.drawLine(px, r.top(), px, r.bottom(), line);

            if ((i == 1 || i == 2 || i == 5) && px > r.left() + 12.f && px < r.right() - 12.f)
            {
                const std::string label { f >= 1000.0 ? Format("%gk", f / 1000.0) : Format("%g", f) };
                Text(c, label, px, r.bottom() + 14.f, small, TextDim, 0);
            }
        }

    // Gains: steps that suit the range, 0 brighter, labels on the right
    const double ranges { range() };
    const double step { ranges <= 3.0 ? 1.0 : ranges <= 6.0 ? 2.0 : ranges <= 12.0 ? 3.0 : 10.0 };

    for (double db = -ranges; db <= ranges + 1e-6; db += step)
    {
        const float py { std::round(y(db)) + 0.5f };
        line.setColor(std::abs(db) < 1e-6 ? ZeroLine : GridMinor);
        c.drawLine(r.left(), py, r.right(), py, line);
        Text(c, std::abs(db) < 1e-6 ? "0" : Format("%+g", db), r.right() + 26.f, py + 4.f, small, Alpha(Total, 0.75f), 1);
    }

    // The analyzer's scale, fainter
    if (m_plugin.view.analyzer)
    {
        const double arange { AnalyzerRanges[std::clamp(m_plugin.view.range, 0, 2)] };

        for (double db = -10.0; db > -arange; db -= arange > 60.0 ? 20.0 : 10.0)
        {
            const float py { r.top() + float(-db / arange) * r.height() };
            Text(c, Format("%g", db), m_w - 14.f, py + 4.f, Font(9.5f), TextFaint, 1);
        }
    }

    // The output meter, at the far right
    const float meterTop { r.top() + 4.f }, meterBottom { r.bottom() };
    SkPaint meter;

    for (int ch = 0; ch < 2; ch++)
    {
        const SkRect track { SkRect::MakeLTRB(m_w - 10.f + float(ch) * 4.f, meterTop, m_w - 7.f + float(ch) * 4.f, meterBottom) };
        meter.setColor(0xFF22252A);
        c.drawRect(track, meter);
        const float t { std::clamp((m_meter[ch] + 60.f) / 66.f, 0.f, 1.f) };

        if (t <= 0.f)
            continue;

        SkRect fill { track };
        fill.fTop = track.bottom() - track.height() * t;
        meter.setColor(m_meter[ch] > 0.f ? 0xFFFF5252 : m_meter[ch] > -6.f ? 0xFFFFC23D : 0xFF4CD964);
        c.drawRect(fill, meter);
    }
}

void Canvas::drawAnalyzer(SkCanvas &c)
{
    const ViewSettings &v { m_plugin.view };

    if (!v.analyzer || m_pre.empty())
        return;

    const SkRect r { plot() };
    const double arange { AnalyzerRanges[std::clamp(v.range, 0, 2)] };

    auto path = [&](const std::vector<float> &levels) {
        SkPathBuilder p;
        p.moveTo(r.left(), r.bottom());

        for (size_t i = 0; i < levels.size(); i++)
        {
            const float px { r.left() + float(i) * Step };
            const float py { std::clamp(r.top() + float(-levels[i] / arange) * r.height(), r.top(), r.bottom()) };
            p.lineTo(px, py);
        }

        p.lineTo(r.left() + float(levels.size() - 1) * Step, r.bottom());
        p.close();
        return p.detach();
    };

    SkPaint fill;
    fill.setAntiAlias(true);

    if (v.analyzer & 1)
    {
        fill.setColor(0x2A6E7C96);
        c.drawPath(path(m_pre), fill);
    }

    if (v.analyzer & 2)
    {
        const SkPoint pts[2] { { 0.f, r.top() }, { 0.f, r.bottom() } };
        const SkColor colors[2] { 0x50A8B4C8, 0x10A8B4C8 };
        fill.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
        const SkPath p { path(m_post) };
        c.drawPath(p, fill);
        SkPaint outline;
        outline.setAntiAlias(true);
        outline.setStyle(SkPaint::kStroke_Style);
        outline.setStrokeWidth(1.f);
        outline.setColor(0x70C8D2E0);
        c.drawPath(p, outline);
    }
}

void Canvas::drawCurves(SkCanvas &c)
{
    const SkRect r { plot() };
    c.save();
    c.clipRect(r);

    auto curvePath = [&](const std::vector<float> &db) {
        SkPathBuilder p;

        for (size_t i = 0; i < db.size(); i++)
        {
            const float px { r.left() + float(i) * Step };
            const float py { std::clamp(y(double(db[i])), r.top() - 4.f, r.bottom() + 4.f) };

            if (i == 0)
                p.moveTo(px, py);
            else
                p.lineTo(px, py);
        }

        return p;
    };

    SkPaint stroke;
    stroke.setAntiAlias(true);
    stroke.setStyle(SkPaint::kStroke_Style);

    // Every band faintly; the selected and hovered ones filled down to 0 dB
    for (int b = 0; b < MaxBands; b++)
    {
        if (m_bandDb[b].empty())
            continue;

        const bool focus { b == m_selected || b == m_hover };
        SkPathBuilder p { curvePath(m_bandDb[b]) };

        if (focus)
        {
            SkPathBuilder area { p };
            area.lineTo(r.left() + float(m_bandDb[b].size() - 1) * Step, y(0.0));
            area.lineTo(r.left(), y(0.0));
            area.close();
            SkPaint fill;
            fill.setAntiAlias(true);
            fill.setColor(Alpha(BandColor(b), b == m_selected ? 0.28f : 0.18f));
            c.drawPath(area.detach(), fill);
        }

        stroke.setStrokeWidth(focus ? 1.6f : 1.f);
        stroke.setColor(Alpha(BandColor(b), focus ? 0.95f : 0.45f));
        c.drawPath(p.detach(), stroke);
    }

    // The whole curve (the second channel's, dimmer, when bands don't treat both alike)
    if (m_lanesDiffer && !m_totalDb[1].empty())
    {
        stroke.setStrokeWidth(1.6f);
        stroke.setColor(Alpha(Total, 0.45f));
        c.drawPath(curvePath(m_totalDb[1]).detach(), stroke);
    }

    if (!m_totalDb[0].empty())
    {
        stroke.setStrokeWidth(5.f);
        stroke.setColor(Alpha(Total, 0.12f));
        const SkPath total { curvePath(m_totalDb[0]).detach() };
        c.drawPath(total, stroke);
        stroke.setStrokeWidth(2.2f);
        stroke.setColor(Total);
        c.drawPath(total, stroke);
    }

    c.restore();
}

void Canvas::drawNodes(SkCanvas &c)
{
    SkPaint p;
    p.setAntiAlias(true);

    for (int b = 0; b < MaxBands; b++)
    {
        const Band bd { band(b) };

        if (!bd.used)
            continue;

        const SkPoint at { node(b) };
        const bool selected { b == m_selected }, hover { b == m_hover };
        const float radius { hover || selected ? 7.f : 6.f };
        const SkColor color { bd.enabled ? BandColor(b) : 0xFF6A6F78 };

        p.setStyle(SkPaint::kFill_Style);
        p.setColor(0x60000000);
        c.drawCircle(at.x(), at.y() + 1.f, radius + 1.f, p);
        p.setColor(bd.enabled ? color : 0xFF2A2D33);
        c.drawCircle(at, radius, p);

        if (!bd.enabled || selected)
        {
            p.setStyle(SkPaint::kStroke_Style);
            p.setStrokeWidth(selected ? 2.f : 1.5f);
            p.setColor(selected ? SK_ColorWHITE : color);
            c.drawCircle(at, radius, p);
        }

        // Its parameters beside it while hovered or dragged
        if (hover || (selected && m_drag == Drag::Node))
        {
            std::string text { FreqLabel(bd.freq) };

            if (HasGain(bd.shape))
                text += Format("   %+.1f dB", bd.gain);

            text += Format("   Q %.2f", bd.q);
            const SkFont font { Font(11.f, true) };
            const float tw { TextWidth(text, font) };
            const SkRect r { plot() };
            const float left { std::clamp(at.x() - tw * 0.5f - 8.f, r.left() + 4.f, r.right() - tw - 20.f) };
            const float top { at.y() - 34.f < r.top() + 2.f ? at.y() + 14.f : at.y() - 34.f };
            const SkRect box { SkRect::MakeXYWH(left, top, tw + 16.f, 20.f) };
            SkPaint bg;
            bg.setAntiAlias(true);
            bg.setColor(0xE0191B20);
            c.drawRRect(SkRRect::MakeRectXY(box, 5.f, 5.f), bg);
            Text(c, text, box.left() + 8.f, box.top() + 14.f, font, TextBright);
        }
    }
}

void Canvas::drawKnob(SkCanvas &c, SkPoint center, float radius, double value, bool bipolar, SkColor color, bool enabled, bool hot)
{
    SkPaint p;
    p.setAntiAlias(true);

    // The body, lit from above
    const SkPoint pts[2] { { 0.f, center.y() - radius }, { 0.f, center.y() + radius } };
    const SkColor body[2] { hot ? 0xFF4A4F58 : 0xFF3E424A, 0xFF24272C };
    p.setShader(SkGradientShader::MakeLinear(pts, body, nullptr, 2, SkTileMode::kClamp));
    c.drawCircle(center, radius - 4.f, p);
    p.setShader(nullptr);

    // The ring: 270°, filled from the start (or from the middle when bipolar)
    const SkRect arc { SkRect::MakeLTRB(center.x() - radius, center.y() - radius, center.x() + radius, center.y() + radius) };
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeCap(SkPaint::kRound_Cap);
    p.setStrokeWidth(3.f);
    p.setColor(0xFF2A2D33);
    c.drawArc(arc, 135.f, 270.f, false, p);

    if (enabled)
    {
        const float from { bipolar ? 0.5f : 0.f }, t { float(std::clamp(value, 0.0, 1.0)) };
        p.setColor(color);
        const float a { std::min(from, t) }, b { std::max(from, t) };

        if (b - a > 0.002f)
            c.drawArc(arc, 135.f + 270.f * a, 270.f * (b - a), false, p);

        const float angle { SkDegreesToRadians(135.f + 270.f * t) };
        const SkVector dir { std::cos(angle), std::sin(angle) };
        p.setColor(SK_ColorWHITE);
        p.setStrokeWidth(2.f);
        c.drawLine(center + dir * (radius * 0.25f), center + dir * (radius - 7.f), p);
    }
}

void Canvas::drawPanel(SkCanvas &c)
{
    const SkRect pr { panel() };
    const Band b { band(m_selected) };
    const SkColor color { BandColor(m_selected) };

    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(0x70000000);
    c.drawRRect(SkRRect::MakeRectXY(pr.makeOffset(0.f, 3.f), 12.f, 12.f), p);
    p.setColor(Panel);
    c.drawRRect(SkRRect::MakeRectXY(pr, 12.f, 12.f), p);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1.f);
    p.setColor(PanelBorder);
    c.drawRRect(SkRRect::MakeRectXY(pr, 12.f, 12.f), p);
    p.setStyle(SkPaint::kFill_Style);

    const float L { pr.left() }, T { pr.top() };
    const SkFont font { Font(11.5f) }, small { Font(9.5f, true) };

    // Bypass: a power symbol, lit in the band's color while it's on
    {
        const SkPoint at { L + 18.f, T + 17.f };
        SkPaint icon;
        icon.setAntiAlias(true);
        icon.setStyle(SkPaint::kStroke_Style);
        icon.setStrokeWidth(1.6f);
        icon.setStrokeCap(SkPaint::kRound_Cap);
        icon.setColor(b.enabled ? color : 0xFFFF5252);
        c.drawArc(SkRect::MakeLTRB(at.x() - 6.f, at.y() - 6.f, at.x() + 6.f, at.y() + 6.f), -60.f, 300.f, false, icon);
        c.drawLine(at.x(), at.y() - 8.f, at.x(), at.y() - 1.f, icon);
    }

    auto button = [&](SkRect rect, const std::string &label, bool enabled) {
        SkPaint bg;
        bg.setAntiAlias(true);
        bg.setColor(rect.contains(pointer().x(), pointer().y()) && enabled ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(rect, 6.f, 6.f), bg);
        Text(c, label, rect.left() + 9.f, rect.centerY() + 4.f, font, enabled ? TextBright : TextFaint);

        if (enabled)
            DrawIcon(c, Icon::Down, rect.right() - 12.f, rect.centerY(), 3.f, TextDim);
    };

    const int slope { b.slope };
    button(SkRect::MakeXYWH(L + 10.f, T + 34.f, 118.f, 24.f), ShapeName(b.shape), true);
    button(SkRect::MakeXYWH(L + 10.f, T + 63.f, 118.f, 24.f),
           HasSlope(b.shape) ? (Slopes[slope] ? Format("%.0f dB/oct", Slopes[slope]) : std::string("Brickwall")) : std::string("12 dB/oct"),
           HasSlope(b.shape));
    button(SkRect::MakeXYWH(L + 350.f, T + 48.f, 108.f, 24.f), PlacementName(b.placement), true);

    // The knobs, their value in place of their name while hovered or turned
    const double scale { m_plugin.params.get(Param::GainScale) };
    struct K { SkPoint at; float radius; double value; bool bipolar, enabled; const char *name; std::string text; };
    const K knobs[3] {
        { { L + 176.f, T + 42.f }, 21.f, NormFromFreq(b.freq), false, true, "FREQ", FreqLabel(b.freq) },
        { { L + 244.f, T + 40.f }, 27.f, (b.gain / MaxGain + 1.0) * 0.5, true, HasGain(b.shape), "GAIN", Format("%+.2f dB", b.gain * scale) },
        { { L + 312.f, T + 42.f }, 21.f, NormFromQ(b.q), false, b.shape != Shape::FlatTilt && !(HasSlope(b.shape) && Slopes[slope] == 6), "Q", Format("%.2f", b.q) },
    };

    for (int i = 0; i < 3; i++)
    {
        const K &k { knobs[i] };
        const bool hot { m_hoverKnob == i || (m_drag == Drag::Knob && m_dragKnob == i) };
        drawKnob(c, k.at, k.radius, k.value, k.bipolar, color, k.enabled, hot);
        Text(c, hot && k.enabled ? k.text : k.name, k.at.x(), T + 88.f, hot ? font : small, k.enabled ? (hot ? TextBright : TextDim) : TextFaint, 0);
    }

    // Previous / number / next, and delete
    DrawIcon(c, Icon::Left, L + 368.f, T + 17.f, 4.f, TextDim);
    Text(c, std::to_string(m_selected + 1), L + 392.f, T + 21.f, Font(11.5f, true), color, 0);
    DrawIcon(c, Icon::Right, L + 416.f, T + 17.f, 4.f, TextDim);
    DrawIcon(c, Icon::Cross, L + 452.f, T + 17.f, 4.f, TextDim);
}

void Canvas::layoutBar() noexcept
{
    m_bar.clear();
    const Settings s { m_plugin.params.settings() };
    const SkFont font { Font(11.5f) };
    const float top { m_h - BarHeight + 4.f }, height { BarHeight - 8.f };
    static const char *const analyzers[] { "Off", "Pre", "Post", "Pre + Post" };

    // Buttons that open a menu are wider: they show a chevron
    auto width = [&](const std::string &text, bool menu) { return TextWidth(text, font) + (menu ? 32.f : 20.f); };

    // From the left: the processing and its options
    float left { 8.f };

    auto leftItem = [&](int id, const std::string &text) {
        const float w { width(text, true) };
        m_bar.push_back({ SkRect::MakeXYWH(left, top, w, height), id });
        left += w + 4.f;
    };

    leftItem(BarMode, ModeName(s.mode));

    if (s.mode == Mode::LinearPhase)
        leftItem(BarResolution, std::string("Resolution: ") + ResolutionName(s.resolution));

    if (s.mode == Mode::ZeroLatency)
        leftItem(BarOversampling, std::string("Oversampling: ") + OversamplingName(s.oversampling));

    m_barLeftEnd = left;

    // From the right: output, gain scale, auto gain, polarity, display range, analyzer
    const std::tuple<int, std::string, bool> right[] {
        { BarOutput, Format("Out %+.1f dB", s.outputDb), false },
        { BarScale, Format("Scale %.0f%%", s.gainScale * 100.0), false },
        { BarAuto, "Auto Gain", false },
        { BarInvert, "Ø", false },
        { BarRange, Format("±%g dB", range()), true },
        { BarAnalyzer, std::string("Analyzer: ") + analyzers[std::clamp(m_plugin.view.analyzer, 0, 3)], true },
    };

    float edge { m_w - 8.f };

    for (const auto &[id, text, menu] : right)
    {
        const float w { width(text, menu) };
        edge -= w;
        m_bar.push_back({ SkRect::MakeXYWH(edge, top, w, height), id });
        edge -= 4.f;
    }

    m_barRightStart = edge;
}

void Canvas::drawBar(SkCanvas &c)
{
    SkPaint p;
    p.setColor(BarColor);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, m_h - BarHeight, m_w, m_h - BarHeight + 1.f), p);

    const Settings s { m_plugin.params.settings() };
    const SkFont font { Font(11.5f) };
    static const char *const analyzers[] { "Off", "Pre", "Post", "Pre + Post" };

    for (size_t i = 0; i < m_bar.size(); i++)
    {
        const BarItem &item { m_bar[i] };
        std::string text;
        bool on { false }, menu { false };

        switch (item.id)
        {
        case BarMode: text = ModeName(s.mode); menu = true; break;
        case BarResolution: text = std::string("Resolution: ") + ResolutionName(s.resolution); menu = true; break;
        case BarOversampling: text = std::string("Oversampling: ") + OversamplingName(s.oversampling); menu = true; break;
        case BarAnalyzer: text = std::string("Analyzer: ") + analyzers[std::clamp(m_plugin.view.analyzer, 0, 3)]; menu = true; break;
        case BarRange: text = Format("±%g dB", range()); menu = true; break;
        case BarInvert: text = "Ø"; on = s.invert; break;
        case BarAuto: text = "Auto Gain"; on = s.autoGain; break;
        case BarScale: text = Format("Scale %.0f%%", s.gainScale * 100.0); break;
        case BarOutput: text = Format("Out %+.1f dB", s.outputDb); break;
        }

        SkPaint bg;
        bg.setAntiAlias(true);
        bg.setColor(on ? Alpha(Total, 0.25f) : m_hoverBar == int(i) ? ButtonHover : 0x00000000);
        c.drawRRect(SkRRect::MakeRectXY(item.rect, 5.f, 5.f), bg);
        Text(c, text, item.rect.centerX() - (menu ? 6.f : 0.f), item.rect.centerY() + 4.f, font, on ? Total : TextBright, 0);

        if (menu)
            DrawIcon(c, Icon::Down, item.rect.right() - 12.f, item.rect.centerY(), 3.f, TextDim);
    }

    // The latency, after the processing's buttons, if it fits
    const int latency { m_plugin.engine.latency() };

    if (latency > 0 && m_barRightStart - m_barLeftEnd > 110.f)
    {
        const std::string text { Format("Latency %.1f ms", 1000.0 * latency / m_plugin.engine.sampleRate()) };
        Text(c, text, m_barLeftEnd + 8.f, m_h - BarHeight * 0.5f + 4.f, Font(10.5f), TextFaint);
    }
}

void Canvas::drawMenu(SkCanvas &c)
{
    if (!m_menu.open)
        return;

    const SkRect r { m_menu.rect };
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(0x80000000);
    c.drawRRect(SkRRect::MakeRectXY(r.makeOffset(0.f, 4.f), 8.f, 8.f), p);
    p.setColor(0xF82A2D33);
    c.drawRRect(SkRRect::MakeRectXY(r, 8.f, 8.f), p);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(PanelBorder);
    c.drawRRect(SkRRect::MakeRectXY(r, 8.f, 8.f), p);
    p.setStyle(SkPaint::kFill_Style);

    const SkFont font { Font(12.f) }, header { Font(10.f, true) };

    for (size_t i = 0; i < m_menu.items.size(); i++)
    {
        const Menu::Item &item { m_menu.items[i] };
        const SkRect &ir { m_menu.rects[i] };
        const float top { ir.top() };

        if (item.separator)
        {
            if (!ir.isEmpty())
            {
                p.setColor(0x1EFFFFFF);
                c.drawRect(SkRect::MakeLTRB(ir.left() + 4.f, top + 4.f, ir.right() - 4.f, top + 5.f), p);
            }

            continue;
        }

        if (item.header)
        {
            Text(c, item.label, ir.left() + 8.f, top + 15.f, header, TextFaint);
            continue;
        }

        if (int(i) == m_menu.hover)
        {
            p.setColor(Alpha(Total, 0.22f));
            c.drawRRect(SkRRect::MakeRectXY(ir, 5.f, 5.f), p);
        }

        if (item.checked)
            DrawIcon(c, Icon::Check, ir.left() + 10.f, ir.centerY(), 4.f, Total);

        Text(c, item.label, ir.left() + 22.f, top + 15.f, font, item.enabled ? TextBright : TextFaint);
    }
}

/* --------------------------------------------- Editing ------------------------------------------- */

int Canvas::nodeAt(SkPoint p) const noexcept
{
    // The selected one first, then the last drawn (on top)
    if (m_selected >= 0 && band(m_selected).used && SkPoint::Distance(p, node(m_selected)) <= 10.f)
        return m_selected;

    for (int b = MaxBands - 1; b >= 0; b--)
        if (param(b, Param::Used) > 0.5 && SkPoint::Distance(p, node(b)) <= 10.f)
            return b;

    return -1;
}

int Canvas::create(double freq, double gain) noexcept
{
    int index { -1 };

    for (int b = 0; b < MaxBands && index < 0; b++)
        if (param(b, Param::Used) < 0.5)
            index = b;

    if (index < 0)
        return -1;

    // At the ends, cuts; elsewhere, a bell with the gain where it was clicked
    const Shape shape { freq < 30.0 ? Shape::LowCut : freq > 15000.0 ? Shape::HighCut : Shape::Bell };
    const bool cut { shape != Shape::Bell };
    m_plugin.change(Param::Of(index, Param::Shape), int(shape));
    m_plugin.change(Param::Of(index, Param::Slope), DefaultSlope(shape));
    m_plugin.change(Param::Of(index, Param::Freq), NormFromFreq(freq));
    m_plugin.change(Param::Of(index, Param::Gain), cut ? 0.0 : std::clamp(std::round(gain * 10.0) / 10.0, -MaxGain, MaxGain));
    m_plugin.change(Param::Of(index, Param::Q), NormFromQ(cut ? 0.7071 : 1.0));
    m_plugin.change(Param::Of(index, Param::Placement), 0);
    m_plugin.change(Param::Of(index, Param::Enabled), 1);
    m_plugin.change(Param::Of(index, Param::Used), 1);
    return index;
}

void Canvas::remove(int index) noexcept
{
    if (index < 0)
        return;

    m_plugin.change(Param::Of(index, Param::Used), 0);

    if (m_selected == index)
        m_selected = -1;

    if (m_hover == index)
        m_hover = -1;

    redraw();
}

void Canvas::select(int index) noexcept
{
    m_selected = index;
    redraw();
}

void Canvas::setShape(int index, Shape shape) noexcept
{
    const Band b { band(index) };
    m_plugin.change(Param::Of(index, Param::Shape), int(shape));

    if (!SlopeAllowed(shape, b.slope))
        m_plugin.change(Param::Of(index, Param::Slope), DefaultSlope(shape));
}

void Canvas::openMenu(std::vector<Menu::Item> items, SkPoint anchor, bool above, std::function<void(int)> pick)
{
    m_menu.items = std::move(items);
    m_menu.pick = std::move(pick);
    m_menu.hover = -1;
    m_menu.open = true;

    // Items are laid out in columns of whole sections (split at separators) when one doesn't fit
    const SkFont font { Font(12.f) };
    const float room { std::max(m_h - 8.f - 2.f * Menu::Pad, Menu::Row) };
    float width { 112.f };

    for (const Menu::Item &item : m_menu.items)
        width = std::max(width, TextWidth(item.label, font) + 38.f);

    const std::vector<Menu::Item> &list { m_menu.items };
    std::vector<SkRect> &rects { m_menu.rects };
    rects.assign(list.size(), SkRect::MakeEmpty());
    float x { Menu::Pad }, y { 0.f }, height { 0.f };
    size_t i { 0 };

    while (i < list.size())
    {
        // The section: up to the next separator
        size_t end { i + 1 };
        float sectionHeight { list[i].separator ? Menu::Gap : Menu::Row };

        for (; end < list.size() && !list[end].separator; end++)
            sectionHeight += Menu::Row;

        const bool newColumn { y > 0.f && y + sectionHeight > room };

        if (newColumn)
        {
            x += width + Menu::Pad;
            y = 0.f;
        }

        for (size_t k = i; k < end; k++)
        {
            if (list[k].separator && y == 0.f)
                continue; // Not at the top of a column

            const float h { list[k].separator ? Menu::Gap : Menu::Row };
            rects[k] = SkRect::MakeXYWH(x, Menu::Pad + y, width, h);
            y += h;
        }

        height = std::max(height, y);
        i = end;
    }

    const float totalWidth { x + width + Menu::Pad }, totalHeight { height + 2.f * Menu::Pad };
    const float left { std::clamp(anchor.x(), 4.f, std::max(4.f, m_w - totalWidth - 4.f)) };
    float top { above ? anchor.y() - totalHeight - 4.f : anchor.y() + 4.f };
    top = std::clamp(top, 4.f, std::max(4.f, m_h - totalHeight - 4.f));
    m_menu.rect = SkRect::MakeXYWH(left, top, totalWidth, totalHeight);

    for (SkRect &r : rects)
        if (!r.isEmpty())
            r.offset(left, top);

    redraw();
}

void Canvas::shapeMenu(int index, SkPoint anchor, bool above)
{
    std::vector<Menu::Item> items;
    const Shape current { band(index).shape };

    for (int s = 0; s < int(Shape::Count); s++)
        items.push_back({ ShapeName(Shape(s)), Shape(s) == current, false, false, true, s });

    openMenu(std::move(items), anchor, above, [this, index](int id) { setShape(index, Shape(id)); });
}

void Canvas::slopeMenu(int index, SkPoint anchor, bool above)
{
    const Band b { band(index) };

    if (!HasSlope(b.shape))
        return;

    std::vector<Menu::Item> items;

    for (int s = 0; s < SlopeCount; s++)
        if (SlopeAllowed(b.shape, s))
            items.push_back({ Slopes[s] ? Format("%.0f dB/oct", Slopes[s]) : std::string("Brickwall (Linear Phase)"), s == b.slope, false, false, true, s });

    openMenu(std::move(items), anchor, above, [this, index](int id) { m_plugin.change(Param::Of(index, Param::Slope), id); });
}

void Canvas::placementMenu(int index, SkPoint anchor, bool above)
{
    std::vector<Menu::Item> items;
    const Placement current { band(index).placement };

    for (int p = 0; p < int(Placement::Count); p++)
        items.push_back({ PlacementName(Placement(p)), Placement(p) == current, false, false, true, p });

    openMenu(std::move(items), anchor, above, [this, index](int id) { m_plugin.change(Param::Of(index, Param::Placement), id); });
}

void Canvas::bandMenu(int index, SkPoint anchor)
{
    const Band b { band(index) };
    std::vector<Menu::Item> items;
    items.push_back({ b.enabled ? "Bypass Band" : "Enable Band", false, false, false, true, 100 });
    items.push_back({ "", false, false, true, true, -1 });
    items.push_back({ "Shape", false, true, false, true, -1 });

    for (int s = 0; s < int(Shape::Count); s++)
        items.push_back({ ShapeName(Shape(s)), Shape(s) == b.shape, false, false, true, s });

    items.push_back({ "", false, false, true, true, -1 });
    items.push_back({ "Placement", false, true, false, true, -1 });

    for (int p = 0; p < int(Placement::Count); p++)
        items.push_back({ PlacementName(Placement(p)), Placement(p) == b.placement, false, false, true, 20 + p });

    items.push_back({ "", false, false, true, true, -1 });
    items.push_back({ "Delete Band", false, false, false, true, 200 });

    openMenu(std::move(items), anchor, false, [this, index](int id) {
        if (id == 100)
            m_plugin.change(Param::Of(index, Param::Enabled), band(index).enabled ? 0 : 1);
        else if (id == 200)
            remove(index);
        else if (id >= 20)
            m_plugin.change(Param::Of(index, Param::Placement), id - 20);
        else
            setShape(index, Shape(id));
    });
}

void Canvas::analyzerMenu(SkPoint anchor)
{
    const ViewSettings &v { m_plugin.view };
    std::vector<Menu::Item> items;
    static const char *const shows[] { "Off", "Pre", "Post", "Pre + Post" };
    static const char *const ranges[] { "60 dB", "90 dB", "120 dB" };
    static const char *const sizes[] { "Low (1024)", "Medium (2048)", "High (4096)", "Maximum (8192)" };
    static const char *const speeds[] { "Slow", "Medium", "Fast" };
    static const char *const tilts[] { "0 dB/oct", "3 dB/oct", "4.5 dB/oct", "6 dB/oct" };

    auto section = [&](const char *title, const char *const *names, int count, int current, int base) {
        if (!items.empty())
            items.push_back({ "", false, false, true, true, -1 });

        items.push_back({ title, false, true, false, true, -1 });

        for (int i = 0; i < count; i++)
            items.push_back({ names[i], i == current, false, false, true, base + i });
    };

    section("Spectrum", shows, 4, v.analyzer, 0);
    section("Range", ranges, 3, v.range, 10);
    section("Resolution", sizes, 4, v.resolution, 20);
    section("Speed", speeds, 3, v.speed, 30);
    section("Tilt", tilts, 4, v.tilt, 40);

    openMenu(std::move(items), anchor, true, [this](int id) {
        ViewSettings &v { m_plugin.view };
        const int value { id % 10 };

        switch (id / 10)
        {
        case 0: v.analyzer = value; break;
        case 1: v.range = value; break;
        case 2: v.resolution = value; break;
        case 3: v.speed = value; break;
        case 4: v.tilt = value; break;
        }

        std::fill(m_pre.begin(), m_pre.end(), -200.f);
        std::fill(m_post.begin(), m_post.end(), -200.f);
    });
}

int Canvas::knobAt(SkPoint p) const noexcept
{
    if (m_selected < 0)
        return -1;

    const SkRect pr { panel() };
    const SkPoint centers[3] { { pr.left() + 176.f, pr.top() + 42.f }, { pr.left() + 244.f, pr.top() + 40.f }, { pr.left() + 312.f, pr.top() + 42.f } };
    const float radii[3] { 24.f, 30.f, 24.f };

    for (int i = 0; i < 3; i++)
        if (SkPoint::Distance(p, centers[i]) <= radii[i])
            return i;

    return -1;
}

void Canvas::knobDrag(int knob, float dy, bool fine) noexcept
{
    // 250 points from end to end, ten times finer with Shift
    const double delta { double(dy) / (fine ? 2500.0 : 250.0) };
    const int b { m_selected };

    switch (knob)
    {
    case KnobFreq:
        m_plugin.set(Param::Of(b, Param::Freq), NormFromFreq(m_dragFreq) + delta);
        break;
    case KnobGain:
        m_plugin.set(Param::Of(b, Param::Gain), m_dragGain + delta * 2.0 * MaxGain);
        break;
    case KnobQ:
        m_plugin.set(Param::Of(b, Param::Q), NormFromQ(m_dragQ) + delta);
        break;
    }
}

bool Canvas::panelPress(SkPoint p)
{
    if (m_selected < 0 || !band(m_selected).used)
        return false;

    const SkRect pr { panel() };

    if (!pr.contains(p.x(), p.y()))
        return false;

    const float lx { p.x() - pr.left() }, ly { p.y() - pr.top() };
    const int b { m_selected };

    if (ly < 30.f && lx < 36.f)
        m_plugin.change(Param::Of(b, Param::Enabled), band(b).enabled ? 0 : 1);
    else if (ly < 30.f && lx > 356.f && lx < 380.f)
    {
        // The previous band in use
        for (int i = 1; i <= MaxBands; i++)
            if (const int n { (b - i + MaxBands) % MaxBands }; band(n).used)
            {
                select(n);
                break;
            }
    }
    else if (ly < 30.f && lx > 404.f && lx < 428.f)
    {
        for (int i = 1; i <= MaxBands; i++)
            if (const int n { (b + i) % MaxBands }; band(n).used)
            {
                select(n);
                break;
            }
    }
    else if (ly < 30.f && lx > 440.f)
        remove(b);
    else if (lx >= 10.f && lx <= 128.f && ly >= 34.f && ly <= 58.f)
        shapeMenu(b, { pr.left() + 10.f, pr.top() + 34.f }, true);
    else if (lx >= 10.f && lx <= 128.f && ly >= 63.f && ly <= 87.f)
        slopeMenu(b, { pr.left() + 10.f, pr.top() + 63.f }, true);
    else if (lx >= 350.f && lx <= 458.f && ly >= 48.f && ly <= 72.f)
        placementMenu(b, { pr.left() + 350.f, pr.top() + 48.f }, true);
    else if (const int knob { knobAt(p) }; knob >= 0)
    {
        const Band bd { band(b) };
        const int params[3] { Param::Freq, Param::Gain, Param::Q };

        if (knob == KnobGain && !HasGain(bd.shape))
            return true;

        // A double click returns to the default
        const UInt64 now { CZTime::Ms() };

        if (now - m_lastPress < CZMouseSettings::DoubleClickMs())
        {
            const double defaults[3] { NormFromFreq(1000.0), 0.0, NormFromQ(bd.shape == Shape::LowCut || bd.shape == Shape::HighCut ? 0.7071 : 1.0) };
            m_plugin.change(Param::Of(b, params[knob]), defaults[knob]);
            m_lastPress = 0;
            return true;
        }

        m_lastPress = now;
        m_drag = Drag::Knob;
        m_dragKnob = knob;
        m_dragFrom = p;
        m_dragFreq = bd.freq;
        m_dragGain = bd.gain;
        m_dragQ = bd.q;
        m_plugin.begin(Param::Of(b, params[knob]));

        if (scene())
            scene()->setPointerGrab(this);
    }

    redraw();
    return true;
}

bool Canvas::barPress(SkPoint p)
{
    if (p.y() < m_h - BarHeight)
        return false;

    for (const BarItem &item : m_bar)
    {
        if (!item.rect.contains(p.x(), p.y()))
            continue;

        const SkPoint anchor { item.rect.left(), item.rect.top() };
        const Settings s { m_plugin.params.settings() };

        switch (item.id)
        {
        case BarMode:
        {
            std::vector<Menu::Item> items;

            for (int m = 0; m < int(Mode::Count); m++)
            {
                const int latency { m_plugin.engine.latency(Mode(m), s.resolution, s.oversampling) };
                const std::string label { std::string(ModeName(Mode(m))) + (latency ? Format("  (%.1f ms)", 1000.0 * latency / m_plugin.engine.sampleRate()) : "") };
                items.push_back({ label, Mode(m) == s.mode, false, false, true, m });
            }

            openMenu(std::move(items), anchor, true, [this](int id) { m_plugin.change(Param::Processing, id); });
            break;
        }
        case BarResolution:
        {
            std::vector<Menu::Item> items;

            for (int r = 0; r < ResolutionCount; r++)
            {
                const int latency { m_plugin.engine.latency(Mode::LinearPhase, r, 0) };
                items.push_back({ std::string(ResolutionName(r)) + Format("  (%.0f ms)", 1000.0 * latency / m_plugin.engine.sampleRate()), r == s.resolution, false, false, true, r });
            }

            openMenu(std::move(items), anchor, true, [this](int id) { m_plugin.change(Param::Resolution, id); });
            break;
        }
        case BarOversampling:
        {
            std::vector<Menu::Item> items;

            for (int o = 0; o < OversamplingCount; o++)
                items.push_back({ OversamplingName(o), o == s.oversampling, false, false, true, o });

            openMenu(std::move(items), anchor, true, [this](int id) { m_plugin.change(Param::Oversampling, id); });
            break;
        }
        case BarAnalyzer:
            analyzerMenu(anchor);
            break;
        case BarRange:
        {
            std::vector<Menu::Item> items;

            for (int r = 0; r < 4; r++)
                items.push_back({ Format("±%g dB", DisplayRanges[r]), r == m_plugin.view.display, false, false, true, r });

            openMenu(std::move(items), anchor, true, [this](int id) {
                m_plugin.view.display = id;
                updateCurves();
            });
            break;
        }
        case BarInvert:
            m_plugin.change(Param::Invert, s.invert ? 0 : 1);
            break;
        case BarAuto:
            m_plugin.change(Param::AutoGain, s.autoGain ? 0 : 1);
            break;
        case BarScale:
        case BarOutput:
        {
            const int param { item.id == BarScale ? Param::GainScale : Param::Output };
            const UInt64 now { CZTime::Ms() };

            if (now - m_lastPress < CZMouseSettings::DoubleClickMs())
            {
                m_plugin.change(param, Info(param).def);
                m_lastPress = 0;
                break;
            }

            m_lastPress = now;
            m_drag = item.id == BarScale ? Drag::Scale : Drag::Output;
            m_dragFrom = p;
            m_dragValue = m_plugin.params.get(param);
            m_plugin.begin(param);

            if (scene())
                scene()->setPointerGrab(this);

            break;
        }
        }

        redraw();
        return true;
    }

    return true;
}

/* ---------------------------------------------- Input -------------------------------------------- */

void Canvas::pointerMoveEvent(const CZPointerMoveEvent &e)
{
    AKBakeable::pointerMoveEvent(e);
    const SkPoint p { pointer() };
    const bool fine { Shift() };

    switch (m_drag)
    {
    case Drag::Node:
    {
        // Frequency across, gain (or Q, for the bands without gain) up and down
        const int b { m_selected };
        const Band bd { band(b) };
        const float dx { (p.x() - m_dragFrom.x()) * (fine ? 0.1f : 1.f) }, dy { (p.y() - m_dragFrom.y()) * (fine ? 0.1f : 1.f) };
        const bool lockY { Alt() && std::abs(dx) > std::abs(dy) }, lockX { Alt() && !lockY };

        if (!lockX)
            m_plugin.set(Param::Of(b, Param::Freq), NormFromFreq(freqAt(x(m_dragFreq) + dx)));

        if (!lockY)
        {
            if (HasGain(bd.shape))
            {
                const double scale { std::max(m_plugin.params.get(Param::GainScale), 0.01) };
                m_plugin.set(Param::Of(b, Param::Gain), dbAt(y(m_dragGain * scale) + dy) / scale);
            }
            else
                m_plugin.set(Param::Of(b, Param::Q), NormFromQ(m_dragQ) - double(dy) / 300.0);
        }

        redraw();
        return;
    }
    case Drag::Knob:
        knobDrag(m_dragKnob, m_dragFrom.y() - p.y(), fine);
        redraw();
        return;
    case Drag::Output:
    case Drag::Scale:
    {
        const float d { (p.x() - m_dragFrom.x()) - (p.y() - m_dragFrom.y()) };
        const double step { (m_drag == Drag::Output ? 0.1 : 0.005) * (fine ? 0.1 : 1.0) };
        const int param { m_drag == Drag::Output ? Param::Output : Param::GainScale };
        m_plugin.set(param, m_dragValue + double(d) * step);
        redraw();
        return;
    }
    default:
        break;
    }

    // Hovering
    int hover { -1 }, knob { -1 }, bar { -1 };

    if (m_menu.open)
    {
        const int item { m_menu.at(p) };

        if (item != m_menu.hover)
        {
            m_menu.hover = item;
            redraw();
        }

        return;
    }

    if (p.y() >= m_h - BarHeight)
    {
        for (size_t i = 0; i < m_bar.size(); i++)
            if (m_bar[i].rect.contains(p.x(), p.y()))
                bar = int(i);
    }
    else if (m_selected >= 0 && band(m_selected).used && panel().contains(p.x(), p.y()))
        knob = knobAt(p);
    else
        hover = nodeAt(p);

    if (hover != m_hover || knob != m_hoverKnob || bar != m_hoverBar)
    {
        m_hover = hover;
        m_hoverKnob = knob;
        m_hoverBar = bar;
        redraw();
    }
    else if (m_selected >= 0)
        redraw(); // The panel's buttons light up under the pointer
}

void Canvas::pointerButtonEvent(const CZPointerButtonEvent &e)
{
    AKBakeable::pointerButtonEvent(e);
    const SkPoint p { pointer() };

    if (!e.pressed)
    {
        if (e.button != BTN_LEFT || m_drag == Drag::None)
            return;

        const int b { m_selected };

        switch (m_drag)
        {
        case Drag::Node:
            m_plugin.end(Param::Of(b, Param::Freq));
            m_plugin.end(Param::Of(b, HasGain(band(b).shape) ? Param::Gain : Param::Q));
            break;
        case Drag::Knob:
            m_plugin.end(Param::Of(b, m_dragKnob == KnobFreq ? Param::Freq : m_dragKnob == KnobGain ? Param::Gain : Param::Q));
            break;
        case Drag::Output:
            m_plugin.end(Param::Output);
            break;
        case Drag::Scale:
            m_plugin.end(Param::GainScale);
            break;
        default:
            break;
        }

        m_drag = Drag::None;

        if (scene() && scene()->pointerGrab() == this)
            scene()->setPointerGrab(nullptr);

        redraw();
        return;
    }

    setKeyboardFocus(true);

    if (m_menu.open)
    {
        const int item { m_menu.at(p) };
        m_menu.open = false;

        if (item >= 0 && m_menu.pick)
            m_menu.pick(m_menu.items[size_t(item)].id);

        redraw();
        return;
    }

    if (e.button == BTN_RIGHT)
    {
        if (const int b { nodeAt(p) }; b >= 0)
        {
            select(b);
            bandMenu(b, p);
        }

        return;
    }

    if (e.button != BTN_LEFT)
        return;

    if (barPress(p) || panelPress(p))
        return;

    const SkRect r { plot() };

    if (!r.contains(p.x(), p.y()))
        return;

    const UInt64 now { CZTime::Ms() };
    const bool twice { now - m_lastPress < CZMouseSettings::DoubleClickMs() && SkPoint::Distance(p, m_lastPressAt) < 6.f };
    m_lastPress = twice ? 0 : now;
    m_lastPressAt = p;

    if (const int b { nodeAt(p) }; b >= 0)
    {
        select(b);

        if (Alt())
        {
            m_plugin.change(Param::Of(b, Param::Enabled), band(b).enabled ? 0 : 1);
            return;
        }

        const Band bd { band(b) };
        m_drag = Drag::Node;
        m_dragFrom = p;
        m_dragFreq = bd.freq;
        m_dragGain = bd.gain;
        m_dragQ = bd.q;
        m_plugin.begin(Param::Of(b, Param::Freq));
        m_plugin.begin(Param::Of(b, HasGain(bd.shape) ? Param::Gain : Param::Q));

        if (scene())
            scene()->setPointerGrab(this);

        return;
    }

    if (twice)
    {
        const double scale { std::max(m_plugin.params.get(Param::GainScale), 0.01) };
        select(create(freqAt(p.x()), dbAt(p.y()) / scale));
        return;
    }

    select(-1);
}

void Canvas::pointerScrollEvent(const CZPointerScrollEvent &e)
{
    AKBakeable::pointerScrollEvent(e);

    if (!e.hasY || m_drag != Drag::None)
        return;

    const SkPoint p { pointer() };
    const double steps { e.axesDiscrete.y() != 0 ? -e.axesDiscrete.y() / 120.0 : -e.axes.y() / 10.0 };
    const bool fine { Shift() };

    // Over a knob of the panel: that knob
    if (const int knob { knobAt(p) }; knob >= 0 && panel().contains(p.x(), p.y()))
    {
        const Band bd { band(m_selected) };
        const int params[3] { Param::Freq, Param::Gain, Param::Q };
        const double amount { steps * (fine ? 0.002 : 0.02) };
        const int id { Param::Of(m_selected, params[knob]) };
        m_plugin.change(id, m_plugin.params.get(id) + (knob == KnobGain ? amount * 2.0 * MaxGain : amount));
        (void)bd;
        redraw();
        return;
    }

    // Over a band (or the selected one's area): Q, or the slope of a cut, Ctrl for the gain
    int b { nodeAt(p) };

    if (b < 0 && m_selected >= 0 && std::abs(p.x() - node(m_selected).x()) < 60.f)
        b = m_selected;

    if (b < 0)
        return;

    const Band bd { band(b) };

    if (Ctrl() && HasGain(bd.shape))
        m_plugin.change(Param::Of(b, Param::Gain), bd.gain + steps * (fine ? 0.1 : 0.5));
    else if ((bd.shape == Shape::LowCut || bd.shape == Shape::HighCut) && !fine)
    {
        int slope { bd.slope };

        do
            slope += steps > 0 ? 1 : -1;
        while (slope >= 0 && slope < SlopeCount && !SlopeAllowed(bd.shape, slope));

        if (slope >= 0 && slope < SlopeCount)
            m_plugin.change(Param::Of(b, Param::Slope), slope);
    }
    else
        m_plugin.change(Param::Of(b, Param::Q), NormFromQ(bd.q) + steps * (fine ? 0.004 : 0.025));

    redraw();
}

void Canvas::pointerLeaveEvent(const CZPointerLeaveEvent &e)
{
    AKBakeable::pointerLeaveEvent(e);

    if (m_hover >= 0 || m_hoverKnob >= 0 || m_hoverBar >= 0)
    {
        m_hover = m_hoverKnob = m_hoverBar = -1;
        redraw();
    }
}

void Canvas::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    AKBakeable::keyboardKeyEvent(e);

    if (!e.isPressed)
        return;

    if ((e.code == KEY_DELETE || e.code == KEY_BACKSPACE) && m_selected >= 0)
        remove(m_selected);
    else if (e.code == KEY_ESC)
    {
        m_menu.open = false;
        select(-1);
    }
}

}
