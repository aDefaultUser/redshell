#pragma once

#include "menu/menu_draw.hpp"
#include "textures.hpp"

#include <memory>
#include <span>
#include <string>

namespace native::race {

// Draws race HUD quads over the bound 608x456 framebuffer in top-down row
// order. Vertices use clip coordinates of the 640x528 layout target, like
// menu quads. Only Paint::texture and Paint::glyph are supported. Destination
// alpha is preserved and every OpenGL state the draw changes is restored.
class HudRenderer {
public:
    HudRenderer();
    ~HudRenderer();
    HudRenderer(const HudRenderer&) = delete;
    HudRenderer& operator=(const HudRenderer&) = delete;

    bool hasImage(const std::string& name) const;
    void setImage(const std::string& name, const Texture& texture);
    // Use an existing texture owned by the caller, for example a render target.
    // Intensity textures sample as the luma of their color with the alpha kept.
    void setExternal(const std::string& name, unsigned texture, bool intensity = false);
    void draw(std::span<const menu::Quad> quads);

private:
    struct Data;
    std::unique_ptr<Data> data;
};

}  // namespace native::race
