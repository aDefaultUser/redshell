#include "menu_new.hpp"

#include "prompt/animation/prompt_animation.hpp"
#include "prompt/fonts/message.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace native::menu {
namespace {
using prompt::detail::sample;
using prompt::detail::opacity;
constexpr float rootX = .7307692766f, rootY = 1.000000119f;
constexpr Color black{0, 0, 0, 255};
constexpr Color paper{255, 255, 255, 0};
constexpr auto edge = "message_window/timg/tt_fukidashi_window_kado_common.tpl";
constexpr auto check = "message_window/timg/tt_pattern_chek_alpha_nasi_32x32.tpl";
constexpr auto pattern = "message_window/timg/tt_pattern_chek_bokashi_32x32.tpl";

struct Pane {
    float tx, ty, sx = rootX, sy = rootY;

    Pane child(float x, float y, float scaleX = 1, float scaleY = 1) const {
        return {tx + sx * x, ty + sy * y, sx * scaleX, sy * scaleY};
    }

    Vertex project(float x, float y, float u, float v) const {
        float px = x * sx + tx, py = y * sy + ty;
        return {((px * (1.f / 304) * 304 + 304) * (2.f / 640)) - 1,
                ((py * (1.f / 228) * -228 + 228) * (2.f / 528)) - 1, u, v};
    }
};

struct Rect {
    float left, top, right, bottom;
};

Quad& rectangle(DrawList& out, Pane pane, Rect bounds, Rect uv, std::string_view image) {
    Quad& q = out.emplace_back();
    q.image = image;
    q.vertices = {pane.project(bounds.left, bounds.top, uv.left, uv.top),
                  pane.project(bounds.right, bounds.top, uv.right, uv.top),
                  pane.project(bounds.right, bounds.bottom, uv.right, uv.bottom),
                  pane.project(bounds.left, bounds.bottom, uv.left, uv.bottom)};
    return q;
}

struct Ink {
    Color low, high;
    int alpha = 255;
};

float fixed(float n) { return std::trunc(64 * n) / 64; }

struct Line {
    std::u16string_view text;
    float width, baseline;
};

// Layout all lines before centering. The widest line also sets the horizontal
// shrink factor on narrower lines. Quantize only after applying that factor.
void text(DrawList& out, const Font& font, std::u16string_view message, Pane pane, float width, float height,
          float boxWidth, float boxHeight, float spacing, Ink ink, float layer, bool icon = false) {
    const float scale = width / font.width;
    const float rise = (height / font.height) * font.ascent;
    const float fall = (height / font.height) * (font.height - font.ascent);
    std::vector<Line> lines;
    float widest = 0, y = 0;
    for (;;) {
        const auto split = message.find(u'\n');
        const auto line = message.substr(0, split);
        float length = 0;
        for (char16_t c : line) length += scale * font.lookup(c).advance;
        widest = std::max(widest, length);
        y -= rise;
        lines.push_back({line, length, y});
        y -= fall;
        if (split == message.npos) break;
        message.remove_prefix(split + 1);
        y -= spacing;
    }

    const float fitX = widest > boxWidth ? boxWidth / widest : 1.f;
    const float fitY = -y > boxHeight ? boxHeight / -y : 1.f;
    const float x0 = -boxWidth * .5f + .5f * std::max(0.f, boxWidth - widest);
    const float y0 = boxHeight * .5f - .5f * (boxHeight + fitY * y);
    for (const auto& line : lines) {
        const float start = x0 + .5f * (fitX * (widest - line.width));
        const float top = fixed(y0 + fitY * (line.baseline + rise));
        const float bottom = fixed(y0 + fitY * (line.baseline - fall));
        float x = 0;
        for (char16_t c : line.text) {
            const auto& g = font.lookup(c);
            const auto& sheet = font.sheets.at(g.sheet);
            const float advance = scale * g.advance;
            auto position = [&](int offset) {
                const float bearing = g.advance > 0 ? advance * offset / g.advance : 0.f;
                return fixed(start + fitX * (x + bearing));
            };
            const Rect bounds{position(g.left), top, position(g.left + g.width), bottom};
            const Rect uv{float(g.x - 1) / sheet.width, float(g.y - 1) / sheet.height,
                          float(g.x - 1 + g.width) / sheet.width, float(g.y - 1 + font.cellHeight) / sheet.height};
            auto& glyph = rectangle(out, pane, bounds, uv,
                                    icon ? "font/tt_kart_extension_font.brfnt#" : "font/kart_kanji_font.brfnt#");
            glyph.image += std::to_string(g.sheet);
            glyph.paint = icon ? Paint::icon : Paint::glyph;
            glyph.low = ink.low;
            glyph.high = ink.high;
            glyph.multiply[3] = ink.alpha;
            glyph.layer = layer;
            x += advance;
        }
    }
}

// The message slides first going forward. Returning to the previous page reverses the order.
float slide(const PageFrame& frame, bool button = false) {
    float progress;
    if (frame.sinceLeave < 0) {
        const int offset = button ? 4 : 1;
        progress = 1.f - std::clamp(int(std::min(14u, frame.tick)) - offset, 0, 10) * .1f;
    } else {
        const int delay = button == frame.backward ? 0 : 3;
        progress = std::clamp(frame.sinceLeave + 1 - delay, 0, 10) / 10.f;
        if (!frame.backward) progress = -progress;
    }
    return progress * 608.f;
}

enum class Window { half, quarter, full };

void bubble(DrawList& out, const Font& font, std::u16string_view message, Pane root, Window size, float layer) {
    const bool full = size == Window::full, small = size == Window::quarter;
    const auto group = full ? root.child(0, 0, .9f, .9f) : root.child(0, -6).child(0, 1.99998474f, .9f, .9f);
    const auto bubble = full ? group : group.child(0, 1.11110687f);
    const auto frame = full ? bubble.child(0, 8) : bubble.child(-8.94069672e-8f, -1.62962341f);
    // The four border strips rotate the UVs of a single corner texture.
    constexpr float w = 290, inset = 37;
    const float h = full ? 165.f : small ? 50.f : 101.296288f;
    const float x = w - inset, y = h - inset;
    const float u = (w + x) / inset, v = (h + y) / inset;
    const auto first = out.size();
    auto& fill = rectangle(out, frame, {-x, y, x, -y}, {}, "");
    fill.paint = Paint::solid;
    fill.multiply = {193, 193, 193, 255};
    rectangle(out, frame, {-w, h, x, y}, {0, 0, u, 1}, edge);
    rectangle(out, frame, {x, h, w, -y}, {1, 0, 0, v}, edge);
    rectangle(out, frame, {-x, -y, w, -h}, {u, 1, 0, 0}, edge);
    rectangle(out, frame, {-w, y, -x, -h}, {0, v, 1, 0}, edge);
    const float tileHeight = full ? 143.5f : small ? 29.f : 72.5f;
    auto& tile = rectangle(out, bubble.child(.999938965f, full ? 7.99995422f : -3.85189819f),
                           {-263.5f, tileHeight, 263.5f, -tileHeight}, {0, 0, 18, full ? 10.f : small ? 2.f : 5.f}, check);
    tile.low = small ? Color{235, 242, 249, 0} : Color{247, 249, 251, 0};
    tile.wrapU = tile.wrapV = Wrap::repeat;
    for (auto i = first; i < out.size(); ++i) out[i].layer = layer;

    const auto pane = full ? group.child(0, 7.77777815f) : group.child(2.22221994f, .00002288818f);
    const float boxWidth = full ? 523.333252f : 504.444397f;
    const float boxHeight = full ? 303.777802f : small ? 85.f : 167.481491f;
    text(out, font, message, pane, 34.1999931f, 41.3100014f, boxWidth, boxHeight, full ? -7.f : -5.f,
         {paper, {128, 128, 128, 255}}, layer + 1);
}

void bubble(DrawList& out, const Font& font, std::u16string_view message, float slideX, Window size) {
    const bool small = size == Window::quarter;
    const Pane root{slideX * rootY, (size == Window::full ? 13 : small ? 115 : 82) * rootY};
    bubble(out, font, message, root, size, small ? 5.5f : .5f);
}

void confirmIcon(DrawList& out, const Font& extension, Pane pane, bool wheel, bool pressed, float layer) {
    const char16_t icon = (wheel ? u'\uf030' : u'\uf03c') + pressed;
    text(out, extension, {&icon, 1}, pane, 33.6000023f, 40.7999992f, 60, 43.333313f, 0, {clear, white}, layer, true);
}

Quad& plate(DrawList& out, Pane pane, float halfWidth, float top, float bottom, Color low, Color high,
            Rect uv = {0, 0, 30, 4}) {
    auto& quad = rectangle(out, pane, {-halfWidth, top, halfWidth, bottom}, uv, pattern);
    quad.low = low;
    quad.high = high;
    quad.wrapU = quad.wrapV = Wrap::repeat;
    quad.layer = .5f;
    return quad;
}

void gradient(Quad& quad, Color top, Color bottom) {
    quad.vertices[0].tint = quad.vertices[1].tint = top;
    quad.vertices[2].tint = quad.vertices[3].tint = bottom;
}

void rim(Quad& quad, int alpha) {
    gradient(quad, {255, 0, 0, alpha}, {255, 255, 0, alpha});
    quad.vertices[1].tint = {212, 10, 10, alpha};
}

// common_w004_menu_text_light_02_select and _01_ok run together on confirmation.
void label(DrawList& out, const Font& font, std::u16string_view label, Pane pane, int sinceClick) {
    const float t = sinceClick < 0 ? 30.f : float(std::min(sinceClick, 29) + 1);
    using Key = prompt::detail::Key;
    constexpr Key x1{5, 1.05439782f, 0}, x2{11, 1.01198483f, -.00217951788f};
    constexpr Key y1{1, .851579428f, .0141956331f}, y2{21, .993467689f, .00107982953f}, end{30, 1, 0};
    const float x = t < 5 ? sample(t, {0, 1, 0}, x1) : t < 11 ? sample(t, x1, x2) : sample(t, x2, end);
    const float y = t < 21 ? sample(t, y1, y2) : sample(t, y2, end);
    const Color low{opacity(sample(t, {0, 255, 3.54838705f}, {30, 140, -3.83333325f})),
                    opacity(sample(t, {0, 255, 2.74193549f}, {30, 105, -5})),
                    opacity(sample(t, {0, 255, .483870953f}, {30, 20, -7.83333349f})), 0};
    constexpr float width = 37.75f, height = 43.1999893f;
    text(out, font, label, pane.child(0, 0, x, y), width, height, 480, 50, 0, {low, white}, 2);
    const float glowX = sample(t, {1, 1.84904635f, .0272855274f}, {30, 1, -.0292774606f});
    const float glowY = sample(t, {1, .602513433f, .0266610552f}, end);
    const int alpha = opacity(sample(t, {0, 255, -10.2f}, {25, 0, 0}));
    text(out, font, label, pane.child(0, 0, glowX, glowY), width, height, 480, 50, 0,
         {{228, 255, 174, 0}, {170, 255, 0, 255}, alpha}, 2);
}

void okButton(DrawList& out, const Font& font, std::u16string_view caption, const PageFrame& frame, bool retro) {
    const Pane pane{slide(frame, true) * rootY, -80 * rootY};
    const Color base = retro ? Color{0, 0, 0, 70} : Color{210, 170, 0, 70};
    // The translucent center occludes the pattern and shadow behind it.
    // Those two passes appear only in the rim outside its rectangle.
    plate(out, pane.child(0, -28), 247.5f, 56, 0, base, base).layer = 1.5f;
    rim(plate(out, pane.child(.699999928f, -6.29999971f), 250, 32.5f, -32.5f, clear, {0, 0, 0, 150}), 255);
    rim(plate(out, pane, 253, 32.5f, -32.5f, clear, black), 255);

    const float shift = sample(float(frame.tick % 199), {0, 0, .025f}, {200, 5, .025f}) + .5f - .5f;
    const Color low = retro ? Color{255, 255, 255, 253} : Color{255, 255, 0, 255};
    const Color high = retro ? Color{205, 205, 205, 253} : Color{210, 170, 0, 255};
    auto& tiles = plate(out, pane, 250, 31, -31, low, high, {shift, 0, shift + 1, 2});
    for (auto& v : tiles.vertices) v.tint[3] = 200;

    const auto borderStart = out.size();
    for (float x : {-250.f, 250.f})
        gradient(plate(out, pane.child(x, 26.9999809f), 2.5f, 0, -20, clear, black), black, paper);
    for (float x : {-250.f, 250.f})
        gradient(plate(out, pane.child(x, -8.22222233f), 2.5f, 0, -20, clear, black), clear, black);
    for (auto i = borderStart; i < out.size(); ++i) out[i].layer = 1.75f;
    label(out, font, caption, pane, frame.backward ? -1 : frame.sinceClick);
    rim(plate(out, pane, 253, 32.5f, -32.5f, clear, black), 0);
    out.back().layer = 2.25f;
    for (float x : {-250.f, 250.f}) {
        gradient(plate(out, pane.child(x, x < 0 ? -2.22f : -2.22222209f), 2.5f, 30, 0, paper, white),
                 clear, {255, 255, 255, 150});
        out.back().layer = 1.75f;
    }
}
}  // namespace

