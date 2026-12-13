#include "mod_settings_view.hpp"

#include <numbers>
#include <optional>

#include "menu_navigation_detail.hpp"
#include "mod_settings.hpp"
#include "settings_widgets.hpp"

namespace native::menu {
namespace {
using namespace settings_widgets;
using port::mod_settings::Field;
using port::mod_settings::Flow;
using port::mod_settings::Page;

struct Placement {
    float x, y, sx, sy;
    int delay;

    Placement(BytesView controller, unsigned index) {
        if (word(controller, 0) != 0x62637472) throw std::runtime_error("Invalid settings control");
        const auto table = word(controller, 12) & 0xffff;
        if (index >= (word(controller, table) & 0xffff)) throw std::out_of_range("Missing settings position");
        const auto base = table + 12 + 60 * index;
        x = number(controller, base + 32);
        y = number(controller, base + 36);
        sx = number(controller, base + 44);
        sy = number(controller, base + 48);
        delay = int(number(controller, base + 8));
    }

    Transform place(const PageFrame& f, int last) const {
        return Transform{}.child(x + slide(f, delay, last), y, sx, sy);
    }
};

struct ModButton {
    Placement placement;
    Caption caption;
    ButtonState state;

    ModButton(const Font& font, const Layout& pane, BytesView control, unsigned index, std::u16string_view title)
        : placement(control, index), caption(font, pane, title, true) {}

    void draw(DrawList& out, const PageFrame& f, int last, const ButtonArt& art, int click) const {
        const auto scale = state.scale();
        const auto button = placement.place(f, last).child(0, 0, scale * wide, scale);
        art.draw(out, button, state, caption, click, true);
    }
};

struct BackButton {
    const Font &normal, &extension;
    std::u16string label;
    ButtonState state;

    BackButton(const Font& font, const Font& icons, std::u16string_view message) : normal(font), extension(icons) {
        constexpr std::u16string_view prefix{u"\u2190\x1a\x0802\x0017\0", 5};
        if (!message.starts_with(prefix)) throw std::runtime_error("Invalid Back command");
        label = message.substr(prefix.size());
    }

    void draw(DrawList& out, int click) const {
        using namespace navigation_detail;
        float zoom = 1, shade = 128, gray = 90;
        const auto frame = state.hover.frame;
        if (state.hover.state == Hover::State::selected) {
            zoom = 1.1f;
            shade = 0;
            gray = 72;
        } else if (state.hover.state == Hover::State::releasing) {
            zoom = sample(frame, {0, 1.1f, 0}, {5, 1, -.0200000051f});
            shade = sample(frame, {0, 0, 25.6f}, {5, 128, 25.6f});
            gray = sample(frame, {0, 72, 3.6f}, {5, 90, 3.6f});
        } else if (state.hover.state == Hover::State::selecting) {
            zoom = sample(frame, {0, 1, .0333333425f}, {3, 1.1f, 0});
            shade = sample(frame, {0, 128, -64}, {2, 0, -64});
            gray = sample(frame, {0, 90, -6}, {3, 72, -6});
        }
        const Pane anchor{-225.f * rootY, -185.f * rootY};
        const auto button = anchor.child(16, 0, zoom, zoom);
        const auto start = out.size();
        backPlates(out, button, true, checkOffset(state.phase), opacity(shade));
        const int c = opacity(gray);
        backText(out, button.child(-.5f, 1), normal, extension, true, label, {whitePoint, {c, c, c, 255}, 255});
        const auto pulse = clickLight(click);
        backText(out, button.child(-3, 1, pulse.sx, pulse.sy), normal, extension, true, label,
                 {{228, 255, 174, 0}, {170, 255, 0, 255}, pulse.alpha});
        const auto glow = focusFlash(state.flashAge(click));
        backText(out, button.child(-3, 1, glow.sx, glow.sy), normal, extension, true, label,
                 {whitePoint, white, glow.alpha});
        backGlass(out, button);
        for (auto i = start; i < out.size(); ++i) out[i].layer = i == start ? 2.f : i < start + 3 ? 1.f : 2.5f;
    }
};

// The menu raises active controls with an in-place selection sort. Ties retain the
// order produced by earlier swaps, including on subsequent visits to this page.
template <class Rank>
void sortControls(std::vector<unsigned>& order, Rank rank) {
    for (auto i = order.begin(); i != order.end(); ++i)
        std::iter_swap(i, std::min_element(i, order.end(), [&](unsigned a, unsigned b) { return rank(a) < rank(b); }));
}

struct Grid {
    std::vector<ModButton> buttons;
    std::vector<unsigned> order;
    static constexpr unsigned back = 14;

