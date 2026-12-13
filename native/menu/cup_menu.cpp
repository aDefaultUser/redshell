#include "cup_menu.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "prompt/animation/prompt_animation.hpp"

namespace native::menu {
namespace {

using port::license::Hover;
using prompt::detail::opacity;
using prompt::detail::sample;
constexpr float rootX = .7307692766f, rootY = 1.000000119f;
constexpr auto pattern = "button/timg/tt_pattern_chek_bokashi_32x32.tpl";
constexpr auto tilesImage = "button/timg/tt_pattern_chek_alpha_nasi_32x32.tpl";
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
    if (image == pattern || image == tilesImage) q.wrapU = q.wrapV = Wrap::repeat;
    q.vertices = {p.vertex(r.left, r.top, uv.left, uv.top, tint.tl),
                  p.vertex(r.right, r.top, uv.right, uv.top, tint.tr),
                  p.vertex(r.right, r.bottom, uv.right, uv.bottom, tint.br),
                  p.vertex(r.left, r.bottom, uv.left, uv.bottom, tint.bl)};
    return q;
}

void checker(DrawList& out, Pane p, Rect bounds, bool retro, unsigned phase, int a = 200) {
    const float u = (sample(phase, {0, 0, .025f}, {200, 5, .025f}) + .5f) - .5f;
    auto& q = picture(out, p, bounds, retro ? Color{255, 255, 255, 253} : Color{255, 255, 0, 255},
                      retro ? Color{205, 205, 205, 253} : Color{210, 170, 0, 255}, alpha(a), 0, {u, 0, u + 1, 2});
    for (unsigned i = 0; i < 4; ++i) {
        q.vertices[i].u = i % 2 ? u : 1 + u;
        q.vertices[i].v = i % 2 ? 0 : 1;
    }
}

Color hoverInk(Hover hover, Color off, Color on) {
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

using port::cup::Dialog;
using port::cup::Flow;
constexpr float aspect = 608.f / 832;

float slide(const Flow& f, int delay) {
    if (f.sinceLeave < 0) {
        int n = std::clamp(int(f.elapsed) - 1 - delay, 0, 10);
        return 608.f * (1 - .1f * n);
    }
    int n = std::clamp(f.sinceLeave - 1 - (f.reverse ? 4 - delay : delay), 0, 10);
    return (f.reverse ? 608.f : -608.f) * (.1f * n);
}

Color ink(unsigned code, Color fallback) {
    switch (code) {
        case 2:
            return white;
        case 0x10:
        case 0x30:
            return {255, 255, 0, 255};
        case 0x12:
            return {255, 182, 0, 255};
        case 0x13:
            return {255, 145, 0, 255};
        case 0x15:
            return {255, 73, 0, 255};
        case 0x17:
            return {255, 0, 0, 255};
        case 0x20:
            return {255, 70, 70, 255};
        case 0x21:
            return {100, 180, 255, 255};
        case 0x31:
            return {0, 111, 255, 255};
        case 0x33:
            return {0, 186, 0, 255};
        case 0x40:
            return {234, 117, 125, 255};
        default:
            return fallback;
    }
}

struct Style {
    float width, height, available, layer, spacing = 0;
    bool alignRight = false;
};

void label(DrawList& out, const Font& font, Pane pane, std::u16string_view value, Style style, Color low, Color high,
           int a = 255) {
    const auto scale = style.width / font.width;
    auto glyphs = [&](auto visit) {
        Color current = high;
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (value[i] == 0x1a && i + 3 < value.size() && value[i + 1] == 0x800 && value[i + 2] == 1) {
                current = ink(value[i + 3], high);
                i += 3;
            } else {
                const auto& g = font.lookup(value[i]);
                visit(g, g.advance * scale, current);
            }
        }
    };
    float width = -style.spacing;
    glyphs([&](const auto&, float advance, Color) { width += advance + style.spacing; });
    const auto fit = width > style.available ? style.available / width : 1.f;
    const auto origin = style.alignRight ? -style.available + std::max(0.f, style.available - width)
                                         : -.5f * std::min(style.available, width);
    const auto fixed = [](float n) { return std::trunc(64 * n) / 64; };
    const auto y = fixed(style.height * .5f);
    float cursor = 0;
    glyphs([&](const auto& g, float advance, Color face) {
        auto edge = [&](int bearing) {
            const float offset = g.advance > 0 ? advance * bearing / g.advance : 0.f;
            return fixed(origin + fit * (cursor + offset));
        };
        const Rect bounds{edge(g.left), y, edge(g.left + g.width), -y};
        const auto& sheet = font.sheets.at(g.sheet);
        const Rect uv{float(g.x - 1) / sheet.width, float(g.y - 1) / sheet.height,
                      float(g.x - 1 + g.width) / sheet.width, float(g.y - 1 + font.cellHeight) / sheet.height};
        auto& q = picture(out, pane, bounds, low, face, {}, style.layer, uv,
                          "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet));
        q.paint = Paint::glyph;
        q.multiply[3] = a;
        cursor += advance + style.spacing;
    });
}

std::u16string caption(const MenuResources& files, unsigned speed, bool retro) {
    const auto pattern = files.message(port::cup::footer);
    std::u16string text;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == 0x1a && i + 3 < pattern.size() && pattern[i + 1] == 0x802 && pattern[i + 2] == 0x11) {
            if (!retro || !pattern[i + 3]) text += files.message(pattern[i + 3] ? 0xd36 : 0xd53 + speed);
            i += 3;
        } else
            text += pattern[i];
    }
    return text;
}

