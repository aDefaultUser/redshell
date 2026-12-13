#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>

#include "back_motion.hpp"

namespace native::skeletal {

using Matrix = std::array<float, 12>;
using Offset = std::size_t;
using Name = std::string_view;

inline void require(bool ok) {
    if (!ok) throw std::runtime_error("Invalid or unsupported skeletal animation");
}

struct Reader {
    std::span<const std::uint8_t> bytes;
    std::span<const std::uint8_t> range(Offset offset, Offset size) const {
        require(offset <= bytes.size() && size <= bytes.size() - offset);
        return bytes.subspan(offset, size);
    }
    unsigned byte(Offset offset) const { return range(offset, 1)[0]; }
    unsigned half(Offset offset) const { return (byte(offset) << 8) | byte(offset + 1); }
    std::uint32_t word(Offset offset) const { return (half(offset) << 16) | half(offset + 2); }
    float real(Offset offset) const {
        auto v = std::bit_cast<float>(word(offset));
        require(std::isfinite(v));
        return v;
    }
    Name name(Offset offset) const {
        require(offset >= 4);
        auto n = word(offset - 4);
        require(n > 0 && n <= 255 && !byte(offset + n));
        return {reinterpret_cast<const char*>(range(offset, n).data()), n};
    }
    Offset lookup(Offset dict, Name key) const {
        const unsigned count = word(dict + 4);
        require(count <= 1024 && word(dict) == 24 + 16 * count);
        for (unsigned i = 0; i < count; ++i) {
            auto entry = dict + 32 + 16 * i;
            if (name(dict + word(entry)) == key) return dict + word(entry + 4);
        }
        return 0;
    }
};

struct Key {
    float frame, value, tangent;
};

// Broadway reciprocal and reciprocal square root estimate tables. The values were
// measured on hardware and published by the Dolphin project in
// Source/Core/Common/FloatUtils.cpp, and only that numerical data is used here. Keeping
// the original interpolation precision makes adjacent poses round identically.
struct Segment {
    unsigned start, step;
};
inline float reciprocalSeed(float span) {
    static constexpr Segment reciprocal[32]{
        {8386560, 993}, {7878656, 935}, {7399936, 881}, {6948864, 832}, {6522880, 787}, {6119936, 746}, {5738496, 708},
        {5376000, 672}, {5031936, 639}, {4704768, 609}, {4392960, 581}, {4096000, 554}, {3812352, 530}, {3540992, 507},
        {3281920, 485}, {3033600, 465}, {2795520, 446}, {2567168, 428}, {2348544, 411}, {2137600, 395}, {1935360, 380},
        {1740800, 366}, {1551872, 347}, {1374208, 347}, {1197056, 323}, {1031680, 323}, {866304, 301},  {712192, 301},
        {558080, 282},  {413696, 282},  {269312, 264},  {134144, 262}};
    int exponent;
    const auto index = unsigned(std::frexp(std::abs(span), &exponent) * 65536.f) - 32768;
    const auto [start, step] = reciprocal[index / 1024];
    const float fraction = (start - (step * (index % 1024) + 1) / 2) * 0x1p-23f;
    return std::copysign(std::ldexp(1.f + fraction, -exponent), span);
}

inline float inverseSpan(float span) {
    const float seed = reciprocalSeed(span);
    return std::fma(-span, seed * seed, seed + seed);
}

inline double reciprocalRootSeed(float squared) {
    static constexpr Segment reciprocalRoot[32]{
        {27781120, 1384}, {24950784, 1267}, {22358016, 1165}, {19972096, 1077}, {17768448, 999},  {15724544, 930},
        {13819904, 869},  {12042240, 814},  {10375168, 764},  {8810496, 720},   {7335936, 680},   {5945344, 643},
        {4628480, 609},   {3381248, 579},   {2197504, 550},   {1071104, 523},   {67084288, 1956}, {63082496, 1792},
        {59416576, 1648}, {56041472, 1522}, {52924416, 1412}, {50032640, 1316}, {47341568, 1228}, {44826624, 1150},
        {42471424, 1082}, {40259584, 1018}, {38174720, 962},  {36204544, 910},  {34344960, 862},  {32579584, 818},
        {30904320, 778},  {29310976, 742}};
    int exponent;
    const auto index = unsigned(std::frexp(squared, &exponent) * 65536.f) - 32768;
    const auto [start, step] = reciprocalRoot[(exponent % 2 ? 16 : 0) + index / 2048];
    const double fraction = (start - step * (index % 2048)) * 0x1p-26;
    return std::ldexp(1. + fraction, -1 - int(std::floor((exponent - 1) * 0.5)));
}

inline float inverseLength(float squared) {
    const double seed = reciprocalRootSeed(squared);
    return std::fma(-float(seed * seed), squared, 3.f) * float(seed * 0.5);
}
struct Curve {
    float constant{};
    std::vector<Key> keys;
    bool dense{};
    void read(Reader src, Offset base, unsigned format, unsigned duration) {
        if (format >= 4) {
            require(format <= 6 && duration <= 4096);
            dense = true;
            const float scale = format == 6 ? 1.f : src.real(base);
            const float offset = format == 6 ? 0.f : src.real(base + 4);
            for (unsigned k = 0; k <= duration; k++) {
                float v;
                if (format == 6)
                    v = src.real(base + 4 * k);
                else {
                    const unsigned index = format == 4 ? src.byte(base + 8 + k) : src.half(base + 8 + 2 * k);
                    v = std::fma(scale, float(index), offset);
                }
                require(std::isfinite(v));
                keys.push_back({float(k), v, 0});
            }
            return;
        }
        require(format >= 1 && format <= 3);
        const unsigned count = src.half(base);
        require(count > 0 && count <= 4096);
        float scale = 1.f, offset = 0;
        auto p = base + 8;
        if (format != 3) {
            scale = src.real(p);
            offset = src.real(p + 4);
            p += 8;
        }
        for (unsigned i = 0; i < count; i++) {
            Key k{};
            if (format == 1) {
                auto packed = src.word(p);
                int slope = int(packed & 0xfff);
                if (slope >= 2048) slope -= 4096;
                k = {float(packed >> 24), std::fma(scale, float(packed >> 12 & 0xfff), offset), float(slope) / 32};
                p += 4;
            } else if (format == 2) {
                k = {float(std::int16_t(src.half(p))) / 32, std::fma(scale, float(src.half(p + 2)), offset),
                     float(std::int16_t(src.half(p + 4))) / 256};
                p += 6;
            } else {
                k = {src.real(p), src.real(p + 4), src.real(p + 8)};
                p += 12;
            }
            require(std::isfinite(k.value));
            // Some custom clips append the pre-roll key after all positive frames.
            if (!keys.empty() && k.frame < keys.back().frame) {
                require(k.frame < 0 && i + 1 == count && k.frame <= keys.front().frame);
                keys.insert(keys.begin(), k);
                continue;
            }
            keys.push_back(k);
        }
    }
    float sample(float frame) const {
        if (keys.empty()) return constant;
        if (frame <= keys.front().frame) return keys.front().value;
        if (frame >= keys.back().frame) return keys.back().value;
        if (dense) {
            // Per-frame rotations interpolate linearly between adjacent samples.
            const auto i = unsigned(frame);
            return std::fma(frame - float(i), keys[i + 1].value - keys[i].value, keys[i].value);
        }
        auto next = std::upper_bound(keys.begin(), keys.end(), frame, [](float t, Key key) { return t < key.frame; });
        const Key& a = next[-1];
        const Key& b = *next;
        if (frame == a.frame) return a.value;
        const float dt = frame - a.frame;
        const float inv = inverseSpan(b.frame - a.frame);
        const float t = dt * inv, u = std::fma(dt, inv, -1.f);
        const float slope = std::fma(u, a.tangent, t * b.tangent);
        const float blend = std::fma(2.f, t, -3.f) * (a.value - b.value);
        return std::fma(dt * u, slope, std::fma(t, t * blend, a.value));
    }
};

inline Matrix concat(const Matrix& a, const Matrix& b) {
    Matrix m{};
    for (unsigned i = 0; i < 12; i += 4) {
        for (unsigned j = 0; j < 4; j++) {
            float v = a[i] * b[j];
            v = std::fma(a[i + 1], b[j + 4], v);
            v = std::fma(a[i + 2], b[j + 8], v);
            m[i + j] = j == 3 ? v + a[i + 3] : v;
        }
    }
    return m;
}

using back::Bone;
using back::Pose;
using back::sincosDegrees;
using back::Vector;
using Normal = std::array<float, 9>;

struct Part {
    Matrix local;
    Vector scale;
    bool uniform, compensate;
};

struct Track {
    std::array<Curve, 3> scale, rotation, translation;
    bool uniform{}, compensate{}, identity{}, rotationZero{};
    Track(Reader src, Offset base, const Bone& bone, unsigned duration) {
        if (!base) {
            uniform = (bone.flags & 16) != 0;
            compensate = (bone.flags & 0x40) != 0;
            for (unsigned i = 0; i < 3; i++) {
                scale[i].constant = bone.scale[i];
                rotation[i].constant = bone.rotation[i];
                translation[i].constant = bone.translation[i];
            }
            return;
        }
        const unsigned flags = src.word(base + 4);
        auto p = base + 8;
        identity = (flags & 2) != 0;
        rotationZero = (flags & 32) != 0;
        uniform = (flags & 16) != 0;
        compensate = (flags & 0x400) != 0;
        auto read = [&](auto& channels, unsigned format, unsigned fixedBit, unsigned count = 3) {
            for (unsigned i = 0; i < count; i++, p += 4) {
                if (!format || (flags & (1u << (fixedBit + i))))
                    channels[i].constant = src.real(p);
                else
                    channels[i].read(src, base + src.word(p), format, duration);
            }
        };
        for (auto& component : scale) component.constant = 1;
        if (flags & (1u << 22)) read(scale, flags >> 25 & 3, 13, uniform ? 1 : 3);
        if (flags & (1u << 23)) read(rotation, flags >> 27 & 7, 16);
        if (flags & (1u << 24)) read(translation, flags >> 30, 19);
    }
    Part sample(float frame) const {
        const auto [sx, cx] = sincosDegrees(rotation[0].sample(frame));
        const auto [sy, cy] = sincosDegrees(rotation[1].sample(frame));
        const auto [sz, cz] = sincosDegrees(rotation[2].sample(frame));
        Matrix m{cz * cy,
                 std::fma(sx * cz, sy, -cx * sz),
                 std::fma(cx * cz, sy, sx * sz),
                 translation[0].sample(frame),
                 sz * cy,
                 std::fma(sx * sz, sy, cx * cz),
                 std::fma(cx * sz, sy, -sx * cz),
                 translation[1].sample(frame),
                 -sy,
                 sx * cy,
                 cx * cy,
                 translation[2].sample(frame)};
        float x = scale[0].sample(frame);
        return {
            m, {x, uniform ? x : scale[1].sample(frame), uniform ? x : scale[2].sample(frame)}, uniform, compensate};
    }
};

struct Clip {
    std::vector<Track> tracks;
    unsigned duration;
    Clip(Reader src, const std::vector<Bone>& bones, Name name) {
        const auto group = src.lookup(src.half(12) + 8, "AnmChr(NW4R)");
        if (!group) {
            // A custom driver may provide only its bind pose.
            duration = 1;
            for (const auto& bone : bones) tracks.emplace_back(src, 0, bone, duration);
            return;
        }
        auto clip = src.lookup(group, name);
        if (!clip && name.ends_with("_bike-wait")) {
            // A skin can use the skeleton of a different weight class.
            for (auto alt : {"sdf_bike-wait", "mdf_bike-wait", "ldf_bike-wait"}) {
                clip = src.lookup(group, alt);
                if (clip) break;
            }
        }
        require(clip && src.word(clip) == 0x43485230 && src.word(clip + 8) == 5);
        src.range(clip, src.word(clip + 4));
        duration = src.half(clip + 32);
        require(duration > 0);
        const auto dictionary = clip + src.word(clip + 16);
        unsigned bound = 0;
        for (const auto& bone : bones) {
            const auto t = src.lookup(dictionary, bone.name);
            if (t) ++bound;
            tracks.emplace_back(src, t, bone, duration);
        }
        require(bound);
    }
};

struct Eyes {
    std::vector<std::pair<float, std::string>> keys;
    Eyes(Reader src, Name name) {
        auto group = src.lookup(src.half(12) + 8, "AnmTexPat(NW4R)");
        if (!group) return;
        const auto clip = src.lookup(group, name);
        if (!clip) return;
        require(src.word(clip) == 0x50415430 && src.word(clip + 8) == 4);
        const auto dict = clip + src.word(clip + 16);
        const auto names = clip + src.word(clip + 20);
        auto add = [&](float frame, unsigned texture) {
            require(texture < src.half(clip + 52));
            keys.emplace_back(frame, src.name(names + src.word(names + 4 * texture)));
        };
        for (unsigned i = 0; i < src.word(dict + 4); ++i) {
            auto entry = dict + 32 + i * 16;
            auto mat = src.name(dict + src.word(entry));
            if (mat.find("eye") == Name::npos && src.word(dict + 4) > 1) continue;
            auto track = dict + src.word(entry + 4);
            auto mode = src.word(track + 4) & 15;
            if (mode == 7)
                add(0, src.half(track + 8));
            else if (mode == 5) {
                auto source = track + src.word(track + 8);
                unsigned count = src.half(source);
                for (unsigned j = 0; j < count; ++j) add(src.real(source + 8 + j * 8), src.half(source + 12 + j * 8));
            }
            break;
        }
    }
    std::string sample(unsigned frame) const {
        std::string texture;
        for (auto& [at, name] : keys) {
            if (at > frame) break;
            texture = name;
        }
        return texture;
    }
};

inline Normal normalTransform(const Matrix& m, bool uniform) {
    if (uniform) return {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]};
    Normal result{};
    for (unsigned row = 0; row < 3; ++row) {
        auto a = 4 * ((row + 1) % 3), b = 4 * ((row + 2) % 3);
        for (unsigned col = 0; col < 3; ++col) {
            auto c = (col + 1) % 3, d = (col + 2) % 3;
            result[row * 3 + col] = std::fma(m[a + c], m[b + d], -m[a + d] * m[b + c]);
        }
    }
    const float det = std::fma(m[8], result[6], std::fma(m[4], result[3], m[0] * result[0]));
    require(std::isfinite(det));
    if (!det) return {};  // Hidden accessories can be collapsed to a point.
    auto inv = inverseSpan(det);
    for (auto& v : result) v *= inv;
    return result;
}

