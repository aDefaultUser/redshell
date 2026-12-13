#include "course_model.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "menu_resources.hpp"

namespace native::course {
namespace {

using Offset = std::size_t;
using View = std::span<const std::uint8_t>;
using Name = std::string_view;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string("Course model: ") + message);
}

struct Entry {
    Name name;
    Offset offset;
};
using Table = std::vector<Entry>;

Offset find(const Table& table, Name key) {
    for (const auto& entry : table)
        if (entry.name == key) return entry.offset;
    throw std::runtime_error("Course model: missing " + std::string(key));
}

struct Reader {
    View data;
    View slice(Offset p, Offset n) const {
        require(p <= data.size() && n <= data.size() - p, "truncated resource");
        return data.subspan(p, n);
    }
    unsigned byte(Offset p) const { return slice(p, 1)[0]; }
    unsigned half(Offset p) const { return byte(p) << 8 | byte(p + 1); }
    std::uint32_t word(Offset p) const { return half(p) << 16 | half(p + 2); }
    float real(Offset p) const {
        const auto value = std::bit_cast<float>(word(p));
        require(std::isfinite(value), "non-finite value");
        return value;
    }
    template <Offset N>
    std::array<float, N> vector(Offset p) const {
        std::array<float, N> values;
        for (Offset i = 0; i < N; ++i) values[i] = real(p + 4 * i);
        return values;
    }
    std::array<std::uint8_t, 4> color(Offset p) const {
        auto c = slice(p, 4);
        return {c[0], c[1], c[2], c[3]};
    }
    Name name(Offset p) const {
        require(p >= 4, "invalid name");
        const auto size = word(p - 4);
        require(size && size <= 1024 && byte(p + size) == 0, "invalid name");
        return {reinterpret_cast<const char*>(slice(p, size).data()), size};
    }
    Table table(Offset p) const {
        const auto count = word(p + 4);
        require(count <= 65535 && word(p) == 24 + 16 * count, "invalid dictionary");
        slice(p, word(p));
        Table entries;
        for (unsigned i = 0; i < count; ++i) {
            const auto e = p + 32 + 16 * i;
            entries.push_back({name(p + word(e)), p + word(e + 4)});
        }
        return entries;
    }
};

struct MeshData : Reader {
    Offset base;
    std::array<Table, 11> groups;
    MeshData(Reader file, Offset model) : Reader(file), base(model) {
        require(word(base) == 0x4d444c30 && word(base + 8) == 11, "expected MDL0 version 11");
        slice(base, word(base + 4));
        for (unsigned i = 0; i < groups.size(); ++i) {
            const auto offset = word(base + 16 + 4 * i);
            if (offset) groups[i] = table(base + offset);
        }
    }
    Offset record(unsigned group, unsigned index, unsigned minimum) const {
        const auto p = groups.at(group).at(index).offset;
        const auto size = word(p);
        require(size >= minimum && p >= base && p - base + size <= word(base + 4), "invalid model section");
        return p;
    }
};

std::array<float, 2> sincosDegrees(float degrees);

using Transform = std::array<float, 12>;
Transform compose(const Transform& a, const Transform& b) {
    Transform out{};
    for (unsigned r = 0; r < 12; r += 4) {
        for (unsigned c = 0; c < 4; ++c)
            out[r + c] = std::fma(a[r + 2], b[c + 8], std::fma(a[r + 1], b[c + 4], a[r] * b[c]));
        out[r + 3] += a[r + 3];
    }
    return out;
}

// Broadway's reciprocal estimate, followed by the Newton step g3d computes with
// paired singles before key interpolation. The table values were measured on
// hardware and published by the Dolphin project in Source/Core/Common/FloatUtils.cpp,
// and only that numerical data is used here.
float reciprocal(float x) {
    require(x >= 0x1p-126f && x < 0x1p126f, "invalid key span");
    static constexpr std::array<std::array<std::uint32_t, 2>, 32> segments{{
        {0x7ff800, 0x3e1}, {0x783800, 0x3a7}, {0x70ea00, 0x371}, {0x6a0800, 0x340}, {0x638800, 0x313},
        {0x5d6200, 0x2ea}, {0x579000, 0x2c4}, {0x520800, 0x2a0}, {0x4cc800, 0x27f}, {0x47ca00, 0x261},
        {0x430800, 0x245}, {0x3e8000, 0x22a}, {0x3a2c00, 0x212}, {0x360800, 0x1fb}, {0x321400, 0x1e5},
        {0x2e4a00, 0x1d1}, {0x2aa800, 0x1be}, {0x272c00, 0x1ac}, {0x23d600, 0x19b}, {0x209e00, 0x18b},
        {0x1d8800, 0x17c}, {0x1a9000, 0x16e}, {0x17ae00, 0x15b}, {0x14f800, 0x15b}, {0x124400, 0x143},
        {0x0fbe00, 0x143}, {0x0d3800, 0x12d}, {0x0ade00, 0x12d}, {0x088400, 0x11a}, {0x065000, 0x11a},
        {0x041c00, 0x108}, {0x020c00, 0x106},
    }};
    const auto bits = std::bit_cast<std::uint64_t>(double(x));
    const auto mantissa = bits & ((std::uint64_t(1) << 52) - 1);
    const auto [base, step] = segments[mantissa >> 47];
    const std::uint64_t fraction = base - (step * ((mantissa >> 37) & 0x3ff) + 1) / 2;
    const std::uint64_t exponent = 2045 - (bits >> 52);
    const float estimate = float(std::bit_cast<double>(exponent << 52 | fraction << 29));
    const float square = estimate * estimate;
    return float(std::fma(-double(x), double(square), double(estimate + estimate)));
}

