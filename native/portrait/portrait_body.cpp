#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string_view>

#include "portrait_geometry.hpp"

namespace native::portrait {
namespace {

using Matrix = std::array<float, 12>;
using Basis = std::array<float, 9>;
using Vec = std::array<float, 3>;
using Offset = std::size_t;
using Name = std::string_view;

void require(bool ok) {
    if (!ok) throw std::runtime_error("Invalid or unsupported portrait model");
}

struct Data {
    std::span<const std::uint8_t> bytes;
    std::span<const std::uint8_t> range(Offset start, Offset length) const {
        require(start <= bytes.size() && length <= bytes.size() - start);
        return bytes.subspan(start, length);
    }
    unsigned byte(Offset start) const { return range(start, 1)[0]; }
    unsigned half(Offset start) const { return (byte(start) << 8) | byte(start + 1); }
    std::uint32_t word(Offset start) const { return (half(start) << 16) | half(start + 2); }
    float real(Offset start) const {
        const auto v = std::bit_cast<float>(word(start));
        require(std::isfinite(v));
        return v;
    }
    Name name(Offset start) const {
        require(start < bytes.size());
        const auto tail = bytes.subspan(start);
        const auto end = std::find(tail.begin(), tail.end(), 0);
        require(end != tail.end());
        return {reinterpret_cast<const char*>(tail.data()), std::size_t(end - tail.begin())};
    }
    Offset member(Offset dict, Name key) const {
        const unsigned count = word(dict + 4);
        require(count <= 65535);
        for (unsigned i = 0; i < count; ++i) {
            const auto entry = dict + 32 + 16 * i;
            if (name(dict + word(entry)) == key) return dict + word(entry + 4);
        }
        throw std::runtime_error("Missing portrait resource");
    }
    Offset group(Name key) const { return member(half(12) + 8, key); }
};

struct Model : Data {
    Offset base;
    Model(const Bytes& bytes, Name key) : Data{bytes}, base(member(group("3DModels(NW4R)"), key)) {
        require(word(0) == 0x62726573 && word(base) == 0x4d444c30 && word(base + 8) == 11);
        range(base, word(base + 4));
    }
    Offset dictionary(unsigned groupId) const { return base + word(base + 16 + 4 * groupId); }
    Offset entry(unsigned groupId, unsigned index) const {
        const auto dict = dictionary(groupId);
        require(index < word(dict + 4));
        return dict + word(dict + 36 + 16 * index);
    }
};

Matrix concat(const Matrix& a, const Matrix& b) {
    Matrix result{};
    for (unsigned i = 0; i < 12; i += 4) {
        for (unsigned j = 0; j < 4; ++j) {
            float v = a[i] * b[j];
            v = std::fma(a[i + 1], b[j + 4], v);
            v = std::fma(a[i + 2], b[j + 8], v);
            result[i + j] = j == 3 ? v + a[i + 3] : v;
        }
    }
    return result;
}

Basis rotation(const Matrix& m) { return {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]}; }

Basis inverseTranspose(const Matrix& m) {
    Basis result{};
    for (unsigned row = 0; row < 3; ++row) {
        const auto a = 4 * ((row + 1) % 3), b = 4 * ((row + 2) % 3);
        for (unsigned col = 0; col < 3; ++col) {
            const auto c = (col + 1) % 3, d = (col + 2) % 3;
            result[row * 3 + col] = std::fma(m[a + c], m[b + d], -m[a + d] * m[b + c]);
        }
    }
    const float det = std::fma(m[8], result[6], std::fma(m[4], result[3], m[0] * result[0]));
    require(std::isfinite(det) && std::abs(det) > 1e-8f);
    const auto reciprocal = 1.f / det;
    for (auto& v : result) v *= reciprocal;
    return result;
}

// The source curves interpolate separately rounded values and slopes at 1/256 turns.
struct Pair {
    float sine, cosine;
};
Pair sincosDegrees(float degrees) {
    require(std::abs(degrees) < 3600.f);
    const float index = std::abs(degrees) * (256.f / 360);
    const double angle = std::floor(index) * (std::numbers::pi / 128);
    const float phase = index - std::floor(index);
    auto quantize = [](double v) { return float(std::round(v * 1e6) / 1e6); };
    auto interpolate = [&](double v, double next) { return std::fma(phase, quantize(next - v), quantize(v)); };
    const auto next = angle + std::numbers::pi / 128;
    const float sine = interpolate(std::sin(angle), std::sin(next));
    return {degrees < 0 ? -sine : sine, interpolate(std::cos(angle), std::cos(next))};
}

Matrix localPose(Data data, Offset track) {
    // The stand tracks vary only in scale compensation. All use unit scale
    // and six constant rotation and translation channels.
    constexpr auto scaleCompensation = 0xc00u;
    require((data.word(track + 4) & ~scaleCompensation) == 0x01bfe019u);
    const auto [sx, cx] = sincosDegrees(data.real(track + 8));
    const auto [sy, cy] = sincosDegrees(data.real(track + 12));
    const auto [sz, cz] = sincosDegrees(data.real(track + 16));
    return {cy * cz,
            cz * sy * sx - sz * cx,
            cz * sy * cx + sz * sx,
            data.real(track + 20),
            cy * sz,
            sz * sy * sx + cz * cx,
            sz * sy * cx - cz * sx,
            data.real(track + 24),
            -sy,
            cy * sx,
            cy * cx,
            data.real(track + 28)};
}

constexpr Matrix portraitView() {
    // The right-hand portrait camera looks from (x,y,z) at (0,y,0).
    // Its three axis lengths are precomputed at the source math's precision.
    constexpr float x = 75.5f, y = 138.f, z = 107.9f;
    constexpr float backScale = 1.f / 131.69154357910156f;
    constexpr float rightScale = 1.f / 0.9999997615814209f;
    constexpr float upScale = 1.f / 0.9999999403953552f;
    constexpr float bx = x * backScale, bz = z * backScale;
    constexpr float rx = bz * rightScale, rz = -bx * rightScale;
    constexpr float uy = (bz * rx - bx * rz) * upScale;
    return {rx, 0, rz, -(rx * x + rz * z), 0, uy, 0, -uy * y, bx, 0, bz, -(bx * x + bz * z)};
}

constexpr Matrix camera = portraitView();

struct Skeleton {
    std::vector<Matrix> joints;
    Offset face{};
    explicit Skeleton(const Model& model) {
        const auto clip = model.member(model.group("AnmChr(NW4R)"), "stand");
        require(model.word(clip) == 0x43485230 && model.word(clip + 8) == 5 && model.half(clip + 32) == 1);
        const auto tracks = clip + model.word(clip + 16);
        const auto count = model.word(model.dictionary(1) + 4);
        require(count > 0 && count <= 256);
        for (unsigned i = 0; i < count; ++i) {
            const auto bone = model.entry(1, i);
            const auto name = model.name(bone + model.word(bone + 8));
            require(model.word(bone + 16) == i);
            const auto local = localPose(model, model.member(tracks, name));
            const auto parent = std::int32_t(model.word(bone + 92));
            if (parent) {
                const auto parentBone = Offset(std::int64_t(bone) + parent);
                require(parentBone < bone);
                const auto joint = model.word(parentBone + 16);
                require(joint < i);
                joints.push_back(concat(joints[joint], local));
            } else {
                require(i == 0);
                joints.push_back(local);
            }
            if (name == "face_1") face = i;
        }
        require(face != 0);
    }
};

struct Attribute {
    Data data;
    Offset base;
    unsigned format, shift, stride, count;
    Attribute(const Model& m, unsigned groupId, unsigned index) : data{m.bytes} {
        const auto header = m.entry(groupId, index);
        base = header + m.word(header + 8);
        format = m.word(header + 24);
        shift = m.byte(header + 28);
        stride = m.byte(header + 29);
        count = m.half(header + 30);
        if (groupId == 4) {
            require(format == 5 && shift == 4);
            stride = 4;
        } else {
            require(format <= 4 && shift <= 31);
            const unsigned width = format < 2 ? 1 : format < 4 ? 2 : 4;
            require(stride == width * (groupId == 5 ? 2 : 3));
        }
        data.range(base, Offset(stride) * count);
    }