    void draw(DrawList& out, const PageFrame& f, const Flow& flow, const MenuResources& resources, const Font& normal,
              const ButtonArt& art, BackButton& cancel) {
        if (buttons.empty()) {
            const Layout layout(resources, "button/blyt/SettingsButton.brlyt");
            const auto& controls = resources.at("button/ctrl/SettingsPageSelect.brctr");
            for (unsigned i = 0; i < flow.gridCount(); ++i)
                buttons.emplace_back(normal, layout, controls, i, resources.message(flow.gridLabel(i)));
        }
        if (!f.tick) {
            if (order.empty() || !flow.delay) {
                order.clear();
                for (unsigned i = 2; i < buttons.size(); ++i) order.push_back(i);
                order.insert(order.end(), {1, 0, back});
            }
            for (auto& button : buttons) button.state = {};
            cancel.state = {};
            cancel.state.hover.state = Hover::State::selected;
            cancel.state.phase = 0;
        } else {
            for (unsigned i = 0; i < buttons.size(); ++i) buttons[i].state.advance(i == flow.focus);
            cancel.state.advance(flow.focus == back);
        }
        sortControls(order, [&](unsigned i) {
            const auto& state = i == back ? cancel.state : buttons[i].state;
            return state.hover.state != Hover::State::free;
        });
        for (unsigned i : order) {
            if (i == back)
                cancel.draw(out, flow.reverse ? f.sinceClick : -1);
            else
                buttons[i].draw(out, f, 0, art, i == flow.focus && !flow.reverse ? f.sinceClick : -1);
        }
    }
};

struct Strip : Picture {
    Strip(const Layout& layout, std::string_view name, float layer, Color high = black, Color low = clear)
        : Picture(layout, name, "control/timg/tt_pattern_chek_bokashi_32x32.tpl", layer) {
        quad.high = high;
        quad.low = low;
        quad.wrapU = quad.wrapV = Wrap::repeat;
    }
};

constexpr Color silver{205, 205, 205, 253};
constexpr Color bright{255, 255, 255, 253};
constexpr Color shadowInk{0, 0, 0, 150};
constexpr Color orange{255, 140, 0, 255};

// The menu interpolates its angular lookup with separate multiply and add.
// Rounding that product before the sum preserves the texture transform.
std::array<float, 2> menuRotation(float degrees) {
    const float cell = degrees * (256.f / 360.f);
    const double angle = (unsigned(cell) & 255) * (std::numbers::pi / 128);
    const double next = angle + std::numbers::pi / 128;
    const float t = cell - std::floor(cell);
    auto mix = [&](double a, double b) {
        auto quantize = [](double x) { return float(std::round(x * 1e6) / 1e6); };
        return quantize(a) + t * quantize(b - a);
    };
    return {mix(std::sin(angle), std::sin(next)), mix(std::cos(angle), std::cos(next))};
}

void rotateCheck(Quad& quad, unsigned phase) {
    const float degrees = phase < 100 ? sample(float(phase), {0, 0, 3.6f}, {99, 356.4f, 3.6f})
                                      : sample(float(phase), {100, 0, 3.6f}, {200, 360, 3.6f});
    const auto [s, c] = menuRotation(degrees);
    const float tx = .5f - .5f * c + .5f * s;
    const float ty = .5f - .5f * s - .5f * c;
    for (auto& v : quad.vertices) {
        const float u = v.u, w = v.v;
        v.u = (u * c - w * s) + tx;
        v.v = (u * s + w * c) + ty;
    }
}

int darkening(const ButtonState& state) {
    const float t = state.hover.frame;
    switch (state.hover.state) {
        case Hover::State::free:
            return 128;
        case Hover::State::selected:
            return 0;
        case Hover::State::selecting:
            return opacity(sample(t, {0, 128, -64}, {2, 0, -64}));
        case Hover::State::releasing:
            return opacity(sample(t, {0, 0, 25.6f}, {5, 128, 25.6f}));
    }
    return 0;
}

struct TextLayers {
    Label glyphs;
    Transform shadow, text, flash, light;
    TextLayers(const Font& font, const Layout& layout, std::u16string_view value)
        : glyphs(font, layout.pane("text"), value),
          shadow(offset(layout, "text_shadow")),
          text(offset(layout, "text")),
          flash(offset(layout, "text_light_02")),
          light(offset(layout, "text_light_01")) {}
    static Transform offset(const Layout& layout, std::string_view name) {
        return child({0, 0, 1, 1}, layout.pane(name));
    }
    static Transform apply(Transform parent, Transform local, float sx = 1, float sy = 1) {
        return parent.child(local.x, local.y, local.sx * sx, local.sy * sy);
    }
    void drawFlash(DrawList& out, Transform base, float layer, int time) const {
        const auto glow = focusFlash(time);
        glyphs.draw(out, apply(base, flash, glow.sx, glow.sy), layer, whitePoint, white, glow.alpha);
    }
    void drawLight(DrawList& out, Transform base, float layer, int time) const {
        const auto pulse = clickLight(time);
        glyphs.draw(out, apply(base, light, pulse.sx, pulse.sy), layer, {228, 255, 174, 0}, {170, 255, 0, 255},
                    pulse.alpha);
    }
};

struct RowTitle {
    Placement placement;
    Transform pane;
    std::array<Strip, 6> parts;
    TextLayers title;
    RowTitle(const Font& font, const MenuResources& resources, unsigned index, Field field, bool selector,
             const Layout& layout)
        : placement(resources.at(selector ? "control/ctrl/UpDownBase.brctr" : "control/ctrl/RadioBase.brctr"), index),
          pane(child({0, 0, 1, 1}, layout.pane("pause_w_null"))),
          parts{{{layout, "shadow", .045f, shadowInk},
                 {layout, "black_base_00", .05f},
                 {layout, "black_base", .05f},
                 {layout, "fuchi_pattern", .045f, {255, 135, 200, 255}, whitePoint},
                 {layout, "color_down_00", .05f},
                 {layout, "color_down", .05f}}},
          title(font, layout, resources.message(field.id)) {
        if (selector) {
            parts[3].quad.low = bright;
            parts[3].quad.high = silver;
        }
    }

