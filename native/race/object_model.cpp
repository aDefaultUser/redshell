#include "object_model.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

#include "menu_resources.hpp"

namespace native::object {
namespace {

using Offset = std::size_t;
using View = std::span<const std::uint8_t>;
using Name = std::string_view;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string("Object model: ") + message);
}

struct Entry {
    Name name;
    Offset offset;
};
using Table = std::vector<Entry>;

Offset find(const Table& table, Name key) {
    for (const auto& entry : table)
        if (entry.name == key) return entry.offset;
    return 0;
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
    Vector vector(Offset p) const { return {real(p), real(p + 4), real(p + 8)}; }
    std::array<std::uint8_t, 4> color(Offset p) const {
        auto c = slice(p, 4);
        return {c[0], c[1], c[2], c[3]};
    }
    Name name(Offset p) const {
        require(p >= 4 && p < data.size(), "invalid name");
        const auto size = word(p - 4);
        if (size && size <= 1024 && p + size < data.size() && byte(p + size) == 0)
            return {reinterpret_cast<const char*>(slice(p, size).data()), size};
        // Some custom exports leave the length prefix unset; the text is still terminated.
        const auto text = data.subspan(p, std::min<Offset>(256, data.size() - p));
        const auto end = std::find(text.begin(), text.end(), 0);
        require(end != text.end() && end != text.begin(), "invalid name");
        return {reinterpret_cast<const char*>(text.data()), Offset(end - text.begin())};
    }
    Table table(Offset p) const {
        const auto count = word(p + 4);
        require(count <= 65535 && word(p) == 24 + 16 * count, "invalid dictionary");
        Table entries;
        for (unsigned i = 0; i < count; ++i) {
            const auto e = p + 32 + 16 * i;
            entries.push_back({name(p + word(e)), p + word(e + 4)});
        }
        return entries;
    }
};

// Hermite keys shared by the bone, texture and morph clips.
struct Key {
    float frame, value, tangent;
};
struct Curve {
    float constant{};
    std::vector<Key> keys;

    static Curve fixed(float value) { return {value, {}}; }
    // Keys stored as frame, value and tangent floats.
    static Curve read(Reader src, Offset p) {
        const unsigned count = src.half(p);
        require(count && count <= 4096, "bad key count");
        Curve curve;
        for (unsigned i = 0; i < count; ++i) {
            const auto k = p + 8 + 12 * i;
            curve.keys.push_back({src.real(k), src.real(k + 4), src.real(k + 8)});
            require(i == 0 || curve.keys[i].frame >= curve.keys[i - 1].frame, "unordered keys");
        }
        return curve;
    }
    // Bone channels also use quantized and baked encodings.
    static Curve read(Reader src, Offset p, unsigned format, unsigned duration) {
        Curve curve;
        if (format >= 4) {
            require(format <= 6 && duration <= 4096, "bad baked channel");
            const float scale = format == 6 ? 1.f : src.real(p);
            const float offset = format == 6 ? 0.f : src.real(p + 4);
            for (unsigned k = 0; k <= duration; ++k) {
                const float v = format == 6 ? src.real(p + 4 * k)
                                            : std::fma(scale,
                                                       float(format == 4 ? src.byte(p + 8 + k)
                                                                         : src.half(p + 8 + 2 * k)),
                                                       offset);
                curve.keys.push_back({float(k), v, 0});
            }
            curve.linear = true;
            return curve;
        }
        require(format >= 1 && format <= 3, "bad channel format");
        const unsigned count = src.half(p);
        require(count && count <= 4096, "bad key count");
        float scale = 1, offset = 0;
        auto q = p + 8;
        if (format != 3) {
            scale = src.real(q);
            offset = src.real(q + 4);
            q += 8;
        }
        for (unsigned i = 0; i < count; ++i) {
            Key k{};
            if (format == 1) {
                const auto packed = src.word(q);
                int slope = int(packed & 0xfff);
                if (slope >= 2048) slope -= 4096;
                k = {float(packed >> 24), std::fma(scale, float(packed >> 12 & 0xfff), offset), float(slope) / 32};
                q += 4;
            } else if (format == 2) {
                k = {float(std::int16_t(src.half(q))) / 32, std::fma(scale, float(src.half(q + 2)), offset),
                     float(std::int16_t(src.half(q + 4))) / 256};
                q += 6;
            } else {
                k = {src.real(q), src.real(q + 4), src.real(q + 8)};
                q += 12;
            }
            curve.keys.push_back(k);
        }
        std::stable_sort(curve.keys.begin(), curve.keys.end(),
                         [](const Key& a, const Key& b) { return a.frame < b.frame; });
        return curve;
    }

