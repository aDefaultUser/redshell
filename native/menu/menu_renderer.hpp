#pragma once

#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

#include <memory>
#include <span>

namespace native::menu {

// Draws in the current offscreen context, before the display filter.
class Renderer {
public:
    Renderer(const MenuResources& resources, const Font& normal, const Font& extension);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void setImage(const std::string& name, const Texture& texture);
    void setVideo(std::span<const std::uint8_t> y, std::span<const std::uint8_t> u,
                  std::span<const std::uint8_t> v, int width = 512, int height = 192);
    void draw(std::span<const Quad> quads);

private:
    struct Data;
    std::unique_ptr<Data> data;
};

}  // namespace native::menu
