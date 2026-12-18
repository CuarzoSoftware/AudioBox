/*
 * AudioBox Synth: the user interface, made with Kay (one node drawn with Skia).
 *
 * [ ABSynth  ◀ Category · Preset ▶      Synth | Modulation | Effects      Macros  Volume  Scope  Meter ]
 * [ Synth:      three generators (type, model, pitch, level, unison and what the type makes of its
 *               controls: drawbars, FM operators…) | two filters, the envelopes, the voice          ]
 * [ Modulation: three LFOs and the four macros | the 16-slot matrix                                 ]
 * [ Effects:    body, drive, chorus, phaser, rotary, delay, reverb and EQ, in the order they run    ]
 * [ Wheels and a keyboard (or the computer's: A W S E D F T G Y H U J K O L, Z and X: octaves)    ]
 *
 * The preset's name opens the browser (categories, then presets: click one to hear it, keep playing).
 * Knobs: drag (Shift: finer), the wheel, double click for the default.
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
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkPathBuilder.h>
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/effects/SkGradientShader.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace CZ;

namespace Synth
{

using namespace AB;

namespace
{

constexpr double Pi { 3.14159265358979323846 };

/* Colors */
constexpr SkColor Top { 0xFF22252B }, Bottom { 0xFF141619 };
constexpr SkColor PanelTop { 0xFF1E2127 }, PanelBottom { 0xFF191B20 }, PanelEdge { 0x16FFFFFF };
constexpr SkColor TextBright { 0xFFE4E6EA }, TextDim { 0xFF8A8F98 }, TextFaint { 0xFF5A5F68 };
constexpr SkColor Button { 0xFF2C3037 }, ButtonHover { 0xFF393E46 };
constexpr SkColor BarColor { 0xFF15171A }, Hot { 0xFFFF5A5A };
constexpr SkColor GenColors[Gens] { 0xFF8DB9FF, 0xFFFFB86B, 0xFF9BE38B };
constexpr SkColor FilterColor { 0xFFD39BFF }, EnvColor { 0xFFFFD36B }, LfoColor { 0xFF6BE0E0 }, VoiceColor { 0xFFB8C0CC };
constexpr SkColor MatrixColor { 0xFF8DB9FF }, MacroColor { 0xFFFF9BC8 }, FxColor { 0xFF8DB9FF }, Accent { 0xFF8DB9FF };

constexpr float BarHeight { 54.f }, KeysHeight { 104.f }, Gap { 8.f };

enum Id
{
    IdNone, IdPresetPrev, IdPresetNext, IdBrowser, IdPage, IdGenPower, IdFilterPower, IdEnvTab, IdOp, IdModWheel, IdPitchWheel,
    IdCategory, IdPreset, IdInit
};

enum Page { PageSynth, PageModulation, PageEffects, Pages };
const char *const PageNames[Pages] { "Synth", "Modulation", "Effects" };

struct Control
{
    enum Kind { Knob, Select, Toggle, Tab, Button, Drawbar, Slider, Wheel };
    Kind kind;
    int param { -1 };
    int id { IdNone };
    int data { 0 };
    SkRect rect {};
    SkPoint center {};
    float radius { 0.f };
    std::string name {};
    bool bipolar { false }, dim { false }, on { false };
    SkColor color { Accent };

    bool hit(SkPoint p) const noexcept
    {
        if (kind == Knob)
            return SkPoint::Distance(p, center) <= radius + 4.f;

        return rect.contains(p.x(), p.y());
    }

    /// Changed by dragging it.
    bool drags() const noexcept { return kind == Knob || kind == Drawbar || kind == Slider || kind == Wheel; }
};

/// A panel's frame: drawn under its controls.
struct Panel
{
    SkRect rect;
    std::string title;
    SkColor color;
    bool dim { false };
};

bool IsBlack(int key) noexcept
{
    const int n { key % 12 };
    return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

double GainDb(float gain) noexcept { return gain > 1e-10f ? 20.0 * std::log10(double(gain)) : -200.0; }

std::string Upper(std::string text)
{
    for (char &ch : text)
        if (ch >= 'a' && ch <= 'z')
            ch = char(ch - 'a' + 'A');

    return text;
}

/// @p text at the largest size from @p size down that fits @p width.
SkFont Fitting(const std::string &text, float size, float width, bool bold)
{
    SkFont font { Font(size, bold) };

    while (size > 6.5f && TextWidth(text, font) > width)
    {
        size -= 0.5f;
        font = Font(size, bold);
    }

    return font;
}

sk_sp<SkShader> Vertical(float top, float bottom, SkColor from, SkColor to)
{
    const SkPoint pts[2] { { 0.f, top }, { 0.f, bottom } };
    const SkColor colors[2] { from, to };
    return SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp);
}

int GenOf(int param) noexcept { return param >= Param::GenBase && param < Param::FilterBase ? (param - Param::GenBase) / GP::Count : -1; }
int GenPartOf(int param) noexcept { return (param - Param::GenBase) % GP::Count; }
bool IsSlotDest(int param) noexcept { return param >= Param::SlotBase && param < Param::MacroBase && (param - Param::SlotBase) % MP::Count == MP::Dest; }

/// The computer's keys that play, from C up.
constexpr int QwertyKeys[] { KEY_A, KEY_W, KEY_S, KEY_E, KEY_D, KEY_F, KEY_T, KEY_G, KEY_Y, KEY_H, KEY_U, KEY_J, KEY_K, KEY_O, KEY_L };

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
    enum class Drag { None, Control, Wheel, Keys };

    void tick() noexcept;
    double get(int param) const noexcept { return m_plugin.params.get(param); }
    GenType genType(int g) const noexcept { return m_plugin.params.genType(g); }

    /* Geometry */
    void arrange() noexcept;
    SkRect main() const noexcept { return SkRect::MakeLTRB(Gap, BarHeight + Gap, m_w - Gap, m_h - KeysHeight); }
    SkRect keyboard() const noexcept { return SkRect::MakeLTRB(96.f, m_h - KeysHeight + 12.f, m_w - Gap, m_h - Gap); }
    int firstKey() const noexcept;
    int lastKey() const noexcept;
    SkRect keyRect(int key) const noexcept;
    int keyAt(SkPoint p, double *velocity) const noexcept;

    void arrangeBar();
    void arrangeSynth(SkRect area);
    void arrangeGen(int g, SkRect r);
    void arrangeFilter(int f, SkRect r);
    void arrangeEnv(SkRect r);
    void arrangeVoice(SkRect r);
    void arrangeModulation(SkRect area);
    void arrangeLfo(int l, SkRect r);
    void arrangeMatrix(SkRect r);
    void arrangeEffects(SkRect area);
    void arrangeBrowser(SkRect area);

    /* Making controls */
    Control &knob(int param, const std::string &label, float cx, float cy, float r, SkColor color, bool dim = false);
    Control &select(int param, SkRect rect, SkColor color, const std::string &prefix = {});
    Control &toggle(int param, const std::string &name, SkRect rect, SkColor color);
    Control &button(int id, int data, const std::string &name, SkRect rect, bool on = false, SkColor color = Accent);
    void panel(SkRect r, const std::string &title, SkColor color, bool dim = false) { m_panels.push_back({ r, title, color, dim }); }

    /* Drawing */
    void drawPanel(SkCanvas &c, const Panel &panel);
    void drawControl(SkCanvas &c, const Control &control, bool hot);
    void drawBar(SkCanvas &c);
    void drawEnvelope(SkCanvas &c);
    void drawLfo(SkCanvas &c, int l, SkRect r);
    void drawKeyboard(SkCanvas &c);
    void drawWheel(SkCanvas &c, const Control &control, bool hot);
    void drawBrowser(SkCanvas &c);

    /* Editing */
    int controlAt(SkPoint p) const noexcept;
    void press(const Control &control, SkPoint p);
    void action(const Control &control);
    void openSelect(const Control &control);
    void openMenu(std::vector<Menu::Item> items, SkRect anchor, std::function<void(int)> pick);
    std::string selectText(int param) const;
    std::string destName(int dest) const;
    void change(int param, double value);
    void setGenType(int g, int type);
    void commit(const std::vector<double> &before);
    void loadPreset(int index);
    void play(int key, double velocity) noexcept;
    void wheel(int id, float y, const SkRect &r) noexcept;
    void edited() noexcept { m_plugin.view.edited = true; }

    Plugin &m_plugin;
    CZTimer m_timer;
    float m_w { 0.f }, m_h { 0.f };
    std::vector<Control> m_controls;
    std::vector<Panel> m_panels;
    struct Hint
    {
        SkPoint at;
        std::string text;
        int align { 0 };
    };

    std::vector<Hint> m_hints; ///< Faint text: in empty panels, headings

    /* What's shown */
    int m_env { 0 };                     ///< The envelope shown
    int m_op[Gens] {};                   ///< The FM operator shown, per generator
    int m_lastType[Gens] { int(GenType::Analog), int(GenType::Analog), int(GenType::Analog) };
    int m_lastFilter[Filters] { int(FilterType::Ladder24), int(FilterType::LP12) };
    bool m_browser { false };
    std::string m_category;
    SkRect m_envGraph {}, m_lfoGraph[Lfos] {}, m_scope {}, m_meter {};

    /* Meters */
    float m_out[2] { -200.f, -200.f };
    float m_level[128] {};
    UInt64 m_lastTick { 0 };

    /* Interaction */
    int m_hover { -1 }, m_hoverKey { -1 };
    Drag m_drag { Drag::None };
    Control m_dragged {};
    AKFineDrag m_fine;
    double m_dragNorm { 0.0 };
    float m_mod { 0.f }, m_bend { 0.f };
    int m_playing { -1 };
    int m_octave { 0 };                  ///< The computer keyboard's, from C4
    std::map<uint32_t, int> m_typing;    ///< Computer keys held, and their notes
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
    layout().setMinHeight(640.f);
    layout().setMinWidth(1000.f);
    setKeyboardFocusable(true);

    for (int g = 0; g < Gens; g++)
        if (genType(g) != GenType::Off)
            m_lastType[g] = int(genType(g));

    const std::vector<Preset> &presets { Presets() };
    m_category = m_plugin.view.preset >= 0 ? presets[size_t(m_plugin.view.preset)].category : presets.front().category;
    m_timer.start(33);
    setParent(parent);
}

