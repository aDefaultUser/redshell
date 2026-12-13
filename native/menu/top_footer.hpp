#pragma once

#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

#include <array>
#include <vector>

namespace native::menu {
class TopFooter {
public:
    using MessageIds = std::array<unsigned, 8>;
    TopFooter(const Font& normal, const MenuResources& resources, const MessageIds& messages);
    TopFooter(bool retro, const Font& normal, const MenuResources& resources);
    void drawCaption(DrawList&, int button, int alpha) const;
    void draw(DrawList&, const PageFrame&, int subButton) const;
    void draw(DrawList& out, const PageFrame& frame) const { draw(out, frame, frame.subfocus); }
private:
    struct Plate {
        Quad quad;
        int alpha;
    };
    std::array<DrawList, 8> labels_;
    std::vector<Plate> plates_;
    DrawList trim_;
};
}  // namespace native::menu