void vertical(Quad& q, float y, float top, float bottom) {
    const Pane p{0, y};
    const float upper = p.vertex(0, top, 0, 0, white).y;
    const float lower = p.vertex(0, bottom, 0, 0, white).y;
    q.vertices[0].y = q.vertices[1].y = upper;
    q.vertices[2].y = q.vertices[3].y = lower;
}

void backButton(DrawList& out, const Navigation& nav, bool retro, int age, float base, float y = 0) {
    auto start = out.size();
    nav.back(out, {});
    const int a = retro ? 255 : (10 - std::clamp(age, 0, 10)) * 255 / 10;
    for (std::size_t i = start; i < out.size(); ++i) {
        Quad& q = out[i];
        q.layer = base + (retro ? 1 : 0) + (i == start ? 1.f : i < start + 3 ? 0 : 1.5f);
        if (q.paint == Paint::glyph || q.paint == Paint::icon)
            q.multiply[3] = q.multiply[3] * a / 255;
        else
            for (auto& v : q.vertices) v.tint[3] = v.tint[3] * a / 255;
        if (retro || !y) continue;
        const float baseY = (-185 + y) * rootY;
        if (i == start)
            vertical(q, baseY - 258.56207f * rootY, 0, -31);
        else if (i == start + 1)
            vertical(q, baseY - 274.11765f * rootY, 17.5f, -17.5f);
        else if (i == start + 2)
            vertical(q, baseY - 274.11765f * rootY, 20, -20);
        else if (q.paint == Paint::glyph)
            vertical(q, baseY + rootY, 15.59375f, -15);
        else if (q.paint == Paint::icon)
            vertical(q, baseY + rootY, 15, -15.59375f);
        else
            vertical(q, baseY, 18.5f, -18.5f);
    }
}

float zoom(Hover h, bool text) {
    switch (h.state) {
        case Hover::State::free:
            return text ? 0.f : .75f;
        case Hover::State::selected:
            return text ? 1.1f : 1.f;
        case Hover::State::selecting:
            return text ? sample(h.frame, {0, 0, .366666675f}, {3, 1.1f, .366666675f})
                        : sample(h.frame, {0, .75f, .0833333358f}, {3, 1, 0});
        case Hover::State::releasing:
            return text ? sample(h.frame, {0, 1.1f, -.22f}, {5, 0, -.22f})
                        : sample(h.frame, {0, 1, 0}, {5, .75f, -.05f});
    }
    return 1;
}

void cup(DrawList& out, const Font& font, const Flow& f, int slot, Hover h, unsigned phase, int glow,
         std::string_view image, std::u16string_view name) {
    const auto column = f.retro ? slot / 2 : slot % 4;
    const auto row = f.retro ? slot % 2 : slot / 4;
    const float x = 100 + (80 * column - (f.retro ? 160 : 120));
    const Pane root{(x + slide(f, slot / 4 * 2)) * rootY, (row ? 77 : 143) * rootY, rootY, rootY};
    const float scale = zoom(h, false);
    const auto plate = root.child(0, -14, scale, scale);
    const auto check = plate.child(0, -8, 0, 0);
    constexpr Color yellow{255, 255, 0, 0}, blue{0, 100, 255, 255}, cyan{0, 255, 255, 255};
    picture(out, check, {-50, 16, 0, -16}, {0, 0, 255, 0}, white, {yellow, blue, cyan, yellow}, 0, {0, 0, 8, 5},
            tilesImage);
    picture(out, check, {0, 16, 150, -16}, {0, 0, 176, 0}, white, {blue, yellow, yellow, cyan}, 0, {0, 0, 24, 5},
            tilesImage);
    const auto frame = plate.child(0, 7, .9f, .9f);
    const Color base = !f.retro && slot == f.focus ? Color{210, 170, 0, 70} : Color{0, 0, 0, 70};
    picture(out, frame.child(.00000369548707f, 0), center(74, 46), base, base, {}, 1);
    picture(out, frame.child(.77777791f, -3.33333302f), center(78, 55), clear, shadow, stripe(255));
    picture(out, frame.child(.00000369548729f, -1.11111081f), center(83, 53), clear, black, stripe(255));
    checker(out, frame.child(.00000369548729f, .00000011920929f), center(78, 49), f.retro, phase);
    for (float side : {-38, 38})
        picture(out, frame.child(side, 0), {-1, 23, 1, 0}, paper, white, shade(clear, {255, 255, 255, 150}), 1.25f);
    for (float side : {38, -38}) {
        picture(out, frame.child(side, -23.3333321f), {-1, 14, 1, 0}, clear, black, shade(clear, white), 1.25f);
        picture(out, frame.child(side, 23.333334f), {-1, 0, 1, -14}, clear, black, shade(black, paper), 1.25f);
    }

    const float click = slot == f.focus && f.sinceClick >= 0 ? std::min(30, f.sinceClick + 1) : 30;
    const float t = std::min(click, float(glow));
    const int flash = opacity(sample(click, {0, 255, -10.1999998f}, {25, 0, 0}));
    const int shine = opacity(sample(t, {0, 200, 0}, {30, 0, 0}));
    const float light = sample(t, {0, 1.05680442f, 0}, {30, 1, 0});
    const float sx = sample(click, {1, 1.8790524f, .0272855274f}, {30, 1, -.0303121526f});
    const float sy = sample(click, {1, .448197067f, .0266610552f}, {30, 1, 0});
    const auto icon = plate.child(1.5f, 24, aspect);
    picture(out, icon, center(64, 64), clear, white, {}, 1.5f, full, image);
    picture(out, plate.child(1.49999905f, 24, aspect * sx, sy), center(64, 64), paper, white, alpha(flash), 1.5f, full,
            image);
    picture(out, plate.child(1.5f, 24, aspect * light, light), center(64, 64), paper, white, alpha(shine), 1.5f, full,
            image);
    if (name.empty()) return;
    const float s = zoom(h, true);
    const auto box = plate.child(0, -8, s, s);
    constexpr Style style{30.1f, 35.7f, 110, 1.5f, -1};
    const auto low = hoverInk(h, {30, 20, 5, 0}, {140, 105, 20, 0});
    const auto high = hoverInk(h, {150, 140, 128, 255}, white);
    constexpr float y = .833334029f;
    label(out, font, box.child(0, -2.5f, aspect), name, style, clear, black);
    label(out, font, box.child(0, y, aspect), name, style, low, high);
    const float tx = sample(click, {1, 1.84904635f, .0272855274f}, {30, 1, -.0292774606f});
    const float ty = sample(click, {1, .602513433f, .0266610552f}, {30, 1, 0});
    label(out, font, box.child(0, y, aspect * tx, ty), name, style, {228, 255, 174, 0}, {170, 255, 0, 255}, flash);
    label(out, font, box.child(0, y, aspect * light, light), name, style, paper, white, shine);
}

