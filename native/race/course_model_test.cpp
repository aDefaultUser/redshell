// check_course_model: course model reader edge cases on synthetic BRRES files (no disc files).
// Texture pattern keys after the clip, sampler camera and light references, and the light
// environment texture matrix.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "course_model.hpp"

using namespace native;
using namespace native::course;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

// A big-endian file assembled in place. Name and dictionary offsets are patched at the end.
struct File {
    struct Name {
        std::size_t field, base;
        std::string text;
    };
    struct Link {
        std::size_t field, base;
        const std::size_t* target;
    };
    Bytes bytes;
    std::vector<Name> names;
    std::vector<Link> links;

    std::size_t size() const { return bytes.size(); }
    void align() {
        while (bytes.size() % 4) bytes.push_back(0);
    }
    std::size_t reserve(std::size_t n) {
        align();
        const auto at = bytes.size();
        bytes.resize(at + n);
        return at;
    }
    void half(std::size_t at, unsigned v) {
        bytes.at(at) = std::uint8_t(v >> 8);
        bytes.at(at + 1) = std::uint8_t(v);
    }
    void word(std::size_t at, std::uint32_t v) {
        half(at, v >> 16);
        half(at + 2, v & 0xffff);
    }
    void real(std::size_t at, float v) { word(at, std::bit_cast<std::uint32_t>(v)); }
    void tag(std::size_t at, const char* four) {
        for (int i = 0; i < 4; ++i) bytes.at(at + i) = std::uint8_t(four[i]);
    }
    // The field at `at` receives the offset of the string from `base`.
    void name(std::size_t at, std::size_t base, std::string text) { names.push_back({at, base, std::move(text)}); }
    // A dictionary of (name, target) entries; offsets are relative to the dictionary.
    std::size_t dictionary(const std::vector<std::pair<std::string, const std::size_t*>>& entries) {
        const auto p = reserve(24 + 16 * entries.size());
        word(p, std::uint32_t(24 + 16 * entries.size()));
        word(p + 4, std::uint32_t(entries.size()));
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto e = p + 24 + 16 * i;
            name(e + 8, p, entries[i].first);
            links.push_back({e + 12, p, entries[i].second});
        }
        return p;
    }
    // Strings follow everything else, so every offset is positive.
    Bytes finish() {
        for (const auto& [field, base, text] : names) {
            const auto p = reserve(4 + text.size() + 1);
            word(p, std::uint32_t(text.size()));
            std::copy(text.begin(), text.end(), bytes.begin() + std::ptrdiff_t(p + 4));
            word(field, std::uint32_t(p + 4 - base));
        }
        align();
        for (const auto& [field, base, target] : links) word(field, std::uint32_t(*target - base));
        word(8, std::uint32_t(bytes.size()));
        return bytes;
    }
};

struct Key {
    float frame;
    unsigned index;
};

struct Options {
    std::vector<Key> keys;
    unsigned duration = 10;
    bool loop = true;
    unsigned mapping = 0, cameraRef = 255, lightRef = 255;
};

