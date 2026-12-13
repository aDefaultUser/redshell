#include "archive.hpp"

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <string_view>

namespace native {
namespace {

using View = std::span<const std::uint8_t>;
constexpr std::uint32_t yaz0 = 0x59617a30;
constexpr std::uint32_t u8 = 0x55aa382d;
constexpr std::size_t maxArchiveSize = 256U << 20;

std::uint32_t word(View data, std::size_t pos) {
    if (pos > data.size() || data.size() - pos < 4) throw std::runtime_error("Truncated archive header");
    return (std::uint32_t(data[pos]) << 24) | (std::uint32_t(data[pos + 1]) << 16) |
           (std::uint32_t(data[pos + 2]) << 8) | data[pos + 3];
}

bool compressed(View data) { return data.size() >= 4 && word(data, 0) == yaz0; }

Archive readArchive(View data) {
    if (word(data, 0) != u8) throw std::runtime_error("Expected a U8 archive");
    const std::size_t base = word(data, 4);
    std::size_t metaSize = word(data, 8);
    const std::size_t payload = word(data, 12);
    constexpr std::size_t nodeSize = 12;
    if (base < 0x20 || base > payload || payload > data.size() || metaSize > payload)
        throw std::runtime_error("Invalid U8 archive layout");
    // Some track packers store the absolute end of the table instead of its length.
    if (metaSize > payload - base && metaSize >= base) metaSize -= base;
    if (metaSize > payload - base || metaSize < nodeSize) throw std::runtime_error("Invalid U8 table size");

    const auto count = word(data, base + 8);
    if (data[base] != 1 || !count || count > metaSize / nodeSize) throw std::runtime_error("Invalid U8 root");
    const auto names = data.subspan(base, metaSize).subspan(nodeSize * count);
    struct Directory {
        std::size_t end;
        std::size_t prefixSize;
    };
    std::vector<Directory> dirs{{count, 0}};
    std::string prefix;
    Archive files;
    std::size_t remaining = maxArchiveSize;
    for (std::size_t i = 1; i < count; ++i) {
        while (dirs.back().end == i) {
            prefix.resize(dirs.back().prefixSize);
            dirs.pop_back();
        }
        const auto pos = base + i * nodeSize;
        const auto type = data[pos];
        const std::size_t nameOffset = word(data, pos) & 0xffffff;
        const std::size_t offset = word(data, pos + 4);
        const std::size_t size = word(data, pos + 8);
        if (nameOffset >= names.size()) throw std::runtime_error("Invalid U8 name offset");
        const auto text = names.subspan(nameOffset);
        const auto end = std::find(text.begin(), text.end(), 0);
        if (end == text.end() || end == text.begin()) throw std::runtime_error("Invalid U8 filename");
        const std::string_view name(reinterpret_cast<const char*>(text.data()), end - text.begin());
        if (name == ".." || name.find_first_of("/\\") != name.npos || prefix.size() + name.size() > 4096)
            throw std::runtime_error("Invalid U8 path component");

        if (type == 1) {
            // A directory's size field is the index just past its last descendant.
            // Certain custom tracks use the root's end as a sentinel for the final child.
            const auto limit = size == count ? dirs.back().end : size;
            if (limit <= i || limit > dirs.back().end) throw std::runtime_error("Invalid U8 directory range");
            dirs.push_back({limit, prefix.size()});
            if (name != ".") prefix.append(name).push_back('/');
        } else {
            if (type != 0 || name == "." || offset < payload || offset > data.size() || size > data.size() - offset)
                throw std::runtime_error("Invalid U8 file entry");
            const auto bytes = data.subspan(offset, size);
            if (size > remaining) throw std::runtime_error("U8 archive contents exceed size limit");
            remaining -= size;
            if (!files.try_emplace(prefix + std::string(name), bytes.begin(), bytes.end()).second)
                throw std::runtime_error("Duplicate U8 filename");
        }
    }
    return files;
}

}  // namespace

Bytes readFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size < 0) throw std::runtime_error("Cannot open " + path.string());
    Bytes bytes(static_cast<std::size_t>(size));
    if (!file.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("Cannot read " + path.string());
    return bytes;
}

Bytes decompress(View data) {
    if (!compressed(data)) return {data.begin(), data.end()};
    const std::size_t size = word(data, 4);
    if (data.size() < 16 || size > maxArchiveSize) throw std::runtime_error("Invalid Yaz0 size");
    std::size_t src = 16;
    auto next = [&]() {
        if (src == data.size()) throw std::runtime_error("Truncated Yaz0 stream");
        return data[src++];
    };
    Bytes out;
    out.reserve(size);
    while (out.size() < size) {
        const auto flags = next();
        for (unsigned bit = 128; bit && out.size() < size; bit >>= 1) {
            if (flags & bit) {
                out.push_back(next());
                continue;
            }
            const auto first = next();
            const std::size_t distance = ((first & 15) << 8 | next()) + 1;
            const std::size_t length = first < 16 ? 18 + next() : 2 + (first >> 4);
            if (distance > out.size() || length > size - out.size()) throw std::runtime_error("Invalid Yaz0 match");
            // Matches can overlap the output being produced.
            for (std::size_t i = 0; i < length; ++i) out.push_back(out[out.size() - distance]);
        }
    }
    return out;
}

Archive unpack(View data) { return compressed(data) ? readArchive(decompress(data)) : readArchive(data); }

Archive loadArchive(const std::filesystem::path& path) {
    try {
        return unpack(readFile(path));
    } catch (const std::runtime_error& error) {
        throw std::runtime_error(path.string() + ": " + error.what());
    }
}

}  // namespace native