void pageArrow(DrawList& out, const Flow& f, bool right, Hover h, int phase, int glow) {
    const bool selecting = h.state == Hover::State::selecting;
    const bool releasing = h.state == Hover::State::releasing;
    const bool free = h.state == Hover::State::free;
    const float scale = free        ? .9f
                        : selecting ? sample(h.frame, {0, .9f, .100000024f}, {3, 1.2f, .100000024f})
                        : releasing ? sample(h.frame, {0, 1.2f, -.0600000136f}, {5, .9f, -.0600000136f})
                                    : 1.2f;
    auto dim = [&](float a) -> int {
        if (selecting) return opacity(sample(h.frame, {0, a, -a / 2}, {2, 0, -a / 2}));
        if (releasing) return opacity(sample(h.frame, {0, 0, a / 5}, {5, a, a / 5}));
        return free ? int(a) : 0;
    };
    const Pane root{((right ? 248 : -130) + slide(f, 0)) * rootY, 100 * rootY, rootY * .8f * aspect, rootY * .8f};
    const auto p = root.child(0, 0, scale, scale);
    constexpr float x = .00000369548798f, y = .00000852798257f;
    constexpr Color base{0, 0, 0, 70};
    picture(out, p.child(x, -.4f), center(60, 102), base, base, {}, 3.5f, full);
    picture(out, p.child(.777778029f, -2.92418575f), center(65, 115), clear, shadow, right ? stripe(255) : Tint{},
            2.5f);
    picture(out, p.child(x, y), center(68, 113), clear, black, right ? rim : Tint{}, 2.5f);
    checker(out, p.child(x, y), center(65, 109), true, phase, 255);
    out.back().layer = 2.5f;
    picture(out, p.child(x, y), center(69, 113), clear, black, right ? stripe(dim(128)) : alpha(dim(128)), 2.5f);
    auto shine = [&](float dx, float dy) {
        picture(out, p.child(dx, dy), {-1, 54, 1, 0}, paper, white, shade(clear, {255, 255, 255, 150}), 3.75f);
    };
    auto bottom = [&](float dx, float dy) {
        picture(out, p.child(dx, dy), {-1, 0, 1, -11}, clear, black, shade(clear, black), 3.75f);
    };
    if (right) {
        shine(30.9999104f, -1.22000015f);
        shine(-30.9999981f, -1.22000015f);
    } else {
        bottom(-31.0000095f, -41.5f);
        bottom(30.9999905f, -41.5f);
    }
    for (float dx : {-31.0000095f, 30.9999905f})
        picture(out, p.child(dx, right ? 52.4999619f : 52.4999809f), {-1, 0, 1, -11}, clear, black, shade(black, paper),
                3.75f);
    if (right) {
        bottom(30.8888798f, -41.5000114f);
        bottom(-31.0000095f, -41.5000114f);
    } else {
        shine(30.9999199f, -1.22000003f);
        shine(-31, -1.22000003f);
    }
    const float cx = right ? 3.70370412f : -2.469136f;
    const Rect uv = right ? Rect{1, 0, 0, 1} : full;
    const auto face = p.child(cx, -2.469136f, 1.5f, 1.5f);
    picture(out, p.child(right ? -1.703704f : 2.469136f, -6.17284012f, 1.5f, 1.5f), center(30, 70), clear, black,
            {{135, 135, 135, 255}, {111, 111, 111, 255}, white, white}, right ? 2.5f : 4, uv, arrow);
    picture(out, face, center(30, 70), {252, 255, 209, 0}, {200, 200, 100, 255}, {}, 4, uv, arrow);
    picture(out, p.child(-2.469136f, -2.469136f, 1.5f, 1.5f), center(30, 80), clear, black, alpha(dim(1)), 4, uv,
            arrow);
    const float t = std::min(30, glow);
    const auto flash = opacity(sample(t, {0, 255, -9.10714245f}, {28, 0, 0}));
    const auto sx = right ? sample(t, {1, 2.1221447f, .0272855274f}, {30, 1, -.0386946462f})
                          : sample(t, {1, 2.25573349f, .0272855274f}, {30, 1, -.0433011539f});
    const auto sy = right ? sample(t, {1, 1.77923369f, .0272855274f}, {30, 1, -.0268701278f})
                          : sample(t, {1, 1.74326754f, .0272855274f}, {30, 1, -.0256299153f});
    picture(out, p.child(cx, -2.469136f, sx, sy), center(30, 80), {211, 255, 147, 0}, white, alpha(flash), 4, uv,
            arrow);
    const bool lit = glow <= 30;
    const auto w = lit ? sample(t, {0, 20, .967741907f}, {30, 50, 0}) : 30.f;
    const auto height = lit ? sample(t, {0, 70, 1}, {30, 100, 1}) : 70.f;
    const auto a = opacity(sample(t, {0, 150, 0}, {30, 0, 0}));
    picture(out, face, center(w, height), paper, white, alpha(a), 4, uv, arrow);
}

