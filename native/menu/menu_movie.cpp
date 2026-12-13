#include "menu_movie.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <fstream>
#include <span>
#include <stdexcept>

namespace native::menu {
namespace {
using Byte = std::uint8_t;
using Bytes = std::span<const Byte>;
using Block = std::array<float, 64>;
using Row = std::array<float, 8>;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

Bytes slice(Bytes in, std::size_t offset, std::size_t length) {
    require(offset <= in.size() && length <= in.size() - offset, "Truncated menu movie");
    return in.subspan(offset, length);
}

unsigned word(Bytes in, std::size_t offset) {
    auto s = slice(in, offset, 4);
    return (unsigned(s[0]) << 24) | (s[1] << 16) | (s[2] << 8) | s[3];
}

unsigned half(Bytes in, std::size_t offset) {
    auto s = slice(in, offset, 2);
    return (s[0] << 8) | s[1];
}

// THP stores a continuous bitstream without the usual JPEG zero after a 0xff byte.
class Bits {
    Bytes data;
    unsigned count{};
    std::uint32_t buffer{};

public:
    explicit Bits(Bytes input) : data(input) {}
    unsigned peek(unsigned n) {
        while (count < n) {
            require(!data.empty(), "Truncated movie scan");
            buffer = buffer << 8 | data.front();
            data = data.subspan(1);
            count += 8;
        }
        return buffer >> (count - n) & ((1u << n) - 1);
    }
    void skip(unsigned n) { count -= n; }
    unsigned read(unsigned n) {
        const unsigned value = peek(n);
        skip(n);
        return value;
    }
    int coefficient(unsigned n) {
        if (!n) return 0;
        require(n <= 11, "Invalid movie coefficient size");
        const int value = static_cast<int>(read(n));
        return value < (1 << (n - 1)) ? value + 1 - (1 << n) : value;
    }
};

struct Huffman {
    struct Code {
        Byte length{}, value{};
    };
    static constexpr unsigned prefix = 9;
    std::array<Code, 1 << prefix> fast{};
    std::array<unsigned, 17> limit{}, begin{}, index{};
    Bytes symbols;

    void load(Bytes segment) {
        const auto counts = slice(segment, 1, 16);
        symbols = segment.subspan(17);
        require(!symbols.empty() && symbols.size() <= 256, "Invalid movie Huffman table");
        unsigned code = 0, start = 0;
        for (unsigned n = 1; n <= 16; ++n) {
            const unsigned count = counts[n - 1];
            code *= 2;
            require(start + count <= symbols.size() && code + count <= (1u << n), "Invalid movie Huffman code lengths");
            limit[n] = code + count;
            begin[n] = code;
            index[n] = start;
            if (n <= prefix) {
                const unsigned repeat = 1u << (prefix - n);
                for (unsigned j = 0; j < count; ++j) {
                    const Code entry{static_cast<Byte>(n), symbols[start + j]};
                    std::fill_n(fast.begin() + (code + j) * repeat, repeat, entry);
                }
            }
            code += count;
            start += count;
        }
        require(start == symbols.size(), "Incorrect movie Huffman symbol count");
    }