Canvas::~Canvas()
{
    if (m_playing >= 0)
        m_plugin.engine.uiNote(m_playing, 0.0);

    for (const auto &[code, key] : m_typing)
        m_plugin.engine.uiNote(key, 0.0);
}

void Canvas::tick() noexcept
{
    Engine &engine { m_plugin.engine };
    const UInt64 now { CZTime::Ms() };
    const double dt { m_lastTick ? std::min(double(now - m_lastTick) / 1000.0, 0.2) : 0.033 };
    m_lastTick = now;

    for (int c = 0; c < 2; c++)
    {
        const float out { float(GainDb(engine.outPeak[c].exchange(0.f, std::memory_order_relaxed))) };
        m_out[c] = std::max(out, m_out[c] - float(24.0 * dt));
    }

    for (int k = 0; k < 128; k++)
        m_level[k] = std::max(engine.keyLevel[k].load(std::memory_order_relaxed), m_level[k] * float(std::exp(-dt * 6.0)));

    if (m_drag != Drag::Wheel)
        m_mod = engine.modWheelNow.load(std::memory_order_relaxed);

    redraw();
}

/* -------------------------------------------- Geometry ------------------------------------------- */

int Canvas::firstKey() const noexcept
{
    const int octaves { std::clamp(int(keyboard().width() / (7.f * 22.f)), 2, 8) };
    return std::clamp(60 - (octaves / 2) * 12, 12, 60);
}

int Canvas::lastKey() const noexcept
{
    const int octaves { std::clamp(int(keyboard().width() / (7.f * 22.f)), 2, 8) };
    return std::min(firstKey() + octaves * 12, 127);
}

SkRect Canvas::keyRect(int key) const noexcept
{
    const SkRect r { keyboard() };
    int whites { 0 }, total { 0 };

    for (int k = firstKey(); k <= lastKey(); k++)
        total += !IsBlack(k);

    for (int k = firstKey(); k < key; k++)
        whites += !IsBlack(k);

    const float white { r.width() / float(total) };

    if (!IsBlack(key))
        return SkRect::MakeXYWH(r.left() + float(whites) * white, r.top(), white, r.height());

    const float w { white * 0.6f };
    const int n { key % 12 };
    const float shift { n == 1 || n == 6 ? -0.12f : n == 3 || n == 10 ? 0.12f : 0.f };
    const float x { r.left() + float(whites) * white + shift * w };
    return SkRect::MakeLTRB(x - w * 0.5f, r.top(), x + w * 0.5f, r.top() + r.height() * 0.62f);
}

int Canvas::keyAt(SkPoint p, double *velocity) const noexcept
{
    if (!keyboard().contains(p.x(), p.y()))
        return -1;

    auto hit = [&](int key) {
        const SkRect k { keyRect(key) };

        if (!k.contains(p.x(), p.y()))
            return false;

        if (velocity)
            *velocity = 0.3 + 0.7 * std::clamp(double((p.y() - k.top()) / k.height()), 0.0, 1.0);

        return true;
    };

    for (int k = firstKey(); k <= lastKey(); k++)
        if (IsBlack(k) && hit(k))
            return k;

    for (int k = firstKey(); k <= lastKey(); k++)
        if (!IsBlack(k) && hit(k))
            return k;

    return -1;
}

Control &Canvas::knob(int param, const std::string &label, float cx, float cy, float r, SkColor color, bool dim)
{
    const ParamInfo &info { Info(param) };
    Control k { Control::Knob, param };
    k.center = { cx, cy };
    k.radius = r;
    k.rect = SkRect::MakeLTRB(cx - r, cy - r, cx + r, cy + r);
    k.name = label;
    k.color = color;
    k.dim = dim;
    k.bipolar = info.min < 0.0 && std::abs(info.min + info.max) < 1e-9;

    if (info.unit == Unit::X)
    {
        const int g { GenOf(param) };
        k.bipolar = XInfo(genType(g), GenPartOf(param) - GP::X0).show == XSpec::Bipolar;
    }

    m_controls.push_back(k);
    return m_controls.back();
}

Control &Canvas::select(int param, SkRect rect, SkColor color, const std::string &prefix)
{
    Control s { Control::Select, param };
    s.rect = rect;
    s.name = prefix;
    s.color = color;
    m_controls.push_back(s);
    return m_controls.back();
}

Control &Canvas::toggle(int param, const std::string &name, SkRect rect, SkColor color)
{
    Control t { Control::Toggle, param };
    t.rect = rect;
    t.name = name;
    t.on = get(param) > 0.5;
    t.color = color;
    m_controls.push_back(t);
    return m_controls.back();
}

Control &Canvas::button(int id, int data, const std::string &name, SkRect rect, bool on, SkColor color)
{
    Control b { Control::Button, -1, id, data };
    b.rect = rect;
    b.name = name;
    b.on = on;
    b.color = color;
    m_controls.push_back(b);
    return m_controls.back();
}

void Canvas::arrange() noexcept
{
    m_controls.clear();
    m_panels.clear();
    m_hints.clear();

    if (m_w <= 0.f)
        return;

    arrangeBar();

    if (m_browser)
        arrangeBrowser(main());
    else if (m_plugin.view.page == PageModulation)
        arrangeModulation(main());
    else if (m_plugin.view.page == PageEffects)
        arrangeEffects(main());
    else
        arrangeSynth(main());

    // The wheels
    const SkRect k { keyboard() };
    Control pitch { Control::Wheel, -1, IdPitchWheel };
    pitch.rect = SkRect::MakeLTRB(16.f, k.top() + 2.f, 38.f, k.bottom() - 14.f);
    pitch.name = "PITCH";
    m_controls.push_back(pitch);
    Control mod { Control::Wheel, -1, IdModWheel };
    mod.rect = SkRect::MakeLTRB(54.f, k.top() + 2.f, 76.f, k.bottom() - 14.f);
    mod.name = "MOD";
    m_controls.push_back(mod);
}

void Canvas::arrangeBar()
{
    const float y { 12.f }, h { 30.f };
    float x { 100.f };

    button(IdPresetPrev, 0, "", SkRect::MakeXYWH(x, y, 26.f, h));
    x += 28.f;
    const float presetW { std::clamp(m_w * 0.22f, 220.f, 340.f) };
    button(IdBrowser, 0, "", SkRect::MakeXYWH(x, y, presetW, h), m_browser);
    x += presetW + 2.f;
    button(IdPresetNext, 0, "", SkRect::MakeXYWH(x, y, 26.f, h));
    x += 40.f;

    // The pages
    const float tabW { 86.f };

    for (int p = 0; p < Pages; p++)
    {
        Control t { Control::Tab, -1, IdPage, p };
        t.rect = SkRect::MakeXYWH(x + float(p) * tabW, y, tabW, h);
        t.name = PageNames[p];
        t.on = !m_browser && m_plugin.view.page == p;
        m_controls.push_back(t);
    }

    x += tabW * float(int(Pages)) + 24.f;

    // From the right: the meter, the scope, the volume and the macros
    float right { m_w - 12.f };
    m_meter = SkRect::MakeLTRB(right - 14.f, 9.f, right, BarHeight - 9.f);
    right -= 22.f;
    m_scope = SkRect::MakeLTRB(right - 120.f, 9.f, right, BarHeight - 9.f);

    if (m_scope.left() < x + 266.f) // The macros and the volume first
        m_scope = {};
    else
        right -= 132.f;

    knob(Param::Volume, "VOLUME", right - 22.f, 29.f, 12.f, 0xFFDDE2EA);
    right -= 56.f;

    for (int m = Macros - 1; m >= 0; m--)
    {
        if (right - 44.f < x)
            break;

        knob(Param::Macro(m), "MACRO " + std::to_string(m + 1), right - 22.f, 29.f, 12.f, MacroColor);
        right -= 50.f;
    }
}

/* Synth: the generators on the left; filters, envelopes and the voice on the right */

void Canvas::arrangeSynth(SkRect area)
{
    const float leftW { std::floor(area.width() * 0.6f) };
    const float genH { (area.height() - 2.f * Gap) / 3.f };

    for (int g = 0; g < Gens; g++)
        arrangeGen(g, SkRect::MakeXYWH(area.left(), area.top() + float(g) * (genH + Gap), leftW, genH));

    const float x { area.left() + leftW + Gap }, w { area.right() - x };
    const float filterH { 112.f }, envH { 186.f };
    float y { area.top() };

    for (int f = 0; f < Filters; f++)
    {
        arrangeFilter(f, SkRect::MakeXYWH(x, y, w, filterH));
        y += filterH + Gap;
    }

    arrangeEnv(SkRect::MakeXYWH(x, y, w, envH));
    y += envH + Gap;
    arrangeVoice(SkRect::MakeLTRB(x, y, area.right(), area.bottom()));
}