// One bone, one material with one sampler, two 8x4 I8 textures and a texture pattern clip.
Bytes model(const Options& o) {
    File f;
    const std::size_t header = f.reserve(16);
    f.tag(header, "bres");
    f.half(header + 4, 0xfeff);
    f.half(header + 12, 16);
    const auto root = f.reserve(8);
    f.tag(root, "root");
    std::size_t models = 0, textures = 0, patterns = 0, mdl0 = 0, tex0[2]{}, pat0 = 0;
    f.dictionary({{"3DModels(NW4R)", &models}, {"Textures(NW4R)", &textures}, {"AnmTexPat(NW4R)", &patterns}});
    models = f.dictionary({{"vrcorn", &mdl0}});
    textures = f.dictionary({{"a", &tex0[0]}, {"b", &tex0[1]}});
    patterns = f.dictionary({{"clip", &pat0}});

    mdl0 = f.reserve(0x94);
    f.tag(mdl0, "MDL0");
    f.word(mdl0 + 8, 11);
    f.word(mdl0 + 0x68, 1);  // matrices
    f.word(mdl0 + 0x8c, 1);  // stored matrices, then matrix 0 is bone 0
    std::size_t tree = 0, bone = 0, material = 0, shader = 0;
    const auto group = [&](unsigned index, std::size_t dict) { f.word(mdl0 + 16 + 4 * index, std::uint32_t(dict - mdl0)); };
    group(0, f.dictionary({{"NodeTree", &tree}}));
    group(1, f.dictionary({{"root", &bone}}));
    group(8, f.dictionary({{"jelly", &material}}));
    group(9, f.dictionary({{"jelly", &shader}}));
    tree = f.reserve(8);
    f.bytes[tree] = 2;  // bone 0, parent matrix 0, then the end
    f.bytes[tree + 5] = 1;
    bone = f.reserve(208);
    f.word(bone, 208);
    for (unsigned i = 0; i < 3; ++i) f.real(bone + 32 + 4 * i, 1);

    constexpr std::size_t colors = 0x420, samplers = 0x5a0, length = 0x5d0;
    material = f.reserve(length);
    f.word(material, length);
    f.bytes[material + 20] = 1;  // samplers
    f.word(material + 44, 1);
    f.word(material + 48, samplers);
    f.word(material + 60, colors);
    f.word(material + 0x1a8, 0xf);  // identity texture transform
    f.real(material + 0x1b0, 1);
    f.real(material + 0x1b4, 1);
    f.bytes[material + 0x250] = std::uint8_t(o.cameraRef);
    f.bytes[material + 0x251] = std::uint8_t(o.lightRef);
    f.bytes[material + 0x252] = std::uint8_t(o.mapping);
    for (unsigned j = 0; j < 3; ++j) {
        f.half(material + colors + 32 + 20 * j, 0x61e0 + 2 * (j + 1));
        f.half(material + colors + 32 + 20 * j + 5, 0x61e1 + 2 * (j + 1));
    }
    for (unsigned j = 0; j < 4; ++j) {
        f.half(material + colors + 96 + 10 * j, 0x61e0 + 2 * j);
        f.half(material + colors + 96 + 10 * j + 5, 0x61e1 + 2 * j);
    }
    const auto gen = material + colors + 224;
    f.bytes[gen] = 0x10;
    f.half(gen + 3, 0x1040);
    f.word(gen + 5, (o.mapping ? 1u : 5u) << 7);  // normal or the first texture coordinates
    f.name(material + samplers, material + samplers, "a");
    f.word(material + samplers + 24, 1);  // repeat
    f.word(material + samplers + 28, 1);
    f.word(material + samplers + 32, 1);  // linear
    f.word(material + samplers + 36, 1);
    shader = f.reserve(0x20);
    f.word(shader, 0x20);
    f.word(material + 40, std::uint32_t(shader - material));
    f.word(mdl0 + 4, std::uint32_t(f.size() - mdl0));

    for (auto& t : tex0) {
        t = f.reserve(96);
        f.tag(t, "TEX0");
        f.word(t + 4, 96);
        f.word(t + 8, 3);
        f.word(t + 16, 64);
        f.half(t + 28, 8);
        f.half(t + 30, 4);
        f.word(t + 32, 1);
        f.word(t + 36, 1);
    }

    pat0 = f.reserve(64);
    f.tag(pat0, "PAT0");
    f.word(pat0 + 8, 4);
    f.half(pat0 + 48, o.duration);
    f.half(pat0 + 50, 1);
    f.half(pat0 + 52, 2);
    f.word(pat0 + 56, o.loop);
    std::size_t track = 0;
    f.word(pat0 + 16, std::uint32_t(f.dictionary({{"jelly", &track}}) - pat0));
    track = f.reserve(12);
    f.word(track + 4, 5);  // unit 0 animates its texture
    const auto keys = f.reserve(8 + 8 * o.keys.size());
    f.word(track + 8, std::uint32_t(keys - track));
    f.half(keys, unsigned(o.keys.size()));
    f.real(keys + 4, 1.f / std::max(1.f, o.keys.back().frame));
    for (std::size_t i = 0; i < o.keys.size(); ++i) {
        f.real(keys + 8 + 8 * i, o.keys[i].frame);
        f.half(keys + 12 + 8 * i, o.keys[i].index);
    }
    const auto table = f.reserve(8);
    f.word(pat0 + 20, std::uint32_t(table - pat0));
    f.name(table, table, "a");
    f.name(table + 4, table, "b");
    f.word(pat0 + 4, std::uint32_t(f.size() - pat0));

    return f.finish();
}