// Node flags replace the stored scale, rotation or translation. A joint
// animation result ignores them.
void localTransform(Bone& b, unsigned flags) {
    const auto scale = flags & 8 ? std::array<float, 3>{1, 1, 1} : b.scale;
    const auto rotationDegrees = flags & 4 ? std::array<float, 3>{} : b.rotation;
    const auto translation = flags & 2 ? std::array<float, 3>{} : b.translation;
    const auto [sx, cx] = sincosDegrees(rotationDegrees[0]);
    const auto [sy, cy] = sincosDegrees(rotationDegrees[1]);
    const auto [sz, cz] = sincosDegrees(rotationDegrees[2]);
    const std::array<float, 9> rotation{cy * cz,
                                        std::fma(cz * sx, sy, -sz * cx),
                                        std::fma(cz * cx, sy, sz * sx),
                                        cy * sz,
                                        std::fma(sz * sx, sy, cz * cx),
                                        std::fma(sz * cx, sy, -cz * sx),
                                        -sy,
                                        cy * sx,
                                        cy * cx};
    for (unsigned i = 0; i < 3; ++i) {
        require(scale[i] != 0, "collapsed course root");
        b.bind[4 * i + 3] = translation[i];
        b.inverse[4 * i + 3] = 0;
        for (unsigned j = 0; j < 3; ++j) {
            b.bind[4 * i + j] = rotation[3 * i + j] * scale[j];
            b.inverse[4 * i + j] = rotation[3 * j + i] / scale[i];
            b.inverse[4 * i + 3] -= b.inverse[4 * i + j] * translation[j];
        }
    }
}

// The scene builds every node from its local pose. Parents precede children.
void pose(std::vector<Bone>& bones, const std::vector<bool>& animated = {}) {
    for (unsigned i = 0; i < bones.size(); ++i) {
        auto& b = bones[i];
        localTransform(b, i < animated.size() && animated[i] ? 0 : b.flags);
        if (b.parent < 0) continue;
        const auto& parent = bones.at(b.parent);
        b.bind = compose(parent.bind, b.bind);
        b.inverse = compose(b.inverse, parent.inverse);
    }
}

void skeleton(const MeshData& src, Model& result) {
    const auto matrices = src.word(src.base + 0x68);
    require(matrices > 0 && matrices <= 65535 && !src.groups[1].empty(), "bad matrix table");
    // Some custom minimaps supply only a root matrix. Their two extrema
    // appear as locator bones with a shared matrix identifier.
    const auto stored = src.word(src.base + 0x8c);
    require(stored > 0 && stored <= 65535 && 0x90 + stored * 4 <= src.word(src.base + 4), "bad matrix count");
    auto tree = find(src.groups[0], "NodeTree");
    for (unsigned i = 0; i < src.groups[1].size(); ++i, tree += 5) {
        const auto p = src.record(1, i, 208);
        Bone b;
        b.name = src.groups[1][i].name;
        b.matrix = src.word(p + 16);
        b.flags = src.word(p + 20);
        require(b.matrix < stored && (stored < src.groups[1].size() ||
                                      (src.word(p + 12) == i && src.word(src.base + 0x90 + 4 * b.matrix) == i)),
                "bad bone matrix");
        require(src.byte(tree) == 2 && src.half(tree + 1) == i, "bad node tree");
        // The scene composes each node with the matrix slot its NodeTree entry
        // names, as last written this frame. Slot 0 starts as the model matrix,
        // so one Retro road whose stored parent follows its child gets the root.
        const auto parentMatrix = src.half(tree + 3);
        for (unsigned j = i; j-- > 0;)
            if (result.bones[j].matrix == parentMatrix) {
                b.parent = int(j);
                break;
            }
        require(b.parent >= 0 || parentMatrix == 0, "invalid parent");
        b.scale = src.vector<3>(p + 32);
        b.rotation = src.vector<3>(p + 44);
        b.translation = src.vector<3>(p + 56);
        // Exported bind tables can omit parent scales or hold non-finite
        // inverses, so the matrices come from the local pose. The minimap
        // reads its corner locators from the stored translation.
        result.bones.push_back(std::move(b));
    }
    require(!result.bones.empty() && src.byte(tree) == 1, "incomplete node tree");
    pose(result.bones);
}

// BRRES dictionaries are Patricia trees. When a custom archive contains
// duplicate texture names, resolve the node selected by the dictionary.
Offset textureLookup(Reader file, Offset dictionary, const Table& entries, Name key) {
    const auto start = dictionary + 8;
    auto node = start;
    auto index = file.half(node + 4);
    auto test = file.half(node);
    while (index && index <= entries.size()) {
        node = start + 16 * index;
        const auto bit = file.half(node);
        if (bit >= test) {
            const auto& entry = entries[index - 1];
            require(entry.name == key, "unresolved duplicate texture");
            return entry.offset;
        }
        test = bit;
        const bool set = (bit >> 3) < key.size() && (std::uint8_t(key[bit >> 3]) & (1u << (bit & 7)));
        index = file.half(node + (set ? 6 : 4));
    }
    throw std::runtime_error("Course model: invalid texture dictionary");
}

void readTextures(Reader file, const Table& groups, Model& result) {
    const auto textures =
        std::find_if(groups.begin(), groups.end(), [](const Entry& e) { return e.name == "Textures(NW4R)"; });
    if (textures == groups.end()) return;
    const auto entries = file.table(textures->offset);
    std::map<Name, Offset> selected;
    for (const auto& [name, p] : entries) {
        auto [it, inserted] = selected.emplace(name, p);
        if (!inserted) it->second = textureLookup(file, textures->offset, entries, name);
    }
    for (const auto& [name, p] : selected) {
        const auto version = file.word(p + 8);
        require(file.word(p) == 0x54455830 && (version == 1 || version == 3), "unsupported TEX0 version");
        const Reader texture{file.slice(p, file.word(p + 4))};
        Offset start = texture.word(16);
        const auto format = texture.word(32), count = texture.word(36);
        unsigned width = texture.half(28), height = texture.half(30);
        require(start >= 48 && width && height && width <= 1024 && height <= 1024 && count &&
                    count <= unsigned(std::bit_width(std::max(width, height))),
                "bad texture dimensions");
        require(format <= 6 || format == 14, "unsupported texture format");
        const unsigned tileWidth = format <= 2 || format == 14 ? 8 : 4;
        const unsigned tileHeight = format == 0 || format == 14 ? 8 : 4;
        const unsigned tileBytes = format == 6 ? 64 : 32;
        result.lod.emplace(name, texture.vector<2>(40));
        auto& levels = result.textures[std::string(name)];
        for (unsigned i = 0; i < count; ++i) {
            const auto size =
                tileBytes * ((width + tileWidth - 1) / tileWidth) * ((height + tileHeight - 1) / tileHeight);
            levels.push_back(decodeTiled(format, int(width), int(height), texture.slice(start, size)));
            start += size;
            width = std::max(1u, width / 2);
            height = std::max(1u, height / 2);
        }
    }
}

