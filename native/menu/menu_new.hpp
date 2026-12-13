#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "menu_draw.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

void drawHelpDialog(DrawList& out, const Font& font, const Font& extension, std::u16string_view message,
                    const PageFrame& frame, unsigned sectionAge, bool wheel);

class NewLicense {
public:
    NewLicense(bool retro, const Font& font);
    NewLicense(bool retro, const Font& font, std::u16string_view message, std::u16string_view label);
    void draw(DrawList& out, const PageFrame& frame) const;

private:
    bool retro;
    const Font& font;
    std::u16string message;
    std::u16string label;
};

class CreateDialogs {
public:
    CreateDialogs(bool retro, const Font& font, const Font& extension, std::span<const std::uint8_t> menuBmg,
                  std::u16string_view playerName = u"Player");
    void confirm(DrawList& out, const PageFrame& frame) const;
    void saved(DrawList& out, const PageFrame& frame) const;
    // Count from acceptance of the initial New License prompt, including time spent choosing the guest.
    void notice(DrawList& out, const PageFrame& frame, unsigned creationAge, bool wheel) const;

private:
    bool retro;
    const Font& font;
    const Font& extension;
    std::u16string confirmation, label, status, description;
};

}  // namespace native::menu