    unsigned read(Bits& bits) const {
        unsigned code = bits.peek(prefix);
        const Code shortCode = fast[code];
        if (shortCode.length) {
            bits.skip(shortCode.length);
            return shortCode.value;
        }
        bits.skip(prefix);
        for (unsigned n = prefix + 1; n <= 16; ++n) {
            code = code * 2 + bits.read(1);
            if (code >= begin[n] && code < limit[n]) return symbols[index[n] + code - begin[n]];
        }
        throw std::runtime_error("Invalid movie Huffman code");
    }
};

constexpr unsigned zigzag[] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                               41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                               30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

Block quantization(Bytes table) {
    // Fold the Arai-Agui-Nakajima scale factors into both axes before dequantization.
    constexpr double scale[] = {1.0, 1.3870398998260498, 1.3065630197525024, 1.1758755445480347,
                                1.0, 0.78569495677948,   0.5411961078643799, 0.27589938044548035};
    Block q;
    for (unsigned i = 0; i < 64; ++i) {
        const unsigned k = zigzag[i];
        q[k] = static_cast<float>((table[i] * scale[k / 8]) * scale[k % 8]);
    }
    return q;
}

constexpr float root2 = 1.4142135381698608f;
constexpr float twiceCos = 1.8477590084075928f;
constexpr float lowRotation = 1.0823922157287598f;
constexpr float highRotation = 2.613126039505005f;

Row combine(float e0, float e1, float e2, float e3, float o0, float o1, float o2, float o3) {
    return {e0 + o0, e1 + o1, e2 + o2, e3 - o3, e3 + o3, e2 - o2, e1 - o1, e0 - o0};
}

// The separate multiply-adds are rounded only after the addition. Changing their
// order can move an output sample across an integer boundary.
Row inverse(float sum04, float diff04, float sum26, float diff26, float sum17, float diff17, float sum35,
            float diff35) {
    const float even = std::fma(diff26, root2, -sum26);
    const float rotate = (diff17 - diff35) * twiceCos;
    const float o0 = sum17 + sum35;
    const float o1 = std::fma(diff35, highRotation, rotate) - o0;
    const float o2 = std::fma(sum17 - sum35, root2, -o1);
    const float o3 = std::fma(diff17, lowRotation, -rotate) + o2;
    return combine(sum04 + sum26, diff04 + even, diff04 - even, sum04 - sum26, o0, o1, o2, o3);
}

Row horizontal(const float* x, const float* q) {
    const float a = x[0] * q[0], b = x[1] * q[1];
    const float c = x[2] * q[2], d = x[3] * q[3];
    if (x[4] == 0 && x[5] == 0 && x[6] == 0 && x[7] == 0) {
        // The sparse row shortcuts have their own rounding and middle-pair order.
        if (c == 0 && d == 0) {
            if (b == 0) return {a, a, a, a, a, a, a, a};
            const float o1 = std::fma(b, twiceCos, -b);
            const float o2 = std::fma(b, root2, -o1);
            const float o3 = std::fma(b, twiceCos - lowRotation, -o2);
            return combine(a, a, a, a, b, o1, o2, o3);
        }
        const float o0 = b + d, rotate = (b - d) * twiceCos;
        const float o1 = std::fma(d, highRotation, rotate) - o0;
        const float o2 = std::fma(b - d, root2, -o1);
        const float o3 = std::fma(b, lowRotation, -rotate) + o2;
        return combine(a + c, std::fma(c, root2, a - c), std::fma(-c, root2, a + c), a - c, o0, o1, o2, o3);
    }
    return inverse(std::fma(x[4], q[4], a), std::fma(-x[4], q[4], a), std::fma(x[6], q[6], c), std::fma(-x[6], q[6], c),
                   std::fma(x[7], q[7], b), std::fma(-x[7], q[7], b), std::fma(x[5], q[5], d),
                   std::fma(-x[5], q[5], d));
}

void pixels(const Block& coefficients, const Block& q, Byte* out, unsigned stride) {
    std::array<Row, 8> x;
    for (unsigned r = 0; r < 8; ++r) x[r] = horizontal(coefficients.data() + r * 8, q.data() + r * 8);
    for (unsigned i = 0; i < 8; ++i) {
        const auto col =
            inverse((x[0][i] + x[4][i]) + 1024.f, (x[0][i] - x[4][i]) + 1024.f, x[2][i] + x[6][i], x[2][i] - x[6][i],
                    x[1][i] + x[7][i], x[1][i] - x[7][i], x[3][i] + x[5][i], x[3][i] - x[5][i]);
        for (unsigned j = 0; j < 8; ++j) out[j * stride + i] = Byte(std::clamp(col[j] * .125f, 0.f, 255.f));
    }
}

struct Decoder {
    unsigned width, height;
    unsigned chromaTable{};
    explicit Decoder(const MoviePlanes& output) : width(output.width), height(output.height) {}
    Block quant[2];
    Huffman dc[2], ac[2];
    int last[3]{};

