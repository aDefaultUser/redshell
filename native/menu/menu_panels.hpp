#pragma once
#include <cstdint>
#include <span>

#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "menu_thumbs.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

// The outer control draws its own frame and four caption layers before its
// player-count buttons. Each child owns its focus and highlight animation.
struct PanelPart {
    Quad quad;
    float x, y;
};
struct PanelFrame {
    float x{}, y{}, layer{};
    std::vector<PanelPart> parts;
};
class TopPanels {
public:
    TopPanels(bool retro, const Font& font, std::span<const std::uint8_t> messages = {});
    TopPanels(bool retro, const Font& font, const MenuResources& resources);
    void draw(DrawList& draws, const PageFrame& frame, unsigned panel) const;

private:
    bool isRetro;
    TopThumbs buttons;
    std::array<PanelFrame, 4> frames;
};

}  // namespace native::menu