void film(DrawList& out, const Flow& f, int raw) {
    const Pane p{(100 + slide(f, 4)) * rootY, -60 * rootY, f.retro ? -rootX : rootX};
    Rect uv = full;
    if (raw >= 0) {
        const float u = (raw / 4) * .5f, v = (raw % 4) * (180.f / 736);
        uv = {u, v, u + .5f, v + 180.f / 736};
    }
    // All three setup frames are offscreen. Use the layout placeholder
    // until the new movie is ready instead of sampling the previous page.
    if (f.elapsed < 3) {
        auto& q = picture(out, p, center(336, 180), clear, white, alpha(1), 1.55f, full,
                          "control/timg/tt_pattern_chek_alpha_nasi_32x32.tpl");
        q.wrapU = q.wrapV = Wrap::repeat;
        return;
    }
    const int a = f.retro ? 1 : std::clamp((int(f.elapsed) - 2) * 7, 1, 255);
    picture(out, p, center(336, 180), clear, white, alpha(a), 1.55f, uv, "movie/cup").paint = Paint::movie;
}

}  // namespace

CupMenu::CupMenu(bool retro, const Font& normal, const Font& extension, const MenuResources& files)
    : retro_(retro),
      font_(normal),
      navigation_(retro, normal, extension, files.message(0x7d1)),
      footer_(normal, files, TopFooter::MessageIds{0xd53}),
      heading_(files.message(port::cup::heading)),
      question_(files.message(port::cup::confirmHeading)),
      ok_(files.message(0x7d0)),
      courseHeading_(files.message(port::trial::courseHeading)),
      ghostHeading_(files.message(port::trial::ghostHeading)) {
    for (unsigned i = 0; i < (retro ? 4u : 3u); ++i) choices_[i] = files.message(port::trial::choiceLabels[i]);
    for (unsigned i = 0; i < captions_.size(); ++i) captions_[i] = caption(files, i, retro);
    constexpr const char* retail[] = {"kinoko", "flower", "star", "oukan", "koura", "banana", "konoha", "thunder"};
    const auto bank = retro ? "message/Menu.bmg" : "message/Common.bmg";
    for (int id = 0; id < (retro ? port::cup::retroCount : 8); ++id) {
        names_.push_back(files.message(port::cup::cupLabel(retro, id), bank));
        icons_.push_back(retro ? "button/timg/icon_" + std::to_string(1000 + id).substr(1) + ".tpl"
                               : std::string("button/timg/tt_cup_icon_") + retail[id] + "_00.tpl");
    }
    for (int i = 0; i < int(names_.size()) * 4; ++i) {
        auto name = files.message(port::cup::courseLabel(retro, i + (retro ? 0x100 : 0)), bank);
        titles_.push_back(name);
        auto& versions = versions_.emplace_back();
        for (unsigned v = 1; retro && i < 256 && v < 16; ++v) {
            try {
                const auto id = 0x420000u + 16 * unsigned(i) + v;
                versions.push_back(files.message(id, files.messageBank(id)));
            } catch (const std::out_of_range&) {
                break;
            }
        }
        // The alternate-title bank uses an eight-bit course index. Higher
        // addresses start a different language rather than more variants.
        if (retro && i < 256 && name.size() >= 4 && name[0] == 0x1a) {
            try {
                files.messageBank(0x420001 + 16 * i);
                name += u" ";
                name.append(name, 0, 4);
                name += u"*";
            } catch (const std::out_of_range&) {
                // This course only has its primary variant.
            }
        }
        tracks_.push_back(std::move(name));
    }
}

