#pragma once

// A minimal PNG writer for RGBA8 images (framebuffer captures).

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace redshell::gx {

// Writes `rgba` (width * height * 4 bytes, rows top to bottom); false with `error` set on failure.
bool write_png(const std::filesystem::path& path, uint32_t width, uint32_t height, std::span<const uint8_t> rgba,
               std::string* error);

}  // namespace redshell::gx
