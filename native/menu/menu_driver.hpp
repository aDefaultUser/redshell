#pragma once

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>

#include "logic/driver_logic.hpp"
#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

class NamePlate {
public:
    NamePlate(bool retro, const Font& normal, const MenuResources& files, std::string_view controlPath,
              std::u16string_view label, std::u16string_view author = {});
    void draw(DrawList&, float slide) const;

private:
    struct Data;
    std::shared_ptr<const Data> data;
};

class DriverMenu {
public:
    DriverMenu(bool retro, const Font& normal, const MenuResources& files, std::u16string_view miiName = u"Player",
               const std::filesystem::path& modDir = {});

    DriverMenu(const port::driver::Roster&, const Font& normal, const MenuResources& files,
               std::u16string_view miiName = u"Player", const std::filesystem::path& modDir = {});

    const port::driver::CostumeCounts& counts() const;
    const Textures& portraits() const;

    // Rebuild the initial registration order on a new single-player visit.
    // Moving back to class selection keeps the current order.
    void reset() { state = {}; }

    // Draw once per page tick, using the visual row-major focus. The header
    // and Back control are between the transparent model and the buttons.
    void draw(DrawList&, const PageFrame&, const std::function<void()>& navigation = {},
              const port::driver::CostumeChoices& choices = {}) const;

private:
    struct Data;
    std::shared_ptr<const Data> data;
    struct ButtonState {
        port::license::Hover hover;
        unsigned scroll = 30, flash = 0;
    };
    struct State {
        std::array<ButtonState, 27> buttons{};
        std::array<int, 27> order{};
        unsigned tick = ~0u;
        void advance(const PageFrame&, const Data&);
    };
    mutable State state;
};

}  // namespace native::menu
