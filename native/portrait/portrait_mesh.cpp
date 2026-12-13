#include "portrait_mesh.hpp"

#include <bit>
#include <cmath>
#include <stdexcept>
#include <string_view>

#include "menu_resources.hpp"

namespace native::portrait {
namespace {
using Span = std::span<const std::uint8_t>;
using Vec = std::array<float, 3>;
struct View {
    Span data;
    [[noreturn]] static void invalid() { throw std::runtime_error("Invalid portrait resource"); }
    Span slice(std::size_t pos, std::size_t count) const {
        if (pos > data.size() || count > data.size() - pos) invalid();
        return data.subspan(pos, count);
    }
    std::uint8_t byte(std::size_t p) const { return slice(p, 1)[0]; }
    unsigned half(std::size_t p) const {
        auto s = slice(p, 2);
        return s[0] * 256u + s[1];
    }
    int fixed(std::size_t p) const { return static_cast<std::int16_t>(half(p)); }
    std::uint32_t word(std::size_t p) const { return half(p) * 65536u + half(p + 2); }
    float number(std::size_t p) const {
        const float n = std::bit_cast<float>(word(p));
        if (!std::isfinite(n) || std::abs(n) > 32767) invalid();
        return n;
    }
    bool named(std::size_t p, std::string_view name) const {
        const auto s = slice(p, name.size());
        return std::equal(s.begin(), s.end(), name.begin());
    }
    std::size_t resolve(std::size_t directory, std::string_view name) const {
        const auto count = word(directory + 4);
        if (count > 65535) invalid();
        for (std::size_t i = 0; i < count; i++) {
            const auto fields = directory + 32 + 16 * i;
            const std::size_t string = directory + word(fields);
            if (named(string, name) && !byte(string + name.size())) return directory + word(fields + 4);
        }
        invalid();
    }
};
struct Resources {
    View file;
    View entry(unsigned group, unsigned id) const {
        if (group >= file.half(0)) View::invalid();
        const std::size_t start = file.word(4 + 4 * group);
        const unsigned count = file.half(start);
        if (id >= count) View::invalid();
        const std::size_t data = start + 4 * (count + 2);
        const std::size_t first = file.word(start + 4 * (id + 1));
        const std::size_t last = file.word(start + 4 * (id + 2));
        return {file.slice(data + first, last - first)};
    }
    Texture image(unsigned group, unsigned id) const {
        const View resource = entry(group, id);
        const unsigned start = resource.word(28);
        return decodeTiled(resource.byte(0), resource.half(2), resource.half(4),
                           resource.slice(start, resource.data.size() - start));
    }
};

struct Placement {
    int scale = 256;
    std::array<int, 3> shift{};
};

struct Shape {
    const HeadPose& pose;
    unsigned size;

