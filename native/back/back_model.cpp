#include "back_model.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "driver_material.hpp"
#include "driver_model.hpp"
#include "menu_resources.hpp"

namespace native::back {
namespace {

using Offset = std::size_t;
using View = std::span<const std::uint8_t>;
using Name = std::string_view;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string("Menu model: ") + message);
}

struct Entry {
    Name name;
    Offset offset;
};
using Table = std::vector<Entry>;

Offset find(const Table& table, Name key) {
    for (const auto& entry : table)
        if (entry.name == key) return entry.offset;
    throw std::runtime_error("Menu model: missing " + std::string(key));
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
        require(size && size <= 255 && byte(p + size) == 0, "invalid name");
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
    bool race{};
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
    // The draw count may exclude helper nodes that still have a bind pose.
    const auto drawMatrices = src.word(src.base + 0x68), matrices = src.word(src.base + 0x8c);
    require(drawMatrices > 0 && drawMatrices <= matrices && matrices <= 65535 &&
                (drawMatrices == matrices || (src.race && src.groups[1].size() == matrices)),
            "bad matrix table");
    result.envelopes.resize(matrices);
    auto tree = find(src.groups[0], "NodeTree");
    for (unsigned i = 0; i < src.groups[1].size(); ++i, tree += 5) {
        const auto p = src.record(1, i, 208);
        Bone b;
        b.name = src.groups[1][i].name;
        b.matrix = src.word(p + 16);
        b.flags = src.word(p + 20);
        require(src.word(p + 12) == i && b.matrix < matrices && src.word(src.base + 0x90 + 4 * b.matrix) == i,
                "bad bone matrix");
        require(src.byte(tree) == 2 && src.half(tree + 1) == i, "bad node tree");
        const auto parent = std::int32_t(src.word(p + 92));
        if (parent) {
            require(parent < 0 && std::int64_t(p) + parent >= 0, "invalid parent");
            const auto parentOffset = Offset(std::int64_t(p) + parent);
            const auto id = src.word(parentOffset + 12);
            require(id < i && src.groups[1][id].offset == parentOffset && result.bones[id].matrix == src.half(tree + 3),
                    "bad parent matrix");
            b.parent = int(id);
        } else {
            require(src.half(tree + 3) == 0, "bad root");
        }
        result.bones.push_back(std::move(b));
    }
    require(!result.bones.empty() && src.byte(tree) == 1, "incomplete node tree");

    // Single-bone entries map matrix IDs to bones. The subsequent weighted
    // entries refer to these IDs, which need not match the bone indices.
    for (const auto& def : src.groups[0]) {
        if (def.name != "NodeMix") continue;
        auto p = def.offset;
        while (src.byte(p) != 1) {
            const auto type = src.byte(p);
            const auto target = src.half(p + 1);
            auto& weights = result.envelopes.at(target);
            require(weights.empty(), "duplicate envelope");
            if (type == 5) {
                const auto bone = src.half(p + 3);
                require(result.bones.at(bone).matrix == target, "bad envelope bone");
                weights.push_back({bone, 1.f});
                p += 5;
            } else {
                const auto count = src.byte(p + 3);
                require(type == 3 && count >= 2 && src.word(src.base + 0x90 + 4 * target) == 0xffffffffu,
                        "bad envelope definition");
                p += 4;
                float total = 0;
                for (unsigned i = 0; i < count; ++i, p += 6) {
                    const auto& source = result.envelopes.at(src.half(p));
                    const auto weight = src.real(p + 2);
                    require(source.size() == 1 && &source != &weights && weight >= 0, "bad influence");
                    weights.push_back({source.front().bone, weight});
                    total += weight;
                }
                require(std::abs(total - 1.f) < .00001f, "invalid total weight");
            }
        }
    }
    for (unsigned m = 0; m < matrices; ++m)
        if (result.envelopes[m].empty()) {
            const auto bone = src.word(src.base + 0x90 + 4 * m);
            require(result.bones.at(bone).matrix == m, "missing envelope");
        }
}