inline Vector cross(const Vector& a, const Vector& b) {
    return {std::fma(a[1], b[2], -a[2] * b[1]), -std::fma(a[0], b[2], -a[2] * b[0]),
            -std::fma(a[1], b[0], -a[0] * b[1])};
}
inline Vector unit(Vector v) {
    const auto n = std::fma(v[2], v[2], v[0] * v[0]) + v[1] * v[1];
    if (n == 0) return v;
    const float d = inverseLength(n);
    for (float& x : v) x *= d;
    return v;
}

inline Part blend(Part a, const Part& b, float weight) {
    auto lerp = [&](float v, float w) { return v * (1 - weight) + w * weight; };
    for (unsigned i = 0; i < 3; i++) a.scale[i] = lerp(a.scale[i], b.scale[i]);
    for (unsigned i = 0; i < 12; i++) a.local[i] = lerp(a.local[i], b.local[i]);
    auto& m = a.local;
    Vector x{m[0], m[1], m[2]}, y{m[4], m[5], m[6]};
    auto z = unit(cross(x, y));
    x = unit(x);
    y = cross(z, x);
    for (unsigned i = 0; i < 3; i++) {
        m[i] = x[i];
        m[4 + i] = y[i];
        m[8 + i] = z[i];
    }
    a.uniform &= b.uniform;
    a.compensate &= b.compensate;
    return a;
}