    Transform draw(DrawList& out, const PageFrame& f, const ButtonState& state) const {
        const auto base = placement.place(f, 10);
        const auto body = base.child(pane.x, pane.y, pane.sx, pane.sy);
        for (unsigned i = 0; i < parts.size(); ++i) parts[i].draw(out, body, i == 5 ? darkening(state) : -1);
        title.glyphs.draw(out, TextLayers::apply(body, title.shadow), .05f, clear, black);
        title.glyphs.draw(out, TextLayers::apply(body, title.text), .05f, state.ink({30, 20, 5, 0}, {60, 50, 20, 0}),
                          state.ink({150, 140, 128, 255}, {255, 255, 100, 255}));
        title.drawLight(out, body, .05f, -1);
        title.drawFlash(out, body, .05f, state.flash);
        return base;
    }
};

struct Choice {
    Placement slot;
    TextLayers title;
    ButtonState state;
    int click = -1;
    int active{};
    explicit Choice(const Font& font, const MenuResources& resources, const Layout& layout, unsigned row, unsigned i,
                    Field field)
        : slot(resources.at("control/ctrl/RadioOption.brctr"), row * 4 + i),
          title(font, layout, resources.message(field.label(i))) {}
    float scale() const {
        switch (state.hover.state) {
            case Hover::State::free:
                return .9f;
            case Hover::State::selected:
                return 1.15f;
            case Hover::State::selecting:
                return sample(state.hover.frame, {0, .9f, .0833333358f}, {3, 1.15f, 0});
            case Hover::State::releasing:
                return sample(state.hover.frame, {0, 1.15f, 0}, {5, .9f, -.05f});
        }
        return 1;
    }
};

struct RadioArt {
    Layout layout;
    std::array<Strip, 10> parts;
    explicit RadioArt(const MenuResources& resources)
        : layout(resources, "control/blyt/RadioButton.brlyt"),
          parts{{{layout, "black_base", 1.55f},
                 {layout, "shadow", .05f, shadowInk},
                 {layout, "fuchi_black", .05f},
                 {layout, "fuchi_pattern", .05f, silver, bright},
                 {layout, "color_down", .05f},
                 {layout, "hi_light_right", .05f, white, whitePoint},
                 {layout, "hi_light_left", .05f, white, whitePoint},
                 {layout, "active_base", 1.55f, orange},
                 {layout, "active_base_00", .05f},
                 {layout, "active_base_01", .05f}}} {
        parts[3].quad.wrapU = parts[3].quad.wrapV = Wrap::mirror;
    }