// Two packed words hold red/alpha and blue/green, respectively.
std::array<int, 4> tint(Reader src, Offset p, unsigned index, bool constant) {
    require(src.half(p) == 0x61e0 + 2 * index && src.half(p + 5) == 0x61e1 + 2 * index, "bad material color");
    const auto ra = src.word(p + 1), bg = src.word(p + 6);
    auto component = [constant](unsigned n) { return constant ? int(n & 255) : int((n & 2047) ^ 1024) - 1024; };
    return {component(ra), component(bg >> 12), component(bg), component(ra >> 12)};
}

void materials(const MeshData& src, Model& result) {
    for (unsigned i = 0; i < src.groups[8].size(); ++i) {
        const auto p = src.record(8, i, 0x418);
        const Reader mat{src.slice(p, src.word(p))};
        Material m;
        m.name = src.groups[8][i].name;
        m.cull = mat.word(24);
        m.lightSet = std::int8_t(mat.byte(29));
        m.fogSet = std::int8_t(mat.byte(30));
        m.materialData.assign(mat.data.begin(), mat.data.end());
        const auto shader = src.record(9, i, 0x20);
        require(std::int64_t(p) + std::int32_t(mat.word(40)) == std::int64_t(shader), "shader offset");
        const auto shaderBytes = src.slice(shader, src.word(shader));
        m.shaderData.assign(shaderBytes.begin(), shaderBytes.end());
        m.channelCount = mat.byte(21);
        m.stageCount = mat.byte(22);
        const auto count = mat.word(44);
        require(mat.word(12) == i && m.cull <= 3 && m.channelCount <= 2 && count == mat.byte(20) && count <= 8,
                "bad material");
        for (unsigned j = 0; j < m.channelCount; ++j) {
            const auto c = 0x3f0 + 20 * j;
            m.channels[j] = {mat.color(c + 4), mat.color(c + 8), mat.word(c + 12), mat.word(c + 16)};
        }
        const Offset colors = mat.word(60);
        for (unsigned j = 0; j < m.registers.size(); ++j)
            m.registers[j] = tint(mat, colors + 32 + 20 * j, j + 1, false);
        for (unsigned j = 0; j < m.konst.size(); ++j) m.konst[j] = tint(mat, colors + 96 + 10 * j, j, true);
        for (unsigned j = 0; j < count; ++j) {
            const Offset a = Offset(mat.word(48)) + 52 * j;
            Sampler sampler;
            sampler.name = src.name(p + a + mat.word(a));
            sampler.unit = mat.word(a + 16);
            sampler.wrapS = mat.word(a + 24);
            sampler.wrapT = mat.word(a + 28);
            sampler.minFilter = mat.word(a + 32);
            sampler.magFilter = mat.word(a + 36);
            sampler.bias = mat.real(a + 40);
            // The game binds each file only to its own textures. A name absent
            // from the file leaves the sampler unbound, and the draw still renders.
            require(sampler.unit == j && sampler.wrapS <= 2 && sampler.wrapT <= 2, "bad sampler");
            sampler.matrixMode = mat.word(0x1ac);
            sampler.srtFlags = (mat.word(0x1a8) >> 4 * j) & 15;
            require(sampler.matrixMode == 0 || sampler.matrixMode == 2, "unsupported texture matrix mode");
            const auto transform = 0x1b0 + 20 * j;
            sampler.scaleS = mat.real(transform);
            sampler.scaleT = mat.real(transform + 4);
            sampler.rotation = mat.real(transform + 8);
            sampler.translateS = mat.real(transform + 12);
            sampler.translateT = mat.real(transform + 16);
            sampler.cameraRef = mat.byte(0x250 + 52 * j);
            sampler.lightRef = mat.byte(0x251 + 52 * j);
            sampler.mapping = mat.byte(0x252 + 52 * j);
            const auto gen = colors + 224 + 18 * j;
            require(mat.byte(gen) == 0x10 && mat.half(gen + 3) == 0x1040 + j, "bad UV generator");
            const auto source = (mat.word(gen + 5) >> 7) & 31;
            require(sampler.mapping <= 4 && (sampler.mapping || (source >= 5 && source <= 12)),
                    "unsupported texture mapping");
            sampler.uvSet = source >= 5 ? source - 5 : 0;
            m.samplers.push_back(std::move(sampler));
        }
        result.materials.push_back(std::move(m));
    }
}

struct Attribute {
    Reader values;
    unsigned mode{}, format{}, shift{}, stride{}, count{};

    Attribute() = default;
    Attribute(const MeshData& src, unsigned group, unsigned index, unsigned descriptor, unsigned colorFormat = 0)
        : mode(descriptor & 3) {
        if (!mode) {
            require(group >= 3, "missing vertex attribute");
            return;
        }
        require(mode >= 2, "expected indexed attribute");
        const auto p = src.record(group, index, 32);
        const Reader record{src.slice(p, src.word(p))};
        format = record.word(24);
        shift = record.byte(28);
        stride = record.byte(29);
        count = record.half(30);
        unsigned size{};
        if (group == 4) {
            constexpr std::array<unsigned, 6> widths{2, 3, 4, 2, 3, 4};
            require(format < widths.size() && shift == widths[format] && colorFormat < widths.size() && count,
                    "bad vertex color format");
            // The two Retro RGB8 arrays have an RGBA8 fetch in the shape.
            // Use the actual fetch width, including the trailing alpha byte.
            stride = shift;
            format = colorFormat;
            size = (count - 1) * stride + widths[format];
        } else {
            const auto width = format < 2 ? 1u : format < 4 ? 2u : 4u;
            require(format <= 4 && shift <= 31 && stride == width * (group == 5 ? 2 : 3), "bad vertex format");
            size = stride * count;
        }
        values = {record.slice(record.word(8), size)};
    }

