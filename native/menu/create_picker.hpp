#pragma once

#include <array>
#include <functional>
#include <string>
#include <string_view>

#include "menu_draw.hpp"
#include "navigation.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

class GuestPicker {
public:
    GuestPicker(bool retro, const Font& font, std::u16string_view consoleLabel = u"Wii Console",
                std::u16string_view guestLabel = u"Guest")
        : retro(retro), font(font), labels{std::u16string(consoleLabel), std::u16string(guestLabel)} {}

    // One call per visible frame. Focus 0..5 selects a guest and 6..7 selects
    // a tab. subfocus is the active tab (0 console, 1 guest), independent of focus.
    // sinceClick starts at 0 on a guest confirmation or a tab click.
    void draw(DrawList& out, const PageFrame& frame, const std::function<void()>& back = {});

private:
    bool retro;
    const Font& font;
    std::array<std::u16string, 2> labels;
    std::array<port::license::Hover, 8> hover{};
    std::array<unsigned, 8> phase{};
    std::array<int, 8> glow{};
    std::array<int, 10> order{};
    std::array<int, 2> tabs{};
    std::array<int, 2> tabFlash{};
    int active = 1;
    int tabAge = 31;
};

}  // namespace native::menu
