#include "font.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>

namespace native {
namespace {

using View = std::span<const std::uint8_t>;

void require(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}

View slice(View source, std::size_t offset, std::size_t count) {
    require(offset <= source.size() && count <= source.size() - offset, "Truncated font data");
    return source.subspan(offset, count);
}

unsigned u16(View bytes, std::size_t at) {
    auto p = slice(bytes, at, 2);
    return (p[0] << 8) | p[1];
}

unsigned u32(View bytes, std::size_t at) { return (u16(bytes, at) << 16) | u16(bytes, at + 2); }

// The section links in a font point eight bytes past the section identifier.
View section(View file, std::size_t body, std::string_view name) {
    require(body >= 8 && body <= file.size(), "Invalid font section offset");
    auto header = slice(file, body - 8, 8);
    require(std::equal(name.begin(), name.end(), header.begin()), "Wrong font section type");
    auto size = u32(header, 4);
    require(size >= 8, "Invalid font section size");
    return slice(file, body, size - 8);
}

Texture decodeSheet(View data, int width, int height, int format) {
    // The text faces use tiled IA4. Symbol and number faces use RGB5A3.
    require(format == 2 || format == 5, "Unknown font texture format");
    const int tileWidth = format == 2 ? 8 : 4;
    const int columns = (width + tileWidth - 1) / tileWidth;
    require(data.size() == std::size_t(columns) * ((height + 3) / 4) * 32, "Wrong font texture size");
    Texture result{width, height, std::vector<std::uint8_t>(std::size_t(width) * height * 4)};
    auto out = result.rgba.begin();
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int tile = (y / 4 * columns + x / tileWidth) * 32;
            const int i = y % 4 * tileWidth + x % tileWidth;
            if (format == 2) {
                const auto sample = data[tile + i];
                const auto gray = (sample & 15) * 17;
                *out++ = gray;
                *out++ = gray;
                *out++ = gray;
                *out++ = (sample >> 4) * 17;
            } else {
                const auto sample = u16(data, tile + i * 2);
                if (sample & 0x8000) {
                    for (int shift : {10, 5, 0}) {
                        auto color = (sample >> shift) & 31;
                        *out++ = (color << 3) | (color >> 2);
                    }
                    *out++ = 255;
                } else {
                    for (int shift : {8, 4, 0}) *out++ = ((sample >> shift) & 15) * 17;
                    const unsigned a = sample >> 12;
                    *out++ = (a << 5) | (a << 2) | (a >> 1);
                }
            }
        }
    }
    return result;
}

struct Widths {
    int left, width, advance;
};

Widths widths(View data, std::size_t at) {
    auto p = slice(data, at, 3);
    return {std::int8_t(p[0]), p[1], std::int8_t(p[2])};
}

}  // namespace

Font readFont(View data) {
    require(u32(data, 0) == 0x52464E54 && u32(data, 4) == 0xFEFF0104, "Expected RFNT 1.4");
    const auto file = slice(data, 0, u32(data, 8));
    const auto info = section(file, u16(file, 12) + 8, "FINF");
    require(info.size() >= 24 && info[0] == 1 && info[7] == 1, "Expected UTF-16 font metadata");
    const auto glyphOffset = u32(info, 8);
    const auto atlas = section(file, glyphOffset, "TGLP");
    require(atlas.size() >= 24, "Missing glyph atlas");
    Font font{};
    font.width = info[21];
    font.height = info[20];
    font.ascent = info[22];
    font.lineFeed = std::int8_t(info[1]);
    font.cellWidth = atlas[0];
    font.cellHeight = atlas[1];
    font.baseline = atlas[2];
    font.format = u16(atlas, 10);
    const unsigned count = u16(atlas, 8);
    const unsigned columns = u16(atlas, 12), rows = u16(atlas, 14);
    const unsigned width = u16(atlas, 16), height = u16(atlas, 18);
    const auto firstSheet = u32(atlas, 20);
    const auto stride = u32(atlas, 4);
    require(font.cellWidth && font.cellHeight && columns && rows && count && width <= 4096 && height <= 4096 &&
                columns * (font.cellWidth + 1) <= width && rows * (font.cellHeight + 1) <= height &&
                std::uint64_t(width) * height * count <= 64 * 1024 * 1024, "Invalid font atlas dimensions");
    require(firstSheet >= glyphOffset + 24 && stride <= atlas.size() / count, "Invalid font sheet offset or stride");
    const auto images = slice(atlas, firstSheet - glyphOffset, std::size_t(count) * stride);
    for (unsigned i = 0; i < count; ++i)
        font.sheets.push_back(decodeSheet(images.subspan(std::size_t(i) * stride, stride), width, height, font.format));

    const unsigned perSheet = columns * rows;
    std::vector<Widths> metrics(std::min(65536u, count * perSheet), widths(info, 4));
    unsigned blocks = u16(file, 14);
    for (auto offset = u32(info, 12); offset;) {
        require(blocks-- != 0, "Invalid font widths chain");
        auto block = section(file, offset, "CWDH");
        const auto first = u16(block, 0), last = u16(block, 2);
        require(first <= last && last < metrics.size(), "Character metrics outside atlas");
        for (auto index = first; index <= last; ++index) metrics[index] = widths(block, 8 + (index - first) * 3);
        offset = u32(block, 4);
    }
    auto glyph = [&](unsigned index) {
        require(index < metrics.size(), "Glyph outside font atlas");
        const auto cell = index % perSheet;
        const auto m = metrics[index];
        require(m.width <= font.cellWidth, "Invalid glyph width");
        return Glyph{int(index), int(index / perSheet), 1 + int(cell % columns) * (font.cellWidth + 1),
                     1 + int(cell / columns) * (font.cellHeight + 1), m.left, m.width, m.advance};
    };
    font.fallback = glyph(u16(info, 2));
    for (auto offset = u32(info, 16); offset;) {
        require(blocks-- != 0, "Invalid font character map chain");
        auto block = section(file, offset, "CMAP");
        const auto first = u16(block, 0), last = u16(block, 2), method = u16(block, 4);
        require(first <= last && method <= 2, "Invalid font character map");
        if (method == 2) {
            const auto pairs = u16(block, 12);
            for (unsigned i = 0; i < pairs; ++i) {
                auto code = u16(block, 14 + i * 4);
                require(first <= code && code <= last, "Glyph code outside mapping");
                font.glyphs.emplace(char16_t(code), glyph(u16(block, 16 + i * 4)));
            }
        } else {
            const auto base = u16(block, 12);
            for (auto code = first; code <= last; ++code) {
                const auto index = method == 0 ? base + code - first : u16(block, 12 + 2 * (code - first));
                if (index != 0xffff) font.glyphs.emplace(char16_t(code), glyph(index));
            }
        }
        offset = u32(block, 8);
    }
    require(!font.glyphs.empty(), "Missing font character map");
    return font;
}

}  // namespace native