void bindPose(const MeshData& src, Model& result) {
    // Some exports append a disconnected copy of the skeleton with undefined
    // transforms. Only prune a trailing tree if no draw or influence uses it
    // and its matrix slots form a contiguous suffix.
    auto& bones = result.bones;
    if (std::any_of(bones.begin() + 1, bones.end(), [](const Bone& b) { return b.parent < 0; })) {
        unsigned lastUsed = 0;
        for (const auto& weights : result.envelopes)
            for (const auto& influence : weights) lastUsed = std::max(lastUsed, influence.bone);
        for (const auto& draw : result.draws) {
            lastUsed = std::max(lastUsed, draw.bone);
            for (const auto& v : draw.triangles)
                if (result.envelopes[v.matrix].empty())
                    lastUsed = std::max(lastUsed, src.word(src.base + 0x90 + 4 * v.matrix));
        }
        for (Offset start = lastUsed + 1; start < bones.size(); ++start) {
            if (bones[start].parent >= 0) continue;
            const auto firstSlot = result.envelopes.size() - (bones.size() - start);
            bool isolated = true;
            for (Offset j = start; j < bones.size(); ++j)
                isolated &= bones[j].matrix == firstSlot + (j - start) &&
                            (bones[j].parent < 0 || Offset(bones[j].parent) >= start);
            if (isolated) {
                bones.resize(start);
                result.envelopes.resize(firstSlot);
                break;
            }
        }
    }
    for (unsigned i = 0; i < bones.size(); ++i) {
        auto& b = bones[i];
        const auto p = src.groups[1][i].offset;
        b.scale = src.vector<3>(p + 32);
        b.rotation = src.vector<3>(p + 44);
        b.translation = src.vector<3>(p + 56);
        b.bind = src.vector<12>(p + 112);
        // Rigid accessories can deliberately collapse to zero size. Their
        // bind matrix is singular, so only nonzero scales have an inverse.
        if (b.scale[0] && b.scale[1] && b.scale[2])
            b.inverse = src.vector<12>(p + 160);
        else
            require(result.envelopes[b.matrix].empty(), "singular envelope bone");
    }
}

Texture readPalette(Reader file, const Table& groups, Name name) {
    const auto p = find(file.table(find(groups, "Palettes(NW4R)")), name);
    const Reader palette{file.slice(p, file.word(p + 4))};
    const auto count = palette.half(28);
    require(palette.word(0) == 0x504c5430 && palette.word(8) == 1 && palette.word(24) == 1 && count && count <= 256 &&
                count % 16 == 0,
            "expected RGB565 palette");
    // One tile across gives the original linear order of the palette entries.
    return decodeTiled(4, 4, int(count / 4), palette.slice(palette.word(16), count * 2));
}

void readTextures(Reader file, const Table& groups, Model& result) {
    for (const auto& [name, p] : file.table(find(groups, "Textures(NW4R)"))) {
        const auto version = file.word(p + 8);
        require(file.word(p) == 0x54455830 && (version == 1 || version == 3), "unsupported TEX0 version");
        const Reader texture{file.slice(p, file.word(p + 4))};
        Offset start = texture.word(16);
        const auto format = texture.word(32), count = texture.word(36);
        unsigned width = texture.half(28), height = texture.half(30);
        require(start >= 40 && width && height && width <= 1024 && height <= 1024 && count &&
                    count <= unsigned(std::bit_width(std::max(width, height))),
                "bad texture dimensions");
        require(format == 1 || format == 4 || format == 5 || format == 9 || format == 14, "unsupported texture format");
        const auto palette = format == 9 ? readPalette(file, groups, name) : Texture{};
        const unsigned tileWidth = (format == 4 || format == 5) ? 4 : 8, tileHeight = format == 14 ? 8 : 4;
        auto& levels = result.textures[std::string(name)];
        require(levels.empty(), "duplicate texture");
        for (unsigned i = 0; i < count; ++i) {
            const auto size = 32 * ((width + tileWidth - 1) / tileWidth) * ((height + tileHeight - 1) / tileHeight);
            // C8 and I8 share an 8x4 byte tile. Resolve each C8 index with
            // the palette belonging to this texture before publishing RGBA.
            auto image = decodeTiled(format == 9 ? 1 : format, int(width), int(height), texture.slice(start, size));
            if (format == 9) {
                for (Offset q = 0; q < image.rgba.size(); q += 4) {
                    const auto entry = 4u * image.rgba[q];
                    require(entry < palette.rgba.size(), "bad palette index");
                    std::copy_n(palette.rgba.data() + entry, 4, image.rgba.data() + q);
                }
            }
            levels.push_back(std::move(image));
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
            require((src.race || result.textures.contains(sampler.name)) && sampler.unit == j && sampler.wrapS <= 2 &&
                        sampler.wrapT <= 2,
                    "bad sampler");
            const auto transform = 0x1b0 + 20 * j;
            sampler.scaleS = mat.real(transform);
            sampler.scaleT = mat.real(transform + 4);
            sampler.rotation = mat.real(transform + 8);
            sampler.translateS = mat.real(transform + 12);
            sampler.translateT = mat.real(transform + 16);
            sampler.mapping = mat.byte(0x252 + 52 * j);
            require(sampler.mapping <= 1, "unsupported texture mapping");
            m.samplers.push_back(std::move(sampler));
        }
        result.materials.push_back(std::move(m));
    }
}

