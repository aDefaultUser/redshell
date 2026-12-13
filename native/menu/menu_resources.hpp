#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>

#include "archive.hpp"
#include "textures.hpp"

namespace native {

// English menu archives. The two-argument form loads the Title scene.
class MenuResources {
public:
    explicit MenuResources(const std::filesystem::path& filesDir, const std::filesystem::path& modDir = {});

    MenuResources(const std::filesystem::path& filesDir, const std::filesystem::path& modDir, unsigned section);
    static std::string_view sceneName(unsigned section);

    bool contains(std::string_view relativeName) const;
    const Bytes& at(std::string_view relativeName) const;
    // Scene/UI/ paths are relative to filesDir, all others to modDir.
    std::string_view source(std::string_view relativeName) const;

    // Resolve the caller's message group with the active edition's overrides.
    std::string messageBank(std::uint32_t id, std::string_view group = "message/Menu.bmg") const;
    std::u16string message(std::uint32_t id, std::string_view group = "message/Menu.bmg") const;

private:
    struct File {
        Bytes bytes;
        std::string archive;
    };
    std::map<std::string, File> files;
    bool retro;
    const File& lookup(std::string_view relativeName) const;
};

// Read the base level of a single-image TPL as straight-alpha RGBA8.
Texture decodeTpl(std::span<const std::uint8_t> image);

// Decode the base level of direct tiled data, including CMPR, without a TPL header.
Texture decodeTiled(unsigned format, int width, int height, std::span<const std::uint8_t> data);

}  // namespace native