    Triangles read(View shape, std::string_view name, bool textured, Placement placement = {}) const {
        if (!shape.named(0, name)) View::invalid();
        std::size_t cursor = name == "face" ? 40 : 4;
        auto array = [&](std::size_t stride) {
            const auto length = shape.half(cursor) * stride;
            View view{shape.slice(cursor + 2, length)};
            cursor += 2 + length;
            return view;
        };
        const View points = array(6), normals = array(6);
        const View uv = textured ? array(4) : View{};
        auto next = [&] { return shape.byte(cursor++); };
        auto vertex = [&] {
            const unsigned p = 6 * next(), n = 6 * next();
            Vec point{}, normal{};
            for (unsigned i = 0; i < 3; i++) {
                const int v = points.fixed(p + 2 * i);
                point[i] = float(((v * placement.scale) >> 8) + placement.shift[i]) / 256;
                normal[i] = normals.fixed(n + 2 * i) / 16384.f;
            }
            const unsigned a = textured ? 4 * next() : 0;
            const float u = textured ? uv.fixed(a) / 8192.f : point[0];
            const float v = textured ? uv.fixed(a + 2) / 8192.f : point[1];
            return projectVertex(size, pose.transform, pose.normalMatrix, point, normal, u, v, 1.f);
        };
        Triangles output;
        const unsigned groups = next();
        for (unsigned i = 0; i < groups; i++) {
            const auto count = next(), type = next();
            if (count < 3 || (type == 0x90 && count % 3 != 0) || (type != 0x98 && type != 0x90 && type != 0xa0))
                View::invalid();
            Vertex a = vertex(), b = vertex();
            for (unsigned j = 2; j < count; j++) {
                Vertex c = vertex();
                const bool flip = type == 0x98 && (j & 1);
                if (type != 0x90 || j % 3 == 2) output.insert(output.end(), {flip ? b : a, flip ? a : b, c});
                if (type != 0xa0) a = b;
                b = c;
            }
        }
        return output;
    }
};

// The fixed profile uses straight brows and eyes. The second quad of each
// pair mirrors the first and rotates by one full turn in single precision.
Patch patch(Feature feature, int side, float width, float height, float centerY) {
    constexpr float stretchX = .8896146416664124f, stretchY = .927667498588562f;
    constexpr float step = 1.076094388961792f;
    // The size parameter is a float, but the width and height factors multiply in double.
    constexpr double scale = 1.0 + double(.4f * 4);
    constexpr float angle = 360.f * .01745329238474369f;
    const float sin = side > 0 ? std::sin(angle) : 0.f;
    const float dx = 2.f * float(width * scale), dy = 2.f * float(height * scale);
    const float tx = 2.f * (32 + side * (2 * stretchX));
    const float ty = 2.f * (centerY + step * (feature == Feature::mouth ? 13 : feature == Feature::eyes ? 12 : 10));
    auto project = [&](float x, float y, float u, float v) {
        float px = dx * stretchX * x + (-sin * dy) * stretchX * y + tx;
        float py = (sin * dx) * stretchY * x + dy * stretchY * y + ty;
        float cx = ((px * (2.f / 608) - 1) * 304 + 304) * (2.f / 640) - 1;
        float cy = ((py * (-2.f / 448) + 1) * -224 + 224) * (2.f / 528) - 1;
        return Vertex{cx, cy, 0, 0, 0, 0, 1, u, v};
    };
    const float right = side < 0 ? 0.f : side > 0 ? 1.f : .5f;
    const float endU = side > 0 ? 0.f : 1.f;
    return {feature,
            {project(right, -.5f, endU, 0), project(right, .5f, endU, 1), project(right - 1, .5f, 1 - endU, 1),
             project(right - 1, -.5f, 1 - endU, 0)}};
}
}  // namespace

const Profile& guestProfile(unsigned guest) {
    // Model and color choices in the same order as the two rows in the guest picker.
    static constexpr Profile profiles[] = {
        {68, 6, 2, {152, 80, 48}, {30, 26, 24}, {0, 0, 0}, {0, 130, 35}},
        {55, 6, 2, {240, 216, 196}, {122, 89, 40}, {88, 104, 184}, {5, 60, 170}},
        {33, 6, 2, {255, 188, 128}, {56, 32, 21}, {0, 0, 0}, {180, 0, 0}},
        {24, 0, 4, {216, 136, 80}, {30, 26, 24}, {0, 0, 0}, {255, 210, 0}},
        {14, 0, 4, {240, 216, 196}, {193, 159, 100}, {72, 128, 104}, {60, 150, 240}},
        {12, 0, 4, {240, 216, 196}, {56, 32, 21}, {0, 0, 0}, {255, 135, 165}},
    };
    if (guest >= std::size(profiles)) throw std::invalid_argument("Unknown guest portrait");
    return profiles[guest];
}

Head makeHead(const Archive& faceFiles, const HeadPose& pose, unsigned size, const Profile& profile) {
    const Resources resources{{faceFiles.at("RFL_Res.dat")}};
    const View face = resources.entry(3, 0);
    const Shape mesh{pose, size};
    // The nose uses the face's anchor and preserves the resource's 8.8 precision.
    Placement nose{int((.4f + .175f * 4) * 256),
                   {int(face.number(4) * 256), int((face.number(8) - 1.5f) * 256), int(face.number(12) * 256)}};
    Head h{};
    h.nose = mesh.read(resources.entry(13, 1), "nose", false, nose);
    auto forehead = mesh.read(resources.entry(5, profile.hair), "frhd", false);
    h.nose.insert(h.nose.end(), forehead.begin(), forehead.end());
    h.hair = mesh.read(resources.entry(8, profile.hair), "hair", false);
    h.face = mesh.read(face, "face", true);
    h.mask = mesh.read(resources.entry(9, 0), "mask", true);
    h.outline = mesh.read(resources.entry(14, 1), "nsln", true, nose);
    h.faceDetail = resources.image(4, 0);
    h.noseDetail = resources.image(15, 1);
    h.eyebrows = resources.image(2, profile.brows);
    h.eyes = resources.image(1, profile.eyes);
    h.mouth = resources.image(11, 23);
    h.features = {
        patch(Feature::mouth, 0, 6.1875f, 4.5f, 29.2588501f), patch(Feature::brows, -1, 5.0625f, 4.5f, 16.5498066f),
        patch(Feature::brows, 1, 5.0625f, 4.5f, 16.5498066f), patch(Feature::eyes, -1, 5.34375f, 4.5f, 18.4515247f),
        patch(Feature::eyes, 1, 5.34375f, 4.5f, 18.4515247f)};
    return h;
}

std::vector<Texture> clothingTextures(const Archive& bodyFiles) {
    const View file{bodyFiles.at("ma_mii_f.brres")};
    if (!file.named(0, "bres")) View::invalid();
    const auto textures = file.resolve(file.half(12) + 8, "Textures(NW4R)");
    const auto image = file.resolve(textures, "ma_mii_f_all");
    if (!file.named(image, "TEX0")) View::invalid();
    const View tex{file.slice(image, file.word(image + 4))};
    const unsigned width = tex.half(28), height = tex.half(30), levels = tex.word(36);
    if (tex.word(32) != 14 || width != 256 || height != 128 || levels != 5) View::invalid();
    std::size_t at = tex.word(16);
    std::vector<Texture> result;
    for (unsigned i = 0; i < levels; i++) {
        const unsigned w = width >> i, h = height >> i;
        result.push_back(decodeTiled(14, w, h, tex.slice(at, w * h / 2)));
        at += w * h / 2;
    }
    return result;
}
}  // namespace native::portrait