struct Attribute {
    Reader values;
    unsigned mode{}, format{}, shift{}, stride{}, count{};

    Attribute(const MeshData& src, unsigned group, unsigned index, unsigned descriptor, unsigned colorFormat = 6)
        : mode(descriptor & 3) {
        if (!mode) {
            require(index == 0xffff && group >= 4, "missing vertex attribute");
            return;
        }
        require(mode >= 2, "expected indexed attribute");
        const auto p = src.record(group, index, 32);
        const Reader record{src.slice(p, src.word(p))};
        format = record.word(24);
        shift = record.byte(28);
        stride = record.byte(29);
        count = record.half(30);
        if (group == 4) {
            constexpr std::array<unsigned, 6> widths{2, 3, 4, 2, 3, 4};
            if (src.race && colorFormat < widths.size()) {
                // A few custom race models bind colors outside the declared
                // color record. Actual draws use the array stride and the
                // shape's packed color format. Keep reads inside the MDL0.
                require(shift && shift <= 4, "bad vertex color stride");
                const Offset start = p + record.word(8), limit = src.base + src.word(src.base + 4);
                require(start < limit && limit - start >= widths[colorFormat], "bad vertex color offset");
                format = colorFormat;
                stride = shift;
                count = unsigned(1 + (limit - start - widths[format]) / stride);
                values = {src.slice(start, limit - start)};
                return;
            }
            require(format < widths.size() && shift == widths[format], "bad vertex color format");
            stride = shift;
        } else {
            const auto width = format < 2 ? 1u : format < 4 ? 2u : 4u;
            require(format <= 4 && shift <= 31 && stride == width * (group == 5 ? 2 : 3), "bad vertex format");
        }
        values = {record.slice(record.word(8), stride * count)};
    }