    void loadHuffman(Bytes tables) {
        while (!tables.empty()) {
            require(tables.size() >= 17 && (tables[0] & ~0x11) == 0, "Invalid movie code table");
            auto& table = (tables[0] & 0x10 ? ac : dc)[tables[0] & 1];
            require(table.symbols.empty(), "Duplicate movie code table");
            unsigned size = 17;
            for (auto count : tables.subspan(1, 16)) size += count;
            table.load(slice(tables, 0, size));
            tables = tables.subspan(size);
        }
    }

    Bytes header(Bytes frame) {
        require(half(frame, 0) == 0xffd8, "Expected movie picture");
        bool haveLayout = false;
        std::array<bool, 2> haveQuant{};
        frame = frame.subspan(2);
        while (true) {
            const unsigned kind = half(frame, 0), length = half(frame, 2);
            require(length >= 2, "Invalid movie marker length");
            const auto s = slice(frame, 4, length - 2);
            frame = frame.subspan(length + 2);
            if (kind == 0xffdb) {
                require(s.size() == 65 && s[0] < 2, "Invalid movie quantizer");
                require(!haveQuant[s[0]], "Duplicate movie quantizer");
                quant[s[0]] = quantization(s.subspan(1));
                haveQuant[s[0]] = true;
            } else if (kind == 0xffc4) {
                loadHuffman(s);
            } else if (kind == 0xffc0) {
                require(!haveLayout, "Duplicate movie picture format");
                require(s.size() == 15 && s[0] == 8 && half(s, 1) == height && half(s, 3) == width && s[5] == 3 &&
                            s[6] == 1 && s[7] == 0x22 && s[8] == 0 && s[9] == 2 && s[10] == 0x11 && s[11] < 2 &&
                            s[12] == 3 && s[13] == 0x11 && s[14] == s[11],
                        "Unsupported menu movie picture format");
                chromaTable = s[11];
                haveLayout = true;
            } else if (kind == 0xffda) {
                require(haveLayout && haveQuant[0] && haveQuant[chromaTable], "Incomplete movie picture format");
                for (unsigned i = 0; i < 2; ++i)
                    require(!dc[i].symbols.empty() && !ac[i].symbols.empty(), "Missing movie code table");
                require(s.size() == 10 && s[0] == 3 && s[1] == 1 && s[2] == 0 && s[3] == 2 && s[4] == 0x11 &&
                            s[5] == 3 && s[6] == 0x11 && s[7] == 0 && s[8] == 63 && s[9] == 0,
                        "Unsupported movie scan");
                return frame;
            } else {
                throw std::runtime_error("Unsupported menu movie marker");
            }
        }
    }

    void block(Bits& bits, unsigned component, Byte* out, unsigned stride) {
        const unsigned table = component == 0 ? 0 : 1;
        Block data{};
        last[component] += bits.coefficient(dc[table].read(bits));
        data[0] = static_cast<float>(last[component]);
        unsigned position = 1;
        while (position < 64) {
            const unsigned pair = ac[table].read(bits);
            if (pair == 0) break;
            if (pair == 0xf0) {
                position += 16;
                require(position <= 64, "Invalid movie zero run");
                continue;
            }
            position += pair >> 4;
            require(position < 64 && (pair & 15) != 0, "Invalid movie AC run");
            data[zigzag[position++]] = static_cast<float>(bits.coefficient(pair & 15));
        }
        pixels(data, quant[table ? chromaTable : 0], out, stride);
    }

