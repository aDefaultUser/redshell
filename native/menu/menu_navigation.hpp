#pragma once

#include <string_view>

#include "menu_draw.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

// English widescreen title pages. Pass localized MID 0x7d1 with its embedded button command.
// The normal atlas must remain live while drawing.
class Navigation {
public:
    Navigation(bool retro, const Font& normal, const Font& extension, std::u16string_view backMessage = {});
    void header(DrawList&, const PageFrame&, std::u16string_view text) const;
    void back(DrawList&, const PageFrame&) const;

private:
    bool retro_;
    const Font& normal_;
    DrawList backButton_;
};

}  // namespace native::menu