    Offset next(Reader stream, Offset& p) const {
        const auto index = mode == 2 ? stream.byte(p) : stream.half(p);
        p += mode - 1;
        require(index < count, "vertex index out of bounds");
        return stride * index;
    }
    std::array<std::uint8_t, 4> rgba(Reader stream, Offset& p) const {
        const auto at = next(stream, p);
        if (format == 5) return values.color(at);
        constexpr std::array<unsigned, 6> widths{2, 3, 4, 2, 3, 4};
        const auto bytes = values.slice(at, widths.at(format));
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
    const auto matrix = shape.word(8), layout = shape.word(12), uvLayout = shape.word(16);
    const bool skinned = (layout & 1) != 0;
    const auto lightMaps = (layout >> 1) & 0xff;
    // The draw bone controls visibility. Rigid attachments may use a different
    // matrix, such as the eyes attached to the head above the driver's root.
    require((layout & ~0x1fe0fu) == 0 && uvLayout <= 0xffff &&
                (lightMaps == 0 || (skinned && (lightMaps == 2 || lightMaps == 6 || lightMaps == 7))) &&
                (skinned ? matrix == 0xffffffffu : matrix < result.envelopes.size()),
            "invalid polygon layout");
    const Attribute positions(src, 2, shape.half(72), layout >> 9);
    const Attribute normals(src, 3, shape.half(74), layout >> 11);
    unsigned colorFormat = 6;
    if (src.race && ((layout >> 13) & 3)) {
        const auto setup = shape.slice(24 + Offset(shape.word(32)), shape.word(28));
        if (setup.size() >= 38 && setup[32] == 8 && setup[33] == 0x70) colorFormat = (Reader{setup}.word(34) >> 14) & 7;
    }
    const Attribute colors(src, 4, shape.half(76), layout >> 13, colorFormat);
    const Attribute extraColor(src, 4, shape.half(78), layout >> 15);
    const Attribute coords(src, 5, shape.half(80), uvLayout);
    // Some custom exports retain additional channels. Discard their indices
    // only if the material uses the first channel and UV set exclusively.
    const auto& material = result.materials.at(draw.material);
    require(!extraColor.mode || material.channelCount <= 1, "multiple active colors");
    std::vector<Attribute> extraCoords;
    if (uvLayout > 3) {
        const auto materialOffset = src.record(8, draw.material, 0x418);
        const Reader mat{src.slice(materialOffset, src.word(materialOffset))};
        for (unsigned i = 0; i < material.samplers.size(); ++i) {
            const Offset gen = Offset(mat.word(60)) + 224 + 18 * i;
            require(mat.byte(gen) == 0x10 && mat.half(gen + 3) == 0x1040 + i && ((mat.word(gen + 5) >> 7) & 31) <= 5,
                    "multiple active UV sets");
        }
        for (unsigned i = 1; i < 8; ++i)
            if ((uvLayout >> (2 * i)) & 3)
                extraCoords.emplace_back(src, 5, shape.half(80 + 2 * i), uvLayout >> (2 * i));
    }
    const Reader stream{shape.slice(36 + Offset(shape.word(44)), shape.word(40))};
    const auto vertexCount = shape.word(64), faceCount = shape.word(68);
    require(faceCount && faceCount <= vertexCount && vertexCount <= stream.data.size() / 2, "bad polygon totals");
    draw.triangles.reserve(Offset(3) * faceCount);
    std::array<unsigned, 10> palette, reflection;
    palette.fill(matrix);
    reflection.fill(matrix);
    Offset p = 0, vertices = 0;
    while (p < stream.data.size()) {
        const auto command = stream.byte(p++);
        if (command == 0) continue;
        if (command == 0x20 || command == 0x28 || command == 0x30) {
            require(skinned, "unexpected matrix load");
            const auto source = stream.half(p), address = stream.half(p + 2) & 4095;
            require(source < result.envelopes.size(), "invalid matrix source");
            if (command == 0x30) {
                require(lightMaps && address >= 120 && address % 12 == 0, "invalid light map matrix slot");
                reflection.at(address / 12 - 10) = source;
                if (address == 120) draw.reflectionMatrix = source;
            } else if (command == 0x20) {
                require(address % 12 == 0, "invalid position matrix slot");
                palette.at(address / 12) = source;
            } else {
                require(address >= 0x400 && (address - 0x400) % 9 == 0 && palette.at((address - 0x400) / 9) == source,
                        "mismatched normal matrix");
            }
            p += 4;
            continue;
        }
        const auto count = stream.half(p);
        p += 2;
        require(count >= 3 && (command == 0x98 || (command == 0x90 && count % 3 == 0)), "unsupported primitive");
        vertices += count;
        require(vertices <= vertexCount, "excess polygon vertices");
        draw.counts.push_back(count);
        Vertex previous, last;
        for (unsigned i = 0; i < count; ++i) {
            Vertex v;
            const auto selector = skinned ? stream.byte(p++) : 0;
            require(selector % 3 == 0, "invalid matrix selector");
            v.matrix = palette.at(selector / 3);
            require(v.matrix < result.envelopes.size(), "unbound matrix");
            if (lightMaps) {
                require(reflection.at(selector / 3) == v.matrix, "mismatched light map matrix");
                for (int j = 0; j < std::popcount(lightMaps); ++j)
                    require(stream.byte(p++) == selector + 30, "invalid light map selector");
            }
            v.position = positions.xyz(stream, p);
            v.normal = normals.xyz(stream, p);
            if (colors.mode) v.color = colors.rgba(stream, p);
            if (extraColor.mode) extraColor.next(stream, p);
            if (coords.mode) {
                const auto uv = coords.next(stream, p);
                v.uv = {coords.component(uv, 0), coords.component(uv, 1)};
            }
            for (const auto& uv : extraCoords) uv.next(stream, p);
            if (command == 0x90) {
                draw.triangles.push_back(v);
            } else if (i >= 2) {
                if (i & 1)
                    draw.triangles.insert(draw.triangles.end(), {last, previous, v});
                else
                    draw.triangles.insert(draw.triangles.end(), {previous, last, v});
            }
            previous = last;
            last = v;
        }
    }
    require(vertices == vertexCount && draw.triangles.size() == Offset(3) * faceCount, "geometry count mismatch");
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
            draw.translucent = def.name == "DrawXlu";
            require(draw.material < result.materials.size() && draw.bone < result.bones.size() && !used.at(draw.shape),
                    "bad draw index");
            used[draw.shape] = true;
            geometry(src, result, draw);
            for (const auto count : draw.counts) vertices += count;
            faces += draw.triangles.size() / 3;
            result.draws.push_back(std::move(draw));
        }
    }
    require(!result.draws.empty() && result.draws.size() == used.size() &&
                (vertices == src.word(src.base + 0x5c) || (src.race && src.word(src.base + 0x5c) == vertices + 2)) &&
                faces == src.word(src.base + 0x60),
            "bad model totals");
}

