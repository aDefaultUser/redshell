#include "back_motion.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace native::back {
namespace {

using Matrix = std::array<float, 12>;
using Offset = std::size_t;
using Name = std::string_view;

void require(bool ok) {
    if (!ok) throw std::runtime_error("Invalid or unsupported backdrop animation");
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

// The source rounds the reciprocal of some key intervals one float away from
// a native division. Powers of two share the same rounding direction.
float inverseSpan(float span) {
    auto inverse = 1.f / span;
    int exponent;
    auto fraction = std::frexp(span, &exponent);
    if (fraction == 7.f / 8 || fraction == 11.f / 16 || fraction == 15.f / 16 || fraction == 27.f / 32 ||
        fraction == 241.f / 256)
        return std::nextafter(inverse, 0.f);
    if (fraction == 73.f / 128 || fraction == 239.f / 256) return std::nextafter(inverse, 2.f * inverse);
    return inverse;
}

struct Curve {
    float constant{};
    std::vector<Key> keys;
    void read(Reader src, Offset base, unsigned format) {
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
            require(std::isfinite(k.value) && (keys.empty() || k.frame > keys.back().frame));
            keys.push_back(k);
        }
    }
    float sample(float frame) const {
        if (keys.empty()) return constant;
        if (frame <= keys.front().frame) return keys.front().value;
        if (frame >= keys.back().frame) return keys.back().value;
        auto next = std::upper_bound(keys.begin(), keys.end(), frame, [](float t, Key key) { return t < key.frame; });
        const Key& a = next[-1];
        const Key& b = *next;
        const float dt = frame - a.frame;
        const float inv = inverseSpan(b.frame - a.frame);
        const float t = dt * inv, u = std::fma(dt, inv, -1.f);
        const float slope = std::fma(u, a.tangent, t * b.tangent);
        const float blend = std::fma(2.f, t, -3.f) * (a.value - b.value);
        return std::fma(dt * u, slope, std::fma(t, t * blend, a.value));
    }
};

struct Track {
    float scale{1};
    std::array<Curve, 3> rotation, translation;
    Track(Reader src, Offset base, const Bone& bone) {
        if (!base) {
            require(bone.scale[0] == bone.scale[1] && bone.scale[0] == bone.scale[2]);
            scale = bone.scale[0];
            for (unsigned i = 0; i < 3; i++) {
                rotation[i].constant = bone.rotation[i];
                translation[i].constant = bone.translation[i];
            }
            return;
        }
        const auto flags = src.word(base + 4);
        auto p = base + 8;
        if (flags & (1u << 22)) {
            require((flags & 0x2010) == 0x2010);
            scale = src.real(p);
            p += 4;
        }
        auto read = [&](auto& channels, unsigned format, unsigned fixedBit) {
            for (unsigned i = 0; i < 3; i++, p += 4) {
                if (!format || flags & (1u << (fixedBit + i)))
                    channels[i].constant = src.real(p);
                else
                    channels[i].read(src, base + src.word(p), format);
            }
        };
        if (flags & (1u << 23)) read(rotation, flags >> 27 & 7, 16);
        if (flags & (1u << 24)) read(translation, flags >> 30, 19);
    }
    Matrix local(float frame) const {
        const auto [sx, cx] = sincosDegrees(rotation[0].sample(frame));
        const auto [sy, cy] = sincosDegrees(rotation[1].sample(frame));
        const auto [sz, cz] = sincosDegrees(rotation[2].sample(frame));
        return {cz * cy,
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
    }
};

Matrix concat(const Matrix& a, const Matrix& b) {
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

constexpr float viewZ = 0.9999999403953552f;
constexpr Matrix camera{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, viewZ, -15 * viewZ};

struct Placement {
    float scale, x, y, rate;
    Matrix world() const { return {scale, 0, 0, x, 0, scale, 0, y, 0, 0, scale, 0}; }
};
constexpr std::array<Placement, 4> placements{
    {{.14f, 0, -5.1f, .4f}, {.1f, 0, -3.4f, .5f}, {.19f, -9, -9, .25f}, {.11f, -1, -2.5f, .5f}}};

// The trophy advances by 0.4 in single precision. Replacing repeated additions
// with tick * rate drifts across the loop boundary. At the end of the loop the
// clock advances in multiples of the last place of the duration. Measure that
// step and the first rollover, then replay just the current loop for any tick.
struct ClipClock {
    float rate{}, step{}, period{}, duration{};
    ClipClock() = default;
    ClipClock(float duration, float increment) : rate(increment), step((duration + rate) - duration), period(duration), duration(duration) {
        if (step == rate) return;
        float frame = 0;
        unsigned ticks = 0;
        do {
            frame += rate;
            ++ticks;
        } while (frame < duration);
        period = ticks * step - (frame - duration);
    }
    float at(unsigned tick) const {
        const double phase = std::fmod((double(tick) + 1) * step, period);
        if (step == rate) return float(phase);
        auto elapsed = unsigned(phase / step);
        float frame = float(phase - elapsed * step);
        for (unsigned i = 0; i < elapsed; ++i) frame += rate;
        return frame;
    }
};

}  // namespace

std::array<float, 2> sincosDegrees(float degrees) {
    require(std::abs(degrees) < 3600.f);
    const float index = std::abs(degrees) * (256.f / 360);
    const double angle = (unsigned(index) & 255) * (std::numbers::pi / 128);
    const float phase = index - std::floor(index);
    auto quantize = [](double x) { return float(std::round(x * 1e6) / 1e6); };
    auto mix = [&](double a, double b) { return std::fma(phase, quantize(b - a), quantize(a)); };
    const auto next = angle + std::numbers::pi / 128;
    const float sine = mix(std::sin(angle), std::sin(next));
    return {degrees < 0 ? -sine : sine, mix(std::cos(angle), std::cos(next))};
}

Vector Transform::eye(const Vector& point) const {
    Vector result{};
    for (unsigned i = 0; i < 3; i++) {
        auto row = &position[4 * i];
        result[i] = row[0] * point[0] + row[1] * point[1] + row[2] * point[2] + row[3];
    }
    return result;
}
Vector Transform::direction(const Vector& source) const {
    Vector result{};
    for (unsigned i = 0; i < 3; i++) {
        auto row = &normal[3 * i];
        result[i] = row[0] * source[0] + row[1] * source[1] + row[2] * source[2];
    }
    const float length = std::sqrt(result[0] * result[0] + result[1] * result[1] + result[2] * result[2]);
    if (length > 0)
        for (float& v : result) v /= length;
    return result;
}
std::array<float, 4> Transform::project(const Vector& point) const {
    auto p = eye(point);
    const float x = p[0] * 1.81066f, y = p[1] * 2.41421342f, z = p[2] * -0.000100010002f - 1.00010002f, w = -p[2];
    return {(x * 304 + w * 304) * (2.f / 640) - w, (y * -228 + w * 228) * (2.f / 528) - w,
            (z * 13421773 + w * 15267267) / 16777216, w};
}

struct Motion::Data {
    std::vector<Bone> bones;
    std::vector<std::vector<Influence>> envelopes;
    std::vector<Track> tracks;
    Backdrop kind;
    ClipClock clock;
    Data(Reader src, const Model& model) : bones(model.bones), envelopes(model.envelopes) {
        require(!bones.empty() && src.word(0) == 0x62726573);
        auto root = bones[0].name;
        if (root == "special_trophy")
            kind = Backdrop::trophy;
        else if (root == "stop_watch_all")
            kind = Backdrop::watch;
        else if (root == "flag_all")
            kind = Backdrop::flag;
        else if (root == "locator13")
            kind = Backdrop::balloon;
        else
            throw std::runtime_error("Unknown background model");
        const auto group = src.lookup(src.half(12) + 8, "AnmChr(NW4R)");
        const auto clip = src.lookup(group, "loop");
        require(clip && src.word(clip) == 0x43485230 && src.word(clip + 8) == 5 && src.word(clip + 36) == 1);
        src.range(clip, src.word(clip + 4));
        const auto frames = src.half(clip + 32);
        require(frames > 0);
        clock = ClipClock(float(frames), placements[unsigned(kind)].rate);
        const auto dictionary = clip + src.word(clip + 16);
        unsigned bound = 0;
        for (const auto& bone : bones) {
            require(bone.parent >= -1 && bone.parent < int(tracks.size()) && bone.matrix < envelopes.size());
            const auto track = src.lookup(dictionary, bone.name);
            if (track) bound++;
            tracks.emplace_back(src, track, bone);
        }
        require(bound == src.half(clip + 34) && bound > 0);
    }

