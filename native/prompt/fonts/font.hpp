#pragma once

#include "textures.hpp"

#include <cstdint>
#include <map>
#include <span>
#include <vector>

namespace native {

struct Glyph {
    int index, sheet;
    int x, y;  // Padded atlas origin. Sample width by Font::cellHeight pixels.
    int left, width, advance;
};

struct Font {
    int width, height, ascent, lineFeed;
    int cellWidth, cellHeight, baseline, format;
    std::vector<Texture> sheets;
    std::map<char16_t, Glyph> glyphs;
    Glyph fallback;

    const Glyph& lookup(char16_t code) const {
        const auto it = glyphs.find(code);
        return it == glyphs.end() ? fallback : it->second;
    }
};

// Read an uncompressed RFNT 1.4 resource, e.g. from loadArchive(path).at("kart_kanji_font.brfnt").
Font readFont(std::span<const std::uint8_t> data);

}  // namespace native
