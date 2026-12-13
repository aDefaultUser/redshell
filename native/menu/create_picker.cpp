#include "create_picker.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

#include "prompt/animation/prompt_animation.hpp"

namespace native::menu {
namespace {

using port::license::Hover;
using prompt::detail::opacity;
using prompt::detail::sample;
constexpr float rootX = .7307692766f, rootY = 1.000000119f;
constexpr auto pattern = "button/timg/tt_pattern_chek_bokashi_32x32.tpl";
constexpr auto square = "control/timg/ht_squareWhite_00.tpl";
constexpr auto arrow = "button/timg/tt_yajirushi_type1.tpl";
constexpr Color black{0, 0, 0, 255}, paper{255, 255, 255, 0}, shadow{0, 0, 0, 150};

struct Pane {
    float x, y, sx = rootX, sy = rootY;

    Pane child(float dx, float dy, float scaleX = 1, float scaleY = 1) const {
        return {x + dx * sx, y + dy * sy, sx * scaleX, sy * scaleY};
    }

    Vertex vertex(float px, float py, float u, float v, Color tint) const {
        const float tx = px * sx + x, ty = py * sy + y;
        return {((tx * (1.f / 304)) * 304 + 304) * (2.f / 640) - 1, ((ty * (1.f / 228)) * -228 + 228) * (2.f / 528) - 1,
                u, v, tint};
    }
};

struct Rect {
    float left, top, right, bottom;
};

struct Tint {
    Color tl = white, tr = white, br = white, bl = white;
};

constexpr Rect full{0, 0, 1, 1}, tiles{0, 0, 30, 4};
constexpr Rect center(float w, float h) { return {-w * .5f, h * .5f, w * .5f, -h * .5f}; }
constexpr Tint shade(Color top, Color bottom) { return {top, top, bottom, bottom}; }
constexpr Tint alpha(int a) {
    const Color c{255, 255, 255, a};
    return shade(c, c);
}
constexpr Tint stripe(int a) { return {{255, 0, 0, a}, {212, 10, 10, a}, {255, 255, 0, a}, {255, 255, 0, a}}; }
constexpr Tint rim{{255, 0, 0, 255}, {212, 10, 10, 255}, {84, 84, 0, 255}, {91, 91, 0, 255}};

Quad& picture(DrawList& out, Pane p, Rect r, Color low, Color high, Tint tint = {}, float layer = 0, Rect uv = tiles,
              std::string_view image = pattern) {
    auto& q = out.emplace_back();
    q.image = image;
    q.low = low;
    q.high = high;
    q.layer = layer;
    if (image == pattern) q.wrapU = q.wrapV = Wrap::repeat;
    q.vertices = {p.vertex(r.left, r.top, uv.left, uv.top, tint.tl),
                  p.vertex(r.right, r.top, uv.right, uv.top, tint.tr),
                  p.vertex(r.right, r.bottom, uv.right, uv.bottom, tint.br),
                  p.vertex(r.left, r.bottom, uv.left, uv.bottom, tint.bl)};
    return q;
}

void checker(DrawList& out, Pane p, Rect bounds, bool retro, unsigned phase, bool tab = false, int a = 200) {
    const float u = (sample(phase, {0, 0, .025f}, {200, 5, .025f}) + .5f) - .5f;
    auto& q = picture(out, p, bounds, retro ? Color{255, 255, 255, 253} : Color{255, 255, 0, 255},
                      retro ? Color{205, 205, 205, 253} : Color{210, 170, 0, 255}, alpha(a), 0, {u, 0, u + 1, 2});
    if (!tab) {
        for (unsigned i = 0; i < 4; ++i) {
            q.vertices[i].u = i % 2 ? u : 1 + u;
            q.vertices[i].v = i % 2 ? 0 : 1;
        }
    }
}

void text(DrawList& out, const Font& font, Pane pane, std::u16string_view value, Color low, Color high, int a,
          bool tab) {
    const float scale = (tab ? 31.99999809265f : 30.1f) / font.width;
    float width = 0;
    for (char16_t ch : value) width += font.lookup(ch).advance * scale;
    const auto fixed = [](float n) { return std::trunc(64 * n) / 64; };
    const float halfHeight = fixed(tab ? 18.87f : 17.5f);
    float cursor = 0;
    for (char16_t ch : value) {
        const auto& g = font.lookup(ch);
        const auto& sheet = font.sheets.at(g.sheet);
        const float left = cursor - width * .5f + g.left * scale;
        const Rect bounds{fixed(left), halfHeight, fixed(left + g.width * scale), -halfHeight};
        const Rect uv{float(g.x - 1) / sheet.width, float(g.y - 1) / sheet.height,
                      float(g.x - 1 + g.width) / sheet.width, float(g.y - 1 + font.cellHeight) / sheet.height};
        auto& q = picture(out, pane, bounds, low, high, {}, tab ? 1.5f : 0, uv,
                          "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet));
        q.paint = Paint::glyph;
        q.multiply[3] = a;
        cursor += g.advance * scale;
    }
}

float slide(const PageFrame& frame, int delay) {
    if (frame.sinceLeave >= 0) {
        const int offset = frame.backward ? 5 - delay : delay;
        const int elapsed = std::clamp(frame.sinceLeave + 1 - offset, 0, 10);
        return (frame.backward ? 608.f : -608.f) * (elapsed * .1f);
    }
    const int offset = frame.enteringBackward ? 5 - delay : delay;
    const int elapsed = std::clamp(int(std::min(frame.tick, 16u)) - 1 - offset, 0, 10);
    return (frame.enteringBackward ? -608.f : 608.f) * (1 - elapsed * .1f);
}

float zoom(Hover h, bool tab) {
    switch (h.state) {
        case Hover::State::free:
            return .9f;
        case Hover::State::selected:
            return tab ? 1 : 1.2f;
        case Hover::State::selecting:
            return tab ? sample(h.frame, {0, .9f, .0333333425f}, {3, 1, 0})
                       : sample(h.frame, {0, .9f, .100000024f}, {3, 1.2f, .100000024f});
        case Hover::State::releasing:
            return tab ? sample(h.frame, {0, 1, 0}, {5, .9f, -.0200000051f})
                       : sample(h.frame, {0, 1.2f, -.0600000136f}, {5, .9f, -.0600000136f});
    }
    return .9f;
}

void portrait(DrawList& out, const PageFrame& f, int slot, bool retro, Hover hover, unsigned phase, int glow) {
    const bool bottom = slot == 5;
    const float scale = zoom(hover, false);
    const Pane root{((slot % 5 - 2) * 90.f + slide(f, bottom ? 2 : 1)) * rootY, (bottom ? -50 : 40) * rootY};
    const auto plate = root.child(0, 0, scale, scale);
    const auto x = .00000369548798f, y = .00000852798257f;
    const Color base = f.focus == slot && !retro ? Color{210, 170, 0, 70} : Color{0, 0, 0, 70};
    picture(out, plate.child(x, 0, .95f, .95f), center(74.5f, 75), base, base, {}, 1, full);
    picture(out, plate.child(0, -3), center(73.5f, 70), clear, shadow, stripe(255));
    picture(out, plate.child(x, y), center(75.5f, 74.5f), clear, black, rim);
    checker(out, plate.child(x, y), center(73.5f, 73.5f), retro, phase);
    for (float side : {-36.f, 36.f}) {
        const float upper = side < 0 ? 22.2291698f : 20.375f, lower = side < 0 ? 19.9791698f : 21.0833397f;
        picture(out, plate.child(side, 35.5f), {-.75f, 0, .75f, -upper}, clear, black, shade(black, paper));
        picture(out, plate.child(side, -35.5f), {-.75f, lower, .75f, 0}, clear, black, shade(clear, white));
    }
    picture(out, plate.child(-36, -2), {-.75f, 36, .75f, 0}, paper, white, shade(paper, white));
    picture(out, plate.child(36, -.208333999f, .8f), {-.75f, 35.6666718f, .75f, 0}, paper, white, shade(paper, white));
    picture(out, plate.child(x, .00000852798166f), center(73.5f, 73.5f), clear, black, alpha(0), 1.25f);

    auto image = "mii-guest/" + std::to_string(slot);
    auto face = [&](Pane p, float w, float h, Color low, Color high, int a) {
        picture(out, p, {-w / 2, h, w / 2, 0}, low, high, alpha(a), 2.75f, full, image);
    };
    constexpr float cx = .55555898f;
    face(plate.child(1.77777696f, -34.5f, 1.5f, 1.5f), 50, 46, clear, black, 0);
    face(plate.child(cx, -34.5f, 1.5f, 1.5f), 50, 50, clear, {200, 200, 200, 255}, 255);
    face(plate.child(.555559218f, -35.5f, 1.5f, 1.5f), 50, 50, clear, black, 0);

    // Approval adds a second, wider light to the short highlight on focus.
    const float click = slot == f.focus && f.sinceClick >= 0 ? std::min(30, f.sinceClick + 1) : 30;
    const float sx = sample(click, {1, 2.79008818f, .0272855274f}, {30, 1, -.0617271774f});
    const float sy = sample(click, {1, 2.24422503f, .0272855274f}, {30, 1, -.0429043099f});
    const int shine = opacity(sample(click, {0, 255, -13.4210529f}, {19, 0, 0}));
    face(plate.child(cx, -35.5f, sx, sy), 50, 50, {235, 255, 205, 0}, {240, 255, 210, 255}, shine);
    const float t = std::min(float(glow), click);
    const float size = sample(t, {0, 50.0568047f, 0}, {30, 50, 0});
    const int light = opacity(sample(t, {0, 150, 0}, {30, 0, 0}));
    face(plate.child(cx, -35.5f, 1.5f, 1.5f), size, size, paper, white, light);
}

void namePlate(DrawList& out, const PageFrame& f, bool retro, const Font& font) {
    const Pane pane{slide(f, 5) * rootY, -125 * rootY};
    const Color bar = retro ? Color{230, 230, 230, 253} : Color{232, 212, 0, 255};
    constexpr Color pale{255, 255, 255, 90};
    constexpr float top = 7.05714273f;
    picture(out, pane, center(230, 33), clear, {151, 151, 151, 255}, shade({0, 0, 0, 90}, {107, 107, 107, 90}), 0, full,
            square);
    picture(out, pane.child(113, 0), {-113, 14.5f, 0, -14.5f}, bar, bar, {pale, paper, paper, pale}, 0, full, square);
    picture(out, pane.child(-113, 0), {0, 14.5f, 113, -14.5f}, bar, bar, {paper, pale, pale, paper}, 0, full, square);
    picture(out, pane.child(0, -.25f), {-113, 15, 0, -15}, clear, {255, 255, 255, 30}, alpha(90), 0,
            {.1f, top, 0, top + 7});
    picture(out, pane.child(0, 18), center(230, 2), clear, {136, 136, 136, 255}, shade(paper, pale), 0, full, square);
    picture(out, pane.child(0, -16), center(230, 2), clear, {157, 157, 157, 255}, shade(paper, pale), 0, full, square);
    picture(out, pane.child(1, -16.5f), {-114, 0, 114, -9}, clear, black, shade(pale, paper), 0, full, square);
    picture(out, pane.child(-1, -.25f), {0, 15, 113, -15}, clear, {255, 255, 255, 30}, alpha(90), 0,
            {0, top, .1f, top + 7});
    if (f.focus >= 0 && f.focus < 6) {
        text(out, font, pane, u"Player", clear, black, 255, false);
        text(out, font, pane.child(0, 2), u"Player", clear, white, 255, false);
    }
}

// Single-page lists keep the arrow controls at zero scale.
void pageArrow(DrawList& out, const PageFrame& f, bool retro, bool right) {
    const Pane p{((right ? 250 : -250) + slide(f, right ? 1 : 2)) * rootY, 0, 0, 0};
    constexpr Color base{0, 0, 0, 70};
    picture(out, p, {}, base, base, {}, 1, full);
    picture(out, p, {}, clear, shadow, right ? stripe(255) : Tint{});
    picture(out, p, {}, clear, black, right ? rim : Tint{});
    checker(out, p, {}, retro, 30, false, 255);
    picture(out, p, {}, clear, black, right ? stripe(128) : alpha(128));
    for (int i = 0; i < 6; ++i) {
        if (i / 2 == 1)
            picture(out, p, {}, clear, black, shade(black, paper), 1.25f);
        else if ((i < 2) == right)
            picture(out, p, {}, paper, white, shade(clear, {255, 255, 255, 150}), 1.25f);
        else
            picture(out, p, {}, clear, black, shade(clear, black), 1.25f);
    }
    const Rect uv = right ? Rect{1, 0, 0, 1} : full;
    picture(out, p, {}, clear, black, {{135, 135, 135, 255}, {111, 111, 111, 255}, white, white}, right ? 0 : 1.5f, uv,
            arrow);
    picture(out, p, {}, {252, 255, 209, 0}, {200, 200, 100, 255}, {}, 1.5f, uv, arrow);
    picture(out, p, {}, clear, black, alpha(1), 1.5f, uv, arrow);
    picture(out, p, {}, {211, 255, 147, 0}, white, alpha(0), 1.5f, uv, arrow);
    picture(out, p, {}, paper, white, alpha(0), 1.5f, uv, arrow);
}

Color tabInk(Hover hover, Color off, Color on) {
    if (hover.state == Hover::State::free) return off;
    if (hover.state == Hover::State::selected) return on;
    const bool rising = hover.state == Hover::State::selecting;
    Color result = off;
    for (int i = 0; i < 3; ++i) {
        const float start = rising ? off[i] : on[i], end = rising ? on[i] : off[i];
        const float duration = rising ? 3 : 5, speed = (end - start) / duration;
        result[i] = opacity(sample(hover.frame, {0, start, rising ? 0 : speed}, {duration, end, speed}));
    }
    return result;
}

void sourceTab(DrawList& out, const PageFrame& f, bool retro, const Font& font, std::u16string_view title, int index,
               Hover hover, unsigned phase, int glow, int tabAge, float click) {
    const bool active = index == f.subfocus;
    const int a = active ? std::min(255, 85 * tabAge) : std::max(0, 340 - 85 * tabAge);
    const float scale = zoom(hover, true);
    const Pane root{((index ? 0 : -180) + slide(f, 0)) * rootY, 135 * rootY};
    const auto panel = root.child(0, 0, scale, scale);
    picture(out, panel, center(174, 39), clear, black, stripe(70), 1);
    picture(out, panel.child(.777778029f, -24), center(180, 7), clear, shadow, stripe(255));
    picture(out, panel, center(183, 47), clear, black, stripe(255));
    checker(out, panel, center(180, 45), retro, phase, true);
    picture(out, panel, center(186, 50), clear, black, stripe(0));
    picture(out, panel, center(174, 38), clear, {157, 80, 80, 255}, stripe(a), 1, {0, 0, 17, 4});
    for (float x : {88.5f, -88.5f})
        picture(out, panel.child(x, 19, 1, 1.4f), {-1.5f, 0, 1.5f, -8}, clear, black, shade(black, clear), 1.5f);
    constexpr Rect side{-1.5f, 13.6666603f, 1.5f, 0};
    for (float x : {-88.5f, 88.5f}) picture(out, panel.child(x, -19), side, clear, black, shade(clear, black), 1.5f);
    for (float x : {-88.5f, 88.5f})
        picture(out, panel.child(x, -.333339989f), side, paper, white, shade(clear, white), 640);

    constexpr Color gold{140, 105, 20, 0};
    const Color low = tabInk(hover, {30, 20, 5, 0}, gold);
    const Color high = tabInk(hover, {150, 140, 128, 255}, white);
    text(out, font, panel, title, clear, black, 255, true);
    text(out, font, panel.child(0, 2), title, low, high, 255, true);
    text(out, font, panel.child(0, 2), title, gold, white, a, true);
    const float sx = sample(click, {1, 1.84904635f, .0272855274f}, {30, 1, -.0292774606f});
    const float sy = sample(click, {1, .602513433f, .0266610552f}, {30, 1, 0});
    const int flash = opacity(sample(click, {0, 255, -10.1999998f}, {25, 0, 0}));
    text(out, font, panel.child(0, 2, sx, sy), title, {228, 255, 174, 0}, {170, 255, 0, 255}, flash, true);
    const float t = std::min(click, float(glow));
    const float light = sample(t, {0, 1.05680442f, 0}, {30, 1, 0});
    const int shine = opacity(sample(t, {0, 200, 0}, {30, 0, 0}));
    text(out, font, panel.child(0, 2, light, light), title, paper, white, shine, true);
}

}  // namespace

void GuestPicker::draw(DrawList& out, const PageFrame& frame, const std::function<void()>& back) {
    constexpr int namePane = 6, arrows = 7, tabGroup = 8, backButton = 9;
    if (frame.tick == 0) {
        if (!frame.enteringBackward) {
            order = {2, 3, 4, 5, namePane, arrows, tabGroup, backButton, 1, 0};
            tabs = {0, 1};
        }
        active = frame.subfocus;
        tabAge = 31;
        tabFlash.fill(31);
        hover = {};
        phase.fill(30);
        glow.fill(31);
        hover.at(frame.focus).state = Hover::State::selected;
        phase.at(frame.focus) = 0;
    } else {
        for (int& age : tabFlash) age = std::min(31, age + 1);
        if (frame.sinceClick == 0 && (frame.focus == 6 || frame.focus == 7)) tabFlash[frame.focus - 6] = 1;
        if (frame.subfocus != active) {
            active = frame.subfocus;
            tabAge = 1;
            tabFlash.at(active) = 1;
        } else if (tabAge < 31) {
            ++tabAge;
        }
        for (unsigned i = 0; i < hover.size(); ++i) {
            const auto before = hover[i].state;
            const bool focus = frame.focus == int(i);
            hover[i].advance(focus, 6, 100, 92);
            if (hover[i].state == Hover::State::free)
                phase[i] = 30;
            else if (before != Hover::State::free)
                phase[i] = (phase[i] + 1) % 199;
            if (focus && (before == Hover::State::free || before == Hover::State::releasing))
                glow[i] = 1;
            else if (glow[i] < 31)
                ++glow[i];
        }
    }

    // Selection sort starts from the previous draw order. Overlapping transitions share a raised depth.
    auto raised = [&](int i) { return i < 6 && hover[i].state != Hover::State::free; };
    for (auto it = order.begin(); it != order.end(); ++it)
        std::iter_swap(it, std::min_element(it, order.end(), [&](int a, int b) { return raised(a) < raised(b); }));
    if (hover[6 + tabs[0]].state != Hover::State::free && hover[6 + tabs[1]].state == Hover::State::free)
        std::swap(tabs[0], tabs[1]);
    for (int control : order) {
        switch (control) {
            case namePane:
                namePlate(out, frame, retro, font);
                break;
            case arrows:
                pageArrow(out, frame, retro, true);
                pageArrow(out, frame, retro, false);
                break;
            case tabGroup:
                for (int i : tabs)
                    sourceTab(out, frame, retro, font, labels[i], i, hover[6 + i], phase[6 + i], glow[6 + i], tabAge,
                              tabFlash[i]);
                break;
            case backButton:
                if (back) back();
                break;
            default:
                if (active == 1) portrait(out, frame, control, retro, hover[control], phase[control], glow[control]);
                break;
        }
    }
}

}  // namespace native::menu