    unsigned index(Reader stream, Offset& p) const {
        const auto index = mode == 2 ? stream.byte(p) : stream.half(p);
        p += mode - 1;
        return index;
    }
    Offset next(Reader stream, Offset& p) const {
        const auto i = index(stream, p);
        require(i < count, "vertex index out of bounds");
        return stride * i;
    }
    std::array<std::uint8_t, 4> rgba(Reader stream, Offset& p) const {
        const auto at = next(stream, p);
        if (format == 5) return values.color(at);
        const auto bytes = values.slice(at, format == 0 || format == 3 ? 2 : 3);
        if (format == 1 || format == 2) return {bytes[0], bytes[1], bytes[2], 255};
        const auto n = values.half(at);
        auto five = [](unsigned x) { return std::uint8_t((x << 3) | (x >> 2)); };
        auto six = [](unsigned x) { return std::uint8_t((x << 2) | (x >> 4)); };
        if (format == 0) return {five(n >> 11), six((n >> 5) & 63), five(n & 31), 255};
        if (format == 3) {
            auto four = [](unsigned x) { return std::uint8_t((x & 15) * 17); };
            return {four(n >> 12), four(n >> 8), four(n >> 4), four(n)};
        }
        const auto packed = n << 8 | bytes[2];
        return {six(packed >> 18), six((packed >> 12) & 63), six((packed >> 6) & 63), six(packed & 63)};
    }

    float component(Offset p, unsigned axis) const {
        int n;
        switch (format) {
            case 0:
                n = values.byte(p + axis);
                break;
            case 1:
                n = std::int8_t(values.byte(p + axis));
                break;
            case 2:
                n = values.half(p + 2 * axis);
                break;
            case 3:
                n = std::int16_t(values.half(p + 2 * axis));
                break;
            default:
                return values.real(p + 4 * axis);
        }
        return std::ldexp(float(n), -int(shift));
    }
    std::array<float, 3> xyz(Reader stream, Offset& p) const {
        const auto at = next(stream, p);
        return {component(at, 0), component(at, 1), component(at, 2)};
    }
};

void geometry(const MeshData& src, const Model& result, Draw& draw) {
    const auto polygon = src.record(10, draw.shape, 96);
    const Reader shape{src.slice(polygon, src.word(polygon))};
    // The Retro minimap has stale layout metadata. The attribute setup
    // written immediately before its vertex stream is authoritative.
    const Offset setup = 24 + Offset(shape.word(32));
    require(shape.half(setup + 10) == 0x0850 && shape.half(setup + 16) == 0x0860, "invalid vertex setup");
    const auto matrix = shape.word(8), layout = shape.word(setup + 12), uvLayout = shape.word(setup + 18);
    const bool indexedMatrices = (layout & 1) != 0;
    require((layout & ~0x1fe01u) == 0 && uvLayout <= 65535 &&
                (indexedMatrices ? matrix == 0xffffffffu : matrix < result.bones.size()),
            "invalid polygon layout");
    draw.name = src.groups[10][draw.shape].name;
    const Reader stream{shape.slice(36 + Offset(shape.word(44)), shape.word(40))};
    const auto vertexCount = shape.word(64), faceCount = shape.word(68);
    if (!faceCount && !vertexCount && stream.data.empty()) return;
    require(faceCount && faceCount <= vertexCount && vertexCount <= stream.data.size() / 2, "bad polygon totals");

    const Attribute positions(src, 2, shape.half(72), layout >> 9);
    const auto& material = result.materials[draw.material];
    const bool unlit = std::none_of(material.channels.begin(), material.channels.end(),
                                    [](const Channel& c) { return ((c.colorControl | c.alphaControl) & 2) != 0; });
    // Some unlit minimaps strip attribute buffers and retain their indices.
    const auto normalMode = (layout >> 11) & 3;
    const auto unusedNormalBytes =
        normalMode >= 2 && src.groups[3].empty() && unlit && material.samplers.empty() ? normalMode - 1 : 0;
    const Attribute normals(src, 3, shape.half(74), unusedNormalBytes ? 0 : normalMode);
    // GX reads normals only for lighting and environment texture coordinates.
    const bool normalsUsed =
        !unlit || std::any_of(material.samplers.begin(), material.samplers.end(),
                              [](const Sampler& s) { return s.mapping == 1 || s.mapping == 3 || s.mapping == 4; });
    require(shape.half(setup + 32) == 0x0870, "bad attribute setup");
    const Attribute colors(src, 4, shape.half(76), layout >> 13, (shape.word(setup + 34) >> 14) & 7);
    const Attribute secondColor(src, 4, shape.half(78), layout >> 15, (shape.word(setup + 34) >> 18) & 7);
    std::array<Attribute, 8> coords{};
    unsigned unusedUVBytes = 0;
    for (unsigned j = 0; j < 8; ++j) {
        const auto mode = (uvLayout >> (2 * j)) & 3;
        if (!mode) continue;
        const auto index = shape.half(80 + 2 * j);
        if (index >= src.groups[5].size() && mode >= 2 && material.samplers.empty()) {
            unusedUVBytes += mode - 1;
            continue;
        }
        require(!unusedUVBytes, "missing intermediate UV set");
        coords[j] = Attribute(src, 5, index, mode);
        draw.uvCount = j + 1;
    }
    draw.hasNormal = normals.mode != 0;
    draw.hasColor = colors.mode != 0;
    draw.hasColor1 = secondColor.mode != 0;
    // A material may also be used by shapes without all of its UV sets.
    // Unspecified vertex coordinates retain their initialized zeroes.
    draw.triangles.reserve(Offset(3) * faceCount);
    std::array<unsigned, 10> palette;
    palette.fill(matrix);
    Offset p = 0, vertices = 0;
    while (p < stream.data.size()) {
        const auto command = stream.byte(p++);
        if (command == 0) continue;
        if (command == 0x20 || command == 0x28) {
            const auto source = stream.half(p), descriptor = stream.half(p + 2);
            const auto address = descriptor & 4095;
            require(source < result.bones.size() && (indexedMatrices || source == matrix), "invalid matrix source");
            if (command == 0x20) {
                require((descriptor >> 12) == 11 && address % 12 == 0, "invalid matrix slot");
                palette.at(address / 12) = source;
            } else {
                require((descriptor >> 12) == 8 && address >= 0x400 && (address - 0x400) % 9 == 0 &&
                            palette.at((address - 0x400) / 9) == source,
                        "invalid normal matrix");
            }
            p += 4;
            continue;
        }
        const auto count = stream.half(p);
        p += 2;
        require(count >= 3 && (command == 0x98 || command == 0xa0 || (command == 0x90 && count % 3 == 0)),
                "unsupported primitive");
        vertices += count;
        require(vertices <= vertexCount, "excess polygon vertices");
        draw.counts.push_back(count);
        Vertex previous, last, first;
        for (unsigned i = 0; i < count; ++i) {
            Vertex v;
            const auto selector = indexedMatrices ? stream.byte(p++) : 0;
            require(selector % 3 == 0 && selector < 30, "invalid matrix selector");
            v.matrix = palette[selector / 3];
            require(v.matrix < result.bones.size(), "unbound matrix");
            v.position = positions.xyz(stream, p);
            // One Retro road marks missing normals with an index past the
            // array. Its materials ignore normals, so that fetch cannot
            // change the image and the vertex keeps a zero normal.
            auto after = p;
            if (normals.mode && !normalsUsed && normals.index(stream, after) >= normals.count)
                p = after;
            else if (normals.mode)
                v.normal = normals.xyz(stream, p);
            if (unusedNormalBytes) {
                stream.slice(p, unusedNormalBytes);
                p += unusedNormalBytes;
            }
            if (colors.mode) v.color = colors.rgba(stream, p);
            if (secondColor.mode) v.color1 = secondColor.rgba(stream, p);
            auto readUV = [&](const Attribute& attribute) {
                const auto value = attribute.next(stream, p);
                return std::array<float, 2>{attribute.component(value, 0), attribute.component(value, 1)};
            };
            if (coords[0].mode) v.uv = readUV(coords[0]);
            if (coords[1].mode) v.uv1 = readUV(coords[1]);
            for (unsigned j = 2; j < draw.uvCount; ++j)
                if (coords[j].mode) v.extraUV[j - 2] = readUV(coords[j]);
            if (unusedUVBytes) {
                stream.slice(p, unusedUVBytes);
                p += unusedUVBytes;
            }
            if (i == 0) first = v;
            if (command == 0x90) {
                draw.triangles.push_back(v);
            } else if (i >= 2) {
                if (command == 0xa0)
                    draw.triangles.insert(draw.triangles.end(), {first, last, v});
                else if (i & 1)
                    draw.triangles.insert(draw.triangles.end(), {last, previous, v});
                else
                    draw.triangles.insert(draw.triangles.end(), {previous, last, v});
            }
            previous = last;
            last = v;
        }
    }
    // GX runs only the display list. One Retro road keeps its declared totals
    // after its lists were reduced to a degenerate strip and NOP padding.
    require(vertices && draw.triangles.size() <= Offset(3) * faceCount &&
                (vertices == vertexCount) == (draw.triangles.size() == Offset(3) * faceCount),
            "geometry count mismatch");
}

