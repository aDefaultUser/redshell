#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>

#include "logic/navigation.hpp"
#include "menu_draw.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

class TopThumbs {
public:
    TopThumbs(bool retro, const Font& font, std::span<const std::uint8_t> messages = {});
    void draw(DrawList&, const PageFrame&, unsigned panel) const;

private:
    struct Caption {
        char16_t digit;
        std::u16string word;
        float ratio;
    };
    bool retro_;
    const Font& font_;
    std::array<Caption, 4> captions_;
    struct Animation {
        port::license::Hover tween{};
        unsigned scroll = 30, flash = 0;
    };
    struct Row {
        std::array<Animation, 3> animations{};
        std::array<unsigned, 3> order{0, 1, 2};
        unsigned tick = ~0u;
        void advance(const PageFrame&, unsigned panel, unsigned count);
    };
    mutable std::array<Row, 4> rows_;
};

}  // namespace native::menu