void Canvas::arrangeGen(int g, SkRect r)
{
    const GenType type { genType(g) };
    const SkColor color { GenColors[g] };
    const bool off { type == GenType::Off };
    panel(r, "", color, off);

    // The header: on and off, the type, the model, where it goes
    const float hy { r.top() + 7.f }, hh { 22.f };
    button(IdGenPower, g, std::string(1, char('A' + g)), SkRect::MakeXYWH(r.left() + 8.f, hy, 24.f, hh), !off, color);
    select(Param::Gen(g, GP::Type), SkRect::MakeXYWH(r.left() + 40.f, hy, 128.f, hh), color);

    if (!ModelNames(type).empty())
        select(Param::Gen(g, GP::Model), SkRect::MakeXYWH(r.left() + 174.f, hy, 168.f, hh), color);

    if (off)
    {
        m_hints.push_back({ SkPoint { r.centerX(), r.centerY() + 12.f }, "Pick a type to add a layer", 0 });
        return;
    }

    select(Param::Gen(g, GP::Route), SkRect::MakeLTRB(r.right() - 116.f, hy, r.right() - 8.f, hy + hh), color, "→ ");

    // The pitch, level and voices
    const float kr { 13.f }, body { hy + hh + 6.f };
    const float row1 { body + 16.f + kr }, row2 { row1 + kr * 2.f + 40.f };
    const float cw { 50.f }, x0 { r.left() + 10.f + cw * 0.5f };
    const int common[2][5] {
        { GP::Octave, GP::Semi, GP::Fine, GP::Level, GP::Pan },
        { GP::Unison, GP::Detune, GP::Spread, GP::Velocity, GP::KeyTrack }
    };
    const char *const labels[2][5] { { "OCT", "SEMI", "FINE", "LEVEL", "PAN" }, { "VOICES", "DETUNE", "SPREAD", "VEL", "KEY" } };

    for (int row = 0; row < 2; row++)
        for (int i = 0; i < 5; i++)
        {
            const int p { common[row][i] };
            const bool unisonOff { (p == GP::Detune || p == GP::Spread) && get(Param::Gen(g, GP::Unison)) < 1.5 };
            knob(Param::Gen(g, p), labels[row][i], x0 + float(i) * cw, row ? row2 : row1, kr, color, unisonOff);
        }

    // What the type makes of its controls
    const float ax { r.left() + 10.f + cw * 5.f + 14.f }, aw { r.right() - 10.f - ax };

    if (type == GenType::Organ)
    {
        // Nine drawbars, then the percussion, the click and the leakage
        const float barW { 17.f }, barGap { std::min(8.f, (aw * 0.6f - barW * 9.f) / 8.f) };

        for (int x = 0; x < 9; x++)
        {
            Control d { Control::Drawbar, Param::GenX(g, x) };
            d.rect = SkRect::MakeXYWH(ax + float(x) * (barW + barGap), body + 6.f, barW, r.bottom() - body - 26.f);
            d.name = XInfo(type, x).name;
            d.color = x < 2 ? 0xFF8A5A3C : (x == 2 || x == 3 || x == 5 || x == 8) ? 0xFFE8E4DA : 0xFF2A2A2E;
            m_controls.push_back(d);
        }

        const float kx { ax + 9.f * (barW + barGap) + 10.f }, kw { std::min(58.f, (r.right() - 10.f - kx) / 3.f) };

        for (int i = 0; i < 5; i++)
        {
            const int x { 9 + i };
            knob(Param::GenX(g, x), Upper(XInfo(type, x).name), kx + kw * (float(i % 3) + 0.5f), i < 3 ? row1 : row2, kr, color);
        }

        return;
    }

    if (type == GenType::FM)
    {
        // The operator shown (its eight controls), the operators to pick, then the four of the whole
        const int op { m_op[g] };
        const float ow { aw / 8.f };
        const char *const opLabels[GP::OpCount] { "RATIO", "FINE", "LEVEL", "ATTACK", "DECAY", "SUSTAIN", "RELEASE", "VEL" };

        for (int p = 0; p < GP::OpCount; p++)
            knob(Param::GenOp(g, op, p), opLabels[p], ax + ow * (float(p) + 0.5f), row1, kr, color);

        for (int o = 0; o < Ops; o++)
        {
            Control t { Control::Tab, -1, IdOp, g * Ops + o };
            t.rect = SkRect::MakeXYWH(ax + ow * float(o) + 3.f, row2 - kr - 4.f, ow - 6.f, kr * 2.f + 16.f);
            t.name = "OP " + std::to_string(o + 1);
            t.on = o == op;
            t.color = color;
            m_controls.push_back(t);
        }

        for (int x = 0; x < 4; x++)
            knob(Param::GenX(g, x), Upper(XInfo(type, x).name), ax + ow * (float(x + 4) + 0.5f), row2, kr, color);

        return;
    }

    int count { 0 };

    while (count < NX && XInfo(type, count).name[0])
        count++;

    const int cols { std::max(1, (count + 1) / 2) };
    const float xw { std::min(64.f, aw / float(cols)) };

    for (int x = 0; x < count; x++)
        knob(Param::GenX(g, x), Upper(XInfo(type, x).name), ax + xw * (float(x % cols) + 0.5f), x < cols ? row1 : row2, kr, color);
}

void Canvas::arrangeFilter(int f, SkRect r)
{
    const FilterType type { FilterType(int(get(Param::Filter(f, FP::Type)))) };
    const bool off { type == FilterType::Off };
    panel(r, "", FilterColor, off);
    const float hy { r.top() + 7.f }, hh { 22.f };
    button(IdFilterPower, f, std::to_string(f + 1), SkRect::MakeXYWH(r.left() + 8.f, hy, 24.f, hh), !off, FilterColor);
    select(Param::Filter(f, FP::Type), SkRect::MakeXYWH(r.left() + 40.f, hy, 150.f, hh), FilterColor);

    if (f == 0)
        select(Param::FilterRouting, SkRect::MakeLTRB(r.right() - 104.f, hy, r.right() - 8.f, hy + hh), FilterColor);

    const int params[7] { FP::Cutoff, FP::Resonance, FP::Drive, FP::EnvAmount, FP::KeyTrack, FP::Velocity, FP::Morph };
    const char *const labels[7] { "CUTOFF", "RES", "DRIVE", "ENV 2", "KEY", "VEL", "MORPH" };
    const float cw { (r.width() - 16.f) / 7.f }, cy { hy + hh + 19.f + 15.f };
    const bool morphs { type == FilterType::Ladder24 || type == FilterType::Ladder12 || type == FilterType::Formant
                        || type == FilterType::LP12 || type == FilterType::BP12 || type == FilterType::HP12 || type == FilterType::Notch };

    for (int i = 0; i < 7; i++)
        knob(Param::Filter(f, params[i]), labels[i], r.left() + 8.f + cw * (float(i) + 0.5f), cy, i == 0 ? 16.f : 13.f, FilterColor,
             off || (params[i] == FP::Morph && !morphs));
}

void Canvas::arrangeEnv(SkRect r)
{
    panel(r, "", EnvColor);
    const float hy { r.top() + 7.f }, hh { 22.f };
    const char *const names[Envs] { "AMP", "ENV 2 · FILTER", "ENV 3" };
    float x { r.left() + 8.f };

    for (int e = 0; e < Envs; e++)
    {
        const float w { e == 1 ? 116.f : 64.f };
        Control t { Control::Tab, -1, IdEnvTab, e };
        t.rect = SkRect::MakeXYWH(x, hy, w, hh);
        t.name = names[e];
        t.on = e == m_env;
        t.color = EnvColor;
        m_controls.push_back(t);
        x += w + 4.f;
    }

    m_envGraph = SkRect::MakeLTRB(r.left() + 10.f, hy + hh + 10.f, r.left() + r.width() * 0.4f, r.bottom() - 10.f);
    const float kx { m_envGraph.right() + 8.f }, cw { (r.right() - 6.f - kx) / 4.f }, kr { 13.f };
    const float row1 { hy + hh + 20.f + kr }, row2 { row1 + kr * 2.f + 40.f };
    const int params[8] { EP::Attack, EP::Decay, EP::Sustain, EP::Release, EP::AttackCurve, EP::DecayCurve, EP::Velocity, EP::KeyTime };
    const char *const labels[8] { "ATTACK", "DECAY", "SUSTAIN", "RELEASE", "A CURVE", "D CURVE", "VEL", "KEY TIME" };

    for (int i = 0; i < 8; i++)
        knob(Param::Env(m_env, params[i]), labels[i], kx + cw * (float(i % 4) + 0.5f), i < 4 ? row1 : row2, kr, EnvColor);
}

void Canvas::arrangeVoice(SkRect r)
{
    panel(r, "VOICE", VoiceColor);
    const float hy { r.top() + 7.f }, hh { 22.f };

    const float sw { std::min(118.f, (r.width() - 80.f) / 3.f - 4.f) };
    float x { r.right() - 8.f - sw };

    for (const int p : { Param::Quality, Param::GlideMode, Param::VoiceMode })
    {
        select(p, SkRect::MakeXYWH(x, hy, sw, hh), VoiceColor);
        x -= sw + 4.f;
    }

    const int params[6] { Param::Polyphony, Param::Glide, Param::BendRange, Param::Transpose, Param::Analog, Param::VelocityCurve };
    const char *const labels[6] { "VOICES", "GLIDE", "BEND", "TRANSPOSE", "ANALOG", "VEL CURVE" };
    const float cw { (r.width() - 16.f) / 6.f }, kr { 13.f };
    const float cy { std::min(hy + hh + 16.f + 13.f + kr, r.bottom() - kr - 18.f) };
    const bool mono { get(Param::VoiceMode) > 0.5 };

    for (int i = 0; i < 6; i++)
        knob(params[i], labels[i], r.left() + 8.f + cw * (float(i) + 0.5f), cy, kr, VoiceColor, params[i] == Param::Polyphony && mono);
}

/* Modulation: the LFOs and the macros on the left, the matrix on the right */

void Canvas::arrangeModulation(SkRect area)
{
    const float leftW { std::floor(area.width() * 0.42f) };
    const float macroH { 118.f }, lfoH { (area.height() - macroH - 3.f * Gap) / 3.f };

    for (int l = 0; l < Lfos; l++)
        arrangeLfo(l, SkRect::MakeXYWH(area.left(), area.top() + float(l) * (lfoH + Gap), leftW, lfoH));

    const SkRect macros { SkRect::MakeLTRB(area.left(), area.bottom() - macroH, area.left() + leftW, area.bottom()) };
    panel(macros, "MACROS", MacroColor);
    const float cw { (macros.width() - 16.f) / 4.f };

    for (int m = 0; m < Macros; m++)
        knob(Param::Macro(m), "MACRO " + std::to_string(m + 1), macros.left() + 8.f + cw * (float(m) + 0.5f), macros.top() + 64.f, 20.f, MacroColor);

    arrangeMatrix(SkRect::MakeLTRB(area.left() + leftW + Gap, area.top(), area.right(), area.bottom()));
}

