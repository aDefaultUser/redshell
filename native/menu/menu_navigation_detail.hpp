#pragma once

#include <cmath>

#include "menu_navigation.hpp"

namespace native::menu::navigation_detail {
constexpr float cellWidth = 25.800001f;
constexpr float cellHeight = 30.6f;
constexpr float rootX = 0.7307692766f;
constexpr float rootY = 1.000000119f;

struct Pane {
    float tx, ty, sx = rootX, sy = rootY;

    Pane child(float x, float y, float zoomX = 1, float zoomY = 1) const {
        return {tx + x * sx, ty + y * sy, sx * zoomX, sy * zoomY};
    }

    Vertex project(float x, float y, float u, float v, Color tint = white) const {
        const float px = tx + x * sx;
        const float py = ty + y * sy;
        return {((px * (1.f / 304) * 304 + 304) * (2.f / 640)) - 1, ((py * (1.f / 228) * -228 + 228) * (2.f / 528)) - 1,
                u, v, tint};
    }
};

inline float fixed(float n) { return std::trunc(n * 64) / 64; }

struct Ink {
    Color low;
    Color high;
    int alpha;
};

struct Run {
    const Font& font;
    bool icon = false;

    float scale() const { return cellWidth / font.width; }
    float rise() const { return font.ascent * (cellHeight / font.height); }

    float draw(DrawList& out, char16_t ch, Pane pane, float cursor, float top, Ink ink, float fit = 1.f) const {
        const auto& glyph = font.lookup(ch);
        const auto& sheet = font.sheets.at(glyph.sheet);
        const float left = cursor + scale() * glyph.left;
        const float right = left + scale() * glyph.width;
        const float u0 = float(glyph.x - 1) / sheet.width;
        const float u1 = float(glyph.x - 1 + glyph.width) / sheet.width;
        const float v0 = float(glyph.y - 1) / sheet.height;
        const float v1 = float(glyph.y - 1 + font.cellHeight) / sheet.height;

        auto& q = out.emplace_back();
        q.image = icon ? "font/tt_kart_extension_font.brfnt#" : "font/kart_kanji_font.brfnt#";
        q.image += std::to_string(glyph.sheet);
        q.paint = icon ? Paint::icon : Paint::glyph;
        if (!icon) {
            q.low = ink.low;
            q.high = ink.high;
        }
        q.multiply[3] = ink.alpha;
        const float x0 = fixed(left * fit), x1 = fixed(right * fit);
        const float y0 = fixed(top), y1 = fixed(top - cellHeight);
        q.vertices = {pane.project(x0, y0, u0, v0), pane.project(x1, y0, u1, v0), pane.project(x1, y1, u1, v1),
                      pane.project(x0, y1, u0, v1)};
        return cursor + scale() * glyph.advance;
    }
};

inline void backPlates(DrawList& out, Pane parent, bool retro, float scroll = .75f, int shade = 128) {
    // These panes sit below the crop in the supplied widescreen layout.
    // Keep them in the list so the original drawing order is preserved.
    auto plate = [&](Pane pane, float half, float top, float bottom, int alpha, bool edge) {
        auto& q = out.emplace_back();
        q.image = "button/timg/tt_pattern_chek_bokashi_32x32.tpl";
        q.wrapU = q.wrapV = Wrap::repeat;
        const int edgeAlpha = retro ? 253 : 255;
        q.low = edge ? Color{255, 255, 255, edgeAlpha} : clear;
        q.high = edge ? Color{127, 251, 200, edgeAlpha} : Color{0, 0, 0, 255};
        const float u = edge ? scroll : 0;
        const float width = edge ? 1 : 30;
        const float height = edge ? 2 : 4;
        const Color solid{255, 255, 255, alpha};
        q.vertices = {pane.project(-half, top, u, 0, edge ? solid : Color{255, 0, 0, alpha}),
                      pane.project(half, top, u + width, 0, edge ? solid : Color{212, 10, 10, alpha}),
                      pane.project(half, bottom, u + width, height, edge ? solid : Color{255, 255, 0, alpha}),
                      pane.project(-half, bottom, u, height, edge ? solid : Color{255, 255, 0, alpha})};
    };
    plate(parent.child(-16, -258.56207f), 73, 0, -31, 70, false);
    plate(parent.child(-16, -274.11765f), 75, 17.5f, -17.5f, 200, true);
    plate(parent.child(-16, -274.11765f), 78, 20, -20, shade, false);
}

inline void backText(DrawList& out, Pane pane, const Font& normal, const Font& extension, bool retro,
                     std::u16string_view label, Ink ink) {
    constexpr char16_t arrow = u'\u2190';
    const char16_t icon = retro ? u'\uf043' : u'\uf058';
    const Run text{normal}, button{extension, true};
    float width = normal.lookup(arrow).advance * text.scale() + extension.lookup(icon).advance * button.scale();
    for (char16_t ch : label) width += normal.lookup(ch).advance * text.scale();
    const float top = (cellHeight + text.rise() - button.rise()) * .5f;
    const float buttonTop = cellHeight - top;

    float cursor = text.draw(out, arrow, pane, -.5f * width, top, ink);
    cursor = button.draw(out, icon, pane, cursor, buttonTop, ink);
    for (char16_t ch : label) cursor = text.draw(out, ch, pane, cursor, top, ink);
}
inline void backGlass(DrawList& out, Pane button) {
    auto& glass = out.emplace_back();
    glass.image = "button/timg/tt_glass_waku_180.tpl";
    const auto p = button.child(1, 0);
    glass.vertices = {p.project(-72.5f, 18.5f, 0, 0), p.project(72.5f, 18.5f, 1, 0), p.project(72.5f, -18.5f, 1, 1),
                      p.project(-72.5f, -18.5f, 0, 1)};
}
}  // namespace native::menu::navigation_detail
