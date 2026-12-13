#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace native {

// Offscreen PAL widescreen opening. The returned RGBA8 rows run from top to bottom.
class StrapRenderer {
public:
    static constexpr int width = 608;
    static constexpr int height = 456;

    explicit StrapRenderer(const std::filesystem::path& asset);
    ~StrapRenderer();
    StrapRenderer(const StrapRenderer&) = delete;
    StrapRenderer& operator=(const StrapRenderer&) = delete;

    // textureIndex 0 selects A, 1 selects B. An opaque black fade uses blackAlpha 255.
    std::vector<std::uint8_t> draw(unsigned textureIndex, std::uint8_t blackAlpha);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native