    float sample(float frame) const {
        if (keys.empty()) return constant;
        if (frame <= keys.front().frame) return keys.front().value;
        if (frame >= keys.back().frame) return keys.back().value;
        const auto next =
            std::upper_bound(keys.begin(), keys.end(), frame, [](float t, const Key& k) { return t < k.frame; });
        const auto& a = next[-1];
        const auto& b = *next;
        const float dt = frame - a.frame, span = b.frame - a.frame;
        if (span <= 0) return b.value;
        const float t = dt / span;
        if (linear) return a.value + t * (b.value - a.value);
        const float u = t - 1.f;
        const float slope = u * a.tangent + t * b.tangent;
        const float blend = (2.f * t - 3.f) * (a.value - b.value);
        return a.value + t * (t * blend) + (dt * u) * slope;
    }

    bool linear{};
};

struct BoneTrack {
    unsigned bone{};
    std::array<Curve, 3> scale, rotation, translation;
    bool hasScale{}, hasRotation{}, hasTranslation{};
};
struct TextureTrack {
    unsigned material{}, unit{};
    Curve scaleS = Curve::fixed(1), scaleT = Curve::fixed(1), rotation, translateS, translateT;
};
struct MorphTrack {
    unsigned draw{};
    std::string base;
    std::vector<std::pair<std::string, Curve>> targets;
};
// One RGBA target of a material color clip: the two channel colors, the two
// ambient colors, TEV color registers 1 to 3 and the four constant colors.
// Set mask bits keep the material's own value.
struct ColorTrack {
    unsigned material{}, target{};
    std::uint32_t mask{};
    std::vector<std::uint32_t> colors;  // One per frame and one more, or a single constant.
};

std::uint32_t sampleColor(const ColorTrack& track, float time) {
    if (track.colors.size() == 1) return track.colors.front();
    const float last = float(track.colors.size() - 1);
    time = std::clamp(time, 0.f, last);
    const auto first = std::min(unsigned(time), unsigned(track.colors.size() - 2));
    const float t = time - float(first);
    const auto a = track.colors[first], b = track.colors[first + 1];
    std::uint32_t result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const float x = float(a >> shift & 255), y = float(b >> shift & 255);
        result |= std::uint32_t(std::lround(x + (y - x) * t)) << shift;
    }
    return result;
}

void applyColor(Material& material, const ColorTrack& track, std::uint32_t rgba) {
    auto keep = [&](unsigned channel, unsigned current) {
        const unsigned shift = 24 - 8 * channel;
        const unsigned mask = track.mask >> shift & 255;
        return (current & mask) | ((rgba >> shift & 255) & ~mask);
    };
    if (track.target < 4) {
        auto& color = track.target < 2 ? material.channel[track.target].material
                                       : material.channel[track.target - 2].ambient;
        for (unsigned c = 0; c < 4; ++c) color[c] = std::uint8_t(keep(c, color[c]));
        return;
    }
    // Register pairs hold red and alpha, then blue and green. TEV colors are
    // signed 11-bit fields, constant colors 8-bit fields.
    const bool constant = track.target >= 7;
    const unsigned index = constant ? track.target - 7 : track.target - 3;
    auto& ra = (constant ? material.konst : material.color)[2 * index];
    auto& bg = (constant ? material.konst : material.color)[2 * index + 1];
    const unsigned width = constant ? 255 : 2047;
    auto field = [&](std::uint32_t& word, unsigned at, unsigned channel) {
        const unsigned current = std::min(word >> at & width, 255u);
        word = (word & ~(width << at)) | keep(channel, current) << at;
    };
    field(ra, 0, 0);
    field(bg, 12, 1);
    field(bg, 0, 2);
    field(ra, 12, 3);
}

std::array<float, 9> rotationMatrix(const Vector& degrees) {
    const auto [sx, cx] = sincosDegrees(degrees[0]);
    const auto [sy, cy] = sincosDegrees(degrees[1]);
    const auto [sz, cz] = sincosDegrees(degrees[2]);
    return {cy * cz, std::fma(cz * sx, sy, -sz * cx), std::fma(cz * cx, sy, sz * sx),
            cy * sz, std::fma(sz * sx, sy, cz * cx), std::fma(sz * cx, sy, -cz * sx),
            -sy,     cy * sx,                        cy * cx};
}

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

