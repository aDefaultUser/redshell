#pragma once

#include <array>
#include <functional>
#include <memory>
#include <span>

#include "logic/navigation.hpp"
#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

class ClassMenu {
public:
    ClassMenu(bool retro, const Font& normal, const MenuResources& files);
    // PageFrame.focus is the visual row, independent of the current class ID.
    void draw(DrawList&, const PageFrame&, const std::function<void()>& back = {}, unsigned sectionAge = 0) const;
    void draw(DrawList&, const PageFrame&, const std::function<void()>& back, std::span<const int> choices,
              bool showSwitch, unsigned sectionAge = 0) const;

private:
    struct Data;
    std::shared_ptr<const Data> data;
    struct ButtonState {
        port::license::Hover hover;
        unsigned scroll = 30, flash = 0;
        int movieStrip = -1;
        unsigned movieReset = 0;
    };
    struct State {
        std::array<ButtonState, 4> buttons{};
        std::array<int, 6> order{2, 3, 4, 5, 1, 0};
        unsigned tick = ~0u, lastAge{};
        int rows{};
        void advance(const PageFrame&, int count, unsigned sectionAge);
    };
    mutable State state;
};
}  // namespace native::menu
