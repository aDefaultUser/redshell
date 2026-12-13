#pragma once

#include <cstdint>
#include <span>

#include "menu_draw.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

class OptionsButton {
public:
    OptionsButton(bool retro, const Font& font);
    OptionsButton(const Font& font, std::span<const std::uint8_t> menuBmg);
    void draw(DrawList& out, const PageFrame& frame) const;
    void drawLicenseSettings(DrawList& out, const PageFrame& frame) const;

private:
    DrawList options, licenseSettings;
};

class SingleSettingsButton {
public:
    explicit SingleSettingsButton(const Font& font);
    SingleSettingsButton(const Font& font, std::span<const std::uint8_t> menuBmg);
    void draw(DrawList& out, const PageFrame& frame) const;

private:
    DrawList settings;
};

}  // namespace native::menu