void Canvas::arrangeLfo(int l, SkRect r)
{
    panel(r, "LFO " + std::to_string(l + 1), LfoColor);
    const float hy { r.top() + 7.f }, hh { 22.f };
    float x { r.right() - 8.f };

    for (const auto &[p, w] : { std::pair { LP::Mode, 96.f }, std::pair { LP::Sync, 84.f }, std::pair { LP::Shape, 124.f } })
    {
        x -= w;
        select(Param::Lfo(l, p), SkRect::MakeXYWH(x, hy, w, hh), LfoColor, p == LP::Sync ? "Sync " : "");
        x -= 4.f;
    }

    m_lfoGraph[l] = SkRect::MakeLTRB(r.left() + 10.f, hy + hh + 10.f, r.left() + std::min(150.f, r.width() * 0.32f), r.bottom() - 10.f);
    const float kx { m_lfoGraph[l].right() + 6.f }, cw { (r.right() - 6.f - kx) / 4.f }, kr { 14.f };
    const float cy { (m_lfoGraph[l].top() + m_lfoGraph[l].bottom()) * 0.5f + 2.f };
    const bool synced { get(Param::Lfo(l, LP::Sync)) > 0.5 };
    knob(Param::Lfo(l, LP::Rate), "RATE", kx + cw * 0.5f, cy, kr, LfoColor, synced);
    knob(Param::Lfo(l, LP::Delay), "DELAY", kx + cw * 1.5f, cy, kr, LfoColor);
    knob(Param::Lfo(l, LP::Phase), "PHASE", kx + cw * 2.5f, cy, kr, LfoColor);
    knob(Param::Lfo(l, LP::Smooth), "SMOOTH", kx + cw * 3.5f, cy, kr, LfoColor);
}

void Canvas::arrangeMatrix(SkRect r)
{
    panel(r, "MODULATION MATRIX", MatrixColor);
    const float top { r.top() + 46.f }, rowH { std::min(34.f, (r.bottom() - 8.f - top) / float(Slots)) };
    const float x0 { r.left() + 34.f }, w { r.right() - 10.f - x0 };
    const float sourceW { w * 0.22f }, destW { w * 0.32f }, amountW { w * 0.26f }, viaW { w * 0.2f - 12.f };
    const float heading { top - 8.f };
    m_hints.push_back({ SkPoint { x0 + 2.f, heading }, "SOURCE", -1 });
    m_hints.push_back({ SkPoint { x0 + sourceW + 2.f, heading }, "DESTINATION", -1 });
    m_hints.push_back({ SkPoint { x0 + sourceW + destW + 4.f, heading }, "AMOUNT", -1 });
    m_hints.push_back({ SkPoint { x0 + sourceW + destW + amountW, heading }, "VIA", -1 });

    for (int s = 0; s < Slots; s++)
        m_hints.push_back({ SkPoint { r.left() + 22.f, top + float(s) * rowH + 2.f + (rowH - 6.f) * 0.5f + 3.5f }, Format("%.0f", s + 1), 2 });

    for (int s = 0; s < Slots; s++)
    {
        const float y { top + float(s) * rowH + 2.f }, h { rowH - 6.f };
        const bool used { get(Param::Slot(s, MP::Source)) > 0.5 && get(Param::Slot(s, MP::Dest)) > 0.5 };
        float x { x0 };
        select(Param::Slot(s, MP::Source), SkRect::MakeXYWH(x, y, sourceW - 4.f, h), MatrixColor);
        x += sourceW;
        select(Param::Slot(s, MP::Dest), SkRect::MakeXYWH(x, y, destW - 4.f, h), MatrixColor);
        x += destW;
        Control a { Control::Slider, Param::Slot(s, MP::Amount) };
        a.rect = SkRect::MakeXYWH(x + 2.f, y, amountW - 8.f, h);
        a.color = MatrixColor;
        a.dim = !used;
        a.bipolar = true;
        m_controls.push_back(a);
        x += amountW;
        select(Param::Slot(s, MP::Via), SkRect::MakeXYWH(x, y, viaW, h), MatrixColor, "× ").dim = !used;
    }
}

/* Effects: tiles in the order they run */

void Canvas::arrangeEffects(SkRect area)
{
    struct Fx
    {
        const char *name;
        int on, select;
        std::vector<std::pair<int, const char*>> knobs;
        int toggle { -1 };
        const char *toggleName { "" };
    };

    const Fx fxs[] {
        { "BODY", Param::BodyOn, Param::BodyType, { { Param::BodySize, "SIZE" }, { Param::BodyMix, "MIX" } } },
        { "DRIVE", Param::DriveOn, Param::DriveType, { { Param::DriveAmount, "AMOUNT" }, { Param::DriveTone, "TONE" }, { Param::DriveMix, "MIX" } } },
        { "CHORUS", Param::ChorusOn, Param::ChorusMode, { { Param::ChorusRate, "RATE" }, { Param::ChorusDepth, "DEPTH" }, { Param::ChorusMix, "MIX" } } },
        { "PHASER", Param::PhaserOn, -1, { { Param::PhaserRate, "RATE" }, { Param::PhaserDepth, "DEPTH" }, { Param::PhaserFeedback, "FEEDBACK" },
                                           { Param::PhaserMix, "MIX" } } },
        { "ROTARY", Param::RotaryOn, Param::RotarySpeed, { { Param::RotaryDrive, "DRIVE" }, { Param::RotaryBalance, "BALANCE" }, { Param::RotaryMix, "MIX" } } },
        { "DELAY", Param::DelayOn, Param::DelaySync, { { Param::DelayTime, "TIME" }, { Param::DelayFeedback, "FEEDBACK" }, { Param::DelayTone, "TONE" },
                                                       { Param::DelayMix, "MIX" } }, Param::DelayPingPong, "Ping-Pong" },
        { "REVERB", Param::ReverbOn, -1, { { Param::ReverbSize, "SIZE" }, { Param::ReverbDecay, "DECAY" }, { Param::ReverbDamping, "DAMPING" },
                                           { Param::ReverbPredelay, "PREDELAY" }, { Param::ReverbMix, "MIX" } } },
        { "EQ", Param::EqOn, -1, { { Param::EqLow, "LOW" }, { Param::EqMid, "MID" }, { Param::EqMidFreq, "MID FREQ" }, { Param::EqHigh, "HIGH" } } },
    };

    const float tw { (area.width() - 3.f * Gap) / 4.f }, th { (area.height() - Gap) / 2.f };

    for (int i = 0; i < 8; i++)
    {
        const Fx &fx { fxs[i] };
        const SkRect r { SkRect::MakeXYWH(area.left() + float(i % 4) * (tw + Gap), area.top() + float(i / 4) * (th + Gap), tw, th) };
        const bool on { get(fx.on) > 0.5 };
        panel(r, "", FxColor, !on);
        const float hy { r.top() + 8.f }, hh { 24.f };
        toggle(fx.on, fx.name, SkRect::MakeXYWH(r.left() + 8.f, hy, 96.f, hh), FxColor);

        if (fx.select >= 0)
            select(fx.select, SkRect::MakeLTRB(r.left() + 110.f, hy, r.right() - 8.f, hy + hh), FxColor,
                   fx.select == Param::DelaySync ? "Sync " : "");

        // Two rows of up to three knobs
        const int n { int(fx.knobs.size()) };
        const int cols { n <= 3 ? n : (n + 1) / 2 };
        const float cw { (r.width() - 16.f) / float(cols) }, kr { 19.f };
        const float body { hy + hh }, rows { n <= 3 ? 1.f : 2.f };
        const float rowH { (r.bottom() - body - (fx.toggle >= 0 ? 34.f : 6.f)) / rows };

        for (int k = 0; k < n; k++)
        {
            const float cy { body + rowH * (float(k / cols) + 0.5f) + 4.f };
            const bool timeSynced { fx.knobs[size_t(k)].first == Param::DelayTime && get(Param::DelaySync) > 0.5 };
            knob(fx.knobs[size_t(k)].first, fx.knobs[size_t(k)].second, r.left() + 8.f + cw * (float(k % cols) + 0.5f), cy, kr, FxColor,
                 !on || timeSynced);
        }

        if (fx.toggle >= 0)
            toggle(fx.toggle, fx.toggleName, SkRect::MakeXYWH(r.centerX() - 50.f, r.bottom() - 32.f, 100.f, 22.f), FxColor);
    }
}

/* The preset browser: the categories, then the presets of the one picked */

void Canvas::arrangeBrowser(SkRect area)
{
    const std::vector<Preset> &presets { Presets() };
    std::vector<std::string> categories;

    for (const Preset &p : presets)
        if (std::find(categories.begin(), categories.end(), p.category) == categories.end())
            categories.push_back(p.category);

    const SkRect list { SkRect::MakeLTRB(area.left(), area.top(), area.left() + 210.f, area.bottom()) };
    panel(list, "CATEGORIES", Accent);
    const float rowH { std::min(30.f, (list.height() - 80.f) / float(categories.size())) };

    for (size_t i = 0; i < categories.size(); i++)
    {
        Control t { Control::Tab, -1, IdCategory, int(i) };
        t.rect = SkRect::MakeXYWH(list.left() + 8.f, list.top() + 36.f + float(i) * rowH, list.width() - 16.f, rowH - 3.f);
        t.name = categories[i];
        t.on = categories[i] == m_category;
        m_controls.push_back(t);
    }

    button(IdInit, -1, "Init Patch", SkRect::MakeLTRB(list.left() + 8.f, list.bottom() - 36.f, list.right() - 8.f, list.bottom() - 8.f),
           m_plugin.view.preset < 0);

    const SkRect grid { SkRect::MakeLTRB(list.right() + Gap, area.top(), area.right(), area.bottom()) };
    panel(grid, Upper(m_category), Accent);
    const float cellH { 34.f }, cellW { std::max(180.f, (grid.width() - 16.f) / 3.f) };
    const int perColumn { std::max(1, int((grid.height() - 44.f) / cellH)) };
    int n { 0 };

    for (size_t i = 0; i < presets.size(); i++)
    {
        if (presets[i].category != m_category)
            continue;

        Control t { Control::Tab, -1, IdPreset, int(i) };
        t.rect = SkRect::MakeXYWH(grid.left() + 8.f + float(n / perColumn) * cellW, grid.top() + 36.f + float(n % perColumn) * cellH,
                                  cellW - 8.f, cellH - 6.f);
        t.name = presets[i].name;
        t.on = m_plugin.view.preset == int(i);
        m_controls.push_back(t);
        n++;
    }
}