std::string failure(const Options& o) {
    try {
        loadModel(model(o));
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

const std::string& image(Model& m, float tick) {
    animate(m, tick);
    return m.materials.at(0).samplers.at(0).name;
}

void patterns() {
    // An export whose last key follows the clip with an index past the texture table.
    Options o{.keys = {{0, 0}, {5, 1}, {10, 0}, {11, 42}}};
    auto m = loadModel(model(o));
    check(image(m, 0) == "a" && image(m, 4.9f) == "a" && image(m, 5) == "b" && image(m, 9.9f) == "b",
          "looping clip images");
    check(image(m, 10) == "a" && image(m, 15) == "b", "looping clip wraps");
    o.loop = false;
    m = loadModel(model(o));
    check(image(m, 10) == "a" && image(m, 30) == "a", "clamped clip holds the key at its end");
    // Keys playback can reach keep their bounds.
    check(failure(Options{.keys = {{0, 0}, {10, 42}}}) == "Course model: invalid pattern key", "key at the clip end");
    check(failure(Options{.keys = {{11, 42}, {12, 0}}}) == "Course model: invalid pattern key", "first key later");
    check(failure(Options{.keys = {{0, 0}, {5, 2}, {11, 42}}}) == "Course model: invalid pattern key",
          "key within the clip");
}

void references() {
    const auto m = loadModel(model({.keys = {{0, 0}}, .mapping = 3, .cameraRef = 255, .lightRef = 7}));
    const auto& s = m.materials.at(0).samplers.at(0);
    check(s.mapping == 3 && s.cameraRef == 255 && s.lightRef == 7, "light mapping references");
}

using Vector = std::array<float, 3>;
using Matrix = std::array<float, 12>;

std::array<float, 2> sampleAt(const std::array<float, 8>& rows, const Vector& n) {
    return {rows[0] * n[0] + rows[1] * n[1] + rows[2] * n[2] + rows[3],
            rows[4] * n[0] + rows[5] * n[1] + rows[6] * n[2] + rows[7]};
}

bool near(std::array<float, 2> a, float u, float v) { return std::abs(a[0] - u) < 1e-5f && std::abs(a[1] - v) < 1e-5f; }

Vector rotate(const Matrix& view, const Vector& w) {
    Vector c;
    for (unsigned i = 0; i < 3; ++i) c[i] = view[4 * i] * w[0] + view[4 * i + 1] * w[1] + view[4 * i + 2] * w[2];
    return c;
}

void lightMatrix() {
    Sampler identity;
    identity.srtFlags = 0xf;
    const Matrix still{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    // A light along +Z: the normal facing it samples the centre, the side axis runs along U
    // and up runs against V, as the camera mapping does.
    auto rows = lightTextureMatrix(identity, {0, 0, 10}, still);
    check(near(sampleAt(rows, {0, 0, 1}), .5f, .5f), "facing the light");
    check(near(sampleAt(rows, {1, 0, 0}), 1, .5f) && near(sampleAt(rows, {0, 1, 0}), .5f, 0), "light frame axes");
    // The mapping follows world normals, so turning the camera about the eye changes nothing.
    const float c = std::cos(1.1f), s = std::sin(1.1f);
    const Matrix turned{c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0};
    const auto light = rotate(turned, {0, 0, 10});
    const auto turnedRows = lightTextureMatrix(identity, light, turned);
    for (const Vector& n : {Vector{0, 0, 1}, Vector{.6f, .8f, 0}, Vector{0, -.6f, .8f}}) {
        const auto a = sampleAt(rows, n), b = sampleAt(turnedRows, rotate(turned, n));
        check(near(b, a[0], a[1]), "camera turn");
    }
    // A light straight above uses depth as up; one at the eye counts as above.
    for (const Vector& above : {Vector{0, 10, 0}, Vector{0, 0, 0}}) {
        rows = lightTextureMatrix(identity, above, still);
        check(near(sampleAt(rows, {0, 1, 0}), .5f, .5f) && near(sampleAt(rows, {1, 0, 0}), 1, .5f) &&
                  near(sampleAt(rows, {0, 0, -1}), .5f, 0),
              "vertical light");
    }
    rows = lightTextureMatrix(identity, {0, -10, 0}, still);
    check(near(sampleAt(rows, {0, -1, 0}), .5f, .5f) && near(sampleAt(rows, {0, 0, 1}), .5f, 0), "light below");
    // The sampler's transform follows the mapping.
    Sampler scaled;
    scaled.scaleS = scaled.scaleT = 2;
    scaled.translateS = .25f;
    rows = lightTextureMatrix(scaled, {0, 0, 10}, still);
    const auto m = textureMatrix(scaled);
    for (const Vector& n : {Vector{0, 0, 1}, Vector{1, 0, 0}, Vector{0, .6f, .8f}}) {
        const auto base = sampleAt(lightTextureMatrix(identity, {0, 0, 10}, still), n);
        check(near(sampleAt(rows, n), m[0] * base[0] + m[1] * base[1] + m[2], m[3] * base[0] + m[4] * base[1] + m[5]),
              "texture transform");
    }
}

}  // namespace

int main() {
    patterns();
    references();
    lightMatrix();
    if (failures) return 1;
    std::printf("check_course_model passed\n");
}
