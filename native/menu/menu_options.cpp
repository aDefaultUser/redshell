#include "menu_options.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

#include "prompt/animation/prompt_animation.hpp"
#include "prompt/fonts/message.hpp"

namespace native::menu {
namespace {

using prompt::detail::opacity;
using prompt::detail::sample;

constexpr float wide = 608.f / 832;
constexpr float root = 1.000000119f;
constexpr float buttonScale = .8f * root;

struct Transform {
    float x, y, sx, sy;

    Vertex project(Vertex point) const {
        const float tx = sx * point.x + x;
        const float ty = sy * point.y + y;
        point.x = (tx * (1.f / 304) * 304.f + 304.f) * (2.f / 640) - 1;
        point.y = (ty * (1.f / 228) * -228.f + 228.f) * (2.f / 528) - 1;
        return point;
    }
};

DrawList caption(const Font& font, std::u16string_view text) {
    const float scale = 27.3f / font.width;
    constexpr float spacing = -1.f;
    float width = -spacing;
    for (const auto ch : text) width += font.lookup(ch).advance * scale + spacing;
    DrawList line;
    line.reserve(text.size());
    float cursor = -width;
    const auto fixed = [](float value) { return std::trunc(value * 64) / 64; };
    for (const auto ch : text) {
        const auto& glyph = font.lookup(ch);
        const auto& sheet = font.sheets.at(glyph.sheet);
        const float left = cursor + glyph.left * scale;
        const float x0 = fixed(left), x1 = fixed(left + glyph.width * scale);
        const float y = fixed(33.1499977f * .5f);
        cursor += glyph.advance * scale + spacing;
        const float u0 = float(glyph.x - 1) / sheet.width;
        const float v0 = float(glyph.y - 1) / sheet.height;
        const float u1 = float(glyph.x - 1 + glyph.width) / sheet.width;
        const float v1 = float(glyph.y - 1 + font.cellHeight) / sheet.height;
        auto& q = line.emplace_back();
        q.image = "font/kart_kanji_font.brfnt#" + std::to_string(glyph.sheet);
        q.paint = Paint::glyph;
        q.vertices = {{{x0, y, u0, v0}, {x1, y, u1, v0}, {x1, -y, u1, v1}, {x0, -y, u0, v1}}};
    }
    return line;
}

enum class Control { options, licenseSettings, singleSettings };

struct Light {
    float x = 1, y = 1;
    int alpha{};
};

struct Style {
    float size = .9f;
    Color letters{0, 150, 210, 0};
    Light pulse{0, 0};
    Light iconClick{1.79842496f, 1.79842496f};
    Light iconFocus{1.8f, 1.80013692f};
    Light textClick, textFocus;
};

Light pulse(int ticks, bool single) {
    // The 92-frame loop starts with two 30-frame waves. The third lasts 32.
    const int phase = ticks % 92;
    const bool longWave = phase >= 60;
    const float time = float(longWave ? phase - 60 : phase % 30);
    const float length = longWave ? 31.f : 29.f;
    const float slope = longWave ? .0148402564f : .0158637222f;
    const float start = single ? 1.20746684f : 1.00773668f;
    const float end = single ? 1.6675148f : 1.46778464f;
    const float size = sample(time, {0, start, slope}, {length, end, slope});
    return {size, size, opacity(sample(time, {0, 255, 0}, {length, 0, 0}))};
}

Style animate(const PageFrame& frame, bool single) {
    const int id = single ? 5 : 4;
    Style s;
    // The highlight finishes even if another control takes focus.
    const int focusTime = frame.sinceFocus[id] >= 0 ? frame.sinceFocus[id] : (frame.focus == id ? frame.sinceMove : -1);
    const int light = frame.focus == id && frame.sinceClick >= 0 ? frame.sinceClick : focusTime;
    if (light >= 0 && light < 30) {
        const float t = float(light + 1);
        const float scale = sample(t, {0, 1.01154649f, 0}, {30, 1, 0});
        const int alpha = opacity(sample(t, {0, 200, 0}, {30, 0, 0}));
        s.textFocus = {scale, scale, alpha};
        s.iconFocus = {1.8f, sample(t, {0, 1.85694134f, 0}, {30, 1.80013692f, 0}), alpha};
    }

    if (frame.focus != id) {
        if (frame.previous == id && frame.sinceMove >= 0 && frame.sinceMove < 4) {
            const float t = float(frame.sinceMove + 1);
            s.size = sample(t, {-1, 1, 0}, {4, .9f, -.0200000051f});
            s.pulse.alpha = opacity(sample(t, {-1, 255, 0}, {4, 0, 0}));
            s.letters = {opacity(sample(t, {-1, 136, -27.2f}, {4, 0, -27.2f})),
                         opacity(sample(t, {-1, 136, 2.8f}, {4, 150, 2.8f})),
                         opacity(sample(t, {-1, 0, 42}, {4, 210, 42})), 0};
        }
        return s;
    }

    if (focusTime >= 0 && focusTime < 3) {
        const float t = float(focusTime + 1);
        s.size = sample(t, {0, .9f, .0333333425f}, {3, 1, 0});
        const float slope = single ? .402488947f : .335912228f;
        const float size = sample(t, {0, 0, slope}, {3, single ? 1.20746684f : 1.00773668f, slope});
        s.pulse = {size, size, opacity(sample(t, {0, 0, 85}, {3, 255, 0}))};
        s.letters = {opacity(sample(t, {0, 0, 0}, {3, 136, 0})), opacity(sample(t, {0, 150, 0}, {3, 136, 0})),
                     opacity(sample(t, {0, 210, 0}, {3, 0, 0})), 0};
    } else {
        s.size = 1;
        s.letters = {136, 136, 0, 0};
        s.pulse = pulse(focusTime < 0 ? int(frame.tick % 92) + 1 : focusTime - 3, single);
    }

    if (frame.sinceClick >= 0 && frame.sinceClick < 30) {
        const float t = float(frame.sinceClick + 1);
        s.textClick = {sample(t, {1, 1.17103839f, .0272855274f}, {30, 1, -.00589787541f}),
                       sample(t, {1, .763517976f, .0266610552f}, {30, 1, 0}),
                       opacity(sample(t, {0, 211, -8.43999958f}, {25, 0, 0}))};
        s.iconClick = {sample(t, {1, 2.67747736f, .0272855274f}, {30, 1.79842496f, -.0303121526f}),
                       sample(t, {1, 1.24662209f, .0266610552f}, {30, 1.79842496f, 0}),
                       opacity(sample(t, {0, 255, -10.1999998f}, {25, 0, 0}))};
    }
    return s;
}

float offset(const PageFrame& frame, Control control) {
    const bool single = control == Control::singleSettings;
    if (frame.sinceLeave >= 0) {
        const int delay = single && frame.backward ? 3 :
                          control == Control::licenseSettings && !frame.backward ? 2 : 0;
        const float progress = .1f * std::clamp(frame.sinceLeave - delay, 0, 10);
        return (frame.backward ? 608.f : -608.f) * progress;
    }
    int delay = 2;
    if (control == Control::licenseSettings) delay = frame.enteringBackward ? 1 : 4;
    if (single && frame.enteringBackward) delay = 5;
    const float progress = .1f * std::clamp(int(frame.tick) - delay, 0, 10);
    return (frame.enteringBackward ? -608.f : 608.f) * (1.f - progress);
}

void emit(DrawList& out, const DrawList& caption, const PageFrame& frame, Control control) {
    const bool top = control == Control::licenseSettings;
    const bool single = control == Control::singleSettings;
    const auto style = animate(frame, single);
    const float layer = top ? .15f : 0.f;
    const float x = ((single ? 260.f : top ? 240.f : 230.f) + offset(frame, control)) * root;
    const float y = (single ? 180.f : top ? 195.f : 197.f) * root - 20 * buttonScale;
    const float size = buttonScale * style.size;
    const auto image = single ? "button/timg/tt_open_icon_rule_000.tpl"
                       : top  ? "button/timg/tt_open_icon_lisense_000.tpl"
                              : "button/timg/tt_open_icon_option_000.tpl";
    const auto picture = [&](std::string_view name, float half, float cy, Light effect, Color low, Color high,
                             Paint paint = Paint::texture) {
        const Transform transform{x, y + cy * size, size * (wide * effect.x), size * effect.y};
        auto& q = out.emplace_back();
        q.image = name;
        q.layer = layer;
        q.paint = paint;
        q.low = low;
        q.high = high;
        const Color tint{255, 255, 255, effect.alpha};
        q.vertices = {{transform.project({-half, half, 0, 0, tint}), transform.project({half, half, 1, 0, tint}),
                       transform.project({half, -half, 1, 1, tint}), transform.project({-half, -half, 0, 1, tint})}};
    };
    constexpr float shadowY = 19.9999905f;
    constexpr Color whitePoint{255, 255, 255, 0};
    picture(image, 34, shadowY, {1.3f, 1.3f, 255}, {121, 121, 255, 0}, {106, 104, 255, 255});
    picture(image, 32, 20, {1.2f, 1.2f, 255}, clear, {217, 255, 255, 255});
    if (single) {
        picture("button/timg/tt_glass_sphere_waku_sono1.tpl", 64, 20.2222195f, {.75f, .75f, 255}, {205, 205, 205, 0},
                white);
        auto& rim = out.back().vertices;
        rim[0].tint = rim[2].tint = {255, 255, 0, 255};
        rim[1].tint = {170, 127, 0, 255};
        rim[3].tint = {145, 116, 0, 255};
        picture("button/timg/tt_glass_sphere_sono3.tpl", 64, 20, {.75f, .75f, 255}, clear, white);
        auto& glass = out.back().vertices;
        glass[2].tint[3] = glass[3].tint[3] = 120;
        picture("button/timg/tt_gr_maru_normal_00.tpl", 49, 20, style.pulse, {255, 255, 0, 0}, white, Paint::shine);
        picture(image, 32, shadowY, style.iconFocus, whitePoint, white);
        picture(image, 32, shadowY, style.iconClick, whitePoint, white);
    } else {
        picture(image, 32, shadowY, style.iconClick, whitePoint, white);
        picture(image, 32, shadowY, style.iconFocus, whitePoint, white);
        picture("button/timg/tt_gr_maru_normal_00.tpl", 49, 20, style.pulse, {255, 255, 0, 0}, white, Paint::shine);
        if (top) picture("mii-small/0", 32, 20, {1.1f, 1.1f, 255}, clear, white);
        picture("button/timg/tt_glass_sphere_sono3.tpl", 64, 20, {1, 1, 255}, clear, white);
    }
    const float textScale = 1.2f * size;
    const auto text = [&](float dy, Light effect, Color low, Color high, float dx = -17) {
        const Transform transform{x + dx * textScale, y + dy * textScale, textScale * (wide * effect.x),
                                  textScale * effect.y};
        for (const auto& letter : caption) {
            auto& q = out.emplace_back(letter);
            q.layer = layer;
            q.low = low;
            q.high = high;
            q.multiply[3] = effect.alpha;
            for (auto& vertex : q.vertices) vertex = transform.project(vertex);
        }
    };
    text(-5, {1, 1, 255}, clear, {0, 0, 0, 255});
    text(-2, {1, 1, 255}, style.letters, white);
    text(-2, style.textClick, {228, 255, 174, 0}, {170, 255, 0, 255});
    text(single ? -2.00000572f : -2.f, style.textFocus, whitePoint, white, single ? -17.0000019f : -17.f);
}
}  // namespace

OptionsButton::OptionsButton(bool retro, const Font& font)
    : options(caption(font, retro ? u"Settings" : u"Options")),
      licenseSettings(caption(font, retro ? u"License Settings" : u"Licence Settings")) {}

OptionsButton::OptionsButton(const Font& font, std::span<const std::uint8_t> menuBmg)
    : options(caption(font, readMessage(menuBmg, 0x1b58))),
      licenseSettings(caption(font, readMessage(menuBmg, 0x7df))) {}

void OptionsButton::draw(DrawList& out, const PageFrame& frame) const { emit(out, options, frame, Control::options); }
void OptionsButton::drawLicenseSettings(DrawList& out, const PageFrame& frame) const {
    emit(out, licenseSettings, frame, Control::licenseSettings);
}

SingleSettingsButton::SingleSettingsButton(const Font& font) : settings(caption(font, u"Settings")) {}
SingleSettingsButton::SingleSettingsButton(const Font& font, std::span<const std::uint8_t> menuBmg)
    : settings(caption(font, readMessage(menuBmg, 0x2900))) {}
void SingleSettingsButton::draw(DrawList& out, const PageFrame& frame) const {
    emit(out, settings, frame, Control::singleSettings);
}

}  // namespace native::menu