void drawLists(const MeshData& src, Model& result) {
    std::vector<bool> used(src.groups[10].size());
    Offset vertices = 0, faces = 0;
    for (const auto& def : src.groups[0]) {
        if (def.name != "DrawOpa" && def.name != "DrawXlu") continue;
        for (auto p = def.offset; src.byte(p) != 1; p += 8) {
            require(src.byte(p) == 4, "bad draw command");
            Draw draw;
            draw.material = src.half(p + 1);
            draw.shape = src.half(p + 3);
            draw.bone = src.half(p + 5);
            draw.priority = src.byte(p + 7);
            draw.translucent = def.name == "DrawXlu";
            require(draw.material < result.materials.size() && draw.bone < result.bones.size() && !used.at(draw.shape),
                    "bad draw index");
            used[draw.shape] = true;
            geometry(src, result, draw);
            const auto shape = src.record(10, draw.shape, 96);
            vertices += src.word(shape + 64);
            faces += src.word(shape + 68);
            result.draws.push_back(std::move(draw));
        }
    }
    // The same reduced road keeps the totals of its removed shapes.
    require((!result.draws.empty() || result.name == "vrcorn") && result.draws.size() == used.size() &&
                vertices <= src.word(src.base + 0x5c) && faces <= src.word(src.base + 0x60),
            "bad model totals");
}

struct Key {
    float frame, value, tangent;
};

struct Curve {
    float constant{};
    std::vector<Key> keys;
    Curve() = default;
    explicit Curve(float v) : constant(v) {}
    // Format 3 stores float keys. Format 2 stores a frame in 1/32 steps,
    // a scaled 16-bit value and a slope in 1/256 steps.
    static Curve read(Reader src, Offset base, unsigned format = 3) {
        require(format == 2 || format == 3, "unsupported animation curve");
        const unsigned count = src.half(base);
        require(count && count <= 4096, "bad animation key count");
        Curve curve;
        for (unsigned i = 0; i < count; ++i) {
            Key k;
            if (format == 3) {
                const auto p = base + 8 + 12 * i;
                k = {src.real(p), src.real(p + 4), src.real(p + 8)};
            } else {
                const auto p = base + 16 + 6 * i;
                k = {std::ldexp(float(std::int16_t(src.half(p))), -5),
                     std::fma(src.real(base + 8), float(src.half(p + 2)), src.real(base + 12)),
                     std::ldexp(float(std::int16_t(src.half(p + 4))), -8)};
            }
            require(curve.keys.empty() || k.frame >= curve.keys.back().frame, "unordered animation keys");
            curve.keys.push_back(k);
        }
        return curve;
    }

