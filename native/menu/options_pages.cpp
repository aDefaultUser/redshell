#include "options_pages.hpp"

#include "license_cards.hpp"
#include "menu_navigation.hpp"
#include "settings_widgets.hpp"

namespace native::menu {
namespace {
using namespace settings_widgets;
constexpr unsigned back = 4, header = 5;

std::u16string insertName(std::u16string_view text, std::u16string_view player) {
    std::u16string result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != 0x1a) {
            result += text[i];
            continue;
        }
        if (text.size() - i < 3 || text[i + 1] != 0x0602)
            throw std::runtime_error("Unsupported license message command");
        result += player;
        i += 2;
    }
    return result;
}

struct Decoration {
    DrawList base;
    HelpPanel help;
    explicit Decoration(const MenuResources& resources, bool settings) {
        const Layout background(resources, "bg/blyt/option_bg.brlyt");
        Picture whiteBox(background, "black_parts", "bg/timg/ht_squareWhite_00.tpl", -59.95f);
        whiteBox.quad.low = {128, 128, 128, 0};
        whiteBox.quad.high = {128, 128, 128, 255};
        whiteBox.draw(base);
        Picture lines(background, "line0", "bg/timg/tt_pattern_chek_bokashi_32x32.tpl", -10.05f);
        lines.quad.low = whitePoint;
        lines.quad.high = {246, 246, 246, 255};
        lines.quad.wrapU = lines.quad.wrapV = Wrap::repeat;
        lines.draw(base);
        Picture color(background, "color", "bg/timg/tt_pattern_chek_bokashi_32x32.tpl", -10.05f);
        color.quad.low = whitePoint;
        color.draw(base);
        bottom(base, Layout(resources, "bg/blyt/obi_bottom.brlyt"), .05f);
        const Layout title(resources, settings ? "bg/blyt/obi_top.brlyt" : "bg/blyt/option_obi_top.brlyt");
        const auto panel = child(Transform{}.child(2.1972661f, 210), title.pane("obi_top"));
        const auto group = child(panel, title.pane("title_null"));
        const Picture left(title, "obi_base_l", "bg/timg/tt_obi_top_left_000.tpl", -.05f, true);
        left.draw(base, group);
        Picture(title, "obi_base_c", "bg/timg/tt_obi_top_curve_000.tpl", -.05f, true).draw(base, left.local(group));
        Picture(title, "obi_base_r", "bg/timg/tt_obi_top_right_000.tpl", -.05f, true).draw(base, left.local(group));
        if (!settings)
            Picture(title, "obi_base_l_00", "bg/timg/tt_obi_top_left_000.tpl", -.05f, true).draw(base, group);
        auto& check = Picture(title, "check", "bg/timg/tt_obi_check_000.tpl", -.05f).draw(base, group);
        check.low = {195, 188, 188, 0};
        if (settings) help = HelpPanel(resources, true);
    }
    void draw(DrawList& out, unsigned tick) const {
        const auto start = out.size();
        out.insert(out.end(), base.begin(), base.end());
        const float scroll = sample(float((tick + 1) % 3500), {0, 0, .0285714287f}, {3500, 100, .0285714287f});
        for (auto& v : out[start + 1].vertices) v.v += (.5f + scroll) - .5f;
    }
};

struct Buttons {
    ButtonArt art;
    std::vector<Caption> captions;
    std::array<ButtonState, 4> states{};
    std::vector<unsigned> order;
    bool retro, settings;

    Buttons(bool mod, bool license, const Font& font, const MenuResources& resources)
        : Buttons(mod, license, font, resources,
                  Layout(resources, license ? "button/blyt/common_w097_license_screen_menu.brlyt"
                                            : "button/blyt/common_w102_option_menu.brlyt")) {}
    Buttons(bool mod, bool license, const Font& font, const MenuResources& resources, const Layout& pane)
        : art(pane, mod, license), retro(mod), settings(license) {
        for (unsigned id : settings ? std::array<unsigned, 4>{0x848, 0x898, 0x837, 0}
                                    : std::array<unsigned, 4>{0x1bbc, 0x1b59, 0xa2f, retro ? 0x2900u : 0u}) {
            if (id) captions.emplace_back(font, pane, resources.message(id), settings);
        }
    }

    void advance(const PageFrame& f) {
        if (f.focus < 0 || unsigned(f.focus) >= captions.size()) throw std::out_of_range("Invalid option row");
        if (!f.tick) {
            if (!f.enteringBackward || order.empty()) {
                if (settings)
                    order = {0, 1, 2, back, header};
                else {
                    order = {0, 1, back, 2};
                    if (retro) order.push_back(3);
                }
            }
            states = {};
            states[f.focus].hover.state = Hover::State::selected;
            states[f.focus].phase = 0;
        } else {
            for (unsigned i = 0; i < captions.size(); ++i) states[i].advance(int(i) == f.focus);
        }
        // Raised rows keep their depth while releasing. Ties follow the previous frame's order.
        auto raised = [&](unsigned i) { return i < states.size() && states[i].hover.state != Hover::State::free; };
        for (auto i = order.begin(); i != order.end(); ++i)
            std::iter_swap(
                i, std::min_element(i, order.end(), [&](unsigned a, unsigned b) { return raised(a) < raised(b); }));
    }