    Offset offset(unsigned index) const {
        require(index < count);
        return base + index * stride;
    }

    float component(unsigned index, unsigned axis) const {
        const auto p = offset(index);
        int n;
        switch (format) {
            case 0:
                n = data.byte(p + axis);
                break;
            case 1:
                n = std::int8_t(data.byte(p + axis));
                break;
            case 2:
                n = data.half(p + axis * 2);
                break;
            case 3:
                n = std::int16_t(data.half(p + axis * 2));
                break;
            case 4:
                return data.real(p + axis * 4);
            default:
                throw std::runtime_error("Unexpected model component");
        }
        return std::ldexp(float(n), -int(shift));
    }

    Vec xyz(unsigned index) const { return {component(index, 0), component(index, 1), component(index, 2)}; }
    float intensity(unsigned index) const { return data.byte(offset(index)) / 255.f; }
};

BodyPart mesh(const Model& model, const std::vector<Matrix>& transforms, unsigned index, Surface surface,
              unsigned size) {
    BodyPart part{surface, {}};
    const bool accessory = surface == Surface::accessory;
    const auto polygon = model.entry(10, index);
    const auto boneId = model.word(polygon + 8);
    const auto layout = model.word(polygon + 12);
    require(model.word(polygon + 16) == 2 && layout == (accessory ? 0x5400u : 0x540du));
    const Attribute positions(model, 2, model.half(polygon + 72));
    const Attribute normals(model, 3, model.half(polygon + 74));
    const Attribute colors(model, 4, model.half(polygon + 76));
    const Attribute coords(model, 5, model.half(polygon + 80));
    auto p = polygon + 36 + model.word(polygon + 44);
    const auto length = model.word(polygon + 40);
    model.range(p, length);
    const auto end = p + length;
    // The two skinned meshes reuse ten joint slots across batches. Each
    // position index is followed by the two matching light-map indices.
    std::array<unsigned, 10> palette;
    palette.fill(boneId);
    while (p < end) {
        const auto command = model.byte(p++);
        if (!command) continue;
        if (command == 0x20 || command == 0x28 || command == 0x30) {
            require(end - p >= 4);
            if (command == 0x20) {
                const auto destination = model.half(p + 2) & 4095u;
                require(destination % 12 == 0 && destination / 12 < palette.size());
                palette[destination / 12] = model.half(p);
            }
            p += 4;
            continue;
        }
        require(command == 0x98 || command == 0x90);
        require(end - p >= 2);
        const auto count = model.half(p);
        p += 2;
        require(count >= 3 && (command != 0x90 || count % 3 == 0) && count <= (end - p) / (accessory ? 4 : 7));
        Vertex previous{}, last{};
        for (unsigned j = 0; j < count; ++j) {
            unsigned slot = 0;
            if (!accessory) {
                auto selector = model.byte(p);
                require(selector % 3 == 0 && model.byte(p + 1) == selector + 30 && model.byte(p + 2) == selector + 30);
                slot = selector / 3;
                p += 3;
            }
            const auto& transform = transforms.at(palette.at(slot));
            const auto uv = model.byte(p + 3);
            const auto v = projectVertex(size, transform, rotation(transform), positions.xyz(model.byte(p)),
                                         normals.xyz(model.byte(p + 1)), coords.component(uv, 0),
                                         coords.component(uv, 1), colors.intensity(model.byte(p + 2)), accessory);
            p += 4;
            if (command == 0x98 && j >= 2) {
                if (j & 1)
                    part.triangles.insert(part.triangles.end(), {last, previous, v});
                else
                    part.triangles.insert(part.triangles.end(), {previous, last, v});
            } else if (command == 0x90) {
                part.triangles.push_back(v);
            }
            previous = last;
            last = v;
        }
    }
    require(!part.triangles.empty() && part.triangles.size() == Offset(3) * model.word(polygon + 68));
    return part;
}

}  // namespace

