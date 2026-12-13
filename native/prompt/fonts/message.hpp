#pragma once

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>

namespace native {

// Read the UTF-16 message with the supplied MID. Preserve control runs verbatim,
// including their embedded zeros, so callers never treat those as terminators.
inline std::u16string readMessage(std::span<const std::uint8_t> data, std::uint32_t id) {
    using View = std::span<const std::uint8_t>;
    auto slice = [](View bytes, std::size_t start, std::size_t length) {
        if (start > bytes.size() || length > bytes.size() - start) throw std::runtime_error("Truncated BMG");
        return bytes.subspan(start, length);
    };
    auto u16 = [&](View bytes, std::size_t at) -> unsigned {
        auto p = slice(bytes, at, 2);
        return (p[0] << 8) | p[1];
    };
    auto u32 = [&](View bytes, std::size_t at) { return (u16(bytes, at) << 16) | u16(bytes, at + 2); };
    if (data.size() < 32 || u32(data, 0) != 0x4D455347 || u32(data, 4) != 0x626D6731 || data[16] != 2)
        throw std::runtime_error("Expected UTF-16 MESGbmg1");
    View file = slice(data, 0, u32(data, 8));
    View info, ids, strings;
    std::size_t start = 32;
    const auto count = u32(file, 12);
    for (unsigned i = 0; i < count; ++i) {
        auto length = u32(file, start + 4);
        if (length < 8) throw std::runtime_error("Invalid BMG section size");
        View section = slice(file, start, length);
        switch (u32(section, 0)) {
            case 0x494E4631: info = section; break;              // INF1
            case 0x4D494431: ids = section; break;               // MID1
            case 0x44415431: strings = section.subspan(8); break;  // DAT1
        }
        start += length;
    }
    const auto entries = u16(info, 8), stride = u16(info, 10);
    if (stride < 4 || entries != u16(ids, 8) || strings.empty())
        throw std::runtime_error("Invalid BMG tables");
    auto offsets = slice(info, 16, std::size_t(entries) * stride);
    auto numbers = slice(ids, 16, entries * 4);
    for (unsigned i = 0; i < entries; ++i) {
        if (u32(numbers, i * 4) != id) continue;
        std::size_t cursor = u32(offsets, i * stride);
        if (cursor & 1) throw std::runtime_error("Misaligned BMG message");
        std::u16string result;
        for (;;) {
            auto ch = u16(strings, cursor);
            if (!ch) return result;
            unsigned size = ch == 0x1a ? u16(strings, cursor + 2) >> 8 : 2;
            if ((size & 1) || size < (ch == 0x1a ? 4u : 2u)) throw std::runtime_error("Invalid BMG control size");
            for (unsigned j = 0; j < size; j += 2) result.push_back(char16_t(u16(strings, cursor + j)));
            cursor += size;
        }
    }
    throw std::runtime_error("Unknown BMG message ID " + std::to_string(id));
}

}  // namespace native