/* -------------------------------------------- Drawing -------------------------------------------- */

void Canvas::draw(SkCanvas &c, const SkSize &size)
{
    m_w = size.width();
    m_h = size.height();
    arrange();

    SkPaint bg;
    bg.setShader(Vertical(0.f, m_h, Top, Bottom));
    c.drawRect(SkRect::MakeWH(m_w, m_h), bg);
    setOpaque();

    drawBar(c);

    for (const Panel &panel : m_panels)
        drawPanel(c, panel);

    for (const Hint &hint : m_hints)
        Text(c, hint.text, hint.at.x(), hint.at.y(), Font(hint.align ? 9.f : 11.f, hint.align != 0), TextFaint, hint.align < 0 ? -1 : hint.align == 0 ? 0 : 1);

    if (!m_browser)
    {
        if (m_plugin.view.page == PageSynth)
            drawEnvelope(c);
        else if (m_plugin.view.page == PageModulation)
            for (int l = 0; l < Lfos; l++)
                drawLfo(c, l, m_lfoGraph[l]);
    }

    for (size_t i = 0; i < m_controls.size(); i++)
    {
        const Control &control { m_controls[i] };
        const bool hot { int(i) == m_hover || (m_drag == Drag::Control && control.param == m_dragged.param && control.param >= 0) };

        if (control.kind == Control::Wheel)
            drawWheel(c, control, hot || (m_drag == Drag::Wheel && control.id == m_dragged.id));
        else
            drawControl(c, control, hot);
    }

    drawKeyboard(c);
    m_menu.draw(c, Accent);
}

void Canvas::drawPanel(SkCanvas &c, const Panel &panel)
{
    SkPaint p;
    p.setAntiAlias(true);
    const SkRect &r { panel.rect };
    p.setShader(Vertical(r.top(), r.bottom(), PanelTop, PanelBottom));
    c.drawRRect(SkRRect::MakeRectXY(r, 8.f, 8.f), p);
    p.setShader(nullptr);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1.f);
    p.setColor(PanelEdge);
    c.drawRRect(SkRRect::MakeRectXY(r.makeInset(0.5f, 0.5f), 8.f, 8.f), p);

    // A line of its color on top
    p.setStyle(SkPaint::kFill_Style);
    p.setColor(Alpha(panel.color, panel.dim ? 0.15f : 0.5f));
    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(r.left() + 10.f, r.top(), r.right() - 10.f, r.top() + 2.f), 1.f, 1.f), p);

    if (!panel.title.empty())
        Text(c, panel.title, r.left() + 12.f, r.top() + 22.f, Font(10.5f, true), panel.dim ? TextFaint : Alpha(panel.color, 0.9f));
}

void Canvas::drawBar(SkCanvas &c)
{
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(BarColor);
    c.drawRect(SkRect::MakeLTRB(0.f, 0.f, m_w, BarHeight), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(0.f, BarHeight - 1.f, m_w, BarHeight), p);

    // The name
    Text(c, "AB", 16.f, 33.f, Font(17.f, true), Accent);
    Text(c, "Synth", 16.f + TextWidth("AB", Font(17.f, true)) + 1.f, 33.f, Font(17.f), TextBright);

    // The scope: a cycle or so, from where the wave rises through zero
    const Engine &engine { m_plugin.engine };

    if (!m_scope.isEmpty())
    {
        p.setColor(0xFF0B0C0E);
        c.drawRRect(SkRRect::MakeRectXY(m_scope, 4.f, 4.f), p);
        const uint32_t written { engine.scopeWritten.load(std::memory_order_acquire) };
        const int shown { 512 };
        auto at = [&](uint32_t i) { return engine.scope[i & uint32_t(Engine::ScopeSize - 1)]; };
        uint32_t start { written - uint32_t(shown) - 1 };

        for (uint32_t back = 0; back < 1024; back++)
        {
            const uint32_t i { written - uint32_t(shown) - 1 - back };

            if (at(i) <= 0.f && at(i + 1) > 0.f)
            {
                start = i;
                break;
            }
        }

        float peak { 0.05f };

        for (int i = 0; i < shown; i++)
            peak = std::max(peak, std::abs(at(start + uint32_t(i))));

        SkPathBuilder wave;
        const float mid { m_scope.centerY() }, half { m_scope.height() * 0.42f };

        for (int i = 0; i < shown; i++)
        {
            const float x { m_scope.left() + 2.f + float(i) / float(shown - 1) * (m_scope.width() - 4.f) };
            const float y { mid - std::clamp(at(start + uint32_t(i)) / peak, -1.f, 1.f) * half };

            if (i == 0)
                wave.moveTo(x, y);
            else
                wave.lineTo(x, y);
        }

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(1.2f);
        p.setColor(Alpha(Accent, 0.85f));
        c.drawPath(wave.detach(), p);
        p.setStyle(SkPaint::kFill_Style);

        // The voices playing, over it
        if (const int voices { engine.voicesNow.load(std::memory_order_relaxed) }; voices > 0)
        {
            const std::string text { Format(voices == 1 ? "%.0f voice" : "%.0f voices", voices) };
            const SkFont small { Font(8.f, true) };
            const float tw { TextWidth(text, small) };
            p.setColor(0xD00B0C0E);
            c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(m_scope.right() - tw - 8.f, m_scope.bottom() - 13.f, m_scope.right() - 1.f,
                                                             m_scope.bottom() - 1.f), 3.f, 3.f), p);
            Text(c, text, m_scope.right() - 4.f, m_scope.bottom() - 4.f, small, TextDim, 1);
        }
    }

    // The meter
    {
        const SkRect &m { m_meter };
        auto meterY = [&](double db) { return m.bottom() - float(std::clamp((db + 60.0) / 66.0, 0.0, 1.0)) * m.height(); };
        p.setColor(0xFF0B0C0E);
        c.drawRect(m, p);

        for (int ch = 0; ch < 2; ch++)
        {
            const float left { m.left() + 1.5f + float(ch) * 6.f };
            p.setColor(m_out[ch] > 0.f ? Hot : 0xFF8FD6A0);
            c.drawRect(SkRect::MakeLTRB(left, meterY(m_out[ch]), left + 5.f, m.bottom() - 1.f), p);
        }

        p.setColor(0x40FFFFFF);
        c.drawRect(SkRect::MakeLTRB(m.left(), meterY(0.0), m.right(), meterY(0.0) + 1.f), p);
    }
}