    void draw(DrawList& out, Transform base, const Choice& option, float dx) const {
        const auto& state = option.state;
        const auto& title = option.title;
        const float s = option.scale();
        // The radio and selector positions are absolute horizontally, relative to the row vertically.
        auto button = base.child(option.slot.x, option.slot.y, s, s);
        button.x = (option.slot.x + dx) * root;
        for (unsigned i = 0; i < parts.size(); ++i) {
            auto& quad = parts[i].draw(out, button, i == 4 ? darkening(state) : i == 7 ? option.active : -1);
            if (i == 3) rotateCheck(quad, state.phase);
        }
        title.glyphs.draw(out, TextLayers::apply(button, title.shadow), 1.55f, clear, black, 150);
        auto text = TextLayers::apply(button, title.text);
        title.glyphs.draw(out, text, 1.55f, state.ink({30, 20, 5, 0}, {140, 105, 20, 0}),
                          state.ink({90, 90, 90, 255}, white));
        title.glyphs.draw(out, text, 1.55f, {30, 20, 5, 0}, white, option.active);
        title.drawLight(out, button, 1.55f, option.click);
        title.drawFlash(out, button, 1.55f, state.flashAge(option.click));
    }
};

struct Arrow {
    Placement slot;
    Transform pane;
    std::array<Strip, 5> parts;
    std::vector<Picture> icons;
    Arrow(const MenuResources& resources, bool right, const Layout& layout)
        : slot(resources.at(right ? "control/ctrl/UpDownR.brctr" : "control/ctrl/UpDownL.brctr"), right ? 1 : 0),
          pane(child({0, 0, 1, 1}, layout.pane("pause_w_fade_n"))),
          parts{{{layout, "black_base", 1.05f},
                 {layout, "shadow", .05f, shadowInk},
                 {layout, "fuchi_black", .05f},
                 {layout, "fuchi_pattern", .05f, {255, 255, 157, 253}, bright},
                 {layout, "color_down", .05f}}} {
        for (auto name : {"shadow_00", "chara", "chara_c_down", "chara_light_01", "chara_light_02"})
            icons.emplace_back(layout, name, "control/timg/tt_yajirushi_type1.tpl", 1.55f);
        icons[0].quad.high = icons[2].quad.high = black;
        icons[1].quad.low = {right ? 117 : 121, 117, 255, 0};
        icons[3].quad.low = {211, 255, 147, 0};
        icons[4].quad.low = whitePoint;
        for (auto& v : icons[4].quad.vertices) v.x = std::copysign(15.f, v.x);
        if (!right) {
            parts[0].quad.low = whitePoint;
            parts[0].quad.high = white;
        }
    }
    void draw(DrawList& out, Transform base, float dx, int click) const {
        auto anchor = base.child(slot.x, slot.y, slot.sx, slot.sy).child(pane.x, pane.y, pane.sx, pane.sy);
        anchor.x = (slot.x + dx) * root;
        const auto button = anchor.child(0, 0, 1.3f, .5f);
        for (unsigned i = 0; i < parts.size(); ++i) {
            auto& q = parts[i].draw(out, button);
            if (i == 3) scrollCheck(q, 30);
        }
        for (unsigned i = 0; i < 3; ++i) icons[i].draw(out, button);
        if (click < 0 || click >= 30) {
            icons[3].draw(out, button);
            icons[4].draw(out, button);
        } else {
            const float t = click + 1;
            Picture pulse = icons[3];
            pulse.sx = sample(t, {1, 2.79008818f, .0272855274f}, {30, 1, -.0617271774f});
            pulse.sy = sample(t, {1, 2.24422503f, .0272855274f}, {30, 1, -.0429043099f});
            pulse.draw(out, button, opacity(sample(t, {0, 255, -9.10714245f}, {28, 0, 0})));
            Picture light = icons[4];
            const float w = .5f * sample(t, {0, 20, .967741907f}, {30, 50, 0});
            const float h = .5f * sample(t, {0, 47.1825371f, 1.00000012f}, {30, 77.1825409f, 1.00000012f});
            for (auto& v : light.quad.vertices) {
                v.x = std::copysign(w, v.x);
                v.y = std::copysign(h, v.y);
            }
            light.draw(out, button, opacity(sample(t, {0, 150, 0}, {15, 0, 0})));
        }
    }
};

struct SelectorState {
    ButtonState panel;
    unsigned value{}, previous{};
    int age = 11;
    bool right = false;
    unsigned active{};
    std::array<int, 2> arrows{30, 30}, flashes{30, 30};