void CupMenu::advance(const Flow& f) {
    if (f.elapsed == 0) {
        leftFirst_ = false;
        order_ = {1, 2, 3, 4, 5, 6, 7, 0};
        hover_ = {};
        phase_.fill(30);
        glow_.fill(31);
        hover_.at(f.focus).state = Hover::State::selected;
        phase_.at(f.focus) = 0;
        movieId_ = retro_ ? -1 : f.rawId();
    } else {
        if (f.sinceMove == 0 && f.focus < 8) movieId_ = f.rawId();
        for (int i = 0; i < 10; ++i) {
            const auto before = hover_[i].state;
            const bool focus = f.focus == i;
            hover_[i].advance(focus, 6, 100, 42);
            if (hover_[i].state == Hover::State::free)
                phase_[i] = 30;
            else if (before != Hover::State::free)
                phase_[i] = (phase_[i] + 1) % 199;
            if (focus &&
                (before == Hover::State::free || before == Hover::State::releasing || (i >= 8 && f.sinceScroll == 0)))
                glow_[i] = 1;
            else if (glow_[i] < 31)
                ++glow_[i];
        }
    }
    if (hover_[8].state == Hover::State::free && hover_[9].state != Hover::State::free) leftFirst_ = true;
    if (hover_[9].state == Hover::State::free && hover_[8].state != Hover::State::free) leftFirst_ = false;
    auto raised = [&](int i) { return hover_[i].state != Hover::State::free; };
    for (auto it = order_.begin(); it != order_.end(); ++it)
        std::iter_swap(it, std::min_element(it, order_.end(), [&](int a, int b) { return raised(a) < raised(b); }));
}

void CupMenu::draw(DrawList& out, const Flow& f) {
    advance(f);
    const float offset = f.sinceLeave >= 0 && !f.reverse ? slide(f, 0) : 0;
    const Pane vehicle{-160 * rootY + (offset - (retro_ ? 32 : 0)) * rootY, (retro_ ? 28 : 60) * rootY,
                       rootY * 1.2f * aspect, rootY * 1.2f};
    picture(out, vehicle, center(256, 256), clear, white, {}, 0, full, "driver/preview");
    const auto leave = f.sinceLeave - (f.reverse ? 4 : 0);
    if (!retro_ || movieId_ >= 0) {
        int age = std::clamp(f.sinceLeave < 0 ? 10 - int(f.elapsed) : leave, 0, 10);
        const int a = 255 * (100 - age * age) / 100;
        DrawList bar;
        footer_.drawCaption(bar, 0, a);
        if (bar.size() < (retro_ ? 4u : 8u)) throw std::runtime_error("Incomplete cup footer layout");
        if (!retro_) out.insert(out.end(), bar.begin(), bar.begin() + 4);
        label(out, font_, {272 * rootY, -175 * rootY}, captions_.at(f.engineClass),
              {23.65f, 28.0500011444f, 380.999969f, 0, 0, true}, {47, 35, 71, 0}, white, a);
        out.insert(out.end(), bar.end() - 4, bar.end());
    }
    PageFrame page;
    page.tick = f.elapsed;
    page.sinceLeave = std::max(-1, leave - 2);
    navigation_.header(out, page, heading_);
    backButton(out, navigation_, retro_, f.sinceLeave < 0 ? 11 - int(f.elapsed) : leave - 1, 0);
    if (retro_)
        for (int i : {leftFirst_ ? 8 : 9, leftFirst_ ? 9 : 8})
            pageArrow(out, f, i == 9, hover_[i], phase_[i], glow_[i]);
    film(out, f, movieId_);
    for (int i : order_) {
        const int id = f.visible[i];
        const auto image = id < 0 ? "button/timg/tt_hatena_64x64.tpl" : std::string_view(icons_.at(id));
        const auto name = id < 0 ? u"" : std::u16string_view(names_.at(id));
        cup(out, font_, f, i, hover_[i], phase_[i], glow_[i], image, name);
    }
    // Four 120-frame previews share one movie. The first frame after
    // wrapping selects row zero, the other rows change on frame one.
    const int frame = f.elapsed < 3 ? -1 : int((f.elapsed - 3) % 480);
    const int playing = frame < 0 || retro_ ? -1 : std::max(0, frame - 1) / 120;
    int age = frame + 1 - (playing > 0 ? 120 * playing + 1 : 0);
    if (f.sinceMove >= 0) age = std::min(age, f.sinceMove + 1);
    int row = 0;
    for (int track : port::cup::courses(retro_, f.selected)) {
        auto& name = tracks_.at(track - (retro_ ? 0x100 : 0));
        const Pane p{((retro_ ? 62 : 100) + slide(f, 4)) * rootY, (12 - 48 * row) * rootY, rootX * .8f, rootY * .8f};
        constexpr Style style{31.8199996948f, 37.740001678f, 380, 2};
        Hover selection;
        Color low = clear;
        if (row == playing) {
            selection.state = Hover::State::selecting;
            selection.frame = float(age);
        } else if (playing >= 0 && row == (playing + 3) % 4 && f.elapsed >= 124 && age <= 5 &&
                   (f.sinceMove < 0 || f.sinceMove >= age)) {
            selection.state = Hover::State::releasing;
            selection.frame = float(age);
            low[2] = age;
        }
        const Color face = hoverInk(selection, {0, 156, 131, 255}, {0, 255, 255, 255});
        label(out, font_, p.child(0, -2.66666698f), name, style, clear, black);
        label(out, font_, p, name, style, low, face);
        ++row;
    }
    if (f.dialog.visible()) confirmation(out, f.dialog);
}