void Canvas::drawControl(SkCanvas &c, const Control &control, bool hot)
{
    SkPaint p;
    p.setAntiAlias(true);
    const double value { control.param >= 0 ? get(control.param) : 0.0 };
    const SkRect r { control.rect };

    switch (control.kind)
    {
    case Control::Knob:
    {
        const SkPoint at { control.center };
        const float rad { control.radius };
        const float cell { std::max(rad * 2.f + 26.f, 50.f) };
        DrawKnob(c, at, rad, Norm(control.param, value), control.bipolar, control.color, !control.dim, hot);
        Text(c, control.name, at.x(), at.y() - rad - 7.f, Fitting(control.name, 8.5f, cell, true), control.dim ? TextFaint : TextDim, 0);
        std::string text { ValueText(m_plugin.params, control.param, value) };

        // A synced LFO or delay: its note value
        if (control.dim && control.param >= Param::LfoBase && control.param < Param::SlotBase && (control.param - Param::LfoBase) % LP::Count == LP::Rate)
            text = ValueText(m_plugin.params, control.param - LP::Rate + LP::Sync, get(control.param - LP::Rate + LP::Sync));
        else if (control.param == Param::DelayTime && get(Param::DelaySync) > 0.5)
            text = ValueText(m_plugin.params, Param::DelaySync, get(Param::DelaySync));

        const SkColor color { control.dim ? TextFaint : hot ? TextBright : 0xFFC4C8CF };
        Text(c, text, at.x(), at.y() + rad + 13.f, Fitting(text, rad > 16.f ? 10.5f : 9.5f, cell + 4.f, false), color, 0);
        break;
    }
    case Control::Select:
    {
        p.setColor(hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        const std::string text { control.name + selectText(control.param) };
        const SkColor color { control.dim ? TextFaint : TextBright };
        Text(c, text, r.left() + 8.f, r.centerY() + 3.5f, Fitting(text, 10.5f, r.width() - 26.f, false), color);
        DrawIcon(c, Icon::Down, r.right() - 10.f, r.centerY(), 3.f, TextDim);
        break;
    }
    case Control::Toggle:
    {
        p.setColor(control.on ? Alpha(control.color, 0.22f) : hot ? ButtonHover : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        DrawIcon(c, Icon::Power, r.left() + 13.f, r.centerY(), 4.f, control.on ? control.color : TextFaint);
        Text(c, control.name, r.left() + 26.f, r.centerY() + 4.f, Font(10.5f, true), control.on ? control.color : TextDim);
        break;
    }
    case Control::Tab:
    {
        const bool preset { control.id == IdPreset || control.id == IdCategory };
        p.setColor(control.on ? Alpha(control.color, 0.22f) : hot ? ButtonHover : preset ? 0x00000000 : Button);
        c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
        const SkColor color { control.on ? control.color : hot ? TextBright : preset ? 0xFFC4C8CF : TextDim };

        if (control.id == IdOp)
        {
            // An operator: its name and level
            const int g { control.data / Ops }, op { control.data % Ops };
            Text(c, control.name, r.centerX(), r.top() + 13.f, Font(9.f, true), color, 0);
            const SkRect bar { SkRect::MakeLTRB(r.left() + 6.f, r.bottom() - 9.f, r.right() - 6.f, r.bottom() - 5.f) };
            p.setColor(0x30FFFFFF);
            c.drawRRect(SkRRect::MakeRectXY(bar, 2.f, 2.f), p);
            p.setColor(Alpha(control.color, 0.8f));
            c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(bar.left(), bar.top(), bar.left() + bar.width() * float(get(Param::GenOp(g, op, GP::OpLevel))),
                                                              bar.bottom()), 2.f, 2.f), p);
            Text(c, ValueText(m_plugin.params, Param::GenOp(g, op, GP::Coarse), get(Param::GenOp(g, op, GP::Coarse))), r.centerX(), r.top() + 26.f,
                 Font(9.f), TextDim, 0);
            break;
        }

        if (preset)
            Text(c, control.name, r.left() + 10.f, r.centerY() + 4.f, Fitting(control.name, 11.5f, r.width() - 14.f, control.on), color);
        else
            Text(c, control.name, r.centerX(), r.centerY() + 4.f, Fitting(control.name, 11.f, r.width() - 8.f, true), color, 0);

        break;
    }
    case Control::Button:
    {
        switch (control.id)
        {
        case IdPresetPrev:
        case IdPresetNext:
            p.setColor(hot ? ButtonHover : Button);
            c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
            DrawIcon(c, control.id == IdPresetPrev ? Icon::Left : Icon::Right, r.centerX(), r.centerY(), 4.f, TextDim);
            break;
        case IdBrowser:
        {
            p.setColor(control.on ? Alpha(Accent, 0.22f) : hot ? ButtonHover : Button);
            c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
            const ViewSettings &v { m_plugin.view };
            const std::string category { v.preset >= 0 ? Presets()[size_t(v.preset)].category : std::string("Init") };
            const std::string name { v.presetName + (v.edited ? " *" : "") };
            const SkFont small { Font(9.f, true) };
            Text(c, Upper(category), r.left() + 10.f, r.centerY() + 3.5f, small, TextDim);
            const float nx { r.left() + 18.f + TextWidth(Upper(category), small) };
            Text(c, name, nx, r.centerY() + 4.5f, Fitting(name, 13.f, r.right() - 22.f - nx, true), TextBright);
            DrawIcon(c, Icon::Down, r.right() - 11.f, r.centerY(), 3.f, TextDim);
            break;
        }
        case IdGenPower:
        case IdFilterPower:
        {
            p.setColor(control.on ? control.color : hot ? ButtonHover : Button);
            c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
            Text(c, control.name, r.centerX(), r.centerY() + 4.5f, Font(12.f, true), control.on ? 0xFF15171A : TextDim, 0);
            break;
        }
        default:
            p.setColor(control.on ? Alpha(control.color, 0.22f) : hot ? ButtonHover : Button);
            c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
            Text(c, control.name, r.centerX(), r.centerY() + 4.f, Font(11.f, true), control.on ? control.color : TextBright, 0);
            break;
        }

        break;
    }
    case Control::Drawbar:
    {
        // The slot, then the bar pulled out of it (down: louder), its number on the handle
        p.setColor(0xFF0D0E10);
        c.drawRRect(SkRRect::MakeRectXY(r, 3.f, 3.f), p);
        const float norm { float(value) };
        const float out { 10.f + norm * (r.height() - 24.f) };
        const SkRect bar { SkRect::MakeLTRB(r.left() + 2.f, r.top() + 1.f, r.right() - 2.f, r.top() + out) };

        for (int mark = 1; mark <= 8; mark++)
        {
            const float y { r.top() + 10.f + float(mark) / 8.f * (r.height() - 24.f) };
            p.setColor(0x18FFFFFF);
            c.drawRect(SkRect::MakeLTRB(r.left() + 3.f, y - 0.5f, r.right() - 3.f, y + 0.5f), p);
        }

        p.setColor(Alpha(control.color, hot ? 1.f : 0.85f));
        c.drawRRect(SkRRect::MakeRectXY(bar, 2.f, 2.f), p);
        const SkRect handle { SkRect::MakeLTRB(r.left(), bar.bottom() - 2.f, r.right(), bar.bottom() + 12.f) };
        p.setColor(control.color);
        c.drawRRect(SkRRect::MakeRectXY(handle, 3.f, 3.f), p);
        const bool light { SkColorGetR(control.color) > 0x80 };
        Text(c, Format("%.0f", std::round(norm * 8.0)), handle.centerX(), handle.centerY() + 3.5f, Font(9.f, true),
             light ? 0xFF2A2A2E : 0xFFE8E4DA, 0);
        Text(c, control.name, r.centerX(), r.bottom() + 12.f, Fitting(control.name, 8.5f, r.width() + 6.f, true), TextDim, 0);
        break;
    }
    case Control::Slider:
    {
        // Bipolar: filled from the middle
        const SkRect track { SkRect::MakeLTRB(r.left(), r.centerY() - 2.f, r.right() - 46.f, r.centerY() + 2.f) };
        p.setColor(0xFF0D0E10);
        c.drawRRect(SkRRect::MakeRectXY(track.makeOutset(0.f, 1.f), 3.f, 3.f), p);
        const float norm { float(Norm(control.param, value)) };
        const float x { track.left() + norm * track.width() }, mid { track.centerX() };
        p.setColor(Alpha(control.color, control.dim ? 0.3f : 0.9f));
        c.drawRect(SkRect::MakeLTRB(std::min(x, mid), track.top(), std::max(x, mid), track.bottom()), p);
        p.setColor(0x40FFFFFF);
        c.drawRect(SkRect::MakeLTRB(mid - 0.5f, track.top() - 3.f, mid + 0.5f, track.bottom() + 3.f), p);
        p.setColor(hot ? TextBright : 0xFFC4C8CF);
        c.drawCircle(x, track.centerY(), hot ? 5.5f : 4.5f, p);
        Text(c, ValueText(m_plugin.params, control.param, value), r.right(), r.centerY() + 3.5f, Font(10.f),
             control.dim ? TextFaint : TextBright, 1);
        break;
    }
    case Control::Wheel:
        break;
    }
}

void Canvas::drawWheel(SkCanvas &c, const Control &control, bool hot)
{
    const SkRect r { control.rect };
    const bool pitch { control.id == IdPitchWheel };
    const float value { pitch ? m_bend * 0.5f + 0.5f : m_mod };
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(0xFF0B0C0E);
    c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);

    // The wheel: ridges that move with it, lit where it is
    const SkRect w { r.makeInset(3.f, 3.f) };
    p.setAlphaf(1.f);
    p.setShader(Vertical(w.top(), w.bottom(), 0xFF2E3238, 0xFF1A1C20));
    c.drawRRect(SkRRect::MakeRectXY(w, 4.f, 4.f), p);
    p.setShader(nullptr);
    const float y { w.bottom() - value * w.height() };

    for (int i = -6; i <= 6; i++)
    {
        const float ry { y + float(i) * 7.f };

        if (ry > w.top() + 2.f && ry < w.bottom() - 2.f)
        {
            p.setColor(0x14FFFFFF);
            c.drawRect(SkRect::MakeLTRB(w.left() + 2.f, ry, w.right() - 2.f, ry + 1.f), p);
        }
    }

    p.setColor(hot ? TextBright : Alpha(Accent, 0.9f));
    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(w.left() + 1.f, y - 3.f, w.right() - 1.f, y + 3.f), 2.f, 2.f), p);
    Text(c, control.name, r.centerX(), r.bottom() + 11.f, Font(8.f, true), TextDim, 0);
}

void Canvas::drawEnvelope(SkCanvas &c)
{
    const SkRect &r { m_envGraph };

    if (r.isEmpty())
        return;

    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(0xFF111316);
    c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);

    const double a { get(Param::Env(m_env, EP::Attack)) }, d { get(Param::Env(m_env, EP::Decay)) }, s { get(Param::Env(m_env, EP::Sustain)) };
    const double rel { get(Param::Env(m_env, EP::Release)) };
    const double ac { get(Param::Env(m_env, EP::AttackCurve)) }, dc { get(Param::Env(m_env, EP::DecayCurve)) };

    // The times shown on a square root scale, the sustain a fixed stretch
    const double wa { std::sqrt(a) + 0.02 }, wd { std::sqrt(d) + 0.02 }, wr { std::sqrt(rel) + 0.02 }, ws { 0.6 };
    const double total { wa + wd + ws + wr };
    const SkRect g { r.makeInset(8.f, 10.f) };
    auto X = [&](double t) { return g.left() + float(t / total) * g.width(); };
    auto Y = [&](double v) { return g.bottom() - float(std::clamp(v, 0.0, 1.0)) * g.height(); };

    // As the engine's: exponential segments with these overshoot ratios
    const double ra { 0.3 * std::pow(10.0, -ac * 1.5) }, rd { std::pow(10.0, -3.0 - 1.5 * dc) };
    auto attack = [&](double t) { return (1.0 + ra) * (1.0 - std::pow(ra / (1.0 + ra), t)); };
    auto fall = [&](double t) { return (1.0 + rd) * std::pow(rd / (1.0 + rd), t) - rd; };

    SkPathBuilder line, fill;
    line.moveTo(X(0.0), Y(0.0));
    constexpr int Steps { 40 };

    for (int i = 1; i <= Steps; i++)
        line.lineTo(X(wa * i / Steps), Y(attack(double(i) / Steps)));

    for (int i = 1; i <= Steps; i++)
        line.lineTo(X(wa + wd * i / Steps), Y(s + (1.0 - s) * fall(double(i) / Steps)));

    line.lineTo(X(wa + wd + ws), Y(s));

    for (int i = 1; i <= Steps; i++)
        line.lineTo(X(wa + wd + ws + wr * i / Steps), Y(s * fall(double(i) / Steps)));

    const SkPath path { line.detach() };
    fill.addPath(path);
    fill.lineTo(X(total), Y(0.0));
    fill.close();
    p.setColor(Alpha(EnvColor, 0.14f));
    c.drawPath(fill.detach(), p);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1.6f);
    p.setColor(EnvColor);
    c.drawPath(path, p);
    p.setStyle(SkPaint::kFill_Style);

    // Where the newest voice is
    const float now { m_plugin.engine.envNow[m_env].load(std::memory_order_relaxed) };

    if (now > 0.001f)
    {
        p.setColor(Alpha(TextBright, 0.8f));
        c.drawRect(SkRect::MakeLTRB(g.left() - 6.f, Y(now) - 0.75f, g.left() - 2.f, Y(now) + 0.75f), p);
    }

    p.setColor(0x30FFFFFF);
    c.drawRect(SkRect::MakeLTRB(X(wa + wd), g.top(), X(wa + wd) + 1.f, g.bottom()), p);
    c.drawRect(SkRect::MakeLTRB(X(wa + wd + ws), g.top(), X(wa + wd + ws) + 1.f, g.bottom()), p);
}

