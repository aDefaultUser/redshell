#pragma once

#include <array>
#include <functional>
#include <memory>

#include "logic/navigation.hpp"
#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

class SingleMenu {
public:
    SingleMenu(bool retro, const Font& normal, const MenuResources& files);

    // Call once per page tick. Controls 0..4 are GP, TT, VS, Battle and 200cc TT.
    // The caller draws Settings (5) and Back (6) when their layer is reached.
    void draw(DrawList&, const PageFrame&, const std::function<void(int)>& extras = {}) const;

private:
    struct Data;
    std::shared_ptr<const Data> data;
    struct ButtonState {
        port::license::Hover hover;
        unsigned scroll = 30, flash = 0;
    };
    struct State {
        std::array<ButtonState, 6> buttons{};
        std::array<int, 7> order{2, 3, 4, 5, 6, 1, 0};
        unsigned tick = ~0u;
        int movieView = 0;
        void advance(const PageFrame&, bool retro);
    };
    mutable State state;
};

}  // namespace native::menu