    void step(unsigned next, unsigned count, bool focused) {
        panel.advance(focused, true);
        for (auto& time : arrows)
            if (time < 30) ++time;
        for (auto& time : flashes)
            if (time < 30) ++time;
        if (!panel.flash) flashes.fill(0);
        if (value == next) {
            if (age < 11 && ++age == 11) flashes[active] = 0;
            return;
        }
        previous = value;
        value = next;
        right = (previous + 1) % count == value;
        arrows[right] = 0;
        active ^= 1;
        age = 0;
    }
};

struct ScrollArt {
    Arrow right, left;
    Layout text;
    std::vector<Strip> parts;
    Placement slot;
    explicit ScrollArt(const MenuResources& resources)
        : right(resources, true, Layout(resources, "control/blyt/common_w135_rule_rap_yaji_r.brlyt")),
          left(resources, false, Layout(resources, "control/blyt/common_w134_rule_rap_yaji_l.brlyt")),
          text(resources, "control/blyt/common_w048_rule_rap_text.brlyt"),
          slot(resources.at("control/ctrl/UpDownValue.brctr"), 0) {
        const Layout pane(resources, "control/blyt/Scroller.brlyt");
        for (std::string_view name :
             {"shadow", "fuchi_black", "fuchi_pattern", "color_down", "active_base_01", "active_base_00", "black_base",
              "black_base_00", "black_base_01", "fukashi_00", "fukashi_01"})
            parts.emplace_back(pane, name, name.starts_with("fukashi") ? .2f : .05f);
        parts[0].quad.high = shadowInk;
        parts[2].quad.low = bright;
        parts[2].quad.high = silver;
        parts[6].quad.high = orange;
        parts[9].quad.high = parts[10].quad.high = {0, 0, 0, 1};
    }
    void draw(DrawList& out, Transform base, const std::vector<TextLayers>& values, const SelectorState& change,
              float dx) const {
        const auto& state = change.panel;
        right.draw(out, base, dx, change.arrows[1]);
        left.draw(out, base, dx, change.arrows[0]);
        auto panel = base.child(slot.x, slot.y, wide, 1);
        panel.x = (slot.x + dx) * root;
        for (unsigned i = 0; i < parts.size(); ++i) {
            auto& q =
                parts[i].draw(out, i == 7 || i == 8 ? parts[6].local(panel) : panel, i == 3 ? darkening(state) : -1);
            if (i == 2) scrollCheck(q, state.phase);
        }
        auto text = [&](const TextLayers& value, float motion, int flash) {
            const auto textBase = panel.child(motion, -1.28333897e-6f);
            value.glyphs.draw(out, TextLayers::apply(textBase, value.shadow), .05f, clear, black);
            value.glyphs.draw(out, TextLayers::apply(textBase, value.text), .05f,
                              state.ink({30, 20, 5, 0}, {48, 35, 20, 0}));
            value.drawFlash(out, textBase, .05f, flash);
            value.drawLight(out, textBase, .55f, -1);
        };
        if (change.age <= 10) {
            const float t = change.right ? 10 - change.age : change.age + 1;
            const float l = sample(t, {0, -240, 0}, {10, 0, 0});
            const float r = sample(t, {0, 0, 0}, {10, 238.870056f, 0});
            // The two text panes alternate roles but retain their original draw order.
            for (unsigned i = 0; i < 2; ++i) {
                const bool incoming = i == change.active;
                text(values.at(incoming ? change.value : change.previous), incoming == change.right ? r : l,
                     change.flashes[i]);
            }
        } else
            text(values.at(change.value), 0, change.flashes[change.active]);
    }
};

struct Row {
    RowTitle title;
    std::vector<Choice> choices;
    SelectorState change;
    std::vector<TextLayers> values;
    ButtonState state;
    Row(const Font& font, const MenuResources& resources, unsigned index, Field field, bool selector,
        const RadioArt& radio, const ScrollArt& scroll)
        : title(font, resources, index, field, selector,
                Layout(resources, "control/blyt/common_w023_rule_menu.brlyt")) {
        change.value = field.value;
        for (unsigned i = 0; i < field.count; ++i)
            if (selector)
                values.emplace_back(font, scroll.text, resources.message(field.label(i)));
            else
                choices.emplace_back(font, resources, radio.layout, index, i, field).active =
                    i == field.value ? 255 : 0;
    }
    void advance(bool focused, int cursor, bool changed, Field field) {
        state.advance(focused);
        if (choices.empty()) change.step(field.value, field.count, focused);
        for (unsigned i = 0; i < choices.size(); ++i) {
            auto& choice = choices[i];
            choice.state.advance(focused && cursor == int(i), true);
            const bool confirmed = focused && changed && i == field.value;
            if (confirmed)
                choice.click = 0;
            else if (choice.click >= 0 && ++choice.click >= 30)
                choice.click = -1;
            if (i == field.value)
                choice.active = std::min(255, choice.active + 85);
            else if (!changed)
                choice.active = std::max(0, choice.active - 85);
        }
    }
};

struct Detail {
    RadioArt radio;
    ScrollArt scroll;
    std::vector<ModButton> buttons;
    std::array<std::optional<Row>, 8> rows;
    std::vector<unsigned> order;
    std::array<std::vector<unsigned>, 6> choiceOrder;
    unsigned tab{};
    std::array<int, 3> click{-1, -1, -1};
    explicit Detail(const Font& normal, const MenuResources& resources) : radio(resources), scroll(resources) {
        const Layout layout(resources, "button/blyt/SettingsButton.brlyt");
        const auto& controls = resources.at("button/ctrl/Settings.brctr");
        for (unsigned i = 0; i < 3; ++i)
            buttons.emplace_back(normal, layout, controls, std::array{0, 2, 1}[i],
                                 resources.message(std::array{0x2f00, 0x7d7, 0x7d5}[i]));
    }
    void populate(const Flow& flow, const MenuResources& resources, const Font& normal) {
        tab = flow.tab;
        for (unsigned i = 0; i < rows.size(); ++i) {
            const bool selector = i >= 6;
            const unsigned index = selector ? i - 6 : i;
            const auto field = selector ? flow.selector(index) : flow.radio(index);
            if (field.id)
                rows[i].emplace(normal, resources, index, field, selector, radio, scroll);
            else
                rows[i].reset();
        }
    }
    void draw(DrawList& out, const PageFrame& f, const Flow& flow, const MenuResources& resources, const Font& normal,
              const ButtonArt& art, BackButton& cancel) {
        if (!f.tick) {
            if (order.empty() || !flow.delay) {
                order = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 1, 0};
                for (auto& indices : choiceOrder) indices = {0, 1, 2, 3};
            }
            click.fill(-1);
            for (auto& button : buttons) button.state = {};
            cancel.state = {};
            buttons[0].state.hover.state = Hover::State::selected;
            buttons[0].state.phase = 0;
            populate(flow, resources, normal);
        } else {
            for (auto& c : click)
                if (c >= 0 && ++c >= 30) c = -1;
            if (tab != flow.tab) {
                click.at(flow.focus) = 0;
                populate(flow, resources, normal);
            }
            for (unsigned i = 0; i < buttons.size(); ++i) buttons[i].state.advance(flow.focus == i);
            for (unsigned i = 0; i < rows.size(); ++i)
                if (rows[i])
                    rows[i]->advance(flow.focus == i + 3, flow.cursor, flow.changed,
                                     i < 6 ? flow.radio(i) : flow.selector(i - 6));
            cancel.state.advance(flow.focus == 11);
        }
        sortControls(order, [&](unsigned i) {
            if (i >= 3 && i < 11 && !rows[i - 3]) return false;
            const auto& state = i < 3 ? buttons[i].state : i == 11 ? cancel.state : rows[i - 3]->state;
            return state.hover.state != Hover::State::free;
        });
        for (unsigned i : order) {
            if (i == 11)
                cancel.draw(out, flow.backPressed ? f.sinceClick : -1);
            else if (i < 3) {
                if (i == 0 || flow.tabCount() > 1)
                    buttons[i].draw(
                        out, f, 10, art,
                        flow.focus == i && !flow.backPressed && f.sinceClick >= 0 ? f.sinceClick : click[i]);
            } else if (rows[i - 3]) {
                const auto& row = *rows[i - 3];
                const auto base = row.title.draw(out, f, row.state);
                if (i < 9) {
                    auto& indices = choiceOrder[i - 3];
                    sortControls(indices, [&](unsigned n) {
                        return n < row.choices.size() && row.choices[n].state.hover.state != Hover::State::free;
                    });
                    for (unsigned n : indices)
                        if (n < row.choices.size())
                            radio.draw(out, base, row.choices[n], slide(f, row.title.placement.delay, 10));
                } else
                    scroll.draw(out, base, row.values, row.change, slide(f, row.title.placement.delay, 10));
            }
        }
    }
};

struct Item {
    Placement slot;
    ButtonState state;
    std::string image;
    int click = -1;
    Item(const MenuResources& resources, unsigned index, std::string_view stem)
        : slot(resources.at("button/ctrl/item_window_new.brctr"), index),
          image("button/timg/" + std::string(stem) + ".tpl") {}
    float scale() const {
        switch (state.hover.state) {
            case Hover::State::free:
                return .75f;
            case Hover::State::selected:
                return 1;
            case Hover::State::selecting:
                return sample(state.hover.frame, {0, .75f, .0833333358f}, {3, 1, 0});
            case Hover::State::releasing:
                return sample(state.hover.frame, {0, 1, 0}, {5, .75f, -.05f});
        }
        return 1;
    }
};

struct Items {
    Label heading;
    std::vector<Item> items;
    std::vector<ModButton> actions;
    std::array<int, 4> clicks{};
    std::vector<unsigned> order;
    std::vector<Picture> check, frame, icons;
    Transform anchor, border;