void Canvas::drawLfo(SkCanvas &c, int l, SkRect r)
{
    if (r.isEmpty())
        return;

    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(0xFF111316);
    c.drawRRect(SkRRect::MakeRectXY(r, 5.f, 5.f), p);
    p.setColor(0x14FFFFFF);
    c.drawRect(SkRect::MakeLTRB(r.left() + 4.f, r.centerY() - 0.5f, r.right() - 4.f, r.centerY() + 0.5f), p);

    const int shape { int(get(Param::Lfo(l, LP::Shape))) };
    const double phase0 { get(Param::Lfo(l, LP::Phase)) }, smooth { get(Param::Lfo(l, LP::Smooth)) };
    const SkRect g { r.makeInset(8.f, 9.f) };

    // Two cycles; the random ones from a fixed seed
    auto value = [&](double t) -> double {
        const double ph { t - std::floor(t) };

        switch (shape)
        {
        case 0: return std::sin(2.0 * Pi * ph);
        case 1: return ph < 0.25 ? ph * 4.0 : ph < 0.75 ? 2.0 - ph * 4.0 : ph * 4.0 - 4.0;
        case 2: return ph * 2.0 - 1.0;
        case 3: return 1.0 - ph * 2.0;
        case 4: return ph < 0.5 ? 1.0 : -1.0;
        default:
        {
            static const double steps[8] { 0.6, -0.3, 0.9, -0.8, 0.1, -0.5, 0.75, -0.1 };
            const int i { int(std::floor(t * 2.0)) & 7 };

            if (shape == 5)
                return steps[i];

            const double u { t * 2.0 - std::floor(t * 2.0) };
            const double k { 0.5 - 0.5 * std::cos(Pi * u) };
            return steps[i] + (steps[(i + 1) & 7] - steps[i]) * k;
        }
        }
    };

    SkPathBuilder wave;
    constexpr int Steps { 160 };
    double smoothed { value(phase0) };

    for (int i = 0; i <= Steps; i++)
    {
        const double t { phase0 + 2.0 * i / Steps };
        smoothed += (value(t) - smoothed) * (1.0 - smooth * 0.93);
        const float x { g.left() + float(i) / Steps * g.width() }, y { g.centerY() - float(smoothed) * g.height() * 0.5f };

        if (i == 0)
            wave.moveTo(x, y);
        else
            wave.lineTo(x, y);
    }

    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1.6f);
    p.setColor(LfoColor);
    c.drawPath(wave.detach(), p);
    p.setStyle(SkPaint::kFill_Style);

    // Its value now
    const float now { std::clamp(m_plugin.engine.lfoNow[l].load(std::memory_order_relaxed), -1.f, 1.f) };
    p.setColor(TextBright);
    c.drawCircle(g.right() + 3.f, g.centerY() - now * g.height() * 0.5f, 2.5f, p);
}

void Canvas::drawKeyboard(SkCanvas &c)
{
    const SkRect r { keyboard() };
    const Engine &engine { m_plugin.engine };
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(0xFF0B0C0E);
    c.drawRect(SkRect::MakeLTRB(r.left() - 2.f, r.top() - 3.f, r.right() + 2.f, r.bottom() + 1.f), p);

    for (int pass = 0; pass < 2; pass++)
        for (int k = firstKey(); k <= lastKey(); k++)
        {
            if (IsBlack(k) != (pass == 1))
                continue;

            const SkRect key { keyRect(k) };
            const bool down { engine.keyHeld[k].load(std::memory_order_relaxed) || k == m_playing };
            const float glow { std::clamp(std::sqrt(m_level[k]) * 1.5f, 0.f, 1.f) };

            if (pass == 0)
            {
                const SkRect body { SkRect::MakeLTRB(key.left() + 0.5f, key.top(), key.right() - 0.5f, key.bottom() - (down ? 1.f : 0.f)) };
                p.setAlphaf(1.f); // A shader is drawn at the paint's alpha
                p.setShader(Vertical(body.top(), body.bottom(), down ? 0xFFCFD3DA : 0xFFF2F3F5, down ? 0xFFB9BEC6 : 0xFFDDE0E5));
                c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(body.left(), body.top() - 3.f, body.right(), body.bottom()), 3.f, 3.f), p);
                p.setShader(nullptr);

                if (glow > 0.01f)
                {
                    p.setColor(Alpha(Accent, glow * 0.75f));
                    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(body.left() + 1.5f, body.bottom() - 5.f - body.height() * 0.3f * glow,
                                                                     body.right() - 1.5f, body.bottom() - 2.f), 2.f, 2.f), p);
                }

                if (k == m_hoverKey)
                {
                    p.setColor(0x12000000);
                    c.drawRect(body, p);
                }

                if (k % 12 == 0)
                    Text(c, Format("C%.0f", k / 12 - 1), key.centerX(), body.bottom() - 8.f, Font(8.f, true), 0xFF8C9099, 0);
            }
            else
            {
                p.setAlphaf(1.f);
                p.setShader(Vertical(key.top(), key.bottom(), down ? 0xFF2A2D33 : 0xFF3A3E45, down ? 0xFF101113 : 0xFF17181B));
                c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(key.left(), key.top() - 3.f, key.right(), key.bottom()), 2.5f, 2.5f), p);
                p.setShader(nullptr);

                if (glow > 0.01f)
                {
                    p.setColor(Alpha(Accent, glow * 0.9f));
                    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(key.left() + 2.f, key.bottom() - 4.f - key.height() * 0.35f * glow,
                                                                     key.right() - 2.f, key.bottom() - 3.f), 1.5f, 1.5f), p);
                }

                if (k == m_hoverKey)
                {
                    p.setColor(0x16FFFFFF);
                    c.drawRect(key, p);
                }
            }
        }

    c.drawRect(SkRect::MakeLTRB(r.left(), r.top(), r.right(), r.top() + 8.f), [&] {
        SkPaint shade;
        shade.setShader(Vertical(r.top(), r.top() + 8.f, 0x50000000, 0x00000000));
        return shade;
    }());

    // Where the computer's keys play
    const int typed { 60 + m_octave * 12 };

    if (typed >= firstKey() && typed <= lastKey())
    {
        const SkRect k { keyRect(typed) };
        p.setColor(Alpha(Accent, 0.7f));
        c.drawRect(SkRect::MakeLTRB(k.left() + 3.f, k.bottom() + 2.f, k.right() - 3.f, k.bottom() + 4.f), p);
    }
}

/* --------------------------------------------- Editing ------------------------------------------- */