void skeleton(const MeshData& src, Model& result) {
    // The model information block follows the section offsets and locates the matrix table.
    constexpr Offset info = 0x4c;
    require(src.word(src.base + info) >= 0x28, "bad model information");
    const Offset at = src.base + info + src.word(src.base + info + 0x24);
    const auto count = src.word(at);
    require(count <= 4096, "bad matrix table");
    if (!count) {
        // Placeholder models have no nodes and nothing to draw.
        require(src.groups[1].empty() && src.groups[10].empty(), "bad matrix table");
        return;
    }
    std::vector<int> table;
    for (unsigned i = 0; i < count; ++i) table.push_back(std::int32_t(src.word(at + 4 + 4 * i)));
    for (unsigned i = 0; i < src.groups[1].size(); ++i) {
        const auto p = src.record(1, i, 208);
        Bone b;
        b.name = src.groups[1][i].name;
        require(src.word(p + 12) == i, "bad bone index");
        b.matrix = src.word(p + 16);
        b.flags = src.word(p + 20);
        b.billboard = src.word(p + 24);
        require(b.matrix < count && b.billboard <= 6, "bad bone");
        b.visible = (b.flags & 0x100) != 0;
        const auto parent = std::int32_t(src.word(p + 92));
        if (parent) {
            const auto at = Offset(std::int64_t(p) + parent);
            const auto id = src.word(at + 12);
            require(id < i && src.groups[1][id].offset == at, "invalid parent");
            b.parent = int(id);
        }
        b.scale = src.vector(p + 32);
        b.rotation = src.vector(p + 44);
        b.translation = src.vector(p + 56);
        for (unsigned k = 0; k < 12; ++k) b.inverse[k] = src.real(p + 160 + 4 * k);
        result.bones.push_back(std::move(b));
    }
    result.matrices.resize(count);
    for (unsigned i = 0; i < count; ++i) {
        if (table[i] < 0) continue;
        require(unsigned(table[i]) < result.bones.size(), "bad matrix");
        result.matrices[i] = {{unsigned(table[i]), 1.f}};
    }
    // Weighted entries: opcode 3 lists (matrix, weight) pairs of single-bone
    // entries, opcode 5 binds an entry to one bone.
    if (const auto mix = find(src.groups[0], "NodeMix")) {
        for (auto p = mix; src.byte(p) != 1;) {
            const auto op = src.byte(p);
            if (op == 3) {
                const auto id = src.half(p + 1);
                const unsigned weights = src.byte(p + 3);
                require(id < count && weights, "bad envelope");
                Envelope envelope;
                for (unsigned k = 0; k < weights; ++k) {
                    const auto source = src.half(p + 4 + 6 * k);
                    require(source < count && table[source] >= 0, "bad envelope source");
                    envelope.emplace_back(unsigned(table[source]), src.real(p + 6 + 6 * k));
                }
                result.matrices[id] = std::move(envelope);
                p += 4 + 6 * weights;
            } else if (op == 5) {
                const auto id = src.half(p + 1), bone = src.half(p + 3);
                require(id < count && bone < result.bones.size(), "bad envelope bone");
                if (result.matrices[id].empty()) result.matrices[id] = {{bone, 1.f}};
                p += 5;
            } else {
                throw std::runtime_error("Object model: unsupported envelope command");
            }
        }
    }
}

// Material and shader display lists hold register loads: BP writes (0x61),
// XF writes (0x10) and padding. A BP mask write (register 0xfe) restricts the
// next BP write to the masked bits, as on the hardware.
void execute(Reader list, Material& material) {
    std::uint32_t mask = 0xffffff;
    for (Offset p = 0; p < list.data.size();) {
        const auto command = list.byte(p);
        if (command == 0) {
            ++p;
        } else if (command == 0x61) {
            const auto value = list.word(p + 1) & 0xffffff;
            const auto reg = list.byte(p + 1);
            p += 5;
            if (reg == 0xfe) {
                mask = value;
                continue;
            }
            if (reg >= 0xe0 && reg < 0xe8) {
                (value & 0x800000 ? material.konst : material.color)[reg - 0xe0] = value;
                mask = 0xffffff;
                continue;
            }
            auto& slot = material.bp[reg];
            slot = (slot & ~mask) | (value & mask);
            mask = 0xffffff;
        } else if (command == 0x10) {
            const auto count = list.half(p + 1) + 1u, address = list.half(p + 3);
            for (unsigned i = 0; i < count; ++i) {
                const auto value = list.word(p + 5 + 4 * i), at = address + i;
                if (at >= 0x1040 && at < 0x1048) material.texgen[at - 0x1040] = value;
                if (at >= 0x1050 && at < 0x1058) material.postgen[at - 0x1050] = value;
            }
            p += 5 + 4 * count;
        } else {
            throw std::runtime_error("Object model: unsupported display list command");
        }
    }
}

