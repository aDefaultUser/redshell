#include "menu_resources.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

#include "prompt/fonts/message.hpp"

namespace native {
namespace {
using Byte = std::uint8_t;
using View = std::span<const Byte>;
using Color = std::array<Byte, 4>;

std::string key(std::string_view path) {
    std::string result(path);
    for (auto& c : result)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
}

View slice(View bytes, std::size_t offset, std::size_t count) {
    if (offset > bytes.size() || count > bytes.size() - offset) throw std::runtime_error("Truncated menu resource");
    return bytes.subspan(offset, count);
}

unsigned half(View bytes, std::size_t offset) { return unsigned(bytes[offset]) * 256 + bytes[offset + 1]; }
unsigned word(View bytes, std::size_t offset) { return half(bytes, offset) * 65536u + half(bytes, offset + 2); }

View messageIds(View data) {
    auto header = slice(data, 0, 32);
    if (word(header, 0) != 0x4d455347 || word(header, 4) != 0x626d6731 || header[16] != 2)
        throw std::runtime_error("Expected UTF-16 MESGbmg1");
    const auto file = slice(data, 0, word(header, 8));
    View info, ids;
    std::size_t start = 32;
    for (unsigned i = 0; i < word(header, 12); ++i) {
        const auto section = slice(file, start, 8);
        const unsigned length = word(section, 4);
        if (length < 8) throw std::runtime_error("Invalid BMG section length");
        const auto bytes = slice(file, start, length);
        if (word(section, 0) == 0x494e4631) info = bytes;
        if (word(section, 0) == 0x4d494431) ids = bytes;
        start += length;
    }
    if (info.size() < 16 || ids.size() < 16 || half(info, 8) != half(ids, 8) || half(info, 10) < 4)
        throw std::runtime_error("Invalid BMG message tables");
    slice(info, 16, std::size_t(half(info, 8)) * half(info, 10));
    return slice(ids, 16, 4 * half(ids, 8));
}

bool hasMessage(View data, std::uint32_t id) {
    const auto ids = messageIds(data);
    std::size_t first = 0, end = ids.size() / 4;
    while (first < end) {
        const auto mid = (first + end) / 2;
        const auto number = word(ids, 4 * mid);
        if (number == id) return true;
        if (number < id)
            first = mid + 1;
        else
            end = mid;
    }
    return false;
}

constexpr std::array<std::string_view, 3> configBanks{"message/ConfigRT.bmg", "message/ConfigCT.bmg",
                                                      "message/ConfigBT.bmg"};

// Course packs number their own cups from zero. A combined menu uses the
// preceding packs' cup count to relocate cup, course and variant message IDs.
Bytes configMessages(View input, unsigned& priorCups) {
    const auto header = slice(input, 0, 20);
    if (word(header, 0) != 0x50554c53 || word(header, 4) != 3) throw std::runtime_error("Expected PULS v3");
    const auto info = slice(input, word(header, 8), 12);
    const auto cups = slice(input, word(header, 12), 14);
    if (word(info, 0) != 0x494e464f || word(info, 4) != 1 || word(cups, 0) != 0x43555053 || word(cups, 4) != 3)
        throw std::runtime_error("Invalid PULS menu configuration");
    const auto offset = word(header, 16);
    const auto bmg = slice(input, offset, word(slice(input, offset, 12), 8));
    const auto ids = messageIds(bmg);
    Bytes result(bmg.begin(), bmg.end());
    auto dest = result.data() + (ids.data() - bmg.data());
    for (std::size_t i = 0; i < ids.size(); i += 4) {
        const auto id = word(ids, i);
        if (id < 0x10000) continue;
        const unsigned scale = id < 0x20000 ? 1 : id < 0x400000 ? 4 : 64;
        const auto number = id + priorCups * scale;
        for (unsigned j = 0; j < 4; ++j) dest[i + j] = Byte(number >> (24 - 8 * j));
    }
    priorCups += half(cups, 12);
    return result;
}

Byte four(unsigned n) { return Byte((n & 15) * 17); }
Byte five(unsigned n) { return Byte((n & 31) << 3 | (n & 31) >> 2); }
Byte six(unsigned n) { return Byte((n & 63) << 2 | (n & 63) >> 4); }

Color grey(Byte luma, Byte alpha) { return {luma, luma, luma, alpha}; }
Color rgb565(unsigned n) { return {five(n >> 11), six(n >> 5), five(n), 255}; }
Color rgb5a3(unsigned n) {
    if (n & 0x8000) return {five(n >> 10), five(n >> 5), five(n), 255};
    const unsigned alpha = n >> 12;
    return {four(n >> 8), four(n >> 4), four(n), Byte(alpha << 5 | alpha << 2 | alpha >> 1)};
}

std::vector<Color> readPalette(View image, unsigned offset, unsigned limit) {
    const auto header = slice(image, offset, 12);
    const unsigned count = half(header, 0), format = word(header, 4), start = word(header, 8);
    if (!count || count > limit || format > 2 || start < offset || start - offset < header.size())
        throw std::runtime_error("Invalid TPL palette");
    const auto data = slice(image, start, 2 * count);
    std::vector<Color> colors(count);
    for (unsigned i = 0; i < count; ++i) {
        const auto n = half(data, 2 * i);
        if (format == 0) colors[i] = grey(Byte(n), Byte(n >> 8));
        if (format == 1) colors[i] = rgb565(n);
        if (format == 2) colors[i] = rgb5a3(n);
    }
    return colors;
}

struct Format {
    int width, height, bytes;
    unsigned colors = 0;
};

Format tile(unsigned id) {
    switch (id) {
        case 0:
            return {8, 8, 32};
        case 1:
        case 2:
            return {8, 4, 32};
        case 3:
        case 4:
        case 5:
            return {4, 4, 32};
        case 6:
            return {4, 4, 64};
        case 8:
            return {8, 8, 32, 16};
        case 9:
            return {8, 4, 32, 256};
        case 10:
            return {4, 4, 32, 16384};
        case 14:
            return {8, 8, 32};
        default:
            throw std::runtime_error("Unsupported tiled image format " + std::to_string(id));
    }
}

Color texel(View data, unsigned format, int i, std::span<const Color> palette) {
    auto nibble = [&] { return (data[i / 2] >> (i % 2 ? 0 : 4)) & 15; };
    auto indexed = [&](unsigned n) {
        if (n >= palette.size()) throw std::runtime_error("Invalid TPL palette index");
        return palette[n];
    };
    switch (format) {
        case 0:
            return grey(four(nibble()), four(nibble()));
        case 1:
            return grey(data[i], data[i]);
        case 2:
            return grey(four(data[i]), four(data[i] >> 4));
        case 3:
            return grey(data[2 * i + 1], data[2 * i]);
        case 4:
            return rgb565(half(data, 2 * i));
        case 5:
            return rgb5a3(half(data, 2 * i));
        case 6:
            return {data[2 * i + 1], data[32 + 2 * i], data[33 + 2 * i], data[2 * i]};
        case 8:
            return indexed(nibble());
        case 9:
            return indexed(data[i]);
        case 10:
            return indexed(half(data, 2 * i) & 0x3fff);
        default:
            throw std::runtime_error("Invalid TPL texel format");
    }
}

void put(Texture& image, int x, int y, const Color& color) {
    std::copy(color.begin(), color.end(), image.rgba.begin() + 4 * (y * image.width + x));
}

void decodeCmpr(Texture& image, int x, int y, View data) {
    const auto a = half(data, 0), b = half(data, 2);
    std::array<Color, 4> ramp{rgb565(a), rgb565(b)};
    // Match the reference renderer's thirds and transparent black at filtered edges.
    for (unsigned channel = 0; channel < 3; ++channel) {
        unsigned p = ramp[0][channel], q = ramp[1][channel];
        ramp[2][channel] = Byte(a > b ? (2 * p + q) / 3 : (p + q) / 2);
        if (a > b) ramp[3][channel] = Byte((p + 2 * q) / 3);
    }
    ramp[2][3] = 255;
    ramp[3][3] = a > b ? 255 : 0;
    for (int j = 0; j < 4 && y + j < image.height; ++j)
        for (int i = 0; i < 4 && x + i < image.width; ++i)
            put(image, x + i, y + j, ramp[(data[4 + j] >> (6 - 2 * i)) & 3]);
}

Texture decode(unsigned format, int width, int height, View image, std::span<const Color> palette) {
    // Retro packs many square CMPR cup icons into one tall strip. Keep the
    // pixel budget of a single full-size image while admitting these atlases.
    if (width < 1 || width > 1024 || height < 1 || height > (format == 14 ? 1024 * 1024 / width : 1024))
        throw std::runtime_error("Invalid texture dimensions");
    const auto spec = tile(format);
    if (spec.colors && palette.empty()) throw std::runtime_error("Tiled texture requires a palette");
    const int columns = (width + spec.width - 1) / spec.width;
    const int rows = (height + spec.height - 1) / spec.height;
    const auto payload = slice(image, 0, columns * rows * spec.bytes);
    Texture out{width, height, Bytes(4 * width * height)};
    for (int y = 0; y < height; y += spec.height) {
        for (int x = 0; x < width; x += spec.width) {
            const int index = (y / spec.height) * columns + x / spec.width;
            const auto data = payload.subspan(index * spec.bytes, spec.bytes);
            if (format == 14) {
                for (int block = 0; block < 4; ++block)
                    decodeCmpr(out, x + (block % 2) * 4, y + (block / 2) * 4, data.subspan(block * 8, 8));
                continue;
            }
            for (int j = 0; j < spec.height && y + j < height; ++j)
                for (int i = 0; i < spec.width && x + i < width; ++i)
                    put(out, x + i, y + j, texel(data, format, j * spec.width + i, palette));
        }
    }
    return out;
}
}  // namespace

std::string_view MenuResources::sceneName(unsigned section) {
    auto in = [section](unsigned first, unsigned last) { return first <= section && section <= last; };
    if (in(0x3f, 0x43)) return "Title";
    if (in(0x10, 0x14) || in(0x17, 0x18) || in(0x39, 0x3e) || in(0x45, 0x47) || in(0x78, 0x79) || in(0x88, 0x89))
        return "MenuOther";
    if (in(0x48, 0x53) || in(0x58, 0x59) || in(0x60, 0x63) || in(0x7f, 0x81) || section == 0x94) return "MenuSingle";
    if (section == 0x54 || section == 0x5a || in(0x5e, 0x5f) || in(0x64, 0x67)) return "MenuMulti";
    if (in(0x15, 0x16) || in(0x7a, 0x7e) || section == 0x82 || section == 0x87 || in(0x8a, 0x8f)) return "Channel";
    throw std::invalid_argument("Unsupported menu section " + std::to_string(section));
}

MenuResources::MenuResources(const std::filesystem::path& filesDir, const std::filesystem::path& modDir)
    : MenuResources(filesDir, modDir, 0x3f) {}

MenuResources::MenuResources(const std::filesystem::path& filesDir, const std::filesystem::path& modDir,
                             unsigned section)
    : retro(!modDir.empty()) {
    const std::string scene(sceneName(section));
    auto mount = [&](const std::filesystem::path& root, const std::string& archive) {
        for (auto& [path, bytes] : loadArchive(root / archive)) {
            auto name = key(path);
            // Layout directories search the first archive first. File lookups for
            // messages search backwards, so the last translation wins.
            if (name.starts_with("message/"))
                files.insert_or_assign(std::move(name), File{std::move(bytes), archive});
            else
                files.try_emplace(std::move(name), File{std::move(bytes), archive});
        }
    };
    const auto original = "Scene/UI/" + scene;
    if (!retro) {
        mount(filesDir, original + ".szs");
        mount(filesDir, original + "_E.szs");
        mount(filesDir, "Scene/UI/Font.szs");
    } else {
        mount(modDir, "Assets/ReplacedAssets.szs");
        if (scene == "Title")
            mount(modDir, "UI/Title_U.szs");
        else
            mount(filesDir, original + "_E.szs");
        if (scene == "MenuOther")
            mount(filesDir, original + ".szs");
        else
            mount(modDir, "UI/" + scene + ".szs");
        mount(modDir, "Assets/UIAssets.szs");
        mount(modDir, "UI/Font.szs");
        unsigned priorCups = 0;
        for (const auto bank : configBanks) {
            const auto archive = "Binaries/" + std::filesystem::path(bank).stem().string() + ".pul";
            // A UI-only installation may omit the course packs.
            if (!std::filesystem::exists(modDir / archive)) break;
            auto messages = configMessages(readFile(modDir / archive), priorCups);
            files.insert_or_assign(key(bank), File{std::move(messages), archive});
        }
    }
}

bool MenuResources::contains(std::string_view relativeName) const { return files.contains(key(relativeName)); }

const MenuResources::File& MenuResources::lookup(std::string_view relativeName) const {
    const auto found = files.find(key(relativeName));
    if (found == files.end()) throw std::out_of_range("Unknown menu resource " + std::string(relativeName));
    return found->second;
}

const Bytes& MenuResources::at(std::string_view relativeName) const { return lookup(relativeName).bytes; }
std::string_view MenuResources::source(std::string_view relativeName) const { return lookup(relativeName).archive; }

std::string MenuResources::messageBank(std::uint32_t id, std::string_view group) const {
    auto matches = [&](std::string_view name) {
        const auto found = files.find(key(name));
        return found != files.end() && hasMessage(found->second.bytes, id);
    };
    if (retro) {
        for (auto name : {"message/Country.bmg", "message/CharaName.bmg", "message/CharaRR.bmg", "message/Credits.bmg",
                          "message/Common.bmg"})
            if (matches(name)) return name;
    }
    if (matches(group)) return std::string(group);
    if (retro) {
        for (auto name : configBanks)
            if (matches(name)) return std::string(name);
    }
    throw std::out_of_range("Unknown menu message " + std::to_string(id) + " in " + std::string(group));
}

std::u16string MenuResources::message(std::uint32_t id, std::string_view group) const {
    return readMessage(at(messageBank(id, group)), id);
}

Texture decodeTpl(View image) {
    const auto header = slice(image, 0, 12);
    if (word(header, 0) != 0x0020af30 || word(header, 4) != 1 || word(header, 8) < 12)
        throw std::runtime_error("Expected a single-image TPL");
    const std::size_t entryOffset = word(header, 8);
    const auto entry = slice(image, entryOffset, 8);
    const auto imageHeader = word(entry, 0), paletteHeader = word(entry, 4);
    const auto info = slice(image, imageHeader, 36);
    const int height = int(half(info, 0)), width = int(half(info, 2));
    const auto format = word(info, 4), start = word(info, 8);
    if (imageHeader < entryOffset + entry.size() || start < imageHeader || start - imageHeader < info.size())
        throw std::runtime_error("Invalid TPL image header");
    const auto spec = tile(format);
    if (bool(spec.colors) != bool(paletteHeader)) throw std::runtime_error("Incorrect TPL palette type");
    std::vector<Color> palette;
    if (spec.colors) {
        if (paletteHeader < entryOffset + entry.size()) throw std::runtime_error("Invalid TPL palette offset");
        palette = readPalette(image, paletteHeader, spec.colors);
    }
    if (start > image.size()) throw std::runtime_error("Invalid TPL image offset");
    return decode(format, width, height, image.subspan(start), palette);
}

Texture decodeTiled(unsigned format, int width, int height, View data) {
    return decode(format, width, height, data, {});
}

}  // namespace native