    Pose pose(float frame, Matrix world) const {
        Pose result;
        result.matrices.resize(envelopes.size());
        std::vector<Matrix> joints;
        for (unsigned i = 0; i < bones.size(); ++i) {
            const auto& bone = bones[i];
            auto local = tracks[i].local(frame);
            // A child of the scaled balloon node scales its local movement before
            // its parent rotates it. Scaling the parent first loses precision.
            if (bone.parent >= 0 && tracks[bone.parent].scale != 1.f)
                for (auto& v : local) v *= tracks[bone.parent].scale;
            auto m = concat(bone.parent < 0 ? world : joints[bone.parent], local);
            joints.push_back(m);
            if (tracks[i].scale != 1.f)
                for (unsigned j = 0; j < 12; j++)
                    if (j % 4 != 3) m[j] *= tracks[i].scale;
            result.matrices[bone.matrix].position = m;
        }
        for (unsigned i = 0; i < envelopes.size(); ++i) {
            Transform& out = result.matrices[i];
            // Only a weighted mix requests the inverse bind transforms.
            // A vertex referencing a single joint already uses local coordinates.
            if (envelopes[i].size() > 1) {
                out.position = {};
                for (const auto& influence : envelopes[i]) {
                    auto m = concat(joints.at(influence.bone), bones.at(influence.bone).inverse);
                    for (unsigned j = 0; j < 12; j++)
                        out.position[j] = std::fma(m[j], influence.weight, out.position[j]);
                }
            }
            out.position = concat(camera, out.position);
            const auto& m = out.position;
            out.normal = {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]};
        }
        return result;
    }
};

Motion::Motion(std::span<const std::uint8_t> brres, const Model& model)
    : data(std::make_shared<Data>(Reader{brres}, model)) {}
Backdrop Motion::kind() const { return data->kind; }

Pose Motion::sample(unsigned tick, float fraction) const {
    const auto placement = placements[unsigned(kind())];
    const auto& clock = data->clock;
    float frame = clock.at(tick);
    if (fraction > 0) {
        float next = clock.at(tick + 1);
        if (next < frame) next += clock.duration;
        frame = std::lerp(frame, next, fraction);
        if (frame >= clock.duration) frame -= clock.duration;
    }
    return data->pose(frame, placement.world());
}

Pose Motion::initialWatch() const {
    require(kind() == Backdrop::watch);
    return data->pose(.7f, Placement{1, 0, 0, 0}.world());
}

}  // namespace native::back
