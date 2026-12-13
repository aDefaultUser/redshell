#pragma once

#include "archive.hpp"
#include "textures.hpp"

#include <filesystem>

namespace native {

struct PortraitLight {
    Texture diffuse, specular;
};

enum class PortraitView { left, center, right };

// The two menu portrait sizes share the same environment maps.
PortraitLight portraitLight(const Archive& bodyFiles, PortraitView view = PortraitView::right);
PortraitLight portraitLight(const std::filesystem::path& files, PortraitView view = PortraitView::right);

}  // namespace native