    void decode(Bytes frame, MoviePlanes& out) {
        while (!frame.empty() && frame.back() == 0) frame = frame.first(frame.size() - 1);
        require(frame.size() >= 2 && half(frame, frame.size() - 2) == 0xffd9, "Missing movie picture terminator");
        Bits bits(header(frame));
        out.y.resize(width * height);
        out.u.resize(width * height / 4);
        out.v.resize(width * height / 4);
        for (unsigned y = 0; y < height; y += 16) {
            for (unsigned x = 0; x < width; x += 16) {
                auto* dst = out.y.data() + y * width + x;
                block(bits, 0, dst, width);
                block(bits, 0, dst + 8, width);
                block(bits, 0, dst + 8 * width, width);
                block(bits, 0, dst + 8 * width + 8, width);
                const auto offset = y * width / 4 + x / 2;
                block(bits, 1, out.u.data() + offset, width / 2);
                block(bits, 2, out.v.data() + offset, width / 2);
            }
        }
    }
};

void decodeSound(Bytes packet, std::vector<std::int16_t>& stereo) {
    const auto channelSize = word(packet, 0);
    const auto count = word(packet, 4);
    require(count <= 4096 && channelSize >= ((count + 13) / 14) * 8, "Invalid movie sound packet");
    const auto streams = slice(packet, 80, 2ull * channelSize);
    stereo.resize(2 * count);
    auto signedHalf = [&](unsigned offset) { return static_cast<std::int16_t>(half(packet, offset)); };
    for (unsigned channel = 0; channel < 2; ++channel) {
        std::int64_t last = signedHalf(72 + channel * 4);
        std::int64_t previous = signedHalf(74 + channel * 4);
        const auto data = streams.subspan(channel * channelSize, channelSize);
        for (unsigned start = 0; start < count; start += 14) {
            const auto group = data.subspan((start / 14) * 8, 8);
            const unsigned coefficients = 8 + 32 * channel + ((group[0] >> 4) & 7) * 4;
            const int a = signedHalf(coefficients), b = signedHalf(coefficients + 2);
            const int step = 1 << (group[0] & 15);
            for (unsigned i = 0; i < std::min(14u, count - start); ++i) {
                const unsigned packed = group[1 + i / 2];
                const int nibble = i & 1 ? packed & 15 : packed >> 4;
                const int delta = (nibble >= 8 ? nibble - 16 : nibble) * step;
                const auto sample =
                    std::clamp<std::int64_t>(delta + ((a * last + b * previous + 1024) >> 11), -32768, 32767);
                stereo[2 * (start + i) + channel] = static_cast<std::int16_t>(sample);
                previous = last;
                last = sample;
            }
        }
    }
}
}  // namespace

MenuMovie::MenuMovie(const std::filesystem::path& thp) {
    std::ifstream input(thp, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    require(size >= 80 && size <= 256 * 1024 * 1024, "Missing or invalid menu movie");
    file.resize(static_cast<std::size_t>(size));
    input.seekg(0);
    require(bool(input.read(reinterpret_cast<char*>(file.data()), size)), "Cannot read menu movie");
    fps = std::bit_cast<float>(word(file, 16));
    require(word(file, 0) == 0x54485000 && word(file, 4) == 0x11000 && (fps == 59.94f || fps == 50.f),
            "Unsupported menu movie header");
    const auto info = slice(file, word(file, 32), 32);
    const auto components = word(info, 0);
    planes.width = word(info, 20);
    planes.height = word(info, 24);
    require((components == 1 || components == 2) && info[4] == 0 && word(info, 28) == 0 && planes.width &&
                planes.height && planes.width <= 1024 && planes.height <= 1024 && planes.width % 16 == 0 &&
                planes.height % 16 == 0,
            "Unsupported menu movie components");
    if (components == 2) {
        const auto sound = slice(file, word(file, 32) + 32, 16);
        rate = word(sound, 4);
        require(info[5] == 1 && word(sound, 0) == 2 && rate == 32000 && word(sound, 12) == 1,
                "Unsupported movie sound format");
    }
    std::size_t offset = word(file, 40), length = word(file, 24);
    const auto count = word(file, 20);
    require(count && count <= 10000 && offset >= word(file, 32) + (rate ? 48 : 32), "Invalid menu movie frame count");
    frames.reserve(count);
    const unsigned header = 8 + 4 * components;
    for (unsigned i = 0; i < count; ++i) {
        const auto chunk = slice(file, offset, length);
        const auto picture = word(chunk, 8);
        const auto sound = rate ? word(chunk, 12) : 0;
        require(header + std::size_t(picture) + sound <= chunk.size() && picture > 0, "Invalid menu movie frame size");
        frames.push_back({offset + header, picture, sound});
        offset += length;
        length = word(chunk, 0);
    }
}

const MoviePlanes& MenuMovie::frame(unsigned index) {
    if (!ready || planes.index != index) {
        const auto& record = frames.at(index);
        ready = false;
        Decoder{planes}.decode(slice(file, record.start, record.picture), planes);
        if (record.sound)
            decodeSound(slice(file, record.start + record.picture, record.sound), planes.stereo);
        else
            planes.stereo.clear();
        planes.index = index;
        ready = true;
    }
    return planes;
}

TopMovie::TopMovie(const std::filesystem::path& thp) : movie(thp) {
    require(movie.width() == width && movie.height() == height && movie.frameRate() == 59.94f && !movie.sampleRate(),
            "Expected the top menu movie");
}

const MoviePlanes& TopMovie::at(unsigned menuTick, unsigned movieStart) {
    require(movie.frameCount() != 0, "No menu movie loaded");
    return movie.frame((std::max(movieStart, menuTick) - movieStart) % movie.frameCount());
}

ButtonMovie::ButtonMovie(MoviePage target, const std::filesystem::path& filesDir, const std::filesystem::path& modDir,
                         unsigned cup)
    : page(target), retro(!modDir.empty()) {
    const auto button = filesDir / "thp/button";
    const auto course = filesDir / "thp/course";
    auto open = [&](const std::filesystem::path& path, unsigned width, unsigned height) {
        movie.emplace(path);
        require(movie->width() == width && movie->height() == height && movie->frameRate() == 59.94f,
                "Unexpected button movie format");
    };
    switch (page) {
        case MoviePage::single:
            open(button / "single_top.thp", 512, 512);
            break;
        case MoviePage::engineClass:
            open(retro ? modDir / "UI/class.thp" : button / "class_top.thp", 496, 384);
            break;
        case MoviePage::transmission:
            if (retro) open(modDir / "UI/transmissionType.thp", 352, 256);
            break;
        case MoviePage::drift:
            open(button / "drift_select.thp", 352, 256);
            break;
        case MoviePage::cup:
            open(course / "cup_select.thp", 672, 736);
            break;
        case MoviePage::course: {
            if (retro) break;
            static constexpr std::array names{"kinoko.thp", "flower.thp", "star.thp",   "special.thp",
                                              "koura.thp",  "banana.thp", "konoha.thp", "thunder.thp"};
            open(course / names.at(cup), 400, 576);
            break;
        }
        // Retro Rewind keeps the disc's movies for these two pages.
        case MoviePage::versus:
            open(button / "indiv_team.thp", 496, 224);
            break;
        case MoviePage::battle:
            open(filesDir / "thp/battle/battle_select.thp", 496, 240);
            break;
    }
}

unsigned ButtonMovie::firstTick(MoviePage page, bool enteringBackward, bool fromSettings, bool retro) {
    // Switching directly between two movie pages adds a checker draw.
    switch (page) {
        case MoviePage::single:
            if (fromSettings) return 2;
            return enteringBackward ? 3 : 1;
        case MoviePage::engineClass:
            return enteringBackward ? 2 : 3;
        case MoviePage::transmission:
            return enteringBackward ? 3 : 2;
        case MoviePage::drift:
            return enteringBackward || retro ? 3 : 2;
        case MoviePage::cup:
            return enteringBackward && retro ? 2 : 3;
        case MoviePage::course:
            return 3;
        case MoviePage::versus:
        case MoviePage::battle:
            return enteringBackward ? 2 : 3;
    }
    throw std::invalid_argument("Unknown movie page");
}

std::optional<unsigned> ButtonMovie::frameIndex(unsigned tick, bool enteringBackward, bool fromSettings) const {
    const auto start = startTick(enteringBackward, fromSettings);
    if (tick < start || !frameCount()) return std::nullopt;
    return (tick - start) % frameCount();
}

const MoviePlanes* ButtonMovie::at(unsigned tick, bool enteringBackward, bool fromSettings) {
    const auto index = frameIndex(tick, enteringBackward, fromSettings);
    return index ? &movie->frame(*index) : nullptr;
}

}  // namespace native::menu
