#include "menu_thumbs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string_view>

#include "prompt/animation/prompt_animation.hpp"
#include "prompt/fonts/message.hpp"

namespace native::menu {
namespace {
using port::license::Hover;
using prompt::detail::Key;
using prompt::detail::opacity;
using prompt::detail::sample;

struct Box {
    float left, top, right, bottom;
};

struct Transform {
    float x, y, sx, sy;
    Transform moved(float dx, float dy) const { return {dx * sx + x, dy * sy + y, sx, sy}; }
    Transform scaled(float u, float v) const { return {x, y, sx * u, sy * v}; }

    Vertex corner(float px, float py, float u, float v) const {
        float tx = px * sx + x, ty = py * sy + y;
        return {((tx * (1.f / 304)) * 304 + 304) * (2.f / 640) - 1, ((ty * (1.f / 228)) * -228 + 228) * (2.f / 528) - 1,
                u, v};
    }
};

Quad& append(DrawList& dst, const Transform& m, Box b, Box uv, std::string_view image) {
    Quad& q = dst.emplace_back();
    q.image = image;
    q.vertices = {m.corner(b.left, b.top, uv.left, uv.top), m.corner(b.right, b.top, uv.right, uv.top),
                  m.corner(b.right, b.bottom, uv.right, uv.bottom), m.corner(b.left, b.bottom, uv.left, uv.bottom)};
    return q;
}

void tint(Quad& q, Color top, Color bottom) {
    q.vertices[0].tint = q.vertices[1].tint = top;
    q.vertices[2].tint = q.vertices[3].tint = bottom;
}

constexpr Color black{0, 0, 0, 255};
constexpr Color transparentWhite{255, 255, 255, 0};

Quad& pattern(DrawList& dst, const Transform& m, Box bounds, Box uv = {0, 0, 30, 4}) {
    auto& q = append(dst, m, bounds, uv, "button/timg/tt_pattern_chek_bokashi_32x32.tpl");
    q.wrapU = q.wrapV = Wrap::repeat;
    q.high = black;
    return q;
}

struct Pulse {
    float minimum, maximum, initialSlope, finalSlope;
    float at(float frame, bool selecting) const {
        if (selecting) return sample(frame + 3, {2, minimum, 0}, {3, minimum, initialSlope});
        if (frame <= 0) return minimum;
        Key a{0, minimum, initialSlope}, b{20, maximum, 0}, c{46, minimum, 0}, d{66, maximum, 0},
            e{92, minimum, finalSlope};
        if (frame < 20) return sample(frame, a, b);
        if (frame < 46) return sample(frame, b, c);
        if (frame < 66) return sample(frame, c, d);
        return sample(frame, d, e);
    }
};

// The three button layouts use different crop widths, rim widths and highlight curves.
struct Shape {
    float halfWidth, scaleX;
    Pulse x, y;
};
constexpr Shape one{99,
                    1.15f,
                    {.6181568503f, .6200197339f, .00008870874444f, -.00007164936687f},
                    {.5066040754f, .5078729391f, .00006042208042f, -.00004880244887f}};
constexpr Shape three{35,
                      1.05f,
                      {.1926580369f, .2096376121f, .000808551209f, -.00065306056f},
                      {.4608856142f, .4718937874f, .000524198753f, -.00042339129f}};
constexpr Shape two{51,
                    1.17f,
                    {.3047491908f, .3060477674f, .0000618369813f, -.0000499452544f},
                    {.4658539295f, .4708988070f, .000240232257f, -.000194033753f}};

struct Style {
    float scale = .9f, glow = -1, click = 0, hover = 0;
    int scroll = 30;
    bool selecting = false;
    Color ink{10, 150, 210, 0};
};
Style style(Hover tween, unsigned scroll, unsigned flash, int sinceClick) {
    Style s;
    s.scroll = scroll;
    s.click = float(sinceClick + 1);
    s.hover = s.click > 0 ? s.click : float(flash);
    constexpr Color active{140, 105, 20, 0};
    const float frame = tween.frame;
    if (tween.state == Hover::State::selecting) {
        s.scale = sample(frame, {0, .9f, .0333333425f}, {3, 1, 0});
        constexpr float slopes[]{43.333332062f, -15, -63.33333206f};
        for (int i = 0; i < 3; i++)
            s.ink[i] = opacity(sample(frame, {0, float(s.ink[i]), 0}, {3, float(active[i]), slopes[i]}));
        s.glow = frame - 3;
        s.selecting = true;
    } else if (tween.state == Hover::State::selected) {
        s.scale = 1;
        s.ink = active;
        s.glow = frame;
    } else if (tween.state == Hover::State::releasing) {
        s.scale = sample(frame, {0, 1, 0}, {5, .9f, -.02000000514f});
        for (int i = 0; i < 3; i++) {
            const float slope = (s.ink[i] - active[i]) / 5.f;
            s.ink[i] = opacity(sample(frame, {0, float(active[i]), slope}, {5, float(s.ink[i]), slope}));
        }
    }
    return s;
}

Transform placement(const PageFrame& f, bool retro, unsigned panel, unsigned slot, const Shape& shape, float scale) {
    constexpr float root = 1.000000119f, outer = .9f;
    const bool lower = panel >= 2;
    const float center = panel == 0 ? -135 : panel == 2 ? (retro ? 0 : -135) : 135;
    const float position = panel == 1 ? (float(slot) - 1) * 54 : panel == 2 ? (slot ? 42 : -42) : 0;
    auto phase = [](int ticks) { return .1f * float(std::clamp(ticks, 0, 10)); };
    const int delay = f.enteringBackward ? (lower ? 2 : 4) : (lower ? 3 : 1);
    float shift = (1 - phase(int(f.tick) - delay)) * (f.enteringBackward ? -608 : 608);
    if (f.sinceLeave >= 0)
        shift =
            f.backward ? 608 * phase(f.sinceLeave - (lower ? 0 : 2)) : -608 * phase(f.sinceLeave + (lower ? -1 : 1));
    return {(center + outer * position + outer * shift) * root, ((lower ? -77.f : 85.f) - outer * 18.f) * root,
            outer * (panel == 3 ? 1.17f : shape.scaleX) * root * (608.f / 832) * scale, outer * .93f * root * scale};
}

void movie(DrawList& dst, const Transform& m, const PageFrame& f, unsigned panel, unsigned slot, const Shape& shape) {
    const int start = f.movieStart;
    const float halfHeight = panel == 1 ? 46 : 45;
    const float halfWidth = shape.halfWidth - (panel == 1 ? 2 : 3);
    if (int(f.tick) < start) {
        auto& q = pattern(dst, m, {-halfWidth, halfHeight + .5f, halfWidth, -halfHeight - .5f});
        q.high = white;
        tint(q, {255, 255, 255, 1}, {255, 255, 255, 1});
        return;
    }
    Box uv{};
    switch (panel) {
        case 0:
            uv = {0, 0, .5f, .5f};
            break;
        case 1:
            uv = {float(slot + 3) / 6, 0, float(slot + 4) / 6, .5f};
            break;
        case 2:
            uv = {float(slot) / 4, .5f, float(slot + 1) / 4, 1};
            break;
        default:
            uv = {.5f, .5f, 1, 1};
            break;
    }
    auto& q = append(dst, m, {-halfWidth, halfHeight, halfWidth, -halfHeight}, uv, "movie/top");
    q.paint = Paint::movie;
    const int order = panel == 0 ? 0 : panel == 1 ? 1 + int(slot) : panel == 2 ? 4 + int(slot) : 6;
    const int alpha = std::clamp((int(f.tick) - start + 1 - 7 * order) * 7, 1, 255);
    tint(q, {255, 255, 255, alpha}, {255, 255, 255, alpha});
}

void frame(DrawList& dst, const Transform& m, const Shape& shape, const Style& s, bool retro) {
    const float w = shape.halfWidth;
    const bool multi = w == 35;
    const float h = multi ? 46.5f : 45.5f;
    const float line = multi ? 2 : 3;
    const Box outside{-w - 3, 50, w + 3, -50};
    auto& shadow = pattern(dst, m.moved(.77777791f, -6.99999952f), {-w, 50, w, -50});
    shadow.high[3] = 150;
    tint(shadow, {255, 0, 0, 255}, {255, 255, 0, 255});
    shadow.vertices[1].tint = {212, 10, 10, 255};
    pattern(dst, m, outside);

    const float shift = sample(s.scroll % 199, {0, 0, .025f}, {200, 5, .025f});
    const float u = (.5f + shift) - .5f;
    auto& check = pattern(dst, m, {-w, 48.5f, w, -48.5f}, {u, 0, u + 1, 2});
    check.low = retro ? Color{255, 255, 255, 253} : Color{255, 255, 0, 255};
    check.high = retro ? Color{205, 205, 205, 253} : Color{210, 170, 0, 255};
    const Color patternTint{255, 255, retro ? 255 : 0, 200};
    tint(check, patternTint, patternTint);
    auto& shade = pattern(dst, m, outside);
    tint(shade, {255, 0, 0, 0}, {255, 255, 0, 0});
    shade.vertices[1].tint = {212, 10, 10, 0};

    auto edge = [&](float side) {
        float hx = line * .5f;
        float height = w == 99 && side > 0 ? 43.5f : h;
        auto& q = pattern(dst, m.moved((w - hx) * side, 0), {-hx, height, hx, 0});
        q.low = transparentWhite;
        q.high = white;
        tint(q, clear, {255, 255, 255, 150});
    };
    auto top = [&](float side) {
        bool offset = side > 0 && w == 99;
        float x = offset ? 98.9999771f : side * w;
        float y = w == 99 ? 45.4999809f : h;
        auto& q = pattern(dst, m.moved(x, y), {side > 0 ? -line : 0, 0, side > 0 ? 0 : line, -20});
        tint(q, black, transparentWhite);
    };
    auto bottom = [&](float side) {
        float height = side < 0 && w == 51 ? 20 : 21;
        auto& q = pattern(dst, m.moved(side * w, -h), {side > 0 ? -line : 0, height, side > 0 ? 0 : line, 0});
        tint(q, clear, white);
    };
    if (w == 51) {
        bottom(-1);
        bottom(1);
        top(-1);
        top(1);
        edge(1);
        edge(-1);
    } else {
        edge(-1);
        edge(1);
        top(1);
        top(-1);
        bottom(1);
        bottom(-1);
    }
    auto& shine = append(dst, m.scaled(shape.x.at(s.glow, s.selecting), shape.y.at(s.glow, s.selecting)),
                         {-177, 108, 177, -108}, {0, 0, 1, 1}, "button/timg/tt_movie_pikapika_b.tpl");
    shine.low = {255, 255, 0, 0};
    shine.high = {255, 255, 154, 255};
    float a = s.glow;
    auto alpha = opacity(a < 16   ? sample(a, {-1, 0, 0}, {16, 200, 0})
                         : a < 45 ? sample(a, {16, 200, 0}, {45, 0, 0})
                         : a < 62 ? sample(a, {45, 0, 0}, {62, 200, 0})
                                  : sample(a, {62, 200, 0}, {92, 0, 0}));
    tint(shine, {255, 255, 255, alpha}, {255, 255, 255, alpha});
}

void label(DrawList& dst, const Transform& matrix, const Font& font, char16_t digit, std::u16string_view word,
           float ratio, const Style& s) {
    int width = 0;
    for (const auto c : word) width += font.lookup(c).advance;
    const float sx = std::min(43.f / font.width, 64.f / (width * ratio));
    const float h = 60.f / (1 + ratio);
    auto fixed = [](float x) { return std::trunc(x * 64.f) / 64.f; };
    auto layer = [&](float dx, float dy, float y, Color low, Color high, int alpha) {
        auto m = matrix.moved(-1.111111045f, y).scaled(dx, dy);
        auto glyph = [&](char16_t c, float x, float top, float bot, float size) {
            const auto& g = font.lookup(c);
            const auto& atlas = font.sheets.at(g.sheet);
            const float u = float(g.x - 1) / atlas.width, v = float(g.y - 1) / atlas.height;
            auto& q =
                append(dst, m, {fixed(x + g.left * size), fixed(top), fixed(x + (g.left + g.width) * size), fixed(bot)},
                       {u, v, u + float(g.width) / atlas.width, v + float(font.cellHeight) / atlas.height},
                       "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet));
            q.paint = Paint::glyph;
            q.low = low;
            q.high = high;
            q.multiply[3] = alpha;
        };
        glyph(digit, -font.lookup(digit).advance * sx * .5f, 30, 30 - h, sx);
        float x = -width * .5f * sx * ratio;
        for (auto c : word) {
            glyph(c, x, 30 - h, -30, sx * ratio);
            x += font.lookup(c).advance * sx * ratio;
        }
    };
    constexpr float baseline = -14.444444656f;
    layer(1, 1, -21.111110687f, clear, black, 255);
    layer(1, 1, baseline, s.ink, white, 255);
    const float cx = s.click > 0 ? sample(s.click, {1, 1.84904635f, .0272855274f}, {30, 1, -.02927746f}) : 1;
    const float cy = s.click > 0 ? sample(s.click, {1, .60251343f, .026661055f}, {30, 1, 0}) : 1;
    const int ca = s.click > 0 ? opacity(sample(s.click, {0, 255, -10.2f}, {25, 0, 0})) : 0;
    layer(cx, cy, baseline, {228, 255, 174, 0}, {170, 255, 0, 255}, ca);
    const float hover = s.hover > 0 ? sample(s.hover, {0, 1.056804419f, 0}, {30, 1, 0}) : 1;
    const int ha = s.hover > 0 ? opacity(sample(s.hover, {0, 200, 0}, {30, 0, 0})) : 0;
    layer(hover, hover, baseline, transparentWhite, white, ha);
}
}  // namespace

TopThumbs::TopThumbs(bool retro, const Font& font, std::span<const std::uint8_t> messages)
    : retro_(retro), font_(font) {
    for (unsigned index = 0; index < captions_.size(); ++index) {
        if (messages.empty()) {
            captions_[index] = {char16_t(u'1' + index), index ? u"Players" : u"Player", retro ? .7f : .5f};
            continue;
        }
        // Player numbers occupy one line. The size command scales the second line as a percentage.
        const auto text = readMessage(messages, 0x8fd + index);
        if (text.size() < 7 || text[1] != u'\n' || text[2] != 0x1a || text[3] != 0x800 || text[4] != 0 ||
            text[5] == 0 || text[5] > 100)
            throw std::runtime_error("Invalid top menu player label");
        captions_[index] = {text[0], text.substr(6), float(text[5]) / 100.f};
    }
}

void TopThumbs::Row::advance(const PageFrame& f, unsigned panel, unsigned count) {
    if (f.tick == tick) return;
    auto focused = [&](unsigned slot) { return int(panel) == f.focus && int(slot) == f.subfocus; };
    if (f.tick == 0 || f.tick != tick + 1) {
        *this = Row{};
        for (unsigned slot = 0; slot < count; ++slot) {
            auto& a = animations[slot];
            if (focused(slot)) {
                a.tween = {Hover::State::selected, float((f.tick + 1) % 92)};
                a.scroll = f.tick % 199;
            }
        }
    } else {
        for (unsigned slot = 0; slot < count; ++slot) {
            auto& a = animations[slot];
            const auto before = a.tween.state;
            const bool focus = focused(slot);
            a.tween.advance(focus, 6, 100, 92);
            if (a.tween.state == Hover::State::free)
                a.scroll = 30;
            else if (before != Hover::State::free)
                a.scroll = (a.scroll + 1) % 199;
            if (focus && (before == Hover::State::free || before == Hover::State::releasing))
                a.flash = 1;
            else if (a.flash > 0 && a.flash < 30)
                ++a.flash;
        }
    }
    // Selection sort on the previous order keeps the original ties when a
    // newly highlighted thumbnail overlaps one or more shrinking neighbors.
    auto raised = [&](unsigned i) { return animations[i].tween.state != Hover::State::free; };
    for (auto i = order.begin(); i != order.begin() + count; ++i) {
        auto lowest = std::min_element(i, order.begin() + count, [&](auto a, auto b) { return raised(a) < raised(b); });
        std::iter_swap(i, lowest);
    }
    tick = f.tick;
}

void TopThumbs::draw(DrawList& dst, const PageFrame& f, unsigned panel) const {
    if (panel > 3 || (retro_ && panel == 3)) return;
    const unsigned n = panel == 1 ? 3 : panel == 2 ? 2 : 1;
    const Shape& shape = panel == 1 ? three : panel == 2 ? two : one;
    auto& row = rows_[panel];
    row.advance(f, panel, n);
    for (unsigned i = 0; i < n; i++) {
        const unsigned slot = row.order[i];
        const auto& a = row.animations[slot];
        const int click = int(panel) == f.focus && int(slot) == f.subfocus ? f.sinceClick : -1;
        const auto s = style(a.tween, a.scroll, a.flash, click);
        auto m = placement(f, retro_, panel, slot, shape, s.scale);
        const auto first = dst.size();
        movie(dst, m, f, panel, slot, shape);
        frame(dst, m, shape, s, retro_);
        if (panel != 3) {
            const auto& caption = captions_[slot + (panel == 1 ? 1 : 0)];
            label(dst, m, font_, caption.digit, caption.word, caption.ratio, s);
        }
        const float layer = panel >= 2 ? .05f : 0;
        dst[first].layer = layer + 2;
        dst[first].cutout = i == 0;
        for (auto j = first + 1; j < first + 5; j++) dst[j].layer = layer + 1;
        for (auto j = first + 5; j < first + 11; j++) dst[j].layer = layer + 2.25f;
        dst[first + 11].layer = layer + 2.4f;
        for (auto j = first + 12; j < dst.size(); j++) dst[j].layer = layer + 2.5f;
    }
}

}  // namespace native::menu