    void draw(DrawList& out, const PageFrame& f, unsigned i) const {
        const auto& state = states[i];
        const auto delay = settings ? std::array{0, 1, 5, 0} : std::array{0, 1, 3, 3};
        const float x = (settings ? -145.f : 0.f) + slide(f, delay[i], delay[2]);
        const float y = settings ? 110.f - 100.f * i : (retro ? 100.f : 76.f) - 68.f * i;
        const float scale = state.scale();
        const auto button = Transform{}.child(x, y, scale * wide, scale);
        art.draw(out, button, state, captions[i], f.focus == int(i) ? f.sinceClick : -1, settings,
                 !retro && f.focus == int(i));
    }
};

}  // namespace

struct OptionsPages::Data {
    bool retro, settings, drawBackground;
    const Font& normal;
    Decoration decoration;
    Navigation navigation;
    Buttons buttons;
    LicenseCards cards;
    Label title;
    std::array<std::u16string, 3> messages;
    std::array<Label, 3> footers;
    Bytes footerPane;
    std::u16string name;

    Data(bool mod, const Font& font, const Font& extension, const MenuResources& resources, bool background)
        : retro(mod),
          settings(resources.contains("button/blyt/common_w097_license_screen_menu.brlyt")),
          drawBackground(background),
          normal(font),
          decoration(resources, settings),
          navigation(mod, font, extension, resources.message(0x7d1)),
          buttons(mod, settings, font, resources),
          cards(mod, font),
          title(font,
                Layout(resources, settings ? "bg/blyt/obi_top_text.brlyt" : "bg/blyt/option_obi_top_text.brlyt")
                    .pane("text"),
                resources.message(settings ? 0x7df : 0x1b5a)) {
        if (settings) {
            const auto pane = Layout(resources, "bg/blyt/obi_bottom_message.brlyt").pane("text");
            footerPane.assign(pane.begin(), pane.end());
            messages = {resources.message(0x849), resources.message(0x84a), resources.message(0x850)};
        }
    }

    void draw(DrawList& out, const PageFrame& f, unsigned slot, std::u16string_view player) {
        buttons.advance(f);
        if (drawBackground) decoration.draw(out, f.tick);
        // A return to Options fades its heading in three ticks later.
        const int entering = 11 - int(f.tick) + (f.enteringBackward && !settings ? 3 : 0);
        const int age = f.sinceLeave >= 0 ? f.sinceLeave + (f.backward ? (settings ? -4 : -2) : 1) : entering;
        auto heading = [&] {
            title.draw(out, Transform{}.child(-275, 190, wide, 1), 0, whitePoint, {123, 123, 123, 255}, fade(age));
        };
        if (settings) {
            if (name != player || footers.front().glyphs.empty()) {
                name = player;
                for (unsigned i = 0; i < footers.size(); ++i)
                    footers[i] = Label(normal, footerPane, insertName(messages[i], player));
            }
            // The help panel begins its forward fade one tick before the controls slide.
            const int footerAge = f.sinceLeave >= 0 ? age + 1 : f.sinceClick == 33 ? 1 : age - 1;
            decoration.help.draw(out, footers[f.focus], fade(footerAge));
            cards.setPlayerName(slot, player);
            cards.drawSettings(out, f, slot);
        } else
            heading();
        for (unsigned i : buttons.order) {
            if (i == header)
                heading();
            else if (i == back) {
                const auto start = out.size();
                navigation.back(out, f);
                const int alpha = settings ? 255 * (10 - std::clamp(age, 0, 10)) / 10 : 255;
                for (auto j = start; j < out.size(); ++j) {
                    auto& q = out[j];
                    q.layer = (retro && !settings ? 1.f : 0.f) + (j == start ? 1.f : j < start + 3 ? 0.f : 1.5f);
                    if (q.paint == Paint::texture) {
                        for (auto& v : q.vertices) v.tint[3] = v.tint[3] * alpha / 255;
                    } else
                        q.multiply[3] = q.multiply[3] * alpha / 255;
                }
            } else
                buttons.draw(out, f, i);
        }
    }
};

OptionsPages::OptionsPages(bool retro, const Font& normal, const Font& extension, const MenuResources& resources,
                           bool background)
    : data(std::make_unique<Data>(retro, normal, extension, resources, background)) {}
OptionsPages::~OptionsPages() = default;

void OptionsPages::drawOptions(DrawList& out, const PageFrame& frame) {
    if (data->settings) throw std::logic_error("Options needs the Channel section");
    data->draw(out, frame, 0, {});
}

void OptionsPages::drawLicenseSettings(DrawList& out, const PageFrame& frame, unsigned slot,
                                       std::u16string_view player) {
    if (!data->settings) throw std::logic_error("License settings needs the MenuOther section");
    data->draw(out, frame, slot, player);
}

}  // namespace native::menu
