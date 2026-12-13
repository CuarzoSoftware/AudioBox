/*
 * AudioBox examples: what their user interfaces share.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Ui.h"

#include <CZ/AK/AKApp.h>
#include <CZ/Core/CZCore.h>
#include <CZ/Core/CZKeymap.h>
#include <CZ/Core/CZMouseSettings.h>
#include <CZ/skia/core/SkFontMgr.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkPathBuilder.h>
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/core/SkTypeface.h>
#include <CZ/skia/effects/SkGradientShader.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace CZ;

namespace AB
{

SkFont Font(float size, bool bold)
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

void Text(SkCanvas &c, const std::string &text, float x, float y, const SkFont &font, SkColor color, int align)
{
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(color);

    if (align >= 0)
        x -= TextWidth(text, font) * (align == 0 ? 0.5f : 1.f);

    c.drawSimpleText(text.data(), text.size(), SkTextEncoding::kUTF8, x, y, font, p);
}

std::string Format(const char *format, double value)
{
    char t[48];
    std::snprintf(t, sizeof(t), format, value);
    return t;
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

SkColor Alpha(SkColor c, float a) noexcept
{
    return SkColorSetA(c, U8CPU(std::clamp(a, 0.f, 1.f) * 255.f));
}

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
    case Icon::Power:
        p.setStrokeWidth(1.6f);
        c.drawArc(SkRect::MakeLTRB(cx - s, cy - s, cx + s, cy + s), -60.f, 300.f, false, p);
        b.moveTo(cx, cy - s * 1.3f);
        b.lineTo(cx, cy - s * 0.15f);
        break;
    }

    c.drawPath(b.detach(), p);
}

void DrawKnob(SkCanvas &c, SkPoint center, float radius, double value, bool bipolar, SkColor color, bool enabled, bool hot)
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

static bool Held(UInt32 a, UInt32 b) noexcept
{
    auto keymap { CZCore::Get()->keymap() };
    return keymap && (keymap->pressedKeys().contains(a) || keymap->pressedKeys().contains(b));
}

bool Shift() noexcept { return Held(KEY_LEFTSHIFT, KEY_RIGHTSHIFT); }
bool Alt() noexcept { return Held(KEY_LEFTALT, KEY_RIGHTALT); }
bool Ctrl() noexcept { return Held(KEY_LEFTCTRL, KEY_RIGHTCTRL); }

bool DoubleClick(uint64_t &last, uint64_t now) noexcept
{
    const bool twice { now - last < CZMouseSettings::DoubleClickMs() };
    last = twice ? 0 : now;
    return twice;
}

/* ---------------------------------------------- Menu --------------------------------------------- */

static constexpr float Row { 22.f }, Gap { 9.f }, Pad { 5.f };

void Menu::open(std::vector<Item> items, SkPoint anchor, bool above, float viewWidth, float viewHeight, std::function<void(int)> pick)
{
    m_items = std::move(items);
    m_pick = std::move(pick);
    m_hover = -1;
    m_open = true;

    const SkFont font { Font(12.f) };
    const float room { std::max(viewHeight - 8.f - 2.f * Pad, Row) };
    float width { 112.f };

    for (const Item &item : m_items)
        width = std::max(width, TextWidth(item.label, font) + 38.f);

    m_rects.assign(m_items.size(), SkRect::MakeEmpty());
    float x { Pad }, y { 0.f }, height { 0.f };
    size_t i { 0 };

    while (i < m_items.size())
    {
        // The section: up to the next separator
        size_t end { i + 1 };
        float sectionHeight { m_items[i].separator ? Gap : Row };

        for (; end < m_items.size() && !m_items[end].separator; end++)
            sectionHeight += Row;

        if (y > 0.f && y + sectionHeight > room)
        {
            x += width + Pad;
            y = 0.f;
        }

        for (size_t k = i; k < end; k++)
        {
            if (m_items[k].separator && y == 0.f)
                continue; // Not at the top of a column

            const float h { m_items[k].separator ? Gap : Row };
            m_rects[k] = SkRect::MakeXYWH(x, Pad + y, width, h);
            y += h;
        }

        height = std::max(height, y);
        i = end;
    }

    const float totalWidth { x + width + Pad }, totalHeight { height + 2.f * Pad };
    const float left { std::clamp(anchor.x(), 4.f, std::max(4.f, viewWidth - totalWidth - 4.f)) };
    float top { above ? anchor.y() - totalHeight - 4.f : anchor.y() + 4.f };
    top = std::clamp(top, 4.f, std::max(4.f, viewHeight - totalHeight - 4.f));
    m_rect = SkRect::MakeXYWH(left, top, totalWidth, totalHeight);

    for (SkRect &r : m_rects)
        if (!r.isEmpty())
            r.offset(left, top);
}

int Menu::at(SkPoint p) const noexcept
{
    if (!contains(p))
        return -1;

    for (size_t i = 0; i < m_items.size(); i++)
        if (m_rects[i].contains(p.x(), p.y()))
            return m_items[i].separator || m_items[i].header || !m_items[i].enabled ? -1 : int(i);

    return -1;
}

bool Menu::hover(SkPoint p) noexcept
{
    const int item { at(p) };

    if (item == m_hover)
        return false;

    m_hover = item;
    return true;
}

void Menu::press(SkPoint p)
{
    const int item { at(p) };
    m_open = false;

    if (item >= 0 && m_pick)
        m_pick(m_items[size_t(item)].id);
}

void Menu::draw(SkCanvas &c, SkColor accent) const
{
    if (!m_open)
        return;

    constexpr SkColor Border { 0x1EFFFFFF }, Bright { 0xFFE4E6EA }, Faint { 0xFF5A5F68 };
    const SkRect r { m_rect };
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(0x80000000);
    c.drawRRect(SkRRect::MakeRectXY(r.makeOffset(0.f, 4.f), 8.f, 8.f), p);
    p.setColor(0xF82A2D33);
    c.drawRRect(SkRRect::MakeRectXY(r, 8.f, 8.f), p);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(Border);
    c.drawRRect(SkRRect::MakeRectXY(r, 8.f, 8.f), p);
    p.setStyle(SkPaint::kFill_Style);

    const SkFont font { Font(12.f) }, header { Font(10.f, true) };

    for (size_t i = 0; i < m_items.size(); i++)
    {
        const Item &item { m_items[i] };
        const SkRect &ir { m_rects[i] };
        const float top { ir.top() };

        if (item.separator)
        {
            if (!ir.isEmpty())
            {
                p.setColor(Border);
                c.drawRect(SkRect::MakeLTRB(ir.left() + 4.f, top + 4.f, ir.right() - 4.f, top + 5.f), p);
            }

            continue;
        }

        if (item.header)
        {
            Text(c, item.label, ir.left() + 8.f, top + 15.f, header, Faint);
            continue;
        }

        if (int(i) == m_hover)
        {
            p.setColor(Alpha(accent, 0.22f));
            c.drawRRect(SkRRect::MakeRectXY(ir, 5.f, 5.f), p);
        }

        if (item.checked)
            DrawIcon(c, Icon::Check, ir.left() + 10.f, ir.centerY(), 4.f, accent);

        Text(c, item.label, ir.left() + 22.f, top + 15.f, font, item.enabled ? Bright : Faint);
    }
}

}
