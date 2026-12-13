#pragma once

#include <filesystem>

#include "textures.hpp"

namespace native {
// Requires a current OpenGL 4.5 context. The offline test license uses guest 0.
Texture menuPortrait(const std::filesystem::path& files, unsigned size = 96);
Texture menuGuestPortrait(const std::filesystem::path& files, unsigned guest, unsigned size = 96);
}  // namespace native
