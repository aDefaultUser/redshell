#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace native {

struct Texture {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;  // Straight alpha, top row first.
};

using Textures = std::map<std::string, Texture>;

// Decode the base level of each texture under its BRRES resource name.
Textures readTextures(std::span<const std::uint8_t> data);

}  // namespace native
