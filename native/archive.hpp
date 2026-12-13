#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace native {

using Bytes = std::vector<std::uint8_t>;
using Archive = std::map<std::string, Bytes>;

Bytes readFile(const std::filesystem::path& path);
// Raw data passes through unchanged.
Bytes decompress(std::span<const std::uint8_t> data);
// Accept raw U8 or a Yaz0 stream. Keys are case-sensitive, relative paths.
Archive unpack(std::span<const std::uint8_t> data);
Archive loadArchive(const std::filesystem::path& path);

}  // namespace native