    Items(const Font& font, const MenuResources& resources)
        : heading(font, Layout(resources, "bg/blyt/obi_top_text.brlyt").pane("text"), resources.message(0x62f0d)) {
        const Layout layout(resources, "button/blyt/CustomItemButton.brlyt");
        anchor = child({0, 0, 1, 1}, layout.pane("pause_w_null"));
        border = child({0, 0, 1, 1}, layout.pane("waku"));
        for (auto name : {"check_left", "check_light"}) {
            auto& q = check.emplace_back(layout, name, "button/timg/tt_pattern_chek_alpha_nasi_32x32.tpl", 0).quad;
            q.wrapU = q.wrapV = Wrap::repeat;
        }
        check[0].quad.low = {0, 0, 255, 0};
        check[1].quad.low = {0, 0, 176, 0};
        auto part = [&](std::string_view name, float layer, Color high = black, Color low = clear) {
            auto& q = frame.emplace_back(layout, name, "button/timg/tt_pattern_chek_bokashi_32x32.tpl", layer).quad;
            q.high = high;
            q.low = low;
            q.wrapU = q.wrapV = Wrap::repeat;
        };
        part("color_base", 1, {0, 0, 0, 70}, {0, 0, 0, 70});
        part("shadow", 0, shadowInk);
        part("fuchi_black", 0);
        part("fuchi_pattern", 0, silver, bright);
        part("hi_light_left", 1.25f, white, whitePoint);
        part("hi_light_right", 1.25f, white, whitePoint);
        for (auto name : {"shadow_doun_migi", "shadow_top_migi", "shadow_doun_left", "shadow_top_left"})
            part(name, 1.25f);
        for (auto name : {"icon", "icon_light_01", "icon_light_02"}) icons.emplace_back(layout, name, "", 1.5f);
        icons[1].quad.low = icons[2].quad.low = whitePoint;
        for (auto stem :
             {"tt_item_kame_green", "tt_item_kame_red", "tt_item_banana", "tt_item_dummybox", "tt_item_kinoko",
              "tt_item_kinoko_3", "tt_item_bomb_hei", "tt_item_kame_wing", "tt_item_thunder", "tt_item_star",
              "tt_item_GoldenKinoko", "fm_item_kinoko_l", "fm_item_gesso", "fm_item_pow", "fm_item_pikakumo",
              "tt_item_killer", "tt_item_kame_green_3", "tt_item_kame_red_3", "item_banana_3"})
            items.emplace_back(resources, items.size(), stem);
        const Layout buttons(resources, "button/blyt/SettingsButton.brlyt");
        for (unsigned i = 0; i < 3; ++i)
            actions.emplace_back(font, buttons, resources.at("button/ctrl/SettingsPageSelect.brctr"), 15 + i,
                                 resources.message(0x1183374 + i));
    }