Table rootGroups(Reader file) {
    require(file.word(0) == 0x62726573 && file.half(4) == 0xfeff && file.word(8) == file.data.size(), "expected BRRES");
    const auto root = file.half(12);
    require(file.word(root) == 0x726f6f74, "missing root");
    return file.table(root + 8);
}

Offset meshOffset(Reader file, const Table& groups, Name attachment = {}) {
    const auto models = file.table(find(groups, "3DModels(NW4R)"));
    for (const auto& entry : models) {
        if (attachment.empty() ? (entry.name == "model" || entry.name == "menu") : entry.name == attachment)
            return entry.offset;
    }
    if (!attachment.empty()) return 0;
    throw std::runtime_error("Menu model: missing primary mesh");
}

Model decodeMesh(const MeshData& src, const Table& groups) {
    Model result;
    skeleton(src, result);
    readTextures(src, groups, result);
    materials(src, result);
    drawLists(src, result);
    bindPose(src, result);
    return result;
}

unsigned field(Reader data, Offset p, unsigned id) {
    require(data.half(p) == 0x6100 + id, "bad material program");
    return data.word(p + 1) & 0xffffff;
}

driver::MaterialProgram program(const MeshData& src, unsigned index, const Material& material) {
    const auto p = src.record(8, index, 64);
    const Reader mat{src.slice(p, src.word(p))};
    const auto shaderOffset = p + mat.word(40);
    const Reader shader{src.slice(shaderOffset, src.word(shaderOffset))};
    require(material.name == src.groups[8][index].name && material.stageCount && material.stageCount <= 16 &&
                mat.byte(22) == material.stageCount && shader.byte(12) >= material.stageCount,
            "material mismatch");
    const Offset commands = mat.word(60);
    driver::MaterialProgram result;
    result.translucent = (mat.word(16) >> 31) != 0;
    result.alphaCompare = field(mat, commands, 0xf3);
    result.depthMode = field(mat, commands + 5, 0x40);
    result.blendMode = field(mat, commands + 15, 0x41);
    result.destinationAlpha = field(mat, commands + 20, 0x42);
    result.indirectCount = mat.byte(23);
    result.indirectOrder = field(shader, 112, 0x27);
    for (unsigned i = 0; i < 4; ++i) {
        const auto rg = field(shader, 37 + 20 * i, 0xf6 + 2 * i);
        const auto ba = field(shader, 47 + 20 * i, 0xf7 + 2 * i);
        result.swap[i] = {rg & 3, (rg >> 2) & 3, ba & 3, (ba >> 2) & 3};
    }
    // A 48-byte block holds two stages. The paired texture orders use 12
    // bits each, while the two constant selectors share the upper 20 bits.
    for (unsigned i = 0; i < material.stageCount; ++i) {
        const auto pair = i / 2, side = i % 2;
        const auto block = 128 + pair * 48;
        const auto constant = field(shader, block + 5, 0xf6 + pair);
        const auto order = field(shader, block + 10, 0x28 + pair);
        const auto color = field(shader, block + 15 + side * 5, 0xc0 + 2 * i);
        const auto alpha = field(shader, block + 25 + side * 5, 0xc1 + 2 * i);
        // Some custom materials space disabled indirect orders two slots
        // apart. A disabled order is zero regardless of the encoded slot.
        const auto indirectOffset = block + 35 + side * 5;
        const auto id = shader.byte(indirectOffset + 1);
        const auto indirect = field(shader, indirectOffset, id);
        require(id == 0x10 + i || (id == 0x10 + 2 * i && !indirect && i >= result.indirectCount), "bad indirect stage");
        result.stages.push_back(
            {color, alpha, (order >> (side * 12)) & 1023, (constant >> (4 + side * 10)) & 1023, indirect});
    }
    return result;
}

}  // namespace