NewLicense::NewLicense(bool retro, const Font& font)
    : NewLicense(retro, font, retro ? u"A new Mario Kart Wii license\n will be created."
                                   : u"A new Mario Kart Wii\nlicence will be created.", u"OK") {}

NewLicense::NewLicense(bool retro, const Font& font, std::u16string_view message, std::u16string_view label)
    : retro(retro), font(font), message(message), label(label) {
    if (font.width <= 0 || font.height <= 0) throw std::invalid_argument("Invalid dialog font");
    if (std::count(message.begin(), message.end(), u'\n') != 1 || label.empty())
        throw std::invalid_argument("Expected two message lines and a button label");
}

void NewLicense::draw(DrawList& out, const PageFrame& frame) const {
    bubble(out, font, message, slide(frame), Window::half);
    okButton(out, font, label, frame, retro);
}

CreateDialogs::CreateDialogs(bool retro, const Font& font, const Font& extension,
                             std::span<const std::uint8_t> menuBmg, std::u16string_view playerName)
    : retro(retro), font(font), extension(extension), confirmation(readMessage(menuBmg, 0x83f)),
      label(readMessage(menuBmg, 0x7d0)), status(readMessage(menuBmg, 0x867)), description(readMessage(menuBmg, 0x814)) {
    if (font.width <= 0 || font.height <= 0 || extension.width <= 0 || extension.height <= 0)
        throw std::invalid_argument("Invalid dialog font");
    constexpr std::u16string_view nameField{u"\x1a\x0802\x0012\0", 4};
    const auto start = confirmation.find(nameField);
    if (start == confirmation.npos) throw std::invalid_argument("Expected a player name in the confirmation");
    confirmation.replace(start, nameField.size(), playerName);
}