namespace {
Rect scroll(unsigned phase) {
    float u = sample(phase % 300, {0, 0, .02f}, {300, 6, .02f}) + .5f - .5f;
    return {u, 0, u + 1, 2};
}

void bars(DrawList& out, int remaining, int a, unsigned phase) {
    const auto whiteA = Color{255, 255, 255, a};
    const int faded = 200 * a / 255;
    const auto uv = scroll(phase + 1);
    constexpr auto border = "bg/timg/tt_go_obi_top_waku.tpl";
    constexpr auto checkerImage = "bg/timg/tt_pattern_chek_alpha_nasi_32x32.tpl";
    auto band = [&](Pane p, float layer) {
        auto& q = picture(out, p, center(1258.88574f, 2.74605942f), {58, 57, 18, 0}, {221, 217, 163, 255}, alpha(faded),
                          layer, uv, "bg/timg/tt_pattern_chek_bokashi_32x32.tpl");
        q.wrapU = q.wrapV = Wrap::mirror;
    };
    const Pane top{0, (150 + remaining * 10) * rootY};
    picture(out, top.child(127.087555f, 34), center(1410.85144f, 133), clear, white, alpha(a), 15, full,
            "bg/timg/tt_obi_top_left_000.tpl");
    band(top.child(38.5918579f, 9.88693237f, 1, 4.5f), 15);
    auto& check = picture(out, top.child(188.561096f, 47.1669922f), center(1594.79346f, 64.9270477f), clear, white,
                          {paper, paper, whiteA, paper}, 15, {0, 0, 50, 2}, checkerImage);
    check.wrapU = check.wrapV = Wrap::repeat;
    picture(out, top.child(121.673553f, 7.92819214f), center(1424.43982f, 15.99998f), clear, {255, 250, 213, 255},
            alpha(faded), 15, full, border);
    const Pane bottom{0, -top.y};
    picture(out, bottom.child(-883.666809f, -33, .7f, .7f), {0, 66.5f, 2249.52344f, -66.5f}, clear, white, alpha(a),
            12.5f, {0, 1, 1, 0}, "bg/timg/tt_obi_bottom_left_000.tpl")
        .cutout = true;
    auto& lower = picture(out, bottom.child(180.635742f, -49), center(1594.79346f, 64.9270477f), clear, white,
                          {paper, whiteA, whiteA, paper}, 12.5f, {0, 0, 50, 2}, checkerImage);
    lower.wrapU = lower.wrapV = Wrap::repeat;
    band(bottom.child(31.3331795f, -7, 1, 4.5f), 12.5f);
    picture(out, bottom.child(-16.0161438f, -8), center(1167.33325f, 15.99998f), clear, {255, 250, 213, 255},
            alpha(faded), 12.5f, full, border);
}

int pulse(unsigned tick) {
    constexpr int stops[] = {0, 25, 49, 75, 100, 124, 150, 175, 200, 225, 250, 275, 300};
    const int frame = tick % 300;
    int i = 0;
    while (frame > stops[i + 1]) ++i;
    return opacity(
        sample(frame, {float(stops[i]), i % 2 ? 100.f : 255.f, 0}, {float(stops[i + 1]), i % 2 ? 255.f : 100.f, 0}));
}

void confirmButton(DrawList& out, const Font& font, bool retro, std::u16string_view text, const Dialog& d, float x) {
    const Pane root{x * rootY, 0, rootX * .7f, rootY * .7f};
    const auto p = root.child(0, 0, 1.1f, 1.1f);
    const auto low = retro ? Color{255, 255, 255, 253} : Color{255, 255, 0, 255};
    const auto high = retro ? Color{205, 205, 205, 253} : Color{210, 170, 0, 255};
    auto& band = picture(out, p.child(.249971598f, 3.74998808f, 1, 4.5f), center(410.5f, 28.7777786f), low, high,
                         alpha(200), 27, scroll(d.elapsed));
    band.wrapU = band.wrapV = Wrap::mirror;
    constexpr auto button = "button/timg/tt_ok_button.tpl";
    constexpr auto bounds = center(441, 171);
    constexpr Color cream{255, 250, 213, 255};
    picture(out, p, bounds, clear, cream, {}, 27, full, button);
    picture(out, p.child(-.49999997f, 19.9999962f), center(322, 33.5f), clear, {195, 195, 195, 255},
            {white, paper, paper, paper}, 27, {0, 0, 19, 2}, tilesImage);
    picture(out, p.child(-.49999997f, -13.75f), center(322, 33.5f), clear, {130, 130, 130, 255},
            {paper, paper, white, paper}, 27, {0, 0, 19, 2}, tilesImage);
    const auto box = p.child(-2.07144403f, 3.90475392f);
    const auto face = box.child(0, 0, 1.4f, 1.4f);
    constexpr Style style{60.2f, 50, 230, 34.5f};
    label(out, font, face, text, style, clear, {255, 0, 0, 255});
    label(out, font, face, text, style, {8, 13, 42, 0}, {255, 255, 56, 255}, pulse(d.elapsed));
    const float t = d.accepted && d.sinceClick < 40 ? d.sinceClick + 1 : 30;
    const auto a = opacity(sample(t, {0, 200, -6.66666651f}, {30, 0, 0}));
    const auto greenX = t <= 4 ? sample(t, {-1, 1.4f, 0}, {4, 4, 0}) : sample(t, {4, 4, 0}, {30, 1.4f, 0});
    const auto greenY = t <= 4    ? sample(t, {-1, 1.4f, .00495252619f}, {4, 1.42476261f, 0})
                        : t <= 30 ? sample(t, {4, 1.42476261f, 0}, {30, 1.4f, 0})
                                  : sample(t, {30, 1.4f, 0}, {100, 1.36795795f, -.000457743241f});
    const auto goldX =
        t <= 6 ? sample(t, {-1, 1.4f, 0}, {6, 6.26903963f, 0}) : sample(t, {6, 6.26903963f, 0}, {30, 1.4f, 0});
    const auto goldY = t <= 6 ? sample(t, {-1, 1.4f, -.078176029f}, {6, .852767766f, 0})
                              : sample(t, {6, .852767766f, 0}, {30, 1.4f, 0});
    label(out, font, box.child(0, 0, greenX, greenY), text, style, {178, 255, 171, 0}, {241, 255, 241, 255}, a);
    label(out, font, box.child(0, 0, goldX, goldY), text, style, {255, 255, 0, 0}, {255, 255, 178, 255}, a);
    picture(out, p, bounds, {255, 153, 153, 0}, {171, 54, 0, 255}, alpha(0), 34.75f, full, button);
    const auto dx = sample(t, {0, 1.40637958f, -.053405121f}, {3, 1, 0});
    const auto dy = sample(t, {0, 1.13994372f, -.0329100527f}, {3, 1, 0});
    const auto flash = opacity(sample(t, {0, 200, 0}, {14, 0, 0}));
    picture(out, p.child(0, 0, dx, dy), bounds, paper, cream, alpha(flash), 34.75f, full, button);
}
}  // namespace

