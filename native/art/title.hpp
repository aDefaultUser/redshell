#pragma once
#include <string_view>

#include "archive.hpp"
#include "textures.hpp"

namespace native {
struct Title {
    Texture logo;
    Texture background;
    Texture blurredLogo;
    Texture blurredBackground;
    Texture pattern;
    Texture bottomLeft, bottomRight, bottomCurve, check;
    Texture topLeft, topRight, topCurve;
};

// The title page selects a pane, which also determines the blurred
// background seen behind menus. The default is the initial two-driver art.
Title loadTitle(const Archive& common, const Archive& localized, std::string_view pane = "mario_luiji");
}  // namespace native
