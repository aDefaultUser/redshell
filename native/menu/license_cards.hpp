#pragma once

#include <array>
#include <string>
#include <string_view>

#include "menu_draw.hpp"
#include "navigation.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

class LicenseCards {
public:
    LicenseCards(bool retro, const Font& font);
    void setPlayerName(unsigned slot, std::u16string_view name);
    // Call once per visible tick, retaining this object across a dialog.
    // Indices 0 through 3 are licenses, 4 is Options and 5 is Back.
    std::array<unsigned, 6> advance(const PageFrame& frame);
    void draw(DrawList& list, const PageFrame& frame, unsigned slot, bool populated) const;

    void drawCreated(DrawList& list, const PageFrame& frame, unsigned slot) const;
    void drawSettings(DrawList& list, const PageFrame& frame, unsigned slot) const;

private:
    enum class Layout { top, bottom, centered, settings };
    void drawCard(DrawList& list, const PageFrame& frame, unsigned slot, bool populated, Layout layout) const;
    bool retro;
    const Font& font;
    std::array<unsigned, 6> order{0, 1, 2, 3, 4, 5};
    std::array<port::license::Hover, 6> hover{};
    std::array<unsigned, 4> phase{};
    std::array<int, 4> flash{};
    std::array<std::u16string, 4> names{u"Player", u"Player", u"Player", u"Player"};
};

}  // namespace native::menu