struct Joint {
    Matrix world;
    Vector scale;
    bool uniform;
};

struct Skeleton {
    std::vector<Bone> bones;
    std::vector<std::vector<back::Influence>> envelopes;
    explicit Skeleton(const back::Model& model) : bones(model.bones), envelopes(model.envelopes) {
        require(!bones.empty());
        for (unsigned i = 0; i < bones.size(); i++) {
            require(bones[i].matrix < envelopes.size() && bones[i].parent >= -1 && bones[i].parent < int(i));
        }
    }

    template <class Sample>
    Pose pose(const Matrix& world, const Matrix& camera, Sample sample, Matrix* anchor = nullptr,
              unsigned slot = 0) const {
        return poseWithConstraints(world, camera, sample, [](unsigned, Matrix&) {}, [&](const Pose& pose) {
            if (anchor && slot < pose.matrices.size()) *anchor = pose.matrices[slot].position;
        });
    }

    // Local adjustments propagate to descendants. Limb constraints run after all
    // joints are available and before skinning or the camera transform.
    template <class Sample, class AdjustJoint, class AdjustLimbs>
    Pose poseWithConstraints(const Matrix& world, const Matrix& camera, Sample sample, AdjustJoint adjustJoint,
                             AdjustLimbs adjustLimbs) const {
        Pose pose;
        pose.matrices.resize(envelopes.size());
        std::vector<Joint> joints;
        joints.reserve(bones.size());
        for (unsigned i = 0; i < bones.size(); i++) {
            const auto& bone = bones[i];
            auto a = sample(i);
            auto parent = world;
            bool uniform = a.uniform;
            if (bone.parent >= 0) {
                auto& p = joints[bone.parent];
                parent = p.world;
                uniform &= p.uniform;
                if (a.compensate) {
                    for (unsigned row = 0; row < 3; row++) a.local[4 * row + 3] *= p.scale[row];
                } else {
                    for (unsigned j = 0; j < 12; j++)
                        if (j % 4 != 3) parent[j] *= p.scale[j % 4];
                }
            }
            auto m = concat(parent, a.local);
            adjustJoint(i, m);
            joints.push_back({m, a.scale, uniform});
            for (unsigned j = 0; j < 12; j++)
                if (j % 4 != 3) m[j] *= a.scale[j % 4];
            pose.matrices[bone.matrix].position = m;
        }
        adjustLimbs(pose);
        // Vertices weighted to multiple bones start in model coordinates.
        // Transform each by the inverse bind before adding its contribution.
        for (unsigned i = 0; i < envelopes.size(); ++i) {
            if (envelopes[i].size() < 2) continue;
            auto& mixed = pose.matrices[i].position;
            mixed = {};
            bool uniform = true;
            for (const auto& influence : envelopes[i]) {
                const auto& bone = bones.at(influence.bone);
                uniform &= joints[influence.bone].uniform;
                auto m = concat(pose.matrices[bone.matrix].position, bone.inverse);
                for (unsigned j = 0; j < 12; ++j) mixed[j] = std::fma(m[j], influence.weight, mixed[j]);
            }
            mixed = concat(camera, mixed);
            pose.matrices[i].normal = normalTransform(mixed, uniform);
        }
        for (unsigned i = 0; i < bones.size(); ++i) {
            auto& out = pose.matrices[bones[i].matrix];
            out.position = concat(camera, out.position);
            out.normal = normalTransform(out.position, joints[i].uniform);
        }
        return pose;
    }
};

}  // namespace native::skeletal