    float sample(float frame, bool jointCurve = false) const {
        if (keys.empty()) return constant;
        if (frame <= keys.front().frame) return keys.front().value;
        if (frame >= keys.back().frame) return keys.back().value;
        const auto next =
            std::upper_bound(keys.begin(), keys.end(), frame, [](float t, const Key& k) { return t < k.frame; });
        const auto& a = next[-1];
        const auto& b = *next;
        if (frame == a.frame) return a.value;
        const float dt = frame - a.frame;
        const float inv = reciprocal(b.frame - a.frame);
        const float t = dt * inv;
        // Texture animation rounds every product. Joint animation uses
        // fused products at the same points as the other animated models.
        if (!jointCurve) {
            const float u = t - 1.f;
            const float slope = u * a.tangent + t * b.tangent;
            const float blend = (2.f * t - 3.f) * (a.value - b.value);
            return a.value + t * (t * blend) + (dt * u) * slope;
        }
        const float u = std::fma(dt, inv, -1.f);
        const float slope = std::fma(u, a.tangent, t * b.tangent);
        const float blend = std::fma(2.f, t, -3.f) * (a.value - b.value);
        return std::fma(dt * u, slope, std::fma(t, t * blend, a.value));
    }
};

struct UVTrack {
    unsigned material{}, unit{}, duration{}, matrixMode{}, srtFlags{};
    bool loop{};
    Curve scaleS{1}, scaleT{1}, rotation, translateS, translateT;
};
struct ImageTrack {
    unsigned material{}, unit{}, duration{};
    bool loop{};
    float invRange{};
    std::vector<std::pair<float, std::string>> keys;

    // g3d estimates a key from the frame and then searches linearly, so a
    // custom export with a few out-of-order keys selects the original image.
    // Within rounding of the final key the estimate can name the word after
    // the keys. Those frames are not integral and start from the final key.
    const std::string& sample(float frame) const {
        if (frame <= keys.front().first) return keys.front().second;
        if (keys.back().first <= frame) return keys.back().second;
        const float estimate = invRange * ((frame - keys.front().first) * float(keys.size()));
        auto i = std::min(Offset(std::clamp(estimate, 0.f, 65535.f)), keys.size() - 1);
        if (frame < keys[i].first) {
            while (frame < keys[--i].first) {
            }
            return keys[i].second;
        }
        while (keys[++i].first <= frame) {
        }
        return keys[i - 1].second;
    }
};
struct JointTrack {
    unsigned bone{};
    // Scale, rotation in degrees and translation, each along X, Y and Z.
    std::array<Curve, 9> channels{Curve(1), Curve(1), Curve(1)};
};

std::array<float, 2> sincosDegrees(float degrees) {
    require(std::isfinite(degrees), "non-finite rotation");
    if (std::abs(degrees) > 3600.f) degrees = std::fmod(degrees, 360.f);
    const float index = std::abs(degrees) * (256.f / 360);
    const double a = (unsigned(index) & 255) * (std::numbers::pi / 128);
    const double b = a + std::numbers::pi / 128;
    const float phase = index - std::floor(index);
    auto round = [](double x) { return float(std::round(x * 1e6) / 1e6); };
    auto interpolate = [&](double value, double next) { return std::fma(phase, round(next - value), round(value)); };
    const float s = interpolate(std::sin(a), std::sin(b));
    return {degrees < 0 ? -s : s, interpolate(std::cos(a), std::cos(b))};
}

}  // namespace

struct Animation {
    std::vector<UVTrack> uv;
    std::vector<ImageTrack> images;
    std::vector<JointTrack> joints;
    std::vector<bool> animatedBones;
    unsigned jointDuration{};
    bool jointLoop{};
};

