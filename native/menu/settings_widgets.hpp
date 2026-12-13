#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>

#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "navigation.hpp"
#include "prompt/animation/prompt_animation.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu::settings_widgets {
using port::license::Hover;
using prompt::detail::opacity;
using prompt::detail::sample;
using BytesView = std::span<const std::uint8_t>;
constexpr float root = 1.000000119f;
constexpr float wide = 608.f / 832;
constexpr Color black{0, 0, 0, 255};
constexpr Color whitePoint{255, 255, 255, 0};

struct Transform {
    float x{}, y{}, sx = root, sy = root;
    Transform child(float dx, float dy, float scaleX = 1, float scaleY = 1) const {
        return {x + dx * sx, y + dy * sy, sx * scaleX, sy * scaleY};
    }
    Vertex project(Vertex v) const {
        const float px = x + v.x * sx, py = y + v.y * sy;
        v.x = (px * (1.f / 304) * 304 + 304) * (2.f / 640) - 1;
        v.y = (py * (1.f / 228) * -228 + 228) * (2.f / 528) - 1;
        return v;
    }
};

inline unsigned word(BytesView data, std::size_t offset) {
    if (offset > data.size() || data.size() - offset < 4) throw std::runtime_error("Truncated options layout");
    return (unsigned(data[offset]) << 24) | (unsigned(data[offset + 1]) << 16) | (unsigned(data[offset + 2]) << 8) |
           data[offset + 3];
}
inline float number(BytesView data, std::size_t offset) {
    const auto v = std::bit_cast<float>(word(data, offset));
    if (!std::isfinite(v) || std::abs(v) > 8192) throw std::runtime_error("Invalid options pane");
    return v;
}

struct Layout {
    BytesView data;
    explicit Layout(const MenuResources& resources, std::string_view name) : data(resources.at(name)) {
        if (word(data, 0) != 0x524c5954 || word(data, 8) != data.size())
            throw std::runtime_error("Invalid options layout");
    }
    BytesView pane(std::string_view name) const {
        for (std::size_t i = word(data, 12) >> 16; i < data.size();) {
            const auto size = word(data, i + 4);
            if (size < 8 || size > data.size() - i) throw std::runtime_error("Truncated options pane");
            const auto tag = word(data, i);
            if (size >= 76 && (tag == 0x70696331 || tag == 0x74787431 || tag == 0x70616e31)) {
                const auto p = reinterpret_cast<const char*>(data.data() + i + 12);
                if (name.size() <= 16 && std::string_view(p, name.size()) == name &&
                    (name.size() == 16 || !p[name.size()]))
                    return data.subspan(i, size);
            }
            i += size;
        }
        throw std::runtime_error("Missing options pane " + std::string(name));
    }
};

inline Transform child(Transform parent, BytesView data) {
    return parent.child(number(data, 36), number(data, 40), number(data, 60) * ((data[8] & 4) ? wide : 1.f),
                        number(data, 64));
}

struct Picture {
    Quad quad;
    float x, y, sx, sy;
    int alpha;

    Picture(const Layout& layout, std::string_view name, std::string_view texture, float layer, bool cutout = false) {
        const auto p = layout.pane(name);
        if (p.size() < 128 || p[9] > 8 || !p[94]) throw std::runtime_error("Invalid options picture");
        quad.image = texture;
        quad.layer = layer;
        quad.cutout = cutout;
        alpha = p[10];
        x = number(p, 36);
        y = number(p, 40);
        sx = number(p, 60) * ((p[8] & 4) ? wide : 1.f);
        sy = number(p, 64);
        const float w = number(p, 68), h = number(p, 72);
        const float x0 = -.5f * (p[9] % 3) * w, y0 = .5f * (p[9] / 3) * h;
        constexpr std::array<int, 4> order{0, 1, 3, 2};
        for (unsigned i = 0; i < 4; ++i) {
            const int n = order[i];
            const auto rgba = p.subspan(76 + n * 4, 4);
            quad.vertices[i] = {x0 + (n % 2) * w,
                                y0 - (n / 2) * h,
                                number(p, 96 + 8 * n),
                                number(p, 100 + 8 * n),
                                {rgba[0], rgba[1], rgba[2], rgba[3]}};
        }
    }

    Transform local(Transform parent) const { return parent.child(x, y, sx, sy); }