void CupMenu::confirmation(DrawList& out, const Dialog& d) const {
    const int exitAge = d.sinceLeave - 1 - int(d.delay());
    const int remaining = std::clamp(d.sinceLeave < 0 ? 11 - int(d.elapsed) : exitAge - (d.reverse ? 10 : 0), 0, 10);
    const int shade = std::clamp(d.sinceLeave < 0 ? int(d.elapsed) - 11 : 10 - exitAge + (d.reverse ? 0 : 10), 0, 10);
    constexpr int dimmer[] = {0, 19, 38, 58, 76, 96, 116, 134, 154, 173, 192};
    auto& veil = picture(out, {0, 0}, center(950, 483), {170, 171, 183, 0}, {191, 191, 191, 255}, alpha(dimmer[shade]),
                         12.5f, {0, 0, 16, 8}, "message_window/timg/tt_pattern_chek_32x32.tpl");
    veil.wrapU = veil.wrapV = Wrap::repeat;
    const int a = 255 * (100 - remaining * remaining) / 100;
    bars(out, remaining, a, d.elapsed);
    const auto start = out.size();
    PageFrame page;
    page.tick = 11 - remaining;
    navigation_.header(out, page, question_);
    for (auto i = start; i < out.size(); ++i) {
        auto& q = out[i];
        q.layer = 15;
        if (remaining) vertical(q, (190 + remaining * 10) * rootY, 15.296875f, -15.296875f);
    }
    backButton(out, navigation_, retro_, remaining, retro_ ? 0 : 12.5f, -10 * remaining);
    const float x = d.sinceLeave < 0 ? 608.f * (1 - .1f * std::clamp(int(d.elapsed) - 1, 0, 10))
                                     : (d.reverse ? 608.f : -608.f) * (.1f * remaining);
    confirmButton(out, font_, retro_, ok_, d, x);
}

namespace {
using port::trial::Page;

// Rows enter from the right over ten ticks and leave toward the next page's side.
float rowSlide(const port::trial::Flow& f) {
    if (f.sinceLeave < 0) return 608.f * (1 - .1f * std::clamp(f.age, 0, 10));
    return (f.backward ? 608.f : -608.f) * (.1f * std::clamp(f.sinceLeave, 0, 10));
}

void trialRow(DrawList& out, const Font& font, Pane p, float width, std::u16string_view text, Hover h,
              unsigned phase, bool retro, bool enabled, int click) {
    const bool lit = h.state != Hover::State::free;
    const int a = enabled ? 255 : 110;
    picture(out, p.child(.777778f, -3.333333f), center(width + 4, 50), clear, shadow, stripe(a), 1);
    picture(out, p, center(width + 8, 48), clear, black, lit ? rim : alpha(a), 1);
    checker(out, p, center(width, 42), retro, phase, lit ? 230 : 70);
    out.back().layer = 1;
    const auto low = hoverInk(h, {30, 20, 5, 0}, {140, 105, 20, 0});
    const auto high = hoverInk(h, {150, 140, 128, 255}, {255, 255, 140, 255});
    const Style style{30.f, 36.f, width - 24, 1.5f};
    label(out, font, p.child(0, -2.5f, aspect), text, style, clear, black, a);
    label(out, font, p.child(0, .833334f, aspect), text, style, low, high, a);
    if (click >= 0 && click < 30) {
        const int flash = opacity(sample(float(click + 1), {0, 255, -10.2f}, {25, 0, 0}));
        label(out, font, p.child(0, .833334f, aspect), text, style, {228, 255, 174, 0}, {170, 255, 0, 255}, flash);
    }
}

std::u16string raceTime(unsigned ms) {
    const unsigned minutes = std::min(ms / 60000, 99u), seconds = ms / 1000 % 60, rest = ms % 1000;
    std::u16string text;
    auto digits = [&](unsigned value, unsigned count) {
        std::u16string part(count, u'0');
        for (unsigned i = count; i-- > 0; value /= 10) part[i] = char16_t(u'0' + value % 10);
        text += part;
    };
    digits(minutes, 2);
    text += u':';
    digits(seconds, 2);
    text += u'.';
    digits(rest, 3);
    return text;
}
}  // namespace