    void drawItem(DrawList& out, const PageFrame& f, const Item& item, bool enabled) const {
        const auto scale = item.scale();
        const auto base = item.slot.place(f, 0).child(anchor.x, anchor.y, scale, scale);
        for (auto& p : check) p.draw(out, base.child(0, -8, 0, 0));
        const auto box = base.child(border.x, border.y, border.sx, border.sy);
        for (unsigned i = 0; i < frame.size(); ++i) {
            auto& q = frame[i].draw(out, box);
            if (i == 3) scrollCheck(q, item.state.phase);
        }
        auto& icon = icons[0].draw(out, base);
        icon.image = item.image;
        if (!enabled)
            for (auto& v : icon.vertices) v.tint = {96, 96, 96, 128};
        const float t = item.click < 0 ? 30 : item.click + 1;
        Picture light = icons[1];
        light.sx = sample(t, {1, 1.8790524f, .0272855274f}, {30, 1, -.0303121526f}) * wide;
        light.sy = sample(t, {1, .448197067f, .0266610552f}, {30, 1, 0});
        light.draw(out, base, opacity(sample(t, {0, 255, -10.2f}, {25, 0, 0}))).image = item.image;
        const auto glow = focusFlash(item.state.flashAge(item.click));
        Picture flash = icons[2];
        flash.sx = glow.sx * wide;
        flash.sy = glow.sy;
        flash.draw(out, base, glow.alpha).image = item.image;
    }

    void draw(DrawList& out, const PageFrame& f, const Flow& flow, const ButtonArt& art, BackButton& cancel) {
        if (!f.tick) {
            if (order.empty()) {
                for (unsigned i = 2; i <= 22; ++i) order.push_back(i);
                order.insert(order.end(), {1, 0});
            }
            for (auto& item : items) {
                item.state = {};
                item.click = -1;
            }
            for (auto& b : actions) b.state = {};
            clicks.fill(-1);
            items.front().state.hover.state = Hover::State::selected;
            items.front().state.phase = 0;
            cancel.state = {};
        } else {
            auto update = [&](ButtonState& state, unsigned index, int& click) {
                state.advance(flow.focus == index);
                if (flow.chosen && flow.focus == index)
                    click = 0;
                else if (click >= 0 && ++click >= 30)
                    click = -1;
            };
            for (unsigned i = 0; i < items.size(); ++i) update(items[i].state, i, items[i].click);
            for (unsigned i = 0; i < actions.size(); ++i) update(actions[i].state, 19 + i, clicks[i]);
            update(cancel.state, 22, clicks[3]);
        }
        const int age = f.sinceLeave >= 0 ? f.sinceLeave + 1 : 11 - int(f.tick);
        heading.draw(out, Transform{}.child(-275, 190, wide, 1), 0, whitePoint, {123, 123, 123, 255}, fade(age));
        sortControls(order, [&](unsigned i) {
            const auto& state = i < 19 ? items[i].state : i < 22 ? actions[i - 19].state : cancel.state;
            return state.hover.state != Hover::State::free;
        });
        for (auto i : order) {
            if (i < 19)
                drawItem(out, f, items[i], flow.enabled(i));
            else if (i < 22)
                actions[i - 19].draw(out, f, 0, art, clicks[i - 19]);
            else
                cancel.draw(out, clicks[3]);
        }
    }
};

}  // namespace