    Quad& draw(DrawList& out, Transform parent = {}, int opacityOverride = -1) const {
        auto& q = out.emplace_back(quad);
        const auto t = local(parent);
        const int a = opacityOverride < 0 ? alpha : opacityOverride;
        for (auto& v : q.vertices) {
            v = t.project(v);
            v.tint[3] = v.tint[3] * a / 255;
        }
        return q;
    }
};

struct Label {
    DrawList glyphs;
    Transform local;
    Label() = default;
    Label(const Font& font, BytesView p, std::u16string_view text) {
        if (p.size() < 116 || p[9] > 8 || font.width <= 0) throw std::runtime_error("Invalid options text");
        local = child({}, p);
        float size = 1.f;
        if (text.size() >= 4 && text[0] == 0x1a && text[1] == 0x0800 && text[2] == 0) {
            size = text[3] / 100.f;
            text.remove_prefix(4);
        }
        const float width = number(p, 68), scale = number(p, 100) * size / font.width;
        const float height = std::min(number(p, 104) * size, number(p, 72));
        if (width <= 0 || scale <= 0 || height <= 0) throw std::runtime_error("Invalid options text dimensions");
        const auto fixed = [](float x) { return std::trunc(x * 64) / 64; };
        float length = 0;
        for (auto c : text) length += font.lookup(c).advance * scale;
        const float fit = length > width ? width / length : 1.f;
        const float origin = -width * (.5f * (p[9] % 3)) + std::max(0.f, width - length) * (.5f * (p[84] % 3));
        const float h = fixed(height * .5f);
        float cursor = 0;
        glyphs.reserve(text.size());
        for (auto c : text) {
            const auto& g = font.lookup(c);
            const auto& atlas = font.sheets.at(g.sheet);
            const float advance = scale * g.advance;
            auto edge = [&](int bearing) {
                return fixed(origin + fit * (cursor + (g.advance ? advance * bearing / g.advance : 0.f)));
            };
            const float l = edge(g.left), r = edge(g.left + g.width);
            const float u0 = float(g.x - 1) / atlas.width, u1 = float(g.x - 1 + g.width) / atlas.width;
            const float v0 = float(g.y - 1) / atlas.height, v1 = float(g.y - 1 + font.cellHeight) / atlas.height;
            auto& q = glyphs.emplace_back();
            q.image = "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet);
            q.paint = Paint::glyph;
            q.vertices = {{{l, h, u0, v0}, {r, h, u1, v0}, {r, -h, u1, v1}, {l, -h, u0, v1}}};
            cursor += advance;
        }
    }

    void draw(DrawList& out, Transform transform, float layer, Color low, Color high = white, int alpha = 255) const {
        for (const auto& glyph : glyphs) {
            auto& q = out.emplace_back(glyph);
            q.layer = layer;
            q.low = low;
            q.high = high;
            q.multiply[3] = alpha;
            for (auto& v : q.vertices) v = transform.project(v);
        }
    }
};

inline int fade(int remaining) {
    const int a = std::clamp(remaining, 0, 10);
    return (100 - a * a) * 255 / 100;
}

inline float slide(const PageFrame& f, int delay, int last) {
    if (f.sinceLeave >= 0) {
        const auto start = f.backward ? last - delay : delay;
        return (f.backward ? 608.f : -608.f) * (.1f * std::clamp(f.sinceLeave + 1 - start, 0, 10));
    }
    const auto start = f.enteringBackward ? last - delay : delay;
    return (f.enteringBackward ? -608.f : 608.f) * (1.f - .1f * std::clamp(int(f.tick) - 1 - start, 0, 10));
}

struct ButtonState {
    Hover hover;
    unsigned phase = 30;
    int flash = 30;

    // A new hover can restart the flash while the click pulse is still fading.
    int flashAge(int click) const { return click < 0 ? flash : std::min(flash, click); }