namespace {
unsigned materialIndex(const Model& model, Name name) {
    for (unsigned i = 0; i < model.materials.size(); ++i)
        if (model.materials[i].name == name) return i;
    return unsigned(model.materials.size());
}

void readUV(Reader file, Offset base, const Model& model, Animation& animation) {
    require(file.word(base) == 0x53525430 && file.word(base + 8) == 5, "expected SRT0 version 5");
    const Reader src{file.slice(base, file.word(base + 4))};
    const unsigned duration = src.half(32);
    const auto matrixMode = src.word(36);
    require(duration && (matrixMode == 0 || matrixMode == 2) && src.word(40) <= 1, "unsupported texture animation");
    const auto tracks = file.table(base + src.word(16));
    require(tracks.size() == src.half(34), "texture animation count");
    for (const auto& [name, position] : tracks) {
        const auto p = position - base;
        const auto mask = src.word(p + 4);
        const auto material = materialIndex(model, name);
        // Several custom exports retain unbound animation targets from the source scene.
        if (material == model.materials.size()) continue;
        require(mask && mask <= 255 && !src.word(p + 8), "bad texture animation mask");
        auto next = p + 12;
        for (unsigned j = 0; j < 8; ++j) {
            if (!(mask & (1u << j))) continue;
            UVTrack track;
            track.material = material;
            track.unit = j;
            track.duration = duration;
            track.loop = src.word(40) != 0;
            const auto ref = p + src.word(next);
            next += 4;
            const auto flags = src.word(ref);
            require((flags & 1) && flags <= 1023, "invalid texture animation layout");
            track.matrixMode = matrixMode;
            track.srtFlags = flags & 15;
            auto field = ref + 4;
            auto channel = [&](unsigned bit) {
                // Texture curves use offsets relative to the offset field.
                auto result = flags & (1u << bit) ? Curve(src.real(field)) : Curve::read(src, field + src.word(field));
                field += 4;
                return result;
            };
            if (!(flags & 2)) {
                track.scaleS = channel(5);
                track.scaleT = flags & 16 ? track.scaleS : channel(6);
            }
            if (!(flags & 4)) track.rotation = channel(7);
            if (!(flags & 8)) {
                track.translateS = channel(8);
                track.translateT = channel(9);
            }
            if (j < model.materials[material].samplers.size()) animation.uv.push_back(std::move(track));
        }
    }
}

void readPattern(Reader file, Offset base, const Model& model, Animation& animation) {
    require(file.word(base) == 0x50415430 && file.word(base + 8) == 4, "expected PAT0 version 4");
    const Reader src{file.slice(base, file.word(base + 4))};
    const auto duration = src.half(48);
    const auto table = src.word(20);
    const auto count = src.half(52);
    require(duration && src.word(56) <= 1 && !src.half(54), "unsupported image animation");
    const auto tracks = file.table(base + src.word(16));
    require(tracks.size() == src.half(50) && (count || tracks.empty()), "image animation count");
    for (const auto& [name, position] : tracks) {
        const auto p = position - base;
        const auto material = materialIndex(model, name);
        if (material == model.materials.size()) continue;
        const auto slots = src.word(p + 4);
        auto next = p + 8;
        for (unsigned unit = 0; unit < 8; ++unit) {
            const auto flags = (slots >> (4 * unit)) & 15;
            if (!flags) continue;
            require(flags == 5, "unsupported pattern slot");
            const auto keys = p + src.word(next);
            next += 4;
            if (unit >= model.materials[material].samplers.size()) continue;
            ImageTrack track;
            track.material = material;
            track.unit = unit;
            track.duration = duration;
            track.loop = src.word(56) != 0;
            const auto size = src.half(keys);
            require(size > 0, "no pattern keys");
            track.invRange = src.real(keys + 4);
            for (unsigned i = 0; i < size; ++i) {
                const auto k = keys + 8 + 8 * i;
                const auto frame = src.real(k);
                // Playback stays within the clip, so a later key other than the first
                // is never sampled and g3d never reads its image. One custom export
                // ends with such a key whose image overlaps the texture table.
                if (i && frame > duration) {
                    track.keys.emplace_back(frame, std::string());
                    continue;
                }
                const auto index = src.half(k + 4);
                require(index < count, "invalid pattern key");
                const auto image = std::string(file.name(base + table + src.word(Offset(table) + 4 * index)));
                require(model.textures.contains(image), "unknown animated texture");
                track.keys.emplace_back(frame, image);
            }
            animation.images.push_back(std::move(track));
        }
    }
}

void readJoints(Reader file, Offset base, const Model& model, Animation& animation) {
    require(file.word(base) == 0x43485230 && file.word(base + 8) == 5, "expected CHR0 version 5");
    const Reader src{file.slice(base, file.word(base + 4))};
    const auto tracks = file.table(base + src.word(16));
    require(
        src.half(32) && src.word(36) <= 1 && !src.word(40) && tracks.size() == src.half(34) && !animation.jointDuration,
        "unsupported course movement");
    animation.jointDuration = src.half(32);
    animation.jointLoop = src.word(36) != 0;
    for (const auto& [name, position] : tracks) {
        const auto target =
            std::find_if(model.bones.begin(), model.bones.end(), [&](const Bone& b) { return b.name == name; });
        require(target != model.bones.end(), "unbound sky track");
        const auto p = position - base;
        const auto flags = src.word(p + 4);
        const unsigned scaleFormat = (flags >> 25) & 3, rotationFormat = (flags >> 27) & 7,
                       translationFormat = flags >> 30;
        // Model value patches, scale compensation, and the packed and
        // per-frame formats do not occur in the course skies.
        require((flags & 0x1f80) == 0 && scaleFormat != 1 && rotationFormat != 1 && rotationFormat <= 3 &&
                    translationFormat != 1,
                "unsupported sky track");
        JointTrack track;
        track.bone = unsigned(target - model.bones.begin());
        animation.animatedBones.resize(model.bones.size());
        animation.animatedBones[track.bone] = true;
        // Groups follow in this order. Format 0 stores three constants.
        // Otherwise each component is a constant or a curve offset.
        auto field = p + 8;
        auto channel = [&](unsigned format, unsigned constantBit) {
            auto curve = !format || flags & (1u << constantBit) ? Curve(src.real(field))
                                                                : Curve::read(src, p + src.word(field), format);
            field += 4;
            return curve;
        };
        auto& c = track.channels;
        if (flags & (1u << 22)) {
            c[0] = channel(scaleFormat, 13);
            if (flags & 16) {
                c[1] = c[2] = c[0];
            } else {
                c[1] = channel(scaleFormat, 14);
                c[2] = channel(scaleFormat, 15);
            }
        }
        if (flags & (1u << 23))
            for (unsigned i = 0; i < 3; ++i) c[3 + i] = channel(rotationFormat, 16 + i);
        if (flags & (1u << 24))
            for (unsigned i = 0; i < 3; ++i) c[6 + i] = channel(translationFormat, 19 + i);
        animation.joints.push_back(std::move(track));
    }
}

void readAnimation(Reader file, const Table& groups, Model& model) {
    auto animation = std::make_shared<Animation>();
    for (const auto& [resource, dict] : groups) {
        if (resource == "AnmTexSrt(NW4R)") {
            for (const auto& clip : file.table(dict)) readUV(file, clip.offset, model, *animation);
        } else if (resource == "AnmTexPat(NW4R)") {
            for (const auto& clip : file.table(dict)) readPattern(file, clip.offset, model, *animation);
        } else if (resource == "AnmChr(NW4R)" && model.name == "vrcorn") {
            for (const auto& clip : file.table(dict)) readJoints(file, clip.offset, model, *animation);
        }
    }
    model.animation = std::move(animation);
}

// g3d selects a 3ds Max formula by the flags and ignores the values they
// mark. Unlike the Maya formulas, the reduced forms round differently.
std::array<float, 6> maxTextureMatrix(const Sampler& sampler) {
    const auto flags = sampler.srtFlags;
    const float x = flags & 2 ? 1.f : sampler.scaleS, y = flags & 2 ? 1.f : sampler.scaleT;
    const float u = sampler.translateS, v = sampler.translateT;
    if ((flags & 6) == 6) {
        if (flags & 8) return {1, 0, 0, 0, 1, 0};
        return {1, 0, -u, 0, 1, v};
    }
    const auto [s, c] = flags & 4 ? std::array<float, 2>{0, 1} : sincosDegrees(sampler.rotation);
    if (flags & 8)
        return {x * c, x * s, -.5f * ((x * c + x * s) - 1.f), -(y * s), y * c, -.5f * ((-(y * s) + y * c) - 1.f)};
    return {x * c,    x * s, .5f + (-(x * c) * (.5f + u) + (x * s) * (v - .5f)),
            -(y * s), y * c, .5f + ((y * s) * (.5f + u) + (y * c) * (v - .5f))};
}
}  // namespace

