#include "item_presentation.hpp"

#include <cmath>

#include "hud_layout.hpp"

namespace native::race {

std::optional<std::string> megaCloudImage(std::span<const std::uint8_t> data) {
    const auto layout = layout::readLayout(data);
    const int pane = layout.find("megaTC");
    if (pane < 0) return std::nullopt;
    const auto material = layout.panes[unsigned(pane)].material;
    if (material < 0 || unsigned(material) >= layout.materials.size()) return std::nullopt;
    const auto& texture = layout.materials[unsigned(material)].texture;
    if (texture.empty()) return std::nullopt;
    return "game_image/timg/" + texture;
}

ItemObjectView inBetween(ItemObjectView a, const ItemObjectView& b, float t) {
    if (a.blast != b.blast) return a;
    a.position = {std::lerp(a.position.x, b.position.x, t), std::lerp(a.position.y, b.position.y, t),
                  std::lerp(a.position.z, b.position.z, t)};
    a.yaw += std::remainder(b.yaw - a.yaw, 360.f) * t;
    a.spin = std::lerp(a.spin, b.spin, t);
    a.scale = std::lerp(a.scale, b.scale, t);
    a.age = std::lerp(a.age, b.age, t);
    return a;
}

}  // namespace native::race