HeadPose headPose(const Archive& files) {
    const Skeleton pose(Model(files.at("ma_mii_f.brres"), "model"));
    const Data params{files.at("miiDispParam.bin")};
    // The license capture always requests row zero, independent of the profile.
    const auto rows = params.word(0);
    require(rows > 0 && rows <= (params.bytes.size() - 4) / 12);
    const auto scale = params.real(4);
    const Matrix offset{0, 0, scale, params.real(12), 0, -scale, 0, -params.real(8), scale, 0, 0, 0};
    const auto transform = concat(camera, concat(pose.joints[pose.face], offset));
    return {transform, inverseTranspose(transform)};
}

Body bodyGeometry(const Archive& files, unsigned size) {
    require(size == 96 || size == 48);
    const Model main(files.at("ma_mii_f.brres"), "model");
    Skeleton pose(main);
    for (auto& joint : pose.joints) joint = concat(camera, joint);
    const Model icon(files.at("icon_mii.brres"), "icon_mii");
    const auto face = icon.member(icon.dictionary(1), "face_1");
    Matrix attachment{};
    for (unsigned j = 0; j < attachment.size(); ++j) attachment[j] = icon.real(face + 112 + 4 * j);
    Body body;
    body.push_back(mesh(main, pose.joints, 0, Surface::clothing, size));
    body.push_back(mesh(main, pose.joints, 1, Surface::shirt, size));
    body.push_back(mesh(icon, {concat(camera, attachment)}, 0, Surface::accessory, size));
    return body;
}

}  // namespace native::portrait