    void advance(bool focus, bool childPane = false) {
        const auto old = hover.state;
        const auto frame = hover.frame;
        hover.advance(focus, 6.f, 100.f, 92.f);
        // Child panes use a normalized offset when reversing an unfinished hover track.
        if (childPane && old == Hover::State::selecting && !focus) hover = {Hover::State::releasing, 2.f - frame / 4.f};
        if (childPane && old == Hover::State::releasing && focus) hover = {Hover::State::selecting, 2.f - frame / 6.f};
        if (hover.state == Hover::State::free)
            phase = 30;
        else if (old != Hover::State::free)
            phase = (phase + 1) % 199;
        if (focus && (old == Hover::State::free || old == Hover::State::releasing))
            flash = 0;
        else if (flash < 30)
            ++flash;
    }

    float scale() const {
        switch (hover.state) {
            case Hover::State::free:
                return .9f;
            case Hover::State::selected:
                return 1.f;
            case Hover::State::selecting:
                return sample(hover.frame, {0, .9f, .0333333425f}, {3, 1, .0333333425f});
            case Hover::State::releasing:
                return sample(hover.frame, {0, 1, -.0200000051f}, {5, .9f, -.0200000051f});
        }
        return 1;
    }
    int shade() const {
        switch (hover.state) {
            case Hover::State::free:
                return 100;
            case Hover::State::selected:
                return 0;
            case Hover::State::selecting:
                return opacity(sample(hover.frame, {0, 100, -50}, {2, 0, -50}));
            case Hover::State::releasing:
                return opacity(sample(hover.frame, {0, 0, 20}, {5, 100, 20}));
        }
        return 0;
    }
    Color ink(Color free, Color selected) const {
        if (hover.state == Hover::State::selected) return selected;
        if (hover.state == Hover::State::free) return free;
        for (int i = 0; i < 3; ++i) {
            const float start = free[i], end = selected[i], slope = (start - end) / 5;
            free[i] = opacity(hover.state == Hover::State::selecting
                                  ? sample(hover.frame, {0, start, 0}, {3, end, (end - start) / 3})
                                  : sample(hover.frame, {0, end, slope}, {5, start, slope}));
        }
        return free;
    }
};

inline float checkOffset(unsigned phase) {
    const auto scroll = sample(float(phase), {0, 0, .025f}, {200, 5, .025f});
    return (scroll + .5f) - .5f;
}

inline void scrollCheck(Quad& quad, unsigned phase) {
    const auto offset = checkOffset(phase);
    for (auto& v : quad.vertices) v.u += offset;
}

struct Glow {
    float sx, sy;
    int alpha;
};

inline Glow clickLight(int age) {
    const float t = age < 0 ? 30 : age + 1;
    return {sample(t, {1, 1.84904635f, .0272855274f}, {30, 1, -.0292774606f}),
            sample(t, {1, .602513433f, .0266610552f}, {30, 1, 0}), opacity(sample(t, {0, 255, -10.2f}, {25, 0, 0}))};
}

inline Glow focusFlash(int age, float peak = 1.05680442f) {
    const float t = age < 0 ? 30 : age + 1;
    const auto zoom = sample(t, {0, peak, 0}, {30, 1, 0});
    return {zoom, zoom, opacity(sample(t, {0, 200, 0}, {30, 0, 0}))};
}

struct Caption {
    Label text, light, flash;
    Caption(const Font& font, const Layout& pane, std::u16string_view value, bool settings)
        : text(font, pane.pane("text"), value), light(font, pane.pane("text_light_01"), value) {
        if (!settings) flash = Label(font, pane.pane("text_light_02"), value);
    }

    void draw(DrawList& out, Transform button, const ButtonState& state, int click, bool settings) const {
        const float t = state.flashAge(click) + 1;
        if (settings) {
            const float x = t < 5    ? sample(t, {0, 1, 0}, {5, 1.05439782f, 0})
                            : t < 11 ? sample(t, {5, 1.05439782f, 0}, {11, 1.01198483f, -.00217951788f})
                                     : sample(t, {11, 1.01198483f, -.00217951788f}, {30, 1, 0});
            const float y = t < 21 ? sample(t, {1, .851579428f, .0141956331f}, {21, .993467689f, .00107982953f})
                                   : sample(t, {21, .993467689f, .00107982953f}, {30, 1, 0});
            const Color low{opacity(sample(t, {0, 255, 3.54838705f}, {30, 140, -3.83333325f})),
                            opacity(sample(t, {0, 255, 2.74193549f}, {30, 105, -5})),
                            opacity(sample(t, {0, 255, .483870953f}, {30, 20, -7.83333349f})), 0};
            text.draw(out, button.child(0, 0, x, y), 2, low);
        } else {
            text.draw(out, button, 2, state.ink({30, 20, 5, 0}, clear), state.ink({150, 140, 128, 255}, white));
        }
        const auto pulse = clickLight(click);
        light.draw(out, button.child(0, 0, pulse.sx, pulse.sy), 2, {228, 255, 174, 0}, {170, 255, 0, 255}, pulse.alpha);
        if (!settings) {
            const auto glow = focusFlash(state.flashAge(click), 1.25f);
            flash.draw(out, button.child(0, 0, glow.sx, glow.sy), 2.25f, whitePoint, white, glow.alpha);
        }
    }
};

