#pragma once

// Layered DVD file system: exact file mappings (a Riivolution overlay) come first, then
// an optional mod directory, then the extracted disc root. Guest paths are resolved
// case-insensitively, like the Wii's DVD library does against the FST.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace redshell {

class Vfs {
public:
    explicit Vfs(std::filesystem::path disc_root, std::optional<std::filesystem::path> mod_root = std::nullopt);

    // Serves `host` for `guest_path`; a later mapping of the same path replaces an earlier one.
    void map_file(std::string_view guest_path, std::filesystem::path host);

    // Host path for a guest path such as "/Race/Course/castle_course.szs".
    std::optional<std::filesystem::path> resolve(std::string_view guest_path) const;
    bool exists(std::string_view guest_path) const { return resolve(guest_path).has_value(); }
    bool is_overridden(std::string_view guest_path) const;
    std::optional<uint64_t> file_size(std::string_view guest_path) const;
    std::optional<std::vector<uint8_t>> read_file(std::string_view guest_path) const;
    // Reads up to out.size() bytes at offset; returns the byte count, or nullopt if missing.
    std::optional<size_t> read(std::string_view guest_path, uint64_t offset, std::span<uint8_t> out) const;
    // Directory entries from both layers; names in the mod layer shadow disc names.
    std::vector<std::string> list_directory(std::string_view guest_path) const;

private:
    std::filesystem::path disc_root_;
    std::optional<std::filesystem::path> mod_root_;
    std::unordered_map<std::string, std::filesystem::path> mapped_;  // normalized lower-case guest path -> host
};

}  // namespace redshell
