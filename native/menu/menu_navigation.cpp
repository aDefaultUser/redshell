#include "menu_navigation.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include "menu_navigation_detail.hpp"

namespace native::menu {
namespace {
using namespace navigation_detail;
int titleAlpha(const PageFrame& frame) {
    // The first two submissions share the hidden pose. The cancel path
    // delays the title fade for two more updates than normal selection.
    const int duration = frame.enteringBackward ? 13 : 11;
    int age = std::clamp(duration - int(std::min(frame.tick, 13u)), 0, 10);
    if (frame.sinceLeave >= 0) age = std::clamp(std::min(frame.sinceLeave, 11) + (frame.backward ? -1 : 1), 0, 10);
    return 255 * (100 - age * age) / 100;
}

}  // namespace

Navigation::Navigation(bool retro, const Font& normal, const Font& extension, std::u16string_view backMessage)
    : retro_(retro), normal_(normal) {
    if (normal.width <= 0 || normal.height <= 0 || extension.width <= 0 || extension.height <= 0)
        throw std::invalid_argument("Invalid navigation font");
    constexpr std::u16string_view arrowAndButton{u"\u2190\x1a\x0802\x0017\0", 5};
    if (!backMessage.empty() && !backMessage.starts_with(arrowAndButton))
        throw std::invalid_argument("Invalid Back button command");
    const std::u16string_view label = backMessage.empty() ? u"Back" : backMessage.substr(arrowAndButton.size());
    const Pane root{-225.f * rootY, -185.f * rootY};
    const Pane button = root.child(16, 0);
    backPlates(backButton_, button, retro);
    backText(backButton_, button.child(-.5f, 1), normal, extension, retro, label,
             {{255, 255, 255, 0}, {90, 90, 90, 255}, 255});
    backText(backButton_, button.child(-3, 1), normal, extension, retro, label,
             {{228, 255, 174, 0}, {170, 255, 0, 255}, 0});
    backText(backButton_, button.child(-3, 1), normal, extension, retro, label, {{255, 255, 255, 0}, white, 0});
    backGlass(backButton_, button);
}

void Navigation::header(DrawList& out, const PageFrame& frame, std::u16string_view text) const {
    constexpr std::u16string_view blue = u"\x1a\x0800\x0001\x0021";
    const bool colored = text.starts_with(blue) || (retro_ && text == u"Retro Rewind");
    if (text.starts_with(blue)) text.remove_prefix(blue.size());
    const Pane pane{-275.f * rootY, 190.f * rootY};
    const Ink ink{
        {255, 255, 255, 0}, colored ? Color{100, 180, 255, 255} : Color{123, 123, 123, 255}, titleAlpha(frame)};
    const Run header{normal_};
    // The title is left-aligned and only shrinks when it exceeds obi_top_text's text pane.
    constexpr float available = 180.666656f;
    float width = 0;
    for (char16_t ch : text) width += normal_.lookup(ch).advance * header.scale();
    const float fit = width > available ? available / width : 1.f;
    float cursor = 0;
    for (char16_t ch : text) cursor = header.draw(out, ch, pane, cursor, cellHeight * .5f, ink, fit);
}

void Navigation::back(DrawList& out, const PageFrame&) const {
    out.insert(out.end(), backButton_.begin(), backButton_.end());
}

}  // namespace native::menu
