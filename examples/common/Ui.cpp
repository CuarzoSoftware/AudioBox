/*
 * AudioBox examples: what their user interfaces share.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#include "Ui.h"

#include <CZ/AK/AKDraw.h>
#include <CZ/AK/AKApp.h>
#include <CZ/AK/Nodes/AKKnob.h>
#include <CZ/skia/core/SkFontMgr.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkPathBuilder.h>
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/core/SkTypeface.h>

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
    return AKDraw::TextWidth(text, font);
}

void Text(SkCanvas &c, const std::string &text, float x, float y, const SkFont &font, SkColor color, int align)
{
    AKDraw::DrawText(c, text, x, y, font, color, align < 0 ? AKDraw::Align::Left : align == 0 ? AKDraw::Align::Center : AKDraw::Align::Right);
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
    // Kay's knob, with the pointer's sizes in points
    const float cap { radius - 4.f };
    AKKnob::Style style;
    style.track = 0xFF2A2D33;
    style.fill = color;
    style.capTop = hot ? 0xFF4A4F58 : 0xFF3E424A;
    style.capBottom = 0xFF24272C;
    style.pointer = SK_ColorWHITE;
    style.ringWidth = 3.f;
    style.ringGap = 2.5f;
    style.pointerStart = radius * 0.25f / cap;
    style.pointerEnd = (radius - 7.f) / cap;
    style.bipolar = bipolar;
    style.showsValue = enabled;
    AKKnob::Draw(c, center, radius + 1.5f, float(value), style);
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