void CreateDialogs::confirm(DrawList& out, const PageFrame& frame) const {
    bubble(out, font, confirmation, slide(frame), Window::half);
    okButton(out, font, label, frame, retro);
}

void CreateDialogs::saved(DrawList& out, const PageFrame& frame) const {
    bubble(out, font, status, slide(frame), Window::quarter);
}

void CreateDialogs::notice(DrawList& out, const PageFrame& frame, unsigned creationAge, bool wheel) const {
    const float offset = slide(frame);
    bubble(out, font, description, offset, Window::full);
    // The clock starts on the first license prompt's OK, before choosing a guest.
    const bool pressed = (creationAge + 3) % 60 >= 30;
    const Pane pane{(offset + 240.f) * rootY, -155 * rootY, 1.5f * rootX, 1.5f * rootY};
    confirmIcon(out, extension, pane, wheel, pressed, 0);
}

void drawHelpDialog(DrawList& out, const Font& font, const Font& extension, std::u16string_view message,
                    const PageFrame& frame, unsigned sectionAge, bool wheel) {
    const float hidden = frame.sinceLeave < 0 ? 1.f - .1f * std::clamp(int(std::min(frame.tick, 11u)) - 1, 0, 10)
                                              : .1f * (std::min(frame.sinceLeave, 9) + 1);
    const float scale = 1.f - hidden;
    auto& shade = rectangle(out, {0, 0}, {-475, 241.5f, 475, -241.5f}, {0, 0, 16, 8},
                            "message_window/timg/tt_pattern_chek_32x32.tpl");
    shade.low = {170, 171, 183, 0};
    shade.high = {191, 191, 191, 255};
    shade.wrapU = shade.wrapV = Wrap::repeat;
    shade.layer = 5;
    for (auto& vertex : shade.vertices) vertex.tint[3] = int(scale * 255) * 192 / 255;
    // Each control grows about its own pivot, before applying widescreen correction.
    constexpr float aspect = 608.f / 832;
    const float button = (1.5f * scale) * rootY;
    const Pane icon{240 * rootY, -155 * rootY, button * aspect, button};
    confirmIcon(out, extension, icon, wheel, (sectionAge + 1) % 60 >= 30, 5);
    const float panel = scale * rootY;
    bubble(out, font, message, {0, 15 * rootY, panel * aspect, panel}, Window::full, 5.5f);
}

}  // namespace native::menu
