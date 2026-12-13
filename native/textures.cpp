#include "textures.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>

namespace native {
namespace {

using Byte = std::uint8_t;
using View = std::span<const Byte>;
using Color = std::array<Byte, 4>;

View slice(View bytes, size_t offset, size_t size) {
    if (offset > bytes.size() || size > bytes.size() - offset) throw std::runtime_error("Truncated texture resource");
    return bytes.subspan(offset, size);
}

unsigned u16(View bytes, size_t offset) {
    auto p = slice(bytes, offset, 2);
    return p[0] * 256u + p[1];
}

unsigned u32(View bytes, size_t offset) { return u16(bytes, offset) * 65536u + u16(bytes, offset + 2); }

bool tagged(View bytes, std::string_view tag) {
    return bytes.size() >= tag.size() && std::equal(tag.begin(), tag.end(), bytes.begin());
}

using Directory = std::map<std::string, size_t>;

Directory directory(View file, size_t base) {
    const auto group = slice(file, base, u32(file, base));
    const unsigned count = u32(group, 4);
    // The first node is a tree sentinel. The remaining nodes are a flat table.
    if (count > 65535 || group.size() < 24 + 16 * count) throw std::runtime_error("Invalid BRRES dictionary");
    Directory result;
    for (unsigned i = 0; i < count; ++i) {
        const size_t entry = 24 + i * 16;
        const size_t name = base + u32(group, entry + 8);
        const size_t resource = base + u32(group, entry + 12);
        if (name >= file.size() || resource >= file.size()) throw std::runtime_error("Invalid BRRES resource offset");
        const auto tail = file.subspan(name, std::min<size_t>(file.size() - name, 1024));
        const auto end = std::find(tail.begin(), tail.end(), 0);
        if (end == tail.end()) throw std::runtime_error("Unterminated BRRES resource name");
        result.emplace(std::string(tail.begin(), end), resource);
    }
    return result;
}

View section(View file, size_t offset, std::string_view tag) {
    const auto block = slice(file, offset, u32(file, offset + 4));
    // A custom track has a blank TEX0 tag. Accept it only with the BRRES back pointer intact.
    if (!tagged(block, tag) &&
        !(tag == "TEX0" && u32(block, 0) == 0 && u32(block, 12) == 0u - static_cast<unsigned>(offset)))
        throw std::runtime_error("Expected " + std::string(tag));
    return block;
}

Byte four(unsigned n) { return Byte((n & 15) * 17); }
Byte five(unsigned n) { return Byte(((n & 31) << 3) | ((n & 31) >> 2)); }
Byte six(unsigned n) { return Byte(((n & 63) << 2) | ((n & 63) >> 4)); }

Color intensity(Byte i, Byte a) { return {i, i, i, a}; }

Color rgb565(unsigned p) { return {five(p >> 11), six(p >> 5), five(p), 255}; }

Color rgb5a3(unsigned p) {
    if (p & 0x8000) return {five(p >> 10), five(p >> 5), five(p), 255};
    const unsigned a = p >> 12;
    return {four(p >> 8), four(p >> 4), four(p), Byte((a << 5) | (a << 2) | (a >> 1))};
}

std::vector<Color> palette(View block) {
    const unsigned format = u32(block, 24);
    const unsigned count = u16(block, 28);
    if (u32(block, 16) < 32 || count > 16384) throw std::runtime_error("Invalid PLT0 palette");
    const auto data = slice(block, u32(block, 16), count * 2);
    std::vector<Color> result(count);
    for (unsigned i = 0; i < count; ++i) {
        const unsigned p = u16(data, 2 * i);
        switch (format) {
            case 0:
                result[i] = intensity(Byte(p), Byte(p >> 8));
                break;
            case 1:
                result[i] = rgb565(p);
                break;
            case 2:
                result[i] = rgb5a3(p);
                break;
            default:
                throw std::runtime_error("Unsupported PLT0 palette format");
        }
    }
    return result;
}

struct Tile {
    int width, height, bytes;
};

Tile tileSize(unsigned format) {
    switch (format) {
        case 0:
        case 8:
        case 14:
            return {8, 8, 32};
        case 1:
        case 2:
        case 9:
            return {8, 4, 32};
        case 3:
        case 4:
        case 5:
        case 10:
            return {4, 4, 32};
        case 6:
            return {4, 4, 64};
        default:
            throw std::runtime_error("Unsupported TEX0 texture format " + std::to_string(format));
    }
}

Color pixel(View data, unsigned format, int i, std::span<const Color> colors) {
    auto nibble = [&] { return (data[i / 2] >> (i % 2 ? 0 : 4)) & 15; };
    auto indexed = [&](unsigned index) {
        if (index >= colors.size()) throw std::runtime_error("Texture color index exceeds PLT0 palette");
        return colors[index];
    };
    switch (format) {
        case 0:
            return intensity(four(nibble()), four(nibble()));
        case 1:
            return intensity(data[i], data[i]);
        case 2:
            return intensity(four(data[i]), four(data[i] >> 4));
        case 3:
            return intensity(data[2 * i + 1], data[2 * i]);
        case 4:
            return rgb565(u16(data, 2 * i));
        case 5:
            return rgb5a3(u16(data, 2 * i));
        case 6:
            return {data[2 * i + 1], data[2 * i + 32], data[2 * i + 33], data[2 * i]};
        case 8:
            return indexed(nibble());
        case 9:
            return indexed(data[i]);
        case 10:
            return indexed(u16(data, 2 * i) & 0x3fff);
        default:
            throw std::runtime_error("Invalid direct texture format");
    }
}

void put(Texture& image, int x, int y, Color color) {
    auto out = image.rgba.begin() + 4 * (y * image.width + x);
    std::copy(color.begin(), color.end(), out);
}

void compressedBlock(Texture& image, int x, int y, View block) {
    const auto a = u16(block, 0), b = u16(block, 2);
    std::array<Color, 4> colors{rgb565(a), rgb565(b)};
    // CMPR blends with 5:3 weights. Its transparent entry keeps the average RGB.
    for (int k = 0; k < 3; ++k) {
        const int p = colors[0][k], q = colors[1][k];
        colors[2][k] = Byte(a > b ? (5 * p + 3 * q) / 8 : (p + q) / 2);
        colors[3][k] = Byte(a > b ? (3 * p + 5 * q) / 8 : (p + q) / 2);
    }
    colors[2][3] = 255;
    colors[3][3] = a > b ? 255 : 0;
    for (int j = 0; j < 4 && y + j < image.height; ++j) {
        for (int i = 0; i < 4 && x + i < image.width; ++i) {
            const unsigned index = (block[4 + j] >> (6 - i * 2)) & 3;
            put(image, x + i, y + j, colors[index]);
        }
    }
}

Texture decode(View block, std::span<const Color> colors, size_t& budget) {
    const unsigned version = u32(block, 8);
    if (version < 1 || version > 3) throw std::runtime_error("Unsupported TEX0 version");
    // Version 2 inserts an extra word before the image offset.
    const size_t header = version == 2 ? 20 : 16;
    const int w = int(u16(block, header + 12)), h = int(u16(block, header + 14));
    const unsigned format = u32(block, header + 16);
    if (!w || !h || w > 4096 || h > 4096) throw std::runtime_error("Invalid TEX0 dimensions");

    const auto tile = tileSize(format);
    const int columns = (w + tile.width - 1) / tile.width, rows = (h + tile.height - 1) / tile.height;
    const auto imageOffset = u32(block, header);
    if (imageOffset < header + 20) throw std::runtime_error("Invalid TEX0 image offset");
    auto data = slice(block, imageOffset, columns * rows * tile.bytes);
    const size_t bytes = size_t(w) * h * 4;
    if (bytes > budget) throw std::runtime_error("BRRES exceeds decoded texture budget");
    budget -= bytes;
    Texture image{w, h, std::vector<Byte>(bytes)};
    for (int y = 0; y < h; y += tile.height) {
        for (int x = 0; x < w; x += tile.width) {
            if (format == 14) {
                for (int i = 0; i < 4; ++i)
                    compressedBlock(image, x + 4 * (i % 2), y + 4 * (i / 2), data.subspan(i * 8, 8));
            } else {
                for (int j = 0; j < tile.height && y + j < h; ++j) {
                    for (int i = 0; i < tile.width && x + i < w; ++i)
                        put(image, x + i, y + j, pixel(data, format, j * tile.width + i, colors));
                }
            }
            data = data.subspan(tile.bytes);
        }
    }
    return image;
}

}  // namespace

Textures readTextures(std::span<const std::uint8_t> data) {
    if (!tagged(data, "bres") || u16(data, 4) != 0xfeff) throw std::runtime_error("Expected big-endian BRRES");
    const auto file = slice(data, 0, u32(data, 8));
    const size_t root = u16(file, 12);
    if (!tagged(slice(file, root, 8), "root")) throw std::runtime_error("Missing BRRES root");
    const auto groups = directory(file, root + 8);
    if (!groups.contains("Textures(NW4R)")) return {};
    const auto textures = directory(file, groups.at("Textures(NW4R)"));
    Directory palettes;
    if (groups.contains("Palettes(NW4R)")) palettes = directory(file, groups.at("Palettes(NW4R)"));

    Textures result;
    size_t budget = 256 * 1024 * 1024;
    for (const auto& [name, offset] : textures) {
        auto tex = section(file, offset, "TEX0");
        std::vector<Color> colors;
        if (auto it = palettes.find(name); it != palettes.end()) colors = palette(section(file, it->second, "PLT0"));
        result.emplace(name, decode(tex, colors, budget));
    }
    return result;
}

}  // namespace native
