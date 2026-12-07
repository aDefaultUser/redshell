#include "gx/png.h"

#include <zlib.h>

#include <fstream>
#include <vector>

namespace redshell::gx {
namespace {

void put32(std::vector<uint8_t>& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

void chunk(std::vector<uint8_t>& out, const char type[4], std::span<const uint8_t> data) {
    put32(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32(out, static_cast<uint32_t>(crc32(0, out.data() + start, static_cast<uInt>(out.size() - start))));
}

}  // namespace

bool write_png(const std::filesystem::path& path, uint32_t width, uint32_t height, std::span<const uint8_t> rgba,
               std::string* error) {
    if (rgba.size() != size_t{width} * height * 4 || width == 0 || height == 0) {
        if (error) *error = "image size does not match its dimensions";
        return false;
    }
    // Every row is preceded by its filter type (0: none).
    std::vector<uint8_t> raw;
    raw.reserve(size_t{height} * (width * 4 + 1));
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0);
        const uint8_t* row = rgba.data() + size_t{y} * width * 4;
        raw.insert(raw.end(), row, row + size_t{width} * 4);
    }
    uLongf compressed_size = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> compressed(compressed_size);
    if (compress2(compressed.data(), &compressed_size, raw.data(), static_cast<uLong>(raw.size()), 6) != Z_OK) {
        if (error) *error = "zlib compression failed";
        return false;
    }
    compressed.resize(compressed_size);

    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> header;
    put32(header, width);
    put32(header, height);
    header.insert(header.end(), {8, 6, 0, 0, 0});  // 8-bit RGBA, deflate, no filter, no interlace
    chunk(png, "IHDR", header);
    chunk(png, "IDAT", compressed);
    chunk(png, "IEND", {});

    if (path.has_parent_path()) {
        std::error_code ignored;
        std::filesystem::create_directories(path.parent_path(), ignored);
    }
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    if (!file) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    return true;
}

}  // namespace redshell::gx
