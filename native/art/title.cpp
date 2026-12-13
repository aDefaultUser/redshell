#include "title.hpp"

#include <algorithm>
#include <stdexcept>

namespace native {
namespace {
using View = std::span<const std::uint8_t>;
View slice(View bytes, size_t start, size_t length) {
    if (start > bytes.size() || length > bytes.size() - start) throw std::runtime_error("Truncated title data");
    return bytes.subspan(start, length);
}
unsigned shortAt(View data, size_t start) {
    const auto p = slice(data, start, 2);
    return p[0] * 256u + p[1];
}
unsigned wordAt(View data, size_t start) { return shortAt(data, start) * 65536u + shortAt(data, start + 2); }
std::string nameAt(View data, size_t start, size_t maxLength) {
    if (start >= data.size()) throw std::runtime_error("Invalid name offset");
    const auto bytes = data.subspan(start, std::min(maxLength, data.size() - start));
    const auto end = std::find(bytes.begin(), bytes.end(), 0);
    return {bytes.begin(), end};
}

Texture decode(View bytes) {
    if (wordAt(bytes, 0) != 0x0020af30 || wordAt(bytes, 4) != 1) throw std::runtime_error("Expected one TPL image");
    const auto header = slice(bytes, wordAt(bytes, wordAt(bytes, 8)), 12);
    const int h = shortAt(header, 0), w = shortAt(header, 2);
    const auto format = wordAt(header, 4);
    const size_t start = wordAt(header, 8);
    // The mod supplies a single transparent CMPR block for the menu strips.
    if (format == 14 && w == 1 && h == 1) {
        const View block = slice(bytes, start, 32);
        if (shortAt(block, 0) <= shortAt(block, 2) && (block[4] >> 6) == 3) return Texture{1, 1, {0, 0, 0, 0}};
    }
    if ((format != 4 && format != 5) || w < 1 || h < 1 || w > 1024 || h > 1024)
        throw std::runtime_error("Unsupported title image dimensions or format");
    const int columns = (w + 3) / 4;
    const auto texels = slice(bytes, start, 32 * columns * ((h + 3) / 4));
    Texture result{w, h, Bytes(4 * w * h)};
    auto five = [](unsigned value) { return ((value & 31) << 3) | ((value & 31) >> 2); };
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int index = ((y / 4) * columns + x / 4) * 16 + 4 * (y % 4) + x % 4;
            const unsigned color = shortAt(texels, index * 2);
            auto* rgba = result.rgba.data() + 4 * (w * y + x);
            if (format == 4) {
                rgba[0] = five(color >> 11);
                const unsigned g = color >> 5 & 63;
                rgba[1] = (g << 2) | (g >> 4);
                rgba[2] = five(color);
                rgba[3] = 255;
            } else if (color & 0x8000) {
                rgba[0] = five(color >> 10);
                rgba[1] = five(color >> 5);
                rgba[2] = five(color);
                rgba[3] = 255;
            } else {
                rgba[0] = ((color >> 8) & 15) * 17;
                rgba[1] = ((color >> 4) & 15) * 17;
                rgba[2] = (color & 15) * 17;
                const unsigned a = color >> 12;
                rgba[3] = (a << 5) | (a << 2) | (a >> 1);
            }
        }
    }
    return result;
}

Texture picture(const Archive& archive, const std::string& layout, const std::string& pane,
                const std::string& folder = "title") {
    const View data = archive.at(folder + "/blyt/" + layout + ".brlyt");
    if (nameAt(data, 0, 4) != "RLYT" || wordAt(data, 8) != data.size())
        throw std::runtime_error("Invalid title layout");
    View textures, materials;
    size_t offset = shortAt(data, 12);
    for (unsigned i = 0; i < shortAt(data, 14); ++i) {
        const auto block = slice(data, offset, wordAt(data, offset + 4));
        offset += block.size();
        const auto tag = nameAt(block, 0, 4);
        if (tag == "txl1") textures = block;
        if (tag == "mat1") materials = block;
        if (tag != "pic1" || nameAt(block, 12, 16) != pane) continue;
        const unsigned material = shortAt(block, 92);
        if (material >= shortAt(materials, 8)) throw std::runtime_error("Unknown title material");
        const size_t entry = wordAt(materials, 12 + material * 4);
        const unsigned texture = shortAt(materials, entry + 64);
        if (texture >= shortAt(textures, 8)) throw std::runtime_error("Unknown title texture");
        const auto name = nameAt(textures, 12u + size_t(wordAt(textures, 12 + texture * 8)), 256);
        return decode(archive.at(folder + "/timg/" + name));
    }
    throw std::runtime_error("Title pane not found");
}
}  // namespace
Title loadTitle(const Archive& common, const Archive& localized, std::string_view pane) {
    const std::string selected(pane);
    return {
        picture(localized, "title", "title_top"),          picture(common, "title_image_common", selected),
        picture(localized, "title_boke", "title"),         picture(common, "title_image_common", selected + "_boke"),
        picture(localized, "title_boke", "line"),          picture(common, "obi_bottom", "obi_base_l", "bg"),
        picture(common, "obi_bottom", "obi_base_r", "bg"), picture(common, "obi_bottom", "obi_base_c", "bg"),
        picture(common, "obi_bottom", "check", "bg"),      picture(common, "obi_top", "obi_base_l", "bg"),
        picture(common, "obi_top", "obi_base_r", "bg"),    picture(common, "obi_top", "obi_base_c", "bg")};
}
}  // namespace native