Model loadModel(View brres) {
    const Reader file{brres};
    const auto groups = rootGroups(file);
    return decodeMesh(MeshData(file, meshOffset(file, groups)), groups);
}

}  // namespace native::back

namespace native::driver {
std::optional<back::Model> loadAttachment(std::span<const std::uint8_t> brres, std::string_view name) {
    if (name.empty()) return std::nullopt;
    const back::Reader file{brres};
    const auto groups = back::rootGroups(file);
    const auto offset = back::meshOffset(file, groups, name);
    if (!offset) return std::nullopt;
    const back::MeshData src(file, offset);
    // Some skins retain a named skeleton after removing its visible mesh.
    if (src.groups[10].empty()) {
        back::require(src.groups[8].empty() && !src.word(offset + 0x5c) && !src.word(offset + 0x60),
                      "invalid empty attachment");
        for (const auto& def : src.groups[0])
            if (def.name == "DrawOpa" || def.name == "DrawXlu")
                back::require(src.byte(def.offset) == 1, "draw on empty attachment");
        return std::nullopt;
    }
    return back::decodeMesh(src, groups);
}

std::vector<MaterialProgram> readMaterials(std::span<const std::uint8_t> brres, const back::Model& model,
                                           std::string_view attachment) {
    const back::Reader file{brres};
    const auto groups = back::rootGroups(file);
    const back::MeshData src(file, back::meshOffset(file, groups, attachment));
    back::require(src.groups[8].size() == model.materials.size(), "material count mismatch");
    std::vector<MaterialProgram> programs;
    programs.reserve(model.materials.size());
    for (unsigned i = 0; i < model.materials.size(); ++i) programs.push_back(back::program(src, i, model.materials[i]));
    return programs;
}
}  // namespace native::driver

namespace native::rider {

// Race BRRES files contain several independent meshes with shared textures.
std::map<std::string, back::Model> readModels(std::span<const std::uint8_t> data) {
    const back::Reader file{data};
    const auto groups = back::rootGroups(file);
    const auto models = file.table(back::find(groups, "3DModels(NW4R)"));
    back::Model shared;
    back::readTextures(file, groups, shared);
    std::map<std::string, back::Model> result;
    for (const auto& [name, offset] : models) {
        back::MeshData src(file, offset);
        src.race = true;
        if (src.groups[10].empty() && src.groups[8].empty() && !src.word(offset + 0x5c) && !src.word(offset + 0x60))
            continue;
        auto [it, inserted] = result.try_emplace(std::string(name));
        back::require(inserted, "duplicate part");
        auto& model = it->second;
        back::skeleton(src, model);
        back::materials(src, model);
        back::drawLists(src, model);
        back::bindPose(src, model);
        if (name == "model" || name == "model_cpu") {
            // Driver animations can replace a texture by any name in the archive.
            model.textures = shared.textures;
        } else {
            for (const auto& mat : model.materials)
                for (const auto& sampler : mat.samplers)
                    if (const auto found = shared.textures.find(sampler.name); found != shared.textures.end())
                        model.textures.try_emplace(found->first, found->second);
        }
    }
    return result;
}

}  // namespace native::rider