int Canvas::controlAt(SkPoint p) const noexcept
{
    // The last made is on top
    for (size_t i = m_controls.size(); i-- > 0;)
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

std::string Canvas::destName(int dest) const
{
    const std::vector<Dest> &dests { Dests() };

    if (dest < 0 || dest >= int(dests.size()))
        return {};

    const Dest &d { dests[size_t(dest)] };

    // A generator's control: by what its type calls it
    if (d.kind == Dest::Param)
        if (const int g { GenOf(d.index) }; g >= 0)
        {
            const int part { GenPartOf(d.index) };

            if (part >= GP::X0 && part < GP::Op0)
            {
                const char *name { XInfo(genType(g), part - GP::X0).name };
                return std::string(1, char('A' + g)) + " " + (name[0] ? name : "Control " + std::to_string(part - GP::X0 + 1));
            }
        }

    return d.name;
}

std::string Canvas::selectText(int param) const
{
    const double value { get(param) };

    if (IsSlotDest(param))
        return destName(int(value));

    if (const int g { GenOf(param) }; g >= 0 && GenPartOf(param) == GP::Model)
    {
        const std::vector<std::string> &models { ModelNames(genType(g)) };
        const size_t m { size_t(std::max(0.0, value)) };
        return m < models.size() ? models[m] : std::string();
    }

    return ValueText(m_plugin.params, param, value);
}

void Canvas::openSelect(const Control &control)
{
    const int param { control.param };
    const int current { int(get(param)) };
    std::vector<Menu::Item> items;

    if (IsSlotDest(param))
    {
        // By where they act, what doesn't apply left out
        const std::vector<Dest> &dests { Dests() };
        std::string group;

        for (size_t i = 0; i < dests.size(); i++)
        {
            const Dest &d { dests[i] };
            std::string name;

            if (d.kind == Dest::Param)
            {
                const int at { d.index };
                const int g { GenOf(at) };

                if (g >= 0)
                {
                    const GenType type { genType(g) };
                    const int part { GenPartOf(at) };
                    name = std::string("Generator ") + char('A' + g);

                    if (int(i) != current
                        && (type == GenType::Off || (part >= GP::X0 && part < GP::Op0 && !XInfo(type, part - GP::X0).name[0])
                            || (part >= GP::Op0 && type != GenType::FM)))
                        continue;
                }
                else if (at < Param::EnvBase)
                    name = "Filters";
                else if (at < Param::LfoBase)
                    name = "Envelopes";
                else
                    name = "LFOs";
            }
            else if (d.kind == Dest::GenPitch)
            {
                name = std::string("Generator ") + char('A' + d.index);

                if (genType(d.index) == GenType::Off && int(i) != current)
                    continue;
            }
            else
                name = "Voice";

            if (name != group)
            {
                if (!group.empty())
                    items.push_back(Menu::Separator());

                items.push_back(Menu::Header(name));
                group = name;
            }

            items.push_back(Menu::Entry(destName(int(i)), int(i), int(i) == current));
        }
    }
    else
    {
        std::vector<std::string> names;
        const int g { GenOf(param) };

        if (g >= 0 && GenPartOf(param) == GP::Model)
            names = ModelNames(genType(g));
        else
            names = Info(param).names;

        const std::string &module { Info(param).name };
        items.push_back(Menu::Header(module));

        for (size_t i = 0; i < names.size(); i++)
        {
            // The generator types: the synthetic ones, then the physical models
            if (g >= 0 && GenPartOf(param) == GP::Type && (i == size_t(GenType::String) || i == size_t(GenType::Noise)))
                items.push_back(Menu::Separator());

            items.push_back(Menu::Entry(names[i], int(i), int(i) == current));
        }
    }

    openMenu(std::move(items), control.rect, [this, param](int value) {
        const int g { GenOf(param) };

        if (g >= 0 && GenPartOf(param) == GP::Type)
            setGenType(g, value);
        else
            change(param, value);
    });
}

void Canvas::change(int param, double value)
{
    m_plugin.change(param, value);
    edited();
}

void Canvas::commit(const std::vector<double> &before)
{
    for (int i = 0; i < Param::Count; i++)
        if (get(i) != before[size_t(i)])
        {
            m_plugin.begin(i);
            m_plugin.set(i, get(i));
            m_plugin.end(i);
        }

    edited();
}

void Canvas::setGenType(int g, int type)
{
    if (type == int(genType(g)))
        return;

    std::vector<double> before(static_cast<size_t>(Param::Count));

    for (int i = 0; i < Param::Count; i++)
        before[size_t(i)] = get(i);

    // The new type's controls at their defaults
    m_plugin.params.set(Param::Gen(g, GP::Type), type);
    ApplyTypeDefaults(m_plugin.params, g);
    m_op[g] = 0;

    if (type != int(GenType::Off))
        m_lastType[g] = type;

    commit(before);
}

void Canvas::loadPreset(int index)
{
    m_plugin.loadPreset(index);

    for (int g = 0; g < Gens; g++)
    {
        m_op[g] = 0;

        if (genType(g) != GenType::Off)
            m_lastType[g] = int(genType(g));
    }

    if (index >= 0)
        m_category = Presets()[size_t(index)].category;

    redraw();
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

void Canvas::wheel(int id, float y, const SkRect &r) noexcept
{
    const float v { std::clamp((r.bottom() - 3.f - y) / (r.height() - 6.f), 0.f, 1.f) };

    if (id == IdModWheel)
    {
        m_mod = v;
        m_plugin.engine.uiController(1, v);
    }
    else
    {
        m_bend = v * 2.f - 1.f;
        m_plugin.engine.uiPitchBend(m_bend);
    }
}

void Canvas::action(const Control &control)
{
    const int count { int(Presets().size()) };

    switch (control.id)
    {
    case IdPresetPrev: loadPreset(m_plugin.view.preset <= 0 ? count - 1 : m_plugin.view.preset - 1); break;
    case IdPresetNext: loadPreset(m_plugin.view.preset >= count - 1 ? 0 : m_plugin.view.preset + 1); break;
    case IdBrowser: m_browser = !m_browser; break;
    case IdPage:
        m_plugin.view.page = control.data;
        m_browser = false;
        break;
    case IdGenPower:
    {
        const int g { control.data };
        setGenType(g, genType(g) == GenType::Off ? m_lastType[g] : int(GenType::Off));
        break;
    }
    case IdFilterPower:
    {
        const int f { control.data }, param { Param::Filter(f, FP::Type) };
        const int type { int(get(param)) };

        if (type != int(FilterType::Off))
            m_lastFilter[f] = type;

        change(param, type == int(FilterType::Off) ? m_lastFilter[f] : int(FilterType::Off));
        break;
    }
    case IdEnvTab: m_env = control.data; break;
    case IdOp: m_op[control.data / Ops] = control.data % Ops; break;
    case IdCategory:
    {
        std::vector<std::string> categories;

        for (const Preset &p : Presets())
            if (std::find(categories.begin(), categories.end(), p.category) == categories.end())
                categories.push_back(p.category);

        m_category = categories[size_t(control.data)];
        break;
    }
    case IdPreset: loadPreset(control.data); break;
    case IdInit: loadPreset(-1); break;
    default: break;
    }

    redraw();
}

void Canvas::press(const Control &control, SkPoint p)
{
    if (control.kind == Control::Wheel)
    {
        m_drag = Drag::Wheel;
        m_dragged = control;
        wheel(control.id, p.y(), control.rect);
        grabPointer(true);
        return;
    }

    if (control.drags())
    {
        if (doubleClick())
        {
            change(control.param, Info(control.param).def);
            redraw();
            return;
        }

        m_drag = Drag::Control;
        m_dragged = control;
        m_fine.start(p);
        m_dragNorm = Norm(control.param, get(control.param));

        // A drawbar or a slider: where it's pressed
        if (control.kind == Control::Slider)
        {
            const SkRect track { SkRect::MakeLTRB(control.rect.left(), 0.f, control.rect.right() - 46.f, 0.f) };

            if (p.x() <= track.right())
                m_dragNorm = std::clamp(double((p.x() - track.left()) / track.width()), 0.0, 1.0);
        }

        m_plugin.begin(control.param);

        if (control.kind == Control::Slider)
            m_plugin.set(control.param, Value(control.param, m_dragNorm));

        edited();
        grabPointer(true);
        redraw();
        return;
    }

    switch (control.kind)
    {
    case Control::Select: openSelect(control); break;
    case Control::Toggle: change(control.param, get(control.param) > 0.5 ? 0.0 : 1.0); break;
    default: action(control); break;
    }

    redraw();
}

/* ---------------------------------------------- Input -------------------------------------------- */

void Canvas::pointerMoveEvent(const CZPointerMoveEvent &e)
{
    AKCanvas::pointerMoveEvent(e);
    arrange();
    const SkPoint p { pointerPos() };
    const SkPoint by { m_fine.move(p, Shift()) };

    switch (m_drag)
    {
    case Drag::Control:
    {
        const Control &d { m_dragged };
        double norm;

        if (d.kind == Control::Drawbar)
            norm = m_dragNorm + double(by.y() / (d.rect.height() - 24.f));
        else if (d.kind == Control::Slider)
            norm = m_dragNorm + double(by.x() / std::max(20.f, d.rect.width() - 46.f));
        else
            norm = m_dragNorm + double(m_fine.travel()) / 200.0;

        m_plugin.set(d.param, Value(d.param, norm));
        redraw();
        return;
    }
    case Drag::Wheel:
        wheel(m_dragged.id, p.y(), m_dragged.rect);
        redraw();
        return;
    case Drag::Keys:
    {
        double velocity { 0.7 };
        const int key { keyAt(p, &velocity) };

        if (key >= 0)
            play(key, velocity);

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

        if (m_drag == Drag::Control)
            m_plugin.end(m_dragged.param);
        else if (m_drag == Drag::Wheel && m_dragged.id == IdPitchWheel)
        {
            // It springs back
            m_bend = 0.f;
            m_plugin.engine.uiPitchBend(0.0);
        }
        else if (m_drag == Drag::Keys)
            play(-1, 0.0);

        m_drag = Drag::None;
        m_dragged = {};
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
        const Control control { m_controls[size_t(index)] }; // press() can rebuild them
        press(control, p);
        return;
    }

    double velocity { 0.7 };

    if (const int key { keyAt(p, &velocity) }; key >= 0)
    {
        m_drag = Drag::Keys;
        play(key, velocity);
        grabPointer(true);
        redraw();
        return;
    }

    // Outside the browser's lists: it closes
    if (m_browser && main().contains(p.x(), p.y()))
    {
        bool inside { false };

        for (const Panel &panel : m_panels)
            inside |= panel.rect.contains(p.x(), p.y());

        if (!inside)
        {
            m_browser = false;
            redraw();
        }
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
    const int index { controlAt(p) };

    if (index < 0)
        return;

    const Control &control { m_controls[size_t(index)] };

    if (control.drags() && control.param >= 0)
    {
        const ParamInfo &info { Info(control.param) };
        double value;

        // Stepped ones a step at a time
        if (info.stepped)
            value = get(control.param) + (steps > 0 ? 1.0 : -1.0);
        else
            value = Value(control.param, Norm(control.param, get(control.param)) + steps * (Shift() ? 0.002 : 0.02));

        change(control.param, value);
    }
    else if (control.kind == Control::Select && !IsSlotDest(control.param))
    {
        const int g { GenOf(control.param) };
        const double value { get(control.param) + (steps > 0 ? -1.0 : 1.0) };

        if (g >= 0 && GenPartOf(control.param) == GP::Type)
            setGenType(g, int(std::clamp(value, 0.0, double(int(GenType::Count) - 1))));
        else if (g >= 0 && GenPartOf(control.param) == GP::Model)
            change(control.param, std::clamp(value, 0.0, double(ModelNames(genType(g)).size()) - 1.0));
        else
            change(control.param, value);
    }

    redraw();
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

    if (e.code == KEY_ESC)
    {
        if (e.isPressed)
        {
            m_menu.close();
            m_browser = false;
            redraw();
        }

        return;
    }

    // The computer's keys play, Z and X move them an octave
    if (!e.isPressed)
    {
        if (const auto it { m_typing.find(e.code) }; it != m_typing.end())
        {
            m_plugin.engine.uiNote(it->second, 0.0);
            m_typing.erase(it);
        }

        return;
    }

    if (m_typing.contains(e.code))
        return; // Held: repeated

    if (e.code == KEY_Z || e.code == KEY_X)
    {
        m_octave = std::clamp(m_octave + (e.code == KEY_X ? 1 : -1), -4, 4);
        redraw();
        return;
    }

    for (size_t i = 0; i < std::size(QwertyKeys); i++)
        if (uint32_t(QwertyKeys[i]) == e.code)
        {
            const int key { 60 + m_octave * 12 + int(i) };

            if (key >= 0 && key < 128)
            {
                m_typing[e.code] = key;
                m_plugin.engine.uiNote(key, 0.75);
            }

            return;
        }
}

}