void materials(const MeshData& src, const std::map<std::string, Levels>& textures, Model& result) {
    // The model's texture matrix convention; animation clips can override it.
    const auto mode = src.word(src.base + 0x58);
    require(mode <= 2, "unsupported texture matrix mode");
    for (unsigned i = 0; i < src.groups[8].size(); ++i) {
        const auto p = src.record(8, i, 0x418);
        const Reader mat{src.slice(p, src.word(p))};
        Material m;
        m.name = src.groups[8][i].name;
        m.centered = mode == 2;
        m.translucent = (mat.word(16) & 0x80000000u) != 0;
        m.texgens = mat.byte(20);
        m.channels = mat.byte(21);
        m.stages = mat.byte(22);
        m.indirect = mat.byte(23);
        m.cull = mat.word(24);
        m.lightSet = std::int8_t(mat.byte(29));
        m.fogSet = std::int8_t(mat.byte(30));
        const auto count = mat.word(44);
        require(mat.word(12) == i && m.cull <= 3 && m.channels <= 2 && m.stages >= 1 && m.stages <= 16 &&
                    m.texgens <= 8 && m.indirect <= 4 && count <= 8,
                "bad material");
        for (unsigned j = 0; j < m.channels; ++j) {
            const auto c = 0x3f0 + 20 * j;
            m.channel[j] = {mat.color(c + 4), mat.color(c + 8), mat.word(c + 12), mat.word(c + 16)};
        }
        const auto shader = src.record(9, i, 0x20);
        require(std::int64_t(p) + std::int32_t(mat.word(40)) == std::int64_t(shader), "shader offset");
        const Reader program{src.slice(shader, src.word(shader))};
        execute({program.slice(0x20, program.data.size() - 0x20)}, m);
        const Offset lists = mat.word(60);
        require(lists < mat.data.size(), "bad material lists");
        execute({mat.slice(lists, std::min<Offset>(0x180, mat.data.size() - lists))}, m);
        for (unsigned j = 0; j < count; ++j) {
            const Offset a = Offset(mat.word(48)) + 52 * j;
            Sampler s;
            s.texture = src.name(p + a + mat.word(a));
            require(mat.word(a + 16) == j, "bad sampler");
            if (!textures.contains(s.texture) && m.problem.empty()) m.problem = "texture " + s.texture + " unavailable";
            s.wrapS = mat.word(a + 24);
            s.wrapT = mat.word(a + 28);
            s.minFilter = mat.word(a + 32);
            s.magFilter = mat.word(a + 36);
            s.bias = mat.real(a + 40);
            require(s.wrapS <= 2 && s.wrapT <= 2 && s.minFilter < 6 && s.magFilter < 2, "bad sampler mode");
            const auto transform = 0x1b0 + 20 * j;
            s.scaleS = mat.real(transform);
            s.scaleT = mat.real(transform + 4);
            s.rotation = mat.real(transform + 8);
            s.translateS = mat.real(transform + 12);
            s.translateT = mat.real(transform + 16);
            s.mapping = mat.byte(0x252 + 52 * j);
            if (s.mapping > 4 && m.problem.empty()) m.problem = "texture mapping " + std::to_string(s.mapping);
            m.samplers.push_back(std::move(s));
        }
        result.materials.push_back(std::move(m));
    }
}

struct Attribute {
    Reader values;
    unsigned mode{}, format{}, shift{}, stride{}, count{}, components{};
    std::string name;

    Attribute() = default;
    Attribute(const MeshData& src, unsigned group, unsigned index, unsigned descriptor, unsigned colorFormat = 0)
        : mode(descriptor & 3) {
        if (!mode) return;
        require(mode >= 2, "expected indexed attribute");
        const auto p = src.record(group, index, 32);
        name = src.groups[group][index].name;
        const Reader record{src.slice(p, src.word(p))};
        const auto data = p + record.word(8);
        format = record.word(24);
        shift = record.byte(28);
        stride = record.byte(29);
        count = record.half(30);
        unsigned size{};
        if (group == 4) {
            constexpr std::array<unsigned, 6> widths{2, 3, 4, 2, 3, 4};
            require(format < widths.size() && colorFormat < widths.size() && count, "bad vertex color format");
            stride = widths[format];
            format = colorFormat;
            size = (count - 1) * stride + widths[format];
        } else {
            // Positions may omit Z and texture coordinates T.
            const bool full = record.word(20) != 0;
            components = group == 2 ? (full ? 3 : 2) : group == 3 ? 3 : (full ? 2 : 1);
            require(group != 3 || !full, "unsupported tangent basis");
            const auto width = format < 2 ? 1u : format < 4 ? 2u : 4u;
            require(format <= 4 && shift <= 31 && stride == width * components, "bad vertex format");
            size = stride * count;
        }
        // A wider color fetch can read past the end of its record, as the hardware reads memory.
        values = {src.slice(data, size)};
    }