void animate(Model& model, float tick) {
    if (!model.animation) return;
    require(std::isfinite(tick) && tick >= 0, "invalid animation time");
    const auto& animation = *model.animation;
    for (const auto& track : animation.uv) {
        auto& samplers = model.materials.at(track.material).samplers;
        // Applying a texture animation sets the convention of its material.
        for (auto& other : samplers) other.matrixMode = track.matrixMode;
        auto& s = samplers.at(track.unit);
        s.srtFlags = track.srtFlags;
        const auto time = track.loop ? std::fmod(tick, float(track.duration)) : std::min(tick, float(track.duration));
        s.scaleS = track.scaleS.sample(time);
        s.scaleT = track.scaleT.sample(time);
        s.rotation = track.rotation.sample(time);
        s.translateS = track.translateS.sample(time);
        s.translateT = track.translateT.sample(time);
    }
    for (const auto& track : animation.images) {
        auto& s = model.materials.at(track.material).samplers.at(track.unit);
        const auto time = track.loop ? std::fmod(tick, float(track.duration)) : std::min(tick, float(track.duration));
        s.name = track.sample(time);
    }
    if (animation.jointDuration) {
        const float duration = float(animation.jointDuration);
        const auto time = animation.jointLoop ? std::fmod(tick, duration) : std::min(tick, duration);
        for (const auto& track : animation.joints) {
            auto& bone = model.bones.at(track.bone);
            auto value = [&](unsigned i) { return track.channels[i].sample(time, true); };
            bone.scale = {value(0), value(1), value(2)};
            bone.rotation = {value(3), value(4), value(5)};
            bone.translation = {value(6), value(7), value(8)};
        }
        pose(model.bones, animation.animatedBones);
    }
}

std::array<float, 6> textureMatrix(const Sampler& sampler) {
    if (sampler.matrixMode == 2) return maxTextureMatrix(sampler);
    const float x = sampler.scaleS, y = sampler.scaleT;
    const float u = sampler.translateS, v = sampler.translateT;
    if (sampler.rotation == 0) return {x, 0, -x * u, 0, y, 1.f - y * (1.f - v)};
    const auto [s, c] = sincosDegrees(sampler.rotation);
    return {x * c, x * s, x * (.5f - .5f * (c + s) - u), -y * s, y * c, 1.f - y * (.5f + .5f * (c - s) - v)};
}

// g3d (0x80061080) turns the light into world axes with the inverse camera
// rotation and builds a frame whose third axis points at the light, with up
// as the second axis unless the light is vertical. The normal's components in
// that frame map to the texture square the way the camera mapping does.
std::array<float, 8> lightTextureMatrix(const Sampler& sampler, const std::array<float, 3>& light,
                                        const std::array<float, 12>& view) {
    using Vector = std::array<float, 3>;
    auto normalize = [](Vector v) {
        const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (length > 0)
            for (auto& c : v) c /= length;
        return v;
    };
    auto cross = [](const Vector& a, const Vector& b) {
        return Vector{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    };
    // The camera axes are orthonormal, so the inverse rotation is the transpose.
    Vector away;
    for (unsigned i = 0; i < 3; ++i) away[i] = -(view[i] * light[0] + view[4 + i] * light[1] + view[8 + i] * light[2]);
    if (away == Vector{}) away[1] = -1;
    away = normalize(away);
    const bool vertical = std::abs(away[0]) < 1e-6f && std::abs(away[2]) < 1e-6f;
    const Vector up = vertical ? Vector{0, 0, away[1] <= 0 ? -1.f : 1.f} : Vector{0, 1, 0};
    const auto side = normalize(cross(away, up));
    const auto above = cross(side, away);
    // Dotting the camera-space normal with these camera-space axes gives the
    // world normal's components along the world axes.
    auto camera = [&](const Vector& w) {
        Vector c;
        for (unsigned i = 0; i < 3; ++i) c[i] = view[4 * i] * w[0] + view[4 * i + 1] * w[1] + view[4 * i + 2] * w[2];
        return c;
    };
    const auto s = camera(side), t = camera(above);
    const auto m = textureMatrix(sampler);
    std::array<float, 8> rows{};
    for (unsigned r = 0; r < 2; ++r) {
        const float x = .5f * m[3 * r], y = -.5f * m[3 * r + 1];
        for (unsigned i = 0; i < 3; ++i) rows[4 * r + i] = x * s[i] + y * t[i];
        rows[4 * r + 3] = m[3 * r + 2] + (x - y);
    }
    return rows;
}

Model loadModel(View brres, Name name) {
    // Exporter metadata may follow the declared BRRES extent.
    const Reader source{brres};
    require(source.word(0) == 0x62726573 && source.half(4) == 0xfeff, "expected BRRES");
    const Reader file{source.slice(0, source.word(8))};
    const auto root = file.half(12);
    require(file.word(root) == 0x726f6f74, "missing root");
    const auto groups = file.table(root + 8);
    const auto models = file.table(find(groups, "3DModels(NW4R)"));
    require(!models.empty() && (models.size() == 1 || !name.empty()), "missing or ambiguous model");
    if (name.empty()) name = models.front().name;
    const MeshData src(file, find(models, name));
    Model result;
    result.name = name;
    skeleton(src, result);
    readTextures(file, groups, result);
    materials(src, result);
    drawLists(src, result);
    readAnimation(file, groups, result);
    animate(result, 0);
    return result;
}

Models loadCourseModels(const Archive& archive) {
    return {loadModel(archive.at("course_model.brres"), "course"),
            loadModel(archive.at("vrcorn_model.brres"), "vrcorn")};
}

}  // namespace native::course