struct ButtonArt {
    std::vector<Picture> parts;
    ButtonArt(const Layout& pane, bool retro, bool settings) {
        auto part = [&](std::string_view name, float layer, Color high = black, Color low = clear) {
            auto& p = parts.emplace_back(pane, name, "button/timg/tt_pattern_chek_bokashi_32x32.tpl", layer);
            p.quad.wrapU = p.quad.wrapV = Wrap::repeat;
            p.quad.high = high;
            p.quad.low = low;
        };
        part("color_base", 1.5f);
        part("shadow", .5f, {0, 0, 0, 150});
        part("fuchi_black", .5f);
        if (retro)
            part("fuchi_pattern", .5f, {205, 205, 205, 253}, {255, 255, 255, 253});
        else
            part("fuchi_pattern", .5f, {210, 170, 0, 255}, {255, 255, 0, 255});
        part("shadow_top_l", 1.75f);
        part("shadow_top_r", settings ? 3.f : 1.75f);
        part("shadow_bottom_l", 1.75f);
        part("shadow_bottom_r", 1.75f);
        part("color_down", 2.25f);
        part("hi_light_left", 1.75f, white, whitePoint);
        part("hi_light_right", settings ? 5.5f : 1.75f, white, whitePoint);
    }

    void draw(DrawList& out, Transform button, const ButtonState& state, const Caption& caption, int click,
              bool settings, bool gold = false) const {
        auto& base = parts[0].draw(out, button);
        base.low = base.high = gold ? Color{210, 170, 0, 70} : Color{0, 0, 0, 70};
        parts[1].draw(out, button);
        parts[2].draw(out, button);
        scrollCheck(parts[3].draw(out, button), state.phase);
        for (unsigned n = 4; n < 8; ++n) parts[n].draw(out, button);
        caption.draw(out, button, state, click, settings);
        parts[8].draw(out, button, state.shade());
        parts[9].draw(out, button);
        parts[10].draw(out, button);
    }
};

inline void bottom(DrawList& out, const Layout& layout, float layer) {
    const Picture left(layout, "obi_base_l", "bg/timg/tt_obi_bottom_left_000.tpl", layer, true);
    left.draw(out);
    Picture(layout, "obi_base_r", "bg/timg/tt_obi_bottom_right_000.tpl", layer, true).draw(out, left.local({}));
    Picture(layout, "obi_base_c", "bg/timg/tt_obi_bottom_curve_000.tpl", layer, true).draw(out, left.local({}));
    Picture(layout, "check", "bg/timg/tt_obi_check_000.tpl", layer).draw(out);
}

struct HelpPanel {
    DrawList trim;
    std::vector<Picture> plates;
    HelpPanel() = default;
    HelpPanel(const MenuResources& resources, bool showPlates) {
        const Layout footer(resources, "bg/blyt/obi_bottom_message.brlyt");
        if (showPlates) {
            for (std::string_view name : {"text_base", "text_base_00", "text_fuchi", "text_fuchi_00"}) {
                auto& plate = plates.emplace_back(footer, name, "bg/timg/tt_block_16x16.tpl", 0);
                if (name.starts_with("text_base")) plate.quad.low = whitePoint;
            }
        }
        bottom(trim, footer, 0);
    }
    void draw(DrawList& out, const Label& label, int alpha) const {
        for (const auto& plate : plates) plate.draw(out, {}, plate.alpha * alpha / 255);
        label.draw(out, label.local, 0, {47, 35, 71, 0}, white, alpha);
        out.insert(out.end(), trim.begin(), trim.end());
    }
};

}  // namespace native::menu::settings_widgets