    unsigned next(Reader stream, Offset& p) const {
        const auto index = mode == 2 ? stream.byte(p) : stream.half(p);
        p += mode - 1;
        require(index < count, "vertex index out of bounds");
        return index;
    }
    std::array<std::uint8_t, 4> rgba(unsigned index) const {
        const auto at = stride * index;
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
    float component(unsigned index, unsigned axis) const {
        if (axis >= components) return 0;
        const auto p = stride * index;
        int n;
        switch (format) {
            case 0: n = values.byte(p + axis); break;
            case 1: n = std::int8_t(values.byte(p + axis)); break;
            case 2: n = values.half(p + 2 * axis); break;
            case 3: n = std::int16_t(values.half(p + 2 * axis)); break;
            default: return values.real(p + 4 * axis);
        }
        return std::ldexp(float(n), -int(shift));
    }
    Vector xyz(unsigned index) const { return {component(index, 0), component(index, 1), component(index, 2)}; }
};

std::vector<Vector> readArray(const MeshData& src, unsigned group, unsigned index) {
    const Attribute values(src, group, index, 3);
    std::vector<Vector> result;
    for (unsigned i = 0; i < values.count; ++i) result.push_back(values.xyz(i));
    return result;
}

void geometry(const MeshData& src, Model& result, Draw& draw) {
    const auto polygon = src.record(10, draw.shape, 96);
    const Reader shape{src.slice(polygon, src.word(polygon))};
    const Offset setup = 24 + Offset(shape.word(32));
    require(shape.half(setup + 10) == 0x0850 && shape.half(setup + 16) == 0x0860 && shape.half(setup + 32) == 0x0870,
            "invalid vertex setup");
    const auto matrix = shape.word(8), layout = shape.word(setup + 12), uvLayout = shape.word(setup + 18);
    const bool indexedMatrices = (layout & 1) != 0;
    require((layout & ~0x1ffffu) == 0 && uvLayout <= 65535 && (indexedMatrices || matrix < result.matrices.size()),
            "invalid polygon layout");
    // Texture matrix indices select per-vertex texture matrices. Coordinates
    // generated here use each material's own matrices, so skip them.
    const unsigned textureIndices = std::popcount((layout >> 1) & 0xffu);
    const Reader stream{shape.slice(36 + Offset(shape.word(44)), shape.word(40))};
    const auto vertexCount = shape.word(64);
    const Attribute positions(src, 2, shape.half(72), layout >> 9);
    const Attribute normals(src, 3, shape.half(74), layout >> 11);
    const Attribute colors(src, 4, shape.half(76), layout >> 13, (shape.word(setup + 34) >> 14) & 7);
    const Attribute secondColor(src, 4, shape.half(78), layout >> 15, (shape.word(setup + 34) >> 18) & 7);
    require(positions.mode, "missing positions");
    draw.positions = positions.name;
    draw.normals = normals.name;
    std::array<Attribute, 8> coords{};
    for (unsigned j = 0; j < 8; ++j)
        if ((uvLayout >> (2 * j)) & 3) coords[j] = Attribute(src, 5, shape.half(80 + 2 * j), uvLayout >> (2 * j));
    draw.triangles.reserve(Offset(3) * shape.word(68));
    std::array<unsigned, 10> palette;
    palette.fill(matrix);
    Offset p = 0, vertices = 0;
    while (p < stream.data.size()) {
        const auto command = stream.byte(p++);
        if (command == 0) continue;
        if (command == 0x20 || command == 0x28 || command == 0x30) {
            const auto source = stream.half(p), address = stream.half(p + 2) & 4095;
            require(source < result.matrices.size(), "invalid matrix source");
            if (command == 0x20) {
                require(address % 12 == 0 && address / 12 < palette.size(), "invalid matrix slot");
                palette[address / 12] = source;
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
        Vertex previous, last, first;
        for (unsigned i = 0; i < count; ++i) {
            Vertex v;
            const auto selector = indexedMatrices ? stream.byte(p++) : 0;
            require(selector % 3 == 0 && selector < 30, "invalid matrix selector");
            v.matrix = palette[selector / 3];
            require(v.matrix < result.matrices.size() && !result.matrices[v.matrix].empty(), "unbound matrix");
            stream.slice(p, textureIndices);
            p += textureIndices;
            v.positionIndex = positions.next(stream, p);
            v.position = positions.xyz(v.positionIndex);
            if (normals.mode) {
                v.normalIndex = normals.next(stream, p);
                v.normal = normals.xyz(v.normalIndex);
            }
            if (colors.mode) v.color0 = colors.rgba(colors.next(stream, p));
            if (secondColor.mode) v.color1 = secondColor.rgba(secondColor.next(stream, p));
            for (unsigned j = 0; j < 8; ++j) {
                if (!coords[j].mode) continue;
                const auto at = coords[j].next(stream, p);
                v.uv[j] = {coords[j].component(at, 0), coords[j].component(at, 1)};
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
    // Custom exports can overstate the totals and pad the stream with no-ops;
    // overruns and unknown commands are still rejected above.
    require(vertices > 0 || vertexCount == 0, "empty shape");
}

void drawLists(const MeshData& src, Model& result) {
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
            require(draw.material < result.materials.size() && draw.shape < src.groups[10].size() &&
                        !result.bones.empty(),
                    "bad draw index");
            // The visibility node of some custom exports is out of range; use the root.
            if (draw.bone >= result.bones.size()) draw.bone = 0;
            try {
                geometry(src, result, draw);
            } catch (const std::exception& e) {
                throw std::runtime_error(std::string(e.what()) + " in shape " + std::string(src.groups[10][draw.shape].name));
            }
            result.draws.push_back(std::move(draw));
        }
    }
    for (unsigned i = 0; i < src.groups[2].size(); ++i)
        result.positions[std::string(src.groups[2][i].name)] = readArray(src, 2, i);
    for (unsigned i = 0; i < src.groups[3].size(); ++i)
        result.normals[std::string(src.groups[3][i].name)] = readArray(src, 3, i);
}

void readTextures(Reader file, const Table& groups, Resource& result) {
    const auto textures = find(groups, "Textures(NW4R)");
    if (!textures) return;
    for (const auto& [name, p] : file.table(textures)) {
        const auto version = file.word(p + 8);
        require(file.word(p) == 0x54455830 && version >= 1 && version <= 3, "unsupported TEX0 version");
        const Reader texture{file.slice(p, file.word(p + 4))};
        Offset start = texture.word(16);
        const auto format = texture.word(32), count = texture.word(36);
        unsigned width = texture.half(28), height = texture.half(30);
        require(start >= 48 && width && height && width <= 1024 && height <= 1024 && count &&
                    count <= unsigned(std::bit_width(std::max(width, height))),
                "bad texture dimensions");
        if (format > 6 && format != 14) continue;  // Palette formats need a separate palette resource.
        const unsigned tileWidth = format <= 2 || format == 14 ? 8 : 4;
        const unsigned tileHeight = format == 0 || format == 14 ? 8 : 4;
        const unsigned tileBytes = format == 6 ? 64 : 32;
        auto& levels = result.textures[std::string(name)];
        levels.minLod = texture.real(40);
        levels.maxLod = texture.real(44);
        for (unsigned i = 0; i < count; ++i) {
            const auto size = tileBytes * ((width + tileWidth - 1) / tileWidth) * ((height + tileHeight - 1) / tileHeight);
            levels.images.push_back(decodeTiled(format, int(width), int(height), texture.slice(start, size)));
            start += size;
            width = std::max(1u, width / 2);
            height = std::max(1u, height / 2);
        }
    }
}

}  // namespace

struct Animations {
    std::map<std::string, Offset> clips;  // Name and kind to offset.
    Bytes data;
};

struct Animator::Bound {
    float duration{};
    bool loop{true}, centered{};
    std::vector<BoneTrack> bones;
    std::vector<TextureTrack> textures;
    std::vector<MorphTrack> morphs;
    std::vector<ColorTrack> colors;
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

Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix out{};
    for (unsigned r = 0; r < 12; r += 4) {
        for (unsigned c = 0; c < 4; ++c)
            out[r + c] = std::fma(a[r + 2], b[c + 8], std::fma(a[r + 1], b[c + 4], a[r] * b[c]));
        out[r + 3] += a[r + 3];
    }
    return out;
}

Matrix localMatrix(const Bone& bone) {
    const auto r = rotationMatrix(bone.rotation);
    Matrix m{};
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned j = 0; j < 3; ++j) m[4 * i + j] = r[3 * i + j] * bone.scale[j];
        m[4 * i + 3] = bone.translation[i];
    }
    return m;
}

Resource loadResource(View brres, std::string_view only) {
    const Reader source{brres};
    require(source.word(0) == 0x62726573 && source.half(4) == 0xfeff, "expected BRRES");
    const Reader file{source.slice(0, source.word(8))};
    const auto root = file.half(12);
    require(file.word(root) == 0x726f6f74, "missing root");
    const auto groups = file.table(root + 8);
    Resource result;
    readTextures(file, groups, result);
    if (const auto models = find(groups, "3DModels(NW4R)")) {
        const auto entries = file.table(models);
        const bool named = std::any_of(entries.begin(), entries.end(), [&](const Entry& e) { return e.name == only; });
        for (const auto& [name, offset] : entries) {
            if (!only.empty() && (named ? name != only : entries.size() != 1)) continue;
            Model model;
            model.name = name;
            const char* stage = "header";
            try {
                const MeshData src(file, offset);
                stage = "skeleton";
                skeleton(src, model);
                stage = "materials";
                materials(src, result.textures, model);
                stage = "shapes";
                drawLists(src, model);
            } catch (const std::exception& e) {
                throw std::runtime_error(std::string(e.what()) + " in " + model.name + " " + stage);
            }
            result.models.emplace(model.name, std::move(model));
        }
    }
    auto animations = std::make_shared<Animations>();
    animations->data.assign(file.data.begin(), file.data.end());
    for (const auto& [group, kind] : {std::pair{"AnmChr(NW4R)", 'c'}, {"AnmTexSrt(NW4R)", 't'}, {"AnmShp(NW4R)", 's'},
                                      {"AnmClr(NW4R)", 'l'}}) {
        if (const auto clips = find(groups, group))
            for (const auto& [name, offset] : file.table(clips)) animations->clips[std::string(name) + kind] = offset;
    }
    result.animations = std::move(animations);
    return result;
}

Animator::Animator(const Resource& resource, const Model& model, std::string_view name) {
    auto result = std::make_shared<Bound>();
    const Reader src{resource.animations->data};
    bool any = false;
    for (const char kind : {'c', 't', 's', 'l'}) {
        const auto found = resource.animations->clips.find(std::string(name) + kind);
        if (found == resource.animations->clips.end()) continue;
        any = true;
        const auto base = found->second;
        const Reader clip{src.slice(base, src.word(base + 4))};
        const auto tracks = src.table(base + clip.word(16));
        if (kind == 'c') {
            require(clip.word(0) == 0x43485230 && clip.word(8) == 5, "expected CHR0 version 5");
            const unsigned frames = clip.half(32);
            result->duration = float(frames);
            result->loop = clip.word(36) != 0;
            for (const auto& [boneName, at] : tracks) {
                const auto bone = std::find_if(model.bones.begin(), model.bones.end(),
                                               [&](const Bone& b) { return b.name == boneName; });
                if (bone == model.bones.end()) continue;
                BoneTrack track;
                track.bone = unsigned(bone - model.bones.begin());
                const auto flags = src.word(at + 4);
                Offset p = at + 8;
                auto read = [&](std::array<Curve, 3>& channels, unsigned format, unsigned fixedBit, unsigned count) {
                    for (unsigned i = 0; i < count; ++i, p += 4) {
                        if (!format || (flags & (1u << (fixedBit + i))))
                            channels[i] = Curve::fixed(src.real(p));
                        else
                            channels[i] = Curve::read(src, at + src.word(p), format, frames);
                    }
                    if (count == 1) channels[1] = channels[2] = channels[0];
                };
                // Bits 22 to 24 mark stored scale, rotation and translation.
                track.hasScale = flags & (1u << 22);
                track.hasRotation = flags & (1u << 23);
                track.hasTranslation = flags & (1u << 24);
                if (track.hasScale) read(track.scale, flags >> 25 & 3, 13, (flags & 16) ? 1 : 3);
                if (track.hasRotation) read(track.rotation, flags >> 27 & 7, 16, 3);
                if (track.hasTranslation) read(track.translation, flags >> 30, 19, 3);
                result->bones.push_back(std::move(track));
            }
        } else if (kind == 't') {
            require(clip.word(0) == 0x53525430 && clip.word(8) == 5, "expected SRT0 version 5");
            result->duration = clip.half(32);
            result->loop = clip.word(40) != 0;
            // Maya transforms use the map corner, 3ds Max transforms its center.
            require(clip.word(36) == 0 || clip.word(36) == 2, "unsupported texture matrix mode");
            result->centered = clip.word(36) == 2;
            for (const auto& [materialName, at] : tracks) {
                const auto material = std::find_if(model.materials.begin(), model.materials.end(),
                                                   [&](const Material& m) { return m.name == materialName; });
                if (material == model.materials.end()) continue;
                const auto mask = src.word(at + 4);
                require(!src.word(at + 8), "unsupported indirect texture animation");
                auto next = at + 12;
                for (unsigned j = 0; j < 8; ++j) {
                    if (!(mask & (1u << j))) continue;
                    TextureTrack track;
                    track.material = unsigned(material - model.materials.begin());
                    track.unit = j;
                    const auto ref = at + src.word(next);
                    next += 4;
                    const auto flags = src.word(ref);
                    auto field = ref + 4;
                    // Texture curves use offsets relative to their offset field.
                    auto channel = [&](unsigned bit) {
                        auto curve = flags & (1u << bit) ? Curve::fixed(src.real(field))
                                                         : Curve::read(src, field + src.word(field));
                        field += 4;
                        return curve;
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
                    if (j < material->samplers.size()) result->textures.push_back(std::move(track));
                }
            }
        } else if (kind == 'l') {
            require(clip.word(0) == 0x434c5230 && clip.word(8) == 4, "expected CLR0 version 4");
            const unsigned frames = clip.half(32);
            // A color clip beside a bone, texture or morph clip keeps their timing.
            if (result->bones.empty() && result->textures.empty() && result->morphs.empty()) {
                result->duration = float(frames);
                result->loop = clip.word(36) != 0;
            }
            for (const auto& [materialName, at] : tracks) {
                const auto material = std::find_if(model.materials.begin(), model.materials.end(),
                                                   [&](const Material& m) { return m.name == materialName; });
                if (material == model.materials.end()) continue;
                // Two flag bits per target: present, then constant.
                const auto flags = src.word(at + 4);
                auto field = at + 8;
                for (unsigned target = 0; target < 11; ++target) {
                    if (!(flags >> (2 * target) & 1)) continue;
                    ColorTrack track;
                    track.material = unsigned(material - model.materials.begin());
                    track.target = target;
                    track.mask = src.word(field);
                    if (flags >> (2 * target + 1) & 1) {
                        track.colors.push_back(src.word(field + 4));
                    } else {
                        // Frame colors are relative to their offset field.
                        const auto values = field + 4 + std::int32_t(src.word(field + 4));
                        for (unsigned k = 0; k <= frames; ++k) track.colors.push_back(src.word(values + 4 * k));
                    }
                    field += 8;
                    result->colors.push_back(std::move(track));
                }
            }
        } else {
            require(clip.word(0) == 0x53485030 && clip.word(8) == 4, "expected SHP0 version 4");
            result->duration = clip.half(0x24);
            result->loop = clip.word(0x28) != 0;
            const auto strings = base + clip.word(0x14);
            auto label = [&](unsigned index) {
                require(index < clip.half(0x26), "bad morph target");
                return std::string(src.name(strings + src.word(strings + 4 * index)));
            };
            for (const auto& [shapeName, at] : tracks) {
                const auto base = label(src.half(at + 8));
                for (unsigned d = 0; d < model.draws.size(); ++d) {
                    if (model.draws[d].positions != base) continue;
                    MorphTrack track;
                    track.draw = d;
                    track.base = base;
                    const unsigned count = src.half(at + 10);
                    const auto fixed = src.word(at + 12);
                    // The target list is relative to the track, curves to their fields.
                    const auto indices = at + src.word(at + 16);
                    for (unsigned k = 0; k < count; ++k) {
                        const auto field = at + 20 + 4 * k;
                        auto curve = fixed & (1u << k) ? Curve::fixed(src.real(field))
                                                       : Curve::read(src, field + src.word(field));
                        track.targets.emplace_back(label(src.half(indices + 2 * k)), std::move(curve));
                    }
                    require(model.positions.contains(track.base), "unknown morph base");
                    for (const auto& [target, curve] : track.targets)
                        require(model.positions.contains(target), "unknown morph target");
                    result->morphs.push_back(std::move(track));
                }
            }
        }
    }
    if (any) bound = std::move(result);
}

float Animator::duration() const { return bound ? bound->duration : 0; }
bool Animator::morphs() const { return bound && !bound->morphs.empty(); }

void Animator::apply(Model& model, float frame) const {
    if (!bound) return;
    require(std::isfinite(frame) && frame >= 0, "invalid animation frame");
    const float time = bound->duration <= 0 ? 0
                       : bound->loop        ? std::fmod(frame, bound->duration)
                                            : std::min(frame, bound->duration);
    for (const auto& track : bound->bones) {
        auto& bone = model.bones.at(track.bone);
        for (unsigned i = 0; i < 3; ++i) {
            bone.scale[i] = track.hasScale ? track.scale[i].sample(time) : 1.f;
            bone.rotation[i] = track.hasRotation ? track.rotation[i].sample(time) : 0.f;
            bone.translation[i] = track.hasTranslation ? track.translation[i].sample(time) : 0.f;
        }
    }
    for (const auto& track : bound->textures) {
        model.materials.at(track.material).centered = bound->centered;
        auto& s = model.materials.at(track.material).samplers.at(track.unit);
        s.scaleS = track.scaleS.sample(time);
        s.scaleT = track.scaleT.sample(time);
        s.rotation = track.rotation.sample(time);
        s.translateS = track.translateS.sample(time);
        s.translateT = track.translateT.sample(time);
    }
    for (const auto& track : bound->colors)
        applyColor(model.materials.at(track.material), track, sampleColor(track, time));
    for (const auto& track : bound->morphs) {
        auto& draw = model.draws.at(track.draw);
        const auto& base = model.positions.at(track.base);
        const auto* baseNormals = model.normals.contains(draw.normals) ? &model.normals.at(draw.normals) : nullptr;
        struct Weight {
            const std::vector<Vector>* positions;
            const std::vector<Vector>* normals;
            float value;
        };
        std::vector<Weight> weights;
        for (const auto& [target, curve] : track.targets) {
            const float w = curve.sample(time);
            const auto normals = model.normals.find(target);
            if (w != 0)
                weights.push_back({&model.positions.at(target),
                                   baseNormals && normals != model.normals.end() ? &normals->second : nullptr, w});
        }
        for (auto& v : draw.triangles) {
            v.position = base.at(v.positionIndex);
            if (baseNormals) v.normal = baseNormals->at(v.normalIndex);
            const auto origin = v.position, normal = v.normal;
            for (const auto& w : weights) {
                const auto& t = w.positions->at(v.positionIndex);
                for (unsigned i = 0; i < 3; ++i) v.position[i] += w.value * (t[i] - origin[i]);
                if (!w.normals) continue;
                const auto& n = w.normals->at(v.normalIndex);
                for (unsigned i = 0; i < 3; ++i) v.normal[i] += w.value * (n[i] - normal[i]);
            }
        }
    }
}

}  // namespace native::object