void CupMenu::advanceRows(const port::trial::Flow& f) {
    if (f.age == 0 && f.sinceLeave < 0) {
        rows_ = {};
        rowPhase_.fill(30);
        if (f.focus >= 0 && f.focus < int(rows_.size())) {
            rows_[f.focus].state = Hover::State::selected;
            rowPhase_[f.focus] = 0;
        }
        return;
    }
    for (int i = 0; i < int(rows_.size()); ++i) {
        const auto before = rows_[i].state;
        rows_[i].advance(i == f.focus, 6, 100, 42);
        if (rows_[i].state == Hover::State::free)
            rowPhase_[i] = 30;
        else if (before != Hover::State::free)
            rowPhase_[i] = (rowPhase_[i] + 1) % 199;
    }
}

void CupMenu::drawTrial(DrawList& out, const port::trial::Flow& f, unsigned ghostMs) {
    advanceRows(f);
    const float offset = rowSlide(f);
    const int age = f.sinceLeave < 0 ? 11 - f.age : f.sinceLeave - 1;
    const Pane vehicle{-160 * rootY + (f.page == Page::ghosts ? 608.f : f.sinceLeave >= 0 && !f.backward ? offset : 0) * rootY,
                       (retro_ ? 28 : 60) * rootY, rootY * 1.2f * aspect, rootY * 1.2f};
    if (f.page != Page::ghosts) picture(out, vehicle, center(256, 256), clear, white, {}, 0, full, "driver/preview");
    PageFrame page;
    page.tick = unsigned(std::max(0, f.age));
    page.sinceLeave = f.sinceLeave < 0 ? -1 : std::max(-1, f.sinceLeave - 2);
    navigation_.header(out, page, f.page == Page::ghosts ? ghostHeading_ : courseHeading_);
    backButton(out, navigation_, retro_, age, 0);
    // Course titles are stored by retail course ID, or by pack index on Retro Rewind.
    const auto tracks = port::cup::courses(retro_, int(f.cup));
    const auto title = [&](unsigned row) -> std::size_t { return std::size_t(tracks.at(row) - (retro_ ? 0x100 : 0)); };
    const int click = f.sinceClick;
    if (f.page == Page::courses) {
        const Pane cup{(168 + offset) * rootY, 104 * rootY, rootX, rootY};
        picture(out, cup.child(-70, 0, aspect), center(64, 64), clear, white, {}, 1.5f, full, icons_.at(f.cup));
        label(out, font_, cup.child(20, 0, aspect), names_.at(f.cup), {30.1f, 35.7f, 220, 1.5f}, clear, white);
        for (int row = 0; row < 4; ++row) {
            const Pane p{(122 + offset) * rootY, (16 - 56 * row) * rootY, rootX, rootY};
            trialRow(out, font_, p, 380, titles_.at(title(row)), rows_[row], rowPhase_[row], retro_, true,
                     row == f.focus ? click : -1);
        }
    } else if (f.page == Page::variants) {
        const auto& versions = versions_.at(title(f.race));
        for (int row = 0; row < f.rows() && row < 4; ++row) {
            const auto& name = row == 0 ? titles_.at(title(f.race))
                                        : versions.at(std::min<std::size_t>(row - 1, versions.size() - 1));
            const Pane p{(122 + offset) * rootY, (16 - 56 * row) * rootY, rootX, rootY};
            trialRow(out, font_, p, 380, name, rows_[row], rowPhase_[row], retro_, true, row == f.focus ? click : -1);
        }
    } else {
        // The ghost card: course and recorded time. Its player details are not decoded.
        const Pane card{(12 + offset) * rootY, 105 * rootY, rootX, rootY};
        picture(out, card.child(1, -3), center(386, 136), clear, shadow, {}, 1);
        picture(out, card, center(390, 136), {90, 90, 90, 255}, {235, 235, 235, 255}, {}, 1, full, tilesImage);
        picture(out, card.child(0, 22), center(360, 34), {0, 0, 0, 255}, {0, 0, 0, 255}, {}, 1.25f);
        picture(out, card.child(0, -16), center(360, 34), {0, 0, 0, 255}, {0, 0, 0, 255}, {}, 1.25f);
        const auto& name = f.variant ? versions_.at(title(f.race)).at(f.variant - 1) : titles_.at(title(f.race));
        label(out, font_, card.child(0, 22, aspect), name, {26.f, 31.f, 340, 1.5f}, clear, white);
        if (f.hasGhost())
            label(out, font_, card.child(0, -16, aspect), raceTime(ghostMs), {30.f, 36.f, 340, 1.5f}, clear, white);
        const int count = f.rows();
        for (int row = 0; row < count; ++row) {
            const float y = count == 4 ? -3 - 49 * row : -34 - 56 * row;
            const Pane p{(16 + offset) * rootY, y * rootY, rootX, rootY};
            trialRow(out, font_, p, 440, choices_.at(row), rows_[row], rowPhase_[row], retro_, f.enabled(row),
                     row == f.focus ? click : -1);
        }
    }
    // VS races open the start dialog from the course or version page.
    dialog(out, f);
}

void CupMenu::dialog(DrawList& out, const port::trial::Flow& f) const {
    if (f.dialogAge >= 0 && f.dialog.visible()) confirmation(out, f.dialog);
}
}  // namespace native::menu