void applyModColors(DrawList& out, unsigned palette) {
    constexpr std::array<Color, 12> colors{{{255, 255, 255, 253},
                                            {60, 60, 60, 253},
                                            {232, 46, 46, 253},
                                            {245, 129, 47, 253},
                                            {243, 232, 37, 253},
                                            {169, 255, 69, 253},
                                            {64, 99, 227, 253},
                                            {96, 38, 158, 253},
                                            {255, 192, 203, 253},
                                            {255, 0, 255, 253},
                                            {36, 224, 255, 253},
                                            {0, 128, 128, 253}}};
    if (!palette || palette >= colors.size()) return;
    const auto low = colors[palette];
    auto high = low;
    for (unsigned i = 0; i < 3; ++i) high[i] = std::max(0, low[i] - 50);
    for (auto& q : out) {
        if (q.low == bright && q.high == silver) {
            q.low = low;
            q.high = high;
        }
    }
}

struct ModSettings::Data {
    const Font& normal;
    const MenuResources& resources;
    HelpPanel help;
    Label caption;
    unsigned message{};
    ButtonArt art;
    BackButton cancel;
    Grid grid;
    unsigned palette{};
    std::optional<Detail> detail;
    std::optional<Items> items;
    Navigation navigation;
    std::u16string heading;

    Data(const Font& font, const Font& extension, const MenuResources& files)
        : normal(font),
          resources(files),
          help(files, !files.contains("button/blyt/open_icon_rule.brlyt")),
          art(Layout(files, "button/blyt/SettingsButton.brlyt"), true, false),
          cancel(normal, extension, resources.message(0x7d1)),
          navigation(true, normal, extension, resources.message(0x7d1)) {}

    void draw(DrawList& out, PageFrame f, const Flow& flow) {
        using port::mod_settings::Phase;
        f.tick = flow.elapsed;
        f.backward = flow.reverse;
        f.enteringBackward = false;
        if (flow.phase == Phase::leaving) {
            f.sinceClick = int(flow.frame) + 1;
            f.sinceLeave = std::max(-1, int(flow.frame) - int(flow.delay) - 2);
        } else {
            f.sinceClick = (flow.phase == Phase::active && flow.pending) ? 0 : -1;
            f.sinceLeave = -1;
        }
        if (const auto id = flow.help(); id != message) {
            caption = {};
            if (id) {
                const auto pane = Layout(resources, "bg/blyt/obi_bottom_message.brlyt").pane("text");
                try {
                    caption = Label(normal, pane, resources.message(id));
                } catch (const std::out_of_range&) {
                    // The default help and two Knockout captions are absent from some message banks.
                    if (id != 0x2f10 && id != 0x6c300 && id != 0x6c301) throw;
                }
            }
            message = id;
        }
        const int age = flow.fast()          ? (flow.phase == Phase::leaving ? 10 : 0)
                        : f.sinceLeave >= 0  ? f.sinceLeave + 2
                        : f.sinceClick == 33 ? 1
                                             : 10 - int(f.tick);
        // Fast navigation still submits the hidden first pose, then skips the entry animation.
        if (flow.fast() && f.tick) f.tick = std::max(21u, f.tick);
        if (flow.page == Page::grid && !f.tick && !flow.delay) items.reset();
        if (flow.page == Page::items) {
            if (!items) items.emplace(normal, resources);
            items->draw(out, f, flow, art, cancel);
        } else
            help.draw(out, caption, fade(age));
        if (flow.page == Page::grid) grid.draw(out, f, flow, resources, normal, art, cancel);
        if (flow.page == Page::detail) {
            if (!detail) detail.emplace(normal, resources);
            if (!f.tick) heading = resources.message(flow.heading());
            navigation.header(out, f, heading);
            detail->draw(out, f, flow, resources, normal, art, cancel);
        }
        // Color edits take effect on Save or Back. Until then the editing page retains its old tint.
        if (!f.tick || f.sinceClick >= 0) palette = flow.settings.selector[1][1];
        applyModColors(out, palette);
    }
};

ModSettings::ModSettings(const Font& normal, const Font& extension, const MenuResources& resources)
    : data(std::make_unique<Data>(normal, extension, resources)) {}
ModSettings::~ModSettings() = default;
void ModSettings::draw(DrawList& out, const PageFrame& f, const Flow& flow) { data->draw(out, f, flow); }

}  // namespace native::menu
