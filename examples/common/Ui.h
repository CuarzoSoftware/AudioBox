/*
 * AudioBox examples: what their user interfaces share (fonts, text, icons, knobs, the pop-up menu,
 * modifier keys). Everything is drawn with Skia into one Kay node per plug-in.
 *
 * Copyright (C) Cuarzo Software. Licensed under the GNU Lesser General Public License 2.1 (see LICENSE).
 */

#pragma once

#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkColor.h>
#include <CZ/skia/core/SkFont.h>
#include <CZ/skia/core/SkPoint.h>
#include <CZ/skia/core/SkRect.h>

#include <functional>
#include <string>
#include <vector>

namespace AB
{

/// Inter (or the default family) at @p size points.
SkFont Font(float size, bool bold = false);
float TextWidth(const std::string &text, const SkFont &font);

/// Text with its baseline at @p y; @p align: -1 left of @p x, 0 centered on it, 1 right of it.
void Text(SkCanvas &c, const std::string &text, float x, float y, const SkFont &font, SkColor color, int align = -1);

/// printf of one number.
std::string Format(const char *format, double value);

/// "120 Hz", "2.50 kHz", "12.0 kHz".
std::string FreqLabel(double hz);

SkColor Alpha(SkColor color, float alpha) noexcept;

/// Small stroked icons (the fonts may lack the glyphs).
enum class Icon { Down, Left, Right, Check, Cross, Power };
void DrawIcon(SkCanvas &c, Icon icon, float cx, float cy, float size, SkColor color);

/**
 * A knob: a 270° ring filled from its start (or from the middle when @p bipolar) up to @p value
 * (0 to 1) in @p color, a body lit from above and a pointer.
 */
void DrawKnob(SkCanvas &c, SkPoint center, float radius, double value, bool bipolar, SkColor color, bool enabled, bool hot);

/* Modifier keys held now */
bool Shift() noexcept;
bool Alt() noexcept;
bool Ctrl() noexcept;

/// Whether a press at @p now (ms) is the second of a double click (and remembers it).
bool DoubleClick(uint64_t &last, uint64_t now) noexcept;

/// A pop-up list drawn over everything. Sections (split by separators) go to new columns when the
/// list doesn't fit the height.
class Menu
{
public:
    struct Item
    {
        std::string label;
        bool checked { false }, header { false }, separator { false }, enabled { true };
        int id { -1 };
    };

    static Item Header(const std::string &label) { return { label, false, true, false, true, -1 }; }
    static Item Separator() { return { "", false, false, true, true, -1 }; }
    static Item Entry(const std::string &label, int id, bool checked = false, bool enabled = true) { return { label, checked, false, false, enabled, id }; }

    /// Opens it at @p anchor (below it, or above it), kept inside a @p width × @p height view.
    void open(std::vector<Item> items, SkPoint anchor, bool above, float width, float height, std::function<void(int)> pick);
    void close() noexcept { m_open = false; }
    bool isOpen() const noexcept { return m_open; }

    /// The item under @p p that can be picked, or -1.
    int at(SkPoint p) const noexcept;
    bool contains(SkPoint p) const noexcept { return m_open && m_rect.contains(p.x(), p.y()); }

    /// The pointer moved: whether the highlighted item changed.
    bool hover(SkPoint p) noexcept;

    /// A press: picks what's under @p p (if anything) and closes.
    void press(SkPoint p);

    void draw(SkCanvas &c, SkColor accent) const;

private:
    std::vector<Item> m_items;
    std::vector<SkRect> m_rects; // Where each item is (a separator that starts a column is empty)
    std::function<void(int)> m_pick;
    SkRect m_rect {};
    int m_hover { -1 };
    bool m_open { false };
};

}
